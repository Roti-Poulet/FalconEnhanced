#include "d3d9_shaders.hpp"

#include <cstring>

namespace falcon::d3d9 {

namespace {

// Every vertex shader maps clip z from OpenGL's [-w, w] to D3D9's [0, w] at the end; y is left alone (both APIs put NDC +1 at the top of the window).

constexpr char kGuiVertex[] = R"HLSL(float4x4 uProjection : register(c0);
struct VSOut {
    float4 pos : POSITION;
    float2 vUV : TEXCOORD0;
    float4 vColor : TEXCOORD1;
};
VSOut main(float2 aPos : TEXCOORD0, float2 aUV : TEXCOORD1, float4 aColor : TEXCOORD2) {
    VSOut o;
    float4 p = mul(uProjection, float4(aPos, 0.0, 1.0));
    p.z = (p.z + p.w) * 0.5;
    o.pos = p;
    o.vUV = aUV;
    o.vColor = aColor;
    return o;
}
)HLSL";

constexpr char kGuiFragment[] = R"HLSL(float uCutoff : register(c4);
sampler2D uTexture : register(s0);
float4 main(float2 vUV : TEXCOORD0, float4 vColor : TEXCOORD1) : COLOR {
    float4 color = tex2D(uTexture, vUV) * vColor;
    if (color.a == 0.0 || color.a < uCutoff) discard;
    return color;
}
)HLSL";

constexpr char kPanoramaVertex[] = R"HLSL(float4x4 uProjection : register(c0);
float4x4 uView : register(c4);
struct VSOut {
    float4 pos : POSITION;
    float3 vDirection : TEXCOORD0;
};
VSOut main(float3 aPos : TEXCOORD0) {
    VSOut o;
    float4 p = mul(uProjection, mul(uView, float4(aPos, 1.0)));
    p.z = (p.z + p.w) * 0.5;
    o.pos = p;
    o.vDirection = aPos;
    return o;
}
)HLSL";

constexpr char kPanoramaFragment[] = R"HLSL(samplerCUBE uSky : register(s0);
float4 main(float3 vDirection : TEXCOORD0) : COLOR {
    return texCUBE(uSky, vDirection);
}
)HLSL";

// One triangle covering the target, from the vertex number alone (the sky and blur passes). The vertex number arrives as the x of a POSITION input: the backend
// binds a three-vertex buffer (0,0) (1,0) (2,0) in place of the vertex array.
constexpr char kBlurVertex[] = R"HLSL(struct VSOut {
    float4 pos : POSITION;
    float2 texCoord : TEXCOORD0;
};
VSOut main(float2 aVertex : POSITION) {
    VSOut o;
    // Vertex 0 -> (0, 0), 1 -> (2, 0), 2 -> (0, 2) without integer bit operations (vs_3_0 has none).
    float id = aVertex.x;
    float2 p = float2(id == 1.0 ? 2.0 : 0.0, id == 2.0 ? 2.0 : 0.0);
    // (a texture drawn into is stored top-down in D3D9: sampling it at 1 - v is the same point the OpenGL pass samples)
    o.texCoord = float2(p.x, 1.0 - p.y);
    float2 ndc = p * 2.0 - 1.0;
    o.pos = float4(ndc.x, ndc.y, 0.5, 1.0);
    return o;
}
)HLSL";

constexpr char kBlurFragment[] = R"HLSL(float2 uInSize : register(c0);
float2 uBlurDir : register(c1);
float uRadius : register(c2);
sampler2D uInput : register(s0);
float4 main(float2 texCoord : TEXCOORD0) : COLOR {
    float2 oneTexel = 1.0 / uInSize;
    float2 sampleStep = oneTexel * uBlurDir;
    float4 blurred = float4(0.0, 0.0, 0.0, 0.0);
    for (float a = -uRadius + 0.5; a <= uRadius; a += 2.0) {
        blurred += tex2Dlod(uInput, float4(texCoord + sampleStep * a, 0.0, 0.0));
    }
    blurred += tex2Dlod(uInput, float4(texCoord + sampleStep * uRadius, 0.0, 0.0)) / 2.0;
    return blurred / (uRadius + 0.5);
}
)HLSL";

constexpr char kSkyVertex[] = R"HLSL(struct VSOut {
    float4 pos : POSITION;
    float2 vNdc : TEXCOORD0;
};
VSOut main(float2 aVertex : POSITION) {
    VSOut o;
    // Vertex 0 -> (0, 0), 1 -> (2, 0), 2 -> (0, 2) without integer bit operations (vs_3_0 has none).
    float id = aVertex.x;
    float2 p = float2(id == 1.0 ? 2.0 : 0.0, id == 2.0 ? 2.0 : 0.0);
    o.vNdc = p * 2.0 - 1.0;
    o.pos = float4(o.vNdc.x, o.vNdc.y, 1.0, 1.0);
    return o;
}
)HLSL";

constexpr char kSkyFragment[] = R"HLSL(float3 uForward : register(c0);
float3 uRight : register(c1);
float3 uUp : register(c2);
float2 uTan : register(c3);
float3 uHorizon : register(c4);
float3 uZenith : register(c5);
float3 uSunDir : register(c6);
float2 uAngle : register(c7);
float uStars : register(c8);
float4 uGlow : register(c9);
float uMoon : register(c10);
sampler2D uCelestial : register(s0);
float hash13(float3 p) {
    p = frac(p * 0.1031);
    p += dot(p, p.zyx + 31.32);
    return frac((p.x + p.y) * p.z);
}
float4 main(float2 vNdc : TEXCOORD0) : COLOR {
    float3 d = normalize(uForward + uRight * (vNdc.x * uTan.x) + uUp * (vNdc.y * uTan.y));
    float t = clamp(d.y, 0.0, 1.0);
    float3 color = lerp(uHorizon, uZenith, sqrt(t));
    // Most pixels are the plain gradient: no stars, no sunrise, and well away from the sun and the moon.
    [branch] if (uStars <= 0.0 && uGlow.a <= 0.0 && abs(dot(d, uSunDir)) < 0.9) return float4(color, 1.0);
    [branch] if (uStars > 0.0 && d.y > -0.02) {
        float3 dr = float3(d.x * uAngle.y + d.y * uAngle.x, -d.x * uAngle.x + d.y * uAngle.y, d.z);
        float3 cell = floor(dr * 160.0);
        float h = hash13(cell);
        if (h > 0.9955) color += clamp(uStars * 2.0 * (0.7 + 0.3 * frac(h * 531.0)), 0.0, 1.0).xxx;
    }
    float sunLength = length(uSunDir);
    [branch] if (sunLength > 0.5) {
        float3 hs = float3(uSunDir.x, 0.0, uSunDir.z);
        float hl = length(hs);
        [branch] if (uGlow.a > 0.0 && hl > 1.0e-4) {
            float3 s = hs / hl;
            float ds = dot(d, s);
            if (ds > 0.05) {
                float3 p = cross(float3(0.0, 1.0, 0.0), s);
                float2 q = float2(dot(d, p), d.y) * (100.0 / ds);
                float k = clamp(1.0 - length(q) / 120.0, 0.0, 1.0);
                color = lerp(color, uGlow.rgb, uGlow.a * k);
            }
        }
        float3 across = float3(0.0, 0.0, 1.0);
        float toSun = dot(d, uSunDir);
        [branch] if (toSun > 0.9) {
            float2 q = float2(dot(d, across), dot(d, cross(across, uSunDir))) * (100.0 / toSun) / 30.0;
            if (abs(q.x) < 1.0 && abs(q.y) < 1.0) {
                float4 t = tex2Dlod(uCelestial, float4(q.x * 0.5 + 0.5, (q.y * 0.5 + 0.5) / 9.0, 0.0, 0.0));
                color += t.rgb * t.a;
            }
        }
        float toMoon = -toSun;
        [branch] if (toMoon > 0.95) {
            float2 q = float2(dot(d, across), dot(d, cross(across, -uSunDir))) * (100.0 / toMoon) / 20.0;
            if (abs(q.x) < 1.0 && abs(q.y) < 1.0) {
                float4 t = tex2Dlod(uCelestial, float4(0.5 - q.x * 0.5, (0.5 - q.y * 0.5 + 1.0 + uMoon) / 9.0, 0.0, 0.0));
                color += t.rgb * t.a;
            }
        }
    }
    return float4(color, 1.0);
}
)HLSL";

constexpr char kLinesVertex[] = R"HLSL(float4x4 uViewProj : register(c0);
struct VSOut {
    float4 pos : POSITION;
    float4 vColor : TEXCOORD0;
};
VSOut main(float3 aPos : TEXCOORD0, float4 aColor : TEXCOORD1) {
    VSOut o;
    float4 p = mul(uViewProj, float4(aPos, 1.0));
    p.z = (p.z + p.w) * 0.5;
    o.pos = p;
    o.vColor = aColor;
    return o;
}
)HLSL";

constexpr char kLinesFragment[] = R"HLSL(float4 main(float4 vColor : TEXCOORD0) : COLOR {
    return vColor;
}
)HLSL";

constexpr char kCracksVertex[] = R"HLSL(float4x4 uViewProj : register(c0);
struct VSOut {
    float4 pos : POSITION;
    float2 vUv : TEXCOORD0;
};
VSOut main(float3 aPos : TEXCOORD0, float2 aUv : TEXCOORD1) {
    VSOut o;
    float4 p = mul(uViewProj, float4(aPos, 1.0));
    p.z = (p.z + p.w) * 0.5;
    o.pos = p;
    o.vUv = aUv;
    return o;
}
)HLSL";

constexpr char kCracksFragment[] = R"HLSL(sampler2D uTex : register(s0);
float4 main(float2 vUv : TEXCOORD0) : COLOR {
    float4 c = tex2D(uTex, vUv);
    if (c.a < 0.01) discard;
    return c;
}
)HLSL";

constexpr char kEntityVertex[] = R"HLSL(float4x4 uProj : register(c0);
struct VSOut {
    float4 pos : POSITION;
    float2 vUv : TEXCOORD0;
    float vShade : TEXCOORD1;
    float vDist : TEXCOORD2;
};
VSOut main(float3 aPos : TEXCOORD0, float2 aUv : TEXCOORD1, float aShade : TEXCOORD2) {
    VSOut o;
    float4 p = mul(uProj, float4(aPos, 1.0));
    p.z = (p.z + p.w) * 0.5;
    o.pos = p;
    o.vUv = aUv;
    o.vShade = aShade;
    o.vDist = length(aPos);
    return o;
}
)HLSL";

constexpr char kEntityFragment[] = R"HLSL(float3 uLight : register(c4);
float3 uTint : register(c5);
float uHurt : register(c6);
float3 uFogColor : register(c7);
float2 uFogRange : register(c8);
float2 uEnvFog : register(c9);
sampler2D uSkin : register(s0);
float4 main(float2 vUv : TEXCOORD0, float vShade : TEXCOORD1, float vDist : TEXCOORD2) : COLOR {
    float4 c = tex2D(uSkin, vUv);
    if (c.a < 0.1) discard;
    float3 lit = c.rgb * uTint * vShade;
    lit = lerp(float3(1.0, 0.0, 0.0), lit, 1.0 - 0.3 * uHurt);
    float fog = 0.0;
    float span1 = uFogRange.y - uFogRange.x;
    float span2 = uEnvFog.y - uEnvFog.x;
    if (span1 > 0.0)
        fog = max(fog, clamp((vDist - uFogRange.x) / span1, 0.0, 1.0));
    if (span2 > 0.0)
        fog = max(fog, clamp((vDist - uEnvFog.x) / span2, 0.0, 1.0));
    return float4(lerp(lit * uLight, uFogColor, fog), 1.0);
}
)HLSL";

constexpr char kArmVertex[] = R"HLSL(float4x4 uProj : register(c0);
struct VSOut {
    float4 pos : POSITION;
    float2 vUv : TEXCOORD0;
    float vShade : TEXCOORD1;
    float vDist : TEXCOORD2;
};
VSOut main(float3 aPos : TEXCOORD0, float2 aUv : TEXCOORD1, float aShade : TEXCOORD2) {
    VSOut o;
    float4 p = mul(uProj, float4(aPos, 1.0));
    p.z = (p.z + p.w) * 0.5;
    o.pos = p;
    o.vUv = aUv;
    o.vShade = aShade;
    o.vDist = length(aPos);
    return o;
}
)HLSL";

constexpr char kArmFragment[] = R"HLSL(float3 uLight : register(c4);
float3 uFogColor : register(c5);
float2 uFogRange : register(c6);
float2 uEnvFog : register(c7);
sampler2D uSkin : register(s0);
float4 main(float2 vUv : TEXCOORD0, float vShade : TEXCOORD1, float vDist : TEXCOORD2) : COLOR {
    float4 c = tex2D(uSkin, vUv);
    if (c.a < 0.1) discard;
    float4 frag = float4(c.rgb * vShade * uLight, 1.0);
    float fog = max(clamp((vDist - uFogRange.x) / (uFogRange.y - uFogRange.x), 0.0, 1.0),
                    clamp((vDist - uEnvFog.x) / (uEnvFog.y - uEnvFog.x), 0.0, 1.0));
    frag = float4(lerp(frag.rgb, uFogColor, fog), frag.a);
    return frag;
}
)HLSL";

// The flattened block atlas: a 2D texture whose cells hold each layer's mip levels. One cell is 2T x T texels for T x T tiles: level 0 at (0, 0), and the smaller
// levels stacked at x = T (level l is T >> l across, at y = T - 2 * (T >> l)). The sampler is nearest within a level and linear between two levels, wrapping inside
// the tile (frac), exactly what the GL sampler2DArray with REPEAT, NEAREST magnification and NEAREST_MIPMAP_LINEAR minification does.
constexpr char kArrayHelper[] = R"HLSL(float4 g_d3d9Array : register(c@ARRAYREG@);
float4 d3d9ArrayLevel(sampler2D s, float2 uv, float layer, float lod) {
    float2 f = frac(uv);
    float cols = g_d3d9Array.x;
    float T = g_d3d9Array.y;
    float invS = g_d3d9Array.z;
    float l = clamp(floor(lod + 0.5), 0.0, g_d3d9Array.w);
    float cl = floor(layer + 0.5);
    float cy = floor(cl / cols);
    float cx = cl - cy * cols;
    float size = T * exp2(-l);
    float ox = cx * 2.0 * T + (l < 0.5 ? 0.0 : T);
    float oy = cy * T + (l < 0.5 ? 0.0 : T - 2.0 * size);
    float2 texel = float2(ox, oy) + floor(f * size);
    return tex2Dlod(s, float4((texel + 0.5) * invS, 0.0, 0.0));
}
float4 d3d9ArraySample(sampler2D s, float2 uv, float layer, float lod) {
    float4 params = g_d3d9Array;
    lod = clamp(lod, 0.0, params.w);
    float lo = floor(lod);
    float t = lod - lo;
    float4 a = d3d9ArrayLevel(s, uv, layer, lo);
    if (t < 0.02) return a;
    float4 b = d3d9ArrayLevel(s, uv, layer, lo + 1.0);
    return lerp(a, b, t);
}
float2 d3d9ScreenDeriv(float2 uv) {
    float2 dx = ddx(uv) * g_d3d9Array.y;
    float2 dy = ddy(uv) * g_d3d9Array.y;
    return float2(length(dx), length(dy));
}
)HLSL";

constexpr char kWorldVertex[] = R"HLSL(float4x4 uViewProj : register(c0);
float3 uOffset : register(c4);
float uInstanced : register(c5);
struct VSOut {
    float4 pos : POSITION;
    float2 vUv : TEXCOORD0;
    float vLayer : TEXCOORD1;
    float vFace : TEXCOORD2;
    float3 vTint : TEXCOORD3;
    float2 vLight : TEXCOORD4;
    float3 vPos : TEXCOORD5;
    float vDist : TEXCOORD6;
};
VSOut main(float4 aPos : TEXCOORD0, float2 aUv : TEXCOORD1, float4 aColor : TEXCOORD2, float4 aLight : TEXCOORD3) {
    VSOut o;
    o.vFace = floor(aLight.z * 255.0 + 0.5);
    float3 p = aPos.xyz * (1.0 / 1024.0) + uOffset;
    float4 clip = mul(uViewProj, float4(p, 1.0));
    clip.z = (clip.z + clip.w) * 0.5;
    o.pos = clip;
    o.vUv = aUv * (1.0 / 1024.0);
    o.vLayer = aPos.w;
    o.vTint = aColor.rgb * aColor.a;
    o.vLight = aLight.xy;
    o.vPos = p;
    o.vDist = length(p);
    return o;
}
)HLSL";

constexpr char kWorldFragmentHead[] = R"HLSL(float4x4 uViewProj : register(c0);
float3 uOffset : register(c4);
float uInstanced : register(c5);
float3 uFogColor : register(c6);
float2 uFogRange : register(c7);
float2 uEnvFog : register(c8);
float uAlphaCut : register(c9);
float uGamma : register(c10);
float uFade : register(c11);
float3 uHeldOrigin : register(c12);
float uHeldOn : register(c13);
sampler2D uTex : register(s0);
sampler3D uHeldLight : register(s1);
sampler2D uLightmap : register(s2);
@ARRAY_HELPER@
float3 lightColor(float sky, float blk) {
#ifdef LIGHT_LUT
    return tex2D(uLightmap, float2(sky, blk) * (15.0 / 16.0) + float2(0.5 / 16.0, 0.5 / 16.0)).rgb;
#else
    float block_brightness = (blk / (4.0 - 3.0 * blk)) * 1.4;
    float sky_brightness = sky / (4.0 - 3.0 * sky);
    float parabolic = (2.0 * blk - 1.0) * (2.0 * blk - 1.0);
    float3 color = float3(sky_brightness, sky_brightness, sky_brightness) + lerp(float3(1.0, 0.84705883, 0.54901963), float3(1.0, 1.0, 1.0), 0.9 * parabolic) * block_brightness;
    color = clamp(color, 0.0, 1.0);
    float m = max(max(color.r, color.g), color.b);
    if (m > 0.0) {
        float inverted = 1.0 - m;
        float3 notGamma = color * ((1.0 - inverted * inverted * inverted * inverted) / m);
        color = lerp(color, notGamma, uGamma);
    }
    return color;
#endif
}
#ifdef FLAT_NORMAL
float3 faceNormal(float f) {
    // East, west, up, down, south, north: the even ones point the positive way (no bit operations in ps_3_0).
    float parity = f - floor(f * 0.5) * 2.0;
    float s = parity < 0.5 ? 1.0 : -1.0;
    return f < 1.5 ? float3(s, 0.0, 0.0) : (f < 3.5 ? float3(0.0, s, 0.0) : float3(0.0, 0.0, s));
}
#endif
float4 main(float2 vUv : TEXCOORD0, float vLayer : TEXCOORD1, float vFace : TEXCOORD2, float3 vTint : TEXCOORD3,
            float2 vLight : TEXCOORD4, float3 vPos : TEXCOORD5, float vDist : TEXCOORD6) : COLOR {
    float2 deriv = d3d9ScreenDeriv(vUv);
    float lod = log2(max(max(deriv.x, deriv.y), 1e-8));
    float4 c = d3d9ArraySample(uTex, vUv, vLayer, lod);
#ifndef NO_ALPHA_TEST
    if (c.a < uAlphaCut) discard;
#endif
    float blockLight = vLight.y;
    if (uHeldOn > 0.5) {
        float3 n;
#ifdef FLAT_NORMAL
        if (vFace > 0.5) {
            n = faceNormal(floor(vFace + 0.5) - 1.0);
        } else {
            n = normalize(cross(ddx(vPos), ddy(vPos)));
        }
#else
        n = normalize(cross(ddx(vPos), ddy(vPos)));
#endif
        if (dot(n, vPos) > 0.0) n = -n;
        blockLight = max(blockLight, tex3D(uHeldLight, (vPos + n * 0.5 - uHeldOrigin) * (1.0 / 32.0)).r);
    }
    float fog = max(clamp((vDist - uFogRange.x) * uFogRange.y, 0.0, 1.0),
                    clamp((vDist - uEnvFog.x) * uEnvFog.y, 0.0, 1.0));
    return float4(lerp(c.rgb * (vTint * lightColor(vLight.x, blockLight)), uFogColor, fog), c.a * uFade);
}
)HLSL";

constexpr char kLodVertex[] = R"HLSL(float4x4 uViewProj : register(c0);
float3 uOffset : register(c4);
float uCell : register(c5);
struct VSOut {
    float4 pos : POSITION;
    float3 vColor : TEXCOORD0;
    float vDist : TEXCOORD1;
    float2 vUv : TEXCOORD2;
    float vLayer : TEXCOORD3;
    float vFlat : TEXCOORD4;
    float2 vXZ : TEXCOORD5;
    float3 vPos : TEXCOORD6;
    float vFace : TEXCOORD7;
};
VSOut main(float4 aPos : TEXCOORD0, float4 aColor : TEXCOORD1) {
    VSOut o;
    float3 block = float3(aPos.x * uCell, aPos.y, aPos.z * uCell);
    float3 p = block + uOffset;
    float dist = length(p);
    // (vs_3_0 has no integer bit operations: the packed byte is taken apart with floor and divide)
    float bits = floor(aColor.a * 255.0 + 0.5);
    float face = bits - floor(bits / 8.0) * 8.0;
    float rest = floor(bits / 8.0);
    float corner = rest - floor(rest / 4.0) * 4.0;
    float flatBit = floor(bits / 32.0) - floor(bits / 64.0) * 2.0;
    float aoBits = floor(bits / 64.0);
    o.vFlat = flatBit;
    o.vXZ = p.xz;
    float grow = min(0.04, 0.005 + 0.00002 * dist);
    float alongX = corner >= 1.5 ? 1.0 : -1.0;
    float alongZ = (corner == 1.0 || corner == 2.0) ? 1.0 : -1.0;
    float down = (corner == 0.0 || corner == 3.0) ? -1.0 : 0.0;
    float3 grown = float3(0.0, 0.0, 0.0);
    if (face < 0.5) grown = float3(alongX, 0.0, alongZ) * grow;
    else if (face < 2.5) grown = float3(alongX * grow, down * grow, 0.0);
    else grown = float3(0.0, down * grow, alongX * grow);
    float4 clip = mul(uViewProj, float4(p + grown, 1.0));
    clip.z = (clip.z + clip.w) * 0.5;
    o.pos = clip;
    float ao = 0.56 + 0.14666667 * aoBits;
    float wallAo = (face > 0.5 && (corner == 0.0 || corner == 3.0)) ? 0.9 : 1.0;
    o.vColor = aColor.rgb * ao * wallAo;
    o.vFace = face;
    o.vDist = dist;
    o.vUv = face < 0.5 ? block.xz : (face < 2.5 ? float2(block.x, -block.y) : float2(block.z, -block.y));
    o.vLayer = aPos.w;
    o.vPos = p;
    return o;
}
)HLSL";

constexpr char kLodFragmentHead[] = R"HLSL(float4x4 uViewProj : register(c0);
float3 uOffset : register(c4);
float uCell : register(c5);
float3 uFogColor : register(c6);
float2 uFogRange : register(c7);
float2 uEnvFog : register(c8);
float2 uHoleOrigin : register(c9);
float uHoleRadius2 : register(c10);
float uTileFade : register(c12);
sampler2D uTex : register(s0);
sampler2D uLightmap : register(s1);
@ARRAY_HELPER@
float4 main(float3 vColor : TEXCOORD0, float vDist : TEXCOORD1, float2 vUv : TEXCOORD2, float vLayer : TEXCOORD3, float vFlat : TEXCOORD4,
            float2 vXZ : TEXCOORD5, float3 vPos : TEXCOORD6, float vFace : TEXCOORD7) : COLOR {
    float2 inChunk = (vXZ - uHoleOrigin) * (1.0 / 16.0);
    float2 chunk = floor(inChunk);
    bool underChunks = dot(chunk, chunk) <= uHoleRadius2;
    bool atTheEdge = false;
    if (underChunks) {
        float2 edge = (inChunk - chunk) * 16.0;
        float2 fw = abs(ddx(vXZ)) + abs(ddy(vXZ));
        float margin = 1.5 * max(fw.x, fw.y);
        if ((edge.x < margin && dot(chunk - float2(1.0, 0.0), chunk - float2(1.0, 0.0)) > uHoleRadius2) ||
            (edge.x > 16.0 - margin && dot(chunk + float2(1.0, 0.0), chunk + float2(1.0, 0.0)) > uHoleRadius2) ||
            (edge.y < margin && dot(chunk - float2(0.0, 1.0), chunk - float2(0.0, 1.0)) > uHoleRadius2) ||
            (edge.y > 16.0 - margin && dot(chunk + float2(0.0, 1.0), chunk + float2(0.0, 1.0)) > uHoleRadius2)) {
            underChunks = false;
            atTheEdge = true;
        }
    }
    if (underChunks && vFlat < 0.5) discard;
    float2 deriv = d3d9ScreenDeriv(vUv);
    float lodBase = log2(max(max(deriv.x, deriv.y), 1e-8));
    // The sea is its average colour (smallest mip); everything else keeps its texels.
    float4 t = vFlat > 0.5 ? d3d9ArraySample(uTex, vUv, vLayer, 16.0) : d3d9ArraySample(uTex, vUv, vLayer, lodBase - 0.5);
    if (t.a < 0.1 && vFlat < 0.5) discard;
    float3 rgb = t.rgb;
    float3 light = tex2D(uLightmap, float2(1.0, 0.0) * (15.0 / 16.0) + float2(0.5 / 16.0, 0.5 / 16.0)).rgb;
    float d = max(0.0, vDist - uFogRange.x);
    float span = max(1.0, uFogRange.y - uFogRange.x);
    float fogNorm = clamp(d / span, 0.0, 1.0);
    float farOnly = clamp((fogNorm - 0.58) / 0.42, 0.0, 1.0);
    float fog = farOnly * farOnly;
    float env = clamp((vDist - uEnvFog.x) / max(1.0, uEnvFog.y - uEnvFog.x), 0.0, 1.0);
    fog = max(fog, env);
    float3 n = normalize(cross(ddx(vPos), ddy(vPos)));
    float3 viewDir = normalize(-vPos);
    if (dot(n, viewDir) < 0.0) n = -n;
    float3 faceN = vFace < 0.5 ? float3(0.0, 1.0, 0.0) : (vFace < 1.5 ? float3(0.0, 0.0, -1.0) : (vFace < 2.5 ? float3(0.0, 0.0, 1.0) : (vFace < 3.5 ? float3(-1.0, 0.0, 0.0) : float3(1.0, 0.0, 0.0))));
    float3 sunDir = normalize(float3(0.42, 0.82, 0.38));
    float sun = clamp(dot(faceN, sunDir), 0.0, 1.0);
    float relief = 0.78 + 0.22 * sun;
    relief *= 0.96 + 0.04 * clamp(dot(n, sunDir), 0.0, 1.0);
    float3 col = rgb * vColor * relief;
    float3 halfDir = normalize(sunDir + viewDir);
    if (vFlat > 0.5) {
        float fresnel = pow(clamp(vDist / max(100.0, uFogRange.y), 0.0, 1.0), 3.0) * 0.35;
        fresnel = lerp(fresnel, pow(1.0 - max(dot(n, viewDir), 0.0), 3.0) * 0.35, 0.5);
        col = lerp(col, uFogColor, fresnel);
        col += float3(0.12, 0.12, 0.12) * pow(max(dot(n, halfDir), 0.0), 48.0);
    } else {
        col += float3(0.035, 0.035, 0.035) * pow(max(dot(n, halfDir), 0.0), 32.0);
    }
    float3 lit = col * light;
    if (underChunks) lit = float3(0.065, 0.065, 0.065);
    else if (vFlat > 0.5) {
        float seaMix = 1.0;
        if (!atTheEdge && uHoleRadius2 >= 0.0) {
            float radius = sqrt(max(uHoleRadius2, 0.0));
            seaMix = clamp((length(chunk + float2(0.5, 0.5)) - radius) / 1.5, 0.0, 1.0);
        } else if (atTheEdge) {
            seaMix = 0.5;
        }
        lit = lerp(float3(0.065, 0.065, 0.065), lit, seaMix);
    }
    return float4(lerp(lit, uFogColor, fog), uTileFade);
}
)HLSL";

constexpr char kSpriteVertex[] = R"HLSL(float4x4 uViewProj : register(c0);
struct VSOut {
    float4 pos : POSITION;
    float2 vUv : TEXCOORD0;
    float4 vColor : TEXCOORD1;
    float vDist : TEXCOORD2;
    float vLayer : TEXCOORD3;
    float vFromBlocks : TEXCOORD4;
};
VSOut main(float3 aPos : TEXCOORD0, float2 aUv : TEXCOORD1, float4 aColor : TEXCOORD2, float2 aInfo : TEXCOORD3) {
    VSOut o;
    float4 p = mul(uViewProj, float4(aPos, 1.0));
    p.z = (p.z + p.w) * 0.5;
    o.pos = p;
    o.vUv = aUv;
    o.vColor = aColor;
    o.vDist = length(aPos);
    o.vLayer = aInfo.x;
    o.vFromBlocks = aInfo.y;
    return o;
}
)HLSL";

constexpr char kSpriteFragmentHead[] = R"HLSL(float4x4 uViewProj : register(c0);
float3 uFogColor : register(c4);
float uFullbright : register(c5);
float2 uFogRange : register(c6);
sampler2D uPicture : register(s0);
sampler2D uPictures : register(s1);
sampler2D uLightmap : register(s2);
@ARRAY_HELPER@
float4 main(float2 vUv : TEXCOORD0, float4 vColor : TEXCOORD1, float vDist : TEXCOORD2, float vLayer : TEXCOORD3, float vFromBlocks : TEXCOORD4) : COLOR {
    float4 t;
    float alpha;
    float3 col;
    if (vLayer < -1.5) {
        float2 d = vUv * 2.0 - 1.0;
        alpha = vColor.a * clamp(1.0 - dot(d, d), 0.0, 1.0);
        col = vColor.rgb;
    } else {
        if (vFromBlocks > 0.5) {
            float2 deriv = d3d9ScreenDeriv(vUv);
            float lod = log2(max(max(deriv.x, deriv.y), 1e-8));
            t = d3d9ArraySample(uPictures, vUv, vLayer, lod);
        } else {
            t = tex2D(uPicture, vUv);
        }
        alpha = t.a * vColor.a;
        col = t.rgb * vColor.rgb;
    }
    if (alpha < 0.02) discard;
    if (uFullbright < 0.5) col *= tex2D(uLightmap, float2(15.5 / 16.0, 0.5 / 16.0)).rgb;
    float fog = clamp((vDist - uFogRange.x) / max(1.0, uFogRange.y - uFogRange.x), 0.0, 1.0);
    return float4(lerp(col, uFogColor, fog), alpha);
}
)HLSL";

// ---- the register tables (keep in step with the HLSL above) ----

constexpr UniformDef kGuiUniforms[] = {
    {"uProjection", 0, kMat4}, {"uCutoff", 4, kFloat}, {"uTexture", 0, kSampler2D},
};
constexpr UniformDef kPanoramaUniforms[] = {
    {"uProjection", 0, kMat4}, {"uView", 4, kMat4}, {"uSky", 0, kSamplerCube},
};
constexpr UniformDef kBlurUniforms[] = {
    {"uInSize", 0, kVec2}, {"uBlurDir", 1, kVec2}, {"uRadius", 2, kFloat}, {"uInput", 0, kSampler2D},
};
constexpr UniformDef kSkyUniforms[] = {
    {"uForward", 0, kVec3}, {"uRight", 1, kVec3}, {"uUp", 2, kVec3}, {"uTan", 3, kVec2}, {"uHorizon", 4, kVec3}, {"uZenith", 5, kVec3},
    {"uSunDir", 6, kVec3}, {"uAngle", 7, kVec2}, {"uStars", 8, kFloat}, {"uGlow", 9, kVec4}, {"uMoon", 10, kFloat}, {"uCelestial", 0, kSampler2D},
};
constexpr UniformDef kLinesUniforms[] = {
    {"uViewProj", 0, kMat4},
};
constexpr UniformDef kCracksUniforms[] = {
    {"uViewProj", 0, kMat4}, {"uTex", 0, kSampler2D},
};
constexpr UniformDef kEntityUniforms[] = {
    {"uProj", 0, kMat4}, {"uLight", 4, kVec3}, {"uTint", 5, kVec3}, {"uHurt", 6, kFloat}, {"uFogColor", 7, kVec3}, {"uFogRange", 8, kVec2},
    {"uEnvFog", 9, kVec2}, {"uSkin", 0, kSampler2D},
};
constexpr UniformDef kArmUniforms[] = {
    {"uProj", 0, kMat4}, {"uLight", 4, kVec3}, {"uFogColor", 5, kVec3}, {"uFogRange", 6, kVec2}, {"uEnvFog", 7, kVec2}, {"uSkin", 0, kSampler2D},
};
constexpr UniformDef kWorldUniforms[] = {
    {"uViewProj", 0, kMat4}, {"uOffset", 4, kVec3}, {"uInstanced", 5, kFloat}, {"uFogColor", 6, kVec3}, {"uFogRange", 7, kVec2},
    {"uEnvFog", 8, kVec2}, {"uAlphaCut", 9, kFloat}, {"uGamma", 10, kFloat}, {"uFade", 11, kFloat}, {"uHeldOrigin", 12, kVec3},
    {"uHeldOn", 13, kFloat}, {"uTex", 0, kSampler2DArray}, {"uHeldLight", 1, kSampler3D}, {"uLightmap", 2, kSampler2D}, {"d3d9Array", 14, kSystemArray},
};
constexpr UniformDef kLodUniforms[] = {
    {"uViewProj", 0, kMat4}, {"uOffset", 4, kVec3}, {"uCell", 5, kFloat}, {"uFogColor", 6, kVec3}, {"uFogRange", 7, kVec2},
    {"uEnvFog", 8, kVec2}, {"uHoleOrigin", 9, kVec2}, {"uHoleRadius2", 10, kFloat}, {"uTex", 0, kSampler2DArray}, {"uLightmap", 1, kSampler2D},
    {"uTileFade", 12, kFloat}, {"d3d9Array", 11, kSystemArray},
};
constexpr UniformDef kSpriteUniforms[] = {
    {"uViewProj", 0, kMat4}, {"uFogColor", 4, kVec3}, {"uFullbright", 5, kFloat}, {"uFogRange", 6, kVec2}, {"uPicture", 0, kSampler2D},
    {"uPictures", 1, kSampler2DArray}, {"uLightmap", 2, kSampler2D}, {"d3d9Array", 7, kSystemArray},
};

template <std::size_t N>
constexpr int uniformCount(const UniformDef (&)[N]) {
    return static_cast<int>(N);
}

constexpr ShaderPair kPairs[] = {
    {"gui", {true, kGuiVertex}, {false, kGuiFragment}, kGuiUniforms, uniformCount(kGuiUniforms), "012", false, -1},
    {"panorama", {true, kPanoramaVertex}, {false, kPanoramaFragment}, kPanoramaUniforms, uniformCount(kPanoramaUniforms), "0", false, -1},
    {"blur", {true, kBlurVertex}, {false, kBlurFragment}, kBlurUniforms, uniformCount(kBlurUniforms), "", true, -1},
    {"sky", {true, kSkyVertex}, {false, kSkyFragment}, kSkyUniforms, uniformCount(kSkyUniforms), "", true, -1},
    {"lines", {true, kLinesVertex}, {false, kLinesFragment}, kLinesUniforms, uniformCount(kLinesUniforms), "01", false, -1},
    {"cracks", {true, kCracksVertex}, {false, kCracksFragment}, kCracksUniforms, uniformCount(kCracksUniforms), "01", false, -1},
    {"entity", {true, kEntityVertex}, {false, kEntityFragment}, kEntityUniforms, uniformCount(kEntityUniforms), "012", false, -1},
    {"arm", {true, kArmVertex}, {false, kArmFragment}, kArmUniforms, uniformCount(kArmUniforms), "012", false, -1},
    {"world", {true, kWorldVertex}, {false, kWorldFragmentHead}, kWorldUniforms, uniformCount(kWorldUniforms), "0123", false, 14},
    {"lod", {true, kLodVertex}, {false, kLodFragmentHead}, kLodUniforms, uniformCount(kLodUniforms), "01", false, 11},
    {"sprite", {true, kSpriteVertex}, {false, kSpriteFragmentHead}, kSpriteUniforms, uniformCount(kSpriteUniforms), "0123", false, 7},
};

// ---- shader model 2.0 ----
// ps_2_0 has 64 arithmetic and 32 texture instructions, no dynamic branches, no screen derivatives and no tex2Dlod. These stand in for the sources above where
// those do not fit; the uniforms keep their registers. What is lost: the stars and the sunrise glow's exact shape, the mip level per pixel (it comes from the
// distance), the specular highlights and the antialiased edge of the far terrain.

constexpr char kBlurFragment2[] = R"HLSL(float2 uInSize : register(c0);
float2 uBlurDir : register(c1);
float uRadius : register(c2);
sampler2D uInput : register(s0);
float4 main(float2 texCoord : TEXCOORD0) : COLOR {
    float2 sampleStep = uBlurDir / uInSize;
    float spacing = uRadius * (2.0 / 7.0);
    float4 blurred = float4(0.0, 0.0, 0.0, 0.0);
    [unroll] for (int i = 0; i < 8; ++i) {
        blurred += tex2D(uInput, texCoord + sampleStep * (spacing * i - uRadius));
    }
    return blurred * 0.125;
}
)HLSL";

constexpr char kSkyFragment2[] = R"HLSL(float3 uForward : register(c0);
float3 uRight : register(c1);
float3 uUp : register(c2);
float2 uTan : register(c3);
float3 uHorizon : register(c4);
float3 uZenith : register(c5);
float3 uSunDir : register(c6);
float4 uGlow : register(c9);
float uMoon : register(c10);
sampler2D uCelestial : register(s0);
float4 main(float2 vNdc : TEXCOORD0) : COLOR {
    float3 d = normalize(uForward + uRight * (vNdc.x * uTan.x) + uUp * (vNdc.y * uTan.y));
    float3 color = lerp(uHorizon, uZenith, sqrt(saturate(d.y)));
    float near = saturate(dot(d.xz, uSunDir.xz));
    near *= near;
    near *= near;
    color = lerp(color, uGlow.rgb, uGlow.a * near * saturate(1.0 - 3.0 * abs(d.y)));
    // The sun or the moon, whichever this half of the sky holds: the same square seen along uSunDir or against it.
    float toSun = dot(d, uSunDir);
    float side = toSun >= 0.0 ? 1.0 : -1.0;
    float2 q = float2(d.z, d.y * uSunDir.x - d.x * uSunDir.y) / max(abs(toSun), 0.5);
    q *= side > 0.0 ? 100.0 / 30.0 : 100.0 / 20.0;
    float row = side > 0.0 ? 0.0 : 1.0 + uMoon;
    float4 t = tex2D(uCelestial, float2(0.5 + side * 0.5 * q.x, (q.y * 0.5 + 0.5 + row) / 9.0));
    float on = (abs(toSun) > 0.93 && max(abs(q.x), abs(q.y)) < 1.0) ? 1.0 : 0.0;
    color += t.rgb * (t.a * on);
    return float4(color, 1.0);
}
)HLSL";

// The flattened atlas (see kArrayHelper) read at one mip level, chosen by the caller.
constexpr char kArrayHelper2[] = R"HLSL(float4 g_d3d9Array : register(c@ARRAYREG@);
float4 d3d9ArraySample(sampler2D s, float2 uv, float layer, float lod) {
    float T = g_d3d9Array.y;
    float l = clamp(floor(lod + 0.5), 0.0, g_d3d9Array.w);
    float cl = floor(layer + 0.5);
    float cy = floor((cl + 0.5) / g_d3d9Array.x);
    float cx = cl - cy * g_d3d9Array.x;
    float size = T * exp2(-l);
    float smaller = step(0.5, l);
    float2 origin = float2(cx + cx, cy) * T + smaller * float2(T, T - size - size);
    return tex2D(s, (origin + floor(frac(uv) * size) + 0.5) * g_d3d9Array.z);
}
)HLSL";

constexpr char kWorldVertex2[] = R"HLSL(float4x4 uViewProj : register(c0);
float3 uOffset : register(c4);
float2 uFogRange : register(c7);
float2 uEnvFog : register(c8);
float3 uHeldOrigin : register(c12);
struct VSOut {
    float4 pos : POSITION;
    float4 vUvLayer : TEXCOORD0;  // u, v, layer, mip level
    float3 vTint : TEXCOORD1;
    float3 vLightFog : TEXCOORD2;  // sky light, block light, fog
    float3 vHeld : TEXCOORD3;      // where the held light's volume is read
};
VSOut main(float4 aPos : TEXCOORD0, float2 aUv : TEXCOORD1, float4 aColor : TEXCOORD2, float4 aLight : TEXCOORD3) {
    VSOut o;
    float face = floor(aLight.z * 255.0 + 0.5);
    float3 p = aPos.xyz * (1.0 / 1024.0) + uOffset;
    float4 clip = mul(uViewProj, float4(p, 1.0));
    clip.z = (clip.z + clip.w) * 0.5;
    o.pos = clip;
    float dist = length(p);
    // (16 texels a block on a 720 to 1080 line picture: one texel a pixel at about 32 blocks)
    o.vUvLayer = float4(aUv * (1.0 / 1024.0), aPos.w, log2(max(dist / 32.0, 1.0)));
    o.vTint = aColor.rgb * aColor.a;
    float fog = max(saturate((dist - uFogRange.x) * uFogRange.y), saturate((dist - uEnvFog.x) * uEnvFog.y));
    o.vLightFog = float3(aLight.xy, fog);
    // East, west, up, down, south, north (face 0 has no direction: no offset).
    float f = face - 1.0;
    float side = 1.0 - 2.0 * (f - floor(f * 0.5) * 2.0);
    float3 n = face < 0.5 ? float3(0.0, 0.0, 0.0) : (f < 1.5 ? float3(side, 0.0, 0.0) : (f < 3.5 ? float3(0.0, side, 0.0) : float3(0.0, 0.0, side)));
    if (dot(n, p) > 0.0) n = -n;
    o.vHeld = (p + n * 0.5 - uHeldOrigin) * (1.0 / 32.0);
    return o;
}
)HLSL";

constexpr char kWorldFragment2[] = R"HLSL(float3 uFogColor : register(c6);
float uAlphaCut : register(c9);
float uFade : register(c11);
float uHeldOn : register(c13);
sampler2D uTex : register(s0);
sampler3D uHeldLight : register(s1);
sampler2D uLightmap : register(s2);
@ARRAY_HELPER@
float4 main(float4 vUvLayer : TEXCOORD0, float3 vTint : TEXCOORD1, float3 vLightFog : TEXCOORD2, float3 vHeld : TEXCOORD3) : COLOR {
    float4 c = d3d9ArraySample(uTex, vUvLayer.xy, vUvLayer.z, vUvLayer.w);
#ifndef NO_ALPHA_TEST
    clip(c.a - uAlphaCut);
#endif
    float blockLight = max(vLightFog.y, tex3D(uHeldLight, vHeld).r * uHeldOn);
    float3 light = tex2D(uLightmap, float2(vLightFog.x, blockLight) * (15.0 / 16.0) + 0.5 / 16.0).rgb;
    return float4(lerp(c.rgb * vTint * light, uFogColor, vLightFog.z), c.a * uFade);
}
)HLSL";

constexpr char kLodVertex2[] = R"HLSL(float4x4 uViewProj : register(c0);
float3 uOffset : register(c4);
float uCell : register(c5);
float2 uFogRange : register(c7);
float2 uEnvFog : register(c8);
float2 uHoleOrigin : register(c9);
float uHoleRadius2 : register(c10);
struct VSOut {
    float4 pos : POSITION;
    float3 vColor : TEXCOORD0;
    float4 vUvLayer : TEXCOORD1;  // u, v, layer, mip level
    float3 vInfo : TEXCOORD2;     // fog, the sea's mirroring, flat (the sea)
    float3 vChunk : TEXCOORD3;    // the position in chunks from the hole's middle; how fast the sea fades in past the hole
};
VSOut main(float4 aPos : TEXCOORD0, float4 aColor : TEXCOORD1) {
    VSOut o;
    float3 block = float3(aPos.x * uCell, aPos.y, aPos.z * uCell);
    float3 p = block + uOffset;
    float dist = length(p);
    float bits = floor(aColor.a * 255.0 + 0.5);
    float face = bits - floor(bits / 8.0) * 8.0;
    float rest = floor(bits / 8.0);
    float corner = rest - floor(rest / 4.0) * 4.0;
    float flatBit = floor(bits / 32.0) - floor(bits / 64.0) * 2.0;
    float aoBits = floor(bits / 64.0);
    float grow = min(0.04, 0.005 + 0.00002 * dist);
    float alongX = corner >= 1.5 ? 1.0 : -1.0;
    float alongZ = (corner == 1.0 || corner == 2.0) ? 1.0 : -1.0;
    float down = (corner == 0.0 || corner == 3.0) ? -1.0 : 0.0;
    float3 grown = float3(0.0, down * grow, alongX * grow);
    if (face < 0.5) grown = float3(alongX, 0.0, alongZ) * grow;
    else if (face < 2.5) grown = float3(alongX * grow, down * grow, 0.0);
    float4 clip = mul(uViewProj, float4(p + grown, 1.0));
    clip.z = (clip.z + clip.w) * 0.5;
    o.pos = clip;
    float ao = 0.56 + 0.14666667 * aoBits;
    float wallAo = (face > 0.5 && (corner == 0.0 || corner == 3.0)) ? 0.9 : 1.0;
    float3 faceN = face < 0.5 ? float3(0.0, 1.0, 0.0) : (face < 1.5 ? float3(0.0, 0.0, -1.0) : (face < 2.5 ? float3(0.0, 0.0, 1.0) : (face < 3.5 ? float3(-1.0, 0.0, 0.0) : float3(1.0, 0.0, 0.0))));
    float sun = saturate(dot(faceN, normalize(float3(0.42, 0.82, 0.38))));
    o.vColor = aColor.rgb * (ao * wallAo * (0.78 + 0.22 * sun));
    float2 uv = face < 0.5 ? block.xz : (face < 2.5 ? float2(block.x, -block.y) : float2(block.z, -block.y));
    // (the sea is its average colour: the smallest mip)
    o.vUvLayer = float4(uv, aPos.w, flatBit > 0.5 ? 16.0 : log2(max(dist / 32.0, 1.0)));
    float span = max(1.0, uFogRange.y - uFogRange.x);
    float farOnly = saturate((saturate((dist - uFogRange.x) / span) - 0.58) / 0.42);
    float env = saturate((dist - uEnvFog.x) / max(1.0, uEnvFog.y - uEnvFog.x));
    float mirror = saturate(dist / max(100.0, uFogRange.y));
    o.vInfo = float3(max(farOnly * farOnly, env), flatBit > 0.5 ? mirror * mirror * mirror * 0.35 : 0.0, flatBit);
    // (the fade is 1.5 chunks wide: in squared distances that is 3 radii, worked out here to spare the pixel shader the square roots)
    float fade = uHoleRadius2 >= 0.0 ? 1.0 / (3.0 * max(sqrt(abs(uHoleRadius2)), 1.0)) : 1000.0;
    o.vChunk = float3((p.xz - uHoleOrigin) * (1.0 / 16.0), fade);
    return o;
}
)HLSL";

constexpr char kLodFragment2[] = R"HLSL(float3 uFogColor : register(c6);
float uHoleRadius2 : register(c10);
float uTileFade : register(c12);
sampler2D uTex : register(s0);
sampler2D uLightmap : register(s1);
@ARRAY_HELPER@
float4 main(float3 vColor : TEXCOORD0, float4 vUvLayer : TEXCOORD1, float3 vInfo : TEXCOORD2, float3 vChunk : TEXCOORD3) : COLOR {
    float2 chunk = floor(vChunk.xy);
    float outside = dot(chunk, chunk) - uHoleRadius2;
    float flatness = vInfo.z - 0.5;
    float4 t = d3d9ArraySample(uTex, vUvLayer.xy, vUvLayer.z, vUvLayer.w);
    // Under the drawn chunks only the sea is kept.
    clip(flatness > 0.0 ? 1.0 : min(outside - 0.001, t.a - 0.1));
    float3 col = lerp(t.rgb * vColor, uFogColor, vInfo.y);
    float3 lit = col * tex2D(uLightmap, float2(15.5 / 16.0, 0.5 / 16.0)).rgb;
    float seaMix = outside <= 0.0 ? 0.0 : saturate((outside + chunk.x + chunk.y + 0.5) * vChunk.z);
    lit = lerp(float3(0.065, 0.065, 0.065), lit, flatness > 0.0 ? seaMix : 1.0);
    return float4(lerp(lit, uFogColor, vInfo.x), uTileFade);
}
)HLSL";

constexpr char kSpriteVertex2[] = R"HLSL(float4x4 uViewProj : register(c0);
float2 uFogRange : register(c6);
struct VSOut {
    float4 pos : POSITION;
    float2 vUv : TEXCOORD0;
    float4 vColor : TEXCOORD1;
    float4 vInfo : TEXCOORD2;  // fog, layer, from the block pictures, mip level
};
VSOut main(float3 aPos : TEXCOORD0, float2 aUv : TEXCOORD1, float4 aColor : TEXCOORD2, float2 aInfo : TEXCOORD3) {
    VSOut o;
    float4 p = mul(uViewProj, float4(aPos, 1.0));
    p.z = (p.z + p.w) * 0.5;
    o.pos = p;
    o.vUv = aUv;
    o.vColor = aColor;
    float dist = length(aPos);
    float fog = saturate((dist - uFogRange.x) / max(1.0, uFogRange.y - uFogRange.x));
    o.vInfo = float4(fog, aInfo.x, aInfo.y, log2(max(dist / 32.0, 1.0)));
    return o;
}
)HLSL";

constexpr char kSpriteFragment2[] = R"HLSL(float3 uFogColor : register(c4);
float uFullbright : register(c5);
sampler2D uPicture : register(s0);
sampler2D uPictures : register(s1);
sampler2D uLightmap : register(s2);
@ARRAY_HELPER@
float4 main(float2 vUv : TEXCOORD0, float4 vColor : TEXCOORD1, float4 vInfo : TEXCOORD2) : COLOR {
    float4 block = d3d9ArraySample(uPictures, vUv, vInfo.y, vInfo.w);
    float4 picture = tex2D(uPicture, vUv);
    float4 t = vInfo.z > 0.5 ? block : picture;
    float2 d = vUv * 2.0 - 1.0;
    bool soft = vInfo.y < -1.5;
    float alpha = vColor.a * (soft ? saturate(1.0 - dot(d, d)) : t.a);
    float3 col = soft ? vColor.rgb : t.rgb * vColor.rgb;
    clip(alpha - 0.02);
    float3 light = tex2D(uLightmap, float2(15.5 / 16.0, 0.5 / 16.0)).rgb;
    col *= max(light, uFullbright);  // (0 or 1)
    return float4(lerp(col, uFogColor, vInfo.x), alpha);
}
)HLSL";

// The stages that have a 2.0 source of their own; every other one is compiled from the 3.0 source.
struct Sm2Source {
    const char* pair;
    const char* vertex;
    const char* fragment;
};
constexpr Sm2Source kSm2Sources[] = {
    {"blur", nullptr, kBlurFragment2},
    {"sky", nullptr, kSkyFragment2},
    {"world", kWorldVertex2, kWorldFragment2},
    {"lod", kLodVertex2, kLodFragment2},
    {"sprite", kSpriteVertex2, kSpriteFragment2},
};

}  // namespace

const ShaderPair* findShaderPair(const std::string& source, bool vertex, std::uint32_t& specMask, std::string& why) {
    specMask = 0;
    if (source.find("#define LIGHT_LUT") != std::string::npos) specMask |= 1u;
    if (source.find("#define FLAT_NORMAL") != std::string::npos) specMask |= 2u;
    if (source.find("#define NO_ALPHA_TEST") != std::string::npos) specMask |= 4u;
    const std::string tag = "// vk:";
    const std::size_t at = source.find(tag);
    if (at == std::string::npos) {
        why = "the shader has no \"// vk: <name>\" line, so there is no Direct3D 9 twin to use";
        return nullptr;
    }
    std::size_t from = at + tag.size();
    while (from < source.size() && source[from] == ' ') ++from;
    std::size_t to = from;
    while (to < source.size() && source[to] != '\n' && source[to] != '\r' && source[to] != ' ') ++to;
    const std::string name = source.substr(from, to - from);
    const bool wantsVertex = name.size() > 5 && name.compare(name.size() - 5, 5, ".vert") == 0;
    if (wantsVertex != vertex) {
        why = "the shader is tagged '" + name + "' but is a " + (vertex ? "vertex" : "fragment") + " shader";
        return nullptr;
    }
    const std::string base = name.size() > 5 ? name.substr(0, name.size() - 5) : name;
    for (const ShaderPair& pair : kPairs) {
        if (base == pair.name) return &pair;
    }
    why = "there is no Direct3D 9 shader '" + name + "' in this build";
    return nullptr;
}

std::string stageHlsl(const ShaderPair& pair, bool vertex, bool sm2) {
    std::string text = vertex ? pair.vertex.hlsl : pair.fragment.hlsl;
    if (sm2) {
        for (const Sm2Source& source : kSm2Sources) {
            if (std::strcmp(source.pair, pair.name) != 0) continue;
            if (const char* own = vertex ? source.vertex : source.fragment; own != nullptr) text = own;
        }
    }
    const std::string helper = "@ARRAY_HELPER@";
    const std::size_t at = text.find(helper);
    if (at != std::string::npos) {
        std::string expanded = sm2 ? kArrayHelper2 : kArrayHelper;
        const std::string marker = "@ARRAYREG@";
        const std::size_t reg = expanded.find(marker);
        if (reg != std::string::npos) expanded.replace(reg, marker.size(), std::to_string(pair.arrayParamReg));
        text.replace(at, helper.size(), expanded);
    }
    return text;
}

}  // namespace falcon::d3d9
