// The simple features: one block (simple_block), a column of them (block_column: cactus, sugar cane, kelp), a pile
// (block_pile), a disc through the ground (disk), a spring in the rock, the mossy boulder (block_blob), the mangrove's
// roots, bamboo, the huge mushrooms (AbstractHugeMushroomFeature), and the snow and ice of freeze_top_layer. Each one
// places its blocks itself and asks the world nothing but what it reads.

#include "feature_kinds_internal.hpp"

#include "falcon/world/block_support.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>

namespace falcon {
namespace features {

// SimpleBlockFeature: one block where the provider says, if it may stand there (and on air or a replaceable block).
bool placeSimpleBlock(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const auto toPlace = config.find("to_place");
    if (toPlace == config.end()) return false;
    const Block state = stateOf(*toPlace, context.registry, context.random);
    if (state == Block::Air) return false;
    const bool replace = replaceable(context.registry, context.world.get(x, y, z));
    auto reader = [&context](int rx, int ry, int rz) { return context.world.get(rx, ry, rz); };
    const bool survives = context.support.canSurvive(state, x, y, z, reader);
    static const bool trace = std::getenv("FALCON_FEATURE_TRACE") != nullptr;
    if (trace && context.nearOnly == false) {
        std::fprintf(stderr, "[simple] %s at %d,%d,%d: here %s replaceable %d survives %d\n", context.registry.describe(state).c_str(), x, y, z,
                     context.registry.describe(context.world.get(x, y, z)).c_str(), replace ? 1 : 0, survives ? 1 : 0);
    }
    if (!replace || !survives) return false;
    if (context.support.isDoublePlant(state)) {
        // SimpleBlockFeature + DoublePlantBlock.placeAt: the cell above must be air, or replaceable with the same fluid (tall
        // seagrass in water); then both halves go down together.
        const Block above = context.world.get(x, y + 1, z);
        const auto fluidOf = [&](Block b) {
            const StateInfo& info = context.registry.state(b);
            return static_cast<unsigned>(info.has(kStateWater) ? 1 : 0) | static_cast<unsigned>(info.has(kStateLava) ? 2 : 0);
        };
        const bool aboveOk = context.registry.isAir(above) || (fluidOf(state) == fluidOf(above) && replaceable(context.registry, above));
        if (!aboveOk) return false;
        if (context.registry.get(state, "half") == "upper") {
            context.world.set(x, y - 1, z, context.registry.with(state, "half", "lower"));
            context.world.set(x, y, z, state);
        } else {
            context.world.set(x, y, z, state);
            context.world.set(x, y + 1, z, context.registry.with(state, "half", "upper"));
        }
        return true;
    }
    // A waterlogged block in water is waterlogged.
    const StateInfo& info = context.registry.state(context.world.get(x, y, z));
    Block placed = state;
    if (context.registry.get(state, "waterlogged") == "false" && info.has(kStateWater)) placed = context.registry.with(state, "waterlogged", "true");
    context.world.set(x, y, z, placed);
    return true;
}

// BlockColumnFeature: layers of blocks going up (or down), each layer as tall as its own provider says, drawn in the
// order the layer list has them. The whole column's length is decided first (one draw per layer), the column is then
// measured against its allowed_placement from one block past the start, and the layers are cut back from the tip
// (prioritize_tip) or from the top until they fit what there is room for. Cactus and sugar cane are one layer, the
// Nether's weeping vines two (a plant and its tip).
namespace {

// BlockColumnFeature.truncate: take `placed` blocks off the layers, from `total`, starting at the tip or the top.
void truncateColumn(std::vector<int>& heights, int total, int placed, bool prioritizeTip) {
    int remove = total - placed;
    const int dir = prioritizeTip ? 1 : -1;
    int i = prioritizeTip ? 0 : static_cast<int>(heights.size()) - 1;
    const int end = prioritizeTip ? static_cast<int>(heights.size()) : -1;
    while (i != end && remove > 0) {
        const int take = std::min(heights[static_cast<std::size_t>(i)], remove);
        remove -= take;
        heights[static_cast<std::size_t>(i)] -= take;
        i += dir;
    }
}

}  // namespace

bool placeBlockColumn(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const auto layersJson = config.find("layers");
    if (layersJson == config.end() || !layersJson->is_array() || layersJson->empty()) return false;
    struct Layer {
        const nlohmann::json* provider = nullptr;
    };
    std::vector<Layer> layers;
    std::vector<int> heights;
    int total = 0;
    for (const auto& layerJson : *layersJson) {
        const auto height = layerJson.find("height");
        const int h = height == layerJson.end() ? 1 : parseIntProvider(*height).sample(context.random);
        const auto provider = layerJson.find("provider");
        heights.push_back(h);
        layers.push_back(Layer{provider == layerJson.end() ? nullptr : &*provider});
        total += h;
    }
    if (total == 0) return false;
    const bool down = config.value("direction", std::string("up")) == "down";
    const int step = down ? -1 : 1;
    std::optional<BlockPredicate> allowed;
    if (const auto allowedJson = config.find("allowed_placement"); allowedJson != config.end()) {
        allowed = parsePredicate(*allowedJson, context.bounds);
        resolvePredicateStates(*allowed, context.registry);
    }
    const bool prioritizeTip = config.value("prioritize_tip", false);
    if (allowed) {
        for (int i = 0; i < total; ++i) {
            if (!testPredicate(*allowed, context, x, y + (i + 1) * step, z)) {
                truncateColumn(heights, total, i, prioritizeTip);
                break;
            }
        }
    }
    int cursor = y;
    for (std::size_t li = 0; li < layers.size(); ++li) {
        for (int k = 0; k < heights[li]; ++k) {
            const Block state = layers[li].provider == nullptr ? Block::Air : stateOf(*layers[li].provider, context.registry, context.random);
            if (state != Block::Air) context.world.set(x, cursor, z, state);
            cursor += step;
        }
    }
    return true;
}

// BlockPileFeature: a small cone of blocks over the ground (pumpkins, melons, hay, snow). The game throws 32 tries into a
// 5 x 3 x 5 box and keeps the ones that land on the ground or on the pile.
bool placeBlockPile(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const auto provider = config.find("state_provider");
    if (provider == config.end()) return false;
    bool any = false;
    for (int tryIndex = 0; tryIndex < 32; ++tryIndex) {
        const int ox = context.random.nextInt(5) - context.random.nextInt(5);
        const int oz = context.random.nextInt(5) - context.random.nextInt(5);
        const int oy = context.random.nextInt(3) - context.random.nextInt(3);
        const Block state = stateOf(*provider, context.registry, context.random);
        if (state == Block::Air) continue;
        const Block there = context.world.get(x + ox, y + oy, z + oz);
        if (!replaceable(context.registry, there)) continue;
        // On the ground or on a block of the pile itself.
        if (context.world.get(x + ox, y + oy - 1, z + oz) == Block::Air) continue;
        context.world.set(x + ox, y + oy, z + oz, state);
        any = true;
    }
    return any;
}

// DiskFeature: a flat disc of a block through the ground (sand, clay and gravel under the sea, grass on land).
bool placeDisk(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const int radius = parseIntProvider(config.contains("radius") ? config["radius"] : nlohmann::json(4)).sample(context.random);
    const int halfHeight = intOf(config, "half_height", 0);
    const auto stateProvider = config.find("state_provider");
    if (stateProvider == config.end()) return false;
    // The target: what the disc may replace (dirt, stone, ...).
    std::optional<BlockPredicate> target;
    const auto targetJson = config.find("target");
    if (targetJson != config.end()) {
        target = parsePredicate(*targetJson);
        resolvePredicateStates(*target, context.registry);  // (a list of names becomes blocks here)
    }
    // DiskFeature.place: one column at a time, each from its top down (placeColumn's `for (y = top; y > bottom; --y)`;
    // bottom is the origin's y minus halfHeight minus one). The order is the disc's own rule: the state provider's
    // "the block below is air" test (disk_sand's sandstone) must see the ground, not the sand this disc just put there.
    int replaced = 0;
    for (int dz = -radius; dz <= radius; ++dz) {
        for (int dx = -radius; dx <= radius; ++dx) {
            if (dx * dx + dz * dz > radius * radius) continue;
            for (int dy = halfHeight; dy >= -halfHeight; --dy) {
                const int yy = y + dy;
                if (yy < kMinY || yy >= kMaxY) continue;
                if (target && !testPredicate(*target, context, x + dx, yy, z + dz)) continue;
                const Block state = stateOf(*stateProvider, context.registry, context.random);
                if (state == Block::Air) continue;
                context.world.set(x + dx, yy, z + dz, state);
                ++replaced;
            }
        }
    }
    return replaced > 0;
}

// SpringFeature: a spring in the rock (water or lava). SpringFeature.place counts what is round the cell: `rock_count`
// of the five neighbours (west, east, north, south, below) must be `valid_blocks` and `hole_count` of them air, the cell
// above must be valid rock too, and the cell itself air or rock. A spring in the open (the Nether's lava falls) sets
// requires_block_below false.
bool placeSpring(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const auto stateJson = config.find("state");
    const auto validJson = config.find("valid_blocks");
    if (stateJson == config.end() || validJson == config.end()) return false;
    const Block state = stateOf(*stateJson, context.registry, context.random);
    if (state == Block::Air) return false;
    const bool requiresBlockBelow = config.value("requires_block_below", true);
    const int rockCount = intOf(config, "rock_count", 4);
    const int holeCount = intOf(config, "hole_count", 1);
    if (!inBlockSet(context, *validJson, context.world.get(x, y + 1, z))) return false;
    if (requiresBlockBelow && !inBlockSet(context, *validJson, context.world.get(x, y - 1, z))) return false;
    const Block here = context.world.get(x, y, z);
    if (!isAirBlock(context, here) && !inBlockSet(context, *validJson, here)) return false;
    // The order the game tests them in is west, east, north, south, below; the counts do not depend on it, the random
    // does not enter, but the shape of the test is kept as the class writes it.
    static constexpr int kSides[5][3] = {{-1, 0, 0}, {1, 0, 0}, {0, 0, -1}, {0, 0, 1}, {0, -1, 0}};
    int rock = 0;
    int holes = 0;
    for (const auto& side : kSides) {
        const Block neighbour = context.world.get(x + side[0], y + side[1], z + side[2]);
        if (inBlockSet(context, *validJson, neighbour)) ++rock;
    }
    for (const auto& side : kSides) {
        if (isAirBlock(context, context.world.get(x + side[0], y + side[1], z + side[2]))) ++holes;
    }
    if (rock != rockCount || holes != holeCount) return false;
    context.world.set(x, y, z, state);
    return true;
}

// AbstractHugeMushroomFeature: a stem of `foliage_radius`-ish height and a cap; the cap of a brown mushroom is a flat
// slab, a red one is domed. Drawn as the game draws it (the cap rows by radius, the stem in the middle).
bool placeHugeMushroom(Context& context, const nlohmann::json& config, int x, int y, int z, bool red) {
    const int radius = std::clamp(intOf(config, "foliage_radius", 2), 1, 8);
    const int height = 4 + context.random.nextInt(3) + (radius > 2 ? radius : 0);
    const auto stem = config.find("stem_provider");
    const auto cap = config.find("cap_provider");
    if (stem == config.end() || cap == config.end()) return false;
    const Block stemState = stateOf(*stem, context.registry, context.random);
    const Block capState = stateOf(*cap, context.registry, context.random);
    if (stemState == Block::Air || capState == Block::Air) return false;
    // The ground check (can_place_on): the game refuses a mushroom that has no solid ground under it.
    std::optional<BlockPredicate> canPlaceOn;
    const auto canJson = config.find("can_place_on");
    if (canJson != config.end()) canPlaceOn = parsePredicate(*canJson);
    if (canPlaceOn && !testPredicate(*canPlaceOn, context, x, y - 1, z)) return false;
    for (int i = 0; i < height; ++i) {
        for (int dx = -1; dx <= 1; ++dx) {
            for (int dz = -1; dz <= 1; ++dz) {
                if (dx * dx + dz * dz > 1) continue;
                if (context.registry.isAir(context.world.get(x + dx, y + i, z + dz))) context.world.set(x + dx, y + i, z + dz, stemState);
            }
        }
    }
    const int capBase = y + height;
    if (red) {  // domed: the radius shrinks going up, two rows
        for (int row = -radius; row <= 1; ++row) {
            const int r = radius - std::abs(row);
            for (int dx = -r; dx <= r; ++dx) {
                for (int dz = -r; dz <= r; ++dz) {
                    if (std::abs(dx) == r && std::abs(dz) == r) continue;
                    context.world.set(x + dx, capBase + row, z + dz, capState);
                }
            }
        }
    } else {  // flat: one wide slab and one row above in the middle
        for (int dx = -radius; dx <= radius; ++dx) {
            for (int dz = -radius; dz <= radius; ++dz) {
                context.world.set(x + dx, capBase, z + dz, capState);
            }
        }
        for (int dx = -radius + 1; dx <= radius - 1; ++dx) {
            for (int dz = -radius + 1; dz <= radius - 1; ++dz) context.world.set(x + dx, capBase + 1, z + dz, capState);
        }
    }
    return true;
}

// BlockBlobFeature: the mossy boulders of a forest (a rough ball of the block over the ground).
bool placeBlockBlob(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const auto stateJson = config.find("state");
    if (stateJson == config.end()) return false;
    const Block state = stateOf(*stateJson, context.registry, context.random);
    if (state == Block::Air) return false;
    if (config.contains("can_place_on")) {
        BlockPredicate predicate = parsePredicate(config["can_place_on"]);
        resolvePredicateStates(predicate, context.registry);
        if (!testPredicate(predicate, context, x, y - 1, z)) return false;
    }
    const int radius = 2;
    for (int dy = 0; dy <= radius * 2; ++dy) {
        const int r = dy < radius ? radius - dy : dy - radius;
        for (int dx = -r; dx <= r; ++dx) {
            for (int dz = -r; dz <= r; ++dz) {
                if (dx * dx + dz * dz > r * r + 1) continue;
                if (!replaceable(context.registry, context.world.get(x + dx, y + dy, z + dz))) continue;
                context.world.set(x + dx, y + dy, z + dz, state);
            }
        }
    }
    return true;
}

// SnowAndFreezeFeature (freeze_top_layer): snow on the ground of a cold biome and ice on its water.
bool placeFreezeTopLayer(Context& context, int chunkX, int chunkZ) {
    int placed = 0;
    const Block snow = context.registry.parse("snow[layers=1]").value_or(Block::Air);
    const Block ice = context.registry.parse("ice").value_or(Block::Air);
    if (snow == Block::Air || ice == Block::Air) return false;
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            const int wx = chunkX * 16 + x, wz = chunkZ * 16 + z;
            // Biome.shouldSnow / shouldFreeze: cold enough (the height-adjusted temperature of the game's Biome).
            const int surface = context.world.height(FeatureWorld::MotionBlocking, wx, wz) - 1;
            if (surface < kMinY || surface + 1 >= kMaxY) continue;
            const worldgen::BiomeId biome = context.world.biomeAt(wx, surface, wz);
            if (biome >= context.generator.biomes().size()) continue;
            const worldgen::BiomeInfo& info = context.generator.biomes().info(biome);
            float temperature = info.temperature;
            if (surface > kSeaLevel + 17) temperature -= (static_cast<float>(surface) - (kSeaLevel + 17)) * 0.00125f;
            if (temperature >= 0.15f) continue;
            const Block top = context.world.get(wx, surface, wz);
            const StateInfo& topInfo = context.registry.state(top);
            if (topInfo.has(kStateWater)) {
                if (ice != Block::Air) context.world.set(wx, surface, wz, ice);
                ++placed;
            } else if (!topInfo.has(kStateAir) && context.registry.isAir(context.world.get(wx, surface + 1, wz))) {
                context.world.set(wx, surface + 1, wz, snow);
                ++placed;
            }
        }
    }
    return placed > 0;
}

// RootSystemFeature (the mangrove's roots): a mat of root blocks over the mud round the trunk.
bool placeRootSystem(Context& context, const nlohmann::json& config, int x, int y, int z) {
    (void)y;
    const auto rootProvider = config.find("root_provider");
    if (rootProvider == config.end()) return false;
    const Block root = stateOf(*rootProvider, context.registry, context.random);
    if (root == Block::Air) return false;
    const int radius = 4;
    int placed = 0;
    for (int dz = -radius; dz <= radius; ++dz) {
        for (int dx = -radius; dx <= radius; ++dx) {
            if (dx * dx + dz * dz > radius * radius) continue;
            const int surface = context.world.height(FeatureWorld::MotionBlocking, x + dx, z + dz) - 1;
            if (surface < kMinY || surface + 1 >= kMaxY) continue;
            if (!context.registry.isAir(context.world.get(x + dx, surface + 1, z + dz))) continue;
            if (!context.registry.state(context.world.get(x + dx, surface, z + dz)).has(kStateFullCollision)) continue;
            context.world.set(x + dx, surface + 1, z + dz, root);
            ++placed;
        }
    }
    return placed > 0;
}

// BambooFeature: a stalk of bamboo, 1 to 16 tall, on the ground of a bamboo jungle.
bool placeBamboo(Context& context, int x, int y, int z) {
    const Block bamboo = context.registry.parse("bamboo").value_or(Block::Air);
    if (bamboo == Block::Air) return false;
    if (!replaceable(context.registry, context.world.get(x, y, z))) return false;
    const int height = 1 + context.random.nextInt(16);
    for (int i = 0; i < height; ++i) {
        if (!replaceable(context.registry, context.world.get(x, y + i, z))) break;
        context.world.set(x, y + i, z, bamboo);
    }
    return true;
}

}  // namespace features
}  // namespace falcon
