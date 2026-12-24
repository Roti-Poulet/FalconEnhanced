#pragma once

// The surface of the world without making the world: what a distant level of detail (LOD) is drawn from. A column's height is predicted from the seed's noise
// (no chunk is generated, no block is placed), and what its top is made of (grass, sand, snow, leaves ...) and the tint of the biome come from the biome, the height and the sea
// level, so a LOD can be made for any place in a few microseconds a column instead of the milliseconds a chunk takes. The renderer draws it with the block textures.

#include "falcon/worldgen/lod_real.hpp"
#include "falcon/worldgen/overworld_generator.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace falcon::worldgen {

// How the height of a column is predicted.
enum class LodPredictor : std::uint8_t {
    Preliminary,  // the game's preliminary surface level: one evaluation of a function of x and z (smooth terrain, no jagged detail), for the far levels
    Density,      // the final density point-sampled downward from there (what a chunk would hold, to a block, caves apart), for the near ones
};

// What a biome grows, as far as a distant forest needs to be drawn: how many trees a chunk has, the kinds it grows (0 none, 1 oak, 2 birch, 3 spruce, 4 acacia, 5 jungle,
// 6 cherry, 7 dark oak, in the order the decoration picks them) and the height of the commonest. The decorator knows (Decorator::treeFacts); the surface asks
// worldgen/lod_trees.hpp for the trees themselves. This is the far LODs' own approximation of a forest: the chunks grow the game's placed features, which stand where
// the game puts them, not where these hashes do.
struct LodTrees {
    float perChunk = 0.0f;
    int kind = 0;
    int height = 0;
    int kinds[3] = {0, 0, 0};
};

// What the top of the ground is made of, which says what lies under it: the side of a cliff shows the grass, then the dirt, then the stone (render/lod_renderer.cpp).
enum class LodGround : std::uint8_t { Grass, Sand, Terracotta, Snow, Stone, Mycelium, Gravel, Water, Netherrack, SoulSand, Basalt, CrimsonNylium, WarpedNylium, EndStone };

// The game's colour maps (the grass and the foliage picture of the resource pack), asked by temperature and downfall for 0xRRGGBB; empty: the corners of the maps, interpolated.
struct LodColourMaps {
    std::function<std::uint32_t(float, float)> grass, foliage;
};

// The runs of material a column keeps, from its surface down, so that the wall of a cliff is built from the column's
// own profile instead of one guessed layering: a real column's runs are the blocks the chunk really has
// (worldgen/lod_real.hpp, LodRealBand: a spike's packed ice, the trunk standing under a crown, the true depth of the
// earth), a predicted column's are empty and its wall keeps the biome family's layering (LodRenderer::wallBands).
inline constexpr int kLodBands = 6;

struct LodBand {
    std::uint16_t layer = 0;                 // the picture of the run (a layer of the block texture array)
    std::uint8_t thickness = 0;              // blocks of this material (255: all the way down)
    std::uint8_t r = 255, g = 255, b = 255;  // the tint the picture is multiplied by (white: the picture's own colours)
};

struct LodColumn {
    std::int16_t height = 0;  // the top of the column: the tree tops, the ground, or the sea surface over water
    std::int16_t floor = 0;   // the ground (under water: the sea floor)
    std::uint8_t r = 0, g = 0, b = 0;  // the tint of the top: what the texture of the top is multiplied by (the biome's grass, foliage or water colour; white where nothing tints it)
    bool water = false;
    bool ice = false;         // the sea is frozen over
    std::uint8_t tree = 0;    // the kind of the leaves on top (LodTrees::kind), 0 for bare ground and water
    LodGround ground = LodGround::Grass;
    bool bareSnow = false;    // snow over rock (a mountain top) rather than over earth (a cold plain)
    std::uint8_t shade = 255; // how the cell sits in the light: the top of a cliff the trees shade, a pit between two hills (the chunks' smooth lighting, 255 = open sky)
    // The real chunk light at the top of the column (0..15): the light map is sampled per vertex with these, exactly as the
    // chunks' shader does. Predicted columns have open sky (15) and no block light.
    std::uint8_t sky = 15;
    std::uint8_t block = 0;
    std::uint8_t canopy = 0;  // how many blocks of leaves stand on the ground in this column (height - canopy is the ground)
    std::uint8_t canopyCover = 0;  // 0..255: how much of a coarse cell's ground the canopy covers (surface stays in floor/height)
    std::int16_t canopyLow = 0;  // lowest leaf block of the crown above the ground (3D canopy: air below it, trunk only at the trunk column)
    bool trunk = false;          // this column stands on the tree's trunk
    std::uint8_t bamboo = 0;     // predicted bamboo stalk above the ground (blocks), 0 none
    // The hybrid real-chunk columns (worldgen/lod_real.hpp). `topBlock` and `topLayer` are 0 for a predicted column,
    // which then uses `ground`/`tree` and LodTextures as before; `real` also says that a sea uses its own height
    // instead of the flat sea level, and that `shade` is the column's real light.
    bool real = false;
    bool lava = false;  // a real fluid that is lava: the orange picture, not the sea's
    bool empty = false; // no ground at all (the End's void between its islands): no top and no wall is drawn for this column
    std::uint16_t topBlock = 0;
    std::uint16_t topLayer = 0;
    std::uint16_t sideLayer = 0;
    // The material profile of the column (LodBand), from its surface down. Empty (bandCount 0) for a predicted
    // column, which then has no blocks to show and the mesher builds its wall from `ground`/`tree` as before.
    std::uint8_t bandCount = 0;
    std::array<LodBand, kLodBands> bands{};
};

// How a grid of columns gets its heights.
enum class LodMode : std::uint8_t {
    Preliminary,  // the preliminary surface everywhere: the cheapest, smooth terrain
    Approximate,  // the preliminary surface on a sparse grid, interpolated: the far end, a sixteenth of Preliminary's height work
    Residual,     // the preliminary surface, corrected by the real height on a sparse grid (mountains keep their height for a fraction of the cost)
    Direct,       // the real height of every column, probed one column at a time (about 200 microseconds each)
    Chunk,        // the real height of every column, from the density of whole chunks (about 16 microseconds a column when the cells are blocks: the nearest, finest ones)
};

// The columns of one square of the world, sampled every `cell` blocks, with one extra column all round (for the slope of the edge columns).
struct LodGrid {
    int side = 0;  // columns a side: cells + 3 (the cells, the ring round them, and one more)
    std::vector<LodColumn> columns;
    // i and j run -1 .. cells + 1: the square itself is 0 .. cells.
    [[nodiscard]] const LodColumn& at(int i, int j) const { return columns[static_cast<std::size_t>((j + 1) * side + (i + 1))]; }
    [[nodiscard]] LodColumn& at(int i, int j) { return columns[static_cast<std::size_t>((j + 1) * side + (i + 1))]; }
};

class LodSurface {
public:
    static constexpr int kSeaLevel = 63;

    // `trees` is what each biome grows, by biome id (empty: no forests); `seed` is the world's, which decides where the trees stand.
    explicit LodSurface(std::shared_ptr<const OverworldGenerator> generator, std::vector<LodTrees> trees = {}, LodColourMaps maps = {}, std::int64_t seed = 0);

    // Thread-safe (the generator's queries are).
    [[nodiscard]] LodColumn column(int x, int z, LodPredictor how) const;
    // The columns of the square of cells x cells cells of `cell` blocks that starts at (originX, originZ), each read in the middle of its cell, plus the ring of columns round them.
    [[nodiscard]] LodGrid grid(int originX, int originZ, int cell, int cells, LodMode mode) const;
    // One column of a real chunk summary as the renderer's LodColumn (worldgen/lod_real.hpp): the same fields the
    // predicted columns have, with the real block, height, water/ice/snow/tree, biome tint and light. False for an
    // all-air column, which the caller leaves predicted.
    [[nodiscard]] bool realColumn(const LodChunkSummary& summary, int worldX, int worldZ, LodColumn& out) const;

    // A band of those columns: rows `firstRow` .. `firstRow + rows - 1` of the grid (row 0 is the first row of the ring, so the rows of the square itself are 1 ..
    // cells), written into `grid`. This is what makes a tile the work of several threads: a tile of the finest cells takes about a tenth of a second to make and the
    // player is looking at the horizon while it is made, so render/lod_renderer.cpp gives each row band to a different worker and meshes the tile when the last one is
    // done. Every column is read exactly as grid() reads it (the same heights, the same picture), and bands may be filled at the same time because each writes only its
    // own rows. `grid` must already be sized for this square (grid()'s result for the same cells), as the renderer leaves it.
    // (A row's guesses come from the interpolation of the sparse height nodes and the column made before it in its own row, so no row depends on another and the
    // bands may be filled in any order: a tile is the same tile whichever way, and however many ways, it is split.)
    void gridRows(int originX, int originZ, int cell, int cells, LodMode mode, LodGrid& grid, int firstRow, int rows) const;

private:
    using Kind = LodGround;
    struct Look {
        Kind kind = Kind::Grass;
        float temperature = 0.5f;
        std::uint8_t r = 0, g = 0, b = 0;           // the tint of the top of the ground (the grass colour; white for the rest)
        std::uint8_t waterR = 0, waterG = 0, waterB = 0;
        std::uint8_t leafR = 0, leafG = 0, leafB = 0;  // oak, acacia, jungle and dark oak leaves: the biome's foliage tint (not its grass tint)
        bool frozen = false;                        // its water is ice
        bool bamboo = false;                        // a bamboo jungle: the far LODs draw bamboo stalks
    };
    // The biome of a column is a 3D noise lookup; many columns of a tile share its four-block cell,
    // and the far cells cover a wider stretch, so the paint caches it per coarse place. The cache is an
    // open-addressed table with a generation stamp instead of a map: a tile is made by several threads at once, and a
    // fresh map per tile meant a hash table built and thrown away a thousand times a second. The table is sized for
    // the columns a call paints (twice over, so it is never full) and the one instance a worker owns is reused.
    struct BiomeCache {
        struct Entry {
            std::uint64_t key = 0;   // the coarse place, + 1 (0: never used)
            std::uint32_t stamp = 0; // which call filled it
            BiomeId value = 0;
        };
        std::vector<Entry> slots;
        std::uint32_t generation = 0;
        // The tree hash of each column a tile's forest test reads: the same few columns are asked about by every cell within a crown's reach, so a tile keeps them per call.
        struct TreeEntry {
            std::uint64_t key = 0;
            std::uint64_t hash = 0;
            std::uint32_t stamp = 0;
        };
        std::vector<TreeEntry> treeSlots;
        std::uint32_t treeGeneration = 0;
        // A new call painting `columns` columns: a stamp per slot, so nothing is cleared, and the table is grown when
        // the columns outnumber it (a test grid of 44 000 columns has more than one place a slot).
        void begin(std::size_t columns);
        [[nodiscard]] BiomeId at(const OverworldGenerator& generator, int x, int y, int z, int stride);
        [[nodiscard]] std::uint64_t treeHash(std::int64_t seed, int x, int z);
    };
    // The colour and the sea of a column whose ground is at `floor`; `varied`: trees and shades.
    // `cell`: how wide the column is drawn (a cell of a far LOD is wider than a tree, and only some of its columns read: see the trees below).
    [[nodiscard]] LodColumn paint(int x, int z, int floor, bool varied, int cell = 1, BiomeCache* biomes = nullptr, int biomeStride = 1) const;
    // The ground's top at a column of the Nether or the End (there is no aquifer surface to stand in for it): scanned down from below the Nether's roof (or the End's sky).
    [[nodiscard]] int surfaceHeight(int x, int z) const;
    // Per-thread scratch for one tile: the heights, the node rows, the interpolation tables and the biome cache, kept
    // and reused so that a tile allocates nothing (a worker makes thousands of tiles, each of which used to build and
    // throw away a handful of vectors and a hash map, the allocator lock included).
    struct Workspace;
    [[nodiscard]] static Workspace& workspace();
    // The light of a cell as the chunks' smooth lighting leaves it: a cell lower than the ground round it (a pit, the foot of a wall) is shaded, the more so the more of its
    // neighbours stand higher; a cell that is the highest of its neighbours is open to the sky. 255 is fully lit, as the game counts 0..3 of occlusion over four corners.
    [[nodiscard]] static std::uint8_t shadeOf(int top, int north, int south, int west, int east);
    std::shared_ptr<const OverworldGenerator> generator_;
    int dimension_ = 0;   // 0 Overworld, 1 Nether, 2 End (from the generator's noise settings)
    int seaLevel_ = 63;
    int minY_ = 0;
    std::vector<Look> looks_;  // by biome id
    std::vector<LodTrees> trees_;
    std::int64_t seed_ = 0;
};

}  // namespace falcon::worldgen
