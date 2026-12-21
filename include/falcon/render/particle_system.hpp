#pragma once

// The particle engine (the game's ParticleEngine, and the SingleQuadParticle/TextureSheetParticle that every burst of the game is made of): the data of one particle,
// the pool it lives in with a hard cap, the tick maths, and the batch of quads one frame draws.
//
// A particle is a camera-facing (or flat) quad with a rectangle of a picture on it, a position and a velocity in blocks and ticks, a gravity and a drag, a lifetime, a
// size, a colour, an animated frame and whether it is lit by the world or drawn at full brightness. The engine ticks them with the world - twenty times a second, not
// once a frame - and draws them as one buffer sorted back to front, one pass per blend mode, tested against the world's depth so a particle behind a wall is hidden.
//
// The pictures come from the game's own assets: particles/<name>.json lists the sprites of a burst (`{"textures": ["minecraft:flame"]}`, or the frames of an
// animation in order) and textures/particle/<sprite>.png are the sprites themselves, all packed into one atlas as their names are first used (ParticleEngine's
// texture sheet). A burst whose name the game does not have, or a sprite that does not fit, is simply not drawn - nothing here is required for the world to run.
//
// This is also the mods' entry point: a mod asks for a named burst at a place with a velocity (spawn() below), or for the same burst at many places in one call
// (spawnBatch()), and gets back how many particles it was given. An emitter - a place that keeps putting particles out, one tick after another - is the other half
// of it and lives in render/particle_emitters.hpp.

#include "falcon/gfx/gl.hpp"
#include "falcon/gfx/texture.hpp"
#include "falcon/render/async_cull.hpp"
#include "falcon/render/camera.hpp"
#include "falcon/render/sprite_renderer.hpp"
#include "falcon/world/collision_shapes.hpp"  // Aabb: the boxes of the block shape a broken block throws its bits from

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace falcon {

class Level;
class ResourceManager;
class TextureArray2D;

// One particle, in the shape the game's Particle has: where it is, how it moves, how long it lives, what it looks like and how it is lit.
struct Particle {
    // Where its corners come from: square to the camera (almost all of them), or lying flat in the world's horizontal plane (a scorch mark, a ripple).
    enum class Facing : std::uint8_t { Billboard, Flat };
    // How it is blended over the world: alpha (the crumbs of a broken block, smoke) or added to it (flame, a spark, anything that glows).
    enum class Blend : std::uint8_t { Alpha, Additive };

    // How its size or its opacity changes over the ticks it lives: the same the whole way through (the game's own SingleQuadParticle, and what every particle
    // did before the curves existed), down to nothing, down slowly and then all at once, or up over the first fifth and down over the rest (a puff that blooms
    // and goes out).
    enum class Curve : std::uint8_t { Constant, Linear, Ease, FadeInOut, Snap };

    double x = 0.0, y = 0.0, z = 0.0;       // where it is now, in blocks
    double px = 0.0, py = 0.0, pz = 0.0;    // where it was at the last tick: the frame is drawn between the two (Particle.xo/yo/zo)
    double vx = 0.0, vy = 0.0, vz = 0.0;    // blocks a tick
    double age = 0.0;                       // ticks it has lived
    double lifetime = 20.0;                 // ticks it lives (a second)
    float gravity = 0.04f;                  // blocks a tick squared, taken off vy (Particle.tick's 0.04 times the type's own gravity)
    float gameGravity = -1.0f;              // >= 0: the game's own Particle.gravity factor (Particle.tick takes 0.04 * it off vy); < 0: use gravity above
    float drag = 0.98f;                     // what is left of its speed after a tick (Particle.friction)
    float restDrag = 0.7f;                  // ... for the two flat axes while it lies on the ground (Particle.tick's onGround damping): the landing friction
    float bounce = 0.0f;                    // what is left of the fall when it lands: 0 stops it there (the game's own), 0.4 hops and comes down again (the
                                            // bounce reflects the speed it arrives with, gravity of that tick included, before the tick's drag)
    // A pull towards a point, which is what turns a straight flight into an orbit (an emitter's ring or vortex): blocks a tick squared towards (ox, oy, oz).
    // 0 is no pull at all and no work done, so a particle that does not ask for one flies exactly as it did.
    double ox = 0.0, oy = 0.0, oz = 0.0;
    float pull = 0.0f;
    float size = 0.1f;                      // half the width of its picture, in blocks (SingleQuadParticle.getQuadSize)
    Curve sizeCurve = Curve::Constant;      // how that size changes from the tick it appears to the one it goes out
    std::array<float, 3> color{1.0f, 1.0f, 1.0f};  // multiplied into the picture (TerrainParticle dims its block's picture to 0.6 grey)
    // TerrainParticle's random quarter of the block picture: uo and vo of the game, each in [0, 3): the picture is cut into a 1/4-wide window at that place (and
    // the U direction is reversed). Negative: not a terrain particle; a block picture is then cut into the 4 x 4 quarter cells its layer holds.
    float texU = -1.0f, texV = 0.0f;
    float alpha = 1.0f;
    Curve alphaCurve = Curve::Constant;     // ... and how its opacity does
    // The picture: a rectangle of the particle atlas (`sheet` picks the set its frames are in, `frame` which of them), or `layer` of the block pictures when
    // that is not negative - a broken block's bits are made of the block's own "particle" texture, not of a particle picture.
    int sheet = -1;
    int frame = 0;
    int frameCount = 1;
    int frameTicks = 1;    // ticks one frame of the set is shown (the game's animation frametime, one tick unless the data says otherwise)
    bool lifeFrames = false;  // choose the frame by age over lifetime (SpriteSet.get(age, lifetime)), not a new frame every frameTicks
    int layer = -1;
    std::uint8_t sky = 15, block = 0;  // the light of the block it is in (Particle.getLightColor)
    bool fullBright = false;           // drawn at its own brightness, whatever light is there (flame, lava, a spark)
    bool collide = false;              // hasPhysics: lands on the blocks round it instead of falling through them (Particle.move)
    bool onGround = false;             // landed this tick (Particle.move: the fall was stopped going down); slows the flat axes by restDrag
    bool stoppedByCollision = false;   // Particle.move: a fall into a floor stopped short: it stays where it is from then on
    bool speedUpWhenYMotionIsBlocked = false;  // Particle.tick: speed up across the ground when the fall was stopped (BaseAshSmokeParticle)
    Facing facing = Facing::Billboard;
    Blend blend = Blend::Alpha;
    bool critTint = false;             // CritParticle.tick: green and blue fade (0.96 and 0.9 a tick), turning the star golden as it falls

    [[nodiscard]] bool alive() const { return age < lifetime; }
    // What a curve leaves `t` of the way through a life (0 when it appears, 1 at the end). Constant is exactly 1.0 everywhere, so a particle that asks for no
    // curve is drawn with the size and the opacity it was given, to the last bit - which is what keeps a broken block's bits identical to before.
    [[nodiscard]] static float lifeFactor(Curve curve, double t);
    // The size and the opacity this particle is drawn with now: what the curves above do to the two it was made with.
    [[nodiscard]] float sizeFactor() const { return lifeFactor(sizeCurve, lifetime > 0.0 ? age / lifetime : 1.0); }
    [[nodiscard]] float alphaFactor() const { return lifeFactor(alphaCurve, lifetime > 0.0 ? age / lifetime : 1.0); }
};

// The sprite list of one particle name: the frames of its animation, in order (particles/<name>.json's "textures", one rect of the atlas each).
struct ParticleSprite {
    float u0 = 0.0f, v0 = 0.0f, u1 = 0.0f, v1 = 0.0f;
};
struct ParticleSprites {
    std::vector<ParticleSprite> frames;
};

// What a caller asks the engine for: a named particle, where and how fast it goes, how long it lives, what it looks like, and how it moves from then on. The
// defaults are the game's own SingleQuadParticle - a particle that falls at 0.04 a tick, keeps 0.98 of its speed and keeps its full size and opacity to the end
// - so a burst that says nothing but where it is behaves exactly as it did before any of this existed. (The mod ABI's burst, ModParticleBurst, is the same
// fields with fewer of them.)
struct ParticleBurst {
    std::string_view name;                  // particles/<name>.json in this game's assets ("flame", "smoke"); unused when `layer` says otherwise
    double x = 0.0, y = 0.0, z = 0.0;
    double vx = 0.0, vy = 0.0, vz = 0.0;    // blocks a tick
    int count = 1;
    float spread = 0.0f;                    // +/- blocks round (x, y, z)
    float speed = 0.0f;                     // +/- blocks a tick added to the velocity on each axis
    float lifetime = 1.0f;                  // seconds (0: one)
    float size = 0.1f;                      // half the width of its picture in blocks (0: 0.1, which is the game's 0.2 across)
    std::array<float, 3> colour{1.0f, 1.0f, 1.0f};  // multiplied into the picture
    float alpha = 1.0f;                     // how opaque it is before its curve takes its share (1: as opaque as the picture)
    bool fullBright = false;                // drawn at its own brightness, whatever light is there
    int layer = -1;                         // the block picture to draw it out of (a broken block's bits); -1: the name's sprites
    // How it moves after it is put there.
    float gravity = 0.04f;
    float drag = 0.98f;
    float groundDrag = 0.7f;                // what is left of its speed across the ground once it has landed (Particle.restDrag)
    float bounce = 0.0f;                    // what is left of the fall when it lands (0: it stops there)
    bool collide = false;                   // lands on the blocks below it instead of falling through them
    Particle::Curve sizeCurve = Particle::Curve::Constant;
    Particle::Curve alphaCurve = Particle::Curve::Constant;
    Particle::Blend blend = Particle::Blend::Alpha;
    Particle::Facing facing = Particle::Facing::Billboard;
};

// One place a batch puts particles: where, and the tint the particles given to it get (a display's own colour; white for one that does not say). A mod that has
// hundreds of them asks once instead of once per particle.
struct ParticlePlace {
    double x = 0.0, y = 0.0, z = 0.0;
    std::array<float, 3> colour{1.0f, 1.0f, 1.0f};
};

// The sprite ids a particles/<name>.json lists ("minecraft:flame", ...), in the order it lists them; empty for a file that is not a particle definition. Free so a
// test can read one without any assets or OpenGL.
[[nodiscard]] std::vector<std::string> parseParticleTextureList(std::string_view json);

class ParticleSystem {
public:
    // The engine's hard cap (ParticleEngine's own limit): past it the oldest particle is dropped, so a runaway burst - a mod that asks for a hundred thousand of
    // them every tick - costs a bounded amount of memory and time instead of taking the client down with it.
    static constexpr std::size_t kMaxParticles = 16384;

    ParticleSystem() = default;
    ~ParticleSystem();
    ParticleSystem(const ParticleSystem&) = delete;
    ParticleSystem& operator=(const ParticleSystem&) = delete;

    // The program and the buffers of the batch (needs the GL context: call it once the window exists). The atlas of pictures is made the first time a burst asks
    // for a sprite that has not been loaded yet, so a run that never spawns a particle costs nothing.
    void init();
    // Where particles/*.json and textures/particle/*.png are read from (the resource packs in use included). Not owned.
    void setResources(const ResourceManager* resources) { resources_ = resources; }
    // What lights a particle that is not full bright: the sky and block light (0..15) of a block. The session gives the world's own (lightAtWithCarried, so a torch
    // in the hand lights the particles round the player too). Without one, sky 15 and no block light.
    void setLightSource(std::function<void(int x, int y, int z, int& sky, int& block)> light) { light_ = std::move(light); }
    // How much the Brightness option lifts the dark end of the light, as the entities use it (entityLightColor).
    void setBrightness(float gamma) { gamma_ = gamma; }

    // A burst of a named particle, the game's ParticleEngine.add and a mod's one call: `count` particles round (x, y, z) within +/- `spread` blocks of it, each
    // going at (vx, vy, vz) blocks a tick plus up to +/- `speed` of it per axis, living `lifetime` seconds (0: one), `size` blocks across (0: 0.2, the game's usual
    // particle), tinted `colour` (multiplied into the picture), and either lit by the world or drawn at `fullBright`. Returns how many were given a place: none if the
    // name has no sprites in this game's assets.
    std::size_t spawn(std::string_view name, double x, double y, double z, double vx, double vy, double vz, int count, float spread, float speed, float lifetime,
                      float size, const std::array<float, 3>& colour, bool fullBright);
    // The same burst with everything it can say (the physics of each particle, its curves, how it is blended and faced): what the emitters below and the mod
    // ABI ask for. One call, whatever the count.
    std::size_t spawn(const ParticleBurst& burst);
    // A burst at many places at once: `burst.count` particles at each of `places`, each place with the tint it was given. One call for hundreds of places (a
    // display's worth of them): the loop and the sprite lookup happen once, and no host call is made per particle or per place. Returns how many were given a
    // place, 0 when the name has no sprites in this game's assets.
    std::size_t spawnBatch(const ParticleBurst& burst, const ParticlePlace* places, std::size_t placeCount);
    std::size_t spawnBatch(const ParticleBurst& burst, const std::vector<ParticlePlace>& places) { return spawnBatch(burst, places.data(), places.size()); }
    // A particle the caller made itself, added as it is (ParticleEngine.add's Particle): what the bits of a broken block and a mod with a picture of its own use.
    void add(const Particle& particle);
    // The bits a broken block throws, out of the block's own "particle" picture (`layer` of the block texture array) dimmed to `tint`: one for every quarter
    // cell of the block's shape, thrown away from the middle and living a fifth of a second to two (TerrainParticle).
    // TerrainParticle / ClientLevel.addDestroyBlockEffect: the bits a broken block throws, out of the picture of layer `layer`, dimmed by the block's tint.
    // `shapeBoxes` are the boxes of the block's shape (in block space): each is cut into cells a quarter block wide (at least two along every axis), and
    // every cell throws one particle from its middle, away from the middle of the block (the game's 0.25 grid, min(1, span) and at least 2).
    std::size_t spawnTerrainParticles(int x, int y, int z, int layer, std::uint32_t blockTint, const std::vector<Aabb>& shapeBoxes);
    // The stars of a critical hit (the animate packet's action 1 and 2): TrackingEmitter's three ticks of particles inside the
    // entity's box, each a CritParticle (falling fast, a few ticks long, a random grey tint that turns yellow; magic is the
    // enchanted hit: the same particle tinted green). `x, y, z` is the bottom middle of the entity, width and height its box.
    std::size_t spawnAttack(double x, double y, double z, double width, double height, bool magic);
    // One particle of a named set created the way SingleQuadParticle is: the game's Particle(x, y, z, xSpeed, ySpeed, zSpeed) scatter (a random
    // jitter of +/-0.4 on each axis, made a unit vector and given a speed of (nextFloat + nextFloat + 1) * 0.15 * 0.4, then 0.1 up), the base
    // lifetime of 4 / (nextFloat * 0.9 + 0.1) ticks and a quad 0.1 * (nextFloat * 0.5 + 0.5) * 2 wide. What a named server burst makes.
    std::size_t spawnNamed(std::string_view name, double x, double y, double z, double xs, double ys, double zs, bool force = false);
    // Whether a particle the game adds through ClientLevel.addParticle is let in (distance and the Particles option: ClientLevel.doAddParticle). Without one,
    // every particle that asks is let in (the mods, and tests). Terrain particles never ask.
    void setSpawnPolicy(std::function<bool(double, double, double)> policy) { spawnPolicy_ = std::move(policy); }

    // One game tick (a twentieth of a second): age, gravity, drag, the move and what it lands on, the animation frame, and the light of the block it is in. `level`
    // is what a colliding particle lands on (null: it falls through everything).
    void tick(const Level* level);
    // Starts culling and sorting the particles on the culling worker while the frame thread draws the terrain; render() takes the
    // result back. Call it at the start of the frame with the camera it will be drawn with (render() still works without it: it then
    // does the culling and sorting itself).
    void beginFrame(const Matrix4f& viewProj, const std::array<double, 3>& cameraPosition, float partialTick);
    // Draws the batch as the camera sees it, `partialTick` of the way into the next tick (the frame is drawn between this tick and that one). Sorted back to front,
    // blended over the world (which must already be drawn), tested against its depth, one pass per blend mode. `blockPictures` is the world's block texture array
    // (a broken block's bits) and `lightmap` the world's light map (a full bright particle never samples it, but the program binds it either way).
    void render(const Matrix4f& viewProj, const std::array<double, 3>& cameraPosition, const std::array<float, 3>& fogColor, const std::array<float, 2>& fogRange,
                const TextureArray2D& blockPictures, gl::GLuint lightmap, float partialTick);

    void clear();
    [[nodiscard]] std::size_t count() const { return particles_.size(); }
    // How many the cap has thrown away since the run started (a runaway mod's particles, or a very busy fight).
    [[nodiscard]] std::size_t dropped() const { return dropped_; }
    // The live particles, for a test to look at what the tick maths did. Not to be held on to.
    [[nodiscard]] const std::vector<Particle>& particles() const { return particles_; }
    // Whether this game's assets have the sprites of a particle name (it is read on the first ask, and remembered).
    [[nodiscard]] bool hasSprites(std::string_view name);
    // The sprite set of a particle name, read from the assets the first time it is asked for (-1 when this game has none): what an emitter needs once, so that
    // the particles it puts out do not each look the name up. Cheap after the first ask.
    [[nodiscard]] int sheetFor(std::string_view name);

private:
    // A small generator of its own, so one particle's flight does not disturb the world's randomness (WorldRenderer::bitRandom does the same for its bits).
    [[nodiscard]] float random();
    // The frames of a particle name, read from the assets the first time it is asked for (null when this game has none).
    const ParticleSprites* spritesFor(std::string_view name);
    bool loadSprites(const std::string& name);
    // The sprite set (`sheet`) and the frames of a name, looked up at most once per burst. False when this game has no sprites for it.
    bool resolveSheet(std::string_view name, int& sheet, int& frames);
    // `count` particles of the burst round one place, with the tint given: the loop that spawn() and spawnBatch() both run.
    std::size_t emitAt(const ParticleBurst& burst, double x, double y, double z, const std::array<float, 3>& colour, int count, int sheet, int frames);
    // Particle(ClientLevel, x, y, z, xSpeed, ySpeed, zSpeed)'s scatter: turns the speed asked for into the velocity the particle really gets.
    void scatterVelocity(double xs, double ys, double zs, double& vx, double& vy, double& vz);
    [[nodiscard]] int randomInt(int bound);
    void moveParticle(Particle& p, const Level* level);
    // Packs one decoded sprite into the atlas (a tall picture - frames one under another - is split into its frames first, as the stitcher does).
    void packSprite(const Image& image, std::vector<ParticleSprite>& frames);
    void dropOldest(std::size_t room);
    void push(Particle particle);
    void refreshLight(Particle& particle) const;
    // Culls the particles outside the frustum (pulled back three blocks) and sorts the rest back to front into the two blend lists.
    void buildOrder(const Frustum& frustum, const std::array<double, 3>& cameraPosition, float partialTick, std::vector<std::uint32_t>& alpha,
                    std::vector<std::uint32_t>& additive);
    // Stops the culling worker and forgets a result that has not been drawn: called before the particle list is changed.
    void quiesce();

    SpriteRenderer sprites_;                      // the batch itself: one buffer, one draw call a frame for each blend mode
    Texture2D atlas_;                             // the pictures of every particle name used so far, side by side
    int atlasX_ = 0, atlasY_ = 0, atlasRowHeight_ = 0;
    const ResourceManager* resources_ = nullptr;
    std::vector<Particle> particles_;
    std::vector<std::uint32_t> pendingOrder_;     // scratch order used while the list is sorted
    std::vector<std::uint32_t> alphaOrder_;       // the visible alpha particles, back to front
    std::vector<std::uint32_t> additiveOrder_;    // the visible additive ones
    std::vector<std::uint32_t> pendingAlpha_;     // where the worker puts the next frame's lists
    std::vector<std::uint32_t> pendingAdditive_;
    std::vector<float> distances_;                // squared distance from the camera, for that sort
    CullWorker cullWorker_;
    Frustum frameFrustum_{};
    std::array<double, 3> frameCamera_{};
    float framePartial_ = 0.0f;
    std::uint64_t geometryVersion_ = 0;
    std::uint64_t cullVersion_ = 0;
    bool cullPending_ = false;
    std::vector<std::unique_ptr<ParticleSprites>> sheets_;  // (unique: a particle keeps the index of its set, not an address that could move)
    std::unordered_map<std::string, std::uint32_t> sheetIndex_;
    std::unordered_map<std::string, std::uint32_t> missing_;  // names with no sprites here, so a bad name is not read again every tick
    std::function<void(int, int, int, int&, int&)> light_;
    std::function<bool(double, double, double)> spawnPolicy_;
    std::size_t dropped_ = 0;
    unsigned seed_ = 12345u;
    float gamma_ = 0.0f;
    // TrackingEmitter: a crit hit's three ticks of stars, the entity's box followed from tick to tick.
    struct AttackEmitter { double x = 0.0, y = 0.0, z = 0.0, width = 0.6, height = 1.8; bool magic = false; int ticksLeft = 0; int sheet = -1; int frames = 1; };
    std::vector<AttackEmitter> attackEmitters_;
    std::size_t emitAttackRound(AttackEmitter& emitter);
};

}  // namespace falcon
