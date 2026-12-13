// The pointed dripstone: the SpeleothemUtils model both speleothem features grow their columns out of (the thickness
// ladder, the tip direction, the waterlogged rule), the speleothem_cluster (a disc of columns, each with a chance of a
// stalactite and a stalagmite, sometimes meeting) and the single speleothem of pointed_dripstone, base patch and all.

#include "feature_kinds_internal.hpp"

#include "falcon/world/block_tags.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <optional>

namespace falcon {
namespace features {
namespace {

// ---------------------------------------------------------------------------------------------------------------
// SpeleothemUtils / PointedDripstoneBlock: the shared dripstone model. The cluster and the single speleothem both grow
// a column of pointed_dripstone states out of a base block, so the thickness ladder and the waterlogged rule are the
// game's here: BASE, MIDDLE (height - 3 of them), FRUSTUM, then TIP (or TIP_MERGE where a stalactite meets a
// stalagmite), each with tip_direction and waterlogged set, and every write only over a replaceable block.

struct SpeleothemBlocks {
    Block base = Block::Air;     // base_block: the block the column is rooted in (dripstone_block)
    Block pointed = Block::Air;  // pointed_block: the column itself (pointed_dripstone)
    Block water = Block::Air;
    Block lava = Block::Air;
    nlohmann::json replaceable;  // replaceable_blocks: a HolderSet ("#tag", a name, or a list)
};

SpeleothemBlocks readSpeleothemBlocks(Context& context, const nlohmann::json& config) {
    SpeleothemBlocks out;
    out.base = blockNamed(context, config.value("base_block", std::string()));
    out.pointed = blockNamed(context, config.value("pointed_block", std::string()));
    out.water = blockNamed(context, "minecraft:water");
    out.lava = blockNamed(context, "minecraft:lava");
    const auto replaceableJson = config.find("replaceable_blocks");
    if (replaceableJson != config.end()) out.replaceable = *replaceableJson;
    return out;
}

bool speleothemBase(Context& context, const SpeleothemBlocks& blocks, Block state) {
    return sameBlock(context.registry, state, blocks.base) || inBlockSet(context, blocks.replaceable, state);
}

bool speleothemEmptyOrWater(Context& context, const SpeleothemBlocks& blocks, Block state) {
    return context.registry.isAir(state) || sameBlock(context.registry, state, blocks.water);
}

// SpeleothemUtils.createPointedBlock: the pointed block with tip_direction and thickness.
Block pointedState(Context& context, const SpeleothemBlocks& blocks, bool down, const char* thickness) {
    Block state = context.registry.with(blocks.pointed, "tip_direction", down ? "down" : "up");
    return context.registry.with(state, "thickness", thickness);
}

// SpeleothemUtils.buildBaseToTipColumn, writing through a moving position.
void buildBaseToTipColumn(Context& context, const SpeleothemBlocks& blocks, bool down, int height, bool merge, int x, int y, int z) {
    const int step = down ? -1 : 1;
    const auto put = [&](const char* thickness) {
        Block state = pointedState(context, blocks, down, thickness);
        if (sameBlock(context.registry, state, blocks.pointed) && isWaterAt(context, context.world.get(x, y, z))) {
            state = context.registry.with(state, "waterlogged", "true");
        }
        context.world.set(x, y, z, state);
        y += step;
    };
    if (height >= 3) {
        put("base");
        for (int i = 0; i < height - 3; ++i) put("middle");
    }
    if (height >= 2) put("frustum");
    if (height >= 1) put(merge ? "tip_merge" : "tip");
}

// SpeleothemUtils.growSpeleothem: the column may only grow out of a base block on the far side of its tip position.
void growSpeleothem(Context& context, const SpeleothemBlocks& blocks, int x, int y, int z, bool down, int height, bool merge) {
    const int step = down ? -1 : 1;
    if (!speleothemBase(context, blocks, context.world.get(x, y - step, z))) return;
    buildBaseToTipColumn(context, blocks, down, height, merge, x, y, z);
}

// SpeleothemUtils.placeBaseBlockIfPossible: a base block where a replaceable one stands.
bool placeBaseBlockIfPossible(Context& context, const SpeleothemBlocks& blocks, int x, int y, int z) {
    if (!inBlockSet(context, blocks.replaceable, context.world.get(x, y, z))) return false;
    context.world.set(x, y, z, blocks.base);
    return true;
}

// SpeleothemClusterFeature.replaceBlocksWithBaseBlocks: a thickness of base blocks into the rock, stopping at the first
// block that is not replaceable.
void replaceBlocksWithBaseBlocks(Context& context, const SpeleothemBlocks& blocks, int x, int y, int z, int thickness, bool down) {
    const int step = down ? -1 : 1;
    for (int i = 0; i < thickness; ++i) {
        if (!placeBaseBlockIfPossible(context, blocks, x, y, z)) return;
        y += step;
    }
}

// Column (26.3): the floor and the ceiling a column scan found, either or both.
struct Column {
    bool hasFloor = false, hasCeiling = false;
    int floor = 0, ceiling = 0;
};

bool columnHeight(const Column& column, int& height) {
    if (!column.hasFloor || !column.hasCeiling) return false;
    height = column.ceiling - column.floor - 1;
    return true;
}

// Column.scan: walk up and down through empty-or-water blocks and report the first block that is neither, each way.
Column scanColumn(Context& context, const SpeleothemBlocks& blocks, int x, int y, int z, int range) {
    Column out;
    if (!speleothemEmptyOrWater(context, blocks, context.world.get(x, y, z))) return out;
    const auto scan = [&](int direction) -> std::optional<int> {
        int yy = y;
        for (int i = 1; i < range; ++i) {
            if (!speleothemEmptyOrWater(context, blocks, context.world.get(x, yy, z))) break;
            yy += direction;
        }
        if (!speleothemEmptyOrWater(context, blocks, context.world.get(x, yy, z))) return yy;
        return std::nullopt;
    };
    const std::optional<int> ceiling = scan(1);
    const std::optional<int> floor = scan(-1);  // (Column.scan dirs 0 = up, 1 = down)
    if (floor) {
        out.hasFloor = true;
        out.floor = *floor;
    }
    if (ceiling) {
        out.hasCeiling = true;
        out.ceiling = *ceiling;
    }
    return out;
}

// Mth.clampedMap(value, fromMin, fromMax, toMin, toMax).
float clampedMapF(float value, float fromMin, float fromMax, float toMin, float toMax) {
    const float t = fromMax == fromMin ? 0.0f : std::clamp((value - fromMin) / (fromMax - fromMin), 0.0f, 1.0f);
    return toMin + t * (toMax - toMin);
}

// SpeleothemClusterFeature.getChanceOfStalagmiteOrStalactite: 1 at the middle, falling towards the edge of the disc.
double speleothemChance(int radiusX, int radiusZ, int dx, int dz, int edgeDistance, float chanceAtEdge) {
    const int distance = std::min(radiusX - std::abs(dx), radiusZ - std::abs(dz));
    return clampedMapF(static_cast<float>(distance), 0.0f, static_cast<float>(edgeDistance), chanceAtEdge, 1.0f);
}

// SpeleothemClusterFeature.placeColumn. `density` is the feature's density, `chance` this column's chance of a
// stalagmite or stalactite, and `height` the cluster's own sampled height.
void speleothemPlaceColumn(Context& context, const SpeleothemBlocks& blocks, const nlohmann::json& config, int x, int y, int z, int dx, int dz,
                           float wetness, double chance, int height, float density) {
    const int searchRange = std::max(1, config.value("floor_to_ceiling_search_range", 12));
    const Column column = scanColumn(context, blocks, x, y, z, searchRange);
    if (!column.hasFloor && !column.hasCeiling) return;
    // A pool at the floor, when the column is wet and the place can hold water: the floor moves one block down into it.
    Column current = column;
    if (context.random.nextFloat() < wetness && column.hasFloor) {
        const int poolY = column.floor;
        // SpeleothemClusterFeature.canPlacePool
        const Block poolState = context.world.get(x, poolY, z);
        bool pool = !sameBlock(context.registry, poolState, blocks.water) && !sameBlock(context.registry, poolState, blocks.base) &&
                    !sameBlock(context.registry, poolState, blocks.pointed);
        pool = pool && !isWaterAt(context, context.world.get(x, poolY + 1, z));
        for (const auto& dir : kHorizontalDirs) {
            if (!pool) break;
            const Block side = context.world.get(x + dir[0], poolY, z + dir[2]);
            if (!(context.tags.contains("minecraft:base_stone_overworld", context.registry.state(side).block) || isWaterAt(context, side))) pool = false;
        }
        if (pool) {
            const Block below = context.world.get(x, poolY - 1, z);
            pool = context.tags.contains("minecraft:base_stone_overworld", context.registry.state(below).block) || isWaterAt(context, below);
        }
        if (pool) {
            current.floor = poolY - 1;
            current.hasFloor = true;
            context.world.set(x, poolY, z, blocks.water);
        }
    }
    const bool lavaAtCeiling = current.hasCeiling && isLavaBlock(context, context.world.get(x, current.ceiling, z));
    const bool lavaAtFloor = current.hasFloor && isLavaBlock(context, context.world.get(x, current.floor, z));
    // (both rolls are drawn whether or not there is a floor or a ceiling: the game draws them before it looks)
    const bool wantStalactite = context.random.nextDouble() < chance;
    const bool wantStalagmite = context.random.nextDouble() < chance;
    int stalactiteHeight = 0;
    if (current.hasCeiling && wantStalactite && !lavaAtCeiling) {
        const int thickness = parseIntProvider(config.contains("speleothem_block_layer_thickness") ? config["speleothem_block_layer_thickness"]
                                                                                                 : nlohmann::json(1))
                                  .sample(context.random);
        replaceBlocksWithBaseBlocks(context, blocks, x, current.ceiling, z, thickness, true);
        int cap = height;
        if (current.hasFloor) cap = std::min(height, current.ceiling - current.floor);
        // SpeleothemClusterFeature.getSpeleothemHeight: a normal height, biased towards the middle of the cluster.
        const float bias = clampedMapF(static_cast<float>(std::abs(dx) + std::abs(dz)), 0.0f,
                                       static_cast<float>(std::max(1, config.value("max_distance_from_center_affecting_height_bias", 8))), 0.0f,
                                       static_cast<float>(cap) / 2.0f);
        const float deviation = static_cast<float>(std::max(1, config.value("height_deviation", 3)));
        if (context.random.nextFloat() <= density) {
            const float drawn = bias + static_cast<float>(context.random.nextGaussian()) * deviation;
            stalactiteHeight = static_cast<int>(std::clamp(drawn, 0.0f, static_cast<float>(cap)));
        }
    }
    int stalagmiteHeight = 0;
    if (current.hasFloor && wantStalagmite && !lavaAtFloor) {
        const int thickness = parseIntProvider(config.contains("speleothem_block_layer_thickness") ? config["speleothem_block_layer_thickness"]
                                                                                                 : nlohmann::json(1))
                                  .sample(context.random);
        replaceBlocksWithBaseBlocks(context, blocks, x, current.floor, z, thickness, false);
        if (current.hasCeiling) {
            const int diff = std::max(0, config.value("max_stalagmite_stalactite_height_diff", 1));
            stalagmiteHeight = std::max(0, stalactiteHeight + (context.random.nextInt(2 * diff + 1) - diff));
        } else {
            const float bias = clampedMapF(static_cast<float>(std::abs(dx) + std::abs(dz)), 0.0f,
                                           static_cast<float>(std::max(1, config.value("max_distance_from_center_affecting_height_bias", 8))), 0.0f,
                                           static_cast<float>(height) / 2.0f);
            const float deviation = static_cast<float>(std::max(1, config.value("height_deviation", 3)));
            if (context.random.nextFloat() <= density) {
                const float drawn = bias + static_cast<float>(context.random.nextGaussian()) * deviation;
                stalagmiteHeight = static_cast<int>(std::clamp(drawn, 0.0f, static_cast<float>(height)));
            }
        }
    }
    int stalactite = stalactiteHeight;
    int stalagmite = stalagmiteHeight;
    if (current.hasCeiling && current.hasFloor && current.ceiling - stalactiteHeight <= current.floor + stalagmiteHeight) {
        // The two would meet: one gap between them, drawn in the room the two leave.
        const int low = std::max(current.ceiling - stalactiteHeight, current.floor + 1);
        const int high = std::min(current.floor + stalagmiteHeight, current.ceiling - 1);
        const int tip = context.random.nextInt(high + 1 - low + 1) + low;
        stalactite = current.ceiling - tip;
        stalagmite = (tip - 1) - current.floor;
    }
    int columnSize = 0;
    const bool merge = context.random.nextBoolean() && stalactite > 0 && stalagmite > 0 && columnHeight(current, columnSize) &&
                       stalactite + stalagmite == columnSize;
    if (current.hasCeiling && stalactite > 0) {
        growSpeleothem(context, blocks, x, current.ceiling - 1, z, true, stalactite, merge);
    }
    if (current.hasFloor && stalagmite > 0) {
        growSpeleothem(context, blocks, x, current.floor + 1, z, false, stalagmite, merge);
    }
}

}  // namespace

// SpeleothemClusterFeature: a disc of dripstone: each column of the disc gets its own chance, and a column that finds a
// floor and a ceiling grows a stalactite from one and a stalagmite from the other, sometimes meeting.
bool placeSpeleothemCluster(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const SpeleothemBlocks blocks = readSpeleothemBlocks(context, config);
    if (blocks.pointed == Block::Air || blocks.base == Block::Air) return false;
    if (!speleothemEmptyOrWater(context, blocks, context.world.get(x, y, z))) return false;
    const auto heightJson = config.find("height");
    const auto wetnessJson = config.find("wetness");
    const auto densityJson = config.find("density");
    const auto radiusJson = config.find("radius");
    if (heightJson == config.end() || wetnessJson == config.end() || densityJson == config.end() || radiusJson == config.end()) return false;
    const int clusterHeight = parseIntProvider(*heightJson).sample(context.random);
    const float wetness = parseFloatProvider(*wetnessJson).sample(context.random);
    const float density = parseFloatProvider(*densityJson).sample(context.random);
    const IntProvider radius = parseIntProvider(*radiusJson);
    const int radiusX = radius.sample(context.random);
    const int radiusZ = radius.sample(context.random);
    const int edgeDistance = std::max(1, config.value("max_distance_from_edge_affecting_chance_of_speleothem", 3));
    const float edgeChance = config.value("chance_of_speleothem_at_max_distance_from_center", 0.1f);
    for (int dx = -radiusX; dx <= radiusX; ++dx) {
        for (int dz = -radiusZ; dz <= radiusZ; ++dz) {
            const double chance = speleothemChance(radiusX, radiusZ, dx, dz, edgeDistance, edgeChance);
            speleothemPlaceColumn(context, blocks, config, x + dx, y, z + dz, dx, dz, wetness, chance, clusterHeight, density);
        }
    }
    return true;
}

// SpeleothemFeature (the single speleothem of pointed_dripstone): the base is patched first, then one column 1 or 2
// blocks long grows from the tip direction the two blocks above/below and the roll pick.
bool placeSpeleothem(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const SpeleothemBlocks blocks = readSpeleothemBlocks(context, config);
    if (blocks.pointed == Block::Air || blocks.base == Block::Air) return false;
    const bool baseAbove = speleothemBase(context, blocks, context.world.get(x, y + 1, z));
    const bool baseBelow = speleothemBase(context, blocks, context.world.get(x, y - 1, z));
    bool down = false;
    if (baseAbove && baseBelow) {
        down = context.random.nextBoolean();
    } else if (baseAbove) {
        down = true;
    } else if (!baseBelow) {
        return false;
    }
    const int step = down ? -1 : 1;
    // createPatchOfBaseBlocks: the base under the tip, then a patch of it sidewards, two rings of spread.
    const auto chance = [&](const char* key, float fallback) { return config.value(key, fallback); };
    placeBaseBlockIfPossible(context, blocks, x, y - step, z);
    for (const auto& dir : kHorizontalDirs) {
        if (!(context.random.nextFloat() <= chance("chance_of_directional_spread", 0.7f))) continue;
        const int sx = x + dir[0], sz = z + dir[2];
        placeBaseBlockIfPossible(context, blocks, sx, y - step, sz);
        if (!(context.random.nextFloat() <= chance("chance_of_spread_radius2", 0.5f))) continue;
        const int dir2 = randomDirection(context.random);
        const int sx2 = sx + kDirectionOrder[dir2][0], sy2 = (y - step) + kDirectionOrder[dir2][1], sz2 = sz + kDirectionOrder[dir2][2];
        placeBaseBlockIfPossible(context, blocks, sx2, sy2, sz2);
        if (!(context.random.nextFloat() <= chance("chance_of_spread_radius3", 0.5f))) continue;
        const int dir3 = randomDirection(context.random);
        placeBaseBlockIfPossible(context, blocks, sx2 + kDirectionOrder[dir3][0], sy2 + kDirectionOrder[dir3][1], sz2 + kDirectionOrder[dir3][2]);
    }
    int height = 1;
    if (context.random.nextFloat() < chance("chance_of_taller_generation", 0.2f) &&
        speleothemEmptyOrWater(context, blocks, context.world.get(x, y + step, z))) {
        height = 2;
    }
    growSpeleothem(context, blocks, x, y, z, down, height, false);
    return true;
}

}  // namespace features
}  // namespace falcon
