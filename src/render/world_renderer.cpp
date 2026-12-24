#include "falcon/render/world_renderer.hpp"
#include "falcon/gfx/gfx_backend.hpp"
#include "falcon/gfx/iris_pipeline.hpp"
#include "falcon/util/log.hpp"
#include "world_renderer_internal.hpp"

#include "falcon/assets/image.hpp"
#include "falcon/assets/resource_manager.hpp"
#include "falcon/world/block_outlines.hpp"
#include "falcon/world/block_position.hpp"
#include "falcon/world/proto_window.hpp"
#include "falcon/worldgen/java_math.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>

namespace falcon {
namespace {

// One version for every real-chunk LOD summary ever made: a newer summary always wins over one an older job still holds.
std::atomic<std::uint32_t> gLodRealVersion{0};
// A/B switch: FALCON_LOD_PREDICTED=1 keeps the old predicted-only LODs (no summaries are made and no real columns are
// used), so one build can be measured against the other without changing the world or the options.
const bool gLodPredictedOnly = std::getenv("FALCON_LOD_PREDICTED") != nullptr;

// The top and side picture of the block that is really on top of a column, from the same model data the chunk mesher
// uses. Runs on the main thread when a summary is published (a worker must not touch BlockModels after the renderer is
// gone); it is a cache lookup per column once the state has been baked.
void resolveLodLayers(worldgen::LodChunkSummary& summary, const BlockModels& models) {
    // The picture a column's side is drawn with: the first face the block's model really has (a plant or a fluid model
    // may have none of the sides; the top and the bottom stand in then, so no wall is ever left without a picture).
    const auto sideLayerOf = [](const StateRender& state) {
        for (const int face : {kNorth, kEast, kSouth, kWest, kUp, kDown}) {
            if (state.faceLayer[static_cast<std::size_t>(face)] != 0) return state.faceLayer[static_cast<std::size_t>(face)];
        }
        return static_cast<std::uint16_t>(0);
    };
    for (worldgen::LodRealColumn& column : summary.columns) {
        if (column.topBlock == 0) continue;
        const StateRender& state = models.render(static_cast<Block>(column.topBlock));
        column.topLayer = state.faceLayer[kUp] != 0 ? state.faceLayer[kUp] : state.faceLayer[kNorth];
        column.sideLayer = sideLayerOf(state);
        // The side picture of every run of the column's material profile: the wall of a cliff is drawn from them, so
        // each is the picture of the block that is really there (a block no LOD family knows is still itself). A run
        // that already has its picture keeps it: a summary made again by a light update is a copy of one resolved
        // before, so a relight costs no lookups for the runs (only the new block's own run needs one).
        for (int i = 0; i < column.bandCount; ++i) {
            worldgen::LodRealBand& band = column.bands[static_cast<std::size_t>(i)];
            if (band.block == 0 || band.layer != 0) continue;  // (air stays a gap; a run resolved before keeps its picture)
            band.layer = sideLayerOf(models.render(static_cast<Block>(band.block)));
            if (band.layer == 0) band.layer = models.layerFor(std::string("minecraft:block/stone"));  // (a block with no picture must not become a hole)
        }
    }
}

// The world's shaders. The #version line and a few #define lines in front of them are added when they are built (worldShaderSource), so
// the same text serves the variants that are compared with each other: LIGHT_LUT (the light map as a 16 x 16 picture instead of
// arithmetic on every pixel) and FLAT_NORMAL (a face's direction from the vertex instead of from screen derivatives).
constexpr char kWorldVertexBody[] = R"(// vk: world.vert
layout(location = 0) in vec4 aPos;    // x, y, z inside the section (1/1024 block), and the texture layer
layout(location = 1) in vec2 aUv;     // 1/1024 of a texture repeat
layout(location = 2) in vec4 aColor;  // tint colour, and the shade of the face's direction
layout(location = 3) in vec4 aLight;  // sky light, block light (0..1: the level / 15), the face's direction (1 + the Face number; 0: not known)
layout(location = 4) in vec4 aSectionOffset;  // when drawing many sections in one call: the section's corner (one per command) and its fade
layout(location = 5) in float aSectionAlphaCut;  // ... and its alpha-test threshold (one per command)
uniform mat4 uViewProj;
uniform vec3 uOffset;                 // where the section's corner is, relative to the camera (one section per call)
uniform float uInstanced;             // 1: the corner comes from aSectionOffset
uniform float uFade;                  // 1: the section is drawn as it is; less while it fades in (one section per call)
uniform float uAlphaCut;              // the alpha-test threshold (one section per call)
out vec2 vUv;
flat out float vLayer;
flat out float vFace;
flat out float vAlphaCut;
out float vFade;
out vec3 vTint;    // the tint colour times the shade of the face's direction (and of its ambient occlusion)
out vec2 vLight;   // sky light, block light: interpolated as levels, turned into a colour per pixel (as the game's light map is)
out vec3 vPos;     // where this is, relative to the camera
out float vDist;
#ifdef END_PORTAL
out vec4 vTexProj; // projection_from_position(gl_Position), for the End portals' screen-space starfield
#endif
void main() {
    vFace = floor(aLight.z * 255.0 + 0.5);
    vec3 p = aPos.xyz * (1.0 / 1024.0) + (uInstanced > 0.5 ? aSectionOffset.xyz : uOffset);
    gl_Position = uViewProj * vec4(p, 1.0);
#ifdef END_PORTAL
    vec4 projection = gl_Position * 0.5;
    projection.xy = vec2(projection.x + projection.w, projection.y + projection.w);
    projection.zw = gl_Position.zw;
    vTexProj = projection;
#endif
    vUv = aUv * (1.0 / 1024.0);
    vLayer = aPos.w;
    vTint = aColor.rgb * aColor.a;
    vLight = aLight.xy;
    vPos = p;
    vDist = length(p);
    vFade = uInstanced > 0.5 ? aSectionOffset.w : uFade;
    vAlphaCut = uInstanced > 0.5 ? aSectionAlphaCut : uAlphaCut;
}
)";

constexpr char kWorldFragmentBody[] = R"(// vk: world.frag
in vec2 vUv;
flat in float vLayer;
flat in float vFace;
flat in float vAlphaCut;
in float vFade;
in vec3 vTint;
in vec2 vLight;
in vec3 vPos;
in float vDist;
#ifdef END_PORTAL
in vec4 vTexProj;
#endif
uniform sampler2DArray uTex;
uniform vec3 uFogColor;
uniform vec2 uFogRange;               // the render distance's fog: start, end (distance from the camera)
uniform vec2 uEnvFog;                 // the fog of the medium the eyes are in (water): start, end; far away when there is none
uniform float uAlphaCut;              // the alpha-test threshold (without multi-draw)
uniform float uGamma;                 // the Brightness option, 0..1
uniform float uFade;                  // 1: the section is drawn as it is; less while it fades in (without multi-draw)
// The light the player carries (a torch in the hand): the light level of every block of a 32 x 32 x 32 volume around them, flooded
// round walls like the block light is. uHeldOrigin is the volume's corner relative to the camera; uHeldOn is 0 with nothing held.
uniform sampler3D uHeldLight;
uniform vec3 uHeldOrigin;
uniform float uHeldOn;
uniform sampler2D uLightmap;          // LIGHT_LUT: the light map, sky light across and block light down, one texel per level
// The End's portal and gateway (TheEndPortalRenderer / TheEndGatewayRenderer and rendertype_end_portal.fsh): two textures from the game's
// assets, the game time, and the atlas layers that mark the blocks the starfield is painted on. The layers are -1 when the assets are missing
// (the atlas stand-in is drawn instead).
uniform sampler2D uEndSky;
uniform sampler2D uEndPortal;
uniform float uEndTime;
uniform float uEndPortalLayer;
uniform float uEndGatewayLayer;
// The game's own light map (assets/shaders/core/lightmap.fsh), with the values the overworld has by day:
// ambient black, sky light white at factor 1, block light tinted #FFD88C at factor 1.4 (its flicker averages 0), and
// "notGamma" (which lifts the dark end without changing the hue) mixed in by the Brightness option.
#ifdef LIGHT_LUT
vec3 lightColor(float sky, float blk) {
    // (The texture holds exactly that, per level, and the filter blends the levels between: as the game's own 16 x 16 light map does.)
    return texture(uLightmap, vec2(sky, blk) * (15.0 / 16.0) + vec2(0.5 / 16.0)).rgb;
}
#else
vec3 lightColor(float sky, float blk) {
    float block_brightness = (blk / (4.0 - 3.0 * blk)) * 1.4;
    float sky_brightness = sky / (4.0 - 3.0 * sky);
    float parabolic = (2.0 * blk - 1.0) * (2.0 * blk - 1.0);
    vec3 color = vec3(sky_brightness) + mix(vec3(1.0, 0.84705883, 0.54901963), vec3(1.0), 0.9 * parabolic) * block_brightness;
    color = clamp(color, 0.0, 1.0);
    float m = max(max(color.r, color.g), color.b);
    if (m > 0.0) {
        float inverted = 1.0 - m;
        vec3 notGamma = color * ((1.0 - inverted * inverted * inverted * inverted) / m);
        color = mix(color, notGamma, uGamma);
    }
    return color;
}
#endif
#ifdef FLAT_NORMAL
// East, west, up, down, south, north (the mesher's Face order): the even ones point the positive way.
vec3 faceNormal(int f) {
    float s = (f & 1) == 0 ? 1.0 : -1.0;
    return f < 2 ? vec3(s, 0.0, 0.0) : (f < 4 ? vec3(0.0, s, 0.0) : vec3(0.0, 0.0, s));
}
#endif
// rendertype_end_portal.fsh: 16 dark colours over the sky picture and fifteen layers of end_portal.png, each rotated, scaled and scrolled by
// the game time, sampled by the fragment's projected screen position.
#ifdef END_PORTAL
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
        0.0, 1.0, 0.0, (2.0 + layer / 1.5) * (uEndTime * 1.5),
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
    vec3 color = textureProjLod(uEndSky, texProj, 0.0).rgb * kEndPortalColors[0];
    for (int i = 0; i < 16; ++i) {
        if (i >= layers) break;
        color += textureProjLod(uEndPortal, texProj * endPortalLayer(float(i + 1)), 0.0).rgb * kEndPortalColors[i];
    }
    return color;
}
#endif
out vec4 frag;
void main() {
#ifdef END_PORTAL
    if (uEndPortalLayer >= 0.0 && (abs(vLayer - uEndPortalLayer) < 0.5 || abs(vLayer - uEndGatewayLayer) < 0.5)) {
        int layers = abs(vLayer - uEndPortalLayer) < 0.5 ? 15 : 16;
        vec3 starfield = endPortalColor(vTexProj, layers);
        float fog = max(clamp((vDist - uFogRange.x) * uFogRange.y, 0.0, 1.0), clamp((vDist - uEnvFog.x) * uEnvFog.y, 0.0, 1.0));
        frag = vec4(mix(starfield, uFogColor, fog), vFade);
        return;
    }
#endif
    vec4 c = texture(uTex, vec3(vUv, vLayer));
#ifndef NO_ALPHA_TEST
    if (c.a < vAlphaCut) discard;
#endif
    float blockLight = vLight.y;
    if (uHeldOn > 0.5) {
        // The light a face receives is the light of the cell in FRONT of it: step half a block out along the face's normal (known from the
        // mesher, or else from the screen derivatives; turned towards the viewer) and read the volume there.
#ifdef FLAT_NORMAL
        vec3 n = vFace > 0.5 ? faceNormal(int(vFace + 0.5) - 1) : normalize(cross(dFdx(vPos), dFdy(vPos)));
#else
        vec3 n = normalize(cross(dFdx(vPos), dFdy(vPos)));
#endif
        if (dot(n, vPos) > 0.0) n = -n;
        blockLight = max(blockLight, texture(uHeldLight, (vPos + n * 0.5 - uHeldOrigin) * (1.0 / 32.0)).r);
    }
    // The game's fog is the larger of the render distance's and the medium's (water's: it starts at the eyes and ends 24 to 96 blocks on).
    // (each range is (start, 1 / (end - start)), so a fragment needs two multiplies, not two divisions)
    float fog = max(clamp((vDist - uFogRange.x) * uFogRange.y, 0.0, 1.0), clamp((vDist - uEnvFog.x) * uEnvFog.y, 0.0, 1.0));
    frag = vec4(mix(c.rgb * (vTint * lightColor(vLight.x, blockLight)), uFogColor, fog), c.a * vFade);
}
)";

std::string worldShaderSource(const char* body, bool alphaTest = true, bool endPortal = false) {
    std::string source = "#version 330 core\n";
    if (!optionOff("FALCON_NO_LIGHTLUT")) source += "#define LIGHT_LUT\n";
    if (!optionOff("FALCON_NO_FLATNORMAL")) source += "#define FLAT_NORMAL\n";
    if (!alphaTest) source += "#define NO_ALPHA_TEST\n";   // the opaque pass, and the cutout pass after its depth prepass: no discard, so the card may keep early-Z
    // The starfield is compiled in only for the frames that show a portal: on old cards (GeForce 9) its mere presence in the terrain
    // shader costs several times the GPU time, even when no pixel takes the branch.
    if (endPortal) source += "#define END_PORTAL\n";
    source += body;
    return source;
}

constexpr char kSkyVertex[] = R"(// vk: sky.vert
#version 330 core
out vec2 vNdc;
void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    vNdc = p * 2.0 - 1.0;
    gl_Position = vec4(vNdc, 1.0, 1.0);
}
)";

constexpr char kSkyFragment[] = R"(// vk: sky.frag
#version 330 core
in vec2 vNdc;
uniform vec3 uForward;
uniform vec3 uRight;
uniform vec3 uUp;
uniform vec2 uTan;
uniform vec3 uHorizon;
uniform vec3 uZenith;
uniform vec3 uSunDir;                  // towards the sun, the moon is opposite; (0, 0, 0): neither
uniform vec2 uAngle;                   // sin and cos of the sun's angle: the stars turn with it
uniform float uStars;                  // how bright the stars are, 0..1
uniform vec4 uGlow;                    // the sunrise or sunset at the horizon: colour, strength
uniform float uMoon;                   // phase: 0 full ... 4 new
uniform sampler2D uCelestial;          // the sun (slot 0) and the moon's eight faces (slots 1..8, by phase), 32 x 32 each, one under another
out vec4 frag;
float hash13(vec3 p) {
    p = fract(p * 0.1031);
    p += dot(p, p.zyx + 31.32);
    return fract((p.x + p.y) * p.z);
}
void main() {
    vec3 d = normalize(uForward + uRight * (vNdc.x * uTan.x) + uUp * (vNdc.y * uTan.y));
    float t = clamp(d.y, 0.0, 1.0);
    vec3 color = mix(uHorizon, uZenith, sqrt(t));
    // Most pixels are the plain gradient: no stars, no sunrise, and well away from the sun and the moon.
    if (uStars <= 0.0 && uGlow.a <= 0.0 && abs(dot(d, uSunDir)) < 0.9) {
        frag = vec4(color, 1.0);
        return;
    }
    // The stars turn with the sun round the east-west line.
    if (uStars > 0.0 && d.y > -0.02) {
        vec3 dr = vec3(d.x * uAngle.y + d.y * uAngle.x, -d.x * uAngle.x + d.y * uAngle.y, d.z);
        vec3 cell = floor(dr * 160.0);
        float h = hash13(cell);
        if (h > 0.9955) color += vec3(clamp(uStars * 2.0 * (0.7 + 0.3 * fract(h * 531.0)), 0.0, 1.0));
    }
    float sunLength = length(uSunDir);
    if (sunLength > 0.5) {  // (no sun or moon where there is no day: under water, in the Nether)
        // The glow of the sunrise or the sunset: a disc 120 blocks across seen 100 blocks off, standing on the horizon towards the sun, fading out from its middle.
        vec3 hs = vec3(uSunDir.x, 0.0, uSunDir.z);
        float hl = length(hs);
        if (uGlow.a > 0.0 && hl > 1.0e-4) {
            vec3 s = hs / hl;
            float ds = dot(d, s);
            if (ds > 0.05) {
                vec3 p = cross(vec3(0.0, 1.0, 0.0), s);
                vec2 q = vec2(dot(d, p), d.y) * (100.0 / ds);
                float k = clamp(1.0 - length(q) / 120.0, 0.0, 1.0);
                color = mix(color, uGlow.rgb, uGlow.a * k);
            }
        }
        // The sun and the moon are the game's own pictures (SkyRenderer): a square in the sky a hundred blocks off, the sun 60 blocks wide (it spans -30..30), the moon 40 wide with the
        // face of its phase, each added to the sky by its alpha (the game's OVERLAY blend). The squares lie across the east-west turn of the sky: their x axis is world z, their z axis
        // is x cross y with y towards the body, and the moon's picture is turned half round (so is its uv).
        vec3 across = vec3(0.0, 0.0, 1.0);
        float toSun = dot(d, uSunDir);
        if (toSun > 0.9) {
            vec2 q = vec2(dot(d, across), dot(d, cross(across, uSunDir))) * (100.0 / toSun) / 30.0;
            if (abs(q.x) < 1.0 && abs(q.y) < 1.0) {
                vec4 t = textureLod(uCelestial, vec2(q.x * 0.5 + 0.5, (q.y * 0.5 + 0.5) / 9.0), 0.0);  // (inside an if: no derivatives wanted)
                color += t.rgb * t.a;
            }
        }
        float toMoon = -toSun;
        if (toMoon > 0.95) {
            vec2 q = vec2(dot(d, across), dot(d, cross(across, -uSunDir))) * (100.0 / toMoon) / 20.0;
            if (abs(q.x) < 1.0 && abs(q.y) < 1.0) {
                vec4 t = textureLod(uCelestial, vec2(0.5 - q.x * 0.5, (0.5 - q.y * 0.5 + 1.0 + uMoon) / 9.0), 0.0);
                color += t.rgb * t.a;
            }
        }
    }
    frag = vec4(color, 1.0);
}
)";

constexpr char kLineVertex[] = R"(// vk: lines.vert
#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec4 aColor;
uniform mat4 uViewProj;
out vec4 vColor;
void main() {
    gl_Position = uViewProj * vec4(aPos, 1.0);
    vColor = aColor;
}
)";

constexpr char kLineFragment[] = R"(// vk: lines.frag
#version 330 core
in vec4 vColor;
out vec4 frag;
void main() { frag = vColor; }
)";

// The cracks of a block being dug: the picture alone, multiplied into what is already there by the blend (see drawBreakOverlay).
constexpr char kCrackVertex[] = R"(// vk: cracks.vert
#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec2 aUv;
uniform mat4 uViewProj;
out vec2 vUv;
void main() { vUv = aUv; gl_Position = uViewProj * vec4(aPos, 1.0); }
)";

constexpr char kCrackFragment[] = R"(// vk: cracks.frag
#version 330 core
in vec2 vUv;
uniform sampler2D uTex;
out vec4 frag;
void main() {
    vec4 c = texture(uTex, vUv);
    if (c.a < 0.01) discard;
    frag = c;
}
)";

struct Offset {
    int dx, dz, d2;
};
// Every (dx, dz) within 48 chunks, nearest first.
const std::vector<Offset>& offsetsByDistance() {
    static const std::vector<Offset> offsets = [] {
        std::vector<Offset> all;
        constexpr int kMax = 48;
        for (int dz = -kMax; dz <= kMax; ++dz) {
            for (int dx = -kMax; dx <= kMax; ++dx) {
                if (dx * dx + dz * dz <= kMax * kMax) all.push_back({dx, dz, dx * dx + dz * dz});
            }
        }
        std::sort(all.begin(), all.end(), [](const Offset& a, const Offset& b) { return a.d2 < b.d2; });
        return all;
    }();
    return offsets;
}

// The LOD fill asks for chunks in tiles of this many a side, and only a few tiles are being made at a time. A tile of 8 x 8
// is finished inside a 12 x 12 window of terrain: 2.25 terrains and 1.56 decoration passes a chunk, where a chunk asked for on
// its own out of a cold window would cost 25 terrains. A smaller tile wastes more terrain (a 4 x 4 tile needs 4 a chunk), a
// bigger one costs memory: 18 x 18 proto-chunks for 16 x 16, some 40 MB in one job. A window is about 15 MB, so four tiles in
// flight are 60 MB of the process; the fill is the last work the pool does, but a tile that has started is not given up, and
// the other workers are the player's.
constexpr int kFillTile = 8;
constexpr int kFillTileJobs = 4;

}  // namespace

namespace {

// The sun and the eight faces of the moon (the game's own pictures, environment/celestial/sun.png and moon/*.png), one under another in a texture: slot 0 the sun, slot 1 + the phase
// the moon (0 full, then waning gibbous, third quarter, waning crescent, new, waxing crescent, first quarter, waxing gibbous). A picture that is missing leaves its slot clear.
Image makeCelestialAtlas(const ResourceManager& resources) {
    static constexpr const char* kMoonFaces[8] = {"full_moon", "waning_gibbous", "third_quarter", "waning_crescent", "new_moon", "waxing_crescent", "first_quarter", "waxing_gibbous"};
    const auto load = [&](const std::string& path) -> std::optional<Image> {
        const auto bytes = resources.readBytes(ResourceLocation("minecraft", path));
        return bytes ? decodePng(*bytes) : std::nullopt;
    };
    std::vector<std::optional<Image>> pictures;
    pictures.push_back(load("textures/environment/celestial/sun.png"));
    for (const char* face : kMoonFaces) pictures.push_back(load(std::string("textures/environment/celestial/moon/") + face + ".png"));
    const int size = pictures[0] ? std::max(1, pictures[0]->width) : 32;
    Image atlas;
    atlas.width = size;
    atlas.height = size * 9;
    atlas.rgba.assign(static_cast<std::size_t>(size) * static_cast<std::size_t>(size) * 9u * 4u, 0);
    for (std::size_t slot = 0; slot < pictures.size(); ++slot) {
        if (!pictures[slot] || pictures[slot]->width != size || pictures[slot]->height != size) continue;
        std::copy(pictures[slot]->rgba.begin(), pictures[slot]->rgba.end(), atlas.rgba.begin() + static_cast<std::ptrdiff_t>(slot * static_cast<std::size_t>(size) * static_cast<std::size_t>(size) * 4u));
    }
    return atlas;
}

}  // namespace

WorldRenderer::TerrainUniforms WorldRenderer::queryUniforms(const ShaderProgram& program) const {
    TerrainUniforms u;
    u.viewProj = program.uniform("uViewProj");
    u.offset = program.uniform("uOffset");
    u.fogColor = program.uniform("uFogColor");
    u.fogRange = program.uniform("uFogRange");
    u.alphaCut = program.uniform("uAlphaCut");
    u.gamma = program.uniform("uGamma");
    u.fade = program.uniform("uFade");
    u.tex = program.uniform("uTex");
    u.envFog = program.uniform("uEnvFog");
    u.heldLight = program.uniform("uHeldLight");
    u.heldOrigin = program.uniform("uHeldOrigin");
    u.heldOn = program.uniform("uHeldOn");
    u.instanced = program.uniform("uInstanced");
    u.lightmap = program.uniform("uLightmap");
    u.endSky = program.uniform("uEndSky");
    u.endPortal = program.uniform("uEndPortal");
    u.endTime = program.uniform("uEndTime");
    u.endPortalLayer = program.uniform("uEndPortalLayer");
    u.endGatewayLayer = program.uniform("uEndGatewayLayer");
    return u;
}

// The world shader without its alpha test, made the first time a frame draws with it: the opaque pass uses it, so the card
// may keep early-Z there (a shader with a discard loses it, even when the discard can never fire). Measured on a canopy scene,
// 94 sections: the world pass 4.74 ms with the alpha-tested program, 3.56 ms with this one. A pack's programs replace all of
// this; on Vulkan the twin is precompiled SPIR-V without the variant, so the alpha-tested program draws the opaque pass too.
void WorldRenderer::ensureVariantPrograms() {
    // Two switches, so each can be measured on its own: the discard-free program used by the opaque pass, and the depth
    // prepass of the cutout pass.
    static const bool noSolid = std::getenv("FALCON_NO_SOLID_PROGRAM") != nullptr;  // (for measuring the discard-free program against the alpha-tested one)
    if (!glApi_ || noSolid) return;
    if (!solidReady_) {
        const std::string vertex = worldShaderSource(kWorldVertexBody);
        worldSolid_ = ShaderProgram("world_solid", vertex.c_str(), worldShaderSource(kWorldFragmentBody, false).c_str());
        uniSolid_ = queryUniforms(worldSolid_);
        solidReady_ = true;
    }
}

void WorldRenderer::selectWorldPrograms(bool endPortal) {
    if (endPortal == portalBound_) return;
    if (!portalReady_) {
        const std::string vertex = worldShaderSource(kWorldVertexBody, true, true);
        portalWorld_ = ShaderProgram("world", vertex.c_str(), worldShaderSource(kWorldFragmentBody, true, true).c_str());
        portalUni_ = queryUniforms(portalWorld_);
        if (solidReady_) {
            portalWorldSolid_ = ShaderProgram("world_solid", vertex.c_str(), worldShaderSource(kWorldFragmentBody, false, true).c_str());
            portalUniSolid_ = queryUniforms(portalWorldSolid_);
        }
        portalReady_ = true;
    }
    // world_ and worldSolid_ are always the programs to draw with: the other pair waits in the portal* members.
    std::swap(world_, portalWorld_);
    std::swap(uni_, portalUni_);
    if (solidReady_) {
        std::swap(worldSolid_, portalWorldSolid_);
        std::swap(uniSolid_, portalUniSolid_);
    }
    portalBound_ = endPortal;
}

WorldRenderer::WorldRenderer(BlockModels& models, std::int64_t seed, TerrainStyle style, unsigned workerThreads,
                             std::shared_ptr<const worldgen::OverworldGenerator> overworld)
    : models_(models),
      generator_(seed, style),
      overworld_(std::move(overworld)),
      decorator_(overworld_ ? std::make_shared<Decorator>(*overworld_, models.registry(), seed, models.resources().dataRoot()) : nullptr),
      world_("world", worldShaderSource(kWorldVertexBody).c_str(), worldShaderSource(kWorldFragmentBody).c_str()),
      sky_("sky", kSkyVertex, kSkyFragment),
      lines_("lines", kLineVertex, kLineFragment),
      cracks_("cracks", kCrackVertex, kCrackFragment),
      pool_(workerThreads) {
    uni_ = queryUniforms(world_);
    skyForward_ = sky_.uniform("uForward");
    skyRight_ = sky_.uniform("uRight");
    skyUp_ = sky_.uniform("uUp");
    skyTan_ = sky_.uniform("uTan");
    skyHorizon_ = sky_.uniform("uHorizon");
    skyZenith_ = sky_.uniform("uZenith");
    skySunDir_ = sky_.uniform("uSunDir");
    skyAngle_ = sky_.uniform("uAngle");
    skyStars_ = sky_.uniform("uStars");
    skyGlow_ = sky_.uniform("uGlow");
    skyMoon_ = sky_.uniform("uMoon");
    skyCelestial_ = sky_.uniform("uCelestial");
    celestialImage_ = makeCelestialAtlas(models.resources());
    celestial_ = Texture2D(celestialImage_, FilterMode::Nearest);
    sprites_.init();
    // The Overworld decorates through the window (world/proto_window.hpp): its feature table, and the buildings as the last
    // step of a chunk.
    if (decorator_) {
        structures_ = decorator_->structures();
        pipelineFeatures_ = decorator_->featureTable();
        const std::shared_ptr<const Decorator> decorator = decorator_;
        build_ = [decorator](Chunk& chunk, int chunkX, int chunkZ) { decorator->build(chunk, chunkX, chunkZ); };
    }
    resetPipeline();  // (the Overworld's chunk pipeline: the decorator's feature table over this generator)    // The game's own cloud picture: 256 by 256 texels, 12 blocks to a texel, so the layer repeats every 3072 blocks. Its alpha says which cells are cloud
    // (CloudRenderer.isCellEmpty: under 10 is not); the cells are kept for the mesh, and a white texel is the plain face colour.
    if (const auto bytes = models.resources().readBytes(ResourceLocation("minecraft", "textures/environment/clouds.png"))) {
        if (auto image = decodePng(*bytes); image && !image->empty()) {
            cloudTexture_ = Texture2D(*image, FilterMode::Nearest);
            cloudMapWidth_ = image->width;
            cloudMapHeight_ = image->height;
            cloudCells_.resize(static_cast<std::size_t>(image->width) * static_cast<std::size_t>(image->height));
            for (int y = 0; y < image->height; ++y) {
                for (int x = 0; x < image->width; ++x) {
                    // The cloud picture is 1-bit greyscale (white cloud, black clear): its cloud mask is the pixel's
                    // brightness (alpha is opaque everywhere), unlike the old RGBA picture whose alpha was the mask.
                    const unsigned char* pixel = image->rgba.data() + (static_cast<std::size_t>(y) * static_cast<std::size_t>(image->width) + static_cast<std::size_t>(x)) * 4;
                    const unsigned value = pixel[3] == 255 ? static_cast<unsigned>(std::max({pixel[0], pixel[1], pixel[2]})) : static_cast<unsigned>(pixel[3]);
                    cloudCells_[static_cast<std::size_t>(y) * static_cast<std::size_t>(image->width) + static_cast<std::size_t>(x)] = value >= 10 ? 1 : 0;
                }
            }
            Image white;
            white.width = 1;
            white.height = 1;
            white.rgba = {255, 255, 255, 255};
            cloudPlain_ = Texture2D(white, FilterMode::Nearest);
        }
    }
    if (const auto bytes = models.resources().readBytes(ResourceLocation("minecraft", "textures/environment/rain.png"))) {
        if (auto image = decodePng(*bytes); image && !image->empty()) rainTexture_ = Texture2D(*image, FilterMode::Nearest);
    }
    if (const auto bytes = models.resources().readBytes(ResourceLocation("minecraft", "textures/environment/snow.png"))) {
        if (auto image = decodePng(*bytes); image && !image->empty()) snowTexture_ = Texture2D(*image, FilterMode::Nearest);
    }
    // The End portals' starfield: the game's two textures (TheEndPortalRenderer.END_SKY_LOCATION / END_PORTAL_LOCATION), repeating because
    // each of the fifteen layers translates and scales the screen into them. The blocks are found by their atlas layer in the world shader.
    const auto loadEndTexture = [&](const char* path) -> Texture2D {
        const auto bytes = models.resources().readBytes(ResourceLocation("minecraft", path));
        if (!bytes) return {};
        auto image = decodePng(*bytes);
        if (!image || image->empty()) return {};
        Texture2D texture(*image, FilterMode::Linear);
        gl::BindTexture(gl::TEXTURE_2D, texture.id());
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(gl::REPEAT));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(gl::REPEAT));
        return texture;
    };
    endSky_ = loadEndTexture("textures/environment/end_sky.png");
    endPortal_ = loadEndTexture("textures/entity/end_portal/end_portal.png");
    if (endSky_.id() != 0 && endPortal_.id() != 0) {
        endPortalLayer_ = static_cast<int>(models_.layerFor("block/end_portal"));
        endGatewayLayer_ = static_cast<int>(models_.layerFor("block/end_gateway"));
    }
    lineViewProj_ = lines_.uniform("uViewProj");
    crackViewProj_ = cracks_.uniform("uViewProj");
    crackTex_ = cracks_.uniform("uTex");

    // The one index list every section shares: quad n is vertices 4n..4n+3, drawn as two triangles.
    std::vector<std::uint32_t> indices;
    indices.reserve(kMaxQuadsPerSection * 6);
    for (std::uint32_t q = 0; q < kMaxQuadsPerSection; ++q) {
        const std::uint32_t v = q * 4;
        for (const std::uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) indices.push_back(v + i);
    }
    gl::GenBuffers(1, &indexBuffer_);
    gl::BindBuffer(gl::ELEMENT_ARRAY_BUFFER, indexBuffer_);
    // (A section's own VAO remembers this buffer, so bind it with a throwaway VAO active.)
    gl::GenVertexArrays(1, &emptyVao_);
    gl::BindVertexArray(emptyVao_);
    gl::BindBuffer(gl::ELEMENT_ARRAY_BUFFER, indexBuffer_);
    gl::BufferData(gl::ELEMENT_ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(indices.size() * sizeof(std::uint32_t)), indices.data(), gl::STATIC_DRAW);
    gl::BindVertexArray(0);

    // The shared vertex arena: one buffer, one vertex array. Start at 2M vertices (40 MB) for low RAM usage;
    // it grows in 2M chunks as needed (growing copies the buffer, a brief stall). This is much friendlier to low-end GPUs.
    arenaCapacity_ = 2u * 1024u * 1024u;
    gl::GenBuffers(1, &arenaBuffer_);
    gl::BindBuffer(gl::ARRAY_BUFFER, arenaBuffer_);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(arenaCapacity_ * sizeof(MeshVertex)), nullptr, gl::DYNAMIC_DRAW);
    gl::GenVertexArrays(1, &arenaVao_);
    setupArenaVao();

    gl::GenVertexArrays(1, &lineVao_);
    gl::GenBuffers(1, &lineVbo_);
    gl::BindVertexArray(lineVao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, lineVbo_);
    gl::EnableVertexAttribArray(0);
    gl::VertexAttribPointer(0, 3, gl::FLOAT, 0, 7 * sizeof(float), nullptr);  // (a position, then the colour: the outline is black, the debug lines are not)
    gl::EnableVertexAttribArray(1);
    gl::VertexAttribPointer(1, 4, gl::FLOAT, 0, 7 * sizeof(float), reinterpret_cast<const void*>(3 * sizeof(float)));
    gl::BindVertexArray(0);

    gl::GenVertexArrays(1, &crackVao_);
    gl::GenBuffers(1, &crackVbo_);
    gl::BindVertexArray(crackVao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, crackVbo_);
    gl::EnableVertexAttribArray(0);
    gl::VertexAttribPointer(0, 3, gl::FLOAT, 0, 5 * sizeof(float), nullptr);
    gl::EnableVertexAttribArray(1);
    gl::VertexAttribPointer(1, 2, gl::FLOAT, 0, 5 * sizeof(float), reinterpret_cast<const void*>(3 * sizeof(float)));
    gl::BindVertexArray(0);

    // The light the player carries: a 32 x 32 x 32 volume of light levels, one byte (level * 17) per block.
    heldLightVolume_.assign(static_cast<std::size_t>(kHeldLightSize) * kHeldLightSize * kHeldLightSize, 0);
    gl::GenTextures(1, &heldLightTex_);
    gl::ActiveTexture(gl::TEXTURE1);
    gl::BindTexture(gl::TEXTURE_3D, heldLightTex_);
    gl::TexParameteri(gl::TEXTURE_3D, gl::TEXTURE_MIN_FILTER, static_cast<gl::GLint>(gl::LINEAR));
    gl::TexParameteri(gl::TEXTURE_3D, gl::TEXTURE_MAG_FILTER, static_cast<gl::GLint>(gl::LINEAR));
    gl::TexParameteri(gl::TEXTURE_3D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(gl::CLAMP_TO_EDGE));
    gl::TexParameteri(gl::TEXTURE_3D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(gl::CLAMP_TO_EDGE));
    gl::TexParameteri(gl::TEXTURE_3D, gl::TEXTURE_WRAP_R, static_cast<gl::GLint>(gl::CLAMP_TO_EDGE));
    gl::TexImage3D(gl::TEXTURE_3D, 0, static_cast<gl::GLint>(gl::R8), kHeldLightSize, kHeldLightSize, kHeldLightSize, 0, gl::RED, gl::UNSIGNED_BYTE,
                   heldLightVolume_.data());
    gl::ActiveTexture(gl::TEXTURE0);

    gl::GenQueries(3, queries_);

    // The light map as a picture (texture unit 2): sky light across, block light down.
    gl::GenTextures(1, &lightmapTex_);
    gl::ActiveTexture(gl::TEXTURE0 + 2);
    gl::BindTexture(gl::TEXTURE_2D, lightmapTex_);
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<gl::GLint>(gl::LINEAR));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<gl::GLint>(gl::LINEAR));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(gl::CLAMP_TO_EDGE));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(gl::CLAMP_TO_EDGE));
    gl::ActiveTexture(gl::TEXTURE0);
    updateLightmap();

    // The grid of sections for occlusion culling (everything unknown, so open), and the buffers for drawing many sections in one call.
    const std::size_t cells = static_cast<std::size_t>(kGridSize) * kGridSize * kSectionCount;
    gridSection_.assign(cells, nullptr);
    gridVisibility_.assign(cells, kVisibilityOpen);
    gridStamp_.assign(cells, 0);
    useOcclusion_ = !optionOff("FALCON_NO_OCCLUSION");
    useMultiDraw_ = gl::multiDrawIndirectAvailable();
    if (useMultiDraw_) {
        gl::GenBuffers(1, &commandBuffer_);
        gl::GenBuffers(1, &offsetBuffer_);
        gl::GenVertexArrays(1, &arenaVaoInstanced_);
        setupArenaVao();  // (both vertex arrays)
    }
    falcon::log::line("world drawing: %s, %s, light map %s, face directions %s\n", useMultiDraw_ ? "multi-draw (one call per pass)" : "one draw per section",
                useOcclusion_ ? "occlusion culling" : "frustum culling only", optionOff("FALCON_NO_LIGHTLUT") ? "per pixel" : "from a 16x16 picture",
                optionOff("FALCON_NO_FLATNORMAL") ? "from screen derivatives" : "from the mesh");
}

WorldRenderer::~WorldRenderer() {
    // The LOD folder gets what the fill made but no frame had time to write: the bytes have to be made before the pool
    // (which a moment ago could have made them) is dropped, so they are made and written here on this thread.
    if (lodStore_.pendingRegions() > 0) {
        while (auto region = lodStore_.takeRegion()) world::LodStore::writeRegionFile(*region);
        falcon::log::line("lod store: %ld summaries read, %ld found, %ld kept, %ld region files written\n", lodStore_.stats().reads, lodStore_.stats().hits,
                          lodStore_.stats().writes, lodStore_.stats().regions);
    }
    lodStore_.close();
    if (lightmapTex_ != 0) gl::DeleteTextures(1, &lightmapTex_);
    if (commandBuffer_ != 0) gl::DeleteBuffers(1, &commandBuffer_);
    if (offsetBuffer_ != 0) gl::DeleteBuffers(1, &offsetBuffer_);
    if (arenaVaoInstanced_ != 0) gl::DeleteVertexArrays(1, &arenaVaoInstanced_);
    if (heldLightTex_ != 0) gl::DeleteTextures(1, &heldLightTex_);
    // The workers must be gone before anything they use is destroyed: pool_ is the last member, so it is destroyed
    // first, but be explicit that queued work is dropped.
    pool_.clear();
    for (auto& [key, section] : sections_) destroySection(section);
    gl::DeleteBuffers(1, &arenaBuffer_);
    if (stagingBuffer_ != 0) gl::DeleteBuffers(1, &stagingBuffer_);
    gl::DeleteVertexArrays(1, &arenaVao_);
    gl::DeleteBuffers(1, &indexBuffer_);
    gl::DeleteVertexArrays(1, &emptyVao_);
    gl::DeleteVertexArrays(1, &lineVao_);
    gl::DeleteBuffers(1, &lineVbo_);
    gl::DeleteBuffers(1, &crackVbo_);
    gl::DeleteVertexArrays(1, &crackVao_);
    if (heldVao_ != 0) gl::DeleteVertexArrays(1, &heldVao_);
    if (heldVbo_ != 0) gl::DeleteBuffers(1, &heldVbo_);
    gl::DeleteQueries(3, queries_);
}

// The attribute layout of a MeshVertex, pointing at whatever arena buffer is bound. Re-run after the arena grows.
void WorldRenderer::setIris(IrisPipeline* pipeline) {
    if (pipeline == iris_) return;
    iris_ = pipeline;
    packSun_ = Texture2D();
    packMoon_ = Texture2D();
    packMoonSlot_ = -1;
    if (pipeline != nullptr) remeshAll();  // the pack's mc_Entity ids are baked with each mesh: build them again with the pack
}

// The two pictures a pack's gbuffers_skytextured samples as its `texture`: the sun, and the face the
// moon shows this phase. They are cut out of the atlas the sky draws both from (32 x 32 each, the
// sun first and the moon's eight faces under it), once, and again when the phase changes.
void WorldRenderer::ensurePackCelestial() {
    if (iris_ == nullptr || !iris_->skyTexturedActive()) return;
    const int size = celestialImage_.width;
    if (size <= 0 || celestialImage_.height < size * 9) return;
    const auto slotImage = [&](int slot) {
        Image image;
        image.width = size;
        image.height = size;
        image.rgba.resize(static_cast<std::size_t>(size) * static_cast<std::size_t>(size) * 4u);
        const auto from = celestialImage_.rgba.begin() +
                          static_cast<std::ptrdiff_t>(static_cast<std::size_t>(slot) * static_cast<std::size_t>(size) *
                                                      static_cast<std::size_t>(size) * 4u);
        std::copy(from, from + static_cast<std::ptrdiff_t>(image.rgba.size()), image.rgba.begin());
        return image;
    };
    if (packSun_.id() == 0) packSun_ = Texture2D(slotImage(0), FilterMode::Nearest);
    const int moon = std::clamp(static_cast<int>(skyState_.moonPhase), 0, 7);
    if (packMoon_.id() == 0 || packMoonSlot_ != moon) {
        packMoon_ = Texture2D(slotImage(1 + moon), FilterMode::Nearest);
        packMoonSlot_ = moon;
    }
}

void WorldRenderer::setGameTime(double ticks) {
    double phase = std::fmod(ticks, 24000.0);
    if (phase < 0.0) phase += 24000.0;
    endPortalTime_ = static_cast<float>(phase / 24000.0);
}

void WorldRenderer::setBlockTextureMipmaps(int levels) {
    const int wanted = std::clamp(levels, 0, 4);
    if (wanted == blockMipLevels_) return;
    blockMipLevels_ = wanted;
    const gl::GLuint id = models_.pictures().id();
    if (id == 0) return;
    gl::ActiveTexture(gl::TEXTURE0);
    gl::BindTexture(gl::TEXTURE_2D_ARRAY, id);
    gl::TexParameteri(gl::TEXTURE_2D_ARRAY, gl::TEXTURE_MAX_LEVEL, wanted);
    gl::TexParameteri(gl::TEXTURE_2D_ARRAY, gl::TEXTURE_MIN_FILTER, wanted > 0 ? gl::NEAREST_MIPMAP_LINEAR : gl::NEAREST);
}

void WorldRenderer::setSkyElements(bool sky, bool sun, bool moon, bool stars) {
    skyVisible_ = sky;
    skyStarsOn_ = stars;
    if (sun == celestialSun_ && moon == celestialMoon_) return;
    celestialSun_ = sun;
    celestialMoon_ = moon;
    // The sun is slot 0 of the atlas and the moon's eight faces are the slots after it: a part that is off leaves its slots clear, and a clear picture is drawn as nothing.
    Image atlas = celestialImage_;
    const int size = atlas.width;
    const auto clearSlot = [&](int slot) {
        if (size <= 0) return;
        const std::size_t from = static_cast<std::size_t>(slot) * static_cast<std::size_t>(size) * static_cast<std::size_t>(size) * 4u;
        std::fill(atlas.rgba.begin() + static_cast<std::ptrdiff_t>(from),
                  atlas.rgba.begin() + static_cast<std::ptrdiff_t>(from + static_cast<std::size_t>(size) * static_cast<std::size_t>(size) * 4u), 0);
    };
    if (!celestialSun_) clearSlot(0);
    if (!celestialMoon_)
        for (int slot = 1; slot <= 8; ++slot) clearSlot(slot);
    celestial_ = Texture2D(atlas, FilterMode::Nearest);
}

void WorldRenderer::setupArenaVao() {
    const auto layout = [&](gl::GLuint vao, bool instanced) {
        gl::BindVertexArray(vao);
        gl::BindBuffer(gl::ARRAY_BUFFER, arenaBuffer_);
        gl::BindBuffer(gl::ELEMENT_ARRAY_BUFFER, indexBuffer_);
        bindVertexLayout();
        if (idArenaBuffer_ != 0) {
            // Attribute 7, the pack's mc_Entity id: one unsigned short a vertex, indexed by the same arena vertex.
            gl::BindBuffer(gl::ARRAY_BUFFER, idArenaBuffer_);
            gl::EnableVertexAttribArray(7);
            gl::VertexAttribPointer(7, 1, gl::UNSIGNED_SHORT, 0, static_cast<gl::GLsizei>(sizeof(std::uint16_t)), nullptr);
        }
        if (instanced) {
            // The section's place and its fade, one per command (its base instance picks it): a four-float attribute that
            // advances per instance; and its alpha-test threshold, one float at the same stride.
            gl::BindBuffer(gl::ARRAY_BUFFER, offsetBuffer_);
            gl::EnableVertexAttribArray(4);
            gl::VertexAttribPointer(4, 4, gl::FLOAT, 0, 5 * sizeof(float), nullptr);
            gl::VertexAttribDivisor(4, 1);
            gl::EnableVertexAttribArray(5);
            gl::VertexAttribPointer(5, 1, gl::FLOAT, 0, 5 * sizeof(float), reinterpret_cast<const void*>(4 * sizeof(float)));
            gl::VertexAttribDivisor(5, 1);
        }
        gl::BindVertexArray(0);
    };
    layout(arenaVao_, false);
    if (arenaVaoInstanced_ != 0) layout(arenaVaoInstanced_, true);
}

// Packs the live sections to the front of the arena (into a fresh buffer of the same size), reclaiming the dead space left by
// sections that were removed or re-meshed smaller.
void WorldRenderer::arenaCompact(std::size_t newCapacity) {
    if (newCapacity == 0) newCapacity = arenaCapacity_;
    std::vector<GpuSection*> live;
    live.reserve(sections_.size());
    for (auto& [key, section] : sections_) {
        if (section.arenaVerts > 0) live.push_back(&section);
    }
    std::sort(live.begin(), live.end(), [](const GpuSection* a, const GpuSection* b) { return a->arenaBase < b->arenaBase; });
    gl::GLuint packed = 0;
    gl::GenBuffers(1, &packed);
    gl::BindBuffer(gl::COPY_WRITE_BUFFER, packed);
    gl::BufferData(gl::COPY_WRITE_BUFFER, static_cast<gl::GLsizeiptr>(newCapacity * sizeof(MeshVertex)), nullptr, gl::DYNAMIC_DRAW);
    arenaCapacity_ = newCapacity;
    std::vector<std::uint32_t> oldBase;
    oldBase.reserve(live.size());
    for (GpuSection* s : live) oldBase.push_back(s->arenaBase);
    gl::BindBuffer(gl::COPY_READ_BUFFER, arenaBuffer_);
    std::uint32_t at = 0;
    for (GpuSection* s : live) {
        gl::CopyBufferSubData(gl::COPY_READ_BUFFER, gl::COPY_WRITE_BUFFER, static_cast<gl::GLintptr>(s->arenaBase) * sizeof(MeshVertex),
                              static_cast<gl::GLintptr>(at) * sizeof(MeshVertex), static_cast<gl::GLsizeiptr>(s->arenaVerts) * sizeof(MeshVertex));
        s->arenaBase = at;
        at += s->arenaVerts;
    }
    gl::DeleteBuffers(1, &arenaBuffer_);
    arenaBuffer_ = packed;
    if (idArenaBuffer_ != 0) {  // the pack's ids follow the same sections to the same places
        gl::GLuint packedId = 0;
        gl::GenBuffers(1, &packedId);
        gl::BindBuffer(gl::COPY_WRITE_BUFFER, packedId);
        gl::BufferData(gl::COPY_WRITE_BUFFER, static_cast<gl::GLsizeiptr>(newCapacity * sizeof(std::uint16_t)), nullptr, gl::DYNAMIC_DRAW);
        gl::BindBuffer(gl::COPY_READ_BUFFER, idArenaBuffer_);
        std::uint32_t idAt = 0;
        for (std::size_t i = 0; i < live.size(); ++i) {
            gl::CopyBufferSubData(gl::COPY_READ_BUFFER, gl::COPY_WRITE_BUFFER, static_cast<gl::GLintptr>(oldBase[i] * sizeof(std::uint16_t)),
                                  static_cast<gl::GLintptr>(idAt * sizeof(std::uint16_t)), static_cast<gl::GLsizeiptr>(live[i]->arenaVerts * sizeof(std::uint16_t)));
            idAt += live[i]->arenaVerts;
        }
        gl::DeleteBuffers(1, &idArenaBuffer_);
        idArenaBuffer_ = packedId;
    }
    arenaUsed_ = at;
    arenaDead_ = 0;
    setupArenaVao();  // the VAO must point at the new buffer
}

// Gives the memory of the buffer back when the world got much smaller (a lower render distance, or the player moved on): the driver
// keeps the whole buffer in system memory as well, so a buffer that stays at its largest size keeps all that RAM for nothing.
void WorldRenderer::arenaMaybeShrink() {
    constexpr std::size_t kStep = 2u * 1024u * 1024u;  // vertices: 40 MB
    constexpr std::size_t kMinimum = 2u * 1024u * 1024u;  // match initial size
    if (arenaCapacity_ <= kMinimum || arenaUsed_ < arenaDead_) return;
    const std::size_t live = arenaUsed_ - arenaDead_;
    if (live * 3 > arenaCapacity_ * 2) return;  // still more than 2/3 full: leave it (was 1/2)
    std::size_t target = (live + live / 4 + kStep - 1) / kStep * kStep;  // a quarter of room to grow into
    target = std::max(target, kMinimum);
    if (target >= arenaCapacity_) return;
    falcon::log::line("mesh buffer shrunk from %zu MB to %zu MB (%zu MB of meshes in use)\n", arenaCapacity_ * sizeof(MeshVertex) >> 20, target * sizeof(MeshVertex) >> 20,
                live * sizeof(MeshVertex) >> 20);
    arenaCompact(target);
}

void WorldRenderer::arenaGrow(std::size_t needed) {
    // A quarter more each time (and at least what is needed, in steps of 40 MB), not twice as much: the buffer is a big part of the
    // game's memory and a doubled one is half empty.
    constexpr std::size_t kStep = 2u * 1024u * 1024u;
    // (on Direct3D 9 a grow copies everything on this thread and uploads it again, so it grows by half, to do it less often)
    const std::size_t extra = arenaCapacity_ / (gfxActiveApi() == GraphicsApi::Direct3D9 ? 2 : 4);
    std::size_t newCapacity = std::max<std::size_t>(arenaCapacity_ + extra, arenaUsed_ + needed);
    newCapacity = (newCapacity + kStep - 1) / kStep * kStep;
    gl::GLuint bigger = 0;
    gl::GenBuffers(1, &bigger);
    gl::BindBuffer(gl::COPY_WRITE_BUFFER, bigger);
    gl::BufferData(gl::COPY_WRITE_BUFFER, static_cast<gl::GLsizeiptr>(newCapacity * sizeof(MeshVertex)), nullptr, gl::DYNAMIC_DRAW);
    gl::BindBuffer(gl::COPY_READ_BUFFER, arenaBuffer_);
    gl::CopyBufferSubData(gl::COPY_READ_BUFFER, gl::COPY_WRITE_BUFFER, 0, 0, static_cast<gl::GLsizeiptr>(arenaUsed_ * sizeof(MeshVertex)));
    gl::DeleteBuffers(1, &arenaBuffer_);
    arenaBuffer_ = bigger;
    arenaCapacity_ = newCapacity;
    if (idArenaBuffer_ != 0) {
        gl::GLuint biggerId = 0;
        gl::GenBuffers(1, &biggerId);
        gl::BindBuffer(gl::COPY_WRITE_BUFFER, biggerId);
        gl::BufferData(gl::COPY_WRITE_BUFFER, static_cast<gl::GLsizeiptr>(newCapacity * sizeof(std::uint16_t)), nullptr, gl::DYNAMIC_DRAW);
        gl::BindBuffer(gl::COPY_READ_BUFFER, idArenaBuffer_);
        gl::CopyBufferSubData(gl::COPY_READ_BUFFER, gl::COPY_WRITE_BUFFER, 0, 0, static_cast<gl::GLsizeiptr>(arenaUsed_ * sizeof(std::uint16_t)));
        gl::DeleteBuffers(1, &idArenaBuffer_);
        idArenaBuffer_ = biggerId;
    }
    setupArenaVao();
}

// A bump allocator with compaction: sections are placed at the end; freed space is reclaimed in bulk when enough has piled up.
std::uint32_t WorldRenderer::arenaAllocate(std::uint32_t verts) {
    if (arenaUsed_ + verts > arenaCapacity_) {
        // Reclaim dead space first if there is a worthwhile amount; only grow if that is still not enough.
        if (arenaDead_ * 3 > arenaCapacity_) arenaCompact();
        if (arenaUsed_ + verts > arenaCapacity_) arenaGrow(verts);
    }
    const std::uint32_t base = static_cast<std::uint32_t>(arenaUsed_);
    arenaUsed_ += verts;
    return base;
}

void WorldRenderer::arenaFree(std::uint32_t base, std::uint32_t verts) {
    (void)base;
    arenaDead_ += verts;
}

void WorldRenderer::destroySection(GpuSection& section) {
    if (section.arenaVerts > 0) arenaFree(section.arenaBase, section.arenaVerts);
    meshBytes_ -= static_cast<std::size_t>(section.opaqueVertices + section.cutoutVertices + section.translucentVertices) * sizeof(MeshVertex);
    quadsTotal_ -= static_cast<std::size_t>(section.opaqueVertices + section.cutoutVertices + section.translucentVertices) / 4;
    section = {};
}

std::uint32_t WorldRenderer::stampOf(ChunkPos pos) const {
    const auto it = editStamps_.find(pos);
    return it == editStamps_.end() ? 0 : it->second;
}

bool WorldRenderer::neighborsLoaded(ChunkPos pos) const {
    for (int dz = -1; dz <= 1; ++dz) {
        for (int dx = -1; dx <= 1; ++dx) {
            if (level_.chunk({pos.x + dx, pos.z + dz}) == nullptr) return false;
        }
    }
    return true;
}

void WorldRenderer::resetPipeline() {
    pipeline_.reset();
    if (overworld_ && pipelineFeatures_) pipeline_ = std::make_unique<ProtoWindow>(*pipelineFeatures_, *overworld_);
    pipelineJobs_[0] = pipelineJobs_[1] = 0;
    pipelineMillis_[0] = pipelineMillis_[1] = 0.0;
}

// The pipeline keeps its own per-stage counters (which worker did the generation, and which the pass); the debug screen and
// the load log read the renderer's stage timers, so they are folded in here, once a frame, on the main thread.
void WorldRenderer::collectPipelineStats() {
    if (!pipeline_) return;
    const ProtoWindow::Stats stats = pipeline_->stats();
    const long jobs[2] = {stats.terrainJobs, stats.passJobs};
    const double millis[2] = {stats.terrainMs, stats.passMs};
    for (int i = 0; i < 2; ++i) {
        const long newJobs = jobs[i] - pipelineJobs_[i];
        const double newMs = millis[i] - pipelineMillis_[i];
        if (newJobs <= 0) continue;
        pipelineJobs_[i] = jobs[i];
        pipelineMillis_[i] = millis[i];
        addStageMilliseconds(i == 0 ? kStageTerrain : kStageDecorate, newMs, newJobs);
    }
}

void WorldRenderer::requestChunk(ChunkPos pos, float priority, bool forTheLods) {
    static_cast<void>(priority);  // (the pool works it out from the place, again each time the player moves)
    chunkRequested_.insert(pos);
    ++generating_;
    // (read here, on the main thread: a fill chunk is how far the LODs ask beyond the chunks)
    const int fillRadius = lodFillRadius_.load();
    // (a fill chunk keeps its place behind every chunk the player needs)
    pool_.submitAt(pos.x, pos.z, playerChunkX_.load(), playerChunkZ_.load(), forTheLods ? 1.0e6f : 0.0f, [this, pos, forTheLods, fillRadius] {
        std::shared_ptr<Chunk> chunk;
        const int dx = pos.x - playerChunkX_.load();
        const int dz = pos.z - playerChunkZ_.load();
        const int far = wantedRadius_.load() + 3;
        const int fillFar = fillRadius + 2;
        // What a chunk done by the pipeline hands back: the blocks as they will be (the player's edits put back, the LOD
        // summary for the far pictures), into the list the main thread drains.
        const auto publish = [this](ChunkPos at, std::shared_ptr<Chunk> finished) {
            if (!finished) return;
            if (edits_) edits_->applyTo(at, *finished);  // what the player changed here comes back (a chunk from the cache has it already)
            ChunkResult result{at, std::move(finished), nullptr};
            // The compact real surface for the hybrid LODs, made here where the chunk's sections are hot and private. No
            // chunk is generated again for it, and nothing of the main thread's Level is read.
            if (result.chunk && lodRealWanted_.load()) {
                result.summary = std::make_shared<worldgen::LodChunkSummary>(
                    worldgen::buildLodChunkSummary(*result.chunk, at, static_cast<std::uint32_t>(++gLodRealVersion)));
            }
            std::lock_guard<std::mutex> lock(resultsMutex_);
            chunkResults_.push_back(std::move(result));
        };
        bool published = false;
        if (dx * dx + dz * dz <= far * far || inZoom(pos, true) || (forTheLods && dx * dx + dz * dz <= fillFar * fillFar)) {  // else: the player moved on
            const bool pipeline = overworld_ && pipeline_ && !forTheLods;
            if (std::shared_ptr<Chunk> cached = chunkCache_.take(pos)) {
                chunk = std::move(cached);  // it was here before: its blocks (and anything the player changed) come back from the small copy
                publish(pos, std::move(chunk));
                published = true;
            } else if (pipeline) {
                // The game's own model (world/proto_window.hpp): this chunk's features run once, into the eight chunks
                // around it, and it is finished when the nine around it have run. The job hands back every chunk that became
                // finished, which is this one and usually a few of the neighbours it needed.
                const auto wanted = [this, pos] {
                    const int ox = pos.x - playerChunkX_.load();
                    const int oz = pos.z - playerChunkZ_.load();
                    const int reach = wantedRadius_.load() + 3;
                    return ox * ox + oz * oz <= reach * reach || inZoom(pos, true);
                };
                std::vector<ProtoWindow::Finished> finished = pipeline_->finish(pos, wanted);
                bool gotPos = false;
                for (ProtoWindow::Finished& f : finished) {
                    if (f.pos == pos) gotPos = true;
                    // The buildings last, on the chunk they belong to (a pyramid clears the grass and trees where it stands).
                    // Every chunk is handed out once, so this is the one place they are drawn.
                    if (build_) build_(*f.chunk, f.pos.x, f.pos.z);
                    publish(f.pos, std::move(f.chunk));
                }
                // (a chunk another job's passes finished comes back here too; if this one was finished elsewhere instead, the
                // null result below lets the main thread ask again, which then costs a handful of blocks, not a chunk)
                published = gotPos;
            } else if (overworld_) {
                worldgen::ChunkExtras extras;
                auto started = std::chrono::steady_clock::now();
                chunk = overworld_->generate(pos.x, pos.z, extras);
                addStageTime(kStageTerrain, started);
                started = std::chrono::steady_clock::now();
                if (decorate_) {
                    decorate_(*chunk, pos.x, pos.z, extras);
                    if (build_) build_(*chunk, pos.x, pos.z);  // (the Nether's fortress and the End's city: the window path does this too)
                } else if (decorator_) {
                    decorator_->decorate(*chunk, pos.x, pos.z, extras);
                }
                addStageTime(kStageDecorate, started);
                auto grid = std::make_shared<BiomeGrid>();
                std::copy(extras.biomes.ids.begin(), extras.biomes.ids.end(), grid->ids.begin());
                chunk->biomes = std::move(grid);
                publish(pos, std::move(chunk));
                published = true;
            } else {
                chunk = generator_.generate(pos.x, pos.z);
                publish(pos, std::move(chunk));
                published = true;
            }
        }
        if (!published) {  // dropped (the player went elsewhere), or finished by another job's passes already
            ChunkResult result{pos, nullptr, nullptr};
            std::lock_guard<std::mutex> lock(resultsMutex_);
            chunkResults_.push_back(std::move(result));
        }
        --generating_;
    });
}

bool WorldRenderer::neighborsLit(ChunkPos pos) const {
    for (int dz = -1; dz <= 1; ++dz) {
        for (int dx = -1; dx <= 1; ++dx) {
            const Chunk* c = level_.chunk({pos.x + dx, pos.z + dz});
            if (c == nullptr || !c->light) return false;
        }
    }
    return true;
}

// Light is worked out for a chunk once the 8 chunks around it exist (it reaches 15 blocks); a chunk is meshed once it and
// its neighbours have their light (the faces at its edges read their neighbours' light).
void WorldRenderer::requestLight(ChunkPos pos, bool force) {
    Chunk* chunk = level_.chunk(pos);
    if (chunk == nullptr || !neighborsLoaded(pos)) return;
    if (!force && (chunk->light || lightRequested_.contains(pos))) return;
    lightRequested_.insert(pos);
    const std::uint32_t stamp = ++lightStamps_[pos];
    const int dx = pos.x - playerChunkX_.load();
    const int dz = pos.z - playerChunkZ_.load();
    const float priority = static_cast<float>(dx * dx + dz * dz) - (force ? 1.0e6f : 0.5f);  // edits first; light before the meshes at its distance
    ++lighting_;
    LightInput snapshot = snapshotLightInput(level_, pos.x, pos.z);
    snapshot.skylight = skylight_;
    auto job = [this, pos, stamp, input = std::move(snapshot)] {
        const auto started = std::chrono::steady_clock::now();
        LightResult result{pos, stamp, computeChunkLight(input)};
        addStageTime(kStageLight, started);
        {
            std::lock_guard<std::mutex> lock(resultsMutex_);
            lightResults_.push_back(std::move(result));
        }
        --lighting_;
    };
    if (force) pool_.submit(priority, std::move(job));
    else pool_.submitAt(pos.x, pos.z, playerChunkX_.load(), playerChunkZ_.load(), -0.5f, std::move(job));
}

void WorldRenderer::remeshAll() {
    // The light and leaf shape are baked into the vertices, so every section already on the GPU has to be built again.
    const std::vector<SectionKey> keys(meshRequested_.begin(), meshRequested_.end());
    const int pcx = playerChunkX_.load(), pcz = playerChunkZ_.load();
    for (const SectionKey& key : keys) {
        const int dx = key.x - pcx, dz = key.z - pcz;
        requestSectionMesh(key, static_cast<float>(dx * dx + dz * dz));
    }
}

void WorldRenderer::setSmoothLighting(bool on) {
    if (on == smoothLighting_) return;
    smoothLighting_ = on;
    remeshAll();
}

void WorldRenderer::setCutoutLeaves(bool on) {
    if (on == cutoutLeaves_) return;
    cutoutLeaves_ = on;
    models_.setSolidLeaves(!on);  // solid leaves use the opaque leaf pictures (holes filled), not the dark see-through ones
    remeshAll();
}

void WorldRenderer::setMergeVariants(bool on) {
    if (on == mergeVariants_) return;
    mergeVariants_ = on;
    remeshAll();
}

void WorldRenderer::setCarriedLight(int x, int y, int z, int level) {
    level = std::clamp(level, 0, 15);
    if (level == 0) {
        heldLightLevel_ = 0;
        return;
    }
    const bool same = level == heldLightLevel_ && x == heldLightX_ && y == heldLightY_ && z == heldLightZ_ && heldLightEdits_ == blockEdits_;
    if (same && ++heldLightAge_ < 30) return;  // (also redone twice a second or so: chunks load and change around the player)
    heldLightAge_ = 0;
    heldLightLevel_ = level;
    heldLightX_ = x;
    heldLightY_ = y;
    heldLightZ_ = z;
    heldLightEdits_ = blockEdits_;

    // Flood the level out from the player's block the way block light spreads (see computeCarriedLight).
    constexpr int n = kHeldLightSize;
    computeCarriedLight(level_, x, y, z, level, n, heldLightVolume_);
    for (std::uint8_t& v : heldLightVolume_) v = static_cast<std::uint8_t>(v * 17);  // 0..15 -> 0..255: the scale of a vertex's block light
    gl::ActiveTexture(gl::TEXTURE1);
    gl::BindTexture(gl::TEXTURE_3D, heldLightTex_);
    gl::TexSubImage3D(gl::TEXTURE_3D, 0, 0, 0, 0, n, n, n, gl::RED, gl::UNSIGNED_BYTE, heldLightVolume_.data());
    gl::ActiveTexture(gl::TEXTURE0);
}

void WorldRenderer::requestSectionMesh(const SectionKey& key, float priority) {
    const std::uint32_t gen = ++meshGen_[key];
    ++meshing_;
    meshPending_.insert(key);  // until its result is applied (uploadMesh): what sectionReady() looks at
    auto job = [this, key, gen, stamp = stampOf({key.x, key.z}), around = snapshotNeighborhood(level_, key.x, key.y, key.z)] {
        MeshResult result{key, stamp, {}, 0, 0, 0, gen, {}, {}, kVisibilityOpen, {}};
        const int ddx = key.x - playerChunkX_.load();
        const int ddz = key.z - playerChunkZ_.load();
        const int far = wantedRadius_.load() + 3;
        if (ddx * ddx + ddz * ddz <= far * far || inZoom({key.x, key.z}, true)) {
            auto started = std::chrono::steady_clock::now();
            SectionMesh mesh = meshSection(around, models_, key.x * 16, kMinY + key.y * 16, key.z * 16, smoothLighting_, cutoutLeaves_, mergeVariants_);
            addStageTime(kStageMesh, started);
            result.visibility = mesh.visibility;
            started = std::chrono::steady_clock::now();
            packMesh(result, std::move(mesh));
            addStageTime(kStagePack, started);
        }
        {
            std::lock_guard<std::mutex> lock(resultsMutex_);
            meshResults_.push_back(std::move(result));
        }
        --meshing_;
    };
    // (a negative priority is a redo after a new light: it stays in front wherever the player goes)
    if (priority < 0.0f) pool_.submit(priority, std::move(job));
    else pool_.submitAt(key.x, key.z, playerChunkX_.load(), playerChunkZ_.load(), 0.0f, std::move(job));
}

void WorldRenderer::requestMeshes(ChunkPos pos) {
    const Chunk* chunk = level_.chunk(pos);
    if (chunk == nullptr) return;
    const int dx = pos.x - playerChunkX_.load();
    const int dz = pos.z - playerChunkZ_.load();
    const float priority = static_cast<float>(dx * dx + dz * dz);
    for (int sy = 0; sy < kSectionCount; ++sy) {
        if (!chunk->sections[static_cast<std::size_t>(sy)]) continue;  // air
        const SectionKey key{pos.x, pos.z, sy};
        if (!meshRequested_.insert(key).second) continue;
        requestSectionMesh(key, priority);
    }
}

void WorldRenderer::acceptChunk(ChunkPos pos, std::shared_ptr<Chunk> chunk, std::shared_ptr<worldgen::LodChunkSummary> summary) {
    // A chunk from a server comes with the light the server worked out, so there is nothing to light here (requestLight leaves it alone).
    const bool litByServer = chunk->light != nullptr;
    level_.putChunk(pos, std::move(chunk));
    if (summary) publishRealSummary(pos, std::move(summary));
    // This chunk may complete the surroundings of itself and of its eight neighbours: they can be lit now, and a chunk that already has its light can be meshed.
    for (int dz = -1; dz <= 1; ++dz) {
        for (int dx = -1; dx <= 1; ++dx) {
            const ChunkPos p{pos.x + dx, pos.z + dz};
            requestLight(p, false);
            if (litByServer && level_.chunk(p) != nullptr && neighborsLit(p)) requestMeshes(p);
        }
    }
}

void WorldRenderer::publishRealSummary(ChunkPos pos, std::shared_ptr<worldgen::LodChunkSummary> summary) {
    if (!summary) return;
    resolveLodLayers(*summary, models_);  // the real top/side picture, from the same models the chunks use
    std::shared_ptr<const worldgen::LodChunkSummary> stored = std::move(summary);
    realSummaries_[pos] = stored;
    realDirty_.erase(pos);
    lodStore_.write(pos, stored);  // (the world's LOD folder: an edited or relit chunk's newest columns replace the old ones)
    if (lod_ && lodSettings_.enabled) lod_->submitRealChunk(pos, stored);
}

void WorldRenderer::refreshRealSummary(ChunkPos pos) {
    const Chunk* chunk = level_.chunk(pos);
    if (chunk == nullptr) {
        realSummaries_.erase(pos);
        return;  // (the LOD keeps its own copy: the chunk is not loaded here, which is not the same as changed)
    }
    auto summary = std::make_shared<worldgen::LodChunkSummary>(worldgen::buildLodChunkSummary(*chunk, pos, static_cast<std::uint32_t>(++gLodRealVersion)));
    if (chunk->light) {
        for (int z = 0; z < worldgen::kLodRealWidth; ++z) {
            for (int x = 0; x < worldgen::kLodRealWidth; ++x) {
                worldgen::LodRealColumn& column = summary->columns[static_cast<std::size_t>(z * worldgen::kLodRealWidth + x)];
                // The light of the block *above* the top: light does not go into a solid block, so a column read at its
                // own top block is dark whatever the sky is (a lit surface stayed black over a whole river valley).
                column.sky = static_cast<std::uint8_t>(chunk->light->skyAt(x, column.topY + 1, z));
                column.block = static_cast<std::uint8_t>(chunk->light->blockAt(x, column.topY + 1, z));
            }
        }
    }
    publishRealSummary(pos, std::move(summary));
}

void WorldRenderer::applyLight(LightResult&& r) {
    lightRequested_.erase(r.pos);
    const auto stamp = lightStamps_.find(r.pos);
    Chunk* chunk = level_.chunk(r.pos);
    if (chunk == nullptr || stamp == lightStamps_.end() || stamp->second != r.stamp) return;  // gone, or a newer job is on its way
    const std::shared_ptr<const ChunkLight> old = chunk->light;
    chunk->light = r.light;
    // The real LOD surface of this chunk carries the same sky/block light the chunks use (at the top of each column).
    const auto real = realSummaries_.find(r.pos);
    if (real != realSummaries_.end() && real->second) {
        auto summary = std::make_shared<worldgen::LodChunkSummary>(*real->second);
        summary->version = static_cast<std::uint32_t>(++gLodRealVersion);
        for (int z = 0; z < worldgen::kLodRealWidth; ++z) {
            for (int x = 0; x < worldgen::kLodRealWidth; ++x) {
                worldgen::LodRealColumn& column = summary->columns[static_cast<std::size_t>(z * worldgen::kLodRealWidth + x)];
                column.sky = static_cast<std::uint8_t>(r.light->skyAt(x, column.topY + 1, z));  // (the block above: see refreshRealSummary)
                column.block = static_cast<std::uint8_t>(r.light->blockAt(x, column.topY + 1, z));
            }
        }
        publishRealSummary(r.pos, std::move(summary));
    }
    if (!old) {  // the first light: this chunk and its neighbours may be meshable now
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
                const ChunkPos p{r.pos.x + dx, r.pos.z + dz};
                if (level_.chunk(p) != nullptr && neighborsLit(p)) requestMeshes(p);
            }
        }
        return;
    }
    // A new light for a chunk that was already drawn (after an edit): redo the sections whose light changed, and the ones
    // beside them (their faces read this section's light).
    const auto same = [&](int sy) {
        const auto s = static_cast<std::size_t>(sy);
        const auto equal = [](const std::shared_ptr<const NibbleArray>& a, std::uint8_t fa, const std::shared_ptr<const NibbleArray>& b, std::uint8_t fb) {
            if (!a && !b) return fa == fb;
            if (a && b) return a->data == b->data;
            return false;
        };
        return equal(old->sky[s], old->skyFill[s], r.light->sky[s], r.light->skyFill[s]) && equal(old->block[s], old->blockFill[s], r.light->block[s], r.light->blockFill[s]);
    };
    for (int sy = 0; sy < kSectionCount; ++sy) {
        if (same(sy)) continue;
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
                for (int dy = -1; dy <= 1; ++dy) {
                    const SectionKey key{r.pos.x + dx, r.pos.z + dz, sy + dy};
                    if (key.y < 0 || key.y >= kSectionCount || !meshRequested_.contains(key)) continue;
                    meshRequested_.insert(key);
                    requestSectionMesh(key, -1000.0f);
                }
            }
        }
    }
}

void WorldRenderer::dropSections(ChunkPos pos) {
    for (int sy = 0; sy < kSectionCount; ++sy) {
        const SectionKey key{pos.x, pos.z, sy};
        meshRequested_.erase(key);
        meshPending_.erase(key);
        meshGen_.erase(key);
        setGrid(key, nullptr, kVisibilityOpen);  // (unknown again: whatever comes to this place next starts open)
        if (const auto it = sections_.find(key); it != sections_.end()) {
            destroySection(it->second);
            sections_.erase(it);
        }
    }
    editStamps_.erase(pos);
    lightStamps_.erase(pos);
    lightRequested_.erase(pos);
}

void WorldRenderer::uploadMesh(MeshResult&& result) {
    const ChunkPos pos{result.key.x, result.key.z};
    if (level_.chunk(pos) == nullptr || !meshRequested_.contains(result.key)) return;
    if (result.stamp != stampOf(pos)) {  // stale
        retryEditRemesh(result.key, result.gen);  // (a section that an edit batch gave to a worker is asked for again, not left as it was)
        return;
    }
    if (const auto g = meshGen_.find(result.key); g != meshGen_.end() && g->second != result.gen) return;  // a newer request is on its way
    editRemesh_.erase(result.key);
    meshPending_.erase(result.key);  // the latest request for this section is back (even if it has nothing to draw)

    auto existing = sections_.find(result.key);
    if (result.vertices.empty()) {  // nothing to see here any more
        if (existing != sections_.end()) {
            destroySection(existing->second);
            sections_.erase(existing);
        }
        setGrid(result.key, nullptr, result.visibility);  // (but how its faces connect still matters: air lets the view through, rock stops it)
        return;
    }
    GpuSection& s = existing != sections_.end() ? existing->second : sections_[result.key];
    setGrid(result.key, &s, result.visibility);
    meshBytes_ -= static_cast<std::size_t>(s.opaqueVertices + s.cutoutVertices + s.translucentVertices) * sizeof(MeshVertex);
    quadsTotal_ -= static_cast<std::size_t>(s.opaqueVertices + s.cutoutVertices + s.translucentVertices) / 4;
    const auto verts = static_cast<std::uint32_t>(result.vertices.size());
    // Reuse the section's arena space if it still fits; otherwise free it and take a fresh (bigger) region. A mesh that became much
    // smaller (a section that went far away lost its inner leaf faces) gives the extra room back too.
    // Direct3D 9: always append. A managed buffer remembers one single "dirty" range, from the lowest byte written to the highest: rewriting an old
    // region and appending at the end in the same frame sends everything in between to the card again (tens or hundreds of MB).
    const bool appendOnly = gfxActiveApi() == GraphicsApi::Direct3D9;
    if (appendOnly || s.arenaVerts < verts || (s.arenaVerts > 256 && verts + verts / 2 < s.arenaVerts)) {
        if (s.arenaVerts > 0) arenaFree(s.arenaBase, s.arenaVerts);
        s.arenaVerts = 0;  // (so that a compaction inside arenaAllocate() does not move the region just freed)
        s.arenaBase = arenaAllocate(verts);
        s.arenaVerts = verts;
    }
    // The mesh is written into a staging buffer (new storage each time, so nothing has to wait) and copied into the arena by the GPU, in order after
    // the draws already queued. Writing straight into the arena made the driver wait for every frame in flight that was still drawing from it: with
    // vsync that is one frame, without it (hundreds of fps) a queue of them, and each upload became a stall.
    const auto bytes = static_cast<gl::GLsizeiptr>(verts) * static_cast<gl::GLsizeiptr>(sizeof(MeshVertex));
    static const bool directUpload = std::getenv("FALCON_DIRECT_UPLOAD") != nullptr;  // (the old way, to compare)
    gl::BindBuffer(gl::ARRAY_BUFFER, arenaBuffer_);
    if (directUpload || appendOnly) {  // (Direct3D 9 has no GPU copy between buffers: a staging buffer only adds a CPU copy)
        gl::BufferSubData(gl::ARRAY_BUFFER, static_cast<gl::GLintptr>(s.arenaBase) * static_cast<gl::GLintptr>(sizeof(MeshVertex)), bytes, result.vertices.data());
    } else {
        if (stagingBuffer_ == 0) gl::GenBuffers(1, &stagingBuffer_);
        gl::BindBuffer(gl::COPY_READ_BUFFER, stagingBuffer_);
        gl::BufferData(gl::COPY_READ_BUFFER, bytes, result.vertices.data(), gl::STREAM_DRAW);
        gl::CopyBufferSubData(gl::COPY_READ_BUFFER, gl::ARRAY_BUFFER, 0, static_cast<gl::GLintptr>(s.arenaBase) * static_cast<gl::GLintptr>(sizeof(MeshVertex)), bytes);
    }
    // The pack's mc_Entity ids: a second arena with one unsigned short per vertex, read only by the Iris pass (the common
    // world shader never asks for attribute 7). With no pack the mesher leaves them empty and no buffer is made.
    if (!result.entityIds.empty()) {
        if (idArenaBuffer_ == 0) {
            gl::GenBuffers(1, &idArenaBuffer_);
            gl::BindBuffer(gl::ARRAY_BUFFER, idArenaBuffer_);
            gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(arenaCapacity_ * sizeof(std::uint16_t)), nullptr, gl::DYNAMIC_DRAW);
            setupArenaVao();
        }
        gl::BindBuffer(gl::ARRAY_BUFFER, idArenaBuffer_);
        gl::BufferSubData(gl::ARRAY_BUFFER, static_cast<gl::GLintptr>(s.arenaBase * sizeof(std::uint16_t)), static_cast<gl::GLsizeiptr>(result.entityIds.size() * sizeof(std::uint16_t)),
                          result.entityIds.data());
    }
    s.opaqueVertices = result.opaqueVertices;
    s.cutoutVertices = result.cutoutVertices;
    s.translucentVertices = result.translucentVertices;
    s.opaqueGroups = result.opaqueGroups;
    s.cutoutGroups = result.cutoutGroups;
    s.hasEndPortal = endPortalLayer_ >= 0 && std::any_of(result.vertices.begin(), result.vertices.end(), [this](const MeshVertex& v) {
        return v.layer == endPortalLayer_ || v.layer == endGatewayLayer_;
    });
    meshBytes_ += static_cast<std::size_t>(verts) * sizeof(MeshVertex);
    quadsTotal_ += verts / 4;
}

void WorldRenderer::setLodStore(const std::filesystem::path& worldDirectory) {
    lodRoot_ = worldDirectory;
    std::string error;
    lodStore_.close();
    if (!lodStore_.open(worldDirectory, lodWritable_, error)) {
        falcon::log::line("lod store: %s\n", error.c_str());
        return;
    }
    falcon::log::line("lod store: %s (%s)\n", lodStore_.directory().string().c_str(), lodStore_.writable() ? "read and write" : "read only");
}

void WorldRenderer::setLodStoreWritable(bool writable) {
    lodWritable_ = writable;
    lodStore_.setWritable(writable && lodStore_.readable());
}

void WorldRenderer::setLods(const LodSettings& settings) {
    lodSettings_ = settings;
    lodSettings_.enabled = settings.enabled && overworld_ != nullptr && !remote_ && lodsAllowed_;
    // The LOD fill radius (GameOptions::lodRealRadius): the chunks out from the player whose columns come from the real
    // generator. FALCON_LOD_FILL overrides it (0 turns it off), the way the other test switches work.
    {
        const int requested = std::clamp(settings.realRadiusChunks, 0, 96);  // (the LOD folder carries what the memory cannot)
        if (const char* fill = std::getenv("FALCON_LOD_FILL")) lodFillRadius_.store(std::clamp(std::atoi(fill), 0, 96));
        else lodFillRadius_.store(lodSettings_.enabled ? requested : 0);
    }    if (lodSettings_.enabled && !lod_) {
        std::vector<worldgen::LodTrees> trees;  // what each biome grows, so that the distant forests can be drawn
        if (decorator_) {
            trees.resize(overworld_->biomes().size());
            for (std::size_t i = 0; i < trees.size(); ++i) trees[i] = decorator_->treeFacts(static_cast<worldgen::BiomeId>(i));
        }
        lod_ = std::make_unique<LodRenderer>(overworld_, std::move(trees), overworld_->seed(), pool_, models_);
    }
    if (lod_) lod_->setSettings(lodSettings_);

    // The real summaries are made by the chunk workers only while the LODs are on; turning them off gives the memory
    // back and makes every LOD tile predicted again.
    // Every tile whose cells are not wider than a chunk reads them (LodRenderer::kMaxRealCell), and they are kept while
    // the player moves on, so what the player has walked through stays accurate out to the LOD radius.
    const bool wanted = lod_ != nullptr && lodSettings_.enabled && lodSettings_.detail != kLodDetailLow && !gLodPredictedOnly;
    const bool was = lodRealWanted_.exchange(wanted);
    if (!wanted) {
        if (was) {  // just turned off: give the summaries and the real tiles back
            realDirty_.clear();
            realSummaries_.clear();
            if (lod_) lod_->clearRealChunks();
        }
    } else if (!was) {
        // Turned on with chunks already loaded: their summaries are made a couple a frame in update().
        for (const auto& entry : level_.chunks()) realDirty_.insert(entry.first);
    }
}

LodRenderer::Bench WorldRenderer::lodBench(double camX, double camZ, int nearChunks, int radiusChunks, int detail, int threads) {
    setLods({true, radiusChunks, detail, 0});  // (the bench reads these columns from wherever the chunks are: no fill)
    if (!lod_) return {};
    return lod_->bench(camX, camZ, nearChunks, radiusChunks, detail, threads);
}

void WorldRenderer::update(double playerX, double playerZ, int renderDistance, double uploadBudgetMs) {
    if (lod_ && lodSettings_.enabled) lod_->update(playerX, playerZ, renderDistance, uploadBudgetMs * 0.5);
    const int pcx = chunkOf(static_cast<int>(std::floor(playerX)));
    const int pcz = chunkOf(static_cast<int>(std::floor(playerZ)));
    playerChunkX_ = pcx;
    playerChunkZ_ = pcz;
    wantedRadius_ = renderDistance;
    const bool zoomChanged = refreshZoom(pcx, pcz, renderDistance);
    const bool moved = pcx != lastChunkX_ || pcz != lastChunkZ_ || renderDistance != lastRadius_ || zoomChanged;
    lastChunkX_ = pcx;
    lastChunkZ_ = pcz;
    lastRadius_ = renderDistance;

    // Chunks the workers finished.
    static long fillAsked = 0, fillDone = 0, fillRead = 0;                    // (the LOD fill's counters and speed log, below)
    static auto fillStarted = std::chrono::steady_clock::now(), fillLogged = fillStarted;
    std::vector<ChunkResult> done;
    {
        std::lock_guard<std::mutex> lock(resultsMutex_);
        done.swap(chunkResults_);
    }
    // Taking a chunk in (and a light, below) queues more work from this thread: no more of it in one frame than the upload budget, at least one.
    auto acceptStarted = std::chrono::steady_clock::now();
    const auto overBudget = [&](std::size_t handled) {
        return handled > 0 && std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - acceptStarted).count() >= uploadBudgetMs;
    };
    std::size_t handled = 0;
    for (; handled < done.size() && !overBudget(handled); ++handled) {
        ChunkResult& r = done[handled];
        if (r.chunk == nullptr && r.summary != nullptr && lod_ != nullptr) {
            // A structure-only summary (the LOD building overlay): it decorates a blank chunk, so it must never be
            // put into the level as a real chunk. Hand its summary to the LOD store directly (and leave any real
            // chunk request for the same place alone).
            resolveLodLayers(*r.summary, models_);
            lodStore_.write(r.pos, r.summary);
            lod_->submitRealChunk(r.pos, std::shared_ptr<const worldgen::LodChunkSummary>(std::move(r.summary)));
            continue;
        }
        chunkRequested_.erase(r.pos);
        if (r.chunk == nullptr) {
            if (lodFill_.erase(r.pos) > 0) ++fillDone;  // (a fill chunk the worker dropped counts as done)
            continue;  // dropped: the player went elsewhere
        }
        const int dx = r.pos.x - pcx;
        const int dz = r.pos.z - pcz;
        const int stream = streamRadius(renderDistance);
        if (dx * dx + dz * dz <= stream * stream || inZoom(r.pos, true)) {
            lodFill_.erase(r.pos);
            acceptChunk(r.pos, std::move(r.chunk), std::move(r.summary));
        } else if (lodFill_.erase(r.pos) > 0) {  // (made for the LODs only)
            if (r.summary && lod_ != nullptr) {
                // Its pictures are resolved (a worker must not touch BlockModels) and the summary goes straight to the LOD store,
                // which keeps it and trims it by distance. The chunk itself is dropped here, and the summary is also written to
                // the world's LOD folder, so this chunk is never generated for the LODs again.
                ++fillDone;
                resolveLodLayers(*r.summary, models_);
                lodStore_.write(r.pos, r.summary);  // (before the move: the store keeps the newest copy of the same bytes)
                lod_->submitRealChunk(r.pos, std::shared_ptr<const worldgen::LodChunkSummary>(std::move(r.summary)));
            } else if (pipeline_) {
                // (No summary: the LODs were turned off or to Low while it was being made, or the fill's whole job had no use for
                // it.) Forget the proto-chunk, and the result still counts as done so the fill's log cannot stay stuck on it.
                ++fillDone;
                pipeline_->forget(r.pos);
            }
        } else if (pipeline_) {
            // Out of reach now: the chunk goes, and the pipeline may build it again if the player comes back (its terrain and
            // the passes around it are probably still in the window, so that costs a handful of blocks, not a chunk).
            pipeline_->forget(r.pos);
        }
    }

    if (handled < done.size()) {  // the rest waits for the next frame, in front of what came since
        std::lock_guard<std::mutex> lock(resultsMutex_);
        chunkResults_.insert(chunkResults_.begin(), std::make_move_iterator(done.begin() + static_cast<std::ptrdiff_t>(handled)), std::make_move_iterator(done.end()));
    }

    // A server's chunks that came (and the ones it says to forget).
    if (remote_) {
        std::vector<std::pair<ChunkPos, std::shared_ptr<Chunk>>> arrived;
        std::vector<ChunkPos> forgotten;
        std::vector<std::pair<ChunkPos, ChunkLightPatch>> relit;
        {
            std::lock_guard<std::mutex> lock(remoteMutex_);
            arrived.swap(remoteChunks_);
            forgotten.swap(remoteForgets_);
            relit.swap(remoteLights_);
        }
        for (auto& [pos, chunk] : arrived) {
            if (chunk == nullptr) {  // forgetAllChunks: the old world is gone
                std::vector<ChunkPos> all;
                for (const auto& [loaded, held] : level_.chunks()) all.push_back(loaded);
                for (const ChunkPos& old : all) {
                    dropSections(old);
                    level_.removeChunk(old);
                }
                realSummaries_.clear();
                realDirty_.clear();
                if (lod_) lod_->clearRealChunks();
                continue;
            }
            acceptChunk(pos, std::move(chunk));
        }
        for (const ChunkPos& pos : forgotten) {
            dropSections(pos);
            level_.removeChunk(pos);
        }
        for (const auto& [pos, patch] : relit) applyServerLight(pos, patch);
    }

    // Light the workers finished.
    std::vector<LightResult> lit;
    {
        std::lock_guard<std::mutex> lock(resultsMutex_);
        lit.swap(lightResults_);
    }
    acceptStarted = std::chrono::steady_clock::now();
    std::size_t relitCount = 0;
    for (; relitCount < lit.size() && !overBudget(relitCount); ++relitCount) applyLight(std::move(lit[relitCount]));
    if (relitCount < lit.size()) {
        std::lock_guard<std::mutex> lock(resultsMutex_);
        lightResults_.insert(lightResults_.begin(), std::make_move_iterator(lit.begin() + static_cast<std::ptrdiff_t>(relitCount)), std::make_move_iterator(lit.end()));
    }

    // A few real summaries that an edit (or turning the LODs on) made stale are built again each frame: the scan is
    // cheap but not free, and a batch of edits must not make one frame do hundreds of them.
    if (lodRealWanted_.load()) {
        int refreshed = 0;
        for (auto it = realDirty_.begin(); it != realDirty_.end() && refreshed < 4;) {
            const ChunkPos pos = *it;
            it = realDirty_.erase(it);
            refreshRealSummary(pos);
            ++refreshed;
        }
    }

    if (moved) pool_.reprioritize(pcx, pcz);
    if (moved && !remote_) {
        // Ask for every missing chunk in range (a ring wider than the drawn one, so the drawn chunks have their
        // neighbours), nearest first; the pool keeps them in that order.
        // Light needs the ring around the drawn chunks, and meshing the ring after that: see streamRadius() for why this is
        // R + 3 (R + 2 left the loading area unfinishable at small render distances).
        const int generateRadius = streamRadius(renderDistance);
        for (const Offset& o : offsetsByDistance()) {
            if (o.d2 > generateRadius * generateRadius) break;
            const ChunkPos pos{pcx + o.dx, pcz + o.dz};
            if (level_.chunk(pos) == nullptr && !chunkRequested_.contains(pos)) requestChunk(pos, static_cast<float>(o.d2));
        }
        // The chunks a zoom looks at, beyond the circle (and the ring that lets them be lit): nearest first, like the rest.
        for (const auto& [pos, d2] : zoomOrder_) {
            if (level_.chunk(pos) == nullptr && !chunkRequested_.contains(pos)) requestChunk(pos, static_cast<float>(d2));
        }
        // Let go of what is now too far away (the chunks of the zoom stay while it lasts).
        std::vector<ChunkPos> unload;
        const int keep = streamRadius(renderDistance) * streamRadius(renderDistance);
        for (const auto& [pos, chunk] : level_.chunks()) {
            const int dx = pos.x - pcx;
            const int dz = pos.z - pcz;
            if (dx * dx + dz * dz > keep && !inZoom(pos, true)) unload.push_back(pos);
        }
        for (const ChunkPos& pos : unload) {
            dropSections(pos);
            realSummaries_.erase(pos);
            realDirty_.erase(pos);
            // The LOD keeps its summary of this chunk (LodRenderer::trimRealChunks lets the ones furthest from the camera
            // go when the budget is full): a chunk the player has been to is the only accurate distant ground there is,
            // and the whole point of the summaries is that they outlive the chunk's stay in the level.
            const auto found = level_.chunks().find(pos);
            std::shared_ptr<Chunk> gone = found != level_.chunks().end() ? found->second : nullptr;
            level_.removeChunk(pos);
            if (gone) {
                // Not thrown away: kept as a small compressed copy (the worker makes it), for when the player comes back.
                chunkCache_.hold(pos, std::move(gone));
                pool_.submit(1.0e9f, [this, pos] { chunkCache_.pack(pos); });
            }
        }
        chunkCache_.trim({pcx, pcz});
        // The proto-chunks the decoration no longer reaches: the finished ring is R + 3, its passes run on R + 4, and those
        // need terrain on R + 5, so the window keeps a little more than the chunks themselves.
        if (pipeline_) pipeline_->evict({pcx, pcz}, streamRadius(renderDistance) + 3);
    }
    // LOD fill (FALCON_LOD_FILL=n, an experiment): the LODs' columns beyond the chunks that are loaded come from the real
    // generator too. Each chunk is generated by the same workers (so a column here is exactly the column the chunk will have
    // when the player walks up to it), only its compact summary is kept, and the chunk is dropped. Asked for after every
    // real chunk, a bounded number a frame, so the ring the player needs always comes first.
    //
    // The fill asks for a whole TILE of chunks at a time (kFillTile x kFillTile), made by one job: a chunk is finished inside a
    // 5 x 5 window of terrain, so asking for them one at a time would make 25 terrains a chunk where a tile makes 2.25 (and
    // 1.56 passes). The window a tile needs is 12 x 12 chunks -- some 10 to 20 MB -- and it belongs to the job: the window of
    // the chunks round the player (which is evicted by distance from the player) cannot hold a disk of r = 48 chunks, which
    // would be 7,200 proto-chunks of 100 MB and more.
    {
        const int fillRadius = lodFillRadius_.load();
        // (At the Low strength no tile reads real columns (LodRenderer::snapshotReal wants the finest cell to be one block), so the
        // fill would generate chunks that nothing keeps: it is off until the strength is Medium or Full, like the summaries.)
        // (a scan walks up to thousands of places: after one that found nothing to do, the next few frames skip it)
        if (lodFillRest_ > 0) --lodFillRest_;
        else if (fillRadius > 0 && lod_ != nullptr && lodSettings_.enabled && lodRealWanted_.load() && !remote_) {
            const int generateRadius = streamRadius(renderDistance);
            // A tile needs a window of its own, so the fill only tiles when the game's model is available; without the feature
            // table a chunk is made on its own, the old way (requestChunk's `forTheLods`).
            const std::shared_ptr<const Features> features = pipelineFeatures_;
            const std::shared_ptr<const worldgen::OverworldGenerator> generator = overworld_;
            const bool tiled = features != nullptr && generator != nullptr;
            int asked = 0, read = 0;
            bool regionRead = false;
            // Whether the fill wants this chunk, and the store's part of it: a region is read whole the first time one of its
            // chunks is asked for, and what it holds goes into the LOD store, so those chunks are not made again.
            const auto wantedFillChunk = [&](const ChunkPos& pos) {
                if (level_.chunk(pos) != nullptr || chunkRequested_.contains(pos)) return false;
                if (lod_->hasRealChunk(pos)) return false;  // its columns are already in the LOD store
                const auto [regionX, regionZ] = world::LodStore::regionOfChunk(pos);
                const long long regionKey = (static_cast<long long>(regionX) << 32) | static_cast<unsigned int>(regionZ);
                if (!lodRegionsRead_.contains(regionKey)) {
                    if (regionRead) return false;  // one region file a frame: it is read and decoded on this thread
                    regionRead = true;
                    lodRegionsRead_.insert(regionKey);
                    bool hadFile = false;
                    for (auto& stored : lodStore_.readRegionOf(pos, hadFile)) {
                        const ChunkPos at = stored->pos;
                        lod_->submitRealChunk(at, std::move(stored));
                        ++lodFillRead_;
                        ++read;
                    }
                }
                return !lod_->hasRealChunk(pos);  // (false: it came with its region)
            };
            for (const Offset& o : offsetsByDistance()) {
                if (o.d2 > fillRadius * fillRadius) break;
                if (o.d2 <= generateRadius * generateRadius) continue;  // those are made for real above
                const ChunkPos pos{pcx + o.dx, pcz + o.dz};
                if (!tiled) {  // (no window: one chunk at a time, as the fill has always done)
                    if (!wantedFillChunk(pos)) continue;
                    lodFill_.insert(pos);
                    requestChunk(pos, static_cast<float>(o.d2) + 1.0e6f, true);
                    ++asked;
                    if (asked >= 48) break;  // (a frame's worth of chunk making; the rest next frame)
                    continue;
                }
                const ChunkPos tile{worldgen::floorDiv(pos.x, kFillTile), worldgen::floorDiv(pos.z, kFillTile)};
                if (lodFillTiles_.contains(tile)) continue;  // its job was handed out already (or is under way)
                if (!wantedFillChunk(pos)) continue;         // (the tile is not worth opening yet: ask for it when it is)
                if (lodFillTileJobs_.load() >= kFillTileJobs) break;  // (the workers have enough of the fill's work for now)
                // The chunks of that tile the fill wants, in the order they will be made (row by row, so the window slides
                // over the tile and each terrain is made once).
                std::vector<ChunkPos> positions;
                for (int tz = 0; tz < kFillTile; ++tz) {
                    for (int tx = 0; tx < kFillTile; ++tx) {
                        const ChunkPos at{tile.x * kFillTile + tx, tile.z * kFillTile + tz};
                        const int ax = at.x - pcx, az = at.z - pcz;
                        if (ax * ax + az * az <= generateRadius * generateRadius) continue;  // made for real, above
                        if (lodFill_.contains(at)) continue;                                 // another tile asked for it
                        if (!wantedFillChunk(at)) continue;
                        positions.push_back(at);
                    }
                }
                if (positions.empty()) continue;  // (not marked: the next frame may want it)
                lodFillTiles_.insert(tile);
                for (const ChunkPos& at : positions) {
                    lodFill_.insert(at);
                    chunkRequested_.insert(at);  // (so the real pass does not ask for it too)
                }
                asked += static_cast<int>(positions.size());
                ++lodFillTileJobs_;
                ++generating_;
                const auto build = build_;
                pool_.submit(static_cast<float>(o.d2) + 1.0e6f, [this, positions = std::move(positions), features, generator, build] {
                    // This tile's own window, thrown away with the job: its terrain and its passes are the tile's alone.
                    ProtoWindow window(*features, *generator);
                    std::vector<std::shared_ptr<Chunk>> made(positions.size());
                    std::unordered_map<ChunkPos, std::size_t, ChunkPosHash> wanted;
                    for (std::size_t i = 0; i < positions.size(); ++i) wanted.emplace(positions[i], i);
                    for (const ChunkPos& at : positions) {
                        // (finish() also hands back the ring around the tile: chunks another tile asks for, made here only
                        // because the passes need their terrain)
                        for (ProtoWindow::Finished& f : window.finish(at)) {
                            const auto slot = wanted.find(f.pos);
                            if (slot != wanted.end()) made[slot->second] = std::move(f.chunk);
                        }
                    }
                    // Finished off outside the lock: the main thread takes it every frame, and used to wait for all of this.
                    std::vector<ChunkResult> results;
                    results.reserve(positions.size());
                    for (std::size_t i = 0; i < positions.size(); ++i) {
                        if (!made[i]) {  // (not finished after all: the main thread lets the fill ask for it again)
                            results.push_back(ChunkResult{positions[i], nullptr, nullptr});
                            continue;
                        }
                        if (build) build(*made[i], positions[i].x, positions[i].z);  // the buildings, as every other chunk
                        if (edits_) edits_->applyTo(positions[i], *made[i]);
                        std::shared_ptr<worldgen::LodChunkSummary> summary;
                        if (lodRealWanted_.load()) {
                            summary = std::make_shared<worldgen::LodChunkSummary>(
                                worldgen::buildLodChunkSummary(*made[i], positions[i], static_cast<std::uint32_t>(++gLodRealVersion)));
                        }
                        results.push_back(ChunkResult{positions[i], std::move(made[i]), std::move(summary)});
                    }
                    {
                        std::lock_guard<std::mutex> lock(resultsMutex_);
                        for (ChunkResult& r : results) chunkResults_.push_back(std::move(r));
                    }
                    --generating_;
                    --lodFillTileJobs_;
                });
            }
            // How fast the fill goes: the chunks are made by the same workers (behind every real chunk), so this is the
            // machine's own rate; the store's share is a file read a chunk. Printed every few seconds and once at the end.
            if (asked == 0 && !regionRead) lodFillRest_ = 15;
            fillAsked += asked;
            fillRead += read;
            const double since = std::chrono::duration<double>(std::chrono::steady_clock::now() - fillLogged).count();
            const bool finished = asked + read == 0 && (fillAsked > 0 || fillRead > 0);
            if ((fillAsked + fillRead > 0) && (since >= 5.0 || finished)) {
                const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - fillStarted).count();
                const long total = fillDone + fillRead;
                const double perChunk = stats_.terrainTime.jobs > 0 ? stats_.terrainTime.milliseconds / static_cast<double>(stats_.terrainTime.jobs) : 0.0;
                const double perDecorate = stats_.decorateTime.jobs > 0 ? stats_.decorateTime.milliseconds / static_cast<double>(stats_.decorateTime.jobs) : 0.0;
                falcon::log::line("lod fill: %ld chunks made and %ld read from the store (%.1f a second, %.1f s; a chunk costs %.1f ms of terrain and %.1f of decoration), %zu out to the workers, out to %d chunks\n",
                                  fillDone, fillRead, elapsed > 0.0 ? static_cast<double>(total) / elapsed : 0.0, elapsed, perChunk, perDecorate, lodFill_.size(), fillRadius);
                if (finished) {  // a round is over: the next one starts when there is work again
                    fillAsked = 0;
                    fillDone = 0;
                    fillRead = 0;
                }
                fillLogged = std::chrono::steady_clock::now();
            }
        }
    }
    // The buildings of the seed in the LODs: the chunks a structure reaches are decorated blank (no terrain generated) and
    // their building surface is kept as a partial summary; the columns it does not touch stay predicted. A handful a
    // frame, nearest first, behind the chunks the player needs and ahead of the terrain fill.
    if (lod_ != nullptr && lodSettings_.enabled && lodRealWanted_.load() && !remote_ && structures_ != nullptr && lodSettings_.detail != kLodDetailLow) {
        const int scanRadius = std::min(lodSettings_.radiusChunks, 384);
        if (lodStructureRadius_ != scanRadius || std::abs(pcx - lodStructureCenterX_) > 32 || std::abs(pcz - lodStructureCenterZ_) > 32) {
            lodStructureQueue_ = structures_->lodChunks(pcx, pcz, scanRadius, 24, 768);
            if (std::getenv("FALCON_STRUCTURE_LOG") != nullptr) falcon::log::line("lod structures: %zu chunks within %d chunks of (%d, %d)\n", lodStructureQueue_.size(), scanRadius, pcx, pcz);
            lodStructureNext_ = 0;
            lodStructureCenterX_ = pcx;
            lodStructureCenterZ_ = pcz;
            lodStructureRadius_ = scanRadius;
        }
        int askedStructures = 0;
        bool regionRead = false;
        while (lodStructureNext_ < lodStructureQueue_.size() && askedStructures < 8) {
            const ChunkPos pos = lodStructureQueue_[lodStructureNext_++];
            if (lodStructureAsked_.contains(pos) || level_.chunk(pos) != nullptr) continue;
            if (chunkRequested_.contains(pos) || lodFill_.contains(pos)) continue;
            if (lod_->hasRealChunk(pos)) { lodStructureAsked_.insert(pos); continue; }
            const auto [regionX, regionZ] = world::LodStore::regionOfChunk(pos);
            const long long regionKey = (static_cast<long long>(regionX) << 32) | static_cast<unsigned int>(regionZ);
            if (!lodRegionsRead_.contains(regionKey)) {
                if (regionRead) { --lodStructureNext_; break; }  // one region file a frame
                regionRead = true;
                lodRegionsRead_.insert(regionKey);
                bool hadFile = false;
                for (auto& stored : lodStore_.readRegionOf(pos, hadFile)) {
                    const ChunkPos at = stored->pos;
                    lod_->submitRealChunk(at, std::move(stored));
                    ++lodFillRead_;
                }
                if (lod_->hasRealChunk(pos)) { lodStructureAsked_.insert(pos); continue; }
            }
            lodStructureAsked_.insert(pos);
            ++generating_;
            ++askedStructures;
            const Structures* structures = structures_;
            pool_.submitAt(pos.x, pos.z, pcx, pcz, 5.0e5f, [this, pos, structures] {
                Chunk blank;
                if (structures != nullptr) structures->decorateLod(blank, pos.x, pos.z);
                auto summary = std::make_shared<worldgen::LodChunkSummary>(worldgen::buildLodChunkSummary(blank, pos, static_cast<std::uint32_t>(++gLodRealVersion)));
                bool any = false;
                for (const worldgen::LodRealColumn& column : summary->columns) {
                    if (column.topBlock != 0) {
                        any = true;
                        break;
                    }
                }
                ChunkResult result{pos, nullptr, nullptr};
                if (any) {
                    if (std::getenv("FALCON_STRUCTURE_LOG") != nullptr) {
                        int columns = 0;
                        for (const worldgen::LodRealColumn& column : summary->columns) columns += column.topBlock != 0 ? 1 : 0;
                        falcon::log::line("lod structure chunk %d %d: %d columns\n", pos.x, pos.z, columns);
                    }
                    result.summary = std::move(summary);
                }
                {
                    std::lock_guard<std::mutex> lock(resultsMutex_);
                    chunkResults_.push_back(std::move(result));
                }
                --generating_;
            });
        }
    }
    // The LOD folder: what the fill has made goes to disk, one region a frame at most and on this thread, so a region is
    // never written by two jobs at once (a region file is rewritten whole, so the last writer would win). A region holds
    // 256 chunks; the fill touches one every few seconds, so this costs a few milliseconds now and then.
    // A region is rewritten whole (and read back at the next chunk that falls in it), so not every frame: the changes of two seconds go out together.
    if (lodStore_.pendingRegions() > 0 && std::chrono::steady_clock::now() - lodRegionWritten_ >= std::chrono::seconds(2)) {
        lodRegionWritten_ = std::chrono::steady_clock::now();
        if (auto region = lodStore_.takeRegion()) world::LodStore::writeRegionFile(*region);
    }
    if (statTick_ % 90 == 0) arenaMaybeShrink();  // (every second or two: after a lower render distance the buffer gets smaller)

    // Finished meshes go to the GPU, a few per frame.
    const auto start = std::chrono::steady_clock::now();
    int uploads = 0;
    for (;;) {
        MeshResult result;
        {
            std::lock_guard<std::mutex> lock(resultsMutex_);
            if (meshResults_.empty()) break;
            result = std::move(meshResults_.front());
            meshResults_.pop_front();
        }
        uploadMesh(std::move(result));
        ++uploads;
        if (std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() >= uploadBudgetMs) break;
    }

    stats_.chunksLoaded = static_cast<int>(level_.chunks().size());
    stats_.sectionsLoaded = static_cast<int>(sections_.size());
    stats_.quadsTotal = quadsTotal_;
    stats_.meshBytes = meshBytes_;
    if (statTick_++ % 20 == 0) {
        stats_.levelBytes = level_.memoryBytes();  // walks every chunk: not every frame
        stats_.cachedChunks = chunkCache_.count();
        stats_.cacheBytes = chunkCache_.packedBytes();
    }
    stats_.textureBytes = models_.gpuBytes();
    stats_.jobsWaiting = static_cast<int>(pool_.waiting());
    stats_.jobsInFlight = generating_.load() + meshing_.load() + lighting_.load();
    collectPipelineStats();  // (the pipeline does its own terrain and passes: its counters are the stage timers')
    const auto stage = [this](Stage s) { return RenderStats::StageTime{static_cast<double>(stageNanos_[s].load()) / 1.0e6, stageJobs_[s].load()}; };
    stats_.terrainTime = stage(kStageTerrain);
    stats_.decorateTime = stage(kStageDecorate);
    stats_.lightTime = stage(kStageLight);
    stats_.meshTime = stage(kStageMesh);
    stats_.packTime = stage(kStagePack);
    stats_.uploadsThisFrame = uploads;
}

void WorldRenderer::receiveChunk(ChunkPos pos, std::shared_ptr<Chunk> chunk) {
    std::lock_guard<std::mutex> lock(remoteMutex_);
    remoteChunks_.emplace_back(pos, std::move(chunk));
}

void WorldRenderer::receiveLight(ChunkPos pos, const ChunkLightPatch& patch) {
    std::lock_guard<std::mutex> lock(remoteMutex_);
    remoteLights_.emplace_back(pos, patch);
}

// The server sent the light of a few sections of a chunk again: put them in its light and mesh the sections that changed, as a light job would.
void WorldRenderer::applyServerLight(ChunkPos pos, const ChunkLightPatch& patch) {
    Chunk* chunk = level_.chunk(pos);
    if (chunk == nullptr) return;
    auto light = chunk->light ? std::make_shared<ChunkLight>(*chunk->light) : std::make_shared<ChunkLight>();
    patch.applyTo(*light);
    lightRequested_.erase(pos);
    applyLight(LightResult{pos, ++lightStamps_[pos], std::move(light)});
}

void WorldRenderer::enterDimension(DimensionWorld world) {
    pool_.clear();
    pool_.waitIdle();
    {  // what the workers made for the old dimension is no use now
        std::lock_guard<std::mutex> lock(resultsMutex_);
        chunkResults_.clear();
        lightResults_.clear();
        meshResults_.clear();
    }
    std::vector<ChunkPos> loaded;
    loaded.reserve(level_.chunks().size());
    for (const auto& entry : level_.chunks()) loaded.push_back(entry.first);
    for (const ChunkPos pos : loaded) {
        dropSections(pos);
        level_.removeChunk(pos);
    }
    chunkRequested_.clear();
    // The fill's tiles go with the jobs that were making them (cleared above), so their counter must not keep the next
    // dimension's fill from starting.
    lodFillTiles_.clear();
    lodFillTileJobs_ = 0;
    structures_ = world.structures;
    lodStructureQueue_.clear();
    lodStructureNext_ = 0;
    lodStructureAsked_.clear();
    lodStructureCenterX_ = lodStructureCenterZ_ = 1 << 30;
    lodStructureRadius_ = -1;
    lightRequested_.clear();
    lightStamps_.clear();
    editStamps_.clear();
    meshRequested_.clear();
    meshPending_.clear();
    meshGen_.clear();
    chunkCache_.clear();
    batchTouched_.clear();
    batchLight_.clear();
    batchDepth_ = 0;
    generating_ = 0;
    meshing_ = 0;
    lighting_ = 0;
    overworld_ = std::move(world.generator);
    decorator_ = std::move(world.decorator);
    decorate_ = std::move(world.decorate);
    pipelineFeatures_ = std::move(world.features);
    build_ = std::move(world.build);
    structures_ = world.structures;
    resetPipeline();  // (this dimension's proto-chunks; the workers were stopped above)
    edits_ = std::move(world.edits);
    skylight_ = world.skylight;
    lodsAllowed_ = world.lods;
    dimension_ = world.dimension;
    realSummaries_.clear();
    realDirty_.clear();
    lodRealWanted_ = false;
    lod_.reset();  // (another dimension's generator, ground and LOD store: the tiles are made again)
    if (!lodRoot_.empty() && lodsAllowed_) {
        lodStore_.close();
        const std::filesystem::path dir = lodRoot_ / (dimension_ == 1 ? "nether" : dimension_ == 2 ? "end" : "");
        std::string lodError;
        if (!lodStore_.open(dir, lodWritable_, lodError)) falcon::log::line("lod store: %s\n", lodError.c_str());
    }
    if (!lodsAllowed_) lodSettings_.enabled = false;
    lastChunkX_ = 1 << 30;  // (the next update() loads round the player again)
    lastChunkZ_ = 1 << 30;
}

void WorldRenderer::forgetAllChunks() {
    std::lock_guard<std::mutex> lock(remoteMutex_);
    remoteChunks_.emplace_back(ChunkPos{0, 0}, nullptr);  // (a chunk that is not there: everything before it goes)
}

void WorldRenderer::forgetChunk(ChunkPos pos) {
    std::lock_guard<std::mutex> lock(remoteMutex_);
    remoteForgets_.push_back(pos);
}

float WorldRenderer::loadProgress(int radius) const {
    const int pcx = playerChunkX_.load();
    const int pcz = playerChunkZ_.load();
    int total = 0;
    int ready = 0;
    for (const Offset& o : offsetsByDistance()) {
        if (o.d2 > radius * radius) break;
        ++total;
        const ChunkPos pos{pcx + o.dx, pcz + o.dz};
        if (level_.chunk(pos) != nullptr && neighborsLit(pos)) ++ready;
    }
    if (total == 0) return 1.0f;
    // Readiness is only about the spawn area (`radius`), not the whole render distance: the rest streams in after the player
    // spawns, as it does in the game. (Before, waiting for every chunk out to the render distance to finish stuck high render
    // distances near 90% for a long time.)
    return static_cast<float>(ready) / static_cast<float>(total);
}

ChunkLoadState WorldRenderer::chunkLoadState(ChunkPos pos) const {
    const Chunk* chunk = level_.chunk(pos);
    if (chunk == nullptr) return chunkRequested_.contains(pos) ? ChunkLoadState::Queued : ChunkLoadState::None;
    if (!chunk->light) return ChunkLoadState::Generated;
    return neighborsLit(pos) ? ChunkLoadState::Ready : ChunkLoadState::Lit;
}

bool WorldRenderer::sectionReady(int x, int y, int z) const {
    const ChunkPos pos{chunkOf(x), chunkOf(z)};
    const Chunk* chunk = level_.chunk(pos);
    if (chunk == nullptr) return false;
    const int sy = std::clamp((y - kMinY) >> 4, 0, kSectionCount - 1);
    if (!chunk->sections[static_cast<std::size_t>(sy)]) return true;  // air: nothing to draw
    const SectionKey key{pos.x, pos.z, sy};
    return meshRequested_.contains(key) && !meshPending_.contains(key);
}

// Whether every section of the chunk that has anything in it has its mesh (even an empty one) in: what sectionReady asks, for the whole column.
bool WorldRenderer::chunkMeshed(ChunkPos pos) const {
    const Chunk* chunk = level_.chunk(pos);
    if (chunk == nullptr) return false;
    for (int sy = 0; sy < kSectionCount; ++sy) {
        if (!chunk->sections[static_cast<std::size_t>(sy)]) continue;  // air
        const SectionKey key{pos.x, pos.z, sy};
        if (sections_.contains(key)) continue;  // (a section that is being made again, for a neighbour or for the leaf detail, is still drawn from its old mesh: the LODs must not come back under it)
        if (!meshRequested_.contains(key) || meshPending_.contains(key)) return false;
    }
    return true;
}

int WorldRenderer::chunkCircleReady(int radius) {
    const int pcx = playerChunkX_.load(), pcz = playerChunkZ_.load();
    if (pcx == readyCx_ && pcz == readyCz_ && radius == readyFor_ && ++readyAge_ < 6) return readyRadius2_;  // (a few frames old at most)
    readyCx_ = pcx;
    readyCz_ = pcz;
    readyFor_ = radius;
    readyAge_ = 0;
    int firstMissing = radius * radius + 1;  // nothing missing: the whole circle
    for (const Offset& o : offsetsByDistance()) {
        if (o.d2 > radius * radius) break;
        if (!chunkMeshed(ChunkPos{pcx + o.dx, pcz + o.dz})) {
            firstMissing = o.d2;
            break;
        }
    }
    readyRadius2_ = firstMissing - 1;
    return readyRadius2_;
}

bool WorldRenderer::isChunkRendered(int chunkX, int chunkZ) const {
    const int pcx = playerChunkX_.load();
    const int pcz = playerChunkZ_.load();
    const int r = wantedRadius_.load();
    if (r <= 0) return level_.chunk(ChunkPos{chunkX, chunkZ}) != nullptr;
    const int dx = chunkX - pcx;
    const int dz = chunkZ - pcz;
    if (dx * dx + dz * dz > r * r && !inZoom(ChunkPos{chunkX, chunkZ}, false)) return false;  // (the chunks a zoom looks at count as drawn)
    return level_.chunk(ChunkPos{chunkX, chunkZ}) != nullptr;
}

// ---- the zoom cone ----------------------------------------------------------------------------------------------------------------------------------------------

void WorldRenderer::setZoom(double x, double z, float dirX, float dirZ, float halfAngleDegrees, int reachChunks) {
    zoomRequest_.x = x;
    zoomRequest_.z = z;
    const float length = std::sqrt(dirX * dirX + dirZ * dirZ);
    zoomRequest_.dirX = length > 1.0e-4f ? dirX / length : 0.0f;
    zoomRequest_.dirZ = length > 1.0e-4f ? dirZ / length : 1.0f;
    zoomRequest_.halfAngle = halfAngleDegrees;
    zoomRequest_.reach = reachChunks;
}

bool WorldRenderer::inZoom(ChunkPos pos, bool generate) const {
    std::shared_ptr<const ChunkSet> set;
    {
        std::lock_guard<std::mutex> lock(zoomMutex_);
        set = generate ? zoomGenerate_ : zoomWanted_;
    }
    return set != nullptr && set->count(pos) != 0;
}

// Makes the sets of the cone again when what it is made from changed (the chunk the player is in, where the camera looks to 3 degrees, how far and how wide): the chunks beyond the
// render distance whose middle lies inside the cone (a chunk's own half-width, 11 blocks, is added to the angle), and a ring of two round them. At most 2000 chunks.
bool WorldRenderer::refreshZoom(int pcx, int pcz, int renderDistance) {
    const ZoomCone& c = zoomRequest_;
    const bool active = c.reach > renderDistance + 1;
    const int angle = static_cast<int>(std::lround(std::atan2(static_cast<double>(c.dirZ), static_cast<double>(c.dirX)) * 57.29577951308232 / 3.0));
    const std::array<int, 6> key = {active ? 1 : 0, pcx, pcz, active ? angle : 0, active ? c.reach : 0, active ? static_cast<int>(std::lround(c.halfAngle)) : 0};
    if (key == zoomKey_) return false;
    const bool wasActive = zoomKey_[0] == 1;
    zoomKey_ = key;
    zoomReach_ = active ? c.reach : 0;
    auto wanted = std::make_shared<ChunkSet>();
    auto generate = std::make_shared<ChunkSet>();
    zoomOrder_.clear();
    if (active) {
        const double halfAngle = c.halfAngle;
        const int r2 = renderDistance * renderDistance;
        const int reach = c.reach;
        for (int dz = -reach; dz <= reach && wanted->size() < 2000; ++dz) {
            for (int dx = -reach; dx <= reach && wanted->size() < 2000; ++dx) {
                if (dx * dx + dz * dz <= r2 || dx * dx + dz * dz > (reach + 1) * (reach + 1)) continue;
                const double ox = (pcx + dx) * 16.0 + 8.0 - c.x, oz = (pcz + dz) * 16.0 + 8.0 - c.z;
                const double distance = std::sqrt(ox * ox + oz * oz);
                if (distance < 1.0) continue;
                const double cosine = std::clamp((ox * c.dirX + oz * c.dirZ) / distance, -1.0, 1.0);
                const double degrees = std::acos(cosine) * 57.29577951308232;
                const double margin = std::atan2(11.5, distance) * 57.29577951308232;
                if (degrees <= halfAngle + margin) wanted->insert(ChunkPos{pcx + dx, pcz + dz});
            }
        }
        for (const ChunkPos& p : *wanted) {
            for (int rz = -2; rz <= 2; ++rz) {
                for (int rx = -2; rx <= 2; ++rx) generate->insert(ChunkPos{p.x + rx, p.z + rz});
            }
        }
        zoomOrder_.reserve(generate->size());
        for (const ChunkPos& p : *generate) {
            const int dx = p.x - pcx, dz = p.z - pcz;
            if (dx * dx + dz * dz > (renderDistance + 3) * (renderDistance + 3)) zoomOrder_.emplace_back(p, dx * dx + dz * dz);
        }
        std::sort(zoomOrder_.begin(), zoomOrder_.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
    }
    const std::size_t wantedCount = wanted->size();
    {
        std::lock_guard<std::mutex> lock(zoomMutex_);
        zoomWanted_ = std::move(wanted);
        zoomGenerate_ = std::move(generate);
    }
    if (active != wasActive) {
        if (active) falcon::log::info("zoom", "a zoom is up: a cone of %zu chunks beyond the render distance (reach %d chunks, %.0f degrees either side), %zu chunks to make", wantedCount, c.reach, static_cast<double>(c.halfAngle), zoomOrder_.size());
        else falcon::log::info("zoom", "the zoom is down: its chunks go to the cache");
    }
    return true;
}

bool WorldRenderer::isBlockInRenderedChunk(int x, int z) const {
    return isChunkRendered(chunkOf(x), chunkOf(z));
}

bool WorldRenderer::isChunkVisible(int chunkX, int chunkZ) const {
    if (!isChunkRendered(chunkX, chunkZ)) return false;
    if (!visibleChunksValid_) {
        visibleChunkGrid_.clear();
        visibleChunkW_ = visibleChunkH_ = 0;
        if (!visible_.empty()) {
            int minX = visible_.front().chunkX, maxX = minX, minZ = visible_.front().chunkZ, maxZ = minZ;
            for (const VisibleSection& v : visible_) {
                if (v.chunkX < minX) minX = v.chunkX;
                if (v.chunkX > maxX) maxX = v.chunkX;
                if (v.chunkZ < minZ) minZ = v.chunkZ;
                if (v.chunkZ > maxZ) maxZ = v.chunkZ;
            }
            visibleChunkMinX_ = minX;
            visibleChunkMinZ_ = minZ;
            visibleChunkW_ = maxX - minX + 1;
            visibleChunkH_ = maxZ - minZ + 1;
            visibleChunkGrid_.assign(static_cast<std::size_t>(visibleChunkW_) * static_cast<std::size_t>(visibleChunkH_), 0);
            for (const VisibleSection& v : visible_) {
                visibleChunkGrid_[static_cast<std::size_t>((v.chunkZ - minZ) * visibleChunkW_ + (v.chunkX - minX))] = 1;
            }
        }
        visibleChunksValid_ = true;
    }
    if (chunkX >= visibleChunkMinX_ && chunkX < visibleChunkMinX_ + visibleChunkW_ && chunkZ >= visibleChunkMinZ_ && chunkZ < visibleChunkMinZ_ + visibleChunkH_ &&
        visibleChunkGrid_[static_cast<std::size_t>((chunkZ - visibleChunkMinZ_) * visibleChunkW_ + (chunkX - visibleChunkMinX_))] != 0) {
        return true;
    }
    const float ox = static_cast<float>(chunkX * 16 - lastCameraPos_[0]);
    const float oz = static_cast<float>(chunkZ * 16 - lastCameraPos_[2]);
    return lastFrustum_.mayContain({ox, static_cast<float>(kMinY - lastCameraPos_[1]), oz},
                                   {ox + 16.0f, static_cast<float>(kMaxY - lastCameraPos_[1]), oz + 16.0f});
}

}  // namespace falcon

