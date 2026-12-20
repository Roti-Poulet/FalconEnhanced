#include "falcon/world/display.hpp"

#include <algorithm>
#include <cmath>

namespace falcon {
namespace {
constexpr double kDegreesToRadians = 3.14159265358979323846 / 180.0;
}
namespace {

Quat normalized(const Quat& q) {
    const float length = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (!(length > 1.0e-6f)) return Quat{};  // (nothing to turn by: the identity)
    return Quat{q.x / length, q.y / length, q.z / length, q.w / length};
}

}  // namespace

const char* itemDisplayContextName(ItemDisplayContext context) {
    switch (context) {
        case ItemDisplayContext::None: return "";
        case ItemDisplayContext::ThirdPersonLeftHand: return "thirdperson_lefthand";
        case ItemDisplayContext::ThirdPersonRightHand: return "thirdperson_righthand";
        case ItemDisplayContext::FirstPersonLeftHand: return "firstperson_lefthand";
        case ItemDisplayContext::FirstPersonRightHand: return "firstperson_righthand";
        case ItemDisplayContext::Head: return "head";
        case ItemDisplayContext::Gui: return "gui";
        case ItemDisplayContext::Ground: return "ground";
        case ItemDisplayContext::Fixed: return "fixed";
    }
    return "fixed";
}

Matrix4f quaternionMatrix(const Quat& q) {
    if (quatEmpty(q)) return Matrix4f::identity();  // (the data's own default: no rotation)
    const Quat n = normalized(q);
    const float xx = n.x * n.x, yy = n.y * n.y, zz = n.z * n.z;
    const float xy = n.x * n.y, xz = n.x * n.z, yz = n.y * n.z;
    const float wx = n.w * n.x, wy = n.w * n.y, wz = n.w * n.z;
    Matrix4f m;
    m.m[0] = 1.0f - 2.0f * (yy + zz);
    m.m[1] = 2.0f * (xy + wz);
    m.m[2] = 2.0f * (xz - wy);
    m.m[4] = 2.0f * (xy - wz);
    m.m[5] = 1.0f - 2.0f * (xx + zz);
    m.m[6] = 2.0f * (yz + wx);
    m.m[8] = 2.0f * (xz + wy);
    m.m[9] = 2.0f * (yz - wx);
    m.m[10] = 1.0f - 2.0f * (xx + yy);
    m.m[15] = 1.0f;
    return m;
}

Matrix4f translationMatrix(double x, double y, double z) {
    Matrix4f m = Matrix4f::identity();
    m.m[12] = static_cast<float>(x);
    m.m[13] = static_cast<float>(y);
    m.m[14] = static_cast<float>(z);
    return m;
}

Matrix4f scaleMatrix(float x, float y, float z) {
    Matrix4f m = Matrix4f::identity();
    m.m[0] = x;
    m.m[5] = y;
    m.m[10] = z;
    return m;
}

// Display.Transformation.compose (and Display.getTransformation): the four parts in the order the data document gives them.
Matrix4f displayMatrix(const DisplayTransformation& t) {
    return translationMatrix(t.translation[0], t.translation[1], t.translation[2]) * quaternionMatrix(t.leftRotation) *
           scaleMatrix(t.scale[0], t.scale[1], t.scale[2]) * quaternionMatrix(t.rightRotation);
}

// Transformation.interpolate's rotation half (Quaternionf.slerp / Q.lerp): a quarter turn of difference is the same either way, so the nearer
// of the two always wins and a display never spins the long way round between two positions.
Quat slerp(const Quat& aIn, const Quat& bIn, float factor) {
    Quat a = quatEmpty(aIn) ? Quat{} : normalized(aIn);
    Quat b = quatEmpty(bIn) ? Quat{} : normalized(bIn);
    float dot = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (dot < 0.0f) {
        dot = -dot;
        b = Quat{-b.x, -b.y, -b.z, -b.w};
    }
    if (dot > 0.9995f) {  // (nearly the same: a straight mix reads the same and cannot divide by a vanishing sine)
        const Quat mixed{a.x + (b.x - a.x) * factor, a.y + (b.y - a.y) * factor, a.z + (b.z - a.z) * factor, a.w + (b.w - a.w) * factor};
        return normalized(mixed);
    }
    const float theta = std::acos(std::clamp(dot, -1.0f, 1.0f));
    const float sinTheta = std::sin(theta);
    const float scaleA = std::sin((1.0f - factor) * theta) / sinTheta;
    const float scaleB = std::sin(factor * theta) / sinTheta;
    return Quat{a.x * scaleA + b.x * scaleB, a.y * scaleA + b.y * scaleB, a.z * scaleA + b.z * scaleB, a.w * scaleA + b.w * scaleB};
}

DisplayTransformation interpolate(const DisplayTransformation& a, const DisplayTransformation& b, float factor) {
    const float t = std::clamp(factor, 0.0f, 1.0f);
    DisplayTransformation out;
    for (int i = 0; i < 3; ++i) {
        out.translation[static_cast<std::size_t>(i)] = a.translation[static_cast<std::size_t>(i)] +
                                                       (b.translation[static_cast<std::size_t>(i)] - a.translation[static_cast<std::size_t>(i)]) * t;
        out.scale[static_cast<std::size_t>(i)] = a.scale[static_cast<std::size_t>(i)] + (b.scale[static_cast<std::size_t>(i)] - a.scale[static_cast<std::size_t>(i)]) * t;
    }
    out.leftRotation = slerp(a.leftRotation, b.leftRotation, t);
    out.rightRotation = slerp(a.rightRotation, b.rightRotation, t);
    return out;
}

Matrix4f rotationY(float degrees) {
    const float c = static_cast<float>(std::cos(static_cast<double>(degrees) * kDegreesToRadians));
    const float s = static_cast<float>(std::sin(static_cast<double>(degrees) * kDegreesToRadians));
    Matrix4f m = Matrix4f::identity();
    m.m[0] = c;
    m.m[2] = -s;
    m.m[8] = s;
    m.m[10] = c;
    return m;
}

Matrix4f rotationX(float degrees) {
    const float c = static_cast<float>(std::cos(static_cast<double>(degrees) * kDegreesToRadians));
    const float s = static_cast<float>(std::sin(static_cast<double>(degrees) * kDegreesToRadians));
    Matrix4f m = Matrix4f::identity();
    m.m[5] = c;
    m.m[6] = s;
    m.m[9] = -s;
    m.m[10] = c;
    return m;
}

// DisplayRenderer.calculateOrientation (and its transformYRot / transformXRot helpers): the turn before a display's transformation. Rotation about
// Y then X is JOML's rotationYXZ.
Matrix4f billboardMatrix(Billboard mode, float entityYaw, float entityPitch, float cameraYaw, float cameraPitch) {
    float yawDegrees = 0.0f, pitchDegrees = 0.0f;
    switch (mode) {
        case Billboard::Fixed:  // the display's own rotation
            yawDegrees = -entityYaw;
            pitchDegrees = entityPitch;
            break;
        case Billboard::Horizontal:  // the display's yaw, the camera's pitch (transformXRot negates it)
            yawDegrees = -entityYaw;
            pitchDegrees = -cameraPitch;
            break;
        case Billboard::Vertical:  // the camera's yaw (transformYRot subtracts 180), the display's pitch
            yawDegrees = 180.0f - cameraYaw;
            pitchDegrees = entityPitch;
            break;
        case Billboard::Center:  // both: the camera's own screen plane
            yawDegrees = 180.0f - cameraYaw;
            pitchDegrees = -cameraPitch;
            break;
    }
    return rotationY(yawDegrees) * rotationX(pitchDegrees);
}

Display& Displays::spawn(Display display) {
    display.id = nextId_++;
    display.xo = display.x;
    display.yo = display.y;
    display.zo = display.z;
    if (display.interpolationTicks <= 0) display.from = display.transform;
    display.interpolationLeft = display.interpolationTicks;
    displays_.push_back(std::move(display));
    return displays_.back();
}

Display* Displays::find(int id) {
    for (Display& display : displays_) {
        if (display.id == id) return &display;
    }
    return nullptr;
}

const Display* Displays::find(int id) const {
    for (const Display& display : displays_) {
        if (display.id == id) return &display;
    }
    return nullptr;
}

// Display.updateData: the payload and the target transformation are replaced, and what is drawn now becomes the start of an ease that runs for
// the ticks the update asked for (none: it is there at once). The position stays where it is: that is move()'s business, as the game keeps the
// two packets apart.
bool Displays::update(int id, Display display) {
    Display* current = find(id);
    if (current == nullptr) return false;
    const DisplayTransformation shown = transformAt(*current, 0.0);
    const std::function<void(Display&)> onTick = std::move(current->onTick);
    const double x = current->xo, y = current->yo, z = current->zo, px = current->x, py = current->y, pz = current->z;
    display.kind = current->kind;  // (a display's kind is its entity type: an update never turns a text display into a block one)
    display.id = id;
    display.x = px;
    display.y = py;
    display.z = pz;
    display.xo = x;
    display.yo = y;
    display.zo = z;
    display.from = shown;
    display.interpolationTicks = std::max(0, display.interpolationTicks);
    display.interpolationLeft = display.interpolationTicks;
    if (display.interpolationTicks == 0) display.from = display.transform;
    if (!display.onTick) display.onTick = onTick;  // (a mod's own tick stays unless the update gives a new one)
    *current = std::move(display);
    return true;
}

bool Displays::move(int id, double x, double y, double z) {
    Display* display = find(id);
    if (display == nullptr) return false;
    display->xo = display->x;
    display->yo = display->y;
    display->zo = display->z;
    display->x = x;
    display->y = y;
    display->z = z;
    return true;
}

bool Displays::remove(int id) {
    for (auto it = displays_.begin(); it != displays_.end(); ++it) {
        if (it->id == id) {
            displays_.erase(it);
            return true;
        }
    }
    return false;
}

void Displays::tick() {
    for (Display& display : displays_) {
        if (display.interpolationLeft > 0) --display.interpolationLeft;
    }
    // A mod entity's own tick runs after the ease's clock, and it may remove its own display (asking for it by the id it was given): the list is
    // walked by id so that a removal cannot leave this loop reading a display that is gone. Spawning a display from a tick is not supported.
    std::vector<int> ticking;
    for (const Display& display : displays_) {
        if (display.onTick) ticking.push_back(display.id);
    }
    for (const int id : ticking) {
        Display* display = find(id);
        if (display == nullptr) continue;
        const std::function<void(Display&)> callback = display->onTick;  // (a copy: the display may be replaced under it)
        if (callback) callback(*display);
    }
}

void Displays::setDisplays(std::vector<Display> displays) {
    displays_ = std::move(displays);
    nextId_ = 1;
    for (const Display& display : displays_) nextId_ = std::max(nextId_, display.id + 1);
}

DisplayTransformation Displays::transformAt(const Display& display, double partial) {
    if (display.interpolationTicks <= 0 || display.interpolationLeft <= 0) return display.transform;
    const double left = static_cast<double>(display.interpolationLeft) - partial;
    const float done = static_cast<float>(1.0 - std::clamp(left / static_cast<double>(display.interpolationTicks), 0.0, 1.0));
    return interpolate(display.from, display.transform, done);
}

}  // namespace falcon
