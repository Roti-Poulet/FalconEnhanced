#include "d3d9_state.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace falcon::d3d9 {

namespace {

constexpr GLenum kCullFace = 0x0B44;
constexpr GLenum kDepthTest = 0x0B71;
constexpr GLenum kBlend = 0x0BE2;
constexpr GLenum kScissorTest = 0x0C11;
constexpr GLenum kColorBufferBit = 0x4000;
constexpr GLenum kDepthBufferBit = 0x0100;

void resetDeviceCaches(Device& d) {
    d.boundVS = nullptr;
    d.boundPS = nullptr;
    d.boundDecl = nullptr;
    d.boundIB = nullptr;
    d.renderTarget = nullptr;
    d.currentIsBackbuffer = true;
    d.sentVsConstants.clear();
    d.sentPsConstants.clear();
    d.streams = {};
    d.renderStateKnown = {};
    d.samplerStateKnown = {};
    d.textureKnown = {};
    d.viewportKnown = false;
    d.scissorKnown = false;
}

void acquireDepthSurface(Device& d) {
    if (d.depthSurface != nullptr) {
        d.depthSurface->Release();
        d.depthSurface = nullptr;
    }
    if (d.dev != nullptr) d.dev->GetDepthStencilSurface(&d.depthSurface);
}

bool tryReset(Device& d) {
    if (d.dev == nullptr) return false;
    const HRESULT state = d.dev->TestCooperativeLevel();
    if (state == D3DERR_DEVICELOST) return false;
    releaseDefaultResources();
    const HRESULT hr = d.dev->Reset(&d.pp);
    if (FAILED(hr)) return false;
    acquireDepthSurface(d);
    resetDeviceCaches(d);
    d.inScene = false;
    d.lost = false;
    return true;
}

void resyncDepth(Device& d) {
    // (the device's render target is 0 unless a draw bound one: the default one comes back after Reset)
    d.dev->SetRenderTarget(0, nullptr);
    d.dev->SetDepthStencilSurface(d.depthSurface);
    d.viewportKnown = d.scissorKnown = false;  // (SetRenderTarget resets both)
}

}  // namespace

Device& device() {
    static Device d;
    return d;
}

GlState& gls() {
    static GlState s;
    return s;
}

void resetGlState() { gls() = GlState{}; }

std::string versionText() { return device().versionText; }

IDirect3D9* createDirect3D9() {
    using CreateFn = decltype(&Direct3DCreate9);
    static const CreateFn create = [] {
        const HMODULE module = LoadLibraryW(L"d3d9.dll");
        return module != nullptr ? reinterpret_cast<CreateFn>(reinterpret_cast<void*>(GetProcAddress(module, "Direct3DCreate9"))) : nullptr;
    }();
    return create != nullptr ? create(D3D_SDK_VERSION) : nullptr;
}

bool checkDeviceCaps(const D3DCAPS9& caps, bool& sm2, std::string& reason) {
    // Only the pixel shader has to be the card's own: vertices can always be processed by the CPU (Intel's GMA 950 has no vertex shader hardware).
    if (caps.PixelShaderVersion < D3DPS_VERSION(2, 0)) {
        char text[128];
        std::snprintf(text, sizeof text, "the graphics adapter has no shader model 2.0 (ps %u.%u)", static_cast<unsigned>(caps.PixelShaderVersion >> 8) & 0xFFu,
                      static_cast<unsigned>(caps.PixelShaderVersion) & 0xFFu);
        reason = text;
        return false;
    }
    const char* forced = std::getenv("FALCON_D3D9_SM2");
    sm2 = (forced != nullptr && *forced == '1') || caps.PixelShaderVersion < D3DPS_VERSION(3, 0) || caps.VertexShaderVersion < D3DVS_VERSION(3, 0);
    return true;
}

bool createDevice(void* nativeWindow, int width, int height, bool presentable, bool vsync, std::string& reason) {
    (void)presentable;
    Device& d = device();
    if (d.active) return true;
    d.hwnd = static_cast<HWND>(nativeWindow);
    if (d.hwnd == nullptr) {
        reason = "Direct3D 9 needs the window's handle";
        return false;
    }
    d.d3d = createDirect3D9();
    if (d.d3d == nullptr) {
        reason = "Direct3D 9 is not available (Direct3DCreate9 failed)";
        return false;
    }
    if (FAILED(d.d3d->GetDeviceCaps(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, &d.caps))) {
        reason = "no Direct3D 9 device (GetDeviceCaps failed)";
        d.d3d->Release();
        d.d3d = nullptr;
        return false;
    }
    if (!checkDeviceCaps(d.caps, d.sm2, reason)) {
        d.d3d->Release();
        d.d3d = nullptr;
        return false;
    }
    // The CPU processes the vertices when the card lacks something the renderers use: the shader version, byte colours, a stream offset or 32-bit indices.
    const DWORD wantedVs = d.sm2 ? D3DVS_VERSION(2, 0) : D3DVS_VERSION(3, 0);
    d.softwareVertex = d.caps.VertexShaderVersion < wantedVs || (d.caps.DevCaps & D3DDEVCAPS_HWTRANSFORMANDLIGHT) == 0 ||
                       (d.caps.DeclTypes & D3DDTCAPS_UBYTE4N) == 0 || (d.caps.DevCaps2 & D3DDEVCAPS2_STREAMOFFSET) == 0 || d.caps.MaxVertexIndex <= 0xFFFFu;
    D3DADAPTER_IDENTIFIER9 id{};
    if (SUCCEEDED(d.d3d->GetAdapterIdentifier(D3DADAPTER_DEFAULT, 0, &id))) {
        d.deviceName = id.Description;
        char text[128];
        std::snprintf(text, sizeof text, "Direct3D 9 (shader model %d.0, driver %u.%u.%u.%u)", d.sm2 ? 2 : 3, static_cast<unsigned>((id.DriverVersion.QuadPart >> 48) & 0xFFFFu),
                      static_cast<unsigned>((id.DriverVersion.QuadPart >> 32) & 0xFFFFu), static_cast<unsigned>((id.DriverVersion.QuadPart >> 16) & 0xFFFFu),
                      static_cast<unsigned>(id.DriverVersion.QuadPart) & 0xFFFFu);
        d.versionText = text;
    } else {
        d.deviceName = "Direct3D 9 device";
        d.versionText = "Direct3D 9";
    }
    d.maxTextureSize = std::min<int>(std::min(d.caps.MaxTextureWidth, d.caps.MaxTextureHeight), 4096);
    d.separateAlphaBlend = (d.caps.PrimitiveMiscCaps & D3DPMISCCAPS_SEPARATEALPHABLEND) != 0;
    d.floatLightmap = SUCCEEDED(d.d3d->CheckDeviceFormat(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, D3DUSAGE_QUERY_FILTER, D3DRTYPE_TEXTURE,
                                                         D3DFMT_A16B16G16R16F)) &&
                      SUCCEEDED(d.d3d->CheckDeviceFormat(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, 0, D3DRTYPE_TEXTURE, D3DFMT_A16B16G16R16F));

    d.width = width;
    d.height = height;
    d.vsync = vsync;
    D3DPRESENT_PARAMETERS& pp = d.pp;
    std::memset(&pp, 0, sizeof pp);
    pp.BackBufferWidth = static_cast<UINT>(width);
    pp.BackBufferHeight = static_cast<UINT>(height);
    pp.BackBufferFormat = D3DFMT_A8R8G8B8;
    pp.BackBufferCount = 1;
    pp.MultiSampleType = D3DMULTISAMPLE_NONE;
    pp.MultiSampleQuality = 0;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.hDeviceWindow = d.hwnd;
    pp.Windowed = TRUE;
    pp.EnableAutoDepthStencil = TRUE;
    pp.AutoDepthStencilFormat = D3DFMT_D24S8;
    pp.Flags = 0;
    pp.FullScreen_RefreshRateInHz = 0;
    pp.PresentationInterval = vsync ? D3DPRESENT_INTERVAL_ONE : D3DPRESENT_INTERVAL_IMMEDIATE;

    // (no D3DCREATE_MULTITHREADED: only the main thread calls the device, and that flag takes a lock in every call)
    const DWORD behaviours[2] = {D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE,
                                 D3DCREATE_SOFTWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE};
    HRESULT hr = E_FAIL;
    for (const DWORD behaviour : behaviours) {
        if (d.softwareVertex && (behaviour & D3DCREATE_HARDWARE_VERTEXPROCESSING) != 0) continue;
        hr = d.d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, d.hwnd, behaviour, &pp, &d.dev);
        if (SUCCEEDED(hr)) break;
    }
    if (FAILED(hr) || d.dev == nullptr) {
        char text[128];
        std::snprintf(text, sizeof text, "CreateDevice failed (0x%08lX)", static_cast<unsigned long>(hr));
        reason = text;
        d.dev = nullptr;
        d.d3d->Release();
        d.d3d = nullptr;
        return false;
    }
    acquireDepthSurface(d);
    resetDeviceCaches(d);
    d.inScene = false;
    d.lost = false;

    // The three-vertex buffer the full-screen passes read their vertex number from, and the one vertex every absent attribute reads as (0, 0, 0, 1).
    {
        const float tri[6] = {0.0f, 0.0f, 1.0f, 0.0f, 2.0f, 0.0f};
        if (FAILED(d.dev->CreateVertexBuffer(sizeof tri, 0, 0, D3DPOOL_MANAGED, &d.fullscreenVB, nullptr))) {
            reason = "Direct3D 9: no vertex buffer for the full-screen triangle";
            destroyDevice();
            return false;
        }
        void* p = nullptr;
        if (SUCCEEDED(d.fullscreenVB->Lock(0, sizeof tri, &p, 0))) {
            std::memcpy(p, tri, sizeof tri);
            d.fullscreenVB->Unlock();
        }
        const float zero[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        if (FAILED(d.dev->CreateVertexBuffer(sizeof zero, 0, 0, D3DPOOL_MANAGED, &d.zeroVB, nullptr))) {
            reason = "Direct3D 9: no vertex buffer for the default vertex";
            destroyDevice();
            return false;
        }
        if (SUCCEEDED(d.zeroVB->Lock(0, sizeof zero, &p, 0))) {
            std::memcpy(p, zero, sizeof zero);
            d.zeroVB->Unlock();
        }
    }
    d.active = true;
    return true;
}

void destroyDevice() {
    Device& d = device();
    releaseDrawObjects();
    releaseShaderObjects();
    releaseTextureObjects();
    releaseBufferObjects();
    if (d.fullscreenVB != nullptr) {
        d.fullscreenVB->Release();
        d.fullscreenVB = nullptr;
    }
    if (d.zeroVB != nullptr) {
        d.zeroVB->Release();
        d.zeroVB = nullptr;
    }
    if (d.depthSurface != nullptr) {
        d.depthSurface->Release();
        d.depthSurface = nullptr;
    }
    if (d.dev != nullptr) {
        d.dev->Release();
        d.dev = nullptr;
    }
    if (d.d3d != nullptr) {
        d.d3d->Release();
        d.d3d = nullptr;
    }
    d.active = false;
    d.inScene = false;
    d.lost = false;
    d.hwnd = nullptr;
    resetDeviceCaches(d);
}

void installGlFunctions() {
    resetDeviceCaches(device());
#define FALCON_GLEMU_INSTALL(ret, name, args) gl::name = &glemu::name;
    FALCON_GL_FUNCTIONS(FALCON_GLEMU_INSTALL)
    FALCON_GL_OPTIONAL_FUNCTIONS(FALCON_GLEMU_INSTALL)
#undef FALCON_GLEMU_INSTALL
    // What this backend does not provide, and the renderers' fallbacks that follow from it (see the header).
    gl::DrawElementsBaseVertex = &glemu::DrawElementsBaseVertex;  // (D3D9's BaseVertexIndex: no attribute re-pointing per section or tile)
    gl::VertexAttribDivisor = nullptr;        // (one draw per section: no instanced vertex array)
    gl::MultiDrawElementsIndirect = nullptr;  // (same)
    gl::MultiDrawElementsBaseVertex = nullptr;
    gl::FenceSync = nullptr;
    gl::ClientWaitSync = nullptr;
    gl::DeleteSync = nullptr;
    gl::GetQueryObjectui64v = nullptr;  // (no timer queries: F3 and the benchmark read 0 GPU time)
    gl::DispatchCompute = nullptr;
    gl::DispatchComputeIndirect = nullptr;
    gl::MemoryBarrier = nullptr;
    gl::GetShadingRateImagePaletteNV = nullptr;
    gl::ShadingRateImageBarrierNV = nullptr;
    gl::ShadingRateImagePaletteNV = nullptr;
    gl::ShadingRateSampleOrderNV = nullptr;
    gl::ShadingRateSampleOrderCustomNV = nullptr;
    gl::contextMajor = 4;  // (what the renderers ask about: a context that does the OpenGL 4.3 drawing - the entry points above are what counts)
    gl::contextMinor = 5;
}

void clearGlFunctions() {
#define FALCON_GLEMU_CLEAR(ret, name, args) gl::name = nullptr;
    FALCON_GL_FUNCTIONS(FALCON_GLEMU_CLEAR)
    FALCON_GL_OPTIONAL_FUNCTIONS(FALCON_GLEMU_CLEAR)
#undef FALCON_GLEMU_CLEAR
}

bool ensureInScene() {
    Device& d = device();
    if (!d.active || d.dev == nullptr) return false;
    if (d.inScene) return true;
    if (d.lost) {
        if (!tryReset(d)) return false;
    }
    const HRESULT hr = d.dev->BeginScene();
    if (hr == D3DERR_DEVICELOST) {
        d.lost = true;
        return false;
    }
    if (FAILED(hr)) return false;
    d.inScene = true;
    return true;
}

void endScene() {
    Device& d = device();
    if (d.dev != nullptr && d.inScene) {
        d.dev->EndScene();
        d.inScene = false;
    }
}

void releaseDefaultResources() {
    Device& d = device();
    if (d.dev != nullptr) {
        d.dev->SetRenderTarget(0, nullptr);
        d.dev->SetDepthStencilSurface(nullptr);
        // (nothing of the default pool may stay bound across a Reset)
        for (UINT i = 0; i < kMaxAttribs; ++i) d.dev->SetStreamSource(i, nullptr, 0, 0);
        for (DWORD i = 0; i < 8; ++i) d.dev->SetTexture(i, nullptr);
    }
    resetDeviceCaches(d);
    releaseRenderTargetTextures();
    releaseDynamicBuffers();
    if (d.depthSurface != nullptr) {
        d.depthSurface->Release();
        d.depthSurface = nullptr;
    }
}

void setDeviceVsync(bool vsync) {
    Device& d = device();
    if (!d.active) return;
    d.vsync = vsync;
    d.pp.PresentationInterval = vsync ? D3DPRESENT_INTERVAL_ONE : D3DPRESENT_INTERVAL_IMMEDIATE;
    // (applied on the next Reset; Present takes its interval from the swap chain, which a windowed DISCARD device only remakes on Reset)
}

void resizeDevice(int width, int height) {
    Device& d = device();
    if (!d.active || d.dev == nullptr || width <= 0 || height <= 0) return;
    if (width == d.width && height == d.height) return;
    endScene();
    d.width = width;
    d.height = height;
    d.pp.BackBufferWidth = static_cast<UINT>(width);
    d.pp.BackBufferHeight = static_cast<UINT>(height);
    if (!tryReset(d)) {
        d.lost = true;
        return;
    }
    resyncDepth(d);
}

void presentDevice() {
    Device& d = device();
    if (!d.active || d.dev == nullptr) return;
    endScene();
    if (d.lost && !tryReset(d)) return;
    const HRESULT hr = d.dev->Present(nullptr, nullptr, nullptr, nullptr);
    if (hr == D3DERR_DEVICELOST) {
        d.lost = true;
    }
}

namespace glemu {

const GLubyte* GetString(GLenum name) {
    static std::string vendor, renderer, version;
    const Device& d = device();
    vendor = "Falcon Direct3D 9 backend";
    renderer = d.deviceName;
    version = d.versionText;
    switch (name) {
        case gl::VENDOR: return reinterpret_cast<const GLubyte*>(vendor.c_str());
        case gl::RENDERER: return reinterpret_cast<const GLubyte*>(renderer.c_str());
        case gl::VERSION: return reinterpret_cast<const GLubyte*>(version.c_str());
        default: return reinterpret_cast<const GLubyte*>("");
    }
}

GLenum GetError() { return 0; }

// The picture of the backbuffer (or the framebuffer's texture) in the order OpenGL gives it: the first row is the bottom. D3D9's surfaces are top-down and
// A8R8G8B8 is BGRA in memory, so the rows are turned over and red and blue swapped.
void ReadPixels(GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, void* pixels) {
    if (pixels == nullptr || width <= 0 || height <= 0 || format != gl::RGBA || type != gl::UNSIGNED_BYTE) return;
    Device& d = device();
    if (!d.active || d.dev == nullptr) return;
    RenderTargetInfo t;
    if (!currentRenderTarget(t)) return;
    endScene();
    IDirect3DSurface9* source = t.surface;
    IDirect3DSurface9* backbuffer = nullptr;
    if (t.backbuffer) {
        if (FAILED(d.dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &backbuffer)) || backbuffer == nullptr) return;
        source = backbuffer;
    } else if (source == nullptr) {
        return;
    }
    D3DSURFACE_DESC desc{};
    if (FAILED(source->GetDesc(&desc))) {
        if (backbuffer != nullptr) backbuffer->Release();
        return;
    }
    IDirect3DSurface9* copy = nullptr;
    if (FAILED(d.dev->CreateOffscreenPlainSurface(desc.Width, desc.Height, desc.Format, D3DPOOL_SYSTEMMEM, &copy, nullptr)) || copy == nullptr) {
        if (backbuffer != nullptr) backbuffer->Release();
        return;
    }
    if (SUCCEEDED(d.dev->GetRenderTargetData(source, copy))) {
        D3DLOCKED_RECT locked{};
        if (SUCCEEDED(copy->LockRect(&locked, nullptr, D3DLOCK_READONLY))) {
            auto* out = static_cast<unsigned char*>(pixels);
            const std::size_t stride = (static_cast<std::size_t>(width) * 4 + static_cast<std::size_t>(gls().packAlignment) - 1) /
                                       static_cast<std::size_t>(gls().packAlignment) * static_cast<std::size_t>(gls().packAlignment);
            const int sw = static_cast<int>(desc.Width), sh = static_cast<int>(desc.Height);
            for (GLsizei row = 0; row < height; ++row) {
                const int glRow = y + row;  // from the bottom
                if (glRow < 0 || glRow >= sh) continue;
                const int srcRow = sh - 1 - glRow;
                const auto* in = static_cast<const unsigned char*>(locked.pBits) + static_cast<std::size_t>(srcRow) * static_cast<std::size_t>(locked.Pitch);
                unsigned char* dst = out + static_cast<std::size_t>(row) * stride;
                for (GLsizei col = 0; col < width; ++col) {
                    const int sx = x + col;
                    if (sx < 0 || sx >= sw) continue;
                    dst[col * 4 + 0] = in[sx * 4 + 2];
                    dst[col * 4 + 1] = in[sx * 4 + 1];
                    dst[col * 4 + 2] = in[sx * 4 + 0];
                    dst[col * 4 + 3] = in[sx * 4 + 3];
                }
            }
            copy->UnlockRect();
        }
    }
    copy->Release();
    if (backbuffer != nullptr) backbuffer->Release();
}

void GenQueries(GLsizei n, GLuint* ids) {
    auto& all = gls().queries;
    for (GLsizei i = 0; i < n; ++i) {
        all.emplace_back();
        all.back().exists = true;
        ids[i] = static_cast<GLuint>(all.size() - 1);
    }
}

void DeleteQueries(GLsizei n, const GLuint* ids) {
    auto& all = gls().queries;
    for (GLsizei i = 0; i < n; ++i) {
        if (ids[i] != 0 && ids[i] < all.size()) all[ids[i]].exists = false;
    }
}

void BeginQuery(GLenum, GLuint) {}
void EndQuery(GLenum) {}

void GetQueryObjectiv(GLuint id, GLenum name, GLint* out) {
    if (out == nullptr || id == 0 || id >= gls().queries.size()) return;
    if (name == gl::QUERY_RESULT_AVAILABLE) *out = 1;
    else if (name == gl::QUERY_RESULT) *out = 0;
}

// (bound to null by installGlFunctions)
void GetQueryObjectui64v(GLuint, GLenum, GLuint64*) {}

void Viewport(GLint x, GLint y, GLsizei w, GLsizei h) {
    GlState& s = gls();
    s.viewport[0] = x;
    s.viewport[1] = y;
    s.viewport[2] = w;
    s.viewport[3] = h;
    s.viewportSet = true;
}

void Scissor(GLint x, GLint y, GLsizei w, GLsizei h) {
    GlState& s = gls();
    s.scissor[0] = x;
    s.scissor[1] = y;
    s.scissor[2] = w;
    s.scissor[3] = h;
}

void Enable(GLenum cap) {
    GlState& s = gls();
    switch (cap) {
        case kDepthTest: s.depthTest = true; break;
        case kCullFace: s.cullFace = true; break;
        case kBlend: s.blend = true; break;
        case kScissorTest: s.scissorTest = true; break;
        default: break;
    }
}

void Disable(GLenum cap) {
    GlState& s = gls();
    switch (cap) {
        case kDepthTest: s.depthTest = false; break;
        case kCullFace: s.cullFace = false; break;
        case kBlend: s.blend = false; break;
        case kScissorTest: s.scissorTest = false; break;
        default: break;
    }
}

void Enablei(GLenum, GLuint) {}
void Disablei(GLenum, GLuint) {}

void BlendFuncSeparate(GLenum srcRgb, GLenum dstRgb, GLenum srcAlpha, GLenum dstAlpha) {
    GlState& s = gls();
    s.blendSrcRgb = srcRgb;
    s.blendDstRgb = dstRgb;
    s.blendSrcAlpha = srcAlpha;
    s.blendDstAlpha = dstAlpha;
}

void DepthFunc(GLenum func) { gls().depthFunc = func; }
void DepthMask(GLboolean flag) { gls().depthMask = flag != 0; }
void DepthRange(double, double) {}
void CullFace(GLenum mode) { gls().cullMode = mode; }
void FrontFace(GLenum mode) { gls().frontFace = mode; }

void ClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a) {
    GlState& s = gls();
    s.clearColor[0] = r;
    s.clearColor[1] = g;
    s.clearColor[2] = b;
    s.clearColor[3] = a;
}

void Clear(GLbitfield mask) {
    Device& d = device();
    if (!d.active || d.dev == nullptr) return;
    RenderTargetInfo t;
    if (!currentRenderTarget(t)) return;
    if (!t.backbuffer && t.surface == nullptr) return;
    const bool color = (mask & kColorBufferBit) != 0;
    const bool depth = (mask & kDepthBufferBit) != 0 && t.backbuffer;  // (a framebuffer texture carries no depth)
    if (!color && !depth) return;
    bindRenderTarget(t, t.backbuffer);
    if (!ensureInScene()) return;
    GlState& s = gls();
    D3DCOLOR colorValue = D3DCOLOR_ARGB(static_cast<int>(s.clearColor[3] * 255.0f + 0.5f), static_cast<int>(s.clearColor[0] * 255.0f + 0.5f),
                                        static_cast<int>(s.clearColor[1] * 255.0f + 0.5f), static_cast<int>(s.clearColor[2] * 255.0f + 0.5f));
    DWORD flags = 0;
    if (color) flags |= D3DCLEAR_TARGET;
    if (depth) flags |= D3DCLEAR_ZBUFFER;
    // glClear is cut by the scissor rectangle when the scissor test is on.
    if (s.scissorTest) {
        const int sx = std::clamp<int>(s.scissor[0], 0, t.width);
        const int sw = std::clamp<int>(s.scissor[2], 0, t.width - sx);
        const int sh_ = std::clamp<int>(s.scissor[3], 0, t.height);
        const int sy = std::clamp<int>(t.height - s.scissor[1] - sh_, 0, t.height - sh_);
        RECT rect{sx, sy, sx + sw, sy + sh_};
        setScissorRect(d, rect);
        setRenderState(d, D3DRS_SCISSORTESTENABLE, TRUE);
    } else {
        setRenderState(d, D3DRS_SCISSORTESTENABLE, FALSE);
    }
    d.dev->Clear(0, nullptr, flags, colorValue, 1.0f, 0);
}

void GenFramebuffers(GLsizei n, GLuint* ids) {
    auto& all = gls().framebuffers;
    for (GLsizei i = 0; i < n; ++i) {
        all.emplace_back();
        all.back().exists = true;
        ids[i] = static_cast<GLuint>(all.size() - 1);
    }
}

void DeleteFramebuffers(GLsizei n, const GLuint* ids) {
    GlState& s = gls();
    for (GLsizei i = 0; i < n; ++i) {
        if (ids[i] != 0 && ids[i] < s.framebuffers.size()) s.framebuffers[ids[i]] = GlFramebuffer{};
        if (s.framebuffer == ids[i]) s.framebuffer = 0;
    }
}

void BindFramebuffer(GLenum, GLuint id) {
    GlState& s = gls();
    if (id != 0 && (id >= s.framebuffers.size() || !s.framebuffers[id].exists)) return;
    s.framebuffer = id;
}

void FramebufferTexture2D(GLenum, GLenum attachment, GLenum, GLuint texture, GLint) {
    GlState& s = gls();
    if (s.framebuffer == 0 || attachment != gl::COLOR_ATTACHMENT0) return;
    s.framebuffers[s.framebuffer].colorTexture = texture;
    if (GlTexture* t = texturePtr(texture)) {
        t->attachable = true;
        (void)ensureTexture(*t);
    }
}

void BlitFramebuffer(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum) {}

GLenum CheckFramebufferStatus(GLenum) {
    GlState& s = gls();
    if (s.framebuffer == 0) return gl::FRAMEBUFFER_COMPLETE;
    if (s.framebuffer >= s.framebuffers.size() || !s.framebuffers[s.framebuffer].exists) return 0x8CD6;  // FRAMEBUFFER_INCOMPLETE_ATTACHMENT
    RenderTargetInfo t;
    return currentRenderTarget(t) && !t.backbuffer && t.surface != nullptr ? gl::FRAMEBUFFER_COMPLETE : 0x8CD6;
}

void DrawBuffers(GLsizei, const GLenum*) {}

void BindBufferBase(GLenum, GLuint, GLuint) {}

// ---- the newer entry points of gl.hpp: present so the table can be filled, left null in gl:: where the renderers must not call them ----

void MultiDrawElementsIndirect(GLenum, GLenum, const void*, GLsizei, GLsizei) {}
void DispatchComputeIndirect(GLintptr) {}
void GetShadingRateImagePaletteNV(GLuint, GLenum*, GLuint*) {}
void ShadingRateImageBarrierNV(GLboolean) {}
void ShadingRateImagePaletteNV(GLuint, GLsizei, const GLenum*) {}
void ShadingRateSampleOrderNV(GLenum, GLuint, GLuint) {}
void ShadingRateSampleOrderCustomNV(GLenum, GLuint, const GLuint*) {}
void MultiDrawElementsBaseVertex(GLenum, const GLsizei*, GLenum, const void* const*, GLsizei, const GLint*) {}
void VertexAttribDivisor(GLuint, GLuint) {}

GLsync FenceSync(GLenum, GLbitfield) { return nullptr; }
GLenum ClientWaitSync(GLsync, GLbitfield, GLuint64) { return 0; }
void DeleteSync(GLsync) {}
void DispatchCompute(GLuint, GLuint, GLuint) {}
void MemoryBarrier(GLbitfield) {}

}  // namespace glemu

}  // namespace falcon::d3d9
