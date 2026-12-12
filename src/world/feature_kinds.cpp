#include "features_internal.hpp"

#include "falcon/world/block_support.hpp"
#include "falcon/world/block_tags.hpp"
#include "falcon/world/nether_decoration.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace falcon {
namespace features {
namespace {

constexpr int kSeaLevel = 63;

int intOf(const nlohmann::json& j, const char* key, int fallback) {
    const auto it = j.find(key);
    return it == j.end() || !it->is_number() ? fallback : it->get<int>();
}

bool replaceable(const BlockRegistry& registry, Block block) {
    const StateInfo& info = registry.state(block);
    return info.has(kStateAir) || info.has(kStateReplaceable) || info.has(kStateLiquid);
}

// BlockState.is(Block): the same block type, any state.
bool sameBlock(const BlockRegistry& registry, Block a, Block b) {
    return registry.state(a).block == registry.state(b).block;
}

bool isAirBlock(Context& context, Block block) { return context.registry.isAir(block); }

// LevelAccessor.isWaterAt: the position's fluid is water (a water source or a waterlogged block, not lava).
bool isWaterAt(Context& context, Block block) { return context.registry.state(block).has(kStateWater); }

bool isLavaBlock(Context& context, Block block) { return context.registry.state(block).has(kStateLava); }

// A block out of the game's data by name ("minecraft:stone"); air when the name is unknown.
Block blockNamed(Context& context, std::string_view name) {
    const auto block = context.registry.parse(name);
    return block ? *block : Block::Air;
}

// A BlockState's face toward `direction` is sturdy (`isFaceSturdy`). The port has no per-face collision boxes, so this
// is a full collision cube for every face, the same reading the has_sturdy_face predicate makes elsewhere in this file.
bool sturdyFace(Context& context, Block block, int direction) {
    (void)direction;
    return context.registry.state(block).has(kStateFullCollision);
}

// BlockState.is(HolderSet<Block>): "#minecraft:tag", "minecraft:block", or a list of those.
bool inBlockSetEntry(Context& context, const nlohmann::json& set, Block block) {
    const auto index = static_cast<std::size_t>(context.registry.state(block).block);
    if (set.is_string()) {
        const std::string name = set.get<std::string>();
        if (!name.empty() && name[0] == '#') return context.tags.contains(name, index);
        const auto other = context.registry.parse(name);
        return other && sameBlock(context.registry, *other, block);
    }
    if (set.is_array()) {
        for (const auto& entry : set) {
            if (inBlockSetEntry(context, entry, block)) return true;
        }
    }
    return false;
}

bool inBlockSet(Context& context, const nlohmann::json& set, Block block) { return inBlockSetEntry(context, set, block); }

// Direction.getRandom: Direction.values()[random.nextInt(6)] -- DOWN, UP, NORTH, SOUTH, WEST, EAST.
constexpr int kDirectionOrder[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
int randomDirection(DecorationRandom& random) { return random.nextInt(6); }

constexpr int kHorizontalDirs[4][3] = {{0, 0, -1}, {1, 0, 0}, {0, 0, 1}, {-1, 0, 0}};  // North, East, South, West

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
    // A waterlogged block in water is waterlogged.
    const StateInfo& info = context.registry.state(context.world.get(x, y, z));
    Block placed = state;
    if (context.registry.get(state, "waterlogged") == "false" && info.has(kStateWater)) placed = context.registry.with(state, "waterlogged", "true");
    context.world.set(x, y, z, placed);
    return true;
}

// BlockColumnFeature: layers of blocks going up (or down), each layer as tall as its provider says. For the data's
// columns (cactus, sugar cane, kelp) each layer is one provider, so this is the game's column block for block.
bool placeBlockColumn(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const auto layersJson = config.find("layers");
    if (layersJson == config.end() || !layersJson->is_array() || layersJson->empty()) return false;
    struct Layer {
        int height = 0;
        Block state = Block::Air;
    };
    std::vector<Layer> layers;
    int total = 0;
    for (const auto& layerJson : *layersJson) {
        Layer layer;
        const auto height = layerJson.find("height");
        if (height != layerJson.end()) layer.height = parseIntProvider(*height).sample(context.random);
        const auto provider = layerJson.find("provider");
        if (provider != layerJson.end()) layer.state = stateOf(*provider, context.registry, context.random);
        total += layer.height;
        layers.push_back(layer);
    }
    if (total <= 0) return false;
    const bool down = config.value("direction", std::string("up")) == "down";
    const int step = down ? -1 : 1;
    // The allowed placement predicate (a block column may only grow through what it names: water, air, ...).
    std::optional<BlockPredicate> allowed;
    const auto allowedJson = config.find("allowed_placement");
    if (allowedJson != config.end()) allowed = parsePredicate(*allowedJson);
    const bool prioritizeTip = config.value("prioritize_tip", false);
    int placed = 0;
    for (int i = 0; i < total; ++i) {
        const int yy = y + i * step;
        if (yy < kMinY || yy >= kMaxY) break;
        if (allowed && !testPredicate(*allowed, context, x, yy, z)) break;
        // Pick a layer: the tip first when the column is a kelp (prioritize_tip) or the lowest one still standing.
        const Layer& layer = layers[(prioritizeTip && i == total - 1) ? layers.size() - 1 : 0];
        if (layer.state == Block::Air) continue;
        context.world.set(x, yy, z, layer.state);
        ++placed;
    }
    return placed > 0;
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
    if (targetJson != config.end()) target = parsePredicate(*targetJson);
    int replaced = 0;
    for (int dz = -radius; dz <= radius; ++dz) {
        for (int dx = -radius; dx <= radius; ++dx) {
            if (dx * dx + dz * dz > radius * radius) continue;
            for (int dy = -halfHeight; dy <= halfHeight; ++dy) {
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

// SpringFeature: a spring in the rock (water or lava), kept if the block above is air and the walls are solid.
bool placeSpring(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const auto stateJson = config.find("state");
    if (stateJson == config.end()) return false;
    const Block state = stateOf(*stateJson, context.registry, context.random);
    if (state == Block::Air) return false;
    const auto above = context.world.get(x, y + 1, z);
    const auto here = context.world.get(x, y, z);
    // The game: the spring needs rock all round (all four sides and below solid) and air (or the same fluid) above.
    static constexpr int kSides[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 0, 1}, {0, 0, -1}, {0, -1, 0}, {0, 1, 0}};
    for (const auto& side : kSides) {
        const Block neighbour = context.world.get(x + side[0], y + side[1], z + side[2]);
        const StateInfo& info = context.registry.state(neighbour);
        if (side[1] == 1) {
            if (!info.has(kStateAir)) return false;
        } else if (!info.has(kStateFullCollision)) {
            return false;
        }
    }
    (void)above;
    (void)here;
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

// ---------------------------------------------------------------------------------------------------------------
// Ores (AbstractOreFeature / OreFeature / ScatteredOreFeature, 26.3)
//
// A vein's blocks are the blocks its `targets` rule tests accept (stone and deepslate, each with its own height band),
// so the ore a seed has is this loop's drawn angle, line and blob radii and nothing else. Every draw below is the
// game's, in the game's order: a drop of one of them and every later ore of the chunk moves.

// Mth.sin / Mth.cos: the game's 65536-entry sine table (SIN[i] = (float)Math.sin(i / 10430.378350470453)), not libm.
// OreFeature.doPlace reads it for each blob's radius, so a libm sine would place a slightly different vein.
const float* sinTable() {
    static const std::array<float, 65536> table = [] {
        std::array<float, 65536> values{};
        for (std::size_t i = 0; i < values.size(); ++i) values[i] = static_cast<float>(std::sin(static_cast<double>(i) / 10430.378350470453));
        return values;
    }();
    return table.data();
}
float mthSinF(double angle) {
    return sinTable()[static_cast<std::uint32_t>(static_cast<std::int64_t>(angle * 10430.378350470453)) & 65535u];
}
// Mth.ceil(float) / Mth.floor(float)
int mthCeilF(float value) { return worldgen::javaD2I(std::ceil(static_cast<double>(value))); }
int mthFloorF(float value) { return worldgen::javaD2I(std::floor(static_cast<double>(value))); }
// Mth.lerp(double, double, double)
double lerpD(double t, double a, double b) { return a + t * (b - a); }

struct OreTarget {
    BlockPredicate target;
    Block state = Block::Air;
};

// The `targets` of an ore feature: which block each state may replace.
std::vector<OreTarget> oreTargets(Context& context, const nlohmann::json& config) {
    std::vector<OreTarget> out;
    const auto targets = config.find("targets");
    if (targets == config.end() || !targets->is_array()) return out;
    for (const auto& entry : *targets) {
        if (!entry.is_object()) continue;
        OreTarget target;
        const auto rule = entry.find("target");
        if (rule != entry.end()) target.target = parsePredicate(*rule);
        resolvePredicateStates(target.target, context.registry);
        const auto state = entry.find("state");
        if (state != entry.end()) target.state = stateOf(*state, context.registry, context.random);
        if (target.state != Block::Air && target.target.kind != BlockPredicate::Kind::Unsupported) out.push_back(target);
    }
    return out;
}

// A block next to the vein: a chunk outside this one reads as rock, not as air (the game sees its neighbour chunk;
// this port has one chunk at a time, and reading the seam as rock is the choice that leaves an ore at the border
// rather than throwing it away as air-exposed).
bool neighbourIsAir(Context& context, int x, int y, int z) {
    if (y < context.bounds.minY || y >= context.bounds.minY + context.bounds.height) return false;  // (the edge of the world)
    if (!context.world.inside(x, z)) return false;
    return context.registry.isAir(context.world.get(x, y, z));
}

// AbstractOreFeature.canPlaceOre: the target rule accepts the block, and the vein's discard_chance_on_air_exposure roll
// did not throw it away for touching air. The roll is drawn before the air test, as the game draws it.
bool oreCanPlace(Context& context, const OreTarget& target, int x, int y, int z, float discardChance) {
    if (!testPredicate(target.target, context, x, y, z)) return false;
    // AbstractOreFeature.shouldSkipAirCheck: a chance outside (0,1) skips the check without a draw.
    bool skipAirCheck = true;
    if (discardChance > 0.0f && discardChance < 1.0f) skipAirCheck = context.random.nextFloat() >= discardChance;
    if (skipAirCheck) return true;
    static constexpr int kOffsets[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
    for (const auto& offset : kOffsets) {
        if (neighbourIsAir(context, x + offset[0], y + offset[1], z + offset[2])) return false;
    }
    return true;
}

// OreFeature.doPlace: the vein's line from (x1, y1, z1) to (x2, y2, z2), one blob per step, each blob a ball of the
// radius the sine gives; a blob swallowed by a bigger neighbour is dropped, and the rest fill the rock their targets
// accept.
bool oreDoPlace(Context& context, const std::vector<OreTarget>& targets, int size, float discardChance, double x1, double x2, double y1, double y2,
                double z1, double z2, int minX, int minY, int minZ, int width, int height) {
    std::vector<bool> visited(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * static_cast<std::size_t>(width), false);
    std::vector<double> nodes(static_cast<std::size_t>(size) * 4, 0.0);  // x, y, z, radius
    for (int i = 0; i < size; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(size);
        const double radius = (static_cast<double>(mthSinF(static_cast<double>(3.1415927f * t)) + 1.0f) *
                                   (context.random.nextDouble() * static_cast<double>(size) / 16.0) +
                               1.0) /
                              2.0;
        nodes[static_cast<std::size_t>(i) * 4 + 0] = lerpD(static_cast<double>(t), x1, x2);
        nodes[static_cast<std::size_t>(i) * 4 + 1] = lerpD(static_cast<double>(t), y1, y2);
        nodes[static_cast<std::size_t>(i) * 4 + 2] = lerpD(static_cast<double>(t), z1, z2);
        nodes[static_cast<std::size_t>(i) * 4 + 3] = radius;
    }
    // OreFeature.doPlace, the pass that drops the small blobs swallowed by a bigger one.
    for (int i = 0; i < size - 1; ++i) {
        if (nodes[static_cast<std::size_t>(i) * 4 + 3] <= 0.0) continue;
        for (int j = i + 1; j < size; ++j) {
            if (nodes[static_cast<std::size_t>(j) * 4 + 3] <= 0.0) continue;
            const double dx = nodes[static_cast<std::size_t>(i) * 4 + 0] - nodes[static_cast<std::size_t>(j) * 4 + 0];
            const double dy = nodes[static_cast<std::size_t>(i) * 4 + 1] - nodes[static_cast<std::size_t>(j) * 4 + 1];
            const double dz = nodes[static_cast<std::size_t>(i) * 4 + 2] - nodes[static_cast<std::size_t>(j) * 4 + 2];
            const double dr = nodes[static_cast<std::size_t>(i) * 4 + 3] - nodes[static_cast<std::size_t>(j) * 4 + 3];
            if (dr * dr > dx * dx + dy * dy + dz * dz) {
                if (dr > 0.0) nodes[static_cast<std::size_t>(j) * 4 + 3] = -1.0;
                else nodes[static_cast<std::size_t>(i) * 4 + 3] = -1.0;
            }
        }
    }
    int placed = 0;
    for (int i = 0; i < size; ++i) {
        const double radius = nodes[static_cast<std::size_t>(i) * 4 + 3];
        if (radius < 0.0) continue;
        const double cx = nodes[static_cast<std::size_t>(i) * 4 + 0];
        const double cy = nodes[static_cast<std::size_t>(i) * 4 + 1];
        const double cz = nodes[static_cast<std::size_t>(i) * 4 + 2];
        const int fromX = std::max(worldgen::javaFloor(cx - radius), minX);
        const int fromY = std::max(worldgen::javaFloor(cy - radius), minY);
        const int fromZ = std::max(worldgen::javaFloor(cz - radius), minZ);
        const int toX = std::max(worldgen::javaFloor(cx + radius), fromX);
        const int toY = std::max(worldgen::javaFloor(cy + radius), fromY);
        const int toZ = std::max(worldgen::javaFloor(cz + radius), fromZ);
        for (int bx = fromX; bx <= toX; ++bx) {
            const double dx = (static_cast<double>(bx) + 0.5 - cx) / radius;
            if (dx * dx >= 1.0) continue;
            for (int by = fromY; by <= toY; ++by) {
                const double dy = (static_cast<double>(by) + 0.5 - cy) / radius;
                if (dx * dx + dy * dy >= 1.0) continue;
                for (int bz = fromZ; bz <= toZ; ++bz) {
                    const double dz = (static_cast<double>(bz) + 0.5 - cz) / radius;
                    if (dx * dx + dy * dy + dz * dz >= 1.0) continue;
                    if (by < context.bounds.minY || by >= context.bounds.minY + context.bounds.height) continue;
                    // (a cell of the neighbouring chunk: dropped on write -- that chunk makes its own side of the seam --
                    // and it reads as air here, so no target rule accepts it and no draw is owed to it)
                    if (!context.world.inside(bx, bz)) continue;
                    const std::size_t index = static_cast<std::size_t>(bx - minX) * static_cast<std::size_t>(width) +
                                              static_cast<std::size_t>(by - minY) +
                                              static_cast<std::size_t>(bz - minZ) * static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
                    if (index >= visited.size() || visited[index]) continue;
                    visited[index] = true;
                    for (const OreTarget& target : targets) {
                        // (canPlaceOre reads the *current* block, which an earlier blob of this vein may have set)
                        if (oreCanPlace(context, target, bx, by, bz, discardChance)) {
                            context.world.set(bx, by, bz, target.state);
                            ++placed;
                            break;
                        }
                    }
                }
            }
        }
    }
    return placed > 0;
}

// OreFeature.place
bool placeOre(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const int size = intOf(config, "size", 0);
    const float discardChance = static_cast<float>(config.value("discard_chance_on_air_exposure", 0.0));
    if (size <= 0) return false;
    const std::vector<OreTarget> targets = oreTargets(context, config);
    if (targets.empty()) return false;
    const float angle = context.random.nextFloat() * 3.1415927f;
    const float spread = static_cast<float>(size) / 8.0f;
    const int i = mthCeilF((static_cast<float>(size) / 16.0f * 2.0f + 1.0f) / 2.0f);
    const double x1 = static_cast<double>(x) + std::sin(static_cast<double>(angle)) * static_cast<double>(spread);
    const double x2 = static_cast<double>(x) - std::sin(static_cast<double>(angle)) * static_cast<double>(spread);
    const double z1 = static_cast<double>(z) + std::cos(static_cast<double>(angle)) * static_cast<double>(spread);
    const double z2 = static_cast<double>(z) - std::cos(static_cast<double>(angle)) * static_cast<double>(spread);
    const double y1 = static_cast<double>(y + context.random.nextInt(3) - 2);
    const double y2 = static_cast<double>(y + context.random.nextInt(3) - 2);
    const int minX = x - mthCeilF(spread) - i;
    const int minY = y - 2 - i;
    const int minZ = z - mthCeilF(spread) - i;
    const int width = 2 * (mthCeilF(spread) + i);
    const int height = 2 * (2 + i);
    for (int bx = minX; bx <= minX + width; ++bx) {
        for (int bz = minZ; bz <= minZ + width; ++bz) {
            // OreFeature.place skips a vein whose bottom is above the column's ocean floor (nothing to replace up there).
            // A column outside this chunk has no heightmap here (the game reads its neighbour chunk's), and asking the
            // generator for one is a whole column's worth of work per ore of every neighbour chunk; the check is taken as
            // passed there instead, which costs a vein that lies entirely over the terrain and changes no block.
            if (!context.world.inside(bx, bz) || minY <= context.world.height(FeatureWorld::OceanFloor, bx, bz)) {
                return oreDoPlace(context, targets, size, discardChance, x1, x2, y1, y2, z1, z2, minX, minY, minZ, width, height);
            }
        }
    }
    return false;
}

// ScatteredOreFeature.place (the ancient debris): a handful of single blocks scattered round the origin, each one
// allowed to be a little further out than the last.
bool placeScatteredOre(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const int size = intOf(config, "size", 0);
    const float discardChance = static_cast<float>(config.value("discard_chance_on_air_exposure", 0.0));
    if (size <= 0) return false;
    const std::vector<OreTarget> targets = oreTargets(context, config);
    if (targets.empty()) return false;
    const int count = context.random.nextInt(size + 1);
    for (int i = 0; i < count; ++i) {
        const int range = std::min(i, 7);
        // ScatteredOreFeature.getRandomPlacementInOneAxisRelativeToOrigin: Math.round((nextFloat - nextFloat) * range),
        // two draws each, x then y then z.
        const auto offset = [&context, range]() {
            const float value = (context.random.nextFloat() - context.random.nextFloat()) * static_cast<float>(range);
            return mthFloorF(value + 0.5f);  // Math.round(float)
        };
        const int px = x + offset(), py = y + offset(), pz = z + offset();
        for (const OreTarget& target : targets) {
            if (oreCanPlace(context, target, px, py, pz, discardChance)) {
                context.world.set(px, py, pz, target.state);
                break;
            }
        }
    }
    return true;
}

// MultifaceGrowthFeature (glow lichen, 26.3): a face of a block that can hold it, found by looking at the four walls,
// the floor and the ceiling round the position. The six directions are Direction's own order (DOWN, UP, NORTH, SOUTH,
// WEST, EAST) and the block's properties carry their names.
struct GrowthFace {
    int dx, dy, dz;
    const char* property;
};
constexpr GrowthFace kGrowthFaces[6] = {{0, -1, 0, "down"}, {0, 1, 0, "up"}, {0, 0, -1, "north"}, {0, 0, 1, "south"}, {-1, 0, 0, "west"}, {1, 0, 0, "east"}};

// Util.shuffle: Fisher-Yates from the end down, one nextInt per step (the draws are the game's).
void shuffleDirections(std::vector<int>& dirs, DecorationRandom& random) {
    for (std::size_t i = dirs.size(); i > 1; --i) {
        const std::size_t j = static_cast<std::size_t>(random.nextInt(static_cast<std::int32_t>(i)));
        std::swap(dirs[i - 1], dirs[j]);
    }
}

bool isAirOrWater(Context& context, Block block) {
    const StateInfo& info = context.registry.state(block);
    return info.has(kStateAir) || info.has(kStateWater);
}

// MultifaceGrowthFeature.placeGrowthIfPossible: the first direction whose neighbour is one of `can_be_placed_on` takes
// the growth, with its face toward that neighbour set.
bool placeGrowthIfPossible(Context& context, Block growth, const std::vector<std::string>& canBePlacedOn, int x, int y, int z,
                           const std::vector<int>& dirs) {
    const std::string& growthName = context.registry.type(growth).name;
    for (const int dir : dirs) {
        const GrowthFace& face = kGrowthFaces[dir];
        const int sx = x + face.dx, sy = y + face.dy, sz = z + face.dz;
        const Block support = context.world.get(sx, sy, sz);
        bool allowed = false;
        for (const std::string& name : canBePlacedOn) allowed = allowed || context.registry.type(support).name == name;
        if (!allowed) continue;
        const Block here = context.world.get(x, y, z);
        Block state = growth;
        if (context.registry.type(here).name == growthName) {
            state = here;  // (an existing patch keeps its faces)
        } else if (context.registry.state(here).has(kStateWater)) {
            state = context.registry.with(growth, "waterlogged", "true");
        }
        // MultifaceBlock.isValidStateForPlacement: the neighbour must have a full face toward this position. This port
        // reads that as a full collision cube (a slab or stairs would answer differently for some faces).
        if (!context.registry.state(support).has(kStateFullCollision)) return false;
        context.world.set(x, y, z, context.registry.with(state, face.property, "true"));
        // MultifaceGrowthFeature then spreads a patch from the new growth with chance_of_spreading (0.5): that spread
        // (MultifaceSpreader: its own direction shuffles and its own placements) is not ported yet, so a glow lichen is
        // one block here where the game grows a patch. The roll is still drawn so this feature's later draws are close.
        (void)context.random.nextFloat();
        return true;
    }
    return false;
}

bool placeMultifaceGrowth(Context& context, const nlohmann::json& config, int x, int y, int z) {
    if (!isAirOrWater(context, context.world.get(x, y, z))) return false;
    const std::string blockName = config.value("block", std::string());
    const Block growth = blockName.empty() ? Block::Air : context.registry.parse(blockName).value_or(Block::Air);
    if (growth == Block::Air) return false;
    std::vector<std::string> canBePlacedOn;
    if (const auto list = config.find("can_be_placed_on"); list != config.end() && list->is_array()) {
        for (const auto& entry : *list) {
            if (entry.is_string()) {
                std::string name = entry.get<std::string>();
                if (name.rfind("minecraft:", 0) == 0) name.erase(0, 10);
                canBePlacedOn.push_back(name);
            }
        }
    }
    if (canBePlacedOn.empty()) return false;
    const int searchRange = std::clamp(intOf(config, "search_range", 10), 1, 64);
    // MultifaceGrowthFeature.validDirections: the ceiling, then the floor, then the four walls in the plane's order.
    std::vector<int> dirs;
    if (config.value("can_place_on_ceiling", true)) dirs.push_back(1);
    if (config.value("can_place_on_floor", true)) dirs.push_back(0);
    if (config.value("can_place_on_wall", true)) {
        dirs.push_back(2);
        dirs.push_back(5);
        dirs.push_back(3);
        dirs.push_back(4);
    }
    if (dirs.empty()) return false;
    shuffleDirections(dirs, context.random);
    if (placeGrowthIfPossible(context, growth, canBePlacedOn, x, y, z, dirs)) return true;
    const std::string& growthName = context.registry.type(growth).name;
    for (const int dir : dirs) {
        const GrowthFace& face = kGrowthFaces[dir];
        // getShuffledDirectionsExcept(random, direction.getOpposite()): (DOWN/UP, NORTH/SOUTH, WEST/EAST differ in the
        // low bit, so the opposite is the neighbour in this table).
        std::vector<int> except;
        for (const int other : dirs) {
            if (other != (dir ^ 1)) except.push_back(other);
        }
        shuffleDirections(except, context.random);
        for (int step = 0; step < searchRange; ++step) {
            // (the game sets the position from the origin on every step rather than walking on; copied as it is)
            const int px = x + face.dx, py = y + face.dy, pz = z + face.dz;
            const Block there = context.world.get(px, py, pz);
            if (!isAirOrWater(context, there) && context.registry.type(there).name != growthName) break;
            if (placeGrowthIfPossible(context, growth, canBePlacedOn, px, py, pz, except)) return true;
        }
    }
    return false;
}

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

// ---------------------------------------------------------------------------------------------------------------
// VegetationPatchFeature / WaterloggedVegetationPatchFeature: a disc of ground (moss, pale moss, clay) laid over a cave
// floor or ceiling, with vegetation grown on it. The ground pass walks a disc, finds the surface column by column and
// replaces its first `depth` replaceable blocks; the vegetation pass walks the positions it changed and lets the
// vegetation feature place there.
//
// A Java HashSet<BlockPos> orders its positions by BlockPos.hashCode and bucket; the order is the order the vegetation
// draws its blocks in, so it is emulated here rather than left to insertion order.
class PositionSet {
public:
    void add(int x, int y, int z) {
        if (size_ + 1 > static_cast<std::size_t>(threshold_)) resize();
        const int hash = (y + z * 31) * 31 + x;  // Vec3i.hashCode
        const std::uint32_t spread = static_cast<std::uint32_t>(hash) ^ (static_cast<std::uint32_t>(hash) >> 16);
        table_[spread & static_cast<std::uint32_t>(capacity_ - 1)].push_back({x, y, z});
        ++size_;
    }
    [[nodiscard]] std::vector<std::array<int, 3>> order() const {
        std::vector<std::array<int, 3>> out;
        out.reserve(size_);
        for (const auto& bucket : table_) {
            for (const auto& p : bucket) out.push_back(p);
        }
        return out;
    }
    [[nodiscard]] bool empty() const { return size_ == 0; }

private:
    void resize() {
        const int old = capacity_;
        std::vector<std::vector<std::array<int, 3>>> previous = std::move(table_);
        capacity_ = old * 2;
        threshold_ = capacity_ - capacity_ / 4;
        table_.assign(static_cast<std::size_t>(capacity_), {});
        for (const auto& bucket : previous) {
            for (const auto& p : bucket) {
                const int hash = (p[1] + p[2] * 31) * 31 + p[0];
                const std::uint32_t spread = static_cast<std::uint32_t>(hash) ^ (static_cast<std::uint32_t>(hash) >> 16);
                table_[spread & static_cast<std::uint32_t>(capacity_ - 1)].push_back(p);
            }
        }
    }
    int capacity_ = 16;
    std::size_t size_ = 0;
    int threshold_ = 12;
    std::vector<std::vector<std::array<int, 3>>> table_{std::vector<std::vector<std::array<int, 3>>>(16)};
};

// VegetationPatchFeature.placeGround: `depth` ground blocks from `y` into the rock, stopping at a block the patch may
// not replace (true unless it was the very first one).
bool vegetationPlaceGround(Context& context, const nlohmann::json& groundState, const nlohmann::json& replaceableSet, int x, int y, int z, int depth,
                           bool down) {
    const int step = down ? -1 : 1;
    for (int i = 0; i < depth; ++i) {
        const Block ground = stateOf(groundState, context.registry, context.random);
        const Block existing = context.world.get(x, y, z);
        if (sameBlock(context.registry, ground, existing)) continue;  // (no move: the game keeps sampling the same cell)
        if (!inBlockSet(context, replaceableSet, existing)) return i != 0;
        context.world.set(x, y, z, ground);
        y += step;
    }
    return true;
}

// VegetationPatchFeature.placeGroundPatch: the disc and the positions whose ground it changed.
PositionSet vegetationGroundPatch(Context& context, const nlohmann::json& config, int x, int y, int z, int radiusX, int radiusZ) {
    PositionSet changed;
    const bool down = config.value("surface", std::string("floor")) != "ceiling";  // CaveSurface: floor = DOWN, ceiling = UP
    const int step = down ? -1 : 1;
    const int search = step;         // surface.getDirection()
    const int back = -step;          // its opposite
    const int verticalRange = std::max(1, config.value("vertical_range", 5));
    const float extraEdgeColumnChance = config.value("extra_edge_column_chance", 0.0f);
    const float extraBottomBlockChance = config.value("extra_bottom_block_chance", 0.0f);
    const IntProvider depth = parseIntProvider(config.contains("depth") ? config["depth"] : nlohmann::json(1));
    const auto groundState = config.find("ground_state");
    const auto replaceableSet = config.find("replaceable");
    if (groundState == config.end() || replaceableSet == config.end()) return changed;
    for (int dx = -radiusX; dx <= radiusX; ++dx) {
        const bool edgeX = dx == -radiusX || dx == radiusX;
        for (int dz = -radiusZ; dz <= radiusZ; ++dz) {
            const bool edgeZ = dz == -radiusZ || dz == radiusZ;
            const bool corner = edgeX && edgeZ;
            const bool edge = edgeX || edgeZ;
            if (corner) continue;
            if (edge && !(context.random.nextFloat() <= extraEdgeColumnChance)) continue;
            int yy = y;
            int steps = 0;
            // Through the open cave to the surface, then back through the rock to its face (the game's two scans).
            while (isAirBlock(context, context.world.get(x + dx, yy, z + dz)) && steps < verticalRange) {
                yy += search;
                ++steps;
            }
            steps = 0;
            while (!isAirBlock(context, context.world.get(x + dx, yy, z + dz)) && steps < verticalRange) {
                yy += back;
                ++steps;
            }
            const int faceY = yy + search;  // the block of the surface itself
            const Block face = context.world.get(x + dx, faceY, z + dz);
            if (!isAirBlock(context, context.world.get(x + dx, yy, z + dz))) continue;
            if (!sturdyFace(context, face, 0)) continue;
            int count = depth.sample(context.random);
            if (extraBottomBlockChance > 0.0f && context.random.nextFloat() < extraBottomBlockChance) ++count;
            const std::array<int, 3> pos{x + dx, faceY, z + dz};
            if (vegetationPlaceGround(context, *groundState, *replaceableSet, pos[0], pos[1], pos[2], count, down)) changed.add(pos[0], pos[1], pos[2]);
        }
    }
    return changed;
}

bool vegetationPatch(Context& context, const nlohmann::json& config, int x, int y, int z, bool waterlogged) {
    const auto radiusJson = config.find("xz_radius");
    if (radiusJson == config.end()) return false;
    const IntProvider radius = parseIntProvider(*radiusJson);
    const int radiusX = radius.sample(context.random) + 1;
    const int radiusZ = radius.sample(context.random) + 1;
    PositionSet changed = vegetationGroundPatch(context, config, x, y, z, radiusX, radiusZ);
    const bool down = config.value("surface", std::string("floor")) != "ceiling";
    if (waterlogged) {
        // WaterloggedVegetationPatchFeature.placeGroundPatch: the positions not exposed to a cave get water.
        std::vector<std::array<int, 3>> buried;
        for (const auto& p : changed.order()) {
            bool exposed = false;
            for (const int dir : {2, 1, 3, 4, -1}) {  // NORTH, EAST, SOUTH, WEST, DOWN
                const int nx = p[0] + (dir == 1 ? 1 : dir == 4 ? -1 : 0);
                const int ny = p[1] + (dir == -1 ? -1 : 0);
                const int nz = p[2] + (dir == 2 ? -1 : dir == 3 ? 1 : 0);
                if (!sturdyFace(context, context.world.get(nx, ny, nz), 0)) {
                    exposed = true;
                    break;
                }
            }
            if (!exposed) buried.push_back(p);
        }
        PositionSet water;
        for (const auto& p : buried) water.add(p[0], p[1], p[2]);
        const Block waterBlock = blockNamed(context, "minecraft:water");
        for (const auto& p : water.order()) context.world.set(p[0], p[1], p[2], waterBlock);
        changed = water;
    }
    // distributeVegetation: a vegetation roll per changed position, then the vegetation feature one block off the ground.
    // (waterlogged: the game calls the base placement from pos.below() and floods `pos`, which is how the dripleaf of a
    // clay pool ends up in the block the pool was cut into.)
    const auto vegetation = config.find("vegetation_feature");
    const float vegetationChance = config.value("vegetation_chance", 0.0f);
    for (const auto& p : changed.order()) {
        if (!(vegetationChance > 0.0f && context.random.nextFloat() < vegetationChance)) continue;
        const int growY = p[1] + (down ? 1 : -1) - (waterlogged ? 1 : 0);
        if (vegetation == config.end()) continue;
        if (placeInline(context, *vegetation, p[0], growY, p[2]) && waterlogged) {
            const Block here = context.world.get(p[0], p[1], p[2]);
            if (context.registry.get(here, "waterlogged") == "false") {
                context.world.set(p[0], p[1], p[2], context.registry.with(here, "waterlogged", "true"));
            }
        }
    }
    return !changed.empty();
}

// ---------------------------------------------------------------------------------------------------------------
// ChorusPlantFeature / ChorusFlowerBlock: a chorus plant of randomly branching arms, and the dead flower at the tip.
bool chorusNeighboursEmpty(Context& context, const std::array<int, 3>& pos, int except) {
    for (int i = 0; i < 4; ++i) {
        if (i == except) continue;
        if (!isAirBlock(context, context.world.get(pos[0] + kHorizontalDirs[i][0], pos[1], pos[2] + kHorizontalDirs[i][2]))) return false;
    }
    return true;
}

Block chorusPlantWithConnections(Context& context, int x, int y, int z, Block state) {
    const Block plant = state;
    const auto isPlant = [&](Block b) { return sameBlock(context.registry, b, plant) || sameBlock(context.registry, b, blockNamed(context, "minecraft:chorus_flower")); };
    Block out = state;
    const Block below = context.world.get(x, y - 1, z);
    const Block above = context.world.get(x, y + 1, z);
    const bool belowHolds = isPlant(below) || context.tags.contains("minecraft:supports_chorus_plant", context.registry.state(below).block);
    out = context.registry.with(out, "down", belowHolds ? "true" : "false");
    out = context.registry.with(out, "up", isPlant(above) ? "true" : "false");
    out = context.registry.with(out, "north", isPlant(context.world.get(x, y, z - 1)) ? "true" : "false");
    out = context.registry.with(out, "east", isPlant(context.world.get(x + 1, y, z)) ? "true" : "false");
    out = context.registry.with(out, "south", isPlant(context.world.get(x, y, z + 1)) ? "true" : "false");
    out = context.registry.with(out, "west", isPlant(context.world.get(x - 1, y, z)) ? "true" : "false");
    return out;
}

void chorusGrow(Context& context, int x, int y, int z, int originX, int originZ, int maxDistance, int depth) {
    const Block plant = blockNamed(context, "minecraft:chorus_plant");
    const Block flower = blockNamed(context, "minecraft:chorus_flower");
    if (plant == Block::Air) return;
    int branches = context.random.nextInt(4) + 1;
    if (depth == 0) ++branches;
    for (int i = 0; i < branches; ++i) {
        const int top = y + i + 1;
        if (!chorusNeighboursEmpty(context, {x, top, z}, -1)) return;
        context.world.set(x, top, z, chorusPlantWithConnections(context, x, top, z, plant));
        context.world.set(x, top - 1, z, chorusPlantWithConnections(context, x, top - 1, z, plant));
    }
    bool grew = false;
    if (depth < 4) {
        int arms = context.random.nextInt(4);
        if (depth == 0) ++arms;
        for (int i = 0; i < arms; ++i) {
            const int dir = context.random.nextInt(4);  // Direction.Plane.getRandomDirection: HORIZONTAL, in its plane order
            const int sx = x + kHorizontalDirs[dir][0], sz = z + kHorizontalDirs[dir][2];
            const int sy = y + branches;
            if (std::abs(sx - originX) >= maxDistance) continue;
            if (std::abs(sz - originZ) >= maxDistance) continue;
            if (!isAirBlock(context, context.world.get(sx, sy, sz))) continue;
            if (!isAirBlock(context, context.world.get(sx, sy - 1, sz))) continue;
            // allNeighborsEmpty(level, side, dir.getOpposite()): the block back towards the trunk is the plant just placed.
            const int back = dir < 2 ? dir + 2 : dir - 2;
            if (!chorusNeighboursEmpty(context, {sx, sy, sz}, back)) continue;
            grew = true;
            context.world.set(sx, sy, sz, chorusPlantWithConnections(context, sx, sy, sz, plant));
            const int bx = sx - kHorizontalDirs[dir][0], bz = sz - kHorizontalDirs[dir][2];
            context.world.set(bx, sy, bz, chorusPlantWithConnections(context, bx, sy, bz, plant));
            chorusGrow(context, sx, sy, sz, originX, originZ, maxDistance, depth + 1);
        }
    }
    if (!grew) {
        context.world.set(x, y + branches, z, context.registry.with(flower, "age", "5"));  // (a dead flower)
    }
}

bool placeChorusPlant(Context& context, int x, int y, int z) {
    const Block plant = blockNamed(context, "minecraft:chorus_plant");
    if (plant == Block::Air) return false;
    if (!isAirBlock(context, context.world.get(x, y, z))) return false;
    const Block below = context.world.get(x, y - 1, z);
    if (!context.tags.contains("minecraft:supports_chorus_plant", context.registry.state(below).block)) return false;
    context.world.set(x, y, z, chorusPlantWithConnections(context, x, y, z, plant));
    chorusGrow(context, x, y, z, x, z, 8, 0);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// EndPlatformFeature (end_platform): the 5 x 5 obsidian platform at the exit portal, under a block of air.

bool placeEndPlatform(Context& context, int x, int y, int z) {
    const Block obsidian = blockNamed(context, "minecraft:obsidian");
    if (obsidian == Block::Air) return false;
    for (int dz = -2; dz <= 2; ++dz) {
        for (int dx = -2; dx <= 2; ++dx) {
            for (int dy = -1; dy <= 3; ++dy) {
                const Block wanted = dy == -1 ? obsidian : Block::Air;
                if (sameBlock(context.registry, context.world.get(x + dx, y + dy, z + dz), wanted)) continue;
                context.world.set(x + dx, y + dy, z + dz, wanted);
            }
        }
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// EndGatewayFeature (end_gateway): a gateway block between two caps of bedrock, the rest of the 3 x 5 x 3 box air.
bool placeEndGateway(Context& context, int x, int y, int z) {
    const Block gateway = blockNamed(context, "minecraft:end_gateway");
    const Block bedrock = blockNamed(context, "minecraft:bedrock");
    if (gateway == Block::Air) return false;
    for (int dy = -2; dy <= 2; ++dy) {
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
                const bool sameX = dx == 0, sameY = dy == 0, sameZ = dz == 0;
                Block wanted;
                if (sameX && sameY && sameZ) wanted = gateway;
                else if (sameY) wanted = Block::Air;
                else if (std::abs(dy) == 2 && sameX && sameZ) wanted = bedrock;
                else if ((sameX || sameZ) && std::abs(dy) != 2) wanted = bedrock;
                else wanted = Block::Air;
                context.world.set(x + dx, y + dy, z + dz, wanted);
            }
        }
    }
    return true;
}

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

// EndSpikeFeature (end_spike): the ten obsidian pillars. The feature is placed once per chunk and builds every pillar
// whose centre is in that chunk (EndSpike.isCenterWithinChunk); the parts that reach into the neighbouring chunks come
// from the neighbour pass, which runs this feature from their corners.
bool placeEndSpike(Context& context, int x, int z) {
    const Block obsidian = blockNamed(context, "minecraft:obsidian");
    const Block bars = blockNamed(context, "minecraft:iron_bars");
    const int minY = context.bounds.minY;
    const auto section = [](int v) { return v >= 0 ? v / 16 : -((-v + 15) / 16); };  // SectionPos.blockToSectionCoord
    for (const EndSpike& spike : endSpikes(context.generator.seed())) {
        if (section(x) != section(spike.centerX) || section(z) != section(spike.centerZ)) continue;
        const int radius = spike.radius;
        // The range is the pillar's box; the obsidian is where the flat distance to the centre is within radius^2 + 1,
        // and the air above y 65 clears the way to the fountain.
        for (int py = minY; py <= spike.height + 10; ++py) {
            for (int pz = spike.centerZ - radius; pz <= spike.centerZ + radius; ++pz) {
                for (int px = spike.centerX - radius; px <= spike.centerX + radius; ++px) {
                    const int dx = px - spike.centerX, dz = pz - spike.centerZ;
                    const int d2 = dx * dx + dz * dz;
                    if (d2 <= radius * radius + 1 && py < spike.height) {
                        context.world.set(px, py, pz, obsidian);
                    } else if (py > 65) {
                        context.world.set(px, py, pz, Block::Air);
                    }
                }
            }
        }
        if (!spike.guarded || bars == Block::Air) continue;
        // EndSpikeFeature.placeSpike's cage: an iron bar ring with a roof, its arms shaped like the bars they meet.
        for (int dx = -2; dx <= 2; ++dx) {
            for (int dz = -2; dz <= 2; ++dz) {
                for (int dy = 0; dy <= 3; ++dy) {
                    const bool xEdge = std::abs(dx) == 2;
                    const bool zEdge = std::abs(dz) == 2;
                    const bool yEdge = dy == 3;
                    if (!(xEdge || zEdge || yEdge)) continue;
                    const bool alongX = xEdge || yEdge;
                    const bool alongZ = zEdge || yEdge;
                    Block state = bars;
                    state = context.registry.with(state, "north", alongX && dz != -2 ? "true" : "false");
                    state = context.registry.with(state, "south", alongX && dz != 2 ? "true" : "false");
                    state = context.registry.with(state, "west", alongZ && dx != -2 ? "true" : "false");
                    state = context.registry.with(state, "east", alongZ && dx != 2 ? "true" : "false");
                    context.world.set(spike.centerX + dx, spike.height + dy, spike.centerZ + dz, state);
                }
            }
        }
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// LakeFeature (lake_lava): a pool of lava in a hollow of ellipsoids. The lake is drawn as a 16 x 16 x 8 mask of
// ellipsoid interiors, its shell replaced by the fluid (below the middle) and air (above), the wall of the shell made
// of the barrier block where the rock is, and its water surface frozen in a cold biome.
bool placeLake(Context& context, const nlohmann::json& config, int x, int y, int z) {
    if (y <= context.bounds.minY + 4) return false;
    const int baseX = x - 8, baseY = y - 4, baseZ = z - 8;
    const auto fluidJson = config.find("fluid");
    if (fluidJson == config.end()) return false;
    const Block fluid = stateOf(*fluidJson, context.registry, context.random);
    if (fluid == Block::Air) return false;
    const auto barrierJson = config.find("barrier");
    const Block barrier = barrierJson == config.end() ? Block::Air : stateOf(*barrierJson, context.registry, context.random);
    std::optional<BlockPredicate> canPlaceFeature, canReplaceWithAirOrFluid, canReplaceWithBarrier;
    if (const auto p = config.find("can_place_feature"); p != config.end()) canPlaceFeature = parsePredicate(*p);
    if (const auto p = config.find("can_replace_with_air_or_fluid"); p != config.end()) canReplaceWithAirOrFluid = parsePredicate(*p);
    if (const auto p = config.find("can_replace_with_barrier"); p != config.end()) canReplaceWithBarrier = parsePredicate(*p);

    bool mask[16 * 16 * 8] = {};
    const int count = context.random.nextInt(4) + 4;
    for (int i = 0; i < count; ++i) {
        const double sx = context.random.nextDouble() * 6.0 + 3.0;
        const double sy = context.random.nextDouble() * 4.0 + 2.0;
        const double sz = context.random.nextDouble() * 6.0 + 3.0;
        const double cx = context.random.nextDouble() * (16.0 - sx - 2.0) + 1.0 + sx / 2.0;
        const double cy = context.random.nextDouble() * (8.0 - sy - 4.0) + 2.0 + sy / 2.0;
        const double cz = context.random.nextDouble() * (16.0 - sz - 2.0) + 1.0 + sz / 2.0;
        for (int lx = 1; lx < 15; ++lx) {
            for (int lz = 1; lz < 15; ++lz) {
                for (int ly = 1; ly < 7; ++ly) {
                    const double nx = (static_cast<double>(lx) - cx) / (sx / 2.0);
                    const double ny = (static_cast<double>(ly) - cy) / (sy / 2.0);
                    const double nz = (static_cast<double>(lz) - cz) / (sz / 2.0);
                    if (nx * nx + ny * ny + nz * nz < 1.0) mask[(lx * 16 + lz) * 8 + ly] = true;
                }
            }
        }
    }
    // The shell check: a cell outside the mask only counts if a masked cell is next to it.
    const auto nearLake = [&](int lx, int ly, int lz) {
        return (lx < 15 && mask[((lx + 1) * 16 + lz) * 8 + ly]) || (lx > 0 && mask[((lx - 1) * 16 + lz) * 8 + ly]) ||
               (lz < 15 && mask[(lx * 16 + lz + 1) * 8 + ly]) || (lz > 0 && mask[(lx * 16 + lz - 1) * 8 + ly]) ||
               (ly < 7 && mask[(lx * 16 + lz) * 8 + ly + 1]) || (ly > 0 && mask[(lx * 16 + lz) * 8 + ly - 1]);
    };
    const auto isSolid = [&](int px, int py, int pz) { return context.registry.state(context.world.get(px, py, pz)).has(kStateFullCollision); };
    const auto isLiquid = [&](Block block) {
        const StateInfo& info = context.registry.state(block);
        return info.has(kStateWater) || info.has(kStateLava);
    };
    // The shell may not sit in a liquid above the lake or in open air below it, nor over a block the feature may not be on.
    for (int lx = 0; lx < 16; ++lx) {
        for (int lz = 0; lz < 16; ++lz) {
            for (int ly = 0; ly < 8; ++ly) {
                if (mask[(lx * 16 + lz) * 8 + ly] || !nearLake(lx, ly, lz)) continue;
                const int px = baseX + lx, py = baseY + ly, pz = baseZ + lz;
                const Block here = context.world.get(px, py, pz);
                if (ly >= 4 && isLiquid(here)) return false;
                if (ly < 4 && !isSolid(px, py, pz) && !sameBlock(context.registry, here, fluid)) return false;
                if (canPlaceFeature && !testPredicate(*canPlaceFeature, context, px, py, pz)) return false;
            }
        }
    }
    // The fluid below the middle and air above it, then the barrier wall where the rock is.
    for (int lx = 0; lx < 16; ++lx) {
        for (int lz = 0; lz < 16; ++lz) {
            for (int ly = 0; ly < 8; ++ly) {
                if (!mask[(lx * 16 + lz) * 8 + ly]) continue;
                const int px = baseX + lx, py = baseY + ly, pz = baseZ + lz;
                if (canReplaceWithAirOrFluid && !testPredicate(*canReplaceWithAirOrFluid, context, px, py, pz)) continue;
                context.world.set(px, py, pz, ly >= 4 ? Block::Air : fluid);
            }
        }
    }
    if (barrier != Block::Air) {
        for (int lx = 0; lx < 16; ++lx) {
            for (int lz = 0; lz < 16; ++lz) {
                for (int ly = 0; ly < 8; ++ly) {
                    if (mask[(lx * 16 + lz) * 8 + ly] || !nearLake(lx, ly, lz)) continue;
                    if (ly >= 4 && context.random.nextInt(2) == 0) continue;
                    const int px = baseX + lx, py = baseY + ly, pz = baseZ + lz;
                    if (!isSolid(px, py, pz)) continue;
                    if (canReplaceWithBarrier && !testPredicate(*canReplaceWithBarrier, context, px, py, pz)) continue;
                    context.world.set(px, py, pz, barrier);
                }
            }
        }
    }
    // A water lake freezes over in a cold biome.
    const StateInfo& fluidInfo = context.registry.state(fluid);
    if (fluidInfo.has(kStateWater)) {
        const Block ice = blockNamed(context, "minecraft:ice");
        for (int lx = 0; lx < 16; ++lx) {
            for (int lz = 0; lz < 16; ++lz) {
                const int px = baseX + lx, py = baseY + 4, pz = baseZ + lz;
                const worldgen::BiomeId biome = context.world.biomeAt(px, py, pz);
                if (biome >= context.generator.biomes().size()) continue;
                float temperature = context.generator.biomes().info(biome).temperature;
                if (py > kSeaLevel + 17) temperature -= (static_cast<float>(py) - (kSeaLevel + 17)) * 0.00125f;
                if (!(temperature < 0.15f)) continue;  // Biome.warmEnoughToRain is the other way round
                if (!isLiquid(context.world.get(px, py, pz))) continue;
                if (ice != Block::Air) context.world.set(px, py, pz, ice);
            }
        }
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// GeodeFeature (amethyst_geode): a hollow geode of smooth basalt, calcite and amethyst, grown from a few random points
// and a fixed noise. The density at a block is the sum of 1/sqrt(distance^2 + offset) over the points plus the noise,
// compared with a threshold per layer; a crack through it empties a band, and amethyst buds grow on the inner surface.
//
// The noise is GeodeFeature.NOISE_PARAMETERS: NormalNoise.createParity(-4, {1.0}), whose base amplitude is the parity
// noise's normalisation over the ordinary one (0.955388882960065 at one octave), made from the level seed.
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

}  // namespace

bool placeConfiguredType(Context& context, std::string_view type, const nlohmann::json& doc, int x, int y, int z) {
    if (type == "minecraft:tree") return placeTree(context, doc, x, y, z);
    if (type == "minecraft:simple_block") return placeSimpleBlock(context, doc, x, y, z);
    if (type == "minecraft:block_column") return placeBlockColumn(context, doc, x, y, z);
    if (type == "minecraft:block_pile") return placeBlockPile(context, doc, x, y, z);
    if (type == "minecraft:disk") return placeDisk(context, doc, x, y, z);
    if (type == "minecraft:spring_feature") return placeSpring(context, doc, x, y, z);
    if (type == "minecraft:huge_brown_mushroom") return placeHugeMushroom(context, doc, x, y, z, false);
    if (type == "minecraft:huge_red_mushroom") return placeHugeMushroom(context, doc, x, y, z, true);
    if (type == "minecraft:block_blob") return placeBlockBlob(context, doc, x, y, z);
    if (type == "minecraft:freeze_top_layer") return placeFreezeTopLayer(context, x >> 4, z >> 4);
    if (type == "minecraft:root_system") return placeRootSystem(context, doc, x, y, z);
    if (type == "minecraft:bamboo") return placeBamboo(context, x, y, z);
    if (type == "minecraft:ore") return placeOre(context, doc, x, y, z);
    if (type == "minecraft:scattered_ore") return placeScatteredOre(context, doc, x, y, z);
    if (type == "minecraft:multiface_growth") return placeMultifaceGrowth(context, doc, x, y, z);
    if (type == "minecraft:speleothem_cluster") return placeSpeleothemCluster(context, doc, x, y, z);
    if (type == "minecraft:speleothem") return placeSpeleothem(context, doc, x, y, z);
    if (type == "minecraft:large_dripstone") return placeLargeDripstone(context, doc, x, y, z);
    if (type == "minecraft:vegetation_patch") return vegetationPatch(context, doc, x, y, z, false);
    if (type == "minecraft:waterlogged_vegetation_patch") return vegetationPatch(context, doc, x, y, z, true);
    if (type == "minecraft:chorus_plant") return placeChorusPlant(context, x, y, z);
    if (type == "minecraft:end_platform") return placeEndPlatform(context, x, y, z);
    if (type == "minecraft:end_gateway") return placeEndGateway(context, x, y, z);
    if (type == "minecraft:end_spike") return placeEndSpike(context, x, z);
    if (type == "minecraft:monster_room") return placeMonsterRoom(context, x, y, z);
    if (type == "minecraft:lake") return placeLake(context, doc, x, y, z);
    if (type == "minecraft:geode") return placeGeode(context, doc, x, y, z);
    if (type == "minecraft:no_op") return false;
    if (type == "minecraft:random_selector") {
        // RandomSelectorFeature: one roll, then the entries in order against their chances, else the default.
        float roll = context.random.nextFloat();
        const auto features = doc.find("features");
        if (features != doc.end() && features->is_array()) {
            for (const auto& entry : *features) {
                const float chance = entry.value("chance", 0.0f);
                if (roll < chance) {
                    const auto feature = entry.find("feature");
                    return feature != entry.end() && placeInline(context, *feature, x, y, z);
                }
                roll -= chance;
            }
        }
        const auto fallback = doc.find("default");
        return fallback != doc.end() && placeInline(context, *fallback, x, y, z);
    }
    if (type == "minecraft:weighted_random_selector") {
        // WeightedRandomSelectorFeature: one entry picked by weight (Util.getRandom over the weighted list).
        const auto features = doc.find("features");
        if (features == doc.end() || !features->is_array() || features->empty()) return false;
        int total = 0;
        for (const auto& entry : *features) total += std::max(1, entry.value("weight", 1));
        int pick = context.random.nextInt(total);
        for (const auto& entry : *features) {
            pick -= std::max(1, entry.value("weight", 1));
            if (pick < 0) {
                const auto data = entry.find("data");
                return data != entry.end() && placeInline(context, *data, x, y, z);
            }
        }
        return false;
    }
    if (type == "minecraft:simple_random_selector") {
        const auto features = doc.find("features");
        if (features == doc.end() || !features->is_array() || features->empty()) return false;
        const std::size_t pick = static_cast<std::size_t>(context.random.nextInt(static_cast<std::int32_t>(features->size())));
        return placeInline(context, (*features)[pick], x, y, z);
    }
    if (type == "minecraft:random_boolean_selector") {
        const auto feature = doc.find(doc.value("value", true) ? "feature_true" : "feature_false");
        return feature != doc.end() && placeInline(context, *feature, x, y, z);
    }
    if (type == "minecraft:sequence") {
        bool any = false;
        const auto features = doc.find("features");
        if (features != doc.end() && features->is_array()) {
            for (const auto& entry : *features) any = placeInline(context, entry, x, y, z) || any;
        }
        return any;
    }
    return false;
}

bool placeConfigured(Context& context, const ConfiguredFeature& feature, int x, int y, int z) {
    if (!feature.supported || !feature.doc) return false;
    return placeConfiguredType(context, feature.type, *feature.doc, x, y, z);
}

}  // namespace features
}  // namespace falcon
