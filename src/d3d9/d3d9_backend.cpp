#include "falcon/gfx/gfx_backend.hpp"

#include "d3d9_state.hpp"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>

#include <string>

namespace falcon::d3d9 {

namespace {

bool g_active = false;
GLFWwindow* g_window = nullptr;

bool compiledIn() { return true; }

// Whether Direct3D 9 and a shader compiler are on this PC: a device with shader model 3.0 (the HLSL is vs_3_0 / ps_3_0), and d3dcompiler_47.dll or _43.dll.
bool usable(std::string* reason) {
    std::string why;
    if (!compilerAvailable(&why)) {
        if (reason != nullptr) *reason = why;
        return false;
    }
    IDirect3D9* d3d = Direct3DCreate9(D3D_SDK_VERSION);
    if (d3d == nullptr) {
        if (reason != nullptr) *reason = "Direct3D 9 is not available (Direct3DCreate9 failed)";
        return false;
    }
    D3DCAPS9 caps{};
    const HRESULT hr = d3d->GetDeviceCaps(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, &caps);
    d3d->Release();
    if (FAILED(hr)) {
        if (reason != nullptr) *reason = "no Direct3D 9 device (GetDeviceCaps failed)";
        return false;
    }
    if (caps.VertexShaderVersion < D3DVS_VERSION(3, 0) || caps.PixelShaderVersion < D3DPS_VERSION(3, 0)) {
        if (reason != nullptr) *reason = "the graphics adapter has no shader model 3.0";
        return false;
    }
    if (reason != nullptr) reason->clear();
    return true;
}

bool start(GLFWwindow* window, bool presentable, bool vsync, std::string& reason) {
    if (g_active) return true;
    int width = 0, height = 0;
    glfwGetFramebufferSize(window, &width, &height);
    if (width <= 0 || height <= 0) {
        width = 1280;
        height = 720;
    }
    if (!createDevice(glfwGetWin32Window(window), width, height, presentable, vsync, reason)) return false;
    resetGlState();
    installGlFunctions();
    createDummyTextures();
    g_window = window;
    g_active = true;
    return true;
}

void stop() {
    if (!g_active) return;
    destroyDevice();
    clearGlFunctions();
    resetGlState();
    g_active = false;
    g_window = nullptr;
}

bool active() { return g_active; }

void present() {
    if (!g_active) return;
    if (g_window != nullptr) {
        int width = 0, height = 0;
        glfwGetFramebufferSize(g_window, &width, &height);
        if (width > 0 && height > 0 && (width != device().width || height != device().height)) resizeDevice(width, height);
    }
    presentDevice();
}

void setVsync(bool vsync) {
    if (g_active) setDeviceVsync(vsync);
}

void resized() {
    if (!g_active || g_window == nullptr) return;
    int width = 0, height = 0;
    glfwGetFramebufferSize(g_window, &width, &height);
    if (width > 0 && height > 0) resizeDevice(width, height);
}

const std::string& deviceName() { return device().deviceName; }
std::string apiVersionText() { return versionText(); }

}  // namespace

}  // namespace falcon::d3d9

// ---- and its row in the renderer-backend table (gfx/gfx_backend.hpp) -------------------------------------------------------------
namespace falcon {
namespace {

bool d3d9Usable(std::string* reason) { return d3d9::usable(reason); }
bool d3d9Start(GLFWwindow* window, bool presentable, bool vsync, std::string& reason) { return d3d9::start(window, presentable, vsync, reason); }
void d3d9Stop() { d3d9::stop(); }
bool d3d9Active() { return d3d9::active(); }
void d3d9Present() { d3d9::present(); }
void d3d9SetVsync(bool vsync) { d3d9::setVsync(vsync); }
void d3d9Resized() { d3d9::resized(); }
std::string d3d9Device() { return d3d9::deviceName(); }
std::string d3d9Version() { return d3d9::apiVersionText(); }

const GfxBackend kBackend = [] {
    GfxBackend b;
    b.api = GraphicsApi::Direct3D9;
    b.id = "d3d9";
    b.displayName = "Direct3D 9";
    b.windowsOnly = true;
    // One draw per section: the world renderer's OpenGL 3.1 fallback moves the vertex streams to each section's first vertex and calls glDrawElements, and the
    // sky and blur passes are the full-screen triangle; there are no instanced attributes, no multi-draw, no frame queue (fences) and no GPU timers.
    b.caps.multiDrawIndirect = false;
    b.caps.instancing = false;
    b.caps.depthPrepass = false;
    b.caps.offscreenTargets = false;  // (a framebuffer's colour texture can be drawn into - the title screen's panorama blur - but carries no depth)
    b.caps.depthTexture = false;
    b.caps.shaderPacks = false;       // its programs are HLSL twins compiled at run time: a pack's GLSL is not compiled on this backend
    b.caps.compute = false;
    b.caps.gpuTimers = false;
    b.caps.maxTextureSize = 4096;
    b.caps.maxVertexAttributes = 16;
    b.compiled = &d3d9::compiledIn;
    b.usable = &d3d9Usable;
    b.start = &d3d9Start;
    b.stop = &d3d9Stop;
    b.active = &d3d9Active;
    b.present = &d3d9Present;
    b.setVsync = &d3d9SetVsync;
    b.resized = &d3d9Resized;
    b.deviceName = &d3d9Device;
    b.apiVersion = &d3d9Version;
    b.validationErrors = nullptr;
    return b;
}();

}  // namespace

void registerD3D9Backend() {
    // (exported for gfx_backend.cpp: the linker's garbage collection may drop a file's own static initialiser when nothing references it)
    registerGfxBackend(kBackend);
}

}  // namespace falcon
