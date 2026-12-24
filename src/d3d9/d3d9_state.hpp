#pragma once

// The part of OpenGL the renderers use, implemented on Direct3D 9: the objects (buffers, textures, programs, vertex arrays, framebuffers, queries), the state machine
// (what is bound, what is enabled), and the calls that turn into D3D9 ones. It mirrors src/vulkan/gl_state.hpp: the files d3d9_*.cpp each hold one kind of call and this
// header is what they share.
//
// D3D9 has no shader-independent buffers, no texture arrays, no uniform registers named by the program and no GLSL. What the renderers hand over is mapped as:
//   - gl::BufferData keeps a CPU copy; each buffer gets an IDirect3DVertexBuffer9 / IDirect3DIndexBuffer9 when a draw first reads it (D3DPOOL_MANAGED, or the default
//     pool when managed refuses a size), updated by Lock. An attribute's pointer is a byte offset into the buffer, which is exactly the OffsetInBytes of SetStreamSource.
//   - A GL texture object is an IDirect3DTexture9, IDirect3DVolumeTexture9 or IDirect3DCubeTexture9. A sampler2DArray (the block pictures: 16 x 16 tiles, five mip levels
//     each, repeat wrap, nearest magnification) is flattened into one 2D texture: every layer is a 32 x 16 cell holding its 16 x 16 level 0 and, to its right, levels
//     1..4; the HLSL reads the cell itself (d3d9ArraySample in d3d9_shaders.cpp) with the level picked from screen derivatives.
//   - Each GLSL pair has an HLSL twin (vs_3_0 / ps_3_0, d3d9_shaders.cpp) tagged with the same "// vk: name" line as the Vulkan twins. The twin's table gives every
//     uniform a constant register (cN) and every sampler a sampler register (sN); glGetUniformLocation returns the entry's index, glUniform* writes the program's
//     register image, and each draw uploads that image to both stages.
//   - Clip space: the OpenGL matrices stay as they are; every vertex shader maps z from [-w, w] to [0, w] at the end and leaves y alone (NDC +1 is the top of the window in
//     both APIs, so the picture is upright as it is - only D3D9's window and viewport rows count from the top, which the viewport, scissor and ReadPixels turn round). A
//     triangle that is counter-clockwise on OpenGL's screen is a back face in D3D9's rasterizer (measured against the OpenGL picture), so FrontFace(CCW) + CullFace(BACK)
//     culls D3DCULL_CW.
//
// Not provided, and the renderers' fallbacks are used instead: glDrawElementsBaseVertex (null: the world and LOD renderers move the attribute offsets to the section's
// first vertex), glVertexAttribDivisor and glMultiDrawElementsIndirect (null: one draw per section), glFenceSync / glClientWaitSync / glDeleteSync and
// glGetQueryObjectui64v (null: no frame queue, no GPU timers). Shader packs need GLSL compiled while the game runs; the client turns them off for every API but OpenGL.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <d3d9.h>

// (windows.h spells this one an intrinsic, and gl.hpp has an entry point of the same name)
#ifdef MemoryBarrier
#undef MemoryBarrier
#endif

#include "falcon/gfx/gl.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace falcon::d3d9 {

using gl::GLbitfield;
using gl::GLboolean;
using gl::GLchar;
using gl::GLenum;
using gl::GLfloat;
using gl::GLint;
using gl::GLintptr;
using gl::GLsizei;
using gl::GLsizeiptr;
using gl::GLsync;
using gl::GLubyte;
using gl::GLuint;
using gl::GLuint64;

// ---- buffers ------------------------------------------------------------------------------------------------------------------------------------------------

struct GlBuffer {
    bool exists = false;
    GLsizeiptr size = 0;
    std::vector<unsigned char> shadow;  // the contents, as the game gave them
    IDirect3DVertexBuffer9* vb = nullptr;
    GLsizeiptr vbSize = 0;
    bool streaming = false;  // STREAM / DYNAMIC usage: one default-pool buffer is kept and refilled, not made again for every upload
    bool discard = false;    // the next write into the dynamic buffer may throw the old contents away (glBufferData orphaned them)
    // The lowest and highest vertex a range of indices reads (first byte and count -> the pair), so that an index range is scanned once, not at every draw.
    std::unordered_map<std::uint64_t, std::pair<int, int>> indexRanges;
    bool vbDynamic = false;  // default pool (the managed pool refused the size): made again after a device reset
    IDirect3DIndexBuffer9* ib = nullptr;
    GLsizeiptr ibSize = 0;
    D3DFORMAT ibFormat = D3DFMT_INDEX16;
};

struct VertexAttrib {
    bool enabled = false;
    GLint size = 4;
    GLenum type = gl::FLOAT;
    bool normalized = false;
    GLsizei stride = 0;
    std::uintptr_t offset = 0;
    GLuint buffer = 0;
};
constexpr int kMaxAttribs = 16;

struct GlVao {
    bool exists = false;
    VertexAttrib attribs[kMaxAttribs];
    GLuint elementBuffer = 0;
};

// ---- textures -----------------------------------------------------------------------------------------------------------------------------------------------

enum TexKind { Tex2D = 0, Tex2DArray = 1, Tex3D = 2, TexCube = 3 };

// What a GL texture object is on the device: one D3D9 texture (or volume / cube), plus, for one drawn into, its render-target surface.
struct GlTexture {
    bool exists = false;
    bool kindKnown = false;
    TexKind kind = Tex2D;
    GLenum internalFormat = 0;
    int width = 0;
    int height = 0;
    int depth = 0;              // layers of an array, depth of a volume (6 for a cube)
    int levelsDefined = 0;      // as many as glTexImage was called for
    int maxLevel = 1000;
    GLenum minFilter = 0x2702;  // NEAREST_MIPMAP_LINEAR, the initial value
    GLenum magFilter = gl::LINEAR;
    GLenum wrapS = 0x2901;      // REPEAT
    GLenum wrapT = 0x2901;
    GLenum wrapR = 0x2901;
    bool attachable = false;    // created empty: it may be drawn into
    bool renderTarget = false;  // a default-pool texture made to be drawn into

    IDirect3DTexture9* tex2d = nullptr;    // Tex2D, and the flattened atlas of Tex2DArray
    IDirect3DVolumeTexture9* tex3d = nullptr;
    IDirect3DCubeTexture9* cube = nullptr;
    IDirect3DSurface9* rtSurface = nullptr;  // the level-0 surface of a renderTarget texture

    D3DFORMAT format = D3DFMT_A8R8G8B8;
    bool floatFormat = false;   // D3DFMT_A16B16G16R16F
    bool r8Format = false;      // D3DFMT_L8

    // The flattened array's layout (Tex2DArray).
    int atlasCols = 0;
    int atlasTile = 0;
    int atlasSize = 0;  // width = height of the square atlas texture
    int atlasMaxMip = 0;
    std::uint32_t generation = 0;  // bumped when the handle, size, format or sampler state changes (the sampler binding cache keys on it)
};

struct GlFramebuffer {
    bool exists = false;
    GLuint colorTexture = 0;
};

// ---- shaders ------------------------------------------------------------------------------------------------------------------------------------------------

// One twin of a GLSL shader pair: the two HLSL sources and the uniforms and samplers they declare, with the register each lives in.
struct ShaderPair;

struct GlShader {
    bool exists = false;
    GLenum type = 0;
    std::string source;
    const ShaderPair* pair = nullptr;
    std::uint32_t specMask = 0;
    bool compiled = false;
    std::string log;
    IDirect3DVertexShader9* vs = nullptr;
    IDirect3DPixelShader9* ps = nullptr;
};

struct GlProgram {
    bool exists = false;
    std::vector<GLuint> attached;
    bool linked = false;
    std::string log;
    IDirect3DVertexShader9* vs = nullptr;
    IDirect3DPixelShader9* ps = nullptr;
    const ShaderPair* pair = nullptr;
    std::uint32_t specMask = 0;
    std::vector<float> regs;      // the constant registers: 4 floats a register, register 0 first
    int regCount = 0;
    int samplerUnit[8] = {};      // the texture unit each sampler (by its index in the pair's table) reads
};

struct GlQuery {
    bool exists = false;
};

// ---- the state ----------------------------------------------------------------------------------------------------------------------------------------------

struct Unit {
    GLuint texture[4] = {};  // bound per kind of texture
};

struct GlState {
    // objects (by id; an id is never given out twice)
    std::vector<GlBuffer> buffers = std::vector<GlBuffer>(1);
    std::vector<GlVao> vaos = std::vector<GlVao>(1);
    std::vector<GlTexture> textures = std::vector<GlTexture>(1);
    std::vector<GlFramebuffer> framebuffers = std::vector<GlFramebuffer>(1);
    std::vector<GlShader> shaders = std::vector<GlShader>(1);
    std::vector<GlProgram> programs = std::vector<GlProgram>(1);
    std::vector<GlQuery> queries = std::vector<GlQuery>(1);

    // bindings
    GLuint arrayBuffer = 0;
    GLuint copyReadBuffer = 0;
    GLuint copyWriteBuffer = 0;
    GLuint drawIndirectBuffer = 0;
    GLuint vao = 0;
    GLuint framebuffer = 0;
    GLuint program = 0;
    int activeUnit = 0;
    Unit units[16];

    // fixed-function state
    bool depthTest = false;
    bool cullFace = false;
    bool blend = false;
    bool scissorTest = false;
    GLenum depthFunc = 0x0201;  // LESS
    bool depthMask = true;
    GLenum cullMode = 0x0405;   // BACK
    GLenum frontFace = 0x0901;  // CCW
    GLenum blendSrcRgb = gl::ONE, blendDstRgb = gl::ZERO, blendSrcAlpha = gl::ONE, blendDstAlpha = gl::ZERO;
    GLint viewport[4] = {0, 0, 0, 0};
    GLint scissor[4] = {0, 0, 0, 0};
    float clearColor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    GLint unpackAlignment = 4;
    GLint packAlignment = 4;
    bool viewportSet = false;
};

// ---- the device ---------------------------------------------------------------------------------------------------------------------------------------------

struct Device {
    bool active = false;
    IDirect3D9* d3d = nullptr;
    IDirect3DDevice9* dev = nullptr;
    D3DPRESENT_PARAMETERS pp{};
    HWND hwnd = nullptr;
    int width = 0;
    int height = 0;
    bool vsync = false;
    bool inScene = false;
    bool lost = false;  // the device was lost: Present tries Reset again
    bool resizing = false;

    D3DCAPS9 caps{};
    bool sm2 = false;             // the shaders are compiled to vs_2_0 / ps_2_0 (the card has no shader model 3.0)
    bool softwareVertex = false;  // vertices are processed by the CPU
    int maxTextureSize = 4096;
    bool separateAlphaBlend = false;
    bool floatLightmap = false;  // D3DFMT_A16B16G16R16F may be sampled with a linear filter
    std::string deviceName;
    std::string versionText;

    // what the device is set to now (the D3D9 objects behind the GL state above)
    IDirect3DSurface9* renderTarget = nullptr;   // the surface last set as render target 0
    IDirect3DSurface9* depthSurface = nullptr;   // the backbuffer's depth-stencil, kept to set it again
    bool currentIsBackbuffer = true;
    IDirect3DVertexShader9* boundVS = nullptr;
    IDirect3DPixelShader9* boundPS = nullptr;
    IDirect3DVertexDeclaration9* boundDecl = nullptr;
    IDirect3DIndexBuffer9* boundIB = nullptr;

    // Every state the draws set is remembered, so that a draw only hands the driver what differs from the draw before it: on an old CPU the thousands of
    // redundant Set* calls a frame cost more than the draws.
    struct Stream {
        IDirect3DVertexBuffer9* vb = nullptr;
        UINT offset = 0;
        UINT stride = 0;
        bool known = false;
    };
    std::array<Stream, kMaxAttribs> streams{};
    std::array<DWORD, 256> renderState{};
    std::array<bool, 256> renderStateKnown{};
    std::array<std::array<DWORD, 14>, 8> samplerState{};
    std::array<std::array<bool, 14>, 8> samplerStateKnown{};
    std::array<IDirect3DBaseTexture9*, 8> texture{};
    std::array<bool, 8> textureKnown{};
    D3DVIEWPORT9 viewportNow{};
    RECT scissorNow{};
    bool viewportKnown = false;
    bool scissorKnown = false;
    // What the constant registers of each stage hold now: the registers that differ from a program's image are the only ones sent (and only as one run).
    std::vector<float> sentVsConstants, sentPsConstants;

    IDirect3DVertexBuffer9* fullscreenVB = nullptr;  // three vertices (0,0) (1,0) (2,0): the vertex number the sky and blur shaders read
    IDirect3DVertexBuffer9* zeroVB = nullptr;        // one vertex (0,0,0,1): a vertex attribute with no array behind it
    GLuint dummyTextures[4] = {};
};

[[nodiscard]] Device& device();
[[nodiscard]] GlState& gls();

// ---- state set through the cache (every change of these goes through here) ---------------------------------------------------------------------------------

inline void setRenderState(Device& d, D3DRENDERSTATETYPE state, DWORD value) {
    const auto i = static_cast<std::size_t>(state);
    if (i < d.renderState.size()) {
        if (d.renderStateKnown[i] && d.renderState[i] == value) return;
        d.renderState[i] = value;
        d.renderStateKnown[i] = true;
    }
    d.dev->SetRenderState(state, value);
}

inline void setSamplerState(Device& d, DWORD sampler, D3DSAMPLERSTATETYPE state, DWORD value) {
    const auto i = static_cast<std::size_t>(state);
    if (sampler < d.samplerState.size() && i < d.samplerState[sampler].size()) {
        if (d.samplerStateKnown[sampler][i] && d.samplerState[sampler][i] == value) return;
        d.samplerState[sampler][i] = value;
        d.samplerStateKnown[sampler][i] = true;
    }
    d.dev->SetSamplerState(sampler, state, value);
}

// (the device keeps its own reference to what is bound, so an address cannot come back as a new object while it is remembered here)
inline void setTexture(Device& d, DWORD stage, IDirect3DBaseTexture9* texture) {
    if (stage < d.texture.size()) {
        if (d.textureKnown[stage] && d.texture[stage] == texture) return;
        d.texture[stage] = texture;
        d.textureKnown[stage] = true;
    }
    d.dev->SetTexture(stage, texture);
}

inline void setStreamSource(Device& d, UINT stream, IDirect3DVertexBuffer9* vb, UINT offset, UINT stride) {
    if (stream < d.streams.size()) {
        Device::Stream& s = d.streams[stream];
        if (s.known && s.vb == vb && s.offset == offset && s.stride == stride) return;
        s = {vb, offset, stride, true};
    }
    d.dev->SetStreamSource(stream, vb, offset, stride);
}

inline void setViewport(Device& d, const D3DVIEWPORT9& v) {
    if (d.viewportKnown && d.viewportNow.X == v.X && d.viewportNow.Y == v.Y && d.viewportNow.Width == v.Width && d.viewportNow.Height == v.Height &&
        d.viewportNow.MinZ == v.MinZ && d.viewportNow.MaxZ == v.MaxZ) {
        return;
    }
    d.viewportNow = v;
    d.viewportKnown = true;
    d.dev->SetViewport(&v);
}

inline void setScissorRect(Device& d, const RECT& r) {
    if (d.scissorKnown && d.scissorNow.left == r.left && d.scissorNow.top == r.top && d.scissorNow.right == r.right && d.scissorNow.bottom == r.bottom) return;
    d.scissorNow = r;
    d.scissorKnown = true;
    d.dev->SetScissorRect(&r);
}

// ---- shared between the d3d9_*.cpp files -----------------------------------------------------------------------------------------------------------------

// device (d3d9_device.cpp)
// Direct3DCreate9 out of d3d9.dll, which is loaded here: the exe does not import it. Null when there is none.
[[nodiscard]] IDirect3D9* createDirect3D9();
// Whether the adapter can run one of the two shader sets; `sm2` says which (FALCON_D3D9_SM2=1 asks for the 2.0 one, to test it on a newer card).
[[nodiscard]] bool checkDeviceCaps(const D3DCAPS9& caps, bool& sm2, std::string& reason);
bool createDevice(void* nativeWindow, int width, int height, bool presentable, bool vsync, std::string& reason);
// Whether a shader compiler DLL (d3dcompiler_47.dll, else d3dcompiler_43.dll) can be loaded: the D3D9 shaders are compiled at run time.
bool compilerAvailable(std::string* reason);
void destroyDevice();
void installGlFunctions();
void clearGlFunctions();
void resetGlState();
void setDeviceVsync(bool vsync);
void resizeDevice(int width, int height);
void presentDevice();
void releaseDefaultResources();  // default-pool objects before a Reset
bool ensureInScene();
void endScene();
[[nodiscard]] std::string versionText();

// buffers (d3d9_buffers.cpp)
[[nodiscard]] GlBuffer* bufferPtr(GLuint id);
// The D3D9 vertex / index buffer for a GL buffer, made or brought up to date from the CPU copy.
IDirect3DVertexBuffer9* vertexBufferOf(GLuint id);
IDirect3DIndexBuffer9* indexBufferOf(GLuint id, GLenum indexType);
void releaseBufferObjects();
void releaseDynamicBuffers();  // after a device reset: the default-pool ones are gone

// textures (d3d9_textures.cpp)
[[nodiscard]] GlTexture* texturePtr(GLuint id);
[[nodiscard]] bool ensureTexture(GlTexture& t);
// The D3D9 texture a sampler of `kind` on `unit` reads (the black stand-in when nothing usable is bound), and the sampler's filter / wrap states.
struct SamplerBinding {
    IDirect3DBaseTexture9* texture = nullptr;
    D3DTEXTUREFILTERTYPE minFilter = D3DTEXF_POINT;
    D3DTEXTUREFILTERTYPE magFilter = D3DTEXF_POINT;
    D3DTEXTUREFILTERTYPE mipFilter = D3DTEXF_NONE;
    D3DTEXTUREADDRESS addrU = D3DTADDRESS_WRAP;
    D3DTEXTUREADDRESS addrV = D3DTADDRESS_WRAP;
    D3DTEXTUREADDRESS addrW = D3DTADDRESS_WRAP;
    bool flattenedArray = false;
    float arrayParams[4] = {0.0f, 0.0f, 0.0f, 0.0f};  // the flattened array's layout: columns, tile size, 1 / atlas size, last mip level
};
void samplerFor(int unit, int kind, SamplerBinding& out);
void createDummyTextures();
void releaseTextureObjects();
void releaseRenderTargetTextures();
// The render target to draw on now: the backbuffer (framebuffer 0) or the framebuffer's texture. False when there is none to draw on.
struct RenderTargetInfo {
    IDirect3DSurface9* surface = nullptr;
    int width = 0;
    int height = 0;
    bool backbuffer = true;
};
[[nodiscard]] bool currentRenderTarget(RenderTargetInfo& out);
void bindRenderTarget(const RenderTargetInfo& target, bool withDepth);

void releaseDrawObjects();  // the vertex declarations, before the device goes (d3d9_draw.cpp)

// programs (d3d9_programs.cpp)
[[nodiscard]] GlProgram* programPtr(GLuint id);
void releaseShaderObjects();

// drawing (d3d9_draw.cpp)
struct DrawInfo {
    D3DPRIMITIVETYPE primitive = D3DPT_TRIANGLELIST;
    int primitiveCount = 0;
    int startIndex = 0;
    int minVertex = 0;
    int numVertices = 0;
    int baseVertex = 0;
};
// Prepares the device for a draw of `count` vertices (or indices) of `mode`; vertex streams are taken from the vertex array's attributes (moved `firstVertex`
// vertices along). False when nothing can be drawn.
[[nodiscard]] bool prepareDraw(GLenum mode, GLsizei count, bool indexed, GLenum indexType, std::uintptr_t indexOffset, GLint firstVertex, DrawInfo& out,
                              GLint baseVertex = 0);
// The D3D9 implementations of the GL calls, one for every entry of gl.hpp's lists (they are put into gl:: by installGlFunctions).
namespace glemu {
#define FALCON_GLEMU_DECLARE(ret, name, args) ret name args;
FALCON_GL_FUNCTIONS(FALCON_GLEMU_DECLARE)
FALCON_GL_OPTIONAL_FUNCTIONS(FALCON_GLEMU_DECLARE)
#undef FALCON_GLEMU_DECLARE
}  // namespace glemu

}  // namespace falcon::d3d9
