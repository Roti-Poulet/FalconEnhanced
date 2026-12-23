#pragma once

// What the Nether and the End have on top of their generated terrain.
//
// Both are the game's own decoration now: the biome's placed-feature lists, all eleven decoration steps, FeatureSorter's
// order and the game's seeds, exactly as the Overworld (world/features.hpp). The Nether's glowstone, fire, mushrooms,
// roots, fungi, huge fungi, vines, basalt deltas and blobs, and the End's pillars, exit platform, gateways, chorus plants
// and small islands, all come out of the game's `worldgen/placed_feature` data; nothing is drawn by hand any more.
//
// The dimensions' structures go on last, as the Overworld's do (world/structures.hpp): the nether fortress on its grid in
// the Nether, the end city and its ship in the End, each one placed by the game's own structure_set and biomes.

#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/features.hpp"
#include "falcon/world/structures.hpp"
#include "falcon/worldgen/overworld_generator.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

namespace falcon {

// The ten pillars of the End: where each stands, how wide and how tall, and whether it is in a cage (EndSpikeFeature.SpikeCacheLoader).
struct EndSpike {
    int centerX = 0, centerZ = 0, radius = 2, height = 76;
    bool guarded = false;
};
[[nodiscard]] std::array<EndSpike, 10> endSpikes(std::int64_t seed);

class NetherDecorator {
public:
    // `dimension` is 1 for the Nether and 2 for the End; `dataRoot` is the folder that holds the game's `data/` (the
    // features and structures of the dimension are read from it).
    NetherDecorator(const worldgen::OverworldGenerator& generator, const BlockRegistry& registry, std::int64_t seed, int dimension, std::filesystem::path dataRoot = {});
    ~NetherDecorator();
    NetherDecorator(const NetherDecorator&) = delete;
    NetherDecorator& operator=(const NetherDecorator&) = delete;
    // Makes this dimension's buildings the generator's beardifier hook (the world has one at a time).
    void activateBeard();
    // The dimension decorated the old one-chunk way (nine passes into one chunk; world/features.hpp). The client finishes its
    // chunks through world/proto_window.hpp instead, with the two steps below.
    void decorate(Chunk& chunk, int chunkX, int chunkZ, const worldgen::ChunkExtras& extras) const;

    // The dimension's buildings on a chunk whose features are already in it (the fortress, the end city and its ship): the
    // last step of finishing a chunk, as Decorator::build is for the Overworld.
    void build(Chunk& chunk, int chunkX, int chunkZ) const { structures_.decorate(chunk, chunkX, chunkZ); }

    // The feature table the window runs (null when the game's data was not there).
    [[nodiscard]] const Features* features() const { return features_.get(); }
    [[nodiscard]] const Structures* structures() const { return &structures_; }
    [[nodiscard]] std::shared_ptr<const Features> featureTable() const { return features_; }

private:
    const worldgen::OverworldGenerator& generator_;
    const BlockRegistry& registry_;
    std::int64_t seed_;
    int dimension_;
    std::shared_ptr<const Features> features_;  // the dimension's placed features, read from the game's data
    Structures structures_;                     // the dimension's own buildings (the fortress, the end city), placed after its features
    int beardToken_ = 0;
};

}  // namespace falcon
