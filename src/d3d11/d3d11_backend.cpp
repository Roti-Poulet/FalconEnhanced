#include "falcon/gfx/gfx_backend.hpp"

#include "d3d11_state.hpp"

namespace falcon {

namespace {

const GfxBackend kBackend = [] {
    GfxBackend b;
    b.api = GraphicsApi::Direct3D11;
    b.id = "d3d11";
    b.displayName = "Direct3D 11";
    b.windowsOnly = true;
    b.caps.multiDrawIndirect = true;  // (read from the command buffer's host copy on the CPU and issued as one DrawIndexedInstanced per command)
    b.caps.instancing = true;
    b.caps.depthPrepass = true;
    b.caps.offscreenTargets = true;
    b.caps.depthTexture = true;
    b.caps.shaderPacks = false;  // its shaders are hand-written HLSL twins: GLSL is not compiled while the game runs
    b.caps.compute = false;
    b.caps.gpuTimers = false;    // no timer queries: gl::BeginQuery and gl::GetQueryObjectui64v are null
    b.caps.maxTextureSize = 16384;
    b.caps.maxVertexAttributes = 16;
    b.compiled = [] { return true; };
    b.usable = [](std::string* reason) { return d3d11::d3d11Usable(reason); };
    b.start = [](GLFWwindow* window, bool presentable, bool vsync, std::string& reason) { return d3d11::d3d11Start(window, presentable, vsync, reason); };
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

void registerD3D11Backend() {
    // (exported for gfx_backend.cpp: the linker's garbage collection may drop a file's own static initialiser when nothing references it)
    registerGfxBackend(kBackend);
}

}  // namespace falcon
