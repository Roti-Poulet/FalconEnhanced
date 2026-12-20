// The HLSL twins of the game's GLSL 330 shaders. Each is compiled at program link time (D3DCompile) into vs_5_0 / ps_5_0 bytecode. The GLSL source names its twin
// with its "// vk: <name>" line (the same tag the Vulkan backend uses), and the text below is found by that name.
//
// Conventions shared by every vertex shader here (see d3d11_state.hpp):
//   - clip-space y is negated on output (the render target then has the same row order as an OpenGL framebuffer),
//   - clip-space depth is converted from OpenGL's -w..w to Direct3D's 0..w: z = (z + w) * 0.5,
//   - vertex inputs are named ATTR0.. with the semantic's index equal to the GL attribute location,
//   - varyings are TEXCOORDn (nointerpolation where the GLSL says flat),
//   - every uniform in the GLSL shader is a member of the stage's constant buffer (cbuffer b0) with the same name; the reflection of the compiled
//     bytecode gives its offset, so glUniform* writes land where the shader reads them,
//   - a texture is "Texture2D uName : register(tN)" with its sampler "SamplerState sName : register(sN)"; sampled with uName.Sample(sName, ...).
// The world fragment shader keeps the GLSL shader's #define variants (LIGHT_LUT, FLAT_NORMAL, NO_ALPHA_TEST), passed as macros to D3DCompile.

#include "d3d11_state.hpp"

namespace falcon::d3d11 {

namespace {

struct ShaderSource {
    const char* name;
    const char* text;
};

const ShaderSource kShaders[] = {

{"gui.vert", R"HLSL(
cbuffer Uniforms : register(b0) {
    float4x4 uProjection;
};
struct VSIn { float4 aPos : ATTR0; float4 aUV : ATTR1; float4 aColor : ATTR2; };
struct VSOut { float4 pos : SV_Position; float2 vUV : TEXCOORD0; float4 vColor : TEXCOORD1; };
VSOut main(VSIn i) {
    VSOut o;
    float4 p = mul(uProjection, float4(i.aPos.xy, 0.0, 1.0));
    p.y = -p.y;
    p.z = (p.z + p.w) * 0.5;
    o.pos = p;
    o.vUV = i.aUV.xy;
    o.vColor = i.aColor;
    return o;
}
)HLSL"},

{"gui.frag", R"HLSL(
cbuffer Uniforms : register(b0) {
    float uCutoff;
};
Texture2D uTexture : register(t0);
SamplerState sTexture : register(s0);
struct PSIn { float4 pos : SV_Position; float2 vUV : TEXCOORD0; float4 vColor : TEXCOORD1; };
float4 main(PSIn i) : SV_Target {
    float4 color = uTexture.Sample(sTexture, i.vUV) * i.vColor;
    if (color.a == 0.0 || color.a < uCutoff) discard;
    return color;
}
)HLSL"},

{"panorama.vert", R"HLSL(
cbuffer Uniforms : register(b0) {
    float4x4 uProjection;
    float4x4 uView;
};
struct VSIn { float4 aPos : ATTR0; };
struct VSOut { float4 pos : SV_Position; float3 vDirection : TEXCOORD0; };
VSOut main(VSIn i) {
    VSOut o;
    float4 p = mul(uProjection, mul(uView, float4(i.aPos.xyz, 1.0)));
    p.y = -p.y;
    p.z = (p.z + p.w) * 0.5;
    o.pos = p;
    o.vDirection = i.aPos.xyz;
    return o;
}
)HLSL"},

{"panorama.frag", R"HLSL(
TextureCube uSky : register(t0);
SamplerState sSky : register(s0);
struct PSIn { float4 pos : SV_Position; float3 vDirection : TEXCOORD0; };
float4 main(PSIn i) : SV_Target {
    return uSky.Sample(sSky, i.vDirection);
}
)HLSL"},

{"blur.vert", R"HLSL(
struct VSOut { float4 pos : SV_Position; float2 texCoord : TEXCOORD0; };
VSOut main(uint vid : SV_VertexID) {
    VSOut o;
    float2 uv = float2(float((vid << 1) & 2), float(vid & 2));
    float2 p = uv * 2.0 - 1.0;
    o.pos = float4(p.x, -p.y, 0.5, 1.0);
    o.texCoord = uv;
    return o;
}
)HLSL"},

{"blur.frag", R"HLSL(
cbuffer Uniforms : register(b0) {
    float2 uInSize;
    float2 uBlurDir;
    float uRadius;
};
Texture2D uInput : register(t0);
SamplerState sInput : register(s0);
struct PSIn { float4 pos : SV_Position; float2 texCoord : TEXCOORD0; };
float4 main(PSIn i) : SV_Target {
    float2 oneTexel = 1.0 / uInSize;
    float2 sampleStep = oneTexel * uBlurDir;
    float4 blurred = float4(0.0, 0.0, 0.0, 0.0);
    for (float a = -uRadius + 0.5; a <= uRadius; a += 2.0) {
        blurred += uInput.Sample(sInput, i.texCoord + sampleStep * a);
    }
    blurred += uInput.Sample(sInput, i.texCoord + sampleStep * uRadius) / 2.0;
    return blurred / (uRadius + 0.5);
}
)HLSL"},

{"sky.vert", R"HLSL(
struct VSOut { float4 pos : SV_Position; float2 vNdc : TEXCOORD0; };
VSOut main(uint vid : SV_VertexID) {
    VSOut o;
    float2 p = float2(float((vid << 1) & 2), float(vid & 2));
    float2 ndc = p * 2.0 - 1.0;
    o.vNdc = ndc;
    float4 pos = float4(ndc, 1.0, 1.0);
    pos.y = -pos.y;
    pos.z = (pos.z + pos.w) * 0.5;
    o.pos = pos;
    return o;
}
)HLSL"},

{"sky.frag", R"HLSL(
cbuffer Uniforms : register(b0) {
    float3 uForward;
    float3 uRight;
    float3 uUp;
    float2 uTan;
    float3 uHorizon;
    float3 uZenith;
    float3 uSunDir;
    float2 uAngle;
    float uStars;
    float4 uGlow;
    float uMoon;
};
Texture2D uCelestial : register(t0);
SamplerState sCelestial : register(s0);
struct PSIn { float4 pos : SV_Position; float2 vNdc : TEXCOORD0; };
float hash13(float3 p) {
    p = frac(p * 0.1031);
    p += dot(p, p.zyx + 31.32);
    return frac((p.x + p.y) * p.z);
}
float4 main(PSIn i) : SV_Target {
    float3 d = normalize(uForward + uRight * (i.vNdc.x * uTan.x) + uUp * (i.vNdc.y * uTan.y));
    float t = clamp(d.y, 0.0, 1.0);
    float3 color = lerp(uHorizon, uZenith, pow(t, 0.55));
    if (uStars > 0.0 && d.y > -0.02) {
        float3 dr = float3(d.x * uAngle.y + d.y * uAngle.x, -d.x * uAngle.x + d.y * uAngle.y, d.z);
        float3 cell = floor(dr * 160.0);
        float h = hash13(cell);
        if (h > 0.9955) color += float3(clamp(uStars * 2.0 * (0.7 + 0.3 * frac(h * 531.0)), 0.0, 1.0), clamp(uStars * 2.0 * (0.7 + 0.3 * frac(h * 531.0)), 0.0, 1.0), clamp(uStars * 2.0 * (0.7 + 0.3 * frac(h * 531.0)), 0.0, 1.0));
    }
    float sunLength = length(uSunDir);
    if (sunLength > 0.5) {
        float3 hs = float3(uSunDir.x, 0.0, uSunDir.z);
        float hl = length(hs);
        if (uGlow.a > 0.0 && hl > 1.0e-4) {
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
        if (toSun > 0.0) {
            float2 q = float2(dot(d, across), dot(d, cross(across, uSunDir))) * (100.0 / toSun) / 30.0;
            if (abs(q.x) < 1.0 && abs(q.y) < 1.0) {
                float4 sunTexel = uCelestial.SampleLevel(sCelestial, float2(q.x * 0.5 + 0.5, (q.y * 0.5 + 0.5) / 9.0), 0.0);
                color += sunTexel.rgb * sunTexel.a;
            }
        }
        float toMoon = -toSun;
        if (toMoon > 0.0) {
            float2 q = float2(dot(d, across), dot(d, cross(across, -uSunDir))) * (100.0 / toMoon) / 20.0;
            if (abs(q.x) < 1.0 && abs(q.y) < 1.0) {
                float4 moonTexel = uCelestial.SampleLevel(sCelestial, float2(0.5 - q.x * 0.5, (0.5 - q.y * 0.5 + 1.0 + uMoon) / 9.0), 0.0);
                color += moonTexel.rgb * moonTexel.a;
            }
        }
    }
    return float4(color, 1.0);
}
)HLSL"},

{"lines.vert", R"HLSL(
cbuffer Uniforms : register(b0) {
    float4x4 uViewProj;
};
struct VSIn { float4 aPos : ATTR0; float4 aColor : ATTR1; };
struct VSOut { float4 pos : SV_Position; float4 vColor : TEXCOORD0; };
VSOut main(VSIn i) {
    VSOut o;
    float4 p = mul(uViewProj, float4(i.aPos.xyz, 1.0));
    p.y = -p.y;
    p.z = (p.z + p.w) * 0.5;
    o.pos = p;
    o.vColor = i.aColor;
    return o;
}
)HLSL"},

{"lines.frag", R"HLSL(
struct PSIn { float4 pos : SV_Position; float4 vColor : TEXCOORD0; };
float4 main(PSIn i) : SV_Target {
    return i.vColor;
}
)HLSL"},

{"cracks.vert", R"HLSL(
cbuffer Uniforms : register(b0) {
    float4x4 uViewProj;
};
struct VSIn { float4 aPos : ATTR0; float4 aUv : ATTR1; };
struct VSOut { float4 pos : SV_Position; float2 vUv : TEXCOORD0; };
VSOut main(VSIn i) {
    VSOut o;
    float4 p = mul(uViewProj, float4(i.aPos.xyz, 1.0));
    p.y = -p.y;
    p.z = (p.z + p.w) * 0.5;
    o.pos = p;
    o.vUv = i.aUv.xy;
    return o;
}
)HLSL"},

{"cracks.frag", R"HLSL(
Texture2D uTex : register(t0);
SamplerState sTex : register(s0);
struct PSIn { float4 pos : SV_Position; float2 vUv : TEXCOORD0; };
float4 main(PSIn i) : SV_Target {
    float4 c = uTex.Sample(sTex, i.vUv);
    if (c.a < 0.01) discard;
    return c;
}
)HLSL"},

{"entity.vert", R"HLSL(
cbuffer Uniforms : register(b0) {
    float4x4 uProj;
};
struct VSIn { float4 aPos : ATTR0; float4 aUv : ATTR1; float4 aShade : ATTR2; };
struct VSOut { float4 pos : SV_Position; float2 vUv : TEXCOORD0; float vShade : TEXCOORD1; float vDist : TEXCOORD2; };
VSOut main(VSIn i) {
    VSOut o;
    float4 p = mul(uProj, float4(i.aPos.xyz, 1.0));
    p.y = -p.y;
    p.z = (p.z + p.w) * 0.5;
    o.pos = p;
    o.vUv = i.aUv.xy;
    o.vShade = i.aShade.x;
    o.vDist = length(i.aPos.xyz);
    return o;
}
)HLSL"},

{"entity.frag", R"HLSL(
cbuffer Uniforms : register(b0) {
    float3 uLight;
    float3 uTint;
    float uHurt;
    float3 uFogColor;
    float2 uFogRange;
    float2 uEnvFog;
};
Texture2D uSkin : register(t0);
SamplerState sSkin : register(s0);
struct PSIn { float4 pos : SV_Position; float2 vUv : TEXCOORD0; float vShade : TEXCOORD1; float vDist : TEXCOORD2; };
float4 main(PSIn i) : SV_Target {
    float4 c = uSkin.Sample(sSkin, i.vUv);
    if (c.a < 0.1) discard;
    float3 lit = c.rgb * uTint * i.vShade;
    lit = lerp(float3(1.0, 0.0, 0.0), lit, 1.0 - 0.3 * uHurt);
    float fog = 0.0;
    float span1 = uFogRange.y - uFogRange.x;
    float span2 = uEnvFog.y - uEnvFog.x;
    if (span1 > 0.0)
        fog = max(fog, clamp((i.vDist - uFogRange.x) / span1, 0.0, 1.0));
    if (span2 > 0.0)
        fog = max(fog, clamp((i.vDist - uEnvFog.x) / span2, 0.0, 1.0));
    return float4(lerp(lit * uLight, uFogColor, fog), 1.0);
}
)HLSL"},

{"arm.vert", R"HLSL(
cbuffer Uniforms : register(b0) {
    float4x4 uProj;
};
struct VSIn { float4 aPos : ATTR0; float4 aUv : ATTR1; float4 aShade : ATTR2; };
struct VSOut { float4 pos : SV_Position; float2 vUv : TEXCOORD0; float vShade : TEXCOORD1; float vDist : TEXCOORD2; };
VSOut main(VSIn i) {
    VSOut o;
    float4 p = mul(uProj, float4(i.aPos.xyz, 1.0));
    p.y = -p.y;
    p.z = (p.z + p.w) * 0.5;
    o.pos = p;
    o.vUv = i.aUv.xy;
    o.vShade = i.aShade.x;
    o.vDist = length(i.aPos.xyz);
    return o;
}
)HLSL"},

{"arm.frag", R"HLSL(
cbuffer Uniforms : register(b0) {
    float3 uLight;
    float3 uFogColor;
    float2 uFogRange;
    float2 uEnvFog;
};
Texture2D uSkin : register(t0);
SamplerState sSkin : register(s0);
struct PSIn { float4 pos : SV_Position; float2 vUv : TEXCOORD0; float vShade : TEXCOORD1; float vDist : TEXCOORD2; };
float4 main(PSIn i) : SV_Target {
    float4 c = uSkin.Sample(sSkin, i.vUv);
    if (c.a < 0.1) discard;
    float4 frag = float4(c.rgb * i.vShade * uLight, 1.0);
    float fog = max(clamp((i.vDist - uFogRange.x) / (uFogRange.y - uFogRange.x), 0.0, 1.0),
                    clamp((i.vDist - uEnvFog.x) / (uEnvFog.y - uEnvFog.x), 0.0, 1.0));
    frag = float4(lerp(frag.rgb, uFogColor, fog), frag.a);
    return frag;
}
)HLSL"},

{"sprite.vert", R"HLSL(
cbuffer Uniforms : register(b0) {
    float4x4 uViewProj;
};
struct VSIn { float4 aPos : ATTR0; float4 aUv : ATTR1; float4 aColor : ATTR2; float4 aInfo : ATTR3; };
struct VSOut {
    float4 pos : SV_Position;
    float2 vUv : TEXCOORD0;
    float4 vColor : TEXCOORD1;
    float vDist : TEXCOORD2;
    nointerpolation float vLayer : TEXCOORD3;
    nointerpolation float vFromBlocks : TEXCOORD4;
};
VSOut main(VSIn i) {
    VSOut o;
    float4 p = mul(uViewProj, float4(i.aPos.xyz, 1.0));
    p.y = -p.y;
    p.z = (p.z + p.w) * 0.5;
    o.pos = p;
    o.vUv = i.aUv.xy;
    o.vColor = i.aColor;
    o.vDist = length(i.aPos.xyz);
    o.vLayer = i.aInfo.x;
    o.vFromBlocks = i.aInfo.y;
    return o;
}
)HLSL"},

{"sprite.frag", R"HLSL(
cbuffer Uniforms : register(b0) {
    float3 uFogColor;
    float2 uFogRange;
    float uFullbright;
};
Texture2D uPicture : register(t0);
SamplerState sPicture : register(s0);
Texture2DArray uPictures : register(t1);
SamplerState sPictures : register(s1);
Texture2D uLightmap : register(t2);
SamplerState sLightmap : register(s2);
struct PSIn {
    float4 pos : SV_Position;
    float2 vUv : TEXCOORD0;
    float4 vColor : TEXCOORD1;
    float vDist : TEXCOORD2;
    nointerpolation float vLayer : TEXCOORD3;
    nointerpolation float vFromBlocks : TEXCOORD4;
};
float4 main(PSIn i) : SV_Target {
    float4 t;
    float alpha;
    float3 col;
    if (i.vLayer < -1.5) {
        float2 d = i.vUv * 2.0 - 1.0;
        alpha = i.vColor.a * clamp(1.0 - dot(d, d), 0.0, 1.0);
        col = i.vColor.rgb;
    } else {
        t = i.vFromBlocks > 0.5 ? uPictures.Sample(sPictures, float3(i.vUv, i.vLayer)) : uPicture.Sample(sPicture, i.vUv);
        alpha = t.a * i.vColor.a;
        col = t.rgb * i.vColor.rgb;
    }
    if (alpha < 0.02) discard;
    if (uFullbright < 0.5) col *= uLightmap.Sample(sLightmap, float2(15.5 / 16.0, 0.5 / 16.0)).rgb;
    float fog = clamp((i.vDist - uFogRange.x) / max(1.0, uFogRange.y - uFogRange.x), 0.0, 1.0);
    return float4(lerp(col, uFogColor, fog), alpha);
}
)HLSL"},

{"lod.vert", R"HLSL(
cbuffer Uniforms : register(b0) {
    float4x4 uViewProj;
    float3 uOffset;
    float uCell;
};
struct VSIn { int4 aPos : ATTR0; float4 aColor : ATTR1; };
struct VSOut {
    float4 pos : SV_Position;
    float3 vColor : TEXCOORD0;
    float vDist : TEXCOORD1;
    float2 vUv : TEXCOORD2;
    nointerpolation float vLayer : TEXCOORD3;
    nointerpolation float vFlat : TEXCOORD4;
    float2 vXZ : TEXCOORD5;
};
VSOut main(VSIn i) {
    VSOut o;
    float3 block = float3((float)i.aPos.x * uCell, (float)i.aPos.y, (float)i.aPos.z * uCell);
    float3 p = block + uOffset;
    float dist = length(p);
    int bits = int(i.aColor.a * 255.0 + 0.5);
    int face = bits & 7;
    int corner = (bits >> 3) & 3;
    o.vFlat = float((bits >> 5) & 1);
    o.vXZ = p.xz;
    float grow = min(0.04, 0.005 + 0.00002 * dist);
    float alongX = corner >= 2 ? 1.0 : -1.0;
    float alongZ = (corner == 1 || corner == 2) ? 1.0 : -1.0;
    float down = (corner == 0 || corner == 3) ? -1.0 : 0.0;
    float3 grown = float3(0.0, 0.0, 0.0);
    if (face == 0) grown = float3(alongX, 0.0, alongZ) * grow;
    else if (face < 3) grown = float3(alongX * grow, down * grow, 0.0);
    else grown = float3(0.0, down * grow, alongX * grow);
    float4 clip = mul(uViewProj, float4(p + grown, 1.0));
    clip.y = -clip.y;
    clip.z = (clip.z + clip.w) * 0.5;
    o.pos = clip;
    float ao = (face != 0 && (corner == 0 || corner == 3)) ? 0.82 : 1.0;
    o.vColor = i.aColor.rgb * ao;
    o.vDist = dist;
    o.vUv = face == 0 ? block.xz : (face < 3 ? float2(block.x, -block.y) : float2(block.z, -block.y));
    o.vLayer = (float)i.aPos.w;
    return o;
}
)HLSL"},

{"lod.frag", R"HLSL(
cbuffer Uniforms : register(b0) {
    float2 uHoleOrigin;
    float uHoleRadius2;
    float3 uFogColor;
    float2 uFogRange;
    float2 uEnvFog;
    float uCell;
};
Texture2DArray uTex : register(t0);
SamplerState sTex : register(s0);
Texture2D uLightmap : register(t1);
SamplerState sLightmap : register(s1);
struct PSIn {
    float4 pos : SV_Position;
    float3 vColor : TEXCOORD0;
    float vDist : TEXCOORD1;
    float2 vUv : TEXCOORD2;
    nointerpolation float vLayer : TEXCOORD3;
    nointerpolation float vFlat : TEXCOORD4;
    float2 vXZ : TEXCOORD5;
};
float4 main(PSIn i) : SV_Target {
    float2 inChunk = (i.vXZ - uHoleOrigin) * (1.0 / 16.0);
    float2 chunk = floor(inChunk);
    bool underChunks = dot(chunk, chunk) <= uHoleRadius2;
    bool atTheEdge = false;
    if (underChunks) {
        float2 edge = (inChunk - chunk) * 16.0;
        float margin = 1.5 * max(fwidth(i.vXZ.x), fwidth(i.vXZ.y));
        if ((edge.x < margin && dot(chunk - float2(1.0, 0.0), chunk - float2(1.0, 0.0)) > uHoleRadius2) ||
            (edge.x > 16.0 - margin && dot(chunk + float2(1.0, 0.0), chunk + float2(1.0, 0.0)) > uHoleRadius2) ||
            (edge.y < margin && dot(chunk - float2(0.0, 1.0), chunk - float2(0.0, 1.0)) > uHoleRadius2) ||
            (edge.y > 16.0 - margin && dot(chunk + float2(0.0, 1.0), chunk + float2(0.0, 1.0)) > uHoleRadius2)) {
            underChunks = false;
            atTheEdge = true;
        }
    }
    if (underChunks && i.vFlat < 0.5) discard;
    float4 t = uTex.SampleBias(sTex, float3(i.vUv, i.vLayer), lerp(-1.0, 8.0, i.vFlat));
    float3 rgb = t.rgb;
    if (t.a < 0.25) rgb *= 0.45;
    {
        float2 cell = floor(i.vXZ / max(1.0, uCell));
        float h = frac(sin(dot(cell, float2(12.9898, 78.233))) * 43758.5453);
        float h2 = frac(sin(dot(cell + float2(3.1, 7.7), float2(39.3468, 11.135))) * 24634.6345);
        rgb *= 1.0 + (h - 0.5) * 0.14 + (h2 - 0.5) * 0.07;
    }
    float3 light = uLightmap.Sample(sLightmap, float2(1.0, 0.0) * (15.0 / 16.0) + float2(0.5 / 16.0, 0.5 / 16.0)).rgb;
    float d = max(0.0, i.vDist - uFogRange.x);
    float span = max(1.0, uFogRange.y - uFogRange.x);
    float fogNorm = clamp(d / span, 0.0, 1.0);
    float farOnly = clamp((fogNorm - 0.58) / 0.42, 0.0, 1.0);
    float fog = farOnly * farOnly;
    float env = clamp((i.vDist - uEnvFog.x) / max(1.0, uEnvFog.y - uEnvFog.x), 0.0, 1.0);
    fog = max(fog, env);
    float3 col = rgb * i.vColor;
    if (t.a < 0.85 && t.a > 0.25) {
        float fresnel = pow(clamp(i.vDist / max(100.0, uFogRange.y), 0.0, 1.0), 3.0) * 0.35;
        col = lerp(col, uFogColor, fresnel);
    }
    float3 lit = col * light;
    if (underChunks) lit = float3(0.065, 0.065, 0.065);
    else if (atTheEdge && i.vFlat > 0.5) lit = lerp(float3(0.065, 0.065, 0.065), lit, 0.5);
    return float4(lerp(lit, uFogColor, fog), 1.0);
}
)HLSL"},

{"world.vert", R"HLSL(
cbuffer Uniforms : register(b0) {
    float4x4 uViewProj;
    float3 uOffset;
    float uInstanced;
    float uAlphaCut;
    float uFade;
};
struct VSIn {
    int4 aPos : ATTR0;
    int4 aUv : ATTR1;
    float4 aColor : ATTR2;
    float4 aLight : ATTR3;
    float4 aSectionOffset : ATTR4;
    float aSectionAlphaCut : ATTR5;
};
struct VSOut {
    float4 pos : SV_Position;
    float2 vUv : TEXCOORD0;
    nointerpolation float vLayer : TEXCOORD1;
    nointerpolation float vFace : TEXCOORD2;
    float3 vTint : TEXCOORD3;
    float2 vLight : TEXCOORD4;
    float3 vPos : TEXCOORD5;
    float vDist : TEXCOORD6;
    float vFade : TEXCOORD7;
    nointerpolation float vAlphaCut : TEXCOORD8;
};
VSOut main(VSIn i) {
    VSOut o;
    o.vFace = floor(i.aLight.z * 255.0 + 0.5);
    float3 base = float3((float)i.aPos.x, (float)i.aPos.y, (float)i.aPos.z) * (1.0 / 1024.0);
    float3 p = base + (uInstanced > 0.5 ? i.aSectionOffset.xyz : uOffset);
    float4 clip = mul(uViewProj, float4(p, 1.0));
    clip.y = -clip.y;
    clip.z = (clip.z + clip.w) * 0.5;
    o.pos = clip;
    o.vUv = float2((float)i.aUv.x, (float)i.aUv.y) * (1.0 / 1024.0);
    o.vLayer = (float)i.aPos.w;
    o.vTint = i.aColor.rgb * i.aColor.a;
    o.vLight = i.aLight.xy;
    o.vPos = p;
    o.vDist = length(p);
    o.vFade = uInstanced > 0.5 ? i.aSectionOffset.w : uFade;
    o.vAlphaCut = uInstanced > 0.5 ? i.aSectionAlphaCut : uAlphaCut;
    return o;
}
)HLSL"},

{"world.frag", R"HLSL(
cbuffer Uniforms : register(b0) {
    float3 uFogColor;
    float2 uFogRange;
    float2 uEnvFog;
    float uAlphaCut;
    float uGamma;
    float uFade;
    float3 uHeldOrigin;
    float uHeldOn;
};
Texture2DArray uTex : register(t0);
SamplerState sTex : register(s0);
Texture3D uHeldLight : register(t1);
SamplerState sHeldLight : register(s1);
Texture2D uLightmap : register(t2);
SamplerState sLightmap : register(s2);
struct PSIn {
    float4 pos : SV_Position;
    float2 vUv : TEXCOORD0;
    nointerpolation float vLayer : TEXCOORD1;
    nointerpolation float vFace : TEXCOORD2;
    float3 vTint : TEXCOORD3;
    float2 vLight : TEXCOORD4;
    float3 vPos : TEXCOORD5;
    float vDist : TEXCOORD6;
    float vFade : TEXCOORD7;
    nointerpolation float vAlphaCut : TEXCOORD8;
};
float3 lightColor(float sky, float blk) {
#ifdef LIGHT_LUT
    return uLightmap.Sample(sLightmap, float2(sky, blk) * (15.0 / 16.0) + float2(0.5 / 16.0, 0.5 / 16.0)).rgb;
#else
    float block_brightness = (blk / (4.0 - 3.0 * blk)) * 1.4;
    float sky_brightness = sky / (4.0 - 3.0 * sky);
    float parabolic = (2.0 * blk - 1.0) * (2.0 * blk - 1.0);
    float3 color = float3(sky_brightness, sky_brightness, sky_brightness) +
                   lerp(float3(1.0, 0.84705883, 0.54901963), float3(1.0, 1.0, 1.0), 0.9 * parabolic) * block_brightness;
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
float3 faceNormal(int f) {
    float s = (f & 1) == 0 ? 1.0 : -1.0;
    return f < 2 ? float3(s, 0.0, 0.0) : (f < 4 ? float3(0.0, s, 0.0) : float3(0.0, 0.0, s));
}
#endif
float4 main(PSIn i) : SV_Target {
    float4 c = uTex.Sample(sTex, float3(i.vUv, i.vLayer));
#ifndef NO_ALPHA_TEST
    if (c.a < i.vAlphaCut) discard;
#endif
    float blockLight = i.vLight.y;
    if (uHeldOn > 0.5) {
#ifdef FLAT_NORMAL
        float3 n = i.vFace > 0.5 ? faceNormal(int(i.vFace + 0.5) - 1) : normalize(cross(ddx(i.vPos), ddy(i.vPos)));
#else
        float3 n = normalize(cross(ddx(i.vPos), ddy(i.vPos)));
#endif
        if (dot(n, i.vPos) > 0.0) n = -n;
        blockLight = max(blockLight, uHeldLight.Sample(sHeldLight, (i.vPos + n * 0.5 - uHeldOrigin) * (1.0 / 32.0)).r);
    }
    float fog = max(clamp((i.vDist - uFogRange.x) * uFogRange.y, 0.0, 1.0),
                    clamp((i.vDist - uEnvFog.x) * uEnvFog.y, 0.0, 1.0));
    float3 lit = c.rgb * (i.vTint * lightColor(i.vLight.x, blockLight));
    return float4(lerp(lit, uFogColor, fog), c.a * i.vFade);
}
)HLSL"},

};

}  // namespace

const char* hlslSourceFor(const std::string& name) {
    for (const ShaderSource& s : kShaders) {
        if (name == s.name) return s.text;
    }
    return nullptr;
}

}  // namespace falcon::d3d11
