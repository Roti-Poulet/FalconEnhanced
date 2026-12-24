#include "falcon/gfx/gfx_backend.hpp"

#include "gfx_backends_internal.hpp"

#include <array>
#include <stdexcept>

namespace falcon {

namespace {

// The registry. Static initialisers of the backend files fill it, so it must exist before them: a function-local static is made on first use, which an
// initialiser reaching registerGfxBackend() triggers - safe, and no order between translation units is assumed.
struct Registry {
    std::array<const GfxBackend*, kGraphicsApiCount> byApi{};
    std::array<const GfxBackend*, kGraphicsApiCount> all{};
    int count = 0;
};

Registry& registry() {
    static Registry r;
    return r;
}

const GfxBackend* active = nullptr;

}  // namespace

void registerGfxBackend(const GfxBackend& backend) {
    Registry& r = registry();
    if (r.byApi[static_cast<std::size_t>(backend.api)] != nullptr) return;  // (a row registered twice: the initialiser and the explicit call)
    if (r.count >= kGraphicsApiCount) return;
    r.byApi[static_cast<std::size_t>(backend.api)] = &backend;
    // (the table's order is the setting's order: sort on insert by the enum, which the setting screen lists in the same order)
    int at = r.count;
    while (at > 0 && r.all[static_cast<std::size_t>(at - 1)]->api > backend.api) {
        r.all[static_cast<std::size_t>(at)] = r.all[static_cast<std::size_t>(at - 1)];
        --at;
    }
    r.all[static_cast<std::size_t>(at)] = &backend;
    ++r.count;
}

void registerBuiltInGfxBackends() {
    registerOpenGlBackends();
    registerSoftwareBackend();
#ifdef FALCON_HAS_VULKAN
    registerVulkanBackend();
#endif
#ifdef FALCON_HAS_D3D11
    registerD3D11Backend();
#endif
#ifdef FALCON_HAS_D3D9
    registerD3D9Backend();
#endif
#ifdef FALCON_HAS_D3D12
    registerD3D12Backend();
#endif
}

const GfxBackend* gfxBackendFor(GraphicsApi api) {
    registerBuiltInGfxBackends();  // (once; after that the registry is complete and this costs a compare)
    Registry& r = registry();
    return r.byApi[static_cast<std::size_t>(api)];
}

const GfxBackend* const* gfxBackends(int& count) {
    Registry& r = registry();
    count = r.count;
    return r.all.data();
}

bool gfxBackendCompiled(GraphicsApi api) {
    if (const GfxBackend* b = gfxBackendFor(api); b != nullptr) return b->compiled == nullptr || b->compiled();
    // Not registered: a binary that does not link the backend (a headless test), or an API whose file is not in the build at all. The CMake options say
    // what the build has; the registered row is the authority when there is one, this is the answer when there is not.
    switch (api) {
        case GraphicsApi::OpenGL:
        case GraphicsApi::OpenGL31:
        case GraphicsApi::Software: return true;
        case GraphicsApi::Vulkan:
#ifdef FALCON_HAS_VULKAN
            return true;
#else
            return false;
#endif
        case GraphicsApi::Direct3D11:
#ifdef FALCON_HAS_D3D11
            return true;
#else
            return false;
#endif
        case GraphicsApi::Direct3D9:
#ifdef FALCON_HAS_D3D9
            return true;
#else
            return false;
#endif
        case GraphicsApi::Direct3D12:
#ifdef FALCON_HAS_D3D12
            return true;
#else
            return false;
#endif
    }
    return false;
}

bool gfxBackendUsable(GraphicsApi api, std::string* reason) {
    const GfxBackend* b = gfxBackendFor(api);
    if (b == nullptr || !gfxBackendCompiled(api)) {
        if (reason != nullptr) *reason = std::string("this build has no ") + std::string(graphicsApiId(api)) + " renderer";
        return false;
    }
    if (b->usable == nullptr) return true;
    return b->usable(reason);
}

bool gfxStart(GraphicsApi api, GLFWwindow* window, bool presentable, bool vsync, std::string& reason) {
    const GfxBackend* b = gfxBackendFor(api);
    if (b == nullptr || b->start == nullptr) {
        reason = "the backend does not take over a window (OpenGL draws through the window's own context)";
        return false;
    }
    if (!gfxBackendUsable(api, &reason)) return false;
    if (!b->start(window, presentable, vsync, reason)) return false;
    active = b;
    return true;
}

void gfxStop() {
    if (active != nullptr && active->stop != nullptr) active->stop();
    active = nullptr;
}

bool gfxActive() { return active != nullptr; }
GraphicsApi gfxActiveApi() { return active != nullptr ? active->api : GraphicsApi::OpenGL; }

void gfxSetActiveApi(GraphicsApi api) { active = gfxBackendFor(api); }

void gfxPresent() {
    if (active != nullptr && active->present != nullptr) active->present();
}
void gfxSetVsync(bool vsync) {
    if (active != nullptr && active->setVsync != nullptr) active->setVsync(vsync);
}
void gfxResized() {
    if (active != nullptr && active->resized != nullptr) active->resized();
}
std::string gfxDeviceName() { return active != nullptr && active->deviceName != nullptr ? active->deviceName() : std::string(); }
std::string gfxApiVersion() { return active != nullptr && active->apiVersion != nullptr ? active->apiVersion() : std::string(); }
int gfxValidationErrors() { return active != nullptr && active->validationErrors != nullptr ? active->validationErrors() : 0; }

const GfxBackendCaps& gfxCaps() {
    static const GfxBackendCaps none{};
    const GfxBackend* b = active != nullptr ? active : gfxBackendFor(GraphicsApi::OpenGL);
    return b != nullptr ? b->caps : none;
}

}  // namespace falcon
