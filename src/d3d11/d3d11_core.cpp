#include "d3d11_state.hpp"

#include "falcon/gfx/gfx_backend.hpp"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#ifdef _WIN32
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>

namespace falcon::d3d11 {

// ---- the device, the window-sized back buffer and the swapchain ---------------------------------------------------------------------------------------------

namespace {

struct DeviceState {
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    GLFWwindow* window = nullptr;
    bool active = false;
    bool presentable = false;
    bool vsync = true;
    bool d3d12 = false;
    std::string description;
    std::string versionText;
};

DeviceState g_d;

// Every Direct3D entry point is looked up at run time, not linked: Windows 7 and 8.1 have d3d11.dll without D3D11On12CreateDevice
// and no d3d12.dll at all, and a static import of either stops the executable from starting before it can pick OpenGL or Direct3D 9.
struct Direct3DEntryPoints {
    using CreateD3D11 = HRESULT(WINAPI*)(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT, UINT, ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
    using CreateD3D12 = HRESULT(WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);
    using CreateD3D11On12 = HRESULT(WINAPI*)(IUnknown*, UINT, const D3D_FEATURE_LEVEL*, UINT, IUnknown* const*, UINT, UINT, ID3D11Device**, ID3D11DeviceContext**, D3D_FEATURE_LEVEL*);
    using CreateDxgiFactory1 = HRESULT(WINAPI*)(REFIID, void**);
    CreateD3D11 create11 = nullptr;
    CreateD3D11On12 createOn12 = nullptr;
    CreateDxgiFactory1 createDxgiFactory1 = nullptr;
};

const Direct3DEntryPoints& d3dEntryPoints() {
    static const Direct3DEntryPoints entry = [] {
        Direct3DEntryPoints e;
        const auto load = [](const char* dll) { return static_cast<void*>(LoadLibraryA(dll)); };
        const auto proc = [](void* module, const char* name) -> void* {
            return module != nullptr ? reinterpret_cast<void*>(reinterpret_cast<std::uintptr_t>(GetProcAddress(static_cast<HMODULE>(module), name))) : nullptr;
        };
        const void* dxgi = load("dxgi.dll");
        e.createDxgiFactory1 = reinterpret_cast<Direct3DEntryPoints::CreateDxgiFactory1>(proc(const_cast<void*>(dxgi), "CreateDXGIFactory1"));
        const void* d11 = load("d3d11.dll");
        e.create11 = reinterpret_cast<Direct3DEntryPoints::CreateD3D11>(proc(const_cast<void*>(d11), "D3D11CreateDevice"));
        e.createOn12 = reinterpret_cast<Direct3DEntryPoints::CreateD3D11On12>(proc(const_cast<void*>(d11), "D3D11On12CreateDevice"));
        return e;
    }();
    return entry;
}

// (apart from the others: d3d12.dll is loaded only when Direct3D 12 is asked for)
Direct3DEntryPoints::CreateD3D12 d3d12CreateDevice() {
    static const Direct3DEntryPoints::CreateD3D12 create = [] {
        const HMODULE module = LoadLibraryA("d3d12.dll");
        return module != nullptr ? reinterpret_cast<Direct3DEntryPoints::CreateD3D12>(reinterpret_cast<std::uintptr_t>(GetProcAddress(module, "D3D12CreateDevice"))) : nullptr;
    }();
    return create;
}

// The Direct3D 12 objects a device made through D3D11On12 keeps alive: D3D11On12 draws on a command queue of a Direct3D 12 device, and the
// swapchain is that queue's (not the D3D11 device's, which cannot make a flip-model swapchain).
struct D3D12State {
    ID3D12Device* device = nullptr;
    ID3D12CommandQueue* queue = nullptr;
    ID3D11On12Device* on12 = nullptr;
};
D3D12State g_d12;

struct Backbuffer {
    ID3D11Texture2D* color = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    ID3D11Texture2D* depth = nullptr;
    ID3D11DepthStencilView* dsv = nullptr;
    int width = 0;
    int height = 0;
};
Backbuffer g_backbuffer;

struct SwapchainState {
    IDXGISwapChain* swap = nullptr;
    IDXGISwapChain3* swap3 = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    // (a Direct3D 12 swapchain has one buffer per flip-model frame; each is wrapped into the D3D11 device as its turn comes)
    struct D3D12Buffer {
        ID3D12Resource* resource = nullptr;
        ID3D11Texture2D* wrapped = nullptr;
        ID3D11RenderTargetView* rtv = nullptr;
    };
    D3D12Buffer buffers[2];
    UINT bufferCount = 0;
    int width = 0;
    int height = 0;
    bool dirty = true;
};
SwapchainState g_swap;

// The full-window blit (back buffer to swapchain, and the scissored clear).
ID3D11VertexShader* g_fullVs = nullptr;
ID3D11PixelShader* g_blitPs = nullptr;
ID3D11PixelShader* g_clearPs = nullptr;
ID3D11SamplerState* g_blitSampler = nullptr;
ID3D11Buffer* g_clearCb = nullptr;
ID3D11RasterizerState* g_blitRs = nullptr;
ID3D11DepthStencilState* g_blitDs = nullptr;
ID3D11DepthStencilState* g_clearDepthDs = nullptr;
ID3D11BlendState* g_blitBs = nullptr;
ID3D11BlendState* g_clearColorBs = nullptr;
ID3D11BlendState* g_clearDepthBs = nullptr;

std::string wideToUtf8(const wchar_t* wide) {
    std::string out;
    if (wide == nullptr) return out;
    for (const wchar_t* p = wide; *p != L'\0'; ++p) {
        const unsigned int c = static_cast<unsigned int>(*p);
        if (c < 0x80) out.push_back(static_cast<char>(c));
        else if (c < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (c >> 6)));
            out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xE0 | (c >> 12)));
            out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
        }
    }
    return out;
}

void framebufferSize(int& w, int& h) {
    w = 0;
    h = 0;
    if (g_d.window != nullptr) glfwGetFramebufferSize(g_d.window, &w, &h);
}

void releaseSwapBuffers() {
    if (g_d.d3d12) {
        for (UINT i = 0; i < g_swap.bufferCount; ++i) {
            releaseObj(g_swap.buffers[i].rtv);
            releaseObj(g_swap.buffers[i].wrapped);
            releaseObj(g_swap.buffers[i].resource);
        }
        g_swap.bufferCount = 0;
        g_swap.rtv = nullptr;  // (points into buffers[] while a frame is being presented)
    } else {
        releaseObj(g_swap.rtv);
    }
}

void destroySwapchainObjects() {
    releaseSwapBuffers();
    releaseObj(g_swap.swap3);
    releaseObj(g_swap.swap);
    g_swap.width = 0;
    g_swap.height = 0;
    g_swap.dirty = true;
}

bool createD3D12SwapBuffers() {
    g_swap.bufferCount = 2;
    for (UINT i = 0; i < g_swap.bufferCount; ++i) {
        SwapchainState::D3D12Buffer& b = g_swap.buffers[i];
        if (FAILED(g_swap.swap->GetBuffer(i, IID_ID3D12Resource, reinterpret_cast<void**>(&b.resource))) || b.resource == nullptr) return false;
        D3D11_RESOURCE_FLAGS flags = {};
        flags.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(g_d12.on12->CreateWrappedResource(b.resource, &flags, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT, IID_ID3D11Texture2D,
                                                     reinterpret_cast<void**>(&b.wrapped))) ||
            b.wrapped == nullptr) {
            return false;
        }
        if (FAILED(g_d.device->CreateRenderTargetView(b.wrapped, nullptr, &b.rtv)) || b.rtv == nullptr) return false;
    }
    return true;
}

bool createD3D12Swapchain(HWND hwnd, int width, int height) {
    const LUID luid = g_d12.device->GetAdapterLuid();
    IDXGIFactory4* factory4 = nullptr;
    const Direct3DEntryPoints& entryPoints = d3dEntryPoints();
    if (entryPoints.createDxgiFactory1 == nullptr || FAILED(entryPoints.createDxgiFactory1(IID_IDXGIFactory4, reinterpret_cast<void**>(&factory4))) || factory4 == nullptr) return false;
    IDXGIFactory2* factory2 = nullptr;
    for (UINT i = 0;; ++i) {
        IDXGIAdapter1* adapter = nullptr;
        if (FAILED(factory4->EnumAdapters1(i, &adapter))) break;
        DXGI_ADAPTER_DESC1 desc = {};
        const bool match = SUCCEEDED(adapter->GetDesc1(&desc)) && desc.AdapterLuid.LowPart == luid.LowPart && desc.AdapterLuid.HighPart == luid.HighPart;
        if (match) adapter->GetParent(IID_IDXGIFactory2, reinterpret_cast<void**>(&factory2));
        adapter->Release();
        if (factory2 != nullptr) break;
    }
    factory4->Release();
    if (factory2 == nullptr) return false;

    DXGI_SWAP_CHAIN_DESC1 desc = {};
    desc.Width = static_cast<UINT>(width);
    desc.Height = static_cast<UINT>(height);
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;
    IDXGISwapChain1* chain1 = nullptr;
    const HRESULT hr = factory2->CreateSwapChainForHwnd(g_d12.queue, hwnd, &desc, nullptr, nullptr, &chain1);
    factory2->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    factory2->Release();
    if (FAILED(hr) || chain1 == nullptr) return false;

    IDXGISwapChain3* chain3 = nullptr;
    if (FAILED(chain1->QueryInterface(IID_IDXGISwapChain3, reinterpret_cast<void**>(&chain3))) || chain3 == nullptr) {
        chain1->Release();
        return false;
    }
    g_swap.swap = chain1;
    g_swap.swap3 = chain3;
    if (!createD3D12SwapBuffers()) {
        destroySwapchainObjects();
        return false;
    }
    g_swap.width = width;
    g_swap.height = height;
    g_swap.dirty = false;
    return true;
}

bool ensureSwapchain(int width, int height) {
    if (g_swap.swap != nullptr && !g_swap.dirty && g_swap.width == width && g_swap.height == height) return true;
    if (width <= 0 || height <= 0) return false;
    if (!g_d.presentable) return false;
    if (g_d.window == nullptr) return false;
    HWND hwnd = glfwGetWin32Window(g_d.window);
    if (hwnd == nullptr) return false;

    if (g_d.d3d12) {
        if (g_swap.swap != nullptr) {
            // (the bound back buffer has to be let go before a flip-model swapchain can resize)
            if (g_d.context != nullptr) {
                g_d.context->OMSetRenderTargets(0, nullptr, nullptr);
                g_d.context->Flush();
            }
            releaseSwapBuffers();
            const HRESULT hr = g_swap.swap->ResizeBuffers(0, static_cast<UINT>(width), static_cast<UINT>(height), DXGI_FORMAT_UNKNOWN, 0);
            if (FAILED(hr)) return false;
            if (!createD3D12SwapBuffers()) return false;
            g_swap.width = width;
            g_swap.height = height;
            g_swap.dirty = false;
            return true;
        }
        return createD3D12Swapchain(hwnd, width, height);
    }

    if (g_swap.swap != nullptr) {
        releaseObj(g_swap.rtv);
        const HRESULT hr = g_swap.swap->ResizeBuffers(0, static_cast<UINT>(width), static_cast<UINT>(height), DXGI_FORMAT_UNKNOWN, 0);
        if (FAILED(hr)) return false;
        g_swap.width = width;
        g_swap.height = height;
        g_swap.dirty = false;
        ID3D11Texture2D* back = nullptr;
        if (FAILED(g_swap.swap->GetBuffer(0, IID_ID3D11Texture2D, reinterpret_cast<void**>(&back))) || back == nullptr) return false;
        const HRESULT rv = g_d.device->CreateRenderTargetView(back, nullptr, &g_swap.rtv);
        back->Release();
        return SUCCEEDED(rv);
    }
    IDXGIDevice* dxgiDevice = nullptr;
    if (FAILED(g_d.device->QueryInterface(IID_IDXGIDevice, reinterpret_cast<void**>(&dxgiDevice))) || dxgiDevice == nullptr) return false;
    IDXGIAdapter* adapter = nullptr;
    IDXGIFactory* factory = nullptr;
    bool ok = false;
    if (SUCCEEDED(dxgiDevice->GetAdapter(&adapter)) && adapter != nullptr) {
        if (SUCCEEDED(adapter->GetParent(IID_IDXGIFactory, reinterpret_cast<void**>(&factory))) && factory != nullptr) {
            DXGI_SWAP_CHAIN_DESC desc = {};
            desc.BufferCount = 2;
            desc.BufferDesc.Width = static_cast<UINT>(width);
            desc.BufferDesc.Height = static_cast<UINT>(height);
            desc.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            desc.BufferDesc.RefreshRate.Numerator = 0;
            desc.BufferDesc.RefreshRate.Denominator = 1;
            desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            desc.OutputWindow = hwnd;
            desc.SampleDesc.Count = 1;
            desc.Windowed = TRUE;
            desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
            IDXGISwapChain* chain = nullptr;
            if (SUCCEEDED(factory->CreateSwapChain(g_d.device, &desc, &chain)) && chain != nullptr) {
                factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
                ID3D11Texture2D* back = nullptr;
                if (SUCCEEDED(chain->GetBuffer(0, IID_ID3D11Texture2D, reinterpret_cast<void**>(&back))) && back != nullptr) {
                    const HRESULT rv = g_d.device->CreateRenderTargetView(back, nullptr, &g_swap.rtv);
                    back->Release();
                    if (SUCCEEDED(rv)) {
                        g_swap.swap = chain;
                        g_swap.width = width;
                        g_swap.height = height;
                        g_swap.dirty = false;
                        ok = true;
                    }
                }
                if (!ok) chain->Release();
            }
            factory->Release();
        }
        adapter->Release();
    }
    dxgiDevice->Release();
    return ok;
}

void releaseBackbufferObjects() {
    if (g_d.context != nullptr) {
        ID3D11RenderTargetView* none = nullptr;
        g_d.context->OMSetRenderTargets(1, &none, nullptr);
        ID3D11ShaderResourceView* noSrv = nullptr;
        g_d.context->PSSetShaderResources(0, 1, &noSrv);
    }
    releaseObj(g_backbuffer.rtv);
    releaseObj(g_backbuffer.srv);
    releaseObj(g_backbuffer.color);
    releaseObj(g_backbuffer.dsv);
    releaseObj(g_backbuffer.depth);
    g_backbuffer.width = 0;
    g_backbuffer.height = 0;
}

void createBackbuffer(int width, int height) {
    D3D11_TEXTURE2D_DESC cd = {};
    cd.Width = static_cast<UINT>(width);
    cd.Height = static_cast<UINT>(height);
    cd.MipLevels = 1;
    cd.ArraySize = 1;
    cd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    cd.SampleDesc.Count = 1;
    cd.Usage = D3D11_USAGE_DEFAULT;
    cd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(g_d.device->CreateTexture2D(&cd, nullptr, &g_backbuffer.color))) throw std::runtime_error("Direct3D 11: no memory for the window's picture");
    if (FAILED(g_d.device->CreateRenderTargetView(g_backbuffer.color, nullptr, &g_backbuffer.rtv))) throw std::runtime_error("Direct3D 11: no render target view for the window's picture");
    if (FAILED(g_d.device->CreateShaderResourceView(g_backbuffer.color, nullptr, &g_backbuffer.srv))) throw std::runtime_error("Direct3D 11: no shader view for the window's picture");

    D3D11_TEXTURE2D_DESC dd = {};
    dd.Width = static_cast<UINT>(width);
    dd.Height = static_cast<UINT>(height);
    dd.MipLevels = 1;
    dd.ArraySize = 1;
    dd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    dd.SampleDesc.Count = 1;
    dd.Usage = D3D11_USAGE_DEFAULT;
    dd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    if (FAILED(g_d.device->CreateTexture2D(&dd, nullptr, &g_backbuffer.depth))) throw std::runtime_error("Direct3D 11: no memory for the window's depth buffer");
    if (FAILED(g_d.device->CreateDepthStencilView(g_backbuffer.depth, nullptr, &g_backbuffer.dsv))) throw std::runtime_error("Direct3D 11: no depth view for the window's depth buffer");
    g_backbuffer.width = width;
    g_backbuffer.height = height;
}

ID3D11BlendState* makeBlendState(bool blendEnabled, bool colorWrite) {
    D3D11_BLEND_DESC desc = {};
    desc.RenderTarget[0].BlendEnable = blendEnabled ? TRUE : FALSE;
    desc.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    desc.RenderTarget[0].DestBlend = D3D11_BLEND_ZERO;
    desc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    desc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    desc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
    desc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    desc.RenderTarget[0].RenderTargetWriteMask = colorWrite ? D3D11_COLOR_WRITE_ENABLE_ALL : 0;
    ID3D11BlendState* state = nullptr;
    if (FAILED(g_d.device->CreateBlendState(&desc, &state))) return nullptr;
    return state;
}

}  // namespace

ID3D11Device* device() { return g_d.device; }
ID3D11DeviceContext* ctx() { return g_d.context; }
bool deviceActive() { return g_d.active; }
const std::string& deviceDescription() { return g_d.description; }
std::string apiVersionText() { return g_d.versionText; }

GlState& gls() {
    static GlState state;
    return state;
}

void resetGlState() { gls() = GlState{}; }

void installGlFunctions() {
#define FALCON_GLEMU_INSTALL(ret, name, args) gl::name = &glemu::name;
    FALCON_GL_FUNCTIONS(FALCON_GLEMU_INSTALL)
    FALCON_GL_OPTIONAL_FUNCTIONS(FALCON_GLEMU_INSTALL)
#undef FALCON_GLEMU_INSTALL
    // No fences and no timer queries: the frame queue then skips its fence and the world renderer its GPU timing (it checks for null first).
    gl::FenceSync = nullptr;
    gl::ClientWaitSync = nullptr;
    gl::DeleteSync = nullptr;
    gl::BeginQuery = nullptr;
    gl::EndQuery = nullptr;
    gl::GetQueryObjectiv = nullptr;
    gl::GetQueryObjectui64v = nullptr;
    gl::contextMajor = 4;  // (what the renderers ask about: a context that has multi-draw and instancing)
    gl::contextMinor = 5;
}

bool ensureBackbuffer() {
    if (g_d.device == nullptr) return false;
    int w = 0, h = 0;
    framebufferSize(w, h);
    if (w <= 0 || h <= 0) {
        if (g_backbuffer.color != nullptr) return true;
        w = std::max(w, 1);
        h = std::max(h, 1);
    }
    if (g_backbuffer.color != nullptr && g_backbuffer.width == w && g_backbuffer.height == h) return true;
    releaseBackbufferObjects();
    createBackbuffer(w, h);
    return true;
}

void destroyTargetResources() {
    releaseBackbufferObjects();
    destroySwapchainObjects();
}

bool currentTarget(Target& out) {
    GlState& s = gls();
    out = Target{};
    if (s.framebuffer == 0) {
        if (!ensureBackbuffer()) return false;
        out.isBackbuffer = true;
        out.color = g_backbuffer.color;
        out.rtv = g_backbuffer.rtv;
        out.dsv = g_backbuffer.dsv;
        out.colorFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
        out.width = g_backbuffer.width;
        out.height = g_backbuffer.height;
        out.hasDepth = g_backbuffer.dsv != nullptr;
        return true;
    }
    if (s.framebuffer >= s.framebuffers.size() || !s.framebuffers[s.framebuffer].exists) return false;
    GlTexture* t = texturePtr(s.framebuffers[s.framebuffer].colorTexture);
    if (t == nullptr || !ensureTextureImage(*t) || t->texture == nullptr) return false;
    if (t->rtv == nullptr) {
        if (FAILED(g_d.device->CreateRenderTargetView(t->texture, nullptr, &t->rtv))) return false;
    }
    out.isBackbuffer = false;
    out.texture = t;
    out.color = t->texture;
    out.rtv = t->rtv;
    out.colorFormat = t->format;
    out.width = t->width;
    out.height = t->height;
    GlTexture* d = texturePtr(s.framebuffers[s.framebuffer].depthTexture);
    if (d != nullptr && ensureTextureImage(*d)) {
        if (d->dsv == nullptr && d->depthFormat) g_d.device->CreateDepthStencilView(d->texture, nullptr, &d->dsv);
        if (d->dsv != nullptr) {
            out.dsv = d->dsv;
            out.hasDepth = true;
        }
    }
    return true;
}

void bindTarget(const Target& t) {
    if (t.rtv == nullptr) return;
    ID3D11DepthStencilView* dsv = t.hasDepth ? t.dsv : nullptr;
    g_d.context->OMSetRenderTargets(1, const_cast<ID3D11RenderTargetView**>(&t.rtv), dsv);
}

void applyViewportAndScissor(const Target& t) {
    GlState& s = gls();
    D3D11_VIEWPORT vp = {};
    if (s.viewport[2] <= 0 || s.viewport[3] <= 0) {
        vp.Width = static_cast<float>(t.width);
        vp.Height = static_cast<float>(t.height);
    } else {
        vp.TopLeftX = static_cast<float>(s.viewport[0]);
        vp.TopLeftY = static_cast<float>(s.viewport[1]);
        vp.Width = static_cast<float>(s.viewport[2]);
        vp.Height = static_cast<float>(s.viewport[3]);
    }
    vp.MinDepth = static_cast<float>(s.depthRangeNear);
    vp.MaxDepth = static_cast<float>(s.depthRangeFar);
    g_d.context->RSSetViewports(1, &vp);

    const std::int32_t x0 = std::clamp<std::int32_t>(s.scissor[0], 0, t.width);
    const std::int32_t y0 = std::clamp<std::int32_t>(s.scissor[1], 0, t.height);
    const std::int32_t x1 = std::clamp<std::int32_t>(s.scissor[0] + std::max(s.scissor[2], 0), x0, t.width);
    const std::int32_t y1 = std::clamp<std::int32_t>(s.scissor[1] + std::max(s.scissor[3], 0), y0, t.height);
    D3D11_RECT rect = {x0, y0, x1, y1};
    g_d.context->RSSetScissorRects(1, &rect);
}

void createBlitObjects() {
    const char* vsText = R"HLSL(
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
VSOut main(uint vid : SV_VertexID) {
    VSOut o;
    float2 uv = float2(float((vid << 1) & 2), float(vid & 2));
    o.uv = uv;
    o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    return o;
}
)HLSL";
    const char* blitText = R"HLSL(
Texture2D uSource : register(t0);
SamplerState sSource : register(s0);
struct PSIn { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
float4 main(PSIn i) : SV_Target {
    return uSource.Sample(sSource, float2(i.uv.x, 1.0 - i.uv.y));
}
)HLSL";
    const char* clearText = R"HLSL(
cbuffer ClearBuffer : register(b0) { float4 uColor; float uDepth; };
struct PSIn { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
struct PSOut { float4 color : SV_Target0; float depth : SV_Depth; };
PSOut main(PSIn i) {
    PSOut o;
    o.color = uColor;
    o.depth = uDepth;
    return o;
}
)HLSL";
    std::vector<unsigned char> vsCode, blitCode, clearCode;
    std::string log;
    if (!compileHlsl(vsText, "main", true, {}, vsCode, log) || !compileHlsl(blitText, "main", false, {}, blitCode, log) || !compileHlsl(clearText, "main", false, {}, clearCode, log)) {
        throw std::runtime_error("Direct3D 11: internal shader failed to compile: " + log);
    }
    if (FAILED(g_d.device->CreateVertexShader(vsCode.data(), vsCode.size(), nullptr, &g_fullVs))) throw std::runtime_error("Direct3D 11: no blit vertex shader");
    if (FAILED(g_d.device->CreatePixelShader(blitCode.data(), blitCode.size(), nullptr, &g_blitPs))) throw std::runtime_error("Direct3D 11: no blit pixel shader");
    if (FAILED(g_d.device->CreatePixelShader(clearCode.data(), clearCode.size(), nullptr, &g_clearPs))) throw std::runtime_error("Direct3D 11: no clear pixel shader");

    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = 0.0f;
    sd.ComparisonFunc = D3D11_COMPARISON_ALWAYS;
    if (FAILED(g_d.device->CreateSamplerState(&sd, &g_blitSampler))) throw std::runtime_error("Direct3D 11: no blit sampler");

    D3D11_BUFFER_DESC cbd = {};
    cbd.ByteWidth = 32;
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(g_d.device->CreateBuffer(&cbd, nullptr, &g_clearCb))) throw std::runtime_error("Direct3D 11: no clear constant buffer");

    D3D11_RASTERIZER_DESC rd = {};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.FrontCounterClockwise = FALSE;
    rd.DepthClipEnable = TRUE;
    if (FAILED(g_d.device->CreateRasterizerState(&rd, &g_blitRs))) throw std::runtime_error("Direct3D 11: no blit rasterizer state");

    D3D11_DEPTH_STENCIL_DESC dsd = {};
    dsd.DepthEnable = FALSE;
    dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    dsd.DepthFunc = D3D11_COMPARISON_ALWAYS;
    if (FAILED(g_d.device->CreateDepthStencilState(&dsd, &g_blitDs))) throw std::runtime_error("Direct3D 11: no blit depth state");
    dsd.DepthEnable = TRUE;
    dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    if (FAILED(g_d.device->CreateDepthStencilState(&dsd, &g_clearDepthDs))) throw std::runtime_error("Direct3D 11: no clear depth state");

    g_blitBs = makeBlendState(false, true);
    g_clearColorBs = makeBlendState(false, true);
    g_clearDepthBs = makeBlendState(false, false);
    if (g_blitBs == nullptr || g_clearColorBs == nullptr || g_clearDepthBs == nullptr) throw std::runtime_error("Direct3D 11: no blit blend state");
}

void destroyBlitObjects() {
    releaseObj(g_fullVs);
    releaseObj(g_blitPs);
    releaseObj(g_clearPs);
    releaseObj(g_blitSampler);
    releaseObj(g_clearCb);
    releaseObj(g_blitRs);
    releaseObj(g_blitDs);
    releaseObj(g_clearDepthDs);
    releaseObj(g_blitBs);
    releaseObj(g_clearColorBs);
    releaseObj(g_clearDepthBs);
}

void drawFullscreenBlit(ID3D11ShaderResourceView* source, ID3D11RenderTargetView* rtv) {
    ID3D11DeviceContext* c = g_d.context;
    c->OMSetRenderTargets(1, &rtv, nullptr);
    c->RSSetState(g_blitRs);
    c->OMSetDepthStencilState(g_blitDs, 0);
    c->OMSetBlendState(g_blitBs, nullptr, 0xFFFFFFFF);
    c->IASetInputLayout(nullptr);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(g_fullVs, nullptr, 0);
    c->PSSetShader(g_blitPs, nullptr, 0);
    c->PSSetShaderResources(0, 1, &source);
    c->PSSetSamplers(0, 1, &g_blitSampler);
    c->Draw(3, 0);
    ID3D11ShaderResourceView* none = nullptr;
    c->PSSetShaderResources(0, 1, &none);
}

void clearTarget(const Target& t, bool color, bool depth) {
    GlState& s = gls();
    ID3D11DeviceContext* c = g_d.context;
    bindTarget(t);
    const bool doDepth = depth && t.hasDepth;
    if (!s.scissorTest) {
        if (color) c->ClearRenderTargetView(t.rtv, s.clearColor);
        if (doDepth) c->ClearDepthStencilView(t.dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
        return;
    }
    // A clear of a part (scissor test on): a full-viewport quad that writes the clear colour and/or depth, its viewport set to the scissor rectangle.
    if (!color && !doDepth) return;
    const std::int32_t x0 = std::clamp<std::int32_t>(s.scissor[0], 0, t.width);
    const std::int32_t y0 = std::clamp<std::int32_t>(s.scissor[1], 0, t.height);
    const std::int32_t x1 = std::clamp<std::int32_t>(s.scissor[0] + std::max(s.scissor[2], 0), x0, t.width);
    const std::int32_t y1 = std::clamp<std::int32_t>(s.scissor[1] + std::max(s.scissor[3], 0), y0, t.height);
    if (x1 <= x0 || y1 <= y0) return;
    D3D11_VIEWPORT vp = {};
    vp.TopLeftX = static_cast<float>(x0);
    vp.TopLeftY = static_cast<float>(y0);
    vp.Width = static_cast<float>(x1 - x0);
    vp.Height = static_cast<float>(y1 - y0);
    vp.MaxDepth = 1.0f;
    c->RSSetViewports(1, &vp);
    D3D11_MAPPED_SUBRESOURCE m = {};
    if (SUCCEEDED(c->Map(g_clearCb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        float values[8] = {s.clearColor[0], s.clearColor[1], s.clearColor[2], s.clearColor[3], 1.0f, 0.0f, 0.0f, 0.0f};
        std::memcpy(m.pData, values, sizeof values);
        c->Unmap(g_clearCb, 0);
    }
    ID3D11Buffer* cb = g_clearCb;
    c->PSSetConstantBuffers(0, 1, &cb);
    c->RSSetState(g_blitRs);
    c->OMSetDepthStencilState(doDepth ? g_clearDepthDs : g_blitDs, 0);
    c->OMSetBlendState(color ? g_clearColorBs : g_clearDepthBs, nullptr, 0xFFFFFFFF);
    c->IASetInputLayout(nullptr);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(g_fullVs, nullptr, 0);
    c->PSSetShader(g_clearPs, nullptr, 0);
    c->Draw(3, 0);
}

void presentBackbuffer() {
    if (g_d.device == nullptr) return;
    ID3D11DeviceContext* c = g_d.context;
    if (g_d.presentable) {
        int w = 0, h = 0;
        framebufferSize(w, h);
        if (w <= 0 || h <= 0) {
            // (minimised: a zero-sized buffer cannot be presented; keep what is there)
            w = g_swap.width > 0 ? g_swap.width : 1;
            h = g_swap.height > 0 ? g_swap.height : 1;
        }
        if (ensureSwapchain(w, h) && ensureBackbuffer()) {
            D3D11_VIEWPORT vp = {};
            vp.Width = static_cast<float>(g_swap.width);
            vp.Height = static_cast<float>(g_swap.height);
            vp.MaxDepth = 1.0f;
            c->RSSetViewports(1, &vp);
            if (g_d.d3d12) {
                UINT index = g_swap.swap3 != nullptr ? g_swap.swap3->GetCurrentBackBufferIndex() : 0;
                if (index >= g_swap.bufferCount) index = 0;
                SwapchainState::D3D12Buffer& b = g_swap.buffers[index];
                ID3D11Resource* wrapped = b.wrapped;
                g_d12.on12->AcquireWrappedResources(&wrapped, 1);
                g_swap.rtv = b.rtv;
                drawFullscreenBlit(g_backbuffer.srv, g_swap.rtv);
                g_swap.rtv = nullptr;
                g_d12.on12->ReleaseWrappedResources(&wrapped, 1);
                c->Flush();
                g_swap.swap->Present(g_d.vsync ? 1 : 0, 0);
                return;
            }
            drawFullscreenBlit(g_backbuffer.srv, g_swap.rtv);
            g_swap.swap->Present(g_d.vsync ? 1 : 0, 0);
            return;
        }
    }
    c->Flush();
}

void setSwapchainVsync(bool vsync) { g_d.vsync = vsync; }
void markSwapchainDirty() { g_swap.dirty = true; }

// ---- the entry points the window calls (d3d11_backend.cpp wraps these in the backend row) -------------------------------------------------------------------

namespace {

void releaseD3D12Objects() {
    releaseObj(g_d12.on12);
    releaseObj(g_d12.queue);
    releaseObj(g_d12.device);
}

std::string adapterNameForLuid(const LUID& luid) {
    IDXGIFactory4* factory = nullptr;
    std::string name;
    const Direct3DEntryPoints& entryPoints = d3dEntryPoints();
    if (entryPoints.createDxgiFactory1 == nullptr || FAILED(entryPoints.createDxgiFactory1(IID_IDXGIFactory4, reinterpret_cast<void**>(&factory))) || factory == nullptr) return name;
    for (UINT i = 0;; ++i) {
        IDXGIAdapter1* adapter = nullptr;
        if (FAILED(factory->EnumAdapters1(i, &adapter))) break;
        DXGI_ADAPTER_DESC1 desc = {};
        if (SUCCEEDED(adapter->GetDesc1(&desc)) && desc.AdapterLuid.LowPart == luid.LowPart && desc.AdapterLuid.HighPart == luid.HighPart) {
            name = wideToUtf8(desc.Description);
            adapter->Release();
            break;
        }
        adapter->Release();
    }
    factory->Release();
    return name;
}

bool createD3D12Device(std::string& reason) {
    const Direct3DEntryPoints& entryPoints = d3dEntryPoints();
    if (d3d12CreateDevice() == nullptr || entryPoints.createOn12 == nullptr) {
        reason = "Direct3D 12 is not available on this Windows version";
        return false;
    }
    const HRESULT hr = d3d12CreateDevice()(nullptr, D3D_FEATURE_LEVEL_11_0, IID_ID3D12Device, reinterpret_cast<void**>(&g_d12.device));
    if (FAILED(hr) || g_d12.device == nullptr) {
        reason = "no Direct3D 12 device (feature level 11_0)";
        releaseD3D12Objects();
        return false;
    }
    D3D12_COMMAND_QUEUE_DESC queueDesc = {};
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    queueDesc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
    queueDesc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    if (FAILED(g_d12.device->CreateCommandQueue(&queueDesc, IID_ID3D12CommandQueue, reinterpret_cast<void**>(&g_d12.queue))) || g_d12.queue == nullptr) {
        reason = "Direct3D 12: no command queue";
        releaseD3D12Objects();
        return false;
    }
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};
    IUnknown* queues[] = {g_d12.queue};
    D3D_FEATURE_LEVEL chosen = D3D_FEATURE_LEVEL_11_0;
    if (FAILED(entryPoints.createOn12(g_d12.device, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 1, queues, 1, 0, &g_d.device, &g_d.context, &chosen)) ||
        g_d.device == nullptr || g_d.context == nullptr) {
        reason = "Direct3D 12: D3D11On12 could not make the device";
        releaseObj(g_d.device);
        releaseObj(g_d.context);
        releaseD3D12Objects();
        return false;
    }
    if (FAILED(g_d.device->QueryInterface(IID_ID3D11On12Device, reinterpret_cast<void**>(&g_d12.on12))) || g_d12.on12 == nullptr) {
        reason = "Direct3D 12: no ID3D11On12Device";
        releaseObj(g_d.context);
        releaseObj(g_d.device);
        releaseD3D12Objects();
        return false;
    }
    return true;
}

bool createDeviceInternal(std::string& reason, bool wantWindow, GLFWwindow* window, bool presentable, bool useD3D12) {
    if (g_d.device != nullptr) return true;
    if (useD3D12) {
        if (!createD3D12Device(reason)) return false;
        g_d.description = "Direct3D 12 device";
        const std::string name = adapterNameForLuid(g_d12.device->GetAdapterLuid());
        if (!name.empty()) g_d.description = name;
        g_d.versionText = "Direct3D 12 (D3D11On12, feature level 11_0)";
    } else {
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};
        const UINT flags = 0;
        const Direct3DEntryPoints& entryPoints = d3dEntryPoints();
        if (entryPoints.create11 == nullptr) {
            reason = "Direct3D 11 is not available on this Windows version";
            return false;
        }
        HRESULT hr = entryPoints.create11(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels, 1, D3D11_SDK_VERSION, &g_d.device, nullptr, &g_d.context);
        if (FAILED(hr) || g_d.device == nullptr || g_d.context == nullptr) {
            reason = "no Direct3D 11 device (feature level 11_0)";
            releaseObj(g_d.device);
            releaseObj(g_d.context);
            return false;
        }
        g_d.description = "Direct3D 11 device";
        IDXGIDevice* dxgiDevice = nullptr;
        if (SUCCEEDED(g_d.device->QueryInterface(IID_IDXGIDevice, reinterpret_cast<void**>(&dxgiDevice))) && dxgiDevice != nullptr) {
            IDXGIAdapter* adapter = nullptr;
            if (SUCCEEDED(dxgiDevice->GetAdapter(&adapter)) && adapter != nullptr) {
                DXGI_ADAPTER_DESC desc = {};
                if (SUCCEEDED(adapter->GetDesc(&desc))) {
                    const std::string name = wideToUtf8(desc.Description);
                    if (!name.empty()) g_d.description = name;
                }
                adapter->Release();
            }
            dxgiDevice->Release();
        }
        g_d.versionText = "Direct3D 11 (feature level 11_0)";
    }
    g_d.d3d12 = useD3D12;
    g_d.window = window;
    g_d.presentable = wantWindow && presentable;
    return true;
}

}  // namespace

bool d3d12Usable(std::string* reason) {
    static bool probed = false;
    static bool ok = false;
    static std::string text;
    if (!probed) {
        probed = true;
        ID3D12Device* dev = nullptr;
        ID3D12CommandQueue* queue = nullptr;
        ID3D11Device* d11 = nullptr;
        ID3D11DeviceContext* context = nullptr;
        ID3D11On12Device* on12 = nullptr;
        const Direct3DEntryPoints& entryPoints = d3dEntryPoints();
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};
        D3D12_COMMAND_QUEUE_DESC queueDesc = {};
        queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        queueDesc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
        queueDesc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
        if (d3d12CreateDevice() == nullptr || entryPoints.createOn12 == nullptr) {
            text = "Direct3D 12 is not available on this Windows version";
        } else if (SUCCEEDED(d3d12CreateDevice()(nullptr, D3D_FEATURE_LEVEL_11_0, IID_ID3D12Device, reinterpret_cast<void**>(&dev))) && dev != nullptr &&
            SUCCEEDED(dev->CreateCommandQueue(&queueDesc, IID_ID3D12CommandQueue, reinterpret_cast<void**>(&queue))) && queue != nullptr) {
            IUnknown* queues[] = {queue};
            D3D_FEATURE_LEVEL chosen = D3D_FEATURE_LEVEL_11_0;
            if (SUCCEEDED(entryPoints.createOn12(dev, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 1, queues, 1, 0, &d11, &context, &chosen)) && d11 != nullptr &&
                SUCCEEDED(d11->QueryInterface(IID_ID3D11On12Device, reinterpret_cast<void**>(&on12))) && on12 != nullptr) {
                ok = true;
            } else {
                text = "no Direct3D 12 device through D3D11On12 (feature level 11_0)";
            }
        } else {
            text = "no Direct3D 12 device (feature level 11_0)";
        }
        releaseObj(on12);
        releaseObj(context);
        releaseObj(d11);
        releaseObj(queue);
        releaseObj(dev);
    }
    if (reason != nullptr) *reason = text;
    return ok;
}

bool d3d11Usable(std::string* reason) {
    static bool probed = false;
    static bool ok = false;
    static std::string text;
    if (!probed) {
        probed = true;
        // Probe without keeping the device (the window will make its own when it starts).
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};
        ID3D11Device* dev = nullptr;
        ID3D11DeviceContext* context = nullptr;
        const Direct3DEntryPoints& entryPoints = d3dEntryPoints();
        if (entryPoints.create11 == nullptr) {
            text = "Direct3D 11 is not available on this Windows version";
        } else if (const HRESULT hr = entryPoints.create11(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 1, D3D11_SDK_VERSION, &dev, nullptr, &context); SUCCEEDED(hr) && dev != nullptr) {
            ok = true;
            releaseObj(context);
            releaseObj(dev);
        } else {
            text = "no Direct3D 11 device (feature level 11_0)";
        }
    }
    if (reason != nullptr) *reason = text;
    return ok;
}

namespace {

bool startInternal(bool useD3D12, GLFWwindow* window, bool presentable, bool vsync, std::string& reason) {
    if (g_d.active) return true;
    if (!createDeviceInternal(reason, true, window, presentable, useD3D12)) return false;
    try {
        resetGlState();
        g_d.vsync = vsync;
        g_d.active = true;
        createBlitObjects();
        // What a vertex input with no array behind it reads: (0, 0, 0, 1), as OpenGL's constant attribute does.
        GlState& s = gls();
        D3D11_BUFFER_DESC bd = {};
        bd.ByteWidth = 16 * 1024;
        bd.Usage = D3D11_USAGE_IMMUTABLE;
        bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        const float defaults[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        const int count = bd.ByteWidth / 16;
        std::vector<float> zero(static_cast<std::size_t>(count) * 4);
        for (int i = 0; i < count; ++i) {
            zero[static_cast<std::size_t>(i) * 4 + 0] = defaults[0];
            zero[static_cast<std::size_t>(i) * 4 + 1] = defaults[1];
            zero[static_cast<std::size_t>(i) * 4 + 2] = defaults[2];
            zero[static_cast<std::size_t>(i) * 4 + 3] = defaults[3];
        }
        D3D11_SUBRESOURCE_DATA sd = {};
        sd.pSysMem = zero.data();
        g_d.device->CreateBuffer(&bd, &sd, &s.zeroBuffer);
        installGlFunctions();
        (void)ensureBackbuffer();
        createDummyTextures();
    } catch (const std::exception& e) {
        reason = e.what();
        d3d11Stop();
        return false;
    }
    return true;
}

}  // namespace

bool d3d11Start(GLFWwindow* window, bool presentable, bool vsync, std::string& reason) { return startInternal(false, window, presentable, vsync, reason); }

bool d3d12Start(GLFWwindow* window, bool presentable, bool vsync, std::string& reason) { return startInternal(true, window, presentable, vsync, reason); }

void d3d11Stop() {
    if (!g_d.active && g_d.device == nullptr) return;
    if (g_d.context != nullptr) g_d.context->ClearState();
    destroyProgramObjects();
    destroyTextureObjects();
    destroyBufferObjects();
    destroyTargetResources();
    destroyBlitObjects();
    GlState& s = gls();
    for (auto& [key, state] : s.rasterStates) releaseObj(state);
    for (auto& [key, state] : s.depthStates) releaseObj(state);
    for (auto& [key, state] : s.blendStates) releaseObj(state);
    for (auto& [key, state] : s.samplerStates) releaseObj(state);
    releaseObj(s.zeroBuffer);
    if (g_d.context != nullptr) g_d.context->Flush();
    releaseObj(g_d.context);
    releaseObj(g_d.device);
    releaseD3D12Objects();
    g_d.window = nullptr;
    g_d.presentable = false;
    g_d.active = false;
    g_d.d3d12 = false;
    g_d.description.clear();
    g_d.versionText.clear();
    // Clear the function table like the Vulkan backend: nothing points at this backend's code after it stopped.
#define FALCON_GLEMU_CLEAR(ret, name, args) gl::name = nullptr;
    FALCON_GL_FUNCTIONS(FALCON_GLEMU_CLEAR)
    FALCON_GL_OPTIONAL_FUNCTIONS(FALCON_GLEMU_CLEAR)
#undef FALCON_GLEMU_CLEAR
    resetGlState();
}

bool d3d11Active() { return g_d.active; }

void d3d11Present() { presentBackbuffer(); }
void d3d11SetVsync(bool vsync) { setSwapchainVsync(vsync); }
void d3d11Resized() { markSwapchainDirty(); }
std::string d3d11DeviceName() { return g_d.description; }
std::string d3d11ApiVersion() { return g_d.versionText; }

// ---- the GL entry points that have no objects of their own --------------------------------------------------------------------------------------------------

namespace glemu {

const GLubyte* GetString(GLenum name) {
    static std::string vendor = "Falcon";
    static std::string renderer;
    static std::string version;
    renderer = g_d.description;
    version = g_d.versionText;
    switch (name) {
        case gl::VENDOR: return reinterpret_cast<const GLubyte*>(vendor.c_str());
        case gl::RENDERER: return reinterpret_cast<const GLubyte*>(renderer.c_str());
        case gl::VERSION: return reinterpret_cast<const GLubyte*>(version.c_str());
        default: return reinterpret_cast<const GLubyte*>("");
    }
}

GLenum GetError() { return 0; }

void GenQueries(GLsizei n, GLuint* ids) {
    auto& all = gls().queryIds;
    for (GLsizei i = 0; i < n; ++i) {
        all.push_back(static_cast<GLuint>(all.size()));
        ids[i] = all.back();
    }
}

void DeleteQueries(GLsizei, const GLuint*) {}

// (BeginQuery, EndQuery and the GetQueryObject calls are not installed: gl::BeginQuery and gl::GetQueryObjectui64v are null, and the world renderer skips GPU timing.)
void BeginQuery(GLenum, GLuint) {}
void EndQuery(GLenum) {}
void GetQueryObjectiv(GLuint, GLenum, GLint*) {}
void GetQueryObjectui64v(GLuint, GLenum, GLuint64*) {}

GLsync FenceSync(GLenum, GLbitfield) { return nullptr; }
GLenum ClientWaitSync(GLsync, GLbitfield, GLuint64) { return 0; }
void DeleteSync(GLsync) {}

void BindBufferBase(GLenum, GLuint, GLuint) {}
void MemoryBarrier(GLbitfield) {}
void DispatchCompute(GLuint, GLuint, GLuint) {}
void DispatchComputeIndirect(GLintptr) {}
void DrawBuffers(GLsizei, const GLenum*) {}
void BlitFramebuffer(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum) {}

void GetShadingRateImagePaletteNV(GLuint, GLenum*, GLuint*) {}
void ShadingRateImageBarrierNV(GLboolean) {}
void ShadingRateImagePaletteNV(GLuint, GLsizei, const GLenum*) {}
void ShadingRateSampleOrderNV(GLenum, GLuint, GLuint) {}
void ShadingRateSampleOrderCustomNV(GLenum, GLuint, const GLuint*) {}

}  // namespace glemu

}  // namespace falcon::d3d11
