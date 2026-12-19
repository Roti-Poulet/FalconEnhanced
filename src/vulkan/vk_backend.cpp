#include "falcon/vulkan/vulkan_backend.hpp"

#include "falcon/gfx/gfx_backend.hpp"

#include "gl_state.hpp"
#include "spirv_data.hpp"

#include <cstdio>
#include <cstring>
#include <stdexcept>

namespace falcon::vulkan {

namespace {

bool g_active = false;

void clearGlFunctions() {
#define FALCON_GLEMU_CLEAR(ret, name, args) gl::name = nullptr;
    FALCON_GL_FUNCTIONS(FALCON_GLEMU_CLEAR)
    FALCON_GL_OPTIONAL_FUNCTIONS(FALCON_GLEMU_CLEAR)
#undef FALCON_GLEMU_CLEAR
}

}  // namespace

bool compiledIn() { return true; }

bool usable(std::string* reason) {
    static bool looked = false;
    static bool ok = false;
    static std::string text;
    if (!looked) {
        looked = true;
        if (kSpirvBlobCount == 0) {
            text = "this build has no Vulkan shaders";
        } else {
            ok = probeDevice(text);
        }
    }
    if (reason != nullptr) *reason = text;
    return ok;
}

bool start(GLFWwindow* window, bool presentable, bool vsync, std::string& reason) {
    if (g_active) return true;
    if (kSpirvBlobCount == 0) {
        reason = "this build has no Vulkan shaders";
        return false;
    }
    if (!createCore(window, presentable, reason)) return false;
    try {
        resetGlState();
        // What a vertex input with no array behind it reads: (0, 0, 0, 1), as OpenGL's constant attribute does.
        GlState& s = gls();
        if (!createBuffer(16, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, true, s.zeroBuffer)) throw std::runtime_error("Vulkan: no memory for a small buffer");
        const float defaults[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        std::memcpy(s.zeroBuffer.memory.mapped, defaults, sizeof defaults);
        installGlFunctions();
        setSwapchainVsync(vsync);
        prepareFrame();
        createDummyTextures();
    } catch (const std::exception& e) {
        reason = e.what();
        g_active = true;  // (so that stop() cleans up what was made)
        stop();
        return false;
    }
    g_active = true;
    return true;
}

void stop() {
    if (!g_active) return;
    Core& c = core();
    if (c.device != VK_NULL_HANDLE) {
        endRendering();
        api::vkDeviceWaitIdle(c.device);
        destroyProgramObjects();
        destroyTextureObjects();
        destroyBufferObjects();
        destroyBackbuffer();
        destroySwapchain();
    }
    const bool validation = c.validation;
    destroyCore();
    clearGlFunctions();
    resetGlState();
    g_active = false;
    if (validation) std::fprintf(stderr, "[vulkan] validation: %d error(s)\n", core().validationErrors);
}

bool active() { return g_active; }

void present() {
    if (!g_active) return;
    endRendering();
    presentBackbuffer();
}

void setVsync(bool vsync) {
    if (g_active) setSwapchainVsync(vsync);
}

void resized() {
    if (g_active) markSwapchainDirty();
}

const std::string& deviceName() { return core().deviceName; }
const std::string& apiVersionText() { return core().versionText; }
int validationErrors() { return core().validationErrors; }

}  // namespace falcon::vulkan

// ---- and its row in the renderer-backend table (gfx/gfx_backend.hpp) -------------------------------------------------------------
namespace falcon {
namespace {

bool vulkanUsable(std::string* reason) { return vulkan::usable(reason); }
bool vulkanStart(GLFWwindow* window, bool presentable, bool vsync, std::string& reason) { return vulkan::start(window, presentable, vsync, reason); }
void vulkanStop() { vulkan::stop(); }
bool vulkanActive() { return vulkan::active(); }
void vulkanPresent() { vulkan::present(); }
void vulkanSetVsync(bool vsync) { vulkan::setVsync(vsync); }
void vulkanResized() { vulkan::resized(); }
std::string vulkanDevice() { return vulkan::deviceName(); }
std::string vulkanVersion() { return vulkan::apiVersionText(); }
int vulkanErrors() { return vulkan::validationErrors(); }

const GfxBackend kBackend = [] {
    GfxBackend b;
    b.api = GraphicsApi::Vulkan;
    b.id = "vulkan";
    b.displayName = "Vulkan";
    b.caps.multiDrawIndirect = true;  // (the emulation provides glMultiDrawElementsIndirect when the device allows a first instance per command)
    b.caps.instancing = true;
    b.caps.depthPrepass = true;
    b.caps.offscreenTargets = false;  // the emulation's framebuffers carry no depth (--record falls back to the window's size)
    b.caps.depthTexture = false;
    b.caps.shaderPacks = false;       // its programs are precompiled SPIR-V: GLSL is not compiled while the game runs
    b.caps.compute = false;
    b.caps.gpuTimers = true;
    b.caps.maxTextureSize = 16384;
    b.caps.maxVertexAttributes = 16;
    b.compiled = &vulkan::compiledIn;
    b.usable = &vulkanUsable;
    b.start = &vulkanStart;
    b.stop = &vulkanStop;
    b.active = &vulkanActive;
    b.present = &vulkanPresent;
    b.setVsync = &vulkanSetVsync;
    b.resized = &vulkanResized;
    b.deviceName = &vulkanDevice;
    b.apiVersion = &vulkanVersion;
    b.validationErrors = &vulkanErrors;
    return b;
}();

}  // namespace

void registerVulkanBackend() {
    // (exported for gfx_backend.cpp: the linker's garbage collection may drop a file's own static initialiser when nothing references it)
    registerGfxBackend(kBackend);
}
}  // namespace falcon
