#include "d3d9_state.hpp"

#include "d3d9_shaders.hpp"

#include <d3dcompiler.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace falcon::d3d9 {

namespace {

// D3DCompile is loaded from the runtime compiler DLL: d3dcompiler_47.dll on Windows 8.1 and newer, d3dcompiler_43.dll on Windows 7 and XP (on XP it comes
// with the DirectX End-User Runtime). Nothing is linked against either.
pD3DCompile g_compile = nullptr;
HMODULE g_compilerModule = nullptr;

int kindWidth(UniformKind kind) {
    switch (kind) {
        case kFloat: return 1;
        case kVec2: return 2;
        case kVec3: return 3;
        case kVec4: return 4;
        case kMat4: return 16;
        default: return 0;
    }
}

bool isSampler(UniformKind kind) { return kind == kSampler2D || kind == kSampler2DArray || kind == kSampler3D || kind == kSamplerCube; }

GlShader* shaderPtr(GLuint id) {
    auto& all = gls().shaders;
    return id != 0 && id < all.size() && all[id].exists ? &all[id] : nullptr;
}

void writeUniform(GlProgram& p, GLint location, const float* data, int count) {
    if (p.pair == nullptr || location < 0 || location >= p.pair->uniformCount) return;
    const UniformDef& def = p.pair->uniforms[location];
    const int width = kindWidth(def.kind);
    if (width <= 0) return;
    const int n = std::min(count, width);
    const int base = def.reg * 4;
    if (base + n > static_cast<int>(p.regs.size())) return;
    const std::size_t bytes = static_cast<std::size_t>(n) * sizeof(float);
    if (std::memcmp(p.regs.data() + base, data, bytes) == 0) return;  // (most uniforms are set to what they already are)
    std::memcpy(p.regs.data() + base, data, bytes);
}

bool compileShader(const ShaderPair& pair, bool vertex, std::uint32_t specMask, GlShader& sh) {
    Device& d = device();
    if (g_compile == nullptr) {
        sh.log = "no Direct3D shader compiler (d3dcompiler_47.dll / d3dcompiler_43.dll)";
        return false;
    }
    const std::string hlsl = stageHlsl(pair, vertex, d.sm2);
    D3D_SHADER_MACRO macros[4] = {};
    int macroCount = 0;
    if (!vertex && std::strcmp(pair.name, "world") == 0) {
        if ((specMask & 1u) != 0) macros[macroCount++] = {"LIGHT_LUT", "1"};
        if ((specMask & 2u) != 0) macros[macroCount++] = {"FLAT_NORMAL", "1"};
        if ((specMask & 4u) != 0) macros[macroCount++] = {"NO_ALPHA_TEST", "1"};
    }
    ID3DBlob* blob = nullptr;
    ID3DBlob* errors = nullptr;
    const HRESULT hr = g_compile(hlsl.c_str(), hlsl.size(), pair.name, macros, nullptr, "main", d.sm2 ? (vertex ? "vs_2_0" : "ps_2_0") : (vertex ? "vs_3_0" : "ps_3_0"),
                                 D3DCOMPILE_OPTIMIZATION_LEVEL1, 0, &blob, &errors);
    if (FAILED(hr) || blob == nullptr) {
        sh.log = std::string("Direct3D shader '") + pair.name + (vertex ? ".vert" : ".frag") + "' failed to compile";
        if (errors != nullptr) {
            sh.log += ": ";
            sh.log.append(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize());
            errors->Release();
        }
        if (blob != nullptr) blob->Release();
        return false;
    }
    if (errors != nullptr) errors->Release();
    HRESULT created;
    if (vertex) {
        created = d.dev->CreateVertexShader(static_cast<const DWORD*>(blob->GetBufferPointer()), &sh.vs);
    } else {
        created = d.dev->CreatePixelShader(static_cast<const DWORD*>(blob->GetBufferPointer()), &sh.ps);
    }
    blob->Release();
    if (FAILED(created) || (vertex && sh.vs == nullptr) || (!vertex && sh.ps == nullptr)) {
        sh.log = std::string("Direct3D refused the compiled shader '") + pair.name + (vertex ? ".vert" : ".frag") + "'";
        return false;
    }
    return true;
}

void releaseProgram(GlProgram& p) {
    // (a program holds its own reference: glDeleteShader right after glLinkProgram may release the shader object's)
    if (p.vs != nullptr) p.vs->Release();
    if (p.ps != nullptr) p.ps->Release();
    p = GlProgram{};
}

}  // namespace

bool compilerAvailable(std::string* reason) {
    if (g_compile != nullptr) return true;
    const wchar_t* names[2] = {L"d3dcompiler_47.dll", L"d3dcompiler_43.dll"};
    for (const wchar_t* name : names) {
        HMODULE module = LoadLibraryW(name);
        if (module == nullptr) continue;
        const auto fn = reinterpret_cast<pD3DCompile>(reinterpret_cast<void*>(GetProcAddress(module, "D3DCompile")));
        if (fn != nullptr) {
            g_compilerModule = module;
            g_compile = fn;
            return true;
        }
        FreeLibrary(module);
    }
    if (reason != nullptr) *reason = "no Direct3D shader compiler (neither d3dcompiler_47.dll nor d3dcompiler_43.dll could be loaded)";
    return false;
}

GlProgram* programPtr(GLuint id) {
    auto& all = gls().programs;
    return id != 0 && id < all.size() && all[id].exists ? &all[id] : nullptr;
}

void releaseShaderObjects() {
    for (GlShader& sh : gls().shaders) {
        if (sh.vs != nullptr) sh.vs->Release();
        if (sh.ps != nullptr) sh.ps->Release();
        sh.vs = nullptr;
        sh.ps = nullptr;
    }
    for (GlProgram& p : gls().programs) releaseProgram(p);
}

namespace glemu {

GLuint CreateShader(GLenum type) {
    auto& all = gls().shaders;
    all.emplace_back();
    all.back().exists = true;
    all.back().type = type;
    return static_cast<GLuint>(all.size() - 1);
}

void ShaderSource(GLuint shader, GLsizei count, const GLchar* const* strings, const GLint* lengths) {
    GlShader* sh = shaderPtr(shader);
    if (sh == nullptr) return;
    sh->source.clear();
    for (GLsizei i = 0; i < count; ++i) {
        if (lengths != nullptr && lengths[i] >= 0) sh->source.append(strings[i], static_cast<std::size_t>(lengths[i]));
        else sh->source.append(strings[i]);
    }
}

void CompileShader(GLuint shader) {
    GlShader* sh = shaderPtr(shader);
    if (sh == nullptr) return;
    const bool vertex = sh->type == gl::VERTEX_SHADER;
    std::string why;
    sh->pair = findShaderPair(sh->source, vertex, sh->specMask, why);
    if (sh->pair == nullptr) {
        sh->compiled = false;
        sh->log = why;
        return;
    }
    sh->compiled = compileShader(*sh->pair, vertex, sh->specMask, *sh);
}

void GetShaderiv(GLuint shader, GLenum name, GLint* out) {
    GlShader* sh = shaderPtr(shader);
    if (sh == nullptr || out == nullptr) return;
    if (name == gl::COMPILE_STATUS) *out = sh->compiled ? 1 : 0;
    else if (name == gl::INFO_LOG_LENGTH) *out = static_cast<GLint>(sh->log.size() + 1);
}

void GetShaderInfoLog(GLuint shader, GLsizei size, GLsizei* length, GLchar* log) {
    GlShader* sh = shaderPtr(shader);
    if (sh == nullptr || log == nullptr || size <= 0) return;
    const std::size_t n = std::min(sh->log.size(), static_cast<std::size_t>(size - 1));
    std::memcpy(log, sh->log.data(), n);
    log[n] = '\0';
    if (length != nullptr) *length = static_cast<GLsizei>(n);
}

void DeleteShader(GLuint shader) {
    if (GlShader* sh = shaderPtr(shader)) {
        if (sh->vs != nullptr) sh->vs->Release();
        if (sh->ps != nullptr) sh->ps->Release();
        *sh = GlShader{};
    }
}

GLuint CreateProgram() {
    auto& all = gls().programs;
    all.emplace_back();
    all.back().exists = true;
    return static_cast<GLuint>(all.size() - 1);
}

void AttachShader(GLuint program, GLuint shader) {
    if (GlProgram* p = programPtr(program)) p->attached.push_back(shader);
}

void BindAttribLocation(GLuint, GLuint, const GLchar*) {}
void BindFragDataLocation(GLuint, GLuint, const GLchar*) {}

void LinkProgram(GLuint program) {
    GlProgram* p = programPtr(program);
    if (p == nullptr) return;
    p->linked = false;
    p->log.clear();
    p->vs = nullptr;
    p->ps = nullptr;
    p->pair = nullptr;
    const ShaderPair* pair = nullptr;
    std::uint32_t spec = 0;
    for (const GLuint id : p->attached) {
        GlShader* sh = shaderPtr(id);
        if (sh == nullptr || !sh->compiled) continue;
        if (sh->type == gl::VERTEX_SHADER) p->vs = sh->vs;
        else p->ps = sh->ps;
        if (pair == nullptr) pair = sh->pair;
        spec |= sh->specMask;
    }
    if (p->vs == nullptr || p->ps == nullptr || pair == nullptr) {
        p->log = "a program needs a compiled vertex shader and a compiled fragment shader";
        return;
    }
    p->vs->AddRef();
    p->ps->AddRef();
    p->pair = pair;
    p->specMask = spec;
    int maxReg = 0;
    for (int i = 0; i < pair->uniformCount; ++i) {
        const UniformDef& def = pair->uniforms[i];
        if (isSampler(def.kind)) continue;
        maxReg = std::max(maxReg, def.reg + std::max(1, kindWidth(def.kind) / 4));
    }
    p->regCount = std::max(maxReg, 1);
    p->regs.assign(static_cast<std::size_t>(p->regCount) * 4, 0.0f);
    for (int& unit : p->samplerUnit) unit = 0;
    p->linked = true;
}

void GetProgramiv(GLuint program, GLenum name, GLint* out) {
    GlProgram* p = programPtr(program);
    if (p == nullptr || out == nullptr) return;
    if (name == gl::LINK_STATUS) *out = p->linked ? 1 : 0;
    else if (name == gl::INFO_LOG_LENGTH) *out = static_cast<GLint>(p->log.size() + 1);
}

void GetProgramInfoLog(GLuint program, GLsizei size, GLsizei* length, GLchar* log) {
    GlProgram* p = programPtr(program);
    if (p == nullptr || log == nullptr || size <= 0) return;
    const std::size_t n = std::min(p->log.size(), static_cast<std::size_t>(size - 1));
    std::memcpy(log, p->log.data(), n);
    log[n] = '\0';
    if (length != nullptr) *length = static_cast<GLsizei>(n);
}

void DeleteProgram(GLuint program) {
    GlState& s = gls();
    if (GlProgram* p = programPtr(program)) releaseProgram(*p);
    if (s.program == program) s.program = 0;
}

void UseProgram(GLuint program) { gls().program = program; }

GLint GetUniformLocation(GLuint program, const GLchar* name) {
    GlProgram* p = programPtr(program);
    if (p == nullptr || !p->linked || p->pair == nullptr || name == nullptr) return -1;
    for (int i = 0; i < p->pair->uniformCount; ++i) {
        const UniformDef& def = p->pair->uniforms[i];
        if (def.kind == kSystemArray) continue;
        if (std::strcmp(def.name, name) == 0) return i;
    }
    return -1;
}

void Uniform1i(GLint location, GLint value) {
    GlProgram* p = programPtr(gls().program);
    if (p == nullptr || p->pair == nullptr || location < 0 || location >= p->pair->uniformCount) return;
    const UniformDef& def = p->pair->uniforms[location];
    if (isSampler(def.kind)) {
        if (def.reg >= 0 && def.reg < 8) p->samplerUnit[def.reg] = value;
        return;
    }
    const float v = static_cast<float>(value);
    writeUniform(*p, location, &v, 1);
}

void Uniform2i(GLint location, GLint x, GLint y) {
    const float v[2] = {static_cast<float>(x), static_cast<float>(y)};
    if (GlProgram* p = programPtr(gls().program)) writeUniform(*p, location, v, 2);
}

void Uniform1f(GLint location, GLfloat x) {
    if (GlProgram* p = programPtr(gls().program)) writeUniform(*p, location, &x, 1);
}

void Uniform2f(GLint location, GLfloat x, GLfloat y) {
    const GLfloat v[2] = {x, y};
    if (GlProgram* p = programPtr(gls().program)) writeUniform(*p, location, v, 2);
}

void Uniform3f(GLint location, GLfloat x, GLfloat y, GLfloat z) {
    const GLfloat v[3] = {x, y, z};
    if (GlProgram* p = programPtr(gls().program)) writeUniform(*p, location, v, 3);
}

void Uniform4f(GLint location, GLfloat x, GLfloat y, GLfloat z, GLfloat w) {
    const GLfloat v[4] = {x, y, z, w};
    if (GlProgram* p = programPtr(gls().program)) writeUniform(*p, location, v, 4);
}

void UniformMatrix4fv(GLint location, GLsizei count, GLboolean transpose, const GLfloat* value) {
    if (count < 1 || value == nullptr) return;
    GLfloat m[16];
    std::memcpy(m, value, sizeof m);
    if (transpose != 0) {
        for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 4; ++c) m[c * 4 + r] = value[r * 4 + c];
        }
    }
    if (GlProgram* p = programPtr(gls().program)) writeUniform(*p, location, m, 16);
}

}  // namespace glemu

}  // namespace falcon::d3d9
