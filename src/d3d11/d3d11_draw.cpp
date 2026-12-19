#include "d3d11_state.hpp"

#include <algorithm>
#include <cstring>

namespace falcon::d3d11 {

namespace {

constexpr GLenum kCullFace = 0x0B44;
constexpr GLenum kDepthTest = 0x0B71;
constexpr GLenum kBlend = 0x0BE2;
constexpr GLenum kScissorTest = 0x0C11;
constexpr GLenum kLinesMode = 0x0001;
constexpr GLenum kLineStrip = 0x0003;
constexpr GLenum kTriangleStrip = 0x0005;

D3D11_PRIMITIVE_TOPOLOGY topologyOf(GLenum mode) {
    switch (mode) {
        case kLinesMode: return D3D11_PRIMITIVE_TOPOLOGY_LINELIST;
        case kLineStrip: return D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP;
        case kTriangleStrip: return D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
        default: return D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    }
}

std::uint32_t indexSize(GLenum type) { return type == gl::UNSIGNED_INT ? 4u : 2u; }

D3D11_BLEND blendFactorOf(GLenum f) {
    switch (f) {
        case 0: return D3D11_BLEND_ZERO;
        case 1: return D3D11_BLEND_ONE;
        case 0x0300: return D3D11_BLEND_SRC_COLOR;
        case 0x0301: return D3D11_BLEND_INV_SRC_COLOR;
        case 0x0302: return D3D11_BLEND_SRC_ALPHA;
        case 0x0303: return D3D11_BLEND_INV_SRC_ALPHA;
        case 0x0304: return D3D11_BLEND_DEST_ALPHA;
        case 0x0305: return D3D11_BLEND_INV_DEST_ALPHA;
        case 0x0306: return D3D11_BLEND_DEST_COLOR;
        case 0x0307: return D3D11_BLEND_INV_DEST_COLOR;
        case 0x0308: return D3D11_BLEND_SRC_ALPHA_SAT;
        default: return D3D11_BLEND_ONE;
    }
}

ID3D11RasterizerState* rasterStateFor(const GlState& s) {
    const std::uint32_t cull = !s.cullFace ? 0u : (s.cullMode == 0x0404 ? 1u : (s.cullMode == 0x0408 ? 2u : 3u));  // 0 none, 1 front, 2 both, 3 back
    const std::uint64_t key = (s.scissorTest ? 1ull : 0ull) | (static_cast<std::uint64_t>(cull) << 1) | ((s.frontFace == gl::CW ? 1ull : 0ull) << 3);
    if (const auto it = s.rasterStates.find(key); it != s.rasterStates.end()) return it->second;
    D3D11_RASTERIZER_DESC desc = {};
    desc.FillMode = D3D11_FILL_SOLID;
    desc.CullMode = cull == 0 || cull == 2 ? D3D11_CULL_NONE : (cull == 1 ? D3D11_CULL_FRONT : D3D11_CULL_BACK);
    // The vertex shaders flip y so that render targets match OpenGL's row order; a GL counter-clockwise triangle is then clockwise on screen.
    desc.FrontCounterClockwise = s.frontFace == gl::CW ? TRUE : FALSE;
    desc.DepthClipEnable = TRUE;
    desc.ScissorEnable = s.scissorTest ? TRUE : FALSE;
    desc.MultisampleEnable = FALSE;
    desc.AntialiasedLineEnable = FALSE;
    ID3D11RasterizerState* state = nullptr;
    if (FAILED(device()->CreateRasterizerState(&desc, &state))) return nullptr;
    gls().rasterStates.emplace(key, state);
    return state;
}

ID3D11DepthStencilState* depthStateFor(const GlState& s, bool hasDepth) {
    const bool test = hasDepth && s.depthTest;
    const bool write = test && s.depthMask;
    const std::uint32_t func = static_cast<std::uint32_t>(std::clamp<int>(static_cast<int>(s.depthFunc) - 0x0200, 0, 7));
    const std::uint64_t key = (test ? 1ull : 0ull) | (write ? 2ull : 0ull) | (static_cast<std::uint64_t>(func) << 2);
    if (const auto it = s.depthStates.find(key); it != s.depthStates.end()) return it->second;
    D3D11_DEPTH_STENCIL_DESC desc = {};
    desc.DepthEnable = test ? TRUE : FALSE;
    desc.DepthWriteMask = write ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
    desc.DepthFunc = static_cast<D3D11_COMPARISON_FUNC>(func + 1);
    desc.StencilEnable = FALSE;
    ID3D11DepthStencilState* state = nullptr;
    if (FAILED(device()->CreateDepthStencilState(&desc, &state))) return nullptr;
    gls().depthStates.emplace(key, state);
    return state;
}

ID3D11BlendState* blendStateFor(const GlState& s) {
    const std::uint32_t srcRgb = static_cast<std::uint32_t>(blendFactorOf(s.blendSrcRgb));
    const std::uint32_t dstRgb = static_cast<std::uint32_t>(blendFactorOf(s.blendDstRgb));
    const std::uint32_t srcA = static_cast<std::uint32_t>(blendFactorOf(s.blendSrcAlpha));
    const std::uint32_t dstA = static_cast<std::uint32_t>(blendFactorOf(s.blendDstAlpha));
    const std::uint64_t key = (s.blend ? 1ull : 0ull) | (static_cast<std::uint64_t>(srcRgb) << 1) | (static_cast<std::uint64_t>(dstRgb) << 7) |
                              (static_cast<std::uint64_t>(srcA) << 13) | (static_cast<std::uint64_t>(dstA) << 19);
    if (const auto it = s.blendStates.find(key); it != s.blendStates.end()) return it->second;
    D3D11_BLEND_DESC desc = {};
    desc.RenderTarget[0].BlendEnable = s.blend ? TRUE : FALSE;
    desc.RenderTarget[0].SrcBlend = static_cast<D3D11_BLEND>(srcRgb);
    desc.RenderTarget[0].DestBlend = static_cast<D3D11_BLEND>(dstRgb);
    desc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    desc.RenderTarget[0].SrcBlendAlpha = static_cast<D3D11_BLEND>(srcA);
    desc.RenderTarget[0].DestBlendAlpha = static_cast<D3D11_BLEND>(dstA);
    desc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    desc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ID3D11BlendState* state = nullptr;
    if (FAILED(device()->CreateBlendState(&desc, &state))) return nullptr;
    gls().blendStates.emplace(key, state);
    return state;
}

void ensureConstantBuffer(ID3D11Buffer*& buffer, std::size_t bytes) {
    if (buffer != nullptr || bytes == 0) return;
    D3D11_BUFFER_DESC desc = {};
    desc.ByteWidth = static_cast<UINT>(std::max<std::size_t>(bytes, 16));
    desc.Usage = D3D11_USAGE_DYNAMIC;
    desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device()->CreateBuffer(&desc, nullptr, &buffer))) buffer = nullptr;
}

bool prepareDraw(GLenum mode, bool indexed, GLenum indexType, std::uintptr_t indexOffset) {
    GlState& s = gls();
    ID3D11DeviceContext* c = ctx();
    if (c == nullptr) return false;
    GlProgram* p = programPtr(s.program);
    if (p == nullptr || !p->linked) return false;
    Target t;
    if (!currentTarget(t) || t.rtv == nullptr) return false;
    bindTarget(t);

    // Vertex layout and buffers
    static const GlVao emptyVao;
    const GlVao* v = s.vao < s.vaos.size() ? &s.vaos[s.vao] : &emptyVao;
    ID3D11InputLayout* layout = nullptr;
    if (!p->inputs.empty()) {
        std::uint32_t slotCount = 0;
        std::array<ID3D11Buffer*, kMaxAttribs> buffers{};
        std::array<UINT, kMaxAttribs> strides{};
        layout = inputLayoutFor(*p, *v, slotCount, buffers, strides);
        if (layout == nullptr) return false;
        if (slotCount > 0) {
            std::array<UINT, kMaxAttribs> offsets{};
            c->IASetVertexBuffers(0, slotCount, buffers.data(), strides.data(), offsets.data());
        }
    }
    c->IASetInputLayout(layout);
    c->IASetPrimitiveTopology(topologyOf(mode));

    // Shaders
    c->VSSetShader(p->vs, nullptr, 0);
    c->PSSetShader(p->ps, nullptr, 0);

    // Constant buffers
    if (!p->vsBlock.empty()) {
        ensureConstantBuffer(p->vsCb, p->vsBlock.size());
        if (p->vsCb != nullptr) {
            if (p->vsDirty) {
                D3D11_MAPPED_SUBRESOURCE mapped = {};
                if (SUCCEEDED(c->Map(p->vsCb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                    std::memcpy(mapped.pData, p->vsBlock.data(), p->vsBlock.size());
                    c->Unmap(p->vsCb, 0);
                }
                p->vsDirty = false;
            }
            c->VSSetConstantBuffers(0, 1, &p->vsCb);
        }
    }
    if (!p->fsBlock.empty()) {
        ensureConstantBuffer(p->fsCb, p->fsBlock.size());
        if (p->fsCb != nullptr) {
            if (p->fsDirty) {
                D3D11_MAPPED_SUBRESOURCE mapped = {};
                if (SUCCEEDED(c->Map(p->fsCb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                    std::memcpy(mapped.pData, p->fsBlock.data(), p->fsBlock.size());
                    c->Unmap(p->fsCb, 0);
                }
                p->fsDirty = false;
            }
            c->PSSetConstantBuffers(0, 1, &p->fsCb);
        }
    }

    // Textures and samplers
    ID3D11ShaderResourceView* views[16] = {};
    ID3D11SamplerState* samplers[16] = {};
    UINT maxBind = 0;
    bool any = false;
    for (const GlProgram::Sampler& smp : p->samplers) {
        if (smp.bind >= 16) continue;
        GlTexture* tex = nullptr;
        if (smp.unit >= 0 && smp.unit < 16 && smp.kind >= 0 && smp.kind < 4) tex = texturePtr(s.units[smp.unit].texture[smp.kind]);
        if (tex == nullptr || !ensureTextureImage(*tex)) tex = texturePtr(s.dummyTextures[smp.kind]);
        if (tex == nullptr || !ensureTextureImage(*tex) || tex->srv == nullptr) continue;
        views[smp.bind] = tex->srv;
        samplers[smp.bind] = samplerFor(*tex);
        maxBind = std::max(maxBind, static_cast<UINT>(smp.bind));
        any = true;
    }
    if (any) {
        c->PSSetShaderResources(0, maxBind + 1, views);
        c->PSSetSamplers(0, maxBind + 1, samplers);
    }

    // Index buffer
    if (indexed) {
        GlBuffer* ib = bufferPtr(v->elementBuffer);
        if (ib == nullptr || ib->buffer == nullptr) return false;
        c->IASetIndexBuffer(ib->buffer, indexType == gl::UNSIGNED_INT ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT, 0);
    }

    // Fixed-function state
    if (ID3D11RasterizerState* rs = rasterStateFor(s)) c->RSSetState(rs);
    if (ID3D11DepthStencilState* ds = depthStateFor(s, t.hasDepth)) c->OMSetDepthStencilState(ds, 0);
    if (ID3D11BlendState* bs = blendStateFor(s)) c->OMSetBlendState(bs, nullptr, 0xFFFFFFFF);
    applyViewportAndScissor(t);
    (void)indexOffset;
    return true;
}

}  // namespace

namespace glemu {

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
void DepthRange(double nearValue, double farValue) {
    gls().depthRangeNear = nearValue;
    gls().depthRangeFar = farValue;
}
void CullFace(GLenum mode) { gls().cullMode = mode; }
void FrontFace(GLenum mode) { gls().frontFace = mode; }

void ClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a) {
    GlState& s = gls();
    s.clearColor[0] = r;
    s.clearColor[1] = g;
    s.clearColor[2] = b;
    s.clearColor[3] = a;
}

void DrawArrays(GLenum mode, GLint first, GLsizei count) {
    if (count <= 0) return;
    if (!prepareDraw(mode, false, 0, 0)) return;
    ctx()->Draw(static_cast<UINT>(count), static_cast<UINT>(first));
}

void DrawElements(GLenum mode, GLsizei count, GLenum type, const void* indices) {
    if (count <= 0) return;
    const std::uintptr_t offset = reinterpret_cast<std::uintptr_t>(indices);
    if (!prepareDraw(mode, true, type, offset)) return;
    ctx()->DrawIndexed(static_cast<UINT>(count), static_cast<UINT>(offset / indexSize(type)), 0);
}

void DrawElementsBaseVertex(GLenum mode, GLsizei count, GLenum type, const void* indices, GLint baseVertex) {
    if (count <= 0) return;
    const std::uintptr_t offset = reinterpret_cast<std::uintptr_t>(indices);
    if (!prepareDraw(mode, true, type, offset)) return;
    ctx()->DrawIndexed(static_cast<UINT>(count), static_cast<UINT>(offset / indexSize(type)), baseVertex);
}

void MultiDrawElementsBaseVertex(GLenum mode, const GLsizei* counts, GLenum type, const void* const* indices, GLsizei drawCount, const GLint* baseVertices) {
    if (counts == nullptr || indices == nullptr || baseVertices == nullptr) return;
    for (GLsizei i = 0; i < drawCount; ++i) DrawElementsBaseVertex(mode, counts[i], type, indices[i], baseVertices[i]);
}

// The commands live in the DRAW_INDIRECT_BUFFER's host copy (the engine streams them every frame), in OpenGL's layout: count, instance count, first index,
// base vertex, base instance. StartInstanceLocation is Direct3D 11's base instance: it offsets the per-instance attributes' reads by that many instances.
void MultiDrawElementsIndirect(GLenum mode, GLenum type, const void* indirect, GLsizei drawCount, GLsizei stride) {
    GlState& s = gls();
    if (drawCount <= 0) return;
    if (!prepareDraw(mode, true, type, 0)) return;
    GlBuffer* commands = bufferPtr(s.drawIndirectBuffer);
    if (commands == nullptr || !commands->shadowed) return;
    const std::size_t base = reinterpret_cast<std::uintptr_t>(indirect);
    const std::size_t step = stride > 0 ? static_cast<std::size_t>(stride) : 20u;
    for (GLsizei i = 0; i < drawCount; ++i) {
        const std::size_t at = base + static_cast<std::size_t>(i) * step;
        if (at + 20 > commands->shadow.size()) break;
        std::uint32_t fields[3];
        std::int32_t baseVertex = 0;
        std::uint32_t baseInstance = 0;
        std::memcpy(fields, commands->shadow.data() + at, 12);
        std::memcpy(&baseVertex, commands->shadow.data() + at + 12, 4);
        std::memcpy(&baseInstance, commands->shadow.data() + at + 16, 4);
        if (fields[0] == 0 || fields[1] == 0) continue;
        ctx()->DrawIndexedInstanced(fields[0], fields[1], fields[2], baseVertex, baseInstance);
    }
}

}  // namespace glemu

}  // namespace falcon::d3d11
