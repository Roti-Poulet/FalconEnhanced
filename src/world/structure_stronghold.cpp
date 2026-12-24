// The stronghold, placed: StrongholdPieces' corridors, crossings, prison halls, libraries and the end portal room, cut into
// the stone the way the game cuts them.
//
// The pieces come from worldgen/structure_stronghold.cpp (the layout, the game's own random). This file is the chunk's side
// of it and follows the game's own chain of calls:
//
//   ConcentricRingsStructurePlacement puts a stronghold in exactly one chunk (its ring chunk), and only that chunk is the
//   set's placement chunk (isPlacementChunk: `ringPositions.contains(chunk)`), so the start is one per ring place;
//   ChunkGenerator.applyBiomeDecoration, in step 5 (strongholds), seeds the chunk's decoration random per structure
//   (WorldgenRandom.setFeatureSeed(decorationSeed, index, step)) and runs StructureStart.placeInChunk for every start whose
//   box reaches the chunk;
//   placeInChunk runs each piece's postProcess whose box intersects the chunk's writable area, in the order the pieces were
//   made, and StructurePiece.placeBlock writes nothing outside that area.
//
// The layout is built once per stronghold per chunk it reaches, which is cheap: only one of the 128 ring strongholds is ever
// within reach of a given chunk.

#include "falcon/world/structures.hpp"

#include "falcon/util/log.hpp"
#include "falcon/worldgen/java_random.hpp"
#include "falcon/worldgen/structure_stronghold.hpp"

#include "features_internal.hpp"  // features::DecorationRandom: WorldgenRandom over Xoroshiro, the decoration stream

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <unordered_map>
#include <vector>

namespace falcon {
namespace {

using namespace worldgen;

// How far a stronghold's pieces reach from its start box corner: generateAndAddPiece refuses a child more than 112 blocks
// from it and a piece is at most fifteen blocks long, so nine chunks either way covers every piece.
constexpr int kReach = 9;

// The Overworld's sea level and bottom, which the layout is moved below (StrongholdStructure.generatePieces).
constexpr int kSeaLevel = 63;

// The chunk's writable area (ChunkGenerator.getWritableArea).
[[nodiscard]] StrongholdBox chunkArea(int chunkX, int chunkZ) {
    return StrongholdBox{chunkX * 16, kMinY + 1, chunkZ * 16, chunkX * 16 + 15, kMaxY - 1, chunkZ * 16 + 15};
}

[[nodiscard]] bool reaches(const StrongholdPiece& piece, const StrongholdBox& box) {
    return piece.x1 >= box.x0 && piece.x0 <= box.x1 && piece.y1 >= box.y0 && piece.y0 <= box.y1 && piece.z1 >= box.z0 && piece.z0 <= box.z1;
}

// This chunk's blocks with the stronghold's own writes laid over them: the pieces read what they have written so far (the
// air test every smooth-stone fill makes) and write only inside the chunk.
class StoneWorld final : public worldgen::StrongholdTarget {
public:
    StoneWorld(Chunk& chunk, int chunkX, int chunkZ) : chunk_(chunk), chunkX_(chunkX), chunkZ_(chunkZ) {}

    [[nodiscard]] Block block(int x, int y, int z) const override {
        if ((x >> 4) != chunkX_ || (z >> 4) != chunkZ_ || y < kMinY || y >= kMaxY) return Block::Air;
        const auto it = overlay_.find(key(x, y, z));
        if (it != overlay_.end()) return it->second;
        return chunk_.at(x & 15, y, z & 15);
    }

    void set(int x, int y, int z, Block state) override {
        if ((x >> 4) != chunkX_ || (z >> 4) != chunkZ_ || y < kMinY || y >= kMaxY) return;
        const std::int32_t k = key(x, y, z);
        overlay_[k] = state;
        writes_.emplace_back(k, state);
    }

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
    struct Write {
        std::int32_t key;
        Block state;
    };
    // x | z << 4 | (y - kMinY) << 8, the chunk's own layout.
    [[nodiscard]] static std::int32_t key(int x, int y, int z) { return (x & 15) | ((z & 15) << 4) | ((y - kMinY) << 8); }
    [[nodiscard]] static int sectionOf(std::int32_t k) { return (k >> 8) >> 4; }

    Chunk& chunk_;
    int chunkX_, chunkZ_;
    std::unordered_map<std::int32_t, Block> overlay_;
    std::vector<Write> writes_;
};

}  // namespace

void Structures::decorateStrongholds(Chunk& chunk, int chunkX, int chunkZ) const {
    if (strongholdPlaces_.empty()) return;
    if (std::getenv("FALCON_NO_STRONGHOLD") != nullptr) return;  // (a test switch)
    const StrongholdBox area = chunkArea(chunkX, chunkZ);
    const StrongholdBlocks blocks = worldgen::strongholdBlocks(registry_);
    if (registry_.isAir(blocks.stoneBricks)) return;  // (a data set without the stone: no stronghold is cut)

    StoneWorld world(chunk, chunkX, chunkZ);
    features::DecorationRandom random(0);
    const std::int64_t decorationSeed = random.setDecorationSeed(seed_, chunkX * 16, chunkZ * 16);
    random.setFeatureSeed(decorationSeed, strongholdStepIndex_, strongholdStep_);
    StrongholdDice dice;
    dice.nextInt = [&random](int bound) { return random.nextInt(bound); };
    dice.nextFloat = [&random] { return random.nextFloat(); };

    // The biome search moves a ring place up to seven chunks (112 blocks), so a place further than kReach + 7 from this
    // chunk cannot put a stronghold here and is not searched yet.
    static constexpr int kRingSearchChunks = 7;
    for (StrongholdPlace& place : strongholdPlaces_) {
        if (std::abs(place.candidate.chunk[0] - chunkX) > kReach + kRingSearchChunks || std::abs(place.candidate.chunk[1] - chunkZ) > kReach + kRingSearchChunks) continue;
        int startX = 0, startZ = 0;
        {
            std::lock_guard<std::mutex> lock(strongholdsMutex_);
            if (!place.resolved) {
                place.chunk = worldgen::ringPosition(generator_, place.candidate, rings_.preferred);
                place.resolved = true;
                if (std::getenv("FALCON_STRUCTURE_LOG") != nullptr) {
                    falcon::log::line("[structure] stronghold ring chunk %d %d\n", place.chunk[0], place.chunk[1]);
                }
            }
            startX = place.chunk[0];
            startZ = place.chunk[1];
        }
        if (std::abs(startX - chunkX) > kReach || std::abs(startZ - chunkZ) > kReach) continue;
        worldgen::StrongholdStart start;
        start.seed = seed_;
        start.chunkX = startX;
        start.chunkZ = startZ;
        start.seaLevel = kSeaLevel;
        start.minY = kMinY;
        const std::shared_ptr<const worldgen::StrongholdLayout> layout = worldgen::strongholdLayout(start);
        if (layout == nullptr || !layout->started) continue;
        // StructureStart.placeInChunk: every piece whose box reaches the chunk's writable area, in the order the pieces
        // were made (which is the order their random runs in).
        for (const StrongholdPiece& piece : layout->pieces) {
            if (!reaches(piece, area)) continue;
            std::size_t before = world.written();
            worldgen::placeStrongholdPiece(piece, blocks, area, world, dice);
            (void)before;
        }
        if (std::getenv("FALCON_STRUCTURE_LOG") != nullptr) {
            falcon::log::line("[structure] stronghold start %d %d: %zu pieces\n", startX, startZ, layout->pieces.size());
        }
    }
    world.apply();
}

// LocateStructure / EyeOfEnder: the game keeps the strongholds' resolved ring positions in a map filled when the world
// opens; here a ring place's 112-block biome search is done on the first lookup that could need it and kept. The
// candidates are tried nearest first and the walk stops once even a place moved by the full search radius (seven
// chunks each way) cannot beat the best one found, so the first throw resolves only a handful of the 128 places.
bool Structures::nearestStronghold(int blockX, int blockZ, int* outX, int* outZ) const {
    if (strongholdPlaces_.empty()) return false;
    std::lock_guard<std::mutex> lock(strongholdsMutex_);
    std::vector<std::size_t> order;
    order.reserve(strongholdPlaces_.size());
    for (std::size_t i = 0; i < strongholdPlaces_.size(); ++i) order.push_back(i);
    const auto candidateDistance = [&](std::size_t i) {
        const auto& chunk = strongholdPlaces_[i].candidate.chunk;
        const long long dx = static_cast<long long>(chunk[0]) * 16 + 8 - blockX;
        const long long dz = static_cast<long long>(chunk[1]) * 16 + 8 - blockZ;
        return dx * dx + dz * dz;
    };
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return candidateDistance(a) < candidateDistance(b); });
    static constexpr long long kRingSearchBlocks = 7 * 16;
    bool found = false;
    long long best = 0;
    int bestX = 0, bestZ = 0;
    for (const std::size_t i : order) {
        StrongholdPlace& place = strongholdPlaces_[i];
        const long long cx = static_cast<long long>(place.candidate.chunk[0]) * 16 + 8 - blockX;
        const long long cz = static_cast<long long>(place.candidate.chunk[1]) * 16 + 8 - blockZ;
        if (found) {
            // The biome search moves a ring place up to 112 blocks in each axis.
            const long long lx = std::max(0LL, std::llabs(cx) - kRingSearchBlocks);
            const long long lz = std::max(0LL, std::llabs(cz) - kRingSearchBlocks);
            if (lx * lx + lz * lz > best) break;
        }
        if (!place.resolved) {
            place.chunk = worldgen::ringPosition(generator_, place.candidate, rings_.preferred);
            place.resolved = true;
        }
        const long long x = static_cast<long long>(place.chunk[0]) * 16 + 8;
        const long long z = static_cast<long long>(place.chunk[1]) * 16 + 8;
        const long long dx = x - blockX, dz = z - blockZ;
        const long long distance = dx * dx + dz * dz;
        if (!found || distance < best) {
            found = true;
            best = distance;
            bestX = static_cast<int>(x);
            bestZ = static_cast<int>(z);
        }
    }
    if (found) {
        if (outX != nullptr) *outX = bestX;
        if (outZ != nullptr) *outZ = bestZ;
    }
    return found;
}

}  // namespace falcon
