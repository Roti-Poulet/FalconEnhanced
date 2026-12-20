#pragma once

// The renderer backends, as data: one row per graphics API, each with what it can do and the handful of calls the window makes into it.
//
// This is the seam that makes a new graphics API one file. A backend is a translation unit under src/gfx/backend_*.cpp that fills in a GfxBackend and
// registers it (registerBackend). The window asks the registry which backend to make (gfxStart) instead of carrying an #ifdef per API, the Graphics API
// setting lists whatever is registered, and the renderers ask the backend's capabilities instead of testing driver strings:
//
//   const GfxBackend* b = gfxBackendFor(GraphicsApi::Direct3D11);
//   if (b->caps.multiDrawIndirect) { ... fast path ... } else { ... one draw per section ... }
//
// The backends themselves talk to their API. Four of them (Vulkan, D3D11, D3D9, D3D12) draw the existing renderers by implementing the OpenGL call table of
// falcon/gfx/gl.hpp on their own API - src/vulkan/gl_*.cpp is the reference for how: the renderers use a small, closed set of calls (see the count in
// docs/RENDERING.md), and gl.h's list is that set. OpenGL and OpenGL 3.1 are the driver's own implementation of the same table.

#include <string>

#include "falcon/gfx/graphics_api.hpp"

struct GLFWwindow;

namespace falcon {

// What a backend can do on the PC it is running on. The game picks its paths from these.
struct GfxBackendCaps {
    bool multiDrawIndirect = false;  // many sections in one call (the arena path: glDrawElementsBaseVertex itself is required by every path)
    bool instancing = false;         // per-instance vertex attributes (the arena's section offsets)
    bool depthPrepass = false;       // a program can write depth with colour writes off
    bool offscreenTargets = false;   // draw into a texture of its own (--record, shader packs)
    bool depthTexture = false;       // a texture carries depth (shadow maps, depth copies)
    bool shaderPacks = false;        // GLSL compiled while the game runs (Iris/OptiFine packs)
    bool compute = false;
    bool gpuTimers = true;           // GPU time for F3 and the benchmark
    int maxTextureSize = 0;
    int maxVertexAttributes = 0;
};

struct GfxBackend {
    GraphicsApi api = GraphicsApi::OpenGL;
    const char* id = "";          // the log's name: "opengl", "opengl31", "vulkan", "d3d11", "d3d9", "d3d12"
    const char* displayName = ""; // "OpenGL", "Vulkan", "Direct3D 11", "Direct3D 12", ...
    bool windowsOnly = false;
    GfxBackendCaps caps;
    // In this build? (CMake option off, another OS, a Windows-only file on Linux.)
    bool (*compiled)() = nullptr;
    // On this PC? Needs glfwInit() to have been called. `reason` (may be null) says why not, or names the device.
    bool (*usable)(std::string* reason) = nullptr;
    // Takes over drawing for a window GLFW made. The OpenGL backends leave these null: the window's own GL context is the backend.
    bool (*start)(GLFWwindow* window, bool presentable, bool vsync, std::string& reason) = nullptr;
    void (*stop)() = nullptr;
    bool (*active)() = nullptr;
    // The end of a frame. Null: swapping the window's buffers (OpenGL).
    void (*present)() = nullptr;
    void (*setVsync)(bool vsync) = nullptr;
    void (*resized)() = nullptr;
    std::string (*deviceName)() = nullptr;
    std::string (*apiVersion)() = nullptr;
    int (*validationErrors)() = nullptr;  // null when the backend has no such thing
};

// The backend of an API, or null when this build has none (an API that is offered but not compiled in).
[[nodiscard]] const GfxBackend* gfxBackendFor(GraphicsApi api);
// Every backend of this build, in the Graphics API setting's order.
[[nodiscard]] const GfxBackend* const* gfxBackends(int& count);
// A backend registers itself here (called from its own file's static initialiser). Builds whose linker drops an unreferenced initialiser call it
// explicitly once at start-up (registerBuiltInGfxBackends); registering the same row twice is harmless.
void registerGfxBackend(const GfxBackend& backend);
// Registers the backends this build links, idempotently: the window calls it before asking for one.
void registerBuiltInGfxBackends();

// ---- what the window calls ----
// Whether this build has the API's backend.
[[nodiscard]] bool gfxBackendCompiled(GraphicsApi api);
// Whether the PC can run it now (with the reason when it cannot).
[[nodiscard]] bool gfxBackendUsable(GraphicsApi api, std::string* reason);
// Hands the window's GLFW handle to the backend and lets it take over drawing. False (with `reason`): leave the window as it is (OpenGL).
[[nodiscard]] bool gfxStart(GraphicsApi api, GLFWwindow* window, bool presentable, bool vsync, std::string& reason);
void gfxStop();
[[nodiscard]] bool gfxActive();
[[nodiscard]] GraphicsApi gfxActiveApi();
void gfxPresent();
void gfxSetVsync(bool vsync);
void gfxResized();
[[nodiscard]] std::string gfxDeviceName();
[[nodiscard]] std::string gfxApiVersion();
[[nodiscard]] int gfxValidationErrors();  // 0 when the backend has none
// The window fills in what the driver really offers after it loaded the entry points (the OpenGL rows).
void refreshOpenGlCaps();
// Says which API is drawing now for an API that draws through the window's own GL context (the OpenGL backends): gfxCaps() and gfxActiveApi()
// then answer for it. gfxStop() clears it.
void gfxSetActiveApi(GraphicsApi api);

// The capabilities of the API this build is drawing with (the active backend's, else OpenGL's).
[[nodiscard]] const GfxBackendCaps& gfxCaps();

}  // namespace falcon
