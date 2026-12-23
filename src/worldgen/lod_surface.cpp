#include "falcon/worldgen/lod_surface.hpp"

#include "falcon/worldgen/lod_trees.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <string>
#include <string_view>
#include <unordered_map>

#if defined(__x86_64__) || defined(__i386__)
// One row of the LOD surface's bilinear blend, eight columns at a time in AVX2 (native assembly): out[i] = a[i] * (1 - t) + b[i] * t,
// with the same two multiplies and one add the scalar C++ does (no FMA, so the heights are the same bits). Selected at run time so
// that an x86 machine without AVX2 (old Windows) keeps the scalar path.
[[nodiscard]] bool lodHasAvx2() {
    static const bool has = [] {
        __builtin_cpu_init();
        return __builtin_cpu_supports("avx2");
    }();
    return has;
}
__attribute__((target("avx2"))) void lodBlendRowAvx2(int count, const float* a, const float* b, float t, float oneMinusT, float* out) {
    const int blocks = count / 8;
    for (int block = 0; block < blocks; ++block) {
        const int i = block * 8;
        asm volatile(
            "vbroadcastss %[t], %%ymm2\n\t"
            "vbroadcastss %[omt], %%ymm3\n\t"
            "vmovups (%[a]), %%ymm0\n\t"
            "vmovups (%[b]), %%ymm1\n\t"
            "vmulps %%ymm3, %%ymm0, %%ymm0\n\t"
            "vmulps %%ymm2, %%ymm1, %%ymm1\n\t"
            "vaddps %%ymm1, %%ymm0, %%ymm0\n\t"
            "vmovups %%ymm0, (%[out])\n\t"
            :
            : [a] "r"(a + i), [out] "r"(out + i), [b] "r"(b + i), [t] "m"(t), [omt] "m"(oneMinusT)
            : "memory", "ymm0", "ymm1", "ymm2", "ymm3");
    }
    for (int i = blocks * 8; i < count; ++i) out[i] = a[i] * oneMinusT + b[i] * t;
}
#endif

namespace falcon::worldgen {

namespace {

struct Rgb {
    float r, g, b;
};

Rgb fromHex(std::uint32_t rgb) {
    return {static_cast<float>((rgb >> 16) & 255u), static_cast<float>((rgb >> 8) & 255u), static_cast<float>(rgb & 255u)};
}

std::uint8_t byteOf(float v) { return static_cast<std::uint8_t>(std::clamp(v + 0.5f, 0.0f, 255.0f)); }

bool has(std::string_view name, std::string_view part) { return name.find(part) != std::string_view::npos; }

// The kind of ground a real top block is drawn as (the wall bands under it, render/lod_renderer.cpp): the same
// families the predicted surface uses.
LodGround groundOf(std::string_view name) {
    if (has(name, "end_stone")) return LodGround::EndStone;
    if (has(name, "crimson_nylium")) return LodGround::CrimsonNylium;
    if (has(name, "warped_nylium")) return LodGround::WarpedNylium;
    if (has(name, "soul_sand") || has(name, "soul_soil")) return LodGround::SoulSand;
    if (has(name, "basalt") || has(name, "blackstone")) return LodGround::Basalt;
    if (has(name, "netherrack")) return LodGround::Netherrack;
    if (has(name, "grass") || has(name, "dirt") || has(name, "podzol") || has(name, "moss") || has(name, "path")) return LodGround::Grass;
    if (has(name, "sand")) return LodGround::Sand;
    if (has(name, "terracotta") || has(name, "badlands")) return LodGround::Terracotta;
    if (has(name, "snow")) return LodGround::Snow;
    if (has(name, "mycelium")) return LodGround::Mycelium;
    if (has(name, "gravel")) return LodGround::Gravel;
    return LodGround::Stone;
}

// The LodTrees::kind of a leaf block, so its picture and tint follow the tree the chunk really has.
std::uint8_t leafKind(std::string_view name) {
    if (has(name, "birch")) return 2;
    if (has(name, "spruce")) return 3;
    if (has(name, "acacia")) return 4;
    if (has(name, "jungle")) return 5;
    if (has(name, "cherry")) return 6;
    if (has(name, "dark_oak")) return 7;
    return 1;  // oak, and any leaf a resource pack adds
}

// The game's grass colour map is a triangle over temperature and rainfall (rainfall counted only as far as it is warm); these are its three corners.
Rgb grassOf(float temperature, float downfall) {
    const float t = std::clamp(temperature, 0.0f, 1.0f);
    const float d = std::clamp(downfall, 0.0f, 1.0f) * t;
    const Rgb cold = fromHex(0x80B497), dry = fromHex(0xBFB755), wet = fromHex(0x59C93C);
    const float wCold = 1.0f - t, wDry = t - d, wWet = d;
    return {cold.r * wCold + dry.r * wDry + wet.r * wWet, cold.g * wCold + dry.g * wDry + wet.g * wWet, cold.b * wCold + dry.b * wDry + wet.b * wWet};
}

// The same for the foliage colour map (the leaves of oak, acacia, jungle and dark oak): its corners are the cold, the hot and dry, and the hot and wet.
Rgb foliageOf(float temperature, float downfall) {
    const float t = std::clamp(temperature, 0.0f, 1.0f);
    const float d = std::clamp(downfall, 0.0f, 1.0f) * t;
    const Rgb cold = fromHex(0x60A17B), dry = fromHex(0xAEA42A), wet = fromHex(0x48B518);
    const float wCold = 1.0f - t, wDry = t - d, wWet = d;
    return {cold.r * wCold + dry.r * wDry + wet.r * wWet, cold.g * wCold + dry.g * wDry + wet.g * wWet, cold.b * wCold + dry.b * wDry + wet.b * wWet};
}

}  // namespace

LodSurface::LodSurface(std::shared_ptr<const OverworldGenerator> generator, std::vector<LodTrees> trees, LodColourMaps maps, std::int64_t seed)
    : generator_(std::move(generator)), trees_(std::move(trees)), seed_(seed) {
    const std::string& noise = generator_->options().noiseSettings;
    if (noise.find("nether") != std::string::npos) dimension_ = 1;
    else if (noise.find("end") != std::string::npos) dimension_ = 2;
    seaLevel_ = generator_->seaLevel();
    minY_ = dimension_ == 0 ? kMinY : 0;  // (the Nether and the End start at y 0; the Overworld at -64)
    const BiomeRegistry& registry = generator_->biomes();
    looks_.resize(registry.size());
    for (std::size_t i = 0; i < registry.size(); ++i) {
        const BiomeInfo& info = registry.info(static_cast<BiomeId>(i));
        std::string_view name = info.name;
        if (name.rfind("minecraft:", 0) == 0) name.remove_prefix(10);
        Look& look = looks_[i];
        look.temperature = info.temperature;
        Rgb ground{255.0f, 255.0f, 255.0f};
        if (dimension_ == 1) {  // the Nether's biomes, by the blocks the game's surface rules put on them
            if (has(name, "crimson")) look.kind = Kind::CrimsonNylium;
            else if (has(name, "warped")) look.kind = Kind::WarpedNylium;
            else if (has(name, "soul_sand")) look.kind = Kind::SoulSand;
            else if (has(name, "basalt")) look.kind = Kind::Basalt;
            else look.kind = Kind::Netherrack;
        } else if (dimension_ == 2) {  // the End: end stone everywhere
            look.kind = Kind::EndStone;
        } else if (has(name, "ocean") || has(name, "river")) {
            look.kind = Kind::Water;
        } else if (has(name, "desert") || has(name, "beach")) {
            look.kind = Kind::Sand;
        } else if (has(name, "badlands")) {
            look.kind = Kind::Terracotta;
        } else if (has(name, "mushroom")) {
            look.kind = Kind::Mycelium;
        } else if (has(name, "ice_spikes") || has(name, "snowy") || has(name, "frozen") || has(name, "grove") || has(name, "jagged_peaks")) {
            look.kind = Kind::Snow;
        } else if (has(name, "stony") || has(name, "windswept_gravelly")) {
            look.kind = Kind::Stone;
        } else {
            look.kind = Kind::Grass;
            ground = info.grassColor ? fromHex(*info.grassColor) : maps.grass ? fromHex(maps.grass(info.temperature, info.downfall)) : grassOf(info.temperature, info.downfall);
            if (info.grassColorModifier == GrassColorModifier::Swamp) ground = fromHex(0x6A7039);
            if (info.grassColorModifier == GrassColorModifier::DarkForest) ground = {ground.r * 0.5f + 0x28 * 0.5f, ground.g * 0.5f + 0x34 * 0.5f, ground.b * 0.5f + 0x0A * 0.5f};
        }
        look.r = byteOf(ground.r);
        look.g = byteOf(ground.g);
        look.b = byteOf(ground.b);
        const Rgb water = fromHex(info.waterColor.value_or(0x3F76E4u));
        // Leaves: the foliage tint of the biome (a swamp has its own), which is not its grass tint.
        const Rgb foliage = info.foliageColor ? fromHex(*info.foliageColor) : maps.foliage ? fromHex(maps.foliage(info.temperature, info.downfall)) : foliageOf(info.temperature, info.downfall);
        look.leafR = byteOf(foliage.r);
        look.leafG = byteOf(foliage.g);
        look.leafB = byteOf(foliage.b);
        look.waterR = byteOf(water.r);
        look.waterG = byteOf(water.g);
        look.waterB = byteOf(water.b);
        look.frozen = has(name, "frozen");
        look.bamboo = has(name, "bamboo_jungle");
    }
}

int LodSurface::surfaceHeight(int x, int z) const {
    // The Nether and the End have no aquifers to give a predicted height, so the ground is the top of the density below the Nether's roof (or the End's sky).
    // A gallop from the middle of the terrain's range: a column of open void (most of the End) or open lava sea halving its way down takes a handful of
    // probes instead of one per block from the top.
    const worldgen::DensityFunction& density = generator_->router().finalDensity();
    const int top = dimension_ == 1 ? 100 : 120;
    const auto solid = [&](int y) { return density.compute(x, y, z) > 0.0f; };
    const int start = 64;
    if (solid(start)) {
        int lastSolid = start, step = 1, firstAir = top + 1;
        bool found = false;
        while (!found) {
            const int y = std::min(lastSolid + step, top + 1);
            if (y > top) {
                firstAir = top + 1;
                found = true;
            } else if (solid(y)) {
                lastSolid = y;
                step *= 2;
            } else {
                firstAir = y;
                found = true;
            }
        }
        while (firstAir - lastSolid > 1) {
            const int mid = lastSolid + (firstAir - lastSolid) / 2;
            if (solid(mid)) lastSolid = mid;
            else firstAir = mid;
        }
        return std::min(lastSolid, top);
    }
    int lastAir = start, step = 1, firstSolid = 0;
    bool found = false;
    while (!found) {
        const int y = lastAir - step;
        if (y < minY_) return minY_;
        if (solid(y)) {
            firstSolid = y;
            found = true;
        } else {
            lastAir = y;
            step *= 2;
        }
    }
    while (lastAir - firstSolid > 1) {
        const int mid = firstSolid + (lastAir - firstSolid) / 2;
        if (solid(mid)) firstSolid = mid;
        else lastAir = mid;
    }
    return firstSolid;
}

LodColumn LodSurface::column(int x, int z, LodPredictor how) const {
    const auto height = [&](int cx, int cz) {
        if (dimension_ != 0) return surfaceHeight(cx, cz);
        return how == LodPredictor::Density ? generator_->surfaceHeightQuickAt(cx, cz) : generator_->preliminarySurfaceAt(cx, cz);
    };
    const int top = height(x, z);
    LodColumn out = paint(x, z, top, false, 1);
    out.shade = shadeOf(top, height(x, z - 1), height(x, z + 1), height(x - 1, z), height(x + 1, z));
    return out;
}

std::uint8_t LodSurface::shadeOf(int top, int north, int south, int west, int east) {
    // The chunks' smooth lighting, from the four corners of the ground: a corner is in the shade when the ground beside it stands higher. Here the four neighbours stand for
    // the corners, so a cell in a pocket (a pit, the foot of a cliff) is dark and a cell that is the highest of them all is open to the sky. The steps are the game's (each
    // block of ground beside a face darkens it a fifth, the mesher's own 0.2), the same for every distance, so a valley keeps the shape it has under the player's feet.
    int shaded = 0;
    for (const int n : {north, south, west, east}) shaded += n > top ? 1 : 0;
    return static_cast<std::uint8_t>(255 - shaded * 22);
}

void LodSurface::BiomeCache::begin(std::size_t columns) {
    // Twice the columns (a place is often shared, but a call that reads one column twice must still fit), never below
    // a tile's own 4096, and grown only when the columns outnumber what the last call left. The cap keeps a test grid
    // of tens of thousands of columns from holding megabytes a worker; past it the table is simply fuller.
    constexpr std::size_t kMaxSlots = 1u << 16;
    std::size_t want = 4096;
    while (want < columns * 2 && want < kMaxSlots) want *= 2;
    if (slots.size() < want) {
        slots.assign(want, Entry{});
        generation = 0;  // (a fresh table: every stamp is stale)
    }
    if (++generation == 0) {
        for (Entry& e : slots) e.stamp = 0;
        generation = 1;
    }
    // The tree hash table: a tile's cells read the same candidate columns over and over (a crown reaches 2-4 blocks, and a
    // whole tile's cells all ask about the columns in their reach). Four slots a painted column is enough for every
    // candidate of the tile including the ring round it; the cap only keeps a very large test grid from growing it.
    std::size_t treeWant = 1024;
    while (treeWant < columns * 4 && treeWant < (1u << 16)) treeWant *= 2;
    if (treeSlots.size() < treeWant) {
        treeSlots.assign(treeWant, TreeEntry{});
        treeGeneration = 0;
    }
    if (++treeGeneration == 0) {
        for (TreeEntry& e : treeSlots) e.stamp = 0;
        treeGeneration = 1;
    }
}

std::uint64_t LodSurface::BiomeCache::treeHash(std::int64_t seed, int x, int z) {
    if (treeSlots.empty()) return lodTreeHash(seed, x, z);
    const std::uint64_t key = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32) | static_cast<std::uint32_t>(z);
    const std::uint64_t stored = key ^ 0x9E3779B97F4A7C15ull;
    const auto mask = static_cast<std::uint64_t>(treeSlots.size() - 1);
    const auto shift = 64 - std::countr_zero(treeSlots.size());
    auto slot = static_cast<std::uint64_t>((stored * 0x9E3779B97F4A7C15ull) >> shift) & mask;
    for (std::size_t probe = 0; probe < treeSlots.size(); ++probe) {
        TreeEntry& e = treeSlots[slot];
        if (e.stamp != treeGeneration) {
            const std::uint64_t h = lodTreeHash(seed, x, z);
            e.key = key;
            e.hash = h;
            e.stamp = treeGeneration;
            return h;
        }
        if (e.key == key) return e.hash;
        slot = (slot + 1) & mask;
    }
    return lodTreeHash(seed, x, z);
}

BiomeId LodSurface::BiomeCache::at(const OverworldGenerator& generator, int x, int y, int z, int stride) {
    // The key is the coarse place: the game's own biome noise is sampled every four blocks, so four by four columns and four blocks of height share one
    // answer. (Every column of the finest levels used to ask again, sixteen times over for the same place: a third of the LODs' cost was that one lookup.)
    const int quant = stride > 4 ? stride : 4;
    const std::uint64_t key = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x / quant)) << 42) ^
                              (static_cast<std::uint64_t>(static_cast<std::uint32_t>(y >> 2)) << 21) ^
                              static_cast<std::uint32_t>(z / quant);
    const std::uint64_t stored = key + 1u;  // (0 marks a slot this call has not filled)
    const auto mask = static_cast<std::uint64_t>(slots.size() - 1);
    // Fibonacci hashing of the key: the places of a tile are spread out over the whole table instead of clustering in it.
    // (The table is a power of two, so the top bits of the product are the slot.)
    const auto shift = 64 - std::countr_zero(slots.size());
    auto slot = static_cast<std::uint64_t>((stored * 0x9E3779B97F4A7C15ull) >> shift) & mask;
    // (The table is twice the call's columns, so this finds a free slot; the bound is only so that a table that is somehow
    // fuller cannot hang the game: it gives the answer uncached.)
    for (std::size_t probe = 0; probe < slots.size(); ++probe) {
        Entry& e = slots[slot];
        if (e.stamp != generation) {
            const BiomeId biome = generator.biomeAt(x, y, z);
            e.key = stored;
            e.stamp = generation;
            e.value = biome;
            return biome;
        }
        if (e.key == stored) return e.value;
        slot = (slot + 1) & mask;
    }
    return generator.biomeAt(x, y, z);
}

LodColumn LodSurface::paint(int x, int z, int floor, bool varied, int cell, BiomeCache* biomes, int biomeStride) const {
    LodColumn out;
    out.floor = static_cast<std::int16_t>(floor);
    out.ground = LodGround::Water;
    const BiomeId biome = biomes != nullptr ? biomes->at(*generator_, x, floor, z, biomeStride) : generator_->biomeAt(x, floor, z);
    const Look& look = looks_[biome < looks_.size() ? biome : 0];

    if (dimension_ == 1) {  // the Nether: netherrack and its biomes, with the lava sea at y 32 in the hollows
        out.floor = static_cast<std::int16_t>(floor);
        if (floor < seaLevel_) {
            out.water = true;
            out.lava = true;
            out.height = static_cast<std::int16_t>(seaLevel_);
            out.ground = LodGround::Water;
            out.r = 255;
            out.g = 150;
            out.b = 50;
            return out;
        }
        out.height = static_cast<std::int16_t>(floor);
        out.ground = look.kind;
        out.r = out.g = out.b = 255;
        return out;
    }
    if (dimension_ == 2) {  // the End: islands of end stone over the void (a column with no ground is empty)
        out.floor = static_cast<std::int16_t>(floor);
        out.height = static_cast<std::int16_t>(floor);
        out.ground = LodGround::EndStone;
        out.r = out.g = out.b = 255;
        out.empty = floor <= minY_;
        return out;
    }

    if (floor < seaLevel_) {  // under the sea: the top is the water, with a subtle depth gradient
        out.water = true;
        out.height = static_cast<std::int16_t>(seaLevel_);
        if (look.frozen) {  // an ice sheet on the sea
            out.ice = true;
            out.r = out.g = out.b = 255;
            return out;
        }
        // (Measured against the real sea in the same view, the opaque colour was about a quarter too bright: the real water lets the dark sea floor show through it. x 0.78.)
        const float deep = 0.78f * (1.0f - 0.15f * std::clamp(static_cast<float>(seaLevel_ - floor) / 32.0f, 0.0f, 1.0f));
        out.r = byteOf(look.waterR * deep);
        out.g = byteOf(look.waterG * deep);
        out.b = byteOf(look.waterB * deep);
        return out;
    }

    out.height = static_cast<std::int16_t>(floor);
    out.ground = look.kind == Kind::Water ? Kind::Sand : look.kind;  // (the shore of an ocean biome is sand)
    std::uint8_t r = look.r, g = look.g, b = look.b;
    // Snow where it is cold at that height (the game cools the air 0.00125 a block above y 80), and bare rock above the trees on a mountain.
    const float temperature = look.temperature - std::max(0, floor - 80) * 0.00125f;
    if (temperature < 0.15f && look.kind != Kind::Water) {
        r = g = b = 255;
        out.bareSnow = look.kind != Kind::Grass && look.kind != Kind::Mycelium;  // (a cold plain has earth under its snow; a peak has rock)
        out.ground = Kind::Snow;
    } else if (look.kind == Kind::Grass && floor > 155) {
        r = g = b = 255;  // bare rock from here up: no earth on it, so the top and the side of a cliff are stone
        out.ground = Kind::Stone;
    }
    if (varied) {
        // The trees the decoration would put here, found from the seed and the biome alone (worldgen/lod_trees.hpp, which the chunks' own decoration reads too): the same trunk
        // at the same column, so the forest far away is the one the player walks into. Every candidate within a crown's reach is tried, and the highest leaves win. The kinds of
        // the biome come in the order the decoration grows them, so that a tree's kind does not change with the distance it is drawn from.
        const LodTrees trees = look.kind != Kind::Water && biome < trees_.size() ? trees_[biome] : LodTrees{};
        if (trees.kind != 0 && out.height > kSeaLevel && look.kind != Kind::Sand && look.kind != Kind::Stone && look.kind != Kind::Terracotta && out.ground != Kind::Stone) {
            const double density = static_cast<double>(trees.perChunk) / 256.0 * 1.7;  // (the same density, and the same rule of beating, as the decoration)
            // Every cell round a tree asks about the same few candidate columns (its crown and their neighbours): keep each candidate's hash for the tile.
            const auto hashAt = [&](int hx, int hz) { return biomes != nullptr && cell <= 2 ? biomes->treeHash(seed_, hx, hz) : lodTreeHash(seed_, hx, hz); };
            const auto unbeaten = [&](int ux, int uz, double u) {
                for (int dz = -2; dz <= 2; ++dz) {
                    for (int dx = -2; dx <= 2; ++dx) {
                        if ((dx != 0 || dz != 0) && lodTreeUnit(hashAt(ux + dx, uz + dz)) < u) return false;
                    }
                }
                return true;
            };
            const bool fine = cell <= 2;  // (a cell wider than a crown is a share of a forest, not a column of one)
            int reach = 0;
            for (std::uint8_t kind : trees.kinds) reach = std::max(reach, kind == 0 ? 0 : lodTreeCrownRadius(kind));
            int bestTop = -1;
            int bestLow = 0;
            bool bestTrunk = false;
            std::uint8_t bestKind = trees.kind;
            if (cell > 2) {
                // A coarse cell aggregates a 2x2 mini-pyramid of child samples: coverage keeps the ground/height intact
                // for partial canopies, and the majority child chooses the dominant canopy kind and top.
                const double coverage = lodTreeCoverage(trees.perChunk);
                const int q = std::max(1, cell / 4);
                int hits = 0, topSum = 0;
                int kindVotes[8] = {};
                for (int sz = -1; sz <= 1; sz += 2) {
                    for (int sx = -1; sx <= 1; sx += 2) {
                        const std::uint64_t h = hashAt(x + sx * q, z + sz * q);
                        if (lodTreeUnit(h) >= coverage) continue;
                        const std::uint8_t kind = lodTreeKind(h, trees.kinds);
                        const std::uint8_t use = kind == kLodTreeNone ? static_cast<std::uint8_t>(trees.kind) : kind;
                        ++hits;
                        topSum += floor + lodTreeTop(use, h);
                        if (use < 8) ++kindVotes[use];
                    }
                }
                out.canopyCover = static_cast<std::uint8_t>((hits * 255 + 2) / 4);
                if (hits >= 2) {
                    std::uint8_t best = static_cast<std::uint8_t>(trees.kind);
                    int bestVotes = -1;
                    for (int k = 0; k < 8; ++k) {
                        if (kindVotes[k] > bestVotes) {
                            bestVotes = kindVotes[k];
                            best = static_cast<std::uint8_t>(k);
                        }
                    }
                    bestKind = best;
                    bestTop = topSum / hits;
                    bestLow = std::max(floor + 1, bestTop - 4);
                    bestTrunk = false;
                }
            } else {
            for (int tz = z - reach; tz <= z + reach; ++tz) {
                for (int tx = x - reach; tx <= x + reach; ++tx) {
                    double u = 0.0;
                    std::uint64_t h = 0;
                    if (fine) {
                        // (the density first: it turns down about nine candidates in ten with the one hash the candidate needs
                        // anyway, before the 24 hashes of its neighbourhood are spent)
                        h = hashAt(tx, tz);
                        u = lodTreeUnit(h);
                        if (u >= density) continue;
                        if (!unbeaten(tx, tz, u)) continue;
                        const std::uint8_t kind = lodTreeKind(h, trees.kinds);
                        if (kind == kLodTreeNone || std::abs(tx - x) > lodTreeCrownRadius(kind) || std::abs(tz - z) > lodTreeCrownRadius(kind)) continue;
                        LodCrownColumn crown[64];
                        const int n = lodTreeCrown(kind, h, crown, 64);
                        int hit = -1;
                        for (int c = 0; c < n; ++c) {
                            if (tx + crown[c].dx == x && tz + crown[c].dz == z) {
                                hit = c;
                                break;
                            }
                        }
                        if (hit < 0) continue;
                        const int top = floor + lodTreeTop(kind, h);
                        if (top > bestTop) {
                            bestTop = top;
                            bestKind = kind;
                            bestLow = top - crown[hit].low;
                            bestTrunk = (crown[hit].dx == 0 && crown[hit].dz == 0) && (x == tx && z == tz);
                        }
                        continue;
                    }
                    // A far cell is wider than a crown, and only every eighth of its rows reads a column: the trees of the place come to the share of the ground they cover
                    // with leaves (a canopy the size of the near cells' crowns). A column that falls in it is leaves, of the kind its hash gives, at a height of the tree's own:
                    // the forest's edge, its shape and its density stay instead of a thin scatter of single trees.
                    h = hashAt(tx, tz);
                    u = lodTreeUnit(h);
                    if (u >= static_cast<double>(lodTreeCoverage(trees.perChunk))) continue;
                    const std::uint8_t kind = lodTreeKind(h, trees.kinds);
                    const std::uint8_t use = kind == kLodTreeNone ? static_cast<std::uint8_t>(trees.kind) : kind;
                    const int top = floor + lodTreeTop(use, h);
                    if (top > bestTop) {
                        bestTop = top;
                        bestKind = use;
                    }
                }
            }
            }
            if (bestTop > 0) {
                if (cell <= 2) out.canopyCover = 255;
                // The leaf texture is multiplied by the foliage tint of the biome (oak, acacia, jungle, dark oak); birch and spruce leaves have a colour of their own, cherry leaves none.
                r = look.leafR, g = look.leafG, b = look.leafB;
                switch (bestKind) {
                    case 1: r = 0x80, g = 0xA7, b = 0x55; break;
                    case 2: r = 0x61, g = 0x99, b = 0x61; break;
                    case 5: r = g = b = 255; break;
                    default: break;
                }
                out.height = static_cast<std::int16_t>(bestTop);
                out.canopy = static_cast<std::uint8_t>(std::min(bestTop - floor, 255));
                out.canopyLow = static_cast<std::int16_t>(std::clamp(bestLow > 0 ? bestLow : floor, floor, bestTop));
                out.trunk = bestTrunk;
                out.tree = bestKind;
            }
        }
    }
    // A bamboo jungle's bamboo: the predicted forest is only broadleaf crowns, so the stalks that give the biome its
    // look are added as thin textured columns where no crown stands (the far cells are wider than a stalk).
    if (varied && cell <= 2 && look.bamboo && out.height == floor && !out.water && out.ground == Kind::Grass && out.height > kSeaLevel) {
        const std::uint64_t bh = lodTreeHash(seed_ ^ 0x42414D424F4FULL, x, z);
        if (lodTreeUnit(bh) < 0.34) {
            const int height = 4 + static_cast<int>((bh >> 40) % 11u);  // 4..14 blocks
            out.bamboo = static_cast<std::uint8_t>(height);
            out.height = static_cast<std::int16_t>(floor + height);
            r = g = b = 255;
        }
    }
    out.r = r;
    out.g = g;
    out.b = b;
    return out;
}

bool LodSurface::realColumn(const LodChunkSummary& summary, int worldX, int worldZ, LodColumn& out) const {
    const LodRealColumn& c = summary.at(worldX, worldZ);
    if (c.topBlock == 0) return false;  // all air: the caller keeps the predicted column there

    const BlockRegistry& registry = blockRegistry();
    const Block topBlock = static_cast<Block>(c.topBlock);
    const Block groundBlock = static_cast<Block>(c.groundBlock != 0 ? c.groundBlock : c.topBlock);
    const std::string& name = registry.type(topBlock).name;
    const std::string& groundName = registry.type(groundBlock).name;
    const Look& look = looks_[c.biome < looks_.size() ? c.biome : 0];
    const bool water = (c.flags & static_cast<std::uint8_t>(LodRealFlag::Water)) != 0;
    const bool ice = (c.flags & static_cast<std::uint8_t>(LodRealFlag::Ice)) != 0;
    const bool leaves = (c.flags & static_cast<std::uint8_t>(LodRealFlag::Leaves)) != 0;
    const bool snow = (c.flags & static_cast<std::uint8_t>(LodRealFlag::Snow)) != 0;
    const bool lava = (c.flags & static_cast<std::uint8_t>(LodRealFlag::Lava)) != 0;

    out = LodColumn{};
    out.real = true;
    out.topBlock = c.topBlock;
    out.topLayer = c.topLayer;
    out.sideLayer = c.sideLayer;
    out.height = c.topY;
    out.floor = c.groundY;
    out.canopy = c.canopy;
    out.canopyCover = c.canopyCoverage;

    if (water) {
        out.water = true;
        out.ice = ice;
        out.lava = lava;
        out.ground = LodGround::Water;
        out.height = c.topY;  // (the real water surface, not the flat sea level)
        if (lava) {
            out.r = 255, out.g = 150, out.b = 50;
        } else if (ice) {
            out.r = out.g = out.b = 255;
        } else {
            // The depth gradient the predicted sea has, against the same sea in the chunks (a quarter too bright opaque).
            const float deep = 0.78f * (1.0f - 0.15f * std::clamp(static_cast<float>(kSeaLevel - c.topY) / 32.0f, 0.0f, 1.0f));
            out.r = byteOf(look.waterR * deep);
            out.g = byteOf(look.waterG * deep);
            out.b = byteOf(look.waterB * deep);
        }
    } else if (leaves) {
        out.ground = groundOf(groundName);
        out.tree = leafKind(name);
        out.r = look.leafR, out.g = look.leafG, out.b = look.leafB;
        switch (out.tree) {
            case 2: out.r = 0x80, out.g = 0xA7, out.b = 0x55; break;  // birch
            case 3: out.r = 0x61, out.g = 0x99, out.b = 0x61; break;  // spruce
            case 6: out.r = out.g = out.b = 255; break;                // cherry
            default: break;
        }
    } else if (snow) {
        out.ground = LodGround::Snow;
        out.bareSnow = (c.flags & static_cast<std::uint8_t>(LodRealFlag::BareSnow)) != 0;
        out.r = out.g = out.b = 255;
    } else {
        out.ground = groundOf(name);
        // Only grass (and mycelium) is tinted by the biome; a dirt path, sand or stone keeps the picture's own colour.
        const bool tinted = has(name, "grass_block") || has(name, "mycelium");
        if (tinted) out.r = look.r, out.g = look.g, out.b = look.b;
        else out.r = out.g = out.b = 255;
    }

    // The material profile of the column: the runs the chunk really has, each with the tint it is drawn with (the
    // biome's foliage on leaves, its grass on grass, the fluid's own colour on water, lava and ice, and the picture's
    // own colours on everything else). A block the LOD has no family for keeps its own picture: it is not drawn as a
    // generic kind (that is the whole point of keeping the runs).
    out.bandCount = static_cast<std::uint8_t>(std::min<int>(c.bandCount, kLodBands));
    for (int i = 0; i < out.bandCount; ++i) {
        const LodRealBand& source = c.bands[static_cast<std::size_t>(i)];
        LodBand& band = out.bands[static_cast<std::size_t>(i)];
        band.layer = source.layer;
        band.thickness = source.thickness;
        if (source.block == 0) continue;  // a gap (air): its layer stays 0 and the wall has a hole there
        const std::string& bandName = registry.type(static_cast<Block>(source.block)).name;
        if (has(bandName, "leaves")) {
            band.r = look.leafR, band.g = look.leafG, band.b = look.leafB;
            switch (leafKind(bandName)) {
                case 2: band.r = 0x80, band.g = 0xA7, band.b = 0x55; break;  // birch
                case 3: band.r = 0x61, band.g = 0x99, band.b = 0x61; break;  // spruce
                case 6: band.r = band.g = band.b = 255; break;               // cherry
                default: break;
            }
        } else if (has(bandName, "grass_block") || has(bandName, "mycelium")) {
            band.r = look.r, band.g = look.g, band.b = look.b;
        } else if (has(bandName, "water") || has(bandName, "lava") || has(bandName, "ice")) {
            band.r = out.r, band.g = out.g, band.b = out.b;  // the fluid's own colour (the sea's depth gradient, the lava's orange)
        }
    }

    // The real sky/block light (0..15), turned into the colour and brightness the game's own light map gives it
    // (assets/shaders/core/lightmap.fsh): brightness = sky/(4 - 3*sky) + (block/(4 - 3*block))*1.4, the block light warm
    // (#FFD88C, towards white at its brightest), clamped to 1. The curve matters as much as the value: a linear level/15
    // was still 0.8 at level 12 where the game is at 0.5, and 0.47 at level 7 where the game is at 0.18, so the shaded
    // cells of a valley or a pit came out 1.5 to 2.6 times too bright. The block light also lights a place warmly, which
    // max() alone did not. A predicted column keeps the neighbour-shade LodSurface::shadeOf gives it.
    const float sky = static_cast<float>(std::max<int>(c.sky, 0)) / 15.0f;
    const float block = static_cast<float>(std::max<int>(c.block, 0)) / 15.0f;
    const float parabolic = (2.0f * block - 1.0f) * (2.0f * block - 1.0f);
    const float white = 0.9f * parabolic;  // how far the block light's colour has come towards white
    const float blockBrightness = block / (4.0f - 3.0f * block) * 1.4f;
    const float skyBrightness = sky / (4.0f - 3.0f * sky);
    const float lr = std::min(1.0f, skyBrightness + blockBrightness);
    const float lg = std::min(1.0f, skyBrightness + blockBrightness * ((1.0f - white) * 0.84705883f + white));
    const float lb = std::min(1.0f, skyBrightness + blockBrightness * ((1.0f - white) * 0.54901963f + white));
    const float brightest = std::max(lr, std::max(lg, lb));
    out.shade = byteOf(brightest * 255.0f);
    if (brightest > 0.0f) {
        // The hue of the light goes into the tints (the shade above carries its brightness), so a torch in a real column
        // lights its wall warm instead of white. Sky light alone is white: the ratios are 1 and nothing changes.
        const auto warm = [](std::uint8_t channel, float ratio) { return static_cast<std::uint8_t>(std::clamp(static_cast<float>(channel) * ratio + 0.5f, 0.0f, 255.0f)); };
        out.r = warm(out.r, lr / brightest), out.g = warm(out.g, lg / brightest), out.b = warm(out.b, lb / brightest);
        for (std::size_t i = 0; i < static_cast<std::size_t>(out.bandCount); ++i) {
            LodBand& band = out.bands[i];
            band.r = warm(band.r, lr / brightest), band.g = warm(band.g, lg / brightest), band.b = warm(band.b, lb / brightest);
        }
    }
    return true;
}

LodGrid LodSurface::grid(int originX, int originZ, int cell, int cells, LodMode mode) const {
    LodGrid out;
    gridRows(originX, originZ, cell, cells, mode, out, 0, cells + 3);
    return out;
}

struct LodSurface::Workspace {
    std::vector<int> floors;
    std::vector<int> nodes;               // the sparse grid of the mode: every 4th, 8th or 16th column, and the last
    std::vector<int> segment;             // which pair of nodes holds a column of the tile
    std::vector<float> along;             // how far along that pair the column is
    std::vector<std::uint8_t> isNode;     // a side's flags: is this index one of the sparse grid's nodes
    std::vector<float> smooth;            // the interpolation of the node heights, at every column (Direct)
    std::vector<float> blendA, blendB, blendOut;  // one row's two interpolated values and their blend (the AVX2 kernel's input and output)
    std::vector<std::vector<float>> rows; // the heights of each node row, made once
    std::vector<std::uint8_t> rowMade;
    BiomeCache biomes;
};

LodSurface::Workspace& LodSurface::workspace() {
    // (a thread_local pointer: MinGW's emulated TLS runs a thread_local's constructor on one thread only)
    static thread_local Workspace* w = nullptr;
    if (w == nullptr) w = new Workspace();
    return *w;
}

void LodSurface::gridRows(int originX, int originZ, int cell, int cells, LodMode mode, LodGrid& out, int firstRow, int rows) const {
    const int side = cells + 3;
    const auto count = static_cast<std::size_t>(side) * static_cast<std::size_t>(side);
    if (out.side != side || out.columns.size() != count) {  // (a tile made by several threads at once is given one grid, already this size)
        out.side = side;
        out.columns.assign(count, LodColumn{});
    }
    firstRow = std::clamp(firstRow, 0, side);
    rows = std::min(rows, side - firstRow);
    if (rows <= 0) return;
    const int g0 = firstRow, g1 = firstRow + rows - 1;
    Workspace& ws = workspace();  // (this thread's: the tile allocates nothing)
    ws.floors.resize(count);
    std::vector<int>& floors = ws.floors;
    std::vector<int>& nodes = ws.nodes;
    // A column is read in the middle of its cell (g = i + 1).
    const auto xOf = [&](int g) { return originX + (g - 1) * cell + cell / 2; };
    const auto zOf = [&](int g) { return originZ + (g - 1) * cell + cell / 2; };
    const auto at = [&](int gi, int gj) { return static_cast<std::size_t>(gj * side + gi); };
    // The sparse grid of a mode: every `stride`-th index and the last one; then which pair of nodes holds each index, and how far
    // along that pair it is.
    const auto buildNodes = [&](int stride) {
        nodes.clear();
        for (int g = 0; g < side; g += stride) nodes.push_back(g);
        if (nodes.back() != side - 1) nodes.push_back(side - 1);
        const auto n = static_cast<int>(nodes.size());
        ws.segment.resize(static_cast<std::size_t>(side));
        ws.along.resize(static_cast<std::size_t>(side));
        ws.isNode.assign(static_cast<std::size_t>(side), 0);
        for (const int g : nodes) ws.isNode[static_cast<std::size_t>(g)] = 1;
        for (int g = 0, s = 0; g < side; ++g) {
            while (s + 2 < n && nodes[static_cast<std::size_t>(s + 1)] <= g) ++s;
            ws.segment[static_cast<std::size_t>(g)] = s;
            const float span = static_cast<float>(nodes[static_cast<std::size_t>(s + 1)] - nodes[static_cast<std::size_t>(s)]);
            ws.along[static_cast<std::size_t>(g)] = static_cast<float>(g - nodes[static_cast<std::size_t>(s)]) / span;
        }
        ws.rows.resize(static_cast<std::size_t>(n));
        ws.rowMade.assign(static_cast<std::size_t>(n), 0);
        for (auto& row : ws.rows) row.resize(static_cast<std::size_t>(n));
    };

    if (mode == LodMode::Chunk) {
        // The ground of whole chunks, made once each however many of their columns the cells use.
        std::unordered_map<std::uint64_t, std::array<std::int16_t, 256>> chunks;
        for (int gj = g0; gj <= g1; ++gj) {
            for (int gi = 0; gi < side; ++gi) {
                const int x = xOf(gi), z = zOf(gj);
                const std::uint64_t key = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x >> 4)) << 32) | static_cast<std::uint32_t>(z >> 4);
                auto it = chunks.find(key);
                if (it == chunks.end()) {
                    std::array<std::int16_t, 256> heights;
                    generator_->surfaceHeights(x >> 4, z >> 4, heights);
                    it = chunks.emplace(key, heights).first;
                }
                floors[at(gi, gj)] = it->second[static_cast<std::size_t>((x & 15) + 16 * (z & 15))];
            }
        }
    } else if (mode == LodMode::Direct) {
        // The real height of every column, found fast: the full search on a sparse grid (every 4th column and the last), and every other column searched from a guess, the
        // interpolation of the nodes corrected by how wrong it was at the columns just made (terrain errors run in patches), which the search usually confirms in two or three
        // probes. A band probes only the node rows it interpolates between: probing them all for every band would be most of what a band saves.
        buildNodes(4);
        const auto n = static_cast<int>(nodes.size());
        ws.smooth.resize(count);
        std::vector<float>& smooth = ws.smooth;  // the interpolation of the nodes, at every column
        const auto nodesAt = [&](int b) -> const std::vector<float>& {  // the heights of node row b, probed once
            std::vector<float>& row = ws.rows[static_cast<std::size_t>(b)];
            if (ws.rowMade[static_cast<std::size_t>(b)] == 0) {
                ws.rowMade[static_cast<std::size_t>(b)] = 1;
                for (int a = 0; a < n; ++a) {
                    row[static_cast<std::size_t>(a)] = static_cast<float>(
                        dimension_ != 0 ? surfaceHeight(xOf(nodes[static_cast<std::size_t>(a)]), zOf(nodes[static_cast<std::size_t>(b)]))
                                        : generator_->surfaceHeightQuickAt(xOf(nodes[static_cast<std::size_t>(a)]), zOf(nodes[static_cast<std::size_t>(b)])));
                }
            }
            return row;
        };
        for (int gj = g0; gj <= g1; ++gj) {
            const int sj = ws.segment[static_cast<std::size_t>(gj)];
            const float fj = ws.along[static_cast<std::size_t>(gj)];
            const std::vector<float>& lowRow = nodesAt(sj);
            const std::vector<float>& highRow = nodesAt(sj + 1);
            for (int gi = 0; gi < side; ++gi) {
                const int si = ws.segment[static_cast<std::size_t>(gi)];
                const float fi = ws.along[static_cast<std::size_t>(gi)];
                const float low = lowRow[static_cast<std::size_t>(si)] * (1.0f - fi) + lowRow[static_cast<std::size_t>(si + 1)] * fi;
                const float high = highRow[static_cast<std::size_t>(si)] * (1.0f - fi) + highRow[static_cast<std::size_t>(si + 1)] * fi;
                smooth[at(gi, gj)] = low * (1.0f - fj) + high * fj;
                if (ws.isNode[static_cast<std::size_t>(gi)] != 0 && ws.isNode[static_cast<std::size_t>(gj)] != 0) {
                    floors[at(gi, gj)] = static_cast<int>(smooth[at(gi, gj)]);  // (exact: the node's own height)
                    continue;
                }
                // The correction made by the column already made before this one, in the same row (the terrain's errors run in patches). The column below is not
                // used: a row then depends on nothing but itself, so the rows can be made in any order, by any number of threads, and the tile is the same tile
                // every time it is made (a tile remade after the settings change, with a different band count, does not move).
                const float guess = gi > 0 ? smooth[at(gi, gj)] + (static_cast<float>(floors[at(gi - 1, gj)]) - smooth[at(gi - 1, gj)]) : smooth[at(gi, gj)];
                floors[at(gi, gj)] = generator_->surfaceHeightNear(xOf(gi), zOf(gj), static_cast<int>(std::lround(guess)));
            }
        }
    } else if (mode == LodMode::Approximate) {
        // The stand-in: the preliminary surface on a four-column grid, interpolated between. It is a shape for the gap while the real tile is made (and no longer used for
        // the far end, which now reads real heights too), and it costs a sixteenth of Preliminary's height work; the paint below still gives every column its biome.
        buildNodes(4);
        const auto n = static_cast<int>(nodes.size());
        const auto nodesAt = [&](int b) -> const std::vector<float>& {
            std::vector<float>& row = ws.rows[static_cast<std::size_t>(b)];
            if (ws.rowMade[static_cast<std::size_t>(b)] == 0) {
                ws.rowMade[static_cast<std::size_t>(b)] = 1;
                for (int a = 0; a < n; ++a) {
                    row[static_cast<std::size_t>(a)] = static_cast<float>(
                        dimension_ != 0 ? surfaceHeight(xOf(nodes[static_cast<std::size_t>(a)]), zOf(nodes[static_cast<std::size_t>(b)]))
                                        : generator_->preliminarySurfaceAt(xOf(nodes[static_cast<std::size_t>(a)]), zOf(nodes[static_cast<std::size_t>(b)])));
                }
            }
            return row;
        };
        for (int gj = g0; gj <= g1; ++gj) {
            const int sj = ws.segment[static_cast<std::size_t>(gj)];
            const float fj = ws.along[static_cast<std::size_t>(gj)];
            const std::vector<float>& lowRow = nodesAt(sj);
            const std::vector<float>& highRow = nodesAt(sj + 1);
            for (int gi = 0; gi < side; ++gi) {
                const int si = ws.segment[static_cast<std::size_t>(gi)];
                const float fi = ws.along[static_cast<std::size_t>(gi)];
                const float low = lowRow[static_cast<std::size_t>(si)] * (1.0f - fi) + lowRow[static_cast<std::size_t>(si + 1)] * fi;
                const float high = highRow[static_cast<std::size_t>(si)] * (1.0f - fi) + highRow[static_cast<std::size_t>(si + 1)] * fi;
                floors[at(gi, gj)] = static_cast<int>(std::lround(low * (1.0f - fj) + high * fj));
            }
        }
    } else {
        if (mode == LodMode::Residual && dimension_ != 0) {
            // (the Nether and the End read the real ground directly at the residual nodes below: there is no preliminary surface to add them to)
            floors.assign(count, 0);
        } else if (mode == LodMode::Residual && cell >= 16) {
            // A far cell's preliminary surface is smooth: read it every fourth column and interpolate between (the correction below is still read every node).
            buildNodes(4);
            const int n = static_cast<int>(nodes.size());
            for (int b = 0; b < n; ++b) {
                std::vector<float>& row = ws.rows[static_cast<std::size_t>(b)];
                for (int a = 0; a < n; ++a) {
                    const int x = xOf(nodes[static_cast<std::size_t>(a)]), z = zOf(nodes[static_cast<std::size_t>(b)]);
                    row[static_cast<std::size_t>(a)] = static_cast<float>(generator_->preliminarySurfaceAt(x, z));
                }
            }
            for (int gj = g0; gj <= g1; ++gj) {
                const int sj = ws.segment[static_cast<std::size_t>(gj)];
                const float fj = ws.along[static_cast<std::size_t>(gj)];
                const std::vector<float>& lowRow = ws.rows[static_cast<std::size_t>(sj)];
                const std::vector<float>& highRow = ws.rows[static_cast<std::size_t>(sj + 1)];
                for (int gi = 0; gi < side; ++gi) {
                    const int si = ws.segment[static_cast<std::size_t>(gi)];
                    const float fi = ws.along[static_cast<std::size_t>(gi)];
                    const float low = lowRow[static_cast<std::size_t>(si)] * (1.0f - fi) + lowRow[static_cast<std::size_t>(si + 1)] * fi;
                    const float high = highRow[static_cast<std::size_t>(si)] * (1.0f - fi) + highRow[static_cast<std::size_t>(si + 1)] * fi;
                    floors[at(gi, gj)] = static_cast<int>(std::lround(low * (1.0f - fj) + high * fj));
                }
            }
        } else {
            for (int gj = g0; gj <= g1; ++gj) {
                for (int gi = 0; gi < side; ++gi) {
                    const int x = xOf(gi), z = zOf(gj);
                    floors[at(gi, gj)] = dimension_ != 0 ? surfaceHeight(x, z) : generator_->preliminarySurfaceAt(x, z);
                }
            }
        }
    }
    const int nodeStride = cell <= 8 ? 8 : 16;  // (a far cell is wide: every sixteenth column is plenty of correction for it)
    if (mode == LodMode::Residual) {
        // The real height on a sparse grid (every eighth column, or every sixteenth for the far end, and the last one), and the difference from the preliminary surface spread
        // over the columns between.
        // (Every fourth column was one exact height in sixteen: four times the exact probes for a correction that is interpolated anyway, and each probe is a gallop
        // through the density, the most expensive thing a column does.)
        buildNodes(nodeStride);
        const auto n = static_cast<int>(nodes.size());
        const auto residualAt = [&](int b) -> const std::vector<float>& {
            std::vector<float>& row = ws.rows[static_cast<std::size_t>(b)];
            if (ws.rowMade[static_cast<std::size_t>(b)] == 0) {
                ws.rowMade[static_cast<std::size_t>(b)] = 1;
                for (int a = 0; a < n; ++a) {
                    const int gi = nodes[static_cast<std::size_t>(a)], gj = nodes[static_cast<std::size_t>(b)];
                    // (the node's preliminary surface is already in `floors`: asking for it again was one more evaluation of the climate per node)
                    const int x = xOf(gi), z = zOf(gj);
                    const int height = dimension_ != 0 ? surfaceHeight(x, z) : generator_->surfaceHeightNear(x, z, floors[at(gi, gj)]);
                    row[static_cast<std::size_t>(a)] = static_cast<float>(height - floors[at(gi, gj)]);
                }
            }
            return row;
        };
        ws.blendA.resize(static_cast<std::size_t>(side));
        ws.blendB.resize(static_cast<std::size_t>(side));
        ws.blendOut.resize(static_cast<std::size_t>(side));
        for (int gj = g0; gj <= g1; ++gj) {
            const int sj = ws.segment[static_cast<std::size_t>(gj)];
            const float fj = ws.along[static_cast<std::size_t>(gj)];
            const std::vector<float>& lowRow = residualAt(sj);
            const std::vector<float>& highRow = residualAt(sj + 1);
            for (int gi = 0; gi < side; ++gi) {
                const int si = ws.segment[static_cast<std::size_t>(gi)];
                const float fi = ws.along[static_cast<std::size_t>(gi)];
                ws.blendA[static_cast<std::size_t>(gi)] = lowRow[static_cast<std::size_t>(si)] * (1.0f - fi) + lowRow[static_cast<std::size_t>(si + 1)] * fi;
                ws.blendB[static_cast<std::size_t>(gi)] = highRow[static_cast<std::size_t>(si)] * (1.0f - fi) + highRow[static_cast<std::size_t>(si + 1)] * fi;
            }
#if defined(__x86_64__) || defined(__i386__)
            if (lodHasAvx2()) lodBlendRowAvx2(side, ws.blendA.data(), ws.blendB.data(), fj, 1.0f - fj, ws.blendOut.data());
            else
#endif
            {
                for (int gi = 0; gi < side; ++gi) ws.blendOut[static_cast<std::size_t>(gi)] = ws.blendA[static_cast<std::size_t>(gi)] * (1.0f - fj) + ws.blendB[static_cast<std::size_t>(gi)] * fj;
            }
            for (int gi = 0; gi < side; ++gi) floors[at(gi, gj)] += static_cast<int>(std::lround(ws.blendOut[static_cast<std::size_t>(gi)]));
        }
    }
    // Near the chunks the biome is needed for almost every block; further out the same biome covers a
    // wider stretch, and a coarse lookup loses nothing at that distance (two cells in the middle,
    // four at the far end).
    const int biomeStride = cell <= 2 ? 1 : (cell <= 8 ? cell * 2 : cell * 4);
    // A new tile: the cache takes a generation (so nothing has to be cleared) and is sized for the columns the paint below
    // reads. (`column()` asks the generator directly: one lookup has nothing to share with.)
    ws.biomes.begin(count);
    for (int gj = g0; gj <= g1; ++gj) {
        for (int gi = 0; gi < side; ++gi) {
            out.columns[at(gi, gj)] = paint(xOf(gi), zOf(gj), floors[at(gi, gj)], true, cell, &ws.biomes, biomeStride);
        }
    }
    // (The light of a cell comes from its neighbours, and the mesher has them all: LodRenderer::buildColumns reads them there, so that no band depends on another.)
}

}  // namespace falcon::worldgen
