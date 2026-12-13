// What is built into the rock itself: the monster room (a 5-to-7-square cobblestone room with a spawner and one or two
// chests, kept only where one to five of its walls open into a cave) and the amethyst geode (three layers over the
// points it draws plus the game's parity noise, a crack through it, and buds on the inner surface).

#include "feature_kinds_internal.hpp"

#include "falcon/world/block_tags.hpp"

#include <cmath>

namespace falcon {
namespace features {

// ---------------------------------------------------------------------------------------------------------------
// MonsterRoomFeature (monster_room): a 5-to-7-square cobblestone room inside the rock, with a spawner at its middle and
// one or two chests against a wall. The room is only kept if one to five of its wall cells open into a cave, and its
// floor and ceiling are only built where the rock is there (so it fits the cave it was found in).
bool placeMonsterRoom(Context& context, int x, int y, int z) {
    const Block cobble = blockNamed(context, "minecraft:cobblestone");
    const Block mossy = blockNamed(context, "minecraft:mossy_cobblestone");
    const Block spawner = blockNamed(context, "minecraft:spawner");
    const Block chest = blockNamed(context, "minecraft:chest");
    const Block air = Block::Air;
    if (cobble == Block::Air) return false;
    const auto cannotReplace = [&](Block state) { return !context.tags.contains("minecraft:features_cannot_replace", context.registry.state(state).block); };
    const int halfX = context.random.nextInt(2) + 2;
    const int minX = -halfX - 1, maxX = halfX + 1;
    const int halfZ = context.random.nextInt(2) + 2;
    const int minZ = -halfZ - 1, maxZ = halfZ + 1;
    int openings = 0;
    for (int dx = minX; dx <= maxX; ++dx) {
        for (int dy = -1; dy <= 4; ++dy) {
            for (int dz = minZ; dz <= maxZ; ++dz) {
                const Block here = context.world.get(x + dx, y + dy, z + dz);
                const bool solid = context.registry.state(here).has(kStateFullCollision);  // BlockState.isSolid
                if (dy == -1 && !solid) return false;
                if (dy == 4 && !solid) return false;
                if ((dx == minX || dx == maxX || dz == minZ || dz == maxZ) && dy == 0 && isAirBlock(context, here) &&
                    isAirBlock(context, context.world.get(x + dx, y + 1, z + dz))) {
                    ++openings;
                }
            }
        }
    }
    if (openings < 1 || openings > 5) return false;
    for (int dx = minX; dx <= maxX; ++dx) {
        for (int dy = 3; dy >= -1; --dy) {
            for (int dz = minZ; dz <= maxZ; ++dz) {
                const int px = x + dx, py = y + dy, pz = z + dz;
                const Block state = context.world.get(px, py, pz);
                if (dx == minX || dy == -1 || dz == minZ || dx == maxX || dy == 4 || dz == maxZ) {
                    if (py >= context.bounds.minY && !context.registry.state(context.world.get(px, py - 1, pz)).has(kStateFullCollision)) {
                        context.world.set(px, py, pz, air);
                    } else if (context.registry.state(state).has(kStateFullCollision) && !sameBlock(context.registry, state, chest)) {
                        if (dy == -1 && context.random.nextInt(4) != 0) {
                            if (cannotReplace(context.world.get(px, py, pz))) context.world.set(px, py, pz, mossy);
                        } else if (cannotReplace(context.world.get(px, py, pz))) {
                            context.world.set(px, py, pz, cobble);
                        }
                    }
                } else if (!sameBlock(context.registry, state, chest) && !sameBlock(context.registry, state, spawner)) {
                    if (cannotReplace(context.world.get(px, py, pz))) context.world.set(px, py, pz, air);
                }
            }
        }
    }
    // One or two chests against a single wall, then the spawner.
    for (int chests = 0; chests < 2; ++chests) {
        for (int attempt = 0; attempt < 3; ++attempt) {
            const int cx = x + context.random.nextInt(halfX * 2 + 1) - halfX;
            const int cz = z + context.random.nextInt(halfZ * 2 + 1) - halfZ;
            if (!isAirBlock(context, context.world.get(cx, y, cz))) continue;
            int solidSides = 0;
            int solidDir = -1;
            int seen = 0;
            for (const auto& dir : kHorizontalDirs) {
                if (context.registry.state(context.world.get(cx + dir[0], y, cz + dir[2])).has(kStateOpaqueCube)) {
                    ++solidSides;
                    solidDir = seen;
                }
                ++seen;
            }
            if (solidSides != 1) continue;
            // StructurePiece.reorient: the chest faces away from the wall it stands against (the plane's order).
            static const char* kFacing[4] = {"north", "east", "south", "west"};
            static const char* kOpposite[4] = {"south", "west", "north", "east"};
            const Block oriented = context.registry.with(chest, "facing", kOpposite[solidDir]);
            (void)kFacing;
            if (cannotReplace(context.world.get(cx, y, cz))) context.world.set(cx, y, cz, oriented);
            break;
        }
    }
    if (spawner != Block::Air && cannotReplace(context.world.get(x, y, z))) context.world.set(x, y, z, spawner);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// GeodeFeature (amethyst_geode): a hollow geode of smooth basalt, calcite and amethyst, grown from a few random points
// and a fixed noise. The density at a block is the sum of 1/sqrt(distance^2 + offset) over the points plus the noise,
// compared with a threshold per layer; a crack through it empties a band, and amethyst buds grow on the inner surface.
//
// The noise is GeodeFeature.NOISE_PARAMETERS: NormalNoise.createParity(-4, {1.0}), whose base amplitude is the parity
// noise's normalisation over the ordinary one (0.955388882960065 at one octave), made from the level seed.
namespace {

struct GeodeSettings {
    Block filling, inner, alternateInner, middle, outer;
    std::vector<Block> innerPlacements;
    nlohmann::json cannotReplace, invalidBlocks;
    double fillingLayer = 1.7, innerLayer = 2.2, middleLayer = 3.2, outerLayer = 4.2;
    double generateCrackChance = 0.95, baseCrackSize = 2.0;
    int crackPointOffset = 2;
    double usePotentialPlacementsChance = 0.35, useAlternateLayer0Chance = 0.0;
    bool placementsRequireLayer0Alternate = true;
    IntProvider outerWallDistance, distributionPoints, pointOffset;
    int minGenOffset = -16, maxGenOffset = 16;
    double noiseMultiplier = 0.05;
    int invalidBlocksThreshold = 0;
    int outerWallMax = 5;
};

bool readGeodeSettings(Context& context, const nlohmann::json& config, GeodeSettings& out) {
    const auto readProvider = [&](const nlohmann::json& object, const char* key, Block& block) {
        const auto it = object.find(key);
        if (it == object.end()) return;
        block = stateOf(*it, context.registry, context.random);
    };
    const auto blocks = config.find("blocks");
    if (blocks == config.end()) return false;
    readProvider(*blocks, "filling_provider", out.filling);
    readProvider(*blocks, "inner_layer_provider", out.inner);
    readProvider(*blocks, "alternate_inner_layer_provider", out.alternateInner);
    readProvider(*blocks, "middle_layer_provider", out.middle);
    readProvider(*blocks, "outer_layer_provider", out.outer);
    if (const auto list = blocks->find("inner_placements"); list != blocks->end() && list->is_array()) {
        for (const auto& entry : *list) out.innerPlacements.push_back(stateOf(entry, context.registry, context.random));
    }
    if (const auto c = blocks->find("cannot_replace"); c != blocks->end()) out.cannotReplace = *c;
    if (const auto c = blocks->find("invalid_blocks"); c != blocks->end()) out.invalidBlocks = *c;
    if (const auto layers = config.find("layers"); layers != config.end() && layers->is_object()) {
        out.fillingLayer = layers->value("filling", out.fillingLayer);
        out.innerLayer = layers->value("inner_layer", out.innerLayer);
        out.middleLayer = layers->value("middle_layer", out.middleLayer);
        out.outerLayer = layers->value("outer_layer", out.outerLayer);
    }
    if (const auto crack = config.find("crack"); crack != config.end() && crack->is_object()) {
        out.generateCrackChance = crack->value("generate_crack_chance", out.generateCrackChance);
        out.baseCrackSize = crack->value("base_crack_size", out.baseCrackSize);
        out.crackPointOffset = crack->value("crack_point_offset", out.crackPointOffset);
    }
    out.usePotentialPlacementsChance = config.value("use_potential_placements_chance", out.usePotentialPlacementsChance);
    out.useAlternateLayer0Chance = config.value("use_alternate_layer0_chance", out.useAlternateLayer0Chance);
    out.placementsRequireLayer0Alternate = config.value("placements_require_layer0_alternate", out.placementsRequireLayer0Alternate);
    const auto uniform = [](int min, int max) {
        IntProvider provider;
        provider.kind = IntProvider::Kind::Uniform;
        provider.min = min;
        provider.max = max;
        return provider;
    };
    if (const auto p = config.find("outer_wall_distance"); p != config.end()) out.outerWallDistance = parseIntProvider(*p);
    else out.outerWallDistance = uniform(4, 5);
    out.outerWallMax = out.outerWallDistance.kind == IntProvider::Kind::Uniform ? out.outerWallDistance.max : out.outerWallDistance.sample(context.random);
    if (out.outerWallMax <= 0) out.outerWallMax = 5;
    if (const auto p = config.find("distribution_points"); p != config.end()) out.distributionPoints = parseIntProvider(*p);
    else out.distributionPoints = uniform(3, 4);
    if (const auto p = config.find("point_offset"); p != config.end()) out.pointOffset = parseIntProvider(*p);
    else out.pointOffset = uniform(1, 2);
    out.minGenOffset = config.value("min_gen_offset", out.minGenOffset);
    out.maxGenOffset = config.value("max_gen_offset", out.maxGenOffset);
    out.noiseMultiplier = config.value("noise_multiplier", out.noiseMultiplier);
    out.invalidBlocksThreshold = config.value("invalid_blocks_threshold", out.invalidBlocksThreshold);
    return true;
}

}  // namespace

bool placeGeode(Context& context, const nlohmann::json& config, int x, int y, int z) {
    GeodeSettings settings;
    if (!readGeodeSettings(context, config, settings)) return false;
    if (settings.filling == Block::Air && settings.outer == Block::Air) return false;
    std::vector<std::pair<std::array<int, 3>, int>> points;
    std::vector<std::array<int, 3>> crackPoints;
    const int numberOfPoints = settings.distributionPoints.sample(context.random);
    worldgen::LegacyRandomSource noiseRandom(context.generator.seed());
    worldgen::NoiseParameters noiseParams;
    noiseParams.baseOctave = -4;
    noiseParams.octaveCount = 1;
    noiseParams.baseAmplitude = 0.955388882960065;  // the parity noise's base amplitude (see the comment above)
    noiseParams.normalize = worldgen::NoiseNormalize::Legacy;
    const worldgen::NormalNoise noise = worldgen::NormalNoise::create(noiseRandom, noiseParams);

    const double minOuterWall = static_cast<double>(numberOfPoints) / static_cast<double>(settings.outerWallMax);
    const double thresholdFilling = 1.0 / std::sqrt(settings.fillingLayer);
    const double thresholdInner = 1.0 / std::sqrt(settings.innerLayer + minOuterWall);
    const double thresholdMiddle = 1.0 / std::sqrt(settings.middleLayer + minOuterWall);
    const double thresholdOuter = 1.0 / std::sqrt(settings.outerLayer + minOuterWall);
    const double thresholdCrack =
        1.0 / std::sqrt(settings.baseCrackSize + context.random.nextDouble() / 2.0 + (numberOfPoints > 3 ? minOuterWall : 0.0));
    const bool hasCrack = static_cast<double>(context.random.nextFloat()) < settings.generateCrackChance;
    int invalid = 0;
    for (int i = 0; i < numberOfPoints; ++i) {
        const int ox = settings.outerWallDistance.sample(context.random);
        const int oy = settings.outerWallDistance.sample(context.random);
        const int oz = settings.outerWallDistance.sample(context.random);
        const std::array<int, 3> point{x + ox, y + oy, z + oz};
        const Block state = context.world.get(point[0], point[1], point[2]);
        if (context.registry.isAir(state) || inBlockSet(context, settings.invalidBlocks, state)) {
            if (++invalid > settings.invalidBlocksThreshold) return false;
        }
        points.emplace_back(point, settings.pointOffset.sample(context.random));
    }
    if (hasCrack) {
        const int axis = context.random.nextInt(4);
        const int size = numberOfPoints * 2 + 1;
        const auto add = [&](int dx, int dy, int dz) { crackPoints.push_back({x + dx, y + dy, z + dz}); };
        if (axis == 0) {
            add(size, 7, 0);
            add(size, 5, 0);
            add(size, 1, 0);
        } else if (axis == 1) {
            add(0, 7, size);
            add(0, 5, size);
            add(0, 1, size);
        } else if (axis == 2) {
            add(size, 7, size);
            add(size, 5, size);
            add(size, 1, size);
        } else {
            add(0, 7, 0);
            add(0, 5, 0);
            add(0, 1, 0);
        }
    }
    std::vector<std::array<int, 3>> placements;
    const auto distSqr = [](const std::array<int, 3>& a, const std::array<int, 3>& b) {
        const double dx = static_cast<double>(a[0] - b[0]), dy = static_cast<double>(a[1] - b[1]), dz = static_cast<double>(a[2] - b[2]);
        return dx * dx + dy * dy + dz * dz;
    };
    const auto safeSetBlock = [&](const std::array<int, 3>& p, Block state) {
        if (!inBlockSet(context, settings.cannotReplace, context.world.get(p[0], p[1], p[2]))) context.world.set(p[0], p[1], p[2], state);
    };
    for (int py = y + settings.minGenOffset; py <= y + settings.maxGenOffset; ++py) {
        for (int pz = z + settings.minGenOffset; pz <= z + settings.maxGenOffset; ++pz) {
            for (int px = x + settings.minGenOffset; px <= x + settings.maxGenOffset; ++px) {
                const std::array<int, 3> pos{px, py, pz};
                const double noiseValue = static_cast<double>(noise.get(static_cast<double>(px), static_cast<double>(py), static_cast<double>(pz))) *
                                          settings.noiseMultiplier;
                double density = 0.0;
                for (const auto& [point, offset] : points) {
                    density += 1.0 / std::sqrt(distSqr(pos, point) + static_cast<double>(offset)) + noiseValue;
                }
                if (density < thresholdOuter) continue;
                if (density >= thresholdFilling) {
                    safeSetBlock(pos, settings.filling);
                    continue;
                }
                double crackDensity = 0.0;
                for (const auto& crackPoint : crackPoints) {
                    crackDensity += 1.0 / std::sqrt(distSqr(pos, crackPoint) + static_cast<double>(settings.crackPointOffset)) + noiseValue;
                }
                if (hasCrack && crackDensity >= thresholdCrack) {
                    safeSetBlock(pos, Block::Air);
                    continue;
                }
                if (density >= thresholdInner) {
                    const bool alternate = static_cast<double>(context.random.nextFloat()) < settings.useAlternateLayer0Chance;
                    safeSetBlock(pos, alternate ? settings.alternateInner : settings.inner);
                    if ((!settings.placementsRequireLayer0Alternate || alternate) &&
                        static_cast<double>(context.random.nextFloat()) < settings.usePotentialPlacementsChance) {
                        placements.push_back(pos);
                    }
                } else if (density >= thresholdMiddle) {
                    safeSetBlock(pos, settings.middle);
                } else if (density >= thresholdOuter) {
                    safeSetBlock(pos, settings.outer);
                }
            }
        }
    }
    // The buds: an inner placement picked at random, its facing turned to the first side that can grow one.
    const Block water = blockNamed(context, "minecraft:water");
    for (const auto& placement : placements) {
        if (settings.innerPlacements.empty()) break;
        Block state = settings.innerPlacements[static_cast<std::size_t>(context.random.nextInt(static_cast<std::int32_t>(settings.innerPlacements.size())))];
        for (int dir = 0; dir < 6; ++dir) {
            if (!context.registry.get(state, "facing").empty()) {
                static const char* kFacing[6] = {"down", "up", "north", "south", "west", "east"};
                state = context.registry.with(state, "facing", kFacing[dir]);
            }
            const std::array<int, 3> neighbour{placement[0] + kDirectionOrder[dir][0], placement[1] + kDirectionOrder[dir][1],
                                               placement[2] + kDirectionOrder[dir][2]};
            const Block at = context.world.get(neighbour[0], neighbour[1], neighbour[2]);
            if (!context.registry.get(state, "waterlogged").empty()) {
                const bool source = context.registry.state(at).has(kStateWater) && context.registry.state(at).fluidLevel == 0;
                state = context.registry.with(state, "waterlogged", source ? "true" : "false");
            }
            const bool canGrow = context.registry.isAir(at) ||
                                 (sameBlock(context.registry, at, water) && context.registry.state(at).fluidLevel == 0);
            if (canGrow) {
                safeSetBlock(neighbour, state);
                break;
            }
        }
    }
    return true;
}

}  // namespace features
}  // namespace falcon
