#pragma once

// The part of OpenGL the renderers use, implemented on Direct3D 11: the objects (buffers, textures, programs, vertex arrays, framebuffers), the state
// machine (what is bound, what is enabled) and the commands that turn into D3D11 calls. The files d3d11_*.cpp each hold one kind of call; this header
// is what they share. It follows the Vulkan backend's organisation (src/vulkan/gl_state.hpp): the renderers do not change, and only the OpenGL call
// table of falcon/gfx/gl.hpp is implemented here.
//
// Coordinate convention: every vertex shader negates clip-space y on output (p.y = -p.y) and converts the clip-space depth from OpenGL's -w..w to
// Direct3D's 0..w. That gives every render target the same row order as an OpenGL framebuffer (row 0 is the bottom of the picture), so texture
// uploads, off-screen targets, screen-space UV passes and glReadPixels all behave as they do on OpenGL. Only the final copy to the swapchain
// flips the image over (the window's back buffer has its first row at the top).

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
#include <d3d11on12.h>
#include <d3d12.h>
#include <dxgi.h>
#include <dxgi1_4.h>

// windows.h defines MemoryBarrier as a macro; the GL call table has a function of that name.
#ifdef MemoryBarrier
#undef MemoryBarrier
#endif

#include "falcon/gfx/gl.hpp"

#include <array>

struct GLFWwindow;
#include <cstdint>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace falcon::d3d11 {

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

template <typename T>
void releaseObj(T*& p) {
    if (p != nullptr) {
        p->Release();
        p = nullptr;
    }
}

// ---- buffers ------------------------------------------------------------------------------------------------------------------------------------------------

struct GlBuffer {
    bool exists = false;
    GLsizeiptr size = 0;
    ID3D11Buffer* buffer = nullptr;
    bool shadowed = false;                // STREAM_DRAW: a host copy is kept (the indirect commands are read from it on the CPU)
    bool dynamic = false;                 // STREAM_DRAW: D3D11_USAGE_DYNAMIC, written per frame by Map (no UpdateSubresource of a DEFAULT buffer)
    std::vector<unsigned char> shadow;    // the contents, for a shadowed buffer
};

struct VertexAttrib {
    bool enabled = false;
    GLint size = 4;
    GLenum type = gl::FLOAT;
    bool normalized = false;
    GLsizei stride = 0;
    std::uintptr_t offset = 0;
    GLuint buffer = 0;
    GLuint divisor = 0;
};
constexpr int kMaxAttribs = 16;

struct GlVao {
    bool exists = false;
    VertexAttrib attribs[kMaxAttribs];
    GLuint elementBuffer = 0;
};

// ---- textures -----------------------------------------------------------------------------------------------------------------------------------------------

enum TexKind { Tex2D = 0, Tex2DArray = 1, Tex3D = 2, TexCube = 3 };

struct GlTexture {
    bool exists = false;
    bool kindKnown = false;
    TexKind kind = Tex2D;
    GLenum internalFormat = gl::RGBA8;
    int width = 0;
    int height = 0;
    int depth = 0;              // layers of an array, depth of a volume (6 for a cube)
    int levelsDefined = 0;
    int maxLevel = 1000;
    GLenum minFilter = 0x2702;  // NEAREST_MIPMAP_LINEAR, the initial value
    GLenum magFilter = gl::LINEAR;
    GLenum wrapS = 0x2901;      // REPEAT
    GLenum wrapT = 0x2901;
    GLenum wrapR = 0x2901;
    bool attachable = false;

    ID3D11Texture2D* texture = nullptr;      // 2D, 2D array and cube
    ID3D11Texture3D* texture3d = nullptr;    // 3D
    ID3D11ShaderResourceView* srv = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;   // a colour target
    ID3D11DepthStencilView* dsv = nullptr;   // a depth attachment
    DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
    int levels = 1;
    int layers = 1;
    bool created = false;
    bool depthFormat = false;
    bool mipGenerate = false;
    bool attachableColor = false;
    // Deferred clears/upgrades are not needed on D3D11: every call takes effect at once.
};

struct GlFramebuffer {
    bool exists = false;
    GLuint colorTexture = 0;
    GLuint depthTexture = 0;
};

// ---- programs -----------------------------------------------------------------------------------------------------------------------------------------------

struct StageInfo {
    struct Member {
        std::string name;
        std::uint32_t offset = 0;
        std::uint32_t size = 0;
    };
    struct Sampler {
        std::string name;
        std::uint32_t bind = 0;
        int kind = 0;  // 0: 2D, 1: 2D array, 2: 3D, 3: cube (the order of GlTexture's kinds)
    };
    std::vector<Member> members;   // the constant buffer's active variables
    std::uint32_t cbSize = 0;      // the constant buffer's size in bytes
    std::vector<Sampler> samplers;
    std::vector<std::uint32_t> inputs;  // vertex inputs' GL attribute locations
};

struct GlShader {
    bool exists = false;
    GLenum type = 0;
    std::string source;
    std::vector<unsigned char> bytecode;
    StageInfo info;
    bool compiled = false;
    std::string log;
};

struct GlProgram {
    bool exists = false;
    std::vector<GLuint> attached;
    bool linked = false;
    std::string log;
    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* ps = nullptr;
    std::vector<unsigned char> vsBytecode;
    StageInfo vsInfo;
    StageInfo fsInfo;
    struct Uniform {
        std::string name;
        int vsOffset = -1;
        int fsOffset = -1;
    };
    std::vector<Uniform> uniforms;
    struct Sampler {
        std::string name;
        std::uint32_t bind = 0;
        int kind = 0;
        int unit = 0;  // the texture unit glUniform1i named
    };
    std::vector<Sampler> samplers;
    std::vector<std::uint32_t> inputs;
    std::vector<unsigned char> vsBlock;
    std::vector<unsigned char> fsBlock;
    bool vsDirty = true;
    bool fsDirty = true;
    ID3D11Buffer* vsCb = nullptr;
    ID3D11Buffer* fsCb = nullptr;
    // The input layouts made for this program, one per arrangement of its attributes. A few at most: found by comparing a fixed-size key.
    struct LayoutKey {
        std::array<std::uint32_t, kMaxAttribs * 3> words{};  // per input: format, offset, and the slot it reads (with the slot's stride and step rate)
        bool operator==(const LayoutKey&) const = default;
    };
    std::vector<std::pair<LayoutKey, ID3D11InputLayout*>> layouts;
};

// ---- the state ----------------------------------------------------------------------------------------------------------------------------------------------

struct Unit {
    GLuint texture[4] = {};
};

// The target the game is drawing on: the window's picture or a texture.
struct Target {
    bool isBackbuffer = true;
    GlTexture* texture = nullptr;
    ID3D11Texture2D* color = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    ID3D11DepthStencilView* dsv = nullptr;
    DXGI_FORMAT colorFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
    int width = 0;
    int height = 0;
    bool hasDepth = false;
};

struct GlState {
    // objects (by id; an id is never given out twice)
    std::vector<GlBuffer> buffers = std::vector<GlBuffer>(1);
    std::vector<GlVao> vaos = std::vector<GlVao>(1);
    std::vector<GlTexture> textures = std::vector<GlTexture>(1);
    std::vector<GlFramebuffer> framebuffers = std::vector<GlFramebuffer>(1);
    std::vector<GlShader> shaders = std::vector<GlShader>(1);
    std::vector<GlProgram> programs = std::vector<GlProgram>(1);
    std::vector<GLuint> queryIds = std::vector<GLuint>(1);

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
    double depthRangeNear = 0.0;
    double depthRangeFar = 1.0;
    GLint viewport[4] = {0, 0, 0, 0};
    GLint scissor[4] = {0, 0, 0, 0};
    float clearColor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    GLint unpackAlignment = 4;
    GLint packAlignment = 4;
    bool viewportSet = false;

    GLuint dummyTextures[4] = {};
    ID3D11Buffer* zeroBuffer = nullptr;

    // state-object caches (never released until stop)
    std::unordered_map<std::uint64_t, ID3D11RasterizerState*> rasterStates;
    std::unordered_map<std::uint64_t, ID3D11DepthStencilState*> depthStates;
    std::unordered_map<std::uint64_t, ID3D11BlendState*> blendStates;
    std::unordered_map<std::uint64_t, ID3D11SamplerState*> samplerStates;
};

[[nodiscard]] GlState& gls();

// The implementations of the GL functions, one for every entry of gl.hpp's lists (they are put into gl:: by installGlFunctions).
namespace glemu {
#define FALCON_GLEMU_DECLARE(ret, name, args) ret name args;
FALCON_GL_FUNCTIONS(FALCON_GLEMU_DECLARE)
FALCON_GL_OPTIONAL_FUNCTIONS(FALCON_GLEMU_DECLARE)
#undef FALCON_GLEMU_DECLARE
}  // namespace glemu

// ---- shared between the d3d11_*.cpp files -------------------------------------------------------------------------------------------------------------------

void installGlFunctions();
void resetGlState();

// core (d3d11_core.cpp): device, swapchain, window-sized back buffer, targets
[[nodiscard]] ID3D11Device* device();
[[nodiscard]] ID3D11DeviceContext* ctx();
[[nodiscard]] bool deviceActive();
[[nodiscard]] const std::string& deviceDescription();
[[nodiscard]] std::string apiVersionText();
// Makes the window-sized back buffer (colour and depth) when its size changed; false when there is nothing to draw on.
[[nodiscard]] bool ensureBackbuffer();
[[nodiscard]] bool currentTarget(Target& out);
void bindTarget(const Target& t);
void destroyTargetResources();
// Full-window blit of the back buffer's colour texture to the swapchain (the one vertical flip) and Present.
void presentBackbuffer();
void setSwapchainVsync(bool vsync);
void markSwapchainDirty();
void createBlitObjects();
void destroyBlitObjects();
void applyViewportAndScissor(const Target& t);
// Draws a fullscreen triangle over the current target (the blit/clear shaders).
void drawFullscreenBlit(ID3D11ShaderResourceView* source, ID3D11RenderTargetView* rtv);
void clearTarget(const Target& t, bool color, bool depth);

// buffers (d3d11_buffers.cpp)
[[nodiscard]] GlBuffer* bufferPtr(GLuint id);
[[nodiscard]] GLuint* bindingOf(GLenum target);
void destroyBufferObjects();

// textures (d3d11_textures.cpp)
[[nodiscard]] GlTexture* texturePtr(GLuint id);
[[nodiscard]] bool ensureTextureImage(GlTexture& t);
[[nodiscard]] ID3D11ShaderResourceView* textureView(GlTexture& t);
[[nodiscard]] ID3D11SamplerState* samplerFor(const GlTexture& t);
void createDummyTextures();
void destroyTextureObjects();

// programs (d3d11_programs.cpp)
[[nodiscard]] GlProgram* programPtr(GLuint id);
[[nodiscard]] bool buildShaderStage(GLenum type, const std::string& source, std::vector<unsigned char>& bytecode, StageInfo& info, std::string& log);
[[nodiscard]] bool reflectStage(const std::vector<unsigned char>& bytecode, bool vertex, StageInfo& info, std::string& log);
[[nodiscard]] ID3D11InputLayout* inputLayoutFor(GlProgram& p, const GlVao& vao, std::uint32_t& slotCount, std::array<ID3D11Buffer*, kMaxAttribs>& buffers,
                                                 std::array<UINT, kMaxAttribs>& strides);
void destroyProgramObjects();

// draw (d3d11_draw.cpp)

// shaders (d3d11_shaders.cpp)
[[nodiscard]] const char* hlslSourceFor(const std::string& name);

// programs (d3d11_programs.cpp): D3DCompile/D3DReflect are loaded from d3dcompiler_47.dll (43 as a fallback)
[[nodiscard]] bool compileHlsl(const char* source, const char* entry, bool vertex, const std::vector<std::pair<std::string, std::string>>& macros,
                               std::vector<unsigned char>& bytecode, std::string& log);

// backend row (d3d11_backend.cpp wraps these)
bool d3d11Usable(std::string* reason);
bool d3d11Start(GLFWwindow* window, bool presentable, bool vsync, std::string& reason);
// The same renderer on a Direct3D 12 device and command queue, through D3D11On12.
bool d3d12Usable(std::string* reason);
bool d3d12Start(GLFWwindow* window, bool presentable, bool vsync, std::string& reason);
void d3d11Stop();
bool d3d11Active();
void d3d11Present();
void d3d11SetVsync(bool vsync);
void d3d11Resized();
std::string d3d11DeviceName();
std::string d3d11ApiVersion();

}  // namespace falcon::d3d11
