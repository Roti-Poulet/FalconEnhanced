#include "d3d11_state.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace falcon::d3d11 {

namespace {

constexpr GLenum kTexture2D = 0x0DE1;
constexpr GLenum kTexture2DArray = 0x8C1A;
constexpr GLenum kTexture3D = 0x806F;
constexpr GLenum kTextureCube = 0x8513;
constexpr GLenum kCubeFirstFace = 0x8515;
constexpr GLenum kRed = 0x1903;
constexpr GLenum kR8 = 0x8229;
constexpr GLenum kTextureMaxLevel = 0x813D;
constexpr GLenum kFramebufferIncompleteAttachment = 0x8CD6;
constexpr GLenum kMirroredRepeat = 0x8370;
constexpr GLenum kClampToBorder = 0x812D;
constexpr GLenum kDepth24Stencil8 = 0x88F0;
constexpr GLenum kLinearMipmapNearest = 0x2701;
constexpr GLenum kLinearMipmapLinear = 0x2703;
constexpr GLenum kColorAttachment0 = 0x8CE0;

bool kindOfTarget(GLenum target, TexKind& kind) {
    if (target == kTexture2D) kind = Tex2D;
    else if (target == kTexture2DArray) kind = Tex2DArray;
    else if (target == kTexture3D) kind = Tex3D;
    else if (target == kTextureCube || (target >= kCubeFirstFace && target < kCubeFirstFace + 6)) kind = TexCube;
    else return false;
    return true;
}

GlTexture* boundTexture(GLenum target) {
    TexKind kind;
    if (!kindOfTarget(target, kind)) return nullptr;
    GlState& s = gls();
    if (s.activeUnit < 0 || s.activeUnit >= 16) return nullptr;
    return texturePtr(s.units[s.activeUnit].texture[kind]);
}

DXGI_FORMAT dxgiFormatOf(GLenum internalFormat, bool& depth) {
    depth = false;
    switch (internalFormat) {
        case kR8: return DXGI_FORMAT_R8_UNORM;
        case gl::RGBA16F: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case kDepth24Stencil8:
            depth = true;
            return DXGI_FORMAT_D24_UNORM_S8_UINT;
        default: return DXGI_FORMAT_R8G8B8A8_UNORM;
    }
}

std::uint32_t bytesPerPixel(DXGI_FORMAT format) {
    switch (format) {
        case DXGI_FORMAT_R8_UNORM: return 1;
        case DXGI_FORMAT_R16G16B16A16_FLOAT: return 8;
        case DXGI_FORMAT_D24_UNORM_S8_UINT: return 4;
        default: return 4;
    }
}

std::uint16_t toHalf(float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof bits);
    const std::uint32_t sign = (bits >> 16) & 0x8000u;
    const std::int32_t exponent = static_cast<std::int32_t>((bits >> 23) & 0xFF) - 127 + 15;
    std::uint32_t mantissa = bits & 0x7FFFFFu;
    if (((bits >> 23) & 0xFF) == 0xFF) return static_cast<std::uint16_t>(sign | 0x7C00u | (mantissa != 0 ? 0x200u : 0u));
    if (exponent >= 31) return static_cast<std::uint16_t>(sign | 0x7C00u);
    if (exponent <= 0) {
        if (exponent < -10) return static_cast<std::uint16_t>(sign);
        mantissa |= 0x800000u;
        const std::uint32_t shift = static_cast<std::uint32_t>(14 - exponent);
        return static_cast<std::uint16_t>(sign | ((mantissa + (1u << (shift - 1))) >> shift));
    }
    return static_cast<std::uint16_t>(sign | (static_cast<std::uint32_t>(exponent) << 10) | ((mantissa + 0x1000u) >> 13));
}

void releaseTextureResource(GlTexture& t) {
    releaseObj(t.srv);
    releaseObj(t.rtv);
    releaseObj(t.dsv);
    releaseObj(t.texture);
    if (t.texture3d != nullptr) {
        t.texture3d->Release();
        t.texture3d = nullptr;
    }
    t.created = false;
    t.mipGenerate = false;
}

bool createTextureResource(GlTexture& t) {
    if (t.created) return true;
    if (!t.exists || !t.kindKnown || t.width <= 0 || t.height <= 0) return false;
    int maxDim = std::max({t.width, t.height, t.kind == Tex3D ? t.depth : 1});
    int full = 1;
    while ((maxDim >> full) > 0) ++full;
    t.levels = std::clamp(t.levelsDefined, 1, std::min(full, std::max(t.maxLevel, 0) + 1));
    t.layers = t.kind == Tex2DArray ? std::max(t.depth, 1) : (t.kind == TexCube ? 6 : 1);
    bool depth = false;
    t.format = dxgiFormatOf(t.internalFormat, depth);
    t.depthFormat = depth;

    if (t.kind == Tex3D) {
        D3D11_TEXTURE3D_DESC desc = {};
        desc.Width = static_cast<UINT>(t.width);
        desc.Height = static_cast<UINT>(t.height);
        desc.Depth = static_cast<UINT>(std::max(t.depth, 1));
        desc.MipLevels = static_cast<UINT>(t.levels);
        desc.Format = t.format;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (t.levels > 1) {
            desc.BindFlags |= D3D11_BIND_RENDER_TARGET;
            desc.MiscFlags |= D3D11_RESOURCE_MISC_GENERATE_MIPS;
            t.mipGenerate = true;
        }
        if (FAILED(device()->CreateTexture3D(&desc, nullptr, &t.texture3d))) throw std::runtime_error("Direct3D 11: no memory for a 3D texture");
        D3D11_SHADER_RESOURCE_VIEW_DESC srv = {};
        srv.Format = t.format;
        srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE3D;
        srv.Texture3D.MostDetailedMip = 0;
        srv.Texture3D.MipLevels = static_cast<UINT>(t.levels);
        if (FAILED(device()->CreateShaderResourceView(t.texture3d, &srv, &t.srv))) throw std::runtime_error("Direct3D 11: no shader view for a 3D texture");
        t.created = true;
        return true;
    }

    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = static_cast<UINT>(t.width);
    desc.Height = static_cast<UINT>(t.height);
    desc.MipLevels = static_cast<UINT>(t.levels);
    desc.ArraySize = static_cast<UINT>(t.layers);
    desc.Format = t.format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = t.depthFormat ? D3D11_BIND_DEPTH_STENCIL : D3D11_BIND_SHADER_RESOURCE;
    if (!t.depthFormat && (t.attachable || t.levels > 1)) desc.BindFlags |= D3D11_BIND_RENDER_TARGET;
    if (t.levels > 1 && !t.depthFormat) {
        desc.MiscFlags |= D3D11_RESOURCE_MISC_GENERATE_MIPS;
        t.mipGenerate = true;
    }
    if (t.kind == TexCube) desc.MiscFlags |= D3D11_RESOURCE_MISC_TEXTURECUBE;
    if (FAILED(device()->CreateTexture2D(&desc, nullptr, &t.texture))) throw std::runtime_error("Direct3D 11: no memory for a texture of " + std::to_string(t.width) + "x" + std::to_string(t.height));
    if (t.depthFormat) {
        t.created = true;
        return true;
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC srv = {};
    srv.Format = t.format;
    if (t.kind == TexCube) {
        srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
        srv.TextureCube.MostDetailedMip = 0;
        srv.TextureCube.MipLevels = static_cast<UINT>(t.levels);
    } else if (t.kind == Tex2DArray) {
        srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        srv.Texture2DArray.MostDetailedMip = 0;
        srv.Texture2DArray.MipLevels = static_cast<UINT>(t.levels);
        srv.Texture2DArray.FirstArraySlice = 0;
        srv.Texture2DArray.ArraySize = static_cast<UINT>(t.layers);
    } else {
        srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srv.Texture2D.MostDetailedMip = 0;
        srv.Texture2D.MipLevels = static_cast<UINT>(t.levels);
    }
    if (FAILED(device()->CreateShaderResourceView(t.texture, &srv, &t.srv))) throw std::runtime_error("Direct3D 11: no shader view for a texture");
    t.created = true;
    return true;
}

void upload(GlTexture& t, int level, int x, int y, int z, int w, int h, int d, GLenum format, GLenum type, const void* data) {
    if (data == nullptr || w <= 0 || h <= 0 || d <= 0 || level < 0 || level >= t.levels) return;
    const std::uint32_t comps = format == kRed ? 1u : 4u;
    const std::uint32_t srcBytes = type == gl::FLOAT ? 4u : 1u;
    const std::uint32_t srcPixel = comps * srcBytes;
    const std::uint32_t dstPixel = bytesPerPixel(t.format);
    const std::uint32_t align = static_cast<std::uint32_t>(std::max(gls().unpackAlignment, 1));
    const std::size_t srcRowBytes = (static_cast<std::size_t>(w) * srcPixel + align - 1) / align * align;
    const bool plain = (t.format == DXGI_FORMAT_R8G8B8A8_UNORM && format == gl::RGBA && type == gl::UNSIGNED_BYTE) ||
                       (t.format == DXGI_FORMAT_R8_UNORM && format == kRed && type == gl::UNSIGNED_BYTE);
    const bool toHalfFloat = t.format == DXGI_FORMAT_R16G16B16A16_FLOAT && format == gl::RGBA && type == gl::FLOAT;
    if (!plain && !toHalfFloat) return;

    const std::size_t dstRow = static_cast<std::size_t>(w) * dstPixel;
    const std::size_t sliceBytes = dstRow * static_cast<std::size_t>(h);
    std::vector<unsigned char> temp(sliceBytes * static_cast<std::size_t>(d));
    const auto* in = static_cast<const unsigned char*>(data);
    for (int slice = 0; slice < d; ++slice) {
        for (int row = 0; row < h; ++row) {
            const unsigned char* src = in + (static_cast<std::size_t>(slice) * static_cast<std::size_t>(h) + static_cast<std::size_t>(row)) * srcRowBytes;
            unsigned char* dst = temp.data() + static_cast<std::size_t>(slice) * sliceBytes + static_cast<std::size_t>(row) * dstRow;
            if (plain) {
                std::memcpy(dst, src, dstRow);
            } else {
                const auto* f = reinterpret_cast<const float*>(src);
                auto* hf = reinterpret_cast<std::uint16_t*>(dst);
                for (int i = 0; i < w * 4; ++i) hf[i] = toHalf(f[i]);
            }
        }
    }

    if (t.texture3d != nullptr) {
        D3D11_BOX box = {};
        box.left = static_cast<UINT>(x);
        box.top = static_cast<UINT>(y);
        box.front = static_cast<UINT>(z);
        box.right = static_cast<UINT>(x + w);
        box.bottom = static_cast<UINT>(y + h);
        box.back = static_cast<UINT>(z + d);
        ctx()->UpdateSubresource(t.texture3d, static_cast<UINT>(level), &box, temp.data(), static_cast<UINT>(dstRow), static_cast<UINT>(sliceBytes));
        return;
    }
    if (t.texture == nullptr) return;
    for (int slice = 0; slice < d; ++slice) {
        const UINT subresource = D3D11CalcSubresource(static_cast<UINT>(level), static_cast<UINT>(z + slice), static_cast<UINT>(t.levels));
        D3D11_BOX box = {};
        box.left = static_cast<UINT>(x);
        box.top = static_cast<UINT>(y);
        box.front = 0;
        box.right = static_cast<UINT>(x + w);
        box.bottom = static_cast<UINT>(y + h);
        box.back = 1;
        ctx()->UpdateSubresource(t.texture, subresource, &box, temp.data() + static_cast<std::size_t>(slice) * sliceBytes, static_cast<UINT>(dstRow), 0);
    }
}

void specify(GLenum target, GLint level, GLint internalFormat, GLsizei w, GLsizei h, GLsizei depth, GLenum format, GLenum type, const void* data) {
    TexKind kind;
    GlTexture* t = boundTexture(target);
    if (t == nullptr || !kindOfTarget(target, kind)) return;
    int face = 0;
    int layers = depth;
    if (kind == TexCube) {
        face = target >= kCubeFirstFace ? static_cast<int>(target - kCubeFirstFace) : 0;
        layers = 6;
    }
    t->kind = kind;
    t->kindKnown = true;
    const GLenum newFormat = static_cast<GLenum>(internalFormat);
    if (level == 0) {
        const bool changed = t->created && (t->width != w || t->height != h || t->layers != layers || t->internalFormat != newFormat);
        if (changed) releaseTextureResource(*t);
        if (!t->created) t->levelsDefined = 0;
        t->width = w;
        t->height = h;
        t->depth = layers;
        t->internalFormat = newFormat;
    }
    t->levelsDefined = std::max(t->levelsDefined, static_cast<int>(level) + 1);
    if (data != nullptr) {
        if (!ensureTextureImage(*t)) return;
        upload(*t, level, 0, 0, kind == TexCube ? face : 0, w, h, kind == Tex2D || kind == TexCube ? 1 : depth, format, type, data);
    } else if (kind == Tex2D && level == 0) {
        t->attachable = true;
    }
}

}  // namespace

GlTexture* texturePtr(GLuint id) {
    auto& all = gls().textures;
    return id != 0 && id < all.size() && all[id].exists ? &all[id] : nullptr;
}

bool ensureTextureImage(GlTexture& t) {
    try {
        return createTextureResource(t);
    } catch (...) {
        return false;
    }
}

ID3D11ShaderResourceView* textureView(GlTexture& t) {
    if (!ensureTextureImage(t)) return nullptr;
    return t.srv;
}

ID3D11SamplerState* samplerFor(const GlTexture& t) {
    GlState& s = gls();
    const bool mipmapped = t.minFilter >= 0x2700 && t.minFilter <= 0x2703;
    const int minIndex = t.minFilter == gl::NEAREST || t.minFilter == 0x2700 || t.minFilter == 0x2702 ? 0 : 1;  // 0 point, 1 linear
    const int magIndex = t.magFilter == gl::NEAREST ? 0 : 1;
    const int mipIndex = (t.minFilter == 0x2702 || t.minFilter == kLinearMipmapLinear) ? 1 : 0;
    const int maxLod = mipmapped ? std::min(t.maxLevel, t.levels - 1) : 0;
    const int maxLodClamped = std::max(maxLod, 0);
    auto wrapIndex = [](GLenum w) -> std::uint64_t {
        switch (w) {
            case gl::CLAMP_TO_EDGE: return 1;
            case kMirroredRepeat: return 2;
            case kClampToBorder: return 3;
            default: return 0;
        }
    };
    const std::uint64_t key = static_cast<std::uint64_t>(minIndex) | (static_cast<std::uint64_t>(magIndex) << 1) | (static_cast<std::uint64_t>(mipIndex) << 2) |
                              (wrapIndex(t.wrapS) << 4) | (wrapIndex(t.wrapT) << 6) | (wrapIndex(t.wrapR) << 8) | (static_cast<std::uint64_t>(maxLodClamped) << 16);
    if (const auto it = s.samplerStates.find(key); it != s.samplerStates.end()) return it->second;
    D3D11_SAMPLER_DESC desc = {};
    // GL filter modes: min within a level (point/linear), magnification (point/linear) and blending between mip levels (point/linear).
    static const D3D11_FILTER kFilters[2][2][2] = {
        {{D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_FILTER_MIN_MAG_POINT_MIP_LINEAR}, {D3D11_FILTER_MIN_POINT_MAG_LINEAR_MIP_POINT, D3D11_FILTER_MIN_POINT_MAG_MIP_LINEAR}},
        {{D3D11_FILTER_MIN_LINEAR_MAG_MIP_POINT, D3D11_FILTER_MIN_LINEAR_MAG_POINT_MIP_LINEAR}, {D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT, D3D11_FILTER_MIN_MAG_MIP_LINEAR}}};
    desc.Filter = kFilters[minIndex][magIndex][mipIndex];
    auto address = [](std::uint64_t w) -> D3D11_TEXTURE_ADDRESS_MODE {
        switch (w) {
            case 1: return D3D11_TEXTURE_ADDRESS_CLAMP;
            case 2: return D3D11_TEXTURE_ADDRESS_MIRROR;
            case 3: return D3D11_TEXTURE_ADDRESS_BORDER;
            default: return D3D11_TEXTURE_ADDRESS_WRAP;
        }
    };
    desc.AddressU = address(wrapIndex(t.wrapS));
    desc.AddressV = address(wrapIndex(t.wrapT));
    desc.AddressW = address(wrapIndex(t.wrapR));
    desc.MipLODBias = 0.0f;
    desc.MaxAnisotropy = 1;
    desc.ComparisonFunc = D3D11_COMPARISON_ALWAYS;
    desc.MinLOD = 0.0f;
    desc.MaxLOD = static_cast<float>(maxLodClamped);
    desc.BorderColor[0] = desc.BorderColor[1] = desc.BorderColor[2] = desc.BorderColor[3] = 0.0f;
    ID3D11SamplerState* state = nullptr;
    if (FAILED(device()->CreateSamplerState(&desc, &state))) return nullptr;
    s.samplerStates.emplace(key, state);
    return state;
}

void createDummyTextures() {
    GlState& s = gls();
    const unsigned char black[4] = {0, 0, 0, 255};
    const GLuint savedBinding[4] = {s.units[0].texture[0], s.units[0].texture[1], s.units[0].texture[2], s.units[0].texture[3]};
    const int savedUnit = s.activeUnit;
    s.activeUnit = 0;
    const GLenum targets[4] = {kTexture2D, kTexture2DArray, kTexture3D, kTextureCube};
    for (int kind = 0; kind < 4; ++kind) {
        glemu::GenTextures(1, &s.dummyTextures[kind]);
        glemu::BindTexture(targets[kind], s.dummyTextures[kind]);
        if (kind == TexCube) {
            for (GLenum face = 0; face < 6; ++face) glemu::TexImage2D(kCubeFirstFace + face, 0, gl::RGBA8, 1, 1, 0, gl::RGBA, gl::UNSIGNED_BYTE, black);
        } else if (kind == Tex2D) {
            glemu::TexImage2D(targets[kind], 0, gl::RGBA8, 1, 1, 0, gl::RGBA, gl::UNSIGNED_BYTE, black);
        } else {
            glemu::TexImage3D(targets[kind], 0, gl::RGBA8, 1, 1, 1, 0, gl::RGBA, gl::UNSIGNED_BYTE, black);
        }
        glemu::TexParameteri(targets[kind], gl::TEXTURE_MIN_FILTER, static_cast<GLint>(gl::NEAREST));
        glemu::TexParameteri(targets[kind], gl::TEXTURE_MAG_FILTER, static_cast<GLint>(gl::NEAREST));
        if (GlTexture* t = texturePtr(s.dummyTextures[kind])) (void)ensureTextureImage(*t);
    }
    for (int kind = 0; kind < 4; ++kind) s.units[0].texture[kind] = savedBinding[kind];
    s.activeUnit = savedUnit;
}

void destroyTextureObjects() {
    for (GlTexture& t : gls().textures) releaseTextureResource(t);
}

namespace glemu {

void GenTextures(GLsizei n, GLuint* ids) {
    auto& all = gls().textures;
    for (GLsizei i = 0; i < n; ++i) {
        all.emplace_back();
        all.back().exists = true;
        ids[i] = static_cast<GLuint>(all.size() - 1);
    }
}

void DeleteTextures(GLsizei n, const GLuint* ids) {
    GlState& s = gls();
    for (GLsizei i = 0; i < n; ++i) {
        GlTexture* t = texturePtr(ids[i]);
        if (t == nullptr) continue;
        releaseTextureResource(*t);
        for (GlFramebuffer& fb : s.framebuffers) {
            if (fb.colorTexture == ids[i]) fb.colorTexture = 0;
            if (fb.depthTexture == ids[i]) fb.depthTexture = 0;
        }
        for (Unit& u : s.units) {
            for (GLuint& bound : u.texture) {
                if (bound == ids[i]) bound = 0;
            }
        }
        *t = GlTexture{};
    }
}

void BindTexture(GLenum target, GLuint id) {
    TexKind kind;
    if (!kindOfTarget(target, kind)) return;
    GlState& s = gls();
    if (id != 0 && texturePtr(id) == nullptr) return;
    if (s.activeUnit < 0 || s.activeUnit >= 16) return;
    s.units[s.activeUnit].texture[kind] = id;
    if (GlTexture* t = texturePtr(id)) {
        if (!t->kindKnown) {
            t->kind = kind;
            t->kindKnown = true;
        }
    }
}

void ActiveTexture(GLenum unit) {
    const int index = static_cast<int>(unit) - static_cast<int>(gl::TEXTURE0);
    if (index >= 0 && index < 16) gls().activeUnit = index;
}

void TexImage2D(GLenum target, GLint level, GLint internalFormat, GLsizei width, GLsizei height, GLint, GLenum format, GLenum type, const void* data) {
    specify(target, level, internalFormat, width, height, 1, format, type, data);
}

void TexImage3D(GLenum target, GLint level, GLint internalFormat, GLsizei width, GLsizei height, GLsizei depth, GLint, GLenum format, GLenum type, const void* data) {
    specify(target, level, internalFormat, width, height, depth, format, type, data);
}

void TexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, const void* data) {
    GlTexture* t = boundTexture(target);
    if (t == nullptr || !ensureTextureImage(*t)) return;
    const int face = t->kind == TexCube && target >= kCubeFirstFace ? static_cast<int>(target - kCubeFirstFace) : 0;
    upload(*t, level, x, y, face, width, height, 1, format, type, data);
}

void TexSubImage3D(GLenum target, GLint level, GLint x, GLint y, GLint z, GLsizei width, GLsizei height, GLsizei depth, GLenum format, GLenum type, const void* data) {
    GlTexture* t = boundTexture(target);
    if (t == nullptr || !ensureTextureImage(*t)) return;
    upload(*t, level, x, y, z, width, height, depth, format, type, data);
}

void TexParameteri(GLenum target, GLenum name, GLint value) {
    GlTexture* t = boundTexture(target);
    if (t == nullptr) return;
    const auto v = static_cast<GLenum>(value);
    switch (name) {
        case gl::TEXTURE_MIN_FILTER: t->minFilter = v; break;
        case gl::TEXTURE_MAG_FILTER: t->magFilter = v; break;
        case gl::TEXTURE_WRAP_S: t->wrapS = v; break;
        case gl::TEXTURE_WRAP_T: t->wrapT = v; break;
        case gl::TEXTURE_WRAP_R: t->wrapR = v; break;
        case kTextureMaxLevel: t->maxLevel = value; break;
        default: break;
    }
}

void PixelStorei(GLenum name, GLint value) {
    if (name == gl::UNPACK_ALIGNMENT) gls().unpackAlignment = value;
    else if (name == gl::PACK_ALIGNMENT) gls().packAlignment = value;
}

void GenerateMipmap(GLenum target) {
    GlTexture* t = boundTexture(target);
    if (t == nullptr || !ensureTextureImage(*t) || t->levels < 2) return;
    if (!t->mipGenerate) return;
    ctx()->GenerateMips(t->srv);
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
    if (s.framebuffer == 0 || s.framebuffer >= s.framebuffers.size()) return;
    GlTexture* t = texturePtr(texture);
    if (t == nullptr) return;
    if (attachment == kColorAttachment0) {
        s.framebuffers[s.framebuffer].colorTexture = texture;
        t->attachable = true;
    } else {
        s.framebuffers[s.framebuffer].depthTexture = texture;
        t->attachable = true;
    }
}

GLenum CheckFramebufferStatus(GLenum) {
    GlState& s = gls();
    if (s.framebuffer == 0) return gl::FRAMEBUFFER_COMPLETE;
    if (s.framebuffer >= s.framebuffers.size() || !s.framebuffers[s.framebuffer].exists) return kFramebufferIncompleteAttachment;
    GlTexture* t = texturePtr(s.framebuffers[s.framebuffer].colorTexture);
    if (t == nullptr || !ensureTextureImage(*t)) return kFramebufferIncompleteAttachment;
    return gl::FRAMEBUFFER_COMPLETE;
}

void Clear(GLbitfield mask) {
    Target t;
    if (!currentTarget(t)) return;
    const bool color = (mask & gl::COLOR_BUFFER_BIT) != 0 && t.rtv != nullptr;
    const bool depth = (mask & gl::DEPTH_BUFFER_BIT) != 0 && t.hasDepth;
    if (!color && !depth) return;
    clearTarget(t, color, depth);
}

// The picture of the target in the order OpenGL gives it (the first row is the bottom), which is the order the targets are stored in.
void ReadPixels(GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, void* pixels) {
    if (pixels == nullptr || width <= 0 || height <= 0 || format != gl::RGBA || type != gl::UNSIGNED_BYTE) return;
    Target t;
    if (!currentTarget(t) || t.color == nullptr) return;
    const std::uint32_t w = static_cast<std::uint32_t>(std::min<GLsizei>(width, static_cast<GLsizei>(t.width) - x));
    const std::uint32_t h = static_cast<std::uint32_t>(std::min<GLsizei>(height, static_cast<GLsizei>(t.height) - y));
    if (w == 0 || h == 0 || x < 0 || y < 0) return;
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = static_cast<UINT>(t.width);
    desc.Height = static_cast<UINT>(t.height);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = t.colorFormat;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* staging = nullptr;
    if (FAILED(device()->CreateTexture2D(&desc, nullptr, &staging))) return;
    D3D11_BOX box = {};
    box.left = static_cast<UINT>(x);
    box.top = static_cast<UINT>(y);
    box.front = 0;
    box.right = static_cast<UINT>(x) + w;
    box.bottom = static_cast<UINT>(y) + h;
    box.back = 1;
    ctx()->CopySubresourceRegion(staging, 0, 0, 0, 0, t.color, 0, &box);
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (SUCCEEDED(ctx()->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) {
        const std::size_t rowBytes = static_cast<std::size_t>(w) * 4;
        const std::size_t align = static_cast<std::size_t>(std::max(gls().packAlignment, 1));
        const std::size_t stride = (static_cast<std::size_t>(width) * 4 + align - 1) / align * align;
        auto* out = static_cast<unsigned char*>(pixels);
        for (std::uint32_t row = 0; row < h; ++row) {
            std::memcpy(out + static_cast<std::size_t>(row) * stride, static_cast<const unsigned char*>(mapped.pData) + static_cast<std::size_t>(row) * mapped.RowPitch, rowBytes);
        }
        ctx()->Unmap(staging, 0);
    }
    staging->Release();
}

}  // namespace glemu

}  // namespace falcon::d3d11
