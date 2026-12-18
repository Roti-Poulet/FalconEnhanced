#pragma once

#include "falcon/world/block_registry.hpp"

#include <cstdint>
#include <memory>
#include <vector>

namespace falcon::worldgen {

class OverworldGenerator;
class Aquifer;

// What the game does to the rock after the terrain is shaped and its surface laid, and before the plants:
//
//  * The carvers (NoiseBasedChunkGenerator.generateCarvers/applyCarvingMask): classic caves and the deeper "extra underground" caves, and canyons. These are the game's algorithms
//    (CaveWorldCarver, CanyonWorldCarver, WorldCarver.carveEllipsoid) with the game's own random numbers (LegacyRandomSource, setLargeFeatureSeed), the game's Mth.sin/cos table and the settings
//    of data/minecraft/worldgen/carver/*.json: every chunk replays the carvers of the 17 x 17 chunks round it into the same bitset mask the game builds, and applies it once, so caves cross
//    chunk borders without a seam. The mask it makes has been compared block for block with the game's own classes: every set bit agrees (tools/terrain, 2026-12-14). The fluid in a cave is the
//    game's too: every block a carver cuts is what the aquifer says for it at a density of 0 (NoiseBasedChunkGenerator.lambda$applyCarvingMask$0), and a block the aquifer calls stone is left as
//    the fill made it.
//
// The ores are NOT here any more: they are the game's own placed features (minecraft:ore / minecraft:scattered_ore, their
// targets, sizes, heights and discard chance), run by world/features.cpp in the game's decoration loop with the game's
// seeded random (UNDERGROUND_ORES and UNDERGROUND_DECORATION). This class is the carvers only.
class Underground {
public:
    Underground(const BlockRegistry& registry, std::int64_t seed);
    ~Underground();
    Underground(const Underground&) = delete;
    Underground& operator=(const Underground&) = delete;

    // Thread-safe: the workers that make chunks call it at the same time (they share the plans of the carvers, see SourcePlan in the .cpp).
    // `blocks` is the chunk as the generator holds it while it works: index (y - minY) + 384 * (x + 16 * z), x and z local to the chunk, minY -64.
    // `aquifer` is the one the fill of this same chunk used (it must have been begun for chunkX,chunkZ): the carver asks it what a cut block
    // becomes, which is how the game decides the fluid in a cave.
    void apply(std::vector<Block>& blocks, int chunkX, int chunkZ, const OverworldGenerator& generator, Aquifer& aquifer) const;

    static constexpr int kMinY = -64;
    static constexpr int kHeight = 384;

private:
    struct Context;
    struct SourcePlan;  // the walks of the carvers that start in one chunk, made once and shared by the chunks they reach into
    class PlanCache;
    [[nodiscard]] std::shared_ptr<const SourcePlan> planFor(int sourceX, int sourceZ) const;
    [[nodiscard]] std::shared_ptr<const SourcePlan> makePlan(int sourceX, int sourceZ) const;
    template <class Skip>
    void carveEllipsoid(Context& c, double x, double y, double z, double hr, double vr, const Skip& skip) const;
    void carve(Context& c, int sourceX, int sourceZ) const;
    void applyMask(Context& c) const;

    const BlockRegistry& registry_;
    std::int64_t seed_;
    std::vector<std::uint8_t> bedrock_;      // by block: #minecraft:uncarvable, the one thing a carver leaves alone
    std::vector<std::uint8_t> surfaceKind_;  // by block: 1 grass block, 2 mycelium (the soil that shows at the top of the world)
    struct Blocks {
        Block lava, water, grass, mycelium, dirt, bedrock;  // (the blocks the carvers leave behind; bedrock_ names the rest)
    } b_;
    std::unique_ptr<PlanCache> plans_;  // (shared by the threads; what it holds is a pure function of the seed and the chunk)
};

}  // namespace falcon::worldgen
