#pragma once

// A compact summary of one generated chunk, for the hybrid LODs: the surface block of every column (and the ground under
// it), the runs of material down from that surface (so a wall, a spike and a trunk are the chunk's own), whether it is
// water, ice, snow or a tree, the biome and (once the light engine has run) the sky and block light.
// It is made from the blocks and biomes the chunk already has, so no chunk is generated a second time and no section is
// decoded more than once; a worker makes it with the chunk it just made. The renderer turns it into the same LodColumns
// the predicted surface makes, so the one mesher draws both.

#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"

#include <array>
#include <cstdint>
#include <memory>

namespace falcon::worldgen {

// What the surface of a column is, beyond its block: the mesher needs to know a sea from a frozen one, and a tree from
// the ground it stands on.
enum class LodRealFlag : std::uint8_t {
    None = 0,
    Water = 1 << 0,
    Ice = 1 << 1,
    Leaves = 1 << 2,
    Snow = 1 << 3,
    BareSnow = 1 << 4,
    Lava = 1 << 5,
};

inline constexpr int kLodRealWidth = 16;
inline constexpr int kLodRealColumns = kLodRealWidth * kLodRealWidth;

// The vertical sample of a column: the runs of material down from its surface, counted in blocks. This is what the
// wall of a cliff is drawn from, so a wall built from a real column is the wall the chunk really has: the block of a
// spike, the trunk standing under a crown, the true depth of the earth over the stone. Air and plants are skipped, so
// a crown's gaps collapse and the list reads as the material profile; the block's own state is kept (not a family),
// so a block the renderer has no picture family for is still drawn as itself.
inline constexpr int kLodRealBands = 6;
// A run of material whose end is below the sample's reach is marked with this thickness: the mesher draws it down to
// whatever the wall needs, as it does with the stone of a predicted column. It bounds the per-column walk.
inline constexpr std::uint8_t kLodRealBandToTheBottom = 255;

struct LodRealBand {
    std::uint16_t block = 0;     // the block state of the run (0: none)
    std::uint16_t layer = 0;     // the side picture of that block, filled by the renderer from BlockModels (a worker must not read them)
    std::uint8_t thickness = 0;  // blocks of this material in the run (kLodRealBandToTheBottom: all the way down)
};

// One column: the top of the surface (or of the water), the top of the ground under it, the block state of each (so
// the renderer can pick the real texture), the height of the canopy above the ground, the biome, flags, light, and the
// runs of material under the surface. A column with `topBlock == 0` is all air: the renderer keeps the predicted
// terrain there.
struct LodRealColumn {
    std::int16_t topY = 0;
    std::int16_t groundY = 0;
    std::uint16_t topBlock = 0;
    std::uint16_t groundBlock = 0;
    std::uint16_t topLayer = 0;   // filled by the renderer from BlockModels (0: the mesher's own mapping)
    std::uint16_t sideLayer = 0;  // the side picture of the same block (the wall of a cliff)
    std::uint8_t canopy = 0;
    std::uint8_t canopyCoverage = 0;  // 255 when this column's surface is leaves, 0 otherwise
    std::uint8_t biome = 0;
    std::uint8_t flags = 0;  // LodRealFlag
    std::uint8_t sky = 15;
    std::uint8_t block = 0;
    std::uint8_t bandCount = 0;                       // the runs in `bands`
    std::array<LodRealBand, kLodRealBands> bands{};   // the material profile, the surface first
};

// One chunk's summary. `version` grows every time the summary is replaced (an edit, a light update), so a tile made
// from an older one is dropped rather than drawn over a newer tile.
struct LodChunkSummary {
    ChunkPos pos{};
    std::uint32_t version = 0;
    std::array<LodRealColumn, kLodRealColumns> columns{};

    [[nodiscard]] const LodRealColumn& at(int x, int z) const { return columns[static_cast<std::size_t>((z & 15) * kLodRealWidth + (x & 15))]; }
};

using LodSummaryPtr = std::shared_ptr<const LodChunkSummary>;

// The summaries a finest/middle LOD tile can touch: a level-0 tile is 32 x 32 blocks (2 x 2 chunks) and a level-1 tile
// 64 x 64 (4 x 4), and the mesher also reads a one-cell ring, so it can reach the chunks one before the tile's corner
// to one after it (4 x 4 and 6 x 6). The renderer keeps a 6 x 6 array so one type covers both.
struct LodRealSnapshot {
    static constexpr int kSide = 6;
    int baseChunkX = 0, baseChunkZ = 0;
    std::array<LodSummaryPtr, kSide * kSide> chunks{};  // index (dx + kSide * dz)

    [[nodiscard]] const LodChunkSummary* at(int chunkX, int chunkZ) const {
        const int dx = chunkX - baseChunkX, dz = chunkZ - baseChunkZ;
        if (dx < 0 || dx >= kSide || dz < 0 || dz >= kSide) return nullptr;
        return chunks[static_cast<std::size_t>(dx + kSide * dz)].get();
    }
};

// Scans one generated chunk's immutable sections and biome grid. Thread-safe (the sections are shared and immutable).
// The light is left at full sky; WorldRenderer fills it in when the light engine has run.
[[nodiscard]] LodChunkSummary buildLodChunkSummary(const Chunk& chunk, ChunkPos pos, std::uint32_t version);

}  // namespace falcon::worldgen
