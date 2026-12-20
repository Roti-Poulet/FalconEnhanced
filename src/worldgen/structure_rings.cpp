#include "falcon/worldgen/structure_rings.hpp"

#include <algorithm>
#include <cmath>

namespace falcon::worldgen {
namespace {

constexpr double kPi = 3.141592653589793;

// BiomeSource.findBiomeHorizontal(x, y, z, 112, predicate, random, findClosest=false, randomState), the overload that takes
// a radius: the square spiral of quart cells round (x, z), every match kept with probability 1/k, and the last one kept is
// the answer. `x`, `y` and `z` are block coordinates; the cells are quart ones.
[[nodiscard]] bool findBiomeHorizontal(const OverworldGenerator& generator, int blockX, int blockY, int blockZ, int radius,
                                       const std::vector<bool>& preferred, JavaRandom& random, std::array<int, 2>& out) {
    const int originX = blockX >> 2, originZ = blockZ >> 2;  // (QuartPos.fromBlock)
    const int originY = blockY >> 2;
    const int quartRadius = radius >> 2;
    bool found = false;
    int count = 0;
    std::array<int, 2> best{};
    for (int d = 0; d <= quartRadius; ++d) {
        for (int dz = -d; dz <= d; ++dz) {
            for (int dx = -d; dx <= d; ++dx) {
                // (findClosest is false here, so every cell of the square is tested, corner and all.)
                const auto holder = generator.quartBiomeAt(originX + dx, originY, originZ + dz);
                const bool match = !preferred.empty() && holder < preferred.size() && preferred[holder];
                if (!match) continue;
                // The reservoir: the k-th match replaces the one held so far with probability 1/k. The draw is only made
                // once something is held, so the stream is exactly the game's.
                if (found && random.nextInt(count + 1) != 0) {
                    ++count;
                    continue;
                }
                best = {((originX + dx) << 2) >> 4, ((originZ + dz) << 2) >> 4};  // QuartPos.toBlock, then blockToSectionCoord
                found = true;
                ++count;
            }
        }
    }
    if (found) out = best;
    return found;
}

}  // namespace

std::vector<RingCandidate> ringCandidates(const RingPlacement& placement, std::int64_t seed) {
    std::vector<RingCandidate> out;
    if (placement.count <= 0) return out;
    out.reserve(static_cast<std::size_t>(placement.count));
    const int distance = placement.distance;
    int spread = std::max(1, placement.spread);
    JavaRandom random;
    random.setSeed(seed);
    double angle = random.nextDouble() * kPi * 2.0;
    int inRing = 0, ring = 0;
    for (int i = 0; i < placement.count; ++i) {
        const double radius = static_cast<double>(4 * distance + distance * ring * 6) + (random.nextDouble() - 0.5) * static_cast<double>(distance) * 2.5;
        // (Math.round: floor(x + 0.5), which is not llround for a negative half.)
        const int chunkX = static_cast<int>(std::floor(std::cos(angle) * radius + 0.5));
        const int chunkZ = static_cast<int>(std::floor(std::sin(angle) * radius + 0.5));
        JavaRandom fork;
        fork.setSeed(random.nextLong());  // (LegacyRandomSource.fork: a new source from one draw of the parent)
        out.push_back({{chunkX, chunkZ}, fork});
        angle += kPi * 2.0 / static_cast<double>(spread);
        if (++inRing == spread) {
            ++ring;
            inRing = 0;
            spread += 2 * spread / (ring + 1);
            spread = std::min(spread, placement.count - i);
            angle += random.nextDouble() * kPi * 2.0;
        }
    }
    return out;
}

std::array<int, 2> ringPosition(const OverworldGenerator& generator, const RingCandidate& candidate, const std::vector<bool>& preferred) {
    // The game hands the middle of the chunk (x * 16 + 8) to the biome search; the search's own answer is a chunk.
    JavaRandom fork = candidate.fork;
    std::array<int, 2> found{};
    if (findBiomeHorizontal(generator, candidate.chunk[0] * 16 + 8, 0, candidate.chunk[1] * 16 + 8, 112, preferred, fork, found)) return found;
    return candidate.chunk;
}

std::vector<std::array<int, 2>> generateRingPositions(const OverworldGenerator& generator, const RingPlacement& placement, std::int64_t seed,
                                                      const std::vector<bool>& preferred) {
    std::vector<std::array<int, 2>> out;
    for (const RingCandidate& candidate : ringCandidates(placement, seed)) out.push_back(ringPosition(generator, candidate, preferred));
    return out;
}

}  // namespace falcon::worldgen
