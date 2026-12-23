// The levels of detail (render/lod_renderer.hpp): how a grid of columns becomes a mesh. The grids are made by hand, so nothing of the game is needed, and the quads of the result
// are counted: a flat sea is a few quads however big the tile is, a step in the ground is one wall, and the edge of a tile always has a wall that hangs below it. Every quad has the
// picture (layer) of the block it shows and its tint.
#include "falcon/render/lod_renderer.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/lod_store.hpp"
#include "falcon/worldgen/lod_real.hpp"
#include "falcon/worldgen/lod_surface.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
#define CHECK(expr)                                                                       \
    do {                                                                                  \
        if (!(expr)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
            ++g_failures;                                                                 \
        }                                                                                 \
    } while (false)

using falcon::LodRenderer;
using falcon::LodTextures;
using falcon::worldgen::LodColumn;
using falcon::worldgen::LodGrid;

constexpr int kCells = LodRenderer::kCells;

// A grid of the tile's cells and the ring round them, each column made by `make(i, j)` (i and j run -1 .. kCells + 1).
LodGrid makeGrid(const std::function<LodColumn(int, int)>& make) {
    LodGrid grid;
    grid.side = kCells + 3;
    grid.columns.resize(static_cast<std::size_t>(grid.side) * static_cast<std::size_t>(grid.side));
    for (int j = -1; j <= kCells + 1; ++j) {
        for (int i = -1; i <= kCells + 1; ++i) grid.columns[static_cast<std::size_t>((j + 1) * grid.side + (i + 1))] = make(i, j);
    }
    return grid;
}

LodColumn land(int height, std::uint8_t r = 100, std::uint8_t g = 150, std::uint8_t b = 60) {
    LodColumn c;
    c.height = static_cast<std::int16_t>(height);
    c.floor = c.height;
    c.ground = falcon::worldgen::LodGround::Stone;  // bare rock: one colour all the way down, so a wall is one band
    c.r = r;
    c.g = g;
    c.b = b;
    return c;
}
// Every picture a different layer, so that a test can tell which one a quad has.
LodTextures textures() {
    LodTextures t;
    t.grassTop = 1, t.grassSide = 2, t.dirt = 3, t.stone = 4, t.deepslate = 5, t.sand = 6, t.sandstone = 7, t.snow = 8, t.snowSide = 9, t.terracotta = 10, t.mycelium = 11,
    t.myceliumSide = 12, t.gravel = 13, t.water = 14, t.ice = 15;
    t.leaves = {20, 21, 22, 23, 24, 25, 26, 27};
    t.log = 16;
    return t;
}

LodColumn sea() {
    LodColumn c;
    c.height = 63;
    c.floor = 40;
    c.r = 30;
    c.g = 60;
    c.b = 200;
    c.water = true;
    return c;
}

std::size_t quadsOf(const std::vector<LodRenderer::Vertex>& v) { return v.size() / 4; }

void testFlatSea() {
    const LodGrid grid = makeGrid([](int, int) { return sea(); });
    float lo = 0, hi = 0;
    const auto vertices = LodRenderer::buildColumns(grid, 8, textures(), lo, hi);
    // One top quad for each row (the whole row is alike), and one wall along each of the four edges.
    CHECK(quadsOf(vertices) == static_cast<std::size_t>(kCells + 4));
    CHECK(vertices.size() % 4 == 0);
    CHECK(hi == 63.0f);
    CHECK(lo == 63.0f - (2 * 8 + 4));  // the edge walls hang 2 cells + 4 blocks under the top
}

void testStepInTheGround() {
    // The west half is sea, the east half is land 17 blocks higher (and another colour).
    const LodGrid grid = makeGrid([](int i, int) { return i < kCells / 2 ? sea() : land(80); });
    float lo = 0, hi = 0;
    const auto vertices = LodRenderer::buildColumns(grid, 8, textures(), lo, hi);
    // Three runs in every row: the sea, the one sea cell at the foot of the step (the land beside it rises above, so
    // it is shaded: LodRenderer's lightOf), and the land. The wall of the step (one quad: the higher side makes it,
    // along the whole column); the edge walls: west and east one each, north and south one for each half (the two
    // halves differ).
    CHECK(quadsOf(vertices) == static_cast<std::size_t>(3 * kCells + 1 + 1 + 1 + 2 + 2));
    CHECK(hi == 80.0f);
    CHECK(lo == 63.0f - 20.0f);
    // The step's wall is as tall as the step: some vertex of it is at 63 and some at 80, and it is x = kCells / 2 (cells) wide in no way: its two x are equal.
    bool found = false;
    for (std::size_t q = 0; q + 3 < vertices.size(); q += 4) {
        const bool sameX = vertices[q].x == vertices[q + 1].x && vertices[q].x == vertices[q + 2].x && vertices[q].x == vertices[q + 3].x;
        if (sameX && vertices[q].x == kCells / 2 && vertices[q].y == 63 && vertices[q + 1].y == 80 && vertices[q + 2].z - vertices[q].z == kCells) found = true;
    }
    CHECK(found);
}

void testShadesAndColours() {
    const LodGrid grid = makeGrid([](int i, int) { return i < kCells / 2 ? land(70, 200, 100, 50) : land(70, 200, 100, 50); });
    float lo = 0, hi = 0;
    const auto vertices = LodRenderer::buildColumns(grid, 4, textures(), lo, hi);
    // The tops have the tint of the ground as it is (the picture of the stone); the walls (here only the edge ones) are the stone picture, untinted, shaded like a block's sides (0.6
    // east and west, 0.8 north and south), and each says which way it looks.
    int tops = 0, eastWest = 0, northSouth = 0;
    for (std::size_t q = 0; q + 3 < vertices.size(); q += 4) {
        const auto& v = vertices[q];
        CHECK(v.layer == 4);
        for (std::size_t k = 0; k < 4; ++k) {
            CHECK(((vertices[q + k].face >> LodRenderer::kCornerShift) & LodRenderer::kCornerMask) == static_cast<int>(k));  // each corner says which it is (the shader grows quads by it)
            CHECK(((vertices[q + k].face >> LodRenderer::kAoShift) & 3u) == 3u);  // column surfaces are open at every corner; avoid full voxel AO on every LOD face
            CHECK(vertices[q + k].sky == 255 && vertices[q + k].block == 0);       // predicted columns use open-sky light in the chunk lightmap
        }
        if (v.y == vertices[q + 1].y && v.y == vertices[q + 2].y) {
            ++tops;
            CHECK(v.r == 200 && v.g == 100 && v.b == 50);
            CHECK((v.face & LodRenderer::kFaceMask) == LodRenderer::kFaceTop);
        } else if (v.x == vertices[q + 1].x && v.x == vertices[q + 2].x) {
            ++eastWest;
            CHECK(v.r == 153 && v.g == 153 && v.b == 153);
            CHECK((v.face & LodRenderer::kFaceMask) == LodRenderer::kFaceWest || (v.face & LodRenderer::kFaceMask) == LodRenderer::kFaceEast);
        } else {
            ++northSouth;
            CHECK(v.r == 204 && v.g == 204 && v.b == 204);
            CHECK((v.face & LodRenderer::kFaceMask) == LodRenderer::kFaceNorth || (v.face & LodRenderer::kFaceMask) == LodRenderer::kFaceSouth);
        }
    }
    CHECK(tops == kCells);
    CHECK(eastWest == 2);
    CHECK(northSouth == 2);
}

void testWorstCaseFitsTheIndexList() {
    // Every cell a different height and colour: no merging at all. A tile may be this many quads at the most (the shared index list covers it).
    const LodGrid grid = makeGrid([](int i, int j) { return land(60 + ((i * 7 + j * 13) % 40), static_cast<std::uint8_t>(i * 5 + j), static_cast<std::uint8_t>(j * 5 + i), 90); });
    float lo = 0, hi = 0;
    const auto vertices = LodRenderer::buildColumns(grid, 2, textures(), lo, hi);
    CHECK(quadsOf(vertices) <= static_cast<std::size_t>(kCells * kCells * LodRenderer::kMaxQuadsPerCell));
    CHECK(quadsOf(vertices) >= static_cast<std::size_t>(kCells * kCells));  // at least a top for every cell
}

// The walls of a step that stand at x = kCells / 2: each as (low y, high y, colour), found among the quads of a tile.
struct WallBand {
    int low, high;
    int r, g, b;
    int layer;
};
std::vector<WallBand> wallBandsAtMiddle(const std::vector<LodRenderer::Vertex>& v) {
    std::vector<WallBand> out;
    for (std::size_t q = 0; q + 3 < v.size(); q += 4) {
        const bool sameX = v[q].x == v[q + 1].x && v[q].x == v[q + 2].x && v[q].x == v[q + 3].x;
        if (!sameX || v[q].x != kCells / 2 || v[q + 2].z - v[q].z != kCells) continue;
        out.push_back({std::min(v[q].y, v[q + 1].y), std::max(v[q].y, v[q + 1].y), v[q].r, v[q].g, v[q].b, v[q].layer});
    }
    std::sort(out.begin(), out.end(), [](const WallBand& a, const WallBand& b) { return a.high > b.high; });
    return out;
}

void testGroundLayersOnACliff() {
    // Low rock in the west, grass 20 blocks higher in the east: the cliff between them shows the grass's topmost block (the picture of a grass block's side), three blocks of earth under
    // it, and then stone down to the foot of the cliff, each a quad of its own with its own picture (east and west walls are shaded 0.6, and nothing tints these pictures).
    const LodGrid grid = makeGrid([](int i, int) {
        if (i < kCells / 2) return land(60, 120, 120, 120);
        LodColumn c = land(80, 100, 150, 60);
        c.ground = falcon::worldgen::LodGround::Grass;
        return c;
    });
    float lo = 0, hi = 0;
    const auto bands = wallBandsAtMiddle(LodRenderer::buildColumns(grid, 8, textures(), lo, hi));
    CHECK(bands.size() == 3);
    if (bands.size() == 3) {
        CHECK(bands[0].high == 80 && bands[0].low == 79 && bands[0].layer == 2);  // the topmost block: a grass block's side
        CHECK(bands[1].high == 79 && bands[1].low == 76 && bands[1].layer == 3);  // earth
        CHECK(bands[2].high == 76 && bands[2].low == 60 && bands[2].layer == 4);  // stone
        for (const WallBand& b : bands) CHECK(b.r == 153 && b.g == 153 && b.b == 153);
    }
}

void testCanopyStandsOnTheGround() {
    // A forest cell is as high as its trees; the leaves are the first band of its wall (the leaf picture of its kind, in the tint of the foliage), the ground's own bands under them.
    const LodGrid grid = makeGrid([](int i, int) {
        if (i < kCells / 2) return land(60, 120, 120, 120);
        LodColumn c = land(80, 40, 90, 20);
        c.ground = falcon::worldgen::LodGround::Grass;
        c.tree = 3;    // spruce
        c.canopy = 5;  // the ground is at 75
        return c;
    });
    float lo = 0, hi = 0;
    const auto bands = wallBandsAtMiddle(LodRenderer::buildColumns(grid, 2, textures(), lo, hi));
    // The crown's side is its leaves over the tree's trunk near the loaded chunks (a picture of wood under the leaves, so that the tree of a forest's edge is a tree and not a leafy pillar).
    CHECK(bands.size() == 5);
    if (bands.size() == 5) {
        CHECK(bands[0].high == 80 && bands[0].low == 76 && bands[0].layer == 23 && bands[0].r == 24 && bands[0].g == 54 && bands[0].b == 12);  // the leaves, tinted (x 0.6)
        CHECK(bands[1].high == 76 && bands[1].low == 75 && bands[1].layer == 16);                                                              // the trunk's wood (the crown's lowest block)
        CHECK(bands[2].high == 75 && bands[2].low == 74 && bands[2].layer == 2);                                                               // the topmost block of the ground
        CHECK(bands[3].high == 74 && bands[3].low == 71 && bands[3].layer == 3);                                                               // earth
        CHECK(bands[4].high == 71 && bands[4].low == 60 && bands[4].layer == 4);                                                               // stone
    }
    // Past the near range the trunk stripe is left out: only the canopy and the ground bands remain.
    const auto farBands = wallBandsAtMiddle(LodRenderer::buildColumns(grid, 8, textures(), lo, hi));
    CHECK(farBands.size() == 4);
    if (farBands.size() == 4) CHECK(farBands[0].layer == 23 && farBands[1].layer == 2);
}

void testDeepslateUnderZero() {
    // A cliff that reaches under y 4 (the edge walls hang that far): stone down to there, deepslate under it.
    const LodGrid grid = makeGrid([](int, int) {
        LodColumn c = land(30, 100, 150, 60);
        c.ground = falcon::worldgen::LodGround::Grass;
        return c;
    });
    float lo = 0, hi = 0;
    const auto vertices = LodRenderer::buildColumns(grid, 128, textures(), lo, hi);  // a wide cell: the apron is capped at 48 blocks
    bool deepslateBelowFour = false, stoneAboveFour = false;
    for (std::size_t q = 0; q + 3 < vertices.size(); q += 4) {
        const int low = std::min(vertices[q].y, vertices[q + 1].y), high = std::max(vertices[q].y, vertices[q + 1].y);
        if (vertices[q].layer == 5 && high == 4) deepslateBelowFour = true;
        if (vertices[q].layer == 4 && low == 4) stoneAboveFour = true;
    }
    CHECK(deepslateBelowFour);
    CHECK(stoneAboveFour);
}

void testTopPictures() {
    // What a top is drawn with: a grass block's top (tinted by the biome), leaves where there are trees, the sea (or ice on a frozen one), sand.
    const LodGrid grid = makeGrid([](int i, int j) {
        LodColumn c = land(70, 90, 180, 50);
        c.ground = falcon::worldgen::LodGround::Grass;
        if (j == 0 && i >= 0) c.ground = falcon::worldgen::LodGround::Sand, c.r = c.g = c.b = 255;
        if (j == 1) c.tree = 7, c.canopy = 4;
        if (j == 2) c = sea();
        if (j == 3) c = sea(), c.ice = true;
        return c;
    });
    float lo = 0, hi = 0;
    const auto vertices = LodRenderer::buildColumns(grid, 8, textures(), lo, hi);
    int sand = 0, leaves = 0, water = 0, ice = 0, grass = 0;
    for (std::size_t q = 0; q + 3 < vertices.size(); q += 4) {
        if ((vertices[q].face & LodRenderer::kFaceMask) != LodRenderer::kFaceTop) continue;
        switch (vertices[q].layer) {
            case 6: ++sand; break;
            case 27: ++leaves; break;
            case 14: ++water; break;
            case 15: ++ice; break;
            case 1: ++grass; break;
            default: break;
        }
    }
    CHECK(sand == 1 && leaves == 1 && water == 1 && ice == 1 && grass == kCells - 4);  // (a row of the tile each; the others are grass)
}

// The real-to-predicted hand-over: a predicted column next to a real island is pulled part of the way toward it, and
// the real columns keep almost all of their exact height.
void testHybridBlend() {
    LodGrid grid = makeGrid([](int, int) { return land(70); });
    for (int j = 14; j <= 17; ++j) {
        for (int i = 14; i <= 17; ++i) grid.at(i, j).real = true, grid.at(i, j).height = 80;
    }
    LodRenderer::blendHybrid(grid);
    CHECK(grid.at(0, 0).height == 70);    // far from the island, untouched
    CHECK(grid.at(16, 16).height >= 78);  // the real centre keeps its exact height (a little of it is given at the edge)
    CHECK(grid.at(19, 16).height > 70);   // a predicted column next to it has moved toward 80
    CHECK(grid.at(19, 16).height < 80);
    CHECK(grid.at(19, 16).height > grid.at(22, 16).height);  // the pull fades with distance
}

// A real column carries the real picture and side of its block, and a real sea its own surface height (not the flat
// predicted sea level). The predicted path is unchanged (testFlatSea still expects kSeaLevel).
void testRealColumnPictures() {
    const LodGrid grid = makeGrid([](int, int) {
        LodColumn c = land(70);
        c.real = true;
        c.water = true;
        c.height = 70;
        c.floor = 40;
        c.topLayer = 42;
        c.sideLayer = 43;
        c.shade = 128;
        return c;
    });
    float lo = 0, hi = 0;
    const auto vertices = LodRenderer::buildColumns(grid, 8, textures(), lo, hi);
    int tops = 0, sides = 0;
    for (std::size_t q = 0; q + 3 < vertices.size(); q += 4) {
        const auto& v = vertices[q];
        if ((v.face & LodRenderer::kFaceMask) == LodRenderer::kFaceTop) {
            ++tops;
            CHECK(v.layer == 42);
            CHECK(v.y == 70);
        } else {
            ++sides;
            CHECK(v.layer == 43);
        }
    }
    CHECK(tops == kCells);  // one merged top row a row
    CHECK(sides > 0);
    CHECK(hi == 70.0f);
    CHECK(lo == 70.0f - (2 * 8 + 4));  // the edge walls still hang the usual skirt
}

// Synthetic costs and sizes of the hybrid data: the extractor, the mesher on a worst-case tile, the blend, and the
// records themselves. The full-game numbers need the game's assets and are printed by `falcon_bench_chunks`.
void testHybridCosts() {
    LodGrid grid = makeGrid([](int i, int j) {
        return land(60 + ((i * 7 + j * 13) % 40), static_cast<std::uint8_t>(i * 5 + j), static_cast<std::uint8_t>(j * 5 + i), 90);
    });
    const auto meshStarted = std::chrono::steady_clock::now();
    constexpr int kMeshRuns = 200;
    for (int i = 0; i < kMeshRuns; ++i) {
        float lo = 0, hi = 0;
        (void)LodRenderer::buildColumns(grid, 2, textures(), lo, hi);
    }
    const double meshMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - meshStarted).count() / kMeshRuns;

    for (int j = -1; j <= kCells + 1; ++j) {
        for (int i = -1; i <= kCells + 1; ++i) {
            if (((i + j) & 1) == 0) continue;
            grid.at(i, j).real = true;
            grid.at(i, j).topLayer = 1;
            grid.at(i, j).sideLayer = 2;
        }
    }
    const auto blendStarted = std::chrono::steady_clock::now();
    constexpr int kBlendRuns = 1000;
    for (int i = 0; i < kBlendRuns; ++i) LodRenderer::blendHybrid(grid);
    const double blendUs = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - blendStarted).count() / kBlendRuns;

    std::printf("hybrid costs: mesh %.3f ms/tile (worst-case 32x32 cells), blend %.2f us/tile\n", meshMs, blendUs);
    std::printf("hybrid sizes: LodColumn %zu B, real column %zu B, chunk summary %zu B, vertex %zu B, grid %zu B\n", sizeof(LodColumn),
                sizeof(falcon::worldgen::LodRealColumn), sizeof(falcon::worldgen::LodChunkSummary), sizeof(LodRenderer::Vertex),
                sizeof(LodGrid) + grid.columns.size() * sizeof(LodColumn));
}

void setBlockIn(falcon::Chunk& chunk, int x, int y, int z, falcon::Block block) {
    const auto sy = static_cast<std::size_t>(falcon::sectionOf(y));
    falcon::SectionBuilder builder;
    builder.load(chunk.sections[sy]);
    builder.set(x, (y - falcon::kMinY) & 15, z, block);
    chunk.sections[sy] = builder.build();
}

// A real column's wall comes from its own runs (LodBand): the picture of each block that is really there, at the depth
// it really has, instead of the family's guessed layering. The column below is three blocks of a picture no kind knows
// (layer 40: a spike's packed ice) over stone, and the wall of the step must show exactly that.
void testRealWallBands() {
    LodColumn icy = land(70);
    icy.real = true;
    icy.bandCount = 2;
    icy.bands[0] = {40, 3};                                          // the top block and the two under it
    icy.bands[1] = {4, falcon::worldgen::kLodRealBandToTheBottom};   // stone, all the way down
    const LodGrid grid = makeGrid([icy](int i, int) { return i < 10 ? icy : land(60); });
    float lo = 0, hi = 0;
    const auto vertices = LodRenderer::buildColumns(grid, 8, textures(), lo, hi);
    int runQuads = 0, stoneToTheStep = 0, familyQuads = 0;
    for (std::size_t q = 0; q + 3 < vertices.size(); q += 4) {
        if ((vertices[q].face & LodRenderer::kFaceMask) == LodRenderer::kFaceTop) continue;
        int low = vertices[q].y, high = vertices[q].y;
        for (std::size_t k = 1; k < 4; ++k) {
            low = std::min<int>(low, vertices[q + k].y);
            high = std::max<int>(high, vertices[q + k].y);
        }
        if (vertices[q].layer == 40) {  // the run's own picture, three blocks of it and no more
            ++runQuads;
            CHECK(high == 70 && low == 67);
        } else if (vertices[q].layer == 4 && high == 67 && low == 60) {
            ++stoneToTheStep;  // below the sample: stone down to the lower column's top
        }
        if (vertices[q].layer == 2 || vertices[q].layer == 3) ++familyQuads;  // the family's grass side and earth: gone
    }
    CHECK(runQuads >= 1);
    CHECK(stoneToTheStep >= 1);
    CHECK(familyQuads == 0);
}

// A gap in a real column's runs is a hole in its wall: a block floating over the ground is drawn floating, not as a
// pillar down to the ground (Stage 3: the runs' air is part of the geometry).
void testRealWallGap() {
    LodColumn floating = land(70);
    floating.real = true;
    floating.bandCount = 3;
    floating.bands[0] = {40, 1};                                          // the block itself
    floating.bands[1] = {0, 4};                                           // four blocks of air under it
    floating.bands[2] = {4, falcon::worldgen::kLodRealBandToTheBottom};   // stone, all the way down
    const LodGrid grid = makeGrid([floating](int i, int) { return i < 10 ? floating : land(60); });
    float lo = 0, hi = 0;
    const auto vertices = LodRenderer::buildColumns(grid, 8, textures(), lo, hi);
    int blockQuads = 0, gapQuads = 0, belowQuads = 0;
    for (std::size_t q = 0; q + 3 < vertices.size(); q += 4) {
        if ((vertices[q].face & LodRenderer::kFaceMask) == LodRenderer::kFaceTop) continue;
        int low = vertices[q].y, high = vertices[q].y;
        for (std::size_t k = 1; k < 4; ++k) {
            low = std::min<int>(low, vertices[q + k].y);
            high = std::max<int>(high, vertices[q + k].y);
        }
        if (high <= 65) ++belowQuads;  // the ground under the gap, up to the lower column's top
        else if (low >= 66) ++blockQuads;
        else ++gapQuads;  // a quad crossing the air: there must be none
    }
    CHECK(blockQuads >= 1);  // the floating block, one block tall
    CHECK(belowQuads >= 1);  // the ground below the gap
    CHECK(gapQuads == 0);    // and nothing drawn through the air between them
}

// The summary extractor: a synthetic chunk with grass, a sea column and a tree column, made from the same blocks a real
// chunk holds. Also times the extractor (a synthetic microbenchmark; the real cost is measured with --lod-bench when the
// game's data is available).
void testRealChunkSummary() {
    const auto& registry = falcon::blockRegistry();
    const falcon::Block stone = *registry.find("stone");
    const falcon::Block dirt = *registry.find("dirt");
    const falcon::Block grass = *registry.find("grass_block");
    const falcon::Block water = *registry.find("water");
    const falcon::Block leaves = *registry.find("oak_leaves");
    const falcon::Block log = *registry.find("oak_log");

    falcon::Chunk chunk;
    for (int sy = 0; sy < falcon::kSectionCount; ++sy) {
        falcon::SectionBuilder builder;
        for (int ly = 0; ly < 16; ++ly) {
            const int y = falcon::kMinY + sy * 16 + ly;
            const falcon::Block block = y < 60 ? stone : (y < 64 ? dirt : (y == 64 ? grass : falcon::Block::Air));
            if (block == falcon::Block::Air) continue;
            for (int z = 0; z < 16; ++z) {
                for (int x = 0; x < 16; ++x) builder.set(x, ly, z, block);
            }
        }
        chunk.sections[static_cast<std::size_t>(sy)] = builder.build();
    }
    // x = 1: a sea surface two blocks above the ground.
    setBlockIn(chunk, 1, 63, 0, water);
    setBlockIn(chunk, 1, 64, 0, water);
    // x = 2: a tree (leaves over the trunk), the ground under it at y 64.
    setBlockIn(chunk, 2, 66, 0, leaves);
    setBlockIn(chunk, 2, 67, 0, leaves);
    setBlockIn(chunk, 2, 65, 0, log);
    // x = 3: a spike one block wide and three tall (what an ice spike is, and what a single height cannot hold at all).
    // The stride is one column per cell: at cell 1 (the finest levels) the spike is caught; at cell 8 or 16 a cell is
    // read in its middle, so the spike is seen only where it happens to stand there (see LodRenderer::snapshotReal).
    const falcon::Block ice = *registry.find("ice");
    setBlockIn(chunk, 3, 65, 0, ice);
    setBlockIn(chunk, 3, 66, 0, ice);
    setBlockIn(chunk, 3, 67, 0, ice);
    // x = 4: a block of ice floating five blocks over the ground: the air under it is part of the column (the gap is
    // what makes it float), so the runs carry it and the wall of the cell has a hole there.
    setBlockIn(chunk, 4, 70, 0, ice);

    auto biomes = std::make_shared<falcon::BiomeGrid>();
    biomes->ids.fill(0);
    chunk.biomes = biomes;

    const auto summary = falcon::worldgen::buildLodChunkSummary(chunk, {0, 0}, 7);
    CHECK(summary.version == 7);
    const auto& ground = summary.at(0, 0);
    CHECK(ground.topY == 64);
    CHECK(registry.type(static_cast<falcon::Block>(ground.topBlock)).name == "grass_block");
    CHECK(ground.groundY == 64);
    CHECK((ground.flags & static_cast<unsigned>(falcon::worldgen::LodRealFlag::Water)) == 0);

    // The runs of material down the column (Stage 1: the vertical sample): the blocks the chunk really has, each as
    // its own state, whatever family the LOD knows it by — dirt is drawn as dirt and not as "grass ground with three
    // blocks of earth guessed under it", and a run still going at the depth limit is marked as all the way down.
    CHECK(ground.bandCount >= 3);
    CHECK(registry.type(static_cast<falcon::Block>(ground.bands[0].block)).name == "grass_block");
    CHECK(ground.bands[0].thickness == 1);
    CHECK(registry.type(static_cast<falcon::Block>(ground.bands[1].block)).name == "dirt");
    CHECK(ground.bands[1].thickness == 4);  // y 60..63
    CHECK(registry.type(static_cast<falcon::Block>(ground.bands[2].block)).name == "stone");
    CHECK(ground.bands[2].thickness == falcon::worldgen::kLodRealBandToTheBottom);

    const auto& sea = summary.at(1, 0);
    CHECK(sea.topY == 64);
    CHECK((sea.flags & static_cast<unsigned>(falcon::worldgen::LodRealFlag::Water)) != 0);
    CHECK(sea.groundY == 62);  // the dirt under the water
    CHECK(registry.type(static_cast<falcon::Block>(sea.topBlock)).name == "water");
    CHECK(sea.bandCount >= 2);
    CHECK(registry.type(static_cast<falcon::Block>(sea.bands[0].block)).name == "water");  // the sea's own two blocks
    CHECK(sea.bands[0].thickness == 2);
    CHECK(registry.type(static_cast<falcon::Block>(sea.bands[1].block)).name == "dirt");

    const auto& tree = summary.at(2, 0);
    CHECK(tree.topY == 67);
    CHECK((tree.flags & static_cast<unsigned>(falcon::worldgen::LodRealFlag::Leaves)) != 0);
    CHECK(tree.groundY == 64);
    CHECK(tree.canopy == 3);
    CHECK(registry.type(static_cast<falcon::Block>(tree.topBlock)).name == "oak_leaves");
    CHECK(tree.bandCount >= 4);
    CHECK(registry.type(static_cast<falcon::Block>(tree.bands[0].block)).name == "oak_leaves");
    CHECK(tree.bands[0].thickness == 2);  // y 66 and 67
    CHECK(registry.type(static_cast<falcon::Block>(tree.bands[1].block)).name == "oak_log");  // the trunk, at its own depth
    CHECK(tree.bands[1].thickness == 1);
    CHECK(registry.type(static_cast<falcon::Block>(tree.bands[2].block)).name == "grass_block");

    // The spike: three blocks of ice over the grass, kept as their own block and their own thickness — the feature a
    // one-height column used to erase.
    const auto& spike = summary.at(3, 0);
    CHECK(spike.topY == 67);
    CHECK(spike.bandCount >= 2);
    CHECK(registry.type(static_cast<falcon::Block>(spike.bands[0].block)).name == "ice");
    CHECK(spike.bands[0].thickness == 3);
    CHECK(registry.type(static_cast<falcon::Block>(spike.bands[1].block)).name == "grass_block");

    // The floating block: ice, then the air that holds it up, then the ground. The gap is kept as a run of its own
    // (block 0), so a wall built from these runs has a hole where the chunk has one.
    const auto& floating = summary.at(4, 0);
    CHECK(floating.topY == 70);
    CHECK(floating.bandCount >= 3);
    CHECK(registry.type(static_cast<falcon::Block>(floating.bands[0].block)).name == "ice");
    CHECK(floating.bands[0].thickness == 1);
    CHECK(floating.bands[1].block == 0);  // the gap: y 65 .. 69
    CHECK(floating.bands[1].thickness == 5);
    CHECK(registry.type(static_cast<falcon::Block>(floating.bands[2].block)).name == "grass_block");

    const auto started = std::chrono::steady_clock::now();
    constexpr int kRuns = 50;
    for (int i = 0; i < kRuns; ++i) (void)falcon::worldgen::buildLodChunkSummary(chunk, {0, 0}, static_cast<std::uint32_t>(i));
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count() / kRuns;
    std::printf("real chunk summary: %.3f ms/chunk (synthetic, one core)\n", ms);
}

// How the run walk may end, and what the last run is then drawn as. Only a run still going at the depth limit is the
// material the wall stands in (the mesher draws it to the bottom). A walk that ran out of its 6 runs stopped in the
// middle of the profile — the run it stopped on (an ore, a thin layer) says nothing about 30 blocks lower — and a walk
// that ended in a gap knows that gap's height; both keep the thickness they measured and the mesher's stone/deepslate
// rule fills below them. Marking those with kLodRealBandToTheBottom is what put 58-block holes in cliff faces.
void testBandEnding() {
    const auto& registry = falcon::blockRegistry();
    const falcon::Block stone = *registry.find("stone");
    const falcon::Block dirt = *registry.find("dirt");
    const falcon::Block grass = *registry.find("grass_block");
    const falcon::Block ice = *registry.find("ice");

    falcon::Chunk chunk;
    for (int sy = 0; sy < falcon::kSectionCount; ++sy) {
        falcon::SectionBuilder builder;
        for (int ly = 0; ly < 16; ++ly) {
            const int y = falcon::kMinY + sy * 16 + ly;
            const falcon::Block block = y < 60 ? stone : (y < 64 ? dirt : (y == 64 ? grass : falcon::Block::Air));
            if (block == falcon::Block::Air) continue;
            for (int z = 0; z < 16; ++z) {
                for (int x = 0; x < 16; ++x) builder.set(x, ly, z, block);
            }
        }
        chunk.sections[static_cast<std::size_t>(sy)] = builder.build();
    }
    // x = 5: a cave that fills the whole sample (air from y 25 to 63 under the grass): the walk reaches the depth
    // limit inside the gap, so the last run is air and keeps the 39 blocks the sample saw.
    for (int y = 25; y <= 63; ++y) setBlockIn(chunk, 5, y, 0, falcon::Block::Air);
    // x = 6: six different blocks in six blocks (grass, dirt, stone, ice, dirt, stone): the walk runs out of runs at y 59,
    // so the last run (stone, one block) keeps its one block.
    setBlockIn(chunk, 6, 62, 0, stone);
    setBlockIn(chunk, 6, 61, 0, ice);

    auto biomes = std::make_shared<falcon::BiomeGrid>();
    biomes->ids.fill(0);
    chunk.biomes = biomes;

    const auto summary = falcon::worldgen::buildLodChunkSummary(chunk, {0, 0}, 11);
    const auto& cave = summary.at(5, 0);
    CHECK(cave.topY == 64);
    CHECK(cave.bandCount == 2);
    CHECK(cave.bands[0].thickness == 1);  // the grass block
    CHECK(cave.bands[1].block == 0);      // the gap: y 25 .. 63
    CHECK(cave.bands[1].thickness == 39);

    const auto& many = summary.at(6, 0);
    CHECK(many.topY == 64);
    CHECK(many.bandCount == falcon::worldgen::kLodRealBands);
    CHECK(many.bands[falcon::worldgen::kLodRealBands - 1].block != 0);
    CHECK(many.bands[falcon::worldgen::kLodRealBands - 1].thickness == 1);  // y 59: not drawn to the bottom
}

// The LOD folder (world/lod_store.hpp): a summary written is a summary read, byte for byte, and a region keeps its older
// chunks when a newer one is written next to them (the merge that makes an edit update one chunk of a region, not wipe the
// rest). The whole point of the store is that nothing changes in the picture, so this test compares the structs, not a look.
void testLodStore() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "falcon-lod-store-test";
    std::error_code ec;
    fs::remove_all(root, ec);
    falcon::world::LodStore store;
    std::string error;
    CHECK(store.open(root, true, error));
    CHECK(store.writable());
    const auto make = [](int cx, int cz, std::uint8_t fill) {
        auto summary = std::make_shared<falcon::worldgen::LodChunkSummary>();
        summary->pos = {cx, cz};
        summary->version = 3;
        for (std::size_t i = 0; i < summary->columns.size(); ++i) {
            summary->columns[i].topY = static_cast<std::int16_t>(64 + (i % 7));
            summary->columns[i].topBlock = static_cast<std::uint16_t>(fill + (i % 5));
            summary->columns[i].bandCount = 1;
            summary->columns[i].bands[0] = {static_cast<std::uint16_t>(fill), 7, static_cast<std::uint8_t>(1 + (i % 3))};
        }
        return summary;
    };
    // Three chunks of the same region, and one of the next, written one at a time (each a whole-region rewrite on disk).
    for (const auto& [cx, cz, fill] : {std::array<int, 3>{0, 0, 10}, {1, 0, 20}, {0, 1, 30}}) {
        store.write({cx, cz}, make(cx, cz, static_cast<std::uint8_t>(fill)));
        if (auto region = store.takeRegion()) CHECK(falcon::world::LodStore::writeRegionFile(*region));
    }
    store.write({16, 0}, make(16, 0, 40));
    if (auto region = store.takeRegion()) CHECK(falcon::world::LodStore::writeRegionFile(*region));
    store.close();

    // A new store on the same folder: what is on disk comes back exactly.
    falcon::world::LodStore reopened;
    CHECK(reopened.open(root, false, error));
    for (const auto& [cx, cz, fill] : {std::array<int, 3>{0, 0, 10}, {1, 0, 20}, {0, 1, 30}, {16, 0, 40}}) {
        const auto got = reopened.read({cx, cz});
        CHECK(got != nullptr);
        if (got) {
            CHECK(got->pos.x == cx && got->pos.z == cz);
            CHECK(got->version == 3);
            const auto want = make(cx, cz, static_cast<std::uint8_t>(fill));
            CHECK(std::memcmp(got->columns.data(), want->columns.data(), sizeof(want->columns)) == 0);
        }
    }
    // The region as a whole (one read), which is how the fill takes it.
    bool hadFile = false;
    const auto region = reopened.readRegionOf({0, 0}, hadFile);
    CHECK(hadFile);
    CHECK(region.size() == 3);
    CHECK(reopened.read({2, 0}) == nullptr);  // a chunk of the region that was never written
    reopened.close();

    // A write next to what is already there keeps both (the seed-from-file path), and a newer version wins.
    falcon::world::LodStore third;
    CHECK(third.open(root, true, error));
    third.write({2, 0}, make(2, 0, 50));
    if (auto merged = third.takeRegion()) CHECK(falcon::world::LodStore::writeRegionFile(*merged));
    third.close();
    falcon::world::LodStore fourth;
    CHECK(fourth.open(root, false, error));
    CHECK(fourth.read({0, 0}) != nullptr);  // the region's older chunks survived the rewrite
    CHECK(fourth.read({16, 0}) != nullptr);  // and the other region was not touched
    CHECK(fourth.read({2, 0}) != nullptr);
    fourth.close();
    fs::remove_all(root, ec);
}

// The voxel mesher carries the real column's sky/block levels into every vertex (level x 17, the normalised byte
// attribute the light map samples with); predicted columns carry open sky.
void testVertexLights() {
    const LodGrid grid = makeGrid([](int i, int) {
        LodColumn c = land(70);
        if (i < 12) {
            c.real = true;
            c.sky = 8;
            c.block = 12;
        }
        return c;
    });
    float lo = 0, hi = 0;
    const auto vertices = LodRenderer::buildVoxels(grid, 8, textures(), lo, hi);
    int real = 0, predicted = 0;
    for (const auto& v : vertices) {
        if (v.sky == 136 && v.block == 204) ++real;
        else if (v.sky == 255 && v.block == 0) ++predicted;
    }
    CHECK(real > 0);
    CHECK(predicted > 0);
}

}  // namespace

int main() {
    std::printf("lod tests\n");
    // A registry with a leaf block (makeMinimal has none), so the summary extractor's tree path is tested too.
    std::vector<falcon::ExtraBlock> extra{{"oak_leaves", 0.0f, 0.0f, 0, false, true, "grass", {}}};
    falcon::installBlockRegistry(falcon::BlockRegistry::extended(*falcon::BlockRegistry::makeMinimal(), extra));
    testFlatSea();
    testStepInTheGround();
    testShadesAndColours();
    testWorstCaseFitsTheIndexList();
    testGroundLayersOnACliff();
    testCanopyStandsOnTheGround();
    testDeepslateUnderZero();
    testTopPictures();
    testHybridBlend();
    testRealColumnPictures();
    testRealWallBands();
    testRealWallGap();
    testRealChunkSummary();
    testBandEnding();
    testLodStore();
    testHybridCosts();
    testVertexLights();
    if (g_failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("all lod tests passed\n");
    return 0;
}
