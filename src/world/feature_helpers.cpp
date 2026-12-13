// The readings of the game's data that more than one feature file makes: what a feature may write over, whether two
// states are the same block, a block out of the data by name, a sturdy face, the BlockState.is(HolderSet) test, and the
// Mth rounding the ores and the iceberg both use. Declared in feature_kinds_internal.hpp, defined once here (intOf is
// the exception: it is declared there and defined in features.cpp, which reads the same JSON).

#include "feature_kinds_internal.hpp"

#include "falcon/world/block_tags.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace falcon {
namespace features {

// A block a feature may write over: air, one the registry marks replaceable, or a fluid.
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
// is a full collision cube for every face, the same reading the has_sturdy_face predicate makes elsewhere.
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

// BlockPos.withinBoxByManhattanDistance: BlockPos.manhattanOrdered(origin, dx, dy, dz, dx + dy + dz), the game's walk
// of a box in order of increasing Manhattan distance (BlockPos$3). The console never sees it, but the delta feature and
// the netherrack blobs stop at the first position past their radius and both draw their blocks in this order, so the
// walk is what makes a delta the game's delta.
void withinBoxByManhattanDistance(int px, int py, int pz, int dx, int dy, int dz, const std::function<bool(int, int, int)>& visit) {
    const int maxDepth = dx + dy + dz;
    int currentDepth = 0, maxX = 0, maxY = 0, x = 0, y = 0;
    bool mirrored = false;
    int mirrorX = 0, mirrorY = 0, mirrorZ = 0;
    while (true) {
        if (mirrored) {  // (the walk yields the +z position, the next call the same one at -z)
            mirrored = false;
            if (!visit(px + mirrorX, py + mirrorY, pz - mirrorZ)) return;
            continue;
        }
        int rx = 0, ry = 0, rz = 0;
        for (bool found = false; !found;) {
            if (y > maxY) {
                ++x;
                if (x > maxX) {
                    ++currentDepth;
                    if (currentDepth > maxDepth) return;
                    maxX = std::min(dx, currentDepth);
                    x = -maxX;
                }
                maxY = std::min(dy, currentDepth - std::abs(x));
                y = -maxY;
            }
            const int k = currentDepth - std::abs(x) - std::abs(y);
            if (k <= dz) {
                rx = x;
                ry = y;
                rz = k;
                found = true;
            }
            ++y;
        }
        if (!visit(px + rx, py + ry, pz + rz)) return;
        if (rz != 0) {
            mirrored = true;
            mirrorX = rx;
            mirrorY = ry;
            mirrorZ = rz;
        }
    }
}

// Direction.getRandom: Direction.values()[random.nextInt(6)] -- DOWN, UP, NORTH, SOUTH, WEST, EAST.
int randomDirection(DecorationRandom& random) { return random.nextInt(6); }

// Mth.ceil(float) / Mth.floor(float)
int mthCeilF(float value) { return worldgen::javaD2I(std::ceil(static_cast<double>(value))); }
int mthFloorF(float value) { return worldgen::javaD2I(std::floor(static_cast<double>(value))); }

}  // namespace features
}  // namespace falcon
