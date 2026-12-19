#include "falcon/render/mob_renderer.hpp"

#include "falcon/assets/image.hpp"
#include "falcon/assets/resource_manager.hpp"
#include "falcon/shaderpacks/iris_blocks.hpp"
#include "falcon/util/log.hpp"

#include "entity_draw.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace falcon {

namespace {

using namespace entity_draw;

// What the game gives each type of mob: the model (entity-models.json, "minecraft:<model>#main"), the picture (textures/entity/<texture>.png), how its parts move (a: a biped that
// holds its arms out, as a zombie does; b: a biped; q: a quadruped; s: only the head turns; B: a boat; A: an arrow, which flies pointing the way it goes), the size it is drawn at and the size of its box (what
// can be hit). Every row was checked against the game's own files.
struct MobSpec {
    const char* type;
    const char* model;
    const char* texture;
    char kind;
    float scale;
    float width;
    float height;
};

constexpr MobSpec kMobs[] = {
    {"zombie", "zombie", "zombie/zombie", 'a', 1.0f, 0.6f, 1.95f},
    {"husk", "husk", "zombie/husk", 'a', 1.0625f, 0.6f, 1.95f},
    {"drowned", "drowned", "zombie/drowned", 'a', 1.0f, 0.6f, 1.95f},
    {"zombified_piglin", "zombified_piglin", "piglin/zombified_piglin", 'a', 1.0f, 0.6f, 1.95f},
    {"zombie_villager", "zombie_villager", "zombie_villager/zombie_villager", 'a', 1.0f, 0.6f, 1.95f},
    {"skeleton", "skeleton", "skeleton/skeleton", 'b', 1.0f, 0.6f, 1.99f},
    {"stray", "stray", "skeleton/stray", 'b', 1.0f, 0.6f, 1.99f},
    {"bogged", "bogged", "skeleton/bogged", 'b', 1.0f, 0.6f, 1.99f},
    {"wither_skeleton", "wither_skeleton", "skeleton/wither_skeleton", 'b', 1.2f, 0.7f, 2.4f},
    {"piglin", "piglin", "piglin/piglin", 'b', 1.0f, 0.6f, 1.95f},
    {"piglin_brute", "piglin_brute", "piglin/piglin_brute", 'b', 1.0f, 0.6f, 1.95f},
    {"enderman", "enderman", "enderman/enderman", 'b', 1.0f, 0.6f, 2.9f},
    {"villager", "villager", "villager/villager", 'b', 1.0f, 0.6f, 1.95f},
    {"wandering_trader", "wandering_trader", "wandering_trader/wandering_trader", 'b', 1.0f, 0.6f, 1.95f},
    {"pillager", "pillager", "illager/pillager", 'b', 1.0f, 0.6f, 1.95f},
    {"vindicator", "vindicator", "illager/vindicator", 'b', 1.0f, 0.6f, 1.95f},
    {"evoker", "evoker", "illager/evoker", 'b', 1.0f, 0.6f, 1.95f},
    {"illusioner", "illusioner", "illager/illusioner", 'b', 1.0f, 0.6f, 1.95f},
    {"witch", "witch", "witch/witch", 'b', 1.0f, 0.6f, 1.95f},
    {"iron_golem", "iron_golem", "iron_golem/iron_golem", 'b', 1.0f, 1.4f, 2.7f},
    // (The 26.3 entity-model table has no copper golem yet: use the iron golem's body with the copper
    // textures, rather than the fallback cube that looked like a block of copper.)
    {"copper_golem", "iron_golem/iron_golem", "copper_golem/copper_golem", 'b', 1.0f, 1.4f, 2.7f},
    {"creeper", "creeper", "creeper/creeper", 'q', 1.0f, 0.6f, 1.7f},
    {"pig", "pig", "pig/pig_temperate", 'q', 1.0f, 0.9f, 0.9f},
    {"cow", "cow", "cow/cow_temperate", 'q', 1.0f, 0.9f, 1.4f},
    {"mooshroom", "mooshroom", "cow/mooshroom_red", 'q', 1.0f, 0.9f, 1.4f},
    {"sheep", "sheep", "sheep/sheep", 'q', 1.0f, 0.9f, 1.3f},
    {"wolf", "wolf", "wolf/wolf", 'q', 1.0f, 0.6f, 0.85f},
    {"horse", "horse", "horse/horse_brown", 'q', 1.0f, 1.3964844f, 1.6f},
    {"donkey", "donkey", "horse/donkey", 'q', 1.0f, 1.3964844f, 1.5f},
    {"mule", "mule", "horse/mule", 'q', 1.0f, 1.3964844f, 1.6f},
    {"goat", "goat", "goat/goat", 'q', 1.0f, 0.9f, 1.3f},
    {"fox", "fox", "fox/fox", 'q', 1.0f, 0.6f, 0.7f},
    {"ocelot", "ocelot", "cat/ocelot", 'q', 1.0f, 0.6f, 0.7f},
    {"cat", "cat", "cat/cat_tabby", 'q', 1.0f, 0.6f, 0.7f},
    {"llama", "llama", "llama/llama_brown", 'q', 1.0f, 0.9f, 1.87f},
    {"polar_bear", "polar_bear", "bear/polarbear", 'q', 1.0f, 1.4f, 1.4f},
    {"panda", "panda", "panda/panda", 'q', 1.0f, 1.3f, 1.25f},
    {"hoglin", "hoglin", "hoglin/hoglin", 'q', 1.0f, 1.3964844f, 1.4f},
    {"chicken", "chicken", "chicken/chicken_temperate", 'b', 1.0f, 0.4f, 0.7f},
    {"rabbit", "rabbit", "rabbit/rabbit_brown", 's', 1.0f, 0.4f, 0.5f},
    {"spider", "spider", "spider/spider", 's', 1.0f, 1.4f, 0.9f},
    {"cave_spider", "cave_spider", "spider/cave_spider", 's', 0.7f, 0.7f, 0.5f},
    {"bat", "bat", "bat/bat", 's', 1.0f, 0.5f, 0.9f},
    {"blaze", "blaze", "blaze/blaze", 's', 1.0f, 0.6f, 1.8f},
    {"ghast", "ghast", "ghast/ghast", 's', 4.5f, 4.0f, 4.0f},
    {"cod", "cod", "fish/cod", 's', 1.0f, 0.5f, 0.3f},
    {"salmon", "salmon", "fish/salmon", 's', 1.0f, 0.7f, 0.4f},
    {"pufferfish", "pufferfish_small", "fish/pufferfish", 's', 1.0f, 0.35f, 0.35f},
    {"tropical_fish", "tropical_fish_small", "fish/tropical_a", 's', 1.0f, 0.5f, 0.4f},
    {"snow_golem", "snow_golem", "snow_golem/snow_golem", 's', 1.0f, 0.7f, 1.9f},
    {"silverfish", "silverfish", "silverfish/silverfish", 's', 1.0f, 0.4f, 0.3f},
    {"endermite", "endermite", "endermite/endermite", 's', 1.0f, 0.4f, 0.3f},
    {"slime", "slime", "slime/slime", 's', 1.0f, 2.04f, 2.04f},
    {"squid", "squid", "squid/squid", 's', 1.0f, 0.8f, 0.8f},
    {"turtle", "turtle", "turtle/turtle", 's', 1.0f, 1.2f, 0.4f},
    {"parrot", "parrot", "parrot/parrot_red_blue", 's', 1.0f, 0.5f, 0.9f},
    {"bee", "bee", "bee/bee", 's', 1.0f, 0.7f, 0.6f},
    {"strider", "strider", "strider/strider", 's', 1.0f, 0.9f, 1.7f},
    {"phantom", "phantom", "phantom/phantom", 's', 1.0f, 0.9f, 0.5f},
    {"warden", "warden", "warden/warden", 'b', 1.0f, 0.9f, 2.9f},
    {"oak_boat", "boat/oak", "boat/oak", 'B', 1.0f, 1.375f, 0.5625f},
    {"oak_chest_boat", "chest_boat/oak", "chest_boat/oak", 'B', 1.0f, 1.375f, 0.5625f},
    {"spruce_boat", "boat/spruce", "boat/spruce", 'B', 1.0f, 1.375f, 0.5625f},
    {"spruce_chest_boat", "chest_boat/spruce", "chest_boat/spruce", 'B', 1.0f, 1.375f, 0.5625f},
    {"birch_boat", "boat/birch", "boat/birch", 'B', 1.0f, 1.375f, 0.5625f},
    {"birch_chest_boat", "chest_boat/birch", "chest_boat/birch", 'B', 1.0f, 1.375f, 0.5625f},
    {"jungle_boat", "boat/jungle", "boat/jungle", 'B', 1.0f, 1.375f, 0.5625f},
    {"jungle_chest_boat", "chest_boat/jungle", "chest_boat/jungle", 'B', 1.0f, 1.375f, 0.5625f},
    {"acacia_boat", "boat/acacia", "boat/acacia", 'B', 1.0f, 1.375f, 0.5625f},
    {"acacia_chest_boat", "chest_boat/acacia", "chest_boat/acacia", 'B', 1.0f, 1.375f, 0.5625f},
    {"dark_oak_boat", "boat/dark_oak", "boat/dark_oak", 'B', 1.0f, 1.375f, 0.5625f},
    {"dark_oak_chest_boat", "chest_boat/dark_oak", "chest_boat/dark_oak", 'B', 1.0f, 1.375f, 0.5625f},
    {"mangrove_boat", "boat/mangrove", "boat/mangrove", 'B', 1.0f, 1.375f, 0.5625f},
    {"mangrove_chest_boat", "chest_boat/mangrove", "chest_boat/mangrove", 'B', 1.0f, 1.375f, 0.5625f},
    {"cherry_boat", "boat/cherry", "boat/cherry", 'B', 1.0f, 1.375f, 0.5625f},
    {"cherry_chest_boat", "chest_boat/cherry", "chest_boat/cherry", 'B', 1.0f, 1.375f, 0.5625f},
    {"pale_oak_boat", "boat/pale_oak", "boat/pale_oak", 'B', 1.0f, 1.375f, 0.5625f},
    {"pale_oak_chest_boat", "chest_boat/pale_oak", "chest_boat/pale_oak", 'B', 1.0f, 1.375f, 0.5625f},
    {"bamboo_raft", "boat/bamboo", "boat/bamboo", 'B', 1.0f, 1.375f, 0.5625f},
    {"bamboo_chest_raft", "chest_boat/bamboo", "chest_boat/bamboo", 'B', 1.0f, 1.375f, 0.5625f},
    {"minecart", "minecart", "minecart/minecart", 'M', 1.0f, 0.98f, 0.7f},
    {"chest_minecart", "chest_minecart", "minecart/minecart", 'M', 1.0f, 0.98f, 0.7f},
    {"furnace_minecart", "furnace_minecart", "minecart/minecart", 'M', 1.0f, 0.98f, 0.7f},
    {"hopper_minecart", "hopper_minecart", "minecart/minecart", 'M', 1.0f, 0.98f, 0.7f},
    {"tnt_minecart", "tnt_minecart", "minecart/minecart", 'M', 1.0f, 0.98f, 0.7f},
    {"spawner_minecart", "spawner_minecart", "minecart/minecart", 'M', 1.0f, 0.98f, 0.7f},
    {"command_block_minecart", "command_block_minecart", "minecart/minecart", 'M', 1.0f, 0.98f, 0.7f},
    {"armor_stand", "armor_stand", "armorstand/armorstand", 'S', 1.0f, 0.5f, 1.975f},
    {"ender_dragon", "ender_dragon", "enderdragon/dragon", 'D', 1.0f, 16.0f, 8.0f},
    {"end_crystal", "end_crystal", "end_crystal/end_crystal", 'C', 1.0f, 2.0f, 2.0f},
    {"arrow", "arrow", "projectiles/arrow", 'A', 1.0f, 0.5f, 0.5f},
    {"spectral_arrow", "arrow", "projectiles/arrow_spectral", 'A', 1.0f, 0.5f, 0.5f},
    // An evoker's fang, raised out of the ground: no pose of its own (the game lifts it as it comes up, which the shot's own countdown is for here).
    {"evoker_fangs", "evoker_fangs", "illager/evoker_fangs", 's', 1.0f, 0.5f, 0.8f},
};

const MobSpec* specOf(const std::string& type) {
    for (const MobSpec& spec : kMobs) {
        if (type == spec.type) return &spec;
    }
    return nullptr;
}

// A layer of a model (a sheep's fleece) follows the limbs of the body: every part takes the pose of the part of the same name.
void copyPose(EntityPart& dst, EntityPart& whole) {
    for (EntityPart& part : dst.children) {
        if (const EntityPart* src = whole.find(part.name)) {
            part.offset = src->offset;
            part.rotation = src->rotation;
            part.scale = src->scale;
        }
    }
}

// The armour picture of an item's material: the name it is made of, as the game's own files call the folder of pictures
// ("golden_helmet" is gold, a turtle shell's is the scute, "leather" also gets the plain overlay drawn on top of the dyed colour).
std::string armorMaterial(const std::string& item) {
    const std::size_t cut = item.rfind('_');
    std::string material = cut == std::string::npos ? item : item.substr(0, cut);
    if (material == "golden") material = "gold";
    if (material == "turtle") material = "turtle_scute";
    return material;
}

// A 3 x 3 rotation, row by row. EndCrystalModel turns its glass with quaternions (Axis.rotationDegrees and Quaternionf.rotateAxis), which are not the
// Euler angles a model part holds: these two compose them, and decompose the result into the Rz * Ry * Rx that partTransform() builds.
using Mat3 = std::array<double, 9>;

Mat3 multiply(const Mat3& a, const Mat3& b) {
    Mat3 out{};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            out[static_cast<std::size_t>(r * 3 + c)] = a[static_cast<std::size_t>(r * 3 + 0)] * b[static_cast<std::size_t>(0 + c)] + a[static_cast<std::size_t>(r * 3 + 1)] * b[static_cast<std::size_t>(3 + c)] +
                                                       a[static_cast<std::size_t>(r * 3 + 2)] * b[static_cast<std::size_t>(6 + c)];
        }
    }
    return out;
}

Mat3 rotationAboutY(double radians) {
    const double c = std::cos(radians), s = std::sin(radians);
    return {c, 0.0, s, 0.0, 1.0, 0.0, -s, 0.0, c};
}

// Quaternionf.rotationAxis / Axis.rotateAxis: Rodrigues' formula about a unit axis.
Mat3 rotationAbout(std::array<double, 3> axis, double radians) {
    const double c = std::cos(radians), s = std::sin(radians), t = 1.0 - c;
    const double x = axis[0], y = axis[1], z = axis[2];
    return {t * x * x + c, t * x * y - s * z, t * x * z + s * y, t * x * y + s * z, t * y * y + c, t * y * z - s * x, t * x * z - s * y, t * y * z + s * x, t * z * z + c};
}

void setEuler(EntityPart& part, const Mat3& m) {
    part.rotation[0] = static_cast<float>(std::asin(std::clamp(-m[6], -1.0, 1.0)));  // (x first, then y, then z: Quaternionf.rotationZYX)
    part.rotation[1] = static_cast<float>(std::atan2(m[7], m[8]));
    part.rotation[2] = static_cast<float>(std::atan2(m[3], m[0]));
}

// A run of a model's triangles through the pack's gbuffers_entities program: the standard Iris stream
// (camera-relative position, uv, colour, light map) instead of this renderer's own shader. True when
// the pack drew it, false when it has no such program (the caller then draws with shader_).
bool drawThroughPack(IrisPipeline* pack, const std::vector<Vertex>& list, const Texture2D& texture, float r, float g, float b, float alpha,
                     int sky, int block, const char* entityType) {
    if (pack == nullptr || !pack->objectActive(IrisObject::Entities) || list.empty()) return false;
    std::vector<IrisCloudVertex> stream;
    stream.reserve(list.size());
    for (const Vertex& v : list) {
        IrisCloudVertex point{};
        point.position[0] = v.x;
        point.position[1] = v.y;
        point.position[2] = v.z;
        point.uv[0] = v.u;
        point.uv[1] = v.v;
        // (the model's own face directions are not kept: a pack's entity program lights by the model's
        // colour and the light map, which is what the game's own entity shader does)
        point.normal[0] = 0.0f;
        point.normal[1] = 1.0f;
        point.normal[2] = 0.0f;
        point.color[0] = r * v.shade;
        point.color[1] = g * v.shade;
        point.color[2] = b * v.shade;
        point.color[3] = alpha;
        point.light[0] = static_cast<float>(std::clamp(block, 0, 15)) * (1.0f / 15.0f);
        point.light[1] = static_cast<float>(std::clamp(sky, 0, 15)) * (1.0f / 15.0f);
        stream.push_back(point);
    }
    // The id the pack gives this entity in shaders/block.properties ("entity.10001=minecraft:zombie"),
    // or -1 for one it does not name.
    int id = -1;
    if (const auto ids = currentIrisBlockIds(); ids != nullptr) id = ids->entityOf(entityType);
    return pack->drawObjects(IrisObject::Entities, texture.id(), stream.data(), stream.size(), id);
}

}  // namespace

bool MobRenderer::supports(const std::string& type) { return specOf(type) != nullptr; }

bool MobRenderer::sizeOf(const std::string& type, float& width, float& height) {
    const MobSpec* spec = specOf(type);
    if (spec == nullptr) return false;
    width = spec->width;
    height = spec->height;
    return true;
}

bool MobRenderer::attackable(const std::string& type) {
    const MobSpec* spec = specOf(type);
    return spec != nullptr && spec->kind != 'A';  // (an arrow in the air is not something to hit)
}

std::vector<std::string> MobRenderer::supportedTypes() {
    std::vector<std::string> out;
    for (const MobSpec& spec : kMobs) out.emplace_back(spec.type);
    return out;
}

std::unique_ptr<MobRenderer> MobRenderer::create(const ResourceManager& resources, const std::filesystem::path& gameDataDir, std::string&) {
    auto out = std::unique_ptr<MobRenderer>(new MobRenderer());
    out->resources_ = &resources;
    out->dataDir_ = gameDataDir;
    out->shader_ = ShaderProgram("mob", kVertex, kFragment);
    out->uProj_ = out->shader_.uniform("uProj");
    out->uLight_ = out->shader_.uniform("uLight");
    out->uSkin_ = out->shader_.uniform("uSkin");
    out->uTint_ = out->shader_.uniform("uTint");
    out->uHurt_ = out->shader_.uniform("uHurt");
    out->uFogColor_ = out->shader_.uniform("uFogColor");
    out->uFogRange_ = out->shader_.uniform("uFogRange");
    out->uEnvFog_ = out->shader_.uniform("uEnvFog");
    gl::GenVertexArrays(1, &out->vao_);
    gl::GenBuffers(1, &out->vbo_);
    gl::BindVertexArray(out->vao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, out->vbo_);
    gl::EnableVertexAttribArray(0);
    gl::VertexAttribPointer(0, 3, gl::FLOAT, 0, sizeof(Vertex), nullptr);
    gl::EnableVertexAttribArray(1);
    gl::VertexAttribPointer(1, 2, gl::FLOAT, 0, sizeof(Vertex), reinterpret_cast<const void*>(3 * sizeof(float)));
    gl::EnableVertexAttribArray(2);
    gl::VertexAttribPointer(2, 1, gl::FLOAT, 0, sizeof(Vertex), reinterpret_cast<const void*>(5 * sizeof(float)));
    gl::BindVertexArray(0);
    return out;
}

MobRenderer::~MobRenderer() {
    if (vao_ != 0) gl::DeleteVertexArrays(1, &vao_);
    if (vbo_ != 0) gl::DeleteBuffers(1, &vbo_);
}

// One armour layer of a mob's model, read the first time a mob of that type wears that piece: the game's "minecraft:<model>#helmet" (or #chestplate,
// #leggings, #boots), a model of its own whose parts are posed like the body's. Null for a type the game's file has no layer for, and for every kind
// of model that is not a person-shaped one (a sheep wears no helmet).
const EntityPart* MobRenderer::armorLayer(Loaded& loaded, const std::string& type, std::size_t piece, const std::string& armorItem) {
    if (piece >= 4 || armorItem.empty()) return nullptr;
    if (!loaded.armorTried[piece]) {
        static const char* const kLayerNames[4] = {"helmet", "chestplate", "leggings", "boots"};
        loaded.armorTried[piece] = true;
        const MobSpec* spec = specOf(type);
        if (spec != nullptr && (loaded.kind == 'a' || loaded.kind == 'b')) {
            std::string error;
            const std::string key = std::string("minecraft:") + spec->model + "#" + kLayerNames[piece];
            if (auto model = loadEntityModel(dataDir_, key, error)) loaded.armorLayers[piece] = std::move(*model);
        }
    }
    return loaded.armorLayers[piece] ? &*loaded.armorLayers[piece] : nullptr;
}

// The picture of an armour layer ("humanoid" or "humanoid_leggings") for a material ("iron"), read the first time it is worn. The same pictures the
// player's own armour is drawn with (src/render/player_body.cpp) — a zombie in an iron chestplate wears the player's iron.
const Texture2D* MobRenderer::armorTexture(const std::string& layer, const std::string& material) {
    const std::string key = layer + "/" + material;
    auto it = armorTextures_.find(key);
    if (it == armorTextures_.end()) {
        std::unique_ptr<Texture2D> texture;
        if (resources_ != nullptr) {
            const auto bytes = resources_->readBytes(ResourceLocation("minecraft", "textures/entity/equipment/" + key + ".png"));
            if (const auto image = bytes ? decodePng(*bytes) : std::nullopt) texture = std::make_unique<Texture2D>(*image, FilterMode::Nearest);
        }
        it = armorTextures_.emplace(key, std::move(texture)).first;
    }
    return it->second.get();
}

// The model and the picture of a type, read the first time one is wanted (a type whose files are missing is remembered as not drawable). A baby has a
// model and a picture of its own (the game's entity-model "<model>_baby" and textures "<name>_baby.png", a wolf pup's head too big for its body), and
// is drawn at half the size.
MobRenderer::Loaded& MobRenderer::load(const std::string& type, bool baby) {
    const std::string key = baby ? type + "#baby" : type;
    const auto found = loaded_.find(key);
    if (found != loaded_.end()) return found->second;
    Loaded& entry = loaded_[key];
    const MobSpec* spec = specOf(type);
    if (spec == nullptr) return entry;
    const auto readPicture = [&](const std::string& path) {
        const auto bytes = resources_->readBytes(ResourceLocation("minecraft", path));
        return bytes ? decodePng(*bytes) : std::nullopt;
    };
    std::string error;
    std::optional<EntityPart> model;
    if (baby) model = loadEntityModel(dataDir_, std::string("minecraft:") + spec->model + "_baby#main", error);
    if (!model) model = loadEntityModel(dataDir_, std::string("minecraft:") + spec->model + "#main", error);
    if (!model) return entry;
    std::optional<Image> image;
    if (baby) image = readPicture(std::string("textures/entity/") + spec->texture + "_baby.png");
    if (!image) image = readPicture(std::string("textures/entity/") + spec->texture + ".png");
    if (!image || image->empty()) return entry;
    entry.model = std::move(*model);
    entry.texture = std::make_unique<Texture2D>(*image, FilterMode::Nearest);
    entry.kind = spec->kind;
    entry.scale = spec->scale;
    if (type == "armor_stand") {  // the small stand has a model of its own
        std::string smallError;
        if (auto small = loadEntityModel(dataDir_, "minecraft:armor_stand_small#main", smallError)) entry.small = std::move(*small);
    }
    if (type == "wolf") {  // a tamed wolf wears its variant's tame picture (entity/wolf/wolf_tame)
        const std::string tamePath = std::string("textures/entity/wolf/wolf_tame") + (baby ? "_baby" : "") + ".png";
        if (auto tameImage = readPicture(tamePath); tameImage && !tameImage->empty()) entry.tameTexture = std::make_unique<Texture2D>(*tameImage, FilterMode::Nearest);
    }
    if (type == "sheep") {  // the fleece: a second model with its own (grey) picture, which is coloured by the sheep's dye
        std::string woolError;
        const std::string woolPicture = baby ? "textures/entity/sheep/sheep_wool_baby.png" : "textures/entity/sheep/sheep_wool.png";
        const auto woolImage = readPicture(woolPicture);
        if (auto wool = loadEntityModel(dataDir_, baby ? "minecraft:sheep_baby#wool" : "minecraft:sheep#wool", woolError); wool && woolImage && !woolImage->empty()) {
            entry.wool = std::move(*wool);
            entry.woolTexture = std::make_unique<Texture2D>(*woolImage, FilterMode::Nearest);
        }
    }
    entry.ok = true;
    return entry;
}

void MobRenderer::render(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::string& type, const MobPose& pose,
                         const std::array<float, 3>& fogColor, const std::array<float, 2>& fogRange, const std::array<float, 2>& envFog, MobHands* hands) {
    Loaded& loaded = load(type, pose.baby);
    if (!loaded.ok) return;
    EntityPart model = loaded.kind == 'S' && (pose.standFlags & 1) != 0 && loaded.small ? *loaded.small : loaded.model;  // posed on a copy
    if (loaded.kind == 'S') {  // ArmorStandModel.setupAnim: every part turned as the pose says; the sticks follow the body; arms and the base plate only when the flags say so
        const auto turn = [&](const char* name, const std::array<float, 3>& degrees) {
            if (EntityPart* part = model.find(name)) part->rotation = {degrees[0] * kDegrees, degrees[1] * kDegrees, degrees[2] * kDegrees};
        };
        turn("head", pose.standPose[0]);
        turn("body", pose.standPose[1]);
        turn("left_arm", pose.standPose[2]);
        turn("right_arm", pose.standPose[3]);
        turn("left_leg", pose.standPose[4]);
        turn("right_leg", pose.standPose[5]);
        for (const char* stick : {"right_body_stick", "left_body_stick", "shoulder_stick"}) turn(stick, pose.standPose[1]);
        const bool arms = (pose.standFlags & 4) != 0, plate = (pose.standFlags & 8) == 0;
        model.children.erase(std::remove_if(model.children.begin(), model.children.end(), [&](const EntityPart& c) { return (!arms && (c.name == "left_arm" || c.name == "right_arm")) || (!plate && c.name == "base_plate"); }),
                             model.children.end());
    }
    const float p = pose.walkPosition * 0.6662f, s = pose.walkSpeed;
    if (loaded.kind == 'a' || loaded.kind == 'b' || loaded.kind == 'q' || loaded.kind == 's') {
        if (EntityPart* head = model.find("head")) {
            head->rotation[1] = pose.headYaw * kDegrees;
            head->rotation[0] = pose.headPitch * kDegrees;
        }
    }
    if (loaded.kind == 'D') {  // EnderDragonModel.setupAnim: the wings beat about once a second and a half
        const float f = static_cast<float>(pose.ageTicks) * 0.075f * 2.0f * kPi * 0.5f / 1.0f;
        const float xr = 0.125f - std::cos(f) * 0.2f, wing = -(std::sin(f) + 0.125f) * 0.8f, tip = (std::sin(f + 2.0f) + 0.5f) * 0.75f;
        if (EntityPart* part = model.find("left_wing")) part->rotation = {xr, -0.25f, wing};
        if (EntityPart* part = model.find("left_wing_tip")) part->rotation[2] = tip;
        if (EntityPart* part = model.find("right_wing")) part->rotation = {xr, 0.25f, -wing};
        if (EntityPart* part = model.find("right_wing_tip")) part->rotation[2] = -tip;
        if (EntityPart* part = model.find("head")) part->rotation[0] = pose.headPitch * kDegrees * 0.5f;
        if (EntityPart* part = model.find("jaw")) part->rotation[0] = (std::sin(f * 0.5f) * 0.5f + 0.5f) * 0.4f;
        for (int i = 0; i < 12; ++i) {  // the tail sways, the neck follows the head
            if (EntityPart* part = model.find(("tail" + std::to_string(i)).c_str())) part->rotation[1] = std::sin(f * 0.5f - static_cast<float>(i) * 0.4f) * 0.08f;
        }
    }
    if (loaded.kind == 'C') {  // EndCrystalModel.setupAnim: the base keeps its place; the glasses turn about Y, and about the diagonal (a third of a turn), and the outer one bobs on the base
        const double age = pose.ageTicks;
        const double f = age * 3.0;                                                              // (the game's f: ageInTicks * 3, degrees)
        const double g = std::sin(age * 0.2) / 2.0 + 0.5;                                        // EndCrystalRenderer.getY
        const double bob = (0.4 * (g * g + g) - 1.4) * 16.0 * 0.5;                               // (it is in blocks; the model is in sixteenths)
        const double s45 = std::sin(kPi / 4.0);
        const Mat3 tilt = rotationAbout({s45, 0.0, s45}, static_cast<double>(kPi) / 3.0);        // Quaternionf.rotateAxis(kPi/3, SIN_45, 0, SIN_45)
        const Mat3 spin = rotationAboutY(f * static_cast<double>(kDegrees));
        if (EntityPart* part = model.find("outer_glass")) {  // Axis.YP.rotationDegrees(f).rotateAxis(...): turned about Y, then about the diagonal
            part->offset[1] = 24.0f + static_cast<float>(bob);
            setEuler(*part, multiply(spin, tilt));
        }
        if (EntityPart* part = model.find("inner_glass")) setEuler(*part, multiply(tilt, spin));
        if (EntityPart* part = model.find("cube")) setEuler(*part, multiply(tilt, spin));
    }
    if (loaded.kind == 'B') {  // BoatModel.setupAnim (animatePaddle): each oar is turned by how far it has rowed (the right one keeps its own quarter turn round)
        const auto paddle = [&model](const char* name, float rowing, bool right) {
            EntityPart* part = model.find(name);
            if (part == nullptr) return;
            const auto lerp = [](float t, float from, float to) { return from + std::clamp(t, 0.0f, 1.0f) * (to - from); };
            part->rotation[0] = lerp((std::sin(-rowing) + 1.0f) / 2.0f, -kPi / 3.0f, -kPi / 12.0f);
            part->rotation[1] = right ? kPi : lerp((std::sin(-rowing + 1.0f) + 1.0f) / 2.0f, -kPi / 4.0f, kPi / 4.0f);
        };
        paddle("left_paddle", pose.paddleRowing[0], false);
        paddle("right_paddle", pose.paddleRowing[1], true);
    }
    const float swingA = std::cos(p) * 1.4f * s, swingB = std::cos(p + kPi) * 1.4f * s;
    if (loaded.kind == 'q') {  // QuadrupedModel.setupAnim: the legs on a diagonal go together
        if (EntityPart* leg = model.find("right_hind_leg")) leg->rotation[0] = swingA;
        if (EntityPart* leg = model.find("left_hind_leg")) leg->rotation[0] = swingB;
        if (EntityPart* leg = model.find("right_front_leg")) leg->rotation[0] = swingB;
        if (EntityPart* leg = model.find("left_front_leg")) leg->rotation[0] = swingA;
    } else if (loaded.kind == 'a' || loaded.kind == 'b') {  // HumanoidModel.setupAnim
        if (EntityPart* leg = model.find("right_leg")) leg->rotation[0] = swingA;
        if (EntityPart* leg = model.find("left_leg")) leg->rotation[0] = swingB;
        EntityPart* rightArm = model.find("right_arm");
        EntityPart* leftArm = model.find("left_arm");
        const float age = static_cast<float>(pose.ageTicks);
        if (loaded.kind == 'a') {  // AnimationUtils.animateZombieArms: out in front, with the little drift of the arms
            if (rightArm != nullptr) {
                rightArm->rotation[0] = -kPi / 2.0f + std::sin(age * 0.067f) * 0.05f;
                rightArm->rotation[1] = -0.1f;
                rightArm->rotation[2] = std::cos(age * 0.09f) * 0.05f + 0.05f;
            }
            if (leftArm != nullptr) {
                leftArm->rotation[0] = -kPi / 2.0f - std::sin(age * 0.067f) * 0.05f;
                leftArm->rotation[1] = 0.1f;
                leftArm->rotation[2] = -(std::cos(age * 0.09f) * 0.05f + 0.05f);
            }
        } else {
            if (rightArm != nullptr) rightArm->rotation[0] = std::cos(p + kPi) * 2.0f * s * 0.5f;
            if (leftArm != nullptr) leftArm->rotation[0] = std::cos(p) * 2.0f * s * 0.5f;
        }
        if (type == "skeleton" || type == "stray" || type == "bogged" || type == "wither_skeleton") {  // AbstractSkeletonModel.holdWeaponHigh / poseRightArm: a bow is held out in front
            if (pose.mainHand == "bow") {
                if (rightArm != nullptr) { rightArm->rotation[0] = -kPi / 2.0f; rightArm->rotation[1] = 0.0f; rightArm->rotation[2] = 0.0f; }
                if (leftArm != nullptr) { leftArm->rotation[0] = -kPi / 2.0f; leftArm->rotation[1] = 0.3f; leftArm->rotation[2] = 0.0f; }
            }
        }
        if (type == "spider" || type == "cave_spider") {  // SpiderModel.setupAnim: the legs step as the spider walks
            const char* legs[8] = {"leg1", "leg2", "leg3", "leg4", "leg5", "leg6", "leg7", "leg8"};
            for (int i = 0; i < 8; ++i) {
                if (EntityPart* leg = model.find(legs[i])) leg->rotation[0] = (i % 2 == 0 ? swingA : swingB);
            }
        }
    }
    // (a baby is drawn at half its species' size: AgeableMob's scale, which the game applies to the whole model, the 1.501 drop included)
    const double k = static_cast<double>(loaded.scale) * static_cast<double>(pose.scale);
    Xf entity;
    if (loaded.kind == 'B') {  // BoatRenderer: up by 0.375, turned about Y, rocking where it was hit, the model's y-down mirrored space flipped, and a quarter turn
        entity = mul(scaling({-1.0, -1.0, 1.0}), rotY(90.0 * static_cast<double>(kDegrees)));
        entity = mul(rotX(static_cast<double>(pose.boatShake) * static_cast<double>(kDegrees)), entity);
        entity = mul(rotY((180.0 - static_cast<double>(pose.bodyYaw)) * static_cast<double>(kDegrees)), entity);
        entity = mul(translation({0.0, 0.375, 0.0}), entity);
    } else if (loaded.kind == 'M') {  // AbstractMinecartRenderer: up by 0.375, turned about Y along the rail, tilted on a slope, the model's mirrored space flipped
        entity = mul(rotZ(-static_cast<double>(pose.headPitch) * static_cast<double>(kDegrees)), scaling({-1.0, -1.0, 1.0}));
        entity = mul(rotY((180.0 - static_cast<double>(pose.bodyYaw)) * static_cast<double>(kDegrees)), entity);
        entity = mul(translation({0.0, 0.375, 0.0}), entity);
    } else if (loaded.kind == 'A') {  // ArrowRenderer: turned about Y (the yaw less a quarter turn) and tilted about Z (the pitch, up being positive): its length is along its flight
        entity = mul(rotY((static_cast<double>(pose.bodyYaw) - 90.0) * static_cast<double>(kDegrees)), rotZ(static_cast<double>(pose.headPitch) * static_cast<double>(kDegrees)));
    } else if (loaded.kind == 'C') {  // EndCrystalRenderer.submit: the model twice its size, half a block down (not a living entity's mirrored, dropped space)
        entity = mul(scaling({2.0, 2.0, 2.0}), translation({0.0, -0.5, 0.0}));
    } else {  // LivingEntityRenderer: turned about Y, the model's y-down mirrored space flipped, dropped by 1.501 (and the size of the type)
        double sx = 1.0, sy = 1.0;
        if (pose.swell > 0.0f) {  // CreeperRenderer.scale: it swells and shivers
            const float g = std::clamp(pose.swell, 0.0f, 1.0f);
            const double shiver = 1.0 + static_cast<double>(std::sin(g * 100.0f) * g * 0.01f);
            const double f = static_cast<double>(g * g * g * g);
            sx = (1.0 + f * 0.4) * shiver;
            sy = (1.0 + f * 0.1) / shiver;
        }
        entity = mul(scaling({-k * sx, -k * sy, k * sx}), translation({0.0, -1.501, 0.0}));
        if (pose.death > 0.0f && loaded.kind != 'D') {  // Down on its side over the first second
            const float f = std::min(std::sqrt(std::min((pose.death - 1.0f) / 20.0f * 1.6f, 1.6f)), 1.0f);
            entity = mul(rotZ(static_cast<double>(f) * 90.0 * static_cast<double>(kDegrees)), entity);
        }
        entity = mul(rotY((180.0 - static_cast<double>(pose.bodyYaw)) * static_cast<double>(kDegrees)), entity);
    }
    entity = mul(translation({pose.position[0] - cam[0], pose.position[1] - cam[1], pose.position[2] - cam[2]}), entity);
    if (hands != nullptr) {  // where the arms are, in the same form PlayerBodyRenderer hands its own over: what a held item is placed from
        const auto column = [](const Xf& f, std::array<double, 16>& out) {
            for (int c = 0; c < 3; ++c) {
                for (int r = 0; r < 3; ++r) out[static_cast<std::size_t>(c * 4 + r)] = f.m[r][c];
                out[static_cast<std::size_t>(c * 4 + 3)] = 0.0;
            }
            out[12] = f.t.x;
            out[13] = f.t.y;
            out[14] = f.t.z;
            out[15] = 1.0;
        };
        const Xf root = mul(entity, partTransform(model));
        if (const EntityPart* rightArm = model.find("right_arm")) {
            column(mul(root, partTransform(*rightArm)), hands->right);
            hands->valid = true;
        }
        if (const EntityPart* leftArm = model.find("left_arm")) column(mul(root, partTransform(*leftArm)), hands->left);
    }
    const std::array<bool, 7> all = {true, true, true, true, true, true, true};
    std::vector<Vertex> vertices;
    vertices.reserve(1024);
    collect(model, Xf{}, entity, all, vertices);
    if (vertices.empty()) return;

    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    // The game's own shader is set up inside the draw: a run the pack drew leaves this one unbound.
    const auto bindShader = [&] {
        shader_.use();
        gl::UniformMatrix4fv(uProj_, 1, 0, viewProj.m.data());
        gl::Uniform3f(uLight_, pose.light[0], pose.light[1], pose.light[2]);
        gl::Uniform1i(uSkin_, 0);
        if (uFogColor_ >= 0) gl::Uniform3f(uFogColor_, fogColor[0], fogColor[1], fogColor[2]);
        if (uFogRange_ >= 0) gl::Uniform2f(uFogRange_, fogRange[0], fogRange[1]);
        if (uEnvFog_ >= 0) gl::Uniform2f(uEnvFog_, envFog[0], envFog[1]);
        // The game's red over a mob that was hit (OverlayTexture: 30% red, as long as its hurt time runs, and while it dies).
        gl::Uniform1f(uHurt_, pose.hurt > 0.0f ? 1.0f : 0.0f);
        gl::BindVertexArray(vao_);
        gl::BindBuffer(gl::ARRAY_BUFFER, vbo_);
    };
    const auto draw = [&](const std::vector<Vertex>& list, const Texture2D& texture, float r, float g, float b) {
        if (list.empty()) return;
        // A pack with gbuffers_entities draws the mob itself (and its armour and fleece).
        if (drawThroughPack(pack_, list, texture, r, g, b, 1.0f, pose.skyLight, pose.blockLight, type.c_str())) return;
        bindShader();
        texture.bind(0);
        gl::Uniform3f(uTint_, r, g, b);
        gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(list.size() * sizeof(Vertex)), list.data(), gl::STREAM_DRAW);
        gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(list.size()));
    };
    // A tamed wolf wears the tame picture of its variant rather than the wild one.
    const Texture2D& skin = pose.tamed && loaded.tameTexture ? *loaded.tameTexture : *loaded.texture;
    draw(vertices, skin, 1.0f, 1.0f, 1.0f);
    // What it wears (HumanoidArmorLayer): each piece is the model's own armour layer in the body's pose, drawn with the picture of its material —
    // leather in the game's undyed brown with a plain overlay on top, as the player's is. A type whose model has no such layer simply wears nothing.
    for (std::size_t piece = 0; piece < 4; ++piece) {
        const std::string& armorItem = pose.armor[piece];
        if (armorItem.empty()) continue;
        const EntityPart* layer = armorLayer(loaded, type, piece, armorItem);
        if (layer == nullptr) continue;
        const std::string material = armorMaterial(armorItem);
        const std::string picture = piece == 2 ? "humanoid_leggings" : "humanoid";  // (the leggings have a sheet of their own)
        const Texture2D* texture = armorTexture(picture, material);
        if (texture == nullptr) continue;
        EntityPart worn = *layer;
        copyPose(worn, model);
        std::vector<Vertex> list;
        collect(worn, Xf{}, entity, all, list);
        const bool leather = material == "leather";
        draw(list, *texture, leather ? 0.627f : 1.0f, leather ? 0.396f : 1.0f, leather ? 0.251f : 1.0f);  // (0xA06540: undyed leather)
        if (leather) {
            if (const Texture2D* overlay = armorTexture(picture, "leather_overlay")) draw(list, *overlay, 1.0f, 1.0f, 1.0f);
        }
    }
    if (loaded.wool && loaded.woolTexture && !pose.sheared) {  // (a shorn sheep has nothing on its back to draw)
        EntityPart fleece = *loaded.wool;
        copyPose(fleece, model);
        std::vector<Vertex> list;
        collect(fleece, Xf{}, entity, all, list);
        // The fleece is the sheep's dye (DyeColor's diffuse colour; whiteness of an undyed one is 0xF9FFFE).
        const float red = static_cast<float>((pose.woolColor >> 16) & 0xFFu) / 255.0f;
        const float green = static_cast<float>((pose.woolColor >> 8) & 0xFFu) / 255.0f;
        const float blue = static_cast<float>(pose.woolColor & 0xFFu) / 255.0f;
        draw(list, *loaded.woolTexture, red, green, blue);
    }
    gl::BindVertexArray(0);
}

// A mod's own model box, posed the way LivingEntityRenderer poses a mob: the model's y-down space flipped and the feet dropped to the ground (the
// translation is 1.501 blocks, and it is scaled with everything else, so a half-size model still stands on its feet), turned about the vertical axis,
// and then put where the entity is. The box itself comes in the game's own model space, so a model lifted out of the game's format goes in as it is.
void MobRenderer::renderModPart(const Matrix4f& viewProj, const std::array<double, 3>& cam, const EntityPart& part, const Texture2D& texture, const std::array<double, 3>& position,
                                float yaw, float scale, const std::array<float, 3>& tint, const std::array<float, 3>& light, float hurt, const std::array<float, 3>& fogColor,
                                const std::array<float, 2>& fogRange, const std::array<float, 2>& envFog) {
    const double k = static_cast<double>(scale);
    Xf entity = mul(scaling({-k, -k, k}), translation({0.0, -1.501, 0.0}));
    entity = mul(rotY((180.0 - static_cast<double>(yaw)) * static_cast<double>(kDegrees)), entity);
    entity = mul(translation({position[0] - cam[0], position[1] - cam[1], position[2] - cam[2]}), entity);
    const std::array<bool, 7> all = {true, true, true, true, true, true, true};
    std::vector<Vertex> vertices;
    vertices.reserve(part.polygons.size() * 6);
    collect(part, Xf{}, entity, all, vertices);
    if (vertices.empty()) return;

    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    // A mod's own model box goes into the pack's gbuffer like a mob's (it is an entity all the same).
    if (drawThroughPack(pack_, vertices, texture, tint[0], tint[1], tint[2], 1.0f, 15, 0, "")) return;
    shader_.use();
    gl::UniformMatrix4fv(uProj_, 1, 0, viewProj.m.data());
    gl::Uniform3f(uLight_, light[0], light[1], light[2]);
    gl::Uniform1i(uSkin_, 0);
    if (uFogColor_ >= 0) gl::Uniform3f(uFogColor_, fogColor[0], fogColor[1], fogColor[2]);
    if (uFogRange_ >= 0) gl::Uniform2f(uFogRange_, fogRange[0], fogRange[1]);
    if (uEnvFog_ >= 0) gl::Uniform2f(uEnvFog_, envFog[0], envFog[1]);
    gl::Uniform3f(uTint_, tint[0], tint[1], tint[2]);
    gl::Uniform1f(uHurt_, hurt > 0.0f ? 1.0f : 0.0f);
    texture.bind(0);
    gl::BindVertexArray(vao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, vbo_);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(vertices.size() * sizeof(Vertex)), vertices.data(), gl::STREAM_DRAW);
    gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(vertices.size()));
    gl::BindVertexArray(0);
}

// The model of an item frame (block/template_item_frame: a few boxes) with its two pictures, read the first time one is drawn.
void MobRenderer::loadFrame(FrameModel& frame, bool glow) {
    frame.tried = true;
    const auto text = [&](const std::string& path) { return resources_->readText(ResourceLocation("minecraft", path)); };
    const auto own = text(std::string("models/block/") + (glow ? "glow_item_frame" : "item_frame") + ".json");
    const auto shape = text("models/block/template_item_frame.json");
    if (!own || !shape) return;
    const nlohmann::json ownJson = nlohmann::json::parse(*own, nullptr, false), shapeJson = nlohmann::json::parse(*shape, nullptr, false);
    if (!ownJson.is_object() || !shapeJson.is_object() || !ownJson.contains("textures") || !shapeJson.contains("elements")) return;
    const auto picture = [&](const char* name) -> std::unique_ptr<Texture2D> {
        if (!ownJson["textures"].contains(name) || !ownJson["textures"][name].is_string()) return nullptr;
        std::string path = ownJson["textures"][name].get<std::string>();
        if (path.compare(0, 10, "minecraft:") == 0) path.erase(0, 10);
        const auto bytes = resources_->readBytes(ResourceLocation("minecraft", "textures/" + path + ".png"));
        const auto image = bytes ? decodePng(*bytes) : std::nullopt;
        return image ? std::make_unique<Texture2D>(*image, FilterMode::Nearest) : nullptr;
    };
    frame.wood = picture("wood");
    frame.back = picture("back");
    if (!frame.wood || !frame.back) return;
    for (const nlohmann::json& element : shapeJson["elements"]) {
        const float x0 = element["from"][0].get<float>(), y0 = element["from"][1].get<float>(), z0 = element["from"][2].get<float>();
        const float x1 = element["to"][0].get<float>(), y1 = element["to"][1].get<float>(), z1 = element["to"][2].get<float>();
        for (const auto& [name, face] : element["faces"].items()) {
            FrameFace f;
            f.back = face.value("texture", std::string()) == "#back";
            const float u0 = face["uv"][0].get<float>() / 16.0f, v0 = face["uv"][1].get<float>() / 16.0f, u1 = face["uv"][2].get<float>() / 16.0f, v1 = face["uv"][3].get<float>() / 16.0f;
            // the corners as someone outside the face sees them: top left, top right, bottom right, bottom left
            std::array<std::array<float, 3>, 4> c{};
            if (name == "north") c = {{{x1, y1, z0}, {x0, y1, z0}, {x0, y0, z0}, {x1, y0, z0}}};
            else if (name == "south") c = {{{x0, y1, z1}, {x1, y1, z1}, {x1, y0, z1}, {x0, y0, z1}}};
            else if (name == "west") c = {{{x0, y1, z0}, {x0, y1, z1}, {x0, y0, z1}, {x0, y0, z0}}};
            else if (name == "east") c = {{{x1, y1, z1}, {x1, y1, z0}, {x1, y0, z0}, {x1, y0, z1}}};
            else if (name == "up") c = {{{x0, y1, z0}, {x1, y1, z0}, {x1, y1, z1}, {x0, y1, z1}}};
            else if (name == "down") c = {{{x0, y0, z1}, {x1, y0, z1}, {x1, y0, z0}, {x0, y0, z0}}};
            else continue;
            const float us[4] = {u0, u1, u1, u0}, vs[4] = {v0, v0, v1, v1};
            for (std::size_t i = 0; i < 4; ++i) f.v[i] = {c[i][0], c[i][1], c[i][2], us[i], vs[i]};
            frame.faces.push_back(f);
        }
    }
    frame.ok = !frame.faces.empty();
}

void MobRenderer::renderItemFrame(const Matrix4f& viewProj, const std::array<double, 3>& cam, bool glow, const std::array<double, 3>& position, float yaw, const Texture2D* icon, int rotation,
                                  const std::array<float, 3>& light, const std::array<float, 3>* itemLight) {
    FrameModel& frame = glow ? glowFrame_ : plainFrame_;
    if (!frame.tried) loadFrame(frame, glow);
    if (!frame.ok) return;
    // ItemFrameRenderer: the model's block is centred 0.46875 in front of the entity (the entity is the middle of the frame's plane, against the wall) and turned by 180 - yaw
    const double radians = static_cast<double>(yaw) * static_cast<double>(kDegrees);
    const Xf place = mul(translation({position[0] - cam[0] - std::sin(radians) * 0.46875, position[1] - cam[1], position[2] - cam[2] + std::cos(radians) * 0.46875}),
                         rotY((180.0 - static_cast<double>(yaw)) * static_cast<double>(kDegrees)));
    std::vector<Vertex> wood, back;
    for (const FrameFace& face : frame.faces) {
        std::vector<Vertex>& list = face.back ? back : wood;
        Vertex v[4];
        for (std::size_t i = 0; i < 4; ++i) {
            const V3 p = apply(place, {(face.v[i][0] - 8.0) / 16.0, (face.v[i][1] - 8.0) / 16.0, (face.v[i][2] - 8.0) / 16.0});
            v[i] = {static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z), face.v[i][3], face.v[i][4], 1.0f};
        }
        list.insert(list.end(), {v[0], v[1], v[2], v[0], v[2], v[3]});
    }
    std::vector<Vertex> item;
    if (icon != nullptr) {  // the picture of the item, half a block square, a hair in front of the back panel and turned by the frame's rotation
        const Xf turn = mul(place, rotZ(static_cast<double>(rotation & 7) * 45.0 * static_cast<double>(kDegrees)));
        const double z = 0.4475;
        const double corner[4][2] = {{0.25, 0.25}, {-0.25, 0.25}, {-0.25, -0.25}, {0.25, -0.25}};
        const float us[4] = {0.0f, 1.0f, 1.0f, 0.0f}, vs[4] = {0.0f, 0.0f, 1.0f, 1.0f};
        Vertex v[4];
        for (std::size_t i = 0; i < 4; ++i) {
            const V3 p = apply(turn, {corner[i][0], corner[i][1], z});
            v[i] = {static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z), us[i], vs[i], 1.0f};
        }
        item.insert(item.end(), {v[0], v[1], v[2], v[0], v[2], v[3]});
    }
    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    shader_.use();
    gl::UniformMatrix4fv(uProj_, 1, 0, viewProj.m.data());
    gl::Uniform3f(uLight_, light[0], light[1], light[2]);
    gl::Uniform1i(uSkin_, 0);
    gl::Uniform3f(uTint_, 1.0f, 1.0f, 1.0f);
    gl::Uniform1f(uHurt_, 0.0f);
    if (uFogColor_ >= 0) gl::Uniform3f(uFogColor_, 0.0f, 0.0f, 0.0f);
    if (uFogRange_ >= 0) gl::Uniform2f(uFogRange_, 1.0e9f, 1.0e9f);
    if (uEnvFog_ >= 0) gl::Uniform2f(uEnvFog_, 1.0e9f, 1.0e9f);
    gl::BindVertexArray(vao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, vbo_);
    const auto draw = [&](const std::vector<Vertex>& list, const Texture2D& texture) {
        if (list.empty()) return;
        texture.bind(0);
        gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(list.size() * sizeof(Vertex)), list.data(), gl::STREAM_DRAW);
        gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(list.size()));
    };
    draw(wood, *frame.wood);
    draw(back, *frame.back);
    if (icon != nullptr) {
        if (itemLight != nullptr) gl::Uniform3f(uLight_, (*itemLight)[0], (*itemLight)[1], (*itemLight)[2]);  // (a glow frame's item: full brightness)
        draw(item, *icon);
    }
    gl::BindVertexArray(0);
}

// A painting: the picture on a flat square of the painting's size, with the back picture on the other side. `position` is the middle of it (where the entity is), `yaw` the way it
// faces (0 faces south, a quarter turn at a time as the game turns paintings). Nothing is drawn for a picture the game's files do not have.
void MobRenderer::renderPainting(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::string& name, int widthBlocks, int heightBlocks, const std::array<double, 3>& position,
                                 float yaw, const std::array<float, 3>& light) {
    const auto textureOf = [&](const std::string& file) -> Texture2D* {
        auto it = paintingTextures_.find(file);
        if (it == paintingTextures_.end()) {
            std::unique_ptr<Texture2D> texture;
            const auto bytes = resources_->readBytes(ResourceLocation("minecraft", "textures/painting/" + file + ".png"));
            if (const auto image = bytes ? decodePng(*bytes) : std::nullopt) texture = std::make_unique<Texture2D>(*image, FilterMode::Nearest);
            it = paintingTextures_.emplace(file, std::move(texture)).first;
        }
        return it->second.get();
    };
    Texture2D* front = textureOf(name);
    if (front == nullptr || widthBlocks <= 0 || heightBlocks <= 0) return;
    Texture2D* back = textureOf("back");
    const double radians = static_cast<double>(yaw) * static_cast<double>(kDegrees);
    const double fx = -std::sin(radians), fz = std::cos(radians);   // the way it faces
    const double rx = std::cos(radians), rz = std::sin(radians);    // to the right of someone who looks at it
    const double hw = widthBlocks / 2.0, hh = heightBlocks / 2.0;
    const double cx = position[0] - cam[0], cy = position[1] - cam[1], cz = position[2] - cam[2];
    const auto quad = [&](double depth, bool flip) {
        std::vector<Vertex> v;
        const double ox = cx + fx * depth, oz = cz + fz * depth;
        const auto corner = [&](double sx, double sy, float u, float vv) {
            const double s = flip ? -sx : sx;
            return Vertex{static_cast<float>(ox + rx * s * hw), static_cast<float>(cy + sy * hh), static_cast<float>(oz + rz * s * hw), flip ? 1.0f - u : u, vv, 1.0f};
        };
        const Vertex a = corner(-1, 1, 0.0f, 0.0f), b = corner(1, 1, 1.0f, 0.0f), c = corner(1, -1, 1.0f, 1.0f), d = corner(-1, -1, 0.0f, 1.0f);
        v.insert(v.end(), {a, b, c, a, c, d});
        return v;
    };
    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    shader_.use();
    gl::UniformMatrix4fv(uProj_, 1, 0, viewProj.m.data());
    gl::Uniform3f(uLight_, light[0], light[1], light[2]);
    gl::Uniform1i(uSkin_, 0);
    gl::Uniform3f(uTint_, 1.0f, 1.0f, 1.0f);
    gl::Uniform1f(uHurt_, 0.0f);
    if (uFogColor_ >= 0) gl::Uniform3f(uFogColor_, 0.0f, 0.0f, 0.0f);
    if (uFogRange_ >= 0) gl::Uniform2f(uFogRange_, 1.0e9f, 1.0e9f);
    if (uEnvFog_ >= 0) gl::Uniform2f(uEnvFog_, 1.0e9f, 1.0e9f);
    gl::BindVertexArray(vao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, vbo_);
    const auto draw = [&](const std::vector<Vertex>& list, const Texture2D& texture) {
        texture.bind(0);
        gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(list.size() * sizeof(Vertex)), list.data(), gl::STREAM_DRAW);
        gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(list.size()));
    };
    draw(quad(0.03125, false), *front);                       // the picture, on the front face (1/32 of a block out)
    if (back != nullptr) draw(quad(-0.03125, true), *back);   // the back
    gl::BindVertexArray(0);
}

// The flames a burning mob wears: the game draws them for every entity whose displayFireAnimation is set (EntityRenderDispatcher.submit, FlameFeatureRenderer). The entity is
// scaled by its own width times 1.4 and the fire is laid on it in layers, each one quad in front of the mob and facing the camera, 1.4 tall in that scaled space; every layer
// after the first is 0.45 higher, a tenth narrower, 0.03 nearer in, and takes the other of the game's two fire pictures (the pair whose alternation is what makes fire flicker).
// The layers stop when the entity's own height runs out: a chicken wears two, a zombie five. The quads face the camera because the game turns the fan by the camera's own
// orientation; here it is turned towards the camera's position, which is the same thing seen from a player's eyes.
void MobRenderer::renderFlame(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::array<double, 3>& position, float width, float height, long long worldTick,
                              const std::array<float, 3>& fogColor, const std::array<float, 2>& fogRange, const std::array<float, 2>& envFog) {
    if (width <= 0.0f || height <= 0.0f) return;
    if (!fireTried_) {  // (each is a strip of 32 pictures, one above the other, as the game's own animation of it says)
        fireTried_ = true;
        for (int i = 0; i < 2; ++i) {
            const auto bytes = resources_->readBytes(ResourceLocation("minecraft", "textures/block/fire_" + std::to_string(i) + ".png"));
            const auto image = bytes ? decodePng(*bytes) : std::nullopt;
            if (image && !image->empty()) fireTextures_[static_cast<std::size_t>(i)] = std::make_unique<Texture2D>(*image, FilterMode::Nearest);
        }
    }
    const Texture2D* const pictures[2] = {fireTextures_[0].get(), fireTextures_[1].get()};
    if (pictures[0] == nullptr || pictures[1] == nullptr) return;
    const double scale = static_cast<double>(width) * 1.4;
    // The game puts the fan where the entity stands, scaled and then turned about Y by the camera: its own +z ends up pointing at the viewer.
    const Xf place = mul(translation({position[0] - cam[0], position[1] - cam[1], position[2] - cam[2]}), rotY(std::atan2(cam[0] - position[0], cam[2] - position[2])));
    std::vector<Vertex> vertices[2];
    double left = static_cast<double>(height) / scale, half = 0.5, lift = 0.0, near = 1.4;
    for (int layer = 0; left > 0.0; ++layer) {
        const std::size_t which = static_cast<std::size_t>((layer / 2) % 2);
        const Texture2D& picture = *pictures[which];
        const int frames = std::max(1, picture.height() / picture.width());
        // The file's own animation plays the sixteenth picture first; one picture a tick, the same for every burning mob (the game animates the texture once for all of them).
        const int frame = static_cast<int>(((worldTick + 16) % frames + frames) % frames);
        float u0 = 0.0f, u1 = 1.0f;
        if (which == 0) std::swap(u0, u1);  // (that copy of the picture is mirrored)
        const float v0 = static_cast<float>(frame) / static_cast<float>(frames), v1 = static_cast<float>(frame + 1) / static_cast<float>(frames);
        const double corner[4][3] = {{-half, -lift, near}, {half, -lift, near}, {half, 1.4 - lift, near}, {-half, 1.4 - lift, near}};
        const float us[4] = {u1, u0, u0, u1}, vs[4] = {v1, v1, v0, v0};
        Vertex v[4];
        for (int i = 0; i < 4; ++i) {
            const V3 p = apply(place, {corner[i][0] * scale, corner[i][1] * scale, corner[i][2] * scale});
            v[i] = {static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z), us[i], vs[i], 1.0f};
        }
        vertices[which].insert(vertices[which].end(), {v[0], v[1], v[2], v[0], v[2], v[3]});
        left -= 0.45;
        lift -= 0.45;
        half *= 0.9;
        near -= 0.03;
    }
    if (vertices[0].empty() && vertices[1].empty()) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    shader_.use();
    gl::UniformMatrix4fv(uProj_, 1, 0, viewProj.m.data());
    gl::Uniform3f(uLight_, 1.0f, 1.0f, 1.0f);  // (the game draws the flames at full brightness, whatever light the mob stands in)
    gl::Uniform1i(uSkin_, 0);
    gl::Uniform3f(uTint_, 1.0f, 1.0f, 1.0f);
    gl::Uniform1f(uHurt_, 0.0f);
    if (uFogColor_ >= 0) gl::Uniform3f(uFogColor_, fogColor[0], fogColor[1], fogColor[2]);
    if (uFogRange_ >= 0) gl::Uniform2f(uFogRange_, fogRange[0], fogRange[1]);
    if (uEnvFog_ >= 0) gl::Uniform2f(uEnvFog_, envFog[0], envFog[1]);
    gl::BindVertexArray(vao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, vbo_);
    for (std::size_t i = 0; i < 2; ++i) {
        if (vertices[i].empty()) continue;
        pictures[i]->bind(0);
        gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(vertices[i].size() * sizeof(Vertex)), vertices[i].data(), gl::STREAM_DRAW);
        gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(vertices[i].size()));
    }
    gl::BindVertexArray(0);
}

// A fishing hook (FishingHookRenderer): the bobber, a ball a quarter of a block across with the half above its middle white and the
// half below it red (drawn as two boxes: a box is what this renderer makes, and at that size the difference is a pixel or two), and
// the line from the rod's tip to it, a thin white strand that sags between them. The shader colours the faces, so the only picture
// either needs is one white pixel.
void MobRenderer::renderFishingHook(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::array<double, 3>& position,
                                    const std::array<double, 3>& lineFrom, const std::array<float, 3>& light) {
    if (hookTexture_ == nullptr) {
        Image white;
        white.width = white.height = 1;
        white.rgba = {255, 255, 255, 255};
        hookTexture_ = std::make_unique<Texture2D>(white, FilterMode::Nearest);
    }
    const float cx = static_cast<float>(position[0] - cam[0]), cy = static_cast<float>(position[1] - cam[1]), cz = static_cast<float>(position[2] - cam[2]);
    constexpr float h = 0.125f;  // (a quarter of a block: the game's bobber)
    std::vector<Vertex> upper, lower, strand;
    // A box from y0 to y1 (in the bobber's own space), the faces shaded as the game shades a model's (up 1, down 0.5, ±z 0.8, ±x 0.6).
    const auto box = [&](std::vector<Vertex>& out, float y0, float y1) {
        const auto quad = [&](const float a[3], const float b[3], const float c[3], const float d[3], float shade) {
            for (const float* p : {a, b, c, a, c, d}) out.push_back({cx + p[0], cy + p[1], cz + p[2], 0.5f, 0.5f, shade});
        };
        const float x0 = -h, x1 = h, z0 = -h, z1 = h;
        const float top[4][3] = {{x0, y1, z0}, {x0, y1, z1}, {x1, y1, z1}, {x1, y1, z0}};
        const float bottom[4][3] = {{x0, y0, z1}, {x0, y0, z0}, {x1, y0, z0}, {x1, y0, z1}};
        const float north[4][3] = {{x1, y0, z0}, {x0, y0, z0}, {x0, y1, z0}, {x1, y1, z0}};
        const float south[4][3] = {{x0, y0, z1}, {x1, y0, z1}, {x1, y1, z1}, {x0, y1, z1}};
        const float east[4][3] = {{x1, y0, z1}, {x1, y0, z0}, {x1, y1, z0}, {x1, y1, z1}};
        const float west[4][3] = {{x0, y0, z0}, {x0, y0, z1}, {x0, y1, z1}, {x0, y1, z0}};
        quad(top[0], top[1], top[2], top[3], 1.0f);
        quad(bottom[0], bottom[1], bottom[2], bottom[3], 0.5f);
        quad(north[0], north[1], north[2], north[3], 0.8f);
        quad(south[0], south[1], south[2], south[3], 0.8f);
        quad(east[0], east[1], east[2], east[3], 0.6f);
        quad(west[0], west[1], west[2], west[3], 0.6f);
    };
    box(upper, 0.0f, h);
    box(lower, -h, 0.0f);
    // The line, sixteen steps from the rod's tip to the bobber, each a quad across the way it is seen (the game draws it as a strip):
    // a hundredth of a block wide at the far end and a hair wider at the near one, so it stays a pixel or two wide on the screen.
    {
        const double span = std::sqrt((position[0] - lineFrom[0]) * (position[0] - lineFrom[0]) + (position[2] - lineFrom[2]) * (position[2] - lineFrom[2]));
        const double sag = std::min(0.12, 0.02 * span);  // (the strand hangs a little below the straight run, more the further the cast)
        const auto at = [&](double u) {
            return std::array<double, 3>{lineFrom[0] + (position[0] - lineFrom[0]) * u,
                                         lineFrom[1] + (position[1] - lineFrom[1]) * u - sag * std::sin(u * 3.14159265358979),
                                         lineFrom[2] + (position[2] - lineFrom[2]) * u};
        };
        constexpr int kSteps = 16;
        for (int i = 0; i < kSteps; ++i) {
            const std::array<double, 3> a = at(static_cast<double>(i) / kSteps), b = at(static_cast<double>(i + 1) / kSteps);
            const double pa[3] = {a[0] - cam[0], a[1] - cam[1], a[2] - cam[2]};
            const double pb[3] = {b[0] - cam[0], b[1] - cam[1], b[2] - cam[2]};
            const double d[3] = {pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2]};
            const double m[3] = {(pa[0] + pb[0]) * 0.5, (pa[1] + pb[1]) * 0.5, (pa[2] + pb[2]) * 0.5};
            double n[3] = {d[1] * m[2] - d[2] * m[1], d[2] * m[0] - d[0] * m[2], d[0] * m[1] - d[1] * m[0]};  // across the line and the eye
            const double length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (length < 1.0e-9) continue;
            const double halfA = 0.0125, halfB = 0.008;  // the near end a little wider
            for (double& c : n) c /= length;
            const auto corner = [&](const double* p, double side, double half_) {
                strand.push_back({static_cast<float>(p[0] + n[0] * side * half_), static_cast<float>(p[1] + n[1] * side * half_),
                                  static_cast<float>(p[2] + n[2] * side * half_), 0.5f, 0.5f, 1.0f});
            };
            corner(pa, -1.0, halfA);
            corner(pa, 1.0, halfA);
            corner(pb, 1.0, halfB);
            corner(pa, -1.0, halfA);
            corner(pb, 1.0, halfB);
            corner(pb, -1.0, halfB);
        }
    }
    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    shader_.use();
    gl::UniformMatrix4fv(uProj_, 1, 0, viewProj.m.data());
    gl::Uniform3f(uLight_, light[0], light[1], light[2]);
    gl::Uniform1i(uSkin_, 0);
    gl::Uniform1f(uHurt_, 0.0f);
    if (uFogColor_ >= 0) gl::Uniform3f(uFogColor_, 0.0f, 0.0f, 0.0f);
    if (uFogRange_ >= 0) gl::Uniform2f(uFogRange_, 1.0e9f, 1.0e9f);
    if (uEnvFog_ >= 0) gl::Uniform2f(uEnvFog_, 1.0e9f, 1.0e9f);
    gl::BindVertexArray(vao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, vbo_);
    hookTexture_->bind(0);
    const auto draw = [&](const std::vector<Vertex>& list, float r, float g, float b) {
        if (list.empty()) return;
        gl::Uniform3f(uTint_, r, g, b);
        gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(list.size() * sizeof(Vertex)), list.data(), gl::STREAM_DRAW);
        gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(list.size()));
    };
    draw(strand, 1.0f, 1.0f, 1.0f);
    draw(upper, 1.0f, 1.0f, 1.0f);
    draw(lower, 1.0f, 0.0f, 0.0f);
    gl::BindVertexArray(0);
}

// ExperienceOrbRenderer: one picture of the sheets out of sixteen, a third of a block across, a tenth of a block above where the orb is and
// turned to face the camera about the vertical, at full brightness (an orb is its own light) and brightening and dimming a little as it ages.
// The texture's own colours are the yellow-green of the orb; the pulse is the shade of its corners, so every orb is one draw call.
void MobRenderer::renderExperienceOrbs(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::vector<XpOrb>& orbs, double partialTick,
                                       const std::array<float, 3>& fogColor, const std::array<float, 2>& fogRange, const std::array<float, 2>& envFog) {
    if (orbs.empty()) return;
    if (!orbTried_) {  // (it is under entity/experience/: the sheet of an orb, as the game keeps it)
        orbTried_ = true;
        const auto bytes = resources_->readBytes(ResourceLocation("minecraft", "textures/entity/experience/experience_orb.png"));
        const auto image = bytes ? decodePng(*bytes) : std::nullopt;
        if (image && !image->empty()) orbTexture_ = std::make_unique<Texture2D>(*image, FilterMode::Nearest);
        falcon::log::line("xp: orb renderer: %s (%dx%d)\n", orbTexture_ ? "picture loaded" : "NO PICTURE", image ? image->width : 0, image ? image->height : 0);
    }
    if (orbTexture_ == nullptr) return;
    std::vector<Vertex> vertices;
    for (const XpOrb& orb : orbs) {
        if (orb.count <= 0) continue;
        const double x = orb.xo + (orb.x - orb.xo) * partialTick;
        const double y = orb.yo + (orb.y - orb.yo) * partialTick;
        const double z = orb.zo + (orb.z - orb.zo) * partialTick;
        const double dx = x - cam[0], dy = y - cam[1], dz = z - cam[2];
        if (dx * dx + dy * dy + dz * dz > 48.0 * 48.0) continue;  // (the game draws entities out to the render distance; an orb is a speck)
        const Xf place = mul(translation({dx, dy + 0.1, dz}), mul(rotY(std::atan2(cam[0] - x, cam[2] - z)), scaling({0.3, 0.3, 0.3})));
        const int icon = orb.icon();
        const float u0 = static_cast<float>(icon % 4) / 4.0f, u1 = static_cast<float>(icon % 4 + 1) / 4.0f;
        const float v0 = static_cast<float>(icon / 4) / 4.0f, v1 = static_cast<float>(icon / 4 + 1) / 4.0f;
        // The game's own corners: a block across, from a quarter below its middle to three quarters above it.
        const double corner[4][3] = {{-0.5, -0.25, 0.0}, {0.5, -0.25, 0.0}, {0.5, 0.75, 0.0}, {-0.5, 0.75, 0.0}};
        const float us[4] = {u0, u1, u1, u0}, vs[4] = {v1, v1, v0, v0};
        const float pulse = static_cast<float>(0.85 + 0.15 * std::sin((static_cast<double>(orb.age) + partialTick) * 0.6));
        Vertex v[4];
        for (int i = 0; i < 4; ++i) {
            const V3 p = apply(place, {corner[i][0], corner[i][1], corner[i][2]});
            v[i] = {static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z), us[i], vs[i], pulse};
        }
        vertices.insert(vertices.end(), {v[0], v[1], v[2], v[0], v[2], v[3]});
    }
    if (vertices.empty()) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);  // (a sprite: it is seen from one side only, and that side is always towards the camera)
    gl::Disable(gl::BLEND);
    shader_.use();
    gl::UniformMatrix4fv(uProj_, 1, 0, viewProj.m.data());
    gl::Uniform3f(uLight_, 1.0f, 1.0f, 1.0f);  // full bright, as the game draws an orb (LightTexture.FULL_BRIGHT)
    gl::Uniform1i(uSkin_, 0);
    // The game's sheet is greyscale, and the yellow-green of an orb is the tint of its own renderer (about a third of the blue of the white);
    // the pulse of its age is the shade of the corners.
    gl::Uniform3f(uTint_, 1.0f, 1.0f, 0.45f);
    gl::Uniform1f(uHurt_, 0.0f);
    if (uFogColor_ >= 0) gl::Uniform3f(uFogColor_, fogColor[0], fogColor[1], fogColor[2]);
    if (uFogRange_ >= 0) gl::Uniform2f(uFogRange_, fogRange[0], fogRange[1]);
    if (uEnvFog_ >= 0) gl::Uniform2f(uEnvFog_, envFog[0], envFog[1]);
    gl::BindVertexArray(vao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, vbo_);
    orbTexture_->bind(0);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(vertices.size() * sizeof(Vertex)), vertices.data(), gl::STREAM_DRAW);
    gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(vertices.size()));
    gl::BindVertexArray(0);
}

}  // namespace falcon
