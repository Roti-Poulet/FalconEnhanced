#pragma once

#include "falcon/gfx/graphics_api.hpp"
#include "falcon/gfx/iris_pipeline.hpp"
#include "falcon/gfx/shader.hpp"
#include "falcon/gfx/texture.hpp"
#include "falcon/render/block_models.hpp"
#include "falcon/render/camera.hpp"
#include "falcon/render/lod_renderer.hpp"
#include "falcon/render/sprite_renderer.hpp"
#include "falcon/world/day_cycle.hpp"
#include "falcon/world/weather.hpp"
#include "falcon/util/priority_pool.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/chunk_cache.hpp"
#include "falcon/world/lod_store.hpp"
#include "falcon/world/mesher.hpp"
#include "falcon/world/world_save.hpp"
#include "falcon/world/terrain.hpp"
#include "falcon/world/decoration.hpp"
#include "falcon/worldgen/overworld_generator.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace falcon {
namespace jvm {
struct WorldSubmit;
}

class ProtoWindow;  // world/proto_window.hpp: the chunk pipeline that finishes a chunk with its neighbours' decoration
class Features;     // world/features.hpp: the placed features the window runs

// Where the player's eyes are and what they look at.
struct Camera {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    Look look;
    float fov = 70.0f;  // vertical, degrees
    // View bobbing from walking (zero when the option is off): see bobTransform().
    float bobX = 0.0f;
    float bobY = 0.0f;
    float bobRollDegrees = 0.0f;
    float bobPitchDegrees = 0.0f;
};

// The view matrix of a camera: its rotation, with the bobbing in front.
[[nodiscard]] inline Matrix4f cameraView(const Camera& camera) {
    const Matrix4f rotation = viewRotation(camera.look);
    if (camera.bobX == 0.0f && camera.bobY == 0.0f && camera.bobRollDegrees == 0.0f && camera.bobPitchDegrees == 0.0f) return rotation;
    return bobTransform(camera.bobX, camera.bobY, camera.bobRollDegrees, camera.bobPitchDegrees) * rotation;
}

// What a frame cost and what is loaded, for the debug screen and the benchmark.
struct RenderStats {
    int chunksLoaded = 0;
    int sectionsLoaded = 0;     // sections with a mesh on the GPU
    int sectionsDrawn = 0;      // ... that passed culling this frame
    std::size_t quadsDrawn = 0;
    std::size_t quadsTotal = 0;
    std::size_t quadsOpaque = 0, quadsCutout = 0, quadsTranslucent = 0;  // of quadsDrawn
    std::size_t meshBytes = 0;   // vertex data on the GPU
    std::size_t levelBytes = 0;  // block data in RAM
    std::size_t cachedChunks = 0;  // chunks that left the loaded area and are kept as small compressed copies
    std::size_t cacheBytes = 0;    // what those copies take
    std::size_t textureBytes = 0;
    // What the worker threads spent so far, summed over every job (where the time of loading chunks goes). Wall-clock time of one job on one thread.
    struct StageTime {
        double milliseconds = 0.0;
        long jobs = 0;
    };
    StageTime terrainTime, decorateTime, lightTime, meshTime, packTime;
    int jobsWaiting = 0;
    int jobsInFlight = 0;       // chunks being made or meshed (running or waiting)
    int uploadsThisFrame = 0;
    int drawCalls = 0;          // OpenGL draw calls the world took this frame
    int drawCommands = 0;       // runs of quads drawn (with multi-draw, many commands share one call)
    bool occlusionCulling = false;
    bool multiDraw = false;
};

// How far around the player (in chunks) chunks are generated and kept, for a render distance: the drawn disk of radius R plus a
// margin. A chunk is ready once it and its 8 neighbours are lit, and a chunk is lit once ITS 8 neighbours exist, so a chunk in
// the drawn disk needs chunks up to 2 further out in each axis. On a diagonal the farthest one needed is at squared distance
// R^2 + 4*sqrt(2)*R + 8, which is more than (R + 2)^2 (the old margin) but at most (R + 3)^2 = R^2 + 6R + 9 for every R. With
// R + 2 the diagonal chunks at the rim were never made, so at a small render distance the loading area could never be declared
// ready: the loading screen never went away at render distance 2.
[[nodiscard]] constexpr int streamRadius(int renderDistance) { return renderDistance + 3; }

// How far along one chunk of the loading area is, for the loading screen's chunk map (like the game's chunk statuses).
enum class ChunkLoadState : std::uint8_t {
    None,       // not asked for yet
    Queued,     // being generated
    Generated,  // the blocks exist, no light yet
    Lit,        // lit, but its neighbours are not all lit yet
    Ready,      // it and its 8 neighbours are lit: it can be meshed and drawn
};

// Draws the blocks of a level and keeps the right chunks loaded around the player.
//
// Everything that can be done off the main thread is: chunks are generated and meshed by a small pool of worker
// threads, nearest to the player first. The main thread only uploads finished meshes (a few per frame, within a
// time budget, so loading never causes a hitch) and draws. Drawing is cheap by construction: merged quads, 20
// bytes a vertex, one draw call per visible section, sections outside the view or beyond the render distance
// skipped, opaque sections drawn front to back so hidden pixels are rejected early.
class IrisPipeline;

class WorldRenderer {
public:
    // `overworld`: the game-exact generator (null: the simple built-in terrain, which Superflat always uses).
    WorldRenderer(BlockModels& models, std::int64_t seed, TerrainStyle style, unsigned workerThreads, std::shared_ptr<const worldgen::OverworldGenerator> overworld = nullptr);
    ~WorldRenderer();
    WorldRenderer(const WorldRenderer&) = delete;
    WorldRenderer& operator=(const WorldRenderer&) = delete;

    // Another dimension: every chunk of the one that was here goes, and the chunks that come next are made by this generator (null: the simple terrain), decorated by this
    // decorator, with these edits put back. `skylight` false (the Nether) has no sky light at all. Main thread only; it waits for the workers to finish what they were doing.
    struct DimensionWorld {
        std::shared_ptr<const worldgen::OverworldGenerator> generator;
        std::shared_ptr<const Decorator> decorator;  // (the Overworld's: what the LODs read the trees from)
        const Structures* structures = nullptr;      // the dimension's buildings, for the LOD structure overlay
        std::function<void(Chunk&, int, int, const worldgen::ChunkExtras&)> decorate;  // what finishes a chunk after its terrain (null: the decorator's)
        // The window's decoration for this dimension (world/proto_window.hpp): its feature table, and the buildings that go
        // on a finished chunk (null: the chunks are decorated the old one-chunk way by `decorate`, or by the decorator).
        std::shared_ptr<const Features> features;
        std::function<void(Chunk&, int, int)> build;
        std::shared_ptr<WorldEdits> edits;
        bool skylight = true;
        bool lods = false;  // levels of detail beyond the chunks (every generated dimension, not a server's world)
        int dimension = 0;  // 0 Overworld, 1 Nether, 2 End: the LODs' own store and style
    };
    void enterDimension(DimensionWorld world);
    [[nodiscard]] Level& level() { return level_; }
    [[nodiscard]] const Level& level() const { return level_; }
    [[nodiscard]] const TerrainGenerator& generator() const { return generator_; }
    // Where a new player stands, and the height of the ground in a column, from whichever generator makes the chunks.
    [[nodiscard]] TerrainGenerator::Spawn findSpawn() const;
    [[nodiscard]] int surfaceHeight(int x, int z) const;
    [[nodiscard]] const worldgen::OverworldGenerator* overworld() const { return overworld_.get(); }
    [[nodiscard]] std::shared_ptr<const Decorator> decoratorPtr() const { return decorator_; }
    // A thick fog of the dimension (the Nether: from 10 blocks to 96, whatever the render distance): blocks. Call every frame; a start beyond the end (or 0, 0) is none.
    void setEnvironmentFog(float start, float end) {
        envFogStart_ = start;
        envFogEnd_ = end;
    }
    [[nodiscard]] std::array<float, 2> envFog() const { return {envFogStart_, envFogEnd_}; }
    [[nodiscard]] std::array<float, 3> waterFogColor() const { return waterFogColor_; }
    [[nodiscard]] std::array<float, 2> waterFogRange() const { return {waterFogStart_, waterFogEnd_}; }
    // The fog the world itself fades into at the camera: the water's under water, the sky's horizon otherwise. Entities and the hand
    // fade into the same colour, or a mob in the distance would turn black instead of blending into the horizon.
    [[nodiscard]] std::array<float, 3> fogColor() const { return underwater_ ? waterFogColor_ : skyState_.horizon; }
    // Its span in blocks, as world_renderer_draw.cpp draws it: the water's span under water, otherwise the dimension's fog and the
    // render distance's terrain fog, whichever ends first.
    [[nodiscard]] std::array<float, 2> fogRange(float renderDistanceBlocks) const {
        if (underwater_) return {waterFogStart_, waterFogEnd_};
        return {std::min(envFogStart_, renderDistanceBlocks * 0.6f), std::min(envFogEnd_, renderDistanceBlocks)};
    }
    // The Brightness option (0..1) that lifts the dark end of the light map.
    void setBrightness(float brightness) { brightness_ = brightness; }
    // What the running effects do to the light (game_session_effects.cpp): night vision lifts every level of the light map toward full, and blindness and darkness
    // take a part of it away (`dim`, 1 for none). The game's NightVisionMobEffect only pushes its Brightness option to the maximum, which still leaves a cave dark,
    // so this is a simplification that looks close enough; the pulsing of the Warden's darkness is not modelled either. Call every frame: the light map picture is
    // made again only when the values change.
    void setEffectLight(float nightVision, float dim) {
        effectNightVision_ = nightVision;
        effectDim_ = dim;
    }
    // The sky of this moment (world/day_cycle.hpp): its colours, the sun, the moon, the stars, and how much of the sky's light the night takes away. Call every frame.
    void setSky(const daycycle::Sky& sky) { skyState_ = sky; }
    // The level's game time in ticks (GlobalSettingsUniform: GameTime = (ticks % 24000) / 24000): scrolls the End portal's starfield.
    void setGameTime(double ticks);
    // Which parts of the sky are drawn (the Sky page of Video Settings). With the sky off nothing above the horizon is drawn at all, and the world is drawn over the clear
    // colour. The sun and the moon are two pictures in one texture that the sky samples: turning one off rebuilds that texture without it, so the sky's shader (and its Vulkan
    // twin) is the same either way. Call whenever an option changes; a call with the same values does nothing.
    void setSkyElements(bool sky, bool sun, bool moon, bool stars);
    // The clouds (the Clouds option): off, a flat layer (fast) or that layer with a second one under it (fancy), out to `distanceChunks` chunks. Call every frame with the options.
    // Mipmap Levels (0: the block pictures are drawn at their own size, the sharpest and the cheapest; 1 to 4: the smaller copies of themselves the game makes, which far away
    // blocks are drawn from). Call with the option; it costs nothing when the level has not changed.
    void setBlockTextureMipmaps(int levels);
    // Chunk Fade: how long a section that has just been built takes to fade in, in seconds (0: it appears at once, the cheapest).
    void setChunkFade(double seconds) { chunkFadeSeconds_ = static_cast<float>(std::max(0.0, seconds)); }
    // The soft shadow under a mob, on the ground at its feet: the session adds one for each mob it draws and the renderer empties the list every frame.
    void addEntityShadow(double x, double y, double z, double width) { shadows_.push_back({x, y, z, width}); }
    // Rain (or snow): drops drawn round the player out to `radius` blocks, over the world, as many and as opaque as `level` (0..1, the
    // weather's rainLevel: the game draws the drops it is in the middle of). `snow` draws the flakes instead of the streaks (the biome
    // under the camera decides). Level 0: none are drawn and the ones that were are gone.
    void setWeather(float level, bool snow, int radius) {
        rainLevel_ = std::clamp(level, 0.0f, 1.0f);
        snow_ = snow;
        rainRadius_ = radius;
        if (rainLevel_ <= 0.0f) rainQuads_.clear();
    }
    // A bolt of lightning came down at (x, y, z) world coordinates and lights the sky for `ticks` (weather::kFlashTicks): a bright streak
    // from the ground up into the cloud, the way LevelRenderer draws a LightningBolt entity.
    void setLightning(double x, double y, double z, int ticks) {
        boltX_ = x;
        boltY_ = y;
        boltZ_ = z;
        boltSecondsLeft_ = static_cast<double>(std::max(ticks, 0)) * 0.05;  // (a game tick is a twentieth of a second)
    }
    void setClouds(bool on, bool thick, int distanceChunks) {
        cloudsOn_ = on;
        cloudsThick_ = thick;
        cloudDistance_ = distanceChunks;
    }
    // How many levels of sky light the night takes away just now (0 by day): what the rules of the game (spawning, sleeping) subtract from the sky light they read.
    [[nodiscard]] float skyDarkSteps() const { return skyState_.darkSteps; }
    // The light the player carries (a torch in the hand): `level` (0..15; 0 is none) shines from the block (x, y, z), spreading and
    // fading one level a block and stopping at walls like block light does, but follows the player without touching the chunks'
    // light. Cheap to call every frame: the light is only worked out again when the block, the level or the blocks around change.
    void setCarriedLight(int x, int y, int z, int level);
    // The eyes are under water (on = true): no sky, and the world fades into `color` (0..1) from `fogStart` to `fogEnd` blocks away.
    // Call every frame; `on = false` goes back to the sky and the render distance's fog.
    void setUnderwater(bool on, const std::array<float, 3>& color = {0.0f, 0.0f, 0.0f}, float fogStart = 0.0f, float fogEnd = 0.0f) {
        underwater_ = on;
        waterFogColor_ = color;
        waterFogStart_ = fogStart;
        waterFogEnd_ = fogEnd;
    }
    // Levels of detail beyond the loaded chunks (render/lod_renderer.hpp): call every frame with the options. Only a world this client generates itself has them (not a
    // server's: its terrain is not known here).
    void setLods(const LodSettings& settings);
    [[nodiscard]] LodStats lodStats() const { return lod_ ? lod_->stats() : LodStats{}; }
    // Where this world's LOD columns are kept on disk (world/lod_store.hpp; usually `<world>/lod`), and whether this run may
    // write them. Reading always works: a test run still gets a fast second visit.
    void setLodStore(const std::filesystem::path& worldDirectory);
    void setLodStoreWritable(bool writable);
    [[nodiscard]] world::LodStore::Stats lodStoreStats() const { return lodStore_.stats(); }
    // True while the LOD fill has chunks in flight: the game session then lets the workers run at their loading share
    // (three quarters of the cores) instead of half, which is what makes the fill fast.
    [[nodiscard]] bool lodFillActive() const { return lodFillRadius_.load() > 0 && !lodFill_.empty(); }
    // --lod-bench: what making every LOD tile of a radius costs (LodRenderer::bench), with the LODs switched on to do it and no frame drawn.
    [[nodiscard]] LodRenderer::Bench lodBench(double camX, double camZ, int nearChunks, int radiusChunks, int detail, int threads);
    // The Smooth Lighting option: per-corner light and ambient occlusion, or flat per-face light. Changing it re-meshes
    // everything (the light is baked into the vertices).
    void setSmoothLighting(bool on);
    // How many of the worker threads make chunks (the rest sleep): all of them while the world loads, fewer while it is played.
    void setActiveWorkers(unsigned n) { pool_.setActive(n); }
    [[nodiscard]] unsigned activeWorkers() const { return pool_.activeCount(); }
    // Drops queued work and waits for the jobs running (the session calls this before it lets anything the workers read go, at the end of a world).
    void shutdownWorkers() {
        pool_.clear();
        pool_.waitIdle();
    }
    void reloadChunks() { remeshAll(); }  // F3 + A: every section is built again
    // The Leaves video option: true draws leaves see-through (Cutout), false solid (Opaque). Re-meshes the world on a change.
    void setCutoutLeaves(bool on);
    void setMergeVariants(bool on);
    // Ground plants are drawn out to this many chunks only; 0: as far as everything else.
    void setPlantDistance(int chunks) { plantDistance_ = chunks; }
    // Which graphics API this renderer draws with: the discard-free variants of the world shader (the opaque pass's early-Z work)
    // are built on the APIs whose shader translators know the NO_ALPHA_TEST variant (OpenGL, Direct3D 11/12), not on Vulkan
    // (whose twins are precompiled without it) or Direct3D 9 (its separate variants do not pick up the right uniforms). Direct3D 9
    // also has no multi-draw: one section is drawn at a time, with opaque and cutout combined (see the one-section path).
    void setGraphicsApi(GraphicsApi api) {
        glApi_ = api == GraphicsApi::OpenGL || api == GraphicsApi::OpenGL31 || api == GraphicsApi::Direct3D11 || api == GraphicsApi::Direct3D12 || api == GraphicsApi::Software;
        combineOpaqueCutout_ = api == GraphicsApi::Direct3D9;
    }
    // The world's edits: every block changed through setBlock() is recorded in them, and every chunk made (again) has its edits put back before it is
    // used. Set once, before the first update().
    void setEdits(std::shared_ptr<WorldEdits> edits) { edits_ = std::move(edits); }
    // A small model drawn on top of the world with the world's shader (the held item): `mvp` takes its 0..1 space to the screen.
    // `model` is the camera-relative place the model is held in, which is what the pack's own program needs
    // (its standard vertex stream is camera-relative); `packKind` picks the pack's program it is drawn through
    // when the pack has one (IrisObject::Entities for something lying in the world or on another player).
    // `fogColor`/`fogRange`/`envFog`: the camera's fog, so a dropped item at the render distance or under water fades like the world
    // (the hand of a first-person view is at the camera, where the fog never reaches it anyway).
    void drawHeld(const Matrix4f& mvp, const Matrix4f& model, IrisObject packKind, const std::vector<MeshVertex>& vertices,
                  const std::array<float, 3>& fogColor = {0.0f, 0.0f, 0.0f}, const std::array<float, 2>& fogRange = {1.0e9f, 2.0e9f},
                  const std::array<float, 2>& envFog = {1.0e9f, 2.0e9f}, const TextureArray2D* texture = nullptr);
    // The quads with a picture on them (the clouds, the rain, a mob's shadow), for something else that draws into the world with its own matrix: a
    // text display pushes the font's glyph quads through it, one billboard at a time (begin, the quads, end).
    [[nodiscard]] SpriteRenderer& sprites() { return sprites_; }
    // The light map texture the sprite pass wants (sky light across, block light down), for a caller that begins that pass itself.
    [[nodiscard]] gl::GLuint lightmapTexture() const { return lightmapTex_; }
    // The view and projection of the last frame drawn (the world is drawn relative to the camera): for drawing other things in it.
    [[nodiscard]] const Matrix4f& viewProjection() const { return lastViewProj_; }
    // The far plane the last frame was drawn with (a shader pack's depth reconstruction needs it).
    [[nodiscard]] float farPlane() const { return lastFarPlane_; }
    // A shader pack whose gbuffers and shadow programs draw the chunks instead of the game's own
    // world shader (nullptr: the game's).
    void setIris(IrisPipeline* pipeline);
    // The pack's pipeline (nullptr: none, or the game's own shaders).
    [[nodiscard]] IrisPipeline* iris() const { return iris_; }
    // Whether the pack draws that geometry itself (IrisObject::Weather, ::Line, ...): the renderer
    // then hands it the quads instead of drawing them with its own shader.
    [[nodiscard]] bool packDraws(IrisObject which) const;
    // Draws camera-relative quads (IrisCloudVertex) through one of the pack's own programs. False
    // when the pack has no program for it: the caller then draws through the game's shader.
    bool drawPackObjects(IrisObject which, gl::GLuint texture, const IrisCloudVertex* vertices, std::size_t count, int entityId = -1,
                         gl::GLenum mode = gl::TRIANGLES);
    // The sky and block light (0..15) of a block (full sky where no light is known yet).
    void lightAt(int x, int y, int z, int& sky, int& block) const;
    // The same with the light the player carries (a held torch) counted in: what lights things drawn near the player that are not part of a mesh (dropped items).
    void lightAtWithCarried(int x, int y, int z, int& sky, int& block) const;

    // Loads and unloads chunks around the player (block coordinates) for a render distance in chunks, and uploads
    // finished meshes for at most `uploadBudgetMs`.
    void update(double playerX, double playerZ, int renderDistance, double uploadBudgetMs);
    // A zoom (the spyglass) looks far, and what is far is a LOD. While it lasts, the chunks in the cone the camera looks into, out to `reachChunks`, are generated, lit and
    // drawn as real chunks (the ones beyond the render distance; the rest is as it was). `dirX`, `dirZ`: where the camera looks (horizontally), `halfAngleDegrees`: how wide
    // the cone is on each side. Call it every frame; a reach of 0 (or no further than the render distance) ends it, and the chunks go back to the cache.
    void setZoom(double x, double z, float dirX, float dirZ, float halfAngleDegrees, int reachChunks);
    // How far, in chunks, the world is drawn as chunks now: the render distance, or the reach of the zoom's cone when that is further.
    [[nodiscard]] int drawRadius(int renderDistance) const { return renderDistance > zoomReach_ ? renderDistance : zoomReach_; }
    // The far plane of the chunks' pictures: across, the render distance (and a bit more); up and down, the farthest the world goes from the eyes. A camera at y 430 looks at chunks
    // 360 blocks below it, which a far plane of the render distance alone cut off (with LODs on, a hole in the ground under the player).
    [[nodiscard]] static float farPlaneFor(int radiusChunks, double cameraY);
    // 0..1: how much of the area within `radius` chunks is generated and meshed. 1 means everything is on screen.
    [[nodiscard]] float loadProgress(int radius) const;
    // How far one chunk is, for the loading screen's chunk map (main thread).
    [[nodiscard]] ChunkLoadState chunkLoadState(ChunkPos pos) const;
    // True once the section holding the block (x, y, z) is generated and its mesh is on the GPU (or it has nothing to draw):
    // what the game waits for before it takes the loading screen away, so the player never opens their eyes in empty space.
    [[nodiscard]] bool sectionReady(int x, int y, int z) const;
    // True if the chunk is currently loaded and within the active render distance (not in LOD territory).
    [[nodiscard]] bool isChunkRendered(int chunkX, int chunkZ) const;
    [[nodiscard]] bool isBlockInRenderedChunk(int x, int z) const;
    // True if the chunk is rendered and currently in the view frustum / visible to the camera.
    [[nodiscard]] bool isChunkVisible(int chunkX, int chunkZ) const;

    // Draws the sky and the blocks. The framebuffer must be cleared (depth too); this leaves depth test on. `afterOpaque` runs after the
    // opaque and cutout blocks and before the see-through ones: it is where the entities go, so water and glass blend over them as the game does.
    void render(const Camera& camera, int framebufferWidth, int framebufferHeight, int renderDistance, const std::function<void()>& afterOpaque = {});
    // Coloured lines in the world (the F3 + G chunk borders, the F3 + B hitboxes). Positions are world coordinates; `width` is in pixels (1 is a plain line, more is drawn as a strip
    // that keeps its width on the screen); `onTop` lines are not hidden by the world.
    struct DebugLine {
        double ax, ay, az, bx, by, bz;
        float r, g, b, a;
        float width = 1.0f;
        bool onTop = false;
    };
    void drawDebugLines(const Camera& camera, int framebufferWidth, int framebufferHeight, const std::vector<DebugLine>& lines);
    // What mods drew in the level (their render pipelines' vertices, camera-relative): lines of their width, filled quads and triangles, with the depth test, the blending and the depth writing
    // they asked for, after the entities. See jvm/vm.hpp (WorldSubmit): the translation of a mod's pipeline into this renderer's own drawing, which runs on OpenGL and on Vulkan alike.
    void drawModGeometry(const Camera& camera, int framebufferWidth, int framebufferHeight, const std::vector<jvm::WorldSubmit>& submits);
    // Black outline of one block (the one the player looks at).
    void drawSelection(const Camera& camera, int framebufferWidth, int framebufferHeight, int x, int y, int z);
    // The ten pictures of a block being dug (destroy_stage_0..9); without them no cracks are drawn.
    void setBreakImages(const std::vector<Image>& stages);
    // The cracks on the block being dug, `stage` 0..9 (the picture is multiplied into the block's colours, so grey is no change).
    void drawBreakOverlay(const Camera& camera, int framebufferWidth, int framebufferHeight, int x, int y, int z, int stage);
    // Turns off what render() turned on, so the GUI can draw.
    void endFrame();

    // A world a server sends: chunks come from receiveChunk (any thread) and are let go by forgetChunk; none are made here.
    void setRemote(bool on) { remote_ = on; }
    [[nodiscard]] bool remote() const { return remote_; }
    void receiveChunk(ChunkPos pos, std::shared_ptr<Chunk> chunk);
    // The light of some sections of a chunk a server sent again (any thread): the sections it names replace what they had, and are meshed again.
    void receiveLight(ChunkPos pos, const ChunkLightPatch& patch);
    void forgetChunk(ChunkPos pos);
    void forgetAllChunks();  // another world: every chunk of the old one goes (in order with the chunks that come after)

    // Changes a block and remeshes the sections it touches at once.
    bool setBlock(int x, int y, int z, Block block);
    // Between these two, setBlock only records what it touched and the meshes and the light are redone once, at the end (an explosion changes hundreds of blocks).
    void beginBatch() { ++batchDepth_; }
    void endBatch();

    [[nodiscard]] RenderStats stats() const { return stats_; }
    // GPU time of the last finished world pass, in milliseconds (0 until a measurement is back).
    [[nodiscard]] double gpuMillis() const { return gpuMillis_; }
    // The GPU timer queries cost the driver something every frame, so they only run while somebody looks at the number (F3, the benchmark).
    void setGpuTiming(bool on) { gpuTiming_ = on; }

private:
    struct SectionKey {
        int x, z, y;
        bool operator==(const SectionKey&) const = default;
    };
    struct SectionKeyHash {
        std::size_t operator()(const SectionKey& k) const {
            return std::hash<std::uint64_t>()((static_cast<std::uint64_t>(static_cast<std::uint32_t>(k.x)) * 73856093u) ^
                                              (static_cast<std::uint64_t>(static_cast<std::uint32_t>(k.z)) * 19349663u) ^
                                              (static_cast<std::uint64_t>(static_cast<std::uint32_t>(k.y)) * 83492791u));
        }
    };
    // A section's mesh lives in one big shared vertex buffer (the arena) at `arenaBase` (in vertices), so the whole world is
    // drawn with one bound vertex array and no per-section buffer switches.
    struct GpuSection {
        std::uint32_t arenaBase = 0;   // first vertex in the arena
        std::uint32_t arenaVerts = 0;  // vertices reserved there (opaque + cutout + translucent)
        int opaqueVertices = 0;
        int cutoutVertices = 0;
        int translucentVertices = 0;
        // How many vertices of the opaque and of the cutout part face each way (east, west, up, down, south, north, other): the parts are
        // stored in that order, so the draw can skip the directions that turn away from the camera.
        std::array<int, kFacingGroups> opaqueGroups{}, cutoutGroups{};  // vertices per group, in mesh order
        bool hasEndPortal = false;  // holds an End portal or gateway face
        // The Chunk Fade option: a section that has just been built is drawn blended, from nothing (fade 0) to itself (1) over that many seconds.
        bool fadeSeen = false;    // it has been through a frame since it was built
        float fade = 1.0f;
    };
    struct VisibleSection {
        const GpuSection* section;
        float ox, oy, oz;
        float distance2;
        int chunkX = 0, chunkZ = 0;
    };
    struct MeshResult {
        SectionKey key;
        std::uint32_t stamp;
        std::vector<MeshVertex> vertices;  // opaque first, then cutout, then translucent
        int opaqueVertices;
        int cutoutVertices;
        int translucentVertices;
        std::uint32_t gen = 0;  // which request of this section made it
        std::array<int, kFacingGroups> opaqueGroups{}, cutoutGroups{};
        std::uint64_t visibility = kVisibilityOpen;  // how the faces of the section connect (occlusion culling)
        std::vector<std::uint16_t> entityIds;        // the pack's mc_Entity id per vertex, in the same order as vertices
    };
    struct ChunkResult {
        ChunkPos pos;
        std::shared_ptr<Chunk> chunk;
        // The compact LOD surface of the same chunk, made by the worker that generated it (null when LODs are off).
        std::shared_ptr<worldgen::LodChunkSummary> summary;
    };

    void requestChunk(ChunkPos pos, float priority, bool forTheLods = false);
    void requestMeshes(ChunkPos pos);
    [[nodiscard]] bool neighborsLoaded(ChunkPos pos) const;
    [[nodiscard]] bool neighborsLit(ChunkPos pos) const;  // the chunk and the 8 around it have their light
    struct LightResult {
        ChunkPos pos;
        std::uint32_t stamp;
        std::shared_ptr<const ChunkLight> light;
    };
    void requestLight(ChunkPos pos, bool force);
    void applyLight(LightResult&& result);
    void applyServerLight(ChunkPos pos, const ChunkLightPatch& patch);
    void requestSectionMesh(const SectionKey& key, float priority);
    void remeshAll();  // re-mesh every section on the GPU (after a change to smooth lighting or the leaves option)
    void acceptChunk(ChunkPos pos, std::shared_ptr<Chunk> chunk, std::shared_ptr<worldgen::LodChunkSummary> summary = nullptr);
    // Replace the real summary of a chunk (its light changed, or an edit changed its blocks) and hand it to the LODs.
    void publishRealSummary(ChunkPos pos, std::shared_ptr<worldgen::LodChunkSummary> summary);
    void refreshRealSummary(ChunkPos pos);  // rebuild after an edit, keeping the light the light engine last gave it
    void uploadMesh(MeshResult&& result);
    void dropSections(ChunkPos pos);
    void meshNow(const SectionKey& key);
    // The same section, made by a worker thread (for the end of a big batch). The old mesh is drawn until the new one is back; if an edit in the same chunk
    // makes that mesh stale (the stamp is per chunk), retryEditRemesh asks again, and after a few tries makes it here and now, so no section is left old.
    void meshLater(const SectionKey& key);
    void retryEditRemesh(const SectionKey& key, std::uint32_t gen);
    [[nodiscard]] std::uint32_t stampOf(ChunkPos pos) const;
    void destroySection(GpuSection& section);
    void measureGpu(bool begin);

    BlockModels& models_;
    TerrainGenerator generator_;
    std::shared_ptr<const worldgen::OverworldGenerator> overworld_;
    std::shared_ptr<WorldEdits> edits_;            // what the player changed (see setEdits)
    std::shared_ptr<const Decorator> decorator_;  // trees, plants and snow on the generated terrain (null without the generator)
    // The proto-chunks the Overworld's chunks are finished through (world/proto_window.hpp): one decoration pass a chunk,
    // writing into the eight chunks around it, instead of the nine the one-chunk path runs. Null when there is no feature
    // table for this dimension.
    std::unique_ptr<ProtoWindow> pipeline_;
    std::shared_ptr<const Features> pipelineFeatures_;  // the table it runs (see DimensionWorld::features)
    std::function<void(Chunk&, int, int)> build_;       // the buildings of a finished chunk (see DimensionWorld::build)
    void resetPipeline();
    long pipelineJobs_[2] = {0, 0};        // (the last counters folded into the stage timers: terrain, decoration)
    double pipelineMillis_[2] = {0.0, 0.0};
    bool skylight_ = true;                        // false in the Nether
    std::function<void(Chunk&, int, int, const worldgen::ChunkExtras&)> decorate_;  // another dimension's decoration (see enterDimension)
    float envFogStart_ = 1.0e9f, envFogEnd_ = 2.0e9f;
    bool lodsAllowed_ = true;
    Level level_;
    std::unique_ptr<LodRenderer> lod_;  // (before the pool: the workers that make its tiles are joined first)
    LodSettings lodSettings_;
    // The real LOD summaries of the loaded chunks (main thread). A worker makes one with the chunk it just generated;
    // lod_->submitRealChunk() copies the immutable pointer into the LOD renderer's own thread-safe store.
    std::unordered_map<ChunkPos, worldgen::LodSummaryPtr, ChunkPosHash> realSummaries_;
    std::unordered_set<ChunkPos, ChunkPosHash> realDirty_;  // chunks whose summary must be made again (edits, LODs turned on)
    std::atomic<bool> lodRealWanted_{false};  // true while LODs are on: the chunk workers make summaries

    ShaderProgram world_;
    // The same shader without its alpha test (no discard, so the card keeps early-Z): the opaque pass draws with it. It exists
    // on OpenGL only - the Vulkan twin is precompiled SPIR-V without the variant, so Vulkan draws the opaque pass with the
    // alpha-tested program as it always did.
    ShaderProgram worldSolid_;
    bool solidReady_ = false;
    bool glApi_ = true;  // the graphics API this renderer draws with (setGraphicsApi): the variants above need OpenGL
    int plantDistance_ = 0;
    bool combineOpaqueCutout_ = false;  // (Direct3D 9: one alpha-tested draw per section for the solid and cutout blocks together)
    ShaderProgram sky_;
    ShaderProgram lines_;
    ShaderProgram cracks_;
    std::vector<Texture2D> breakTextures_;
    Texture2D celestial_;     // the sun and the eight faces of the moon, one under another (each 32 x 32): the sky draws them from it
    Image celestialImage_;    // the atlas the texture above was made from: setSkyElements puts the sun or the moon back into it
    bool celestialSun_ = true, celestialMoon_ = true;
    Texture2D endSky_;        // environment/end_sky.png and entity/end_portal/end_portal.png: the End portals' starfield
    Texture2D endPortal_;
    float endPortalTime_ = 0.0f;  // GameTime, 0..1
    int endPortalLayer_ = -1, endGatewayLayer_ = -1;  // the atlas layers the starfield is painted on (-1: the atlas stand-in)
    bool skyVisible_ = true, skyStarsOn_ = true;
    gl::GLint crackViewProj_ = -1, crackTex_ = -1;
    gl::GLuint crackVao_ = 0, crackVbo_ = 0;
    // The uniforms of the world program, in one set per program: the variants above are compiled from the same text, but a
    // location belongs to its program, so every switch of program carries the whole set with it.
    struct TerrainUniforms {
        gl::GLint viewProj = -1, offset = -1, fogColor = -1, fogRange = -1, alphaCut = -1, tex = -1, gamma = -1, fade = -1;
        gl::GLint envFog = -1, heldLight = -1, heldOrigin = -1, heldOn = -1, instanced = -1, lightmap = -1;
        gl::GLint endSky = -1, endPortal = -1, endTime = -1, endPortalLayer = -1, endGatewayLayer = -1;
    };
    TerrainUniforms uni_, uniSolid_;
    // The same two programs with the End portals' starfield compiled in (made when a portal first comes into view).
    ShaderProgram portalWorld_, portalWorldSolid_;
    TerrainUniforms portalUni_, portalUniSolid_;
    bool portalReady_ = false, portalBound_ = false;
    void selectWorldPrograms(bool endPortal);
    TerrainUniforms queryUniforms(const ShaderProgram& program) const;
    void ensureVariantPrograms();  // the discard-free and depth-only world programs, made on the first frame they are needed (OpenGL only)
    bool underwater_ = false;
    std::array<float, 3> waterFogColor_{};
    float waterFogStart_ = 0.0f, waterFogEnd_ = 0.0f;
    // The carried light: levels of the 32 x 32 x 32 blocks around the player, as a 3D texture (see setCarriedLight).
    static constexpr int kHeldLightSize = 32;
    gl::GLuint heldLightTex_ = 0;
    std::vector<std::uint8_t> heldLightVolume_;
    int heldLightX_ = 0, heldLightY_ = 0, heldLightZ_ = 0;  // the block it shines from; the volume's corner is 16 blocks off in each axis
    int heldLightLevel_ = 0;
    unsigned heldLightEdits_ = 0;   // blockEdits_ when the volume was last made
    int heldLightAge_ = 0;          // frames since it was last made (chunks load and change around the player)
    unsigned blockEdits_ = 0;       // counts setBlock calls
    gl::GLint skyForward_ = -1, skyRight_ = -1, skyUp_ = -1, skyTan_ = -1, skyHorizon_ = -1, skyZenith_ = -1;
    gl::GLint skySunDir_ = -1, skyAngle_ = -1, skyStars_ = -1, skyGlow_ = -1, skyMoon_ = -1, skyCelestial_ = -1;
    daycycle::Sky skyState_;
    // The clouds and the world's little quads (a broken block's bits): the game's own cloud picture and, drawing the clouds, the cells of it that
    // are cloud (alpha 10 and over, as CloudRenderer reads it) and a white texel to shade the faces of each cell with.
    SpriteRenderer sprites_;
    Texture2D cloudTexture_;
    Texture2D cloudPlain_;
    std::vector<unsigned char> cloudCells_;
    int cloudMapWidth_ = 0, cloudMapHeight_ = 0;
    // The cloud cells that have a face to draw around the camera's cloud cell: rebuilt only when the camera's cell or one of
    // the options that shape the faces changes, not every frame.
    struct CloudCell {
        std::int16_t rx, rz;
        std::uint8_t faces;  // bit d: face d (0 down, 1 up, 2 north, 3 south, 4 west, 5 east) is drawn
        std::uint8_t extra;  // a face of the cell the camera is in, drawn a second time (as CloudRenderer.draw does)
    };
    std::vector<CloudCell> cloudCache_;
    const unsigned char* cloudCacheSource_ = nullptr;
    int cloudCacheW_ = 0, cloudCacheH_ = 0, cloudCacheBaseX_ = 0, cloudCacheBaseZ_ = 0, cloudCacheRadius_ = -1;
    bool cloudCacheThick_ = false, cloudCacheBelow_ = false, cloudCacheAbove_ = false;
    Texture2D rainTexture_;
    Texture2D snowTexture_;  // (a biome under the snow line gets the flakes)
    std::vector<std::array<float, 3>> rainQuads_;  // (where each drop is this frame: x, y, z of its top)
    float rainLevel_ = 0.0f;
    bool snow_ = false;
    int rainRadius_ = 10;
    double boltX_ = 0.0, boltY_ = 0.0, boltZ_ = 0.0;  // the last strike, and the seconds it is still lit for
    double boltSecondsLeft_ = 0.0;
    double lastFrameSeconds_ = 0.0;  // (the frame before this one: what the weather falls by)
    int blockMipLevels_ = -1;  // (the Mipmap Levels the block pictures were set to: -1, not set yet)
    float chunkFadeSeconds_ = 0.0f;
    std::vector<std::array<double, 4>> shadows_;      // x, y, z of where a mob stands, and how wide its shadow is
    bool cloudsOn_ = false, cloudsThick_ = false;
    int cloudDistance_ = 128;
    [[nodiscard]] bool lightmapSkyChanged() const;
    std::array<float, 7> lightmapSky_{};  // the sky factor and colour and the ambient light the light map picture was made for
    gl::GLint lineViewProj_ = -1;
    gl::GLuint indexBuffer_ = 0;
    gl::GLuint emptyVao_ = 0;
    // The shared vertex arena: one buffer and one vertex array for every section.
    gl::GLuint arenaVao_ = 0;
    gl::GLuint arenaBuffer_ = 0;
    // The shader pack's mc_Entity id, one unsigned short per arena vertex (attribute 7). Only made when a pack names block
    // ids; the common 20-byte vertex has no room for it. It follows the arena's allocation and compaction exactly.
    gl::GLuint idArenaBuffer_ = 0;
    gl::GLuint stagingBuffer_ = 0;  // new meshes are written here and copied into the arena by the GPU, so the CPU never waits for draws that use the arena
    std::size_t arenaCapacity_ = 0;  // vertices the buffer holds
    std::size_t arenaUsed_ = 0;      // bump pointer (vertices), including dead space
    std::size_t arenaDead_ = 0;      // freed vertices not yet reclaimed by a compaction
    void setupArenaVao();
    [[nodiscard]] std::uint32_t arenaAllocate(std::uint32_t verts);
    void arenaFree(std::uint32_t base, std::uint32_t verts);
    void arenaCompact(std::size_t newCapacity = 0);  // 0: keep the size
    void arenaMaybeShrink();                          // gives the memory back when far fewer vertices are live than the buffer holds
    void arenaGrow(std::size_t needed);
    gl::GLuint lineVao_ = 0;
    gl::GLuint lineVbo_ = 0;

    std::unordered_map<SectionKey, GpuSection, SectionKeyHash> sections_;
    std::unordered_set<SectionKey, SectionKeyHash> meshRequested_;  // asked for, or done (empty meshes included)
    std::unordered_set<SectionKey, SectionKeyHash> meshPending_;    // asked for and not yet back from the workers (main thread only)
    std::unordered_map<SectionKey, std::uint32_t, SectionKeyHash> meshGen_;  // latest mesh request of each section: older results are dropped
    std::unordered_set<ChunkPos, ChunkPosHash> chunkRequested_;
    // Chunks asked for only so the LODs can have their columns (see the fill pass in update()): the chunk is dropped, the
    // summary is kept by the LOD store. Fill radius in chunks, 0: off (GameOptions::lodRealRadius).
    std::unordered_set<ChunkPos, ChunkPosHash> lodFill_;
    std::atomic<int> lodFillRadius_{0};
    // The tiles of the fill that were handed out (a tile is kFillTile x kFillTile chunks, made by one job through a window
    // of its own; see the fill pass in update()). A tile is asked for once: what it makes is in the LOD store afterwards.
    std::unordered_set<ChunkPos, ChunkPosHash> lodFillTiles_;
    std::atomic<int> lodFillTileJobs_{0};  // (the tiles being made now: the fill only hands out a few at a time)
    // The world's LOD columns on disk (world/lod_store.hpp): the fill writes what it makes here and reads it back next
    // time, so a place is generated once.
    world::LodStore lodStore_;
    std::filesystem::path lodRoot_;       // the world folder the store is opened under (the LOD folder of each dimension sits in it)
    bool lodWritable_ = false;
    int dimension_ = 0;
    long lodFillRead_ = 0;  // summaries the fill took from the store instead of generating (main thread only)
    // The regions of the LOD folder the fill has already read, this session: a region is read once, whole, and its chunks
    // are then in the LOD store like any other.
    int lodFillRest_ = 0;  // frames before the LOD fill scans again
    const Structures* structures_ = nullptr;  // the buildings of the open dimension (null: none)
    std::vector<ChunkPos> lodStructureQueue_;  // structure chunks still to make for the LODs, nearest first
    std::size_t lodStructureNext_ = 0;
    std::unordered_set<ChunkPos, ChunkPosHash> lodStructureAsked_;  // chunks already asked for or known empty
    int lodStructureCenterX_ = 1 << 30, lodStructureCenterZ_ = 1 << 30, lodStructureRadius_ = -1;
    std::chrono::steady_clock::time_point lodRegionWritten_{};  // the last LOD region file written during play
    std::unordered_set<long long> lodRegionsRead_;
    std::unordered_set<ChunkPos, ChunkPosHash> lightRequested_;                // light job asked for, not applied yet
    std::unordered_map<ChunkPos, std::uint32_t, ChunkPosHash> lightStamps_;     // latest light request of each chunk
    std::unordered_map<ChunkPos, std::uint32_t, ChunkPosHash> editStamps_;
    int batchDepth_ = 0;
    std::unordered_map<SectionKey, int, SectionKeyHash> editRemesh_;  // sections whose remesh after a batch is with a worker, and how many times it came back stale
    bool remote_ = false;
    std::mutex remoteMutex_;
    std::vector<std::pair<ChunkPos, std::shared_ptr<Chunk>>> remoteChunks_;
    std::vector<std::pair<ChunkPos, ChunkLightPatch>> remoteLights_;
    std::vector<ChunkPos> remoteForgets_;
    std::vector<SectionKey> batchTouched_;
    std::unordered_set<ChunkPos, ChunkPosHash> batchLight_;

    mutable std::mutex resultsMutex_;
    std::vector<ChunkResult> chunkResults_;
    std::vector<LightResult> lightResults_;
    std::deque<MeshResult> meshResults_;

    std::atomic<int> playerChunkX_{0};
    std::atomic<int> playerChunkZ_{0};
    std::atomic<int> wantedRadius_{0};
    std::atomic<int> generating_{0};   // chunk jobs not finished
    std::atomic<int> meshing_{0};      // mesh jobs not finished
    std::atomic<int> lighting_{0};     // light jobs not finished
    enum Stage { kStageTerrain, kStageDecorate, kStageLight, kStageMesh, kStagePack, kStageCount };
    std::array<std::atomic<std::int64_t>, kStageCount> stageNanos_{};  // time the workers spent in each stage, and how many times
    std::array<std::atomic<long>, kStageCount> stageJobs_{};
    void addStageTime(Stage stage, std::chrono::steady_clock::time_point since) {
        stageNanos_[stage] += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - since).count();
        ++stageJobs_[stage];
    }
    void addStageMilliseconds(Stage stage, double milliseconds, long jobs) {
        stageNanos_[stage] += static_cast<std::int64_t>(milliseconds * 1.0e6);
        stageJobs_[stage] += jobs;
    }
    // The chunk pipeline's own counters (world/proto_window.hpp) into the stage timers: called once a frame on the main thread.
    void collectPipelineStats();
    float brightness_ = 0.5f;
    bool smoothLighting_ = true;
    bool cutoutLeaves_ = true;
    bool mergeVariants_ = false;
    gl::GLuint heldVao_ = 0, heldVbo_ = 0;
    int lastChunkX_ = 1 << 30;
    int lastChunkZ_ = 1 << 30;
    int lastRadius_ = -1;
    int readyCx_ = 1 << 30, readyCz_ = 1 << 30, readyFor_ = -1, readyRadius2_ = -1, readyAge_ = 0;  // (chunkCircleReady's last answer)
    // The zoom cone (setZoom). The request is the last call's; the sets are made from it when it changed (main thread) and read by the workers, who check a chunk against them
    // before they spend time on it.
    struct ZoomCone {
        double x = 0.0, z = 0.0;
        float dirX = 0.0f, dirZ = 1.0f, halfAngle = 0.0f;
        int reach = 0;
    };
    using ChunkSet = std::unordered_set<ChunkPos, ChunkPosHash>;
    ZoomCone zoomRequest_;
    int zoomReach_ = 0;                                   // the reach of the cone in force, in chunks: 0 when there is none
    std::array<int, 6> zoomKey_{-1, 0, 0, 0, 0, 0};       // what the sets were made for
    std::vector<std::pair<ChunkPos, int>> zoomOrder_;     // the chunks to generate, nearest first, with their squared distance (main thread)
    mutable std::mutex zoomMutex_;
    std::shared_ptr<const ChunkSet> zoomWanted_;          // the cone beyond the render distance: drawn
    std::shared_ptr<const ChunkSet> zoomGenerate_;        // and a ring of two chunks round it: generated, so that the light and the faces at the edges have their neighbours
    [[nodiscard]] bool inZoom(ChunkPos pos, bool generate) const;
    [[nodiscard]] bool drawable(int chunkX, int chunkZ) const;  // whether the chunk's sections are drawn (see the zoom)
    // The radius squared, in chunks, of the circle round the player's chunk in which every chunk has all its meshes (the LODs are cut out of that circle and no wider: a chunk the player
    // has just come to, which the workers have not finished, shows the LOD instead of a hole). At most `radius`; -1 when the player's own chunk is not there. Remembered for a few frames.
    [[nodiscard]] int chunkCircleReady(int radius);
    [[nodiscard]] bool chunkMeshed(ChunkPos pos) const;
    bool refreshZoom(int playerChunkX, int playerChunkZ, int renderDistance);  // true when the cone changed
    std::size_t meshBytes_ = 0;
    std::size_t quadsTotal_ = 0;
    RenderStats stats_;

    gl::GLuint queries_[3] = {0, 0, 0};
    int queryWrite_ = 0;
    int queriesInFlight_ = 0;
    bool measuring_ = false;
    int statTick_ = 0;
    // Chunks that were let go of, kept compressed (a few KB each) for when the player comes back or raises the Render Distance.
    ChunkCache chunkCache_{128u * 1024u * 1024u};
    std::vector<VisibleSection> visible_;  // reused every frame
    std::vector<VisibleSection> visibleScratch_;  // working space of sortByDistance
    std::array<double, 3> lastCameraPos_{};
    Frustum lastFrustum_{};
    // The chunks the last frame drew, made from visible_ only when isChunkVisible() asks for it (the
    // entity passes and mob spawning), not on every frame whether anything asks or not.
    mutable std::vector<std::uint8_t> visibleChunkGrid_;  // dense bitmap of the chunks in visible_, made on the first isChunkVisible() of a frame
    mutable int visibleChunkMinX_ = 0, visibleChunkMinZ_ = 0, visibleChunkW_ = 0, visibleChunkH_ = 0;
    mutable bool visibleChunksValid_ = false;
    double gpuMillis_ = 0.0;
    bool gpuTiming_ = false;

    // ---- Occlusion culling ------------------------------------------------------------------------------------------------------
    // Every section of the area around the player has a cell in a dense grid (x and z wrap, 128 chunks across, which is more than the
    // largest render distance needs) holding what the mesher said about how its six faces connect, and a pointer to its mesh when it
    // has one. Each frame the sections are walked from the camera's own outwards, through the faces that connect (a section that is
    // solid rock lets nothing pass), so a cave below the ground or a valley behind a hill is never drawn. A section that has not been
    // meshed yet counts as open, so nothing is ever hidden by something that is not known.
    static constexpr int kGridSize = 128;
    [[nodiscard]] static std::size_t gridIndex(int chunkX, int sectionY, int chunkZ) {
        return (static_cast<std::size_t>(chunkZ & (kGridSize - 1)) * kGridSize + static_cast<std::size_t>(chunkX & (kGridSize - 1))) * kSectionCount +
               static_cast<std::size_t>(sectionY);
    }
    std::vector<const GpuSection*> gridSection_;
    std::vector<std::uint64_t> gridVisibility_;
    std::vector<std::uint32_t> gridStamp_;  // the traversal that last reached each cell
    std::vector<std::uint8_t> gridIncoming_;   // faces a traversal entered the cell through (a set)
    std::vector<std::uint8_t> gridTravelled_;  // directions it has moved in to get there (a set): it never turns back on them
    std::uint32_t traversalStamp_ = 0;
    struct TraversalNode {
        std::uint32_t cell;  // index into the grid
        std::int32_t x, z;   // chunk
        std::int8_t y;       // section
        bool entry;          // the camera's own section: every face is open, and nothing led to it
    };
    std::vector<TraversalNode> traversal_;
    std::vector<const VisibleSection*> translucentOrder_;  // sections with see-through blocks, farthest first
    bool useOcclusion_ = true;
    void setGrid(const SectionKey& key, const GpuSection* section, std::uint64_t visibility);
    void collectVisibleByTraversal(const Camera& camera, const Frustum& frustum, float reach);
    void collectVisibleByScan(const Camera& camera, const Frustum& frustum, float reach);

    // ---- Drawing the lists with a few calls (OpenGL 4.3) --------------------------------------------------------------------------
    // One command per run of quads of a section (the same runs the one-by-one way draws), and one section offset per command, which the
    // vertex shader gets as an instanced attribute (the command's base instance picks it). All three passes go into the two buffers
    // before the first of them is drawn.
    struct IndirectCommand {
        std::uint32_t count, instanceCount, firstIndex;
        std::int32_t baseVertex;
        std::uint32_t baseInstance;
    };
    bool useMultiDraw_ = false;
    gl::GLuint arenaVaoInstanced_ = 0;
    gl::GLuint commandBuffer_ = 0;
    gl::GLuint offsetBuffer_ = 0;
    std::size_t commandBufferCapacity_ = 0, offsetBufferCapacity_ = 0;  // bytes
    std::vector<IndirectCommand> commands_;
    std::vector<float> commandOffsets_;
    gl::GLint uInstanced_ = -1;

    // ---- The light map as a 16 x 16 picture (sky light x block light), made again when the Brightness option or an effect changes ----------------
    gl::GLuint lightmapTex_ = 0;
    gl::GLint uLightmap_ = -1;
    float lightmapBrightness_ = -1.0f;
    float effectNightVision_ = 0.0f, effectDim_ = 1.0f;  // what the effects ask of the light (setEffectLight)
    float lightmapNightVision_ = -1.0f, lightmapDim_ = -1.0f;  // and what the picture was made with
    [[nodiscard]] bool lightmapStale() const {
        return lightmapBrightness_ != brightness_ || lightmapNightVision_ != effectNightVision_ || lightmapDim_ != effectDim_ || lightmapSkyChanged();
    }
    Matrix4f lastViewProj_ = Matrix4f::identity();
    float lastFarPlane_ = 512.0f;
    IrisPipeline* iris_ = nullptr;
    // The game's own pictures of the sun and of the moon's phase, for a pack's gbuffers_skytextured
    // (its `texture`): cut from the atlas the sky draws from, made only when a pack asks for them.
    Texture2D packSun_, packMoon_;
    int packMoonSlot_ = -1;
    void ensurePackCelestial();
    void updateLightmap();

    // Last so the workers stop (and are joined) before anything above them is destroyed.
    PriorityPool pool_;
};

}  // namespace falcon
