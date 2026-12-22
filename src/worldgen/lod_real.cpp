#include "falcon/worldgen/lod_real.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace falcon::worldgen {
namespace {

bool has(std::string_view name, std::string_view part) { return name.find(part) != std::string_view::npos; }

// (A block a column's surface can be — a full cube, a liquid, snow, ice or leaves — is kClassSurface below: plants
// (grass, flowers, torches) are skipped because they are drawn as models on the chunk and would make a LOD column float
// a few centimetres over its ground.)

// How far below its surface a column's runs are read. The wall of a cell is drawn down to the top of the lower cell,
// a few blocks to a few dozen at the coarse cells; past this depth the material is stone over deepslate almost
// everywhere anyway, and the mesher's own stone/deepslate rule takes over (LodRenderer::wallBands). It also bounds the
// walk, which is the only part of this extractor that is not already a scan of the sections.
constexpr int kBandDepth = 40;

// What a block state is, for this extractor. Every test below used to be a set of `std::string::find`s on the block's
// name, and the run walk of a chunk asks about forty blocks of two hundred and fifty-six columns: about ten thousand
// block questions a chunk, each three to five name searches. Classified once a state, a question is an array lookup.
enum : std::uint8_t {
    kClassSurface = 1 << 0,      // a block a column's surface can be (isSurface above)
    kClassLeaves = 1 << 1,       // a crown: the ground is read through it
    kClassWood = 1 << 2,         // a trunk, wood or vine: read through as well
    kClassEarth = 1 << 3,        // earth under a crown: a full cube or grass, dirt, sand, snow, gravel, stone
    kClassWaterish = 1 << 4,     // water, lava or ice: what a sea's ground is read through
    kClassWaterGround = 1 << 5,  // a solid a sea's ground can be: a full cube or sand, gravel, dirt, stone
};

std::uint8_t classify(const BlockRegistry& registry, Block b) {
    const StateInfo& info = registry.state(b);
    if (info.has(kStateAir)) return 0;  // air is a gap: never a surface, never earth
    const std::string& name = registry.type(b).name;
    const bool cube = info.has(kStateOpaqueCube);
    const bool leaves = has(name, "leaves");
    const bool snow = has(name, "snow");
    const bool ice = has(name, "ice");
    std::uint8_t c = 0;
    if (cube || info.has(kStateWater) || info.has(kStateLava) || leaves || snow || ice) c |= kClassSurface;
    if (leaves) c |= kClassLeaves;
    if (has(name, "log") || has(name, "wood") || has(name, "vine")) c |= kClassWood;
    if (cube || has(name, "grass") || has(name, "dirt") || has(name, "sand") || snow || has(name, "gravel") || has(name, "stone")) c |= kClassEarth;
    if (info.has(kStateWater) || info.has(kStateLava) || has(name, "water") || has(name, "lava") || ice) c |= kClassWaterish;
    if (cube || has(name, "sand") || has(name, "gravel") || has(name, "dirt") || has(name, "stone")) c |= kClassWaterGround;
    return c;  // (0 is a real answer: a plant, a torch, a fence)
}

// The class of a state, remembered per thread (the table is only ever read here, so it needs no lock). It is keyed to the
// registry it was filled from: a different one (the tests install their own) starts it again.
std::uint8_t blockClass(const BlockRegistry& registry, Block b) {
    static thread_local const BlockRegistry* owner = nullptr;
    // (a thread_local pointer: MinGW's emulated TLS runs a thread_local's constructor on one thread only)
    static thread_local std::vector<std::uint8_t>* tablePtr = nullptr;
    if (tablePtr == nullptr) tablePtr = new std::vector<std::uint8_t>();
    std::vector<std::uint8_t>& table = *tablePtr;  // 0: not looked at yet (a class is held as class + 1)
    if (owner != &registry || table.empty()) {
        table.assign(65536, 0);
        owner = &registry;
    }
    const std::size_t id = stateId(b);
    std::uint8_t& slot = table[id < table.size() ? id : 0];
    if (slot == 0) slot = static_cast<std::uint8_t>(classify(registry, b) + 1);
    return static_cast<std::uint8_t>(slot - 1);
}

}  // namespace

LodChunkSummary buildLodChunkSummary(const Chunk& chunk, ChunkPos pos, std::uint32_t version) {
    LodChunkSummary out;
    out.pos = pos;
    out.version = version;
    const BlockRegistry& registry = blockRegistry();

    const auto blockAt = [&](int x, int y, int z) -> Block {
        if (y < kMinY || y >= kMaxY) return Block::Air;
        const SectionPtr& section = chunk.sections[static_cast<std::size_t>(sectionOf(y))];
        return section ? section->at(x, (y - kMinY) & 15, z) : Block::Air;
    };

    for (int z = 0; z < kLodRealWidth; ++z) {
        for (int x = 0; x < kLodRealWidth; ++x) {
            LodRealColumn column;
            bool found = false;
            bool water = false, ice = false, leaves = false, snow = false, lava = false;
            int topY = kMinY;
            Block top = Block::Air;

            // The top: the first block from above that is a real surface. Empty sections are skipped whole, which is
            // most of the 24 sections of a normal column (air above the ground), so the scan is cheap.
            for (int sy = kSectionCount - 1; sy >= 0 && !found; --sy) {
                const SectionPtr& section = chunk.sections[static_cast<std::size_t>(sy)];
                if (!section) continue;
                for (int ly = 15; ly >= 0; --ly) {
                    const int y = kMinY + sy * kSectionSize + ly;
                    const Block b = section->at(x, ly, z);
                    const StateInfo& info = registry.state(b);
                    if (info.has(kStateAir)) continue;
                    const std::uint8_t klasses = blockClass(registry, b);
                    if ((klasses & kClassSurface) == 0) continue;  // a plant, a torch, a fence: not the ground
                    const std::string& name = registry.type(b).name;
                    topY = y;
                    top = b;
                    // A liquid (water or lava), ice, or a block named as one: `kStateWater` alone is also set on a
                    // waterlogged solid (a stair under water), which must stay the solid it is.
                    water = info.has(kStateLiquid) || has(name, "water") || info.has(kStateLava) || has(name, "lava") || has(name, "ice");
                    ice = has(name, "ice");
                    lava = info.has(kStateLava) || has(name, "lava");
                    leaves = has(name, "leaves");
                    snow = has(name, "snow");
                    found = true;
                    break;
                }
            }

            column.sky = 15;
            column.block = 0;
            column.biome = chunk.biomes ? chunk.biomes->at(x, topY, z) : 0;
            if (!found) {
                column.topY = column.groundY = static_cast<std::int16_t>(kMinY);
                out.columns[static_cast<std::size_t>(z * kLodRealWidth + x)] = column;
                continue;
            }

            int groundY = topY;
            Block ground = top;
            if (leaves) {
                // The ground under a tree: down through leaves, logs and the plants on the forest floor.
                for (int y = topY; y >= kMinY; --y) {
                    const Block b = blockAt(x, y, z);
                    if (b == Block::Air) continue;
                    if (registry.state(b).has(kStateAir)) continue;
                    const std::uint8_t c = blockClass(registry, b);
                    if ((c & (kClassLeaves | kClassWood)) != 0) continue;
                    if ((c & kClassEarth) != 0) {
                        groundY = y;
                        ground = b;
                        break;
                    }
                }
            } else if (water) {
                for (int y = topY; y >= kMinY; --y) {
                    const Block b = blockAt(x, y, z);
                    if (b == Block::Air) continue;
                    if (registry.state(b).has(kStateAir)) continue;
                    const std::uint8_t c = blockClass(registry, b);
                    if ((c & kClassWaterish) != 0) continue;
                    if ((c & kClassWaterGround) != 0) {
                        groundY = y;
                        ground = b;
                        break;
                    }
                }
            }

            // The material profile: the runs of blocks down from the surface. Air is a run of its own (the gap under a
            // crown, the mouth of a cave, the space under a spike), and a plant is not part of it, so the run list is
            // the column's real vertical structure; a wall built from it has the holes the chunk has. A run still
            // going at the depth limit is drawn to the bottom.
            const auto surfaceish = [&](Block b) {
                if (b == Block::Air) return true;  // a gap: a run of air, kept
                return (blockClass(registry, b) & kClassSurface) != 0;
            };
            for (int y = topY; y >= kMinY && y > topY - kBandDepth && column.bandCount < kLodRealBands; --y) {
                const Block b = blockAt(x, y, z);
                if (!surfaceish(b)) continue;  // a plant, a torch, a fence: not the material and not a gap
                if (column.bandCount > 0 && column.bands[column.bandCount - 1].block == stateId(b)) {
                    LodRealBand& run = column.bands[column.bandCount - 1];
                    if (run.thickness < kLodRealBandToTheBottom - 1) ++run.thickness;
                    continue;
                }
                LodRealBand& run = column.bands[column.bandCount++];
                run.block = stateId(b);  // (0: air)
                run.thickness = 1;
            }
            // A run still going at the depth limit is the material the wall stands in, and the mesher draws it all the
            // way down: under 40 blocks of a cliff face it is stone, whatever the top of the run was. Two endings are
            // not that: a walk that ran out of runs stopped in the middle of the profile, where the run it stopped on
            // (an ore, a thin earth layer) says nothing about what is 30 blocks lower, and a walk that ended in a gap
            // ended in air the chunk really has (a cave mouth), whose height the sample does know. Both keep the
            // thickness the sample measured, and the mesher's own stone/deepslate rule fills below it
            // (LodRenderer::wallBands). Marking them instead drew a 58-block hole in a mountain face.
            if (column.bandCount > 0 && topY - kBandDepth >= kMinY && column.bandCount < kLodRealBands && column.bands[column.bandCount - 1].block != stateId(Block::Air)) {
                column.bands[column.bandCount - 1].thickness = kLodRealBandToTheBottom;
            }

            column.topY = static_cast<std::int16_t>(topY);
            column.groundY = static_cast<std::int16_t>(groundY);
            column.topBlock = stateId(top);
            column.groundBlock = stateId(ground);
            column.canopy = leaves ? static_cast<std::uint8_t>(std::clamp(topY - groundY, 0, 255)) : 0;
            column.canopyCoverage = leaves ? 255 : 0;
            column.flags = static_cast<std::uint8_t>((water ? static_cast<unsigned>(LodRealFlag::Water) : 0) | (ice ? static_cast<unsigned>(LodRealFlag::Ice) : 0) |
                                                     (leaves ? static_cast<unsigned>(LodRealFlag::Leaves) : 0) | (snow ? static_cast<unsigned>(LodRealFlag::Snow) : 0) |
                                                     (lava ? static_cast<unsigned>(LodRealFlag::Lava) : 0));
            if (snow && !water) {
                // Bare snow over rock (a mountain top) rather than over earth (a cold plain).
                const Block below = blockAt(x, topY - 1, z);
                const std::string& belowName = registry.type(below).name;
                if (!has(belowName, "grass") && !has(belowName, "dirt") && !has(belowName, "mycelium") && !has(belowName, "podzol"))
                    column.flags |= static_cast<std::uint8_t>(LodRealFlag::BareSnow);
            }
            out.columns[static_cast<std::size_t>(z * kLodRealWidth + x)] = column;
        }
    }
    return out;
}

}  // namespace falcon::worldgen
