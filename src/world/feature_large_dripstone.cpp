// LargeDripstoneFeature: the big stalactite and stalagmite of a cave column, drawn as the game's profile of the radius,
// leaned by its wind offset, and pulled back into the rock (shrinking if it never finds stone) before it places.

#include "feature_kinds_internal.hpp"

#include "falcon/world/block_tags.hpp"

#include <algorithm>
#include <cmath>
#include <optional>

namespace falcon {
namespace features {
namespace {

// ---------------------------------------------------------------------------------------------------------------
// LargeDripstoneFeature (its own class in 26.3): the big dripstone of a cave column, a stalactite hanging from the
// ceiling and a stalagmite standing on the floor, both drawn as a profile of the radius (SpeleothemUtils
// .getSpeleothemHeight), leaned by a wind offset and shrunk back when their base is not inside stone.

struct LargeDripstoneConfig {
    Block base = Block::Air;  // dripstone_block
    Block water = Block::Air, lava = Block::Air;
    nlohmann::json replaceable;  // replaceable_blocks: a HolderSet
    int searchRange = 30;        // floor_to_ceiling_search_range
    IntProvider columnRadius;
    FloatProvider heightScale, stalactiteBluntness, stalagmiteBluntness, windSpeed;
    float maxRadiusToCaveHeightRatio = 0.1f;
    int minRadiusForWind = 0;
    float minBluntnessForWind = 0.0f;
};

LargeDripstoneConfig readLargeDripstone(Context& context, const nlohmann::json& config) {
    LargeDripstoneConfig out;
    out.base = blockNamed(context, "minecraft:dripstone_block");
    out.water = blockNamed(context, "minecraft:water");
    out.lava = blockNamed(context, "minecraft:lava");
    const auto replaceableJson = config.find("replaceable_blocks");
    if (replaceableJson != config.end()) out.replaceable = *replaceableJson;
    out.searchRange = std::max(1, config.value("floor_to_ceiling_search_range", 30));
    if (config.contains("column_radius")) out.columnRadius = parseIntProvider(config["column_radius"]);
    if (config.contains("height_scale")) out.heightScale = parseFloatProvider(config["height_scale"]);
    if (config.contains("stalactite_bluntness")) out.stalactiteBluntness = parseFloatProvider(config["stalactite_bluntness"]);
    if (config.contains("stalagmite_bluntness")) out.stalagmiteBluntness = parseFloatProvider(config["stalagmite_bluntness"]);
    if (config.contains("wind_speed")) out.windSpeed = parseFloatProvider(config["wind_speed"]);
    out.maxRadiusToCaveHeightRatio = config.value("max_column_radius_to_cave_height_ratio", 0.1f);
    out.minRadiusForWind = config.value("min_radius_for_wind", 0);
    out.minBluntnessForWind = config.value("min_bluntness_for_wind", 0.0f);
    return out;
}

// SpeleothemUtils.getSpeleothemHeight: the height of a speleothem `r` out from its axis, for a radius, a scale and a
// bluntness (the game's parabola in pow(); the axis is at least as thick as the bluntness).
double dripstoneHeightAtRadius(double r, double radius, double scale, double bluntness) {
    const double x = std::max(r, bluntness);
    const double a = x / radius * 0.384;
    const double b = 0.75 * std::pow(a, 1.3333333333333333);
    const double c = std::pow(a, 0.6666666666666666);
    const double d = 0.3333333333333333 * std::log(a);
    const double e = std::max(scale * (b - c - d), 0.0);
    return e / 0.384 * radius;
}

// SpeleothemUtils.isEmptyOrWaterOrLava (state.is(Blocks.WATER): a waterlogged block is not water here).
bool dripstoneEmptyOrWater(Context& context, const LargeDripstoneConfig& config, Block block) {
    return context.registry.isAir(block) || sameBlock(context.registry, block, config.water);
}
bool dripstoneEmptyOrWaterOrLava(Context& context, const LargeDripstoneConfig& config, Block block) {
    return dripstoneEmptyOrWater(context, config, block) || sameBlock(context.registry, block, config.lava);
}
// SpeleothemUtils.isBaseOrLava: the dripstone's own base, a replaceable block, or lava.
bool dripstoneBaseOrLava(Context& context, const LargeDripstoneConfig& config, Block block) {
    return sameBlock(context.registry, block, config.base) || inBlockSet(context, config.replaceable, block) || sameBlock(context.registry, block, config.lava);
}

// Column.scanDirection: up (dir 1) or down (dir -1) through empty or water, and the block that stopped it when that
// block is one the feature accepts there.
std::optional<int> scanDripstoneDirection(Context& context, const LargeDripstoneConfig& config, int x, int y, int z, int dir) {
    int scan = y;
    for (int i = 1; i < config.searchRange; ++i) {
        if (!dripstoneEmptyOrWater(context, config, context.world.get(x, scan, z))) break;
        scan += dir;
    }
    if (dripstoneBaseOrLava(context, config, context.world.get(x, scan, z))) return scan;
    return std::nullopt;
}

// SpeleothemUtils.isCircleMostlyEmbeddedInStone: six full turns around the block, a step of 6 / radius, every one of
// them in stone (not empty, water or lava).
bool circleMostlyEmbeddedInStone(Context& context, const LargeDripstoneConfig& config, int x, int y, int z, int radius) {
    if (dripstoneEmptyOrWaterOrLava(context, config, context.world.get(x, y, z))) return false;
    const float step = 6.0f / static_cast<float>(radius);
    for (float angle = 0.0f; angle < 6.2831855f; angle += step) {
        const int dx = static_cast<int>(static_cast<float>(std::cos(static_cast<double>(angle))) * static_cast<float>(radius));
        const int dz = static_cast<int>(static_cast<float>(std::sin(static_cast<double>(angle))) * static_cast<float>(radius));
        if (dripstoneEmptyOrWaterOrLava(context, config, context.world.get(x + dx, y, z + dz))) return false;
    }
    return true;
}

// LargeDripstoneFeature.WindOffsetter: a lean of the column that grows with the distance from its root, clamped to as
// many blocks as the radius leaves room for.
struct WindOffsetter {
    bool wind = false;
    int originY = 0, maxOffset = 0;
    double windX = 0.0, windZ = 0.0;
    void offset(int& x, int& y, int& z) const {
        if (!wind) return;
        const int dy = originY - y;
        x += std::clamp(worldgen::javaFloor(windX * static_cast<double>(dy)), -maxOffset, maxOffset);
        z += std::clamp(worldgen::javaFloor(windZ * static_cast<double>(dy)), -maxOffset, maxOffset);
    }
};

// LargeDripstoneFeature.LargeDripstone: the shape of one of the two columns, from its root and its radius.
struct LargeDripstone {
    int rootX = 0, rootY = 0, rootZ = 0;
    bool pointingUp = false;
    int radius = 0;
    double bluntness = 0.0, scale = 0.0;

    [[nodiscard]] int heightAtRadius(float r) const {
        return worldgen::javaD2I(dripstoneHeightAtRadius(static_cast<double>(r), static_cast<double>(radius), scale, bluntness));
    }
    [[nodiscard]] int height() const { return heightAtRadius(0.0f); }
    // LargeDripstone.moveBackUntilBaseIsInsideStoneAndShrinkRadiusIfNecessary: the root walks into the rock (at most
    // ten blocks), and a column that never reaches stone halves its radius and tries again.
    bool moveBackUntilBaseIsInsideStone(Context& context, const LargeDripstoneConfig& config, const WindOffsetter& wind) {
        bool moved = false;
        while (radius > 1) {
            int px = rootX, py = rootY, pz = rootZ;
            const int steps = std::min(10, height());
            for (int i = 0; i < steps; ++i) {
                if (sameBlock(context.registry, context.world.get(px, py, pz), config.lava)) return false;
                int ox = px, oy = py, oz = pz;
                wind.offset(ox, oy, oz);
                if (circleMostlyEmbeddedInStone(context, config, ox, oy, oz, radius)) {
                    rootX = px;
                    rootY = py;
                    rootZ = pz;
                    moved = true;
                    break;
                }
                py += pointingUp ? -1 : 1;
            }
            if (moved) break;
            radius /= 2;
        }
        return moved;
    }
    // LargeDripstone.placeBlocks: every column of the disc, from the inside out, with the game's two rolls per column.
    void placeBlocks(Context& context, const LargeDripstoneConfig& config, const WindOffsetter& wind) {
        for (int dx = -radius; dx <= radius; ++dx) {
            for (int dz = -radius; dz <= radius; ++dz) {
                const float distance = static_cast<float>(std::sqrt(static_cast<float>(dx * dx + dz * dz)));
                if (distance > static_cast<float>(radius)) continue;
                int columnHeight = heightAtRadius(distance);
                if (columnHeight <= 0) continue;
                if (context.random.nextFloat() < 0.2f) {
                    // Mth.randomBetween(random, 0.8f, 1.0f)
                    columnHeight = static_cast<int>(static_cast<float>(columnHeight) * (0.8f + context.random.nextFloat() * 0.2f));
                }
                int px = rootX + dx, py = rootY, pz = rootZ + dz;
                bool inside = false;
                const int maxY = pointingUp ? context.world.height(FeatureWorld::WorldSurface, px, pz) : 2147483647;
                for (int i = 0; i < columnHeight; ++i) {
                    if (py >= maxY) break;
                    int ox = px, oy = py, oz = pz;
                    wind.offset(ox, oy, oz);
                    if (dripstoneEmptyOrWaterOrLava(context, config, context.world.get(ox, oy, oz))) {
                        inside = true;
                        context.world.set(ox, oy, oz, config.base);
                    } else if (inside && context.tags.contains("minecraft:base_stone_overworld", context.registry.state(context.world.get(ox, oy, oz)).block)) {
                        break;
                    }
                    py += pointingUp ? 1 : -1;
                }
            }
        }
    }
};

}  // namespace

// LargeDripstoneFeature.place: the column scan, the two columns, the wind, then the blocks of each that found stone.
bool placeLargeDripstone(Context& context, const nlohmann::json& configJson, int x, int y, int z) {
    const LargeDripstoneConfig config = readLargeDripstone(context, configJson);
    if (config.base == Block::Air) return false;
    if (!dripstoneEmptyOrWater(context, config, context.world.get(x, y, z))) return false;
    // Column.scan: through empty or water each way; only a column with both a floor and a ceiling is a Range.
    const std::optional<int> ceiling = scanDripstoneDirection(context, config, x, y, z, 1);
    const std::optional<int> floor = scanDripstoneDirection(context, config, x, y, z, -1);
    if (!ceiling || !floor) return false;
    // Column.Range(floor - 1, ceiling + 1).height()
    const int height = (*ceiling + 1) - (*floor - 1) - 1;
    if (height < 4) return false;
    // (int)(height * ratio): the radius may not fill the column.
    const int radiusCap = std::clamp(worldgen::javaD2I(static_cast<double>(height) * static_cast<double>(config.maxRadiusToCaveHeightRatio)), config.columnRadius.min,
                                     config.columnRadius.max);
    // Mth.randomBetweenInclusive(random, columnRadius.minInclusive(), the cap)
    const int radius = context.random.nextInt(radiusCap - config.columnRadius.min + 1) + config.columnRadius.min;
    LargeDripstone stalactite;
    stalactite.rootX = x;
    stalactite.rootY = *ceiling - 1;
    stalactite.rootZ = z;
    stalactite.pointingUp = false;
    stalactite.radius = radius;
    stalactite.bluntness = static_cast<double>(config.stalactiteBluntness.sample(context.random));
    stalactite.scale = static_cast<double>(config.heightScale.sample(context.random));
    LargeDripstone stalagmite;
    stalagmite.rootX = x;
    stalagmite.rootY = *floor + 1;
    stalagmite.rootZ = z;
    stalagmite.pointingUp = true;
    stalagmite.radius = radius;
    stalagmite.bluntness = static_cast<double>(config.stalagmiteBluntness.sample(context.random));
    stalagmite.scale = static_cast<double>(config.heightScale.sample(context.random));
    // The wind leans both columns only when both are thick and blunt enough (and its two rolls are drawn then only).
    WindOffsetter wind;
    const bool windowForWind = stalactite.radius >= config.minRadiusForWind && stalactite.bluntness >= static_cast<double>(config.minBluntnessForWind) &&
                               stalagmite.radius >= config.minRadiusForWind && stalagmite.bluntness >= static_cast<double>(config.minBluntnessForWind);
    if (windowForWind) {
        wind.wind = true;
        wind.originY = y;
        wind.maxOffset = 16 - radius;
        const float speed = config.windSpeed.sample(context.random);
        const float angle = context.random.nextFloat() * 3.1415927f;  // Mth.randomBetween(random, 0.0f, PI)
        wind.windX = static_cast<double>(static_cast<float>(std::cos(static_cast<double>(angle))) * speed);
        wind.windZ = static_cast<double>(static_cast<float>(std::sin(static_cast<double>(angle))) * speed);
    }
    const bool hang = stalactite.moveBackUntilBaseIsInsideStone(context, config, wind);
    const bool stand = stalagmite.moveBackUntilBaseIsInsideStone(context, config, wind);
    if (hang) stalactite.placeBlocks(context, config, wind);
    if (stand) stalagmite.placeBlocks(context, config, wind);
    return true;
}

}  // namespace features
}  // namespace falcon
