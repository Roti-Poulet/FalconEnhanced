#include "falcon/render/lod_renderer.hpp"

#include "falcon/util/log.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <thread>
#include <unordered_set>

namespace falcon {
namespace {

// The shaders: a tile's vertices carry their place in the tile (x and z in cells, y in blocks), the picture of the face (a layer of the block texture array) and its tint, with the
// shade of the face already in it. The picture is laid on the face once a block (the coordinates are in blocks, and the array repeats), the way Distant Horizons and Voxy draw their
// distant blocks, and lit with the sky light of the world's own light map, so it follows the time of day. Fog is the world's, so LODs and chunks melt into the same haze.
// (The Vulkan twins are src/vulkan/shaders/lod.vert and lod.frag.)
constexpr char kVertexShader[] = R"(// vk: lod.vert
#version 330 core
layout(location = 0) in vec4 aPos;     // x and z in cells, y in blocks, inside the tile; w: the layer of the picture
layout(location = 1) in vec4 aColor;   // rgb: the tint with the shade of the face in it; a: the face (0 top, 1 north, 2 south, 3 west, 4 east), from bit 3 which corner of its quad this is (two bits), and bit 5: the picture is read at its smallest size
uniform mat4 uViewProj;
uniform vec3 uOffset;                  // where the tile's corner is, relative to the camera
uniform float uCell;                   // the width of a cell, in blocks
uniform float uTileFade;               // 1: solid; below 1: this tile (or its coarser underlay) is fading in
out vec3 vColor;
out float vDist;
out vec2 vUv;
flat out float vLayer;
flat out float vFlat;
out vec2 vXZ;
out vec3 vPos;
flat out float vFace;
void main() {
    vec3 block = vec3(aPos.x * uCell, aPos.y, aPos.z * uCell);  // in blocks from the tile's corner, which is a whole number of blocks: a picture lines up from tile to tile
    vec3 p = block + uOffset;
    float dist = length(p);
    int bits = int(aColor.a * 255.0 + 0.5);
    int face = bits & 7;
    int corner = (bits >> 3) & 3;
    vFlat = float((bits >> 5) & 1);
    vXZ = p.xz;
    // Sub-pixel quad growth to seal T-junction cracks without inflating or deforming distant mountains:
    float grow = min(0.04, 0.005 + 0.00002 * dist);
    float alongX = corner >= 2 ? 1.0 : -1.0;                    // the corners run (low, low), (low, high), (high, high), (high, low) along the quad's two axes
    float alongZ = (corner == 1 || corner == 2) ? 1.0 : -1.0;
    float down = (corner == 0 || corner == 3) ? -1.0 : 0.0;     // a wall also grows down (never up, so it does not rise over the top it holds)
    vec3 grown = vec3(0.0);
    if (face == 0) grown = vec3(alongX, 0.0, alongZ) * grow;
    else if (face < 3) grown = vec3(alongX * grow, down * grow, 0.0);
    else grown = vec3(0.0, down * grow, alongX * grow);
    gl_Position = uViewProj * vec4(p + grown, 1.0);
    // Smooth ambient occlusion: the base of a cliff/wall (corners 0 and 3) is shaded compared to the top:
    int aoBits = (bits >> 6) & 3;
    float ao = 0.56 + 0.14666667 * float(aoBits);  // per-vertex voxel ambient occlusion (0 darkest .. 3 open)
    float wallAo = (face != 0 && (corner == 0 || corner == 3)) ? 0.9 : 1.0;
    vColor = aColor.rgb * ao * wallAo;
    vFace = float(face);
    vDist = dist;
    vPos = p;
    // A top is laid out along x and z; the sides of north and south along x and up, those of west and east along z and up (v runs down the picture).
    vUv = face == 0 ? block.xz : (face < 3 ? vec2(block.x, -block.y) : vec2(block.z, -block.y));
    vLayer = aPos.w;
}
)";

constexpr char kFragmentShader[] = R"(// vk: lod.frag
#version 330 core
in vec3 vColor;
in float vDist;
in vec2 vUv;
flat in float vLayer;
flat in float vFlat;
in vec2 vXZ;
in vec3 vPos;
flat in float vFace;
uniform vec2 uHoleOrigin;              // the corner of the chunk the player is in, relative to the camera
uniform float uHoleRadius2;            // the chunks drawn as chunks: those whose distance (in chunks) from that one is at most this, squared; -1: none
uniform sampler2DArray uTex;           // the block pictures, mip-mapped: far away a block is its average colour
uniform sampler2D uLightmap;           // the world's light map: sky light across, block light down
uniform vec3 uFogColor;
uniform vec2 uFogRange;                // the world's fog: start, end (distance from the camera)
uniform vec2 uEnvFog;                  // the fog of the medium the eyes are in (water); far away when there is none
uniform float uCell;                   // the width of a cell in blocks (the same value the vertex shader has): the grain below is one cell at a time
uniform float uTileFade;
out vec4 frag;
void main() {
    // The chunks are drawn where the LODs are not (see LodRenderer::render): a cell inside the circle of chunks is not drawn, except the sea, which stays there as dark as the sea floor under
    // the chunks' own water: the chunks' water is see-through, and at the edge of the circle the eye looks through it past the last chunk, where nothing else would be behind it.
    vec2 inChunk = (vXZ - uHoleOrigin) * (1.0 / 16.0);
    vec2 chunk = floor(inChunk);
    bool underChunks = dot(chunk, chunk) <= uHoleRadius2;
    bool atTheEdge = false;
    if (underChunks) {
        // Where the circle ends, a pixel or two of the LOD stays under the edge of the chunks: the LOD's cut and the chunks' edge are rasterized separately, and a pixel that neither had showed
        // as a dotted line (flickering as the camera moves). The chunks are drawn over it.
        vec2 edge = (inChunk - chunk) * 16.0;
        float margin = 1.5 * max(fwidth(vXZ.x), fwidth(vXZ.y));
        if ((edge.x < margin && dot(chunk - vec2(1.0, 0.0), chunk - vec2(1.0, 0.0)) > uHoleRadius2) || (edge.x > 16.0 - margin && dot(chunk + vec2(1.0, 0.0), chunk + vec2(1.0, 0.0)) > uHoleRadius2) ||
            (edge.y < margin && dot(chunk - vec2(0.0, 1.0), chunk - vec2(0.0, 1.0)) > uHoleRadius2) || (edge.y > 16.0 - margin && dot(chunk + vec2(0.0, 1.0), chunk + vec2(0.0, 1.0)) > uHoleRadius2)) {
            underChunks = false;
            atTheEdge = true;
        }
    }
    if (underChunks && vFlat < 0.5) discard;
    // Distant water is a colour field, not a tiled normal/detail texture. Sampling a mip level here leaves the
    // texture's frame/grid pattern visible on drivers that clamp the requested LOD, producing long bands across oceans.
    // Keep the biome tint from the vertex while using a stable water base colour for every cell.
    vec4 t = vFlat > 0.5 ? vec4(0.075, 0.29, 0.64, 1.0) : texture(uTex, vec3(vUv, vLayer), -0.5);
    if (t.a < 0.1 && vFlat < 0.5) discard;  // clean leaf cutout holes; no dark fringe noise
    vec3 rgb = t.rgb;
    vec3 light = texture(uLightmap, vec2(1.0, 0.0) * (15.0 / 16.0) + vec2(0.5 / 16.0)).rgb;  // sky light 15, block light 0
    // Distant Horizons style haze: none at all through the near and the middle distance, where the cells are still sharp enough to be looked at, and then a smooth
    // fade over the last part of the range into the sky's own colour, so the horizon dissolves instead of the whole field wearing a milky veil.
    float d = max(0.0, vDist - uFogRange.x);
    float span = max(1.0, uFogRange.y - uFogRange.x);
    float fogNorm = clamp(d / span, 0.0, 1.0);
    float farOnly = clamp((fogNorm - 0.58) / 0.42, 0.0, 1.0);
    float fog = farOnly * farOnly;
    float env = clamp((vDist - uEnvFog.x) / max(1.0, uEnvFog.y - uEnvFog.x), 0.0, 1.0);
    fog = max(fog, env);
    // Relief normal from screen-space derivatives, oriented toward the camera (both sides of a wall can be seen).
    vec3 n = normalize(cross(dFdx(vPos), dFdy(vPos)));
    vec3 viewDir = normalize(-vPos);
    if (dot(n, viewDir) < 0.0) n = -n;
    // Directional sunlight per voxel face (fixed normal, so north and south walls never swap when the camera passes them),
    // with a little texture relief from the derivative normal.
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
        // Water-keyed fresnel and a subtle sun glint.
        float fresnel = pow(clamp(vDist / max(100.0, uFogRange.y), 0.0, 1.0), 3.0) * 0.35;
        fresnel = mix(fresnel, pow(1.0 - max(dot(n, viewDir), 0.0), 3.0) * 0.35, 0.5);
        col = mix(col, uFogColor, fresnel);
        col += vec3(0.12) * pow(max(dot(n, halfDir), 0.0), 48.0);
    } else {
        col += vec3(0.035) * pow(max(dot(n, halfDir), 0.0), 32.0);
    }
    vec3 lit = col * light;
    if (underChunks) lit = vec3(0.065);
    else if (vFlat > 0.5) {
        // The sea under the chunks is dark (the chunk water lets the floor show through it). Outside the chunks,
        // ease that dark tone into the LOD sea over a one-and-a-half-chunk ring instead of a hard stripe.
        float seaMix = 1.0;
        if (!atTheEdge && uHoleRadius2 >= 0.0) {
            float radius = sqrt(max(uHoleRadius2, 0.0));
            seaMix = clamp((length(chunk + vec2(0.5)) - radius) / 1.5, 0.0, 1.0);
        } else if (atTheEdge) {
            seaMix = 0.5;
        }
        lit = mix(vec3(0.065), lit, seaMix);
    }
    frag = vec4(mix(lit, uFogColor, fog), uTileFade);
}
)";

constexpr int kCells = LodRenderer::kCells;
constexpr int kSea = worldgen::LodSurface::kSeaLevel;

// A tile being made: its grid, filled a band of rows at a time by as many jobs as there are threads (LodRenderer::request). The last band to finish meshes it, so a
// tile of the finest cells - about a tenth of a second of noise and density - is made in a tenth of that time on eight cores, which is what makes the horizon fill in
// almost at once. The bands share nothing but the grid (each writes its own rows) and the counter, so there is no lock in the work.
struct TileBuild {
    int level = 0, tx = 0, tz = 0;
    int epoch = 0;
    int cell = 0;
    int originX = 0, originZ = 0;
    double size = 0.0, askedFrom = 0.0, centreX = 0.0, centreZ = 0.0;
    float priority = 0.0f;
    worldgen::LodGrid grid;
    std::atomic<int> bandsLeft{0};
    // The hybrid real data: the chunk summaries the tile can touch (its own chunk span plus a one-cell ring) and the
    // versions they were when it was asked for.
    bool hybrid = false;
    bool fullReal = false;  // every chunk the tile can touch has a summary: the predicted sample is not needed at all
    int baseChunkX = 0, baseChunkZ = 0, realSide = 0;
    std::uint64_t realStamp = 0;
    std::uint64_t realVersion = 0;  // the version of the summary store when it was asked for (see LodRenderer::realVersion_)
    int realColumns = 0, totalColumns = 0;  // diagnostics: how much of the finished grid came from real summaries
    std::vector<worldgen::LodSummaryPtr> real;
};
// The most quads a tile can hold: a top for every cell and, on each of its four sides, a wall of as many bands as the ground has layers (see wallBands).
constexpr std::uint32_t kMaxQuads = kCells * kCells * LodRenderer::kMaxQuadsPerCell;

// The one index list every tile shares: quad n is vertices 4n..4n+3, drawn as two triangles.
std::vector<std::uint32_t> makeIndices() {
    std::vector<std::uint32_t> out;
    out.reserve(static_cast<std::size_t>(kMaxQuads) * 6);
    for (std::uint32_t q = 0; q < kMaxQuads; ++q) {
        for (const std::uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) out.push_back(q * 4 + i);
    }
    return out;
}

using Colour = std::array<std::uint8_t, 3>;
constexpr Colour kWhite{255, 255, 255};

// A band of the side of a cliff: from y = low to y = high, one picture, one tint.
struct Band {
    int low, high;
    std::uint16_t layer;
    Colour tint;
};

// The picture of the top of a column: the leaves of its trees, the sea, or what the ground is made of. A real column
// carries the layer of the block that is really there (set by WorldRenderer from BlockModels), which wins.
std::uint16_t topLayer(const worldgen::LodColumn& c, const LodTextures& t) {
    using worldgen::LodGround;
    if (c.topLayer != 0) return c.topLayer;
    if (c.lava) return t.lava;
    if (c.water) return c.ice ? t.ice : t.water;
    if (c.tree > 0) return t.leaves[std::min<std::size_t>(c.tree, t.leaves.size() - 1)];
    switch (c.ground) {
        case LodGround::Grass: return t.grassTop;
        case LodGround::Sand: return t.sand;
        case LodGround::Terracotta: return t.terracotta;
        case LodGround::Snow: return t.snow;
        case LodGround::Stone: return t.stone;
        case LodGround::Mycelium: return t.mycelium;
        case LodGround::Gravel: return t.gravel;
        case LodGround::Netherrack: return t.netherrack;
        case LodGround::SoulSand: return t.soulSand;
        case LodGround::Basalt: return t.basalt;
        case LodGround::CrimsonNylium: return t.crimsonNylium;
        case LodGround::WarpedNylium: return t.warpedNylium;
        case LodGround::EndStone: return t.endStone;
        case LodGround::Water: return t.sand;
    }
    return t.stone;
}

// The bands of the wall of column `c` between `low` and `high` (a wall is made by the higher of two columns; `low` is the top of the lower one), the highest first, each with the
// picture of the block it is: the leaves of a tree on top (they stand over the ground), the topmost block of the ground, the earth under it, then stone, and deepslate under y 4
// (the game mixes the two between y 8 and 0). At most kMaxBands.
constexpr int kMaxBands = LodRenderer::kMaxBands;
int wallBands(const worldgen::LodColumn& c, int low, int high, const LodTextures& t, std::array<Band, kMaxBands>& out, bool useBands) {
    using worldgen::LodGround;
    int n = 0;
    const auto add = [&](int from, int to, std::uint16_t layer, const Colour& tint) {  // the part of [to, from] inside the wall
        const int hi = std::min(from, high), lo = std::max(to, low);
        if (hi <= lo || n >= kMaxBands) return;
        if (n > 0) {
            Band& last = out[static_cast<std::size_t>(n - 1)];
            if (last.layer == layer && last.tint == tint && last.low == hi) {  // the same block as the band above: one band
                last.low = lo;
                return;
            }
        }
        out[static_cast<std::size_t>(n++)] = {lo, hi, layer, tint};
    };
    // A real column carries its own material profile (worldgen/lod_real.hpp): the runs the chunk really has are the
    // wall the chunk would show, holes and all (a run with no picture is a gap of air, and no quad is made across it),
    // and only what lies below the sample falls back to stone and deepslate. A predicted column has no blocks to show
    // and keeps the family layering below.
    if (useBands && c.bandCount > 0) {
        int y = high;
        for (int i = 0; i < c.bandCount && y > low && n < kMaxBands; ++i) {
            const worldgen::LodBand& band = c.bands[static_cast<std::size_t>(i)];
            if (band.thickness == 0) continue;
            const int to = band.thickness >= 255 ? low : y - static_cast<int>(band.thickness);
            if (band.layer != 0) add(y, to, band.layer, Colour{band.r, band.g, band.b});
            y = std::max(to, low);
        }
        if (y > low) {  // below the sample: stone, and deepslate under y 4 (the game mixes the two between y 8 and 0)
            if (y > 4) {
                add(y, 4, t.stone, kWhite);
                y = 4;
            }
            add(y, low, t.deepslate, kWhite);
        }
        return n;
    }
    const Colour top{c.r, c.g, c.b};
    if (c.water) {  // a sea has no layers to show
        add(high, low, c.real && c.sideLayer != 0 ? c.sideLayer : (c.lava ? t.lava : (c.ice ? t.ice : t.water)), top);
        return n;
    }
    const int ground = c.height - c.canopy;
    if (c.canopy > 0)
        add(c.height, ground, c.real && c.sideLayer != 0 ? c.sideLayer : t.leaves[std::min<std::size_t>(c.tree, t.leaves.size() - 1)], top);
    // The topmost block, and the layers under it (thickness in blocks): earth, sand over sandstone, and so on.
    struct Layer {
        int thickness;
        std::uint16_t layer;
    };
    std::uint16_t strip = t.stone;
    std::array<Layer, 2> layers{};
    int layerCount = 0;
    switch (c.ground) {
        case LodGround::Grass: strip = t.grassSide, layers[0] = {3, t.dirt}, layerCount = 1; break;
        case LodGround::Mycelium: strip = t.myceliumSide, layers[0] = {3, t.dirt}, layerCount = 1; break;
        case LodGround::Sand: strip = t.sand, layers[0] = {3, t.sand}, layers[1] = {6, t.sandstone}, layerCount = 2; break;
        case LodGround::Terracotta: strip = t.terracotta, layers[0] = {10, t.terracotta}, layerCount = 1; break;
        case LodGround::Snow: strip = c.bareSnow ? t.snow : t.snowSide, layers[0] = {3, c.bareSnow ? t.snow : t.dirt}, layerCount = 1; break;
        case LodGround::Gravel: strip = t.gravel, layers[0] = {4, t.gravel}, layerCount = 1; break;
        case LodGround::Stone: strip = t.stone; break;  // bare rock: stone all the way
        case LodGround::Netherrack: strip = t.netherrack; break;
        case LodGround::SoulSand: strip = t.soulSand, layers[0] = {3, t.netherrack}, layerCount = 1; break;
        case LodGround::Basalt: strip = t.basaltSide, layers[0] = {4, t.blackstone}, layerCount = 1; break;
        case LodGround::CrimsonNylium: strip = t.crimsonNyliumSide, layers[0] = {3, t.netherrack}, layerCount = 1; break;
        case LodGround::WarpedNylium: strip = t.warpedNyliumSide, layers[0] = {3, t.netherrack}, layerCount = 1; break;
        case LodGround::EndStone: strip = t.endStone; break;
        case LodGround::Water: strip = t.sand; break;
    }
    // A real column shows the side picture of the block that is really there (a grass block's side, not its top).
    if (c.real && c.sideLayer != 0) strip = c.sideLayer;
    int y = ground;
    add(y, y - 1, strip, kWhite);
    y -= 1;
    for (int i = 0; i < layerCount; ++i) {
        add(y, y - layers[static_cast<std::size_t>(i)].thickness, layers[static_cast<std::size_t>(i)].layer, kWhite);
        y -= layers[static_cast<std::size_t>(i)].thickness;
    }
    if (y > 4) {
        add(y, 4, t.stone, kWhite);
        y = 4;
    }
    add(y, low, t.deepslate, kWhite);
    return n;
}

const worldgen::LodChunkSummary* snapshotAt(const worldgen::LodSummaryPtr* chunks, int side, int baseChunkX, int baseChunkZ, int chunkX, int chunkZ) {
    const int dx = chunkX - baseChunkX, dz = chunkZ - baseChunkZ;
    if (dx < 0 || dx >= side || dz < 0 || dz >= side) return nullptr;
    return chunks[static_cast<std::size_t>(dx + side * dz)].get();
}

// The hand-over from real to predicted columns: a column within two cells of the other kind moves its height part of
// the way to the nearest column of that kind, so the tile's edge is a short ramp instead of a step. Only the height is
// blended; a material or a colour that changes at the edge changes at a wall, where it is supposed to.
void blendHybridGrid(worldgen::LodGrid& grid) {
    constexpr int kBlend = 2;
    constexpr int kLow = -1, kHigh = kCells + 1;
    bool anyReal = false;
    for (const worldgen::LodColumn& c : grid.columns) {
        if (c.real) {
            anyReal = true;
            break;
        }
    }
    if (!anyReal) return;
    const auto mixByte = [](int a, int b, float w) { return static_cast<std::uint8_t>(std::lround(static_cast<float>(a) * (1.0f - w) + static_cast<float>(b) * w)); };
    const auto mixInt = [](int a, int b, float w) { return static_cast<int>(std::lround(static_cast<float>(a) * (1.0f - w) + static_cast<float>(b) * w)); };
    for (int j = kLow; j <= kHigh; ++j) {
        for (int i = kLow; i <= kHigh; ++i) {
            worldgen::LodColumn& c = grid.at(i, j);
            if (c.empty) continue;
            int nearestReal = 1 << 30, nearestPredicted = 1 << 30;
            const worldgen::LodColumn* realColumn = nullptr;
            const worldgen::LodColumn* predictedColumn = nullptr;
            for (int dz = -kBlend; dz <= kBlend; ++dz) {
                for (int dx = -kBlend; dx <= kBlend; ++dx) {
                    const int ni = i + dx, nj = j + dz;
                    if (ni < kLow || ni > kHigh || nj < kLow || nj > kHigh) continue;
                    const worldgen::LodColumn& n = grid.at(ni, nj);
                    if (n.empty) continue;
                    const int d = dx * dx + dz * dz;
                    if (n.real) {
                        if (d < nearestReal) nearestReal = d, realColumn = &n;
                    } else if (d < nearestPredicted) {
                        nearestPredicted = d, predictedColumn = &n;
                    }
                }
            }
            const int limit = kBlend * kBlend;
            const worldgen::LodColumn* other = nullptr;
            float w = 0.0f;
            if (c.real && nearestPredicted <= limit && predictedColumn != nullptr) {
                // A real column keeps most of its exact height; it gives only a little at the very edge, so the seam is
                // soft without the real surface drifting away from what the chunk says.
                const int distance = static_cast<int>(std::lround(std::sqrt(static_cast<double>(nearestPredicted))));
                w = 0.5f * static_cast<float>(kBlend - distance + 1) / static_cast<float>(kBlend + 1);
                other = predictedColumn;
            } else if (!c.real && nearestReal <= limit && realColumn != nullptr) {
                const int distance = static_cast<int>(std::lround(std::sqrt(static_cast<double>(nearestReal))));
                w = static_cast<float>(kBlend - distance + 1) / static_cast<float>(kBlend + 1);
                other = realColumn;
            }
            if (other == nullptr) continue;
            c.height = static_cast<std::int16_t>(mixInt(c.height, other->height, w));
            c.floor = static_cast<std::int16_t>(mixInt(c.floor, other->floor, w));
            c.r = mixByte(c.r, other->r, w);
            c.g = mixByte(c.g, other->g, w);
            c.b = mixByte(c.b, other->b, w);
            c.canopy = static_cast<std::uint8_t>(std::clamp(mixInt(c.canopy, other->canopy, w), 0, 255));
            c.canopyCover = mixByte(c.canopyCover, other->canopyCover, w);
            if (c.floor > c.height) c.floor = c.height;
            if (c.canopy > c.height - c.floor) c.canopy = static_cast<std::uint8_t>(std::clamp(c.height - c.floor, 0, 255));
        }
    }
}

LodTextures resolveTextures(const BlockModels& models, int dimension) {
    const auto layer = [&](const char* name) { return models.layerFor(std::string("minecraft:block/") + name); };
    LodTextures t;
    t.grassTop = layer("grass_block_top");
    t.grassSide = layer("grass_block_side");
    t.dirt = layer("dirt");
    t.stone = layer("stone");
    t.deepslate = layer("deepslate");
    t.sand = layer("sand");
    t.sandstone = layer("sandstone");
    t.snow = layer("snow");
    t.snowSide = layer("grass_block_snow");
    t.terracotta = layer("terracotta");
    t.mycelium = layer("mycelium_top");
    t.myceliumSide = layer("mycelium_side");
    t.gravel = layer("gravel");
    t.water = layer("water_still");
    t.ice = layer("ice");
    t.lava = layer("lava_still");
    t.log = layer("oak_log");
    t.leaves = {layer("oak_leaves"), layer("oak_leaves"), layer("birch_leaves"), layer("spruce_leaves"), layer("acacia_leaves"), layer("jungle_leaves"), layer("cherry_leaves"), layer("dark_oak_leaves")};
    t.netherrack = layer("netherrack");
    t.soulSand = layer("soul_sand");
    t.basalt = layer("basalt_top");
    t.basaltSide = layer("basalt_side");
    t.blackstone = layer("blackstone");
    t.crimsonNylium = layer("crimson_nylium");
    t.crimsonNyliumSide = layer("crimson_nylium_side");
    t.warpedNylium = layer("warped_nylium");
    t.warpedNyliumSide = layer("warped_nylium_side");
    t.endStone = layer("end_stone");
    t.bamboo = layer("bamboo_stalk");
    if (dimension == 1) t.stone = t.deepslate = t.netherrack;  // (what lies below the sampled depth in the Nether)
    else if (dimension == 2) t.stone = t.deepslate = t.endStone;
    return t;
}

}  // namespace

LodRenderer::Detail LodRenderer::detailOf(int detail) {
    switch (detail) {
        // The five types of Distant Horizons: a cell of 1, 2, 4, 8 or 16 blocks (a block, two blocks, four blocks, half a chunk, a whole chunk), the finest next to the loaded chunks
        // and the next one for every doubling of the distance (a cell at most k times as far as it is wide). Past the fifth the cells keep doubling, only so that a far radius is
        // reachable. Low starts at 8 blocks (types 4 and 5).
        case kLodDetailLow: return {8, 1.0f / 40.0f};
        default: return {1, detail == kLodDetailFull ? 1.0f / 200.0f : 1.0f / 100.0f};
    }
}

worldgen::LodMode LodRenderer::modeFor(double distance, int level) const {
    // The near circle gets the exact surface (the density gallop from a guess), the middle a sparse
    // exact grid with the difference interpolated, and the far end the preliminary surface alone: about
    // 2-4 microseconds a column, so the horizon exists as soon as it is asked for.
    // An exact height costs a gallop through the density (about twenty microseconds a column, ten times the
    // interpolated kind), so it is only spent where a cell is so small that a block of error would show: the
    // tiles of the first few levels. Further out the cells are several blocks across and the corrected
    // surface is the same picture for a quarter of the cost.
    if (dimension_ == 0 && distance <= hotBlocks_ && cellOf(level) <= 2) return worldgen::LodMode::Direct;
    // The middle and the far end both read the real height on a sparse grid and spread the difference: the preliminary surface alone (no correction) smooths a mountain
    // into a ridge of mush, which is what "the far terrain looks wrong" was. (The far end reads a node every sixteenth cell, so it stays cheap.)
    return worldgen::LodMode::Residual;
}

std::pair<float, float> LodRenderer::fogRange(int radiusChunks, int nearChunks) {
    const float end = static_cast<float>(radiusChunks) * 16.0f;
    const float start = static_cast<float>(nearChunks) * 16.0f;
    return {start, end};
}

LodRenderer::LodRenderer(std::shared_ptr<const worldgen::OverworldGenerator> generator, std::vector<worldgen::LodTrees> trees, std::int64_t seed, PriorityPool& pool, BlockModels& models)
    : dimension_([&generator] {
          const std::string& n = generator->options().noiseSettings;
          return n.find("nether") != std::string::npos ? 1 : n.find("end") != std::string::npos ? 2 : 0;
      }()),
      surface_(std::make_shared<const worldgen::LodSurface>(
          std::move(generator), std::move(trees),
          worldgen::LodColourMaps{[&models](float t, float d) { return models.grassColor(t, d); }, [&models](float t, float d) { return models.foliageColor(t, d); }}, seed)),
      pool_(pool),
      shared_(std::make_shared<Shared>()),
      models_(models),
      textures_(resolveTextures(models, dimension_)),
      program_("lod", kVertexShader, kFragmentShader) {
    // The default settings (Medium) must set the finest cell here too: setSettings() only replaces detail_ when the
    // requested detail *changes*, and its default is already Medium, so without this detail_ stayed at its {2, ...}
    // member initializer and every "finest" cell was 2 blocks (snapshotReal needs 1, so the real-data path was dead).
    detail_ = detailOf(settings_.detail);
    uViewProj_ = program_.uniform("uViewProj");
    uOffset_ = program_.uniform("uOffset");
    uCell_ = program_.uniform("uCell");
    uFogColor_ = program_.uniform("uFogColor");
    uFogRange_ = program_.uniform("uFogRange");
    uEnvFog_ = program_.uniform("uEnvFog");
    uHoleOrigin_ = program_.uniform("uHoleOrigin");
    uHoleRadius2_ = program_.uniform("uHoleRadius2");
    uTileFade_ = program_.uniform("uTileFade");
    uTex_ = program_.uniform("uTex");
    uLightmap_ = program_.uniform("uLightmap");

    const std::vector<std::uint32_t> indices = makeIndices();
    gl::GenVertexArrays(1, &vao_);
    gl::BindVertexArray(vao_);
    gl::GenBuffers(1, &indexBuffer_);
    gl::BindBuffer(gl::ELEMENT_ARRAY_BUFFER, indexBuffer_);  // (part of the vertex array's state)
    gl::BufferData(gl::ELEMENT_ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(indices.size() * sizeof(std::uint32_t)), indices.data(), gl::STATIC_DRAW);
    gl::EnableVertexAttribArray(0);
    gl::EnableVertexAttribArray(1);
    gl::BindVertexArray(0);
}

LodRenderer::~LodRenderer() {
    shared_->epoch.fetch_add(1);  // jobs that are still queued make nothing
    for (Buffer& b : buffers_) {
        if (b.id != 0) gl::DeleteBuffers(1, &b.id);
    }
    if (indexBuffer_ != 0) gl::DeleteBuffers(1, &indexBuffer_);
    if (vao_ != 0) gl::DeleteVertexArrays(1, &vao_);
}

// The lists that were resolved against the tile store (the wanted tiles' entries and the draw list) hold pointers into it,
// so anything that inserts, drops or replaces an entry starts them again. Entries are nodes of a map: an insert keeps
// the pointers and only adds one nobody knows about yet, an erase is what makes them wrong.
void LodRenderer::invalidateLists() {
    ++storeVersion_;
    wantedTiles_.clear();
    wantedKeys_.clear();
    drawsValid_ = false;
    selectValid_ = false;  // (the leaves are chosen again: wanted_ was just cleared, or is about to be)
}

// A tile that came back or was rebuilt in place: the pointers the lists hold are still right (an entry that is already
// on the GPU keeps its place in the store), only what the view draws is not, so the draw list is made again while the
// wanted list is left alone (clearing it would send the frame through the whole quadtree pass again).
void LodRenderer::invalidateDraws() {
    ++storeVersion_;
    drawsValid_ = false;
}

void LodRenderer::releaseAll() {
    for (Buffer& b : buffers_) {
        b.free.clear();
        b.free[0] = kVerticesPerBuffer;
    }
    tiles_.clear();
    wanted_.clear();
    uploadedVertices_ = 0;
    uploadedTiles_ = 0;
    invalidateLists();
    std::lock_guard<std::mutex> lock(shared_->mutex);
    shared_->done.clear();
    shared_->jobMs.store(0.0);
    shared_->jobCount.store(0);
}

void LodRenderer::setSettings(const LodSettings& requested) {
    LodSettings s = requested;
    s.radiusChunks = std::clamp(s.radiusChunks, kLodMinChunks, kLodMaxChunks);
    s.detail = std::clamp(s.detail, kLodDetailLow, kLodDetailFull);
    if (s == settings_) return;
    if (s.detail != settings_.detail) {
        shared_->epoch.fetch_add(1);  // the tiles of the old strength are not wanted any more, in the queue or on the way back
        releaseAll();
        detail_ = detailOf(s.detail);
    }
    settings_ = s;
    if (!settings_.enabled) releaseAll();  // off: give the memory back
    // The top level is the first whose cells are fine enough for the far end.
    const double far = static_cast<double>(settings_.radiusChunks) * 16.0;
    topLevel_ = 0;
    while (topLevel_ < kLodMaxLevels && static_cast<double>(cellOf(topLevel_)) * (1.0 / static_cast<double>(detail_.k)) < far) ++topLevel_;
}

// ---- which tiles --------------------------------------------------------------------------------------------------------------------------------------------------

void LodRenderer::split(const TileKey& key, double camX, double camZ, double nearBlocks, double maxBlocks) {
    const double size = tileSize(key.level);
    const double x0 = static_cast<double>(key.tx) * size, z0 = static_cast<double>(key.tz) * size;
    const double nx = std::clamp(camX, x0, x0 + size), nz = std::clamp(camZ, z0, z0 + size);
    const double near = std::hypot(camX - nx, camZ - nz);
    if (near >= maxBlocks) return;  // beyond the last LOD
    const double farX = std::max(std::abs(camX - x0), std::abs(camX - (x0 + size))), farZ = std::max(std::abs(camZ - z0), std::abs(camZ - (z0 + size)));
    if (std::hypot(farX, farZ) <= nearBlocks * 0.9) return;  // wholly inside the loaded chunks: they are drawn there
    // A cell is too coarse when it is more than k times as far as it is wide; inside the loaded chunks nothing is drawn, so nothing there asks for detail.
    // Hysteresis: a parent that was split last frame keeps its children out to 1/0.8 further, so a camera near a threshold does not flip tiles back and forth.
    const double distance = std::max(near, nearBlocks * 0.9);
    const double hysteresis = splitWas_.contains(key) ? 0.8 : 1.0;
    if (key.level > 0 && static_cast<double>(cellOf(key.level)) > static_cast<double>(detail_.k) * distance * hysteresis && wanted_.size() < 8000) {
        splitNow_.insert(key);
        for (int b = 0; b < 2; ++b) {
            for (int a = 0; a < 2; ++a) split({key.level - 1, key.tx * 2 + a, key.tz * 2 + b}, camX, camZ, nearBlocks, maxBlocks);
        }
        return;
    }
    wanted_.push_back({key, near});
}

void LodRenderer::select(double camX, double camZ, double nearBlocks, double maxBlocks) {
    wanted_.clear();
    splitNow_.clear();
    const double size = tileSize(topLevel_);
    const auto first = [&](double v) { return static_cast<int>(std::floor((v - maxBlocks) / size)); };
    const auto last = [&](double v) { return static_cast<int>(std::floor((v + maxBlocks) / size)); };
    for (int tz = first(camZ); tz <= last(camZ); ++tz) {
        for (int tx = first(camX); tx <= last(camX); ++tx) split({topLevel_, tx, tz}, camX, camZ, nearBlocks, maxBlocks);
    }
    splitWas_.swap(splitNow_);
}

// ---- making tiles -------------------------------------------------------------------------------------------------------------------------------------------------

// A tile as columns: for every cell a flat top, and a wall wherever the next cell is lower (walls between the cells of a tile are made by the higher one, so none is made
// twice); a run of cells with the same top, picture and tint is one quad, so flat country (the sea above all) is a few quads. The edge of the tile also gets a wall that hangs a
// good way under it whatever its neighbour is, which hides the gaps where it meets a tile of another level (their cells do not line up).
std::vector<LodRenderer::Vertex> LodRenderer::buildColumns(const worldgen::LodGrid& grid, int cell, const LodTextures& textures, float& minY, float& maxY) {
    std::vector<Vertex> out;
    out.reserve(2048);
    // Diagnostic: paint what each column was made from (real red, predicted blue) instead of its texture/tint, so a
    // single capture shows whether the hybrid path is active. Off unless FALCON_LOD_DEBUG_SOURCE is set.
    const bool debugSource = std::getenv("FALCON_LOD_DEBUG_SOURCE") != nullptr;
    // A/B switch: FALCON_LOD_NO_BANDS=1 draws every wall from the biome family's layering, as before the columns
    // carried their own runs, so one build can be compared with the other without changing the world.
    const bool useBands = std::getenv("FALCON_LOD_NO_BANDS") == nullptr;
    const Colour realColour{255, 32, 32}, predictedColour{32, 96, 255};
    int lowest = 100000, highest = -100000;
    const auto top = [&](int i, int j) {
        const worldgen::LodColumn& c = grid.at(i, j);
        // A predicted sea is the flat sea level; a real one is the water surface the chunk actually has.
        return static_cast<int>(c.water && !c.real ? kSea : c.height);
    };
    const auto isEmpty = [&](int i, int j) { return grid.at(i, j).empty; };
    const auto colourOf = [&](int i, int j) {
        const worldgen::LodColumn& c = grid.at(i, j);
        return (static_cast<std::uint32_t>(c.r) << 16) | (static_cast<std::uint32_t>(c.g) << 8) | c.b;
    };
    // Two columns whose walls look the same: the same tint on top, the same kind of ground under it, the same trees, the
    // ground at the same height, and (a real column) the same runs of material down it.
    const auto sameBands = [&](const worldgen::LodColumn& a, const worldgen::LodColumn& b) {
        if (a.bandCount != b.bandCount) return false;
        for (int k = 0; k < a.bandCount; ++k) {
            const worldgen::LodBand& x = a.bands[static_cast<std::size_t>(k)];
            const worldgen::LodBand& y = b.bands[static_cast<std::size_t>(k)];
            if (x.layer != y.layer || x.thickness != y.thickness || x.r != y.r || x.g != y.g || x.b != y.b) return false;
        }
        return true;
    };
    const auto sameStyle = [&](int i, int j, int ni, int nj) {
        const worldgen::LodColumn& a = grid.at(i, j);
        const worldgen::LodColumn& b = grid.at(ni, nj);
        return colourOf(i, j) == colourOf(ni, nj) && a.ground == b.ground && a.bareSnow == b.bareSnow && a.water == b.water && a.ice == b.ice && a.tree == b.tree &&
               a.real == b.real && a.topLayer == b.topLayer && a.sideLayer == b.sideLayer && a.height - a.canopy == b.height - b.canopy && sameBands(a, b);
    };
    const int skirt = std::min(2 * cell + 4, 48);  // compact transition apron (the vertex grow is at most 0.04 blocks)
    // The shade of each way a face looks, as the game gives its blocks: up 1, north and south 0.8, east and west 0.6.
    const auto shaded = [](const Colour& rgb, float shade) {
        const auto channel = [&](std::uint8_t c) { return static_cast<std::uint8_t>(std::min(255.0f, std::floor(static_cast<float>(c) * shade + 0.5f))); };
        return Colour{channel(rgb[0]), channel(rgb[1]), channel(rgb[2])};
    };
    // A real column's own light (0..255): the wall is dimmed by the sky/block light the chunk's light engine gives it.
    const auto lit = [](const Colour& rgb, std::uint8_t light) {
        const auto channel = [&](std::uint8_t c) { return static_cast<std::uint8_t>((static_cast<unsigned>(c) * light + 127u) / 255u); };
        return Colour{channel(rgb[0]), channel(rgb[1]), channel(rgb[2])};
    };
    // The shade of the ground of a cell: the game's own lookup (up 1, north and south 0.8, east and west 0.6) and nothing else. A slope's light is the slope's own colours
    // (the grass of a hill that turns away is darker ground): a light from a fixed sun neither follows the sky's time nor the brightness option, and it painted the fine cells
    // near the chunks (which the real chunks show plainly) with dark speckles.
    // (The tops keep the colour the biome gives them, whichever way the ground leans. What a slope looks like is in the ground's own colours.)
    // The light of a predicted cell, from the ground round it (LodSurface::shadeOf's steps: a cell a neighbour rises
    // above is in the shade, the more neighbours the darker; a cell on top of them is open to the sky). A real column
    // carries the chunk's own sky/block light and uses that instead. This is the relief the predicted surface has: the
    // tops of a pit, the foot of a wall and the floor of a valley are darker than the ridge above them, for nothing but
    // the heights that are already in the grid.
    const auto lightOf = [&](int i, int j) -> std::uint8_t {
        const worldgen::LodColumn& c = grid.at(i, j);
        const int here = top(i, j);
        int higher = 0;
        higher += top(i, j - 1) > here ? 1 : 0;  // north
        higher += top(i, j + 1) > here ? 1 : 0;  // south
        higher += top(i - 1, j) > here ? 1 : 0;  // west
        higher += top(i + 1, j) > here ? 1 : 0;  // east
        const int relief = 255 - higher * 22;
        if (!c.real) return static_cast<std::uint8_t>(relief);
        // A real column has the chunk's own light **and** that relief. The light alone is not enough: it is sampled in the
        // air one block above the top, which on open ground is sky light 15 for every column, so a real forest or a real
        // hillside came out as one flat bright sheet — flatter than the predicted field beside it, which at least has the
        // relief. The two multiply, so a spot the chunk really has in the shade stays shaded and a cell beside a higher
        // wall is darker still.
        return static_cast<std::uint8_t>((static_cast<unsigned>(c.shade) * static_cast<unsigned>(relief) + 127u) / 255u);
    };
    const auto corner = [&](int x, int y, int z, std::uint16_t layer, const Colour& c, std::uint8_t face) {
        // (A quad is always four corners in a row: the vertex shader grows each quad by its corner, see kVertexShader.)
        const auto which = static_cast<std::uint8_t>(out.size() & 3u);
        const std::uint8_t flat = layer == textures.water ? kFlatPictureBit : 0;
        out.push_back({static_cast<std::int16_t>(x), static_cast<std::int16_t>(y), static_cast<std::int16_t>(z), layer, c[0], c[1], c[2], static_cast<std::uint8_t>(face | (which << kCornerShift) | flat)});
        lowest = std::min(lowest, y);
        highest = std::max(highest, y);
    };

    // The tops: along each row, runs of the same height, picture and tint.
    for (int j = 0; j < kCells; ++j) {
        for (int i = 0; i < kCells;) {
            if (isEmpty(i, j)) {
                ++i;
                continue;
            }
            const int h = top(i, j);
            const std::uint32_t colour = colourOf(i, j);
            const std::uint16_t layer = topLayer(grid.at(i, j), textures);
            // The chunks' smooth lighting: a cell the ground round it rises above is in the shade, a cell on top of its neighbours is open to the sky (lightOf above).
            const std::uint8_t lightByte = lightOf(i, j);
            int e = i + 1;
            while (e < kCells && !isEmpty(e, j) && top(e, j) == h && colourOf(e, j) == colour && topLayer(grid.at(e, j), textures) == layer && lightOf(e, j) == lightByte) ++e;
            const Colour baseColour{grid.at(i, j).r, grid.at(i, j).g, grid.at(i, j).b};
            const auto c = shaded(baseColour, static_cast<float>(lightByte) / 255.0f);
            const Colour paint = debugSource ? (grid.at(i, j).real ? realColour : predictedColour) : c;
            corner(i, h, j, layer, paint, kFaceTop);
            corner(i, h, j + 1, layer, paint, kFaceTop);
            corner(e, h, j + 1, layer, paint, kFaceTop);
            corner(e, h, j, layer, paint, kFaceTop);
            i = e;
        }
    }

    // The walls. `facing` 0..3 is west, east, north, south: a west wall is the face of a cell at x = i that looks to -x, and so on.
    struct Wall {
        bool has;
        int low, high;
    };
    const auto wallOf = [&](int facing, int i, int j) -> Wall {
        static constexpr int kDi[4] = {-1, 1, 0, 0}, kDj[4] = {0, 0, -1, 1};
        if (isEmpty(i, j)) return {false, 0, 0};
        const int h = top(i, j);
        const int ni = i + kDi[facing], nj = j + kDj[facing];
        const bool onEdge = (facing == 0 && i == 0) || (facing == 1 && i == kCells - 1) || (facing == 2 && j == 0) || (facing == 3 && j == kCells - 1);
        if (isEmpty(ni, nj)) {  // (the End's void: an island's edge shows a short face, and the tile's edge a skirt)
            return {true, std::max(h - (onEdge ? skirt : 8), -64), h};
        }
        const int neighbour = top(ni, nj);
        if (onEdge) return {true, std::min(neighbour, h) - skirt, h};
        return {neighbour < h, neighbour, h};
    };
    static constexpr std::uint8_t kFaceOfFacing[4] = {kFaceWest, kFaceEast, kFaceNorth, kFaceSouth};
    for (int facing = 0; facing < 4; ++facing) {
        const bool alongZ = facing < 2;  // west and east walls run along z (their cells are in a column), north and south ones along x
        const float shade = alongZ ? 0.6f : 0.8f;
        const std::uint8_t face = kFaceOfFacing[facing];
        for (int line = 0; line < kCells; ++line) {  // the column (west, east) or row (north, south) of cells the wall runs along
            for (int t = 0; t < kCells;) {
                const int i = alongZ ? line : t, j = alongZ ? t : line;
                const Wall w = wallOf(facing, i, j);
                if (!w.has) {
                    ++t;
                    continue;
                }
                int e = t + 1;
                while (e < kCells) {
                    const int ni = alongZ ? line : e, nj = alongZ ? e : line;
                    const Wall n = wallOf(facing, ni, nj);
                    if (!n.has || n.low != w.low || n.high != w.high || !sameStyle(i, j, ni, nj)) break;
                    ++e;
                }
                std::array<Band, kMaxBands> bands;
                const int bandCount = wallBands(grid.at(i, j), w.low, w.high, textures, bands, useBands);
                for (int k = 0; k < bandCount; ++k) {
                    Band band = bands[static_cast<std::size_t>(k)];
                    const worldgen::LodColumn& column = grid.at(i, j);
                    const std::uint16_t leafLayer = column.real && column.sideLayer != 0 ? column.sideLayer
                                                                                          : textures.leaves[static_cast<std::size_t>(column.tree & 7)];
                    if (cell <= 2 && !column.real && column.canopy > 0 && !column.water && band.layer == leafLayer) {
                        // The leaves of a tree stand on its trunk: the lower part of the crown's side is the trunk's own picture, so that the trees of a forest's edge
                        // read as crowns over trunks instead of leafy pillars down to the ground.
                        const int trunkTop = column.height - column.canopy + std::max(1, column.canopy / 3);
                        if (band.low < trunkTop) {
                            const Band trunk{band.low, std::min(band.high, trunkTop), textures.log, kWhite};
                            const auto tc = debugSource ? (column.real ? realColour : predictedColour)
                                                        : (column.real ? lit(shaded(trunk.tint, shade), column.shade) : shaded(trunk.tint, shade));
                            if (alongZ) {
                                const int x = facing == 0 ? line : line + 1;
                                corner(x, trunk.low, t, trunk.layer, tc, face);
                                corner(x, trunk.high, t, trunk.layer, tc, face);
                                corner(x, trunk.high, e, trunk.layer, tc, face);
                                corner(x, trunk.low, e, trunk.layer, tc, face);
                            } else {
                                const int z = facing == 2 ? line : line + 1;
                                corner(t, trunk.low, z, trunk.layer, tc, face);
                                corner(t, trunk.high, z, trunk.layer, tc, face);
                                corner(e, trunk.high, z, trunk.layer, tc, face);
                                corner(e, trunk.low, z, trunk.layer, tc, face);
                            }
                            band.low = trunk.high;
                        }
                    }
                    const auto c = debugSource ? (column.real ? realColour : predictedColour)
                                               : (column.real ? lit(shaded(band.tint, shade), column.shade) : shaded(band.tint, shade));
                    if (alongZ) {
                        const int x = facing == 0 ? line : line + 1;
                        corner(x, band.low, t, band.layer, c, face);
                        corner(x, band.high, t, band.layer, c, face);
                        corner(x, band.high, e, band.layer, c, face);
                        corner(x, band.low, e, band.layer, c, face);
                    } else {
                        const int z = facing == 2 ? line : line + 1;
                        corner(t, band.low, z, band.layer, c, face);
                        corner(t, band.high, z, band.layer, c, face);
                        corner(e, band.high, z, band.layer, c, face);
                        corner(e, band.low, z, band.layer, c, face);
                    }
                }
                t = e;
            }
        }
    }
    minY = static_cast<float>(lowest);
    maxY = static_cast<float>(highest);
    return out;
}


std::vector<LodRenderer::Vertex> LodRenderer::buildVoxels(const worldgen::LodGrid& grid, int cell, const LodTextures& textures, float& minY, float& maxY) {
    std::vector<Vertex> out;
    minY = maxY = 0.0f;
    if (cell <= 0) return out;
    struct Voxel {
        std::uint16_t layerSide = 0, layerTop = 0;
        std::uint8_t r = 0, g = 0, b = 0, tr = 0, tg = 0, tb = 0, kind = 0, pad = 0;  // kind: 0 air, 1 solid, 2 water; pad: signed offset of the top face (water stays at its real level)
    };
    const auto floorDiv = [](int a, int b) {
        int q = a / b;
        const int r = a % b;
        if (r < 0) --q;
        return q;
    };
    const auto ceilDiv = [&](int a, int b) { return -floorDiv(-a, b); };
    const int skirt = std::min(2 * cell + 4, 48);
    int lowest = 100000, highest = -100000;
    bool any = false;
    for (int j = 0; j < kCells; ++j) {
        for (int i = 0; i < kCells; ++i) {
            const worldgen::LodColumn& c = grid.at(i, j);
            if (c.empty) continue;
            any = true;
            lowest = std::min(lowest, std::min(static_cast<int>(c.floor), static_cast<int>(c.height)));
            highest = std::max(highest, static_cast<int>(c.height));
        }
    }
    if (!any) return out;
    const int vc = cell <= 2 ? 1 : (cell <= 8 ? 2 : (cell <= 32 ? 4 : (cell <= 128 ? 8 : 16)));
    const int bottomY = floorDiv(lowest - skirt, vc) * vc;
    const int topBoundary = ceilDiv(highest + 1, vc) * vc;
    const int ny = std::max(1, (topBoundary - bottomY) / vc);
    // The volume carries one ring of neighbouring columns round the tile: faces on the tile's edge are culled
    // against the real neighbour instead of being emitted as a dark wall along every tile boundary.
    const int nx = kCells + 2, nz = kCells + 2;
    std::vector<Voxel> vol(static_cast<std::size_t>(nx) * static_cast<std::size_t>(ny) * static_cast<std::size_t>(nz));
    const auto atIndex = [&](int x, int ky, int z) -> std::size_t {
        return (static_cast<std::size_t>(ky) * static_cast<std::size_t>(nz) + static_cast<std::size_t>(z)) * static_cast<std::size_t>(nx) + static_cast<std::size_t>(x);
    };
    const auto topOfColumn = [&](int i, int j) {
        const worldgen::LodColumn& c = grid.at(i, j);
        return static_cast<int>(c.water && !c.real ? kSea : c.height);
    };
    const auto lightOf = [&](int i, int j) -> std::uint8_t {
        const worldgen::LodColumn& c = grid.at(i, j);
        const int here = topOfColumn(i, j);
        int higher = 0;
        higher += topOfColumn(i, j - 1) > here ? 1 : 0;
        higher += topOfColumn(i, j + 1) > here ? 1 : 0;
        higher += topOfColumn(i - 1, j) > here ? 1 : 0;
        higher += topOfColumn(i + 1, j) > here ? 1 : 0;
        const int relief = 255 - higher * 22;
        if (!c.real) return static_cast<std::uint8_t>(relief);
        return static_cast<std::uint8_t>((static_cast<unsigned>(c.shade) * static_cast<unsigned>(relief) + 127u) / 255u);
    };
    const auto scaleByte = [](std::uint8_t v, int light) {
        return static_cast<std::uint8_t>((static_cast<unsigned>(v) * static_cast<unsigned>(light) + 127u) / 255u);
    };
    static constexpr int kDi[4] = {-1, 1, 0, 0}, kDj[4] = {0, 0, -1, 1};
    for (int vj = 0; vj < nz; ++vj) {
        const int j = vj - 1;
        for (int vi = 0; vi < nx; ++vi) {
            const int i = vi - 1;
            const worldgen::LodColumn& c = grid.at(i, j);
            if (c.empty) continue;
            const bool main = i >= 0 && i < kCells && j >= 0 && j < kCells;
            const int light = main ? lightOf(i, j) : 255;
            int layers = std::max(1, static_cast<int>(std::lround(static_cast<double>(c.height - bottomY) / static_cast<double>(vc))));
            layers = std::min(layers, ny);
            bool nearEmpty = false, onEdge = false;
            if (main) {
                for (int d = 0; d < 4; ++d) {
                    const int ni = i + kDi[d], nj = j + kDj[d];
                    if ((d == 0 && i == 0) || (d == 1 && i == kCells - 1) || (d == 2 && j == 0) || (d == 3 && j == kCells - 1)) onEdge = true;
                    if (grid.at(ni, nj).empty) nearEmpty = true;
                }
            }
            int firstLayer = 0;
            if (nearEmpty) {
                const int keep = onEdge ? skirt : 8;
                const int colBottom = std::max(static_cast<int>(c.height) - keep, -64);
                if (colBottom > bottomY) firstLayer = std::max(0, (colBottom - bottomY) / vc);
            }
            if (c.water) {
                const std::uint16_t layer = topLayer(c, textures);
                if (layer == 0) continue;
                const bool liquid = !c.ice && !c.lava;
                Voxel v;
                v.kind = liquid ? 2 : 1;
                v.layerSide = c.real && c.sideLayer != 0 ? c.sideLayer : layer;
                v.layerTop = layer;
                v.r = scaleByte(c.r, light);
                v.g = scaleByte(c.g, light);
                v.b = scaleByte(c.b, light);
                v.tr = v.r;
                v.tg = v.g;
                v.tb = v.b;
                // The voxel layers are multiples of vc, but the sea's surface must stay at its real height across
                // every detail level: the topmost water voxel carries a small signed correction.
                const int topDelta = static_cast<int>(c.height) - (bottomY + layers * vc);
                const std::uint8_t packedDelta = static_cast<std::uint8_t>(static_cast<std::int8_t>(std::clamp(topDelta, -120, 120)));
                for (int ky = firstLayer; ky < layers; ++ky) {
                    Voxel waterVoxel = v;
                    if (ky == layers - 1) waterVoxel.pad = packedDelta;
                    vol[atIndex(vi, ky, vj)] = waterVoxel;
                }
                continue;
            }
            const bool predictedBamboo = !c.real && c.bamboo > 0 && c.tree == 0;
            if (predictedBamboo) {
                // A bamboo stalk: solid ground to the surface, then the bamboo picture up to its height.
                worldgen::LodColumn gc = c;
                gc.height = c.floor;
                gc.canopy = 0;
                gc.canopyLow = 0;
                gc.trunk = false;
                gc.tree = 0;
                gc.bamboo = 0;
                std::array<Band, kMaxBands> bands{};
                const int bandCount = wallBands(gc, bottomY, gc.height, textures, bands, true);
                const std::uint16_t topGround = topLayer(gc, textures);
                int groundLayers = std::max(1, static_cast<int>(std::lround(static_cast<double>(c.floor - bottomY) / static_cast<double>(vc))));
                groundLayers = std::clamp(groundLayers, 1, layers);
                for (int ky = firstLayer; ky < groundLayers; ++ky) {
                    const int yTop = bottomY + (ky + 1) * vc;
                    int sampleY = std::min(yTop - 1, static_cast<int>(gc.height) - 1);
                    if (sampleY < bottomY) sampleY = bottomY;
                    const Band* chosen = nullptr;
                    for (int b = 0; b < bandCount; ++b) {
                        if (sampleY >= bands[static_cast<std::size_t>(b)].low && sampleY < bands[static_cast<std::size_t>(b)].high) {
                            chosen = &bands[static_cast<std::size_t>(b)];
                            break;
                        }
                    }
                    if (chosen == nullptr || chosen->layer == 0) continue;
                    Voxel v;
                    v.kind = 1;
                    v.layerSide = chosen->layer;
                    v.r = scaleByte(chosen->tint[0], light);
                    v.g = scaleByte(chosen->tint[1], light);
                    v.b = scaleByte(chosen->tint[2], light);
                    if (ky == groundLayers - 1 && topGround != 0) {
                        v.layerTop = topGround;
                        v.tr = scaleByte(c.r, light);
                        v.tg = scaleByte(c.g, light);
                        v.tb = scaleByte(c.b, light);
                    } else {
                        v.layerTop = v.layerSide;
                        v.tr = v.r;
                        v.tg = v.g;
                        v.tb = v.b;
                    }
                    vol[atIndex(vi, ky, vj)] = v;
                }
                if (textures.bamboo != 0) {
                    Voxel v;
                    v.kind = 1;
                    v.layerSide = v.layerTop = textures.bamboo;
                    v.r = v.tr = scaleByte(255, light);
                    v.g = v.tg = scaleByte(255, light);
                    v.b = v.tb = scaleByte(255, light);
                    for (int ky = std::max(firstLayer, groundLayers); ky < layers; ++ky) vol[atIndex(vi, ky, vj)] = v;
                }
                continue;
            }
            const bool predictedTree = !c.real && c.tree != 0 && c.canopy > 0 && c.canopyLow > 0;
            if (predictedTree) {
                // Seed-math trees as real 3D crowns: solid ground up to its surface, the log trunk, air gaps, and
                // the leaf layers from canopyLow to the top (instead of a solid pillar of leaves down to the ground).
                worldgen::LodColumn gc = c;
                gc.height = c.floor;
                gc.canopy = 0;
                gc.canopyLow = 0;
                gc.trunk = false;
                gc.tree = 0;
                std::array<Band, kMaxBands> bands{};
                const int bandCount = wallBands(gc, bottomY, gc.height, textures, bands, true);
                const std::uint16_t topGround = topLayer(gc, textures);
                int groundLayers = std::max(1, static_cast<int>(std::lround(static_cast<double>(c.floor - bottomY) / static_cast<double>(vc))));
                groundLayers = std::clamp(groundLayers, 1, layers);
                for (int ky = firstLayer; ky < groundLayers; ++ky) {
                    const int yTop = bottomY + (ky + 1) * vc;
                    int sampleY = std::min(yTop - 1, static_cast<int>(gc.height) - 1);
                    if (sampleY < bottomY) sampleY = bottomY;
                    const Band* chosen = nullptr;
                    for (int b = 0; b < bandCount; ++b) {
                        if (sampleY >= bands[static_cast<std::size_t>(b)].low && sampleY < bands[static_cast<std::size_t>(b)].high) {
                            chosen = &bands[static_cast<std::size_t>(b)];
                            break;
                        }
                    }
                    if (chosen == nullptr || chosen->layer == 0) continue;
                    Voxel v;
                    v.kind = 1;
                    v.layerSide = chosen->layer;
                    v.r = scaleByte(chosen->tint[0], light);
                    v.g = scaleByte(chosen->tint[1], light);
                    v.b = scaleByte(chosen->tint[2], light);
                    if (ky == groundLayers - 1 && topGround != 0) {
                        v.layerTop = topGround;
                        v.tr = scaleByte(c.r, light);
                        v.tg = scaleByte(c.g, light);
                        v.tb = scaleByte(c.b, light);
                    } else {
                        v.layerTop = v.layerSide;
                        v.tr = v.r;
                        v.tg = v.g;
                        v.tb = v.b;
                    }
                    vol[atIndex(vi, ky, vj)] = v;
                }
                const int leafStart = std::clamp((c.canopyLow - bottomY) / vc, groundLayers, std::max(groundLayers, layers - 1));
                if (c.trunk) {
                    const std::uint8_t wr = scaleByte(255, light), wg = wr, wb = wr;
                    for (int ky = std::max(firstLayer, groundLayers); ky < leafStart; ++ky) {
                        Voxel v;
                        v.kind = 1;
                        v.layerSide = v.layerTop = textures.log;
                        v.r = v.tr = wr;
                        v.g = v.tg = wg;
                        v.b = v.tb = wb;
                        vol[atIndex(vi, ky, vj)] = v;
                    }
                }
                const std::uint16_t leafLayer = textures.leaves[std::min<std::size_t>(static_cast<std::size_t>(c.tree), textures.leaves.size() - 1)];
                for (int ky = leafStart; ky < layers; ++ky) {
                    if (ky < firstLayer) continue;
                    Voxel v;
                    v.kind = 1;
                    v.layerSide = v.layerTop = leafLayer;
                    v.r = v.tr = scaleByte(c.r, light);
                    v.g = v.tg = scaleByte(c.g, light);
                    v.b = v.tb = scaleByte(c.b, light);
                    vol[atIndex(vi, ky, vj)] = v;
                }
                continue;
            }
            std::array<Band, kMaxBands> bands{};
            const int bandCount = wallBands(c, bottomY, c.height, textures, bands, true);
            const std::uint16_t topL = topLayer(c, textures);
            for (int ky = firstLayer; ky < layers; ++ky) {
                const int yTop = bottomY + (ky + 1) * vc;
                int sampleY = std::min(yTop - 1, static_cast<int>(c.height) - 1);
                if (sampleY < bottomY) sampleY = bottomY;
                const Band* chosen = nullptr;
                for (int b = 0; b < bandCount; ++b) {
                    if (sampleY >= bands[static_cast<std::size_t>(b)].low && sampleY < bands[static_cast<std::size_t>(b)].high) {
                        chosen = &bands[static_cast<std::size_t>(b)];
                        break;
                    }
                }
                if (chosen == nullptr || chosen->layer == 0) continue;
                Voxel v;
                v.kind = 1;
                v.layerSide = chosen->layer;
                v.r = scaleByte(chosen->tint[0], light);
                v.g = scaleByte(chosen->tint[1], light);
                v.b = scaleByte(chosen->tint[2], light);
                if (ky == layers - 1 && topL != 0) {
                    v.layerTop = topL;
                    v.tr = scaleByte(c.r, light);
                    v.tg = scaleByte(c.g, light);
                    v.tb = scaleByte(c.b, light);
                } else {
                    v.layerTop = v.layerSide;
                    v.tr = v.r;
                    v.tg = v.g;
                    v.tb = v.b;
                }
                vol[atIndex(vi, ky, vj)] = v;
            }
        }
    }

    const Voxel emptyVoxel{};
    const auto get = [&](int x, int ky, int z) -> const Voxel& {
        if (x < 0 || x >= nx || ky < 0 || ky >= ny || z < 0 || z >= nz) return emptyVoxel;
        return vol[atIndex(x, ky, z)];
    };
    const auto solidAt = [&](int x, int ky, int z) -> int { return get(x, ky, z).kind != 0 ? 1 : 0; };
    const auto aoLevel = [](int side1, int side2, int corner) -> std::uint8_t {
        if (side1 != 0 && side2 != 0) return 0;
        return static_cast<std::uint8_t>(3 - (side1 + side2 + corner));
    };
    const auto pack = [](std::uint16_t layer, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t kind, std::uint8_t pad = 0) {
        return static_cast<std::uint64_t>(layer) | (static_cast<std::uint64_t>(r) << 16) | (static_cast<std::uint64_t>(g) << 24) |
               (static_cast<std::uint64_t>(b) << 32) | (static_cast<std::uint64_t>(kind) << 40) | (static_cast<std::uint64_t>(pad) << 48);
    };
    int lowestVertex = 100000, highestVertex = -100000;
    const auto put = [&](int x, int y, int z, std::uint16_t layer, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t face, std::uint8_t ao = 3) {
        const auto which = static_cast<std::uint8_t>(out.size() & 3u);
        const std::uint8_t flat = layer == textures.water ? kFlatPictureBit : 0;
        out.push_back({static_cast<std::int16_t>(x), static_cast<std::int16_t>(y), static_cast<std::int16_t>(z), layer, r, g, b,
                       static_cast<std::uint8_t>(face | (which << kCornerShift) | flat | static_cast<std::uint8_t>((ao & 3u) << 6))});
        lowestVertex = std::min(lowestVertex, y);
        highestVertex = std::max(highestVertex, y);
    };
    const auto shadedByte = [](std::uint8_t c, float shade) {
        return static_cast<std::uint8_t>(std::min(255.0f, std::floor(static_cast<float>(c) * shade + 0.5f)));
    };
    std::vector<std::uint64_t> mask;
    const auto greedy = [&](int w, int h, auto&& keyAt, auto&& emit) {
        mask.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0);
        for (int b = 0; b < h; ++b) {
            for (int a = 0; a < w; ++a) mask[static_cast<std::size_t>(b) * static_cast<std::size_t>(w) + static_cast<std::size_t>(a)] = keyAt(a, b);
        }
        for (int b = 0; b < h; ++b) {
            for (int a = 0; a < w;) {
                const std::uint64_t key = mask[static_cast<std::size_t>(b) * static_cast<std::size_t>(w) + static_cast<std::size_t>(a)];
                if (key == 0) {
                    ++a;
                    continue;
                }
                int a2 = a + 1;
                while (a2 < w && mask[static_cast<std::size_t>(b) * static_cast<std::size_t>(w) + static_cast<std::size_t>(a2)] == key) ++a2;
                int b2 = b + 1;
                for (; b2 < h; ++b2) {
                    bool same = true;
                    for (int aa = a; aa < a2; ++aa) {
                        if (mask[static_cast<std::size_t>(b2) * static_cast<std::size_t>(w) + static_cast<std::size_t>(aa)] != key) {
                            same = false;
                            break;
                        }
                    }
                    if (!same) break;
                }
                for (int bb = b; bb < b2; ++bb) {
                    for (int aa = a; aa < a2; ++aa) mask[static_cast<std::size_t>(bb) * static_cast<std::size_t>(w) + static_cast<std::size_t>(aa)] = 0;
                }
                emit(a, a2, b, b2, key);
                a = a2;
            }
        }
    };
    const auto decode = [](std::uint64_t key, std::uint16_t& layer, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b, std::uint8_t& pad) {
        layer = static_cast<std::uint16_t>(key & 0xFFFFu);
        r = static_cast<std::uint8_t>((key >> 16) & 0xFFu);
        g = static_cast<std::uint8_t>((key >> 24) & 0xFFu);
        b = static_cast<std::uint8_t>((key >> 32) & 0xFFu);
        pad = static_cast<std::uint8_t>((key >> 48) & 0xFFu);
    };
    // Tops and bottoms (interior cells only; x and z in the mask are world cell coordinates 0 .. kCells-1,
    // their volume coordinates are +1 because of the ring).
    for (int ky = 0; ky < ny; ++ky) {
        greedy(kCells, kCells,
               [&](int x, int z) -> std::uint64_t {
                   const Voxel& v = get(x + 1, ky, z + 1);
                   if (v.kind == 0 || v.layerTop == 0 || get(x + 1, ky + 1, z + 1).kind != 0) return 0;
                   return pack(v.layerTop, v.tr, v.tg, v.tb, v.kind, v.pad);
               },
               [&](int x0, int x1, int z0, int z1, std::uint64_t key) {
                   std::uint16_t layer;
                   std::uint8_t r, g, b, pad;
                   decode(key, layer, r, g, b, pad);
                   const int y = bottomY + (ky + 1) * vc + static_cast<int>(static_cast<std::int8_t>(pad));
                   const int ly = ky + 1;
                   const auto topAo = [&](int cx, int dx, int cz, int dz) {
                       return aoLevel(solidAt(cx + dx, ly, cz), solidAt(cx, ly, cz + dz), solidAt(cx + dx, ly, cz + dz));
                   };
                   put(x0, y, z0, layer, r, g, b, kFaceTop, topAo(x0 + 1, -1, z0 + 1, -1));
                   put(x0, y, z1, layer, r, g, b, kFaceTop, topAo(x0 + 1, -1, z1, 1));
                   put(x1, y, z1, layer, r, g, b, kFaceTop, topAo(x1, 1, z1, 1));
                   put(x1, y, z0, layer, r, g, b, kFaceTop, topAo(x1, 1, z0 + 1, -1));
               });
        greedy(kCells, kCells,
               [&](int x, int z) -> std::uint64_t {
                   const Voxel& v = get(x + 1, ky, z + 1);
                   if (v.kind == 0 || v.layerSide == 0 || get(x + 1, ky - 1, z + 1).kind != 0) return 0;
                   return pack(v.layerSide, v.r, v.g, v.b, v.kind, v.pad);
               },
               [&](int x0, int x1, int z0, int z1, std::uint64_t key) {
                   std::uint16_t layer;
                   std::uint8_t r, g, b, pad;
                   decode(key, layer, r, g, b, pad);
                   r = shadedByte(r, 0.5f);
                   g = shadedByte(g, 0.5f);
                   b = shadedByte(b, 0.5f);
                   const int y = bottomY + ky * vc;
                   const int ly = ky - 1;
                   const auto bottomAo = [&](int cx, int dx, int cz, int dz) {
                       return aoLevel(solidAt(cx + dx, ly, cz), solidAt(cx, ly, cz + dz), solidAt(cx + dx, ly, cz + dz));
                   };
                   put(x0, y, z0, layer, r, g, b, kFaceTop, bottomAo(x0 + 1, -1, z0 + 1, -1));
                   put(x0, y, z1, layer, r, g, b, kFaceTop, bottomAo(x0 + 1, -1, z1, 1));
                   put(x1, y, z1, layer, r, g, b, kFaceTop, bottomAo(x1, 1, z1, 1));
                   put(x1, y, z0, layer, r, g, b, kFaceTop, bottomAo(x1, 1, z0 + 1, -1));
               });
    }
    // East and west walls.
    for (int ix = 0; ix < kCells; ++ix) {
        const int ex = ix + 1;
        for (int dir = 0; dir < 2; ++dir) {
            const int dx = dir == 0 ? -1 : 1;
            const std::uint8_t face = dir == 0 ? kFaceWest : kFaceEast;
            const int x = dir == 0 ? ix : ix + 1;
            const int nex = ex + dx;
            greedy(kCells, ny,
                   [&](int z, int ky) -> std::uint64_t {
                       const Voxel& v = get(ex, ky, z + 1);
                       if (v.kind == 0 || v.layerSide == 0 || get(nex, ky, z + 1).kind != 0) return 0;
                       return pack(v.layerSide, v.r, v.g, v.b, v.kind, v.pad);
                   },
                   [&](int z0, int z1, int ky0, int ky1, std::uint64_t key) {
                       std::uint16_t layer;
                       std::uint8_t r, g, b, pad;
                       decode(key, layer, r, g, b, pad);
                       r = shadedByte(r, 0.6f);
                       g = shadedByte(g, 0.6f);
                       b = shadedByte(b, 0.6f);
                       const int yLow = bottomY + ky0 * vc;
                       const int yHigh = bottomY + (ky1 + 1) * vc + static_cast<int>(static_cast<std::int8_t>(pad));
                       const auto wallAo = [&](int cz, int dz, int kyBase, int dy) {
                           const int ly = kyBase + dy;
                           return aoLevel(solidAt(nex, ly, cz), solidAt(nex, kyBase, cz + dz), solidAt(nex, ly, cz + dz));
                       };
                       put(x, yLow, z0, layer, r, g, b, face, wallAo(z0 + 1, -1, ky0, -1));
                       put(x, yHigh, z0, layer, r, g, b, face, wallAo(z0 + 1, -1, ky1, 1));
                       put(x, yHigh, z1, layer, r, g, b, face, wallAo(z1, 1, ky1, 1));
                       put(x, yLow, z1, layer, r, g, b, face, wallAo(z1, 1, ky0, -1));
                   });
        }
    }
    // North and south walls.
    for (int iz = 0; iz < kCells; ++iz) {
        const int ez = iz + 1;
        for (int dir = 0; dir < 2; ++dir) {
            const int dz = dir == 0 ? -1 : 1;
            const std::uint8_t face = dir == 0 ? kFaceNorth : kFaceSouth;
            const int z = dir == 0 ? iz : iz + 1;
            const int nez = ez + dz;
            greedy(kCells, ny,
                   [&](int x, int ky) -> std::uint64_t {
                       const Voxel& v = get(x + 1, ky, ez);
                       if (v.kind == 0 || v.layerSide == 0 || get(x + 1, ky, nez).kind != 0) return 0;
                       return pack(v.layerSide, v.r, v.g, v.b, v.kind, v.pad);
                   },
                   [&](int x0, int x1, int ky0, int ky1, std::uint64_t key) {
                       std::uint16_t layer;
                       std::uint8_t r, g, b, pad;
                       decode(key, layer, r, g, b, pad);
                       r = shadedByte(r, 0.8f);
                       g = shadedByte(g, 0.8f);
                       b = shadedByte(b, 0.8f);
                       const int yLow = bottomY + ky0 * vc;
                       const int yHigh = bottomY + (ky1 + 1) * vc + static_cast<int>(static_cast<std::int8_t>(pad));
                       const auto wallAo = [&](int cx, int dx, int kyBase, int dy) {
                           const int ly = kyBase + dy;
                           return aoLevel(solidAt(cx, ly, nez), solidAt(cx + dx, kyBase, nez), solidAt(cx + dx, ly, nez));
                       };
                       put(x0, yLow, z, layer, r, g, b, face, wallAo(x0 + 1, -1, ky0, -1));
                       put(x0, yHigh, z, layer, r, g, b, face, wallAo(x0 + 1, -1, ky1, 1));
                       put(x1, yHigh, z, layer, r, g, b, face, wallAo(x1, 1, ky1, 1));
                       put(x1, yLow, z, layer, r, g, b, face, wallAo(x1, 1, ky0, -1));
                   });
        }
    }
    if (!out.empty()) {
        minY = static_cast<float>(lowestVertex);
        maxY = static_cast<float>(highestVertex);
    }
    return out;
}

void LodRenderer::blendHybrid(worldgen::LodGrid& grid) { blendHybridGrid(grid); }

LodRenderer::Tile* LodRenderer::request(const TileKey& key, double priority, worldgen::LodMode mode, bool replace) {
    Tile* entry = nullptr;
    const auto found = tiles_.find(key);
    if (found != tiles_.end()) {
        Tile& existing = found->second;
        entry = &existing;
        touch(existing);
        // A newer copy is on its way (or this is not a rebuild): leave it alone. A rebuild keeps the old vertices
        // drawn until the new ones arrive, so a real/predicted change does not open a hole in the terrain.
        if (!replace || existing.building) return entry;
        existing.building = true;
    } else {
        Tile tile;
        touch(tile);
        tile.building = true;
        entry = &tiles_.emplace(key, tile).first->second;
        ++storeVersion_;  // (a new entry: the resolved lists are still right for everything else, so not invalidateLists)
    }
    shared_->building.fetch_add(1);
    const int cell = cellOf(key.level);
    const double size = tileSize(key.level);
    const int originX = static_cast<int>(std::llround(static_cast<double>(key.tx) * size));
    const int originZ = static_cast<int>(std::llround(static_cast<double>(key.tz) * size));
    auto build = std::make_shared<TileBuild>();
    build->level = key.level;
    build->tx = key.tx;
    build->tz = key.tz;
    build->epoch = shared_->epoch.load();
    build->cell = cell;
    build->originX = originX;
    build->originZ = originZ;
    build->size = size;
    build->centreX = static_cast<double>(originX) + size * 0.5;
    build->centreZ = static_cast<double>(originZ) + size * 0.5;
    build->askedFrom = std::hypot(build->centreX - shared_->camX.load(), build->centreZ - shared_->camZ.load());
    build->priority = static_cast<float>(priority);
    const int side = kCells + 3;
    build->grid.side = side;
    build->grid.columns.resize(static_cast<std::size_t>(side) * static_cast<std::size_t>(side));
    // The real chunks under this tile (none for anything but the finest cells: a coarse cell spans many chunks, and the
    // predicted surface is what it is for).
    build->hybrid = snapshotReal(key, build->real, build->baseChunkX, build->baseChunkZ, build->realSide, build->fullReal);
    build->realVersion = realVersion_;
    // The stamp of what the tile is made from, hashed from the summaries just gathered (the same hash realStampFor()
    // makes, in the same order): asking the store for it again would be a second lock and a second walk of the same
    // chunks. realStampFor() only stamps the two finest levels (a coarser tile's list is up to 18 x 18 chunks), so a
    // coarser tile keeps the 0 it always had and is made again from markTilesForChunk's exact hint instead — the two
    // sides of upload()'s comparison must agree or a tile would be dropped for ever.
    if (build->hybrid && cellOf(key.level) <= 2) {
        std::uint64_t hash = 0xcbf29ce484222325ull;
        for (const worldgen::LodSummaryPtr& summary : build->real) hash = (hash ^ (summary ? summary->version : 0)) * 0x100000001b3ull;
        build->realStamp = hash;
    }
    // How many jobs share the tile: one for every thread the pool is running, up to eight. A tile of the finest cells reads whole chunks, and two bands would read the
    // same ones again, so those are made by one job (they are also the cheap ones: about 16 microseconds a column against a hundred for a probed one).
    const int bands = mode == worldgen::LodMode::Chunk ? 1 : bands_;
    build->bandsLeft.store(bands);
    for (int b = 0; b < bands; ++b) {
        const int first = side * b / bands, last = side * (b + 1) / bands;
        pool_.submit(static_cast<float>(priority), [surface = surface_, shared = shared_, textures = textures_, build, mode, first, last] {
            const bool live = shared->epoch.load() == build->epoch;
            if (live) {
                const auto started = std::chrono::steady_clock::now();
                // A tile wholly covered by real chunks needs no predicted columns at all: the real surface fills every
                // column (and that skips the Direct/Residual probe work, which is the expensive part of a near tile).
                if (!build->fullReal) surface->gridRows(build->originX, build->originZ, build->cell, kCells, mode, build->grid, first, last - first);
                // A column whose chunk really exists is replaced by its real surface (height, block, water, tree,
                // light). A missing summary leaves the predicted column in place, so nothing is ever a hole.
                if (build->hybrid) {
                    const int gridSide = kCells + 3;
                    for (int gj = first; gj < last; ++gj) {
                        for (int gi = 0; gi < gridSide; ++gi) {
                            const int wx = build->originX + (gi - 1) * build->cell + build->cell / 2;
                            const int wz = build->originZ + (gj - 1) * build->cell + build->cell / 2;
                            const worldgen::LodChunkSummary* summary = snapshotAt(build->real.data(), build->realSide, build->baseChunkX, build->baseChunkZ, wx >> 4, wz >> 4);
                            if (summary == nullptr) continue;
                            worldgen::LodColumn real;
                            if (surface->realColumn(*summary, wx, wz, real))
                                build->grid.columns[static_cast<std::size_t>(gj) * static_cast<std::size_t>(gridSide) + static_cast<std::size_t>(gi)] = real;
                        }
                    }
                }
                shared->jobMs.fetch_add(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
                shared->jobCount.fetch_add(1);
            }
            if (build->bandsLeft.fetch_sub(1) != 1) return;  // (not the last band: the tile is meshed when they all are)
            if (build->hybrid && !build->fullReal) blendHybridGrid(build->grid);  // the last band has the whole grid; smooth the real/predicted edge
            Result r;
            r.key = TileKey{build->level, build->tx, build->tz};
            r.epoch = build->epoch;
            r.priority = build->priority;
            r.realStamp = build->realStamp;
            r.realVersion = build->realVersion;
            // The queue holds tiles that were wanted when the player was somewhere else (flying fast, or turning): one that is now a good way further off than it was is left out, so the tiles
            // that are wanted now do not wait behind it. It is asked for again if the player comes back.
            if (live && std::hypot(build->centreX - shared->camX.load(), build->centreZ - shared->camZ.load()) > build->askedFrom + 160.0 + build->size) {
                r.dropped = true;
            } else if (live) {
                // What the finished tile is made of, for the diagnostics (F3/--bench, FALCON_LOD_DEBUG_TILES).
                int realColumns = 0;
                for (const worldgen::LodColumn& column : build->grid.columns) {
                    if (column.real) ++realColumns;
                }
                build->realColumns = realColumns;
                build->totalColumns = static_cast<int>(build->grid.columns.size());
                r.hybrid = build->hybrid;
                r.fullReal = build->fullReal && realColumns == build->totalColumns;
                r.realColumns = build->realColumns;
                r.totalColumns = build->totalColumns;
                r.vertices = buildVoxels(build->grid, build->cell, textures, r.minY, r.maxY);
            }
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->done.push_back(std::move(r));
            shared->building.fetch_sub(1);
        });
    }
    return entry;
}

// ---- real chunk summaries -----------------------------------------------------------------------------------------------------------------------------------------

bool LodRenderer::snapshotReal(const TileKey& key, std::vector<worldgen::LodSummaryPtr>& out, int& baseChunkX, int& baseChunkZ, int& side, bool& full) const {
    full = false;
    // Real columns are read by every tile whose cells are not wider than a chunk (a cell is sampled in its middle, so
    // one column of one chunk stands for it, exactly as the predicted path samples the same column): Medium and Full
    // detail, levels whose cell is at most kMaxRealCell blocks. The list of summaries the tile can touch is its own
    // chunk span plus a one-cell ring, so it is gathered here rather than kept at a fixed size.
    if (cellOf(0) != 1 || cellOf(key.level) > kMaxRealCell) return false;
    const int cell = cellOf(key.level);
    const int originX = key.tx * kCells * cell, originZ = key.tz * kCells * cell;
    baseChunkX = (originX >> 4) - 1;
    baseChunkZ = (originZ >> 4) - 1;
    side = kCells * cell / 16 + 2;  // the chunks the cells are in, plus the ring
    if (side > kMaxRealSnapshotSide) return false;
    out.assign(static_cast<std::size_t>(side) * static_cast<std::size_t>(side), nullptr);
    std::lock_guard<std::mutex> lock(realMutex_);
    bool any = false;
    bool all = true;
    for (int dz = 0; dz < side; ++dz) {
        for (int dx = 0; dx < side; ++dx) {
            const auto it = realChunks_.find(ChunkPos{baseChunkX + dx, baseChunkZ + dz});
            if (it == realChunks_.end()) {
                all = false;
                continue;
            }
            out[static_cast<std::size_t>(dx + side * dz)] = it->second;
            any = true;
        }
    }
    full = any && all;
    return any;
}

std::uint64_t LodRenderer::realStampFor(const TileKey& key) const {
    // Only the tiles whose summary list is small are stamped every frame (the check in update()); a tile with a wider
    // span is made again from LodRenderer::markTilesForChunk's hint instead, which costs nothing per frame.
    if (cellOf(0) != 1 || cellOf(key.level) > 2) return 0;
    const int cell = cellOf(key.level);
    const int originX = key.tx * kCells * cell, originZ = key.tz * kCells * cell;
    const int baseChunkX = (originX >> 4) - 1, baseChunkZ = (originZ >> 4) - 1;
    const int side = kCells * cell / 16 + 2;
    std::lock_guard<std::mutex> lock(realMutex_);
    std::uint64_t hash = 0xcbf29ce484222325ull;
    bool any = false;
    for (int dz = 0; dz < side; ++dz) {
        for (int dx = 0; dx < side; ++dx) {
            const auto it = realChunks_.find(ChunkPos{baseChunkX + dx, baseChunkZ + dz});
            any = any || it != realChunks_.end();
            const std::uint64_t version = it == realChunks_.end() ? 0 : it->second->version;
            hash = (hash ^ version) * 0x100000001b3ull;
        }
    }
    return any ? hash : 0;
}

// Which tiles read a chunk of the world: a tile's grid covers its own span plus a one-cell ring, so a chunk one chunk
// past a tile's corner still stands in it. That places the tile exactly (at most four per level), which matters because
// this is called once for every summary that arrives: the fill makes thousands of them a second, and walking the whole
// store for each one (#tiles a time) was most of what the fill's drain cost.
void LodRenderer::markTilesForChunk(ChunkPos pos) {
    if (cellOf(0) != 1) return;  // (no tile reads real columns: the store is not consulted at all)
    for (int level = 0; level < kLodMaxLevels; ++level) {
        const int cell = cellOf(level);
        if (cell > kMaxRealCell) break;
        // The same limit snapshotReal has: a tile whose chunk list would be wider than kMaxRealSnapshotSide reads no real
        // columns, and marking it would only make it again for nothing.
        if (kCells * cell / 16 + 2 > kMaxRealSnapshotSide) continue;
        const int tileChunks = kCells * cell / 16;  // a tile spans this many chunks a side (level 0: two)
        // The tile indices whose [t0 - 1, t0 + tileChunks) holds this chunk: at most two, and floor() is what negative
        // tile indices need.
        const auto floorDiv = [](int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); };
        const int first = floorDiv(pos.x + 1 - tileChunks, tileChunks), last = floorDiv(pos.x + 1, tileChunks);
        const int firstZ = floorDiv(pos.z + 1 - tileChunks, tileChunks), lastZ = floorDiv(pos.z + 1, tileChunks);
        for (int tz = firstZ; tz <= lastZ; ++tz) {
            for (int tx = first; tx <= last; ++tx) {
                const auto it = tiles_.find(TileKey{level, tx, tz});
                if (it != tiles_.end()) it->second.staleReal = true;
            }
        }
    }
}

void LodRenderer::trimRealChunks(double camX, double camZ) {
    std::lock_guard<std::mutex> lock(realMutex_);
    if (realChunks_.size() <= kKeepRealSummaries) return;
    std::vector<std::pair<double, ChunkPos>> byDistance;
    byDistance.reserve(realChunks_.size());
    for (const auto& [pos, summary] : realChunks_) {
        const double dx = static_cast<double>(pos.x) * 16.0 + 8.0 - camX;
        const double dz = static_cast<double>(pos.z) * 16.0 + 8.0 - camZ;
        byDistance.emplace_back(dx * dx + dz * dz, pos);
    }
    // The furthest first; the tiles being made hold their own copies of the summaries they gathered, so one let go here
    // only means the tile made next at that place falls back to the predicted surface.
    std::sort(byDistance.begin(), byDistance.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (const auto& [distance, pos] : byDistance) {
        if (realChunks_.size() <= kKeepRealSummaries) break;
        if (realChunks_.erase(pos) > 0) ++realVersion_;
    }
}

void LodRenderer::submitRealChunk(ChunkPos pos, worldgen::LodSummaryPtr summary) {
    if (!summary) return;
    {
        std::lock_guard<std::mutex> lock(realMutex_);
        const auto it = realChunks_.find(pos);
        if (it != realChunks_.end() && it->second->version >= summary->version) return;  // an older job came back late
        realChunks_[pos] = std::move(summary);
    }
    ++realVersion_;
    markTilesForChunk(pos);
}

bool LodRenderer::hasRealChunk(ChunkPos pos) const {
    std::lock_guard<std::mutex> lock(realMutex_);
    return realChunks_.find(pos) != realChunks_.end();
}

void LodRenderer::removeRealChunk(ChunkPos pos) {
    {
        std::lock_guard<std::mutex> lock(realMutex_);
        if (realChunks_.erase(pos) == 0) return;
    }
    ++realVersion_;
    markTilesForChunk(pos);
}

void LodRenderer::clearRealChunks() {
    {
        std::lock_guard<std::mutex> lock(realMutex_);
        realChunks_.clear();
    }
    ++realVersion_;
    for (auto& [key, tile] : tiles_) {
        if (cellOf(key.level) <= kMaxRealCell) tile.staleReal = true;
    }
}

// ---- measuring ----------------------------------------------------------------------------------------------------------------------------------------------------

LodRenderer::Bench LodRenderer::bench(double camX, double camZ, int nearChunks, int radiusChunks, int detail, int threads) {
    LodSettings s;
    s.enabled = true;
    s.radiusChunks = std::clamp(radiusChunks, kLodMinChunks, kLodMaxChunks);
    s.detail = std::clamp(detail, kLodDetailLow, kLodDetailFull);
    settings_ = s;
    detail_ = detailOf(s.detail);
    const double far = static_cast<double>(s.radiusChunks) * 16.0;
    topLevel_ = 0;
    while (topLevel_ < kLodMaxLevels && static_cast<double>(cellOf(topLevel_)) * (1.0 / static_cast<double>(detail_.k)) < far) ++topLevel_;
    const double nearBlocks = static_cast<double>(nearChunks) * 16.0;
    const double zoneSpan = std::max(1.0, far - nearBlocks);
    hotBlocks_ = nearBlocks + std::clamp(zoneSpan * 0.12, 128.0, 768.0);
    mediumBlocks_ = nearBlocks + zoneSpan * 0.45;
    select(camX, camZ, nearBlocks, far);

    Bench out;
    out.tiles = static_cast<long>(wanted_.size());
    const int side = kCells + 3;
    std::vector<std::unique_ptr<TileBuild>> builds;
    builds.reserve(wanted_.size());
    for (const Wanted& w : wanted_) {
        auto build = std::make_unique<TileBuild>();
        build->level = w.key.level;
        build->tx = w.key.tx;
        build->tz = w.key.tz;
        build->cell = cellOf(w.key.level);
        const double size = tileSize(w.key.level);
        build->originX = static_cast<int>(std::llround(static_cast<double>(w.key.tx) * size));
        build->originZ = static_cast<int>(std::llround(static_cast<double>(w.key.tz) * size));
        build->grid.side = side;
        build->grid.columns.assign(static_cast<std::size_t>(side) * static_cast<std::size_t>(side), worldgen::LodColumn{});
        builds.push_back(std::move(build));
    }
    out.columns = static_cast<long>(builds.size()) * side * side;

    const int bands = std::clamp(threads, 1, 64);
    const auto started = std::chrono::steady_clock::now();
    // The rows of a tile as its bands: every thread takes the next band of the next tile, so all of them are busy to the end.
    std::atomic<std::size_t> nextBand{0};
    std::atomic<double> modeSeconds[3] = {};
    std::atomic<long> modeColumns[3] = {};
    const std::size_t bandsTotal = builds.size() * static_cast<std::size_t>(bands);
    const auto readRows = [&] {
        for (;;) {
            const std::size_t job = nextBand.fetch_add(1);
            if (job >= bandsTotal) return;
            const std::size_t t = job / static_cast<std::size_t>(bands);
            const int b = static_cast<int>(job % static_cast<std::size_t>(bands));
            TileBuild& build = *builds[t];  // (a band writes rows of its own: several jobs hold the same tile at once)
            const int first = side * b / bands, last = side * (b + 1) / bands;
            const worldgen::LodMode mode = modeFor(wanted_[t].distance, wanted_[t].key.level);
            const auto bandStarted = std::chrono::steady_clock::now();
            surface_->gridRows(build.originX, build.originZ, build.cell, kCells, mode, build.grid, first, last - first);
            const double bandSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - bandStarted).count();
            const int slot = mode == worldgen::LodMode::Direct ? 0 : (mode == worldgen::LodMode::Residual ? 1 : 2);
            modeSeconds[slot] = modeSeconds[slot].load() + bandSeconds;
            modeColumns[slot] = modeColumns[slot].load() + static_cast<long>(last - first) * side;
        }
    };
    std::vector<std::thread> workers;
    workers.reserve(static_cast<std::size_t>(bands - 1));
    for (int i = 1; i < bands; ++i) workers.emplace_back(readRows);
    readRows();
    for (std::thread& w : workers) w.join();
    out.readSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    // Then the quads of every tile.
    std::atomic<std::size_t> nextTile{0};
    std::atomic<long> vertices{0};
    const auto makeQuads = [&] {
        for (;;) {
            const std::size_t t = nextTile.fetch_add(1);
            if (t >= builds.size()) return;
            float minY = 0.0f, maxY = 0.0f;
            const std::vector<Vertex> quads = buildVoxels(builds[t]->grid, builds[t]->cell, textures_, minY, maxY);
            vertices.fetch_add(static_cast<long>(quads.size()));
        }
    };
    const auto meshStarted = std::chrono::steady_clock::now();
    workers.clear();
    for (int i = 1; i < bands; ++i) workers.emplace_back(makeQuads);
    makeQuads();
    for (std::thread& w : workers) w.join();
    out.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    out.meshSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - meshStarted).count();
    out.vertices = vertices.load();
    for (int i = 0; i < 3; ++i) {
        out.byMode[i] = modeSeconds[i].load();
        out.columnsByMode[i] = modeColumns[i].load();
    }
    wanted_.clear();
    invalidateLists();  // (the bench chose leaves and settings of its own: the next frame starts again)
    return out;
}

// ---- the GPU's side -----------------------------------------------------------------------------------------------------------------------------------------------

bool LodRenderer::allocate(std::uint32_t count, int& buffer, std::uint32_t& first) {
    if (count == 0 || count > kVerticesPerBuffer) return false;
    for (std::size_t i = 0; i < buffers_.size(); ++i) {
        for (auto it = buffers_[i].free.begin(); it != buffers_[i].free.end(); ++it) {
            if (it->second < count) continue;
            buffer = static_cast<int>(i);
            first = it->first;
            const std::uint32_t left = it->second - count;
            const std::uint32_t at = it->first + count;
            buffers_[i].free.erase(it);
            if (left > 0) buffers_[i].free[at] = left;
            return true;
        }
    }
    Buffer b;
    gl::GenBuffers(1, &b.id);
    gl::BindBuffer(gl::ARRAY_BUFFER, b.id);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(static_cast<std::size_t>(kVerticesPerBuffer) * sizeof(Vertex)), nullptr, gl::DYNAMIC_DRAW);
    b.free[count] = kVerticesPerBuffer - count;
    if (kVerticesPerBuffer == count) b.free.clear();
    buffers_.push_back(std::move(b));
    buffer = static_cast<int>(buffers_.size()) - 1;
    first = 0;
    return true;
}

void LodRenderer::release(int buffer, std::uint32_t first, std::uint32_t count) {
    auto& free = buffers_[static_cast<std::size_t>(buffer)].free;
    auto it = free.emplace(first, count).first;
    const auto next = std::next(it);
    if (next != free.end() && it->first + it->second == next->first) {  // joins the range after it
        it->second += next->second;
        free.erase(next);
    }
    if (it != free.begin()) {
        const auto before = std::prev(it);
        if (before->first + before->second == it->first) {  // and the one before
            before->second += it->second;
            free.erase(it);
        }
    }
}

void LodRenderer::upload(Result&& result) {
    const auto it = tiles_.find(result.key);
    if (it == tiles_.end()) return;  // let go of while it was being made
    Tile& tile = it->second;
    // A real summary under this tile changed while it was made (or a first one arrived): this surface is older than
    // the data now on record, so drop it. The tile keeps its old vertices (if it had any) and is asked for again —
    // the hint is set again here, so a rebuild that was dropped is not forgotten (the frame's own pass only looks for
    // the hint, since the store's version tells it whether any summary changed at all).
    // (realVersion_ has not changed since it was asked for: nothing under this tile can have moved, so the stamp needs
    // no second walk of the tile's chunks.)
    if (result.realVersion != realVersion_ && result.realStamp != realStampFor(result.key)) {
        tile.building = false;
        tile.staleReal = true;
        if (tile.state != State::Uploaded) {
            tiles_.erase(it);
            invalidateLists();
        }
        return;
    }
    if (result.dropped) {
        tile.building = false;
        // Something under it did change while it was being made: it is made again, or the tile would keep the surface it
        // had before the summary arrived. (A tile that was dropped because the camera had gone is not asked for again
        // from here: it would only be dropped for the same reason a second time, and asking for it never would.)
        if (result.realVersion != realVersion_) tile.staleReal = true;
        if (tile.state != State::Uploaded) {
            tiles_.erase(it);
            invalidateLists();
        }
        return;
    }
    const bool wasUploaded = tile.state == State::Uploaded;
    const std::uint32_t oldCount = wasUploaded ? tile.count : 0;
    const auto count = static_cast<std::uint32_t>(result.vertices.size());
    int buffer = -1;
    std::uint32_t first = 0;
    if (!allocate(count, buffer, first)) {
        tile.building = false;
        if (!wasUploaded) {  // nothing to draw (or too big for a buffer, which a tile cannot be)
            tiles_.erase(it);
            invalidateLists();
        }
        return;
    }
    gl::BindBuffer(gl::ARRAY_BUFFER, buffers_[static_cast<std::size_t>(buffer)].id);
    gl::BufferSubData(gl::ARRAY_BUFFER, static_cast<gl::GLintptr>(static_cast<std::size_t>(first) * sizeof(Vertex)), static_cast<gl::GLsizeiptr>(count * sizeof(Vertex)),
                      result.vertices.data());
    // The new vertices are in the buffer: the old range can go now, and a rebuild replaces the tile in place without
    // ever leaving a gap in the terrain.
    if (wasUploaded && oldCount > 0) release(tile.buffer, tile.first, oldCount);
    tile.buffer = buffer;
    tile.first = first;
    tile.count = count;
    tile.minY = result.minY;
    tile.maxY = result.maxY;
    tile.state = State::Uploaded;
    tile.building = false;
    tile.realStamp = result.realStamp;
    tile.hybrid = result.hybrid;
    tile.fullReal = result.fullReal;
    tile.realColumns = result.realColumns;
    tile.totalColumns = result.totalColumns;
    tile.fadeStartSec = wasUploaded ? -1.0 : nowSec_;
    if (std::getenv("FALCON_LOD_DEBUG_TILES") != nullptr) {
        falcon::log::line("lod tile level %d (%d,%d): %s, %d/%d real columns, stamp %llu\n", result.key.level, result.key.tx, result.key.tz,
                          result.hybrid ? (result.fullReal ? "full-real" : "partial") : "predicted", result.realColumns, result.totalColumns,
                          static_cast<unsigned long long>(result.realStamp));
    }
    uploadedVertices_ += count;
    if (wasUploaded) uploadedVertices_ -= oldCount;
    else {
        ++uploadedTiles_;
        invalidateDraws();  // (it is on the GPU now: what the view draws is no longer what it was)
    }
}

void LodRenderer::evict() {
    // Tiles are kept while they may be wanted again, within a budget of vertices (and of tiles, for the book-keeping); the ones not wanted for the longest go first.
    constexpr std::size_t kKeepTiles = 6000;
    constexpr std::size_t kKeepVertices = 12u * 1000u * 1000u;  // 144 MB
    if (tiles_.size() <= kKeepTiles && uploadedVertices_ <= kKeepVertices) return;
    // Ten seconds, not a hundred and twenty frames: a tile the player walked away from a moment ago is still there when
    // they walk back (a hundred and twenty frames is two seconds at 60 a second and twelve at ten, so the same walk
    // would keep a tile on one PC and rebuild it on another).
    constexpr double kKeepSeconds = 10.0;
    std::vector<std::pair<double, TileKey>> old;
    for (const auto& [key, tile] : tiles_) {
        if (tile.state == State::Uploaded && nowSec_ - tile.lastUsedSec > kKeepSeconds) old.emplace_back(tile.lastUsedSec, key);
    }
    std::sort(old.begin(), old.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    if (!old.empty()) invalidateLists();
    for (const auto& [used, key] : old) {
        if (tiles_.size() <= kKeepTiles && uploadedVertices_ <= kKeepVertices) break;
        const Tile& tile = tiles_.at(key);
        release(tile.buffer, tile.first, tile.count);
        uploadedVertices_ -= tile.count;
        --uploadedTiles_;
        tiles_.erase(key);
    }
}

void LodRenderer::update(double camX, double camZ, int nearChunks, double uploadBudgetMs) {
    const auto updateStarted = std::chrono::steady_clock::now();
    ++frame_;
    nowSec_ = std::chrono::duration<double>(std::chrono::steady_clock::now() - clockStart_).count();
    // The most tiles being made at once: past this the queue is longer than the camera can use, and the nearest are made first anyway.
    constexpr int kMaxBuilding = 1500;
    stats_.tilesBuilding = shared_->building.load();
    stats_.detailCellMin = detail_.cellMin;
    {
        std::lock_guard<std::mutex> lock(realMutex_);
        stats_.realSummaries = static_cast<int>(realChunks_.size());
    }
    if (!settings_.enabled) {
        stats_.updateMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - updateStarted).count();
        return;
    }
    const double nearBlocks = static_cast<double>(nearChunks) * 16.0;
    const double maxBlocks = static_cast<double>(settings_.radiusChunks) * 16.0;
    // Three circles: the exact near one (a little past the real chunks), the corrected middle one
    // (to 45% of the radius) and the rest, which is preliminary and therefore almost free.
    const double zoneSpan = std::max(1.0, maxBlocks - nearBlocks);
    hotBlocks_ = nearBlocks + std::clamp(zoneSpan * 0.12, 128.0, 768.0);
    mediumBlocks_ = nearBlocks + zoneSpan * 0.45;
    shared_->camX = camX;
    shared_->camZ = camZ;
    bands_ = std::clamp(static_cast<int>(pool_.activeCount()), 1, 8);  // (the pool's own lock: once a frame, not once a tile)
    // Which tiles the quadtree wants is a function of the camera's place and the settings and of nothing else, so a
    // camera that has not moved (a menu, an inventory, a player who is looking rather than walking) is not walked again:
    // the leaves are the ones it picked last frame. (Comparing the inputs exactly, not how far the camera went: the
    // split tests are continuous in the camera's place, so there is no distance below which the answer cannot change.)
    const bool sameInputs = selectValid_ && camX == selectCamX_ && camZ == selectCamZ_ && nearChunks == selectNear_ && settings_.radiusChunks == selectRadius_ && topLevel_ == selectTop_;
    if (!sameInputs) {
        select(camX, camZ, nearBlocks, maxBlocks);
        // Nearest first. The tiles come out of the quadtree in the order of its rows, and with a limit on how many are being made (below) the ones that came last, which may be the nearest, were
        // asked for last: some tiles next to the player waited for hundreds of far ones in other directions.
        std::stable_sort(wanted_.begin(), wanted_.end(), [](const Wanted& a, const Wanted& b) { return a.distance < b.distance; });
        selectValid_ = true;
        selectCamX_ = camX;
        selectCamZ_ = camZ;
        selectNear_ = nearChunks;
        selectRadius_ = settings_.radiusChunks;
        selectTop_ = topLevel_;
    }

    // Nothing has moved: the same leaves of the same quadtree, every one of them resolved, and no summary changed since
    // the last pass. Then there is nothing to ask for and the resolved list only has to be kept alive (that is what keeps
    // tiles from being let go while the camera stands still). A frame that is still while the horizon is full is then no
    // work at all, not a walk of every wanted tile through a hash map.
    const bool keysSame = wanted_.size() == wantedKeys_.size() && std::equal(wanted_.begin(), wanted_.end(), wantedKeys_.begin(), [](const Wanted& w, const TileKey& key) { return w.key == key; });
    const bool sameWanted = keysSame && wantedTiles_.size() == wanted_.size() && loopComplete_ && loopRealVersion_ == realVersion_;
    if (sameWanted) {
        for (Tile* tile : wantedTiles_) {
            if (tile != nullptr) touch(*tile);
        }
    } else {
        // Ask for what is missing: first a coarse stand-in a few levels up (cheap, and it fills the view quickly), then the tile itself.
        if (!keysSame) drawsValid_ = false;  // (other leaves: which tile stands in for which may have changed too)
        wantedTiles_.clear();
        wantedTiles_.reserve(wanted_.size());
        wantedKeys_.clear();
        wantedKeys_.reserve(wanted_.size());
        loopComplete_ = true;
        loopRealVersion_ = realVersion_;
        for (const Wanted& w : wanted_) {
            wantedKeys_.push_back(w.key);
            auto it = tiles_.find(w.key);
            if (it != tiles_.end()) {
                wantedTiles_.push_back(&it->second);
                touch(it->second);
                // A real chunk under this tile arrived, changed or went: make it again. The old vertices stay drawn until
                // the new ones are on the GPU (request() with replace), so this is a swap, not a hole. (`staleReal` is put
                // exactly by markTilesForChunk when a summary arrives, and again by upload() when a rebuild had to be
                // dropped, so the hint alone is enough: the versions were compared every frame for every tile to catch
                // the dropped one, which was a lock and a walk of the tile's chunks a tile a frame.)
                if (it->second.staleReal && !it->second.building && it->second.state == State::Uploaded) {
                    const int zone = zoneOf(w.distance);
                    const double zoneBase = zone == 0 ? 0.0 : (zone == 1 ? 2.0e7 : 4.0e7);
                    it->second.staleReal = false;
                    request(w.key, zoneBase + 2.0e6 + w.distance, modeFor(w.distance, w.key.level), true);
                }
                continue;
            }
            if (shared_->building.load() >= kMaxBuilding) {
                loopComplete_ = false;  // (the rest is asked for on the next frame)
                wantedTiles_.push_back(nullptr);
                continue;
            }
            // The zones order the queue: near stand-in, near tile, middle stand-in, middle tile, far.
            const int zone = zoneOf(w.distance);
            const double zoneBase = zone == 0 ? 0.0 : (zone == 1 ? 2.0e7 : 4.0e7);
            const int standInLevel = std::min(w.key.level + 3, topLevel_);
            if (standInLevel > w.key.level) {
                const int shift = standInLevel - w.key.level;
                const TileKey standIn{standInLevel, w.key.tx >> shift, w.key.tz >> shift};
                auto s = tiles_.find(standIn);
                // A coarse stand-in is only there to fill the gap for a moment: the interpolated preliminary surface is the cheapest thing that looks like the place, and it is
                // ready at once. (It is only ever drawn when nothing of the leaf itself exists, see render().)
                if (s == tiles_.end()) request(standIn, zoneBase + w.distance * 0.001, worldgen::LodMode::Approximate);
                else touch(s->second);
            }
            wantedTiles_.push_back(request(w.key, zoneBase + 2.0e6 + w.distance, modeFor(w.distance, w.key.level)));
        }
    }

    // Where the camera will be in two seconds (at most six chunks on): the tiles that place will want that are not there yet are asked for too, after everything the camera wants now.
    {
        const auto now = std::chrono::steady_clock::now();
        const double dt = std::chrono::duration<double>(now - lastCamTime_).count();
        if (haveLastCam_ && dt > 1.0e-3 && dt < 0.5) {
            const double blend = std::min(1.0, dt * 4.0);  // (about a quarter of a second to follow a change)
            velocityX_ += ((camX - lastCamX_) / dt - velocityX_) * blend;
            velocityZ_ += ((camZ - lastCamZ_) / dt - velocityZ_) * blend;
        } else if (!haveLastCam_ || dt >= 0.5) {
            velocityX_ = velocityZ_ = 0.0;
        }
        haveLastCam_ = true;
        lastCamX_ = camX;
        lastCamZ_ = camZ;
        lastCamTime_ = now;
        double aheadX = velocityX_ * 2.0, aheadZ = velocityZ_ * 2.0;
        const double length = std::hypot(aheadX, aheadZ);
        if (length > 96.0) aheadX *= 96.0 / length, aheadZ *= 96.0 / length;
        if (length > 6.0) {
            std::vector<Wanted> current = std::move(wanted_);
            select(camX + aheadX, camZ + aheadZ, nearBlocks, maxBlocks);
            std::vector<Wanted> ahead = std::move(wanted_);
            wanted_ = std::move(current);
            for (const Wanted& w : ahead) {
                if (shared_->building.load() >= kMaxBuilding) break;
                if (tiles_.count(w.key) == 0) request(w.key, 9.0e7 + w.distance, modeFor(w.distance, w.key.level));
            }
        }
    }

    // Finished tiles onto the GPU, for no longer than the budget.
    const auto started = std::chrono::steady_clock::now();
    for (;;) {
        Result r;
        {
            std::lock_guard<std::mutex> lock(shared_->mutex);
            if (shared_->done.empty()) break;
            // The nearest tile first, not whichever band happened to finish last: the budget is small
            // and the near circle is what must be on the GPU.
            std::size_t best = 0;
            for (std::size_t i = 1; i < shared_->done.size(); ++i) {
                if (shared_->done[i].priority < shared_->done[best].priority) best = i;
            }
            r = std::move(shared_->done[best]);
            if (best + 1 != shared_->done.size()) shared_->done[best] = std::move(shared_->done.back());
            shared_->done.pop_back();
        }
        if (r.epoch == shared_->epoch.load()) upload(std::move(r));
        if (std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count() > uploadBudgetMs) break;
    }
    if ((frame_ & 31) == 0) {
        evict();
        trimRealChunks(camX, camZ);
    }
    stats_.tilesBuilding = shared_->building.load();
    stats_.updateMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - updateStarted).count();
    stats_.jobCount = shared_->jobCount.load();
    stats_.jobMs = stats_.jobCount > 0 ? shared_->jobMs.load() / static_cast<double>(stats_.jobCount) : 0.0;
    stats_.workers = static_cast<int>(pool_.activeCount());
}

// ---- drawing ------------------------------------------------------------------------------------------------------------------------------------------------------

void LodRenderer::render(const Matrix4f& view, float fovDegrees, float aspect, double camX, double camY, double camZ, int nearChunks, const std::array<float, 3>& fogColor,
                         const std::array<float, 2>& envFog, gl::GLuint lightmapTexture, int fogNearChunks, int holeChunkX, int holeChunkZ, int holeRadius2) {
    const auto drawStarted = std::chrono::steady_clock::now();
    stats_.tilesDrawn = 0;
    stats_.trianglesDrawn = 0;
    stats_.levels = 0;
    stats_.realTilesDrawn = 0;
    stats_.fullRealTilesDrawn = 0;
    stats_.partialRealTilesDrawn = 0;
    stats_.predictedTilesDrawn = 0;
    stats_.realColumnsDrawn = 0;
    stats_.totalColumnsDrawn = 0;
    stats_.realVerticesDrawn = 0;
    stats_.predictedVerticesDrawn = 0;
    stats_.tilesLoaded = uploadedTiles_;
    stats_.megabytes = static_cast<double>(uploadedVertices_) * sizeof(Vertex) / 1048576.0;
    if (!settings_.enabled || wanted_.empty()) {
        stats_.drawMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - drawStarted).count();
        return;
    }

    const double nearBlocks = static_cast<double>(nearChunks) * 16.0;
    const double maxBlocks = static_cast<double>(settings_.radiusChunks) * 16.0;
    // Its own depth range: the nearest LOD is about where the chunks end, so the near plane can be far from the eyes, and the ratio stays small.
    const float nearPlane = std::max(2.0f, static_cast<float>(nearBlocks * 0.4));
    const float farPlane = static_cast<float>(maxBlocks * 1.5 + 4096.0);
    const Matrix4f viewProj = perspective(fovDegrees, aspect, nearPlane, farPlane) * view;
    const Frustum frustum = extractFrustum(viewProj);

    std::vector<Draw>& draws = draws_;  // (kept between frames: the draw list is filled without allocating)
    constexpr double kTileFadeSeconds = 0.45;
    const auto fadeOf = [&](const Tile* tile) -> float {
        if (tile->fadeStartSec < 0.0) return 1.0f;
        return static_cast<float>(std::clamp((nowSec_ - tile->fadeStartSec) / kTileFadeSeconds, 0.0, 1.0));
    };
    // Which tiles stand in for which lives in the store, not in the camera: while the wanted leaves and the store are the
    // same as when the list was made, the list is still right — only the frustum test and the uniforms are per frame
    // (a frame that rebuilt it walked every wanted tile through the map again, 0.2 ms of a 3.5 ms frame).
    if (!drawsValid_ || drawsVersion_ != storeVersion_) {
        draws.clear();
        // The tiles under `key` that are on the GPU, down to `depth` levels finer (the nearest ones: a tile that is there is not looked under). True if there was any.
        const auto addFinerTiles = [&](const TileKey& key, int depth, const auto& self) -> bool {
            if (key.level == 0 || depth == 0) return false;
            bool any = false;
            for (int b = 0; b < 2; ++b) {
                for (int a = 0; a < 2; ++a) {
                    const TileKey child{key.level - 1, key.tx * 2 + a, key.tz * 2 + b};
                    const auto it = tiles_.find(child);
                    if (it != tiles_.end() && it->second.state == State::Uploaded) {
                        touch(it->second);  // (kept: it is on the screen)
                        any = true;
                        if (it->second.drawnFrame != frame_) {  // (a stand-in may serve several leaves: each tile is drawn once)
                            it->second.drawnFrame = frame_;
                            draws.push_back({&it->second, child, 0.0f, false});
                        }
                    } else if (self(child, depth - 1, self)) {
                        any = true;
                    }
                }
            }
            return any;
        };
        for (const Wanted& w : wanted_) {
            TileKey key = w.key;
            float bias = 0.0f;
            Tile* tile = nullptr;
            for (;;) {
                const auto it = tiles_.find(key);
                if (it != tiles_.end() && it->second.state == State::Uploaded) {
                    tile = &it->second;
                    break;
                }
                // A stand-in is only drawn once nothing of this leaf is being made: a coarse tile at the same place, five centimetres off, is a coarser picture of the same ground
                // and the two would change places back and forth while the leaf is built. Until the leaf is there the finer tiles that are stay (addFinerTiles), which is the ground
                // as it was drawn a moment ago.
                if (key == w.key && it != tiles_.end()) break;
                if (key.level >= topLevel_) break;
                // A coarser tile stands in, slightly biased to avoid z-fighting while maintaining true world elevation:
                ++key.level;
                key.tx >>= 1;
                key.tz >>= 1;
                bias = 0.05f;
            }
            // Nothing of this size or coarser is there yet: the finer tiles that are (the leaf was one tile when the camera was somewhere else, and its four were drawn: until the one
            // that replaces them is made they stay, instead of a hole that shows the sky for the length of a build).
            if (tile == nullptr) {
                addFinerTiles(w.key, 3, addFinerTiles);
                continue;
            }
            if (tile->drawnFrame == frame_) continue;
            tile->drawnFrame = frame_;
            // A newly finished tile fades in over its coarser parent instead of popping into place.
            if (fadeOf(tile) < 1.0f && key.level < topLevel_) {
                TileKey parentKey{key.level + 1, key.tx >> 1, key.tz >> 1};
                const auto pit = tiles_.find(parentKey);
                if (pit != tiles_.end() && pit->second.state == State::Uploaded && pit->second.drawnFrame != frame_) {
                    pit->second.drawnFrame = frame_;
                    touch(pit->second);
                    draws.push_back({&pit->second, parentKey, 0.05f, true});
                }
            }
            draws.push_back({tile, key, bias, false});
        }
        // A coarser tile that stands in for a leaf whose own tile is not there yet covers the leaf's brothers too, and they may have their tiles: both were drawn, nearly in the same plane (the
        // coarse one 0.05 lower), and the two fought over every pixel (flicker, and the coarse hills showing through the fine ground). A tile with a tile above it is not drawn: the area changes
        // from the coarse tile to the fine ones when all of them are there.
        // (a tile drawn this frame has drawnFrame == frame_: a coarser tile in draws is one with that mark, so this needs no
        // temporary set and no allocation for every draw)
        std::erase_if(draws, [&](const Draw& d) {
            if (d.underlay || (d.tile->fadeStartSec >= 0.0 && fadeOf(d.tile) < 1.0f)) return false;
            TileKey up = d.key;
            while (up.level < topLevel_) {
                ++up.level;
                up.tx >>= 1;
                up.tz >>= 1;
                const auto it = tiles_.find(up);
                if (it != tiles_.end() && it->second.drawnFrame == frame_) return true;
            }
            return false;
        });
        std::sort(draws.begin(), draws.end(), [](const Draw& a, const Draw& b) { return a.tile->buffer < b.tile->buffer; });
        drawsValid_ = true;
        drawsVersion_ = storeVersion_;
    }

    program_.use();
    models_.bindTextures(0);  // the block pictures on unit 0, the light map on unit 2 (as the chunks' shader has them)
    gl::Uniform1i(uTex_, 0);
    gl::ActiveTexture(gl::TEXTURE0 + 2);
    gl::BindTexture(gl::TEXTURE_2D, lightmapTexture);
    gl::ActiveTexture(gl::TEXTURE0);
    gl::Uniform1i(uLightmap_, 2);
    gl::UniformMatrix4fv(uViewProj_, 1, 0, viewProj.m.data());
    const auto [fogStart, fogEnd] = fogRange(settings_.radiusChunks, fogNearChunks >= 0 ? fogNearChunks : nearChunks);  // (a zoom's chunks reach further: the haze starts where they end)
    gl::Uniform3f(uFogColor_, fogColor[0], fogColor[1], fogColor[2]);
    gl::Uniform2f(uFogRange_, fogStart, fogEnd);
    gl::Uniform2f(uEnvFog_, envFog[0], envFog[1]);
    gl::Uniform2f(uHoleOrigin_, static_cast<float>(holeChunkX * 16 - camX), static_cast<float>(holeChunkZ * 16 - camZ));
    gl::Uniform1f(uHoleRadius2_, holeRadius2 >= 0 ? static_cast<float>(holeRadius2) : -1.0f);
    gl::Enable(gl::DEPTH_TEST);
    gl::DepthFunc(gl::LEQUAL);
    gl::DepthMask(1);
    gl::Disable(gl::CULL_FACE);  // (the edge walls and the far sides of valleys are seen from either side)
    gl::Disable(gl::BLEND);
    gl::BindVertexArray(vao_);
    int bound = -1;
    int levelsSeen = 0;
    float currentFade = 1.0f;
    gl::Uniform1f(uTileFade_, 1.0f);
    const auto drawOne = [&](const Draw& d, float fade) {
        // (Also the finer tiles that stand in for a leaf this frame, which are not in the wanted list: they are on the
        // screen, so they must not be let go while the list is only rebuilt when something changes.)
        touch(*d.tile);
        const float size = static_cast<float>(tileSize(d.key.level));
        const double ox = static_cast<double>(d.key.tx) * static_cast<double>(size), oz = static_cast<double>(d.key.tz) * static_cast<double>(size);
        const float rx = static_cast<float>(ox - camX), rz = static_cast<float>(oz - camZ);
        const float ry = static_cast<float>(-camY) - d.bias;
        if (!frustum.mayContain({rx, d.tile->minY + ry, rz}, {rx + size, d.tile->maxY + ry, rz + size})) return;
        if (d.tile->buffer != bound) {
            bound = d.tile->buffer;
            gl::BindBuffer(gl::ARRAY_BUFFER, buffers_[static_cast<std::size_t>(bound)].id);
            gl::VertexAttribPointer(0, 4, gl::SHORT, 0, sizeof(Vertex), nullptr);
            gl::VertexAttribPointer(1, 4, gl::UNSIGNED_BYTE, 1, sizeof(Vertex), reinterpret_cast<const void*>(8));
        }
        gl::Uniform3f(uOffset_, rx, ry, rz);
        gl::Uniform1f(uCell_, static_cast<float>(cellOf(d.key.level)));
        if (fade != currentFade) {
            currentFade = fade;
            gl::Uniform1f(uTileFade_, fade);
        }
        const std::uint32_t quads = d.tile->count / 4;
        if (gl::DrawElementsBaseVertex != nullptr) {
            gl::DrawElementsBaseVertex(gl::TRIANGLES, static_cast<gl::GLsizei>(quads * 6), gl::UNSIGNED_INT, nullptr, static_cast<gl::GLint>(d.tile->first));
        } else {
            // OpenGL 3.1 has no base-vertex draw: point the two attributes at where the tile's vertices start instead (the buffer is bound above).
            const auto at = [&](std::size_t offset) {
                return reinterpret_cast<const void*>(static_cast<std::uintptr_t>(d.tile->first) * sizeof(Vertex) + offset);
            };
            gl::VertexAttribPointer(0, 4, gl::SHORT, 0, sizeof(Vertex), at(0));
            gl::VertexAttribPointer(1, 4, gl::UNSIGNED_BYTE, 1, sizeof(Vertex), at(8));
            gl::DrawElements(gl::TRIANGLES, static_cast<gl::GLsizei>(quads * 6), gl::UNSIGNED_INT, nullptr);
        }
        ++stats_.tilesDrawn;
        stats_.trianglesDrawn += static_cast<long>(quads) * 2;
        if (d.tile->realColumns > 0) {
            ++stats_.realTilesDrawn;
            if (d.tile->fullReal) ++stats_.fullRealTilesDrawn;
            else ++stats_.partialRealTilesDrawn;
            stats_.realColumnsDrawn += d.tile->realColumns;
            stats_.totalColumnsDrawn += d.tile->totalColumns;
            stats_.realVerticesDrawn += d.tile->count;
        } else {
            ++stats_.predictedTilesDrawn;
            stats_.predictedVerticesDrawn += d.tile->count;
        }
        levelsSeen |= 1 << d.key.level;
    };
    // Solid tiles first, then the ones finishing their fade-in, blended over the parent/background they are replacing.
    for (const Draw& d : draws) {
        const float fade = d.underlay ? 1.0f : fadeOf(d.tile);
        if (fade >= 1.0f) drawOne(d, 1.0f);
    }
    bool anyFading = false;
    for (const Draw& d : draws) {
        if (!d.underlay && fadeOf(d.tile) < 1.0f) {
            anyFading = true;
            break;
        }
    }
    if (anyFading) {
        gl::Enable(gl::BLEND);
        gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);
        for (const Draw& d : draws) {
            if (d.underlay) continue;
            const float fade = fadeOf(d.tile);
            if (fade < 1.0f) drawOne(d, fade);
        }
        gl::Disable(gl::BLEND);
        if (currentFade != 1.0f) {
            currentFade = 1.0f;
            gl::Uniform1f(uTileFade_, 1.0f);
        }
    }
    for (int l = 0; l < 31; ++l) stats_.levels += (levelsSeen >> l) & 1;
    gl::BindVertexArray(0);
    stats_.drawMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - drawStarted).count();
}

}  // namespace falcon
