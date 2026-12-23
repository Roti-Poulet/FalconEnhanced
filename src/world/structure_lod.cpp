#include "falcon/world/structures.hpp"

#include "falcon/worldgen/java_random.hpp"
#include "falcon/worldgen/structure_placement.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <unordered_set>
#include <vector>

namespace falcon {

namespace {

bool hiddenFromLod(const std::string& name) {
    return name == "mineshaft" || name == "mineshaft_mesa" || name == "trial_chambers" || name == "ancient_city" || name == "buried_treasure" ||
           name == "nether_fossil";
}

constexpr int kSeaLevel = 63;

int floorDiv(int a, int b) {
    int q = a / b;
    if ((a % b) < 0) --q;
    return q;
}

std::uint64_t chunkKey(ChunkPos p) {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(p.x)) << 32) | static_cast<std::uint32_t>(p.z);
}

}  // namespace

// The LOD structure overlay: the same structure grids and the same dice that Structures::decorate uses, returning only
// the chunks a placed building can cover. The LOD worker then decorates a blank chunk there (no terrain) and takes its
// real surface as a partial summary, so a distant village, fortress or end city appears in the LODs without the terrain
// of every chunk around it being generated.
std::vector<ChunkPos> Structures::lodChunks(int centerChunkX, int centerChunkZ, int radiusChunks, std::size_t maxStarts, std::size_t maxChunks) const {
    struct Start {
        int cx = 0, cz = 0, reach = 1, distance2 = 0;
    };
    std::vector<Start> starts;
    const int radius = std::max(1, radiusChunks);
    for (const Group& group : groups_) {
        int margin = 1;
        for (const Kind& kind : group.kinds) margin = std::max(margin, kind.radius / 16 + 1);
        const int spacing = group.placement.spacing;
        const int cellRadius = radius + margin;
        const int cellX0 = floorDiv(centerChunkX - cellRadius, spacing), cellX1 = floorDiv(centerChunkX + cellRadius, spacing);
        const int cellZ0 = floorDiv(centerChunkZ - cellRadius, spacing), cellZ1 = floorDiv(centerChunkZ + cellRadius, spacing);
        for (int cellX = cellX0; cellX <= cellX1; ++cellX) {
            for (int cellZ = cellZ0; cellZ <= cellZ1; ++cellZ) {
                const std::array<int, 2> place = worldgen::potentialStructureChunk(group.placement, seed_, cellX, cellZ);
                const int dx = place[0] - centerChunkX, dz = place[1] - centerChunkZ;
                if (std::abs(dx) > radius || std::abs(dz) > radius) continue;
                if (!worldgen::structureRolls(group.placement, seed_, place[0], place[1])) continue;
                const Kind* chosen = nullptr;
                if (group.kinds.size() == 1) {
                    chosen = &group.kinds.front();
                } else {
                    std::vector<std::size_t> candidates(group.kinds.size());
                    for (std::size_t i = 0; i < candidates.size(); ++i) candidates[i] = i;
                    worldgen::JavaRandom pick;
                    pick.setLargeFeatureSeed(seed_, place[0], place[1]);
                    while (!candidates.empty()) {
                        int total = 0;
                        for (const std::size_t index : candidates) total += std::max(1, group.kinds[index].weight);
                        int roll = pick.nextInt(total);
                        std::size_t pos = 0;
                        for (; pos < candidates.size(); ++pos) {
                            roll -= std::max(1, group.kinds[candidates[pos]].weight);
                            if (roll < 0) break;
                        }
                        const Kind& kind = group.kinds[candidates[std::min(pos, candidates.size() - 1)]];
                        if (kind.anchor == Anchor::Underground || hiddenFromLod(kind.name)) {
                            candidates.erase(candidates.begin() + static_cast<std::ptrdiff_t>(pos));
                            continue;
                        }
                        chosen = &kind;
                        break;
                    }
                }
                if (chosen == nullptr || chosen->anchor == Anchor::Underground || hiddenFromLod(chosen->name)) continue;
                const int ox = place[0] * 16 + 8, oz = place[1] * 16 + 8;
                if (chosen->anchor == Anchor::EndIsland && generator_.surfaceHeightAt(ox, oz) < 40) continue;
                if (chosen->anchor != Anchor::Jigsaw && chosen->anchor != Anchor::NetherFossil && chosen->anchor != Anchor::Portal) {
                    const int oy = chosen->anchor == Anchor::Nether ? 64 : generator_.surfaceHeightAt(ox, oz);
                    if (chosen->anchor == Anchor::Surface && (oy < kSeaLevel - 2 || oy >= 200)) continue;
                    if (chosen->anchor == Anchor::SeaFloor && (oy > kSeaLevel - 2 || oy <= kMinY + 8)) continue;
                    if (chosen->anchor == Anchor::Beach && (oy < kSeaLevel - 4 || oy > kSeaLevel + 4)) continue;
                    const auto id = generator_.biomeAt(ox, generator_.surfaceHeightAt(ox, oz), oz);
                    if (id >= chosen->allowed.size() || !chosen->allowed[id]) continue;
                }
                Start start;
                start.cx = place[0];
                start.cz = place[1];
                start.reach = std::max(1, chosen->radius / 16 + 1);
                start.distance2 = dx * dx + dz * dz;
                starts.push_back(start);
            }
        }
    }
    std::sort(starts.begin(), starts.end(), [](const Start& a, const Start& b) { return a.distance2 < b.distance2; });
    if (starts.size() > maxStarts) starts.resize(maxStarts);
    std::vector<ChunkPos> out;
    std::unordered_set<std::uint64_t> seen;
    const int chunkRadius = radius * radius;
    for (const Start& start : starts) {
        for (int dz = -start.reach; dz <= start.reach; ++dz) {
            for (int dx = -start.reach; dx <= start.reach; ++dx) {
                const ChunkPos p{start.cx + dx, start.cz + dz};
                const int ddx = p.x - centerChunkX, ddz = p.z - centerChunkZ;
                if (ddx * ddx + ddz * ddz > chunkRadius) continue;
                if (!seen.insert(chunkKey(p)).second) continue;
                out.push_back(p);
            }
        }
    }
    std::sort(out.begin(), out.end(), [&](const ChunkPos& a, const ChunkPos& b) {
        const int adx = a.x - centerChunkX, adz = a.z - centerChunkZ, bdx = b.x - centerChunkX, bdz = b.z - centerChunkZ;
        return adx * adx + adz * adz < bdx * bdx + bdz * bdz;
    });
    if (out.size() > maxChunks) out.resize(maxChunks);
    return out;
}

}  // namespace falcon
