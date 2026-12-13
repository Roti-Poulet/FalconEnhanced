#pragma once

// A place for a mod to draw its own geometry in the world, every frame: Fabric's WorldRenderEvents, and the one thing the mod API could not do at all (a
// display shows one of the game's own models and a particle is one of the game's own pictures, so a mod's own marker, scan line or outline had nowhere to go).
//
// A primitive is a quad of its own four corners, a box, a line (a segment or a polyline) or a billboard (a quad that turns to face the camera), given in the
// world's own coordinates, with a colour and, if it wants one, a picture by resource location. They are drawn in the world pass, after the world's own
// geometry is finished and before the hand: fogged into the world's horizon the way a mob at the render distance is, tested against the terrain's depth so a
// marker behind a wall is hidden unless it asks not to be, and multiplied by the light of the block it stands in unless it says it is its own brightness.
//
// What one frame may add is capped, and the whole list belongs to a single frame: it is emptied at the end of the render that draws it, so a mod draws its
// marker again every frame, as a Fabric mod's world render callback does. A primitive that is nonsense (a coordinate that is not a number, a box bigger than
// kMaxExtent blocks) is refused rather than handed to the GPU, and a mod that was unloaded takes its own primitives with it (clearOwner), so nothing of it
// can outlive it.
//
// Drawing goes through the batch the particles and the rain already use (render/sprite_renderer.hpp): one buffer, one call a group, alpha or additive
// blending, the world's fog and light map, the light of a block worked out on the CPU into each corner's colour as Particle.getLightColor does. There is no
// program of its own, so there is nothing to add to the Vulkan side (src/vulkan/shaders) either.

#include "falcon/gfx/gl.hpp"
#include "falcon/render/camera.hpp"
#include "falcon/render/sprite_renderer.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace falcon {

class ResourceManager;
class Texture2D;

// How a primitive is put over the world it stands in: alpha (its colour covers what is behind it, as faded as its alpha says), or added to it (a scan
// line, a glow, a beam: what gives off light rather than hiding what it is in front of).
enum class ModDrawBlend : std::uint8_t { Alpha, Additive };
// Whether the world hides a primitive that is behind it. Tested is the default (a box behind a hill is not seen); NoDepth is Fabric's noDepth, and the
// game's own RenderType.debugQuads: drawn over everything the world has drawn so far.
enum class ModDrawDepth : std::uint8_t { Tested, NoDepth };
// The four kinds, and the ones a mod asks for most.
enum class ModDrawKind : std::uint8_t { Quad, Box, Line, Billboard };

// Everything about a primitive that is the same whichever kind it is.
struct ModDrawStyle {
    std::uint32_t colour = 0xFFFFFFFFu;                // 0xAARRGGBB, the format the rest of the mod API gives a colour in (particles_spawn's tint)
    int texture = -1;                                  // a slot from ModWorldDraw::texture(); -1 is a solid colour, which is what a marker usually is
    std::array<float, 4> uv{0.0f, 0.0f, 1.0f, 1.0f};   // the picture's rectangle in that texture: u0, v0, u1, v1 (the whole picture, by default)
    ModDrawBlend blend = ModDrawBlend::Alpha;
    ModDrawDepth depth = ModDrawDepth::Tested;
    bool lit = true;  // multiplied by the light of the block it is in (false: drawn at its own brightness, whatever light is there)
};

// One primitive of the frame, the four kinds sharing it (the fields a kind does not use stay at their default).
struct ModDrawPrimitive {
    ModDrawKind kind = ModDrawKind::Quad;
    ModDrawStyle style;
    // Quad: its four corners in order round it. Box: the low corner at [0] and the high one at [1]. Billboard: the middle at [0].
    std::array<std::array<float, 3>, 4> corners{};
    std::array<float, 2> halfSize{0.5f, 0.5f};  // Billboard: half its width and half its height, in blocks.
    // Box: a picture slot per face, in the block face order +X, -X, +Y, -Y, +Z, -Z (-1 leaves that face the box's own colour).
    std::array<int, 6> faces{-1, -1, -1, -1, -1, -1};
    std::uint32_t firstPoint = 0;  // Line: where its points begin in the list's point buffer, and how many there are.
    std::uint32_t pointCount = 0;
    float width = 2.0f;      // Line: how wide it is, in pixels on the screen (a line thinner than a pixel is drawn a pixel wide).
    std::uint16_t owner = 0; // which mod added it (ModWorldDraw::setOwner), so unloading that mod can take it away
};

// What a frame's drawing needs of the world: the camera what the world renderer drew the frame with, the world's fog, its light map, and how big a pixel
// is (a line's width is in pixels, as the game's own debug lines are).
struct ModWorldDrawFrame {
    Matrix4f viewProj = Matrix4f::identity();  // the world's own view-projection: every primitive's corners are relative to the camera, as the world's are
    std::array<double, 3> cameraPosition{0.0, 0.0, 0.0};
    std::array<float, 3> fogColor{0.0f, 0.0f, 0.0f};
    std::array<float, 2> fogRange{1.0e9f, 2.0e9f};  // the distance the world fades into fog over (fogRange() has the water, blindness and darkness in it)
    gl::GLuint lightmap = 0;
    float pixelSize = 0.001f;  // one pixel at one block from the eyes, in blocks: 2 * tan(fov / 2) / framebufferHeight
    float brightness = 0.0f;   // the Brightness option, as entityLightColor wants it (the dark end of the light lifted by it)
};

class ModWorldDraw {
public:
    // The caps of one frame. A mod that asks for more is refused, politely, the way the particle pool drops the oldest of a runaway burst: a bounded amount
    // of memory and time whatever a mod does, and what is over a cap is simply not drawn.
    static constexpr std::size_t kMaxPrimitives = 4096;  // primitives in one frame
    static constexpr std::size_t kMaxVertices = 32768;   // vertices they may come to (six a quad: a box is 36, a line as many as it is cut into)
    static constexpr std::size_t kMaxLinePoints = 256;   // points in one polyline
    static constexpr std::size_t kMaxTextures = 64;      // pictures kept between frames
    // Nothing one primitive draws is bigger than this in blocks: a box or a quad the size of the world is a mistake, not a marker.
    static constexpr float kMaxExtent = 512.0f;
    // How many mods may have primitives in a frame's list at once (the owners setOwner() can open).
    static constexpr std::size_t kMaxOwners = 64;

    ModWorldDraw();
    ~ModWorldDraw();
    ModWorldDraw(const ModWorldDraw&) = delete;
    ModWorldDraw& operator=(const ModWorldDraw&) = delete;

    // What the world gives it, once: where a picture by resource location comes from (the game's assets and the resource packs in use) and the light of a
    // block (sky and block light 0..15, a torch in the player's hand included - the same one the particles are lit by). Until the light is attached every
    // primitive is drawn at its own brightness.
    void attach(const ResourceManager& resources, std::function<void(int x, int y, int z, int& sky, int& block)> light);

    // A picture to draw with: "minecraft:block/stone" or "examplemod:textures/block/marker.png" (the "textures/" and the ".png" are added when they are not
    // there). The slot to hand to ModDrawStyle::texture, or -1 when this game has no such picture - the primitive is then a flat colour, not an error.
    // Looked up once and kept; a mod that names the same picture every frame pays for it once.
    [[nodiscard]] int texture(std::string_view location);

    // ---- the four kinds, in the world's own coordinates (the corner of a block is a whole number) ----
    // A quad: its four corners in order round it, the same order the picture's corners are given in ModDrawStyle::uv.
    bool quad(const std::array<std::array<float, 3>, 4>& corners, const ModDrawStyle& style);
    // A box: two opposite corners (a block from (10, 64, 10) to (11, 65, 11) is one block square), in its own colour.
    bool box(const std::array<std::array<float, 3>, 2>& corners, const ModDrawStyle& style);
    // The same with a picture on each face, in the block face order +X, -X, +Y, -Y, +Z, -Z: a face with -1 keeps the box's colour, and
    // ModDrawStyle::uv is the rectangle on every face that has one.
    bool box(const std::array<std::array<float, 3>, 2>& corners, const ModDrawStyle& style, const std::array<int, 6>& faces);
    // A line: one segment, or a polyline through every point in order (`count` points, at most kMaxLinePoints).
    bool line(const std::array<float, 3>& from, const std::array<float, 3>& to, const ModDrawStyle& style, float width = 2.0f);
    bool line(const std::array<float, 3>* points, std::size_t count, const ModDrawStyle& style, float width = 2.0f);
    // A billboard: a quad in the middle of `centre`, turned square to the camera, halfWidth by halfHeight blocks (a marker, an icon over a block).
    bool billboard(const std::array<float, 3>& centre, float halfWidth, float halfHeight, const ModDrawStyle& style);

    // Every one of the four returns false when the primitive was refused: a corner that is not a number, a primitive that spans more than kMaxExtent blocks,
    // a polyline longer than kMaxLinePoints, or one more than the frame still has room for. Nothing is added then, and the reason is one line in the log.

    // Whose primitives these are from now on (a mod's id), so that unloading that mod takes them with it. The list keeps the id itself: every primitive
    // added while one is set belongs to it. Empty is the client's own (the test aid's), which clearOwner never takes away.
    void setOwner(std::string_view modId);
    // A mod is being unloaded: its primitives of this frame go, and it is forgotten.
    void clearOwner(std::string_view modId);
    // Everything goes (the world is closing, or the mods are being reloaded as a whole).
    void clear();

    // Draws what the mods added in the world, and empties the list: call it once a frame, after the world's own geometry is finished and before the hand.
    // A list that is empty is one branch and no pass at all (no program is compiled, no GL state is touched, nothing is drawn), which is what keeps the world
    // of a player with no mods exactly the frame it was before any of this existed.
    void render(const ModWorldDrawFrame& frame);

    [[nodiscard]] bool empty() const { return primitives_.empty(); }
    [[nodiscard]] std::size_t count() const { return primitives_.size(); }
    // What the list refused since the session started (a runaway or broken mod): dropped, with a line in the log.
    [[nodiscard]] std::size_t refused() const { return refused_; }
    // What the frame last drawn came to: the quads it drew (a box is six of them, a line as many strips as it was cut into) and the vertices they made (the
    // debug screen, and a test that checks the caps hold).
    [[nodiscard]] std::size_t lastDrawn() const { return lastDrawn_; }
    [[nodiscard]] std::size_t lastVertices() const { return lastVertices_; }
    // The primitives of this frame, for a test to look at what was added. Not to be held on to.
    [[nodiscard]] const std::vector<ModDrawPrimitive>& primitives() const { return primitives_; }

private:
    // The program and the buffers of the batch, and the one white pixel an untextured primitive is drawn with: made the first time a frame has anything
    // in it, so a game with no mods never compiles it.
    void initialise();
    // Whether the frame still has room for a primitive of `cost` vertices; false (and counted) when it has not.
    bool admit(std::size_t cost);
    // The picture of a slot: the white pixel for -1, and for a slot whose picture was not there too.
    [[nodiscard]] const Texture2D& picture(int slot) const;
    // The index of a mod id in owners_, making it when it is new (kMaxOwners at most: a client does not have that many mods in a world).
    [[nodiscard]] std::uint16_t ownerId(std::string_view modId);
    // A primitive that is not taken, and why: counted, and said once so that a mod drawing garbage every frame cannot fill the log.
    void refuse(const char* reason, bool& warned);
    // A corner in the world, relative to the camera (which is where the world and its batches are drawn from).
    [[nodiscard]] std::array<float, 3> relative(const std::array<float, 3>& world, const ModWorldDrawFrame& frame) const;
    // One quad of a primitive, in the world's coordinates, with the tint already worked out for where it stands.
    void pushQuad(const std::array<std::array<float, 3>, 4>& corners, const std::array<float, 4>& uv, const std::array<float, 3>& rgb, float alpha,
                  const ModWorldDrawFrame& frame);
    // A line as the strip the game's own debug lines are drawn as: square to the way a segment is seen, and a pixel wide however far away it is.
    void pushLine(const ModDrawPrimitive& primitive, const std::array<float, 3>& rgb, float alpha, const ModWorldDrawFrame& frame, std::size_t& pushed);
    // One thing the frame draws: a primitive, and for a box which of its six faces (a box may name a picture a face, so each face is its own batch).
    struct DrawItem {
        std::uint32_t primitive = 0;
        std::int8_t face = -1;
    };

    SpriteRenderer sprites_;                   // the batch itself: the same one the clouds, the rain and the particles are drawn with
    std::unique_ptr<Texture2D> white_;         // the picture of a solid colour: one white pixel, so the batch always has something to sample
    std::vector<std::unique_ptr<Texture2D>> textures_;  // the pictures a mod named, by slot (unique: a slot is what a primitive keeps, not an address)
    std::unordered_map<std::string, int> textureIndex_;  // by the location as the mod wrote it; -1 for one this game has not got (looked for once)
    const ResourceManager* resources_ = nullptr;
    std::function<void(int, int, int, int&, int&)> light_;
    std::vector<ModDrawPrimitive> primitives_;
    std::vector<std::array<float, 3>> points_;  // every polyline's points, one after another (a primitive keeps where its own begin)
    std::vector<DrawItem> draws_;               // what the frame draws, in the order it draws it: depth, blend, picture, and the order they were added in
    std::vector<std::string> owners_;           // the mods that have primitives in this frame's list (only the last few frames keep any)
    std::uint16_t currentOwner_ = 0;            // whose primitives the next one added is (index into owners_; 0 is the client's own)
    std::size_t vertexBudget_ = kMaxVertices;   // what is left of the frame's
    std::size_t refused_ = 0;
    std::size_t lastDrawn_ = 0, lastVertices_ = 0;
    bool ready_ = false;                        // the program, the buffer and the white pixel exist
    bool warnedShape_ = false, warnedBudget_ = false, warnedPicture_ = false;
};

// FALCON_TEST_MOD_WORLD_DRAW=1 (a test aid, read once): every kind of primitive, in a row in front of the player, so that one hidden capture shows what
// this can draw at all - a solid quad, a textured one, a see-through scan line, a box, a box with a picture a face, a line, a polyline, a billboard or two.
// Nothing in a normal run.
[[nodiscard]] bool modWorldDrawTestAid();

// Adds that row: `eye` and the way the player looks, which is what "in front of the player" means. Called by the world each frame while the aid is on.
void addTestModWorldDraw(ModWorldDraw& draw, const std::array<double, 3>& eye, float yaw, float pitch);

}  // namespace falcon
