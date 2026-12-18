#pragma once

// Where the game puts its structures: a `worldgen/structure_set/<set>.json`'s `placement` block, read and evaluated the way
// RandomSpreadStructurePlacement and AbstractSpreadingStructurePlacement evaluate it. A set is a grid of cells `spacing`
// chunks on a side; each cell holds at most one structure, somewhere in its first `spacing - separation` chunks, and whether
// it holds one at all is rolled by the set's frequency.
//
// The dice are java.util.Random's (worldgen/java_random.hpp) seeded the way the game seeds them — the cell index for the
// place, the place itself for the frequency — so a seed's structures land exactly where the game's do, not merely about as
// often. This is what a comparison against a world the game generated needs: a village built from the game's own templates
// at Falcon's own idea of a place is still not the game's village.

#include "falcon/worldgen/java_random.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>

namespace falcon::worldgen {

struct SpreadPlacement {
    // AbstractSpreadingStructurePlacement.FrequencyReductionMethod, by its data name.
    enum class Reduction { Default, LegacyDouble, LegacyArbitrarySalt, LegacyPillagerOutpost };
    // RandomSpreadType.
    enum class Spread { Linear, Triangular };

    int spacing = 1;
    int separation = 0;
    int salt = 0;
    float frequency = 1.0f;
    Reduction reduction = Reduction::Default;
    Spread spread = Spread::Linear;
};

// The one chunk of `cell` (in cell coordinates) that may hold the set's structure: `RandomSpreadStructurePlacement.getPotentialStructureChunk`.
[[nodiscard]] std::array<int, 2> potentialStructureChunk(const SpreadPlacement& placement, std::int64_t seed, int cellX, int cellZ);

// Whether the set rolls a structure at this place at all (`applyAdditionalChunkRestrictions`): the frequency, drawn from the
// place's own seed. Always true when the frequency is 1.
[[nodiscard]] bool structureRolls(const SpreadPlacement& placement, std::int64_t seed, int chunkX, int chunkZ);

// The same, from the game's file. False when there is no such file or it is not a random_spread placement.
[[nodiscard]] bool readSpreadPlacement(const std::string& dataRoot, const std::string& setName, SpreadPlacement& out);

}  // namespace falcon::worldgen
