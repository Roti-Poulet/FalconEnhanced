#include "d3d11_state.hpp"

#include <d3d11shader.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <unordered_map>

namespace falcon::d3d11 {

namespace {

using CompileFn = HRESULT(WINAPI*)(const void*, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
using ReflectFn = HRESULT(WINAPI*)(const void*, SIZE_T, REFIID, void**);

struct Compiler {
    HMODULE module = nullptr;
    CompileFn compile = nullptr;
    ReflectFn reflect = nullptr;
    bool tried = false;
    std::string error;
};

Compiler& compiler() {
    static Compiler c;
    if (!c.tried) {
        c.tried = true;
        const char* names[] = {"d3dcompiler_47.dll", "d3dcompiler_43.dll"};
        for (const char* name : names) {
            HMODULE module = LoadLibraryA(name);
            if (module == nullptr) continue;
            c.compile = reinterpret_cast<CompileFn>(reinterpret_cast<void*>(GetProcAddress(module, "D3DCompile")));
            c.reflect = reinterpret_cast<ReflectFn>(reinterpret_cast<void*>(GetProcAddress(module, "D3DReflect")));
            if (c.compile != nullptr && c.reflect != nullptr) {
                c.module = module;
                break;
            }
            FreeLibrary(module);
            c.compile = nullptr;
            c.reflect = nullptr;
        }
        if (c.compile == nullptr || c.reflect == nullptr) c.error = "neither d3dcompiler_47.dll nor d3dcompiler_43.dll was found";
    }
    return c;
}

struct CbMember {
    std::string name;
    std::uint32_t offset = 0;
    std::uint32_t size = 0;
};

GlShader* shaderPtr(GLuint id) {
    auto& all = gls().shaders;
    return id != 0 && id < all.size() && all[id].exists ? &all[id] : nullptr;
}

void releaseProgram(GlProgram& p) {
    releaseObj(p.vs);
    releaseObj(p.ps);
    releaseObj(p.vsCb);
    releaseObj(p.fsCb);
    for (auto& [key, layout] : p.layouts) releaseObj(layout);
    p.layouts.clear();
    p = GlProgram{};
}

// The "// vk: <name>" line every shader source carries.
std::string twinName(const std::string& source) {
    const std::string tag = "// vk:";
    const std::size_t at = source.find(tag);
    if (at == std::string::npos) return {};
    std::size_t from = at + tag.size();
    while (from < source.size() && source[from] == ' ') ++from;
    std::size_t to = from;
    while (to < source.size() && source[to] != '\n' && source[to] != '\r' && source[to] != ' ') ++to;
    return source.substr(from, to - from);
}

std::uint32_t typeSize(GLenum type) {
    switch (type) {
        case gl::FLOAT: return 4;
        case gl::SHORT:
        case gl::UNSIGNED_SHORT: return 2;
        default: return 1;
    }
}

// What a vertex attribute reads as. Non-normalized integer formats keep their integer values: a shader that wants them as numbers declares the
// input as int4 (Direct3D does not convert integer vertex data to float; a float input would read zero).
DXGI_FORMAT attribFormat(GLenum type, int size, bool normalized) {
    const int i = std::clamp(size, 1, 4) - 1;
    if (type == gl::FLOAT) {
        static const DXGI_FORMAT floats[4] = {DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32G32_FLOAT, DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_R32G32B32A32_FLOAT};
        return floats[i];
    }
    if (type == gl::UNSIGNED_BYTE) {
        static const DXGI_FORMAT unorm[4] = {DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8G8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM};
        static const DXGI_FORMAT uint_[4] = {DXGI_FORMAT_R8_UINT, DXGI_FORMAT_R8G8_UINT, DXGI_FORMAT_R8G8B8A8_UINT, DXGI_FORMAT_R8G8B8A8_UINT};
        return normalized ? unorm[i] : uint_[i];
    }
    if (type == gl::SHORT || type == 0x1400 /* GL_BYTE */) {
        static const DXGI_FORMAT snorm[4] = {DXGI_FORMAT_R16_SNORM, DXGI_FORMAT_R16G16_SNORM, DXGI_FORMAT_R16G16B16A16_SNORM, DXGI_FORMAT_R16G16B16A16_SNORM};
        static const DXGI_FORMAT sint[4] = {DXGI_FORMAT_R16_SINT, DXGI_FORMAT_R16G16_SINT, DXGI_FORMAT_R16G16B16A16_SINT, DXGI_FORMAT_R16G16B16A16_SINT};
        return normalized ? snorm[i] : sint[i];
    }
    if (type == gl::UNSIGNED_SHORT) {
        static const DXGI_FORMAT unorm[4] = {DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16G16_UNORM, DXGI_FORMAT_R16G16B16A16_UNORM, DXGI_FORMAT_R16G16B16A16_UNORM};
        static const DXGI_FORMAT uint_[4] = {DXGI_FORMAT_R16_UINT, DXGI_FORMAT_R16G16_UINT, DXGI_FORMAT_R16G16B16A16_UINT, DXGI_FORMAT_R16G16B16A16_UINT};
        return normalized ? unorm[i] : uint_[i];
    }
    static const DXGI_FORMAT floats[4] = {DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32G32_FLOAT, DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_R32G32B32A32_FLOAT};
    return floats[i];
}

void writeUniform(GLint location, const void* data, std::uint32_t bytes) {
    GlProgram* p = programPtr(gls().program);
    if (p == nullptr || location < 0 || static_cast<std::size_t>(location) >= p->uniforms.size()) return;
    const GlProgram::Uniform& u = p->uniforms[static_cast<std::size_t>(location)];
    if (u.vsOffset >= 0 && static_cast<std::size_t>(u.vsOffset) + bytes <= p->vsBlock.size()) {
        if (std::memcmp(p->vsBlock.data() + u.vsOffset, data, bytes) != 0) {
            std::memcpy(p->vsBlock.data() + u.vsOffset, data, bytes);
            p->vsDirty = true;
        }
    }
    if (u.fsOffset >= 0 && static_cast<std::size_t>(u.fsOffset) + bytes <= p->fsBlock.size()) {
        if (std::memcmp(p->fsBlock.data() + u.fsOffset, data, bytes) != 0) {
            std::memcpy(p->fsBlock.data() + u.fsOffset, data, bytes);
            p->fsDirty = true;
        }
    }
}

}  // namespace

GlProgram* programPtr(GLuint id) {
    auto& all = gls().programs;
    return id != 0 && id < all.size() && all[id].exists ? &all[id] : nullptr;
}

bool compileHlsl(const char* source, const char* entry, bool vertex, const std::vector<std::pair<std::string, std::string>>& macros,
                 std::vector<unsigned char>& bytecode, std::string& log) {
    Compiler& c = compiler();
    if (c.compile == nullptr) {
        log = "Direct3D 11 shader compiler: " + c.error;
        return false;
    }
    std::vector<D3D_SHADER_MACRO> defs;
    defs.reserve(macros.size() + 1);
    for (const auto& [name, value] : macros) {
        D3D_SHADER_MACRO m = {};
        m.Name = name.c_str();
        m.Definition = value.c_str();
        defs.push_back(m);
    }
    D3D_SHADER_MACRO end = {};
    end.Name = nullptr;
    end.Definition = nullptr;
    defs.push_back(end);
    ID3DBlob* blob = nullptr;
    ID3DBlob* errors = nullptr;
    const char* target = vertex ? "vs_5_0" : "ps_5_0";
    const HRESULT hr = c.compile(source, std::strlen(source), "falcon", macros.empty() ? nullptr : defs.data(), nullptr, entry, target, 0, 0, &blob, &errors);
    if (FAILED(hr) || blob == nullptr) {
        log = errors != nullptr ? std::string(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize()) : std::string("shader compilation failed");
        releaseObj(errors);
        releaseObj(blob);
        return false;
    }
    releaseObj(errors);
    bytecode.assign(static_cast<const unsigned char*>(blob->GetBufferPointer()), static_cast<const unsigned char*>(blob->GetBufferPointer()) + blob->GetBufferSize());
    blob->Release();
    return true;
}

bool reflectStage(const std::vector<unsigned char>& bytecode, bool vertex, StageInfo& info, std::string& log) {
    Compiler& c = compiler();
    if (c.reflect == nullptr) {
        log = "Direct3D 11 shader reflector: " + c.error;
        return false;
    }
    info = StageInfo{};
    ID3D11ShaderReflection* refl = nullptr;
    const HRESULT hr = c.reflect(bytecode.data(), bytecode.size(), IID_ID3D11ShaderReflection, reinterpret_cast<void**>(&refl));
    if (FAILED(hr) || refl == nullptr) {
        log = "Direct3D 11 could not reflect a compiled shader";
        return false;
    }
    D3D11_SHADER_DESC desc = {};
    refl->GetDesc(&desc);
    for (UINT i = 0; i < desc.ConstantBuffers; ++i) {
        ID3D11ShaderReflectionConstantBuffer* cb = refl->GetConstantBufferByIndex(i);
        if (cb == nullptr) continue;
        D3D11_SHADER_BUFFER_DESC bd = {};
        if (FAILED(cb->GetDesc(&bd))) continue;
        if (bd.Type != D3D11_CT_CBUFFER && bd.Type != D3D11_CT_TBUFFER) continue;
        info.cbSize = std::max(info.cbSize, bd.Size);
        for (UINT v = 0; v < bd.Variables; ++v) {
            ID3D11ShaderReflectionVariable* var = cb->GetVariableByIndex(v);
            if (var == nullptr) continue;
            D3D11_SHADER_VARIABLE_DESC vd = {};
            if (FAILED(var->GetDesc(&vd)) || vd.Name == nullptr) continue;
            StageInfo::Member member;
            member.name = vd.Name;
            member.offset = vd.StartOffset;
            member.size = vd.Size;
            info.members.push_back(member);
        }
    }
    for (UINT i = 0; i < desc.BoundResources; ++i) {
        D3D11_SHADER_INPUT_BIND_DESC rb = {};
        if (FAILED(refl->GetResourceBindingDesc(i, &rb)) || rb.Name == nullptr) continue;
        if (rb.Type != D3D_SIT_TEXTURE) continue;
        int kind = 0;
        switch (rb.Dimension) {
            case D3D_SRV_DIMENSION_TEXTURE2DARRAY: kind = 1; break;
            case D3D_SRV_DIMENSION_TEXTURE3D: kind = 2; break;
            case D3D_SRV_DIMENSION_TEXTURECUBE: kind = 3; break;
            default: kind = 0; break;
        }
        StageInfo::Sampler sampler;
        sampler.name = rb.Name;
        sampler.bind = rb.BindPoint;
        sampler.kind = kind;
        info.samplers.push_back(sampler);
    }
    if (vertex) {
        for (UINT i = 0; i < desc.InputParameters; ++i) {
            D3D11_SIGNATURE_PARAMETER_DESC p = {};
            if (FAILED(refl->GetInputParameterDesc(i, &p)) || p.SemanticName == nullptr) continue;
            if (std::strcmp(p.SemanticName, "ATTR") != 0) continue;
            info.inputs.push_back(p.SemanticIndex);
        }
    }
    refl->Release();
    return true;
}

bool buildShaderStage(GLenum type, const std::string& source, std::vector<unsigned char>& bytecode, StageInfo& info, std::string& log) {
    const bool vertex = type == gl::VERTEX_SHADER;
    const std::string name = twinName(source);
    if (name.empty()) {
        log = "the shader has no \"// vk: <name>\" line, so there is no HLSL twin to use";
        return false;
    }
    const bool wantsVertex = name.size() > 5 && name.compare(name.size() - 5, 5, ".vert") == 0;
    if (wantsVertex != vertex) {
        log = "the shader is tagged '" + name + "' but is a " + (vertex ? "vertex" : "fragment") + " shader";
        return false;
    }
    const char* hlsl = hlslSourceFor(name);
    if (hlsl == nullptr) {
        log = "there is no Direct3D 11 shader '" + name + "' in this build";
        return false;
    }
    std::vector<std::pair<std::string, std::string>> macros;
    if (source.find("#define LIGHT_LUT") != std::string::npos) macros.emplace_back("LIGHT_LUT", "1");
    if (source.find("#define FLAT_NORMAL") != std::string::npos) macros.emplace_back("FLAT_NORMAL", "1");
    if (source.find("#define NO_ALPHA_TEST") != std::string::npos) macros.emplace_back("NO_ALPHA_TEST", "1");
    if (!compileHlsl(hlsl, "main", vertex, macros, bytecode, log)) return false;
    return reflectStage(bytecode, vertex, info, log);
}

ID3D11InputLayout* inputLayoutFor(GlProgram& p, const GlVao& vao, std::uint32_t& slotCount, std::array<ID3D11Buffer*, kMaxAttribs>& buffers,
                                  std::array<UINT, kMaxAttribs>& strides) {
    GlState& s = gls();
    struct SlotKey {
        GLuint buffer;
        GLsizei stride;
        GLuint divisor;
    };
    // (fixed arrays: this runs for every draw, and must not allocate)
    std::array<SlotKey, kMaxAttribs> keys{};
    std::size_t keyCount = 0;
    std::array<D3D11_INPUT_ELEMENT_DESC, kMaxAttribs> elements{};
    std::size_t elementCount = 0;
    GlProgram::LayoutKey key;
    for (const std::uint32_t location : p.inputs) {
        if (elementCount >= static_cast<std::size_t>(kMaxAttribs)) return nullptr;
        const VertexAttrib* a = location < static_cast<std::uint32_t>(kMaxAttribs) ? &vao.attribs[location] : nullptr;
        const GlBuffer* ab = a != nullptr ? bufferPtr(a->buffer) : nullptr;
        const bool usable = a != nullptr && a->enabled && ab != nullptr && ab->buffer != nullptr;
        SlotKey slotKey = {0, 16, 0};
        DXGI_FORMAT format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        UINT offset = 0;
        if (usable) {
            slotKey.buffer = a->buffer;
            slotKey.stride = a->stride != 0 ? a->stride : static_cast<GLsizei>(static_cast<std::uint32_t>(a->size) * typeSize(a->type));
            slotKey.divisor = a->divisor;
            format = attribFormat(a->type, a->size, a->normalized);
            offset = static_cast<UINT>(a->offset);
        }
        std::size_t slot = 0;
        for (; slot < keyCount; ++slot) {
            if (keys[slot].buffer == slotKey.buffer && keys[slot].stride == slotKey.stride && keys[slot].divisor == slotKey.divisor) break;
        }
        if (slot == keyCount) keys[keyCount++] = slotKey;
        D3D11_INPUT_ELEMENT_DESC& e = elements[elementCount];
        e.SemanticName = "ATTR";
        e.SemanticIndex = location;
        e.Format = format;
        e.InputSlot = static_cast<UINT>(slot);
        e.AlignedByteOffset = offset;
        e.InputSlotClass = slotKey.divisor > 0 ? D3D11_INPUT_PER_INSTANCE_DATA : D3D11_INPUT_PER_VERTEX_DATA;
        e.InstanceDataStepRate = slotKey.divisor > 0 ? slotKey.divisor : 0;
        // The layout depends on each slot's stride and step rate, not on which buffer object fills it: two tiles with the same format share one layout.
        // (the program fixes the locations, so they need no place in the key; a format is never 0, so an unused entry differs from a used one)
        key.words[elementCount * 3] = static_cast<std::uint32_t>(format) | (static_cast<std::uint32_t>(slot) << 16);
        key.words[elementCount * 3 + 1] = offset;
        key.words[elementCount * 3 + 2] = (static_cast<std::uint32_t>(slotKey.stride) & 0xFFFFu) | (slotKey.divisor << 16);
        ++elementCount;
    }

    slotCount = static_cast<std::uint32_t>(keyCount);
    for (std::size_t i = 0; i < keyCount; ++i) {
        if (keys[i].buffer != 0) {
            GlBuffer* b = bufferPtr(keys[i].buffer);
            buffers[i] = b != nullptr ? b->buffer : nullptr;
            strides[i] = static_cast<UINT>(keys[i].stride);
            if (buffers[i] == nullptr) {
                buffers[i] = s.zeroBuffer;
                strides[i] = 16;
            }
        } else {
            buffers[i] = s.zeroBuffer;
            strides[i] = 16;
        }
    }

    for (const auto& [known, layout] : p.layouts) {
        if (known == key) return layout;
    }
    if (elementCount == 0) return nullptr;
    ID3D11InputLayout* layout = nullptr;
    const HRESULT hr = device()->CreateInputLayout(elements.data(), static_cast<UINT>(elementCount), p.vsBytecode.data(), p.vsBytecode.size(), &layout);
    if (FAILED(hr) || layout == nullptr) return nullptr;
    p.layouts.emplace_back(key, layout);
    return layout;
}

void destroyProgramObjects() {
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
    std::string why;
    sh->compiled = buildShaderStage(sh->type, sh->source, sh->bytecode, sh->info, why);
    sh->log = sh->compiled ? std::string() : why;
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
    if (GlShader* sh = shaderPtr(shader)) *sh = GlShader{};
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

void LinkProgram(GLuint program) {
    GlProgram* p = programPtr(program);
    if (p == nullptr) return;
    releaseObj(p->vs);
    releaseObj(p->ps);
    releaseObj(p->vsCb);
    releaseObj(p->fsCb);
    for (auto& [key, layout] : p->layouts) releaseObj(layout);
    p->layouts.clear();
    p->linked = false;
    p->log.clear();
    GlShader* vs = nullptr;
    GlShader* fs = nullptr;
    for (const GLuint id : p->attached) {
        GlShader* sh = shaderPtr(id);
        if (sh == nullptr || !sh->compiled) continue;
        (sh->type == gl::VERTEX_SHADER ? vs : fs) = sh;
    }
    if (vs == nullptr || fs == nullptr) {
        p->log = "a program needs a compiled vertex shader and a compiled fragment shader";
        return;
    }
    if (FAILED(device()->CreateVertexShader(vs->bytecode.data(), vs->bytecode.size(), nullptr, &p->vs))) {
        p->log = "Direct3D 11 did not take the vertex shader";
        return;
    }
    if (FAILED(device()->CreatePixelShader(fs->bytecode.data(), fs->bytecode.size(), nullptr, &p->ps))) {
        p->log = "Direct3D 11 did not take the pixel shader";
        return;
    }
    p->vsInfo = vs->info;
    p->fsInfo = fs->info;
    p->vsBytecode = vs->bytecode;
    p->uniforms.clear();
    for (const StageInfo::Member& m : p->vsInfo.members) {
        GlProgram::Uniform u;
        u.name = m.name;
        u.vsOffset = static_cast<int>(m.offset);
        p->uniforms.push_back(u);
    }
    for (const StageInfo::Member& m : p->fsInfo.members) {
        bool found = false;
        for (GlProgram::Uniform& u : p->uniforms) {
            if (u.name == m.name) {
                u.fsOffset = static_cast<int>(m.offset);
                found = true;
                break;
            }
        }
        if (!found) {
            GlProgram::Uniform u;
            u.name = m.name;
            u.fsOffset = static_cast<int>(m.offset);
            p->uniforms.push_back(u);
        }
    }
    p->samplers.clear();
    for (const StageInfo::Sampler& s : p->fsInfo.samplers) {
        GlProgram::Sampler sampler;
        sampler.name = s.name;
        sampler.bind = s.bind;
        sampler.kind = s.kind;
        sampler.unit = 0;
        p->samplers.push_back(sampler);
    }
    for (const StageInfo::Sampler& s : p->vsInfo.samplers) {
        GlProgram::Sampler sampler;
        sampler.name = s.name;
        sampler.bind = s.bind;
        sampler.kind = s.kind;
        sampler.unit = 0;
        p->samplers.push_back(sampler);
    }
    p->inputs = p->vsInfo.inputs;
    const auto round16 = [](std::uint32_t n) { return n == 0 ? 0u : (n + 15u) & ~15u; };
    p->vsBlock.assign(round16(p->vsInfo.cbSize), 0);
    p->fsBlock.assign(round16(p->fsInfo.cbSize), 0);
    p->vsDirty = true;
    p->fsDirty = true;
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

// (The HLSL shaders name their inputs ATTR<location>: the GL binding calls are for the OpenGL 3.1 path.)
void BindAttribLocation(GLuint, GLuint, const GLchar*) {}
void BindFragDataLocation(GLuint, GLuint, const GLchar*) {}

GLint GetUniformLocation(GLuint program, const GLchar* name) {
    GlProgram* p = programPtr(program);
    if (p == nullptr || !p->linked || name == nullptr) return -1;
    for (std::size_t i = 0; i < p->uniforms.size(); ++i) {
        if (p->uniforms[i].name == name) return static_cast<GLint>(i);
    }
    for (std::size_t i = 0; i < p->samplers.size(); ++i) {
        if (p->samplers[i].name == name) return static_cast<GLint>(p->uniforms.size() + i);
    }
    return -1;
}

void Uniform1i(GLint location, GLint value) {
    GlProgram* p = programPtr(gls().program);
    if (p == nullptr || location < 0) return;
    if (static_cast<std::size_t>(location) >= p->uniforms.size()) {
        const std::size_t sampler = static_cast<std::size_t>(location) - p->uniforms.size();
        if (sampler < p->samplers.size()) p->samplers[sampler].unit = value;
        return;
    }
    writeUniform(location, &value, sizeof value);
}

void Uniform1f(GLint location, GLfloat x) { writeUniform(location, &x, sizeof x); }

void Uniform2f(GLint location, GLfloat x, GLfloat y) {
    const GLfloat v[2] = {x, y};
    writeUniform(location, v, sizeof v);
}

void Uniform2i(GLint location, GLint x, GLint y) {
    const GLint v[2] = {x, y};
    writeUniform(location, v, sizeof v);
}

void Uniform3f(GLint location, GLfloat x, GLfloat y, GLfloat z) {
    const GLfloat v[3] = {x, y, z};
    writeUniform(location, v, sizeof v);
}

void Uniform4f(GLint location, GLfloat x, GLfloat y, GLfloat z, GLfloat w) {
    const GLfloat v[4] = {x, y, z, w};
    writeUniform(location, v, sizeof v);
}

void UniformMatrix4fv(GLint location, GLsizei count, GLboolean transpose, const GLfloat* value) {
    if (count < 1 || value == nullptr) return;
    GLfloat m[16];
    std::memcpy(m, value, sizeof m);
    if (transpose != 0) {
        for (int r = 0; r < 4; ++r) {
            for (int col = 0; col < 4; ++col) m[col * 4 + r] = value[r * 4 + col];
        }
    }
    writeUniform(location, m, sizeof m);
}

}  // namespace glemu

}  // namespace falcon::d3d11
