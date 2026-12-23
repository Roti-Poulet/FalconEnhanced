#pragma once

// Levels of detail for the terrain beyond the chunks that are really loaded: the ground only, from the seed's noise (worldgen/lod_surface.hpp), drawn the way Distant Horizons and
// Voxy draw it: every cell of a tile is a column like a block, with a flat top and a wall where the next cell is lower, and every face is drawn with the texture of the block it is
// (grass, earth, stone, leaves ...), tiled once a block, tinted by the biome, shaded by its direction and lit with the game's own light map, so it blends into the chunks; the wall is
// banded like the ground it shows (grass, earth, stone, deepslate). Coarser the further away it is, in five types of cell (1, 2, 4, 8 and 16 blocks, then still coarser only for a far
// radius), the textures mip-mapped down to their average where a block is smaller than a pixel.
//
// The world is cut into tiles of 32 x 32 cells. A tile of level L has cells of cmin * 2^L blocks, so the tiles of the next level are twice as wide, and which level a place gets
// is decided by a quadtree: a tile is split into its four halves while its cells would look too coarse from the camera (a cell of more than k times its distance), so the
// detail falls off smoothly out to the LOD radius. Tiles are made by the world's worker threads in three circles: a coarse stand-in fills the gap at once, then the
// near circle is made from the exact heights, the middle from a sparse corrected surface and the far end from the interpolated preliminary surface; kept while they
// might be needed again, and drawn in a pass of their own: its own near and far plane, so that the depth buffer stays precise to 130 000 blocks,
// and then the depth is cleared and the real chunks are drawn over it.

#include "falcon/gfx/gl.hpp"
#include "falcon/gfx/shader.hpp"
#include "falcon/render/block_models.hpp"
#include "falcon/render/camera.hpp"
#include "falcon/util/priority_pool.hpp"
#include "falcon/worldgen/lod_surface.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace falcon {

inline constexpr int kLodMinChunks = 64;
// The whole world, from its middle to its edge (the world border is 29 999 984 blocks across: 1 874 999 chunks from the middle).
inline constexpr int kLodMaxChunks = 1875000;
// The most levels of detail: a level doubles the cell, so the coarsest cells are 16 777 216 blocks across and the whole world is a few dozen tiles.
inline constexpr int kLodMaxLevels = 24;
// "LOD View Strength": how fine the cells are, and so what the LODs cost.
inline constexpr int kLodDetailLow = 0, kLodDetailMedium = 1, kLodDetailFull = 2;

struct LodSettings {
    bool enabled = false;
    int radiusChunks = 128;  // how far out LODs reach, in chunks (kLodMinChunks .. kLodMaxChunks)
    int detail = kLodDetailMedium;
    // "Real Terrain Distance" (GameOptions::lodRealRadius): the chunks out from the player whose LOD columns come from the
    // real generator. The world renderer makes those chunks (the LOD fill pass), keeps their summaries, drops the chunks.
    int realRadiusChunks = 32;
    bool operator==(const LodSettings&) const = default;
};

struct LodStats {
    int tilesDrawn = 0;
    int tilesLoaded = 0;    // on the GPU
    int tilesBuilding = 0;  // asked for, not back yet
    long trianglesDrawn = 0;
    int levels = 0;         // how many levels of detail the view uses
    double megabytes = 0.0; // video memory the tiles take
    // Hybrid real-data diagnostics (worldgen/lod_real.hpp, LodRenderer::submitRealChunk).
    int detailCellMin = 0;      // the finest cell, in blocks (1 for Medium/Full, 8 for Low); 2 was the old default bug
    int realSummaries = 0;      // summaries in LodRenderer's store
    int realTilesDrawn = 0;     // drawn tiles with at least one real column
    int fullRealTilesDrawn = 0; // ... whose every column is real
    int partialRealTilesDrawn = 0;  // ... with real and predicted columns
    int predictedTilesDrawn = 0;    // drawn tiles with no real column
    long realColumnsDrawn = 0, totalColumnsDrawn = 0;  // columns of the drawn real/hybrid tiles
    long realVerticesDrawn = 0, predictedVerticesDrawn = 0;  // vertices of those tiles
    // What the LODs cost: the main thread's own time in update() (which tiles to ask for, and the uploads) and in render() (the draw calls) last frame, and the
    // average time one worker spent on one job (a job is a band of a tile's rows: several make one tile at once).
    double updateMs = 0.0, drawMs = 0.0, jobMs = 0.0;
    long jobCount = 0;
    int workers = 0;  // how many threads the pool gives the LODs just now
};

// The layers of the block texture array (BlockModels) that LODs are drawn with.
struct LodTextures {
    std::uint16_t grassTop = 0, grassSide = 0, dirt = 0, stone = 0, deepslate = 0, sand = 0, sandstone = 0, snow = 0, snowSide = 0, terracotta = 0, mycelium = 0, myceliumSide = 0,
                  gravel = 0, water = 0, ice = 0, lava = 0, log = 0;
    // The Nether's and the End's predicted ground (the real columns carry their own pictures).
    std::uint16_t netherrack = 0, soulSand = 0, basalt = 0, basaltSide = 0, blackstone = 0, crimsonNylium = 0, crimsonNyliumSide = 0, warpedNylium = 0, warpedNyliumSide = 0,
                  endStone = 0, bamboo = 0;
    std::array<std::uint16_t, 8> leaves{};  // by LodTrees::kind (0 is not used)
    bool operator==(const LodTextures&) const = default;
};

class LodRenderer {
public:
    // `trees`: what each biome grows, by biome id (Decorator::treeFacts), so that forests are drawn; `seed`: the world's, which scatters the far crowns. (The chunks' own
    // trees are the game's placed features; the far crowns are this client's approximation of them, not their positions.)
    // `models` has the pictures (and the colour maps) the faces are drawn with.
    LodRenderer(std::shared_ptr<const worldgen::OverworldGenerator> generator, std::vector<worldgen::LodTrees> trees, std::int64_t seed, PriorityPool& pool, BlockModels& models);
    ~LodRenderer();
    LodRenderer(const LodRenderer&) = delete;
    LodRenderer& operator=(const LodRenderer&) = delete;

    // A change of strength makes every tile again; a change of radius only changes which ones are wanted.
    void setSettings(const LodSettings& settings);
    [[nodiscard]] const LodSettings& settings() const { return settings_; }

    // The fog of the world while LODs are on: start and end (blocks). The real chunks are not fogged at their own edge, the fog is for the far end of the LODs.
    [[nodiscard]] static std::pair<float, float> fogRange(int radiusChunks, int nearChunks);

    // Main thread, every frame: decides which tiles are wanted round the camera, asks for the ones that are missing, and puts finished ones on the GPU for at most
    // `uploadBudgetMs`. `nearChunks` is the radius (chunks) of the real world, which the LODs do not draw over.
    void update(double camX, double camZ, int nearChunks, double uploadBudgetMs);
    // Draws the LODs (the framebuffer's depth is left with them in it: the caller clears it before drawing the chunks). `view` is the camera's view matrix (rotation; the
    // world is drawn relative to the camera), the camera's place is in blocks. `lightmapTexture` is the world's light map (sky light across, block light down): LODs are lit with its
    // brightest sky, so they follow the time of day like the chunks. The pictures must have been uploaded (BlockModels::uploadPending).
    // The chunks are drawn where the LODs are not: the chunk (holeChunkX, holeChunkZ) and every chunk whose distance from it, in chunks, squared, is at most `holeRadius2` (a circle of chunks, like
    // the chunks that are drawn) are cut out of the LODs, cell by cell, whatever the tiles that hold them look like (a tile is 32 blocks or more across and does not follow a circle; without the cut
    // a LOD under a chunk shows through its translucent water). The caller makes the circle only as wide as the chunks that are really there: a chunk that is still being made must not be a hole.
    // -1: no cut.
    void render(const Matrix4f& view, float fovDegrees, float aspect, double camX, double camY, double camZ, int nearChunks, const std::array<float, 3>& fogColor,
                const std::array<float, 2>& envFog, gl::GLuint lightmapTexture, int fogNearChunks = -1, int holeChunkX = 0, int holeChunkZ = 0, int holeRadius2 = -1);

    [[nodiscard]] LodStats stats() const { return stats_; }

    // ---- real chunk summaries (worldgen/lod_real.hpp) ---------------------------------------------------------------------------------------------------------
    // The hybrid LODs draw the chunks that really exist as their exact surface: a chunk's summary (made by a worker
    // with the chunk it just generated) replaces the predicted columns of the tiles over it. The store is immutable
    // and thread-safe; a tile made from an older summary is dropped, not drawn over a newer one. `version` must grow
    // when a chunk is edited or relit.
    void submitRealChunk(ChunkPos pos, worldgen::LodSummaryPtr summary);
    void removeRealChunk(ChunkPos pos);
    void clearRealChunks();
    // Is a summary of this chunk already in the store? (The fill pass asks, so it does not generate a chunk twice.)
    [[nodiscard]] bool hasRealChunk(ChunkPos pos) const;

    // ---- measuring -------------------------------------------------------------------------------------------------------------------------------------------
    // What making every tile the quadtree wants for a radius costs, with no frame, no queue and no GPU: every tile's columns are read (the mode its distance gives it)
    // and its quads made, split over `threads` threads (1: what one core costs on its own). --lod-bench runs this, to compare one build of the LODs with another.
    struct Bench {
        double seconds = 0.0;
        double readSeconds = 0.0, meshSeconds = 0.0;  // the columns read (noise and biome) and the quads made of them
        double byMode[3] = {0.0, 0.0, 0.0};           // the read time of the exact, the corrected and the interpolated tiles, and how many columns of each
        long columnsByMode[3] = {0, 0, 0};
        long tiles = 0, columns = 0, vertices = 0;
    };
    Bench bench(double camX, double camZ, int nearChunks, int radiusChunks, int detail, int threads);

    // A tile is 32 x 32 cells.
    static constexpr int kCells = 32;
    // The chunks a tile that reads real columns can touch: its own span plus a one-cell ring. A level-0 tile is 2 x 2
    // chunks (4 x 4 with the ring), a level-3 one 16 x 16 (18 x 18), so the list is gathered per tile (kMaxRealSnapshotSide
    // caps it) instead of a fixed 6 x 6; the coarsest tiles, whose cells are wider than a chunk, stay predicted.
    static constexpr int kMaxRealSnapshotSide = 18;
    // The widest cell (in blocks) whose tile still reads real columns: 16 a cell, so a level-3 tile at Medium (a
    // 512-block tile three levels out) is the last one that does. Beyond it a cell is wider than a chunk, and one
    // column of one chunk would stand for ground that four chunks share.
    static constexpr int kMaxRealCell = 16;
    // The most real summaries kept (a summary is ~14 KB, so this is ~83 MB): a chunk the player has been to is the only
    // accurate LOD data there is, so they outlive the chunk's time in the level, and what is furthest from the camera
    // goes first. See LodRenderer::trimRealChunks. Raised for "Real Terrain Distance": a 64-chunk ring is 12 800 summaries
    // (~177 MB), and anything let go here is on disk, so it comes back as a file read rather than being made again.
    static constexpr std::size_t kKeepRealSummaries = 14000;
    // The most bands a wall has (the canopy, the topmost block, up to two layers of earth or sand, stone, deepslate), and so the most quads of a cell: its top and four such walls.
    static constexpr int kMaxBands = 6;
    static constexpr int kMaxQuadsPerCell = 1 + 4 * kMaxBands;

    // 12 bytes: the place in the tile (x and z in cells, y in blocks), the picture (a layer of the texture array), the tint with the face's shade already in it, and which way the face
    // looks (kFaceTop, kFaceNorth, kFaceSouth, kFaceWest or kFaceEast, which says how the picture is laid on it) in the low three bits of `face`, and which of the quad's four corners the
    // vertex is (0..3) in the two bits from kCornerShift on (the shader grows each quad a little by it, so that no crack is left between quads); bit kFlatPictureBit says the picture is the sea's: it is
    // read at its smallest size (one colour), so the sea is the same colour near and far (a picture read at a larger size was a third brighter than the same sea far away); the two bits from kAoShift
    // hold the per-vertex voxel ambient occlusion (0 darkest .. 3 open).
    struct Vertex {
        std::int16_t x, y, z;
        std::uint16_t layer;
        std::uint8_t r, g, b, face;
    };
    static_assert(sizeof(Vertex) == 12, "the LOD GPU vertex format is 12 bytes");
    static constexpr std::uint8_t kFaceTop = 0, kFaceNorth = 1, kFaceSouth = 2, kFaceWest = 3, kFaceEast = 4;
    static constexpr int kFaceMask = 7, kCornerShift = 3, kCornerMask = 3;
    static constexpr std::uint8_t kFlatPictureBit = 32;
    static constexpr int kAoShift = 6;
    // The columns of a tile as vertices (four to a quad), and the lowest and highest y among them. (Public for the tests.)
    [[nodiscard]] static std::vector<Vertex> buildColumns(const worldgen::LodGrid& grid, int cell, const LodTextures& textures, float& minY, float& maxY);
    // The same tile as full 3D voxel sections (solid/water cells over the tile's vertical range), greedy-meshed face by face.
    [[nodiscard]] static std::vector<Vertex> buildVoxels(const worldgen::LodGrid& grid, int cell, const LodTextures& textures, float& minY, float& maxY);
    // Softens the real/predicted edge by moving the heights of the columns within two cells of it part of the way
    // toward the other kind (only the height; materials change at a wall). Public for the tests.
    static void blendHybrid(worldgen::LodGrid& grid);

private:
    struct TileKey {
        int level, tx, tz;
        bool operator==(const TileKey&) const = default;
    };
    struct TileKeyHash {
        std::size_t operator()(const TileKey& k) const {
            // A mixing hash: the old XOR of three small products left many keys in the same low bits, and the map is walked for
            // every wanted tile whenever the store changes (which, while tiles arrive, is every frame).
            std::uint64_t x = static_cast<std::uint64_t>(static_cast<std::uint32_t>(k.tx)) * 0x9E3779B97F4A7C15ull;
            x ^= static_cast<std::uint64_t>(static_cast<std::uint32_t>(k.tz)) * 0xC2B2AE3D27D4EB4Full;
            x ^= static_cast<std::uint64_t>(static_cast<std::uint32_t>(k.level)) * 0x165667B19E3779F9ull;
            x ^= x >> 33;
            x *= 0xFF51AFD7ED558CCDull;
            x ^= x >> 33;
            return static_cast<std::size_t>(x);
        }
    };
    enum class State : std::uint8_t { Requested, Uploaded };
    struct Tile {
        State state = State::Requested;
        int buffer = -1;                // where its vertices are (Uploaded): the buffer, the first vertex and how many
        std::uint32_t first = 0, count = 0;
        float minY = 0.0f, maxY = 0.0f; // the height range, skirt included
        // When the view last wanted this tile, in seconds since the renderer started: what eviction goes by. (Seconds,
        // not frames: a hundred and twenty frames is half a second at 240 a second and twelve at ten, and how long a
        // tile the player has just walked away from is kept must not depend on how fast the PC draws.)
        double lastUsedSec = 0.0;
        std::uint64_t drawnFrame = 0;   // the frame it was last put in the draw list (a coarse tile may stand in for several leaves: draw it once)
        bool building = false;          // a newer copy is being made; the old one (if uploaded) stays on the screen until it arrives
        bool staleReal = false;         // a real summary under it changed: ask for it again
        std::uint64_t realStamp = 0;    // the summary versions the vertices were made from
        bool hybrid = false;            // its last build had real summaries under it
        bool fullReal = false;          // ... and every column was real
        int realColumns = 0, totalColumns = 0;  // columns of the last build that came from a real chunk summary
        double fadeStartSec = -1.0;     // when the current vertices arrived (negative: fully shown, not fading)
    };
    struct Draw {
        Tile* tile;
        TileKey key;
        float bias;
        bool underlay = false;  // a coarser tile kept underneath a fading tile so the change is a cross-fade
    };
    struct Result {
        TileKey key;
        int epoch;
        float priority = 0.0f;  // the job's priority, kept so the uploads go nearest-first too
        std::vector<Vertex> vertices;
        float minY, maxY;
        bool dropped = false;  // not made: the camera had moved away from the tile before a worker got to it (the tile is forgotten, and asked for again if it is wanted again)
        std::uint64_t realStamp = 0;  // the summary versions this result was made from (0: predicted only)
        std::uint64_t realVersion = 0;  // realVersion_ when it was asked for: unchanged means no summary under it can have changed
        bool hybrid = false;
        bool fullReal = false;
        int realColumns = 0, totalColumns = 0;
    };
    // What the worker jobs share with the renderer; held by every job, so a job that finishes after the renderer is gone only finds its results dropped.
    struct Shared {
        std::mutex mutex;
        std::vector<Result> done;
        std::atomic<int> epoch{0};
        std::atomic<int> building{0};
        std::atomic<double> camX{0.0}, camZ{0.0};  // where the camera is now (the jobs look: a tile that has fallen far behind is not worth making)
        std::atomic<double> jobMs{0.0};               // what the jobs have cost so far, and how many there were (the Developer page shows the average)
        std::atomic<long> jobCount{0};
    };
    struct Detail {
        int cellMin;  // the finest cell, in blocks
        float k;      // a cell may be at most k times its distance
    };
    struct Wanted {
        TileKey key;
        double distance;
    };

    [[nodiscard]] static Detail detailOf(int detail);
    // "The view wants this tile now": what keeps a tile from being evicted while it is on the screen.
    void touch(Tile& tile) { tile.lastUsedSec = nowSec_; }
    [[nodiscard]] int cellOf(int level) const { return detail_.cellMin << level; }
    [[nodiscard]] double tileSize(int level) const { return static_cast<double>(kCells) * cellOf(level); }
    void select(double camX, double camZ, double nearBlocks, double maxBlocks);
    void split(const TileKey& key, double camX, double camZ, double nearBlocks, double maxBlocks);
    // The zones: the near circle is drawn from the exact heights, the middle from the sparse corrected
    // surface, and the far end from the preliminary surface, so the horizon is there almost at once.
    [[nodiscard]] int zoneOf(double distance) const { return distance <= hotBlocks_ ? 0 : (distance <= mediumBlocks_ ? 1 : 2); }
    [[nodiscard]] worldgen::LodMode modeFor(double distance, int level) const;
    // Asks for a tile to be made (or remade) and returns the store entry it made, so that the caller can keep it in
    // its resolved list of what the view wants without looking it up again.
    Tile* request(const TileKey& key, double priority, worldgen::LodMode mode, bool replace = false);
    void upload(Result&& result);
    // The chunk summaries a tile can touch (empty if none, or if this tile's cells are wider than a chunk).
    [[nodiscard]] bool snapshotReal(const TileKey& key, std::vector<worldgen::LodSummaryPtr>& out, int& baseChunkX, int& baseChunkZ, int& side, bool& full) const;
    [[nodiscard]] std::uint64_t realStampFor(const TileKey& key) const;
    void markTilesForChunk(ChunkPos pos);
    // Past kKeepRealSummaries, the summaries furthest from the camera are let go (never the ones a tile is being made from).
    void trimRealChunks(double camX, double camZ);
    void evict();
    void releaseAll();
    // Room for `count` vertices in one of the big buffers (a new one when none has it): first fit, the free ranges joined when they touch.
    bool allocate(std::uint32_t count, int& buffer, std::uint32_t& first);
    void release(int buffer, std::uint32_t first, std::uint32_t count);

    int dimension_ = 0;  // 0 Overworld, 1 Nether, 2 End: which ground the predicted columns are drawn as
    std::shared_ptr<const worldgen::LodSurface> surface_;
    PriorityPool& pool_;
    std::shared_ptr<Shared> shared_;
    LodSettings settings_;
    Detail detail_{2, 1.0f / 100.0f};
    int topLevel_ = 0;
    double hotBlocks_ = 0.0, mediumBlocks_ = 0.0;  // the zone edges, from the camera (blocks)
    std::uint64_t frame_ = 0;

    BlockModels& models_;
    LodTextures textures_;
    ShaderProgram program_;
    gl::GLint uViewProj_ = -1, uOffset_ = -1, uCell_ = -1, uFogColor_ = -1, uFogRange_ = -1, uEnvFog_ = -1, uTex_ = -1, uLightmap_ = -1, uHoleOrigin_ = -1, uHoleRadius2_ = -1,
              uTileFade_ = -1;
    gl::GLuint vao_ = 0, indexBuffer_ = 0;
    // The vertices of every tile sit in a few big buffers (a buffer for each tile would be thousands of allocations).
    static constexpr std::uint32_t kVerticesPerBuffer = 1u << 20;
    struct Buffer {
        gl::GLuint id = 0;
        std::map<std::uint32_t, std::uint32_t> free;  // first vertex -> how many, the ranges nobody uses
    };
    std::vector<Buffer> buffers_;
    std::size_t uploadedVertices_ = 0;
    int uploadedTiles_ = 0;  // (kept as it changes: counting them every frame was a walk of every tile made)

    // The real chunk summaries, by chunk (only the finest LOD levels read them). Immutable and replaced under the lock.
    std::unordered_map<ChunkPos, worldgen::LodSummaryPtr, ChunkPosHash> realChunks_;
    mutable std::mutex realMutex_;
    // How many times a summary has been added, replaced or let go: a tile's surfaces can only be out of date if this
    // changed since it was made, so most frames it is one integer compare instead of a walk of every tile's chunks.
    std::uint64_t realVersion_ = 0;

    std::unordered_map<TileKey, Tile, TileKeyHash> tiles_;
    // How many times what a tile is has changed (one was made, one arrived on the GPU, one went): the list of tiles the
    // frame draws is only rebuilt when this or the wanted set changed, so a still camera draws from the same list.
    std::uint64_t storeVersion_ = 0;
    void invalidateLists();
    void invalidateDraws();
    std::unordered_set<TileKey, TileKeyHash> splitWas_, splitNow_;  // hysteresis: a parent that was split stays split a little longer
    std::vector<Wanted> wanted_;  // the leaves of the quadtree this frame
    // The store entries of `wanted_`, resolved once (nullptr: wanted but not there). Kept while the wanted set and the
    // store are unchanged, so a still camera needs no hash lookups at all. (`loopComplete_`: every wanted tile was
    // resolved; a frame that ran out of the building budget resolves the rest on the next one.)
    std::vector<Tile*> wantedTiles_;
    std::vector<TileKey> wantedKeys_;
    std::uint64_t loopRealVersion_ = 0;
    bool loopComplete_ = false;
    // What the quadtree was last walked with: the leaves are only chosen again when one of these changes.
    bool selectValid_ = false;
    double selectCamX_ = 0.0, selectCamZ_ = 0.0;
    int selectNear_ = 0, selectRadius_ = 0, selectTop_ = 0;
    std::vector<Draw> draws_;     // the tiles drawn last frame, kept to be filled again (the frame makes no allocations of its own)
    std::uint64_t drawsVersion_ = 0;
    bool drawsValid_ = false;

    // The pool's thread count as the tile bands use it, read once a frame (the pool's own lock is taken for it).
    int bands_ = 1;
    // Seconds since the renderer was made, from the same clock every frame (the tiles' ages for eviction).
    std::chrono::steady_clock::time_point clockStart_ = std::chrono::steady_clock::now();
    double nowSec_ = 0.0;
    // Where the camera is going (blocks a second, smoothed): the tiles the quadtree will want a moment from now are made before they are, so that walking does not meet a coarse stand-in.
    double lastCamX_ = 0.0, lastCamZ_ = 0.0, velocityX_ = 0.0, velocityZ_ = 0.0;
    bool haveLastCam_ = false;
    std::chrono::steady_clock::time_point lastCamTime_;
    LodStats stats_;
};

}  // namespace falcon
