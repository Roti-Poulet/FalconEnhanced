#pragma once

#include "falcon/world/chunk.hpp"
#include "falcon/worldgen/biome.hpp"
#include "falcon/worldgen/overworld_generator.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace falcon {

class BlockRegistry;

// The game's placed features: what a chunk grows on top of the terrain, in the game's own order and at the game's own
// positions. A port of ChunkGenerator.addVanillaDecorations (26.3) and what is under it:
//
//   * worldgen/feature/<name>.json (a configured feature) and worldgen/placed_feature/<name>.json (a configured feature
//     plus its placement modifiers), read at run time and keyed by the game's id;
//   * the decoration random (WorldgenRandom over XoroshiroRandomSource): seeded once a chunk (setDecorationSeed) and again
//     for every placed feature (setFeatureSeed(seed, featureIndex, step)). `featureIndex` is the feature's position in the
//     *whole world's* sorted list of placed features for that step (FeatureSorter.buildFeaturesPerStep), not its position
//     in a biome's list, which is why FeatureSorter is ported too: one different index and every feature of that step
//     scatters somewhere else;
//   * the placement modifiers: count, in_square, heightmap, height_range, offset, rarity_filter, block_predicate_filter,
//     biome, surface_water_depth_filter, surface_relative_threshold_filter, noise_based_count, noise_threshold_count,
//     count_on_every_layer, environment_scan, random_chance, randomly_selected;
//   * the features: trees (the straight, fancy (big oak), dark oak, giant, mega jungle, forking (acacia), bending, cherry,
//     upwards branching (mangrove) trunk placers and every foliage placer the data uses), simple blocks (flowers, grass,
//     saplings), the selectors, block columns (cactus, sugar cane, cave vines), block piles (pumpkins, melons), disks (sand,
//     clay, gravel), springs, bamboo, the huge mushrooms, ores (minecraft:ore and minecraft:scattered_ore, with their
//     targets, sizes and discard chance), glow lichen (multiface_growth), freeze_top_layer and mangrove root systems.
//   * the tree decorators: trunk and leave vines, place_on_ground, alter_ground, beehive and cocoa.
//
// The ores used to be a pass of this client's own (worldgen/underground.cpp) with a random of its own; they are the game's
// now, so a seed's ore is the game's ore in the game's places. The Nether and the End run this whole table too
// (world/nether_decoration.cpp), which is why the Nether's glowstone, fungi, vines and basalt columns and the End's
// pillars, chorus plants and small islands are the game's as well.
//
// The steps are the game's GenerationStep.Decoration ones; a chunk is decorated with the features of the biomes of the
// 3 x 3 chunks round it (the game decorates a chunk from the biome set of its neighbourhood and filters each position by
// the biome there, writing into the whole 3 x 3 region). Here each chunk runs its neighbours' features itself and keeps
// the writes that land inside it, which is the same result without the neighbours having to be open or finished first:
// Here each chunk runs its neighbours' features itself and keeps
// the writes that land inside it, which is the same result without the neighbours having to be open or finished first:
// a tree that stands in the next chunk still puts the part of its crown that reaches into this one.
//
// Environment (the probes are the ones to reach for when a tree is not where the game puts it):
//   FALCON_FEATURE_TRACE=1        every placed feature a chunk tries, whether it wrote anything, and each count/height/
//                                 predicate an inline feature went through
//   FALCON_FEATURE_COUNT_TRACE=1  every count draw
//   FALCON_FEATURE_BIOME_TRACE=1  every biome filter, with the biome it found
//   FALCON_FEATURE_BORDER=0       the chunk's own features only (no neighbour pass), to measure what it costs
class Features {
public:
    static constexpr int kSteps = 11;  // GenerationStep.Decoration.values().length

    ~Features();
    Features(const Features&) = delete;
    Features& operator=(const Features&) = delete;

    // Reads the game's feature data. `dataRoot` is the folder that holds data/minecraft/worldgen (the folder of
    // registries.json); empty means "derive it from the generator". nullptr and `error` when the data cannot be read.
    [[nodiscard]] static std::shared_ptr<const Features> load(const worldgen::OverworldGenerator& generator, const BlockRegistry& registry,
                                                             const std::filesystem::path& dataRoot, std::string& error);

    // What one step of one chunk's decoration did, for tools and tests.
    struct StepReport {
        int step = 0;
        int tried = 0;    // placed features of this step the chunk's biomes ask for
        int placed = 0;   // of those, the ones that wrote something
    };

    // Decorates a freshly generated chunk (before it is shared with other threads). `report` may be null.
    void decorate(Chunk& chunk, int chunkX, int chunkZ, const worldgen::ChunkExtras& extras, std::vector<StepReport>* report = nullptr) const;

    // Decorates only the placed features whose configured feature is of `configuredType` ("minecraft:ore"), with the
    // game's steps, seeds and order: the ores of a chunk on their own, which is what the terrain tests check (a dimension
    // decorates with the whole table through decorate()).
    void decorateOnly(Chunk& chunk, int chunkX, int chunkZ, const worldgen::ChunkExtras& extras, std::string_view configuredType) const;

    // What a biome grows, for the levels of detail (worldgen/lod_trees.hpp): the commonest tree kind (0 none, 1 oak,
    // 2 birch, 3 spruce, 4 acacia, 5 jungle, 6 cherry, 7 dark oak), the kinds in the order the data picks one, and how
    // many trees a chunk. False when the biome grows none (or the data has no tree feature for it).
    bool treeFacts(worldgen::BiomeId biome, int& kind, int kinds[3], float& perChunk) const;

    // Every placed feature read, for the probe tool and the log ("minecraft:trees_plains").
    [[nodiscard]] const std::vector<std::string>& placedFeatureNames() const;
    // The names of the features this port does not place (an unimplemented feature type or placement modifier): what a
    // probe run has to know about instead of guessing.
    [[nodiscard]] const std::vector<std::string>& unsupportedFeatureNames() const;

    struct Impl;
    [[nodiscard]] const Impl& impl() const { return *impl_; }

private:
    explicit Features(std::unique_ptr<Impl> impl);
    void decorateFiltered(Chunk& chunk, int chunkX, int chunkZ, const worldgen::ChunkExtras& extras, std::vector<StepReport>* report,
                          const std::string* configuredType) const;
    std::unique_ptr<Impl> impl_;
};

}  // namespace falcon
