// The Nether's own feature kinds, ported from 26.3 so that the whole Nether decoration can be the game's placed features
// (world/nether_decoration.cpp used to draw the biome's plants by hand). One section per feature class:
//
//   RandomNeighborSpreadFeature   glowstone_extra, and the nether wart the weeping vines grow out of: one block where the
//                                 placement put it, then `attempts` tries at a cell that touches exactly one block of
//                                 accepted_neighbors
//   OverlayFeature                weeping_vines and basalt_pillar: a list of placed features run from the same position
//   SingleBlockPillarFeature      the basalt of a pillar, down through what it may replace, with a cap at the tip
//   ProjectedRandomPatchySquare   the cap's patch, projected down through the air onto the rock it finds
//   SteppedColumnClusterFeature   small_basalt_columns and large_basalt_columns: columns of basalt of falling height
//   HugeFungusFeature             crimson_fungus and warped_fungus: a stem of 4..13 (or 8..26) and a hat
//   DeltaFeature                  the lava pools of the basalt deltas with their rim of magma
//   ReplaceBlobsFeature           basalt_blobs and blackstone_blobs: netherrack swapped for basalt or blackstone
//
// Each one draws from the decoration random in the order its bytecode draws, which is what puts a seed's glowstone on the
// same block the game puts it on. Anything approximate is said where it is written down.

#include "feature_kinds_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <string>

namespace falcon {
namespace features {
namespace {

// LevelHeightAccessor.getMaxY: the last block of the dimension's own extent (the Nether's 127, the Overworld's 319).
int maxYOf(Context& context) { return context.bounds.minY + context.bounds.height - 1; }

// BlockPos.distManhattan.
int manhattan(int ax, int ay, int az, int bx, int by, int bz) { return std::abs(ax - bx) + std::abs(ay - by) + std::abs(az - bz); }

// The predicate a feature's config may leave out: absent means always true (BlockPredicate.alwaysTrue).
std::optional<BlockPredicate> optionalPredicate(Context& context, const nlohmann::json& config, const char* key) {
    const auto it = config.find(key);
    if (it == config.end()) return std::nullopt;
    BlockPredicate predicate = parsePredicate(*it, context.bounds);
    resolvePredicateStates(predicate, context.registry);
    return predicate;
}

bool passes(const std::optional<BlockPredicate>& predicate, Context& context, int x, int y, int z) {
    return !predicate || testPredicate(*predicate, context, x, y, z);
}

// An IntProvider out of the config, or a constant `fallback` when the key is absent.
IntProvider intProviderOr(const nlohmann::json& config, const char* key, int fallback) {
    const auto it = config.find(key);
    if (it == config.end()) {
        IntProvider p;
        p.kind = IntProvider::Kind::Constant;
        p.min = p.max = fallback;
        return p;
    }
    return parseIntProvider(*it);
}

// The block set a config names ("minecraft:netherrack", a list of them, or "#tag"); nullptr when the key is absent.
const nlohmann::json* blockSetOf(const nlohmann::json& config, const char* key) {
    const auto it = config.find(key);
    return it == config.end() ? nullptr : &*it;
}

bool inNamedBlockSet(Context& context, const nlohmann::json* set, Block block) { return set != nullptr && inBlockSet(context, *set, block); }

}  // namespace

// ---------------------------------------------------------------------------------------------------------------
// RandomNeighborSpreadFeature (glowstone_extra, and the nether_wart_block the weeping vines hang off)
bool placeRandomNeighborSpread(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const auto blockJson = config.find("block");
    if (blockJson == config.end()) return false;
    const Block first = stateOf(*blockJson, context.registry, context.random);
    if (first == Block::Air) return false;
    const nlohmann::json* neighbors = blockSetOf(config, "accepted_neighbors");
    if (neighbors == nullptr) return false;
    const std::optional<BlockPredicate> canReplace = optionalPredicate(context, config, "can_replace");
    const int attempts = intProviderOr(config, "attempts", 0).sample(context.random);
    const IntProvider xzOffset = intProviderOr(config, "xz_offset", 0);
    const IntProvider yOffset = intProviderOr(config, "y_offset", 0);
    // The first block is written whatever stands there: the placement already made the position air under rock.
    context.world.set(x, y, z, first);
    for (int i = 0; i < attempts; ++i) {
        const int ox = xzOffset.sample(context.random);
        const int oy = yOffset.sample(context.random);
        const int oz = xzOffset.sample(context.random);
        if (!passes(canReplace, context, x + ox, y + oy, z + oz)) continue;
        // Exactly one of the six neighbours is a block it may grow onto: two would make a sheet, none grows nothing.
        int touching = 0;
        for (int d = 0; d < 6; ++d) {
            const Block there = context.world.get(x + ox + kDirectionOrder[d][0], y + oy + kDirectionOrder[d][1], z + oz + kDirectionOrder[d][2]);
            if (!inNamedBlockSet(context, neighbors, there)) continue;
            if (++touching > 1) break;
        }
        if (touching != 1) continue;
        const Block state = stateOf(*blockJson, context.registry, context.random);
        if (state != Block::Air) context.world.set(x + ox, y + oy, z + oz, state);
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// OverlayFeature: every placed feature of the list, run from the same position with the same random continuing; true
// when any of them wrote something. (The game builds a FeaturePlacer and places each entry through its own placement
// modifiers, which is what placeInline does. Every entry runs: `|` does not short-circuit.)
bool placeOverlay(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const auto features = config.find("features");
    if (features == config.end() || !features->is_array()) return false;
    bool any = false;
    for (const auto& entry : *features) {
        const bool placed = placeInline(context, entry, x, y, z);
        any = placed || any;
    }
    return any;
}

// ---------------------------------------------------------------------------------------------------------------
// SingleBlockPillarFeature: one block going down (or up) while it may replace what is there and the dice keep it
// going, then the cap feature one step back from the tip.
bool placeSingleBlockPillar(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const auto blockJson = config.find("block");
    if (blockJson == config.end()) return false;
    const bool down = config.value("direction", std::string("up")) == "down";
    const int step = down ? -1 : 1;
    const float chanceToContinue = config.contains("chance_to_continue") ? config["chance_to_continue"].get<float>() : 1.0f;
    const std::optional<BlockPredicate> canReplace = optionalPredicate(context, config, "can_replace");
    int cursor = y;
    while (true) {
        if (!passes(canReplace, context, x, cursor, z)) break;
        // (the roll comes before the world-edge test: a pillar that walks out of the world still used its draw)
        if (!(context.random.nextFloat() < chanceToContinue)) break;
        if (cursor < context.bounds.minY || cursor >= context.bounds.minY + context.bounds.height) break;
        const Block state = stateOf(*blockJson, context.registry, context.random);
        if (state != Block::Air) context.world.set(x, cursor, z, state);
        cursor += step;
    }
    cursor -= step;  // Direction.getOpposite: the cap sits at the last block that was written
    if (const auto cap = config.find("cap_feature"); cap != config.end()) (void)placeInline(context, *cap, x, cursor, z);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// ProjectedRandomPatchySquare: a square of radius `size`, each cell filled with a chance that falls off from the middle,
// projected down through the air (project_through) by at most max_projection_height, with a state that may be nothing
// (the rule_based cap leaves the cells over the air alone).
bool placeProjectedRandomPatchySquare(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const auto blockJson = config.find("block");
    if (blockJson == config.end()) return false;
    const std::optional<BlockPredicate> projectThrough = optionalPredicate(context, config, "project_through");
    const int size = intProviderOr(config, "size", 1).sample(context.random);
    const int area = size * size + 1;  // Mth.square(size) + 1
    const int maxProjectionHeight = intOf(config, "max_projection_height", 0);
    for (int dx = -size; dx <= size; ++dx) {
        for (int dz = -size; dz <= size; ++dz) {
            const int density = std::abs(dx) * std::abs(dz);
            // (the draw comes for every cell of the square, filled or not)
            if (context.random.nextInt(area) >= area - density) continue;
            int cursor = y;
            int budget = maxProjectionHeight;
            while (budget > 0 && passes(projectThrough, context, x + dx, cursor - 1, z + dz)) {
                --cursor;
                --budget;
            }
            Block state = Block::Air;
            if (!stateOptional(context, *blockJson, x + dx, cursor, z + dz, state)) continue;
            context.world.set(x + dx, cursor, z + dz, state);
        }
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// SteppedColumnClusterFeature (small_basalt_columns, large_basalt_columns): a cluster of basalt columns round a place on
// the floor of the deltas, each column as tall as its distance from the cluster's centre allows, stepping up through
// air and basalt and stopping at the first block it may neither replace nor continue through.
namespace {

bool columnCanPlaceAt(Context& context, const std::optional<BlockPredicate>& canReplace, const nlohmann::json* cannotPlaceOn, int x, int y, int z) {
    if (!passes(canReplace, context, x, y, z)) return false;
    const Block below = context.world.get(x, y - 1, z);
    return !isAirBlock(context, below) && !inNamedBlockSet(context, cannotPlaceOn, below);
}

// findSurface: the first cell going down (at most `reach` steps) a column may start on; -1 for none.
int findPillarSurface(Context& context, const std::optional<BlockPredicate>& canReplace, const nlohmann::json* cannotPlaceOn, int x, int y, int z, int reach) {
    while (y > context.bounds.minY + 1 && reach > 0) {
        --reach;
        if (columnCanPlaceAt(context, canReplace, cannotPlaceOn, x, y, z)) return y;
        --y;
    }
    return -1;
}

// findAir: the first air cell going up (at most `reach` steps), or -1 when a block it may not stand on is in the way.
int findPillarAir(Context& context, const nlohmann::json* cannotPlaceOn, int x, int y, int z, int reach) {
    while (y <= maxYOf(context) && reach > 0) {
        --reach;
        const Block there = context.world.get(x, y, z);
        if (inNamedBlockSet(context, cannotPlaceOn, there)) return -1;
        if (isAirBlock(context, there)) return y;
        ++y;
    }
    return -1;
}

// placeColumn: one column of the cluster, from the cell `findSurface`/`findAir` gave, as tall as `remaining` allows.
bool placeColumn(Context& context, const nlohmann::json& blockJson, const std::optional<BlockPredicate>& canReplace, const std::optional<BlockPredicate>& continueThrough,
                 const nlohmann::json* cannotPlaceOn, int x, int y, int z, int remaining, int reach) {
    bool any = false;
    // BlockPos.betweenClosed: x varies fastest, then y (one block here), then z.
    for (int pz = z - reach; pz <= z + reach; ++pz) {
        for (int px = x - reach; px <= x + reach; ++px) {
            const int distance = manhattan(px, y, pz, x, y, z);
            const int surface = passes(canReplace, context, px, y, pz) ? findPillarSurface(context, canReplace, cannotPlaceOn, px, y, pz, distance)
                                                                      : findPillarAir(context, cannotPlaceOn, px, y, pz, distance);
            if (surface < 0) continue;
            int budget = remaining - distance / 2;
            int cursor = surface;
            while (budget >= 0) {
                if (passes(canReplace, context, px, cursor, pz)) {
                    const Block state = stateOf(blockJson, context.registry, context.random);
                    if (state != Block::Air) context.world.set(px, cursor, pz, state);
                    ++cursor;
                    any = true;
                } else if (passes(continueThrough, context, px, cursor, pz)) {
                    ++cursor;  // a column steps up through the basalt of the one beside it
                } else {
                    break;
                }
                --budget;
            }
        }
    }
    return any;
}

}  // namespace

bool placeSteppedColumnCluster(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const auto blockJson = config.find("block");
    if (blockJson == config.end()) return false;
    const std::optional<BlockPredicate> canReplace = optionalPredicate(context, config, "can_replace");
    const std::optional<BlockPredicate> continueThrough = optionalPredicate(context, config, "continue_through");
    const nlohmann::json* cannotPlaceOn = blockSetOf(config, "cannot_place_on");
    if (!columnCanPlaceAt(context, canReplace, cannotPlaceOn, x, y, z)) return false;
    const int height = intProviderOr(config, "height", 1).sample(context.random);
    const int clusterReach = std::min(height, intProviderOr(config, "cluster_reach", 0).sample(context.random));
    const int columnCount = intProviderOr(config, "column_count", 0).sample(context.random);
    const IntProvider columnReach = intProviderOr(config, "column_reach", 1);
    bool placed = false;
    // BlockPos.randomBetweenClosed over a box one block tall: x, then y (always this one), then z, `columnCount` times.
    for (int i = 0; i < columnCount; ++i) {
        const int cx = x - clusterReach + context.random.nextInt(2 * clusterReach + 1);
        const int cy = y + context.random.nextInt(1);  // (a draw all the same: the game's random feeds on it)
        const int cz = z - clusterReach + context.random.nextInt(2 * clusterReach + 1);
        const int remaining = height - manhattan(cx, cy, cz, x, y, z);
        if (remaining < 0) continue;
        const bool any = placeColumn(context, *blockJson, canReplace, continueThrough, cannotPlaceOn, cx, cy, cz, remaining, columnReach.sample(context.random));
        placed = any || placed;
    }
    return placed;
}

// ---------------------------------------------------------------------------------------------------------------
// HugeFungusFeature (crimson_fungus, warped_fungus): a stem of 4..13 (26 when the double-height roll comes) with a hat
// that widens as it rises, its underside dropping and its edge now and then trailing a weeping vine.
namespace {

struct Fungus {
    Block stem, hat, decor;
    std::optional<BlockPredicate> replaceableBlocks;
    bool planted = false;
};

bool fungusReplaceable(Context& context, const Fungus& fungus, int x, int y, int z, bool acceptSpecial) {
    if (replaceable(context.registry, context.world.get(x, y, z))) return true;
    return acceptSpecial && passes(fungus.replaceableBlocks, context, x, y, z);
}

void placeFungusVinesColumn(Context& context, int x, int y, int z, int length, int minAge, int maxAge) {
    const Block plant = blockNamed(context, "minecraft:weeping_vines_plant");
    const Block head = blockNamed(context, "minecraft:weeping_vines");
    if (plant == Block::Air || head == Block::Air) return;
    for (int i = 0; i <= length; ++i) {
        if (isAirBlock(context, context.world.get(x, y, z))) {
            if (i == length || !isAirBlock(context, context.world.get(x, y - 1, z))) {
                // (the tip: a weeping_vines with its age, 23..25; the block above is a plant)
                context.world.set(x, y, z, context.registry.with(head, "age", std::to_string(minAge + context.random.nextInt(maxAge - minAge + 1))));
                return;
            }
            context.world.set(x, y, z, plant);
        }
        --y;
    }
}

void tryPlaceFungusVines(Context& context, int x, int y, int z) {
    if (!isAirBlock(context, context.world.get(x, y - 1, z))) return;  // (the cell under the wart)
    int length = 1 + context.random.nextInt(5);
    if (context.random.nextInt(7) == 0) length *= 2;
    placeFungusVinesColumn(context, x, y - 1, z, length, 23, 25);
}

void placeFungusHatBlock(Context& context, const Fungus& fungus, int x, int y, int z, float decorChance, float hatChance, float vineChance) {
    if (context.random.nextFloat() < decorChance) {
        if (fungus.decor != Block::Air) context.world.set(x, y, z, fungus.decor);
        return;
    }
    if (context.random.nextFloat() < hatChance) {
        if (fungus.hat != Block::Air) context.world.set(x, y, z, fungus.hat);
        if (context.random.nextFloat() < vineChance) tryPlaceFungusVines(context, x, y, z);
    }
}

void placeFungusHatDropBlock(Context& context, const Fungus& fungus, int x, int y, int z, bool wart) {
    if (sameBlock(context.registry, context.world.get(x, y - 1, z), fungus.hat)) {
        if (fungus.hat != Block::Air) context.world.set(x, y, z, fungus.hat);
        return;
    }
    if (static_cast<double>(context.random.nextFloat()) < 0.15) {
        if (fungus.hat != Block::Air) context.world.set(x, y, z, fungus.hat);
        if (wart && context.random.nextInt(11) == 0) tryPlaceFungusVines(context, x, y, z);
    }
}

void placeFungusStem(Context& context, const Fungus& fungus, int x, int y, int z, int height, bool huge) {
    const int r = huge ? 1 : 0;
    for (int dx = -r; dx <= r; ++dx) {
        for (int dz = -r; dz <= r; ++dz) {
            const bool corner = huge && std::abs(dx) == r && std::abs(dz) == r;
            for (int dy = 0; dy < height; ++dy) {
                const int px = x + dx, py = y + dy, pz = z + dz;
                if (!fungusReplaceable(context, fungus, px, py, pz, true)) continue;
                if (fungus.planted) {
                    // (a planted fungus clears what it grows through: destroyBlock, which in a chunk being decorated is
                    // the cell made air)
                    if (!isAirBlock(context, context.world.get(px, py - 1, pz))) context.world.set(px, py, pz, Block::Air);
                    if (fungus.stem != Block::Air) context.world.set(px, py, pz, fungus.stem);
                } else if (corner) {
                    if (context.random.nextFloat() < 0.1f && fungus.stem != Block::Air) context.world.set(px, py, pz, fungus.stem);
                } else if (fungus.stem != Block::Air) {
                    context.world.set(px, py, pz, fungus.stem);
                }
            }
        }
    }
}

void placeFungusHat(Context& context, const Fungus& fungus, int x, int y, int z, int height, bool huge) {
    const bool wart = sameBlock(context.registry, fungus.hat, blockNamed(context, "minecraft:nether_wart_block"));
    const int top = std::min(height, context.random.nextInt(1 + height / 3) + 5);
    const int bottom = height - top;
    for (int dy = bottom; dy <= height; ++dy) {
        int radius = dy < height - context.random.nextInt(3) ? 2 : 1;
        if (top > 8 && dy < bottom + 4) radius = 3;
        if (huge) ++radius;
        for (int dx = -radius; dx <= radius; ++dx) {
            for (int dz = -radius; dz <= radius; ++dz) {
                const bool edgeX = dx == -radius || dx == radius;
                const bool edgeZ = dz == -radius || dz == radius;
                const bool inner = !edgeX && !edgeZ && dy != height;
                const bool corner = edgeX && edgeZ;
                const bool low = dy < bottom + 3;
                const int px = x + dx, py = y + dy, pz = z + dz;
                if (!fungusReplaceable(context, fungus, px, py, pz, false)) continue;
                if (fungus.planted && !isAirBlock(context, context.world.get(px, py - 1, pz))) context.world.set(px, py, pz, Block::Air);
                if (low) {
                    if (!inner) placeFungusHatDropBlock(context, fungus, px, py, pz, wart);
                } else if (inner) {
                    placeFungusHatBlock(context, fungus, px, py, pz, 0.1f, 0.2f, wart ? 0.1f : 0.0f);
                } else if (corner) {
                    placeFungusHatBlock(context, fungus, px, py, pz, 0.01f, 0.7f, wart ? 0.083f : 0.0f);
                } else {
                    placeFungusHatBlock(context, fungus, px, py, pz, 5.0E-4f, 0.98f, wart ? 0.07f : 0.0f);
                }
            }
        }
    }
}

}  // namespace

bool placeHugeFungus(Context& context, const nlohmann::json& config, int x, int y, int z) {
    // The five states of the config, by name (valid_base_block, stem_state, hat_state, decor_state are plain ids here).
    const auto named = [&config](const char* key) {
        const auto it = config.find(key);
        return it != config.end() && it->is_string() ? it->get<std::string>() : std::string();
    };
    Fungus fungus;
    fungus.stem = blockNamed(context, named("stem_state"));
    fungus.hat = blockNamed(context, named("hat_state"));
    fungus.decor = blockNamed(context, named("decor_state"));
    if (fungus.stem == Block::Air || fungus.hat == Block::Air) return false;
    fungus.replaceableBlocks = optionalPredicate(context, config, "replaceable_blocks");
    fungus.planted = config.value("planted", false);
    // The base must be the biome's own nylium (valid_base_block: validBaseState.getBlock()).
    const Block base = blockNamed(context, named("valid_base_block"));
    if (base == Block::Air || !sameBlock(context.registry, context.world.get(x, y - 1, z), base)) return false;
    int height = 4 + context.random.nextInt(10);  // Mth.nextInt(random, 4, 13)
    if (context.random.nextInt(12) == 0) height *= 2;
    if (!fungus.planted && y + height + 1 >= context.bounds.minY + context.bounds.height) return false;
    const bool huge = !fungus.planted && context.random.nextFloat() < 0.06f;
    context.world.set(x, y, z, Block::Air);  // (the fungus block itself, made air under the stem)
    placeFungusStem(context, fungus, x, y, z, height, huge);
    placeFungusHat(context, fungus, x, y, z, height, huge);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// DeltaFeature: a pool of lava (or of the contents the config names) in a flat hollow of the deltas, with a rim of
// magma round it when the roll says so, and the whole pool shifted by the rim's size so the rim never overlaps it.

namespace {

// DeltaFeature.CANNOT_REPLACE: what a delta may never cut through (read once per delta, not once per block).
std::array<Block, 7> deltaCannotReplace(Context& context) {
    return {blockNamed(context, "minecraft:bedrock"),  blockNamed(context, "minecraft:nether_bricks"), blockNamed(context, "minecraft:nether_brick_fence"),
            blockNamed(context, "minecraft:nether_brick_stairs"), blockNamed(context, "minecraft:nether_wart"), blockNamed(context, "minecraft:chest"),
            blockNamed(context, "minecraft:spawner")};
}

// DeltaFeature.isClear: not the contents itself, nothing it may not replace, every horizontal neighbour solid and the
// block above air (a delta sits in a hollow, not in the open, and never in the lava sea).
bool deltaClear(Context& context, const std::array<Block, 7>& cannot, Block contents, int x, int y, int z) {
    const Block here = context.world.get(x, y, z);
    if (sameBlock(context.registry, here, contents)) return false;
    for (const Block other : cannot) {
        if (other != Block::Air && sameBlock(context.registry, other, here)) return false;
    }
    for (int d = 0; d < 6; ++d) {
        const bool above = kDirectionOrder[d][1] == 1;
        const bool air = isAirBlock(context, context.world.get(x + kDirectionOrder[d][0], y + kDirectionOrder[d][1], z + kDirectionOrder[d][2]));
        if (above ? !air : air) continue;
        return false;
    }
    return true;
}

}  // namespace

bool placeDelta(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const auto contentsJson = config.find("contents");
    const auto rimJson = config.find("rim");
    if (contentsJson == config.end() || rimJson == config.end()) return false;
    const Block contents = stateOf(*contentsJson, context.registry, context.random);
    const Block rim = stateOf(*rimJson, context.registry, context.random);
    if (contents == Block::Air) return false;
    const IntProvider rimSize = intProviderOr(config, "rim_size", 0);
    const IntProvider size = intProviderOr(config, "size", 0);
    const std::array<Block, 7> cannot = deltaCannotReplace(context);
    bool any = false;
    const bool hasRim = context.random.nextDouble() < 0.9;
    const int rimX = hasRim ? rimSize.sample(context.random) : 0;
    const int rimZ = hasRim ? rimSize.sample(context.random) : 0;
    const bool bothRim = hasRim && rimX != 0 && rimZ != 0;
    const int sizeX = size.sample(context.random);
    const int sizeZ = size.sample(context.random);
    const int maxSize = std::max(sizeX, sizeZ);
    withinBoxByManhattanDistance(x, y, z, sizeX, 0, sizeZ, [&](int px, int py, int pz) {
        if (manhattan(px, py, pz, x, y, z) > maxSize) return false;
        if (!deltaClear(context, cannot, contents, px, py, pz)) return true;
        if (bothRim && rim != Block::Air) {
            any = true;
            context.world.set(px, py, pz, rim);
        }
        if (deltaClear(context, cannot, contents, px + rimX, py, pz + rimZ)) {
            any = true;
            context.world.set(px + rimX, py, pz + rimZ, contents);
        }
        return true;
    });
    return any;
}

// ---------------------------------------------------------------------------------------------------------------
// ReplaceBlobsFeature (basalt_blobs, blackstone_blobs): the netherrack in a blob round a spot that has the target block
// somewhere below it, swapped for basalt or blackstone.
bool placeNetherrackReplaceBlobs(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const auto targetJson = config.find("target");
    const auto stateJson = config.find("state");
    if (targetJson == config.end() || stateJson == config.end()) return false;
    const Block target = stateOf(*targetJson, context.registry, context.random);
    const Block replacement = stateOf(*stateJson, context.registry, context.random);
    if (target == Block::Air || replacement == Block::Air) return false;
    const IntProvider radius = intProviderOr(config, "radius", 0);
    // findTarget: from the position clamped into the world, down to the first block that is the target (or nothing).
    int cursor = std::clamp(y, context.bounds.minY + 1, maxYOf(context));
    int found = -1;
    while (cursor > context.bounds.minY + 1) {
        if (sameBlock(context.registry, context.world.get(x, cursor, z), target)) {
            found = cursor;
            break;
        }
        --cursor;
    }
    if (found < 0) return false;
    const int rx = radius.sample(context.random);
    const int ry = radius.sample(context.random);
    const int rz = radius.sample(context.random);
    const int maxRadius = std::max(std::max(rx, ry), rz);
    bool any = false;
    withinBoxByManhattanDistance(x, found, z, rx, ry, rz, [&](int px, int py, int pz) {
        if (manhattan(px, py, pz, x, found, z) > maxRadius) return false;
        if (!sameBlock(context.registry, context.world.get(px, py, pz), target)) return true;
        context.world.set(px, py, pz, replacement);
        any = true;
        return true;
    });
    return any;
}

}  // namespace features
}  // namespace falcon
