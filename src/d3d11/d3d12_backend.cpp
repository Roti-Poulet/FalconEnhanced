#include "falcon/gfx/gfx_backend.hpp"

#include "d3d11_state.hpp"

namespace falcon {

namespace {

const GfxBackend kBackend = [] {
    GfxBackend b;
    b.api = GraphicsApi::Direct3D12;
    b.id = "d3d12";
    b.displayName = "Direct3D 12";
    b.windowsOnly = true;
    b.caps.multiDrawIndirect = true;
    b.caps.instancing = true;
    b.caps.depthPrepass = true;
    b.caps.offscreenTargets = true;
    b.caps.depthTexture = true;
    b.caps.shaderPacks = false;
    b.caps.compute = false;
    b.caps.gpuTimers = false;
    b.caps.maxTextureSize = 16384;
    b.caps.maxVertexAttributes = 16;
    b.compiled = [] { return true; };
    b.usable = [](std::string* reason) { return d3d11::d3d12Usable(reason); };
    b.start = [](GLFWwindow* window, bool presentable, bool vsync, std::string& reason) { return d3d11::d3d12Start(window, presentable, vsync, reason); };
    b.stop = [] { d3d11::d3d11Stop(); };
    b.active = [] { return d3d11::d3d11Active(); };
    b.present = [] { d3d11::d3d11Present(); };
    b.setVsync = [](bool vsync) { d3d11::d3d11SetVsync(vsync); };
    b.resized = [] { d3d11::d3d11Resized(); };
    b.deviceName = [] { return d3d11::d3d11DeviceName(); };
    b.apiVersion = [] { return d3d11::d3d11ApiVersion(); };
    b.validationErrors = nullptr;
    return b;
}();

}  // namespace

void registerD3D12Backend() { registerGfxBackend(kBackend); }

}  // namespace falcon
