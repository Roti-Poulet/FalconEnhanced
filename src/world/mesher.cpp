#include "falcon/world/mesher.hpp"

#include "falcon/shaderpacks/iris_blocks.hpp"

#include "falcon/world/block_position.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace falcon {
namespace {

constexpr int kPad = 18;  // the section plus a one block border on every side
constexpr int kPadVolume = kPad * kPad * kPad;

// A section and its borders as one flat array, so the mesher never has to ask which section a block is in.
struct Padded {
    std::array<Block, kPadVolume> blocks;
    std::array<std::uint16_t, kPadVolume> flags;  // StateInfo::flags of every block
    std::array<std::uint8_t, kPadVolume> light;   // sky light << 4 | block light of every cell
    [[nodiscard]] int skyAt(int x, int y, int z) const { return light[static_cast<std::size_t>(idx(x, y, z))] >> 4; }
    [[nodiscard]] int blockLightAt(int x, int y, int z) const { return light[static_cast<std::size_t>(idx(x, y, z))] & 15; }
    [[nodiscard]] static constexpr int idx(int x, int y, int z) { return (y + 1) * kPad * kPad + (z + 1) * kPad + (x + 1); }  // each -1..16
    [[nodiscard]] Block at(int x, int y, int z) const { return blocks[static_cast<std::size_t>(idx(x, y, z))]; }
    [[nodiscard]] bool opaque(int x, int y, int z) const { return (flags[static_cast<std::size_t>(idx(x, y, z))] & kStateOpaqueCube) != 0; }
    [[nodiscard]] std::uint16_t flagsAt(int x, int y, int z) const { return flags[static_cast<std::size_t>(idx(x, y, z))]; }
};

// For one axis, how neighbour -1, 0 and +1 map into the padded array: where it starts there, how many blocks it
// covers, and where in the neighbour those blocks start.
struct AxisSpan {
    int padStart;
    int count;
    int srcStart;
};
constexpr AxisSpan kSpans[3] = {{0, 1, 15}, {1, 16, 0}, {17, 1, 0}};

void fillPadded(const SectionNeighborhood& around, const BlockRegistry& registry, const BlockRenderProvider& models, bool cutoutLeaves, Padded& out) {
    for (int dz = -1; dz <= 1; ++dz) {
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                const SectionPtr& s = around.sections[static_cast<std::size_t>(SectionNeighborhood::slot(dx, dy, dz))];
                const AxisSpan sx = kSpans[dx + 1];
                const AxisSpan sy = kSpans[dy + 1];
                const AxisSpan sz = kSpans[dz + 1];
                for (int y = 0; y < sy.count; ++y) {
                    for (int z = 0; z < sz.count; ++z) {
                        const std::size_t base = static_cast<std::size_t>((sy.padStart + y) * kPad * kPad + (sz.padStart + z) * kPad + sx.padStart);
                        Block* row = out.blocks.data() + base;
                        if (!s) {
                            std::fill_n(row, sx.count, Block::Air);
                        } else {
                            s->copyRow(sx.srcStart, sy.srcStart + y, sz.srcStart + z, sx.count, row);
                        }
                        std::uint16_t* flagRow = out.flags.data() + base;
                        if (!s || s->isUniform()) {
                            const std::uint16_t f = registry.state(s ? s->uniform : Block::Air).flags;
                            std::fill_n(flagRow, sx.count, f);
                        } else {
                            for (int i = 0; i < sx.count; ++i) flagRow[i] = registry.state(row[i]).flags;
                        }
                    }
                }
            }
        }
    }
    if (!cutoutLeaves) {
        // Fast graphics makes leaves opaque full cubes for meshing purposes as
        // well as for their texture. This lets neighboring leaves hide each
        // other's faces and gives the same solid forest silhouette as vanilla.
        for (std::size_t i = 0; i < out.blocks.size(); ++i) {
            if (models.render(out.blocks[i]).leaves) out.flags[i] = static_cast<std::uint16_t>(out.flags[i] | kStateOpaqueCube);
        }
    }
}

// The light of the padded cells, from the light of the chunks around the section (full sky light where there is none yet).
void fillLight(const SectionNeighborhood& around, int originY, Padded& out) {
    for (int z = -1; z <= 16; ++z) {
        const int dcz = z < 0 ? -1 : (z > 15 ? 1 : 0);
        for (int x = -1; x <= 16; ++x) {
            const int dcx = x < 0 ? -1 : (x > 15 ? 1 : 0);
            const ChunkLight* chunk = around.lights[static_cast<std::size_t>((dcx + 1) + 3 * (dcz + 1))].get();
            for (int y = -1; y <= 16; ++y) {
                int sky = 15, block = 0;
                if (chunk != nullptr) {
                    sky = chunk->skyAt(x & 15, originY + y, z & 15);
                    block = chunk->blockAt(x & 15, originY + y, z & 15);
                }
                out.light[static_cast<std::size_t>(Padded::idx(x, y, z))] = static_cast<std::uint8_t>((sky << 4) | block);
            }
        }
    }
}

// How each cube face's mask is laid out. The mask's fast axis is `a`, its slow axis is `b`, the face is perpendicular
// to `n`.
struct FaceSetup {
    int n, a, b;   // axes: 0 = x, 1 = y, 2 = z
    int normal;    // +1 or -1 along n
};
constexpr FaceSetup kFaces[kFaceCount] = {
    /* east  +X */ {0, 2, 1, +1},
    /* west  -X */ {0, 2, 1, -1},
    /* up    +Y */ {1, 0, 2, +1},
    /* down  -Y */ {1, 0, 2, -1},
    /* south +Z */ {2, 0, 1, +1},
    /* north -Z */ {2, 0, 1, -1},
};

// The four corners of a face, counter-clockwise seen from outside, as min (0) or max (1) of the box on each axis.
constexpr int kFaceCorners[kFaceCount][4][3] = {
    /* east  */ {{1, 1, 1}, {1, 0, 1}, {1, 0, 0}, {1, 1, 0}},
    /* west  */ {{0, 1, 0}, {0, 0, 0}, {0, 0, 1}, {0, 1, 1}},
    /* up    */ {{0, 1, 0}, {0, 1, 1}, {1, 1, 1}, {1, 1, 0}},
    /* down  */ {{0, 0, 1}, {0, 0, 0}, {1, 0, 0}, {1, 0, 1}},
    /* south */ {{0, 1, 1}, {0, 0, 1}, {1, 0, 1}, {1, 1, 1}},
    /* north */ {{1, 1, 0}, {1, 0, 0}, {0, 0, 0}, {0, 1, 0}},
};
constexpr int kStep[kFaceCount][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};

// The picture coordinates (in blocks) that a point of the section has on a face, so that textures line up across blocks.
void naturalUv(int face, double x, double y, double z, double& u, double& v) {
    switch (face) {
        case kDown: u = x; v = 16 - z; break;
        case kUp: u = x; v = z; break;
        case kNorth: u = 16 - x; v = 16 - y; break;
        case kSouth: u = x; v = 16 - y; break;
        case kWest: u = z; v = 16 - y; break;
        default: u = 16 - z; v = 16 - y; break;  // east
    }
}

// std::lround (to the nearest, halves away from zero) for the small numbers of a mesh, without a call into the maths library for every part of every vertex.
inline int roundSmall(double v) {
    const int whole = static_cast<int>(v);
    const double rest = v - whole;
    return whole + static_cast<int>(rest >= 0.5) - static_cast<int>(rest <= -0.5);
}

std::int16_t q(double v) { return static_cast<std::int16_t>(roundSmall(v * kMeshScale)); }

// A position, quantized to the section's 1/1024 block. A model's 0.001- or 0.002-unit offsets (the thin caps of bars, the underside
// of a snow layer) are far below one unit, so rounding would put them exactly on the block's boundary, coplanar with the face next
// to them: they z-fight. A coordinate that is not exactly on a block boundary but rounds to one is kept one unit away from it.
std::int16_t qPos(double v) {
    const double scaled = v * kMeshScale;
    const int rounded = roundSmall(scaled);
    const bool onBlockEdge = rounded % kMeshScale == 0;
    const bool exactlyThere = std::abs(scaled - static_cast<double>(rounded)) < 1e-9;
    const int nudged = onBlockEdge && !exactlyThere ? rounded + (scaled > static_cast<double>(rounded) ? 1 : -1) : rounded;
    return static_cast<std::int16_t>(nudged);
}

MeshVertex makeVertex(double x, double y, double z, int layer, double u, double v, std::uint32_t rgb, float shade, int sky = 255, int blockLight = 0) {  // sky and blockLight 0..255
    MeshVertex m{};
    m.x = qPos(x);
    m.y = qPos(y);
    m.z = qPos(z);
    m.layer = static_cast<std::int16_t>(layer);
    m.u = q(u);
    m.v = q(v);
    m.r = static_cast<std::uint8_t>((rgb >> 16) & 0xFF);
    m.g = static_cast<std::uint8_t>((rgb >> 8) & 0xFF);
    m.b = static_cast<std::uint8_t>(rgb & 0xFF);
    m.shade = static_cast<std::uint8_t>(roundSmall(std::clamp(shade, 0.0f, 1.0f) * 255.0f));
    m.sky = static_cast<std::uint8_t>(std::clamp(sky, 0, 255));
    m.block = static_cast<std::uint8_t>(std::clamp(blockLight, 0, 255));
    m.unused1 = 0;
    return m;
}

std::vector<MeshVertex>& listFor(SectionMesh& mesh, RenderType type) {
    switch (type) {
        case RenderType::Cutout: return mesh.cutout;
        case RenderType::Translucent: return mesh.translucent;
        default: return mesh.opaque;
    }
}

std::vector<std::uint16_t>& idsFor(SectionMesh& mesh, RenderType type) {
    switch (type) {
        case RenderType::Cutout: return mesh.cutoutIds;
        case RenderType::Translucent: return mesh.translucentIds;
        default: return mesh.opaqueIds;
    }
}

// Notes which way the quad just added to the list of `type` faces (a Face, or kAnyFacing for a quad that is not square to an axis).
void tagQuad(SectionMesh& mesh, RenderType type, int facing) {
    std::vector<std::uint8_t>& faces = type == RenderType::Cutout ? mesh.cutoutFace : type == RenderType::Translucent ? mesh.translucentFace : mesh.opaqueFace;
    faces.push_back(static_cast<std::uint8_t>(facing));
}

// ---------------------------------------------------------------------------------------------------------------
// The game picks between alternative models with a Java LCG seeded from the block position; the same here so that
// the pattern of rotated grass tops is the game's.
struct LegacyRandom {
    std::int64_t seed = 0;
    void setSeed(std::int64_t s) { seed = (s ^ 0x5DEECE66DLL) & ((1LL << 48) - 1); }
    int next(int bits) {
        seed = (seed * 0x5DEECE66DLL + 0xBLL) & ((1LL << 48) - 1);
        return static_cast<int>(seed >> (48 - bits));
    }
    int nextInt(int bound) {
        if ((bound & -bound) == bound) return static_cast<int>((static_cast<std::int64_t>(bound) * static_cast<std::int64_t>(next(31))) >> 31);
        int bits, val;
        do {
            bits = next(31);
            val = bits % bound;
        } while (static_cast<std::int32_t>(static_cast<std::uint32_t>(bits - val) + static_cast<std::uint32_t>(bound - 1)) < 0);
        return val;
    }
};

// ---------------------------------------------------------------------------------------------------------------

// A face of the cube pass as the greedy merge compares it: how it looks (light, picture, colour,
// way of drawing) and the id its block has in the pack. Two blocks that look alike but carry
// different ids (leaves and a plain block of the same picture) must not merge into one quad.
struct MaskValue {
    std::uint64_t look = 0;
    std::uint64_t overlay = 0;  // 0: none; else the layer, colour and way of drawing of a second picture on the same face, laid out as in `look`
    std::uint16_t entityId = 0;
    // For a face whose light changes across one of its two directions only: `look` holds the light of the corners on the low side of that direction, `high`
    // the light of the other side. Such faces merge along the other direction, where nothing changes, so the merged quad is shaded exactly as they were.
    std::uint32_t high = 0;
    std::uint8_t varies = 0;  // 0: flat (merges both ways), 1: changes along b (merges along a), 2: changes along a (merges along b)
    bool operator==(const MaskValue&) const = default;
};

struct Mesher {
    const BlockRenderProvider& models;
    const BlockRegistry& registry;
    const Padded& padded;
    SectionMesh& mesh;
    int ox, oy, oz;
    std::array<const StateRender*, kSectionVolume> state;
    const std::shared_ptr<const BiomeGrid>* biomes = nullptr;  // the 3x3 chunks around the section
    TintGrid tints;
    bool tintsReady = false;
    bool smooth = true;  // the Smooth Lighting option: per-corner light and ambient occlusion, or flat per-face light
    bool cutoutLeaves = true;  // the Leaves option: see-through (Cutout) leaves, or solid (Opaque) ones
    bool mergeVariants = false;  // the Merge Block Variants option (StateRender::mergeFaces)

    // The tint colour a face of this state has in column (x, z) of the section: from the biomes, made on first use.
    [[nodiscard]] std::uint32_t tint(const StateRender& s, int x, int z) {
        if (static_cast<TintSource>(s.tintSource) == TintSource::Constant) return s.tintConstant;
        if (static_cast<TintSource>(s.tintSource) == TintSource::None) return 0xFFFFFF;
        if (!tintsReady) {
            tintsReady = true;
            if (biomes == nullptr || !models.fillTints(biomes, ox, oy, oz, tints)) {  // no biomes: the same colour everywhere
                StateRender probe;
                const auto flat = [&](TintSource source, std::array<std::uint32_t, 256>& out) {
                    probe.tintSource = static_cast<std::uint8_t>(source);
                    out.fill(models.tintColor(probe, ox, oy, oz));
                };
                flat(TintSource::Grass, tints.grass);
                flat(TintSource::Foliage, tints.foliage);
                flat(TintSource::DryFoliage, tints.dryFoliage);
                flat(TintSource::Water, tints.water);
            }
        }
        const std::size_t i = static_cast<std::size_t>(z * 16 + x);
        switch (static_cast<TintSource>(s.tintSource)) {
            case TintSource::Grass: return tints.grass[i];
            case TintSource::Foliage: return tints.foliage[i];
            case TintSource::DryFoliage: return tints.dryFoliage[i];
            case TintSource::Water: return tints.water[i];
            default: return 0xFFFFFF;
        }
    }

    [[nodiscard]] bool sameBlock(Block a, Block b) const { return registry.state(a).block == registry.state(b).block; }

    // Whether the block of a padded cell is a leaves block, asked lazily and only for cells a leaf face really meets: two kinds
    // of leaf (oak next to birch, say) hide each other's faces as two of the same kind do, and a forest of several kinds
    // would otherwise keep every face between them. (Glass and the rest still cull against their own block only.)
    std::array<std::int8_t, kPadVolume> leavesCache_{};  // -1 unknown, 0 no, 1 yes
    [[nodiscard]] bool leavesAt(int x, int y, int z) {
        std::int8_t& known = leavesCache_[static_cast<std::size_t>(Padded::idx(x, y, z))];
        if (known < 0) known = models.render(padded.blocks[static_cast<std::size_t>(Padded::idx(x, y, z))]).leaves ? 1 : 0;
        return known != 0;
    }

    // ---- light ----
    // One corner of a face, as the game's BlockModelLighter.prepareQuadAmbientOcclusion works it out. Around the corner are four
    // cells: `center` (where the face's light is measured), the two beside it (sides a and b, `ax..` and `bx..` away from the centre)
    // and the one diagonal between them. Their light is added up (0..60 for each kind) and so is how many of them are full cubes
    // (0..4: the ambient occlusion, each darkening the corner by a fifth).
    //  - A cell with no light at all (solid, or a dark hole) takes the centre's light instead: it must not darken the corner.
    //  - The diagonal cell only counts when the corner is open to it: when the cell one step further out along the face's normal
    //    `n` beside either side is light-permeable. Otherwise the first side stands in for it.
    //  - What shades (0.2 instead of 1) is a cell whose collision shape is a full block - leaves, glass and ice shade their
    //    neighbours too - while what blocks light is a solid, opaque cube.
    struct Corner {
        int sky = 15 * 4, block = 0, ao = 0;
        bool operator==(const Corner&) const = default;
    };
    [[nodiscard]] bool shadesCell(int x, int y, int z) const { return (padded.flagsAt(x, y, z) & kStateFullCollision) != 0; }
    [[nodiscard]] Corner corner(int fx, int fy, int fz, int ax, int ay, int az, int bx, int by, int bz, const int* n) const {
        const int sky0 = padded.skyAt(fx, fy, fz), blk0 = padded.blockLightAt(fx, fy, fz);
        if (!smooth) {  // flat lighting: every corner is the light of the cell in front of the face, no occlusion
            return {sky0 * 4, blk0 * 4, 0};
        }
        const int s1[3] = {fx + ax, fy + ay, fz + az};
        const int s2[3] = {fx + bx, fy + by, fz + bz};
        // The diagonal cell, or the first side when the corner is closed to it. (The cells one step further out can lie beyond the one
        // cell of padding round the section, for a face on its edge: not known, so taken as open.)
        const auto permeable = [&](const int* cell) {
            const int x = cell[0] + n[0], y = cell[1] + n[1], z = cell[2] + n[2];
            return x < -1 || x > 16 || y < -1 || y > 16 || z < -1 || z > 16 || !padded.opaque(x, y, z);
        };
        const bool open = permeable(s1) || permeable(s2);
        const int d[3] = {open ? fx + ax + bx : s1[0], open ? fy + ay + by : s1[1], open ? fz + az + bz : s1[2]};
        const int* cells[3] = {s1, s2, d};
        Corner c;
        c.sky = sky0;
        c.block = blk0;
        c.ao = shadesCell(fx, fy, fz) ? 1 : 0;
        for (const int* cell : cells) {
            int sky = padded.skyAt(cell[0], cell[1], cell[2]), blk = padded.blockLightAt(cell[0], cell[1], cell[2]);
            if ((sky == 0 && blk == 0) || padded.opaque(cell[0], cell[1], cell[2])) {
                sky = sky0;
                blk = blk0;
            }
            c.sky += sky;
            c.block += blk;
            if (shadesCell(cell[0], cell[1], cell[2])) ++c.ao;
        }
        return c;
    }
    // Flat light for shapes: the cell in front of the quad (or the block's own) and the block's own, whichever is brighter.
    void flatLight(int x, int y, int z, int frontFace, int& sky255, int& block255) const {
        int sky = padded.skyAt(x, y, z), blk = padded.blockLightAt(x, y, z);
        if (frontFace >= 0) {
            const int* step = kStep[frontFace];
            sky = std::max(sky, padded.skyAt(x + step[0], y + step[1], z + step[2]));
            blk = std::max(blk, padded.blockLightAt(x + step[0], y + step[1], z + step[2]));
        }
        sky255 = sky * 17;
        block255 = blk * 17;
    }

    // ---- greedy cube faces ----
    // A mask value: 1 | ao << 1 (3 bits) | sky sum << 4 (6 bits) | block sum << 10 (6 bits) | layer << 16 | colour << 32 | render type << 56
    static std::uint32_t packLight(const Corner& c) {
        return (static_cast<std::uint32_t>(c.ao) << 1) | (static_cast<std::uint32_t>(c.sky) << 4) | (static_cast<std::uint32_t>(c.block) << 10);
    }
    static Corner unpackLight(std::uint64_t packed) {
        Corner c;
        c.ao = static_cast<int>((packed >> 1) & 7);
        c.sky = static_cast<int>((packed >> 4) & 63);
        c.block = static_cast<int>((packed >> 10) & 63);
        return c;
    }
    void cubeFaces() {
        // Empty between slices without being cleared: greedy() takes out every value that was put in.
        thread_local std::array<MaskValue, 256> mask;
        // Where a step along x, y and z leads, in the section's own array and in the padded one.
        constexpr int kOwnStride[3] = {1, 256, 16};
        constexpr int kPadStride[3] = {1, kPad * kPad, kPad};
        for (int face = 0; face < kFaceCount; ++face) {
            const FaceSetup& f = kFaces[face];
            const int* step = kStep[face];
            const int ownA = kOwnStride[f.a], ownB = kOwnStride[f.b];
            const int toNeighbour = f.normal * kPadStride[f.n];
            for (int slice = 0; slice < 16; ++slice) {
                bool any = false;
                for (int b = 0; b < 16; ++b) {
                    const int rowStart = slice * kOwnStride[f.n] + b * ownB;
                    for (int a = 0; a < 16; ++a) {
                        const StateRender* s = state[static_cast<std::size_t>(rowStart + a * ownA)];
                        if (s == nullptr) continue;
                        const bool variant = mergeVariants && (s->mergeFaces >> face & 1) != 0;
                        if (!variant && s->kind != RenderKind::Cube) continue;
                        const auto fi = static_cast<std::size_t>(face);
                        int p[3] = {0, 0, 0};
                        p[f.n] = slice;
                        p[f.a] = a;
                        p[f.b] = b;
                        const int nx = p[0] + step[0], ny = p[1] + step[1], nz = p[2] + step[2];
                        if ((padded.flags[static_cast<std::size_t>(Padded::idx(p[0], p[1], p[2]) + toNeighbour)] & kStateOpaqueCube) != 0) continue;  // hidden by its neighbour
                        // A face between two of the same see-through block is not drawn: the second leaf of a pair (or of a
                        // glass, ice, slime... pair) hides it, and it is the bulk of a forest's geometry - a solid blob of
                        // leaves is then its outer shell only. Two different kinds of leaf hide each other's face the same
                        // way. (The game draws these interior leaf faces in Fancy graphics; culling them is a deliberate
                        // saving, and Fast graphics culls them too.)
                        if (s->cullSame) {
                            const Block here = padded.at(p[0], p[1], p[2]), there = padded.at(nx, ny, nz);
                            if (sameBlock(here, there) || (s->leaves && leavesAt(nx, ny, nz))) continue;
                        }
                        std::uint32_t rgb = 0xFFFFFF;
                        if ((variant ? s->mergeTint[fi] : s->faceTint[fi]) >= 0) rgb = tint(*s, p[0], p[2]);
                        // The light at the four corners of the face. Flat ones (all four alike) may merge with their
                        // neighbours; the rest are drawn alone, with their own corners.
                        Corner c[4];
                        bool flat = true;
                        for (int i = 0; i < 4; ++i) {
                            const int* sel = kFaceCorners[face][i];
                            int da[3] = {0, 0, 0}, db[3] = {0, 0, 0};
                            da[f.a] = sel[f.a] ? 1 : -1;
                            db[f.b] = sel[f.b] ? 1 : -1;
                            c[i] = corner(nx, ny, nz, da[0], da[1], da[2], db[0], db[1], db[2], step);
                            flat = flat && c[i] == c[0];
                        }
                        // Fast leaves: draw the same leaf texture solid (Opaque) instead of see-through (Cutout).
                        const RenderType rt = (!cutoutLeaves && s->leaves) ? RenderType::Opaque : variant ? s->mergeType[fi] : s->type;
                        const std::uint64_t look = (static_cast<std::uint64_t>(variant ? s->mergeLayer[fi] : s->faceLayer[fi]) << 16) |
                                                   (static_cast<std::uint64_t>(rgb) << 32) | (static_cast<std::uint64_t>(rt) << 56) |
                                                   (static_cast<std::uint64_t>(s->leaves ? 1 : 0) << 58);
                        // The id the pack gives this block (block.properties): blocks that look
                        // alike but carry different ids are drawn apart, never merged.
                        const std::uint16_t id = ids == nullptr ? 0 : ids->of(padded.at(p[0], p[1], p[2]));
                        MaskValue value;
                        value.look = 1ULL | look;
                        value.entityId = id;
                        if (variant && (s->overlayFaces >> face & 1) != 0) {
                            const std::uint32_t over = s->overlayTint[fi] >= 0 ? tint(*s, p[0], p[2]) : 0xFFFFFF;
                            value.overlay = 1ULL | (static_cast<std::uint64_t>(s->overlayLayer[fi]) << 16) | (static_cast<std::uint64_t>(over) << 32) |
                                            (static_cast<std::uint64_t>(RenderType::Cutout) << 56);
                        }
                        if (!flat) {
                            // Which side of a and of b each corner is on; then: do the two corners that differ in a alone agree (and in b alone)?
                            const Corner* at[2][2] = {};
                            for (int i = 0; i < 4; ++i) {
                                const int* sel = kFaceCorners[face][i];
                                at[sel[f.a]][sel[f.b]] = &c[i];
                            }
                            if (*at[0][0] == *at[1][0] && *at[0][1] == *at[1][1]) {
                                value.varies = 1;
                                value.high = packLight(*at[0][1]);
                            } else if (*at[0][0] == *at[0][1] && *at[1][0] == *at[1][1]) {
                                value.varies = 2;
                                value.high = packLight(*at[1][0]);
                            } else {  // the light changes both ways: the face is drawn alone, with its own corners
                                emitFace(face, f, slice, a, b, 1, 1, value, c);
                                continue;
                            }
                            value.look |= packLight(*at[0][0]);
                        } else {
                            value.look |= packLight(c[0]);
                        }
                        mask[static_cast<std::size_t>(b * 16 + a)] = value;
                        any = true;
                    }
                }
                if (any) greedy(mask, face, f, slice);
            }
        }
    }

    void greedy(std::array<MaskValue, 256>& mask, int face, const FaceSetup& f, int slice) {
        for (int b = 0; b < 16; ++b) {
            for (int a = 0; a < 16;) {
                const MaskValue value = mask[static_cast<std::size_t>(b * 16 + a)];
                if (value.look == 0) {
                    ++a;
                    continue;
                }
                int w = 1;
                while (value.varies != 2 && a + w < 16 && mask[static_cast<std::size_t>(b * 16 + a + w)] == value) ++w;
                int h = 1;
                for (; value.varies != 1 && b + h < 16; ++h) {
                    bool rowMatches = true;
                    for (int k = 0; k < w; ++k) {
                        if (mask[static_cast<std::size_t>((b + h) * 16 + a + k)] != value) {
                            rowMatches = false;
                            break;
                        }
                    }
                    if (!rowMatches) break;
                }
                for (int dy = 0; dy < h; ++dy) {
                    for (int dx = 0; dx < w; ++dx) mask[static_cast<std::size_t>((b + dy) * 16 + a + dx)] = {};
                }
                const Corner low = unpackLight(value.look);
                const Corner high = value.varies == 0 ? low : unpackLight(value.high);
                Corner corners[4];
                for (int i = 0; i < 4; ++i) {
                    const int* sel = kFaceCorners[face][i];
                    corners[i] = (value.varies == 1 && sel[f.b]) || (value.varies == 2 && sel[f.a]) ? high : low;
                }
                emitFace(face, f, slice, a, b, w, h, value, corners);
                a += w;
            }
        }
    }

    // One merged face, and the picture lying on it if it has one: the same corners, so the two are in exactly the same plane.
    void emitFace(int face, const FaceSetup& f, int slice, int a, int b, int w, int h, MaskValue value, const Corner (&corners)[4]) {
        emitCube(face, f, slice, a, b, w, h, value, corners);
        if (value.overlay != 0) {
            value.look = value.overlay;
            emitCube(face, f, slice, a, b, w, h, value, corners);
        }
    }

    void emitCube(int face, const FaceSetup& f, int slice, int a0, int b0, int w, int h, MaskValue value, const Corner (&corners)[4]) {
        const int layer = static_cast<int>((value.look >> 16) & 0xFFFF);
        const std::uint32_t rgb = static_cast<std::uint32_t>((value.look >> 32) & 0xFFFFFF);
        const auto type = static_cast<RenderType>((value.look >> 56) & 3);
        const std::uint16_t id = value.entityId;
        int lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0};
        lo[f.n] = hi[f.n] = f.normal > 0 ? slice + 1 : slice;
        lo[f.a] = a0;
        hi[f.a] = a0 + w;
        lo[f.b] = b0;
        hi[f.b] = b0 + h;
        std::vector<MeshVertex>& out = listFor(mesh, type);
        std::vector<std::uint16_t>& idList = idsFor(mesh, type);
        // Where the light is uneven the quad's diagonal follows the brighter pair of corners, as in the game, so the
        // dark corner does not smear across the face.
        const int first = (corners[0].ao + corners[2].ao > corners[1].ao + corners[3].ao) ? 1 : 0;
        for (int k = 0; k < 4; ++k) {
            const int i = (first + k) & 3;
            const int* sel = kFaceCorners[face][i];
            const double x = sel[0] ? hi[0] : lo[0];
            const double y = sel[1] ? hi[1] : lo[1];
            const double z = sel[2] ? hi[2] : lo[2];
            double u = 0, v = 0;
            naturalUv(face, x, y, z, u, v);
            const Corner& c = corners[i];
            out.push_back(makeVertex(x, y, z, layer, u, v, rgb, faceShade(face) * (1.0f - 0.2f * static_cast<float>(c.ao)), c.sky * 17 / 4, c.block * 17 / 4));
            if (ids != nullptr) idList.push_back(id);
        }
        tagQuad(mesh, type, face);
    }

    // ---- everything that is not a plain cube ----
    void shapes() {
        for (int y = 0; y < 16; ++y) {
            for (int z = 0; z < 16; ++z) {
                for (int x = 0; x < 16; ++x) {
                    const StateRender* s = state[static_cast<std::size_t>(SectionData::index(x, y, z))];
                    const Block block = padded.at(x, y, z);
                    const std::uint16_t flags = padded.flagsAt(x, y, z);
                    if (s != nullptr && s->kind == RenderKind::Model) model(*s, block, x, y, z);
                    if (s != nullptr && s->kind == RenderKind::Fluid) fluid(*s, block, x, y, z);
                    // Water held by another block (a waterlogged stair, kelp).
                    if (s != nullptr && s->kind != RenderKind::Fluid && (flags & kStateWater) != 0) {
                        fluid(models.render(commonBlocks().water), commonBlocks().water, x, y, z);
                    }
                }
            }
        }
    }

    void model(const StateRender& s, Block block, int x, int y, int z) {
        const int wx = ox + x, wy = oy + y, wz = oz + z;
        const std::uint16_t id = ids == nullptr ? 0 : ids->of(block);
        LegacyRandom random;
        bool seeded = false;
        double dx = 0, dz = 0;
        if (registry.state(block).has(kStateHasOffset)) {
            // Plants are shifted by up to a quarter block, from the position (the outline you aim at is shifted the same way).
            const std::array<double, 2> offset = blockOffset(wx, wz);
            dx = offset[0];
            dz = offset[1];
        }
        for (const ModelPart& part : s.parts) {
            const ModelVariant* chosen = &part.variants[0];
            if (part.variants.size() > 1) {
                if (!seeded) {
                    random.setSeed(positionSeed(wx, wy, wz));
                    seeded = true;
                }
                int roll = random.nextInt(part.totalWeight);
                for (const ModelVariant& v : part.variants) {
                    roll -= v.weight;
                    if (roll < 0) {
                        chosen = &v;
                        break;
                    }
                }
            }
            for (const ModelQuad& quad : *chosen->quads) {
                if (mergeVariants && (s.mergeFaces >> quad.face & 1) != 0) continue;  // (the cube pass draws this side)
                if (quad.cullFace >= 0) {
                    const int* step = kStep[quad.cullFace];
                    if (padded.opaque(x + step[0], y + step[1], z + step[2])) continue;
                    if (s.cullSame) {
                        const Block there = padded.at(x + step[0], y + step[1], z + step[2]);
                        if (sameBlock(block, there) || (s.leaves && leavesAt(x + step[0], y + step[1], z + step[2]))) continue;  // (as above)
                    }
                }
                const std::uint32_t rgb = quad.tint >= 0 ? tint(s, x, z) : 0xFFFFFF;
                // BlockModelLighter.getDirectionalBrightness: the override's face if the element has one, else the way the quad faces.
                const float faceSh = quad.shade ? faceShade(quad.shadeFace >= 0 ? quad.shadeFace : quad.face) : 1.0f;
                const RenderType qrt = (!cutoutLeaves && s.leaves) ? RenderType::Opaque : quad.type;
                std::vector<MeshVertex>& out = listFor(mesh, qrt);
                std::vector<std::uint16_t>& idList = idsFor(mesh, qrt);
                if (smooth && quad.ao) {
                    // Smooth Lighting for a model quad, as the game does it (BlockModelLighter.prepareQuadAmbientOcclusion): light
                    // the four corners of the quad's facing (just like a cube face), then blend them per vertex by where the
                    // vertex sits on that face. This is what makes grass blocks, stairs, slabs, fences and the like - all drawn as
                    // models, not plain cubes - react to the option. Models that say "ambientocclusion": false (plants, crops,
                    // doors, ladders...) are lit flat instead (the branch below), as the game does.
                    const int face = quad.face;
                    const FaceSetup& f = kFaces[face];
                    const int* step = kStep[face];
                    // "faceCubic" in the game's prepareQuadShape: the quad is flat on its facing axis and either lies on the
                    // block's boundary or the block is a full collision cube. Then the light is read in FRONT of the face (the
                    // neighbouring cell); a quad inside the block (a slab's top, a post, a plant's cross) is lit from the
                    // block's own cell - reading the cell in front of it would often be solid terrain, which is black.
                    float lo = 2.0f, hi = -2.0f;
                    for (int i = 0; i < 4; ++i) {
                        const float c = quad.pos[static_cast<std::size_t>(i)][static_cast<std::size_t>(f.n)];
                        lo = std::min(lo, c);
                        hi = std::max(hi, c);
                    }
                    const bool flatOnAxis = hi - lo < 1.0e-5f;
                    const bool onBoundary = step[f.n] > 0 ? hi > 0.9999f : lo < 1.0e-4f;
                    const bool cubic = flatOnAxis && (onBoundary || registry.state(block).has(kStateFullCollision));
                    int cx = cubic ? x + step[0] : x, cy = cubic ? y + step[1] : y, cz = cubic ? z + step[2] : z;
                    if (!cubic && padded.opaque(cx, cy, cz)) {  // a block that hides its own light: use the cell in front after all
                        cx = x + step[0];
                        cy = y + step[1];
                        cz = z + step[2];
                    }
                    Corner cc[4];
                    for (int k = 0; k < 4; ++k) {
                        const int* sel = kFaceCorners[face][k];
                        int da[3] = {0, 0, 0}, db[3] = {0, 0, 0};
                        da[f.a] = sel[f.a] ? 1 : -1;
                        db[f.b] = sel[f.b] ? 1 : -1;
                        cc[k] = corner(cx, cy, cz, da[0], da[1], da[2], db[0], db[1], db[2], step);
                    }
                    for (int i = 0; i < 4; ++i) {
                        const double ua = std::clamp(static_cast<double>(quad.pos[static_cast<std::size_t>(i)][static_cast<std::size_t>(f.a)]), 0.0, 1.0);
                        const double ub = std::clamp(static_cast<double>(quad.pos[static_cast<std::size_t>(i)][static_cast<std::size_t>(f.b)]), 0.0, 1.0);
                        double sky = 0, blk = 0, ao = 0;
                        for (int k = 0; k < 4; ++k) {
                            const int* sel = kFaceCorners[face][k];
                            const double w = (sel[f.a] ? ua : 1.0 - ua) * (sel[f.b] ? ub : 1.0 - ub);
                            sky += w * cc[k].sky;
                            blk += w * cc[k].block;
                            ao += w * static_cast<double>(cc[k].ao);
                        }
                        const float shade = faceSh * (1.0f - 0.2f * static_cast<float>(ao));
                        out.push_back(makeVertex(x + quad.pos[static_cast<std::size_t>(i)][0] + dx, y + quad.pos[static_cast<std::size_t>(i)][1],
                                                 z + quad.pos[static_cast<std::size_t>(i)][2] + dz, quad.layer, quad.uv[static_cast<std::size_t>(i)][0],
                                                 quad.uv[static_cast<std::size_t>(i)][1], rgb, shade, static_cast<int>(std::lround(sky * 17.0 / 4.0)),
                                                 static_cast<int>(std::lround(blk * 17.0 / 4.0))));
            if (ids != nullptr) idList.push_back(id);
                    }
                } else {
                    int sky255 = 255, block255 = 0;
                    flatLight(x, y, z, quad.cullFace, sky255, block255);
                    for (int i = 0; i < 4; ++i) {
                        out.push_back(makeVertex(x + quad.pos[static_cast<std::size_t>(i)][0] + dx, y + quad.pos[static_cast<std::size_t>(i)][1],
                                                 z + quad.pos[static_cast<std::size_t>(i)][2] + dz, quad.layer, quad.uv[static_cast<std::size_t>(i)][0],
                                                 quad.uv[static_cast<std::size_t>(i)][1], rgb, faceSh, sky255, block255));
            if (ids != nullptr) idList.push_back(id);
                    }
                }
                tagQuad(mesh, qrt, s.plant && qrt == RenderType::Cutout ? kPlantFacing : quad.axial ? quad.face : kAnyFacing);
            }
        }
    }

    // ---- fluids ----
    [[nodiscard]] static bool isFluid(std::uint16_t flags, bool lava) { return (flags & (lava ? kStateLava : kStateWater)) != 0; }

    // The height of the fluid in this block (0 if none), as a fraction of a block.
    [[nodiscard]] double ownHeight(int x, int y, int z, bool lava) const {
        const std::uint16_t flags = padded.flagsAt(x, y, z);
        if (!isFluid(flags, lava)) return 0.0;
        const int level = registry.state(padded.at(x, y, z)).fluidLevel;
        // Level 0 is a source, 1..7 flowing (lower the bigger), 8 and up falling.
        const int amount = (level == 0 || level >= 8) ? 8 : 8 - level;
        return amount / 9.0;
    }

    // The height of one corner: the weighted mean of the four blocks around it (the game's own rule).
    [[nodiscard]] double cornerHeight(int x, int y, int z, int cx, int cz, bool lava) const {
        double sum = 0;
        int weight = 0;
        for (int j = 0; j < 4; ++j) {
            const int bx = x + cx - (j & 1);
            const int bz = z + cz - ((j >> 1) & 1);
            if (isFluid(padded.flagsAt(bx, y + 1, bz), lava)) return 1.0;
            const std::uint16_t flags = padded.flagsAt(bx, y, bz);
            if (isFluid(flags, lava)) {
                const double h = ownHeight(bx, y, bz, lava);
                if (h >= 0.8) {
                    sum += h * 10.0;
                    weight += 10;
                } else {
                    sum += h;
                    ++weight;
                }
            } else if ((flags & kStateOpaqueCube) == 0) {
                ++weight;
            }
        }
        return weight > 0 ? sum / weight : 0.0;
    }

    void fluid(const StateRender& fluidState, Block block, int x, int y, int z) {
        const bool lava = fluidState.isLava;
        const std::uint16_t id = ids == nullptr ? 0 : ids->of(block);
        const std::uint32_t rgb = fluidState.fluidTint >= 0 ? tint(fluidState, x, z) : 0xFFFFFF;
        int sky255 = 255, block255 = 0;
        flatLight(x, y, z, kUp, sky255, block255);
        if (fluidState.isLava) block255 = 255;  // lava glows
        std::vector<MeshVertex>& out = listFor(mesh, fluidState.type);
        std::vector<std::uint16_t>& idList = idsFor(mesh, fluidState.type);
        const bool aboveSame = isFluid(padded.flagsAt(x, y + 1, z), lava);
        double h[2][2];  // [cx][cz]
        for (int cx = 0; cx < 2; ++cx) {
            for (int cz = 0; cz < 2; ++cz) h[cx][cz] = aboveSame ? 1.0 : cornerHeight(x, y, z, cx, cz, lava);
        }
        const auto quad = [&](int face, const double (&heights)[4], int layer) {
            for (int i = 0; i < 4; ++i) {
                const int* sel = kFaceCorners[face][i];
                const double px = x + sel[0];
                const double pz = z + sel[2];
                const double py = sel[1] ? y + heights[i] : y;
                double u = 0, v = 0;
                if (face == kUp || face == kDown) {
                    naturalUv(face, px, py, pz, u, v);
                } else {
                    // Sides: across the width, and down from the surface.
                    u = (face == kEast) ? 16 - pz : (face == kWest) ? pz : (face == kNorth) ? 16 - px : px;
                    v = sel[1] ? 1.0 - heights[i] : 1.0;
                }
                out.push_back(makeVertex(px, py, pz, layer, u, v, rgb, faceShade(face), sky255, block255));
            if (ids != nullptr) idList.push_back(id);
            }
            tagQuad(mesh, fluidState.type, kAnyFacing);  // (a fluid side is not flat: its corners have their own heights)
        };
        // The fluid's surface and underside are drawn by fluidSurfaces (they merge).
        for (const int face : {kEast, kWest, kSouth, kNorth}) {
            const int* step = kStep[face];
            const int nx = x + step[0], nz = z + step[2];
            if (isFluid(padded.flagsAt(nx, y, nz), lava) || padded.opaque(nx, y, nz)) continue;
            // Heights at the face's two top corners, in the face's corner order (the table's 0 and 3 are the top ones).
            double sideH[4] = {0, 0, 0, 0};
            for (int i = 0; i < 4; ++i) {
                const int* sel = kFaceCorners[face][i];
                if (sel[1]) sideH[i] = h[sel[0]][sel[2]];
            }
            quad(face, sideH, fluidState.fluidFlow);
        }
    }

    // The top of a fluid and its underside, merged. Both lie in one plane, so neighbouring cells whose quads would come out
    // identical - same block, picture, tint, light and corner heights - are drawn as one quad, exactly as the cube pass
    // merges faces. An ocean surface is then a few quads a section instead of two per block (4 608 of them for a section of
    // sea, front and underside). Every value in the key goes into the vertices, so a merged quad is indistinguishable from
    // the cells it replaces.
    void fluidSurfaces() {
        for (const int face : {kUp, kDown}) {
            const bool up = face == kUp;
            for (int y = 0; y < 16; ++y) {
                struct Cell {
                    bool present = false;
                    int layer = 0;
                    std::uint32_t rgb = 0;
                    std::uint16_t id = 0;
                    std::uint8_t type = 0;  // the RenderType the fluid is drawn with (water is Translucent, lava Opaque)
                    int sky = 0, block = 0;
                    double h[4] = {0, 0, 0, 0};  // the corner heights in the quad's own corner order (kUp)
                    bool operator==(const Cell&) const = default;
                };
                std::array<Cell, 256> cells;
                bool any = false;
                for (int z = 0; z < 16; ++z) {
                    for (int x = 0; x < 16; ++x) {
                        const StateRender* s = state[static_cast<std::size_t>(SectionData::index(x, y, z))];
                        if (s == nullptr) continue;
                        const bool fluidCell = s->kind == RenderKind::Fluid;
                        const bool waterlogged = !fluidCell && (padded.flagsAt(x, y, z) & kStateWater) != 0;
                        if (!fluidCell && !waterlogged) continue;
                        const StateRender& fs = fluidCell ? *s : models.render(commonBlocks().water);
                        const bool lava = fs.isLava;
                        const Block block = padded.at(x, y, z);
                        if (up) {
                            if (isFluid(padded.flagsAt(x, y + 1, z), lava)) continue;  // there is fluid above: no surface here
                        } else {
                            if (isFluid(padded.flagsAt(x, y - 1, z), lava) || padded.opaque(x, y - 1, z)) continue;
                        }
                        Cell& cell = cells[static_cast<std::size_t>(z * 16 + x)];
                        cell.present = true;
                        cell.layer = fs.fluidStill;
                        cell.type = static_cast<std::uint8_t>(fs.type);
                        cell.rgb = fs.fluidTint >= 0 ? tint(fs, x, z) : 0xFFFFFF;
                        cell.id = ids == nullptr ? 0 : ids->of(block);
                        flatLight(x, y, z, kUp, cell.sky, cell.block);  // (the fluid's own light for every face, as fluid() takes it)
                        if (fs.isLava) cell.block = 255;
                        if (up) {
                            double h[2][2];
                            for (int cx = 0; cx < 2; ++cx) {
                                for (int cz = 0; cz < 2; ++cz) h[cx][cz] = cornerHeight(x, y, z, cx, cz, lava);
                            }
                            cell.h[0] = h[0][0];  // in kFaceCorners[kUp] order: (0,0) (0,1) (1,1) (1,0) in (x, z)
                            cell.h[1] = h[0][1];
                            cell.h[2] = h[1][1];
                            cell.h[3] = h[1][0];
                        } else {
                            cell.h[0] = cell.h[1] = cell.h[2] = cell.h[3] = 1.0;  // the underside is flat, on the block's floor
                        }
                        any = true;
                    }
                }
                if (!any) continue;
                for (int b = 0; b < 16; ++b) {
                    for (int a = 0; a < 16;) {
                        Cell& first = cells[static_cast<std::size_t>(b * 16 + a)];
                        if (!first.present) {
                            ++a;
                            continue;
                        }
                        const Cell value = first;
                        int w = 1;
                        while (a + w < 16 && cells[static_cast<std::size_t>(b * 16 + a + w)] == value) ++w;
                        int hgt = 1;
                        for (; b + hgt < 16; ++hgt) {
                            bool rowMatches = true;
                            for (int k = 0; k < w; ++k) {
                                if (cells[static_cast<std::size_t>((b + hgt) * 16 + a + k)] != value) {
                                    rowMatches = false;
                                    break;
                                }
                            }
                            if (!rowMatches) break;
                        }
                        for (int dy = 0; dy < hgt; ++dy) {
                            for (int dx = 0; dx < w; ++dx) cells[static_cast<std::size_t>((b + dy) * 16 + a + dx)].present = false;
                        }
                        // One quad over the rectangle, in the face's own corner order (kFaceCorners):
                        // kUp runs (x0,z0) (x0,z1) (x1,z1) (x1,z0); kDown is (x0,z1) (x0,z0) (x1,z0) (x1,z1).
                        const int x0 = a, z0 = b, x1 = a + w, z1 = b + hgt;
                        const double cx[4] = {static_cast<double>(x0), static_cast<double>(x0), static_cast<double>(x1), static_cast<double>(x1)};
                        const double cz[4] = {static_cast<double>(up ? z0 : z1), static_cast<double>(up ? z1 : z0), static_cast<double>(up ? z1 : z0),
                                              static_cast<double>(up ? z0 : z1)};
                        const auto type = static_cast<RenderType>(value.type);
                        std::vector<MeshVertex>& out = listFor(mesh, type);
                        std::vector<std::uint16_t>& idList = idsFor(mesh, type);
                        const auto emit = [&](bool reversed) {
                            const std::size_t at = out.size();
                            for (int i = 0; i < 4; ++i) {
                                const double py = up ? y + value.h[i] : y;
                                double u = 0, v = 0;
                                naturalUv(face, cx[i], py, cz[i], u, v);
                                out.push_back(makeVertex(cx[i], py, cz[i], value.layer, u, v, value.rgb, faceShade(face), value.sky, value.block));
                                if (ids != nullptr) idList.push_back(value.id);
                            }
                            if (reversed) std::swap(out[at + 1], out[at + 3]);  // the same quad seen from the other side
                            tagQuad(mesh, type, kAnyFacing);                    // (a fluid top is not flat: its corners have their own heights)
                        };
                        emit(false);
                        if (up) emit(true);  // the surface seen from under the water
                    }
                }
            }
        }
    }
    // The pack's mc_Entity ids (null: none): set for the section being built.
    const IrisBlockIds* ids = nullptr;
};


// The connectivity of the faces of the section (see kVisibilityOpen): flood fills the cells that do not block sight and notes, for every
// connected region, which of the section's six faces it touches. Only the section's own blocks matter, not its neighbours'.
std::uint64_t computeVisibility(const Padded& padded) {
    thread_local std::array<std::uint64_t, kSectionVolume / 64> visited;
    thread_local std::array<std::uint16_t, kSectionVolume> stack;
    visited.fill(0);
    const auto isVisited = [&](int i) { return (visited[static_cast<std::size_t>(i >> 6)] >> (i & 63) & 1u) != 0; };
    const auto setVisited = [&](int i) { visited[static_cast<std::size_t>(i >> 6)] |= 1ull << (i & 63); };
    std::uint64_t result = 0;
    for (int first = 0; first < kSectionVolume; ++first) {
        if (isVisited(first)) continue;
        setVisited(first);
        if (padded.opaque(first & 15, first >> 8, (first >> 4) & 15)) continue;
        unsigned faces = 0;
        int top = 0;
        stack[static_cast<std::size_t>(top++)] = static_cast<std::uint16_t>(first);
        while (top > 0) {
            const int i = stack[static_cast<std::size_t>(--top)];
            const int x = i & 15, z = (i >> 4) & 15, y = i >> 8;
            if (x == 0) faces |= 1u << 0;
            if (x == 15) faces |= 1u << 1;
            if (y == 0) faces |= 1u << 2;
            if (y == 15) faces |= 1u << 3;
            if (z == 0) faces |= 1u << 4;
            if (z == 15) faces |= 1u << 5;
            const auto visit = [&](int nx, int ny, int nz) {
                if (nx < 0 || nx > 15 || ny < 0 || ny > 15 || nz < 0 || nz > 15) return;
                const int n = ny * 256 + nz * 16 + nx;
                if (isVisited(n)) return;
                setVisited(n);
                if (padded.opaque(nx, ny, nz)) return;
                stack[static_cast<std::size_t>(top++)] = static_cast<std::uint16_t>(n);
            };
            visit(x - 1, y, z);
            visit(x + 1, y, z);
            visit(x, y - 1, z);
            visit(x, y + 1, z);
            visit(x, y, z - 1);
            visit(x, y, z + 1);
        }
        for (int a = 0; a < 6; ++a) {
            if ((faces >> a & 1u) == 0) continue;
            for (int b = 0; b < 6; ++b) {
                if (a != b && (faces >> b & 1u) != 0) result |= 1ull << (a * 6 + b);
            }
        }
    }
    return result;
}
}  // namespace

bool isGroundPlant(std::string_view name) {
    constexpr std::string_view kPlants[] = {
        "short_grass", "tall_grass", "fern", "large_fern", "dead_bush", "bush", "firefly_bush", "short_dry_grass", "tall_dry_grass", "seagrass", "tall_seagrass",
        "leaf_litter", "pink_petals", "wildflowers", "nether_sprouts", "crimson_roots", "warped_roots",
        "dandelion", "golden_dandelion", "poppy", "blue_orchid", "allium", "azure_bluet", "red_tulip", "orange_tulip", "white_tulip", "pink_tulip", "oxeye_daisy",
        "cornflower", "lily_of_the_valley", "wither_rose", "torchflower", "sunflower", "lilac", "rose_bush", "peony", "pitcher_plant", "open_eyeblossom",
        "closed_eyeblossom"};
    if (const auto colon = name.find(':'); colon != std::string_view::npos) name.remove_prefix(colon + 1);
    return std::find(std::begin(kPlants), std::end(kPlants), name) != std::end(kPlants);
}

void findMergeableFaces(StateRender& state) {
    state.mergeFaces = 0;
    state.overlayFaces = 0;
    if (state.kind != RenderKind::Model || state.parts.size() != 1 || state.parts[0].variants.size() < 2) return;
    // A quad that covers its whole side of the block with the whole picture, lit as a cube's face is.
    const auto plain = [](const ModelQuad& q) {
        if (!q.shade || q.shadeFace >= 0 || !q.ao || q.cullFace != q.face) return false;
        const int axis = kFaces[q.face].n;
        const float plane = kFaces[q.face].normal > 0 ? 1.0f : 0.0f;
        const auto near = [](float a, float b) { return std::abs(a - b) < 1.0e-4f; };
        for (std::size_t i = 0; i < 4; ++i) {
            for (int a = 0; a < 3; ++a) {
                const float c = q.pos[i][static_cast<std::size_t>(a)];
                if (a == axis ? !near(c, plane) : !(near(c, 0) || near(c, 1))) return false;
            }
            for (const float t : q.uv[i]) {
                if (!near(t, 0) && !near(t, 1)) return false;
            }
        }
        return true;
    };
    // The picture of a quad that lies as a cube face's does: neither turned nor mirrored. Required under an overlay, whose picture has an up side.
    const auto upright = [](const ModelQuad& q) {
        double shiftU = 0, shiftV = 0;
        for (std::size_t i = 0; i < 4; ++i) {
            double u = 0, v = 0;
            naturalUv(q.face, q.pos[i][0], q.pos[i][1], q.pos[i][2], u, v);
            const double du = q.uv[i][0] - u, dv = q.uv[i][1] - v;
            if (i == 0) {
                shiftU = std::round(du);
                shiftV = std::round(dv);
            }
            if (std::abs(du - shiftU) > 1.0e-3 || std::abs(dv - shiftV) > 1.0e-3) return false;
        }
        return true;
    };
    const auto alike = [](const ModelQuad& a, const ModelQuad& b) { return a.layer == b.layer && a.tint == b.tint && a.type == b.type; };
    for (int face = 0; face < kFaceCount; ++face) {
        const ModelQuad* first[2] = {};
        int sides = 0;  // how many quads the first variant has on this face: 1, or 2 for a picture with an overlay
        bool same = true;
        for (const ModelVariant& variant : state.parts[0].variants) {
            const ModelQuad* here[2] = {};
            int count = 0;
            for (const ModelQuad& q : *variant.quads) {
                if (q.face != face) continue;
                if (count < 2) here[count] = &q;
                ++count;
            }
            if (sides == 0) sides = count;
            same = count == sides && (count == 1 || count == 2);
            for (int i = 0; same && i < count; ++i) {
                same = plain(*here[i]) && (first[i] == nullptr || alike(*here[i], *first[i]));
                if (first[i] == nullptr) first[i] = here[i];
            }
            // An overlay is a see-through picture over a solid one, drawn in that order; anything else keeps the side as it is.
            if (same && count == 2) same = here[0]->type == RenderType::Opaque && here[1]->type == RenderType::Cutout && upright(*here[0]) && upright(*here[1]);
            if (!same) break;
        }
        if (!same) continue;
        const auto f = static_cast<std::size_t>(face);
        state.mergeFaces = static_cast<std::uint8_t>(state.mergeFaces | (1u << face));
        state.mergeLayer[f] = first[0]->layer;
        state.mergeTint[f] = first[0]->tint;
        state.mergeType[f] = first[0]->type;
        if (sides == 2) {
            state.overlayFaces = static_cast<std::uint8_t>(state.overlayFaces | (1u << face));
            state.overlayLayer[f] = first[1]->layer;
            state.overlayTint[f] = first[1]->tint;
        }
    }
}

SectionMesh meshSection(const SectionNeighborhood& around, const BlockRenderProvider& models, int originX, int originY, int originZ,
                        bool smoothLighting, bool cutoutLeaves, bool mergeVariants) {
    SectionMesh mesh;
    const BlockRegistry& registry = blockRegistry();
    const SectionPtr& middle = around.sections[static_cast<std::size_t>(SectionNeighborhood::slot(0, 0, 0))];
    if (!middle) return mesh;  // an empty section has nothing to draw
    if (middle->isUniform() && registry.isAir(middle->uniform)) return mesh;
    const auto solidOpaque = [&](const SectionPtr& s) {
        return s && s->isUniform() &&
               (registry.state(s->uniform).has(kStateOpaqueCube) || (!cutoutLeaves && models.render(s->uniform).leaves));
    };
    if (solidOpaque(middle) && std::all_of(around.sections.begin(), around.sections.end(), solidOpaque)) {
        mesh.visibility = 0;  // (and nothing can be seen through it)
        return mesh;          // solid rock with solid sections all around it shows nothing: most of the ground below the surface
    }

    thread_local Padded padded;
    fillPadded(around, registry, models, cutoutLeaves, padded);
    fillLight(around, originY, padded);
    mesh.visibility = computeVisibility(padded);

    const std::shared_ptr<const IrisBlockIds> blockIds = currentIrisBlockIds();
    Mesher m{models, registry, padded, mesh, originX, originY, originZ, {}, nullptr, {}, false};
    m.ids = blockIds.get();
    m.biomes = around.biomes.data();
    m.smooth = smoothLighting;
    m.cutoutLeaves = cutoutLeaves;
    m.mergeVariants = mergeVariants;
    m.leavesCache_.fill(-1);
    bool anyShape = false;
    for (int i = 0; i < kSectionVolume; ++i) {
        const int x = i & 15, z = (i >> 4) & 15, y = i >> 8;
        const Block b = padded.at(x, y, z);
        const std::uint16_t flags = padded.flagsAt(x, y, z);
        if ((flags & kStateAir) != 0 && (flags & kStateWater) == 0) {
            m.state[static_cast<std::size_t>(i)] = nullptr;
            continue;
        }
        const StateRender* s = &models.render(b);
        if (s->kind == RenderKind::Nothing && (flags & kStateWater) == 0) s = nullptr;
        m.state[static_cast<std::size_t>(i)] = s;
        if (s != nullptr && s->kind != RenderKind::Cube) anyShape = true;
        if (s == nullptr && (flags & kStateWater) != 0) anyShape = true;
    }
    // Fluids first: the translucent list is drawn in this order, so ice and glass over water must come after the water. The
    // surfaces of a fluid are one plane and are merged (fluidSurfaces); its sides are per block (their heights differ).
    if (anyShape) m.fluidSurfaces();
    if (anyShape) m.shapes();
    m.cubeFaces();
    return mesh;
}

SectionNeighborhood snapshotNeighborhood(const Level& level, int chunkX, int sectionIndex, int chunkZ) {
    SectionNeighborhood around;
    for (int dz = -1; dz <= 1; ++dz) {
        for (int dx = -1; dx <= 1; ++dx) {
            const Chunk* chunk = level.chunk({chunkX + dx, chunkZ + dz});
            if (chunk != nullptr) {
                around.biomes[static_cast<std::size_t>((dx + 1) + 3 * (dz + 1))] = chunk->biomes;
                around.lights[static_cast<std::size_t>((dx + 1) + 3 * (dz + 1))] = chunk->light;
            }
            for (int dy = -1; dy <= 1; ++dy) {
                const int sy = sectionIndex + dy;
                SectionPtr s;
                if (sy < 0) {
                    s = uniformSection(commonBlocks().bedrock);  // the bottom of the world: its faces are never seen
                } else if (sy < kSectionCount && chunk != nullptr) {
                    s = chunk->sections[static_cast<std::size_t>(sy)];
                }
                around.sections[static_cast<std::size_t>(SectionNeighborhood::slot(dx, dy, dz))] = std::move(s);
            }
        }
    }
    return around;
}

}  // namespace falcon
