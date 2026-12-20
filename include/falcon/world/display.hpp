#pragma once

#include "falcon/render/camera.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/item_stack.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace falcon {

// A rotation as a quaternion, the game's Quaternionf: x, y, z, w. Display transforms are authored as quaternions (the data's left_rotation and
// right_rotation), and the interpolation between two of them is a slerp, not three eased angles.
struct Quat {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 1.0f;

    [[nodiscard]] bool operator==(const Quat&) const = default;
};

// Display.Transformation: a translation, a left rotation, a scale and a right rotation, applied in that order —
// translate * leftRotation * scale * rightRotation (Display.getTransformation and the data's translation/left_rotation/scale/right_rotation).
struct DisplayTransformation {
    std::array<float, 3> translation{0.0f, 0.0f, 0.0f};
    Quat leftRotation{};
    std::array<float, 3> scale{1.0f, 1.0f, 1.0f};
    Quat rightRotation{};

    [[nodiscard]] bool operator==(const DisplayTransformation&) const = default;
};

// Display.BillboardConstraints: how a text display's plane turns to the viewer. Fixed keeps the display's own rotation; Vertical turns about the
// world's vertical axis only; Horizontal tilts about the horizontal axis only; Center faces the camera both ways (the hologram look).
enum class Billboard : std::uint8_t { Fixed, Vertical, Horizontal, Center };

// Display.TextDisplay alignment: where a line sits in the block of text (the text display's flags bits 8 and 16; the default is Center).
enum class TextAlign : std::uint8_t { Center, Left, Right };

// Display.ItemDisplayContext: how an item display holds what it shows, which picks the model's "display" transform for that context
// (ItemTransform). Fixed (the default of the game's ItemDisplay) stands it up as if in a frame; Ground lies it flat; Head wears it; Gui faces it
// at the viewer of a menu.
enum class ItemDisplayContext : std::uint8_t {
    None,  // no transform at all (ItemDisplayContext.NONE)
    ThirdPersonLeftHand,
    ThirdPersonRightHand,
    FirstPersonLeftHand,
    FirstPersonRightHand,
    Head,
    Gui,
    Ground,
    Fixed,
};
// The model file's own name for that context ("thirdperson_lefthand", "ground", "fixed", ...); "" for None, which applies no transform.
[[nodiscard]] const char* itemDisplayContextName(ItemDisplayContext context);

// The four things a display can be: the game's BlockDisplay, ItemDisplay and TextDisplay, and Falcon's own generic entity for mods (see
// DisplayModelKind, modelScale and onTick below).
enum class DisplayKind : std::uint8_t { Block, Item, Text, Mod };

// What a mod entity shows: nothing, an item or a block.
enum class DisplayModelKind : std::uint8_t { None, Item, Block };

// One display entity — a thing that draws nothing of itself but carries a transformation, and one of three payloads: a block state
// (BlockDisplay), an item (ItemDisplay) or a component of text (TextDisplay). Mods summon them by the thousand, because they are cheap and need no
// ticking. Positions are the display's own: the game puts a display's box around where it stands and draws the payload about that point. It has no
// physics here (nothing pushes it, it falls nowhere: the game's Display is a plain Entity with no gravity either), and this list is written for
// mods that move their own displays every tick.
//
// The three kinds the game has are Block, Item and Text; Mod is Falcon's own generic entity for mods (nothing of it is the game's): a model
// (an item, a block, or nothing), a scale, a yaw and a callback of its own that the mod owns and that runs once a game tick.
//
// None of this is saved with the world. A display is what a mod (or a command) put there while the game runs: world_save.dat keeps the player,
// the items and the block edits, and knows nothing of displays, so they are gone when the world is closed and reopened. A mod that wants its
// displays back is the one that has to spawn them again.
struct Display {
    DisplayKind kind = DisplayKind::Block;

    int id = 0;                        // given by Displays::spawn (the game's entity id in a server's world; here a number of our own)
    double x = 0.0, y = 0.0, z = 0.0;  // where it stands (the middle of its own box, as Display.position is)
    double xo = 0.0, yo = 0.0, zo = 0.0;  // where it was a tick ago, so a frame between ticks draws it where it is going
    float yaw = 0.0f, pitch = 0.0f;  // its own rotation, which the Fixed, Vertical and Horizontal billboards turn from (Display.getYRot/getXRot)

    // Display's own transformation, where it is now and where it is going: Display.InterpolationHandler eases the last update over the ticks
    // the update asked for, so a moving display slides instead of stepping.
    DisplayTransformation transform;
    DisplayTransformation from;   // the transformation the current ease started at
    int interpolationTicks = 0;   // Display's transformation_interpolation_duration (the ticks the ease runs for)
    int interpolationLeft = 0;    // the ticks of it still to come (0 when it has arrived)

    int brightness = -1;   // Display's brightness: -1 (or -2) the light where it stands, otherwise (block << 4) | sky, 0..15 each
    float viewRange = 1.0f;  // Display's view_range: 0..1 of the render distance it may be seen from

    // BlockDisplay / ItemDisplay.
    Block block = Block::Air;                                    // the block state (BlockDisplay)
    ItemStack stack;                                             // what it shows (ItemDisplay)
    ItemDisplayContext context = ItemDisplayContext::Fixed;      // and how it is held (ItemDisplay)

    // TextDisplay: the text (lines split at '\n', wrapped at lineWidth), its background, its opacity, and how it turns to the viewer.
    std::string text;
    std::uint32_t background = 0x40000000u;  // ARGB; the game's default is a quarter-opaque black
    int lineWidth = 200;                      // pixels a line is wrapped at
    int opacity = 255;                        // 0..255, multiplied into the text's and the background's alpha
    bool seeThrough = false;                  // drawn through blocks (no depth test)
    bool shadow = false;                      // the drop shadow behind every glyph
    Billboard billboard = Billboard::Fixed;
    TextAlign align = TextAlign::Center;      // where a line sits in the block of text

    // The generic entity a mod spawns (DisplayKind::Mod): a model (an item of `stack`, the block `block`, or nothing), a scale and a yaw of its
    // own, plus a per-tick callback. The callback belongs to the mod: the display list calls it once a game tick and the mod is the one that
    // moves the entity, turns it, or asks for it to be removed (by the id it was given).
    DisplayModelKind model = DisplayModelKind::None;
    float modelScale = 1.0f;
    float modelYaw = 0.0f;  // degrees about the vertical axis
    std::function<void(Display&)> onTick;
};

// The displays of the world being played (BlockDisplay, ItemDisplay and TextDisplay, and the entities a mod spawns). Ticked like the items and
// experience orbs (the interpolation's clock, a mod entity's own tick) and drawn after the terrain and before the translucent blocks, so water
// blends over a display that is in it, the way it does over a mob.
class Displays {
public:
    // Puts a display in the world; its id is assigned here. The reference is to the list's own copy, and to nothing after the next spawn.
    Display& spawn(Display display);
    [[nodiscard]] Display* find(int id);
    [[nodiscard]] const Display* find(int id) const;
    // Display.updateData: the display's payload and transformation are replaced, and the transformation eases from wherever it was drawn to the
    // new one over `display.interpolationTicks` ticks (0: it is there at once). Its kind (the entity type it stands for) and its position stay
    // where they are — a position is move()'s business — and a callback the update does not carry stays the one it had.
    bool update(int id, Display display);
    // Display.setPos / setPosRaw: where the display stands now. The interpolation between the two is the per-tick easing every entity draws
    // with (xo..x), not the game's own position-interpolation handler.
    bool move(int id, double x, double y, double z);
    bool remove(int id);
    void clear() { displays_.clear(); }
    // One game tick of every display: the interpolation's clock runs down, and a mod entity's own tick is called (it may move its display, change
    // it, or ask for it to be removed by the id it was given). Spawning a display from inside a tick is not supported: the list is being walked.
    void tick();
    [[nodiscard]] std::vector<Display>& all() { return displays_; }
    [[nodiscard]] const std::vector<Display>& all() const { return displays_; }
    // The displays of another dimension, or of a save (which keeps none: see the note on Display).
    void setDisplays(std::vector<Display> displays);
    [[nodiscard]] std::size_t size() const { return displays_.size(); }

    // The transformation to draw this frame, `partial` being how far into the tick the frame is (0..1): Display.InterpolationHandler.getPosition
    // through Display.interpolateDisplay — translation and scale lerped, both rotations slerped along the shorter way round.
    [[nodiscard]] static DisplayTransformation transformAt(const Display& display, double partial);

private:
    std::vector<Display> displays_;
    int nextId_ = 1;
};

// ---- the transformation's own maths (what the game keeps in Transformation and Quaternionf) ----
// The rotation a quaternion turns things by, as a column-major 4x4 (the layout Matrix4f has).
[[nodiscard]] Matrix4f quaternionMatrix(const Quat& q);
// Transformation.compose: translate * leftRotation * scale * rightRotation.
[[nodiscard]] Matrix4f displayMatrix(const DisplayTransformation& t);
// A translation in blocks, as a column-major 4x4.
[[nodiscard]] Matrix4f translationMatrix(double x, double y, double z);
// A scale, as a column-major 4x4.
[[nodiscard]] Matrix4f scaleMatrix(float x, float y, float z);
// Transformation.interpolate: the way from one transformation to another, `factor` (0: `a`, 1: `b`). A zero quaternion in `a` or `b` stands
// for no rotation (that is how a display that has never been given a rotation reads).
[[nodiscard]] DisplayTransformation interpolate(const DisplayTransformation& a, const DisplayTransformation& b, float factor);
// The interpolation between two rotations, along the shorter way round; `a` and `b` must be unit quaternions (normalised here anyway).
[[nodiscard]] Quat slerp(const Quat& a, const Quat& b, float factor);
// Whether a quaternion is all zeros, which is not a rotation at all (the game's data defaults to it and the renderer reads it as "none").
[[nodiscard]] inline bool quatEmpty(const Quat& q) { return q.x == 0.0f && q.y == 0.0f && q.z == 0.0f && q.w == 0.0f; }

// DisplayRenderer.calculateOrientation, the turn a display's pose gets before its transformation: Fixed turns by the display's own yaw and
// pitch; Horizontal follows the camera's pitch about the horizontal axis from the display's own yaw; Vertical follows the camera's yaw about
// the vertical axis from the display's own pitch; Center follows both (the hologram look, parallel to the screen). Angles in degrees, in the
// game's convention (yaw 0 south, pitch positive down), and the result is rotationYXZ (R_y * R_x).
[[nodiscard]] Matrix4f billboardMatrix(Billboard mode, float entityYaw, float entityPitch, float cameraYaw, float cameraPitch);

}  // namespace falcon
