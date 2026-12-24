#pragma once

// The HLSL twins of the game's GLSL shaders, compiled at run time with D3DCompile to vs_3_0 / ps_3_0, or vs_2_0 / ps_2_0 with simpler sources where those do not fit (the same "// vk: <name>" line chooses the twin, as for the
// Vulkan shaders). Each pair also carries the constant-register layout: which uniform lives in which cN, and which sampler in which sN. The HLSL sources and the
// tables must agree on those numbers; they are written side by side in d3d9_shaders.cpp.

#include <cstdint>
#include <string>

namespace falcon::d3d9 {

enum UniformKind {
    kFloat = 0,
    kVec2,
    kVec3,
    kVec4,
    kMat4,
    kSampler2D,
    kSampler2DArray,
    kSampler3D,
    kSamplerCube,
    kSystemArray,  // the flattened block atlas' layout (columns, tile size, 1 / atlas size, last mip level), filled by the backend before each draw
};

struct UniformDef {
    const char* name;
    int reg;  // constant register for the value kinds, sampler register for the sampler kinds
    UniformKind kind;
};

struct ShaderTwin {
    bool vertex = false;
    const char* hlsl = "";  // may contain @ARRAYREG@: replaced by the pair's constant register of the system array entry
};

struct ShaderPair {
    const char* name;  // the "// vk:" tag without the extension
    ShaderTwin vertex;
    ShaderTwin fragment;
    const UniformDef* uniforms = nullptr;
    int uniformCount = 0;
    const char* inputs = "";   // the vertex attribute locations the vertex shader reads, as digits ("0123"); empty for the full-screen triangle
    bool fullscreen = false;   // the vertex shader is the generated triangle of the sky and blur passes (its input is the vertex number)
    int arrayParamReg = -1;    // the register of the kSystemArray entry, -1 when the pair has none
};

// The twin of a tagged shader source, or null (with `why`) when this backend has none for it.
[[nodiscard]] const ShaderPair* findShaderPair(const std::string& source, bool vertex, std::uint32_t& specMask, std::string& why);
// The HLSL text of one stage of a pair, with the system array register filled in.
[[nodiscard]] std::string stageHlsl(const ShaderPair& pair, bool vertex, bool sm2);

}  // namespace falcon::d3d9
