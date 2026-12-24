#include "d3d9_state.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace falcon::d3d9 {

namespace {

constexpr GLenum kTexture2D = 0x0DE1;
constexpr GLenum kTexture2DArray = 0x8C1A;
constexpr GLenum kTexture3D = 0x806F;
constexpr GLenum kTextureCube = 0x8513;
constexpr GLenum kCubeFirstFace = 0x8515;
constexpr GLenum kRed = 0x1903;
constexpr GLenum kR8 = 0x8229;
constexpr GLenum kTextureMaxLevel = 0x813D;
constexpr GLenum kMirroredRepeat = 0x8370;
constexpr GLenum kClampToBorder = 0x812D;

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
    return texturePtr(s.units[s.activeUnit].texture[kind]);
}

int pow2AtLeast(int v) {
    int p = 1;
    while (p < v) p <<= 1;
    return p;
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

unsigned char byteOf(float value) {
    if (!(value > 0.0f)) return 0;  // (also not-a-number)
    if (value >= 1.0f) return 255;
    return static_cast<unsigned char>(value * 255.0f + 0.5f);
}

void releaseTexture(GlTexture& t) {
    ++t.generation;
    if (t.tex2d != nullptr) t.tex2d->Release();
    if (t.tex3d != nullptr) t.tex3d->Release();
    if (t.cube != nullptr) t.cube->Release();
    if (t.rtSurface != nullptr) t.rtSurface->Release();
    t.tex2d = nullptr;
    t.tex3d = nullptr;
    t.cube = nullptr;
    t.rtSurface = nullptr;
    t.renderTarget = false;
    if (device().renderTarget != nullptr) {
        // (the surface the device has bound may have been this texture's: the next draw binds again)
        device().renderTarget = nullptr;
        device().currentIsBackbuffer = false;
    }
}

void fillZero2D(IDirect3DTexture9* tex, int w, int h) {
    if (tex == nullptr) return;
    D3DLOCKED_RECT locked{};
    if (SUCCEEDED(tex->LockRect(0, &locked, nullptr, 0))) {
        for (int y = 0; y < h; ++y) std::memset(static_cast<unsigned char*>(locked.pBits) + static_cast<std::size_t>(y) * static_cast<std::size_t>(locked.Pitch), 0,
                                               static_cast<std::size_t>(w) * 4);
        tex->UnlockRect(0);
    }
}

// One row of pixels converted from what OpenGL was given (RGBA or R bytes, or RGBA floats) to the D3D9 texture's bytes (BGRA, four half floats, or L8).
void convertRow(const unsigned char* src, int width, int components, bool srcFloat, bool dstHalf, bool dstL8, bool dstHalfFallback, unsigned char* dst) {
    if (dstL8) {
        std::memcpy(dst, src, static_cast<std::size_t>(width));
        return;
    }
    if (dstHalf) {
        const auto* f = reinterpret_cast<const float*>(src);
        auto* h = reinterpret_cast<std::uint16_t*>(dst);
        for (int x = 0; x < width; ++x) {
            h[x * 4 + 0] = toHalf(f[x * 4 + 0]);
            h[x * 4 + 1] = toHalf(f[x * 4 + 1]);
            h[x * 4 + 2] = toHalf(f[x * 4 + 2]);
            h[x * 4 + 3] = toHalf(f[x * 4 + 3]);
        }
        return;
    }
    if (srcFloat) {
        const auto* f = reinterpret_cast<const float*>(src);
        for (int x = 0; x < width; ++x) {
            dst[x * 4 + 0] = byteOf(f[x * 4 + 2]);
            dst[x * 4 + 1] = byteOf(f[x * 4 + 1]);
            dst[x * 4 + 2] = byteOf(f[x * 4 + 0]);
            dst[x * 4 + 3] = byteOf(f[x * 4 + 3]);
        }
        (void)dstHalfFallback;
        return;
    }
    if (components == 1) {
        const unsigned char l = src[0];
        for (int x = 0; x < width; ++x) {
            dst[x * 4 + 0] = l;
            dst[x * 4 + 1] = l;
            dst[x * 4 + 2] = l;
            dst[x * 4 + 3] = 255;
        }
        return;
    }
    for (int x = 0; x < width; ++x) {
        dst[x * 4 + 0] = src[x * 4 + 2];
        dst[x * 4 + 1] = src[x * 4 + 1];
        dst[x * 4 + 2] = src[x * 4 + 0];
        dst[x * 4 + 3] = src[x * 4 + 3];
    }
}

// Writes an atlas cell (or part of one) of the flattened texture array: level 0 sits at the cell's top left (2T x T cells), the smaller levels stacked to its right.
void writeAtlasRect(GlTexture& t, int level, int layer, int x, int y, int w, int h, int components, bool srcFloat, const unsigned char* src, std::size_t srcRowBytes) {
    if (t.tex2d == nullptr) return;
    const int T = t.atlasTile;
    const int levelSize = std::max(1, T >> level);
    const int cy = layer / t.atlasCols;
    const int cx = layer - cy * t.atlasCols;
    const int ox = cx * 2 * T + (level == 0 ? 0 : T);
    const int oy = cy * T + (level == 0 ? 0 : T - 2 * levelSize);
    RECT rect{static_cast<LONG>(ox + x), static_cast<LONG>(oy + y), static_cast<LONG>(ox + x + w), static_cast<LONG>(oy + y + h)};
    D3DLOCKED_RECT locked{};
    if (FAILED(t.tex2d->LockRect(0, &locked, &rect, 0))) return;
    for (int row = 0; row < h; ++row) {
        auto* dst = static_cast<unsigned char*>(locked.pBits) + static_cast<std::size_t>(row) * static_cast<std::size_t>(locked.Pitch);
        convertRow(src + static_cast<std::size_t>(row) * srcRowBytes, w, components, srcFloat, false, t.r8Format, false, dst);
    }
    t.tex2d->UnlockRect(0);
}

void upload(GlTexture& t, int level, int x, int y, int z, int w, int h, int d, GLenum format, GLenum type, const void* data) {
    if (data == nullptr || w <= 0 || h <= 0 || d <= 0) return;
    if (!ensureTexture(t)) return;
    const int components = format == kRed ? 1 : 4;
    const bool srcFloat = type == gl::FLOAT;
    const int srcPixel = components * (srcFloat ? 4 : 1);
    const std::size_t align = static_cast<std::size_t>(std::max(gls().unpackAlignment, 1));
    const std::size_t srcRowBytes = (static_cast<std::size_t>(w) * static_cast<std::size_t>(srcPixel) + align - 1) / align * align;
    const auto* in = static_cast<const unsigned char*>(data);

    if (t.kind == Tex2DArray) {
        for (int slice = 0; slice < d; ++slice) {
            writeAtlasRect(t, level, z + slice, x, y, w, h, components, srcFloat, in + static_cast<std::size_t>(slice) * srcRowBytes * static_cast<std::size_t>(h),
                           srcRowBytes);
        }
        return;
    }
    if (t.kind == Tex2D) {
        if (t.tex2d == nullptr || level != 0) return;
        RECT rect{static_cast<LONG>(x), static_cast<LONG>(y), static_cast<LONG>(x + w), static_cast<LONG>(y + h)};
        D3DLOCKED_RECT locked{};
        if (FAILED(t.tex2d->LockRect(0, &locked, &rect, 0))) return;
        for (int row = 0; row < h; ++row) {
            auto* dst = static_cast<unsigned char*>(locked.pBits) + static_cast<std::size_t>(row) * static_cast<std::size_t>(locked.Pitch);
            convertRow(in + static_cast<std::size_t>(row) * srcRowBytes, w, components, srcFloat, t.floatFormat, t.r8Format, !t.floatFormat, dst);
        }
        t.tex2d->UnlockRect(0);
        return;
    }
    if (t.kind == TexCube) {
        if (t.cube == nullptr || level != 0 || z < 0 || z > 5) return;
        RECT rect{static_cast<LONG>(x), static_cast<LONG>(y), static_cast<LONG>(x + w), static_cast<LONG>(y + h)};
        D3DLOCKED_RECT locked{};
        if (FAILED(t.cube->LockRect(static_cast<D3DCUBEMAP_FACES>(z), 0, &locked, &rect, 0))) return;
        for (int row = 0; row < h; ++row) {
            auto* dst = static_cast<unsigned char*>(locked.pBits) + static_cast<std::size_t>(row) * static_cast<std::size_t>(locked.Pitch);
            convertRow(in + static_cast<std::size_t>(row) * srcRowBytes, w, components, srcFloat, false, false, false, dst);
        }
        t.cube->UnlockRect(static_cast<D3DCUBEMAP_FACES>(z), 0);
        return;
    }
    if (t.kind == Tex3D) {
        if (t.tex3d == nullptr || level != 0) return;
        D3DBOX box{static_cast<UINT>(x), static_cast<UINT>(y), static_cast<UINT>(z), static_cast<UINT>(x + w), static_cast<UINT>(y + h), static_cast<UINT>(z + d)};
        D3DLOCKED_BOX locked{};
        if (FAILED(t.tex3d->LockBox(0, &locked, &box, 0))) return;
        const std::size_t dstRowBytes = static_cast<std::size_t>(w) * (t.r8Format ? 1u : 4u);
        for (int slice = 0; slice < d; ++slice) {
            for (int row = 0; row < h; ++row) {
                auto* dst = static_cast<unsigned char*>(locked.pBits) + static_cast<std::size_t>(row) * static_cast<std::size_t>(locked.RowPitch) +
                            static_cast<std::size_t>(slice) * static_cast<std::size_t>(locked.SlicePitch);
                convertRow(in + (static_cast<std::size_t>(slice) * static_cast<std::size_t>(h) + static_cast<std::size_t>(row)) * srcRowBytes, w, components, srcFloat,
                           false, t.r8Format, false, dst);
            }
        }
        (void)dstRowBytes;
        t.tex3d->UnlockBox(0);
    }
}

void specify(GLenum target, GLint level, GLint internalFormat, GLsizei w, GLsizei h, GLsizei depth, GLenum format, GLenum type, const void* data) {
    TexKind kind;
    GlTexture* t = boundTexture(target);
    if (t == nullptr || !kindOfTarget(target, kind) || w <= 0 || h <= 0) return;
    int face = 0;
    int layers = depth;
    if (kind == TexCube) {
        face = target >= kCubeFirstFace ? static_cast<int>(target - kCubeFirstFace) : 0;
        layers = 6;
    }
    const GLenum newFormat = static_cast<GLenum>(internalFormat);
    const bool formatChanged = t->kindKnown && (t->kind != kind || (level == 0 && (t->width != w || t->height != h || t->depth != layers || t->internalFormat != newFormat)));
    if (formatChanged) releaseTexture(*t);
    t->kind = kind;
    t->kindKnown = true;
    if (level == 0) {
        t->width = w;
        t->height = h;
        t->depth = layers;
        t->internalFormat = newFormat;
        if (newFormat == kR8) {
            t->format = D3DFMT_L8;
            t->r8Format = true;
            t->floatFormat = false;
        } else if (newFormat == gl::RGBA16F && device().floatLightmap && kind == Tex2D) {
            t->format = D3DFMT_A16B16G16R16F;
            t->r8Format = false;
            t->floatFormat = true;
        } else {
            t->format = D3DFMT_A8R8G8B8;
            t->r8Format = false;
            t->floatFormat = false;
        }
    }
    const int levelsBefore = t->levelsDefined;
    t->levelsDefined = std::max(t->levelsDefined, static_cast<int>(level) + 1);
    if (t->levelsDefined != levelsBefore || formatChanged) ++t->generation;
    if (data != nullptr) {
        upload(*t, level, 0, 0, kind == TexCube ? face : 0, w, h, (kind == Tex2D || kind == TexCube) ? 1 : depth, format, type, data);
    } else if (kind == Tex2D && level == 0) {
        t->attachable = true;  // (made empty: the game may draw into it)
    }
}

void computeAtlasLayout(GlTexture& t) {
    const int T = std::max(1, t.width);
    const int layers = std::max(1, t.depth);
    int cols = 1;
    while (2 * cols * cols < layers) cols <<= 1;
    const int maxSize = device().maxTextureSize;
    while (cols > 1 && cols * 2 * T > maxSize) cols >>= 1;
    t.atlasTile = T;
    t.atlasCols = cols;
    t.atlasSize = pow2AtLeast(cols * 2 * T);
}

// Makes the lower mip levels of every layer out of level 0 (a box filter, as a linear blit does for exact halves).
void generateAtlasMipmaps(GlTexture& t) {
    if (t.tex2d == nullptr || t.atlasTile <= 1) return;
    const int T = t.atlasTile;
    const int layers = std::max(1, t.depth);
    const int levels = std::clamp(std::min(t.levelsDefined, t.maxLevel + 1), 1, 5);
    if (levels <= 1) return;
    D3DLOCKED_RECT locked{};
    if (FAILED(t.tex2d->LockRect(0, &locked, nullptr, 0))) return;
    auto* base = static_cast<unsigned char*>(locked.pBits);
    const std::size_t pitch = static_cast<std::size_t>(locked.Pitch);
    std::vector<unsigned char> pixels(static_cast<std::size_t>(T) * static_cast<std::size_t>(T) * 4);
    std::vector<unsigned char> next(static_cast<std::size_t>(T) * static_cast<std::size_t>(T) * 4);
    for (int layer = 0; layer < layers; ++layer) {
        const int cy = layer / t.atlasCols;
        const int cx = layer - cy * t.atlasCols;
        const int cellX = cx * 2 * T;
        const int cellY = cy * T;
        // level 0 out of the atlas
        for (int y = 0; y < T; ++y) {
            std::memcpy(pixels.data() + static_cast<std::size_t>(y) * T * 4, base + static_cast<std::size_t>(cellY + y) * pitch + static_cast<std::size_t>(cellX) * 4,
                        static_cast<std::size_t>(T) * 4);
        }
        int size = T;
        for (int level = 1; level < levels; ++level) {
            const int ns = std::max(1, size / 2);
            for (int y = 0; y < ns; ++y) {
                for (int x = 0; x < ns; ++x) {
                    for (int c = 0; c < 4; ++c) {
                        const int x0 = std::min(x * 2, size - 1), x1 = std::min(x * 2 + 1, size - 1);
                        const int y0 = std::min(y * 2, size - 1), y1 = std::min(y * 2 + 1, size - 1);
                        const auto at = [&](int px, int py) {
                            return static_cast<int>(pixels[(static_cast<std::size_t>(py) * size + static_cast<std::size_t>(px)) * 4 + c]);
                        };
                        next[(static_cast<std::size_t>(y) * ns + static_cast<std::size_t>(x)) * 4 + c] = static_cast<unsigned char>((at(x0, y0) + at(x1, y0) + at(x0, y1) + at(x1, y1) + 2) / 4);
                    }
                }
            }
            const int ox = cellX + T;
            const int oy = cellY + T - 2 * ns;
            for (int y = 0; y < ns; ++y) {
                std::memcpy(base + static_cast<std::size_t>(oy + y) * pitch + static_cast<std::size_t>(ox) * 4, next.data() + static_cast<std::size_t>(y) * ns * 4,
                            static_cast<std::size_t>(ns) * 4);
            }
            pixels.swap(next);
            size = ns;
        }
    }
    t.tex2d->UnlockRect(0);
}

}  // namespace

GlTexture* texturePtr(GLuint id) {
    auto& all = gls().textures;
    return id != 0 && id < all.size() && all[id].exists ? &all[id] : nullptr;
}

bool ensureTexture(GlTexture& t) {
    if (!t.exists || !t.kindKnown || t.width <= 0 || t.height <= 0) return false;
    Device& d = device();
    if (!d.active || d.dev == nullptr) return false;
    if (t.kind == Tex2D) {
        if (t.tex2d != nullptr) return true;
        if (t.attachable) {
            // Drawn into: a default-pool texture with a render-target surface (it cannot be locked; the game writes it with draws).
            HRESULT hr = d.dev->CreateTexture(static_cast<UINT>(t.width), static_cast<UINT>(t.height), 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &t.tex2d, nullptr);
            if (FAILED(hr) || t.tex2d == nullptr) {
                t.tex2d = nullptr;
                return false;
            }
            if (FAILED(t.tex2d->GetSurfaceLevel(0, &t.rtSurface)) || t.rtSurface == nullptr) {
                t.tex2d->Release();
                t.tex2d = nullptr;
                return false;
            }
            t.renderTarget = true;
            ++t.generation;
            return true;
        }
        HRESULT hr = d.dev->CreateTexture(static_cast<UINT>(t.width), static_cast<UINT>(t.height), 1, 0, t.format, D3DPOOL_MANAGED, &t.tex2d, nullptr);
        if (FAILED(hr) && t.floatFormat) {
            // (no managed float texture on this card: the 8-bit stand-in, colours still 0..1)
            t.format = D3DFMT_A8R8G8B8;
            t.floatFormat = false;
            hr = d.dev->CreateTexture(static_cast<UINT>(t.width), static_cast<UINT>(t.height), 1, 0, t.format, D3DPOOL_MANAGED, &t.tex2d, nullptr);
        }
        if (FAILED(hr) || t.tex2d == nullptr) {
            t.tex2d = nullptr;
            return false;
        }
        fillZero2D(t.tex2d, t.width, t.height);
        ++t.generation;
        return true;
    }
    if (t.kind == Tex2DArray) {
        if (t.tex2d != nullptr) return true;
        computeAtlasLayout(t);
        const UINT size = static_cast<UINT>(std::max(1, t.atlasSize));
        if (FAILED(d.dev->CreateTexture(size, size, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &t.tex2d, nullptr)) || t.tex2d == nullptr) {
            t.tex2d = nullptr;
            return false;
        }
        fillZero2D(t.tex2d, static_cast<int>(size), static_cast<int>(size));
        ++t.generation;
        return true;
    }
    if (t.kind == TexCube) {
        if (t.cube != nullptr) return true;
        const UINT side = static_cast<UINT>(t.width);
        if (FAILED(d.dev->CreateCubeTexture(side, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &t.cube, nullptr)) || t.cube == nullptr) {
            t.cube = nullptr;
            return false;
        }
        for (int face = 0; face < 6; ++face) {
            D3DLOCKED_RECT locked{};
            if (SUCCEEDED(t.cube->LockRect(static_cast<D3DCUBEMAP_FACES>(face), 0, &locked, nullptr, 0))) {
                for (UINT y = 0; y < side; ++y) std::memset(static_cast<unsigned char*>(locked.pBits) + static_cast<std::size_t>(y) * static_cast<std::size_t>(locked.Pitch), 0, side * 4);
                t.cube->UnlockRect(static_cast<D3DCUBEMAP_FACES>(face), 0);
            }
        }
        ++t.generation;
        return true;
    }
    if (t.kind == Tex3D) {
        if (t.tex3d != nullptr) return true;
        const D3DFORMAT format = t.r8Format ? D3DFMT_L8 : D3DFMT_A8R8G8B8;
        if (FAILED(d.dev->CreateVolumeTexture(static_cast<UINT>(t.width), static_cast<UINT>(t.height), static_cast<UINT>(std::max(t.depth, 1)), 1, 0, format, D3DPOOL_MANAGED,
                                              &t.tex3d, nullptr)) ||
            t.tex3d == nullptr) {
            t.tex3d = nullptr;
            return false;
        }
        D3DLOCKED_BOX locked{};
        if (SUCCEEDED(t.tex3d->LockBox(0, &locked, nullptr, 0))) {
            const auto bytes = static_cast<std::size_t>(locked.SlicePitch) * static_cast<std::size_t>(std::max(t.depth, 1));
            std::memset(locked.pBits, 0, bytes);
            t.tex3d->UnlockBox(0);
        }
        ++t.generation;
        return true;
    }
    return false;
}

void releaseRenderTargetTextures() {
    for (GlTexture& t : gls().textures) {
        if (t.renderTarget) releaseTexture(t);
    }
    Device& d = device();
    d.renderTarget = nullptr;
    d.currentIsBackbuffer = true;
}

void releaseTextureObjects() {
    for (GlTexture& t : gls().textures) releaseTexture(t);
}

void createDummyTextures() {
    GlState& s = gls();
    Device& d = device();
    const GLuint savedBinding[4] = {s.units[0].texture[0], s.units[0].texture[1], s.units[0].texture[2], s.units[0].texture[3]};
    const int savedUnit = s.activeUnit;
    s.activeUnit = 0;
    const GLenum targets[4] = {kTexture2D, kTexture2DArray, kTexture3D, kTextureCube};
    const unsigned char black[4] = {0, 0, 0, 255};
    for (int kind = 0; kind < 4; ++kind) {
        glemu::GenTextures(1, &d.dummyTextures[kind]);
        glemu::BindTexture(targets[kind], d.dummyTextures[kind]);
        if (kind == TexCube) {
            for (GLenum face = 0; face < 6; ++face) glemu::TexImage2D(kCubeFirstFace + face, 0, gl::RGBA8, 1, 1, 0, gl::RGBA, gl::UNSIGNED_BYTE, black);
        } else if (kind == Tex2D) {
            glemu::TexImage2D(targets[kind], 0, gl::RGBA8, 1, 1, 0, gl::RGBA, gl::UNSIGNED_BYTE, black);
        } else if (kind == Tex2DArray) {
            std::vector<unsigned char> tile(16 * 16 * 4, 0);
            for (std::size_t i = 3; i < tile.size(); i += 4) tile[i] = 255;
            glemu::TexImage3D(targets[kind], 0, gl::RGBA8, 16, 16, 1, 0, gl::RGBA, gl::UNSIGNED_BYTE, tile.data());
        } else {
            glemu::TexImage3D(targets[kind], 0, gl::RGBA8, 1, 1, 1, 0, gl::RGBA, gl::UNSIGNED_BYTE, black);
        }
        glemu::TexParameteri(targets[kind], gl::TEXTURE_MIN_FILTER, static_cast<GLint>(gl::NEAREST));
        glemu::TexParameteri(targets[kind], gl::TEXTURE_MAG_FILTER, static_cast<GLint>(gl::NEAREST));
        glemu::TexParameteri(targets[kind], gl::TEXTURE_WRAP_S, static_cast<GLint>(gl::CLAMP_TO_EDGE));
        glemu::TexParameteri(targets[kind], gl::TEXTURE_WRAP_T, static_cast<GLint>(gl::CLAMP_TO_EDGE));
        glemu::TexParameteri(targets[kind], gl::TEXTURE_WRAP_R, static_cast<GLint>(gl::CLAMP_TO_EDGE));
    }
    for (int kind = 0; kind < 4; ++kind) s.units[0].texture[kind] = savedBinding[kind];
    s.activeUnit = savedUnit;
}

namespace {

// The last binding handed out per texture unit and kind. Almost every draw binds the same block atlas and light map, and
// the filters, wrap modes and atlas layout behind a binding only change with the texture's generation.
struct SamplerCacheEntry {
    GLuint id = 0;
    int kind = -1;
    std::uint32_t generation = 0;
    bool valid = false;
    SamplerBinding binding;
};
std::array<std::array<SamplerCacheEntry, 4>, 16> g_samplerCache;

}  // namespace

void samplerFor(int unit, int kind, SamplerBinding& out) {
    GlState& s = gls();
    GLuint id = s.units[unit].texture[kind];
    GlTexture* t = texturePtr(id);
    SamplerCacheEntry* entry = unit >= 0 && unit < 16 ? &g_samplerCache[static_cast<std::size_t>(unit)][static_cast<std::size_t>(kind)] : nullptr;
    // On the hot path (the same tile or section drawn again and again) the cached binding is still good: no D3D object lookup.
    if (t != nullptr && entry != nullptr && entry->valid && entry->id == id && entry->kind == kind && entry->generation == t->generation) {
        out = entry->binding;
        return;
    }
    if (t == nullptr || !ensureTexture(*t)) {
        id = device().dummyTextures[kind];
        t = texturePtr(id);
        if (t == nullptr || !ensureTexture(*t)) {
            out = SamplerBinding{};
            return;
        }
    }
    if (entry != nullptr && entry->valid && entry->id == id && entry->kind == kind && entry->generation == t->generation) {
        out = entry->binding;
        return;
    }
    if (kind == Tex3D) out.texture = t->tex3d;
    else if (kind == TexCube) out.texture = t->cube;
    else out.texture = t->tex2d;

    const auto filterOf = [](GLenum f, bool& mip) {
        mip = false;
        switch (f) {
            case gl::NEAREST: return D3DTEXF_POINT;
            case gl::LINEAR: return D3DTEXF_LINEAR;
            case 0x2700: mip = true; return D3DTEXF_POINT;   // NEAREST_MIPMAP_NEAREST
            case 0x2701: mip = true; return D3DTEXF_LINEAR;  // LINEAR_MIPMAP_NEAREST
            case 0x2702: mip = true; return D3DTEXF_POINT;   // NEAREST_MIPMAP_LINEAR
            case 0x2703: mip = true; return D3DTEXF_LINEAR;  // LINEAR_MIPMAP_LINEAR
            default: return D3DTEXF_LINEAR;
        }
    };
    const auto wrapOf = [](GLenum w) {
        switch (w) {
            case gl::CLAMP_TO_EDGE: return D3DTADDRESS_CLAMP;
            case kMirroredRepeat: return D3DTADDRESS_MIRROR;
            case kClampToBorder: return D3DTADDRESS_BORDER;
            default: return D3DTADDRESS_WRAP;
        }
    };
    if (kind == Tex2DArray) {
        // Read through the HLSL's own cell lookup (tex2Dlod at texel centres): point sampling, no D3D mip selection, no wrapping at the atlas edges.
        out.minFilter = D3DTEXF_POINT;
        out.magFilter = D3DTEXF_POINT;
        out.mipFilter = D3DTEXF_NONE;
        out.addrU = out.addrV = out.addrW = D3DTADDRESS_CLAMP;
        out.flattenedArray = true;
        const int levels = std::clamp(std::min(t->levelsDefined, t->maxLevel + 1), 1, 5);
        out.arrayParams[0] = static_cast<float>(std::max(t->atlasCols, 1));
        out.arrayParams[1] = static_cast<float>(std::max(t->atlasTile, 1));
        out.arrayParams[2] = 1.0f / static_cast<float>(std::max(t->atlasSize, 1));
        out.arrayParams[3] = static_cast<float>(levels - 1);
    } else {
        bool mipMin = false, mipMag = false;
        out.minFilter = filterOf(t->minFilter, mipMin);
        out.magFilter = filterOf(t->magFilter, mipMag);
        out.mipFilter = mipMin ? ((t->minFilter == 0x2702 || t->minFilter == 0x2703) ? D3DTEXF_LINEAR : D3DTEXF_POINT) : D3DTEXF_NONE;
        out.addrU = wrapOf(t->wrapS);
        out.addrV = wrapOf(t->wrapT);
        out.addrW = wrapOf(t->wrapR);
        // (many shader model 2.0 cards read a texture whose size is not a power of two only when it is clamped)
        const auto oddSize = [](int v) { return (v & (v - 1)) != 0; };
        if ((device().caps.TextureCaps & D3DPTEXTURECAPS_POW2) != 0 && (oddSize(t->width) || oddSize(t->height))) out.addrU = out.addrV = D3DTADDRESS_CLAMP;
        out.flattenedArray = false;
    }
    if (entry != nullptr) {
        entry->id = id;
        entry->kind = kind;
        entry->generation = t->generation;
        entry->valid = true;
        entry->binding = out;
    }
}

bool currentRenderTarget(RenderTargetInfo& out) {
    Device& d = device();
    if (!d.active || d.dev == nullptr) return false;
    GlState& s = gls();
    if (s.framebuffer == 0) {
        out.surface = nullptr;
        out.backbuffer = true;
        out.width = d.width;
        out.height = d.height;
        return true;
    }
    if (s.framebuffer >= s.framebuffers.size() || !s.framebuffers[s.framebuffer].exists) return false;
    GlTexture* t = texturePtr(s.framebuffers[s.framebuffer].colorTexture);
    if (t == nullptr || !ensureTexture(*t) || t->rtSurface == nullptr) return false;
    out.surface = t->rtSurface;
    out.backbuffer = false;
    out.width = t->width;
    out.height = t->height;
    return true;
}

void bindRenderTarget(const RenderTargetInfo& target, bool withDepth) {
    Device& d = device();
    if (!d.active || d.dev == nullptr) return;
    if (target.backbuffer) {
        if (d.currentIsBackbuffer && d.renderTarget == nullptr) return;
        // (a change of target ends the scene; the next Clear or draw begins it again)
        endScene();
        // (the back buffer by its surface: SetRenderTarget(0, nullptr) is refused while a depth surface from a frame-buffer texture
        //  is still attached, and the depth is let go before the target changes either way)
        IDirect3DSurface9* bb = nullptr;
        const HRESULT hb = d.dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
        d.dev->SetDepthStencilSurface(nullptr);
        const HRESULT h1 = SUCCEEDED(hb) && bb != nullptr ? d.dev->SetRenderTarget(0, bb) : E_FAIL;
        d.viewportKnown = d.scissorKnown = false;  // (SetRenderTarget resets both)
        if (bb != nullptr) bb->Release();
        const HRESULT h2 = d.dev->SetDepthStencilSurface(d.depthSurface);
        if (FAILED(h1) || FAILED(h2)) return;
        d.currentIsBackbuffer = true;
        d.renderTarget = nullptr;
        return;
    }
    if (!d.currentIsBackbuffer && d.renderTarget == target.surface) return;
    endScene();
    d.dev->SetDepthStencilSurface(nullptr);
    const HRESULT h1 = d.dev->SetRenderTarget(0, target.surface);
    d.viewportKnown = d.scissorKnown = false;
    const HRESULT h2 = d.dev->SetDepthStencilSurface(withDepth ? d.depthSurface : nullptr);
    if (FAILED(h1) || FAILED(h2)) return;
    d.currentIsBackbuffer = false;
    d.renderTarget = target.surface;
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
        releaseTexture(*t);
        for (GlFramebuffer& fb : s.framebuffers) {
            if (fb.colorTexture == ids[i]) fb.colorTexture = 0;
        }
        for (Unit& u : s.units) {
            for (GLuint& bound : u.texture) {
                if (bound == ids[i]) bound = 0;
            }
        }
        for (GLuint& dummy : device().dummyTextures) {
            if (dummy == ids[i]) dummy = 0;
        }
        *t = GlTexture{};
    }
}

void BindTexture(GLenum target, GLuint id) {
    TexKind kind;
    if (!kindOfTarget(target, kind)) return;
    GlState& s = gls();
    if (id != 0 && texturePtr(id) == nullptr) return;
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

void TexImage3D(GLenum target, GLint level, GLint internalFormat, GLsizei width, GLsizei height, GLsizei depth, GLint, GLenum format, GLenum type,
                const void* data) {
    specify(target, level, internalFormat, width, height, depth, format, type, data);
}

void TexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, const void* data) {
    GlTexture* t = boundTexture(target);
    if (t == nullptr) return;
    const int face = t->kind == TexCube && target >= kCubeFirstFace ? static_cast<int>(target - kCubeFirstFace) : 0;
    upload(*t, level, x, y, face, width, height, 1, format, type, data);
}

void TexSubImage3D(GLenum target, GLint level, GLint x, GLint y, GLint z, GLsizei width, GLsizei height, GLsizei depth, GLenum format, GLenum type,
                   const void* data) {
    GlTexture* t = boundTexture(target);
    if (t == nullptr) return;
    upload(*t, level, x, y, z, width, height, depth, format, type, data);
}

void TexParameteri(GLenum target, GLenum name, GLint value) {
    GlTexture* t = boundTexture(target);
    if (t == nullptr) return;
    const auto v = static_cast<GLenum>(value);
    GLenum* slot = nullptr;
    switch (name) {
        case gl::TEXTURE_MIN_FILTER: slot = &t->minFilter; break;
        case gl::TEXTURE_MAG_FILTER: slot = &t->magFilter; break;
        case gl::TEXTURE_WRAP_S: slot = &t->wrapS; break;
        case gl::TEXTURE_WRAP_T: slot = &t->wrapT; break;
        case gl::TEXTURE_WRAP_R: slot = &t->wrapR; break;
        case kTextureMaxLevel:
            if (t->maxLevel != value) ++t->generation;
            t->maxLevel = value;
            break;
        default: break;
    }
    if (slot != nullptr && *slot != v) {
        *slot = v;
        ++t->generation;
    }
}

void PixelStorei(GLenum name, GLint value) {
    if (name == gl::UNPACK_ALIGNMENT) gls().unpackAlignment = value;
    else if (name == gl::PACK_ALIGNMENT) gls().packAlignment = value;
}

void GenerateMipmap(GLenum target) {
    TexKind kind;
    if (!kindOfTarget(target, kind)) return;
    GlTexture* t = boundTexture(target);
    if (t == nullptr || !ensureTexture(*t)) return;
    if (kind == Tex2DArray) generateAtlasMipmaps(*t);
}

}  // namespace glemu

}  // namespace falcon::d3d9
