#pragma once

// The software renderer: the OpenGL call table of falcon/gfx/gl.hpp implemented on the CPU. No graphics API, no SSE requirement, nothing newer than
// what Windows 2000 has. Shaders are not compiled: each "// vk: <name>" program has a C++ twin in sw_raster.cpp (a change to a GLSL source needs the same change there).

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "falcon/gfx/gl.hpp"

namespace falcon::software {

struct Level {
    int width = 0, height = 0, depth = 1;
    std::vector<std::uint32_t> color;  // R in the low byte; rows bottom-up as OpenGL counts them
    std::vector<float> z;              // depth textures
};

struct Texture {
    std::vector<Level> levels;
    gl::GLenum minFilter = gl::NEAREST_MIPMAP_LINEAR;
    gl::GLenum magFilter = gl::LINEAR;
    gl::GLenum wrapS = gl::REPEAT, wrapT = gl::REPEAT;
    int maxLevel = 1000;
};

enum class Program : unsigned char { None, Gui, Panorama, Blur, Arm, Entity, Lod, World, Sky, Lines, Cracks, Sprite };

enum Uniform : int {
    uProjection, uView, uViewProj, uProj, uTexture, uCutoff, uSky, uInput, uInSize, uBlurDir, uRadius, uSkin, uLight, uTint, uHurt, uFogColor, uFogRange, uEnvFog,
    uOffset, uCell, uHoleOrigin, uHoleRadius2, uTex, uLightmap, uInstanced, uFade, uAlphaCut, uGamma, uHeldLight, uHeldOrigin, uHeldOn, uEndSky, uEndPortal,
    uEndTime, uEndPortalLayer, uEndGatewayLayer, uForward, uRight, uUp, uTan, uHorizon, uZenith, uSunDir, uAngle, uStars, uGlow, uMoon, uCelestial,
    uPicture, uPictures, uFullbright, kUniformCount
};

struct UniformValue {
    float f[16] = {};
    int i = 0;  // a sampler's texture unit
};

// What the fragment shaders read of a uniform (no fragment shader takes a matrix): a draw call keeps this much of each, not sixteen floats.
struct FragUniform {
    float f[4] = {};
    int i = 0;
};

inline constexpr int kMaxVaryings = 16;

struct Vertex {
    float pos[4] = {0, 0, 0, 1};
    float v[kMaxVaryings] = {};
    float flat[3] = {};
};

// Everything a fragment needs, copied per draw call: the pixels are filled later, by several threads.
struct DrawState {
    Program program = Program::None;
    std::array<FragUniform, kUniformCount> u{};
    std::array<const Texture*, kUniformCount> sampler{};
    bool alphaTest = true;  // false: the NO_ALPHA_TEST world variant
    bool lightLut = false;
    bool blend = false, depthTest = false, depthWrite = true;
    gl::GLenum depthFunc = gl::LESS;
    gl::GLenum srcRgb = gl::ONE, dstRgb = gl::ZERO, srcA = gl::ONE, dstA = gl::ZERO;
    float depthNear = 0.0f, depthFar = 1.0f;
    int clip[4] = {0, 0, 0, 0};  // viewport, scissor and target combined: x0, y0, x1, y1
};

struct Target {
    std::uint32_t* color = nullptr;
    float* depth = nullptr;
    int width = 0, height = 0;
};

// sw_raster.cpp
struct TriBuffer;  // set-up triangles; one per thread while a draw call is being turned into triangles
void setTarget(const Target& target);
void addState(const DrawState& state);
TriBuffer* acquireBuffer();                  // (main thread) an empty buffer, valid until the next flush()
void commitBuffer(const TriBuffer* buffer);  // (main thread) queues a filled buffer; buffers are drawn in the order they are committed
// Both read the state the last addState() added, and write into their buffer only: any number of threads may call them, each with its own buffer.
void addTriangle(TriBuffer& out, const Vertex& a, const Vertex& b, const Vertex& c, const float viewport[4], int cull, bool frontCcw);  // cull: 0 none, 1 back faces
void addLine(TriBuffer& out, const Vertex& a, const Vertex& b, const float viewport[4]);
void flush();
// Runs run(context, 0 .. count-1) on the worker threads and the calling thread, and returns when all are done. Not reentrant.
void parallelFor(int count, void (*run)(void*, int), void* context);
int threadCount();
void startWorkers();
void stopWorkers();

// sw_present.cpp
bool openPresenter(void* glfwWindow, std::string& reason);
void presentImage(const std::uint32_t* pixels, int width, int height, int windowWidth, int windowHeight);
void closePresenter();

// sw_gl.cpp
void installGlFunctions();
void clearGlFunctions();
void resizeDefaultTarget(int windowWidth, int windowHeight);
void presentDefaultTarget(int windowWidth, int windowHeight);

}  // namespace falcon::software
