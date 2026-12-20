// The display entities (world/display.hpp): the transformation's own maths (a quaternion's rotation, the order its four parts compose in), the
// interpolation a display eases with between two updates, the list itself (spawn, update, move, remove) and the billboard a text display faces
// the camera with.
#include "test_logic.hpp"

#include "falcon/world/display.hpp"

#include <array>
#include <cmath>

using namespace falcon;

namespace {

// Where a matrix takes a point, ignoring the fourth coordinate (everything here is affine).
std::array<float, 3> apply(const Matrix4f& m, float x, float y, float z) {
    return {m.m[0] * x + m.m[4] * y + m.m[8] * z + m.m[12], m.m[1] * x + m.m[5] * y + m.m[9] * z + m.m[13],
            m.m[2] * x + m.m[6] * y + m.m[10] * z + m.m[14]};
}

bool near(float a, float b, float tolerance = 1.0e-4f) { return std::abs(a - b) <= tolerance; }
bool near(const std::array<float, 3>& a, const std::array<float, 3>& b, float tolerance = 1.0e-4f) {
    return near(a[0], b[0], tolerance) && near(a[1], b[1], tolerance) && near(a[2], b[2], tolerance);
}

// The rotation of `degrees` about the vertical axis, as the data gives it: (0, sin(a/2), 0, cos(a/2)).
Quat aboutY(float degrees) {
    const float half = degrees * 0.5f * 3.14159265358979f / 180.0f;
    return Quat{0.0f, std::sin(half), 0.0f, std::cos(half)};
}

}  // namespace

void testDisplays() {
    // A quaternion's rotation: a quarter turn about Y takes +X to -Z (the same turn the game's Quaternionf makes, and the same as the hand
    // renderer's own rotY), and the identity leaves everything where it is.
    LCHECK(near(apply(quaternionMatrix(Quat{}), 1.0f, 2.0f, 3.0f), {1.0f, 2.0f, 3.0f}));
    LCHECK(near(apply(quaternionMatrix(aboutY(90.0f)), 1.0f, 0.0f, 0.0f), {0.0f, 0.0f, -1.0f}));
    LCHECK(near(apply(quaternionMatrix(aboutY(90.0f)), 0.0f, 0.0f, 1.0f), {1.0f, 0.0f, 0.0f}));
    LCHECK(near(apply(quaternionMatrix(aboutY(180.0f)), 1.0f, 0.0f, 0.0f), {-1.0f, 0.0f, 0.0f}));
    LCHECK(near(apply(quaternionMatrix(aboutY(360.0f)), 1.0f, 0.0f, 0.0f), {1.0f, 0.0f, 0.0f}));
    // A quaternion that is not unit length turns by the same angle (it is normalised), and the all-zero one is no rotation at all.
    LCHECK(near(apply(quaternionMatrix(Quat{0.0f, 4.0f, 0.0f, 4.0f}), 1.0f, 0.0f, 0.0f), {0.0f, 0.0f, -1.0f}));
    LCHECK(quatEmpty(Quat{0.0f, 0.0f, 0.0f, 0.0f}));

    // Transformation.compose: translate * leftRotation * scale * rightRotation. The left rotation turns the scale's own axes, the right rotation
    // turns the model inside them, and the translation is last so nothing touches it.
    DisplayTransformation t;
    t.translation = {10.0f, 20.0f, 30.0f};
    t.scale = {2.0f, 2.0f, 2.0f};
    t.leftRotation = aboutY(90.0f);
    t.rightRotation = Quat{};
    // +X is scaled to 2, then turned to -Z, then moved: (10, 20, 28).
    LCHECK(near(apply(displayMatrix(t), 1.0f, 0.0f, 0.0f), {10.0f, 20.0f, 28.0f}));
    LCHECK(near(apply(displayMatrix(t), 0.0f, 0.0f, 0.0f), {10.0f, 20.0f, 30.0f}));   // (the translation is not scaled)
    LCHECK(near(apply(displayMatrix(t), 0.0f, 1.0f, 0.0f), {10.0f, 22.0f, 30.0f}));   // (Y is untouched by a turn about Y)
    t.rightRotation = aboutY(90.0f);  // a right rotation of the same quarter turn adds to the left one: +X is now -X
    LCHECK(near(apply(displayMatrix(t), 1.0f, 0.0f, 0.0f), {8.0f, 20.0f, 30.0f}));

    // Transformation.interpolate: the ends are exactly the two transformations, the middle is the middle of each part, and a rotation between two
    // of them goes the shorter way round (from 350 degrees to 10 is a fifth of a turn forward, not most of a turn back).
    DisplayTransformation a;
    a.translation = {0.0f, 0.0f, 0.0f};
    a.scale = {1.0f, 1.0f, 1.0f};
    a.leftRotation = aboutY(350.0f);
    DisplayTransformation b;
    b.translation = {4.0f, 8.0f, 0.0f};
    b.scale = {3.0f, 3.0f, 3.0f};
    b.leftRotation = aboutY(10.0f);
    const DisplayTransformation first = interpolate(a, b, 0.0f);
    const DisplayTransformation last = interpolate(a, b, 1.0f);
    LCHECK(near(first.translation, a.translation) && near(first.scale, a.scale));
    LCHECK(near(last.translation, b.translation) && near(last.scale, b.scale));
    const DisplayTransformation middle = interpolate(a, b, 0.5f);
    LCHECK(near(middle.translation, {2.0f, 4.0f, 0.0f}));
    LCHECK(near(middle.scale, {2.0f, 2.0f, 2.0f}));
    // The half-way turn from 350 to 10 degrees is 360: +X comes back to +X.
    LCHECK(near(apply(quaternionMatrix(middle.leftRotation), 1.0f, 0.0f, 0.0f), {1.0f, 0.0f, 0.0f}));
    // (and a quarter of the way is 355, which is a little way past +X towards +Z)
    const auto quarter = apply(quaternionMatrix(interpolate(a, b, 0.25f).leftRotation), 1.0f, 0.0f, 0.0f);
    LCHECK(quarter[2] > 0.0f && quarter[2] < 0.2f);

    // DisplayRenderer.calculateOrientation: the billboard turn (rotationYXZ) by the entity's and the camera's yaw and pitch.
    // Fixed with no entity rotation is the identity.
    LCHECK(near(apply(billboardMatrix(Billboard::Fixed, 0.0f, 0.0f, 25.0f, 40.0f), 0.0f, 0.0f, 1.0f), {0.0f, 0.0f, 1.0f}));
    // Fixed turns by the entity's own yaw and pitch: yaw 90 (west) turns +Z to -X; pitch 30 tips it.
    LCHECK(near(apply(billboardMatrix(Billboard::Fixed, 90.0f, 0.0f, 0.0f, 0.0f), 0.0f, 0.0f, 1.0f), {-1.0f, 0.0f, 0.0f}));
    LCHECK(near(apply(billboardMatrix(Billboard::Fixed, 0.0f, 30.0f, 0.0f, 0.0f), 0.0f, 1.0f, 0.0f), {0.0f, 0.8660254f, 0.5f}));
    // Center is parallel to the screen: the camera's yaw and pitch (no entity rotation matters).
    LCHECK(near(apply(billboardMatrix(Billboard::Center, 33.0f, 12.0f, 0.0f, 0.0f), 0.0f, 0.0f, 1.0f), {0.0f, 0.0f, -1.0f}));
    LCHECK(near(apply(billboardMatrix(Billboard::Center, 0.0f, 0.0f, 90.0f, 0.0f), 0.0f, 0.0f, 1.0f), {1.0f, 0.0f, 0.0f}));
    LCHECK(near(apply(billboardMatrix(Billboard::Center, 0.0f, 0.0f, 0.0f, 90.0f), 0.0f, 1.0f, 0.0f), {0.0f, 0.0f, 1.0f}));
    // Vertical follows the camera's yaw only (the text stays upright); Horizontal follows its pitch from the entity's yaw.
    LCHECK(near(apply(billboardMatrix(Billboard::Vertical, 0.0f, 0.0f, 90.0f, 0.0f), 0.0f, 0.0f, 1.0f), {1.0f, 0.0f, 0.0f}));
    LCHECK(near(apply(billboardMatrix(Billboard::Vertical, 0.0f, 0.0f, 0.0f, 30.0f), 0.0f, 1.0f, 0.0f), {0.0f, 1.0f, 0.0f}));
    LCHECK(near(apply(billboardMatrix(Billboard::Horizontal, 0.0f, 0.0f, 0.0f, 30.0f), 0.0f, 0.0f, 1.0f), {0.0f, 0.5f, 0.8660254f}));
    LCHECK(near(apply(billboardMatrix(Billboard::Horizontal, 90.0f, 0.0f, 0.0f, 0.0f), 1.0f, 0.0f, 0.0f), {0.0f, 0.0f, 1.0f}));

    // ---- the list ----
    Displays displays;
    Display block;
    block.kind = DisplayKind::Block;
    block.x = 1.0;
    block.y = 2.0;
    block.z = 3.0;
    Display& spawned = displays.spawn(block);
    const int blockId = spawned.id;
    LCHECK(blockId == 1 && spawned.xo == 1.0 && spawned.yo == 2.0 && spawned.zo == 3.0);  // (it stands where it was put, and draws there)
    Display second;
    second.kind = DisplayKind::Text;
    second.text = "two";
    const int textId = displays.spawn(second).id;
    LCHECK(textId == 2 && displays.size() == 2 && displays.find(blockId) != nullptr && displays.find(99) == nullptr);

    // Display.updateData with no duration: the new transformation is there at once.
    Display updated = *displays.find(blockId);
    updated.transform.translation = {0.0f, 5.0f, 0.0f};
    updated.transform.scale = {2.0f, 2.0f, 2.0f};
    updated.interpolationTicks = 0;
    LCHECK(displays.update(blockId, updated));
    LCHECK(displays.transformAt(*displays.find(blockId), 0.0) == updated.transform);
    // ... and with a duration it eases: at the start it is still where it was drawn, half way through a tick in it is half way, and when the
    // clock has run out it is there.
    Display eased = *displays.find(blockId);
    eased.transform.translation = {0.0f, 15.0f, 0.0f};
    eased.interpolationTicks = 10;
    LCHECK(displays.update(blockId, eased));
    LCHECK(displays.transformAt(*displays.find(blockId), 0.0) == updated.transform);  // (the transformation just arrived at)
    for (int i = 0; i < 5; ++i) displays.tick();
    const DisplayTransformation half = displays.transformAt(*displays.find(blockId), 0.0);
    LCHECK(near(half.translation[1], 10.0f));
    LCHECK(near(displays.transformAt(*displays.find(blockId), 0.5).translation[1], 10.5f));  // (half a tick further on)
    for (int i = 0; i < 5; ++i) displays.tick();
    LCHECK(displays.transformAt(*displays.find(blockId), 0.0) == eased.transform);

    // The position is move()'s business and is interpolated between ticks like every other entity's.
    LCHECK(displays.move(blockId, 4.0, 5.0, 6.0));
    const Display* moved = displays.find(blockId);
    LCHECK(moved != nullptr && moved->x == 4.0 && moved->xo == 1.0 && moved->y == 5.0 && moved->yo == 2.0);
    LCHECK(!displays.move(99, 0.0, 0.0, 0.0));

    // A mod entity's own tick runs once a game tick, with the display itself.
    Display entity;
    entity.kind = DisplayKind::Mod;
    entity.model = DisplayModelKind::Item;
    entity.modelYaw = 0.0f;
    entity.onTick = [](Display& self) { self.modelYaw += 10.0f; };
    const int entityId = displays.spawn(entity).id;
    displays.tick();
    displays.tick();
    LCHECK(displays.find(entityId) != nullptr && displays.find(entityId)->modelYaw == 20.0f);

    // Removing is by id, and the ids of the rest are not touched.
    LCHECK(displays.remove(textId) && displays.find(textId) == nullptr && displays.find(entityId) != nullptr);
    LCHECK(!displays.remove(textId));
    displays.clear();
    LCHECK(displays.size() == 0);
    // A list put back (a dimension's displays) numbers its next display after the highest id of the ones it holds.
    displays.setDisplays({[] {
        Display d;
        d.id = 7;
        return d;
    }()});
    LCHECK(displays.spawn(Display{}).id == 8);
}
