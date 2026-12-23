#version 450
// The Vulkan twin of kFragmentShader in src/render/lod_renderer.cpp.
layout(location = 0) in vec3 vColor;
layout(location = 1) in float vDist;
layout(location = 2) in vec2 vUv;
layout(location = 3) flat in float vLayer;
layout(location = 4) flat in float vFlat;
layout(location = 5) in vec2 vXZ;
layout(location = 6) in vec3 vPos;
layout(location = 7) flat in float vFace;
layout(std140, set = 0, binding = 0) uniform Block {
    mat4 uViewProj;
    vec3 uOffset;
    float uCell;
    vec3 uFogColor;
    vec2 uFogRange;
    vec2 uEnvFog;
    vec2 uHoleOrigin;
    float uHoleRadius2;
    float uTileFade;
} u;
layout(set = 1, binding = 0) uniform sampler2DArray uTex;
layout(set = 1, binding = 2) uniform sampler2D uLightmap;
layout(location = 0) out vec4 frag;
void main() {
    vec2 inChunk = (vXZ - u.uHoleOrigin) * (1.0 / 16.0);
    vec2 chunk = floor(inChunk);
    bool underChunks = dot(chunk, chunk) <= u.uHoleRadius2;
    bool atTheEdge = false;
    if (underChunks) {
        vec2 edge = (inChunk - chunk) * 16.0;
        float margin = 1.5 * max(fwidth(vXZ.x), fwidth(vXZ.y));
        if ((edge.x < margin && dot(chunk - vec2(1.0, 0.0), chunk - vec2(1.0, 0.0)) > u.uHoleRadius2) || (edge.x > 16.0 - margin && dot(chunk + vec2(1.0, 0.0), chunk + vec2(1.0, 0.0)) > u.uHoleRadius2) ||
            (edge.y < margin && dot(chunk - vec2(0.0, 1.0), chunk - vec2(0.0, 1.0)) > u.uHoleRadius2) || (edge.y > 16.0 - margin && dot(chunk + vec2(0.0, 1.0), chunk + vec2(0.0, 1.0)) > u.uHoleRadius2)) {
            underChunks = false;
            atTheEdge = true;
        }
    }
    if (underChunks && vFlat < 0.5) discard;
    vec4 t = vFlat > 0.5 ? textureLod(uTex, vec3(vUv, vLayer), 16.0) : texture(uTex, vec3(vUv, vLayer), -0.5);
    if (t.a < 0.1 && vFlat < 0.5) discard;  // clean leaf cutout holes
    vec3 rgb = t.rgb;
    vec3 light = texture(uLightmap, vec2(1.0, 0.0) * (15.0 / 16.0) + vec2(0.5 / 16.0)).rgb;
    float d = max(0.0, vDist - u.uFogRange.x);
    float span = max(1.0, u.uFogRange.y - u.uFogRange.x);
    float fogNorm = clamp(d / span, 0.0, 1.0);
    float farOnly = clamp((fogNorm - 0.58) / 0.42, 0.0, 1.0);
    float fog = farOnly * farOnly;
    float env = clamp((vDist - u.uEnvFog.x) / max(1.0, u.uEnvFog.y - u.uEnvFog.x), 0.0, 1.0);
    fog = max(fog, env);
    vec3 n = normalize(cross(dFdx(vPos), dFdy(vPos)));
    vec3 viewDir = normalize(-vPos);
    if (dot(n, viewDir) < 0.0) n = -n;
    vec3 faceN;
    if (vFace < 0.5) faceN = vec3(0.0, 1.0, 0.0);
    else if (vFace < 1.5) faceN = vec3(0.0, 0.0, -1.0);
    else if (vFace < 2.5) faceN = vec3(0.0, 0.0, 1.0);
    else if (vFace < 3.5) faceN = vec3(-1.0, 0.0, 0.0);
    else faceN = vec3(1.0, 0.0, 0.0);
    vec3 sunDir = normalize(vec3(0.42, 0.82, 0.38));
    float sun = clamp(dot(faceN, sunDir), 0.0, 1.0);
    float relief = 0.78 + 0.22 * sun;
    relief *= 0.96 + 0.04 * clamp(dot(n, sunDir), 0.0, 1.0);
    vec3 col = rgb * vColor * relief;
    vec3 halfDir = normalize(sunDir + viewDir);
    if (vFlat > 0.5) {
        float fresnel = pow(clamp(vDist / max(100.0, u.uFogRange.y), 0.0, 1.0), 3.0) * 0.35;
        fresnel = mix(fresnel, pow(1.0 - max(dot(n, viewDir), 0.0), 3.0) * 0.35, 0.5);
        col = mix(col, u.uFogColor, fresnel);
        col += vec3(0.12) * pow(max(dot(n, halfDir), 0.0), 48.0);
    } else {
        col += vec3(0.035) * pow(max(dot(n, halfDir), 0.0), 32.0);
    }
    vec3 lit = col * light;
    if (underChunks) lit = vec3(0.065);
    else if (vFlat > 0.5) {
        float seaMix = 1.0;
        if (!atTheEdge && u.uHoleRadius2 >= 0.0) {
            float radius = sqrt(max(u.uHoleRadius2, 0.0));
            seaMix = clamp((length(chunk + vec2(0.5)) - radius) / 1.5, 0.0, 1.0);
        } else if (atTheEdge) {
            seaMix = 0.5;
        }
        lit = mix(vec3(0.065), lit, seaMix);
    }
    frag = vec4(mix(lit, u.uFogColor, fog), u.uTileFade);
}
