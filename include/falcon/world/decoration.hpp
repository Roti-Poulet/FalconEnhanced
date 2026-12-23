#pragma once

#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/structures.hpp"
#include "falcon/worldgen/lod_surface.hpp"
#include "falcon/worldgen/overworld_generator.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <thread>

namespace falcon {

class Features;

// What grows on the generated terrain, by biome: the game's own placed features (world/features.hpp), then the buildings.
//
// This used to be this client's own approximation of the decoration (position-hashed trees and patches chosen by biome).
// It is now a port of ChunkGenerator.addVanillaDecorations: the same features, in the same steps, at the same positions,
// because a seed and a chunk decide every tree's place. The LODs still draw a forest of their own from the biome's tree
// counts (worldgen/lod_trees.hpp), which is an approximation of these trees at distance, not their positions.
class Decorator {
public:
    // `dataRoot` is the folder that holds data/minecraft/worldgen (empty: taken from the generator).
    Decorator(const worldgen::OverworldGenerator& generator, const BlockRegistry& registry, std::int64_t seed, std::filesystem::path dataRoot = {});
    ~Decorator();
    Decorator(const Decorator&) = delete;
    Decorator& operator=(const Decorator&) = delete;

    // What a biome grows, for the far levels of detail: how many trees a chunk of it has, the kind of the commonest
    // (0 none, 1 oak, 2 birch, 3 spruce, 4 acacia, 5 jungle, 6 cherry, 7 dark oak) and how tall such a tree usually is.
    [[nodiscard]] worldgen::LodTrees treeFacts(worldgen::BiomeId biome) const;

    // Decorates a freshly generated chunk, the old one-chunk way (nine passes, keeping what lands here; see
    // world/features.hpp). The client finishes its chunks through world/proto_window.hpp instead.
    void decorate(Chunk& chunk, int chunkX, int chunkZ, const worldgen::ChunkExtras& extras) const;

    // The buildings (the structures), on a chunk whose plants are already there: the last step of finishing a chunk, and the
    // one that runs on the chunk it belongs to (a pyramid clears the grass and trees where it stands).
    void build(Chunk& chunk, int chunkX, int chunkZ) const;

    // The feature table, for the probe tool and the window (null when the game's data was not there).
    // Makes this decorator's buildings the generator's beardifier hook (the world has one at a time: travelling back from another dimension reinstalls the Overworld's).
    void activateBeard();
    [[nodiscard]] const Features* features() const { return features_.get(); }
    [[nodiscard]] const Structures* structures() const { return &structures_; }
    [[nodiscard]] std::shared_ptr<const Features> featureTable() const { return features_; }

private:
    // Reads the placed features and the block rules they ask for on a thread of its own, started before the buildings are read
    // (the two are separate folders of the game's data): the two reads overlap instead of one following the other.
    struct FeatureLoader {
        std::thread thread;
        std::shared_ptr<const Features> features;
        std::string error;
        FeatureLoader(const worldgen::OverworldGenerator& generator, const BlockRegistry& registry, std::filesystem::path dataRoot);
        ~FeatureLoader();
    };
    const worldgen::OverworldGenerator& generator_;
    const BlockRegistry& registry_;
    std::int64_t seed_;
    int beardToken_ = 0;                // the generator's beardifier hook for these buildings (cleared with us)
    FeatureLoader featureLoader_;
    Structures structures_;              // the buildings on the ground (after the plants, so they clear them)
    std::shared_ptr<const Features> features_;
};

}  // namespace falcon
