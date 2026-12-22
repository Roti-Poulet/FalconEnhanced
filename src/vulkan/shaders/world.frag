#version 450
// The Vulkan twin of kWorldFragmentBody in src/render/world_renderer.cpp. The two #define variants of the GLSL 330 shader are specialization constants here: the world renderer
// chooses them with "#define LIGHT_LUT" and "#define FLAT_NORMAL" lines, which the shader registry turns into the values (constant_id 0 and 1).
layout(constant_id = 0) const bool LIGHT_LUT = true;
layout(constant_id = 1) const bool FLAT_NORMAL = true;
layout(location = 0) in vec2 vUv;
layout(location = 1) flat in float vLayer;
layout(location = 2) flat in float vFace;
layout(location = 3) in vec3 vTint;
layout(location = 4) in vec2 vLight;
layout(location = 5) in vec3 vPos;
layout(location = 6) in float vDist;
layout(location = 7) in float vFade;
layout(location = 8) flat in float vAlphaCut;
layout(location = 9) in vec4 vTexProj;
layout(std140, set = 0, binding = 0) uniform Block {
    mat4 uViewProj;
    vec3 uOffset;
    float uInstanced;
    vec3 uFogColor;
    vec2 uFogRange;
    vec2 uEnvFog;
    float uAlphaCut;
    float uGamma;
    float uFade;
    vec3 uHeldOrigin;
    float uHeldOn;
    float uEndTime;
    float uEndPortalLayer;
    float uEndGatewayLayer;
} u;
layout(set = 1, binding = 0) uniform sampler2DArray uTex;
layout(set = 1, binding = 1) uniform sampler3D uHeldLight;
layout(set = 1, binding = 2) uniform sampler2D uLightmap;
layout(set = 1, binding = 3) uniform sampler2D uEndSky;
layout(set = 1, binding = 4) uniform sampler2D uEndPortal;
layout(location = 0) out vec4 frag;

vec3 lightColor(float sky, float blk) {
    if (LIGHT_LUT) {
        return texture(uLightmap, vec2(sky, blk) * (15.0 / 16.0) + vec2(0.5 / 16.0)).rgb;
    }
    float block_brightness = (blk / (4.0 - 3.0 * blk)) * 1.4;
    float sky_brightness = sky / (4.0 - 3.0 * sky);
    float parabolic = (2.0 * blk - 1.0) * (2.0 * blk - 1.0);
    vec3 color = vec3(sky_brightness) + mix(vec3(1.0, 0.84705883, 0.54901963), vec3(1.0), 0.9 * parabolic) * block_brightness;
    color = clamp(color, 0.0, 1.0);
    float m = max(max(color.r, color.g), color.b);
    if (m > 0.0) {
        float inverted = 1.0 - m;
        vec3 notGamma = color * ((1.0 - inverted * inverted * inverted * inverted) / m);
        color = mix(color, notGamma, u.uGamma);
    }
    return color;
}

// East, west, up, down, south, north (the mesher's Face order): the even ones point the positive way.
vec3 faceNormal(int f) {
    float s = (f & 1) == 0 ? 1.0 : -1.0;
    return f < 2 ? vec3(s, 0.0, 0.0) : (f < 4 ? vec3(0.0, s, 0.0) : vec3(0.0, 0.0, s));
}

const vec3 kEndPortalColors[16] = vec3[16](
    vec3(0.022087, 0.098399, 0.110818), vec3(0.011892, 0.095924, 0.089485), vec3(0.027636, 0.101689, 0.100326),
    vec3(0.046564, 0.109883, 0.114838), vec3(0.064901, 0.117696, 0.097189), vec3(0.063761, 0.086895, 0.123646),
    vec3(0.084817, 0.111994, 0.166380), vec3(0.097489, 0.154120, 0.091064), vec3(0.106152, 0.131144, 0.195191),
    vec3(0.097721, 0.110188, 0.187229), vec3(0.133516, 0.138278, 0.148582), vec3(0.070006, 0.243332, 0.235792),
    vec3(0.196766, 0.142899, 0.214696), vec3(0.047281, 0.315338, 0.321970), vec3(0.204675, 0.390010, 0.302066),
    vec3(0.080955, 0.314821, 0.661491));
mat4 endPortalLayer(float layer) {
    mat4 translate = mat4(
        1.0, 0.0, 0.0, 17.0 / layer,
        0.0, 1.0, 0.0, (2.0 + layer / 1.5) * (u.uEndTime * 1.5),
        0.0, 0.0, 1.0, 0.0,
        0.0, 0.0, 0.0, 1.0);
    float angle = (layer * layer * 4321.0 + layer * 9.0) * 2.0 * 0.017453292519943295;
    mat2 rotate = mat2(cos(angle), -sin(angle), sin(angle), cos(angle));
    mat2 scale = mat2((4.5 - layer / 4.0) * 2.0);
    mat4 scaleTranslate = mat4(
        0.5, 0.0, 0.0, 0.25,
        0.0, 0.5, 0.0, 0.25,
        0.0, 0.0, 1.0, 0.0,
        0.0, 0.0, 0.0, 1.0);
    return mat4(scale * rotate) * translate * scaleTranslate;
}
vec3 endPortalColor(vec4 texProj, int layers) {
    vec3 color = textureProj(uEndSky, texProj).rgb * kEndPortalColors[0];
    for (int i = 0; i < 16; ++i) {
        if (i >= layers) break;
        color += textureProj(uEndPortal, texProj * endPortalLayer(float(i + 1))).rgb * kEndPortalColors[i];
    }
    return color;
}

void main() {
    if (u.uEndPortalLayer >= 0.0 && (abs(vLayer - u.uEndPortalLayer) < 0.5 || abs(vLayer - u.uEndGatewayLayer) < 0.5)) {
        int layers = abs(vLayer - u.uEndPortalLayer) < 0.5 ? 15 : 16;
        vec3 starfield = endPortalColor(vTexProj, layers);
        float fog = max(clamp((vDist - u.uFogRange.x) * u.uFogRange.y, 0.0, 1.0), clamp((vDist - u.uEnvFog.x) * u.uEnvFog.y, 0.0, 1.0));
        frag = vec4(mix(starfield, u.uFogColor, fog), vFade);
        return;
    }
    vec4 c = texture(uTex, vec3(vUv, vLayer));
    if (c.a < vAlphaCut) discard;
    float blockLight = vLight.y;
    if (u.uHeldOn > 0.5) {
        vec3 n;
        if (FLAT_NORMAL) {
            n = vFace > 0.5 ? faceNormal(int(vFace + 0.5) - 1) : normalize(cross(dFdx(vPos), dFdy(vPos)));
        } else {
            n = normalize(cross(dFdx(vPos), dFdy(vPos)));
        }
        if (dot(n, vPos) > 0.0) n = -n;
        blockLight = max(blockLight, texture(uHeldLight, (vPos + n * 0.5 - u.uHeldOrigin) * (1.0 / 32.0)).r);
    }
    float fog = max(clamp((vDist - u.uFogRange.x) * u.uFogRange.y, 0.0, 1.0), clamp((vDist - u.uEnvFog.x) * u.uEnvFog.y, 0.0, 1.0));
    frag = vec4(mix(c.rgb * (vTint * lightColor(vLight.x, blockLight)), u.uFogColor, fog), c.a * vFade);
}
