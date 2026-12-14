// Falcon's terrain against the game's own: the comparison behind the 1:1 claim, chunk by chunk, stage by stage.
//
// The game's chunks come from a world the real server generated (tools/terrain/gen_reference.ps1: Paper 26.3 headless, /locate biome and /forceload, no client and no window).
// This tool reads those region files and, for every chunk the game saved, generates the same chunk with Falcon and compares the two block by block. For a difference it says which
// block the game has there instead, where, and which stage of the generator produced Falcon's side of it:
//
//   terrain    the noise fill: density, aquifers (water/lava), bedrock and deepslate
//   surface    the surface rules (grass, dirt, sand, gravel, the sea floor)
//   carver     the caves and canyons (the Overworld) or the Nether's caves: a cave the game has and Falcon does not (or the other way round) lands here
//   feature    the placed features: trees, plants, ores, sculk, dripstone, lakes, icebergs ...
//   structure  the buildings drawn after the features (villages, temples, the fortress, the end city)
//   decoration Nether/End only: their features and buildings are applied as one stage there
//
// The attribution is measured, not guessed. Each chunk is made through the generator's own stages (the fill alone; with the surface rules; with the carvers; with the features; with
// the buildings), and a difference is put on the first stage whose block changes what the game has there. A block the game has that no Falcon stage ever makes is reported as a
// plant/building material the port is missing (a `feature` or `structure` cause), or as the terrain base itself (`unexplained`).
//
// The world is a world folder the game wrote (its region files). The seed is Falcon's; pass it with --seed (it is read from level.dat or data/minecraft/world_gen_settings.dat when
// it can be). `--data` is the folder that holds the game's data/ and biome-parameters/ (the parent of the assets folder).
//
//   falcon_terrain_compare --world <world folder> --seed <n> [--dimension overworld|nether|end|all]
//                           [--data <dir>] [--csv <file>] [--top N] [--limit N] [--rect x1,z1,x2,z2]
//
// It prints a line per chunk (match %, the stages the differences fall in, the biggest cause with an example), a table of causes by block count for the whole dimension, one per
// biome, and one over every dimension. With --csv the same per-chunk numbers go to a file for a spreadsheet or a re-run of the analysis.
#include "falcon/assets/asset_locator.hpp"
#include "falcon/assets/nbt.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/features.hpp"
#include "falcon/world/proto_window.hpp"
#include "falcon/world/nether_decoration.hpp"
#include "falcon/world/structures.hpp"
#include "falcon/worldgen/beardifier.hpp"
#include "falcon/worldgen/nether_carver.hpp"
#include "falcon/worldgen/overworld_generator.hpp"
#include "falcon/worldgen/underground.hpp"

#include <stb_image.h>  // (the declaration of stbi_zlib_decode_malloc)

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using namespace falcon;

namespace {

// --probe <block>,<cx>,<cz>: where one block sits in that chunk, in the game's world and in Falcon's (see compareChunk).
// <cz> as `*` prints one summary line per chunk instead of the table of one.
std::string g_probeBlock;
int g_probeChunk[2] = {0, 0};
constexpr int kProbeEveryChunk = std::numeric_limits<int>::min();

// --at <x>,<y>,<z>: one column, the game's block and Falcon's at every stage, top down. The first question to ask of one
// difference that a whole decoration pass hangs on: which stage made our block, and what is under and over it.
int g_atPos[3] = {0, 0, 0};
bool g_at = false;
int g_atRadius = 2;

// --caves <cx>,<cz>: the caves the game has and Falcon does not, as the shapes they make. A carver's tunnel is a long,
// thin, branching tube; a noise cave (the density function's cheese and spaghetti) is a rounded room of a different scale.
// Printing them as connected pieces with their boxes is the first question to ask of a "the game has a cave, we do not"
// difference: which of the two made it.
int g_caveChunk[2] = {0, 0};
bool g_caves = false;

// A block state the game has and Falcon's registry does not: kept apart from air, so it can never be counted as a match (and named in the report). Real state ids end far below this
// (26.3 has about 35,700 states).
constexpr std::uint16_t kUnknownBase = 0xFF00;
std::vector<std::string> g_unknownStates;
std::unordered_map<std::string, std::uint16_t> g_unknownIndex;
bool isUnknown(Block b) { return stateId(b) >= kUnknownBase; }
Block unknownBlock(const std::string& text) {
    const auto it = g_unknownIndex.find(text);
    if (it != g_unknownIndex.end()) return static_cast<Block>(kUnknownBase + it->second);
    const auto id = static_cast<std::uint16_t>(g_unknownStates.size());
    g_unknownStates.push_back(text);
    g_unknownIndex.emplace(text, id);
    return static_cast<Block>(kUnknownBase + id);
}

// ---- the Anvil region files the game writes ---------------------------------------------------------------------------------------------------------------------
// (The same reader as src/game/vanilla_compare.cpp: deflate, gzip or uncompressed chunks.)
class RegionFiles {
public:
    explicit RegionFiles(fs::path dir) : dir_(std::move(dir)) {}
    [[nodiscard]] bool present() const { return fs::exists(dir_); }

    std::optional<NbtTag> chunk(int cx, int cz) {
        const std::vector<unsigned char>& file = region(cx >> 5, cz >> 5);
        if (file.size() < 8192) return std::nullopt;
        const std::size_t index = static_cast<std::size_t>((cx & 31) + (cz & 31) * 32) * 4;
        const std::uint32_t entry = (static_cast<std::uint32_t>(file[index]) << 24) | (static_cast<std::uint32_t>(file[index + 1]) << 16) |
                                    (static_cast<std::uint32_t>(file[index + 2]) << 8) | file[index + 3];
        const std::size_t offset = static_cast<std::size_t>(entry >> 8) * 4096;
        if (entry == 0 || offset + 5 > file.size()) return std::nullopt;
        const std::uint32_t length = (static_cast<std::uint32_t>(file[offset]) << 24) | (static_cast<std::uint32_t>(file[offset + 1]) << 16) |
                                     (static_cast<std::uint32_t>(file[offset + 2]) << 8) | file[offset + 3];
        const unsigned compression = file[offset + 4];
        if (length < 1 || offset + 4 + length > file.size()) return std::nullopt;
        const unsigned char* data = file.data() + offset + 5;
        const std::size_t size = length - 1;
        std::vector<unsigned char> raw;
        if (compression == 2) {
            int out = 0;
            char* inflated = stbi_zlib_decode_malloc(reinterpret_cast<const char*>(data), static_cast<int>(size), &out);
            if (inflated == nullptr) return std::nullopt;
            raw.assign(reinterpret_cast<unsigned char*>(inflated), reinterpret_cast<unsigned char*>(inflated) + out);
            std::free(inflated);
        } else if (compression == 1) {
            auto un = gunzip(data, size);
            if (!un) return std::nullopt;
            raw = std::move(*un);
        } else if (compression == 3) {
            raw.assign(data, data + size);
        } else {
            return std::nullopt;
        }
        return parseNbt(raw);
    }

    // Every chunk coordinate the region files hold, so the comparison covers what the game really saved.
    std::vector<ChunkPos> allChunks() {
        std::vector<ChunkPos> out;
        std::error_code ec;
        for (const auto& entry : fs::directory_iterator(dir_, ec)) {
            if (!entry.is_regular_file()) continue;
            const std::string name = entry.path().filename().string();
            int rx = 0, rz = 0;
            if (std::sscanf(name.c_str(), "r.%d.%d.mca", &rx, &rz) != 2) continue;
            const std::vector<unsigned char>& file = region(rx, rz);
            if (file.size() < 8192) continue;
            for (int i = 0; i < 1024; ++i) {
                const std::size_t at = static_cast<std::size_t>(i) * 4;
                if ((file[at] | file[at + 1] | file[at + 2] | file[at + 3]) == 0) continue;
                out.push_back(ChunkPos{rx * 32 + (i & 31), rz * 32 + (i >> 5)});
            }
        }
        std::sort(out.begin(), out.end(), [](const ChunkPos& a, const ChunkPos& b) { return std::tie(a.x, a.z) < std::tie(b.x, b.z); });
        return out;
    }

private:
    const std::vector<unsigned char>& region(int rx, int rz) {
        const auto key = std::make_pair(rx, rz);
        auto it = cache_.find(key);
        if (it == cache_.end()) {
            std::vector<unsigned char> bytes;
            std::ifstream in(dir_ / ("r." + std::to_string(rx) + "." + std::to_string(rz) + ".mca"), std::ios::binary);
            if (in) bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            it = cache_.emplace(key, std::move(bytes)).first;
        }
        return it->second;
    }
    fs::path dir_;
    std::map<std::pair<int, int>, std::vector<unsigned char>> cache_;
};

// "minecraft:oak_stairs[facing=east,half=bottom]" for a palette entry.
std::string stateText(const NbtTag& entry) {
    if (entry.type == NbtTag::Type::String) return entry.text;  // (26.x writes a state with no properties as a plain string)
    std::string out = entry.getString("id");
    if (out.empty()) out = entry.getString("Name");
    if (out.empty()) {
        for (const auto& [k, v] : entry.fields) {
            if (v.type == NbtTag::Type::String && !v.text.empty()) {
                out = v.text;
                break;
            }
        }
    }
    const NbtTag* props = entry.get("properties");
    if (props == nullptr) props = entry.get("Properties");
    if (props != nullptr && !props->fields.empty()) {
        out += '[';
        bool first = true;
        for (const auto& [k, v] : props->fields) {
            if (!first) out += ',';
            first = false;
            out += k + "=" + v.text;
        }
        out += ']';
    }
    return out;
}

// The blocks and biomes of one chunk of the game's, in Falcon's own ids. Index (y - kMinY) + kWorldHeight * (x + 16 * z); y spans the whole world, and the blocks outside the
// dimension's own range stay air. The compared volume is the dimension's range (the Overworld's 384, the Nether's and the End's 128), so an unsurprising empty sky does not flatter
// the percentage.
struct VanillaChunk {
    std::vector<Block> blocks = std::vector<Block>(static_cast<std::size_t>(kWorldHeight) * 256, Block::Air);
    std::vector<std::uint16_t> biomeOf;  // per 4x4x4 cell of the world: quartIndex(), a table index into g_biomes
    std::unordered_map<std::string, std::uint64_t> unknown;
    bool hasBiomes = false;
    int nonAir = 0;                // blocks that are not air, for the decode's sanity check
    int heightmapMismatches = -1;  // -1: the chunk brought no heightmap; otherwise the columns whose decoded top differs from the game's WORLD_SURFACE
    bool anyNonAirPalette = false;  // a palette entry that is not air (a void chunk has none, so decoding it as air is right)
};
std::vector<std::string> g_biomes;
std::unordered_map<std::string, std::uint16_t> g_biomeIndex;
std::uint16_t biomeIndex(const std::string& name) {
    const auto it = g_biomeIndex.find(name);
    if (it != g_biomeIndex.end()) return it->second;
    const auto id = static_cast<std::uint16_t>(g_biomes.size());
    g_biomes.push_back(name);
    g_biomeIndex.emplace(name, id);
    return id;
}

constexpr int kQuartMinY = kMinY / 4;          // -16
constexpr int kQuartCount = kWorldHeight / 4;  // 96
inline std::size_t quartIndex(int x, int y, int z) {
    const int qy = (y >> 2) - kQuartMinY;
    const int qx = (x >> 2) & 3, qz = (z >> 2) & 3;
    return static_cast<std::size_t>(qy) * 16 + static_cast<std::size_t>(qz * 4 + qx);
}

// Palette-container data (BitStorage: values of `bits` bits, none spanning two longs).
void unpack(const NbtTag* data, int bits, int count, const std::vector<std::uint16_t>& palette, std::uint16_t* out) {
    if (palette.size() == 1 || data == nullptr || data->numbers.empty()) {
        std::fill(out, out + count, palette.empty() ? std::uint16_t{0} : palette[0]);
        return;
    }
    const int perLong = 64 / bits;
    const std::uint64_t mask = (1ull << bits) - 1;
    for (int i = 0; i < count; ++i) {
        const std::size_t word = static_cast<std::size_t>(i / perLong);
        if (word >= data->numbers.size()) { out[i] = 0; continue; }
        const std::uint64_t value = (static_cast<std::uint64_t>(data->numbers[word]) >> ((i % perLong) * bits)) & mask;
        out[i] = value < palette.size() ? palette[value] : 0;
    }
}

bool readVanillaChunk(const NbtTag& rootIn, const BlockRegistry& registry, int minY, int height, int logicalHeight, int cx, int cz, VanillaChunk& out) {
    const NbtTag* root = &rootIn;
    if (const NbtTag* level = rootIn.get("Level")) root = level;  // (the older, wrapped form)
    const NbtTag* sections = root->get("sections");
    if (sections == nullptr) return false;
    std::fill(out.blocks.begin(), out.blocks.end(), Block::Air);
    out.biomeOf.assign(static_cast<std::size_t>(kQuartCount) * 16, 0);
    out.hasBiomes = false;
    out.nonAir = 0;
    out.heightmapMismatches = -1;
    out.anyNonAirPalette = false;
    const int minSection = minY / 16;      // (-4 for the Overworld, 0 for the Nether and the End)
    const int sectionCount = height / 16;  // (24 / 8)
    const bool debug = std::getenv("FALCON_COMPARE_DEBUG") != nullptr;
    for (const NbtTag& s : sections->items) {
        const int sy = static_cast<int>(s.getInt("Y")) - minSection;
        if (sy < 0 || sy >= sectionCount) continue;
        if (debug) {
            const NbtTag* st = s.get("block_states");
            const NbtTag* pal = st != nullptr ? st->get("palette") : nullptr;
            const NbtTag* dat = st != nullptr ? st->get("data") : nullptr;
            std::fprintf(stderr, "[decode] chunk %d,%d section Y=%lld sy=%d states=%d palette=%zu data=%zu first='%s'\n", cx, cz,
                         static_cast<long long>(s.getInt("Y")), sy, st != nullptr ? 1 : 0, pal != nullptr ? pal->items.size() : 0,
                         dat != nullptr ? dat->numbers.size() : 0, pal != nullptr && !pal->items.empty() ? stateText(pal->items[0]).c_str() : "");
        }
        const int worldY0 = minY + sy * 16;
        if (const NbtTag* states = s.get("block_states")) {
            const NbtTag* paletteTag = states->get("palette");
            if (paletteTag != nullptr && !paletteTag->items.empty()) {
                std::vector<std::uint16_t> palette;
                palette.reserve(paletteTag->items.size());
                for (const NbtTag& entry : paletteTag->items) {
                    const std::string text = stateText(entry);
                    if (const auto parsed = registry.parse(text)) {
                        palette.push_back(stateId(*parsed));
                        if (!registry.isAir(*parsed)) out.anyNonAirPalette = true;
                    } else {
                        ++out.unknown[text];
                        palette.push_back(stateId(unknownBlock(text)));
                        out.anyNonAirPalette = true;
                    }
                }
                int bits = 4;
                while ((std::size_t{1} << bits) < palette.size()) ++bits;
                std::vector<std::uint16_t> packed(4096, 0);
                unpack(states->get("data"), bits, 4096, palette, packed.data());
                for (int i = 0; i < 4096; ++i) {
                    const int lx = i & 15, lz = (i >> 4) & 15, ly = i >> 8;
                    out.blocks[static_cast<std::size_t>(worldY0 + ly - kMinY) + static_cast<std::size_t>(kWorldHeight) * static_cast<std::size_t>(lx + 16 * lz)] =
                        static_cast<Block>(packed[static_cast<std::size_t>(i)]);
                }
            }
        }
        if (const NbtTag* biomes = s.get("biomes")) {
            const NbtTag* paletteTag = biomes->get("palette");
            if (paletteTag != nullptr && !paletteTag->items.empty()) {
                std::vector<std::uint16_t> palette;
                palette.reserve(paletteTag->items.size());
                for (const NbtTag& entry : paletteTag->items) palette.push_back(biomeIndex(entry.text));
                int bits = 1;
                while ((std::size_t{1} << bits) < palette.size()) ++bits;
                std::vector<std::uint16_t> packed(64, 0);
                unpack(biomes->get("data"), bits, 64, palette, packed.data());
                // PalettedContainer<Biome> indexes the 4x4x4 cell as (y << 4) | (z << 2) | x.
                for (int i = 0; i < 64; ++i) {
                    const int lx = i & 3, lz = (i >> 2) & 3, ly = i >> 4;
                    out.biomeOf[quartIndex(lx * 4, worldY0 + ly * 4, lz * 4)] = packed[static_cast<std::size_t>(i)];
                }
                out.hasBiomes = true;
            }
        }
    }
    for (const Block b : out.blocks) {
        if (!registry.isAir(b)) ++out.nonAir;
    }
    // The game's own heightmap is an independent copy of the terrain's surface: if the blocks decoded correctly, every column's top non-air block must be exactly where the
    // game says it is. A chunk whose decode disagrees is not compared at all - a wrong decode makes every percentage meaningless.
    if (const NbtTag* maps = root->get("Heightmaps")) {
        if (const NbtTag* surface = maps->get("WORLD_SURFACE"); surface != nullptr && !surface->numbers.empty()) {
            int bits = 1;
            while ((1 << bits) < height + 1) ++bits;  // (the chunk's own height: 9 for both the 384-tall Overworld and the 256-tall Nether/End)
            const int perLong = 64 / bits;
            const std::uint64_t mask = (1ull << bits) - 1;
            int mismatches = 0;
            for (int z = 0; z < 16; ++z) {
                for (int x = 0; x < 16; ++x) {
                    int top = std::min(minY + height - 1, minY + logicalHeight - 1);  // (the heightmap ignores blocks above the logical height)
                    while (top >= minY && registry.isAir(out.blocks[static_cast<std::size_t>(top - kMinY) + static_cast<std::size_t>(kWorldHeight) * static_cast<std::size_t>(x + 16 * z)])) --top;
                    const int column = x + 16 * z;
                    const std::size_t word = static_cast<std::size_t>(column / perLong);
                    if (word >= surface->numbers.size()) { ++mismatches; continue; }
                    const int stored = static_cast<int>((static_cast<std::uint64_t>(surface->numbers[word]) >> ((column % perLong) * bits)) & mask);
                    const int expectedTop = minY + stored - 1;  // (the first free block is the top block + 1)
                    if ((stored == 0 && top >= minY) || (stored != 0 && top != expectedTop)) ++mismatches;
                }
            }
            out.heightmapMismatches = mismatches;
        }
    }
    if (out.heightmapMismatches > 26) {  // more than a tenth of the columns disagree: not a fluid that moved, a wrong read
        std::fprintf(stderr, "[compare] WARNING chunk %d,%d: the decoded blocks disagree with the game's own heightmap in %d of 256 columns; not compared\n", cx, cz, out.heightmapMismatches);
        return false;
    }
    if (out.nonAir == 0) {
        if (out.anyNonAirPalette) {
            std::fprintf(stderr, "[compare] WARNING chunk %d,%d: its palette holds blocks but the decode found none; not compared\n", cx, cz);
            return false;
        }
        return true;  // (the End's void: every palette is air, so decoding to air is right and the chunk compares as all air)
    }
    const int volume = height * 256;
    if (out.heightmapMismatches < 0 && height == 384 && out.nonAir < volume * 30 / 100) {
        std::fprintf(stderr, "[compare] WARNING chunk %d,%d: decoded as %d non-air blocks of %d, with no heightmap to check it; not compared\n", cx, cz, out.nonAir, volume);
        return false;
    }
    if (debug) std::fprintf(stderr, "[decode] chunk %d,%d non-air %d of %d, heightmap mismatches %d\n", cx, cz, out.nonAir, volume, out.heightmapMismatches);
    return true;
}

// ---- the stages of Falcon's generation -----------------------------------------------------------------------------------------------------------------------------

enum class Stage : int { Terrain = 0, Surface, Carver, Feature, Structure, Decoration, Missing, State, Unexplained, Count };
const char* stageName(Stage s) {
    switch (s) {
        case Stage::Terrain: return "terrain";
        case Stage::Surface: return "surface";
        case Stage::Carver: return "carver";
        case Stage::Feature: return "feature";
        case Stage::Structure: return "structure";
        case Stage::Decoration: return "decoration";
        case Stage::Missing: return "missing";
        case Stage::State: return "state";
        case Stage::Unexplained: return "unexplained";
        case Stage::Count: break;
    }
    return "?";
}

// A cause of differences. The comparison keys it on interned name ids; the strings are only made when the report is printed.
using CauseKey = std::tuple<int, int, int>;  // (stage, vanilla name id, Falcon name id)
struct CauseRow {
    std::uint64_t count = 0;
    int minY = 1 << 30, maxY = -(1 << 30);
    int exX = 0, exY = 0, exZ = 0;
    void add(int x, int y, int z) {
        ++count;
        minY = std::min(minY, y);
        maxY = std::max(maxY, y);
        if (count == 1) {
            exX = x;
            exY = y;
            exZ = z;
        }
    }
};
using CauseMap = std::unordered_map<std::uint64_t, CauseRow>;
std::uint64_t causeKey(int stage, int vanillaName, int falconName) {
    return (static_cast<std::uint64_t>(stage) << 44) | (static_cast<std::uint64_t>(vanillaName) << 22) | static_cast<std::uint64_t>(falconName);
}

struct ChunkStats {
    int cx = 0, cz = 0;
    std::string biome = "(none)";
    int biomeCells = 0;           // the columns whose ground cell the game stored a biome for (see compareChunk)
    int biomeMismatch = 0;       // and of those, the ones Falcon's biome source names differently
    std::uint64_t compared = 0, sameName = 0, sameState = 0, unknown = 0;
    std::array<std::uint64_t, static_cast<std::size_t>(Stage::Count)> byStage{};
    CauseMap causes;
};

struct Accum {
    std::uint64_t chunks = 0, compared = 0, sameName = 0, sameState = 0, unknown = 0, biomeCells = 0, biomeMismatch = 0;
    std::array<std::uint64_t, static_cast<std::size_t>(Stage::Count)> byStage{};
    CauseMap causes;
    void add(const ChunkStats& s) {
        ++chunks;
        compared += s.compared;
        sameName += s.sameName;
        sameState += s.sameState;
        unknown += s.unknown;
        biomeCells += static_cast<std::uint64_t>(s.biomeCells);
        biomeMismatch += static_cast<std::uint64_t>(s.biomeMismatch);
        for (std::size_t i = 0; i < byStage.size(); ++i) byStage[i] += s.byStage[i];
        for (const auto& [key, row] : s.causes) {
            CauseRow& into = causes[key];
            const bool first = into.count == 0;
            into.count += row.count;
            into.minY = std::min(into.minY, row.minY);
            into.maxY = std::max(into.maxY, row.maxY);
            if (first) {
                into.exX = row.exX;
                into.exY = row.exY;
                into.exZ = row.exZ;
            }
        }
    }
};

// Falcon's names, interned: comparing two million blocks then costs an integer compare, not a string.
class Names {
public:
    explicit Names(const BlockRegistry& registry) : registry_(registry), cache_(65536, -1) { ensure("air"); }
    int of(Block b) {
        if (registry_.isAir(b)) return 0;
        const std::size_t id = stateId(b);
        if (cache_[id] < 0) {
            const std::string& name = registry_.type(b).name;
            const auto it = ids_.find(name);
            int n;
            if (it != ids_.end()) {
                n = it->second;
            } else {
                n = static_cast<int>(names_.size());
                names_.push_back(name);
                ids_.emplace(name, n);
            }
            cache_[id] = n;
        }
        return cache_[id];
    }
    [[nodiscard]] const std::string& text(int id) const { return names_[static_cast<std::size_t>(id)]; }

private:
    void ensure(const char* name) {
        ids_.emplace(name, 0);
        names_.emplace_back(name);
    }
    const BlockRegistry& registry_;
    std::vector<std::string> names_;
    std::unordered_map<std::string, int> ids_;
    std::vector<int> cache_;
};

// A block the game has that no Falcon stage ever made: is it a plant (a feature Falcon does not place), a building material (a structure it does not draw), a stone-variant blob
// (the game's ore_andesite/ore_tuff/ore_clay features, which are placed features and not part of the fill), or the rock itself (the terrain base differs)? The names are the game's
// own, so the report says exactly what is missing. `y` and the column's top tell a surface block from the same block deep down (the game's `ore_dirt` blob is not the surface rule).
Stage guessMissing(const std::string& name, int y, int topY) {
    static const std::set<std::string> kFeature = {
        "oak_log", "birch_log", "spruce_log", "jungle_log", "acacia_log", "dark_oak_log", "mangrove_log", "cherry_log", "pale_oak_log", "crimson_stem", "warped_stem",
        "oak_leaves", "birch_leaves", "spruce_leaves", "jungle_leaves", "acacia_leaves", "dark_oak_leaves", "mangrove_leaves", "cherry_leaves", "azalea_leaves", "flowering_azalea_leaves",
        "short_grass", "tall_grass", "fern", "large_fern", "dead_bush", "dandelion", "poppy", "blue_orchid", "allium", "azure_bluet", "red_tulip", "orange_tulip", "white_tulip", "pink_tulip",
        "oxeye_daisy", "cornflower", "lily_of_the_valley", "torchflower", "wither_rose", "sunflower", "lilac", "rose_bush", "peony", "bamboo", "cactus", "sugar_cane", "kelp", "seagrass",
        "tall_seagrass", "sweet_berry_bush", "lily_pad", "brown_mushroom", "red_mushroom", "vine", "glow_lichen", "moss_block", "moss_carpet", "pale_moss_block", "sculk", "sculk_vein",
        "sculk_sensor", "sculk_shrieker", "sculk_catalyst", "dripstone_block", "pointed_dripstone", "snow", "powder_snow", "ice", "packed_ice", "blue_ice", "pumpkin", "carved_pumpkin",
        "jack_o_lantern", "melon", "nether_wart", "nether_sprouts", "crimson_roots", "warped_roots", "crimson_fungus", "warped_fungus", "weeping_vines", "weeping_vines_plant",
        "twisting_vines", "twisting_vines_plant", "shroomlight", "chorus_plant", "chorus_flower", "amethyst_cluster", "budding_amethyst", "sponge", "sea_pickle", "glowstone", "fire",
        "soul_fire", "hanging_roots", "spore_blossom", "azalea", "big_dripleaf", "small_dripleaf", "cave_vines", "cave_vines_plant", "rooted_dirt", "mangrove_roots", "brown_mushroom_block",
        "red_mushroom_block", "mushroom_stem", "pale_hanging_moss", "pale_oak_sapling"};
    static const std::set<std::string> kStructure = {
        "oak_planks", "spruce_planks", "birch_planks", "jungle_planks", "acacia_planks", "dark_oak_planks", "mangrove_planks", "cherry_planks", "pale_oak_planks", "bamboo_planks",
        "cobblestone", "mossy_cobblestone", "stone_bricks", "mossy_stone_bricks", "cracked_stone_bricks", "chiseled_stone_bricks", "bricks", "mud_bricks", "nether_bricks",
        "red_nether_bricks", "end_stone_bricks", "purpur_block", "purpur_pillar", "terracotta", "white_wool", "black_wool", "gray_wool", "light_gray_wool", "brown_wool", "red_wool",
        "orange_wool", "yellow_wool", "lime_wool", "green_wool", "cyan_wool", "light_blue_wool", "blue_wool", "purple_wool", "magenta_wool", "pink_wool", "glass", "glass_pane",
        "iron_bars", "ladder", "chain", "torch", "wall_torch", "lantern", "chest", "barrel", "furnace", "crafting_table", "smithing_table", "cartography_table", "fletching_table",
        "loom", "grindstone", "stonecutter", "bell", "cauldron", "composter", "lectern", "anvil", "bookshelf", "campfire", "rail", "carpet", "flower_pot", "shulker_box", "obsidian",
        "crying_obsidian", "magma_block", "smooth_stone", "polished_andesite", "polished_diorite", "polished_granite", "polished_blackstone", "polished_deepslate", "polished_tuff",
        "deepslate_tiles", "deepslate_bricks", "tuff_bricks", "chiseled_tuff", "chiseled_sandstone", "cut_sandstone", "smooth_sandstone", "smooth_quartz", "quartz_block", "quartz_pillar",
        "white_bed", "red_bed", "blue_bed", "green_bed", "oak_sign", "oak_wall_sign", "oak_fence", "oak_fence_gate", "spruce_fence", "birch_fence", "oak_door", "oak_trapdoor",
        "oak_stairs", "stone_brick_stairs", "cobblestone_stairs", "oak_slab", "stone_brick_slab", "cobblestone_slab", "smooth_stone_slab", "sandstone_stairs", "sandstone_slab",
        "white_banner", "red_banner", "white_carpet", "red_carpet", "chest", "trapped_chest", "soul_torch", "soul_lantern", "skeleton_skull", "wither_skeleton_skull", "player_head",
        "zombie_head", "creeper_head", "dragon_head", "bookshelf", "chiseled_bookshelf", "decorated_pot", "flower_pot", "potted_oak_sapling"};
    if (kFeature.count(name) != 0) return Stage::Feature;
    if (kStructure.count(name) != 0) return Stage::Structure;
    // These have two homes in the game's data: the surface rules put them just under the grass, and the ore_* placed features fill blobs with them deep down.
    static const std::set<std::string> kBoth = {"dirt", "gravel", "clay", "moss_block", "andesite", "diorite", "granite", "tuff"};
    if (kBoth.count(name) != 0) return y >= topY - 6 ? Stage::Surface : Stage::Feature;
    if (name.find("_stairs") != std::string::npos || name.find("_slab") != std::string::npos || name.find("_fence") != std::string::npos ||
        name.find("_door") != std::string::npos || name.find("_trapdoor") != std::string::npos || name.find("_wall") != std::string::npos ||
        name.find("_pane") != std::string::npos || name.find("_carpet") != std::string::npos || name.find("_bricks") != std::string::npos ||
        name.find("_tiles") != std::string::npos || name.find("chiseled_") != std::string::npos || name.find("polished_") != std::string::npos ||
        name.find("_wood") != std::string::npos || name.find("_planks") != std::string::npos || name.find("_sign") != std::string::npos ||
        name.find("_banner") != std::string::npos)
        return Stage::Structure;
    if (name.find("_log") != std::string::npos || name.find("_leaves") != std::string::npos || name.find("_sapling") != std::string::npos ||
        name.find("_flower") != std::string::npos || name.find("_ore") != std::string::npos || name.find("coral") != std::string::npos ||
        name.find("dripstone") != std::string::npos || name.find("sculk") != std::string::npos)
        return Stage::Feature;
    return Stage::Unexplained;
}

// Which stage of Falcon's changed the block the game has there, or nullopt when no stage ever had the game's block. `f` are Falcon's block at each stage for this position (name
// ids), `n` how many stages there are, `kinds` their stage names. The caller has already handled the case where the last stage agrees.
std::optional<Stage> attributeBlock(int vanillaName, const std::array<int, 5>& f, int n, const std::vector<Stage>& kinds) {
    for (int k = 0; k + 1 < n; ++k) {
        if (f[static_cast<std::size_t>(k)] == vanillaName && f[static_cast<std::size_t>(k + 1)] != vanillaName) return kinds[static_cast<std::size_t>(k + 1)];
    }
    if (vanillaName == 0) {
        // The game has air and Falcon does not: the first stage that made the block that is there now is the one that dug it wrong (a cave Falcon cut, a feature it grew).
        for (int k = 0; k < n; ++k) {
            if (f[static_cast<std::size_t>(k)] != 0 && f[static_cast<std::size_t>(k)] == f[static_cast<std::size_t>(n - 1)]) return kinds[static_cast<std::size_t>(k)];
        }
    }
    return std::nullopt;
}

// ---- one dimension's comparison -----------------------------------------------------------------------------------------------------------------------------------

class DimensionCompare {
public:
    DimensionCompare(const fs::path& dataRoot, const BlockRegistry& registry, std::int64_t seed, int dimension, Names& names, std::string& error, bool oldDecoration = false)
        : dataRoot_(dataRoot), registry_(registry), seed_(seed), dimension_(dimension), oldDecoration_(oldDecoration), names_(names) {
        worldgen::GeneratorOptions options;
        if (dimension == 1) {
            options.noiseSettings = "minecraft:nether";
            options.biomePreset = "minecraft:nether";
        } else if (dimension == 2) {
            options.noiseSettings = "minecraft:end";
            options.biomePreset = "minecraft:the_end";
        }
        generator_ = worldgen::OverworldGenerator::create(dataRoot, registry, seed, error, options);
        if (!generator_) return;
        const worldgen::NoiseSettings& settings = generator_->router().settings();
        genMinY_ = settings.minY;
        genHeight_ = settings.height;
        // The dimension's own height, not the noise settings': the Nether and the End generate rock in y 0..127 but their chunk is 256 tall (the Nether's roof is at 255) and
        // their heightmaps are stored at the chunk's height with a logical cap. The compared volume is the dimension's; the generator's range is only what it fills.
        static constexpr const char* kDimensionFiles[3] = {"overworld", "the_nether", "the_end"};
        minY_ = 0;
        height_ = kWorldHeight;
        logicalHeight_ = kWorldHeight;
        worldgen::JsonValue dimensionJson;
        std::string jsonError;
        if (worldgen::parseJsonFile(dataRoot / "data" / "minecraft" / "dimension_type" / (std::string(kDimensionFiles[dimension]) + ".json"), dimensionJson, jsonError)) {
            const auto read = [&](const char* key, int& into) {
                if (const worldgen::JsonValue* v = dimensionJson.find(key); v != nullptr && v->isNumber()) {
                    std::int32_t n = 0;
                    if (v->toInt(n)) into = n;
                }
            };
            read("min_y", minY_);
            read("height", height_);
            read("logical_height", logicalHeight_);
        } else {
            std::fprintf(stderr, "[compare] %s: no dimension_type/%s.json (%s); comparing y %d..%d\n", kDimensionFiles[dimension], kDimensionFiles[dimension], jsonError.c_str(), minY_,
                         minY_ + height_ - 1);
        }
        logicalHeight_ = std::clamp(logicalHeight_, 1, height_);
        if (dimension == 0) {
            const worldgen::OverworldGenerator* self = generator_.get();
            auto carver = std::make_shared<const worldgen::Underground>(registry, seed);
            generator_->setChunkStage([carver, self](std::vector<Block>& blocks, int chunkX, int chunkZ, worldgen::Aquifer& aquifer) { carver->apply(blocks, chunkX, chunkZ, *self, aquifer); });
            stageKinds_ = {Stage::Terrain, Stage::Surface, Stage::Carver, Stage::Feature, Stage::Structure};
            features_ = Features::load(*generator_, registry, dataRoot, error);
            if (!features_) return;
            window_ = std::make_unique<ProtoWindow>(*features_, *generator_);
            structures_ = std::make_unique<Structures>(dataRoot, *generator_, registry, seed, dimension);
            // The structures' carved caverns are part of the density (Beardifier.forStructuresInChunk): the same hook the
            // client's Decorator installs, here for the comparison's generator.
            beardToken_ = worldgen::setBeardProvider([this](int cx, int cz) { return structures_->beardFor(cx, cz); });
        } else if (dimension == 1) {
            auto carver = std::make_shared<const worldgen::NetherCarver>(registry, seed);
            generator_->setChunkStage([carver](std::vector<Block>& blocks, int chunkX, int chunkZ, worldgen::Aquifer&) { carver->apply(blocks, chunkX, chunkZ); });
            stageKinds_ = {Stage::Terrain, Stage::Surface, Stage::Carver, Stage::Decoration};
            decoration_ = std::make_unique<NetherDecorator>(*generator_, registry, seed, dimension, dataRoot);
            if (decoration_->features() != nullptr) window_ = std::make_unique<ProtoWindow>(*decoration_->features(), *generator_);
        } else {
            stageKinds_ = {Stage::Terrain, Stage::Surface, Stage::Decoration};
            decoration_ = std::make_unique<NetherDecorator>(*generator_, registry, seed, dimension, dataRoot);
            if (decoration_->features() != nullptr) window_ = std::make_unique<ProtoWindow>(*decoration_->features(), *generator_);
        }
        for (auto& buffer : stages_) buffer.assign(static_cast<std::size_t>(kWorldHeight) * 256, Block::Air);
        ready_ = true;
    }

    [[nodiscard]] bool ready() const { return ready_; }
    [[nodiscard]] const char* dimensionName() const { return dimension_ == 0 ? "overworld" : (dimension_ == 1 ? "nether" : "end"); }
    [[nodiscard]] int minY() const { return minY_; }
    [[nodiscard]] int height() const { return height_; }
    [[nodiscard]] int logicalHeight() const { return logicalHeight_; }
    [[nodiscard]] int genMinY() const { return genMinY_; }
    [[nodiscard]] int genHeight() const { return genHeight_; }

    void compareChunk(int cx, int cz, const VanillaChunk& vanilla, ChunkStats& stats);
    // --caves: the missing caves of one chunk, as connected pieces (see g_caves).
    void dumpCaves(int cx, int cz, const VanillaChunk& vanilla, const std::vector<Block>& ours, const std::array<int, 256>& topY);
    [[nodiscard]] const Names& chunkNames() const { return names_; }

private:
    void makeStages(int cx, int cz);
    [[nodiscard]] std::string biomeOf(const VanillaChunk& vanilla, int cx, int cz) const;

    fs::path dataRoot_;
    const BlockRegistry& registry_;
    std::int64_t seed_ = 0;
    int dimension_ = 0;
    int minY_ = kMinY;            // the dimension_type's, what is compared
    int height_ = kWorldHeight;   // the dimension_type's, what is compared
    int logicalHeight_ = kWorldHeight;  // the heightmap's cap (the Nether's roof at 255 is above its logical 128)
    int genMinY_ = kMinY;         // the noise settings': what the generator fills
    int genHeight_ = kWorldHeight;
    bool ready_ = false;
    std::unique_ptr<worldgen::OverworldGenerator> generator_;
    std::shared_ptr<const Features> features_;
    std::unique_ptr<ProtoWindow> window_;  // the Overworld's: the chunks finished the way the client finishes them
    bool oldDecoration_ = false;           // --old-decoration: the one-chunk model, for comparison (Features::decorate)
    std::unique_ptr<Structures> structures_;
    int beardToken_ = 0;
    std::unique_ptr<NetherDecorator> decoration_;
    std::vector<Stage> stageKinds_;
    std::array<std::vector<Block>, 5> stages_;  // fill, surface, carver, features, buildings (see stageKinds_)
    Names& names_;                              // one table for every dimension, so the aggregate over them shares keys
};

void DimensionCompare::makeStages(int cx, int cz) {
    for (auto& buffer : stages_) std::fill(buffer.begin(), buffer.end(), Block::Air);
    // The fill and the surface, as the generator's own stages see them.
    worldgen::DenseChunk fill;
    generator_->generateDense(cx, cz, worldgen::OverworldGenerator::Stage::Fill, fill);
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            const Block* column = fill.blocks.data() + static_cast<std::size_t>(genHeight_) * static_cast<std::size_t>(x + 16 * z);
            for (int ly = 0; ly < genHeight_; ++ly) {
                stages_[0][static_cast<std::size_t>(genMinY_ + ly - kMinY) + static_cast<std::size_t>(kWorldHeight) * static_cast<std::size_t>(x + 16 * z)] = column[ly];
            }
        }
    }
    worldgen::DenseChunk surface;
    generator_->generateDense(cx, cz, worldgen::OverworldGenerator::Stage::Surface, surface);
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            const Block* column = surface.blocks.data() + static_cast<std::size_t>(genHeight_) * static_cast<std::size_t>(x + 16 * z);
            for (int ly = 0; ly < genHeight_; ++ly) {
                stages_[1][static_cast<std::size_t>(genMinY_ + ly - kMinY) + static_cast<std::size_t>(kWorldHeight) * static_cast<std::size_t>(x + 16 * z)] = column[ly];
            }
        }
    }
    // With the carvers (and for the End, the same chunk with neither carver nor decoration).
    worldgen::ChunkExtras extras;
    std::shared_ptr<Chunk> carved = generator_->generate(cx, cz, extras);
    const auto copyChunk = [&](const Chunk& chunk, std::vector<Block>& out) {
        std::fill(out.begin(), out.end(), Block::Air);
        std::array<Block, 4096> section{};
        // The chunk's sections are indexed from the whole world's bottom (kMinY), not from the dimension's first y.
        const int firstSection = (minY_ - kMinY) / 16;
        const int lastSection = (minY_ + height_ - kMinY) / 16;
        for (int s = firstSection; s < lastSection; ++s) {
            const SectionPtr& data = chunk.sections[static_cast<std::size_t>(s)];
            if (!data) continue;
            data->decode(section.data());
            const int worldY0 = kMinY + s * 16;
            for (int i = 0; i < 4096; ++i) {
                const int lx = i & 15, lz = (i >> 4) & 15, ly = i >> 8;
                out[static_cast<std::size_t>(worldY0 + ly - kMinY) + static_cast<std::size_t>(kWorldHeight) * static_cast<std::size_t>(lx + 16 * lz)] = section[static_cast<std::size_t>(i)];
            }
        }
    };
    if (dimension_ == 0) {
        copyChunk(*carved, stages_[2]);
        // The game's own decoration model (world/proto_window.hpp): the chunk's features run once, into the eight chunks
        // around it, and the chunk is its terrain plus the nine passes that cover it. This is what the client makes, so it is
        // what is compared with the server's chunk.
        std::shared_ptr<Chunk> featured;
        if (oldDecoration_ && features_) {
            // The one-chunk model this client used before (Features::decorate), for comparing the two against the server.
            auto legacy = std::make_shared<Chunk>(*carved);
            features_->decorate(*legacy, cx, cz, extras);
            featured = std::move(legacy);
        } else if (window_) {
            for (const ProtoWindow::Finished& finished : window_->finish({cx, cz})) {
                if (finished.pos.x == cx && finished.pos.z == cz) featured = finished.chunk;
            }
        }
        Chunk fallback;  // (no feature table: terrain only)
        const Chunk& plants = featured ? *featured : fallback;
        copyChunk(plants, stages_[3]);
        Chunk built = plants;
        structures_->decorate(built, cx, cz);
        copyChunk(built, stages_[4]);
    } else {
        copyChunk(*carved, stages_[static_cast<std::size_t>(stageKinds_.size() - 2)]);
        Chunk decorated = *carved;
        // The Nether and the End are finished the way the client finishes them too: the game's model (the chunk's features run
        // once, into the eight around it) and then the dimension's buildings on the chunk they belong to. --old-decoration
        // still runs the one-chunk path, to judge the two models against the server.
        std::shared_ptr<Chunk> featured;
        if (!oldDecoration_ && window_) {
            for (const ProtoWindow::Finished& finished : window_->finish({cx, cz})) {
                if (finished.pos.x == cx && finished.pos.z == cz) featured = finished.chunk;
            }
        }
        if (featured) {
            decorated = *featured;
            decoration_->build(decorated, cx, cz);
        } else {
            decoration_->decorate(decorated, cx, cz, extras);
        }
        copyChunk(decorated, stages_[stageKinds_.size() - 1]);
    }
}

std::string DimensionCompare::biomeOf(const VanillaChunk& vanilla, int cx, int cz) const {
    // The biome at the top of the middle column: the ground's biome, which is what a place is named after. The heightmap's logical cap applies here too (the Nether's roof is
    // above its logical height and is not the ground the biome names).
    int top = std::min(minY_ + height_ - 1, minY_ + logicalHeight_ - 1);
    while (top >= minY_ && registry_.isAir(vanilla.blocks[static_cast<std::size_t>(top - kMinY) + static_cast<std::size_t>(kWorldHeight) * static_cast<std::size_t>(8 + 16 * 8)])) --top;
    if (vanilla.hasBiomes && top >= minY_) {
        const std::uint16_t id = vanilla.biomeOf[quartIndex(8, top, 8)];
        if (id != 0 && id < g_biomes.size()) return g_biomes[id];
    }
    const int y = top >= minY_ ? top : 64;
    return std::string(generator_->biomeNameAt(cx * 16 + 8, y, cz * 16 + 8));
}

void DimensionCompare::compareChunk(int cx, int cz, const VanillaChunk& vanilla, ChunkStats& stats) {
    stats.cx = cx;
    stats.cz = cz;
    stats.biome = biomeOf(vanilla, cx, cz);
    // The biome of every column's ground cell, as the game stored it against the one Falcon's biome source names: a
    // plant or a tree that the game's biome list places and ours does not shows up as a feature difference, and this
    // says whether the biome under it is why.
    if (vanilla.hasBiomes) {
        for (int z = 0; z < 16; ++z) {
            for (int x = 0; x < 16; ++x) {
                int top = std::min(minY_ + height_ - 1, minY_ + logicalHeight_ - 1);
                while (top >= minY_ && registry_.isAir(vanilla.blocks[static_cast<std::size_t>(top - kMinY) + static_cast<std::size_t>(kWorldHeight) * static_cast<std::size_t>(x + 16 * z)])) --top;
                if (top < minY_) continue;
                const std::uint16_t id = vanilla.biomeOf[quartIndex(x, top, z)];
                if (id == 0 || id >= g_biomes.size()) continue;
                ++stats.biomeCells;
                if (g_biomes[id] != generator_->biomes().name(generator_->quartBiomeAt((cx * 16 + x) >> 2, top >> 2, (cz * 16 + z) >> 2))) ++stats.biomeMismatch;
            }
        }
    }
    makeStages(cx, cz);
    const int n = static_cast<int>(stageKinds_.size());
    const int last = n - 1;
    const std::vector<Block>& finalStage = stages_[static_cast<std::size_t>(last)];
    // The top of the game's ground in each column, to tell a block that belongs at the surface from the same block deep down (capped at the logical height: the Nether's roof
    // lies above it and is not ground).
    std::array<int, 256> topY{};
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            int top = std::min(minY_ + height_ - 1, minY_ + logicalHeight_ - 1);
            while (top >= minY_ && registry_.isAir(vanilla.blocks[static_cast<std::size_t>(top - kMinY) + static_cast<std::size_t>(kWorldHeight) * static_cast<std::size_t>(x + 16 * z)])) --top;
            topY[static_cast<std::size_t>(x + 16 * z)] = top;
        }
    }
    for (int y = minY_; y < minY_ + height_; ++y) {
        for (int z = 0; z < 16; ++z) {
            for (int x = 0; x < 16; ++x) {
                const std::size_t at = static_cast<std::size_t>(y - kMinY) + static_cast<std::size_t>(kWorldHeight) * static_cast<std::size_t>(x + 16 * z);
                const Block vb = vanilla.blocks[at];
                if (isUnknown(vb)) {
                    ++stats.unknown;
                    continue;
                }
                const Block fb = finalStage[at];
                ++stats.compared;
                const int vn = names_.of(vb), fn = names_.of(fb);
                if (vn == fn) {
                    ++stats.sameName;
                    if (stateId(vb) == stateId(fb)) {
                        ++stats.sameState;
                    } else {
                        ++stats.byStage[static_cast<std::size_t>(Stage::State)];
                        stats.causes[causeKey(static_cast<int>(Stage::State), vn, fn)].add(cx * 16 + x, y, cz * 16 + z);
                    }
                    continue;
                }
                std::array<int, 5> names{};
                for (int k = 0; k < n; ++k) names[static_cast<std::size_t>(k)] = names_.of(stages_[static_cast<std::size_t>(k)][at]);
                const std::optional<Stage> measured = attributeBlock(vn, names, n, stageKinds_);
                const int columnTop = topY[static_cast<std::size_t>(x + 16 * z)];
                Stage cause = measured ? *measured : guessMissing(names_.text(vn), y, columnTop);
                // A cave the game has and Falcon does not shows as "the fill or the surface kept its rock" - the rock is there because no carver took it. Blame the carver when
                // the game's air is well under the ground, whichever stage last made the rock, and keep it on the terrain where the column's top itself is wrong.
                if (measured && (cause == Stage::Terrain || cause == Stage::Surface) && vn == 0 && y < columnTop - 4) cause = Stage::Carver;
                ++stats.byStage[static_cast<std::size_t>(cause)];
                stats.causes[causeKey(static_cast<int>(cause), vn, fn)].add(cx * 16 + x, y, cz * 16 + z);
            }
        }
    }
    if (!g_probeBlock.empty() && (g_probeChunk[1] == kProbeEveryChunk || (cx == g_probeChunk[0] && cz == g_probeChunk[1]))) {
        const bool every = g_probeChunk[1] == kProbeEveryChunk;
        // Where one block sits in the game's chunk and in Falcon's, side by side: the first look at a systemic mismatch (the ore blobs, say) before reading any code.
        const Block target = registry_.parse(g_probeBlock).value_or(Block::Air);
        // By name, not by state: the game's leaves carry a distance, its logs an axis, and a probe that asked for the
        // default state of either would count zero of the game's and every one of Falcon's.
        const int targetName = names_.of(target);
        int vc = 0, fc = 0, both = 0;
        int vlo[3] = {1 << 30, 1 << 30, 1 << 30}, vhi[3] = {-(1 << 30), -(1 << 30), -(1 << 30)};
        int flo[3] = {1 << 30, 1 << 30, 1 << 30}, fhi[3] = {-(1 << 30), -(1 << 30), -(1 << 30)};
        double vsum[3] = {0, 0, 0}, fsum[3] = {0, 0, 0};
        if (!every) std::printf("\n[probe] %s in chunk %d,%d, y %d..%d, per y ('v' the game's, 'f' Falcon's, 'b' both):\n", g_probeBlock.c_str(), cx, cz, minY_, minY_ + height_ - 1);
        for (int y = minY_; y < minY_ + height_; ++y) {
            int yv = 0, yf = 0, yb = 0;
            for (int z = 0; z < 16; ++z) {
                for (int x = 0; x < 16; ++x) {
                    const std::size_t at = static_cast<std::size_t>(y - kMinY) + static_cast<std::size_t>(kWorldHeight) * static_cast<std::size_t>(x + 16 * z);
                    const bool v = names_.of(vanilla.blocks[at]) == targetName, f = names_.of(finalStage[at]) == targetName;
                    yv += v ? 1 : 0;
                    yf += f ? 1 : 0;
                    yb += (v && f) ? 1 : 0;
                    const std::array<int, 3> pos{cx * 16 + x, y, cz * 16 + z};
                    for (int k = 0; k < 3; ++k) {
                        if (v) { vlo[k] = std::min(vlo[k], pos[static_cast<std::size_t>(k)]); vhi[k] = std::max(vhi[k], pos[static_cast<std::size_t>(k)]); vsum[k] += pos[static_cast<std::size_t>(k)]; }
                        if (f) { flo[k] = std::min(flo[k], pos[static_cast<std::size_t>(k)]); fhi[k] = std::max(fhi[k], pos[static_cast<std::size_t>(k)]); fsum[k] += pos[static_cast<std::size_t>(k)]; }
                    }
                    // FALCON_PROBE_LIST=1: every position, side by side (a scratch aid for reading one tree's crown or one
                    // tree decorator's litter out of both worlds).
                    static const bool listEach = std::getenv("FALCON_PROBE_LIST") != nullptr;
                    if (listEach && (v || f)) {
                        std::printf("[probe]   %d,%d,%d  %s%s\n", pos[0], pos[1], pos[2], v ? "game" : "----", f ? " falcon" : "");
                    }
                }
            }
            vc += yv;
            fc += yf;
            both += yb;
            if (!every && yv + yf > 0) std::printf("   y %4d   v %4d  f %4d  b %4d\n", y, yv, yf, yb);
        }
        if (every) {
            std::printf("[probe] chunk %5d,%5d  the game %6d  Falcon %6d  both %6d\n", cx, cz, vc, fc, both);
        } else {
            std::printf("[probe] %s: the game %d blocks, Falcon %d, both %d\n", g_probeBlock.c_str(), vc, fc, both);
            if (vc > 0) {
                std::printf("[probe]   the game x %d..%d y %d..%d z %d..%d, centre %.1f,%.1f,%.1f\n", vlo[0], vhi[0], vlo[1], vhi[1], vlo[2], vhi[2], vsum[0] / vc, vsum[1] / vc, vsum[2] / vc);
            }
            if (fc > 0) {
                std::printf("[probe]   Falcon   x %d..%d y %d..%d z %d..%d, centre %.1f,%.1f,%.1f\n", flo[0], fhi[0], flo[1], fhi[1], flo[2], fhi[2], fsum[0] / fc, fsum[1] / fc, fsum[2] / fc);
            }
        }
    }
    if (g_at && (g_atPos[0] >> 4) == cx && (g_atPos[2] >> 4) == cz) {
        // One column and the ring around it, the game's block on the left and Falcon's at each stage on the right: the
        // stages are named, so "the surface put it there" and "the carver took it away" read off the same lines.
        const int lx = g_atPos[0] & 15, lz = g_atPos[2] & 15;
        std::printf("\n[at] chunk %d,%d, column x %d z %d; the game's block, then Falcon's at each stage (%s):\n", cx, cz, g_atPos[0], g_atPos[2],
                    stageKinds_.size() == 5 ? "fill, surface, carved, features, structures" : "fill, surface, carved, decoration");
        for (int y = g_atPos[1] + g_atRadius; y >= g_atPos[1] - g_atRadius; --y) {
            if (y < minY_ || y >= minY_ + height_) continue;
            const std::size_t at = static_cast<std::size_t>(y - kMinY) + static_cast<std::size_t>(kWorldHeight) * static_cast<std::size_t>(lx + 16 * lz);
            std::printf("[at] y %4d  game %-22s", y, names_.text(names_.of(vanilla.blocks[at])).c_str());
            for (int k = 0; k < n; ++k) std::printf(" %s %s", stageName(stageKinds_[static_cast<std::size_t>(k)]),
                                                     names_.text(names_.of(stages_[static_cast<std::size_t>(k)][at])).c_str());
            std::printf("\n");
        }
        // The same ring one y down (the block the decoration read): x-1..x+1, z-1..z+1.
        std::printf("[at] the ring around (%d,%d,%d), the game above / Falcon's final below:\n", g_atPos[0], g_atPos[1], g_atPos[2]);
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
                const int wx = g_atPos[0] + dx, wz = g_atPos[2] + dz;
                if ((wx >> 4) != cx || (wz >> 4) != cz) continue;
                const std::size_t at = static_cast<std::size_t>(g_atPos[1] - kMinY) + static_cast<std::size_t>(kWorldHeight) * static_cast<std::size_t>((wx & 15) + 16 * (wz & 15));
                std::printf("[at]   %d,%d,%d  game %-22s Falcon %s\n", wx, g_atPos[1], wz, names_.text(names_.of(vanilla.blocks[at])).c_str(),
                            names_.text(names_.of(finalStage[at])).c_str());
            }
        }
    }
    if (g_caves && cx == g_caveChunk[0] && cz == g_caveChunk[1]) dumpCaves(cx, cz, vanilla, finalStage, topY);
}

// The caves of one chunk: the game's air under the ground that Falcon fills with rock, grouped into connected pieces. A
// carver's tunnel is long and thin and branches; a noise cave is a rounded room at the noise's own scale, and the two read
// very differently in a slice.
void DimensionCompare::dumpCaves(int cx, int cz, const VanillaChunk& vanilla, const std::vector<Block>& ours, const std::array<int, 256>& topY) {
    const std::size_t volume = static_cast<std::size_t>(kWorldHeight) * 256;
    std::vector<char> seen(volume, 0);
    const auto indexOf = [](int x, int y, int z) {
        return static_cast<std::size_t>(y - kMinY) + static_cast<std::size_t>(kWorldHeight) * static_cast<std::size_t>(x + 16 * z);
    };
    // "Missing" is the game's air where Falcon has rock, under the ground of that column (the air above it is the sky).
    std::uint64_t vanillaAir = 0, ourAir = 0, missing = 0;
    std::uint64_t missingFluid = 0, missingSolid = 0;  // (the game's air where Falcon has water or lava, and where it has rock)
    std::vector<char> isMissing(volume, 0);
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            const int top = std::min(minY_ + logicalHeight_ - 1, topY[static_cast<std::size_t>(x + 16 * z)]);
            for (int y = minY_; y < top; ++y) {
                const std::size_t at = indexOf(x, y, z);
                const bool v = registry_.isAir(vanilla.blocks[at]), o = registry_.isAir(ours[at]);
                vanillaAir += v ? 1 : 0;
                ourAir += o ? 1 : 0;
                if (v && !o) {
                    ++missing;
                    if (registry_.state(ours[at]).has(kStateLiquid)) ++missingFluid;
                    else ++missingSolid;
                    isMissing[at] = 1;
                }
            }
        }
    }
    struct Piece {
        std::uint64_t size = 0;
        int lo[3] = {1 << 30, 1 << 30, 1 << 30}, hi[3] = {-(1 << 30), -(1 << 30), -(1 << 30)};
    };
    std::vector<Piece> pieces;
    std::vector<std::size_t> stack;
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            for (int y = minY_; y < minY_ + height_; ++y) {
                const std::size_t start = indexOf(x, y, z);
                if (!isMissing[start] || seen[start]) continue;
                Piece piece;
                stack.assign(1, start);
                seen[start] = 1;
                while (!stack.empty()) {
                    const std::size_t at = stack.back();
                    stack.pop_back();
                    // Decode x, y, z back from the index.
                    const std::size_t plane = at / static_cast<std::size_t>(kWorldHeight);
                    const int iy = static_cast<int>(at % static_cast<std::size_t>(kWorldHeight)) + kMinY;
                    const int ix = static_cast<int>(plane) & 15, iz = static_cast<int>(plane) >> 4;
                    ++piece.size;
                    const int t[3] = {cx * 16 + ix, iy, cz * 16 + iz};
                    for (int k = 0; k < 3; ++k) {
                        piece.lo[k] = std::min(piece.lo[k], t[k]);
                        piece.hi[k] = std::max(piece.hi[k], t[k]);
                    }
                    const int nx[6] = {ix - 1, ix + 1, ix, ix, ix, ix};
                    const int ny[6] = {iy, iy, iy - 1, iy + 1, iy, iy};
                    const int nz[6] = {iz, iz, iz, iz, iz - 1, iz + 1};
                    for (int d = 0; d < 6; ++d) {
                        if (nx[d] < 0 || nx[d] > 15 || nz[d] < 0 || nz[d] > 15 || ny[d] < minY_ || ny[d] >= minY_ + height_) continue;
                        const std::size_t next = indexOf(nx[d], ny[d], nz[d]);
                        if (!isMissing[next] || seen[next]) continue;
                        seen[next] = 1;
                        stack.push_back(next);
                    }
                }
                pieces.push_back(piece);
            }
        }
    }
    std::sort(pieces.begin(), pieces.end(), [](const Piece& a, const Piece& b) { return a.size > b.size; });
    // What each of Falcon's stages leaves as air under the ground, next to the game's: the fill and the surface are the
    // density function's caves (the noise), the carved stage adds the carvers'. If the game has caves the fill and the
    // carvers both miss, the noise cave is the difference; if only the carved stage is short, it is the carver.
    std::array<std::uint64_t, 5> airByStage{};
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            const int top = std::min(minY_ + logicalHeight_ - 1, topY[static_cast<std::size_t>(x + 16 * z)]);
            for (int y = minY_; y < top; ++y) {
                const std::size_t at = indexOf(x, y, z);
                for (std::size_t k = 0; k < stages_.size() && k < airByStage.size(); ++k) airByStage[k] += registry_.isAir(stages_[k][at]) ? 1 : 0;
            }
        }
    }
    std::printf("\n[caves] chunk %d,%d: the game has %llu cave blocks under the ground, Falcon %llu; %llu of the game's are rock for us (%llu water or lava, %llu stone), in %zu piece(s)\n",
                cx, cz, static_cast<unsigned long long>(vanillaAir), static_cast<unsigned long long>(ourAir), static_cast<unsigned long long>(missing),
                static_cast<unsigned long long>(missingFluid), static_cast<unsigned long long>(missingSolid), pieces.size());
    std::printf("[caves]   Falcon's stages, air under the ground: fill %llu, surface %llu, carved %llu, features %llu, structures %llu\n",
                static_cast<unsigned long long>(airByStage[0]), static_cast<unsigned long long>(airByStage[1]), static_cast<unsigned long long>(airByStage[2]),
                static_cast<unsigned long long>(airByStage[3]), static_cast<unsigned long long>(airByStage[4]));
    for (std::size_t i = 0; i < pieces.size() && i < 8; ++i) {
        const Piece& p = pieces[i];
        const int dx = p.hi[0] - p.lo[0] + 1, dy = p.hi[1] - p.lo[1] + 1, dz = p.hi[2] - p.lo[2] + 1;
        std::printf("[caves]   piece %zu: %llu blocks, x %d..%d (%d) y %d..%d (%d) z %d..%d (%d)\n", i, static_cast<unsigned long long>(p.size), p.lo[0], p.hi[0], dx, p.lo[1],
                    p.hi[1], dy, p.lo[2], p.hi[2], dz);
    }
    // A slice through the biggest piece: '#' the game's cave that Falcon fills, 'o' a cave both have, '.' rock.
    if (!pieces.empty()) {
        const Piece& p = pieces.front();
        const int midZ = static_cast<int>((p.lo[2] + p.hi[2]) / 2) - cz * 16;
        std::printf("[caves] slice at z = %d (the biggest piece), y %d..%d top down:\n", cz * 16 + midZ, p.lo[1] - 2, p.hi[1] + 2);
        for (int y = p.hi[1] + 2; y >= p.lo[1] - 2; --y) {
            if (y < minY_ || y >= minY_ + height_) continue;
            std::printf("[caves] %4d ", y);
            for (int x = 0; x < 16; ++x) {
                const std::size_t at = indexOf(x, y, midZ);
                const bool v = registry_.isAir(vanilla.blocks[at]), o = registry_.isAir(ours[at]);
                std::printf("%c", v && !o ? '#' : (v ? 'o' : '.'));
            }
            std::printf("\n");
        }
    }
}

// ---- the report ---------------------------------------------------------------------------------------------------------------------------------------------------

struct NamedCause {
    Stage stage = Stage::Unexplained;
    std::string vanilla, falcon;
    CauseRow row;
};

std::vector<NamedCause> namedCauses(const CauseMap& causes, const Names& names) {
    std::vector<NamedCause> out;
    out.reserve(causes.size());
    for (const auto& [key, row] : causes) {
        NamedCause c;
        c.stage = static_cast<Stage>(static_cast<int>(key >> 44));
        c.vanilla = names.text(static_cast<int>((key >> 22) & 0x3FFFFF));
        c.falcon = names.text(static_cast<int>(key & 0x3FFFFF));
        c.row = row;
        out.push_back(std::move(c));
    }
    std::sort(out.begin(), out.end(), [](const NamedCause& a, const NamedCause& b) { return a.row.count > b.row.count; });
    return out;
}

void printCause(const NamedCause& c, std::uint64_t compared, bool detail) {
    if (c.stage == Stage::State) {
        std::printf("     %-12s %-24s (same block, a different state)  %10llu", stageName(c.stage), c.vanilla.c_str(), static_cast<unsigned long long>(c.row.count));
    } else {
        std::printf("     %-12s %-24s -> %-22s %10llu", stageName(c.stage), c.vanilla.c_str(), c.falcon.c_str(), static_cast<unsigned long long>(c.row.count));
    }
    if (compared > 0) std::printf("  %5.2f%%", 100.0 * static_cast<double>(c.row.count) / static_cast<double>(compared));
    if (detail && c.row.maxY != -(1 << 30)) std::printf("  y %d..%d  e.g. %d,%d,%d", c.row.minY, c.row.maxY, c.row.exX, c.row.exY, c.row.exZ);
    std::printf("\n");
}

void printTable(const char* title, const Accum& a, const Names& names, std::size_t top) {
    std::printf("\n== %s\n", title);
    const double pct = a.compared ? 100.0 * static_cast<double>(a.sameName) / static_cast<double>(a.compared) : 0.0;
    const double statePct = a.compared ? 100.0 * static_cast<double>(a.sameState) / static_cast<double>(a.compared) : 0.0;
    std::printf("   %llu chunks, %llu blocks compared: %.2f %% the same block, %.2f %% the same state; %llu blocks in states this registry cannot read\n",
                static_cast<unsigned long long>(a.chunks), static_cast<unsigned long long>(a.compared), pct, statePct, static_cast<unsigned long long>(a.unknown));
    std::printf("   by stage:");
    for (int i = 0; i < static_cast<int>(Stage::Count); ++i) {
        if (a.byStage[static_cast<std::size_t>(i)] == 0) continue;
        std::printf("  %s %llu", stageName(static_cast<Stage>(i)), static_cast<unsigned long long>(a.byStage[static_cast<std::size_t>(i)]));
    }
    if (a.biomeCells > 0) {
        std::printf("   the ground biome: %llu of %llu columns agree with the game's stored one (%.2f %%); a tree or a plant the game places and Falcon\n"
                    "   does not, where nothing else explains it, is often a column in the other %.2f %%\n",
                    static_cast<unsigned long long>(a.biomeCells - a.biomeMismatch), static_cast<unsigned long long>(a.biomeCells),
                    100.0 * static_cast<double>(a.biomeCells - a.biomeMismatch) / static_cast<double>(a.biomeCells),
                    100.0 * static_cast<double>(a.biomeMismatch) / static_cast<double>(a.biomeCells));
    }
    std::printf("\n   the biggest causes (blocks, %% of the blocks compared, height range, an example):\n");
    const std::vector<NamedCause> causes = namedCauses(a.causes, names);
    for (std::size_t i = 0; i < causes.size() && i < top; ++i) printCause(causes[i], a.compared, true);
}

std::optional<std::int64_t> seedFromNbt(const NbtTag& tag) {
    for (const auto& [k, v] : tag.fields) {
        if (k.find("seed") != std::string::npos && v.isInteger() && v.integer != 0) return v.integer;
        if (v.type == NbtTag::Type::Compound) {
            if (const auto inner = seedFromNbt(v)) return inner;
        }
    }
    return std::nullopt;
}

std::optional<std::int64_t> seedOf(const fs::path& world) {
    for (const fs::path& file : {world / "level.dat", world / "data" / "minecraft" / "world_gen_settings.dat"}) {
        std::ifstream in(file, std::ios::binary);
        if (!in) continue;
        const std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (const auto root = parseNbt(bytes)) {
            if (const auto seed = seedFromNbt(*root)) return seed;
        }
    }
    return std::nullopt;
}

fs::path regionDirOf(const fs::path& world, int dimension) {
    const char* dir = dimension == 0 ? "overworld" : (dimension == 1 ? "the_nether" : "the_end");
    const fs::path nested = world / "dimensions" / "minecraft" / dir / "region";
    if (fs::exists(nested)) return nested;
    if (dimension == 0 && fs::exists(world / "region")) return world / "region";  // (an older layout)
    return nested;
}

}  // namespace

int main(int argc, char** argv) {
    fs::path world, dataDir, csvPath;
    std::optional<std::int64_t> seedArg;
    int dimensionChoice = -1;  // -1 all
    bool oldDecoration = false;  // --old-decoration
    std::size_t top = 25, limit = 0;
    std::optional<std::array<int, 4>> rect;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--world" && i + 1 < argc) world = argv[++i];
        else if (a == "--data" && i + 1 < argc) dataDir = argv[++i];
        else if (a == "--seed" && i + 1 < argc) seedArg = std::strtoll(argv[++i], nullptr, 10);
        else if (a == "--csv" && i + 1 < argc) csvPath = argv[++i];
        else if (a == "--top" && i + 1 < argc) top = static_cast<std::size_t>(std::max(1, std::atoi(argv[++i])));
        else if (a == "--limit" && i + 1 < argc) limit = static_cast<std::size_t>(std::max(0, std::atoi(argv[++i])));
        else if (a == "--dimension" && i + 1 < argc) {
            const std::string d = argv[++i];
            if (d == "overworld" || d == "0") dimensionChoice = 0;
            else if (d == "nether" || d == "1") dimensionChoice = 1;
            else if (d == "end" || d == "the_end" || d == "2") dimensionChoice = 2;
            else if (d != "all") { std::fprintf(stderr, "unknown dimension '%s'\n", d.c_str()); return 2; }
            else dimensionChoice = -1;
        } else if (a == "--old-decoration") oldDecoration = true;
        else if (a == "--rect" && i + 1 < argc) {
            std::array<int, 4> r{};
            if (std::sscanf(argv[++i], "%d,%d,%d,%d", &r[0], &r[1], &r[2], &r[3]) != 4) { std::fputs("--rect wants x1,z1,x2,z2\n", stderr); return 2; }
            rect = r;
        } else if (a == "--probe" && i + 1 < argc) {
            char name[96] = {};
            char zArg[32] = {};
            if (std::sscanf(argv[++i], "%95[^,],%d,%31s", name, &g_probeChunk[0], zArg) != 3) { std::fputs("--probe wants <block>,<cx>,<cz|*>\n", stderr); return 2; }
            g_probeChunk[1] = zArg[0] == '*' ? kProbeEveryChunk : std::atoi(zArg);
            g_probeBlock = name;
        } else if (a == "--at" && i + 1 < argc) {
            if (std::sscanf(argv[++i], "%d,%d,%d", &g_atPos[0], &g_atPos[1], &g_atPos[2]) != 3) { std::fputs("--at wants x,y,z\n", stderr); return 2; }
            g_at = true;
        } else if (a == "--caves" && i + 1 < argc) {
            if (std::sscanf(argv[++i], "%d,%d", &g_caveChunk[0], &g_caveChunk[1]) != 2) { std::fputs("--caves wants <cx>,<cz>\n", stderr); return 2; }
            g_caves = true;
        } else if (a == "--help" || a == "-h") {
            std::printf(
                "falcon_terrain_compare --world <world folder> --seed <n> [--dimension overworld|nether|end|all]\n"
                "                       [--data <dir>] [--csv <file>] [--top N] [--limit N] [--rect x1,z1,x2,z2]\n"
                "                       [--probe <block>,<cx>,<cz>] [--caves <cx>,<cz>] [--at x,y,z]\n\n"
                "Compares the chunks the game wrote (tools/terrain/gen_reference.ps1) with Falcon's, block for block,\n"
                "and attributes every difference to the stage of the generator that made it. --at prints one column\n"
                "(and the ring round it) as the game has it next to what each of Falcon's stages left there.\n");
            return 0;
        } else {
            std::fprintf(stderr, "unknown argument '%s' (try --help)\n", a.c_str());
            return 2;
        }
    }
    if (world.empty()) {
        std::fputs("no --world <world folder>\n", stderr);
        return 2;
    }
    if (dataDir.empty()) {
        const AssetSearchResult assets = locateAssets(std::nullopt);
        if (!assets.location) {
            std::fputs("the game's assets were not found: pass --data <the folder holding data/>\n", stderr);
            return 1;
        }
        dataDir = assets.location->root.parent_path();
    }
    std::string error;
    const auto registry = BlockRegistry::loadFromGameData(dataDir, fs::temp_directory_path() / "falcon_terrain_compare", error);
    if (!registry) {
        std::fprintf(stderr, "block registry: %s\n", error.c_str());
        return 1;
    }
    installBlockRegistry(registry);
    const auto worldSeed = seedArg ? seedArg : seedOf(world);
    if (!worldSeed) {
        std::fputs("the world's seed is not readable: pass --seed <n>\n", stderr);
        return 1;
    }
    std::printf("[compare] world %s, seed %lld, data %s\n", world.string().c_str(), static_cast<long long>(*worldSeed), dataDir.string().c_str());

    std::ofstream csv;
    if (!csvPath.empty()) {
        csv.open(csvPath, std::ios::binary);
        csv << "seed,dimension,chunk_x,chunk_z,biome,compared,same_name,same_state,unknown,terrain,surface,carver,feature,structure,decoration,missing,state,unexplained,top_cause,top_count,example\n";
    }
    Accum allDimensions;
    Names names(*registry);
    for (int dimension = 0; dimension < 3; ++dimension) {
        if (dimensionChoice >= 0 && dimension != dimensionChoice) continue;
        const fs::path regionDir = regionDirOf(world, dimension);
        RegionFiles regions(regionDir);
        if (!regions.present()) {
            std::printf("[compare] %s: no region files at %s (skipped)\n", dimension == 0 ? "overworld" : (dimension == 1 ? "nether" : "end"), regionDir.string().c_str());
            continue;
        }
        std::string dimError;
        DimensionCompare compare(dataDir, *registry, *worldSeed, dimension, names, dimError, oldDecoration);
        if (!compare.ready()) {
            std::fprintf(stderr, "[compare] %s generator: %s\n", dimension == 0 ? "overworld" : (dimension == 1 ? "nether" : "end"), dimError.c_str());
            continue;
        }
        std::vector<ChunkPos> chunks = regions.allChunks();
        if (rect) chunks.erase(std::remove_if(chunks.begin(), chunks.end(), [&](const ChunkPos& p) {
                                   return p.x < (*rect)[0] || p.z < (*rect)[1] || p.x > (*rect)[2] || p.z > (*rect)[3];
                               }), chunks.end());
        if (limit != 0 && chunks.size() > limit) chunks.resize(limit);
        std::printf("\n[compare] %s: %zu chunks in %s, block for block\n", compare.dimensionName(), chunks.size(), regionDir.string().c_str());

        Accum total;
        std::map<std::string, Accum> byBiome;
        std::map<std::string, std::size_t> notFull;  // chunks the game saved but never finished (a structure start, a chunk caught mid-generation)
        std::size_t unreadable = 0, done = 0, heightmapFew = 0;
        bool checkedOne = false;
        VanillaChunk vanilla;
        for (const ChunkPos& pos : chunks) {
            const auto nbt = regions.chunk(pos.x, pos.z);
            if (!nbt) { ++unreadable; continue; }
            const std::string status = nbt->getString("Status", "minecraft:full");  // (a chunk without a Status is an old, complete one)
            if (status != "minecraft:full") {
                ++notFull[status];
                continue;
            }
            if (!readVanillaChunk(*nbt, *registry, compare.minY(), compare.height(), compare.logicalHeight(), pos.x, pos.z, vanilla)) {
                ++unreadable;
                continue;
            }
            if (vanilla.heightmapMismatches > 0) ++heightmapFew;  // (a few columns: lava or water that moved after the heightmap was made)
            if (!checkedOne && vanilla.nonAir > 0) {
                // The decode check the eye can follow: the bottom of the world and the top of a column, as the game's own chunk holds them (and its heightmap agrees).
                const auto nameAt = [&](int x, int y, int z) -> std::string {
                    const Block b = vanilla.blocks[static_cast<std::size_t>(y - kMinY) + static_cast<std::size_t>(kWorldHeight) * static_cast<std::size_t>(x + 16 * z)];
                    return registry->isAir(b) ? "air" : registry->type(b).name;
                };
                int topY = std::min(compare.minY() + compare.height() - 1, compare.minY() + compare.logicalHeight() - 1);
                while (topY >= compare.minY() && registry->isAir(vanilla.blocks[static_cast<std::size_t>(topY - kMinY) + static_cast<std::size_t>(kWorldHeight) * static_cast<std::size_t>(8 + 16 * 8)])) --topY;
                std::printf("[compare] decode check, chunk %d,%d (%s): non-air %.1f %%; bottom %s; column (8,8) top y=%d %s; heightmap agrees on %d of 256 columns\n",
                            pos.x, pos.z, status.c_str(), 100.0 * static_cast<double>(vanilla.nonAir) / static_cast<double>(compare.height() * 256),
                            nameAt(0, compare.minY(), 0).c_str(), topY, nameAt(8, topY, 8).c_str(), 256 - std::max(0, vanilla.heightmapMismatches));
                checkedOne = true;
            }
            ChunkStats stats;
            compare.compareChunk(pos.x, pos.z, vanilla, stats);
            total.add(stats);
            byBiome[stats.biome].add(stats);
            allDimensions.add(stats);
            ++done;
            if (done % 25 == 0) std::fprintf(stderr, "  %zu/%zu chunks\r", done, chunks.size());

            const double pct = stats.compared ? 100.0 * static_cast<double>(stats.sameName) / static_cast<double>(stats.compared) : 0.0;
            const double statePct = stats.compared ? 100.0 * static_cast<double>(stats.sameState) / static_cast<double>(stats.compared) : 0.0;
            std::printf("  chunk %5d,%5d %-30s %6.2f %% name %6.2f %% state", pos.x, pos.z, stats.biome.c_str(), pct, statePct);
            for (int i = 0; i < static_cast<int>(Stage::Count); ++i) {
                if (stats.byStage[static_cast<std::size_t>(i)] == 0) continue;
                std::printf(" %s %llu", stageName(static_cast<Stage>(i)), static_cast<unsigned long long>(stats.byStage[static_cast<std::size_t>(i)]));
            }
            std::printf("\n");
            const std::vector<NamedCause> causes = namedCauses(stats.causes, names);
            for (std::size_t i = 0; i < causes.size() && i < top; ++i) {
                std::printf("      ");
                printCause(causes[i], stats.compared, true);
            }
            if (csv) {
                const NamedCause* biggest = causes.empty() ? nullptr : &causes.front();
                csv << *worldSeed << ',' << compare.dimensionName() << ',' << pos.x << ',' << pos.z << ',' << stats.biome << ',' << stats.compared << ',' << stats.sameName << ','
                    << stats.sameState << ',' << stats.unknown;
                for (int i = 0; i < static_cast<int>(Stage::Count); ++i) csv << ',' << stats.byStage[static_cast<std::size_t>(i)];
                if (biggest) {
                    csv << ',';
                    if (biggest->stage == Stage::State) csv << "state:" << biggest->vanilla;
                    else csv << stageName(biggest->stage) << ':' << biggest->vanilla << "->" << biggest->falcon;
                    csv << ',' << biggest->row.count << ',' << biggest->row.exX << ' ' << biggest->row.exY << ' ' << biggest->row.exZ;
                } else {
                    csv << ",none,0,";
                }
                csv << '\n';
            }
        }
        std::printf("\n[compare] %s: %zu chunks compared, %zu unreadable", compare.dimensionName(), done, unreadable);
        if (heightmapFew > 0) std::printf(", %zu compared with a few heightmap columns changed after the map was made", heightmapFew);
        if (!notFull.empty()) {
            std::printf(", and skipped as not fully generated:");
            for (const auto& [status, count] : notFull) std::printf(" %s %zu", status.c_str(), count);
        }
        std::printf("\n");
        printTable((std::string(compare.dimensionName()) + " (all chunks)").c_str(), total, names, std::max<std::size_t>(top, 20));
        if (byBiome.size() > 1) {
            std::printf("\n== %s by biome\n", compare.dimensionName());
            for (const auto& [biome, acc] : byBiome) {
                const double pct = acc.compared ? 100.0 * static_cast<double>(acc.sameName) / static_cast<double>(acc.compared) : 0.0;
                const std::vector<NamedCause> causes = namedCauses(acc.causes, names);
                std::printf("  %-34s %4llu chunks  %12llu blocks  %6.2f %%", biome.c_str(), static_cast<unsigned long long>(acc.chunks),
                            static_cast<unsigned long long>(acc.compared), pct);
                if (!causes.empty()) {
                    std::printf("  top: %s %s", stageName(causes[0].stage), causes[0].vanilla.c_str());
                    if (causes[0].stage != Stage::State) std::printf(" -> %s", causes[0].falcon.c_str());
                    std::printf(" x%llu", static_cast<unsigned long long>(causes[0].row.count));
                }
                std::printf("\n");
            }
        }
    }
    if (dimensionChoice < 0) printTable("every dimension", allDimensions, names, std::max<std::size_t>(top, 20));
    return 0;
}
