#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/assets/image.hpp"
#include "falcon/gfx/gl.hpp"
#include "falcon/render/world_renderer.hpp"
#include "falcon/util/log.hpp"
#include "falcon/util/text_util.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

// GameSession: the display entities (world/display.hpp) — a block shown at a matrix, an item shown the way a display context holds it, a
// component of text on a billboard, and the generic entity a mod spawns. They are ticked with the items (the interpolation's clock, a mod
// entity's own tick) and drawn where the game draws entities: after the solid and cutout terrain and before the see-through blocks, so water
// and glass blend over a display that is in them.

namespace falcon {
namespace {

constexpr double kDeg = 3.14159265358979323846 / 180.0;

// A point of the model (or of the text, which is in pixels) taken to the world by a matrix that carries no projection.
std::array<float, 3> pointThrough(const Matrix4f& m, float x, float y, float z) {
    return {m.m[0] * x + m.m[4] * y + m.m[8] * z + m.m[12], m.m[1] * x + m.m[5] * y + m.m[9] * z + m.m[13],
            m.m[2] * x + m.m[6] * y + m.m[10] * z + m.m[14]};
}

Matrix4f rotationY(float degrees) {
    const float c = static_cast<float>(std::cos(static_cast<double>(degrees) * kDeg));
    const float s = static_cast<float>(std::sin(static_cast<double>(degrees) * kDeg));
    Matrix4f m = Matrix4f::identity();
    m.m[0] = c;
    m.m[2] = -s;
    m.m[8] = s;
    m.m[10] = c;
    return m;
}

// One glyph of a text display: the four corners of its quad in the text's own pixel space (x to the right, y down), and the picture it comes from.
struct TextQuad {
    std::array<float, 2> p0{}, p1{}, p2{}, p3{};  // clockwise from the top left
    std::array<float, 2> uv0{}, uv1{};
};

// Font.split as far as a text display needs it: '\n' starts a new line, and a line longer than `lineWidth` pixels is broken between words (the
// game breaks between characters when a word alone is wider, which a display of a paragraph is unlikely to reach).
std::vector<std::string> wrapText(const Font& font, const std::string& text, int lineWidth) {
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t end = text.find('\n', start);
        const std::string paragraph = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (lineWidth <= 0 || font.width(paragraph) <= lineWidth) {
            lines.push_back(paragraph);
        } else {
            std::string line;
            std::size_t at = 0;
            while (at <= paragraph.size()) {
                const std::size_t space = paragraph.find(' ', at);
                const std::string word = paragraph.substr(at, space == std::string::npos ? std::string::npos : space - at);
                const std::string candidate = line.empty() ? word : line + " " + word;
                if (!line.empty() && font.width(candidate) > lineWidth) {
                    lines.push_back(line);
                    line = word;
                } else {
                    line = candidate;
                }
                if (space == std::string::npos) break;
                at = space + 1;
            }
            lines.push_back(line);
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    if (lines.empty()) lines.emplace_back();
    return lines;
}

}  // namespace

void GameSession::tickDisplays() {
    if (displays_.size() != 0) displays_.tick();  // (the interpolation's clock, and every mod entity's own tick)
}

// The displays of the frame. Every one of them is a matrix and a model: a block state's own model (BlockDisplayRenderer), an item's model placed
// by its display context (ItemDisplayRenderer), or the font's glyphs on a billboard (TextDisplayRenderer). Positions are interpolated between
// ticks like every other entity's here, and the transformation itself eases over the ticks its update asked for (Display.interpolateDisplay).
void GameSession::renderDisplays(const std::array<double, 3>& camPos) {
    if (displays_.all().empty()) return;
    const Camera cam = camera();
    const Matrix4f viewProj = renderer_.viewProjection();
    const double renderBlocks = static_cast<double>(renderDistance()) * 16.0;
    const std::array<float, 3> fogColor = renderer_.fogColor();
    const std::array<float, 2> fogRange = renderer_.fogRange(static_cast<float>(renderBlocks));
    const std::array<float, 2> envFog = renderer_.envFog();
    const double partial = partialTick_;

    // Where a display is this frame, and whether it is worth drawing at all: in a chunk that is drawn, and within the range its own view_range
    // allows (a fraction of the render distance, never less than sixteen blocks: a hologram is not hidden by a short one).
    struct Placed {
        const Display* display = nullptr;
        std::array<double, 3> at{};  // camera-relative, interpolated
    };
    std::vector<Placed> placed;
    for (const Display& d : displays_.all()) {
        const int cx = chunkOf(static_cast<int>(std::floor(d.x)));
        const int cz = chunkOf(static_cast<int>(std::floor(d.z)));
        if (!renderer_.isChunkVisible(cx, cz)) continue;
        const double px = d.xo + (d.x - d.xo) * partial, py = d.yo + (d.y - d.yo) * partial, pz = d.zo + (d.z - d.zo) * partial;
        const double dx = px - camPos[0], dy = py - camPos[1], dz = pz - camPos[2];
        // Display.view_range: a fraction of the render distance, and never less than sixteen blocks (a hologram is not hidden by a short one).
        const double range = std::max(16.0, renderBlocks * std::clamp(static_cast<double>(d.viewRange), 0.0, 1.0));
        if (dx * dx + dy * dy + dz * dz > range * range) continue;
        placed.push_back({&d, {px - camPos[0], py - camPos[1], pz - camPos[2]}});
    }
    if (placed.empty()) return;

    // ---- the block, item and mod-entity displays: a model, placed by the display ----
    gl::Enable(gl::DEPTH_TEST);
    gl::Enable(gl::CULL_FACE);
    gl::CullFace(gl::BACK);
    gl::FrontFace(gl::CCW);
    gl::Disable(gl::BLEND);
    for (const Placed& p : placed) {
        const Display& d = *p.display;
        const DisplayTransformation transform = Displays::transformAt(d, partial);
        int sky = 15, block = 0;
        if (d.brightness >= 0) {  // Display's brightness: (block << 4) | sky, counting to 15 each
            sky = (d.brightness >> 4) & 15;
            block = d.brightness & 15;
        } else {
            renderer_.lightAtWithCarried(static_cast<int>(std::floor(d.x)), static_cast<int>(std::floor(d.y)), static_cast<int>(std::floor(d.z)), sky, block);
        }
        const auto lit = [&](std::vector<MeshVertex> vertices) {
            for (MeshVertex& v : vertices) {
                v.sky = static_cast<std::uint8_t>(sky * 17);
                v.block = static_cast<std::uint8_t>(block * 17);
            }
            return vertices;
        };
        // The display's own transformation, about its position: Translation * LeftRotation * Scale * RightRotation.
        const Matrix4f base = translationMatrix(p.at[0], p.at[1], p.at[2]) * displayMatrix(transform);
        if (d.kind == DisplayKind::Block) {
            const HandRenderer::DisplayModel model = hand_.blockDisplayModel(d.block, static_cast<int>(std::floor(d.x)), static_cast<int>(std::floor(d.y)),
                                                                             static_cast<int>(std::floor(d.z)));
            if (model.empty) continue;
            // BlockDisplayRenderer: the state's model is centred on the display, so its 0..1 space is moved back half a block each way.
            renderer_.drawHeld(viewProj * (base * translationMatrix(-0.5, -0.5, -0.5)), base * translationMatrix(-0.5, -0.5, -0.5), IrisObject::Entities, lit(model.vertices), fogColor, fogRange, envFog);
        } else if (d.kind == DisplayKind::Item || d.kind == DisplayKind::Mod) {
            const bool mod = d.kind == DisplayKind::Mod;
            const ItemStack& stack = d.stack;
            HandRenderer::DisplayModel model;
            if (mod) {
                if (d.model == DisplayModelKind::Item) {
                    model = hand_.displayModel(stack, "fixed");
                    model.transform = DisplayTransform{};  // a mod entity's model is drawn as it is: its yaw and scale are its own
                } else if (d.model == DisplayModelKind::Block) {
                    model = hand_.blockDisplayModel(d.block, static_cast<int>(std::floor(d.x)), static_cast<int>(std::floor(d.y)), static_cast<int>(std::floor(d.z)));
                }
            } else {
                model = hand_.displayModel(stack, itemDisplayContextName(d.context));
            }
            if (model.empty) continue;
            // ItemDisplayRenderer: the item's model placed by the display context's transform (ItemTransform), then centred. A mod entity
            // turns its model by its own yaw and scales it, and takes no display context at all.
            const Matrix4f place = mod ? rotationY(d.modelYaw) * scaleMatrix(d.modelScale, d.modelScale, d.modelScale) : itemTransformMatrix(model.transform);
            renderer_.drawHeld(viewProj * (base * place * translationMatrix(-0.5, -0.5, -0.5)), base * place * translationMatrix(-0.5, -0.5, -0.5), IrisObject::Entities, lit(model.vertices), fogColor, fogRange, envFog, model.texture);
        }
    }

    // ---- the text displays: the font's glyph quads, on a billboard (a matrix, not a second text renderer) ----
    if (chatFont_ == nullptr) return;
    const Font& font = *chatFont_;
    bool anyText = false;
    for (const Placed& p : placed) {
        if (p.display->kind == DisplayKind::Text && !p.display->text.empty()) anyText = true;
    }
    if (!anyText) return;
    if (displayQuadTexture_.id() == 0) {  // the plain colour a background is drawn with: a one-pixel white picture
        Image white;
        white.width = 1;
        white.height = 1;
        white.rgba = {255, 255, 255, 255};
        displayQuadTexture_ = Texture2D(white, FilterMode::Nearest);
    }
    // The text's own space is pixels: the game scales it by 1/40 and flips it upright (pose.scale(0.025, -0.025, 0.025)).
    constexpr float kTextScale = 0.025f;
    for (const Placed& p : placed) {
        const Display& d = *p.display;
        if (d.kind != DisplayKind::Text || d.text.empty()) continue;
        const DisplayTransformation transform = Displays::transformAt(d, partial);
        // TextDisplayRenderer turns the pose the display built so that the text looks at the camera (its billboard constraints).
        const std::array<double, 3> toEye = {cam.x - d.x, cam.y - d.y, cam.z - d.z};
        const Matrix4f model = translationMatrix(p.at[0], p.at[1], p.at[2]) * displayMatrix(transform) * billboardMatrix(d.billboard, toEye) *
                               scaleMatrix(kTextScale, -kTextScale, kTextScale);

        const std::vector<std::string> lines = wrapText(font, d.text, d.lineWidth);
        int widest = 0;
        for (const std::string& line : lines) widest = std::max(widest, font.width(line));
        const int lineHeight = Font::kLineHeight;  // 9 pixels between the tops of two lines
        const int totalHeight = static_cast<int>(lines.size()) * lineHeight;
        const float opacity = static_cast<float>(std::clamp(d.opacity, 0, 255)) / 255.0f;
        const float alpha = static_cast<float>((d.background >> 24) & 0xFF) / 255.0f * opacity;
        // The background: a black (or coloured) rectangle one pixel around the block of text, just behind the glyphs (a pixel back, in the text's
        // own space, so the two never fight for the same depth).
        if (alpha > 0.0f) {
            const float x0 = -static_cast<float>(widest) / 2.0f - 1.0f, x1 = static_cast<float>(widest) / 2.0f + 1.0f;
            const float y0 = -static_cast<float>(totalHeight) / 2.0f - 1.0f, y1 = static_cast<float>(totalHeight) / 2.0f + 1.0f;
            const std::array<float, 3> c0 = pointThrough(model, x0, y0, -1.0f), c1 = pointThrough(model, x1, y0, -1.0f);
            const std::array<float, 3> c2 = pointThrough(model, x1, y1, -1.0f), c3 = pointThrough(model, x0, y1, -1.0f);
            const float r = static_cast<float>((d.background >> 16) & 0xFF) / 255.0f;
            const float g = static_cast<float>((d.background >> 8) & 0xFF) / 255.0f;
            const float b = static_cast<float>(d.background & 0xFF) / 255.0f;
            renderer_.sprites().begin(viewProj, fogColor, fogRange, displayQuadTexture_, nullptr, renderer_.lightmapTexture());
            renderer_.sprites().quad(c0, c1, c2, c3, 0.0f, 0.0f, 1.0f, 1.0f, {r, g, b}, alpha);
            renderer_.sprites().end();
        }

        // The glyphs of every line, grouped by the atlas page they come from (the sprite pass takes one picture at a time).
        std::map<const Texture2D*, std::vector<TextQuad>> byPage;
        for (std::size_t i = 0; i < lines.size(); ++i) {
            const float lineY = -static_cast<float>(totalHeight) / 2.0f + static_cast<float>(i) * static_cast<float>(lineHeight);
            float pen = -static_cast<float>(font.width(lines[i])) / 2.0f;
            for (const char32_t cp : decodeUtf8(lines[i])) {
                const Glyph& glyph = font.glyph(cp);
                if (glyph.texture != nullptr) {
                    TextQuad q;
                    q.p0 = {pen + glyph.x0, lineY + glyph.y0};
                    q.p1 = {pen + glyph.x1, lineY + glyph.y0};
                    q.p2 = {pen + glyph.x1, lineY + glyph.y1};
                    q.p3 = {pen + glyph.x0, lineY + glyph.y1};
                    q.uv0 = {glyph.u0, glyph.v0};
                    q.uv1 = {glyph.u1, glyph.v1};
                    byPage[glyph.texture].push_back(q);
                }
                pen += static_cast<float>(glyph.advance);
            }
        }
        if (d.seeThrough) gl::Disable(gl::DEPTH_TEST);  // through blocks, as the "see through" flag says
        else gl::Enable(gl::DEPTH_TEST);
        const std::array<float, 3> textColor = {1.0f, 1.0f, 1.0f};
        const std::array<float, 3> shadowColor = {0.25f, 0.25f, 0.25f};
        for (const auto& [page, quads] : byPage) {
            renderer_.sprites().begin(viewProj, fogColor, fogRange, *page, nullptr, renderer_.lightmapTexture());
            const auto push = [&](const TextQuad& q, float shiftX, float shiftY, const std::array<float, 3>& tint, float a) {
                renderer_.sprites().quad(pointThrough(model, q.p0[0] + shiftX, q.p0[1] + shiftY, 0.0f), pointThrough(model, q.p1[0] + shiftX, q.p1[1] + shiftY, 0.0f),
                                         pointThrough(model, q.p2[0] + shiftX, q.p2[1] + shiftY, 0.0f), pointThrough(model, q.p3[0] + shiftX, q.p3[1] + shiftY, 0.0f),
                                         q.uv0[0], q.uv0[1], q.uv1[0], q.uv1[1], tint, a);
            };
            if (d.shadow) {  // the drop shadow of the game's font: the same glyphs, a pixel right and a pixel down, in a quarter-dark colour
                for (const TextQuad& q : quads) push(q, 1.0f, 1.0f, shadowColor, alpha * 0.5f);
            }
            for (const TextQuad& q : quads) push(q, 0.0f, 0.0f, textColor, alpha);
            renderer_.sprites().end();
        }
        if (d.seeThrough) gl::Enable(gl::DEPTH_TEST);
    }
    gl::Enable(gl::DEPTH_TEST);
    gl::Enable(gl::CULL_FACE);
}

// FALCON_TEST_DISPLAYS=1 (or "all"), or a comma list of "block", "item", "text" and "mod": those of each kind three blocks in front of the player
// once the world is ready — a block display of oak log, turned so that its bark and rings show; an item display of a diamond sword stood up as if in
// a frame; a text display the way a hologram faces the player; and a mod entity (a half-size diamond that spins through its per-tick callback, which
// is the mod API's moving part). One kind alone is what a capture compares against the same frame without it. (A test aid, as FALCON_TEST_ANIMALS
// is: nothing in a scripted run can summon a display yet.)
void GameSession::spawnTestDisplays() {
    static const char* const setting = std::getenv("FALCON_TEST_DISPLAYS");
    static bool done = false;
    if (setting == nullptr || setting[0] == '\0' || done || !ready_) return;
    done = true;
    const std::string asked = setting;  // "1" or "all": every kind
    const bool all = asked == "1" || asked == "all";
    const auto wants = [&](const char* kind) { return all || asked.find(kind) != std::string::npos; };
    const BlockRegistry& registry = blockRegistry();
    const double yaw = static_cast<double>(player_.yaw) * kDeg;
    const double fx = -std::sin(yaw), fz = std::cos(yaw);  // where the player looks
    const double sx = fz, sz = -fx;                        // and the row's own direction, across it
    const double x = player_.x + fx * 3.0, y = player_.y + 1.0, z = player_.z + fz * 3.0;

    if (wants("block")) {
        Display blockDisplay;
        blockDisplay.kind = DisplayKind::Block;
        blockDisplay.block = registry.find("oak_log").value_or(Block::Air);
        blockDisplay.x = x - sx * 1.4;
        blockDisplay.y = y;
        blockDisplay.z = z - sz * 1.4;
        blockDisplay.transform.leftRotation = Quat{0.0f, std::sin(35.0f * 0.5f * static_cast<float>(kDeg)), 0.0f, std::cos(35.0f * 0.5f * static_cast<float>(kDeg))};
        const int blockId = spawnDisplay(blockDisplay);
        falcon::log::line("FALCON_TEST_DISPLAYS: block display #%d of %s at %.1f %.1f %.1f\n", blockId, registry.type(blockDisplay.block).name.c_str(), blockDisplay.x,
                          blockDisplay.y, blockDisplay.z);
    }

    if (wants("item")) {
        Display itemDisplay;
        itemDisplay.kind = DisplayKind::Item;
        if (const auto sword = itemRegistry().find("diamond_sword")) itemDisplay.stack = ItemStack(*sword, 1);
        itemDisplay.context = ItemDisplayContext::Fixed;
        itemDisplay.x = x;
        itemDisplay.y = y;
        itemDisplay.z = z;
        const int itemId = spawnDisplay(itemDisplay);
        falcon::log::line("FALCON_TEST_DISPLAYS: item display #%d at %.1f %.1f %.1f\n", itemId, itemDisplay.x, itemDisplay.y, itemDisplay.z);
    }

    if (wants("text")) {
        Display textDisplay;
        textDisplay.kind = DisplayKind::Text;
        textDisplay.text = "Falcon displays";
        textDisplay.background = 0x80000000u;
        textDisplay.seeThrough = false;
        textDisplay.shadow = true;
        textDisplay.billboard = Billboard::Center;  // a hologram: it turns to face the camera
        textDisplay.x = x + sx * 1.4;
        textDisplay.y = y + 1.0;
        textDisplay.z = z + sz * 1.4;
        const int textId = spawnDisplay(textDisplay);
        falcon::log::line("FALCON_TEST_DISPLAYS: text display #%d at %.1f %.1f %.1f (%s)\n", textId, textDisplay.x, textDisplay.y, textDisplay.z, textDisplay.text.c_str());
    }

    if (wants("mod")) {
        // The generic entity a mod spawns, moved by the callback it owns: a quarter of a turn a second.
        Display modEntity;
        modEntity.kind = DisplayKind::Mod;
        modEntity.model = DisplayModelKind::Item;
        if (const auto gem = itemRegistry().find("diamond")) modEntity.stack = ItemStack(*gem, 1);
        modEntity.modelScale = 0.5f;
        modEntity.x = x;
        modEntity.y = y + 1.2;
        modEntity.z = z;
        modEntity.onTick = [](Display& self) { self.modelYaw = std::fmod(self.modelYaw + 4.5f, 360.0f); };  // a quarter of a turn a second
        const int modId = spawnDisplay(modEntity);
        falcon::log::line("FALCON_TEST_DISPLAYS: mod entity #%d at %.1f %.1f %.1f\n", modId, modEntity.x, modEntity.y, modEntity.z);
    }
}

}  // namespace falcon
