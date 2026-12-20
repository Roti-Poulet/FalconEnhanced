#pragma once

// ConcentricRingsStructurePlacement, exactly: the strongholds are not on a grid but on rings round the world's middle, and
// where a seed puts them is its own random sequence (ChunkGeneratorStructureState.generateRingPositions) plus a biome
// search (BiomeSource.findBiomeHorizontal). Both are ports here, so a seed's strongholds land in the chunks the game puts
// them in - `/locate structure stronghold` on a 26.3 server answers with these chunks.
//
// The sequence: one java.util.Random seeded with the LEVEL SEED (concentricRingsSeed is the level seed, not the placement's
// salt - the salt of a ring placement is never read), a starting angle, and then per stronghold a radius jittered by a
// draw, a place on the ring rounded to a chunk, and a forked random for the biome search. Every `spread` strongholds the
// ring index goes up, the count of strongholds to a ring grows by 2*spread/(ring+1) (capped so the last ring still fits
// the whole count), and the angle restarts at random.
//
// The search: the game looks for a preferred biome (`#minecraft:stronghold_biased_to`) in a square of 112 blocks round the
// middle of that chunk, in the order of a growing square spiral, keeping every match with probability 1/k (a reservoir
// sample): the answer is one of the matches, chosen by the fork's own draws. With no match the chunk itself stays.

#include "falcon/worldgen/biome.hpp"
#include "falcon/worldgen/java_random.hpp"
#include "falcon/worldgen/overworld_generator.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace falcon::worldgen {

// The fields of `worldgen/structure_set/strongholds.json`'s placement block that a ring placement has (26.3: 128, 32, 3).
struct RingPlacement {
    int count = 128;
    int distance = 32;
    int spread = 3;
};

// The strongholds of a seed, as the chunk of the middle of each one, in the order the game generates them. `preferred`
// marks the biomes the set prefers, by biome id (empty: every biome is preferred, which is what a data set without the tag
// leaves). The result has `count` entries.
// One stronghold of the ring sequence before its biome search: the chunk the ring puts it in, and the forked random the
// search draws from (a copy is kept so the same search can be made again later).
struct RingCandidate {
    std::array<int, 2> chunk{};
    JavaRandom fork;
};

// The ring places of a seed, without the biome searches (cheap: a few dozen random draws).
[[nodiscard]] std::vector<RingCandidate> ringCandidates(const RingPlacement& placement, std::int64_t seed);
// The block of the biome search for one ring place: the preferred-biome chunk within 7 chunks of its place, or the place
// itself when there is none. Deterministic; the caller keeps the answer.
[[nodiscard]] std::array<int, 2> ringPosition(const OverworldGenerator& generator, const RingCandidate& candidate, const std::vector<bool>& preferred);

[[nodiscard]] std::vector<std::array<int, 2>> generateRingPositions(const OverworldGenerator& generator, const RingPlacement& placement, std::int64_t seed,
                                                                  const std::vector<bool>& preferred);

}  // namespace falcon::worldgen
