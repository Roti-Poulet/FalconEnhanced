#include "sw_state.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <thread>

namespace falcon::software {
namespace {

struct V2 { float x, y; };
struct V3 { float x, y, z; };
struct V4 { float x, y, z, w; };
V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V3 operator*(V3 a, V3 b) { return {a.x * b.x, a.y * b.y, a.z * b.z}; }
V3 operator*(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
V3 normalize(V3 a) {
    const float l = std::sqrt(dot(a, a));
    return l > 0.0f ? a * (1.0f / l) : a;
}
float clamp01(float v) { return v > 0.0f ? (v < 1.0f ? v : 1.0f) : 0.0f; }  // (NaN gives 0)
float mix(float a, float b, float t) { return a + (b - a) * t; }
V3 mix(V3 a, V3 b, float t) { return a + (b - a) * t; }
int ifloor(float v) {
    const int i = static_cast<int>(v);
    return i - (static_cast<float>(i) > v ? 1 : 0);
}
float fract(float v) { return v - static_cast<float>(ifloor(v)); }

struct ByteTable {
    float v[256];
    ByteTable() {
        for (int i = 0; i < 256; ++i) v[i] = static_cast<float>(i) * (1.0f / 255.0f);
    }
};
const ByteTable kByte;
V4 unpack(std::uint32_t c) { return {kByte.v[c & 255u], kByte.v[(c >> 8) & 255u], kByte.v[(c >> 16) & 255u], kByte.v[c >> 24]}; }
std::uint32_t pack(V4 c) {
    const auto b = [](float v) { return static_cast<std::uint32_t>(clamp01(v) * 255.0f + 0.5f); };
    return b(c.x) | (b(c.y) << 8) | (b(c.z) << 16) | (b(c.w) << 24);
}
V3 rgb(V4 c) { return {c.x, c.y, c.z}; }

// ---- texture sampling --------------------------------------------------------------------------------------------------------
int wrap(int i, int n, gl::GLenum mode) {
    if (mode == gl::REPEAT) {
        if ((n & (n - 1)) == 0) return i & (n - 1);
        i %= n;
        return i < 0 ? i + n : i;
    }
    return std::clamp(i, 0, n - 1);
}

// Blends two packed colours, all four channels at once (two per 32-bit lane pair): w is 0..256, the weight of b.
std::uint32_t lerp8(std::uint32_t a, std::uint32_t b, std::uint32_t w) {
    const std::uint32_t rb = ((a & 0x00FF00FFu) * (256u - w) + (b & 0x00FF00FFu) * w + 0x00800080u) >> 8;
    const std::uint32_t ag = ((a >> 8) & 0x00FF00FFu) * (256u - w) + ((b >> 8) & 0x00FF00FFu) * w + 0x00800080u;
    return (rb & 0x00FF00FFu) | (ag & 0xFF00FF00u);
}

V4 sampleLevel(const Texture& t, const Level& l, float u, float v, int layer, bool linear) {
    const std::uint32_t* p = l.color.data() + static_cast<std::size_t>(std::clamp(layer, 0, l.depth - 1)) * static_cast<std::size_t>(l.width) * static_cast<std::size_t>(l.height);
    float x = u * static_cast<float>(l.width), y = v * static_cast<float>(l.height);
    if (!linear) return unpack(p[wrap(ifloor(y), l.height, t.wrapT) * l.width + wrap(ifloor(x), l.width, t.wrapS)]);
    x -= 0.5f;
    y -= 0.5f;
    const int ix = ifloor(x), iy = ifloor(y);
    const std::uint32_t wx = static_cast<std::uint32_t>((x - static_cast<float>(ix)) * 256.0f), wy = static_cast<std::uint32_t>((y - static_cast<float>(iy)) * 256.0f);
    const int x0 = wrap(ix, l.width, t.wrapS), x1 = wrap(ix + 1, l.width, t.wrapS);
    const int y0 = wrap(iy, l.height, t.wrapT) * l.width, y1 = wrap(iy + 1, l.height, t.wrapT) * l.width;
    return unpack(lerp8(lerp8(p[y0 + x0], p[y0 + x1], wx), lerp8(p[y1 + x0], p[y1 + x1], wx), wy));  // (8-bit weights: within one level of the float blend)
}

// lod: log2 of texels per pixel at level 0. An unbound texture reads as transparent black.
V4 sample(const Texture* t, float u, float v, float lod = 0.0f, int layer = 0) {
    if (t == nullptr || t->levels.empty() || t->levels[0].color.empty()) return {0, 0, 0, 0};
    if (!(std::fabs(u) <= 65536.0f) || !(std::fabs(v) <= 65536.0f)) {  // (NaN, infinity and the far out of range)
        if (!std::isfinite(u) || !std::isfinite(v)) return {0, 0, 0, 0};
        u = std::clamp(u, -65536.0f, 65536.0f);
        v = std::clamp(v, -65536.0f, 65536.0f);
    }
    const bool minifying = lod > 0.0f;
    const gl::GLenum filter = minifying ? t->minFilter : t->magFilter;
    const bool linear = filter == gl::LINEAR;
    int level = 0;
    if (minifying && (t->minFilter == gl::NEAREST_MIPMAP_NEAREST || t->minFilter == gl::NEAREST_MIPMAP_LINEAR)) {
        level = std::clamp(static_cast<int>(lod + 0.5f), 0, std::min(t->maxLevel, static_cast<int>(t->levels.size()) - 1));
        while (level > 0 && t->levels[static_cast<std::size_t>(level)].color.empty()) --level;
    }
    return sampleLevel(*t, t->levels[static_cast<std::size_t>(level)], u, v, layer, linear);
}

V4 sampleCube(const Texture* t, V3 d) {
    const float ax = std::fabs(d.x), ay = std::fabs(d.y), az = std::fabs(d.z);
    int face;
    float sc, tc, ma;
    if (ax >= ay && ax >= az) { face = d.x > 0 ? 0 : 1; sc = d.x > 0 ? -d.z : d.z; tc = -d.y; ma = ax; }
    else if (ay >= az) { face = d.y > 0 ? 2 : 3; sc = d.x; tc = d.y > 0 ? d.z : -d.z; ma = ay; }
    else { face = d.z > 0 ? 4 : 5; sc = d.z > 0 ? d.x : -d.x; tc = -d.y; ma = az; }
    if (ma <= 0.0f) return {0, 0, 0, 1};
    return sample(t, (sc / ma + 1.0f) * 0.5f, (tc / ma + 1.0f) * 0.5f, 0.0f, face);
}

// ---- the fragment shaders ----------------------------------------------------------------------------------------------------
struct Frag {
    const DrawState& s;
    const float* v;     // interpolated varyings
    const float* flat;
    V3 faceNormal;      // of the triangle, from its positions (the dFdx/dFdy normal)
    float lod;
    const float* u(Uniform n) const { return s.u[n].f; }
    V3 u3(Uniform n) const { return {u(n)[0], u(n)[1], u(n)[2]}; }
};

V3 lightColor(const Frag& f, float sky, float block) {
    if (f.s.lightLut) return rgb(sample(f.s.sampler[uLightmap], sky * (15.0f / 16.0f) + 0.5f / 16.0f, block * (15.0f / 16.0f) + 0.5f / 16.0f));
    const float bb = (block / (4.0f - 3.0f * block)) * 1.4f, sb = sky / (4.0f - 3.0f * sky);
    const float k = 0.9f * (2.0f * block - 1.0f) * (2.0f * block - 1.0f);
    V3 c = V3{sb, sb, sb} + mix(V3{1.0f, 0.84705883f, 0.54901963f}, V3{1, 1, 1}, k) * bb;
    c = {clamp01(c.x), clamp01(c.y), clamp01(c.z)};
    const float m = std::max({c.x, c.y, c.z});
    if (m > 0.0f) {
        const float i = 1.0f - m;
        c = mix(c, c * ((1.0f - i * i * i * i) / m), f.u(uGamma)[0]);
    }
    return c;
}

V3 endPortal(const Frag& f, const float* tp, int layers) {
    static constexpr float kColors[16][3] = {
        {0.022087f, 0.098399f, 0.110818f}, {0.011892f, 0.095924f, 0.089485f}, {0.027636f, 0.101689f, 0.100326f}, {0.046564f, 0.109883f, 0.114838f},
        {0.064901f, 0.117696f, 0.097189f}, {0.063761f, 0.086895f, 0.123646f}, {0.084817f, 0.111994f, 0.166380f}, {0.097489f, 0.154120f, 0.091064f},
        {0.106152f, 0.131144f, 0.195191f}, {0.097721f, 0.110188f, 0.187229f}, {0.133516f, 0.138278f, 0.148582f}, {0.070006f, 0.243332f, 0.235792f},
        {0.196766f, 0.142899f, 0.214696f}, {0.047281f, 0.315338f, 0.321970f}, {0.204675f, 0.390010f, 0.302066f}, {0.080955f, 0.314821f, 0.661491f}};
    if (tp[3] == 0.0f) return {0, 0, 0};
    const float x = tp[0] / tp[3], y = tp[1] / tp[3];
    V3 color = rgb(sample(f.s.sampler[uEndSky], x, y)) * V3{kColors[0][0], kColors[0][1], kColors[0][2]};
    const float time = f.u(uEndTime)[0] * 1.5f;
    for (int i = 0; i < layers && i < 16; ++i) {
        const float layer = static_cast<float>(i + 1);
        const float angle = (layer * layer * 4321.0f + layer * 9.0f) * 2.0f * 0.0174532925f;
        const float c = std::cos(angle), sn = std::sin(angle), k = (4.5f - layer / 4.0f) * 2.0f;
        // texProj * (mat4(scale * rotate) * translate * scaleTranslate), divided by its w (which the matrices leave alone).
        const float u = 0.5f * ((x * c - y * sn) * k + 17.0f / layer) + 0.25f;
        const float v = 0.5f * ((x * sn + y * c) * k + (2.0f + layer / 1.5f) * time) + 0.25f;
        color = color + rgb(sample(f.s.sampler[uEndPortal], u, v)) * V3{kColors[i][0], kColors[i][1], kColors[i][2]};
    }
    return color;
}

float hash13(V3 p) {
    p = {fract(p.x * 0.1031f), fract(p.y * 0.1031f), fract(p.z * 0.1031f)};
    const float d = p.x * (p.z + 31.32f) + p.y * (p.y + 31.32f) + p.z * (p.x + 31.32f);
    p = p + V3{d, d, d};
    return fract((p.x + p.y) * p.z);
}

// Each returns false to discard the fragment.
template <Program P>
bool shade(const Frag& f, V4& out);

template <> bool shade<Program::Gui>(const Frag& f, V4& out) {
    const V4 t = sample(f.s.sampler[uTexture], f.v[0], f.v[1], f.lod);
    out = {t.x * f.v[2], t.y * f.v[3], t.z * f.v[4], t.w * f.v[5]};
    return !(out.w == 0.0f || out.w < f.u(uCutoff)[0]);
}

template <> bool shade<Program::Panorama>(const Frag& f, V4& out) {
    out = sampleCube(f.s.sampler[uSky], {f.v[0], f.v[1], f.v[2]});
    return true;
}

template <> bool shade<Program::Blur>(const Frag& f, V4& out) {
    const float* size = f.u(uInSize);
    const float* dir = f.u(uBlurDir);
    const float radius = std::min(f.u(uRadius)[0], 64.0f);
    const float sx = dir[0] / size[0], sy = dir[1] / size[1];
    V4 sum{0, 0, 0, 0};
    const auto add = [&](float a, float w) {
        const V4 t = sample(f.s.sampler[uInput], f.v[0] + sx * a, f.v[1] + sy * a);
        sum = {sum.x + t.x * w, sum.y + t.y * w, sum.z + t.z * w, sum.w + t.w * w};
    };
    for (float a = -radius + 0.5f; a <= radius; a += 2.0f) add(a, 1.0f);
    add(radius, 0.5f);
    const float k = 1.0f / (radius + 0.5f);
    out = {sum.x * k, sum.y * k, sum.z * k, sum.w * k};
    return true;
}

template <> bool shade<Program::Arm>(const Frag& f, V4& out) {
    const V4 c = sample(f.s.sampler[uSkin], f.v[0], f.v[1], f.lod);
    if (c.w < 0.1f) return false;
    const float* fr = f.u(uFogRange);
    const float* env = f.u(uEnvFog);
    const float fog = std::max(clamp01((f.v[3] - fr[0]) / (fr[1] - fr[0])), clamp01((f.v[3] - env[0]) / (env[1] - env[0])));
    const V3 col = mix(rgb(c) * f.v[2] * f.u3(uLight), f.u3(uFogColor), fog);
    out = {col.x, col.y, col.z, 1.0f};
    return true;
}

template <> bool shade<Program::Entity>(const Frag& f, V4& out) {
    const V4 c = sample(f.s.sampler[uSkin], f.v[0], f.v[1], f.lod);
    if (c.w < 0.1f) return false;
    V3 lit = rgb(c) * f.u3(uTint) * f.v[2];
    lit = mix(V3{1, 0, 0}, lit, 1.0f - 0.3f * f.u(uHurt)[0]);
    float fog = 0.0f;
    for (const Uniform n : {uFogRange, uEnvFog}) {
        const float* r = f.u(n);
        if (r[1] - r[0] > 0.0f) fog = std::max(fog, clamp01((f.v[3] - r[0]) / (r[1] - r[0])));
    }
    const V3 col = mix(lit * f.u3(uLight), f.u3(uFogColor), fog);
    out = {col.x, col.y, col.z, 1.0f};
    return true;
}

template <> bool shade<Program::World>(const Frag& f, V4& out) {
    // v: uv 0-1, tint 2-4, light 5-6, pos 7-9, dist 10, fade 11, texProj 12-15.  flat: layer, face, alphaCut
    const float layer = f.flat[0], dist = f.v[10];
    const float* fr = f.u(uFogRange);
    const float* env = f.u(uEnvFog);
    const float fog = std::max(clamp01((dist - fr[0]) * fr[1]), clamp01((dist - env[0]) * env[1]));
    const float portal = f.u(uEndPortalLayer)[0];
    if (portal >= 0.0f && (std::fabs(layer - portal) < 0.5f || std::fabs(layer - f.u(uEndGatewayLayer)[0]) < 0.5f)) {
        const V3 col = mix(endPortal(f, f.v + 12, std::fabs(layer - portal) < 0.5f ? 15 : 16), f.u3(uFogColor), fog);
        out = {col.x, col.y, col.z, f.v[11]};
        return true;
    }
    const V4 c = sample(f.s.sampler[uTex], f.v[0], f.v[1], f.lod, static_cast<int>(layer + 0.5f));
    if (f.s.alphaTest && c.w < f.flat[2]) return false;
    float block = f.v[6];
    if (f.u(uHeldOn)[0] > 0.5f) {
        const V3 pos{f.v[7], f.v[8], f.v[9]};
        V3 n = f.faceNormal;
        if (f.flat[1] > 0.5f) {
            const int face = static_cast<int>(f.flat[1] + 0.5f) - 1;
            const float sign = (face & 1) == 0 ? 1.0f : -1.0f;
            n = face < 2 ? V3{sign, 0, 0} : (face < 4 ? V3{0, sign, 0} : V3{0, 0, sign});
        }
        if (dot(n, pos) > 0.0f) n = n * -1.0f;
        const Texture* held = f.s.sampler[uHeldLight];
        if (held != nullptr && !held->levels.empty()) {
            const V3 q = (pos + n * 0.5f - f.u3(uHeldOrigin)) * (1.0f / 32.0f);
            const int z = std::clamp(ifloor(q.z * static_cast<float>(held->levels[0].depth)), 0, held->levels[0].depth - 1);
            block = std::max(block, sample(held, q.x, q.y, 0.0f, z).x);
        }
    }
    const V3 tint{f.v[2], f.v[3], f.v[4]};
    const V3 col = mix(rgb(c) * (tint * lightColor(f, f.v[5], block)), f.u3(uFogColor), fog);
    out = {col.x, col.y, col.z, c.w * f.v[11]};
    return true;
}

template <> bool shade<Program::Lod>(const Frag& f, V4& out) {
    // v: color 0-2, dist 3, uv 4-5, xz 6-7, pos 8-10.  flat: layer, flat (water)
    const bool water = f.flat[1] >= 0.5f;
    const float r2 = f.u(uHoleRadius2)[0];
    const float ix = (f.v[6] - f.u(uHoleOrigin)[0]) / 16.0f, iz = (f.v[7] - f.u(uHoleOrigin)[1]) / 16.0f;
    const float cx = static_cast<float>(ifloor(ix)), cz = static_cast<float>(ifloor(iz));
    const auto outside = [r2](float x, float z) { return x * x + z * z > r2; };
    bool under = cx * cx + cz * cz <= r2, atEdge = false;
    if (under) {
        const float ex = (ix - cx) * 16.0f, ez = (iz - cz) * 16.0f;
        const float margin = std::min(1.0f, 0.002f * f.v[3]);  // (stands in for fwidth)
        if ((ex < margin && outside(cx - 1, cz)) || (ex > 16 - margin && outside(cx + 1, cz)) || (ez < margin && outside(cx, cz - 1)) || (ez > 16 - margin && outside(cx, cz + 1))) {
            under = false;
            atEdge = true;
        }
    }
    if (under && !water) return false;
    const V4 t = sample(f.s.sampler[uTex], f.v[4], f.v[5], water ? 3.0f : f.lod - 0.5f, static_cast<int>(f.flat[0] + 0.5f));
    if (t.w < 0.1f && !water) return false;
    const V3 light = rgb(sample(f.s.sampler[uLightmap], 15.0f / 16.0f + 0.5f / 16.0f, 0.5f / 16.0f));
    const float* fr = f.u(uFogRange);
    const float* env = f.u(uEnvFog);
    const float dist = f.v[3];
    const float far = clamp01((clamp01(std::max(0.0f, dist - fr[0]) / std::max(1.0f, fr[1] - fr[0])) - 0.58f) / 0.42f);
    const float fog = std::max(far * far, clamp01((dist - env[0]) / std::max(1.0f, env[1] - env[0])));
    const V3 view = normalize(V3{-f.v[8], -f.v[9], -f.v[10]});
    V3 n = f.faceNormal;
    if (dot(n, view) < 0.0f) n = n * -1.0f;
    const V3 sun{0.3497f, 0.8493f, 0.3997f};
    V3 col = rgb(t) * V3{f.v[0], f.v[1], f.v[2]} * (0.82f + 0.18f * clamp01(dot(n, sun)));
    const float glint = std::max(dot(n, normalize(sun + view)), 0.0f);
    if (water) {
        const float a = clamp01(dist / std::max(100.0f, fr[1]));
        const float b = 1.0f - std::max(dot(n, view), 0.0f);
        col = mix(col, f.u3(uFogColor), mix(a * a * a * 0.35f, b * b * b * 0.35f, 0.5f));
        const float p = 0.12f * std::pow(glint, 48.0f);
        col = col + V3{p, p, p};
    } else {
        const float p = 0.035f * std::pow(glint, 32.0f);
        col = col + V3{p, p, p};
    }
    V3 lit = col * light;
    if (under) lit = {0.065f, 0.065f, 0.065f};
    else if (atEdge && water) lit = mix(V3{0.065f, 0.065f, 0.065f}, lit, 0.5f);
    const V3 res = mix(lit, f.u3(uFogColor), fog);
    out = {res.x, res.y, res.z, 1.0f};
    return true;
}

template <> bool shade<Program::Sky>(const Frag& f, V4& out) {
    const float* tn = f.u(uTan);
    const V3 d = normalize(f.u3(uForward) + f.u3(uRight) * (f.v[0] * tn[0]) + f.u3(uUp) * (f.v[1] * tn[1]));
    V3 color = mix(f.u3(uHorizon), f.u3(uZenith), std::sqrt(clamp01(d.y)));
    const V3 sunDir = f.u3(uSunDir);
    const float stars = f.u(uStars)[0];
    const float* glow = f.u(uGlow);
    out = {color.x, color.y, color.z, 1.0f};
    if (stars <= 0.0f && glow[3] <= 0.0f && std::fabs(dot(d, sunDir)) < 0.9f) return true;
    if (stars > 0.0f && d.y > -0.02f) {
        const float* a = f.u(uAngle);
        const V3 dr{d.x * a[1] + d.y * a[0], -d.x * a[0] + d.y * a[1], d.z};
        const float h = hash13({static_cast<float>(ifloor(dr.x * 160)), static_cast<float>(ifloor(dr.y * 160)), static_cast<float>(ifloor(dr.z * 160))});
        if (h > 0.9955f) {
            const float b = clamp01(stars * 2.0f * (0.7f + 0.3f * fract(h * 531.0f)));
            color = color + V3{b, b, b};
        }
    }
    if (dot(sunDir, sunDir) > 0.25f) {
        const V3 hs{sunDir.x, 0.0f, sunDir.z};
        const float hl = std::sqrt(dot(hs, hs));
        if (glow[3] > 0.0f && hl > 1.0e-4f) {
            const V3 s = hs * (1.0f / hl);
            const float ds = dot(d, s);
            if (ds > 0.05f) {
                const float qx = dot(d, cross({0, 1, 0}, s)) * (100.0f / ds), qy = d.y * (100.0f / ds);
                color = mix(color, {glow[0], glow[1], glow[2]}, glow[3] * clamp01(1.0f - std::sqrt(qx * qx + qy * qy) / 120.0f));
            }
        }
        const V3 across{0, 0, 1};
        const float toSun = dot(d, sunDir);
        const auto body = [&](float towards, V3 dir, float halfSize, bool moon) {
            const float qx = dot(d, across) * (100.0f / towards) / halfSize, qy = dot(d, cross(across, dir)) * (100.0f / towards) / halfSize;
            if (std::fabs(qx) >= 1.0f || std::fabs(qy) >= 1.0f) return;
            const V4 t = moon ? sample(f.s.sampler[uCelestial], 0.5f - qx * 0.5f, (0.5f - qy * 0.5f + 1.0f + f.u(uMoon)[0]) / 9.0f)
                              : sample(f.s.sampler[uCelestial], qx * 0.5f + 0.5f, (qy * 0.5f + 0.5f) / 9.0f);
            color = color + rgb(t) * t.w;
        };
        if (toSun > 0.9f) body(toSun, sunDir, 30.0f, false);
        if (-toSun > 0.95f) body(-toSun, sunDir * -1.0f, 20.0f, true);
    }
    out = {color.x, color.y, color.z, 1.0f};
    return true;
}

template <> bool shade<Program::Lines>(const Frag& f, V4& out) {
    out = {f.v[0], f.v[1], f.v[2], f.v[3]};
    return true;
}

template <> bool shade<Program::Cracks>(const Frag& f, V4& out) {
    out = sample(f.s.sampler[uTex], f.v[0], f.v[1], f.lod);
    return out.w >= 0.01f;
}

template <> bool shade<Program::Sprite>(const Frag& f, V4& out) {
    // v: uv 0-1, color 2-5, dist 6.  flat: layer, fromBlocks
    V3 col{f.v[2], f.v[3], f.v[4]};
    float alpha;
    if (f.flat[0] < -1.5f) {
        const float dx = f.v[0] * 2 - 1, dy = f.v[1] * 2 - 1;
        alpha = f.v[5] * clamp01(1.0f - dx * dx - dy * dy);
    } else {
        const V4 t = f.flat[1] > 0.5f ? sample(f.s.sampler[uPictures], f.v[0], f.v[1], f.lod, static_cast<int>(f.flat[0] + 0.5f))
                                      : sample(f.s.sampler[uPicture], f.v[0], f.v[1], f.lod);
        alpha = t.w * f.v[5];
        col = rgb(t) * col;
    }
    if (alpha < 0.02f) return false;
    if (f.u(uFullbright)[0] < 0.5f) col = col * rgb(sample(f.s.sampler[uLightmap], 15.5f / 16.0f, 0.5f / 16.0f));
    const float* fr = f.u(uFogRange);
    col = mix(col, f.u3(uFogColor), clamp01((f.v[6] - fr[0]) / std::max(1.0f, fr[1] - fr[0])));
    out = {col.x, col.y, col.z, alpha};
    return true;
}

// ---- triangles ----------------------------------------------------------------------------------------------------------------
}  // namespace

struct Tri {
    Tri() {}  // (no zero-filling: setupTriangle writes every field)
    std::uint32_t state;
    int x[3], y[3];              // window coordinates in 1/16 pixel
    int minX, minY, maxX, maxY;  // pixels, inclusive, already clipped
    float z[3], invW[3];
    float v[3][kMaxVaryings];  // divided by w
    float flat[3];
    V3 normal;
};

// A run of set-up triangles. A draw call fills one per chunk of its triangles (several threads, one buffer each); the buffers are kept in draw
// order until flush(), which bins pointers to their triangles: nothing is merged or copied a second time.
struct TriBuffer {
    std::vector<Tri> tris;
};

namespace {

std::vector<DrawState> states;
std::vector<const TriBuffer*> segments;
std::size_t triTotal = 0;
std::vector<std::unique_ptr<TriBuffer>> pool;
std::size_t poolUsed = 0;
Target target;

int varyingCount(Program p) {
    switch (p) {
        case Program::World: return 16;
        case Program::Lod: return 11;
        case Program::Sprite: return 7;
        case Program::Gui: return 6;
        case Program::Arm:
        case Program::Entity:
        case Program::Lines: return 4;
        case Program::Panorama: return 3;
        default: return 2;
    }
}
// The world's last four varyings (the projective texture coordinates) only feed the end portal: without one they are neither set up nor interpolated.
int varyingCountFor(const DrawState& s) {
    if (s.program == Program::World && s.u[uEndPortalLayer].f[0] < 0.0f) return 12;
    return varyingCount(s.program);
}

// Which two varyings are the texture coordinates (for choosing a mip level).
int uvAt(Program p) { return p == Program::Lod ? 4 : 0; }
const Texture* mipTexture(const DrawState& s) {
    switch (s.program) {
        case Program::World:
        case Program::Lod:
        case Program::Cracks: return s.sampler[uTex];
        case Program::Gui: return s.sampler[uTexture];
        case Program::Arm:
        case Program::Entity: return s.sampler[uSkin];
        default: return nullptr;
    }
}

float blendFactor(gl::GLenum f, float src, float dst, float srcAlpha) {
    switch (f) {
        case gl::ZERO: return 0.0f;
        case gl::SRC_COLOR: return src;
        case 0x0301: return 1.0f - src;
        case gl::DST_COLOR: return dst;
        case gl::SRC_ALPHA: return srcAlpha;
        case gl::ONE_MINUS_SRC_ALPHA: return 1.0f - srcAlpha;
        default: return 1.0f;
    }
}

long long floorDiv(long long n, long long d) {  // d > 0
    const long long q = n / d;
    return (n % d != 0 && n < 0) ? q - 1 : q;
}

// A value that is linear across the triangle: its value at vertex 0, the two differences to vertices 1 and 2, and its change per pixel to the right.
struct Plane {
    float p0, d1, d2, gx;
};

template <Program P>
void fill(const Tri& t, const DrawState& s, int bandTop, int bandBottom) {
    const int y0 = std::max(t.minY, bandTop), y1 = std::min(t.maxY, bandBottom);
    if (y0 > y1) return;
    // Edge functions in 1/16 pixel, 64 bit: neighbouring triangles share their edges exactly (top-left rule).
    long long a[3], b[3], row[3], bias[3];
    for (int i = 0; i < 3; ++i) {
        const int j = (i + 1) % 3, k = (i + 2) % 3;  // the edge opposite vertex i
        a[i] = t.y[j] - t.y[k];
        b[i] = t.x[k] - t.x[j];
        bias[i] = (a[i] > 0 || (a[i] == 0 && b[i] < 0)) ? 0 : -1;
        row[i] = a[i] * (t.minX * 16 + 8 - t.x[j]) + b[i] * (y0 * 16 + 8 - t.y[j]);
    }
    const long long area = a[0] * (t.x[0] - t.x[1]) + b[0] * (t.y[0] - t.y[1]);
    if (area <= 0) return;
    const float inv = 1.0f / static_cast<float>(area);
    const int count = varyingCountFor(s);
    const Texture* mip = mipTexture(s);
    const bool wantsLod = mip != nullptr && mip->levels.size() > 1;
    const float texW = wantsLod ? static_cast<float>(mip->levels[0].width) : 0.0f, texH = wantsLod ? static_cast<float>(mip->levels[0].height) : 0.0f;

    // Everything the shader gets is linear in the barycentric weights l1 and l2 of vertices 1 and 2 (the varyings are already divided by w), and
    // those are linear in x: along a row each attribute is a plane, a pixel costs one multiply and one add per attribute instead of three and two.
    // Each row starts from the weights of its first pixel, worked out from the exact edge values: they stay in 0..1 there, so nothing is lost to
    // cancellation however far the triangle's box extends to the left.
    const float g1x = static_cast<float>(a[1] * 16) * inv, g2x = static_cast<float>(a[2] * 16) * inv;
    const auto plane = [&](float p0, float p1, float p2) { return Plane{p0, p1 - p0, p2 - p0, g1x * (p1 - p0) + g2x * (p2 - p0)}; };
    const Plane zPlane = plane(t.z[0], t.z[1], t.z[2]), qPlane = plane(t.invW[0], t.invW[1], t.invW[2]);
    Plane planes[kMaxVaryings];
    for (int k = 0; k < count; ++k) planes[k] = plane(t.v[0][k], t.v[1][k], t.v[2][k]);
    const auto uvOf = [&](float l1, float l2, float& u, float& w) {
        const float l0 = 1.0f - l1 - l2;
        const float q = l0 * t.invW[0] + l1 * t.invW[1] + l2 * t.invW[2];
        const int at = uvAt(P);
        u = (l0 * t.v[0][at] + l1 * t.v[1][at] + l2 * t.v[2][at]) / q;
        w = (l0 * t.v[0][at + 1] + l1 * t.v[1][at + 1] + l2 * t.v[2][at + 1]) / q;
    };
    const float g1y = static_cast<float>(b[1] * 16) * inv, g2y = static_cast<float>(b[2] * 16) * inv;  // (the weights' change per row: for the mip level)

    const bool fastBlend = s.srcRgb == gl::SRC_ALPHA && s.dstRgb == gl::ONE_MINUS_SRC_ALPHA;
    const bool test = s.depthTest && target.depth != nullptr;
    const bool lequal = s.depthFunc == gl::LEQUAL;
    const bool writeDepth = test && s.depthWrite;
    const bool unitRange = s.depthNear == 0.0f && s.depthFar == 1.0f;
    const float zRange = s.depthFar - s.depthNear;
    const long long width = t.maxX - t.minX;

    float v[kMaxVaryings];
    for (int y = y0; y <= y1; ++y, row[0] += b[0] * 16, row[1] += b[1] * 16, row[2] += b[2] * 16) {
        // The pixels of this row that are inside, from the three edges (exactly the pixels the per-pixel test would have kept).
        long long lo = 0, hi = width;
        bool empty = false;
        for (int i = 0; i < 3; ++i) {
            const long long c = row[i] + bias[i], step = a[i] * 16;
            if (step > 0) lo = std::max(lo, -floorDiv(c, step));
            else if (step < 0) hi = std::min(hi, floorDiv(c, -step));
            else if (c < 0) empty = true;
        }
        if (empty || lo > hi) continue;

        const int first = static_cast<int>(lo), last = static_cast<int>(hi);
        const float l1r = static_cast<float>(row[1] + a[1] * 16 * lo) * inv, l2r = static_cast<float>(row[2] + a[2] * 16 * lo) * inv;
        const float zRow = zPlane.p0 + l1r * zPlane.d1 + l2r * zPlane.d2, qRow = qPlane.p0 + l1r * qPlane.d1 + l2r * qPlane.d2;
        float vRow[kMaxVaryings];
        for (int k = 0; k < count; ++k) vRow[k] = planes[k].p0 + l1r * planes[k].d1 + l2r * planes[k].d2;
        std::uint32_t* color = target.color != nullptr ? target.color + static_cast<std::size_t>(y) * static_cast<std::size_t>(target.width) : nullptr;
        float* depth = target.depth != nullptr ? target.depth + static_cast<std::size_t>(y) * static_cast<std::size_t>(target.width) : nullptr;
        float lod = 0.0f;
        int lodUntil = t.minX;
        for (int dx = first; dx <= last; ++dx) {
            const int x = t.minX + dx;
            const float fx = static_cast<float>(dx - first);
            float z = zRow + zPlane.gx * fx;
            if (unitRange) z = clamp01(z);
            else z = s.depthNear + zRange * clamp01(z);
            if (test && !(lequal ? z <= depth[x] : z < depth[x])) continue;
            const float w = 1.0f / (qRow + qPlane.gx * fx);
            for (int k = 0; k < count; ++k) v[k] = (vRow[k] + planes[k].gx * fx) * w;
            if (wantsLod && x >= lodUntil) {
                lodUntil = x + 8;
                const float l1 = l1r + g1x * fx, l2 = l2r + g2x * fx;
                float u0, v0, ux, vx, uy, vy;
                uvOf(l1, l2, u0, v0);
                uvOf(l1 + g1x, l2 + g2x, ux, vx);
                uvOf(l1 + g1y, l2 + g2y, uy, vy);
                const float ddx = (ux - u0) * (ux - u0) * texW * texW + (vx - v0) * (vx - v0) * texH * texH;
                const float ddy = (uy - u0) * (uy - u0) * texW * texW + (vy - v0) * (vy - v0) * texH * texH;
                const float rho = std::max(ddx, ddy);
                lod = rho > 1.0f ? 0.5f * std::log2(rho) : 0.0f;
            }
            V4 c;
            if (!shade<P>(Frag{s, v, t.flat, t.normal, lod}, c)) continue;
            if (writeDepth) depth[x] = z;
            if (color == nullptr) continue;
            if (s.blend) {
                const V4 d = unpack(color[x]);
                const float sa = clamp01(c.w);
                if (fastBlend) {
                    c.x = d.x + (c.x - d.x) * sa;
                    c.y = d.y + (c.y - d.y) * sa;
                    c.z = d.z + (c.z - d.z) * sa;
                } else {
                    c.x = c.x * blendFactor(s.srcRgb, c.x, d.x, sa) + d.x * blendFactor(s.dstRgb, c.x, d.x, sa);
                    c.y = c.y * blendFactor(s.srcRgb, c.y, d.y, sa) + d.y * blendFactor(s.dstRgb, c.y, d.y, sa);
                    c.z = c.z * blendFactor(s.srcRgb, c.z, d.z, sa) + d.z * blendFactor(s.dstRgb, c.z, d.z, sa);
                }
                c.w = sa * blendFactor(s.srcA, sa, d.w, sa) + d.w * blendFactor(s.dstA, sa, d.w, sa);
            }
            color[x] = pack(c);
        }
    }
}

void fillTriangle(const Tri& t, int top, int bottom) {
    const DrawState& s = states[t.state];
    switch (s.program) {
#define CASE(p) case Program::p: fill<Program::p>(t, s, top, bottom); break;
        CASE(Gui) CASE(Panorama) CASE(Blur) CASE(Arm) CASE(Entity) CASE(Lod) CASE(World) CASE(Sky) CASE(Lines) CASE(Cracks) CASE(Sprite)
#undef CASE
        case Program::None: break;
    }
}

// ---- the workers -------------------------------------------------------------------------------------------------------------------
// One job at a time: `count` pieces, taken one by one by the workers and by the calling thread. The screen is cut into bands of rows (each band
// keeps the draw order); a draw call's vertex work is cut into chunks of triangles.
constexpr int kBand = 16;
std::vector<std::thread> workers;
std::vector<std::vector<const Tri*>> bins;
std::mutex mutex;
std::condition_variable wake, done;
void (*jobRun)(void*, int) = nullptr;
void* jobContext = nullptr;
int jobCount = 0;
std::atomic<int> nextJob{0};
unsigned generation = 0;
int busy = 0;
bool quitting = false;

void drainJob() {
    for (;;) {
        const int i = nextJob.fetch_add(1);
        if (i >= jobCount) return;
        jobRun(jobContext, i);
    }
}

void workerMain(unsigned seen) {
    std::unique_lock lock(mutex);
    for (;;) {
        wake.wait(lock, [&] { return quitting || generation != seen; });
        if (quitting) return;
        seen = generation;
        lock.unlock();
        drainJob();
        lock.lock();
        if (--busy == 0) done.notify_one();
    }
}

void bandJob(void*, int band) {
    for (const Tri* tri : bins[static_cast<std::size_t>(band)]) fillTriangle(*tri, band * kBand, band * kBand + kBand - 1);
}

// Clipping against the six planes of the view volume, in clip space.
float planeDistance(const Vertex& v, int plane) {
    const float c = v.pos[plane / 2];
    return v.pos[3] + ((plane & 1) != 0 ? -c : c);
}

Vertex lerpVertex(const Vertex& a, const Vertex& b, float t) {
    Vertex r;
    for (int i = 0; i < 4; ++i) r.pos[i] = mix(a.pos[i], b.pos[i], t);
    for (int i = 0; i < kMaxVaryings; ++i) r.v[i] = mix(a.v[i], b.v[i], t);
    return r;
}

int roundToSixteenth(float pixels) { return ifloor(pixels * 16.0f + 0.5f); }

void setupTriangle(TriBuffer& out, const Vertex& va, const Vertex& vb, const Vertex& vc, const float* flat, V3 normal, const float viewport[4], int cull, bool frontCcw) {
    const std::uint32_t stateIndex = static_cast<std::uint32_t>(states.size() - 1);
    const DrawState& s = states.back();
    const Vertex* in[3] = {&va, &vb, &vc};
    float invW[3], zz[3];
    int X[3], Y[3];
    for (int i = 0; i < 3; ++i) {
        if (!(in[i]->pos[3] > 1.0e-6f)) return;
        invW[i] = 1.0f / in[i]->pos[3];
        const float sx = viewport[0] + (in[i]->pos[0] * invW[i] * 0.5f + 0.5f) * viewport[2];
        const float sy = viewport[1] + (in[i]->pos[1] * invW[i] * 0.5f + 0.5f) * viewport[3];
        if (!std::isfinite(sx) || !std::isfinite(sy)) return;
        X[i] = roundToSixteenth(sx);
        Y[i] = roundToSixteenth(sy);
        zz[i] = in[i]->pos[2] * invW[i] * 0.5f + 0.5f;
    }
    const long long area = static_cast<long long>(X[1] - X[0]) * (Y[2] - Y[0]) - static_cast<long long>(X[2] - X[0]) * (Y[1] - Y[0]);
    if (area == 0) return;
    if (cull != 0 && ((area > 0) == frontCcw) != (cull == 1)) return;
    const int minX = std::max(s.clip[0], (std::min({X[0], X[1], X[2]}) - 8) >> 4);
    const int minY = std::max(s.clip[1], (std::min({Y[0], Y[1], Y[2]}) - 8) >> 4);
    const int maxX = std::min(s.clip[2] - 1, (std::max({X[0], X[1], X[2]}) + 8) >> 4);
    const int maxY = std::min(s.clip[3] - 1, (std::max({Y[0], Y[1], Y[2]}) + 8) >> 4);
    if (minX > maxX || minY > maxY) return;
    int order[3] = {0, 1, 2};
    if (area < 0) std::swap(order[1], order[2]);
    out.tris.emplace_back();
    Tri& t = out.tris.back();
    const int count = varyingCountFor(s);
    for (int i = 0; i < 3; ++i) {
        const int o = order[i];
        t.x[i] = X[o];
        t.y[i] = Y[o];
        t.z[i] = zz[o];
        t.invW[i] = invW[o];
        for (int k = 0; k < count; ++k) t.v[i][k] = in[o]->v[k] * invW[o];
    }
    t.minX = minX, t.minY = minY, t.maxX = maxX, t.maxY = maxY;
    t.state = stateIndex;
    for (int i = 0; i < 3; ++i) t.flat[i] = flat[i];
    t.normal = normal;
}

}  // namespace

void parallelFor(int count, void (*run)(void*, int), void* context) {
    if (count <= 0) return;
    if (workers.empty() || count == 1) {
        for (int i = 0; i < count; ++i) run(context, i);
        return;
    }
    {
        std::lock_guard lock(mutex);
        jobRun = run, jobContext = context, jobCount = count;
        nextJob = 0;
        ++generation;
        busy = static_cast<int>(workers.size());
    }
    wake.notify_all();
    drainJob();
    std::unique_lock lock(mutex);
    done.wait(lock, [] { return busy == 0; });
}

int threadCount() { return static_cast<int>(workers.size()) + 1; }

void setTarget(const Target& t) {
    flush();
    target = t;
}

void addState(const DrawState& state) {
    if (triTotal > 60000) flush();  // (bounds the memory a heavy frame takes)
    states.push_back(state);
}

TriBuffer* acquireBuffer() {
    if (poolUsed == pool.size()) pool.push_back(std::make_unique<TriBuffer>());
    TriBuffer* b = pool[poolUsed++].get();
    b->tris.clear();
    return b;
}

void commitBuffer(const TriBuffer* buffer) {
    if (buffer->tris.empty()) return;
    segments.push_back(buffer);
    triTotal += buffer->tris.size();
}

void addTriangle(TriBuffer& out, const Vertex& a, const Vertex& b, const Vertex& c, const float viewport[4], int cull, bool frontCcw) {
    const DrawState& s = states.back();
    // The face normal for the shaders that would take it from screen derivatives (their camera-relative position). The world's only wants it
    // for the held light; the level of detail always does.
    V3 normal{0, 1, 0};
    const int at = s.program == Program::World ? (s.u[uHeldOn].f[0] > 0.5f ? 7 : -1) : (s.program == Program::Lod ? 8 : -1);
    if (at >= 0) {
        const V3 p{a.v[at], a.v[at + 1], a.v[at + 2]};
        normal = normalize(cross(V3{b.v[at], b.v[at + 1], b.v[at + 2]} - p, V3{c.v[at], c.v[at + 1], c.v[at + 2]} - p));
    }
    unsigned outsideAny = 0, outsideAll = 63;
    for (const Vertex* v : {&a, &b, &c}) {
        unsigned bits = 0;
        for (int p = 0; p < 6; ++p) {
            if (planeDistance(*v, p) < 0.0f) bits |= 1u << p;
        }
        outsideAny |= bits;
        outsideAll &= bits;
    }
    if (outsideAll != 0) return;
    if (outsideAny == 0) {
        setupTriangle(out, a, b, c, c.flat, normal, viewport, cull, frontCcw);
        return;
    }
    Vertex poly[2][10];
    poly[0][0] = a;
    poly[0][1] = b;
    poly[0][2] = c;
    int n = 3, from = 0;
    for (int plane = 0; plane < 6 && n >= 3; ++plane) {
        if ((outsideAny & (1u << plane)) == 0) continue;
        int m = 0;
        for (int i = 0; i < n; ++i) {
            const Vertex& p = poly[from][i];
            const Vertex& q = poly[from][(i + 1) % n];
            const float dp = planeDistance(p, plane), dq = planeDistance(q, plane);
            if (dp >= 0.0f) poly[1 - from][m++] = p;
            if ((dp >= 0.0f) != (dq >= 0.0f)) poly[1 - from][m++] = lerpVertex(p, q, dp / (dp - dq));
        }
        from = 1 - from;
        n = m;
    }
    for (int i = 2; i < n; ++i) setupTriangle(out, poly[from][0], poly[from][i - 1], poly[from][i], c.flat, normal, viewport, cull, frontCcw);
}

// A line one pixel wide, as a thin quad.
void addLine(TriBuffer& out, const Vertex& a, const Vertex& b, const float viewport[4]) {
    Vertex p = a, q = b;
    for (int plane = 0; plane < 6; ++plane) {
        const float dp = planeDistance(p, plane), dq = planeDistance(q, plane);
        if (dp < 0.0f && dq < 0.0f) return;
        if (dp < 0.0f) p = lerpVertex(p, q, dp / (dp - dq));
        else if (dq < 0.0f) q = lerpVertex(p, q, dp / (dp - dq));
    }
    if (!(p.pos[3] > 0.0f) || !(q.pos[3] > 0.0f)) return;
    const float dx = (q.pos[0] / q.pos[3] - p.pos[0] / p.pos[3]) * viewport[2], dy = (q.pos[1] / q.pos[3] - p.pos[1] / p.pos[3]) * viewport[3];
    const float len = std::sqrt(dx * dx + dy * dy);
    if (!(len > 0.0f)) return;
    const float ox = -dy / len / viewport[2], oy = dx / len / viewport[3];  // half a pixel to the side, in NDC
    Vertex c[4] = {p, p, q, q};
    for (int i = 0; i < 4; ++i) {
        const float side = (i == 0 || i == 3) ? 1.0f : -1.0f;
        c[i].pos[0] += side * ox * c[i].pos[3];
        c[i].pos[1] += side * oy * c[i].pos[3];
    }
    const float flat[3] = {};
    setupTriangle(out, c[0], c[1], c[2], flat, {0, 1, 0}, viewport, 0, true);
    setupTriangle(out, c[0], c[2], c[3], flat, {0, 1, 0}, viewport, 0, true);
}

void flush() {
    if (triTotal != 0 && target.height > 0) {
        bins.resize(static_cast<std::size_t>((target.height + kBand - 1) / kBand));
        for (auto& bin : bins) bin.clear();
        for (const TriBuffer* segment : segments) {
            for (const Tri& tri : segment->tris) {
                for (int band = tri.minY / kBand; band <= tri.maxY / kBand; ++band) bins[static_cast<std::size_t>(band)].push_back(&tri);
            }
        }
        if (triTotal < 8 && bins.size() < 4) {
            for (int band = 0; band < static_cast<int>(bins.size()); ++band) bandJob(nullptr, band);
        } else {
            parallelFor(static_cast<int>(bins.size()), &bandJob, nullptr);
        }
    }
    segments.clear();
    triTotal = 0;
    poolUsed = 0;
    states.clear();
}

void startWorkers() {
    int count = static_cast<int>(std::thread::hardware_concurrency()) - 1;
    if (const char* e = std::getenv("FALCON_SOFTWARE_THREADS")) count = std::atoi(e) - 1;
    quitting = false;
    for (int i = 0; i < std::clamp(count, 0, 31); ++i) workers.emplace_back(workerMain, generation);
}

void stopWorkers() {
    {
        std::lock_guard lock(mutex);
        quitting = true;
    }
    wake.notify_all();
    for (std::thread& t : workers) t.join();
    workers.clear();
    segments.clear();
    triTotal = 0;
    poolUsed = 0;
    states.clear();
}

}  // namespace falcon::software
