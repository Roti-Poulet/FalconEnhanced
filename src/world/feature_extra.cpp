// The Overworld's small one-off features that had no file yet: the hanging vines of the caves and the swamps (VinesFeature),
// the blue ice under a frozen ocean (BlueIceFeature) and the ice spikes of the ice spikes biome (SpikeFeature). Each is
// ported from 26.3's own class, draws included: the draws are part of the pass's stream even when nothing is placed.

#include "feature_kinds_internal.hpp"

#include "falcon/world/block_tags.hpp"

#include <string>

namespace falcon {
namespace features {
namespace {

// Direction.values() order: DOWN, UP, NORTH, SOUTH, WEST, EAST (kDirectionOrder).
bool fullFace(Context& context, Block block) {
    // MultifaceBlock.canAttachTo: the block's support shape, or its collision shape, covers the whole face. The two
    // flags the data tables carry for that are solid_render (a full occlusion shape) and full_collision (a plain cube).
    const StateInfo& info = context.registry.state(block);
    return info.has(kStateOpaqueCube) || info.has(kStateFullCollision);
}

Block named(Context& context, std::string_view name) { return context.registry.parse(name).value_or(Block::Air); }

}  // namespace

// VinesFeature: one vine block where the position is free and a neighbour can hold it, on the first face that can (UP,
// then the four sides -- DOWN is skipped). VineBlock.getPropertyForFace names the face's property.
bool placeVines(Context& context, int x, int y, int z) {
    if (!context.registry.isAir(context.world.get(x, y, z))) return false;
    static constexpr int kOrder[5] = {1, 2, 3, 4, 5};  // (everything but DOWN)
    static constexpr const char* kFace[6] = {"down", "up", "north", "south", "west", "east"};
    for (const int direction : kOrder) {
        const int nx = x + kDirectionOrder[direction][0], ny = y + kDirectionOrder[direction][1], nz = z + kDirectionOrder[direction][2];
        if (!fullFace(context, context.world.get(nx, ny, nz))) continue;
        const auto vine = context.registry.parse(std::string("vine[") + kFace[direction] + "=true]");
        if (!vine) return false;
        context.world.set(x, y, z, *vine);
        return true;
    }
    return false;
}

// BlueIceFeature: blue ice grows out of a packed ice face just under the sea's surface, then 200 tries at a blob round
// it, each one a step of nextInt(5) - nextInt(6) in height and a square of `3 + j / 2` round it.
bool placeBlueIce(Context& context, int x, int y, int z) {
    if (y > kSeaLevel - 1) return false;
    const Block water = named(context, "water");
    if (!sameBlock(context.registry, context.world.get(x, y, z), water) && !sameBlock(context.registry, context.world.get(x, y - 1, z), water)) return false;
    bool packedIce = false;
    for (int direction = 0; direction < 6; ++direction) {
        if (direction == 0) continue;  // (DOWN)
        const int nx = x + kDirectionOrder[direction][0], ny = y + kDirectionOrder[direction][1], nz = z + kDirectionOrder[direction][2];
        if (sameBlock(context.registry, context.world.get(nx, ny, nz), named(context, "packed_ice"))) {
            packedIce = true;
            break;
        }
    }
    if (!packedIce) return false;
    const Block blueIce = named(context, "blue_ice");
    const Block packed = named(context, "packed_ice");
    const Block ice = named(context, "ice");
    context.world.set(x, y, z, blueIce);
    for (int i = 0; i < 200; ++i) {
        const int dy = context.random.nextInt(5) - context.random.nextInt(6);
        int size = 3;
        if (dy < 2) size += dy / 2;
        if (size < 1) continue;
        const int px = x + context.random.nextInt(size) - context.random.nextInt(size);
        const int py = y + dy;
        const int pz = z + context.random.nextInt(size) - context.random.nextInt(size);
        const Block here = context.world.get(px, py, pz);
        if (!context.registry.isAir(here) && !sameBlock(context.registry, here, water) && !sameBlock(context.registry, here, packed) &&
            !sameBlock(context.registry, here, ice)) {
            continue;
        }
        for (int direction = 0; direction < 6; ++direction) {
            const int nx = px + kDirectionOrder[direction][0], ny = py + kDirectionOrder[direction][1], nz = pz + kDirectionOrder[direction][2];
            if (!sameBlock(context.registry, context.world.get(nx, ny, nz), blueIce)) continue;
            context.world.set(px, py, pz, blueIce);
            break;
        }
    }
    return true;
}

// SpikeFeature (the ice spike): a spike of packed ice standing on snow, `height = nextInt(4) + 7` tall and as wide as
// height / 4 + nextInt(2), tapering to a point and mirrored below the base.
bool placeIceSpike(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const auto stateEntry = config.find("state");
    const Block state = stateEntry == config.end() ? Block::Air : stateOf(*stateEntry, context.registry, context.random);
    if (state == Block::Air) return false;
    const auto placeOnEntry = config.find("can_place_on");
    const auto replaceEntry = config.find("can_replace");
    BlockPredicate canPlaceOn = placeOnEntry == config.end() ? BlockPredicate{} : parsePredicate(*placeOnEntry);
    resolvePredicateStates(canPlaceOn, context.registry);
    BlockPredicate canReplace = replaceEntry == config.end() ? BlockPredicate{} : parsePredicate(*replaceEntry);
    resolvePredicateStates(canReplace, context.registry);
    while (y > context.bounds.minY + 2 && context.registry.isAir(context.world.get(x, y, z))) --y;
    if (canPlaceOn.kind == BlockPredicate::Kind::Unsupported || !testPredicate(canPlaceOn, context, x, y, z)) return false;
    y += context.random.nextInt(4);
    const int height = context.random.nextInt(4) + 7;
    const int radius = height / 4 + context.random.nextInt(2);
    if (radius > 1 && context.random.nextInt(60) == 0) y += 10 + context.random.nextInt(30);
    for (int i = 0; i < height; ++i) {
        const float reach = (1.0f - static_cast<float>(i) / static_cast<float>(height)) * static_cast<float>(radius);
        const int span = mthCeilF(reach);
        for (int dx = -span; dx <= span; ++dx) {
            const float fx = static_cast<float>(std::abs(dx)) - 0.25f;
            for (int dz = -span; dz <= span; ++dz) {
                const float fz = static_cast<float>(std::abs(dz)) - 0.25f;
                if ((dx != 0 || dz != 0) && fx * fx + fz * fz > reach * reach) continue;
                if ((dx == -span || dx == span || dz == -span || dz == span) && context.random.nextFloat() > 0.75f) continue;
                const int px = x + dx, py = y + i, pz = z + dz;
                const Block here = context.world.get(px, py, pz);
                if (context.registry.isAir(here) || (canReplace.kind != BlockPredicate::Kind::Unsupported && testPredicate(canReplace, context, px, py, pz))) {
                    context.world.set(px, py, pz, state);
                }
                if (i != 0 && span > 1) {
                    const int by = y - i;
                    const Block there = context.world.get(px, by, pz);
                    if (context.registry.isAir(there) || (canReplace.kind != BlockPredicate::Kind::Unsupported && testPredicate(canReplace, context, px, by, pz))) {
                        context.world.set(px, by, pz, state);
                    }
                }
            }
        }
    }
    return true;
}

// UnderwaterMagmaFeature: a hidden block of magma under the seafloor. One block is drawn from the column under the
// position: Column.scan walks DOWN from the position while it is water (at most floor_search_range - 1 steps) and the
// block it lands on must not be water; that block's y is the floor. A placement_radius_around_floor cube round the floor
// is then walked (x fastest, then y, then z, as BlockPos.betweenClosed iterates), and every position rolls
// placement_probability_per_valid_position BEFORE its position is tested, so the draws a feature makes do not depend on
// what it finds. A position takes magma when it is not water or air, when the block under it is a full cube (the floor
// shows it from above) and when all four of its horizontal neighbours are full cubes too.
bool placeUnderwaterMagma(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const int searchRange = config.value("floor_search_range", 5);
    const int radius = config.value("placement_radius_around_floor", 1);
    const float probability = config.value("placement_probability_per_valid_position", 0.5f);
    const Block water = named(context, "water");
    const auto isWater = [&](int px, int py, int pz) { return sameBlock(context.registry, context.world.get(px, py, pz), water); };
    const auto fullCube = [&](int px, int py, int pz) {
        // BlockStateBase.isSolidRender (isFaceSturdy and the occlusion shape of a full cube are the same plain cube here).
        return context.registry.state(context.world.get(px, py, pz)).has(kStateOpaqueCube);
    };
    // Column.scan: the position must itself be in the bounding condition (water), then the column below is walked for the
    // first block that is not water; the fill condition has to hold there or there is no floor at all.
    if (!isWater(x, y, z)) return false;
    int floorY = y;
    for (int i = 1; i < searchRange; ++i) {
        if (!isWater(x, floorY, z)) break;
        --floorY;
    }
    if (isWater(x, floorY, z)) return false;  // (the fill condition: !water)
    const Block magma = named(context, "magma_block");
    bool placed = false;
    for (int pz = z - radius; pz <= z + radius; ++pz) {
        for (int py = floorY - radius; py <= floorY + radius; ++py) {
            for (int px = x - radius; px <= x + radius; ++px) {
                // (the probability filter runs over every position of the box, before the position is looked at)
                if (!(context.random.nextFloat() < probability)) continue;
                const Block here = context.world.get(px, py, pz);
                if (context.registry.isAir(here) || sameBlock(context.registry, here, water)) continue;
                if (!fullCube(px, py - 1, pz)) continue;  // (isVisibleFromOutside(pos.below(), UP) must be false)
                bool openSide = false;
                for (const auto& side : kHorizontalDirs) {
                    if (!fullCube(px + side[0], py, pz + side[2])) {
                        openSide = true;
                        break;
                    }
                }
                if (openSide) continue;
                context.world.set(px, py, pz, magma);
                placed = true;
            }
        }
    }
    return placed;
}

// FallenTreeFeature: a stump of one log and the trunk itself lying on the ground. The stump gets the data's
// stump_decorators (a trunk vine), the fallen log its log_decorators (the mushrooms attached to it).
bool placeFallenTree(Context& context, const nlohmann::json& config, int x, int y, int z) {
    const auto trunkProvider = config.find("trunk_provider");
    if (trunkProvider == config.end()) return false;
    const auto validTreePos = [&](int px, int py, int pz) {
        // TreeFeature.validTreePos
        const Block block = context.world.get(px, py, pz);
        if (context.registry.isAir(block)) return true;
        return context.tags.contains("minecraft:replaceable_by_trees", context.registry.state(block).block);
    };
    const auto isOverSolidGround = [&](int px, int py, int pz) {
        // BlockState.isFaceSturdy(level, pos, UP) of the block below: a full cube is the only sturdy face this port keeps.
        return context.registry.state(context.world.get(px, py - 1, pz)).has(kStateFullCollision);
    };
    const auto placeLogBlock = [&](int px, int py, int pz, bool sideways, int dir) {
        Block state = stateOf(*trunkProvider, context.registry, context.random);
        if (sideways) state = context.registry.with(state, "axis", kHorizontalDirs[dir][0] != 0 ? "x" : "z");
        context.world.set(px, py, pz, state);
    };
    const auto decorate = [&](const char* key, TreeDecoratorLists& lists) {
        const auto list = config.find(key);
        if (list == config.end() || !list->is_array() || list->empty()) return;
        runDecorators(context, *list, lists);
    };
    // placeStump: one log at the position, then its decorators over that single position.
    TreeDecoratorLists stump;
    placeLogBlock(x, y, z, false, 0);
    stump.logs.push_back({x, y, z});
    decorate("stump_decorators", stump);
    // The trunk lies along a random horizontal direction, two or three blocks out from the stump.
    const int dir = context.random.nextInt(4);                                                  // Direction.Plane.HORIZONTAL
    const auto logLength = config.find("log_length");
    const int length = (logLength == config.end() ? 4 : parseIntProvider(*logLength).sample(context.random)) - 2;  // logLength.sample - 2
    int sx = x + kHorizontalDirs[dir][0] * (2 + context.random.nextInt(2));
    int sz = z + kHorizontalDirs[dir][2] * (2 + context.random.nextInt(2));
    int sy = y;
    // setGroundHeightForFallenLogStartPos: up one, then down until there is a place to rest on (six steps at most).
    sy = y + 1;
    for (int i = 0; i < 6; ++i) {
        if (validTreePos(sx, sy, sz) && isOverSolidGround(sx, sy, sz)) break;
        --sy;
    }
    // canPlaceEntireFallenLog: every block free, and no more than two in a row without solid ground under them.
    int gap = 0;
    bool fits = true;
    for (int i = 0; i < length; ++i) {
        const int px = sx + kHorizontalDirs[dir][0] * i, pz = sz + kHorizontalDirs[dir][2] * i;
        if (!validTreePos(px, sy, pz)) {
            fits = false;
            break;
        }
        if (!isOverSolidGround(px, sy, pz)) {
            if (++gap > 2) {
                fits = false;
                break;
            }
        } else {
            gap = 0;
        }
    }
    if (!fits) return true;  // (the stump stands, the log does not)
    TreeDecoratorLists fallen;
    for (int i = 0; i < length; ++i) {
        int px = sx + kHorizontalDirs[dir][0] * i, pz = sz + kHorizontalDirs[dir][2] * i;
        placeLogBlock(px, sy, pz, true, dir);
        fallen.logs.push_back({px, sy, pz});
    }
    decorate("log_decorators", fallen);
    return true;
}

}  // namespace features
}  // namespace falcon
