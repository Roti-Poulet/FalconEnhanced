#pragma once

// The small things the parts of GameSession share (game_session*.cpp): the length of a tick, a printf into a string, a little statistics, the light a held item gives.
#include "falcon/game/fps_test.hpp"
#include "falcon/game/game_session.hpp"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <numeric>
#include <string>
#include <thread>
#include <vector>

namespace falcon {
namespace session {

inline constexpr double kReach = 5.0;
inline constexpr double kRepeatDelay = 0.25;  // holding break or place repeats this often
// Minecraft.startUseItem sets rightClickDelay to 4 ticks, so a use repeats every 4 ticks and not every 5: it is this, kRepeatDelay is the
// break's (MultiPlayerGameMode.continueDestroyBlock's destroyDelay of 5). Every `placeCooldown_` that follows a use takes this one.
inline constexpr double kPlaceDelay = 0.2;   // 4 ticks
inline constexpr int kLoadRadius = 4;         // chunks around the spawn that must be ready before play starts
inline constexpr double kLoadTimeoutSeconds = 30.0;  // the game's client wait timeout (LevelLoadTracker.CLIENT_WAIT_TIMEOUT_MS)
inline constexpr double kRemoteLoadTimeoutSeconds = 10.0;  // a server that sends no chunk for this long is not going to (its loading never waits for a world)
inline constexpr double kTickSeconds = 0.05;  // the game runs at 20 ticks a second
// After a stall the game catches up by at most this many ticks and drops the rest (Minecraft's own limit). On a server this used to be 2,
// so that a stall could never send a burst of movement packets; but the game's own client catches up the same ten, and every one of its
// ticks ends with client_tick_end, which is what the server resets its "one position a tick" count on. Dropping ticks instead made a slow
// frame a client that runs slower than the server, which a pearl or a knockback then lands wrong against.
inline constexpr int kMaxTicksPerFrame = 10;

inline std::string format(const char* pattern, ...) {
    char buffer[512];
    va_list args;
    va_start(args, pattern);
    std::vsnprintf(buffer, sizeof(buffer), pattern, args);
    va_end(args);
    return buffer;
}

// How many logical processors the PC has (hardware_concurrency() may report 0 if it cannot tell).
inline unsigned logicalCores() { return std::max(1u, std::thread::hardware_concurrency()); }
// The Highest FPS Test (falcon/game/fps_test.hpp) makes every job the game hands out use every core of the PC, where it otherwise leaves one or two free.
inline unsigned everyCore() { return std::max(2u, logicalCores()); }
// Chunk generation and meshing scale with the processor: every logical processor but two (but one on a small
// PC, a dual core included: the frame thread and the Direct3D 9 driver need a whole one) takes jobs while the game is played. The rest is left to the frame thread, the driver and whatever
// else runs; the workers are below-normal priority, so the frame thread takes its core back at once when it
// needs it. The cap only keeps a very wide PC from oversubscribing memory bandwidth.
inline unsigned workerCount() {
    const unsigned cores = logicalCores();
    if (fps_test::useAllCores()) return std::clamp(cores, 3u, 32u);
    const unsigned leave = cores >= 6 ? 2u : (cores >= 2 ? 1u : 0u);
    return std::clamp(cores - leave, 1u, 24u);
}
// ... and while the world loads (the loading screen: nothing else is going on) every processor but one,
// at below-normal priority.
inline unsigned loadWorkerCount() {
    const unsigned cores = logicalCores();
    if (fps_test::useAllCores()) return std::clamp(cores, 3u, 32u);
    return std::clamp(std::max(cores > 1 ? cores - 1 : 1u, std::min(cores, 2u)), workerCount(), 32u);
}
// ... and while LOD tiles are being made (just arrived, or flying fast): the same, until the tiles are there. One tile is shared out over those
// threads (render/lod_renderer.cpp hands each a band of its rows), so the horizon fills in at the rate of the slowest band rather than of one tile. The threads run at
// below-normal priority.
inline unsigned lodWorkerCount() {
    const unsigned cores = logicalCores();
    if (fps_test::useAllCores()) return std::clamp(cores, 3u, 32u);
    return std::clamp(cores > 1 ? cores - 1 : 1u, workerCount(), 32u);
}

// A body that glides with elytra: the body leans over as it picks up speed (in the first 10 ticks), turns toward where it
// is going when that is not where it looks, and the limbs hardly swing at speed. `flown` is how long it has glided (ticks, with the part of this one), the look is in degrees, the
// motion is per tick.
inline void poseGliding(BodyPose& pose, float flown, float lookYaw, float lookPitch, double deltaX, double deltaY, double deltaZ) {
    pose.fallFlying = true;
    pose.glideLean = std::clamp(flown * flown / 100.0f, 0.0f, 1.0f) * (-90.0f - lookPitch);
    const double yawRad = static_cast<double>(lookYaw) * 0.017453292519943295, pitchRad = static_cast<double>(lookPitch) * 0.017453292519943295;
    const double viewX = -std::sin(yawRad) * std::cos(pitchRad), viewZ = std::cos(yawRad) * std::cos(pitchRad);
    const double moving = deltaX * deltaX + deltaZ * deltaZ, looking = viewX * viewX + viewZ * viewZ;
    pose.glideTurn = 0.0f;
    if (moving > 1.0E-5 && looking > 1.0E-5) {
        const double dot = std::clamp((deltaX * viewX + deltaZ * viewZ) / std::sqrt(moving * looking), -1.0, 1.0);
        const double cross = deltaX * viewZ - deltaZ * viewX;
        pose.glideTurn = static_cast<float>((cross > 0.0 ? 1.0 : cross < 0.0 ? -1.0 : 0.0) * std::acos(dot));
    }
    double k = (deltaX * deltaX + deltaY * deltaY + deltaZ * deltaZ) / 0.2;
    k = k * k * k;
    pose.limbScale = static_cast<float>(std::max(1.0, k));
}

inline double megabytes(std::size_t bytes) { return static_cast<double>(bytes) / (1024.0 * 1024.0); }

inline float percentile(std::vector<float> values, double p) {
    if (values.empty()) return 0.0f;
    std::sort(values.begin(), values.end());
    return values[std::min(values.size() - 1, static_cast<std::size_t>(p * static_cast<double>(values.size())))];
}

inline float average(const std::vector<float>& values) {
    return values.empty() ? 0.0f : std::accumulate(values.begin(), values.end(), 0.0f) / static_cast<float>(values.size());
}

inline const char* facing(float yaw) {
    float y = std::fmod(yaw, 360.0f);
    if (y < 0) y += 360.0f;
    static constexpr const char* kNames[4] = {"south (towards +Z)", "west (towards -X)", "north (towards -Z)", "east (towards +X)"};
    return kNames[static_cast<int>((y + 45.0f) / 90.0f) % 4];
}

// The block light (0..15) an item gives off while it is held: the light of the block it places (a torch 14, a lantern 15, glowstone
// 15, a redstone torch 7, ...), 0 for everything else. A block that only glows in some states (a furnace) is judged by its default.
inline int carriedLightLevel(const ItemStack& stack) {
    if (stack.isEmpty()) return 0;
    const ItemType& type = stack.type();
    if (!type.isBlockItem()) return 0;
    const BlockRegistry& registry = blockRegistry();
    const auto& blocks = registry.blocks();
    if (static_cast<std::size_t>(type.blockIndex) >= blocks.size()) return 0;
    return registry.state(static_cast<Block>(blocks[static_cast<std::size_t>(type.blockIndex)].defaultState)).emission;
}

// A line or a paragraph of styled text (a server's name tags, tab list, scoreboard, titles and boss bars): its width, and drawing it with the colours
// and styles of its own spans, `alpha` in the top byte of every colour.
inline int styledWidth(const GuiGraphics& g, const StyledText& text) {
    int width = 0;
    for (const TextSpan& span : text) width += g.textWidth(span.text, span.bold);
    return width;
}

inline void drawStyled(GuiGraphics& g, const StyledText& text, float x, float y, std::uint32_t defaultRgb, bool shadow, std::uint32_t alpha = 0xFF000000u) {
    for (const TextSpan& span : text) {
        g.text(span.text, x, y, alpha | (span.hasColor ? span.rgb : defaultRgb), shadow, span.underlined, span.bold);
        x += static_cast<float>(g.textWidth(span.text, span.bold));
    }
}

}  // namespace session
using namespace session;
}  // namespace falcon
