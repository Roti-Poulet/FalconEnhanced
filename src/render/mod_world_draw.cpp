#include "falcon/render/mod_world_draw.hpp"

#include "falcon/assets/image.hpp"
#include "falcon/assets/resource_location.hpp"
#include "falcon/assets/resource_manager.hpp"
#include "falcon/render/hand_renderer.hpp"  // entityLightColor: the light of a block, the same one the entities and the particles are drawn with
#include "falcon/util/log.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <optional>

namespace falcon {
namespace {

// A corner a mod may draw at: a number, and somewhere inside the world's own reach (the game's coordinates are ±3e7). A NaN or an infinity would go
// straight into the vertex buffer and take the frame with it, so a primitive that has one is refused before it is ever added.
constexpr float kMaxCoordinate = 3.0e7f;

bool near_enough(float value) { return std::isfinite(value) && std::fabs(value) <= kMaxCoordinate; }

bool valid_corner(const std::array<float, 3>& p) { return near_enough(p[0]) && near_enough(p[1]) && near_enough(p[2]); }

// Whether two corners are no further apart than one primitive may span (kMaxExtent): a quad or a box the size of the world is a mistake, not a marker.
bool within_extent(const std::array<float, 3>& a, const std::array<float, 3>& b) {
    return std::fabs(b[0] - a[0]) <= ModWorldDraw::kMaxExtent && std::fabs(b[1] - a[1]) <= ModWorldDraw::kMaxExtent &&
           std::fabs(b[2] - a[2]) <= ModWorldDraw::kMaxExtent;
}

// A colour (0xAARRGGBB, the format the rest of the mod API gives colours in) as the four numbers the batch is drawn with.
struct Rgba {
    float r = 1.0f, g = 1.0f, b = 1.0f, a = 1.0f;
};
Rgba unpack_colour(std::uint32_t argb) {
    Rgba colour;
    colour.r = static_cast<float>((argb >> 16) & 0xFFu) / 255.0f;
    colour.g = static_cast<float>((argb >> 8) & 0xFFu) / 255.0f;
    colour.b = static_cast<float>(argb & 0xFFu) / 255.0f;
    colour.a = static_cast<float>((argb >> 24) & 0xFFu) / 255.0f;
    return colour;
}

// The picture a box face is drawn with: its own if it named one, otherwise the box's.
int face_slot(const ModDrawPrimitive& primitive, std::int8_t face) {
    if (face < 0) return primitive.style.texture;
    const int own = primitive.faces[static_cast<std::size_t>(face)];
    return own >= 0 ? own : primitive.style.texture;
}

// The four corners of one face of a box, in the block face order +X, -X, +Y, -Y, +Z, -Z, round the face seen from outside: the picture on it then has its
// bottom left at the first corner, as a block model's does.
std::array<std::array<float, 3>, 4> box_face(const ModDrawPrimitive& primitive, std::int8_t face) {
    const std::array<float, 3>& lo = primitive.corners[0];
    const std::array<float, 3>& hi = primitive.corners[1];
    const float x0 = lo[0], y0 = lo[1], z0 = lo[2], x1 = hi[0], y1 = hi[1], z1 = hi[2];
    switch (face) {
        case 0: return {std::array<float, 3>{x1, y0, z1}, {x1, y0, z0}, {x1, y1, z0}, {x1, y1, z1}};  // +X
        case 1: return {std::array<float, 3>{x0, y0, z0}, {x0, y0, z1}, {x0, y1, z1}, {x0, y1, z0}};  // -X
        case 2: return {std::array<float, 3>{x0, y1, z1}, {x1, y1, z1}, {x1, y1, z0}, {x0, y1, z0}};  // +Y
        case 3: return {std::array<float, 3>{x0, y0, z0}, {x1, y0, z0}, {x1, y0, z1}, {x0, y0, z1}};  // -Y
        case 4: return {std::array<float, 3>{x0, y0, z1}, {x1, y0, z1}, {x1, y1, z1}, {x0, y1, z1}};  // +Z
        default: return {std::array<float, 3>{x1, y0, z0}, {x0, y0, z0}, {x0, y1, z0}, {x1, y1, z0}};  // -Z
    }
}

// The middle of a box, which is where its light and its colour are worked out (a box is a marker, not a surface to light a face at a time).
std::array<float, 3> box_middle(const ModDrawPrimitive& primitive) {
    return {(primitive.corners[0][0] + primitive.corners[1][0]) * 0.5f, (primitive.corners[0][1] + primitive.corners[1][1]) * 0.5f,
            (primitive.corners[0][2] + primitive.corners[1][2]) * 0.5f};
}

float length_of(const std::array<float, 3>& v) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }

}  // namespace

ModWorldDraw::ModWorldDraw() = default;
ModWorldDraw::~ModWorldDraw() = default;

void ModWorldDraw::attach(const ResourceManager& resources, std::function<void(int, int, int, int&, int&)> light) {
    resources_ = &resources;
    light_ = std::move(light);
}

void ModWorldDraw::initialise() {
    sprites_.init();
    // Every primitive is drawn as a quad of the batch, and a quad of the batch samples a picture: a solid colour is one white pixel, so that the colour it
    // was given is what comes out. (Nearest, so the single pixel is the same at any scale.)
    Image pixel;
    pixel.width = 1;
    pixel.height = 1;
    pixel.rgba = {255, 255, 255, 255};
    white_ = std::make_unique<Texture2D>(pixel, FilterMode::Nearest);
    ready_ = true;
}

int ModWorldDraw::texture(std::string_view location) {
    if (location.empty()) return -1;
    const std::string key(location);
    if (const auto found = textureIndex_.find(key); found != textureIndex_.end()) return found->second;
    if (resources_ == nullptr || textures_.size() >= kMaxTextures) {
        if (!warnedPicture_) {
            warnedPicture_ = true;
            falcon::log::line("mod world draw: no picture '%s' (%s); a primitive that asks for one is drawn as its colour\n", key.c_str(),
                              resources_ == nullptr ? "the assets are not attached" : "the frame's pictures are full");
        }
        textureIndex_[key] = -1;
        return -1;
    }
    // A resource location as the rest of the mod API writes one ("examplemod:textures/block/marker.png"). The "textures/" and the ".png" the file itself
    // has are added when the mod left them out, so "minecraft:block/stone" and the full path are the same picture.
    std::string ns = "minecraft";
    std::string path;
    const std::size_t colon = key.find(':');
    if (colon == std::string::npos) {
        path = key;
    } else {
        ns = key.substr(0, colon);
        path = key.substr(colon + 1);
    }
    if (path.rfind("textures/", 0) != 0) path.insert(0, "textures/");
    if (path.size() < 4 || path.compare(path.size() - 4, 4, ".png") != 0) path += ".png";
    const std::optional<std::vector<unsigned char>> bytes = resources_->readBytes(ResourceLocation(ns, path));
    if (bytes && !bytes->empty()) {
        const std::optional<Image> image = decodePng(*bytes);
        if (image && !image->empty()) {
            textures_.push_back(std::make_unique<Texture2D>(*image, FilterMode::Nearest));
            const int slot = static_cast<int>(textures_.size()) - 1;
            textureIndex_[key] = slot;
            return slot;
        }
    }
    textureIndex_[key] = -1;  // (remembered, so a picture this game has not got is not looked for again every frame)
    falcon::log::line("mod world draw: no picture '%s:%s'; a primitive that asks for one is drawn as its colour\n", ns.c_str(), path.c_str());
    return -1;
}

const Texture2D& ModWorldDraw::picture(int slot) const { return slot >= 0 && static_cast<std::size_t>(slot) < textures_.size() ? *textures_[static_cast<std::size_t>(slot)] : *white_; }

void ModWorldDraw::refuse(const char* reason, bool& warned) {
    ++refused_;
    if (warned) return;
    warned = true;
    falcon::log::line("mod world draw: %s; that primitive is not drawn, and one like it is dropped the same way\n", reason);
}

bool ModWorldDraw::admit(std::size_t cost) {
    // Both caps, and the same line for either: a mod that asked for ten thousand quads and one that asked for one box the size of the sky are refused the
    // same way, and neither is drawn.
    if (primitives_.size() >= kMaxPrimitives || cost > vertexBudget_) {
        refuse("the frame's primitives (4096 of them, 32768 vertices) are spent", warnedBudget_);
        return false;
    }
    vertexBudget_ -= cost;
    return true;
}

bool ModWorldDraw::quad(const std::array<std::array<float, 3>, 4>& corners, const ModDrawStyle& style) {
    for (std::size_t i = 0; i < corners.size(); ++i) {
        if (!valid_corner(corners[i])) {
            refuse("a corner that is not a number, or is outside the world", warnedShape_);
            return false;
        }
        if (!within_extent(corners[i], corners[(i + 1) % corners.size()])) {
            refuse("a quad one edge of which is longer than 512 blocks", warnedShape_);
            return false;
        }
    }
    if (!admit(6)) return false;  // (two triangles of three corners: what the batch pushes for a quad)
    ModDrawPrimitive primitive;
    primitive.kind = ModDrawKind::Quad;
    primitive.style = style;
    primitive.corners = corners;
    primitive.owner = currentOwner_;
    primitives_.push_back(primitive);
    return true;
}

bool ModWorldDraw::box(const std::array<std::array<float, 3>, 2>& corners, const ModDrawStyle& style) {
    return box(corners, style, std::array<int, 6>{-1, -1, -1, -1, -1, -1});
}

bool ModWorldDraw::box(const std::array<std::array<float, 3>, 2>& corners, const ModDrawStyle& style, const std::array<int, 6>& faces) {
    if (!valid_corner(corners[0]) || !valid_corner(corners[1])) {
        refuse("a box corner that is not a number, or is outside the world", warnedShape_);
        return false;
    }
    std::array<float, 3> lo{}, hi{};
    for (std::size_t axis = 0; axis < 3; ++axis) {  // (the two corners may be given either way round)
        lo[axis] = std::min(corners[0][axis], corners[1][axis]);
        hi[axis] = std::max(corners[0][axis], corners[1][axis]);
    }
    if (!within_extent(lo, hi)) {
        refuse("a box bigger than 512 blocks across", warnedShape_);
        return false;
    }
    if (!admit(36)) return false;  // (six faces of a quad each)
    ModDrawPrimitive primitive;
    primitive.kind = ModDrawKind::Box;
    primitive.style = style;
    primitive.corners[0] = lo;
    primitive.corners[1] = hi;
    primitive.faces = faces;
    primitive.owner = currentOwner_;
    primitives_.push_back(primitive);
    return true;
}

bool ModWorldDraw::line(const std::array<float, 3>& from, const std::array<float, 3>& to, const ModDrawStyle& style, float width) {
    const std::array<float, 3> segment[2] = {from, to};
    return line(segment, 2, style, width);
}

bool ModWorldDraw::line(const std::array<float, 3>* points, std::size_t count, const ModDrawStyle& style, float width) {
    if (points == nullptr || count < 2) {
        refuse("a line of fewer than two points", warnedShape_);
        return false;
    }
    if (count > kMaxLinePoints) {
        refuse("a polyline of more than 256 points", warnedShape_);
        return false;
    }
    for (std::size_t i = 0; i < count; ++i) {
        if (!valid_corner(points[i])) {
            refuse("a line point that is not a number, or is outside the world", warnedShape_);
            return false;
        }
        if (i > 0 && !within_extent(points[i - 1], points[i])) {
            refuse("a line segment longer than 512 blocks", warnedShape_);
            return false;
        }
    }
    // A line is budgeted at four strips a segment (it is cut into pieces where it passes close by the eyes); the drawing never pushes past the frame's
    // vertices either, so a line seen from a block away cannot grow without end.
    if (!admit(24 * (count - 1))) return false;
    ModDrawPrimitive primitive;
    primitive.kind = ModDrawKind::Line;
    primitive.style = style;
    primitive.firstPoint = static_cast<std::uint32_t>(points_.size());
    primitive.pointCount = static_cast<std::uint32_t>(count);
    primitive.width = std::isfinite(width) ? std::clamp(width, 0.5f, 64.0f) : 2.0f;  // (a width is pixels on the screen: past 64 it is a wall, not a line)
    primitive.owner = currentOwner_;
    points_.insert(points_.end(), points, points + count);
    primitives_.push_back(primitive);
    return true;
}

bool ModWorldDraw::billboard(const std::array<float, 3>& centre, float halfWidth, float halfHeight, const ModDrawStyle& style) {
    if (!valid_corner(centre)) {
        refuse("a billboard in the middle of nowhere", warnedShape_);
        return false;
    }
    if (!std::isfinite(halfWidth) || !std::isfinite(halfHeight) || halfWidth <= 0.0f || halfHeight <= 0.0f || halfWidth > kMaxExtent || halfHeight > kMaxExtent) {
        refuse("a billboard that is not a size it can be drawn at", warnedShape_);
        return false;
    }
    if (!admit(6)) return false;
    ModDrawPrimitive primitive;
    primitive.kind = ModDrawKind::Billboard;
    primitive.style = style;
    primitive.corners[0] = centre;
    primitive.halfSize = {halfWidth, halfHeight};
    primitive.owner = currentOwner_;
    primitives_.push_back(primitive);
    return true;
}

void ModWorldDraw::setOwner(std::string_view modId) { currentOwner_ = ownerId(modId); }

std::uint16_t ModWorldDraw::ownerId(std::string_view modId) {
    const std::string id(modId);
    for (std::size_t i = 0; i < owners_.size(); ++i) {
        if (owners_[i] == id) return static_cast<std::uint16_t>(i);
    }
    if (owners_.size() >= kMaxOwners) return currentOwner_;  // (no client has this many mods in a world: what is left belongs to the last one)
    owners_.push_back(id);
    return static_cast<std::uint16_t>(owners_.size() - 1);
}

void ModWorldDraw::clearOwner(std::string_view modId) {
    if (modId.empty()) return;  // (the client's own primitives - the test aid's - are nobody's to take away)
    const std::string id(modId);
    std::uint16_t owner = 0;
    bool known = false;
    for (std::size_t i = 0; i < owners_.size(); ++i) {
        if (owners_[i] != id) continue;
        owner = static_cast<std::uint16_t>(i);
        known = true;
        break;
    }
    if (!known) return;
    std::erase_if(primitives_, [owner](const ModDrawPrimitive& primitive) { return primitive.owner == owner; });
    if (currentOwner_ == owner) currentOwner_ = 0;
    // (the id keeps its index: a mod that is loaded again adds under the same owner, and no primitive of it can be taken for another mod's)
}

void ModWorldDraw::clear() {
    primitives_.clear();
    points_.clear();
    vertexBudget_ = kMaxVertices;
}

std::array<float, 3> ModWorldDraw::relative(const std::array<float, 3>& world, const ModWorldDrawFrame& frame) const {
    return {world[0] - static_cast<float>(frame.cameraPosition[0]), world[1] - static_cast<float>(frame.cameraPosition[1]),
            world[2] - static_cast<float>(frame.cameraPosition[2])};
}

void ModWorldDraw::pushQuad(const std::array<std::array<float, 3>, 4>& corners, const std::array<float, 4>& uv, const std::array<float, 3>& rgb, float alpha,
                            const ModWorldDrawFrame& frame) {
    sprites_.quad(relative(corners[0], frame), relative(corners[1], frame), relative(corners[2], frame), relative(corners[3], frame), uv[0], uv[1], uv[2], uv[3], rgb, alpha);
}

void ModWorldDraw::pushLine(const ModDrawPrimitive& primitive, const std::array<float, 3>& rgb, float alpha, const ModWorldDrawFrame& frame, std::size_t& pushed) {
    // A line is a strip across the segment, square to the way that segment is seen, as wide on the screen however far away it is: half its width is half of
    // what a pixel is at that distance (the same the game's own debug lines are drawn with).
    const float pixel = std::max(frame.pixelSize, 1.0e-6f);
    const float half = std::max(primitive.width, 1.0f) * 0.5f * pixel;
    const auto at = [this, &frame](std::uint32_t index) { return relative(points_[index], frame); };
    for (std::uint32_t i = 0; i + 1 < primitive.pointCount; ++i) {
        const std::array<float, 3> a = at(primitive.firstPoint + i);
        const std::array<float, 3> b = at(primitive.firstPoint + i + 1);
        const std::array<float, 3> d = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
        // A segment that passes close by the eyes would be far too wide in the middle as one strip (its two ends are far, its middle is not): it is cut into
        // as many pieces as it takes for a piece to be short against the distance it is seen from, sixteen at most.
        const float span = length_of(d);
        const std::array<float, 3> middle = {(a[0] + b[0]) * 0.5f, (a[1] + b[1]) * 0.5f, (a[2] + b[2]) * 0.5f};
        const int pieces = std::clamp(static_cast<int>(std::ceil(span / std::max(0.25f, 0.5f * length_of(middle)))), 1, 16);
        for (int piece = 0; piece < pieces; ++piece) {
            const float t0 = static_cast<float>(piece) / static_cast<float>(pieces);
            const float t1 = static_cast<float>(piece + 1) / static_cast<float>(pieces);
            const std::array<float, 3> p0 = {a[0] + d[0] * t0, a[1] + d[1] * t0, a[2] + d[2] * t0};
            const std::array<float, 3> p1 = {a[0] + d[0] * t1, a[1] + d[1] * t1, a[2] + d[2] * t1};
            const std::array<float, 3> toMiddle = {(p0[0] + p1[0]) * 0.5f, (p0[1] + p1[1]) * 0.5f, (p0[2] + p1[2]) * 0.5f};
            // The side across the piece: the piece's own direction against the way it is looked at (a piece seen end on has no width at all).
            std::array<float, 3> side = {d[1] * toMiddle[2] - d[2] * toMiddle[1], d[2] * toMiddle[0] - d[0] * toMiddle[2], d[0] * toMiddle[1] - d[1] * toMiddle[0]};
            const float sideLength = length_of(side);
            if (sideLength < 1.0e-6f) continue;
            side = {side[0] / sideLength, side[1] / sideLength, side[2] / sideLength};
            const float halfA = half * length_of(p0), halfB = half * length_of(p1);
            if (pushed + 6 > kMaxVertices) return;  // (the frame's vertices are spent: the rest of this line, and of the frame, is not drawn)
            const std::array<float, 3> c0 = {p0[0] - side[0] * halfA, p0[1] - side[1] * halfA, p0[2] - side[2] * halfA};
            const std::array<float, 3> c1 = {p0[0] + side[0] * halfA, p0[1] + side[1] * halfA, p0[2] + side[2] * halfA};
            const std::array<float, 3> c2 = {p1[0] + side[0] * halfB, p1[1] + side[1] * halfB, p1[2] + side[2] * halfB};
            const std::array<float, 3> c3 = {p1[0] - side[0] * halfB, p1[1] - side[1] * halfB, p1[2] - side[2] * halfB};
            sprites_.quad(c0, c1, c2, c3, 0.0f, 0.0f, 1.0f, 1.0f, rgb, alpha);
            pushed += 6;
        }
    }
}

void ModWorldDraw::render(const ModWorldDrawFrame& frame) {
    if (primitives_.empty()) return;  // (a branch, not a pass: a player with no mods draws the frame they drew before any of this existed)
    if (!ready_) initialise();
    lastDrawn_ = 0;
    lastVertices_ = 0;
    // The camera's own axes, the ones the batch billboards with: the first two rows of the view-projection are the camera's right and up, but the projection
    // scales them (by f/aspect across and f up), so each is normalised here - a billboard of a mod's is the size the mod asked for, not the one the field of
    // view happens to stretch it to.
    const auto axis = [&frame](std::size_t row) {
        std::array<float, 3> v = {frame.viewProj.m[row], frame.viewProj.m[4 + row], frame.viewProj.m[8 + row]};
        const float length = length_of(v);
        if (length > 1.0e-6f) {
            v[0] /= length;
            v[1] /= length;
            v[2] /= length;
        }
        return v;
    };
    const std::array<float, 3> camRight = axis(0);
    const std::array<float, 3> camUp = axis(1);
    // The colour a primitive is drawn with: its own, multiplied by the light of the block it stands in unless it asked to be its own brightness
    // (Particle.getLightColor, the same the particles and the entities are lit by).
    const auto tint = [this, &frame](const ModDrawStyle& style, const std::array<float, 3>& where) {
        Rgba colour = unpack_colour(style.colour);
        if (style.lit && light_) {
            int sky = 15, block = 0;
            light_(static_cast<int>(std::floor(where[0])), static_cast<int>(std::floor(where[1])), static_cast<int>(std::floor(where[2])), sky, block);
            const std::array<float, 3> lit = entityLightColor(sky, block, frame.brightness);
            colour.r *= lit[0];
            colour.g *= lit[1];
            colour.b *= lit[2];
        }
        return colour;
    };
    // What is drawn, in the order it is drawn: what the world hides first and what is drawn over it after, alpha before additive within each (a glow goes
    // over what it shines through), and one batch a picture, so a frame of one picture is one call. A box is six faces, each its own picture.
    draws_.clear();
    for (std::size_t i = 0; i < primitives_.size(); ++i) {
        const std::uint32_t index = static_cast<std::uint32_t>(i);
        if (primitives_[i].kind == ModDrawKind::Box) {
            for (std::int8_t face = 0; face < 6; ++face) draws_.push_back(DrawItem{index, face});
        } else {
            draws_.push_back(DrawItem{index, -1});
        }
    }
    std::sort(draws_.begin(), draws_.end(), [this](const DrawItem& a, const DrawItem& b) {
        const ModDrawPrimitive& pa = primitives_[a.primitive];
        const ModDrawPrimitive& pb = primitives_[b.primitive];
        if (pa.style.depth != pb.style.depth) return static_cast<int>(pa.style.depth) < static_cast<int>(pb.style.depth);
        if (pa.style.blend != pb.style.blend) return static_cast<int>(pa.style.blend) < static_cast<int>(pb.style.blend);
        const int slotA = face_slot(pa, a.face), slotB = face_slot(pb, b.face);
        if (slotA != slotB) return slotA < slotB;
        if (a.primitive != b.primitive) return a.primitive < b.primitive;  // (what a mod drew later is drawn over what it drew before)
        return a.face < b.face;
    });
    std::size_t pushed = 0;
    const auto emit = [&](const DrawItem& item, std::size_t& vertices) {
        const ModDrawPrimitive& primitive = primitives_[item.primitive];
        switch (primitive.kind) {
            case ModDrawKind::Quad: {
                const Rgba colour = tint(primitive.style, primitive.corners[0]);
                pushQuad(primitive.corners, primitive.style.uv, {colour.r, colour.g, colour.b}, colour.a, frame);
                vertices += 6;
                ++lastDrawn_;
                break;
            }
            case ModDrawKind::Box: {
                const Rgba colour = tint(primitive.style, box_middle(primitive));
                pushQuad(box_face(primitive, item.face), primitive.style.uv, {colour.r, colour.g, colour.b}, colour.a, frame);
                vertices += 6;
                ++lastDrawn_;
                break;
            }
            case ModDrawKind::Line: {
                const Rgba colour = tint(primitive.style, points_[primitive.firstPoint]);
                const std::size_t before = vertices;
                pushLine(primitive, {colour.r, colour.g, colour.b}, colour.a, frame, vertices);
                if (vertices > before) ++lastDrawn_;
                break;
            }
            case ModDrawKind::Billboard: {
                const std::array<float, 3>& centre = primitive.corners[0];
                const float halfWidth = primitive.halfSize[0], halfHeight = primitive.halfSize[1];
                const auto corner = [&](float sr, float su) {
                    return std::array<float, 3>{centre[0] + camRight[0] * sr * halfWidth + camUp[0] * su * halfHeight,
                                                centre[1] + camRight[1] * sr * halfWidth + camUp[1] * su * halfHeight,
                                                centre[2] + camRight[2] * sr * halfWidth + camUp[2] * su * halfHeight};
                };
                const std::array<std::array<float, 3>, 4> corners = {corner(-1.0f, -1.0f), corner(1.0f, -1.0f), corner(1.0f, 1.0f), corner(-1.0f, 1.0f)};
                const Rgba colour = tint(primitive.style, centre);
                pushQuad(corners, primitive.style.uv, {colour.r, colour.g, colour.b}, colour.a, frame);
                vertices += 6;
                ++lastDrawn_;
                break;
            }
        }
    };
    std::size_t next = 0;
    while (next < draws_.size() && pushed < kMaxVertices) {
        const int slot = face_slot(primitives_[draws_[next].primitive], draws_[next].face);
        const ModDrawBlend blend = primitives_[draws_[next].primitive].style.blend;
        const ModDrawDepth depth = primitives_[draws_[next].primitive].style.depth;
        sprites_.begin(frame.viewProj, frame.fogColor, frame.fogRange, picture(slot), nullptr, frame.lightmap, true);  // (fullbright: the light is in the corners)
        while (next < draws_.size() && pushed < kMaxVertices) {
            const DrawItem& item = draws_[next];
            const ModDrawPrimitive& primitive = primitives_[item.primitive];
            if (primitive.style.blend != blend || primitive.style.depth != depth || face_slot(primitive, item.face) != slot) break;
            emit(item, pushed);
            ++next;
        }
        // What a mod says is not hidden by the world is drawn over everything the world has already drawn (Fabric's noDepth): the test is off for the one
        // batch and on again after it, so what is drawn next is back in the world.
        if (depth == ModDrawDepth::NoDepth) gl::Disable(gl::DEPTH_TEST);
        sprites_.end(false, blend == ModDrawBlend::Additive ? SpriteBlend::Additive : SpriteBlend::Alpha);
        if (depth == ModDrawDepth::NoDepth) gl::Enable(gl::DEPTH_TEST);
    }
    lastVertices_ = pushed;
    clear();  // (the list belongs to the frame it was added in: nothing a mod drew is drawn again by itself)
}

// ---- the test aid -------------------------------------------------------------------------------------------------------
namespace {

bool test_aid_on() {
    static const bool on = [] {
        const char* setting = std::getenv("FALCON_TEST_MOD_WORLD_DRAW");
        return setting != nullptr && setting[0] != '\0' && std::strcmp(setting, "0") != 0;
    }();
    return on;
}

}  // namespace

bool modWorldDrawTestAid() { return test_aid_on(); }

void addTestModWorldDraw(ModWorldDraw& draw, const std::array<double, 3>& eye, float yaw, float pitch) {
    (void)pitch;  // (the row stands in front of where the player faces, at eye level, whether they look up or down)
    const std::array<float, 3> base = {static_cast<float>(eye[0]), static_cast<float>(eye[1]), static_cast<float>(eye[2])};
    const Matrix4f view = viewRotation(Look{yaw, 0.0f});
    const std::array<float, 3> right = {view.m[0], view.m[4], view.m[8]};
    const std::array<float, 3> up = {view.m[1], view.m[5], view.m[9]};
    const std::array<float, 3> ahead = {-view.m[2], -view.m[6], -view.m[10]};
    // A place in front of the player: how far across their view, how far up it, and how far out.
    const auto place = [&](float across, float above, float forward) {
        return std::array<float, 3>{base[0] + right[0] * across + up[0] * above + ahead[0] * forward,
                                    base[1] + right[1] * across + up[1] * above + ahead[1] * forward,
                                    base[2] + right[2] * across + up[2] * above + ahead[2] * forward};
    };
    // The four corners of a panel square to the player's view, round the middle they are given.
    const auto panel = [&](const std::array<float, 3>& centre, float half) {
        const auto corner = [&](float sr, float su) {
            return std::array<float, 3>{centre[0] + right[0] * sr * half + up[0] * su * half, centre[1] + right[1] * sr * half + up[1] * su * half,
                                        centre[2] + right[2] * sr * half + up[2] * su * half};
        };
        return std::array<std::array<float, 3>, 4>{corner(-1.0f, -1.0f), corner(1.0f, -1.0f), corner(1.0f, 1.0f), corner(-1.0f, 1.0f)};
    };
    const int stone = draw.texture("minecraft:block/stone");
    if (stone < 0) falcon::log::line("FALCON_TEST_MOD_WORLD_DRAW: the game's own pictures are not there; the textured primitives are drawn as colours\n");

    // A solid quad: the plain marker a mod wants most.
    ModDrawStyle solid;
    solid.colour = 0xE0FF4030u;  // red, a little see-through
    draw.quad(panel(place(-3.6f, 0.0f, 5.0f), 0.6f), solid);
    // The same with a picture on it.
    ModDrawStyle textured = solid;
    textured.texture = stone;
    draw.quad(panel(place(-1.6f, 0.0f, 5.0f), 0.6f), textured);
    // A scan line drawn over the world: additive, and not hidden by it.
    ModDrawStyle scan;
    scan.colour = 0xB040FF80u;  // green
    scan.blend = ModDrawBlend::Additive;
    scan.depth = ModDrawDepth::NoDepth;
    draw.quad(panel(place(0.5f, 0.0f, 5.0f), 0.6f), scan);
    // A box in one colour, and a box with a picture on its top and bottom (a picture a face is what a box is for).
    const auto cube_at = [&](const std::array<float, 3>& middle, float half) {
        return std::array<std::array<float, 3>, 2>{std::array<float, 3>{middle[0] - half, middle[1] - half, middle[2] - half},
                                                   std::array<float, 3>{middle[0] + half, middle[1] + half, middle[2] + half}};
    };
    ModDrawStyle blue;
    blue.colour = 0xC04060FFu;
    draw.box(cube_at(place(2.4f, 0.0f, 5.0f), 0.45f), blue);
    ModDrawStyle shell = blue;
    shell.uv = {0.0f, 0.0f, 1.0f, 1.0f};
    const int cobble = draw.texture("minecraft:block/cobblestone");
    draw.box(cube_at(place(3.7f, 0.0f, 5.0f), 0.45f), shell, std::array<int, 6>{stone, stone, cobble, cobble, -1, -1});
    // A line across the row, and a polyline through three points.
    ModDrawStyle beam;
    beam.colour = 0xE0FFE040u;  // yellow
    beam.blend = ModDrawBlend::Additive;
    draw.line(place(-4.0f, -1.2f, 4.0f), place(4.0f, -1.2f, 4.0f), beam, 6.0f);
    ModDrawStyle trail;
    trail.colour = 0xC040E0FFu;  // cyan
    const std::array<float, 3> zigzag[3] = {place(-1.4f, -1.2f, 3.5f), place(0.0f, 0.6f, 3.5f), place(1.4f, -1.2f, 3.5f)};
    draw.line(zigzag, 3, trail, 4.0f);
    // Two billboards, one solid and one with a picture: they turn to face the camera wherever the player stands.
    ModDrawStyle marker;
    marker.colour = 0xE0FF40FFu;  // magenta
    draw.billboard(place(-1.6f, 1.6f, 6.0f), 0.35f, 0.35f, marker);
    ModDrawStyle icon = marker;
    icon.texture = stone;
    draw.billboard(place(0.6f, 1.6f, 6.0f), 0.35f, 0.35f, icon);

    static bool announced = false;
    if (!announced) {
        announced = true;
        falcon::log::line("FALCON_TEST_MOD_WORLD_DRAW: a quad, a textured quad, a scan line, two boxes, a line, a polyline and two billboards, in front of the player\n");
    }
}

}  // namespace falcon
