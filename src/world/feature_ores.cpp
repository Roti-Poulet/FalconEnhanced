// The ores: AbstractOreFeature's vein of blobs and ScatteredOreFeature (the ancient debris). The file-local helpers are
// the game's own sine table (the blob radius reads it) and the targets rule that says which block each state replaces.

#include "feature_kinds_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace falcon {
namespace features {

// ---------------------------------------------------------------------------------------------------------------
// Ores (AbstractOreFeature / OreFeature / ScatteredOreFeature, 26.3)
//
// A vein's blocks are the blocks its `targets` rule test accept (stone and deepslate, each with its own height band),
// so the ore a seed has is this loop's drawn angle, line and blob radii and nothing else. Every draw below is the
// game's, in the game's order: a drop of one of them and every later ore of the chunk moves.

namespace {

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

// Mth.lerp(double, double, double)
double lerpD(double t, double a, double b) { return a + t * (b - a); }

struct OreTarget {
    BlockPredicate target;
    Block state = Block::Air;
};

// The `targets` of an ore feature: which block each state may replace. It is read once per configured feature (a vein
// re-reads it at every placement otherwise, and every one of a vein's candidate blocks tests it), and only when every
// target's state is a fixed block: a weighted state provider would draw from the decoration random, which is part of the
// vein's own sequence of draws.
//
// (Through thread_local pointers and not `static thread_local` values: MinGW's emulated TLS does not construct a
// thread_local object with a dynamic initialisation on any thread but the first, so a value would be garbage here.)
const std::vector<OreTarget>& oreTargets(Context& context, const nlohmann::json& config) {
    static thread_local NodeMemo<std::vector<OreTarget>, 64>* memo = nullptr;
    static thread_local std::vector<OreTarget>* scratch = nullptr;
    if (memo == nullptr) memo = new NodeMemo<std::vector<OreTarget>, 64>();
    if (scratch == nullptr) scratch = new std::vector<OreTarget>();
    if (const std::vector<OreTarget>* known = memo->find(&config)) return *known;
    std::vector<OreTarget>& out = *scratch;
    out.clear();
    bool cacheable = true;
    const auto targets = config.find("targets");
    if (targets != config.end() && targets->is_array()) {
        for (const auto& entry : *targets) {
            if (!entry.is_object()) continue;
            OreTarget target;
            const auto rule = entry.find("target");
            if (rule != entry.end()) target.target = parsePredicate(*rule);
            resolvePredicateStates(target.target, context.registry);
            const auto state = entry.find("state");
            if (state != entry.end()) {
                Block fixed = Block::Air;
                if (plainState(*state, context.registry, fixed)) {
                    target.state = fixed;
                } else {
                    cacheable = false;  // (still resolved here, from this placement's own random)
                    target.state = stateOf(*state, context.registry, context.random);
                }
            }
            if (target.state != Block::Air && target.target.kind != BlockPredicate::Kind::Unsupported) out.push_back(std::move(target));
        }
    }
    if (!cacheable) return out;
    return memo->add(&config) = std::move(out);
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
    // AbstractOreFeature.shouldSkipAirCheck: a chance of 0 or less skips the check; a chance of 1 or more means the check
    // always runs; between the two the game rolls, and a roll below the chance runs the check. (The port used to treat a
    // chance of 1 as "skip", which is the opposite: the ancient debris is the one ore configured that way, and it is
    // placed against air where the game drops it.)
    bool skipAirCheck;
    if (discardChance <= 0.0f) {
        skipAirCheck = true;
    } else if (discardChance >= 1.0f) {
        skipAirCheck = false;
    } else {
        skipAirCheck = context.random.nextFloat() >= discardChance;
    }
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
    // OreFeature.doPlace's BitSet: width * height * width bits, one per cell of the box, laid out x, then y (stride width),
    // then z (stride width * height) -- as the game indexes it. (This was laid out x-major, y stride one, so one cell's flag
    // stood for another's and a vein placed about half of its blocks: tuff 1291 against the game's 1516 in one chunk.)
    // The two buffers are kept on the thread: a vein is placed tens of times a chunk, and these were two allocations each.
    static thread_local std::vector<bool>* visitedBuffer = nullptr;
    static thread_local std::vector<double>* nodesBuffer = nullptr;
    if (visitedBuffer == nullptr) visitedBuffer = new std::vector<bool>();
    if (nodesBuffer == nullptr) nodesBuffer = new std::vector<double>();
    std::vector<bool>& visited = *visitedBuffer;
    std::vector<double>& nodes = *nodesBuffer;
    visited.assign(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * static_cast<std::size_t>(width), false);
    nodes.assign(static_cast<std::size_t>(size) * 4, 0.0);  // x, y, z, radius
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
                    const std::size_t index = static_cast<std::size_t>(bx - minX) +
                                              static_cast<std::size_t>(by - minY) * static_cast<std::size_t>(width) +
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

}  // namespace

// OreFeature.place
bool placeOre(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const int size = intOf(config, "size", 0);
    const float discardChance = static_cast<float>(config.value("discard_chance_on_air_exposure", 0.0));
    if (size <= 0) return false;
    const std::vector<OreTarget>& targets = oreTargets(context, config);
    const float angle = context.random.nextFloat() * 3.1415927f;
    if (targets.empty()) return false;  // (after the draw: the game draws the angle whatever the targets turn out to be)
    static const bool trace = std::getenv("FALCON_ORE_TRACE") != nullptr;
    if (trace) std::fprintf(stderr, "[ore] %-28s size %d at %d,%d,%d (angle %.4f)\n", context.placed ? context.placed->id.c_str() : "?", size, x, y, z, static_cast<double>(angle));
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
            // OreFeature.place skips a vein whose bottom is above every column's ocean floor (nothing to replace up
            // there) and then draws nothing at all -- not even the size node radii of doPlace. So a column of another
            // chunk has to answer with its own height here like any other: taking the check as passed there (which this
            // did) places a vein the game skips that only lies over the terrain, which changes no block but leaves the
            // feature's random a whole vein of draws ahead -- and every later vein of that feature lands elsewhere.
            // That is what the granite of a neighbour chunk, and the second vein of ore_granite_lower, came to.
            if (minY <= context.world.height(FeatureWorld::OceanFloor, bx, bz)) {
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
    const std::vector<OreTarget>& targets = oreTargets(context, config);
    const int count = context.random.nextInt(size + 1);
    if (targets.empty()) return false;  // (after the draw: the game draws the count whatever the targets turn out to be)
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

}  // namespace features
}  // namespace falcon
