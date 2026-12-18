#pragma once

// What the feature placement files share now that the 2 800-line feature_kinds.cpp is one file per kind of feature: the
// small readings of the game's data they all make (a JSON int, a replaceable block, the same block type, a block by
// name, a sturdy face, a block set), the direction tables the game's own order comes from, the Mth rounding the ores and
// the iceberg both use, and the multiface faces the glow lichen, the sculk and the iceberg share. They are defined in
// feature_helpers.cpp, except intOf: it is declared here and defined in features.cpp, which reads the same JSON and
// needs it too.
//
// Below them, in the order feature_kinds.cpp's dispatch table tries them, are the placement functions of the feature
// files, so that the table and the file defining each one agree on the signature.

#include "features_internal.hpp"

#include <array>
#include <functional>
#include <string_view>

namespace falcon {
namespace features {

// ---- What a feature reads and writes with

int intOf(const nlohmann::json& j, const char* key, int fallback);
// air, a replaceable block, or a fluid: what a feature may write over
bool replaceable(const BlockRegistry& registry, Block block);
bool sameBlock(const BlockRegistry& registry, Block a, Block b);
bool isAirBlock(Context& context, Block block);
bool isWaterAt(Context& context, Block block);
bool isLavaBlock(Context& context, Block block);
Block blockNamed(Context& context, std::string_view name);
bool sturdyFace(Context& context, Block block, int direction);
bool inBlockSetEntry(Context& context, const nlohmann::json& set, Block block);
bool inBlockSet(Context& context, const nlohmann::json& set, Block block);

// BlockPos.withinBoxByManhattanDistance(origin, dx, dy, dz): every position within that box, in the game's order of
// increasing Manhattan distance (the delta feature and the netherrack blobs stop at the first one past their radius).
// Calls `visit(x, y, z)`; a false return stops the walk.
void withinBoxByManhattanDistance(int px, int py, int pz, int dx, int dy, int dz, const std::function<bool(int, int, int)>& visit);

// ---- Direction orders, and the numbers that go with them

// The Overworld's sea level (ChunkGenerator.getSeaLevel): freeze_top_layer's temperature falloff, a lake's freeze, the
// y an iceberg starts at.
inline constexpr int kSeaLevel = 63;
// Direction.getRandom: Direction.values()[random.nextInt(6)] -- DOWN, UP, NORTH, SOUTH, WEST, EAST.
int randomDirection(DecorationRandom& random);
inline constexpr int kDirectionOrder[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
inline constexpr int kHorizontalDirs[4][3] = {{0, 0, -1}, {1, 0, 0}, {0, 0, 1}, {-1, 0, 0}};  // North, East, South, West
// Mth.ceil(float) / Mth.floor(float).
int mthCeilF(float value);
int mthFloorF(float value);

// MultifaceGrowthFeature (glow lichen, 26.3): a face of a block that can hold it, found by looking at the four walls,
// the floor and the ceiling round the position. The six directions are Direction's own order (DOWN, UP, NORTH, SOUTH,
// WEST, EAST) and the block's properties carry their names.
struct GrowthFace {
    int dx, dy, dz;
    const char* property;
};
inline constexpr GrowthFace kGrowthFaces[6] = {{0, -1, 0, "down"}, {0, 1, 0, "up"}, {0, 0, -1, "north"}, {0, 0, 1, "south"}, {-1, 0, 0, "west"}, {1, 0, 0, "east"}};

// ---- The placement functions, in the order feature_kinds.cpp tries them

// feature_simple.cpp
bool placeSimpleBlock(Context& context, const nlohmann::json& config, int x, int y, int z);
bool placeBlockColumn(Context& context, const nlohmann::json& config, int x, int y, int z);
bool placeBlockPile(Context& context, const nlohmann::json& config, int x, int y, int z);
bool placeDisk(Context& context, const nlohmann::json& config, int x, int y, int z);
bool placeSpring(Context& context, const nlohmann::json& config, int x, int y, int z);
bool placeHugeMushroom(Context& context, const nlohmann::json& config, int x, int y, int z, bool red);
bool placeBlockBlob(Context& context, const nlohmann::json& config, int x, int y, int z);
bool placeFreezeTopLayer(Context& context, int chunkX, int chunkZ);
bool placeRootSystem(Context& context, const nlohmann::json& config, int x, int y, int z);
bool placeBamboo(Context& context, int x, int y, int z);
// feature_ores.cpp
bool placeOre(Context& context, const nlohmann::json& config, int x, int y, int z);
bool placeScatteredOre(Context& context, const nlohmann::json& config, int x, int y, int z);
// feature_caves.cpp
bool placeMultifaceGrowth(Context& context, const nlohmann::json& config, int x, int y, int z);
bool vegetationPatch(Context& context, const nlohmann::json& config, int x, int y, int z, bool waterlogged);
// feature_dripstone.cpp
bool placeSpeleothemCluster(Context& context, const nlohmann::json& config, int x, int y, int z);
bool placeSpeleothem(Context& context, const nlohmann::json& config, int x, int y, int z);
// feature_large_dripstone.cpp
bool placeLargeDripstone(Context& context, const nlohmann::json& config, int x, int y, int z);
// feature_end.cpp
bool placeChorusPlant(Context& context, int x, int y, int z);
bool placeEndPlatform(Context& context, int x, int y, int z);
bool placeEndGateway(Context& context, int x, int y, int z);
bool placeEndSpike(Context& context, int x, int z);
bool placeEndIsland(Context& context, int x, int y, int z);
// feature_nether.cpp: everything the Nether's biomes grow (the game's placed features, no longer this port's own).
bool placeRandomNeighborSpread(Context& context, const nlohmann::json& config, int x, int y, int z);
bool placeOverlay(Context& context, const nlohmann::json& config, int x, int y, int z);
bool placeSingleBlockPillar(Context& context, const nlohmann::json& config, int x, int y, int z);
bool placeProjectedRandomPatchySquare(Context& context, const nlohmann::json& config, int x, int y, int z);
bool placeSteppedColumnCluster(Context& context, const nlohmann::json& config, int x, int y, int z);
bool placeHugeFungus(Context& context, const nlohmann::json& config, int x, int y, int z);
bool placeDelta(Context& context, const nlohmann::json& config, int x, int y, int z);
bool placeNetherrackReplaceBlobs(Context& context, const nlohmann::json& config, int x, int y, int z);
// feature_geology.cpp
bool placeMonsterRoom(Context& context, int x, int y, int z);
bool placeGeode(Context& context, const nlohmann::json& config, int x, int y, int z);
// feature_lake.cpp
bool placeLake(Context& context, const nlohmann::json& config, int x, int y, int z);
// feature_iceberg.cpp
bool placeIceberg(Context& context, const nlohmann::json& config, int x, int y, int z);
// feature_sculk.cpp
bool placeSculkPatch(Context& context, const nlohmann::json& config, int x, int y, int z);
// feature_extra.cpp: the small one-off Overworld features (the vines, the blue ice under a frozen ocean, the ice spike,
// the magma under a seafloor, the fallen trees)
bool placeVines(Context& context, int x, int y, int z);
bool placeBlueIce(Context& context, int x, int y, int z);
bool placeIceSpike(Context& context, const nlohmann::json& config, int x, int y, int z);
bool placeUnderwaterMagma(Context& context, const nlohmann::json& config, int x, int y, int z);
bool placeFallenTree(Context& context, const nlohmann::json& config, int x, int y, int z);
// feature_structure.cpp: the features that are the game's own structure templates (the fossils, the desert well through
// the `template` feature type).
bool placeFossil(Context& context, const nlohmann::json& config, int x, int y, int z);
bool placeTemplateFeature(Context& context, const nlohmann::json& config, int x, int y, int z);

}  // namespace features
}  // namespace falcon
