// The mineshaft, placed: MineshaftPieces' corridors, crossings and stairwells, cut into the stone the way the game cuts them.
//
// The pieces themselves come from worldgen/structure_mineshaft.cpp (the layout, the game's own random). This file is the
// chunk's side of it, and it follows the game's own chain of calls:
//
//   ChunkGenerator.createStructures picks, for every chunk that is a structure set's potential chunk, one structure of the
//   set by weight (WorldgenRandom over the level seed and the chunk, one draw, the other entries retried when the one drawn
//   has no place there) and keeps it if the biome at its generation point is one of its own;
//   ChunkGenerator.applyBiomeDecoration, in its step 3 (UNDERGROUND_STRUCTURES), seeds the chunk's decoration random per
//   structure (WorldgenRandom.setFeatureSeed(decorationSeed, index, step)) and runs StructureStart.placeInChunk for every
//   start of that structure the chunk refers to - the starts whose boxes reach it;
//   placeInChunk runs each piece's postProcess whose box intersects the chunk's writable area, in the order the pieces were
//   made, and StructurePiece.placeBlock writes nothing outside that area.
//
// The start's pieces are also where `minecraft:cave_air` comes from: the room's box, the corridors' beveled tunnels and the
// crossings' passages are the air the game has in the stone and Falcon had only where its own one-corridor shaft went.

#include "falcon/world/structures.hpp"

#include "falcon/util/log.hpp"
#include "falcon/worldgen/java_random.hpp"
#include "falcon/worldgen/structure_mineshaft.hpp"

#include "features_internal.hpp"  // features::DecorationRandom: WorldgenRandom over Xoroshiro, the decoration stream

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace falcon {
namespace {

using namespace worldgen;

// How far a shaft's pieces are from its start: generateAndAddPiece refuses a child more than 80 blocks from its parent's
// corner, and a piece is at most a few blocks long, so seven chunks either way is more than any piece can reach.
constexpr int kReach = 7;

// The y a start's generation point is asked at before the layout moves it (MineshaftPieces.MAGIC_START_Y), and the sea level
// the layout is moved below (the Overworld's noise settings).
constexpr int kMagicStartY = 50;
constexpr int kSeaLevel = 63;

[[nodiscard]] std::optional<nlohmann::json> readJson(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    nlohmann::json doc = nlohmann::json::parse(in, nullptr, false, true);
    if (doc.is_discarded() || !doc.is_object()) return std::nullopt;
    return doc;
}

// The chunk's writable area (ChunkGenerator.getWritableArea): the chunk's blocks, without the generator's bottom and top
// layer.
[[nodiscard]] MineshaftBox writableArea(int chunkX, int chunkZ) {
    return MineshaftBox{chunkX * 16, kMinY + 1, chunkZ * 16, chunkX * 16 + 15, kMaxY - 1, chunkZ * 16 + 15};
}

[[nodiscard]] bool intersects(const MineshaftPiece& piece, const MineshaftBox& box) {
    return piece.x1 >= box.x0 && piece.x0 <= box.x1 && piece.y1 >= box.y0 && piece.y0 <= box.y1 && piece.z1 >= box.z0 && piece.z0 <= box.z1;
}

// The world a shaft's pieces read and write: this chunk's own blocks with the shaft's writes laid over them, and, for the
// chunks either side, their ground.
class ShaftWorld final : public worldgen::MineshaftTarget {
public:
    ShaftWorld(Chunk& chunk, const worldgen::OverworldGenerator& generator, const BlockRegistry& registry, int chunkX, int chunkZ)
        : chunk_(chunk), generator_(generator), registry_(registry), chunkX_(chunkX), chunkZ_(chunkZ),
          stone_(registry.find("stone").value_or(Block::Air)) {
        oceanFloor_.fill(kUnknown);
    }

    [[nodiscard]] Block block(int x, int y, int z) const override {
        if ((x >> 4) == chunkX_ && (z >> 4) == chunkZ_ && y >= kMinY && y < kMaxY) {
            const auto it = overlay_.find(key(x, y, z));
            if (it != overlay_.end()) return it->second;
            return chunk_.at(x & 15, y, z & 15);
        }
        return outsideBlock(x, y, z);
    }

    // The OCEAN_FLOOR_WG height of a column (isInterior): the first block above the highest one that stops motion. Read off
    // the chunk as it stands, which is the game's own heightmap to within the decorations of this chunk.
    [[nodiscard]] int oceanFloor(int x, int z) const override {
        if ((x >> 4) != chunkX_ || (z >> 4) != chunkZ_) return generator_.surfaceHeightAt(x, z) + 1;
        const int column = (x & 15) + 16 * (z & 15);
        if (oceanFloor_[static_cast<std::size_t>(column)] == kUnknown) {
            int top = kMinY;
            for (int y = kMaxY - 1; y >= kMinY; --y) {
                if (registry_.state(chunk_.at(x & 15, y, z & 15)).has(kStateFullCollision)) {
                    top = y + 1;
                    break;
                }
            }
            oceanFloor_[static_cast<std::size_t>(column)] = static_cast<std::int16_t>(top);
        }
        return oceanFloor_[static_cast<std::size_t>(column)];
    }

    // Whether the biome at a position is in the mineshaft_blocking tag (the deep dark: the game keeps its shafts out of it).
    [[nodiscard]] bool mineshaftBlocking(int x, int y, int z) const override { return generator_.biomeNameAt(x, y, z) == "minecraft:deep_dark"; }

    void set(int x, int y, int z, Block state) override {
        if ((x >> 4) != chunkX_ || (z >> 4) != chunkZ_ || y < kMinY || y >= kMaxY) return;
        const std::int32_t k = key(x, y, z);
        overlay_[k] = state;
        writes_.emplace_back(k, state);
    }

    // Writes what the pieces put down into the chunk's sections, lowest section first (the way Structures::Placer does it).
    void apply() {
        std::stable_sort(writes_.begin(), writes_.end(), [](const Write& a, const Write& b) { return sectionOf(a.key) < sectionOf(b.key); });
        std::size_t i = 0;
        while (i < writes_.size()) {
            const int section = sectionOf(writes_[i].key);
            SectionBuilder builder;
            builder.load(chunk_.sections[static_cast<std::size_t>(section)]);
            for (; i < writes_.size() && sectionOf(writes_[i].key) == section; ++i) {
                const std::int32_t k = writes_[i].key;
                builder.set(k & 15, (k >> 8) & 15, (k >> 4) & 15, writes_[i].state);
            }
            chunk_.sections[static_cast<std::size_t>(section)] = builder.build();
        }
    }

    [[nodiscard]] std::size_t written() const { return writes_.size(); }

private:
    static constexpr std::int16_t kUnknown = -32768;
    struct Write {
        std::int32_t key;
        Block state;
    };    // x | z << 4 | (y - kMinY) << 8, the chunk's own layout.
    [[nodiscard]] static std::int32_t key(int x, int y, int z) { return (x & 15) | ((z & 15) << 4) | ((y - kMinY) << 8); }
    [[nodiscard]] static int sectionOf(std::int32_t k) { return (k >> 8) >> 4; }  // ((y - kMinY) >> 4): section 0..23

    // A chunk that is not the one being generated: this client finishes one chunk at a time, so a neighbour's blocks are not at
    // hand. Its ground is asked for instead - the generator's height estimate - which answers the question the reads ask of a
    // neighbour (is it solid there) for everything but its liquid and its own buildings.
    [[nodiscard]] Block outsideBlock(int x, int y, int z) const {
        const std::int64_t column = (static_cast<std::int64_t>(x) << 32) ^ static_cast<std::uint32_t>(z);
        auto it = ground_.find(column);
        if (it == ground_.end()) it = ground_.emplace(column, generator_.surfaceHeightAt(x, z)).first;
        return y <= it->second ? stone_ : Block::Air;
    }

    Chunk& chunk_;
    const worldgen::OverworldGenerator& generator_;
    const BlockRegistry& registry_;
    int chunkX_, chunkZ_;
    Block stone_;
    std::unordered_map<std::int32_t, Block> overlay_;
    std::vector<Write> writes_;
    mutable std::array<std::int16_t, 256> oceanFloor_{};
    mutable std::unordered_map<std::int64_t, int> ground_;
};

// The four states a shaft is built of, by its type (MineshaftStructure$Type).
[[nodiscard]] MineshaftBlocks blocksOf(const BlockRegistry& registry, MineshaftType type) {
    MineshaftBlocks blocks;
    if (type == MineshaftType::Mesa) {
        blocks.planks = registry.find("dark_oak_planks").value_or(Block::Air);
        blocks.wood = registry.find("dark_oak_log").value_or(Block::Air);
        blocks.fence = registry.find("dark_oak_fence").value_or(Block::Air);
    } else {
        blocks.planks = registry.find("oak_planks").value_or(Block::Air);
        blocks.wood = registry.find("oak_log").value_or(Block::Air);
        blocks.fence = registry.find("oak_fence").value_or(Block::Air);
    }
    return blocks;
}

}  // namespace

void Structures::mineshaftChunk(Chunk& chunk, int chunkX, int chunkZ) const {
    if (std::getenv("FALCON_NO_MINESHAFT") != nullptr) return;  // (a test switch: what the comparison looked like before the port)
    const Group* group = nullptr;
    for (const Group& entry : groups_) {
        if (entry.set == "mineshafts") group = &entry;
    }
    if (group == nullptr) return;
    const Kind* normal = nullptr;
    const Kind* mesa = nullptr;
    for (const Kind& kind : group->kinds) {
        if (kind.name == "mineshaft") normal = &kind;
        else if (kind.name == "mineshaft_mesa") mesa = &kind;
    }
    if (normal == nullptr && mesa == nullptr) return;

    // The set's entries with their weights, in the file's order (StructureSet.structures): the order the game draws one of
    // them in, and which entry it drops when the one it drew has no place here.
    std::vector<std::pair<const Kind*, int>> entries;
    {
        const auto doc = readJson(root_ / "data" / "minecraft" / "worldgen" / "structure_set" / (group->set + ".json"));
        if (doc) {
            for (const auto& item : doc->value("structures", nlohmann::json::array())) {
                if (!item.is_object()) continue;
                std::string name = item.value("structure", std::string());
                if (name.rfind("minecraft:", 0) == 0) name = name.substr(10);
                const int weight = std::max(1, item.value("weight", 1));
                if (name == "mineshaft" && normal != nullptr) entries.emplace_back(normal, weight);
                else if (name == "mineshaft_mesa" && mesa != nullptr) entries.emplace_back(mesa, weight);
            }
        }
    }
    if (entries.empty()) return;

    struct Start {
        int chunkX = 0, chunkZ = 0;
        const Kind* kind = nullptr;
        std::shared_ptr<const MineshaftLayout> layout;
    };
    std::vector<Start> starts;
    const auto layoutOf = [this](const Kind& kind, int chunkXIn, int chunkZIn) {
        MineshaftStart start;
        start.seed = seed_;
        start.chunkX = chunkXIn;
        start.chunkZ = chunkZIn;
        start.type = kind.name == "mineshaft_mesa" ? MineshaftType::Mesa : MineshaftType::Normal;
        start.minY = kMinY;
        start.seaLevel = kSeaLevel;
        start.worldSurface = [this](int x, int z) { return generator_.surfaceHeightAt(x, z); };
        return worldgen::mineshaftLayout(start);
    };
    // Structure.GenerationContext.isValidBiome for a mineshaft: the noise biome at the middle of the start chunk, at the
    // height the start side of the layout reached (the stub's y is the layout's own offset from MAGIC_START_Y).
    const auto biomeIsValid = [this](const Kind& kind, const MineshaftLayout& layout, int chunkXIn, int chunkZIn) {
        const int y = kMagicStartY + (layout.pieces.front().y0 - kMagicStartY);
        const auto id = generator_.quartBiomeAt((chunkXIn * 16 + 8) >> 2, y >> 2, (chunkZIn * 16) >> 2);
        return id < kind.allowed.size() && kind.allowed[id];
    };
    for (int sx = chunkX - kReach; sx <= chunkX + kReach; ++sx) {
        for (int sz = chunkZ - kReach; sz <= chunkZ + kReach; ++sz) {
            if (!worldgen::structureRolls(group->placement, seed_, sx, sz)) continue;
            // The set's own dice: WorldgenRandom over a legacy source, seeded with the level seed and this chunk.
            worldgen::JavaRandom dice;
            dice.setLargeFeatureSeed(seed_, sx, sz);
            std::vector<std::pair<const Kind*, int>> remaining = entries;
            int total = 0;
            for (const auto& entry : remaining) total += entry.second;
            Start start;
            while (!remaining.empty() && total > 0) {
                int roll = dice.nextInt(total);
                std::size_t pick = 0;
                for (; pick + 1 < remaining.size(); ++pick) {
                    roll -= remaining[pick].second;
                    if (roll < 0) break;
                }
                const Kind* kind = remaining[pick].first;
                const std::shared_ptr<const MineshaftLayout> layout = layoutOf(*kind, sx, sz);
                if (layout && !layout->pieces.empty() && biomeIsValid(*kind, *layout, sx, sz)) {
                    start.chunkX = sx;
                    start.chunkZ = sz;
                    start.kind = kind;
                    start.layout = layout;
                    break;
                }
                total -= remaining[pick].second;
                remaining.erase(remaining.begin() + static_cast<std::ptrdiff_t>(pick));
            }
            if (start.kind != nullptr) starts.push_back(std::move(start));
        }
    }
    if (starts.empty()) return;
    // The starts are placed in the order the chunk's reference set holds them, which is fastutil's LongOpenHashSet: the keys
    // sit in the slot (mix(key) & (size - 1)) of a table of 16 for a handful of starts, and the iterator walks the slots from
    // the last one down. Two starts reach one chunk often enough (there are 40 shafts in the reference world) that this is
    // part of the stream: the pieces of the first start draw before the second's.
    static const char* const orderMode = std::getenv("FALCON_MINESHAFT_ORDER");  // (a test switch: slot | slot-asc | chunk | chunk-desc)
    const auto slotOf = [](const Start& start) {
        std::uint64_t key = static_cast<std::uint64_t>(static_cast<std::uint32_t>(start.chunkX)) |
                            (static_cast<std::uint64_t>(static_cast<std::uint32_t>(start.chunkZ)) << 32);
        key *= 0x9E3779B97F4A7C15ULL;  // (HashCommon.mix(long))
        key ^= key >> 32;
        return static_cast<int>(key & 15);
    };
    std::sort(starts.begin(), starts.end(), [&](const Start& a, const Start& b) {
        if (orderMode != nullptr && std::string_view(orderMode) == "chunk") return a.chunkX != b.chunkX ? a.chunkX < b.chunkX : a.chunkZ < b.chunkZ;
        if (orderMode != nullptr && std::string_view(orderMode) == "chunk-desc") return a.chunkX != b.chunkX ? a.chunkX > b.chunkX : a.chunkZ > b.chunkZ;
        const int left = slotOf(a), right = slotOf(b);
        if (orderMode != nullptr && std::string_view(orderMode) == "slot-asc") return left < right;
        return left > right;
    });

    const MineshaftBox chunkBox = writableArea(chunkX, chunkZ);
    ShaftWorld world(chunk, generator_, registry_, chunkX, chunkZ);
    // The chunk's decoration random (WorldgenRandom over XoroshiroRandomSource, seeded once a chunk), re-seeded for each
    // structure of the step: this is the stream the game's postProcess draws its torches, cobwebs and chests from.
    features::DecorationRandom random(0);
    const std::int64_t decorationSeed = random.setDecorationSeed(seed_, chunkX * 16, chunkZ * 16);
    for (const auto& entry : entries) {
        const Kind* kind = entry.first;
        const MineshaftType type = kind->name == "mineshaft_mesa" ? MineshaftType::Mesa : MineshaftType::Normal;
        const MineshaftBlocks blocks = blocksOf(registry_, type);
        if (registry_.isAir(blocks.planks)) continue;  // (a data set without the wood: no shaft is cut)
        bool any = false;
        for (const Start& start : starts) any = any || start.kind == kind;
        if (!any) continue;
        random.setFeatureSeed(decorationSeed, kind->stepIndex, kind->step);
        MineshaftDice shaftDice;
        shaftDice.nextInt = [&random](int bound) { return random.nextInt(bound); };
        shaftDice.nextFloat = [&random] { return random.nextFloat(); };
        shaftDice.nextBoolean = [&random] { return random.nextBoolean(); };
        for (const Start& start : starts) {
            if (start.kind != kind) continue;
            for (const MineshaftPiece& piece : start.layout->pieces) {
                if (!intersects(piece, chunkBox)) continue;  // (StructureStart.placeInChunk's own test)
                const std::size_t before = world.written();
                worldgen::placeMineshaftPiece(piece, type, blocks, registry_, chunkBox, world, shaftDice);
                if (std::getenv("FALCON_STRUCTURE_DUMP") != nullptr) {
                    falcon::log::line("[structure]   piece %d %d %d .. %d %d %d wrote %zu\n", piece.x0, piece.y0, piece.z0, piece.x1, piece.y1, piece.z1,
                                      world.written() - before);
                }
            }
        }
    }
    world.apply();
    if (std::getenv("FALCON_STRUCTURE_LOG") != nullptr && world.written() > 0) {
        falcon::log::line("[structure] mineshaft: %zu starts reach chunk %d %d, %zu blocks\n", starts.size(), chunkX, chunkZ, world.written());
    }
}

}  // namespace falcon
