#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/assets/image.hpp"
#include "falcon/gfx/gl.hpp"
#include "falcon/render/world_renderer.hpp"
#include "falcon/util/log.hpp"
#include "falcon/text/styled_text.hpp"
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
    std::array<float, 3> tint{1.0f, 1.0f, 1.0f};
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
// by its display context (ItemDisplayRenderer), or the font's glyphs (TextDisplayRenderer). Positions are interpolated between ticks like every
// other entity's here, and the transformation itself eases over the ticks its update asked for (Display.interpolateDisplay). A server's TextDisplay
// holograms go through the same text renderer: they are entities of the world (drawn with the terrain's depth, after the opaque blocks and before
// the translucent ones), not overlays in the screen plane.
void GameSession::renderDisplays(const std::array<double, 3>& camPos) {
    const bool haveLocal = !displays_.all().empty();
    if (!haveLocal && remote_ == nullptr) return;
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

    // ---- the block, item and mod-entity displays: a model, placed by the display ----
    if (!placed.empty()) {
        gl::Enable(gl::DEPTH_TEST);
        gl::Enable(gl::CULL_FACE);
        gl::CullFace(gl::BACK);
        gl::FrontFace(gl::CCW);
        gl::Disable(gl::BLEND);
        for (const Placed& p : placed) {
            const Display& d = *p.display;
            if (d.kind == DisplayKind::Text) continue;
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
            // DisplayRenderer.submit: the display's billboard turn (before its transformation, as the game applies it: entity pose * orientation *
            // transformation), then its own transformation about its position: Translation * LeftRotation * Scale * RightRotation.
            const Matrix4f base = translationMatrix(p.at[0], p.at[1], p.at[2]) * billboardMatrix(d.billboard, d.yaw, d.pitch, cam.look.yaw, cam.look.pitch) *
                                  displayMatrix(transform);
            if (d.kind == DisplayKind::Block) {
                const HandRenderer::DisplayModel model = hand_.blockDisplayModel(d.block, static_cast<int>(std::floor(d.x)), static_cast<int>(std::floor(d.y)),
                                                                                 static_cast<int>(std::floor(d.z)));
                if (model.empty) continue;
                // BlockDisplayRenderer: the state's model is centred on the display, so its 0..1 space is moved back half a block each way.
                renderer_.drawHeld(viewProj * (base * translationMatrix(-0.5, -0.5, -0.5)), base * translationMatrix(-0.5, -0.5, -0.5), IrisObject::Entities, lit(model.vertices), fogColor,
                                   fogRange, envFog);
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
                renderer_.drawHeld(viewProj * (base * place * translationMatrix(-0.5, -0.5, -0.5)), base * place * translationMatrix(-0.5, -0.5, -0.5), IrisObject::Entities,
                                   lit(model.vertices), fogColor, fogRange, envFog, model.texture);
            }

        }
    }

    // ---- the text displays: the font's glyphs (TextDisplayRenderer), local ones and a server's ----
    struct TextItem {
        std::array<double, 3> at{};  // camera-relative, interpolated
        DisplayTransformation transform;
        float yaw = 0.0f, pitch = 0.0f;
        Billboard billboard = Billboard::Fixed;
        const std::string* plain = nullptr;  // a local display's message
        const StyledText* styled = nullptr;  // a server display's component (colours and styles kept)
        int lineWidth = 200;
        std::uint32_t background = 0x40000000u;
        int opacity = 255;
        int flags = 0;  // TextDisplay's style flags: 1 shadow, 2 see through, 4 default background, 8 left, 16 right
    };
    std::vector<TextItem> texts;
    for (const Placed& p : placed) {
        const Display& d = *p.display;
        if (d.kind != DisplayKind::Text || d.text.empty()) continue;
        TextItem item;
        item.at = p.at;
        item.transform = Displays::transformAt(d, partial);
        item.yaw = d.yaw;
        item.pitch = d.pitch;
        item.billboard = d.billboard;
        item.plain = &d.text;
        item.lineWidth = d.lineWidth;
        item.background = d.background;
        item.opacity = d.opacity;
        item.flags = (d.shadow ? 1 : 0) | (d.seeThrough ? 2 : 0) | (d.align == TextAlign::Left ? 8 : d.align == TextAlign::Right ? 16 : 0);
        texts.push_back(item);
    }
    if (remote_ != nullptr) {
        const float t = static_cast<float>(std::clamp(partial, 0.0, 1.0));
        const auto wrap = [](float degrees) {
            float d = std::fmod(degrees, 360.0f);
            if (d >= 180.0f) d -= 360.0f;
            if (d < -180.0f) d += 360.0f;
            return d;
        };
        const auto quatFrom = [](const std::array<float, 4>& q) {
            if (q[0] == 0.0f && q[1] == 0.0f && q[2] == 0.0f && q[3] == 0.0f) return Quat{};  // (no rotation)
            return Quat{q[0], q[1], q[2], q[3]};
        };
        for (const auto& [id, p] : remote_->players()) {
            if (!p.textDisplay || p.displayText.empty()) continue;
            const int cx = chunkOf(static_cast<int>(std::floor(p.x)));
            const int cz = chunkOf(static_cast<int>(std::floor(p.z)));
            if (!renderer_.isChunkVisible(cx, cz)) continue;
            const double px = p.xo + (p.x - p.xo) * partial, py = p.yo + (p.y - p.yo) * partial, pz = p.zo + (p.z - p.zo) * partial;
            const double dx = px - camPos[0], dy = py - camPos[1], dz = pz - camPos[2];
            const double range = std::max(16.0, renderBlocks * std::clamp(static_cast<double>(p.dispViewRange), 0.0, 1.0));
            if (dx * dx + dy * dy + dz * dz > range * range) continue;
            TextItem item;
            item.at = {px - camPos[0], py - camPos[1], pz - camPos[2]};
            item.transform.translation = p.dispTranslation;
            item.transform.scale = p.dispScale;
            item.transform.leftRotation = quatFrom(p.dispLeftRotation);
            item.transform.rightRotation = quatFrom(p.dispRightRotation);
            item.yaw = p.yawO + wrap(p.yaw - p.yawO) * t;
            item.pitch = p.pitchO + (p.pitch - p.pitchO) * t;
            item.billboard = static_cast<Billboard>(std::clamp(p.dispBillboard, 0, 3));
            item.styled = &p.displayText;
            item.lineWidth = p.displayLineWidth;
            item.flags = p.displayFlags;
            item.background = (p.displayFlags & 4) != 0 ? 0x40000000u : static_cast<std::uint32_t>(p.displayBackground);
            item.opacity = p.displayOpacity < 0 ? 255 : std::clamp(p.displayOpacity, 0, 255);
            texts.push_back(item);
        }
    }
    if (texts.empty() || chatFont_ == nullptr) return;
    const Font& font = *chatFont_;
    if (displayQuadTexture_.id() == 0) {  // the plain colour a background is drawn with: a one-pixel white picture
        Image white;
        white.width = 1;
        white.height = 1;
        white.rgba = {255, 255, 255, 255};
        displayQuadTexture_ = Texture2D(white, FilterMode::Nearest);
    }
    constexpr float kTextScale = 0.025f;   // a font pixel in blocks
    constexpr float kLineStep = 10.0f;     // 9 pixels of glyph plus one of gap between lines (TextDisplayRenderer's font.lineHeight + 1)
    const auto lineWidth = [&](const StyledText& line) {
        int width = 0;
        for (const TextSpan& span : line) width += font.width(span.text, span.bold);
        return width;
    };
    for (const TextItem& item : texts) {
        std::vector<StyledText> lines;
        if (item.styled != nullptr) {
            lines = wrapStyledText([&font](std::string_view text, bool bold) { return font.width(text, bold); }, *item.styled, std::max(1, item.lineWidth), 1024);
        } else {
            for (std::string lineText : wrapText(font, *item.plain, item.lineWidth)) {
                StyledText line;
                TextSpan span;
                span.text = std::move(lineText);
                line.push_back(std::move(span));
                lines.push_back(std::move(line));
            }
        }
        if (lines.empty()) continue;
        int widest = 0;
        for (const StyledText& line : lines) widest = std::max(widest, lineWidth(line));
        const int height = static_cast<int>(lines.size()) * 10 - 1;  // pixels covered by the block of lines (TextDisplayRenderer)
        // DisplayRenderer.submit * TextDisplayRenderer.submitInner: the display's position, its billboard turn, its transformation, and the
        // text's own pose: a font pixel is 0.025 of a block, flipped upright (the game's rotate(PI, Y) * scale(-0.025, -0.025, -0.025), whose
        // product is the scale (0.025, -0.025, 0.025)). The text hangs from the entity's own position: its bottom line stands at y = 0 and
        // the rest rises above it (the translation (1 - width/2, -height) happens in pixels before the scale, so the text block starts
        // half its width left of the origin and rises from the origin by its height). This is why a hologram no longer sinks as the
        // player walks up to it.
        const Matrix4f model = translationMatrix(item.at[0], item.at[1], item.at[2]) *
                               billboardMatrix(item.billboard, item.yaw, item.pitch, cam.look.yaw, cam.look.pitch) * displayMatrix(item.transform) *
                               scaleMatrix(kTextScale, -kTextScale, kTextScale);
        const float translateX = 1.0f - static_cast<float>(widest) / 2.0f;
        const float translateY = -static_cast<float>(height);
        const float textAlpha = static_cast<float>(std::clamp(item.opacity, 0, 255)) / 255.0f;
        const float backgroundAlpha = static_cast<float>((item.background >> 24) & 0xFF) / 255.0f;
        if (item.flags & 2) gl::Disable(gl::DEPTH_TEST);  // through blocks, as the "see through" flag says
        else gl::Enable(gl::DEPTH_TEST);
        if (backgroundAlpha > 0.0f) {
            // The background rectangle: from (-1, -1) to (width, height) in the text's pixels, one pixel behind the glyphs.
            const float x0 = translateX - 1.0f, x1 = translateX + static_cast<float>(widest);
            const float y0 = translateY - 1.0f, y1 = translateY + static_cast<float>(height);
            const float r = static_cast<float>((item.background >> 16) & 0xFF) / 255.0f;
            const float g = static_cast<float>((item.background >> 8) & 0xFF) / 255.0f;
            const float b = static_cast<float>(item.background & 0xFF) / 255.0f;
            renderer_.sprites().begin(viewProj, fogColor, fogRange, displayQuadTexture_, nullptr, renderer_.lightmapTexture());
            renderer_.sprites().quad(pointThrough(model, x0, y0, -1.0f), pointThrough(model, x1, y0, -1.0f), pointThrough(model, x1, y1, -1.0f),
                                     pointThrough(model, x0, y1, -1.0f), 0.0f, 0.0f, 1.0f, 1.0f, {r, g, b}, backgroundAlpha);
            renderer_.sprites().end();
        }
        // The glyphs of every line, grouped by the atlas page they come from (the sprite pass takes one picture at a time). The drop shadow
        // is the same glyphs one pixel right and down in a quarter-dark colour, drawn first.
        std::map<const Texture2D*, std::vector<TextQuad>> byPage, shadowByPage;
        const auto addRect = [&](std::map<const Texture2D*, std::vector<TextQuad>>& page, float x0, float y0, float x1, float y1, const std::array<float, 3>& tint) {
            TextQuad q;
            q.p0 = {x0, y0};
            q.p1 = {x1, y0};
            q.p2 = {x1, y1};
            q.p3 = {x0, y1};
            q.uv0 = {0.0f, 0.0f};
            q.uv1 = {1.0f, 1.0f};
            q.tint = tint;
            page[&displayQuadTexture_].push_back(q);
        };
        for (std::size_t i = 0; i < lines.size(); ++i) {
            const StyledText& line = lines[i];
            const int width = lineWidth(line);
            float alignX = static_cast<float>(widest) / 2.0f - static_cast<float>(width) / 2.0f;
            if (item.flags & 8) alignX = 0.0f;                            // left
            else if (item.flags & 16) alignX = static_cast<float>(widest - width);  // right
            const float lineY = translateY + static_cast<float>(i) * kLineStep;
            float pen = translateX + alignX;
            for (const TextSpan& span : line) {
                const std::array<float, 3> tint = span.hasColor
                    ? std::array<float, 3>{static_cast<float>((span.rgb >> 16) & 0xFF) / 255.0f, static_cast<float>((span.rgb >> 8) & 0xFF) / 255.0f,
                                           static_cast<float>(span.rgb & 0xFF) / 255.0f}
                    : std::array<float, 3>{1.0f, 1.0f, 1.0f};
                const std::array<float, 3> shadowTint = {tint[0] * 0.25f, tint[1] * 0.25f, tint[2] * 0.25f};
                const float spanStart = pen;
                for (const char32_t cp : decodeUtf8(span.text)) {
                    const Glyph& glyph = font.glyph(cp);
                    const auto addGlyph = [&](std::map<const Texture2D*, std::vector<TextQuad>>& page, float dx, float dy, const std::array<float, 3>& color) {
                        if (glyph.texture == nullptr) return;
                        TextQuad q;
                        q.p0 = {pen + dx + glyph.x0, lineY + dy + glyph.y0};
                        q.p1 = {pen + dx + glyph.x1, lineY + dy + glyph.y0};
                        q.p2 = {pen + dx + glyph.x1, lineY + dy + glyph.y1};
                        q.p3 = {pen + dx + glyph.x0, lineY + dy + glyph.y1};
                        q.uv0 = {glyph.u0, glyph.v0};
                        q.uv1 = {glyph.u1, glyph.v1};
                        q.tint = color;
                        page[glyph.texture].push_back(q);
                    };
                    const auto addStyled = [&](float dx, float dy) {
                        addGlyph(byPage, dx, dy, tint);
                        if (span.bold) addGlyph(byPage, dx + 1.0f, dy, tint);  // bold: the glyph again, a pixel to the right
                    };
                    if (item.flags & 1) {
                        addGlyph(shadowByPage, 1.0f, 1.0f, shadowTint);
                        if (span.bold) addGlyph(shadowByPage, 2.0f, 1.0f, shadowTint);
                    }
                    addStyled(0.0f, 0.0f);
                    pen += static_cast<float>(glyph.advance) + (span.bold ? 1.0f : 0.0f);
                }
                const float spanEnd = pen;
                if (span.underlined) {
                    if (item.flags & 1) addRect(shadowByPage, spanStart + 1.0f, lineY + 9.0f, spanEnd + 1.0f, lineY + 10.0f, shadowTint);
                    addRect(byPage, spanStart, lineY + 8.0f, spanEnd, lineY + 9.0f, tint);
                }
                if (span.strikethrough) {
                    if (item.flags & 1) addRect(shadowByPage, spanStart + 1.0f, lineY + 4.0f, spanEnd + 1.0f, lineY + 5.0f, shadowTint);
                    addRect(byPage, spanStart, lineY + 3.0f, spanEnd, lineY + 4.0f, tint);
                }
            }
        }
        for (const auto& [page, quads] : byPage) {
            renderer_.sprites().begin(viewProj, fogColor, fogRange, *page, nullptr, renderer_.lightmapTexture());
            const auto push = [&](const TextQuad& q) {
                renderer_.sprites().quad(pointThrough(model, q.p0[0], q.p0[1], 0.0f), pointThrough(model, q.p1[0], q.p1[1], 0.0f),
                                         pointThrough(model, q.p2[0], q.p2[1], 0.0f), pointThrough(model, q.p3[0], q.p3[1], 0.0f), q.uv0[0], q.uv0[1], q.uv1[0], q.uv1[1],
                                         q.tint, textAlpha);
            };
            if (const auto shadow = shadowByPage.find(page); shadow != shadowByPage.end()) {
                for (const TextQuad& q : shadow->second) push(q);
            }
            for (const TextQuad& q : quads) push(q);
            renderer_.sprites().end();
        }
        for (const auto& [page, quads] : shadowByPage) {  // (a shadow-only page: an underlined span with no glyphs)
            if (byPage.find(page) != byPage.end()) continue;
            renderer_.sprites().begin(viewProj, fogColor, fogRange, *page, nullptr, renderer_.lightmapTexture());
            for (const TextQuad& q : quads) {
                renderer_.sprites().quad(pointThrough(model, q.p0[0], q.p0[1], 0.0f), pointThrough(model, q.p1[0], q.p1[1], 0.0f), pointThrough(model, q.p2[0], q.p2[1], 0.0f),
                                         pointThrough(model, q.p3[0], q.p3[1], 0.0f), q.uv0[0], q.uv0[1], q.uv1[0], q.uv1[1], q.tint, textAlpha);
            }
            renderer_.sprites().end();
        }
        if (item.flags & 2) gl::Enable(gl::DEPTH_TEST);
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
