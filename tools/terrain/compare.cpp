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
#include "falcon/world/nether_decoration.hpp"
#include "falcon/world/structures.hpp"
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

// A block state the game has and Falcon's registry does not: kept apart from air, so it can never be counted as a match (and named in the report). Real state ids end far below this
// (26.3 has about 35,700 states).
constexpr std::uint16_t kUnknownBase = 0xFF00;
std::vector<std::string> g_unknownStates;
std::unordered_map<std::string, std::uint16_t> g_unknownIndex;
bool isUnknown(Block b) { return stateId(b) >= kUnknownBase; }
const std::string& unknownText(Block b) { return g_unknownStates[stateId(b) - kUnknownBase]; }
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

bool readVanillaChunk(const NbtTag& rootIn, const BlockRegistry& registry, int minY, int height, VanillaChunk& out) {
    const NbtTag* root = &rootIn;
    if (const NbtTag* level = rootIn.get("Level")) root = level;  // (the older, wrapped form)
    const NbtTag* sections = root->get("sections");
    if (sections == nullptr) return false;
    std::fill(out.blocks.begin(), out.blocks.end(), Block::Air);
    out.biomeOf.assign(static_cast<std::size_t>(kQuartCount) * 16, 0);
    out.hasBiomes = false;
    const int minSection = minY / 16;      // (-4 for the Overworld, 0 for the Nether and the End)
    const int sectionCount = height / 16;  // (24 / 8)
    for (const NbtTag& s : sections->items) {
        const int sy = static_cast<int>(s.getInt("Y")) - minSection;
        if (sy < 0 || sy >= sectionCount) continue;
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
                    } else {
                        ++out.unknown[text];
                        palette.push_back(stateId(unknownBlock(text)));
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
    std::uint64_t compared = 0, sameName = 0, sameState = 0, unknown = 0;
    std::array<std::uint64_t, static_cast<std::size_t>(Stage::Count)> byStage{};
    CauseMap causes;
};

struct Accum {
    std::uint64_t chunks = 0, compared = 0, sameName = 0, sameState = 0, unknown = 0;
    std::array<std::uint64_t, static_cast<std::size_t>(Stage::Count)> byStage{};
    CauseMap causes;
    void add(const ChunkStats& s) {
        ++chunks;
        compared += s.compared;
        sameName += s.sameName;
        sameState += s.sameState;
        unknown += s.unknown;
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

// A block the game has that no Falcon stage ever made: is it a plant (a feature Falcon does not place), a building material (a structure it does not draw), or the rock itself
// (the terrain base differs)? The names are the game's own, so the report says exactly what is missing.
Stage guessMissing(const std::string& name) {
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
    DimensionCompare(const fs::path& dataRoot, const BlockRegistry& registry, std::int64_t seed, int dimension, Names& names, std::string& error)
        : dataRoot_(dataRoot), registry_(registry), seed_(seed), dimension_(dimension), names_(names) {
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
        minY_ = settings.minY;
        height_ = settings.height;
        if (dimension == 0) {
            const worldgen::OverworldGenerator* self = generator_.get();
            auto carver = std::make_shared<const worldgen::Underground>(registry, seed);
            generator_->setChunkStage([carver, self](std::vector<Block>& blocks, int chunkX, int chunkZ) { carver->apply(blocks, chunkX, chunkZ, *self); });
            stageKinds_ = {Stage::Terrain, Stage::Surface, Stage::Carver, Stage::Feature, Stage::Structure};
            features_ = Features::load(*generator_, registry, dataRoot, error);
            if (!features_) return;
            structures_ = std::make_unique<Structures>(dataRoot, *generator_, registry, seed, dimension);
        } else if (dimension == 1) {
            auto carver = std::make_shared<const worldgen::NetherCarver>(registry, seed);
            generator_->setChunkStage([carver](std::vector<Block>& blocks, int chunkX, int chunkZ) { carver->apply(blocks, chunkX, chunkZ); });
            stageKinds_ = {Stage::Terrain, Stage::Surface, Stage::Carver, Stage::Decoration};
            decoration_ = std::make_unique<NetherDecorator>(*generator_, registry, seed, dimension, dataRoot);
        } else {
            stageKinds_ = {Stage::Terrain, Stage::Surface, Stage::Decoration};
            decoration_ = std::make_unique<NetherDecorator>(*generator_, registry, seed, dimension, dataRoot);
        }
        for (auto& buffer : stages_) buffer.assign(static_cast<std::size_t>(kWorldHeight) * 256, Block::Air);
        ready_ = true;
    }

    [[nodiscard]] bool ready() const { return ready_; }
    [[nodiscard]] const char* dimensionName() const { return dimension_ == 0 ? "overworld" : (dimension_ == 1 ? "nether" : "end"); }
    [[nodiscard]] int minY() const { return minY_; }
    [[nodiscard]] int height() const { return height_; }

    void compareChunk(int cx, int cz, const VanillaChunk& vanilla, ChunkStats& stats);
    [[nodiscard]] const Names& chunkNames() const { return names_; }

private:
    void makeStages(int cx, int cz);
    [[nodiscard]] std::string biomeOf(const VanillaChunk& vanilla, int cx, int cz) const;

    fs::path dataRoot_;
    const BlockRegistry& registry_;
    std::int64_t seed_ = 0;
    int dimension_ = 0;
    int minY_ = kMinY;
    int height_ = kWorldHeight;
    bool ready_ = false;
    std::unique_ptr<worldgen::OverworldGenerator> generator_;
    std::shared_ptr<const Features> features_;
    std::unique_ptr<Structures> structures_;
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
            const Block* column = fill.blocks.data() + static_cast<std::size_t>(height_) * static_cast<std::size_t>(x + 16 * z);
            for (int ly = 0; ly < height_; ++ly) {
                stages_[0][static_cast<std::size_t>(minY_ + ly - kMinY) + static_cast<std::size_t>(kWorldHeight) * static_cast<std::size_t>(x + 16 * z)] = column[ly];
            }
        }
    }
    worldgen::DenseChunk surface;
    generator_->generateDense(cx, cz, worldgen::OverworldGenerator::Stage::Surface, surface);
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            const Block* column = surface.blocks.data() + static_cast<std::size_t>(height_) * static_cast<std::size_t>(x + 16 * z);
            for (int ly = 0; ly < height_; ++ly) {
                stages_[1][static_cast<std::size_t>(minY_ + ly - kMinY) + static_cast<std::size_t>(kWorldHeight) * static_cast<std::size_t>(x + 16 * z)] = column[ly];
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
        Chunk featured = *carved;
        features_->decorate(featured, cx, cz, extras);
        copyChunk(featured, stages_[3]);
        Chunk built = featured;
        structures_->decorate(built, cx, cz);
        copyChunk(built, stages_[4]);
    } else {
        copyChunk(*carved, stages_[static_cast<std::size_t>(stageKinds_.size() - 2)]);
        Chunk decorated = *carved;
        decoration_->decorate(decorated, cx, cz, extras);
        copyChunk(decorated, stages_[stageKinds_.size() - 1]);
    }
}

std::string DimensionCompare::biomeOf(const VanillaChunk& vanilla, int cx, int cz) const {
    // The biome at the top of the middle column: the ground's biome, which is what a place is named after.
    int top = minY_ + height_ - 1;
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
    makeStages(cx, cz);
    const int n = static_cast<int>(stageKinds_.size());
    const int last = n - 1;
    const std::vector<Block>& finalStage = stages_[static_cast<std::size_t>(last)];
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
                const Stage cause = measured ? *measured : guessMissing(names_.text(vn));
                ++stats.byStage[static_cast<std::size_t>(cause)];
                stats.causes[causeKey(static_cast<int>(cause), vn, fn)].add(cx * 16 + x, y, cz * 16 + z);
            }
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
    std::printf("\n   the biggest causes (blocks, % of the blocks compared, height range, an example):\n");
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
    for (const fs::path file : {world / "level.dat", world / "data" / "minecraft" / "world_gen_settings.dat"}) {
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
        } else if (a == "--rect" && i + 1 < argc) {
            std::array<int, 4> r{};
            if (std::sscanf(argv[++i], "%d,%d,%d,%d", &r[0], &r[1], &r[2], &r[3]) != 4) { std::fputs("--rect wants x1,z1,x2,z2\n", stderr); return 2; }
            rect = r;
        } else if (a == "--help" || a == "-h") {
            std::printf(
                "falcon_terrain_compare --world <world folder> --seed <n> [--dimension overworld|nether|end|all]\n"
                "                       [--data <dir>] [--csv <file>] [--top N] [--limit N] [--rect x1,z1,x2,z2]\n\n"
                "Compares the chunks the game wrote (tools/terrain/gen_reference.ps1) with Falcon's, block for block,\n"
                "and attributes every difference to the stage of the generator that made it.\n");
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
        DimensionCompare compare(dataDir, *registry, *worldSeed, dimension, names, dimError);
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
        VanillaChunk vanilla;
        std::size_t done = 0, skipped = 0;
        for (const ChunkPos& pos : chunks) {
            const auto nbt = regions.chunk(pos.x, pos.z);
            if (!nbt || !readVanillaChunk(*nbt, *registry, compare.minY(), compare.height(), vanilla)) {
                ++skipped;
                continue;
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
        std::printf("\n[compare] %s: %zu chunks compared, %zu not readable\n", compare.dimensionName(), done, skipped);
        printTable((std::string(compare.dimensionName()) + " (all chunks)").c_str(), total, names, top);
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
    if (dimensionChoice < 0) printTable("every dimension", allDimensions, names, top);
    return 0;
}
