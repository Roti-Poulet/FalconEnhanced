#include "falcon/render/hand_renderer.hpp"

#include "falcon/render/async_cull.hpp"

#include "falcon/render/world_renderer.hpp"
#include "falcon/util/log.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/world/projectile_rules.hpp"
#include "falcon/worldgen/random.hpp"

#include <algorithm>
#include <cstdlib>
#include <array>
#include <cmath>

namespace falcon {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg = kPi / 180.0;

// The game's lighting for an item that stands up in the world (Lighting.Entry.ITEMS_3D with light.glsl): two lamps,
// normalize(0.2, 1, -0.7) and normalize(-0.2, 1, 0.7), which stay in the item's own axes, and
//   shade = min(1, (max(0, dot(L0, n)) + max(0, dot(L1, n))) * 0.6 + 0.4).
// A cube comes out at 1.0 on top, 0.74 on north and south, 0.50 on east and west and 0.4 underneath - not the chunk
// mesher's own table (faceShade), which is for a block standing in the world rather than for an item. The inventory's
// icons are lit the same way (ItemIcons::rasterize), because the game renders a held, dropped or menu item through one
// piece of code. An item whose model says "gui_light": "front" (a flat one) uses ITEMS_FLAT instead: its one lamp faces
// the item's own picture, so the picture has the full light and every thin edge the least.
float itemShade(const ModelQuad& q, bool frontLit) {
    const auto& a0 = q.pos[0];
    const auto& a1 = q.pos[1];
    const auto& a2 = q.pos[2];
    const double e1[3] = {static_cast<double>(a1[0] - a0[0]), static_cast<double>(a1[1] - a0[1]), static_cast<double>(a1[2] - a0[2])};
    const double e2[3] = {static_cast<double>(a2[0] - a0[0]), static_cast<double>(a2[1] - a0[1]), static_cast<double>(a2[2] - a0[2])};
    double n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
    const double length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (!(length > 1e-9)) return 1.0f;
    for (double& c : n) c /= length;
    if (frontLit) return static_cast<float>(std::min(1.0, std::abs(n[2]) * 0.6 + 0.4));
    constexpr double kL0[3] = {0.161696, 0.808479, -0.565936};
    constexpr double kL1[3] = {-0.161696, 0.808479, 0.565936};
    const auto dot = [&](const double* l) { return std::max(0.0, l[0] * n[0] + l[1] * n[1] + l[2] * n[2]); };
    return static_cast<float>(std::min(1.0, (dot(kL0) + dot(kL1)) * 0.6 + 0.4));
}

// A 4x4 matrix (column-major like Matrix4f) in doubles, for the chain of translations and rotations of the first-person hand.
struct M4 {
    std::array<double, 16> m{};
    static M4 id() {
        M4 r;
        r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1.0;
        return r;
    }
    M4 operator*(const M4& b) const {
        M4 r;
        for (int c = 0; c < 4; ++c) {
            for (int row = 0; row < 4; ++row) {
                double s = 0.0;
                for (int k = 0; k < 4; ++k) s += m[static_cast<std::size_t>(k * 4 + row)] * b.m[static_cast<std::size_t>(c * 4 + k)];
                r.m[static_cast<std::size_t>(c * 4 + row)] = s;
            }
        }
        return r;
    }
    [[nodiscard]] std::array<double, 3> point(double x, double y, double z) const {
        return {m[0] * x + m[4] * y + m[8] * z + m[12], m[1] * x + m[5] * y + m[9] * z + m[13], m[2] * x + m[6] * y + m[10] * z + m[14]};
    }
    [[nodiscard]] std::array<double, 3> direction(double x, double y, double z) const {
        return {m[0] * x + m[4] * y + m[8] * z, m[1] * x + m[5] * y + m[9] * z, m[2] * x + m[6] * y + m[10] * z};
    }
    [[nodiscard]] Matrix4f toFloat() const {
        Matrix4f r;
        for (std::size_t i = 0; i < 16; ++i) r.m[i] = static_cast<float>(m[i]);
        return r;
    }
};
M4 translate(double x, double y, double z) {
    M4 r = M4::id();
    r.m[12] = x;
    r.m[13] = y;
    r.m[14] = z;
    return r;
}
M4 scaleBy(double x, double y, double z) {
    M4 r = M4::id();
    r.m[0] = x;
    r.m[5] = y;
    r.m[10] = z;
    return r;
}
M4 rotX(double deg) {
    const double c = std::cos(deg * kDeg), s = std::sin(deg * kDeg);
    M4 r = M4::id();
    r.m[5] = c;
    r.m[6] = s;
    r.m[9] = -s;
    r.m[10] = c;
    return r;
}
M4 rotY(double deg) {
    const double c = std::cos(deg * kDeg), s = std::sin(deg * kDeg);
    M4 r = M4::id();
    r.m[0] = c;
    r.m[2] = -s;
    r.m[8] = s;
    r.m[10] = c;
    return r;
}
M4 rotZ(double deg) {
    const double c = std::cos(deg * kDeg), s = std::sin(deg * kDeg);
    M4 r = M4::id();
    r.m[0] = c;
    r.m[1] = s;
    r.m[4] = -s;
    r.m[5] = c;
    return r;
}

// The model's own placement for a display context (translation in 1/16, rotation X then Y then Z as a
// quaternion rotationXYZ = Rx * Ry * Rz, scale). For the left hand the y and z rotations and the x shift are mirrored.
M4 applyTransform(const DisplayTransform& t, bool leftHand) {
    double rx = t.rotation[0], ry = t.rotation[1], rz = t.rotation[2];
    if (leftHand) {
        ry = -ry;
        rz = -rz;
    }
    const double tx = (leftHand ? -t.translation[0] : t.translation[0]) / 16.0;
    return translate(tx, t.translation[1] / 16.0, t.translation[2] / 16.0) * rotX(rx) * rotY(ry) * rotZ(rz) *
           scaleBy(t.scale[0], t.scale[1], t.scale[2]);
}

// The game's own light map (assets/shaders/core/lightmap.fsh) for a sky and a block light level; the same formula the
// world shader uses, see lightColor() there.
struct EntitySkyLight {
    float factor = 1.0f;
    std::array<float, 3> color{1.0f, 1.0f, 1.0f};
    std::array<float, 3> ambient{0.0f, 0.0f, 0.0f};
};
EntitySkyLight g_entitySky;

std::array<float, 3> lightMapColor(int sky, int block, float gamma) {
    const auto curve = [](float l) { return l / (4.0f - 3.0f * l); };
    const float skyLevel = static_cast<float>(sky) / 15.0f;
    const float blockLevel = static_cast<float>(block) / 15.0f;
    const float skyBrightness = curve(skyLevel) * g_entitySky.factor;
    const float blockBrightness = curve(blockLevel) * 1.4f;
    const float parabolic = (2.0f * blockLevel - 1.0f) * (2.0f * blockLevel - 1.0f);
    constexpr std::array<float, 3> kTint = {1.0f, 0.84705883f, 0.54901963f};  // #FFD88C
    std::array<float, 3> c{};
    for (int i = 0; i < 3; ++i) {
        const float tint = kTint[static_cast<std::size_t>(i)] + (1.0f - kTint[static_cast<std::size_t>(i)]) * (0.9f * parabolic);
        c[static_cast<std::size_t>(i)] = std::clamp(g_entitySky.ambient[static_cast<std::size_t>(i)] + g_entitySky.color[static_cast<std::size_t>(i)] * skyBrightness + tint * blockBrightness, 0.0f, 1.0f);
    }
    const float m = std::max({c[0], c[1], c[2]});
    if (m > 0.0f) {
        const float inverted = 1.0f - m;
        const float scaled = (1.0f - inverted * inverted * inverted * inverted) / m;
        for (float& v : c) v += (v * scaled - v) * gamma;
    }
    return c;
}

constexpr char kArmVertex[] = R"(// vk: arm.vert
#version 330 core
layout(location = 0) in vec3 aPos;   // camera space
layout(location = 1) in vec2 aUv;    // 0..1 on the 64x64 skin
layout(location = 2) in float aShade;
uniform mat4 uProj;
uniform vec3 uFogColor;
uniform vec2 uFogRange;
uniform vec2 uEnvFog;
out vec2 vUv;
out float vShade;
out float vDist;
void main() {
    gl_Position = uProj * vec4(aPos, 1.0);
    vUv = aUv;
    vShade = aShade;
    vDist = length(aPos);
}
)";

constexpr char kArmFragment[] = R"(// vk: arm.frag
#version 330 core
in vec2 vUv;
in float vShade;
in float vDist;
uniform sampler2D uSkin;
uniform vec3 uLight;
out vec4 frag;
uniform vec3 uFogColor;
uniform vec2 uFogRange;
uniform vec2 uEnvFog;
void main() {
    vec4 c = texture(uSkin, vUv);
    if (c.a < 0.1) discard;
    frag = vec4(c.rgb * vShade * uLight, 1.0);
    float fog = max(clamp((vDist - uFogRange.x) / (uFogRange.y - uFogRange.x), 0.0, 1.0),
                    clamp((vDist - uEnvFog.x) / (uEnvFog.y - uEnvFog.x), 0.0, 1.0));
    frag = vec4(mix(frag.rgb, uFogColor, fog), frag.a);
}
)";

struct ArmVertex {
    float x, y, z, u, v, shade;
};

// One face of a cuboid of the player model: its four corners (top-left, top-right, bottom-left, bottom-right as seen from
// outside with the model's "up"), its skin rectangle, and the direction it faces.
struct BoxFace {
    std::array<double, 3> tl, tr, bl, br;
    double u0, v0, u1, v1;  // skin pixels
    std::array<double, 3> normal;
};

// The six faces of ModelPart.Cube: `texOffs` (u, v), the box at (x, y, z) of size (w, h, d), inflated. Model space has y pointing
// down, the front of the model is -z.
std::vector<BoxFace> boxFaces(double u, double v, double x, double y, double z, double w, double h, double d, double inflate) {
    const double x0 = x - inflate, x1 = x + w + inflate, y0 = y - inflate, y1 = y + h + inflate, z0 = z - inflate, z1 = z + d + inflate;
    std::vector<BoxFace> f;
    // -z, the front: u grows with +x.
    f.push_back({{x0, y0, z0}, {x1, y0, z0}, {x0, y1, z0}, {x1, y1, z0}, u + d, v + d, u + d + w, v + d + h, {0, 0, -1}});
    // +z, the back: u grows with -x.
    f.push_back({{x1, y0, z1}, {x0, y0, z1}, {x1, y1, z1}, {x0, y1, z1}, u + d + w + d, v + d, u + d + w + d + w, v + d + h, {0, 0, 1}});
    // -x: u grows toward the front (-z).
    f.push_back({{x0, y0, z1}, {x0, y0, z0}, {x0, y1, z1}, {x0, y1, z0}, u, v + d, u + d, v + d + h, {-1, 0, 0}});
    // +x: u grows toward the back (+z).
    f.push_back({{x1, y0, z0}, {x1, y0, z1}, {x1, y1, z0}, {x1, y1, z1}, u + d + w, v + d, u + d + w + d, v + d + h, {1, 0, 0}});
    // y min (the shoulder end): v grows toward the front (-z), u with +x.
    f.push_back({{x0, y0, z1}, {x1, y0, z1}, {x0, y0, z0}, {x1, y0, z0}, u + d, v, u + d + w, v + d, {0, -1, 0}});
    // y max (the hand end): v grows toward the back (+z).
    f.push_back({{x0, y1, z0}, {x1, y1, z0}, {x0, y1, z1}, {x1, y1, z1}, u + d + w, v, u + d + w + w, v + d, {0, 1, 0}});
    return f;
}

}  // namespace

// ItemTransform.apply for a model a display shows: translation in sixteenths, rotation X then Y then Z in degrees, then the scale, about the
// middle of the model. No left-hand mirroring: a display is not held in a hand.
Matrix4f itemTransformMatrix(const DisplayTransform& t) { return applyTransform(t, false).toFloat(); }

HandRenderer::HandRenderer(const ResourceManager& resources, BlockModels& models, ItemIcons& icons)
    : models_(models), icons_(icons), armShader_("hand", kArmVertex, kArmFragment) {
    uProj_ = armShader_.uniform("uProj");
    uLight_ = armShader_.uniform("uLight");
    uSkin_ = armShader_.uniform("uSkin");
    uFogColor_ = armShader_.uniform("uFogColor");
    uFogRange_ = armShader_.uniform("uFogRange");
    uEnvFog_ = armShader_.uniform("uEnvFog");
    // The skin: the default Steve (wide arms). The assets hold the other default skins as well.
    Image skin;
    if (const auto bytes = resources.readBytes(ResourceLocation("minecraft", "textures/entity/player/wide/steve.png"))) {
        if (auto image = decodePng(*bytes); image && image->width == 64 && image->height >= 32) skin = std::move(*image);
    }
    if (skin.empty()) {  // no skin file: a plain skin-coloured arm
        skin.width = 64;
        skin.height = 64;
        skin.rgba.assign(64 * 64 * 4, 0);
        for (std::size_t i = 0; i < skin.rgba.size(); i += 4) {
            skin.rgba[i] = 0xC6;
            skin.rgba[i + 1] = 0x92;
            skin.rgba[i + 2] = 0x6E;
            skin.rgba[i + 3] = 255;
        }
    }
    skin_ = Texture2D(skin, FilterMode::Nearest);
    gl::GenVertexArrays(1, &armVao_);
    gl::GenBuffers(1, &armVbo_);
    gl::BindVertexArray(armVao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, armVbo_);
    gl::EnableVertexAttribArray(0);
    gl::VertexAttribPointer(0, 3, gl::FLOAT, 0, sizeof(ArmVertex), nullptr);
    gl::EnableVertexAttribArray(1);
    gl::VertexAttribPointer(1, 2, gl::FLOAT, 0, sizeof(ArmVertex), reinterpret_cast<const void*>(3 * sizeof(float)));
    gl::EnableVertexAttribArray(2);
    gl::VertexAttribPointer(2, 1, gl::FLOAT, 0, sizeof(ArmVertex), reinterpret_cast<const void*>(5 * sizeof(float)));
    gl::BindVertexArray(0);
}

HandRenderer::~HandRenderer() {
    if (armVao_ != 0) gl::DeleteVertexArrays(1, &armVao_);
    if (armVbo_ != 0) gl::DeleteBuffers(1, &armVbo_);
}

// ---------------------------------------------------------------------------------------------------------------
// Animation

void HandRenderer::swing(bool offhand) {
    if (!swinging_ || swingTime_ >= 3 || swingTime_ < 0) {  // (a swing past its middle starts over)
        swingTime_ = -1;
        swinging_ = true;
        swingOffHand_ = offhand;
    }
}

void HandRenderer::tick(const ItemStack& held, const ItemStack& offhand, float yaw, float pitch) {
    held_ = held;
    heldOffhand_ = offhand;
    if (!started_) {
        started_ = true;
        xBob_ = xBobO_ = pitch;
        yBob_ = yBobO_ = yaw;
    }
    // The swing: six ticks.
    constexpr int kSwingTicks = 6;
    oAttackAnim_ = attackAnim_;
    if (swinging_) {
        ++swingTime_;
        if (swingTime_ >= kSwingTicks) {
            swingTime_ = 0;
            swinging_ = false;
        }
    } else {
        swingTime_ = 0;
    }
    attackAnim_ = static_cast<float>(swingTime_) / static_cast<float>(kSwingTicks);
    // The arm follows the view slowly, so it sways when the player turns.
    xBobO_ = xBob_;
    yBobO_ = yBob_;
    xBob_ += (pitch - xBob_) * 0.5f;
    yBob_ += (yaw - yBob_) * 0.5f;
    ++attackTicker_;
    // The equip animation: the hand rises to the height the attack cooldown allows, or sinks when the item changed.
    oMainHandHeight_ = mainHandHeight_;
    oOffHandHeight_ = offHandHeight_;
    const bool same = (shown_.isEmpty() && held.isEmpty()) || (!shown_.isEmpty() && !held.isEmpty() && shown_.item == held.item);
    const bool sameOff = (shownOffhand_.isEmpty() && offhand.isEmpty()) || (!shownOffhand_.isEmpty() && !offhand.isEmpty() && shownOffhand_.item == offhand.item);
    const float speed = held.isEmpty() ? 4.0f : std::max(0.1f, held.type().attackSpeed());
    const float strength = std::clamp((static_cast<float>(attackTicker_) + 1.0f) / (20.0f / speed), 0.0f, 1.0f);
    const float target = same ? strength * strength * strength : 0.0f;
    const float targetOff = sameOff ? 1.0f : 0.0f;
    mainHandHeight_ += std::clamp(target - mainHandHeight_, -0.4f, 0.4f);
    offHandHeight_ += std::clamp(targetOff - offHandHeight_, -0.4f, 0.4f);
    if (same || mainHandHeight_ < 0.1f) shown_ = held;
    if (sameOff || offHandHeight_ < 0.1f) shownOffhand_ = offhand;
}

float HandRenderer::swingProgress(double partialTick, bool offhand) const {
    if (offhand != swingOffHand_) return 0.0f;
    float f = attackAnim_ - oAttackAnim_;
    if (f < 0.0f) f += 1.0f;
    return oAttackAnim_ + f * static_cast<float>(partialTick);
}

float HandRenderer::equipProgress(double partialTick, bool offhand) const {
    if (offhand) return 1.0f - (oOffHandHeight_ + (offHandHeight_ - oOffHandHeight_) * static_cast<float>(partialTick));
    return 1.0f - (oMainHandHeight_ + (mainHandHeight_ - oMainHandHeight_) * static_cast<float>(partialTick));
}

// ---------------------------------------------------------------------------------------------------------------
// Held items

HandRenderer::DisplayModel HandRenderer::buildHeldModel(const ItemStack& stack, const ItemModelProperties& properties, const std::string& context) {
    DisplayModel model;
    const ResolvedItemModel& resolved = icons_.resolved(stack.type().itemModel, context, properties);
    // A shield is drawn by code in the game (ShieldSpecialRenderer and ShieldModel): its item model carries no geometry, so its
    // plate and handle are built here from the shield's own picture, exactly as ShieldModel.createLayer makes them.
    const bool shield = stack.type().name == "shield";
    if (!shield && (resolved.empty || resolved.parts.empty())) return model;
    const auto transform = [&](const ItemModelInfo& info) {
        DisplayTransform t = info.transform(context);
        if (!t.present && context == "firstperson_lefthand") t = info.transform("firstperson_righthand");
        if (!t.present && context == "thirdperson_lefthand") t = info.transform("thirdperson_righthand");
        return t;
    };
    const auto push = [&](std::vector<MeshVertex>& out, const std::array<std::array<float, 3>, 4>& pos, const std::array<std::array<float, 2>, 4>& uv,
                          int layer, std::uint32_t rgb, float shade) {
        for (int i = 0; i < 4; ++i) {
            MeshVertex v{};
            v.x = static_cast<std::int16_t>(std::lround(pos[static_cast<std::size_t>(i)][0] * kMeshScale));
            v.y = static_cast<std::int16_t>(std::lround(pos[static_cast<std::size_t>(i)][1] * kMeshScale));
            v.z = static_cast<std::int16_t>(std::lround(pos[static_cast<std::size_t>(i)][2] * kMeshScale));
            v.layer = static_cast<std::int16_t>(layer);
            v.u = static_cast<std::int16_t>(std::lround(uv[static_cast<std::size_t>(i)][0] * kMeshScale));
            v.v = static_cast<std::int16_t>(std::lround(uv[static_cast<std::size_t>(i)][1] * kMeshScale));
            v.r = static_cast<std::uint8_t>((rgb >> 16) & 0xFF);
            v.g = static_cast<std::uint8_t>((rgb >> 8) & 0xFF);
            v.b = static_cast<std::uint8_t>(rgb & 0xFF);
            v.shade = static_cast<std::uint8_t>(std::lround(std::clamp(shade, 0.0f, 1.0f) * 255.0f));
            out.push_back(v);
        }
    };
    if (shield) {
        const int layer = models_.layerFor("entity/shield/shield_base");
        const auto shadeOf = [](const std::array<double, 3>& n) {
            constexpr double kL0[3] = {0.161696, 0.808479, -0.565936};
            constexpr double kL1[3] = {-0.161696, 0.808479, 0.565936};
            const double lit = std::max(0.0, n[0] * kL0[0] + n[1] * kL0[1] + n[2] * kL0[2]) + std::max(0.0, n[0] * kL1[0] + n[1] * kL1[1] + n[2] * kL1[2]);
            return static_cast<float>(std::min(1.0, lit * 0.6 + 0.4));
        };
        const auto addBox = [&](double tu, double tv, double x, double y, double z, double w, double h, double d) {
            for (const BoxFace& face : boxFaces(tu, tv, x, y, z, w, h, d, 0.0)) {
                const auto pt = [](const std::array<double, 3>& p) {
                    return std::array<float, 3>{static_cast<float>((p[0] + 8.0) / 16.0), static_cast<float>((p[1] + 8.0) / 16.0), static_cast<float>((p[2] + 8.0) / 16.0)};
                };
                const std::array<std::array<float, 3>, 4> pos = {{pt(face.tl), pt(face.tr), pt(face.bl), pt(face.br)}};
                const std::array<std::array<float, 2>, 4> uv = {{{static_cast<float>(face.u0 / 64.0), static_cast<float>(face.v0 / 64.0)},
                                                                 {static_cast<float>(face.u1 / 64.0), static_cast<float>(face.v0 / 64.0)},
                                                                 {static_cast<float>(face.u0 / 64.0), static_cast<float>(face.v1 / 64.0)},
                                                                 {static_cast<float>(face.u1 / 64.0), static_cast<float>(face.v1 / 64.0)}}};
                push(model.vertices, pos, uv, layer, 0xFFFFFFu, shadeOf(face.normal));
            }
        };
        addBox(0.0, 0.0, -6.0, -11.0, -2.0, 12.0, 22.0, 1.0);
        addBox(26.0, 0.0, -1.0, -3.0, -1.0, 2.0, 6.0, 6.0);
        model.empty = model.vertices.empty();
        return model;
    }
    for (const IconPart& part : resolved.parts) {
        const auto info = models_.itemModelInfo(part.model);
        if (!info) continue;
        const std::vector<std::uint32_t> tints = part.tintsFor(stack.tintColor);
        if (model.vertices.empty()) model.transform = transform(*info);
        if (!part.special.empty()) {
            std::string texture;
            if (part.special == "shield") texture = "entity/shield/shield_base_nopattern";
            else if (part.special == "trident") texture = "entity/trident/trident";
            else if (part.special == "chest") texture = "entity/chest/" + (part.specialTexture.empty() ? std::string("normal") : part.specialTexture);
            else continue;

            auto entity = entityModels_.find(part.special);
            if (entity == entityModels_.end()) {
                std::string error;
                auto root = loadEntityModel(models_.resources().dataRoot(), "minecraft:" + part.special + "#main", error);
                if (!root) {
                    log::line("held %s: %s\n", part.special.c_str(), error.c_str());
                    continue;
                }
                entity = entityModels_.emplace(part.special, std::move(*root)).first;
            }
            // A 64-pixel entity sheet loses the shield rim and chest latch in the 16-pixel block atlas.
            if (resolved.parts.size() == 1) {
                auto it = entityTextures_.find(texture);
                if (it == entityTextures_.end()) {
                    const auto bytes = models_.resources().readBytes(ResourceLocation("minecraft", "textures/" + texture + ".png"));
                    if (const auto image = bytes ? decodePng(*bytes) : std::nullopt; image && !image->empty() && image->width == image->height) {
                        it = entityTextures_.try_emplace(texture, image->width, 1).first;
                        it->second.setLayer(0, *image);
                        it->second.finish();
                    }
                }
                if (it != entityTextures_.end()) model.texture = &it->second;
            }
            const int layer = models_.layerFor(texture);
            // Chest parts use block coordinates. Shields and tridents have the entity Y and Z axes inverted.
            const float sign = part.special == "chest" ? 1.0f : -1.0f;
            const auto addPart = [&](const auto& self, const EntityPart& p, float ox, float oy, float oz) -> void {
                const float px = ox + p.offset[0], py = oy + p.offset[1], pz = oz + p.offset[2];
                for (const EntityPolygon& poly : p.polygons) {
                    ModelQuad q;
                    for (std::size_t i = 0; i < 4; ++i) {
                        const auto& v = poly.vertex[i];
                        q.pos[i] = {(v[0] + px) / 16.0f, sign * (v[1] + py) / 16.0f, sign * (v[2] + pz) / 16.0f};
                        q.uv[i] = {v[3], v[4]};
                    }
                    push(model.vertices, q.pos, q.uv, layer, 0xFFFFFFu, itemShade(q, info->guiLight == "front"));
                }
                for (const EntityPart& child : p.children) self(self, child, px, py, pz);
            };
            addPart(addPart, entity->second, 0.0f, 0.0f, 0.0f);
        } else if (info->generated) {
            // A flat item is its picture pushed out one pixel (ItemModelGenerator): a front and a back face, and a thin face
            // at every pixel edge next to a transparent pixel. The picture faces +Z, and "firstperson_righthand" turning it by
            // -90 about Y shows that picture to the player. ITEMS_FLAT lights the picture it faces at full and dims the edges.
            constexpr float z0 = 7.5f / 16.0f, z1 = 8.5f / 16.0f;
            constexpr float kFace = 1.0f, kEdge = 0.4f;
            for (std::size_t li = 0; li < info->layers.size(); ++li) {
                const int layer = models_.layerFor(info->layers[li]);
                const Image tile = models_.layerImage(static_cast<std::uint16_t>(layer));
                const std::uint32_t rgb = li < tints.size() ? tints[li] : 0xFFFFFFu;
                const int n = tile.width;
                const float step = 1.0f / static_cast<float>(n);
                push(model.vertices, {{{0, 1, z1}, {0, 0, z1}, {1, 0, z1}, {1, 1, z1}}}, {{{0, 0}, {0, 1}, {1, 1}, {1, 0}}}, layer, rgb, kFace);
                // Reverse the winding, not the picture: a texel must meet the same edge on both faces.
                push(model.vertices, {{{1, 1, z0}, {1, 0, z0}, {0, 0, z0}, {0, 1, z0}}}, {{{1, 0}, {1, 1}, {0, 1}, {0, 0}}}, layer, rgb, kFace);
                const auto opaque = [&](int x, int y) { return x >= 0 && y >= 0 && x < n && y < tile.height && tile.alphaAt(x, y) > 25; };
                for (int py = 0; py < tile.height; ++py) {
                    for (int px = 0; px < n; ++px) {
                        if (!opaque(px, py)) continue;
                        const float x0 = static_cast<float>(px) * step, x1 = x0 + step;
                        const float yTop = 1.0f - static_cast<float>(py) * step, yBottom = yTop - step;
                        const float cu = (static_cast<float>(px) + 0.5f) * step, cv = (static_cast<float>(py) + 0.5f) * step;
                        const std::array<std::array<float, 2>, 4> centre = {{{cu, cv}, {cu, cv}, {cu, cv}, {cu, cv}}};
                        if (!opaque(px - 1, py)) push(model.vertices, {{{x0, yTop, z0}, {x0, yBottom, z0}, {x0, yBottom, z1}, {x0, yTop, z1}}}, centre, layer, rgb, kEdge);
                        if (!opaque(px + 1, py)) push(model.vertices, {{{x1, yTop, z1}, {x1, yBottom, z1}, {x1, yBottom, z0}, {x1, yTop, z0}}}, centre, layer, rgb, kEdge);
                        if (!opaque(px, py - 1)) push(model.vertices, {{{x0, yTop, z0}, {x0, yTop, z1}, {x1, yTop, z1}, {x1, yTop, z0}}}, centre, layer, rgb, kEdge);
                        if (!opaque(px, py + 1)) push(model.vertices, {{{x0, yBottom, z1}, {x0, yBottom, z0}, {x1, yBottom, z0}, {x1, yBottom, z1}}}, centre, layer, rgb, kEdge);
                    }
                }
            }
        } else if (info->quads) {
            const bool frontLit = info->guiLight == "front";
            for (const ModelQuad& q : *info->quads) {
                const std::uint32_t rgb = q.tint >= 0 && static_cast<std::size_t>(q.tint) < tints.size() ? tints[static_cast<std::size_t>(q.tint)] : 0xFFFFFFu;
                push(model.vertices, q.pos, q.uv, q.layer, rgb, q.shade ? itemShade(q, frontLit) : 1.0f);
            }
        }
    }
    model.empty = model.vertices.empty();
    return model;
}

namespace {

// The four corners of a face of a block, counter-clockwise seen from outside, as min (0) or max (1) of the cube on each axis: the mesher's own
// table, repeated here because a display draws one block rather than a section. (world/mesher.cpp, kFaceCorners.)
constexpr int kBlockFaceCorners[kFaceCount][4][3] = {
    /* east  */ {{1, 1, 1}, {1, 0, 1}, {1, 0, 0}, {1, 1, 0}},
    /* west  */ {{0, 1, 0}, {0, 0, 0}, {0, 0, 1}, {0, 1, 1}},
    /* up    */ {{0, 1, 0}, {0, 1, 1}, {1, 1, 1}, {1, 1, 0}},
    /* down  */ {{0, 0, 1}, {0, 0, 0}, {1, 0, 0}, {1, 0, 1}},
    /* south */ {{0, 1, 1}, {0, 0, 1}, {1, 0, 1}, {1, 1, 1}},
    /* north */ {{1, 1, 0}, {1, 0, 0}, {0, 0, 0}, {0, 1, 0}},
};
// The picture coordinates a point of a block has on a face (the mesher's naturalUv): textures line up from block to block, which a display of a
// single block does not need, but the orientation of the picture (which way the grass on a grass block's side runs) is the same.
std::array<float, 2> blockFaceUv(int face, float x, float y, float z) {
    switch (face) {
        case kDown: return {x, 1.0f - z};
        case kUp: return {x, z};
        case kNorth: return {1.0f - x, 1.0f - y};
        case kSouth: return {x, 1.0f - y};
        case kWest: return {z, 1.0f - y};
        default: return {1.0f - z, 1.0f - y};  // east
    }
}

}  // namespace

// The quads of one block state, as a BlockDisplayRenderer would draw it: the state's own model where it has one (stairs, slabs, fences, a turned
// log), and a plain cube's six faces where the state is a whole cube — the mesher merges those instead of keeping quads, so they are made here.
// The returned quads keep their tint index and layer; blockDisplayModel tints them for each display's own place.
const std::vector<ModelQuad>& HandRenderer::blockQuads(Block state) {
    const auto id = static_cast<std::uint16_t>(stateId(state));
    if (const auto it = blockQuads_.find(id); it != blockQuads_.end()) return it->second;
    std::vector<ModelQuad> quads;
    const StateRender& sr = models_.render(state);
    if (sr.kind == RenderKind::Cube) {
        for (int face = 0; face < kFaceCount; ++face) {
            ModelQuad q;
            q.layer = sr.faceLayer[static_cast<std::size_t>(face)];
            q.tint = sr.faceTint[static_cast<std::size_t>(face)];
            q.face = static_cast<std::uint8_t>(face);
            q.shade = true;
            q.cullFace = -1;  // (a display's block is alone: no neighbour hides a face)
            for (int i = 0; i < 4; ++i) {
                const int* corner = kBlockFaceCorners[face][i];
                const float x = corner[0] ? 1.0f : 0.0f, y = corner[1] ? 1.0f : 0.0f, z = corner[2] ? 1.0f : 0.0f;
                q.pos[static_cast<std::size_t>(i)] = {x, y, z};
                q.uv[static_cast<std::size_t>(i)] = blockFaceUv(face, x, y, z);
            }
            quads.push_back(q);
        }
    } else if (sr.kind == RenderKind::Model) {
        for (const ModelPart& part : sr.parts) {
            // The state's models pick between alternatives by where they stand (a fence's post); a display has no chunk position to weigh, so
            // the first alternative is used, which is what the game's blockstate gives a state with no weighted variants.
            if (part.variants.empty() || !part.variants.front().quads) continue;
            for (const ModelQuad& q : *part.variants.front().quads) quads.push_back(q);
        }
    }
    return blockQuads_.emplace(id, std::move(quads)).first->second;
}

// A block state's model for a display: the quads above, lit by the way each face looks (BlockModelLighter.getDirectionalBrightness) and tinted
// for where the display stands.
HandRenderer::DisplayModel HandRenderer::blockDisplayModel(Block state, int x, int y, int z) {
    DisplayModel model;
    const StateRender& sr = models_.render(state);
    if (sr.kind == RenderKind::Nothing || sr.kind == RenderKind::Fluid) return model;  // (air, or water and lava: nothing a block display shows here)
    const std::uint32_t tint = models_.tintColor(sr, x, y, z);
    for (const ModelQuad& q : blockQuads(state)) {
        const std::uint32_t rgb = q.tint >= 0 ? tint : 0xFFFFFFu;
        const float shade = q.shade ? faceShade(q.shadeFace >= 0 ? q.shadeFace : q.face) : 1.0f;
        for (int i = 0; i < 4; ++i) {
            MeshVertex v{};
            v.x = static_cast<std::int16_t>(std::lround(static_cast<double>(q.pos[static_cast<std::size_t>(i)][0]) * kMeshScale));
            v.y = static_cast<std::int16_t>(std::lround(static_cast<double>(q.pos[static_cast<std::size_t>(i)][1]) * kMeshScale));
            v.z = static_cast<std::int16_t>(std::lround(static_cast<double>(q.pos[static_cast<std::size_t>(i)][2]) * kMeshScale));
            v.layer = static_cast<std::int16_t>(q.layer);
            v.u = static_cast<std::int16_t>(std::lround(static_cast<double>(q.uv[static_cast<std::size_t>(i)][0]) * kMeshScale));
            v.v = static_cast<std::int16_t>(std::lround(static_cast<double>(q.uv[static_cast<std::size_t>(i)][1]) * kMeshScale));
            v.r = static_cast<std::uint8_t>((rgb >> 16) & 0xFF);
            v.g = static_cast<std::uint8_t>((rgb >> 8) & 0xFF);
            v.b = static_cast<std::uint8_t>(rgb & 0xFF);
            v.shade = static_cast<std::uint8_t>(std::lround(std::clamp(shade, 0.0f, 1.0f) * 255.0f));
            model.vertices.push_back(v);
        }
    }
    model.empty = model.vertices.empty();
    return model;
}

// An item's model as an ItemDisplayRenderer draws it: the held item's own vertices, resolved for the display's context, with the display
// transform that context gives (ItemDisplayContext.fixed stands it up, ground lays it flat, head wears it).
HandRenderer::DisplayModel HandRenderer::displayModel(const ItemStack& stack, const std::string& context) {
    return modelFor(stack, context, ItemIcons::stackProperties(stack));
}

const HandRenderer::DisplayModel& HandRenderer::modelFor(const ItemStack& stack, const std::string& context, const ItemModelProperties& properties) {
    static const DisplayModel empty;
    if (stack.isEmpty()) return empty;
    const std::string key = ItemIcons::iconKey(stack) + "|" + context + "|" + properties.keySuffix();
    if (const auto it = displayModels_.find(key); it != displayModels_.end()) return it->second;
    DisplayModel model = buildHeldModel(stack, properties, context);
    if (context == "ground" && !model.empty) {
        // ItemStackRenderState measures the model after its display transform, once per model.
        const M4 pose = applyTransform(model.transform, false) * translate(-0.5, -0.5, -0.5);
        double minY = 1e9, minZ = 1e9, maxZ = -1e9;
        for (const MeshVertex& v : model.vertices) {
            const auto p = pose.point(v.x / double(kMeshScale), v.y / double(kMeshScale), v.z / double(kMeshScale));
            minY = std::min(minY, p[1]);
            minZ = std::min(minZ, p[2]);
            maxZ = std::max(maxZ, p[2]);
        }
        model.minY = static_cast<float>(minY);
        model.depth = static_cast<float>(maxZ - minZ);
    }
    return displayModels_.emplace(key, std::move(model)).first->second;
}

// What an item's model asks of the stack and its owner while it is held: a compass's needle (the lodestone it is bound to in
// this dimension, or the world spawn) and the use state of the hand it is in — a bow being drawn, a crossbow winding up, a
// shield raised (IsUsingItem, UseDuration, CrossbowPull). The needle turns with the view, as the game's ItemProperties.COMPASS
// does.
static ItemModelProperties heldProperties(const ItemStack& stack, const HandFrame& frame, bool offhand) {
    ItemModelProperties properties = ItemIcons::stackProperties(stack);
    if (stack.isEmpty()) return properties;
    if (stack.type().name == "compass") {
        properties.hasCompass = true;
        properties.lodestone = stack.lodestone.present;
        double tx = frame.spawn[0], tz = frame.spawn[2];
        if (properties.lodestone && stack.lodestone.dimension == frame.dimension) {
            tx = static_cast<double>(stack.lodestone.x) + 0.5;
            tz = static_cast<double>(stack.lodestone.z) + 0.5;
        }
        properties.compassAngle = compassAngleFor(frame.player[0], frame.player[2], tx, tz, frame.yaw);
    }
    if (frame.useDuration > 0 && offhand == frame.useOffhand) {
        // The use has run for its duration less what is left, counted as the game does (the item hanging on the same number the
        // hand's animation reads: Item.getUseDuration less getUseItemRemainingTicks).
        const float elapsed = std::max(0.0f, static_cast<float>(frame.useDuration) - frame.useRemaining);
        properties.usingItem = true;
        properties.useDuration = elapsed;
        properties.useRemaining = frame.useRemaining;
        if (stack.type().name == "crossbow" && !stack.charged) {
            // CrossbowPull.get: the wind-up over the ticks the crossbow takes (five less a level of quick charge).
            const int chargeTicks = projectiles::crossbowChargeTicks(enchantmentLevel(stack, "minecraft:quick_charge"));
            properties.crossbowPull = chargeTicks > 0 ? std::clamp(elapsed / static_cast<float>(chargeTicks), 0.0f, 1.0f) : 0.0f;
        }
    }
    return properties;
}

// ---------------------------------------------------------------------------------------------------------------
// Drawing

// The hand's own view, as a pack's gbuffers_hand program reads it: Iris gives the first-person hand
// the hand's projection (a 70-degree lens of its own), not the world's, and the hand's vertices are
// already placed in that view.
namespace {
void setHandView(WorldRenderer& world, const HandFrame& frame) {
    if (world.iris() == nullptr) return;
    const float aspect = static_cast<float>(frame.width) / static_cast<float>(std::max(1, frame.height));
    world.iris()->setObjectView(frame.bob, perspective(70.0f, aspect, 0.05f, 128.0f));
}
falcon::IrisObject handKind(WorldRenderer& world, const HandFrame& frame) {
    // (a pack without gbuffers_hand_water draws the hand under water with gbuffers_hand, as Iris does)
    if (frame.underwater && world.packDraws(falcon::IrisObject::HandWater)) return falcon::IrisObject::HandWater;
    return falcon::IrisObject::Hand;
}

// Draws camera-space hand vertices with a picture on them: through the pack's hand program when the pack draws the hand (the
// picture as its `texture`, the vertex shade as the colour, the light where the player stands), and otherwise through the hand's
// own program with that light and the fog of the medium the eyes are in. The arm and the map in the hand are both drawn here.
void drawHandVertices(WorldRenderer& world, const HandFrame& frame, ShaderProgram& shader, gl::GLint uProj, gl::GLint uLight, gl::GLint uSkin, gl::GLint uFogColor,
                      gl::GLint uFogRange, gl::GLint uEnvFog, gl::GLuint vao, gl::GLuint vbo, const std::vector<ArmVertex>& vertices, const Texture2D& picture) {
    if (world.packDraws(handKind(world, frame))) {
        setHandView(world, frame);
        std::vector<IrisCloudVertex> stream;
        stream.reserve(vertices.size());
        for (const ArmVertex& v : vertices) {
            IrisCloudVertex point{};
            point.position[0] = v.x;
            point.position[1] = v.y;
            point.position[2] = v.z;
            point.uv[0] = v.u;
            point.uv[1] = v.v;
            point.normal[0] = 0.0f;
            point.normal[1] = 0.0f;
            point.normal[2] = 1.0f;
            point.color[0] = point.color[1] = point.color[2] = v.shade;
            point.color[3] = 1.0f;
            point.light[0] = static_cast<float>(frame.block) * (1.0f / 15.0f);
            point.light[1] = static_cast<float>(frame.sky) * (1.0f / 15.0f);
            stream.push_back(point);
        }
        if (world.drawPackObjects(handKind(world, frame), picture.id(), stream.data(), stream.size())) return;
    }
    const float aspect = static_cast<float>(frame.width) / static_cast<float>(std::max(1, frame.height));
    const Matrix4f proj = perspective(70.0f, aspect, 0.05f, 128.0f) * frame.bob;
    shader.use();
    gl::UniformMatrix4fv(uProj, 1, 0, proj.m.data());
    const auto color = lightMapColor(frame.sky, frame.block, frame.brightness);
    gl::Uniform3f(uLight, color[0], color[1], color[2]);
    picture.bind(0);
    gl::Uniform1i(uSkin, 0);
    if (uFogColor >= 0) gl::Uniform3f(uFogColor, frame.fogColor[0], frame.fogColor[1], frame.fogColor[2]);
    if (uFogRange >= 0) gl::Uniform2f(uFogRange, frame.fogRange[0], frame.fogRange[1]);
    if (uEnvFog >= 0) gl::Uniform2f(uEnvFog, frame.envFog[0], frame.envFog[1]);
    gl::BindVertexArray(vao);
    gl::BindBuffer(gl::ARRAY_BUFFER, vbo);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(vertices.size() * sizeof(ArmVertex)), vertices.data(), gl::STREAM_DRAW);
    gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(vertices.size()));
    gl::BindVertexArray(0);
}

// One quad of a map in the hand, in the item model's own centred space: `half` is how far it reaches from the middle on each
// side (half of the map's 128 pixels, plus the seven the border adds), `z` where it sits in the plate, and `towardViewer`
// which way its picture faces (the back of a map is drawn from its own side, mirrored so the picture reads).
void pushMapQuad(std::vector<ArmVertex>& out, const M4& pose, float half, float z, bool towardViewer) {
    const float s = half;
    const std::array<std::array<float, 3>, 4> corners = towardViewer
        ? std::array<std::array<float, 3>, 4>{{{-s, s, z}, {-s, -s, z}, {s, -s, z}, {s, s, z}}}
        : std::array<std::array<float, 3>, 4>{{{s, s, z}, {s, -s, z}, {-s, -s, z}, {-s, s, z}}};
    const std::array<std::array<float, 2>, 4> uv = {{{0.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}}};
    std::array<std::array<float, 3>, 4> placed{};
    for (std::size_t i = 0; i < 4; ++i) {
        const auto p = pose.point(static_cast<double>(corners[i][0]), static_cast<double>(corners[i][1]), static_cast<double>(corners[i][2]));
        placed[i] = {static_cast<float>(p[0]), static_cast<float>(p[1]), static_cast<float>(p[2])};
    }
    const auto vert = [&](std::size_t i) { return ArmVertex{placed[i][0], placed[i][1], placed[i][2], uv[i][0], uv[i][1], 1.0f}; };  // (a picture: no shade of its own)
    out.push_back(vert(0));
    out.push_back(vert(2));
    out.push_back(vert(3));
    out.push_back(vert(0));
    out.push_back(vert(3));
    out.push_back(vert(1));
}
}  // namespace

void HandRenderer::drawArm(WorldRenderer& world, const HandFrame& frame, float side, float swing, float equip, float swayX, float swayY, bool sleeveVisible) {
    const double f = side;
    const double g = std::sqrt(static_cast<double>(swing));
    const double h = -0.3 * std::sin(g * kPi);
    const double i = 0.4 * std::sin(g * kPi * 2.0);
    const double j = -0.4 * std::sin(static_cast<double>(swing) * kPi);
    const double k = std::sin(static_cast<double>(swing) * static_cast<double>(swing) * kPi);
    const double l = std::sin(g * kPi);
    const M4 pose = rotX(swayX * 0.1) * rotY(swayY * 0.1) * translate(f * (h + 0.64000005), i - 0.6 + static_cast<double>(equip) * -0.6, j - 0.71999997) *
                    rotY(f * 45.0) * rotY(f * l * 70.0) * rotZ(f * k * -20.0) * translate(f * -1.0, 3.6, 3.5) * rotZ(f * 120.0) * rotX(200.0) *
                    rotY(f * -135.0) * translate(f * 5.6, 0.0, 0.0);

    // The arm and its sleeve, from the player model: pivot (+-5, 2 or 2.5, 0), arm 4 (3 slim) wide, 12 tall, 4 deep.
    const bool right = side > 0.0f;
    const double w = slim_ ? 3.0 : 4.0;
    const double pivotY = slim_ ? 2.5 : 2.0;
    const double px = right ? -5.0 : 5.0;
    const double bx = right ? (slim_ ? -2.0 : -3.0) : -1.0;
    std::vector<BoxFace> faces = boxFaces(right ? 40 : 32, right ? 16 : 48, bx, -2.0, -2.0, w, 12.0, 4.0, 0.0);
    if (sleeveVisible) {
        const auto sleeve = boxFaces(right ? 40 : 48, right ? 32 : 48, bx, -2.0, -2.0, w, 12.0, 4.0, 0.25);
        faces.insert(faces.end(), sleeve.begin(), sleeve.end());
    }
    const M4 model = pose * translate(px / 16.0, pivotY / 16.0, 0.0);
    const std::array<double, 3> l0 = {0.2, 1.0, -0.7}, l1 = {-0.2, 1.0, 0.7};
    const auto norm = [](std::array<double, 3> v) {
        const double len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        return std::array<double, 3>{v[0] / len, v[1] / len, v[2] / len};
    };
    const auto L0 = norm(l0), L1 = norm(l1);
    std::vector<ArmVertex> out;
    out.reserve(faces.size() * 6);
    for (const BoxFace& face : faces) {
        const auto place = [&](const std::array<double, 3>& p) { return model.point(p[0] / 16.0, p[1] / 16.0, p[2] / 16.0); };
        const auto a = place(face.tl), b = place(face.tr), c = place(face.bl), d = place(face.br);
        auto n = model.direction(face.normal[0], face.normal[1], face.normal[2]);
        n = norm(n);
        const double lit = std::min(1.0, 0.4 + 0.6 * (std::max(0.0, n[0] * L0[0] + n[1] * L0[1] + n[2] * L0[2]) + std::max(0.0, n[0] * L1[0] + n[1] * L1[1] + n[2] * L1[2])));
        const float shade = static_cast<float>(lit);
        const float u0 = static_cast<float>(face.u0 / 64.0), u1 = static_cast<float>(face.u1 / 64.0);
        const float v0 = static_cast<float>(face.v0 / 64.0), v1 = static_cast<float>(face.v1 / 64.0);
        const auto vert = [&](const std::array<double, 3>& p, float u, float v) {
            return ArmVertex{static_cast<float>(p[0]), static_cast<float>(p[1]), static_cast<float>(p[2]), u, v, shade};
        };
        // Two triangles per face; the arm is drawn with culling off, so the winding does not matter.
        out.push_back(vert(a, u0, v0));
        out.push_back(vert(c, u0, v1));
        out.push_back(vert(d, u1, v1));
        out.push_back(vert(a, u0, v0));
        out.push_back(vert(d, u1, v1));
        out.push_back(vert(b, u1, v0));
    }

    drawHandVertices(world, frame, armShader_, uProj_, uLight_, uSkin_, uFogColor_, uFogRange_, uEnvFog_, armVao_, armVbo_, out, skin_);
}

// ItemInHandRenderer.MAP_BACKGROUND_CHECKERBOARD: the parchment a map is drawn on, its border and the checkerboard that shows
// through the part of the map nothing has been drawn on. Read the first time a map is held.
const Texture2D* HandRenderer::mapBackground() {
    if (!mapBackgroundTried_) {
        mapBackgroundTried_ = true;
        if (const auto bytes = models_.resources().readBytes(ResourceLocation("minecraft", "textures/map/map_background_checkerboard.png"))) {
            if (auto image = decodePng(*bytes); image && !image->empty()) mapBackground_ = std::make_unique<Texture2D>(*image, FilterMode::Nearest);
        }
    }
    return mapBackground_.get();
}

void HandRenderer::render(WorldRenderer& world, const HandFrame& frame) {
    if (!frame.preserveDepth) gl::Clear(gl::DEPTH_BUFFER_BIT);
    const ItemStack& used = frame.useOffhand ? heldOffhand_ : held_;
    if (frame.useDuration > 0 && !used.isEmpty() && (used.type().name == "bow" || used.type().name == "crossbow")) {
        drawHand(world, frame, frame.useOffhand);
        return;
    }
    drawHand(world, frame, false);
    if (shownOffhand_.isEmpty()) return;
    if (frame.useDuration == 0 && held_.charged) return;
    if (frame.useDuration > 0 && !frame.useOffhand && heldOffhand_.charged) return;
    drawHand(world, frame, true);
}

void HandRenderer::drawHand(WorldRenderer& world, const HandFrame& frame, bool other) {
    const ItemStack& stack = other ? shownOffhand_ : shown_;
    const float swing = swingProgress(frame.partialTick, other);
    const float equip = equipProgress(frame.partialTick, other);
    const float swayX = frame.pitch - (xBobO_ + (xBob_ - xBobO_) * static_cast<float>(frame.partialTick));
    const float swayY = frame.yaw - (yBobO_ + (yBob_ - yBobO_) * static_cast<float>(frame.partialTick));
    const bool leftHand = other == frame.rightHanded;
    const float side = leftHand ? -1.0f : 1.0f;
    const auto properties = heldProperties(stack, frame, other);
    const DisplayModel& model = modelFor(stack, leftHand ? "firstperson_lefthand" : "firstperson_righthand", properties);

    if (frame.preserveDepth) {
        gl::DepthRange(0.0, 0.005);  // keep the hand in front of the world without wiping depthtex0
    }
    gl::Enable(gl::DEPTH_TEST);
    if (!stack.isEmpty() && stack.type().name == "shield") {
        gl::Disable(gl::CULL_FACE);  // (the shield's plate picture faces its -z side and is seen from both sides)
    } else if (!stack.isEmpty()) {
        gl::Enable(gl::CULL_FACE);
        gl::CullFace(gl::BACK);
        gl::FrontFace(gl::CCW);
    } else {
        gl::Disable(gl::CULL_FACE);
    }
    gl::Disable(gl::BLEND);

    if (stack.isEmpty()) {
        if (!other) drawArm(world, frame, side, swing, equip, swayX, swayY, frame.sleeve);
        if (frame.preserveDepth) gl::DepthRange(0.0, 1.0);
        return;
    }
    if (model.empty) {
        if (frame.preserveDepth) gl::DepthRange(0.0, 1.0);
        return;
    }
    const double s = side;
    const double sq = std::sqrt(static_cast<double>(swing));
    // renderArmWithItem for an item that is just held: the attack moves it, then applyItemArmTransform and the attack rotation.
    const double a = -0.4 * std::sin(sq * kPi), b = 0.2 * std::sin(sq * kPi * 2.0), c = -0.2 * std::sin(static_cast<double>(swing) * kPi);
    const double f1 = std::sin(static_cast<double>(swing) * static_cast<double>(swing) * kPi);
    const double g1 = std::sin(sq * kPi);
    const M4 sway = rotX(swayX * 0.1) * rotY(swayY * 0.1);
    const M4 arm = translate(s * 0.56, -0.52 + static_cast<double>(equip) * -0.6, -0.72);
    M4 pose = sway * arm;
    const std::string& name = stack.type().name;
    if (!properties.usingItem || (name == "crossbow" && stack.charged)) {
        pose = pose * translate(s * a, b, c) * rotY(s * (45.0 + f1 * -20.0)) * rotZ(s * g1 * -20.0) * rotX(g1 * -80.0) * rotY(s * -45.0);
        if (name == "crossbow" && stack.charged && !other && swing < 0.001f) pose = pose * translate(s * -0.641864, 0.0, 0.0) * rotY(s * 10.0);
    } else if (stack.type().consumable) {
        const double remaining = frame.useRemaining;
        const double fraction = remaining / static_cast<double>(frame.useDuration);
        const double bob = fraction < 0.8 ? std::abs(std::cos(remaining / 4.0 * kPi) * 0.1) : 0.0;
        const double power = 1.0 - std::pow(fraction, 27.0);
        pose = sway * translate(power * 0.6 * s, bob - power * 0.5, 0.0) * rotY(s * power * 90.0) * rotX(power * 10.0) * rotZ(s * power * 30.0) * arm;
    } else if (name == "shield") {
        // The BLOCK use animation: the shield comes up in front of the player, face-on towards them.
        pose = sway * translate(0.0, -0.28 + static_cast<double>(equip) * -0.6, -0.6) * scaleBy(0.9, 0.9, 0.9);
    } else if (name == "bow" || name == "crossbow" || name == "trident") {
        const double elapsed = properties.useDuration;
        double pull = elapsed / 20.0;
        if (name == "crossbow") {
            pose = pose * translate(s * -0.4785682, -0.094387, 0.05731531) * rotX(-11.935) * rotY(s * 65.3);
            pull = properties.crossbowPull;
        } else if (name == "trident") {
            pose = pose * translate(s * -0.5, 0.7, 0.1) * rotX(-55.0) * rotY(s * 35.3);
            pull = std::min(1.0, elapsed / 10.0);
        } else {
            pose = pose * translate(s * -0.2785682, 0.18344387, 0.15731531) * rotX(-13.935) * rotY(s * 35.3);
            pull = std::min(1.0, (pull * pull + 2.0 * pull) / 3.0);
        }
        const double wobble = std::sin((elapsed - 0.1) * 1.3) * std::max(0.0, pull - 0.1) * 0.004;
        pose = pose * rotZ(s * -9.785) * translate(0.0, wobble, pull * (name == "trident" ? 0.2 : 0.04)) * scaleBy(1.0, 1.0, 1.0 + pull * 0.2) * rotY(s * -45.0);
    }
    const M4 modelTurn = name == "shield" ? rotY(180.0) : translate(0.0, 0.0, 0.0);
    pose = pose * applyTransform(model.transform, leftHand) * modelTurn * translate(-0.5, -0.5, -0.5);

    const float aspect = static_cast<float>(frame.width) / static_cast<float>(std::max(1, frame.height));
    // ItemInHandRenderer.renderArmWithItem takes a stack that carries a map_id (a filled map) out of the item's own model and draws
    // the map itself: its parchment border, then the picture the world has filled in, both flat where the item's model would be
    // (`renderMap` scales the map's 128 pixels into the plate). The item's model is only drawn when there is no picture yet.
    if (const Texture2D* picture = other ? frame.mapOff : frame.mapMain; picture != nullptr && stack.type().name == "filled_map") {
        if (const Texture2D* background = mapBackground(); background != nullptr) {
            // The map's border runs seven of its 128 pixels out on every side and the picture fills the plate; each is drawn from
            // both sides (the back mirrored), the border a hair behind the picture.
            constexpr float kBorder = 7.0f / 128.0f;
            std::vector<ArmVertex> border, filled;
            pushMapQuad(border, pose, 0.5f + kBorder, 0.02f, false);
            pushMapQuad(border, pose, 0.5f + kBorder, 0.03f, true);
            pushMapQuad(filled, pose, 0.5f, 0.04f, false);
            pushMapQuad(filled, pose, 0.5f, 0.05f, true);
            gl::Disable(gl::CULL_FACE);
            drawHandVertices(world, frame, armShader_, uProj_, uLight_, uSkin_, uFogColor_, uFogRange_, uEnvFog_, armVao_, armVbo_, border, *background);
            drawHandVertices(world, frame, armShader_, uProj_, uLight_, uSkin_, uFogColor_, uFogRange_, uEnvFog_, armVao_, armVbo_, filled, *picture);
            if (frame.preserveDepth) gl::DepthRange(0.0, 1.0);
            return;
        }
    }
    if (world.packDraws(handKind(world, frame))) setHandView(world, frame);
    const Matrix4f mvp = perspective(70.0f, aspect, 0.05f, 128.0f) * frame.bob * pose.toFloat();
    std::vector<MeshVertex> vertices = model.vertices;
    for (MeshVertex& v : vertices) {
        v.sky = static_cast<std::uint8_t>(frame.sky * 17);
        v.block = static_cast<std::uint8_t>(frame.block * 17);
    }
    world.drawHeld(mvp, pose.toFloat(), handKind(world, frame), vertices, frame.fogColor, frame.fogRange, frame.envFog, model.texture);
    if (frame.preserveDepth) gl::DepthRange(0.0, 1.0);
}


// ---------------------------------------------------------------------------------------------------------------
// Items lying in the world (ItemEntityRenderer)

void HandRenderer::renderGroundItems(WorldRenderer& world, const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::vector<ItemEntity>& items, double partialTick,
                                     const std::vector<ItemPickup>& pickups) {
    if (items.empty() && pickups.empty()) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::Enable(gl::CULL_FACE);
    gl::CullFace(gl::BACK);
    gl::FrontFace(gl::CCW);
    gl::Disable(gl::BLEND);
    // Frustum culling: an item outside the view is neither lit nor drawn (its simulation is not touched: ItemEntities::tick runs as before).
    // The planes come from the same camera-relative view-projection the items are drawn with, pushed out half a block, and the test is a
    // sphere of 1.5 blocks round the item's middle: the bob, the spin, a stack's scattered copies and the largest ground model (a trident)
    // all stay inside it, so nothing that can be seen is dropped. FALCON_NO_ITEM_CULL=1 turns it off, to compare the picture.
    static const bool cullEnabled = std::getenv("FALCON_NO_ITEM_CULL") == nullptr;
    const Frustum frustum = pushedOutFrustum(extractFrustum(viewProj), 0.5f);
    const auto draw = [&](const ItemEntity& e, const std::array<double, 3>& pos, double age) {
        const double px = pos[0] - cam[0], py = pos[1] - cam[1], pz = pos[2] - cam[2];
        if (px * px + py * py + pz * pz > 64.0 * 64.0) return;
        if (cullEnabled && !frustumContainsSphere(frustum, static_cast<float>(px), static_cast<float>(py + 0.25), static_cast<float>(pz), 1.5f)) return;
        const DisplayModel& model = modelFor(e.stack, "ground", ItemIcons::stackProperties(e.stack));
        if (model.empty) return;
        const double bob = e.noBob ? 0.0 : std::sin(age / 10.0 + e.bobOffset) * 0.1 + 0.1;
        const double spin = e.noBob ? age * 20.0 : (age / 20.0 + e.bobOffset) / kDeg;
        const M4 base = translate(px, py + bob + 0.0625 - model.minY, pz) * rotY(spin);
        const M4 transform = applyTransform(model.transform, false) * translate(-0.5, -0.5, -0.5);
        int sky = 15, block = 0;
        world.lightAtWithCarried(static_cast<int>(std::floor(e.x)), static_cast<int>(std::floor(e.y + 0.1)), static_cast<int>(std::floor(e.z)), sky, block);
        std::vector<MeshVertex> vertices = model.vertices;
        for (MeshVertex& v : vertices) {
            v.sky = static_cast<std::uint8_t>(sky * 17);
            v.block = static_cast<std::uint8_t>(block * 17);
        }
        // Flat copies are centred along Z. A three-dimensional item scatters in all three axes.
        const int copies = ItemEntities::renderedAmount(e.stack.count);
        worldgen::LegacyRandomSource random(e.stack.type().protocolId + e.stack.damage);
        const bool flat = model.depth <= 0.0625f;
        const auto offset = [&]() { return (random.nextFloat() * 2.0f - 1.0f) * (flat ? 0.075f : 0.15f); };
        for (int i = 0; i < copies; ++i) {
            const double x = i == 0 ? 0.0 : offset();
            const double y = i == 0 ? 0.0 : offset();
            const double z = flat ? model.depth * 1.5 * (i - (copies - 1) * 0.5) : (i == 0 ? 0.0 : offset());
            const Matrix4f pose = (base * translate(x, y, z) * transform).toFloat();
            world.drawHeld(viewProj * pose, pose, IrisObject::Entities, vertices, fogColor_, fogRange_, envFog_, model.texture);
        }
    };
    for (const ItemEntity& e : items) {
        if (e.stack.isEmpty() || !world.isChunkVisible(chunkOf(static_cast<int>(std::floor(e.x))), chunkOf(static_cast<int>(std::floor(e.z))))) continue;
        draw(e, {e.xo + (e.x - e.xo) * partialTick, e.yo + (e.y - e.yo) * partialTick, e.zo + (e.z - e.zo) * partialTick}, e.age + partialTick);
    }
    // ItemPickupParticle moves the last render state, without advancing the item's bob or spin.
    for (const ItemPickup& pickup : pickups) draw(pickup.item, pickup.position(partialTick), pickup.item.age + 1.0);
}

void HandRenderer::renderItemInHand(WorldRenderer& world, const Matrix4f& viewProj, const ItemStack& stack, const std::array<double, 16>& arm, bool left, int sky, int block,
                                   const ItemModelProperties& properties) {
    if (stack.isEmpty()) return;
    const DisplayModel& model = modelFor(stack, left ? "thirdperson_lefthand" : "thirdperson_righthand", properties);
    if (model.empty) return;
    gl::Enable(gl::DEPTH_TEST);
    // The item is a plate a pixel thick: a face for each side, wound opposite ways. It is drawn with the model's own
    // winding (the same as the first-person path, front-face CCW), so back-face culling keeps the far face out and
    // the item is seen once, not twice; a block is a closed box and shows its outside.
    gl::Enable(gl::CULL_FACE);
    gl::CullFace(gl::BACK);
    gl::FrontFace(gl::CCW);
    gl::Disable(gl::BLEND);
    M4 armPlace;
    armPlace.m = arm;
    // ItemInHandLayer: to the hand, X -90, Y 180, a sixteenth sideways, an eighth down, ten sixteenths forward; then
    // the item's own display transform and its 0..1 model centred (ItemTransform.apply already ends with -0.5). The
    // display transform's rotations are authored for the y-down space the hand matrix carries, so no extra mirror.
    const M4 pose = armPlace * rotX(-90.0) * rotY(180.0) * translate(left ? -1.0 / 16.0 : 1.0 / 16.0, 0.125, -0.625) * applyTransform(model.transform, left) *
                   translate(-0.5, -0.5, -0.5);
    std::vector<MeshVertex> vertices = model.vertices;
    for (MeshVertex& v : vertices) {
        v.sky = static_cast<std::uint8_t>(sky * 17);
        v.block = static_cast<std::uint8_t>(block * 17);
    }
    world.drawHeld(viewProj * pose.toFloat(), pose.toFloat(), IrisObject::Entities, vertices, fogColor_, fogRange_, envFog_, model.texture);
    gl::FrontFace(gl::CCW);
}

void HandRenderer::renderBlockEntities(WorldRenderer& world, const Matrix4f& viewProj, const std::vector<FallingBlock>& falling, const std::vector<PrimedTnt>& tnt,
                                       const std::array<double, 3>& cam, double partialTick) {
    if (falling.empty() && tnt.empty()) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::Enable(gl::CULL_FACE);
    gl::CullFace(gl::BACK);
    gl::FrontFace(gl::CCW);
    gl::Disable(gl::BLEND);
    const BlockRegistry& registry = blockRegistry();
    const auto lit = [&](std::vector<MeshVertex> vertices, double x, double y, double z) {
        int sky = 15, block = 0;
        world.lightAtWithCarried(static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y + 0.5)), static_cast<int>(std::floor(z)), sky, block);
        for (MeshVertex& v : vertices) {
            v.sky = static_cast<std::uint8_t>(sky * 17);
            v.block = static_cast<std::uint8_t>(block * 17);
        }
        return vertices;
    };
    for (const FallingBlock& e : falling) {
        if (e.id < 0) continue;
        const int cx = chunkOf(static_cast<int>(std::floor(e.x)));
        const int cz = chunkOf(static_cast<int>(std::floor(e.z)));
        if (!world.isChunkVisible(cx, cz)) continue;
        const Item item = itemRegistry().itemOfBlock(registry.state(e.block).block);
        if (item == Item::Air) continue;
        const double px = e.xo + (e.x - e.xo) * partialTick, py = e.yo + (e.y - e.yo) * partialTick, pz = e.zo + (e.z - e.zo) * partialTick;
        if ((px - cam[0]) * (px - cam[0]) + (py - cam[1]) * (py - cam[1]) + (pz - cam[2]) * (pz - cam[2]) > 96.0 * 96.0) continue;
        const DisplayModel& model = modelFor(ItemStack(item, 1), "none", {});
        if (model.empty) continue;
        const M4 pose = translate(px - 0.5 - cam[0], py - cam[1], pz - 0.5 - cam[2]);
        world.drawHeld(viewProj * pose.toFloat(), pose.toFloat(), IrisObject::Block, lit(model.vertices, px, py, pz), fogColor_, fogRange_, envFog_);
    }
    static const auto tntItem = itemRegistry().find("tnt");
    if (!tnt.empty() && tntItem) {
        const DisplayModel& model = modelFor(ItemStack(*tntItem, 1), "none", {});
        const std::uint16_t whiteLayer = models_.layerFor("minecraft:block/white_concrete");
        for (const PrimedTnt& e : tnt) {
            if (e.id < 0 || model.empty) continue;
            const int cx = chunkOf(static_cast<int>(std::floor(e.x)));
            const int cz = chunkOf(static_cast<int>(std::floor(e.z)));
            if (!world.isChunkVisible(cx, cz)) continue;
            const double px = e.xo + (e.x - e.xo) * partialTick, py = e.yo + (e.y - e.yo) * partialTick, pz = e.zo + (e.z - e.zo) * partialTick;
            if ((px - cam[0]) * (px - cam[0]) + (py - cam[1]) * (py - cam[1]) + (pz - cam[2]) * (pz - cam[2]) > 96.0 * 96.0) continue;
            // PrimedTntRenderer: it swells in the last half second, and every five ticks it is a white block.
            const double left = static_cast<double>(e.fuse) - partialTick + 1.0;
            double scale = 1.0;
            if (left < 10.0) {
                double g = std::clamp(1.0 - left / 10.0, 0.0, 1.0);
                g = g * g;
                g = g * g;
                scale = 1.0 + g * 0.3;
            }
            std::vector<MeshVertex> vertices = lit(model.vertices, px, py, pz);
            if ((e.fuse / 5) % 2 == 0) {
                for (MeshVertex& v : vertices) {
                    v.layer = static_cast<std::int16_t>(whiteLayer);
                    v.r = v.g = v.b = 255;
                    v.shade = 255;
                    v.sky = v.block = 255;
                }
            }
            const M4 pose = translate(px - cam[0], py + 0.5 - cam[1], pz - cam[2]) * scaleBy(scale, scale, scale) * translate(-0.5, -0.5, -0.5);
            world.drawHeld(viewProj * pose.toFloat(), pose.toFloat(), IrisObject::Block, vertices, fogColor_, fogRange_, envFog_);
        }
    }
}

std::array<float, 3> entityLightColor(int sky, int block, float gamma) { return lightMapColor(sky, block, gamma); }

void setEntitySkyLight(float factor, const std::array<float, 3>& color, const std::array<float, 3>& ambient) {
    g_entitySky.factor = factor;
    g_entitySky.color = color;
    g_entitySky.ambient = ambient;
}

}  // namespace falcon
