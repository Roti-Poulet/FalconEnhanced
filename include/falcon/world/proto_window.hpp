#pragma once

#include "falcon/world/chunk.hpp"
#include "falcon/world/features.hpp"
#include "falcon/worldgen/overworld_generator.hpp"

#include <cstddef>
#include <functional>
#include <memory>
#include <vector>

namespace falcon {

// The proto-chunks the game's decoration model needs, and the work that finishes them (the shape of the game's chunk
// pipeline: ChunkStatus.FEATURES over a WorldGenRegion of radius 1).
//
//   * A chunk keeps its terrain until its features have run. Its features run ONCE, seeded with its own decoration seed and
//     its own biomes, from its own corner, writing into the nine chunks around it (Features::decorateOnce).
//   * Chunk C is finished when the nine chunks around C have each run their pass: C's blocks are its own terrain plus the
//     nine passes' writes, applied in the game's chunk order. Only then is it handed out, ready to be meshed.
//   * A pass needs the terrain of the nine chunks around its own chunk, and finishing C needs the passes of the nine around
//     C, so a chunk is finished inside a 5 x 5 window of terrain. That is the price of the model: a little more terrain (the
//     rings two and three out) and one decoration pass a chunk instead of the nine the one-chunk pipeline ran.
//
// Why the passes are lists of blocks instead of blocks written straight into the shared chunks: a pass then reads terrain
// (and its own writes) and nothing another pass wrote, so what a chunk becomes does not depend on which worker got there
// first, or on how many workers there are. The world is the same on one thread and on eight, which the chunk benchmark
// relies on (its hash must not change with --threads).
//
// Threads: any number of workers may call finish() at once. Terrain and each pass are done once, by whichever worker gets
// there first, and the others wait for that one; neither a terrain generation nor a pass ever waits for anything, so a wait
// always ends (no deadlock, and nothing the pool can drop is waited for).
class ProtoWindow {
public:
    ProtoWindow(const Features& features, const worldgen::OverworldGenerator& generator);
    ~ProtoWindow();
    ProtoWindow(const ProtoWindow&) = delete;
    ProtoWindow& operator=(const ProtoWindow&) = delete;

    struct Finished {
        ChunkPos pos;
        std::shared_ptr<Chunk> chunk;  // terrain plus the nine passes' blocks, with its biome grid filled in
    };

    // Everything that finishing `pos` needs, done as far as it is not done already, and every chunk that became finished on
    // the way (`pos` itself unless something stopped it). `wanted`, asked between the steps, is how a job is dropped when
    // the player has walked away from it.
    std::vector<Finished> finish(ChunkPos pos, const std::function<bool()>& wanted = {});

    // Drops the proto-chunks further than `radius` chunks from `centre`. A job still holding one goes on writing into an
    // orphan nobody reads (its result is dropped by distance, as every finished chunk's is). Main thread only.
    void evict(ChunkPos centre, int radius);
    void clear();  // (another dimension: everything here is of the old one)
    // A finished chunk was dropped without being used (the player walked away from it): let a later request build it again.
    // Its terrain and the nine passes are still in the window, so that is a few hundred blocks, not a chunk of work.
    void forget(ChunkPos pos);

    struct Stats {
        long terrainJobs = 0;      // chunks of terrain generated
        long passJobs = 0;         // decoration passes run (one a chunk)
        long finished = 0;         // chunks handed out
        double terrainMs = 0.0;    // the worker time that went into each stage
        double passMs = 0.0;
        std::size_t chunks = 0;    // proto-chunks held now
    };
    [[nodiscard]] Stats stats() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace falcon
