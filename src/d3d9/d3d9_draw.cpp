#include "d3d9_state.hpp"

#include "d3d9_shaders.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <array>
#include <utility>
#include <vector>

namespace falcon::d3d9 {

namespace {

int typeSize(GLenum type) {
    switch (type) {
        case gl::FLOAT: return 4;
        case gl::SHORT:
        case gl::UNSIGNED_SHORT: return 2;
        default: return 1;
    }
}

// The D3D9 vertex declaration type for a GL attribute, or D3DDECLTYPE_UNUSED when D3D9 has no such layout (none of the renderers asks for one).
D3DDECLTYPE declTypeOf(const VertexAttrib& a) {
    const int size = std::clamp<int>(a.size, 1, 4);
    switch (a.type) {
        case gl::FLOAT: {
            static const D3DDECLTYPE t[4] = {D3DDECLTYPE_FLOAT1, D3DDECLTYPE_FLOAT2, D3DDECLTYPE_FLOAT3, D3DDECLTYPE_FLOAT4};
            return t[size - 1];
        }
        case gl::SHORT:
            if (!a.normalized) {
                if (size == 2) return D3DDECLTYPE_SHORT2;
                if (size == 4) return D3DDECLTYPE_SHORT4;
            } else {
                if (size == 2) return D3DDECLTYPE_SHORT2N;
                if (size == 4) return D3DDECLTYPE_SHORT4N;
            }
            break;
        case gl::UNSIGNED_SHORT:
            if (a.normalized && size == 2) return D3DDECLTYPE_USHORT2N;
            if (a.normalized && size == 4) return D3DDECLTYPE_USHORT4N;
            break;
        case gl::UNSIGNED_BYTE:
            if (size == 4) return a.normalized ? D3DDECLTYPE_UBYTE4N : D3DDECLTYPE_UBYTE4;
            break;
        default: break;
    }
    return D3DDECLTYPE_UNUSED;
}

D3DCMPFUNC compareOf(GLenum func) {
    const int value = static_cast<int>(func) - 0x0200 + 1;  // GL_NEVER (0x200) is D3DCMP_NEVER (1), GL_ALWAYS (0x207) is D3DCMP_ALWAYS (8)
    return static_cast<D3DCMPFUNC>(std::clamp(value, 1, 8));
}

D3DBLEND blendOf(GLenum factor) {
    switch (factor) {
        case 0: return D3DBLEND_ZERO;
        case 1: return D3DBLEND_ONE;
        case 0x0300: return D3DBLEND_SRCCOLOR;
        case 0x0301: return D3DBLEND_INVSRCCOLOR;
        case 0x0302: return D3DBLEND_SRCALPHA;
        case 0x0303: return D3DBLEND_INVSRCALPHA;
        case 0x0304: return D3DBLEND_DESTALPHA;
        case 0x0305: return D3DBLEND_INVDESTALPHA;
        case 0x0306: return D3DBLEND_DESTCOLOR;
        case 0x0307: return D3DBLEND_INVDESTCOLOR;
        case 0x0308: return D3DBLEND_SRCALPHASAT;
        default: return D3DBLEND_ONE;
    }
}

// The vertex declarations made so far, by program inputs and attribute layouts. A handful exist, so they are found by comparing a small fixed-size key: a draw
// builds no string and allocates nothing.
constexpr std::size_t kMaxInputs = 16;

struct LayoutKey {
    const ShaderPair* pair = nullptr;
    std::array<std::uint32_t, kMaxInputs> inputs{};  // per input: 0 when nothing is behind it, else (declaration type + 1) << 16 | element offset
    bool operator==(const LayoutKey&) const = default;
};

std::vector<std::pair<LayoutKey, IDirect3DVertexDeclaration9*>>& declarationCache() {
    static std::vector<std::pair<LayoutKey, IDirect3DVertexDeclaration9*>> cache;
    return cache;
}

int effectiveStride(const VertexAttrib& a) {
    return a.stride != 0 ? a.stride : a.size * typeSize(a.type);
}

// Where an attribute starts inside its vertex: OpenGL's pointer is a byte offset into the buffer, and the world renderer's 3.2-less fallback moves it to
// baseVertex * stride + the attribute's place. The place goes in the declaration (a WORD), the whole offset into the stream (a DWORD).
int elementOffsetOf(const VertexAttrib& a) {
    const int stride = effectiveStride(a);
    return stride > 0 ? static_cast<int>(a.offset % static_cast<std::uintptr_t>(stride)) : 0;
}

LayoutKey layoutKey(const ShaderPair& pair, const GlVao& vao) {
    LayoutKey key;
    key.pair = &pair;
    if (pair.fullscreen) return key;
    for (std::size_t i = 0; i < kMaxInputs && pair.inputs[i] != '\0'; ++i) {
        const VertexAttrib& a = vao.attribs[pair.inputs[i] - '0'];
        if (a.enabled && bufferPtr(a.buffer) != nullptr) {
            key.inputs[i] = (static_cast<std::uint32_t>(declTypeOf(a)) + 1u) << 16 | (static_cast<std::uint32_t>(elementOffsetOf(a)) & 0xFFFFu);
        }
    }
    return key;
}

IDirect3DVertexDeclaration9* declarationFor(const ShaderPair& pair, const GlVao& vao, const LayoutKey& key) {
    auto& cache = declarationCache();
    for (const auto& [known, declaration] : cache) {
        if (known == key) return declaration;
    }
    Device& d = device();
    D3DVERTEXELEMENT9 elements[16] = {};
    int count = 0;
    if (pair.fullscreen) {
        elements[count++] = {0, 0, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0};
    } else {
        for (const char* p = pair.inputs; *p != '\0'; ++p) {
            const int location = *p - '0';
            const VertexAttrib& a = vao.attribs[location];
            const bool usable = a.enabled && bufferPtr(a.buffer) != nullptr;
            if (usable) {
                const D3DDECLTYPE type = declTypeOf(a);
                if (type == D3DDECLTYPE_UNUSED) {
                    static bool warned = false;
                    if (!warned) {
                        warned = true;
                        std::fprintf(stderr, "[d3d9] attribute %d: no D3D9 vertex format for size %d type 0x%X normalized %d\n", location, a.size, a.type, a.normalized ? 1 : 0);
                    }
                    return nullptr;
                }
                elements[count++] = {static_cast<WORD>(location), static_cast<WORD>(elementOffsetOf(a)), type, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD,
                                     static_cast<BYTE>(location)};
            } else {
                // An attribute with no array behind it is the constant (0, 0, 0, 1) in OpenGL; the stream reads the one vertex of zeroVB with stride 0.
                elements[count++] = {static_cast<WORD>(location), 0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, static_cast<BYTE>(location)};
            }
        }
    }
    elements[count++] = D3DDECL_END();
    IDirect3DVertexDeclaration9* declaration = nullptr;
    if (FAILED(d.dev->CreateVertexDeclaration(elements, &declaration)) || declaration == nullptr) return nullptr;
    cache.emplace_back(key, declaration);
    return declaration;
}

void releaseDeclarations() {
    for (auto& [key, declaration] : declarationCache()) {
        if (declaration != nullptr) declaration->Release();
    }
    declarationCache().clear();
}

void applyRenderStates(Device& d, const RenderTargetInfo& target, const GlState& s) {
    const bool hasDepth = target.backbuffer;
    setRenderState(d, D3DRS_ZENABLE, s.depthTest && hasDepth ? D3DZB_TRUE : D3DZB_FALSE);
    setRenderState(d, D3DRS_ZWRITEENABLE, s.depthTest && hasDepth && s.depthMask ? TRUE : FALSE);
    setRenderState(d, D3DRS_ZFUNC, compareOf(s.depthFunc));

    DWORD cull = D3DCULL_NONE;
    if (s.cullFace) {
        // The shaders hand the OpenGL clip position on (y left alone), and D3D9 takes a triangle that is counter-clockwise in OpenGL's window for one
        // of its own back faces: with FrontFace(CCW), culling the back faces is D3DCULL_CW (measured against the OpenGL picture).
        const bool frontIsCw = s.frontFace == gl::CCW;
        if (s.cullMode == 0x0404) cull = frontIsCw ? D3DCULL_CCW : D3DCULL_CW;  // GL_FRONT
        else cull = frontIsCw ? D3DCULL_CW : D3DCULL_CCW;                      // GL_BACK
    }
    setRenderState(d, D3DRS_CULLMODE, cull);

    setRenderState(d, D3DRS_ALPHABLENDENABLE, s.blend ? TRUE : FALSE);
    setRenderState(d, D3DRS_SRCBLEND, blendOf(s.blendSrcRgb));
    setRenderState(d, D3DRS_DESTBLEND, blendOf(s.blendDstRgb));
    const bool separate = s.blendSrcRgb != s.blendSrcAlpha || s.blendDstRgb != s.blendDstAlpha;
    if (separate && d.separateAlphaBlend) {
        setRenderState(d, D3DRS_SEPARATEALPHABLENDENABLE, TRUE);
        setRenderState(d, D3DRS_SRCBLENDALPHA, blendOf(s.blendSrcAlpha));
        setRenderState(d, D3DRS_DESTBLENDALPHA, blendOf(s.blendDstAlpha));
    } else {
        setRenderState(d, D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
    }
    setRenderState(d, D3DRS_ALPHATESTENABLE, FALSE);
    setRenderState(d, D3DRS_LIGHTING, FALSE);
    setRenderState(d, D3DRS_FOGENABLE, FALSE);
    setRenderState(d, D3DRS_STENCILENABLE, FALSE);
    setRenderState(d, D3DRS_DITHERENABLE, FALSE);
    setRenderState(d, D3DRS_COLORWRITEENABLE,
                        D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA);
    setRenderState(d, D3DRS_ANTIALIASEDLINEENABLE, FALSE);
    setRenderState(d, D3DRS_CLIPPING, TRUE);

    // Viewport and scissor: OpenGL measures both from the bottom-left corner and D3D9 from the top-left.
    D3DVIEWPORT9 viewport{};
    if (s.viewportSet && s.viewport[2] > 0 && s.viewport[3] > 0) {
        viewport.Width = static_cast<DWORD>(s.viewport[2]);
        viewport.Height = static_cast<DWORD>(s.viewport[3]);
        viewport.X = static_cast<DWORD>(std::max(0, s.viewport[0]));
        viewport.Y = static_cast<DWORD>(std::max(0, target.height - s.viewport[1] - s.viewport[3]));
    } else {
        viewport.Width = static_cast<DWORD>(target.width);
        viewport.Height = static_cast<DWORD>(target.height);
    }
    viewport.MinZ = 0.0f;
    viewport.MaxZ = 1.0f;
    setViewport(d, viewport);

    if (s.scissorTest) {
        const int sx = std::clamp<int>(s.scissor[0], 0, target.width);
        const int sw = std::clamp<int>(s.scissor[2], 0, target.width - sx);
        const int sh = std::clamp<int>(s.scissor[3], 0, target.height);
        const int sy = std::clamp<int>(target.height - s.scissor[1] - sh, 0, target.height - sh);
        RECT rect{static_cast<LONG>(sx), static_cast<LONG>(sy), static_cast<LONG>(sx + sw), static_cast<LONG>(sy + sh)};
        setScissorRect(d, rect);
        setRenderState(d, D3DRS_SCISSORTESTENABLE, TRUE);
    } else {
        setRenderState(d, D3DRS_SCISSORTESTENABLE, FALSE);
    }
}

}  // namespace

bool prepareDraw(GLenum mode, GLsizei count, bool indexed, GLenum indexType, std::uintptr_t indexOffset, GLint firstVertex, DrawInfo& out, GLint baseVertex) {
    Device& d = device();
    if (!d.active || d.dev == nullptr || count <= 0) return false;
    GlState& s = gls();
    GlProgram* p = programPtr(s.program);
    if (p == nullptr || !p->linked || p->pair == nullptr || p->vs == nullptr || p->ps == nullptr) return false;

    // Culling both faces draws nothing.
    if (s.cullFace && s.cullMode == 0x0408) return false;

    const ShaderPair& pair = *p->pair;
    if (s.vao == 0 || s.vao >= s.vaos.size()) return false;
    const GlVao& vao = s.vaos[s.vao];

    out.baseVertex = baseVertex;
    out.primitive = mode == gl::LINES ? D3DPT_LINELIST : D3DPT_TRIANGLELIST;
    const int perPrimitive = mode == gl::LINES ? 2 : 3;
    out.primitiveCount = count / perPrimitive;
    if (out.primitiveCount <= 0) return false;

    RenderTargetInfo target;
    if (!currentRenderTarget(target)) return false;
    bindRenderTarget(target, target.backbuffer);
    if (!ensureInScene()) return false;
    applyRenderStates(d, target, s);

    // Vertex declaration and streams.
    const LayoutKey key = layoutKey(pair, vao);
    IDirect3DVertexDeclaration9* declaration = declarationFor(pair, vao, key);
    if (declaration == nullptr) return false;
    if (d.boundDecl != declaration) {
        d.dev->SetVertexDeclaration(declaration);
        d.boundDecl = declaration;
    }
    if (pair.fullscreen) {
        setStreamSource(d, 0, d.fullscreenVB, 0, 2 * sizeof(float));
    } else {
        for (const char* q = pair.inputs; *q != '\0'; ++q) {
            const int location = *q - '0';
            const VertexAttrib& a = vao.attribs[location];
            const bool usable = a.enabled && bufferPtr(a.buffer) != nullptr;
            if (!usable) {
                setStreamSource(d, static_cast<UINT>(location), d.zeroVB, 0, 0);
                continue;
            }
            IDirect3DVertexBuffer9* vb = vertexBufferOf(a.buffer);
            if (vb == nullptr) return false;
            const int stride = effectiveStride(a);
            const int elementOffset = elementOffsetOf(a);
            const std::uintptr_t offset = a.offset - static_cast<std::uintptr_t>(elementOffset) +
                                          static_cast<std::uintptr_t>(firstVertex) * static_cast<std::uintptr_t>(stride);
            setStreamSource(d, static_cast<UINT>(location), vb, static_cast<UINT>(offset), static_cast<UINT>(stride));
        }
    }

    if (indexed) {
        const GLuint ibId = vao.elementBuffer;
        IDirect3DIndexBuffer9* ib = indexBufferOf(ibId, indexType);
        if (ib == nullptr) return false;
        if (d.boundIB != ib) {
            d.dev->SetIndices(ib);
            d.boundIB = ib;
        }
        const int isize = indexType == gl::UNSIGNED_INT ? 4 : 2;
        out.startIndex = static_cast<int>(indexOffset) / isize;
        // D3D9 wants the range of vertex indices the draw reads: taken from the copy of the index buffer (a scan of the drawn indices).
        GlBuffer* buffer = bufferPtr(ibId);
        if (buffer == nullptr) return false;
        const std::size_t first = static_cast<std::size_t>(indexOffset);
        const std::size_t bytes = static_cast<std::size_t>(count) * static_cast<std::size_t>(isize);
        if (first + bytes > buffer->shadow.size()) return false;
        const std::uint64_t rangeKey = static_cast<std::uint64_t>(first) | (static_cast<std::uint64_t>(static_cast<std::uint32_t>(count)) << 32) |
                                       (indexType == gl::UNSIGNED_INT ? 0x8000000000000000ull : 0ull);
        int lo = 0x7FFFFFFF, hi = -1;
        if (const auto known = buffer->indexRanges.find(rangeKey); known != buffer->indexRanges.end()) {
            lo = known->second.first;
            hi = known->second.second;
        } else {
            if (indexType == gl::UNSIGNED_INT) {
                const auto* idx = reinterpret_cast<const std::uint32_t*>(buffer->shadow.data() + first);
                for (GLsizei i = 0; i < count; ++i) {
                    const int v = static_cast<int>(idx[i]);
                    lo = std::min(lo, v);
                    hi = std::max(hi, v);
                }
            } else {
                const auto* idx = reinterpret_cast<const std::uint16_t*>(buffer->shadow.data() + first);
                for (GLsizei i = 0; i < count; ++i) {
                    const int v = idx[i];
                    lo = std::min(lo, v);
                    hi = std::max(hi, v);
                }
            }
            if (buffer->indexRanges.size() >= 65536) buffer->indexRanges.clear();
            buffer->indexRanges.emplace(rangeKey, std::make_pair(lo, hi));
        }
        if (hi < lo) return false;
        out.minVertex = lo;
        out.numVertices = hi - lo + 1;
    } else {
        out.minVertex = 0;
        out.numVertices = count;
    }

    // Samplers: each declares which texture unit it reads; the unit's bound texture of the sampler's kind is put in the sampler's register.
    const SamplerBinding* arrayBinding = nullptr;
    SamplerBinding arrayStorage;
    for (int i = 0; i < pair.uniformCount; ++i) {
        const UniformDef& def = pair.uniforms[i];
        if (def.kind < kSampler2D || def.kind > kSamplerCube) continue;
        int kind = Tex2D;
        switch (def.kind) {
            case kSampler2D: kind = Tex2D; break;
            case kSampler2DArray: kind = Tex2DArray; break;
            case kSampler3D: kind = Tex3D; break;
            default: kind = TexCube; break;
        }
        const int unit = def.reg < 8 ? std::clamp(p->samplerUnit[def.reg], 0, 15) : 0;
        SamplerBinding binding;
        samplerFor(unit, kind, binding);
        if (binding.texture == nullptr) return false;
        setTexture(d, static_cast<DWORD>(def.reg), binding.texture);
        setSamplerState(d, static_cast<DWORD>(def.reg), D3DSAMP_MINFILTER, binding.minFilter);
        setSamplerState(d, static_cast<DWORD>(def.reg), D3DSAMP_MAGFILTER, binding.magFilter);
        setSamplerState(d, static_cast<DWORD>(def.reg), D3DSAMP_MIPFILTER, binding.mipFilter);
        setSamplerState(d, static_cast<DWORD>(def.reg), D3DSAMP_ADDRESSU, binding.addrU);
        setSamplerState(d, static_cast<DWORD>(def.reg), D3DSAMP_ADDRESSV, binding.addrV);
        setSamplerState(d, static_cast<DWORD>(def.reg), D3DSAMP_ADDRESSW, binding.addrW);
        if (binding.flattenedArray) {
            arrayStorage = binding;
            arrayBinding = &arrayStorage;
        }
    }
    if (pair.arrayParamReg >= 0 && arrayBinding != nullptr) {
        const int base = pair.arrayParamReg * 4;
        if (base + 4 <= static_cast<int>(p->regs.size())) std::memcpy(p->regs.data() + base, arrayBinding->arrayParams, sizeof arrayBinding->arrayParams);
    }

    if (d.boundVS != p->vs) {
        d.dev->SetVertexShader(p->vs);
        d.boundVS = p->vs;
    }
    if (d.boundPS != p->ps) {
        d.dev->SetPixelShader(p->ps);
        d.boundPS = p->ps;
    }
    // The registers that differ from what the device has, as one run (between two sections of the world only the offset does). The constant registers are the
    // device's, shared by every program, so what is remembered is what the device holds, not which program put it there.
    const auto send = [&](std::vector<float>& sent, auto set) {
        const auto registers = static_cast<std::size_t>(p->regCount);
        const auto differs = [&](std::size_t r) { return (r + 1) * 4 > sent.size() || std::memcmp(sent.data() + r * 4, p->regs.data() + r * 4, 4 * sizeof(float)) != 0; };
        std::size_t first = 0, end = registers;
        while (first < end && !differs(first)) ++first;
        while (end > first && !differs(end - 1)) --end;
        if (first == end) return;
        set(static_cast<UINT>(first), p->regs.data() + first * 4, static_cast<UINT>(end - first));
        if (sent.size() < end * 4) sent.resize(end * 4);
        std::memcpy(sent.data() + first * 4, p->regs.data() + first * 4, (end - first) * 4 * sizeof(float));
    };
    send(d.sentVsConstants, [&](UINT at, const float* data, UINT registers) { d.dev->SetVertexShaderConstantF(at, data, registers); });
    send(d.sentPsConstants, [&](UINT at, const float* data, UINT registers) { d.dev->SetPixelShaderConstantF(at, data, registers); });
    return true;
}

namespace glemu {

void DrawArrays(GLenum mode, GLint first, GLsizei count) {
    DrawInfo info;
    if (!prepareDraw(mode, count, false, 0, 0, first, info)) return;
    device().dev->DrawPrimitive(info.primitive, 0, static_cast<UINT>(info.primitiveCount));
}

void DrawElements(GLenum mode, GLsizei count, GLenum type, const void* indices) {
    DrawInfo info;
    if (!prepareDraw(mode, count, true, type, reinterpret_cast<std::uintptr_t>(indices), 0, info)) return;
    device().dev->DrawIndexedPrimitive(info.primitive, 0, static_cast<UINT>(info.minVertex), static_cast<UINT>(info.numVertices), static_cast<UINT>(info.startIndex),
                                       static_cast<UINT>(info.primitiveCount));
}

void DrawElementsBaseVertex(GLenum mode, GLsizei count, GLenum type, const void* indices, GLint baseVertex) {
    DrawInfo info;
    if (!prepareDraw(mode, count, true, type, reinterpret_cast<std::uintptr_t>(indices), 0, info, baseVertex)) return;
    device().dev->DrawIndexedPrimitive(info.primitive, baseVertex, static_cast<UINT>(info.minVertex), static_cast<UINT>(info.numVertices), static_cast<UINT>(info.startIndex),
                                       static_cast<UINT>(info.primitiveCount));
}

}  // namespace glemu

void releaseDrawObjects() { releaseDeclarations(); }

}  // namespace falcon::d3d9
