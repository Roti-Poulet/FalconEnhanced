#include "falcon/worldgen/structure_placement.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>

namespace falcon::worldgen {
namespace {

namespace fs = std::filesystem;
using json = nlohmann::json;

// The salt the legacy_type_2 reduction uses: AbstractSpreadingStructurePlacement.HIGHLY_ARBITRARY_RANDOM_SALT.
constexpr int kHighlyArbitrarySalt = 10387320;

int floorDiv(int a, int b) { return a >= 0 ? a / b : -(((-a) + b - 1) / b); }

// RandomSpreadType.evaluate: one draw for a linear spread, the mean of two for a triangular one.
int spreadOffset(const SpreadPlacement& placement, JavaRandom& random, int range) {
    if (placement.spread == SpreadPlacement::Spread::Triangular) return (random.nextInt(range) + random.nextInt(range)) / 2;
    return random.nextInt(range);
}

}  // namespace

std::array<int, 2> potentialStructureChunk(const SpreadPlacement& placement, std::int64_t seed, int cellX, int cellZ) {
    JavaRandom random;  // WorldgenRandom(new LegacyRandomSource(0)), then setLargeFeatureWithSalt
    random.setLargeFeatureWithSalt(seed, cellX, cellZ, placement.salt);
    const int range = std::max(1, placement.spacing - placement.separation);
    const int x = spreadOffset(placement, random, range);
    const int z = spreadOffset(placement, random, range);
    return {cellX * placement.spacing + x, cellZ * placement.spacing + z};
}

bool structureRolls(const SpreadPlacement& placement, std::int64_t seed, int chunkX, int chunkZ) {
    if (placement.frequency >= 1.0f) return true;
    JavaRandom random;
    switch (placement.reduction) {
        case SpreadPlacement::Reduction::LegacyDouble:  // legacyProbabilityReducerWithDouble
            random.setLargeFeatureSeed(seed, chunkX, chunkZ);
            return random.nextDouble() < static_cast<double>(placement.frequency);
        case SpreadPlacement::Reduction::LegacyArbitrarySalt:  // legacyArbitrarySaltProbabilityReducer
            random.setLargeFeatureWithSalt(seed, chunkX, chunkZ, kHighlyArbitrarySalt);
            return random.nextFloat() < placement.frequency;
        case SpreadPlacement::Reduction::LegacyPillagerOutpost: {  // legacyPillagerOutpostReducer
            random.setSeed(static_cast<std::int64_t>(static_cast<std::uint32_t>(chunkX >> 4) ^ (static_cast<std::uint32_t>(chunkZ >> 4) << 4)) ^ seed);
            (void)random.nextInt();
            const int bound = static_cast<int>(1.0f / placement.frequency);
            return bound > 0 && random.nextInt(bound) == 0;
        }
        case SpreadPlacement::Reduction::Default:
        default:  // probabilityReducer
            random.setLargeFeatureWithSalt(seed, chunkX, chunkZ, placement.salt);
            return random.nextFloat() < placement.frequency;
    }
}

bool readSpreadPlacement(const std::string& dataRoot, const std::string& setName, SpreadPlacement& out) {
    std::string name = setName;
    if (name.rfind("minecraft:", 0) == 0) name = name.substr(10);
    std::ifstream in(fs::path(dataRoot) / "data" / "minecraft" / "worldgen" / "structure_set" / (name + ".json"), std::ios::binary);
    if (!in) return false;
    json doc = json::parse(in, nullptr, false, true);
    if (doc.is_discarded() || !doc.is_object()) return false;
    const auto placement = doc.find("placement");
    if (placement == doc.end() || !placement->is_object()) return false;
    std::string type = placement->value("type", std::string{});
    if (type.rfind("minecraft:", 0) == 0) type = type.substr(10);
    if (type != "random_spread") return false;
    SpreadPlacement read;
    read.spacing = std::max(1, placement->value("spacing", 1));
    read.separation = std::clamp(placement->value("separation", 0), 0, read.spacing - 1);
    read.salt = placement->value("salt", 0);
    read.frequency = std::clamp(placement->value("frequency", 1.0f), 0.0f, 1.0f);
    const std::string reduction = placement->value("frequency_reduction_method", std::string("default"));
    if (reduction == "legacy_type_1") read.reduction = SpreadPlacement::Reduction::LegacyPillagerOutpost;
    else if (reduction == "legacy_type_2") read.reduction = SpreadPlacement::Reduction::LegacyArbitrarySalt;
    else if (reduction == "legacy_type_3") read.reduction = SpreadPlacement::Reduction::LegacyDouble;
    else read.reduction = SpreadPlacement::Reduction::Default;
    const std::string spread = placement->value("spread_type", std::string("linear"));
    read.spread = spread == "triangular" ? SpreadPlacement::Spread::Triangular : SpreadPlacement::Spread::Linear;
    (void)floorDiv;
    out = read;
    return true;
}

}  // namespace falcon::worldgen
