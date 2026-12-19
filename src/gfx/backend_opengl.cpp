#include "falcon/gfx/gfx_backend.hpp"

#include "falcon/gfx/gl.hpp"

// The OpenGL backends: OpenGL 4.5 + 3.3 core ("OpenGL") and 3.1 core ("OpenGL 3.1"). Both are the driver's own implementation of the call table the
// renderers use (falcon/gfx/gl.hpp), so nothing is taken over here: the window's GL context is the backend, and this file only says what each one can do
// and loads the entry points. The difference between them is what the driver provides:
//   - OpenGL 4.5 (or 4.3) has glMultiDrawElementsIndirect and glVertexAttribDivisor: the world is drawn a few calls a frame. On 3.3 both are gone (they
//     are 4.3), so the world renderer draws one call per section (glDrawElementsBaseVertex is 3.2 core... and, without an ARB extension, not part of 3.1;
//     the renderer's fallback is glDrawElements with 16-bit indices and an offset, see useBaseVertex_ in world_renderer_draw.cpp).
//   - 3.1 core has no forward-compatible VAO-less drawing? It has VAOs, textures arrays (3.0), 3D textures, framebuffer objects, timer queries (3.3) -
//     queries are the one thing the F3 GPU timer needs that 3.1 lacks, so gpuTimers is false there and the timer reads 0.
#include <cstdio>
#include <string>

namespace falcon {
namespace {

GfxBackendCaps capsForImport() {
    GfxBackendCaps caps;
    caps.multiDrawIndirect = gl::multiDrawIndirectAvailable();
    caps.instancing = gl::VertexAttribDivisor != nullptr;
    caps.depthPrepass = true;   // glColorMask + depth writes, core since 1.0
    caps.offscreenTargets = true;  // framebuffer objects, 3.0 core
    caps.depthTexture = true;   // depth attachments, 3.0 core
    caps.shaderPacks = true;    // GLSL is compiled by the driver while the game runs
    caps.compute = gl::computeShadersAvailable();
    caps.gpuTimers = gl::BeginQuery != nullptr && gl::GetQueryObjectui64v != nullptr;  // 3.3 core (ARB_timer_query)
    caps.maxTextureSize = 16384;
    caps.maxVertexAttributes = 16;
    return caps;
}

bool usable(std::string* reason) {
    if (reason != nullptr) reason->clear();
    return true;  // (whether the driver has the version asked for is found when the window is created, which falls back on its own)
}

// The context the window asked for: OpenGL asks for 4.5 and falls back to 3.3; OpenGL 3.1 asks for 3.1 core and nothing else (a 3.1 driver refuses a
// forward-compatible hint, so that one is not set for it).
bool openglCompiled() { return true; }
bool opengl31Compiled() { return true; }

// (not const: their capabilities are filled in once the driver is known, see refreshOpenGlCaps)
GfxBackend kOpenGL = {
    GraphicsApi::OpenGL, "opengl", "OpenGL", false, {}, openglCompiled, usable,
    nullptr, nullptr, nullptr,   // the window's GL context is the backend
    nullptr, nullptr, nullptr,
    nullptr, nullptr, nullptr,
};

GfxBackend kOpenGL31 = {
    GraphicsApi::OpenGL31, "opengl31", "OpenGL 3.1", false, {}, opengl31Compiled, usable,
    nullptr, nullptr, nullptr,
    nullptr, nullptr, nullptr,
    nullptr, nullptr, nullptr,
};

// The rows are looked up through the registry (never from a static initialiser of this file: the game is linked with garbage collection, and with
// nothing referencing this file's initialiser it may be dropped - which it is when the functions below are the only things kept from it).
const GfxBackend* openGlRow() { return gfxBackendFor(GraphicsApi::OpenGL); }
const GfxBackend* openGl31Row() { return gfxBackendFor(GraphicsApi::OpenGL31); }

}

void registerOpenGlBackends() {
    // (exported for gfx_backend.cpp: the linker's garbage collection may drop a file's own static initialiser when nothing references it)
    registerGfxBackend(kOpenGL);
    registerGfxBackend(kOpenGL31);
}

void refreshOpenGlCaps() {
    // (the rows are mutable through a cast because they are const tables at namespace scope)
    auto* plain = const_cast<GfxBackend*>(openGlRow());
    auto* old = const_cast<GfxBackend*>(openGl31Row());
    if (plain != nullptr) plain->caps = capsForImport();
    if (old != nullptr) {
        GfxBackendCaps caps = capsForImport();
        caps.multiDrawIndirect = false;  // (4.3 entry points; a 3.1 driver has none)
        caps.instancing = false;
        caps.compute = false;
        caps.gpuTimers = false;
        caps.shaderPacks = false;  // (the pack pipeline compiles its own GLSL 330 programs with layout locations)
        old->caps = caps;
    }
}

}  // namespace falcon
