#include "falcon/render/particle_system.hpp"

#include "falcon/assets/image.hpp"
#include "falcon/assets/resource_location.hpp"
#include "falcon/assets/resource_manager.hpp"
#include "falcon/render/hand_renderer.hpp"  // entityLightColor: the light of a block, the same one the entities round it are drawn with
#include "falcon/util/log.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/player.hpp"  // collideAabb: Particle.move's collision with the world's block shapes

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <optional>

#include <nlohmann/json.hpp>

namespace falcon {
namespace {

// The atlas every particle picture is packed into: one texture, so a whole frame of particles is one draw call per blend mode. The game's sprite atlas is made
// the same way (its stitcher lays the small pictures side by side); 1024 is far more than the 300 sprites of 26.3 need (about 90 thousand pixels of them), so it
// never has to be grown - the pictures are added as particle names are first used, and one that would not fit is dropped with a line in the log.
constexpr int kAtlasSize = 1024;

// A tall sprite is a picture of frames one under another (vibration.png is 18x126: seven 18x18 frames, animated once a tick by its .mcmeta), as the game's
// texture stitcher reads it. Anything else is a single frame.
constexpr int kMaxFramesPerSprite = 64;

std::string stripNamespace(const std::string& id) {
    const std::size_t colon = id.find(':');
    return colon == std::string::npos ? id : id.substr(colon + 1);
}

}  // namespace

std::vector<std::string> parseParticleTextureList(std::string_view json) {
    std::vector<std::string> textures;
    const nlohmann::json parsed = nlohmann::json::parse(json.begin(), json.end(), nullptr, false);
    if (parsed.is_discarded() || !parsed.is_object()) return textures;
    const auto found = parsed.find("textures");
    if (found == parsed.end() || !found->is_array()) return textures;
    for (const nlohmann::json& entry : *found) {
        if (entry.is_string()) textures.push_back(entry.get<std::string>());
    }
    return textures;
}

ParticleSystem::~ParticleSystem() {
    cullWorker_.stop();  // (the worker reads the particle list; nothing may outlive it)
}

void ParticleSystem::quiesce() {
    cullWorker_.wait();
    cullPending_ = false;
    ++geometryVersion_;
}

void ParticleSystem::clear() {
    quiesce();
    particles_.clear();
    attackEmitters_.clear();
}

float Particle::lifeFactor(Curve curve, double t) {
    const double u = std::clamp(t, 0.0, 1.0);
    switch (curve) {
        case Curve::Linear: return static_cast<float>(1.0 - u);  // a steady shrink or fade from the moment it appears
        case Curve::Ease: return static_cast<float>(1.0 - u * u);  // holds its size, then gives it all up at the end
        case Curve::FadeInOut:  // blooms over the first fifth of its life, then goes out over the rest
            return static_cast<float>(u < 0.2 ? u * 5.0 : 1.0 - (u - 0.2) / 0.8);
        case Curve::Snap: return static_cast<float>(std::min(1.0, u * 32.0));  // (CritParticle.getQuadSize: full size in the first ticks)
        case Curve::Constant: break;
    }
    return 1.0f;
}

void ParticleSystem::init() {
    sprites_.init();
    // The atlas exists from the start, even before any particle picture has been read: a broken block's bits are drawn out of the block pictures and never need
    // it, but the program binds both pictures on every pass.
    atlas_ = Texture2D::empty(kAtlasSize, kAtlasSize, FilterMode::Nearest);
}

float ParticleSystem::random() {  // (Numerical Recipes' linear congruential generator, the same small one the world renderer's bits use)
    seed_ = seed_ * 1664525u + 1013904223u;
    return static_cast<float>((seed_ >> 8) & 0xFFFFu) / 65535.0f;
}

int ParticleSystem::randomInt(int bound) {
    if (bound <= 0) return 0;
    return static_cast<int>(random() * static_cast<float>(bound)) % bound;
}

// Particle(ClientLevel, x, y, z, xSpeed, ySpeed, zSpeed): the scatter every particle the 26.3 bytecode makes through that constructor gets. The speed asked for is
// jittered by up to 0.4 a tick on each axis (a float), made into a unit vector, given a speed of (nextFloat + nextFloat + 1) * 0.15 * 0.4 and 0.1 up.
void ParticleSystem::scatterVelocity(double xs, double ys, double zs, double& vx, double& vy, double& vz) {
    double xd = xs + static_cast<double>((random() * 2.0f - 1.0f) * 0.4f);
    double yd = ys + static_cast<double>((random() * 2.0f - 1.0f) * 0.4f);
    double zd = zs + static_cast<double>((random() * 2.0f - 1.0f) * 0.4f);
    const double speed = static_cast<double>((random() + random() + 1.0f) * 0.15f);
    const double length = std::sqrt(xd * xd + yd * yd + zd * zd);
    vx = xd / length * speed * static_cast<double>(0.4f);
    vy = yd / length * speed * static_cast<double>(0.4f) + static_cast<double>(0.1f);
    vz = zd / length * speed * static_cast<double>(0.4f);
}

void ParticleSystem::packSprite(const Image& image, std::vector<ParticleSprite>& frames) {
    if (image.empty() || image.width <= 0 || image.height <= 0) return;
    // The frames of the picture: one, or several stacked under each other.
    int count = 1;
    if (image.height > image.width && image.height % image.width == 0) {
        count = std::min(image.height / image.width, kMaxFramesPerSprite);
    }
    const int w = image.width, h = image.height / count;
    for (int frame = 0; frame < count; ++frame) {
        const int top = frame * h;
        ParticleSprite sprite;
        // A shelf: pictures side by side along a row (the tallest of them sets the row's height), a new row when one does not fit.
        if (atlasX_ + w > kAtlasSize) {
            atlasX_ = 0;
            atlasY_ += atlasRowHeight_;
            atlasRowHeight_ = 0;
        }
        if (atlasY_ + h > kAtlasSize) {
            static bool warned = false;
            if (!warned) {
                warned = true;
                falcon::log::line("particles: the sprite atlas (%dx%d) is full; the pictures after this one are not drawn\n", kAtlasSize, kAtlasSize);
            }
            return;
        }
        Image piece;
        piece.width = w;
        piece.height = h;
        piece.rgba.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u);
        for (int row = 0; row < h; ++row) {
            const std::size_t from = (static_cast<std::size_t>(top + row) * static_cast<std::size_t>(image.width)) * 4u;
            std::copy_n(image.rgba.begin() + static_cast<std::ptrdiff_t>(from), static_cast<std::size_t>(w) * 4u,
                        piece.rgba.begin() + static_cast<std::ptrdiff_t>(static_cast<std::size_t>(row) * static_cast<std::size_t>(w) * 4u));
        }
        atlas_.upload(atlasX_, atlasY_, piece);
        // Texture coordinates of this codebase run from the picture's top (a block model's own v is used as it is: an image is uploaded row by row from
        // the bottom of the texture, so its first row ends up at the low coordinate). The quad's first corner is its bottom one, so the bottom edge of
        // the picture is the higher coordinate here.
        sprite.u0 = static_cast<float>(atlasX_) / static_cast<float>(kAtlasSize);
        sprite.u1 = static_cast<float>(atlasX_ + w) / static_cast<float>(kAtlasSize);
        sprite.v0 = static_cast<float>(atlasY_ + h) / static_cast<float>(kAtlasSize);
        sprite.v1 = static_cast<float>(atlasY_) / static_cast<float>(kAtlasSize);
        frames.push_back(sprite);
        atlasX_ += w;
        atlasRowHeight_ = std::max(atlasRowHeight_, h);
    }
}

bool ParticleSystem::loadSprites(const std::string& name) {
    if (resources_ == nullptr) return false;
    // particles/<name>.json: the sprite ids of the burst, in the order it plays them (ParticleEngine's ParticleProvider, built from this file for every name).
    const std::optional<std::string> text = resources_->readText(ResourceLocation("minecraft", "particles/" + name + ".json"));
    if (!text) return false;
    const std::vector<std::string> ids = parseParticleTextureList(*text);
    if (ids.empty()) return false;
    if (atlas_.id() == 0) atlas_ = Texture2D::empty(kAtlasSize, kAtlasSize, FilterMode::Nearest);  // (a run that draws without init(), for a test)
    auto sheet = std::make_unique<ParticleSprites>();
    for (const std::string& id : ids) {
        const std::string path = stripNamespace(id);
        // A redundant "particle/" in the id would double the folder; the game's own ids never have one.
        const std::string file = path.rfind("particle/", 0) == 0 ? path : "particle/" + path;
        const std::size_t colon = id.find(':');
        const std::string ns = colon == std::string::npos ? "minecraft" : id.substr(0, colon);
        const auto bytes = resources_->readBytes(ResourceLocation(ns, "textures/" + file + ".png"));
        if (!bytes) continue;
        const std::optional<Image> image = decodePng(*bytes);
        if (!image) continue;
        packSprite(*image, sheet->frames);
    }
    if (sheet->frames.empty()) return false;
    sheetIndex_[name] = static_cast<std::uint32_t>(sheets_.size());
    sheets_.push_back(std::move(sheet));
    return true;
}

const ParticleSprites* ParticleSystem::spritesFor(std::string_view name) {
    const std::string key(name);
    const auto known = sheetIndex_.find(key);
    if (known != sheetIndex_.end()) return sheets_[known->second].get();
    if (missing_.find(key) != missing_.end()) return nullptr;
    if (!loadSprites(key)) {
        missing_[key] = 0;
        return nullptr;
    }
    return sheets_[sheetIndex_[key]].get();
}

bool ParticleSystem::hasSprites(std::string_view name) { return spritesFor(name) != nullptr; }

void ParticleSystem::dropOldest(std::size_t room) {
    if (particles_.size() <= room) return;
    const std::size_t excess = particles_.size() - room;
    particles_.erase(particles_.begin(), particles_.begin() + static_cast<std::ptrdiff_t>(excess));
    dropped_ += excess;
}

void ParticleSystem::refreshLight(Particle& particle) const {
    if (light_) {
        int sky = 15, block = 0;
        light_(static_cast<int>(std::floor(particle.x)), static_cast<int>(std::floor(particle.y)), static_cast<int>(std::floor(particle.z)), sky, block);
        particle.sky = static_cast<std::uint8_t>(std::clamp(sky, 0, 15));
        particle.block = static_cast<std::uint8_t>(std::clamp(block, 0, 15));
    }
}

void ParticleSystem::push(Particle particle) {
    if (particle.sheet < 0 && particle.layer < 0) return;  // nothing to draw it with: not worth a place in the pool
    if (particle.sheet >= 0) {
        const ParticleSprites& sheet = *sheets_[static_cast<std::size_t>(particle.sheet)];
        particle.frameCount = std::max<int>(1, static_cast<int>(sheet.frames.size()));
        particle.frame = particle.frame % particle.frameCount;
    }
    if (light_ != nullptr && !particle.fullBright) refreshLight(particle);
    // The cap: room for one more means the oldest goes (ParticleEngine's own limit, which drops them the same way).
    dropOldest(kMaxParticles - 1);
    particles_.push_back(particle);
}

void ParticleSystem::add(const Particle& particle) {
    quiesce();
    Particle copy = particle;
    if (copy.px == 0.0 && copy.py == 0.0 && copy.pz == 0.0) {  // (made by hand, without a "where it was": it starts where it is)
        copy.px = copy.x;
        copy.py = copy.y;
        copy.pz = copy.z;
    }
    push(copy);
}

bool ParticleSystem::resolveSheet(std::string_view name, int& sheet, int& frames) {
    if (name.empty() || spritesFor(name) == nullptr) return false;
    const auto found = sheetIndex_.find(std::string(name));
    if (found == sheetIndex_.end()) return false;
    sheet = static_cast<int>(found->second);
    frames = std::max<int>(1, static_cast<int>(sheets_[found->second]->frames.size()));
    return true;
}

int ParticleSystem::sheetFor(std::string_view name) {
    int sheet = -1, frames = 1;
    return resolveSheet(name, sheet, frames) ? sheet : -1;
}

std::size_t ParticleSystem::emitAt(const ParticleBurst& burst, double x, double y, double z, const std::array<float, 3>& colour, int count, int sheet, int frames) {
    if (count <= 0) return 0;
    const float half = burst.size > 0.0f ? burst.size : 0.1f;                    // half the width of the quad, in blocks
    const double life = static_cast<double>(burst.lifetime > 0.0f ? burst.lifetime : 1.0f) * 20.0;  // (a game tick is a twentieth of a second)
    // A single call never puts in more than a whole pool: the cap would drop them again as fast as they came, and counting them here is honest about it.
    const std::size_t given = std::min<std::size_t>(static_cast<std::size_t>(count), kMaxParticles);
    for (std::size_t i = 0; i < given; ++i) {
        Particle p;
        p.x = p.px = x + static_cast<double>((random() * 2.0f - 1.0f) * burst.spread);
        p.y = p.py = y + static_cast<double>((random() * 2.0f - 1.0f) * burst.spread);
        p.z = p.pz = z + static_cast<double>((random() * 2.0f - 1.0f) * burst.spread);
        p.vx = burst.vx + static_cast<double>((random() * 2.0f - 1.0f) * burst.speed);
        p.vy = burst.vy + static_cast<double>((random() * 2.0f - 1.0f) * burst.speed);
        p.vz = burst.vz + static_cast<double>((random() * 2.0f - 1.0f) * burst.speed);
        p.age = 0.0;
        p.lifetime = life;
        p.size = half;
        p.gravity = burst.gravity;
        p.drag = burst.drag;
        p.restDrag = burst.groundDrag;
        p.bounce = burst.bounce;
        p.collide = burst.collide;
        p.sizeCurve = burst.sizeCurve;
        p.alphaCurve = burst.alphaCurve;
        p.blend = burst.blend;
        p.facing = burst.facing;
        p.color = colour;
        p.alpha = burst.alpha;
        p.sheet = sheet;
        p.frameCount = frames;
        p.frame = 0;
        p.layer = burst.layer;
        p.fullBright = burst.fullBright;
        push(p);
    }
    return given;
}

std::size_t ParticleSystem::spawn(std::string_view name, double x, double y, double z, double vx, double vy, double vz, int count, float spread, float speed,
                                  float lifetime, float size, const std::array<float, 3>& colour, bool fullBright) {
    ParticleBurst burst;
    burst.name = name;
    burst.x = x;
    burst.y = y;
    burst.z = z;
    burst.vx = vx;
    burst.vy = vy;
    burst.vz = vz;
    burst.count = count;
    burst.spread = spread;
    burst.speed = speed;
    burst.lifetime = lifetime;
    burst.size = size;
    burst.colour = colour;
    burst.fullBright = fullBright;
    return spawn(burst);
}

std::size_t ParticleSystem::spawn(const ParticleBurst& burst) {
    quiesce();
    if (burst.count <= 0) return 0;
    int sheet = -1, frames = 1;
    if (burst.layer < 0 && !resolveSheet(burst.name, sheet, frames)) return 0;
    return emitAt(burst, burst.x, burst.y, burst.z, burst.colour, burst.count, sheet, frames);
}

std::size_t ParticleSystem::spawnBatch(const ParticleBurst& burst, const ParticlePlace* places, std::size_t placeCount) {
    quiesce();
    if (burst.count <= 0 || places == nullptr || placeCount == 0) return 0;
    // The sprite set is looked up once for the whole batch: a hundred places with a burst each still costs one lookup (and no host call at all).
    int sheet = -1, frames = 1;
    if (burst.layer < 0 && !resolveSheet(burst.name, sheet, frames)) return 0;
    std::size_t given = 0;
    for (std::size_t i = 0; i < placeCount; ++i) {
        given += emitAt(burst, places[i].x, places[i].y, places[i].z, places[i].colour, burst.count, sheet, frames);
    }
    return given;
}

std::size_t ParticleSystem::spawnTerrainParticles(int x, int y, int z, int layer, std::uint32_t blockTint, const std::vector<Aabb>& shapeBoxes) {
    quiesce();
    if (layer < 0 || shapeBoxes.empty()) return 0;
    // TerrainParticle: the block's picture dimmed to 0.6 and multiplied by its tint (0xRRGGBB; white when it has none).
    const auto channel = [](std::uint32_t c) { return static_cast<float>(c) / 255.0f; };
    const std::array<float, 3> colour = {0.6f * channel((blockTint >> 16) & 0xFFu), 0.6f * channel((blockTint >> 8) & 0xFFu),
                                         0.6f * channel(blockTint & 0xFFu)};
    std::size_t added = 0;
    for (const Aabb& box : shapeBoxes) {
        // ClientLevel.addDestroyBlockEffect: the shape's boxes, each cut into a grid of quarter-block cells (a span is capped at 1, and there are always
        // at least two cells along an axis). Every cell throws one particle from its middle: away from the middle of the block (the cell fraction less
        // 0.5, not the block coordinate), through Particle's own scatter.
        const double ex = std::min(1.0, box.maxX - box.minX);
        const double ey = std::min(1.0, box.maxY - box.minY);
        const double ez = std::min(1.0, box.maxZ - box.minZ);
        const auto cells = [](double span) { return std::max(2, static_cast<int>(std::ceil(span / 0.25))); };
        const int nx = cells(ex), ny = cells(ey), nz = cells(ez);
        for (int ix = 0; ix < nx; ++ix) {
            const double tx = (static_cast<double>(ix) + 0.5) / static_cast<double>(nx);
            const double fx = tx * ex + box.minX;
            for (int iy = 0; iy < ny; ++iy) {
                const double ty = (static_cast<double>(iy) + 0.5) / static_cast<double>(ny);
                const double fy = ty * ey + box.minY;
                for (int iz = 0; iz < nz; ++iz) {
                    const double tz = (static_cast<double>(iz) + 0.5) / static_cast<double>(nz);
                    const double fz = tz * ez + box.minZ;
                    Particle p;
                    // Particle(ClientLevel, x, y, z) -> SingleQuadParticle -> TerrainParticle, in the order the random numbers are taken.
                    p.lifetime = static_cast<double>(static_cast<int>(4.0f / (random() * 0.9f + 0.1f)));
                    p.x = p.px = static_cast<double>(x) + fx;
                    p.y = p.py = static_cast<double>(y) + fy;
                    p.z = p.pz = static_cast<double>(z) + fz;
                    scatterVelocity(tx - 0.5, ty - 0.5, tz - 0.5, p.vx, p.vy, p.vz);
                    p.size = 0.1f * (random() * 0.5f + 0.5f) * 2.0f;  // (SingleQuadParticle.quadSize)
                    p.gameGravity = 1.0f;                             // (TerrainParticle: gravity 1.0, 0.04 a tick down)
                    p.color = colour;
                    p.size /= 2.0f;                                   // (TerrainParticle halves the quad)
                    p.texU = random() * 3.0f;                         // (the random quarter of the picture, uo/vo of TerrainParticle)
                    p.texV = random() * 3.0f;
                    p.age = 0.0;
                    p.drag = 0.98f;
                    p.restDrag = 0.7f;
                    p.collide = true;
                    p.layer = layer;
                    p.sheet = -1;
                    p.frame = 0;
                    p.frameCount = 1;
                    p.fullBright = false;
                    push(p);
                    ++added;
                }
            }
        }
    }
    return added;
}

std::size_t ParticleSystem::emitAttackRound(AttackEmitter& emitter) {
    std::size_t added = 0;
    // TrackingEmitter.tick: sixteen points tried inside the unit ball (those outside are skipped), placed across the entity's box and passed out from it
    // (the speed given to CritParticle is the point itself, with 0.2 added to y).
    for (int i = 0; i < 16; ++i) {
        const double rx = static_cast<double>(random() * 2.0f - 1.0f);
        const double ry = static_cast<double>(random() * 2.0f - 1.0f);
        const double rz = static_cast<double>(random() * 2.0f - 1.0f);
        if (rx * rx + ry * ry + rz * rz > 1.0) continue;
        const double px = emitter.x + emitter.width * (rx / 4.0);
        const double py = emitter.y + emitter.height * (0.5 + ry / 4.0);
        const double pz = emitter.z + emitter.width * (rz / 4.0);
        if (spawnPolicy_ && !spawnPolicy_(px, py, pz)) continue;
        const double sx = rx, sy = ry + 0.2, sz = rz;
        Particle p;
        // CritParticle: Particle(level, x, y, z, 0, 0, 0) -> SingleQuadParticle -> CritParticle, in the order its random numbers are taken.
        p.lifetime = static_cast<double>(static_cast<int>(4.0f / (random() * 0.9f + 0.1f)));
        p.x = px;
        p.y = py;
        p.z = pz;
        scatterVelocity(0.0, 0.0, 0.0, p.vx, p.vy, p.vz);
        p.size = 0.1f * (random() * 0.5f + 0.5f) * 2.0f;
        p.drag = 0.7f;
        p.gameGravity = 0.5f;
        p.vx *= static_cast<double>(0.1f);
        p.vy *= static_cast<double>(0.1f);
        p.vz *= static_cast<double>(0.1f);
        p.vx += sx * 0.4;
        p.vy += sy * 0.4;
        p.vz += sz * 0.4;
        const float brightness = random() * 0.3f + 0.6f;
        p.color = {brightness, brightness, brightness};
        p.size *= 0.75f;
        p.lifetime = static_cast<double>(std::max(1, static_cast<int>(6.0 / (static_cast<double>(random()) * 0.8 + 0.6))));
        p.collide = false;  // (CritParticle sets hasPhysics false)
        p.sheet = emitter.sheet;
        p.frameCount = 1;
        p.frame = emitter.frames > 1 ? randomInt(emitter.frames) : 0;
        p.sizeCurve = Particle::Curve::Snap;
        p.critTint = true;
        // CritParticle's constructor calls tick() once: age 1, gravity, the move through its velocity, friction, and the first colour fade.
        p.px = p.x;
        p.py = p.y;
        p.pz = p.z;
        p.age = 1.0;
        p.vy -= 0.04 * static_cast<double>(p.gameGravity);
        moveParticle(p, nullptr);
        const double friction = static_cast<double>(p.drag);
        p.vx *= friction;
        p.vy *= friction;
        p.vz *= friction;
        p.color[1] *= 0.96f;
        p.color[2] *= 0.9f;
        // CritParticle.MagicProvider: applied after the constructor (and its one tick) has finished.
        if (emitter.magic) {
            p.color[0] *= 0.3f;
            p.color[1] *= 0.8f;
        }
        push(p);
        ++added;
    }
    return added;
}

std::size_t ParticleSystem::spawnAttack(double x, double y, double z, double width, double height, bool magic) {
    quiesce();
    int sheet = -1, frames = 1;
    if (!resolveSheet(magic ? "enchanted_hit" : "crit", sheet, frames)) return 0;
    AttackEmitter emitter;
    emitter.x = x;
    emitter.y = y;
    emitter.z = z;
    emitter.width = width;
    emitter.height = height;
    emitter.magic = magic;
    emitter.sheet = sheet;
    emitter.frames = frames;
    emitter.ticksLeft = 2;  // (TrackingEmitter's constructor ticks once now; the engine ticks it twice more, lifeTime 3)
    const std::size_t first = emitAttackRound(emitter);
    attackEmitters_.push_back(emitter);
    return first;
}

std::size_t ParticleSystem::spawnNamed(std::string_view name, double x, double y, double z, double xs, double ys, double zs, bool force) {
    quiesce();
    int sheet = -1, frames = 1;
    if (!resolveSheet(name, sheet, frames)) return 0;
    if (!force && spawnPolicy_ && !spawnPolicy_(x, y, z)) return 0;
    Particle p;
    // SingleQuadParticle's own constructor, as a named particle that asks for nothing more behaves: base lifetime, Particle's scatter of the speed
    // asked for, and a quad of random size.
    p.lifetime = static_cast<double>(static_cast<int>(4.0f / (random() * 0.9f + 0.1f)));
    p.x = p.px = x;
    p.y = p.py = y;
    p.z = p.pz = z;
    scatterVelocity(xs, ys, zs, p.vx, p.vy, p.vz);
    p.size = 0.1f * (random() * 0.5f + 0.5f) * 2.0f;
    p.gameGravity = 0.0f;  // (Particle.gravity is 0 unless the particle's own class sets one)
    p.drag = 0.98f;
    p.collide = true;      // (Particle.hasPhysics is true by default)
    p.sheet = sheet;
    p.frameCount = frames;
    p.lifeFrames = frames > 1;  // (SingleQuadParticle.setSpriteFromAge: the frames of the set over its life)
    p.frame = 0;
    push(p);
    return 1;
}

// Particle.move: the bounding-box move through the world's collision shapes. A particle that fell into a floor and stopped short stays stopped; the fall
// (the vertical speed) is left in yd (Particle.tick's friction works it down), while x and z are cleared when they hit something.
void ParticleSystem::moveParticle(Particle& p, const Level* level) {
    if (p.stoppedByCollision) return;
    const double dx0 = p.vx, dy0 = p.vy, dz0 = p.vz;
    double dx = dx0, dy = dy0, dz = dz0;
    if (p.collide && level != nullptr && (dx != 0.0 || dy != 0.0 || dz != 0.0) && dx * dx + dy * dy + dz * dz < 100.0 * 100.0) {
        // The particle's box: 0.2 x 0.2 (Particle.setSize(0.2, 0.2)), centered on x/z, y its bottom.
        const Aabb box{p.x - 0.1, p.y, p.z - 0.1, p.x + 0.1, p.y + 0.2, p.z + 0.1};
        const std::array<double, 3> allowed = collideAabb(*level, box, dx, dy, dz);
        dx = allowed[0];
        dy = allowed[1];
        dz = allowed[2];
        // A particle with the Falcon bounce option hops off what it lands on instead of stopping there.
        if (p.bounce > 0.0f && dy != dy0 && dy0 < 0.0 && -dy0 * static_cast<double>(p.bounce) > 0.02) {
            if (dx != 0.0 || dy != 0.0 || dz != 0.0) {
                p.x += dx;
                p.y += dy;
                p.z += dz;
            }
            p.vy = -dy0 * static_cast<double>(p.bounce);
            p.onGround = false;
            if (dx != dx0) p.vx = 0.0;
            if (dz != dz0) p.vz = 0.0;
            return;
        }
    }
    if (dx != 0.0 || dy != 0.0 || dz != 0.0) {
        p.x += dx;
        p.y += dy;
        p.z += dz;
    }
    if (std::abs(dy0) >= 9.999999747378752e-6 && std::abs(dy) < 9.999999747378752e-6) p.stoppedByCollision = true;
    p.onGround = dy0 != dy && dy0 < 0.0;
    if (dx != dx0) p.vx = 0.0;
    if (dz != dz0) p.vz = 0.0;
}

void ParticleSystem::tick(const Level* level) {
    quiesce();
    for (Particle& p : particles_) {
        p.px = p.x;
        p.py = p.y;
        p.pz = p.z;
        p.age += 1.0;
        if (!p.alive()) continue;
        // Particle.tick: gravity, then the move, then what is left of the speed (friction on all three axes, then the ground's own damping across it).
        p.vy -= p.gameGravity >= 0.0f ? 0.04 * static_cast<double>(p.gameGravity) : static_cast<double>(p.gravity);
        // A pull towards a point: the one thing that turns a straight flight into an orbit (an emitter's ring, a vortex). A particle made without one skips
        // it, so nothing that the game itself throws does any more work than it did.
        if (p.pull != 0.0f) {
            const double dx = p.ox - p.x, dy = p.oy - p.y, dz = p.oz - p.z;
            const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (distance > 1.0e-4) {
                const double k = static_cast<double>(p.pull) / distance;
                p.vx += dx * k;
                p.vy += dy * k;
                p.vz += dz * k;
            }
        }
        moveParticle(p, level);
        if (p.speedUpWhenYMotionIsBlocked && p.y == p.py) {
            p.vx *= 1.1;
            p.vz *= 1.1;
        }
        const double friction = static_cast<double>(p.drag);
        p.vx *= friction;
        p.vy *= friction;
        p.vz *= friction;
        if (p.onGround) {
            const double rest = static_cast<double>(p.restDrag);
            p.vx *= rest;
            p.vz *= rest;
        }
        // Its animation: the frames of the set over its life (SingleQuadParticle.setSpriteFromAge), or, for the mods' bursts, one frame every frameTicks.
        if (p.frameCount > 1) {
            if (p.lifeFrames) {
                const int life = std::max(1, static_cast<int>(p.lifetime));
                p.frame = std::clamp((static_cast<int>(p.age) * (p.frameCount - 1)) / life, 0, p.frameCount - 1);
            } else {
                p.frame = static_cast<int>(p.age / static_cast<double>(std::max(1, p.frameTicks))) % p.frameCount;
            }
        }
        // The light of the block it is in (Particle.getLightCoords: sampled where it is, every tick as it flies).
        if (!p.fullBright && light_ != nullptr) refreshLight(p);
        if (p.critTint) {
            p.color[1] *= 0.96f;
            p.color[2] *= 0.9f;
        }
    }
    std::erase_if(particles_, [](const Particle& p) { return !p.alive(); });
    // ParticleEngine.tick: the tracking emitters tick after the particles (their children are not ticked again until the next tick).
    if (!attackEmitters_.empty()) {
        std::vector<AttackEmitter> keep;
        keep.reserve(attackEmitters_.size());
        for (AttackEmitter& emitter : attackEmitters_) {
            emitAttackRound(emitter);
            --emitter.ticksLeft;
            if (emitter.ticksLeft > 0) keep.push_back(emitter);
        }
        attackEmitters_.swap(keep);
    }
}

void ParticleSystem::beginFrame(const Matrix4f& viewProj, const std::array<double, 3>& cameraPosition, float partialTick) {
    // The frustum the game uses to put a particle out of the picture: the camera's, pulled back three blocks (ParticleEngine.extract).
    // The lists of the last frame are finished first; a frame that never called render() leaves nothing running into the next one.
    if (cullPending_) {
        cullWorker_.wait();
        cullPending_ = false;
    }
    static const bool async = std::getenv("FALCON_NO_ASYNC_CULL") == nullptr;
    if (!async || particles_.empty()) return;
    frameFrustum_ = pushedOutFrustum(extractFrustum(viewProj), 3.0f);
    frameCamera_ = cameraPosition;
    framePartial_ = std::clamp(partialTick, 0.0f, 1.0f);
    cullVersion_ = geometryVersion_;
    const bool started = cullWorker_.start([this] { buildOrder(frameFrustum_, frameCamera_, framePartial_, pendingAlpha_, pendingAdditive_); });
    cullPending_ = started;
}

// Back to front: a particle that is nearer is blended over the one behind it, as the game sorts its list before it draws it. For the
// same reason the order is the same as it always was (every particle is sorted, then the ones outside the frustum are dropped) so a
// picture drawn with the worker is the same as one drawn without it.
void ParticleSystem::buildOrder(const Frustum& frustum, const std::array<double, 3>& cameraPosition, float partialTick, std::vector<std::uint32_t>& alpha,
                                std::vector<std::uint32_t>& additive) {
    const std::size_t n = particles_.size();
    pendingOrder_.resize(n);
    distances_.resize(n);
    for (std::size_t i = 0; i < n; ++i) pendingOrder_[i] = static_cast<std::uint32_t>(i);
    for (std::size_t i = 0; i < n; ++i) {
        const Particle& p = particles_[i];
        const double dx = p.x - cameraPosition[0], dy = p.y - cameraPosition[1], dz = p.z - cameraPosition[2];
        distances_[i] = static_cast<float>(dx * dx + dy * dy + dz * dz);
    }
    std::sort(pendingOrder_.begin(), pendingOrder_.end(), [this](std::uint32_t a, std::uint32_t b) { return distances_[a] > distances_[b]; });
    static const bool cull = std::getenv("FALCON_NO_PARTICLE_CULL") == nullptr;
    alpha.clear();
    additive.clear();
    alpha.reserve(n);
    additive.reserve(n);
    const float partial = std::clamp(partialTick, 0.0f, 1.0f);
    for (const std::uint32_t index : pendingOrder_) {
        const Particle& p = particles_[index];
        if (cull) {
            // Where it is drawn, relative to the camera, and a sphere round its quad (the billboard corners reach sqrt(2) * size from
            // its middle; the curves only ever shrink it). Particles whose quad cannot touch the view are not drawn at all.
            const float cx = static_cast<float>(p.px + (p.x - p.px) * static_cast<double>(partial) - cameraPosition[0]);
            const float cy = static_cast<float>(p.py + (p.y - p.py) * static_cast<double>(partial) - cameraPosition[1]);
            const float cz = static_cast<float>(p.pz + (p.z - p.pz) * static_cast<double>(partial) - cameraPosition[2]);
            const float radius = p.size * 1.5f + 0.5f;
            if (!frustumContainsSphere(frustum, cx, cy, cz, radius)) continue;
        }
        if (p.blend == Particle::Blend::Additive) additive.push_back(index);
        else alpha.push_back(index);
    }
}

void ParticleSystem::render(const Matrix4f& viewProj, const std::array<double, 3>& cameraPosition, const std::array<float, 3>& fogColor,
                            const std::array<float, 2>& fogRange, const TextureArray2D& blockPictures, gl::GLuint lightmap, float partialTick) {
    if (particles_.empty()) return;
    const float partial = std::clamp(partialTick, 0.0f, 1.0f);
    // Take the lists the culling worker made at the start of the frame, if they still describe this frame's particle list; otherwise do
    // the culling and sorting here (a render without beginFrame, a particle added since, or FALCON_NO_ASYNC_CULL).
    if (cullPending_ && cullVersion_ == geometryVersion_) {
        cullWorker_.wait();
        alphaOrder_.swap(pendingAlpha_);
        additiveOrder_.swap(pendingAdditive_);
        cullPending_ = false;
    } else {
        if (cullPending_ || cullWorker_.busy()) cullWorker_.wait();
        cullPending_ = false;
        buildOrder(pushedOutFrustum(extractFrustum(viewProj), 3.0f), cameraPosition, partial, alphaOrder_, additiveOrder_);
    }
    // The camera's right and up in the world: the first row of the view matrix, the same two axes the world renderer billboards its sprites with.
    const std::array<float, 3> right = {viewProj.m[0], viewProj.m[4], viewProj.m[8]};
    const std::array<float, 3> up = {viewProj.m[1], viewProj.m[5], viewProj.m[9]};
    const auto drawList = [&](const std::vector<std::uint32_t>& order, const SpriteBlend blend) {
        sprites_.begin(viewProj, fogColor, fogRange, atlas_, &blockPictures, lightmap, true);
        for (const std::uint32_t index : order) {
            const Particle& p = particles_[index];
            // The light of the block it is in multiplies its colour (Particle.getLightColor), or it is drawn at its own brightness.
            const std::array<float, 3> light = p.fullBright ? std::array<float, 3>{1.0f, 1.0f, 1.0f} : entityLightColor(p.sky, p.block, gamma_);
            const std::array<float, 3> tint = {p.color[0] * light[0], p.color[1] * light[1], p.color[2] * light[2]};
            float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
            float layer = -1.0f;
            bool fromBlocks = false;
            if (p.layer >= 0) {  // a broken block's bits, out of a block picture
                layer = static_cast<float>(p.layer);
                fromBlocks = true;
                if (p.texU >= 0.0f) {
                    // TerrainParticle: a random 1/4-wide window of the picture (uo, vo in [0, 3)), the U direction reversed as the game's getU0/getU1 do.
                    // (sprites_.quad takes u0/v0 at its bottom-left corner, so v0 is the lower edge of the picture: the larger of the two V values.)
                    u0 = (p.texU + 1.0f) / 4.0f;
                    u1 = p.texU / 4.0f;
                    v0 = (p.texV + 1.0f) / 4.0f;
                    v1 = p.texV / 4.0f;
                } else {
                    const float cu = static_cast<float>(p.frame % 4) * 0.25f, cv = static_cast<float>(p.frame / 4) * 0.25f;
                    u0 = cu;
                    v0 = cv + 0.25f;
                    u1 = cu + 0.25f;
                    v1 = cv;
                }
            } else if (p.sheet >= 0) {
                const ParticleSprites& sheet = *sheets_[static_cast<std::size_t>(p.sheet)];
                if (sheet.frames.empty()) continue;
                const ParticleSprite& sprite = sheet.frames[static_cast<std::size_t>(std::clamp(p.frame, 0, static_cast<int>(sheet.frames.size()) - 1))];
                u0 = sprite.u0;
                v0 = sprite.v0;
                u1 = sprite.u1;
                v1 = sprite.v1;
            } else {
                continue;  // a particle with no picture at all: nothing to draw
            }
            // Where it is, between the last tick and this one, relative to the camera (the world is drawn that way: float, camera-relative).
            const float cx = static_cast<float>(p.px + (p.x - p.px) * static_cast<double>(partial) - cameraPosition[0]);
            const float cy = static_cast<float>(p.py + (p.y - p.py) * static_cast<double>(partial) - cameraPosition[1]);
            const float cz = static_cast<float>(p.pz + (p.z - p.pz) * static_cast<double>(partial) - cameraPosition[2]);
            // Its size and its opacity now, which are the two curves over its life (a plain particle keeps exactly both: the factor is 1.0 to the last bit).
            const float sizeFactor = p.sizeCurve == Particle::Curve::Snap
                                         ? static_cast<float>(std::clamp((p.age + static_cast<double>(partial)) / (p.lifetime > 0.0 ? p.lifetime : 1.0) * 32.0, 0.0, 1.0))
                                         : p.sizeFactor();
            const float s = p.size * sizeFactor;
            const float alpha = p.alpha * p.alphaFactor();
            const auto at = [&](float sr, float su) {
                return std::array<float, 3>{cx + right[0] * sr * s + up[0] * su * s, cy + right[1] * sr * s + up[1] * su * s, cz + right[2] * sr * s + up[2] * su * s};
            };
            if (p.facing == Particle::Facing::Flat) {  // lying in the world's horizontal plane, its +V toward -Z
                const std::array<float, 3> p0 = {cx - s, cy, cz - s}, p1 = {cx + s, cy, cz - s}, p2 = {cx + s, cy, cz + s}, p3 = {cx - s, cy, cz + s};
                sprites_.quad(p0, p1, p2, p3, u0, v0, u1, v1, tint, alpha, layer, fromBlocks);
            } else {
                sprites_.quad(at(-1.0f, -1.0f), at(1.0f, -1.0f), at(1.0f, 1.0f), at(-1.0f, 1.0f), u0, v0, u1, v1, tint, alpha, layer, fromBlocks);
            }
        }
        sprites_.end(false, blend);
    };
    drawList(alphaOrder_, SpriteBlend::Alpha);
    drawList(additiveOrder_, SpriteBlend::Additive);
}

}  // namespace falcon
