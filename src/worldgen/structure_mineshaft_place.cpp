// The blocks of a mineshaft: MineshaftPieces' four pieces' postProcess, run the way StructureStart.placeInChunk runs them -
// one piece after another, for the chunk whose writable area the piece's box reaches, drawing from the chunk's decoration
// random. See include/falcon/worldgen/structure_mineshaft.hpp.
//
// Every write goes through StructurePiece.placeBlock: the local coordinates are mapped to the world by the piece's
// orientation (getWorldX/getWorldY/getWorldZ), the writable box is tested, the block already there is tested by the piece's
// canBeReplaced, and the state is turned with the piece (BlockState.mirror then BlockState.rotate) before it is written.
// The helpers below keep the game's names (generateBox, generateMaybeBox, placeSupport, fillPillarDownOrChainUp ...) so the
// port can be read against the bytecode.

#include "falcon/worldgen/structure_mineshaft.hpp"

#include "falcon/util/log.hpp"
#include "falcon/worldgen/structure_jigsaw.hpp"  // rotateBlockState (BlockState.rotate)

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace falcon::worldgen {
namespace {

constexpr int kNorth = 2, kSouth = 3, kWest = 4, kEast = 5;

// StructurePiece's own limits: MineshaftPieces.MAX_PILLAR_HEIGHT 20, MAX_CHAIN_HEIGHT 50.
constexpr int kMaxPillarHeight = 20;
constexpr int kMaxChainHeight = 50;

[[nodiscard]] bool inside(const MineshaftBox& box, int x, int y, int z) { return x >= box.x0 && x <= box.x1 && y >= box.y0 && y <= box.y1 && z >= box.z0 && z <= box.z1; }

// ---- StructurePiece.getWorldX / getWorldY / getWorldZ ---------------------------------------------------------------
// A piece with no orientation (the room and the crossing: their constructors never call setOrientation) maps a position to
// itself; a corridor and a stairwell lay their local axes along their direction.
[[nodiscard]] int worldX(const MineshaftPiece& piece, int x, int z) {
    switch (piece.orientation) {
        case kNorth:
        case kSouth: return piece.x0 + x;
        case kWest: return piece.x1 - z;
        case kEast: return piece.x0 + z;
        default: return x;
    }
}
[[nodiscard]] int worldY(const MineshaftPiece& piece, int y) { return piece.orientation < 0 ? y : piece.y0 + y; }
[[nodiscard]] int worldZ(const MineshaftPiece& piece, int x, int z) {
    switch (piece.orientation) {
        case kNorth: return piece.z1 - z;
        case kSouth: return piece.z0 + z;
        case kWest:
        case kEast: return piece.z0 + x;
        default: return z;
    }
}

// The block states a piece is built of, and the facts about a state the port needs. `isFaceSturdy` is the one approximation:
// the game asks the block's collision shape whether it covers a face, here a full cube is taken as yes (the stone and the
// ore of a shaft are exactly that).
struct Ctx {
    const MineshaftPiece& piece;
    MineshaftType type = MineshaftType::Normal;
    const MineshaftBlocks& blocks;
    const BlockRegistry& registry;
    MineshaftBox chunk;  // the writable area (the chunk, minus its bottom and top layer)
    MineshaftTarget& target;
    MineshaftDice& dice;
    Block caveAir = Block::Air;
};

[[nodiscard]] bool isAir(const Ctx& ctx, Block b) { return ctx.registry.isAir(b); }
[[nodiscard]] bool isLiquid(const Ctx& ctx, Block b) { return ctx.registry.state(b).has(kStateLiquid); }
[[nodiscard]] bool isSolidRender(const Ctx& ctx, Block b) { return ctx.registry.state(b).has(kStateOpaqueCube); }
[[nodiscard]] bool isFaceSturdy(const Ctx& ctx, Block b) { return ctx.registry.state(b).has(kStateFullCollision); }
[[nodiscard]] bool sameBlock(const Ctx& ctx, Block a, Block b) { return ctx.registry.type(a).name == ctx.registry.type(b).name; }
[[nodiscard]] Block defaultState(const Ctx& ctx, std::string_view name) { return ctx.registry.find(name).value_or(Block::Air); }
// A state with a property set, drawn from the default state (a fence post's west side, a rail's shape).
[[nodiscard]] Block withProperty(const Ctx& ctx, std::string_view name, std::string_view property, std::string_view value) {
    const Block state = defaultState(ctx, name);
    return ctx.registry.isAir(state) ? state : ctx.registry.with(state, property, value);
}

// StructurePiece.getBlock: AIR outside the writable area.
[[nodiscard]] Block getBlock(const Ctx& ctx, int x, int y, int z) {
    const int wx = worldX(ctx.piece, x, z), wy = worldY(ctx.piece, y), wz = worldZ(ctx.piece, x, z);
    if (!inside(ctx.chunk, wx, wy, wz)) return Block::Air;
    return ctx.target.block(wx, wy, wz);
}

// StructurePiece.isInterior: a position below the OCEAN_FLOOR_WG height of its column, and inside the writable area.
[[nodiscard]] bool isInterior(const Ctx& ctx, int x, int y, int z) {
    const int wx = worldX(ctx.piece, x, z), wy = worldY(ctx.piece, y + 1), wz = worldZ(ctx.piece, x, z);
    if (!inside(ctx.chunk, wx, wy, wz)) return false;
    return wy < ctx.target.oceanFloor(wx, wz);
}

// MineshaftPiece.canBeReplaced: the shaft's own wood and its chains are never replaced.
[[nodiscard]] bool canBeReplaced(const Ctx& ctx, int x, int y, int z) {
    const Block state = getBlock(ctx, x, y, z);
    return !(sameBlock(ctx, state, ctx.blocks.planks) || sameBlock(ctx, state, ctx.blocks.wood) || sameBlock(ctx, state, ctx.blocks.fence) ||
             ctx.registry.type(state).name == "iron_chain");
}

// StructurePiece.placeBlock
void placeBlock(Ctx& ctx, Block state, int x, int y, int z) {
    const int wx = worldX(ctx.piece, x, z), wy = worldY(ctx.piece, y), wz = worldZ(ctx.piece, x, z);
    if (!inside(ctx.chunk, wx, wy, wz)) return;
    if (!canBeReplaced(ctx, x, y, z)) return;
    // StructurePiece.setOrientation's rotation and mirror, applied to the state (BlockState.mirror, BlockState.rotate).
    const bool mirrorZ = ctx.piece.orientation == kSouth || ctx.piece.orientation == kWest;
    const int rotation = (ctx.piece.orientation == kWest || ctx.piece.orientation == kEast) ? 1 : 0;
    ctx.target.set(wx, wy, wz, rotateStructureState(ctx.registry, state, rotation, mirrorZ));
}

// StructurePiece.generateBox(x0, y0, z0, x1, y1, z1, edgeState, fillState, skipAir)
void generateBox(Ctx& ctx, int x0, int y0, int z0, int x1, int y1, int z1, Block edgeState, Block fillState, bool skipAir) {
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            for (int z = z0; z <= z1; ++z) {
                if (skipAir && isAir(ctx, getBlock(ctx, x, y, z))) continue;
                const bool onEdge = y == y0 || y == y1 || x == x0 || x == x1 || z == z0 || z == z1;
                placeBlock(ctx, onEdge ? edgeState : fillState, x, y, z);
            }
        }
    }
}

// StructurePiece.generateMaybeBox: every cell is rolled; `skipAir` and `interior` prune a cell before it is written.
void generateMaybeBox(Ctx& ctx, float probability, int x0, int y0, int z0, int x1, int y1, int z1, Block edgeState, Block fillState, bool skipAir, bool interior) {
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            for (int z = z0; z <= z1; ++z) {
                if (ctx.dice.nextFloat() > probability) continue;
                if (skipAir && isAir(ctx, getBlock(ctx, x, y, z))) continue;
                if (interior && !isInterior(ctx, x, y, z)) continue;
                const bool onEdge = y == y0 || y == y1 || x == x0 || x == x1 || z == z0 || z == z1;
                placeBlock(ctx, onEdge ? edgeState : fillState, x, y, z);
            }
        }
    }
}

// StructurePiece.maybeGenerateBlock
void maybeGenerateBlock(Ctx& ctx, float probability, int x, int y, int z, Block state) {
    if (ctx.dice.nextFloat() < probability) placeBlock(ctx, state, x, y, z);
}

// StructurePiece.generateUpperHalfSphere: the room's roof, a half ellipsoid over the box.
void generateUpperHalfSphere(Ctx& ctx, int x0, int y0, int z0, int x1, int y1, int z1, Block state, bool skipAir) {
    const float xSpan = static_cast<float>(x1 - x0 + 1);
    const float ySpan = static_cast<float>(y1 - y0 + 1);
    const float zSpan = static_cast<float>(z1 - z0 + 1);
    const float centerX = static_cast<float>(x0) + xSpan / 2.0f;
    const float centerZ = static_cast<float>(z0) + zSpan / 2.0f;
    for (int y = y0; y <= y1; ++y) {
        const float fy = static_cast<float>(y - y0) / ySpan;
        for (int x = x0; x <= x1; ++x) {
            const float fx = (static_cast<float>(x) - centerX) / (xSpan * 0.5f);
            for (int z = z0; z <= z1; ++z) {
                const float fz = (static_cast<float>(z) - centerZ) / (zSpan * 0.5f);
                if (skipAir && isAir(ctx, getBlock(ctx, x, y, z))) continue;
                if (fx * fx + fy * fy + fz * fz <= 1.05f) placeBlock(ctx, state, x, y, z);
            }
        }
    }
}

// MineshaftPiece.isInInvalidLocation: a shaft is not cut through a liquid nor through a biome the game keeps it out of (the
// mineshaft_blocking tag: the deep dark). The box is clipped to the chunk first, so the border read is the chunk's own.
[[nodiscard]] bool isInInvalidLocation(const Ctx& ctx) {
    const MineshaftPiece& piece = ctx.piece;
    const int x0 = std::max(piece.x0 - 1, ctx.chunk.x0), y0 = std::max(piece.y0 - 1, ctx.chunk.y0), z0 = std::max(piece.z0 - 1, ctx.chunk.z0);
    const int x1 = std::min(piece.x1 + 1, ctx.chunk.x1), y1 = std::min(piece.y1 + 1, ctx.chunk.y1), z1 = std::min(piece.z1 + 1, ctx.chunk.z1);
    const int cx = (x0 + x1) / 2, cy = (y0 + y1) / 2, cz = (z0 + z1) / 2;
    if (ctx.target.mineshaftBlocking(cx, cy, cz)) return true;
    const bool debug = std::getenv("FALCON_STRUCTURE_DUMP") != nullptr;
    const auto liquidAt = [&](int x, int y, int z) {
        const Block b = ctx.target.block(x, y, z);
        if (debug && isLiquid(ctx, b)) falcon::log::line("[structure]   liquid %s at %d %d %d skips the piece\n", ctx.registry.type(b).name.c_str(), x, y, z);
        return isLiquid(ctx, b);
    };
    for (int x = x0; x <= x1; ++x) {
        for (int z = z0; z <= z1; ++z) {
            if (liquidAt(x, y0, z) || liquidAt(x, y1, z)) return true;
        }
    }
    for (int x = x0; x <= x1; ++x) {
        for (int y = y0; y <= y1; ++y) {
            if (liquidAt(x, y, z0) || liquidAt(x, y, z1)) return true;
        }
    }
    for (int z = z0; z <= z1; ++z) {
        for (int y = y0; y <= y1; ++y) {
            if (liquidAt(x0, y, z) || liquidAt(x1, y, z)) return true;
        }
    }
    return false;
}

// ---- MineShaftRoom ---------------------------------------------------------------------------------------------------------

void roomPostProcess(Ctx& ctx) {
    const MineshaftPiece& piece = ctx.piece;
    if (isInInvalidLocation(ctx)) return;
    generateBox(ctx, piece.x0, piece.y0 + 1, piece.z0, piece.x1, std::min(piece.y0 + 3, piece.y1), piece.z1, ctx.caveAir, ctx.caveAir, false);
    for (const std::array<int, 6>& entrance : piece.entrances) {
        generateBox(ctx, entrance[0], entrance[4] - 2, entrance[2], entrance[3], entrance[4], entrance[5], ctx.caveAir, ctx.caveAir, false);
    }
    generateUpperHalfSphere(ctx, piece.x0, piece.y0 + 4, piece.z0, piece.x1, piece.y1, piece.z1, ctx.caveAir, false);
}

// ---- MineShaftCorridor -----------------------------------------------------------------------------------------------------

// StructurePiece.isSupportingBox(level, box, x0, x1, y, z): the whole row above the corridor's ceiling is solid, which is
// what a frame of posts and a beam needs.
[[nodiscard]] bool isSupportingBox(const Ctx& ctx, int x0, int x1, int y, int z) {
    for (int x = x0; x <= x1; ++x) {
        if (isAir(ctx, getBlock(ctx, x, y + 1, z))) return false;
    }
    return true;
}

// MineShaftCorridor.createChest: a rail with a chest minecart on it, on the corridor's floor where the space above is air and
// the space below is solid. (The minecart is an entity: Falcon writes the rail and no minecart, so the chest is absent.)
[[nodiscard]] bool createChest(Ctx& ctx, int x, int y, int z) {
    const int wx = worldX(ctx.piece, x, z), wy = worldY(ctx.piece, y), wz = worldZ(ctx.piece, x, z);
    if (!inside(ctx.chunk, wx, wy, wz)) return false;
    if (!isAir(ctx, ctx.target.block(wx, wy, wz)) || isAir(ctx, ctx.target.block(wx, wy - 1, wz))) return false;
    const Block rail = withProperty(ctx, "rail", "shape", ctx.dice.nextBoolean() ? "north_south" : "east_west");
    placeBlock(ctx, rail, x, y, z);
    return true;
}

// MineShaftCorridor.maybePlaceCobWeb / hasSturdyNeighbours
[[nodiscard]] bool hasSturdyNeighbours(const Ctx& ctx, int x, int y, int z, int count) {
    int wx = worldX(ctx.piece, x, z), wy = worldY(ctx.piece, y), wz = worldZ(ctx.piece, x, z);
    static constexpr int kSteps[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};  // Direction.values()
    int found = 0;
    for (const auto& step : kSteps) {
        wx += step[0];
        wy += step[1];
        wz += step[2];
        if (inside(ctx.chunk, wx, wy, wz) && isFaceSturdy(ctx, ctx.target.block(wx, wy, wz)) && ++found >= count) return true;
        wx -= step[0];
        wy -= step[1];
        wz -= step[2];
    }
    return false;
}

void maybePlaceCobWeb(Ctx& ctx, float probability, int x, int y, int z) {
    if (isInterior(ctx, x, y, z) && ctx.dice.nextFloat() < probability && hasSturdyNeighbours(ctx, x, y, z, 2)) {
        placeBlock(ctx, defaultState(ctx, "cobweb"), x, y, z);
    }
}

void fillColumnBetween(Ctx& ctx, Block state, int x, int z, int from, int to) {
    for (int y = from; y < to; ++y) {
        ctx.target.set(worldX(ctx.piece, x, z), worldY(ctx.piece, y), worldZ(ctx.piece, x, z), state);
    }
}

// MineShaftCorridor.fillPillarDownOrChainUp: from the floor plank the shaft hangs a wooden pillar down to the first block it
// can stand on, or a fence and a chain up to the ceiling it can hang from. Both walks read the world and each has a limit.
void fillPillarDownOrChainUp(Ctx& ctx, Block state, int x, int y, int z) {
    const int wx = worldX(ctx.piece, x, z), wz = worldZ(ctx.piece, x, z), baseY = worldY(ctx.piece, y);
    if (!inside(ctx.chunk, wx, baseY, wz)) return;
    bool down = true, up = true;
    for (int step = 1; down || up; ++step) {
        if (down) {
            const int wy = baseY - step;
            const Block at = ctx.target.block(wx, wy, wz);
            const bool replaceable = (isAir(ctx, at) || isLiquid(ctx, at) || ctx.registry.type(at).name == "glow_lichen" ||
                                      ctx.registry.type(at).name == "seagrass" || ctx.registry.type(at).name == "tall_seagrass") &&
                                     ctx.registry.type(at).name != "lava";
            if (!replaceable) {
                if (isFaceSturdy(ctx, at)) {
                    fillColumnBetween(ctx, state, x, z, baseY - step + 1, baseY);
                    return;
                }
            }
            down = step <= kMaxPillarHeight && replaceable;
        }
        if (up) {
            const int wy = baseY + step;
            const Block at = ctx.target.block(wx, wy, wz);
            const bool replaceable = isAir(ctx, at) || isLiquid(ctx, at) || ctx.registry.type(at).name == "glow_lichen" ||
                                     ctx.registry.type(at).name == "seagrass" || ctx.registry.type(at).name == "tall_seagrass";
            if (!replaceable) {
                if (isFaceSturdy(ctx, at)) {  // (canHangChainBelow: the block's own undersides hold a chain)
                    ctx.target.set(wx, baseY + 1, wz, ctx.blocks.fence);
                    fillColumnBetween(ctx, defaultState(ctx, "iron_chain"), x, z, baseY + 2, baseY + step);
                    return;
                }
            }
            up = step <= kMaxChainHeight && replaceable;
        }
    }
}

// MineShaftCorridor.placeDoubleLowerOrUpperSupport: the two floor planks at the ends of a section carry the pillars.
void placeDoubleLowerOrUpperSupport(Ctx& ctx, int x, int y, int z) {
    if (sameBlock(ctx, getBlock(ctx, x, y, z), ctx.blocks.planks)) fillPillarDownOrChainUp(ctx, ctx.blocks.wood, x, y, z);
    if (sameBlock(ctx, getBlock(ctx, x + 2, y, z), ctx.blocks.planks)) fillPillarDownOrChainUp(ctx, ctx.blocks.wood, x + 2, y, z);
}

// MineShaftCorridor.placeSupport: the pair of fence posts at the walls of a section, joined by a beam or by torches.
void placeSupport(Ctx& ctx, int x0, int y0, int z0, int x1, int y1) {
    if (!isSupportingBox(ctx, x0, x1, y1, z0)) return;
    const Block planks = ctx.blocks.planks;
    const Block fenceWest = ctx.registry.with(ctx.blocks.fence, "west", "true");
    const Block fenceEast = ctx.registry.with(ctx.blocks.fence, "east", "true");
    generateBox(ctx, x0, y0, z0, x0, y1 - 1, z0, fenceWest, ctx.caveAir, false);
    generateBox(ctx, x1, y0, z0, x1, y1 - 1, z0, fenceEast, ctx.caveAir, false);
    if (ctx.dice.nextInt(4) == 0) {
        generateBox(ctx, x0, y1, z0, x0, y1, z0, planks, ctx.caveAir, false);
        generateBox(ctx, x1, y1, z0, x1, y1, z0, planks, ctx.caveAir, false);
    } else {
        generateBox(ctx, x0, y1, z0, x1, y1, z0, planks, ctx.caveAir, false);
        maybeGenerateBlock(ctx, 0.05f, x0 + 1, y1, z0 - 1, withProperty(ctx, "wall_torch", "facing", "south"));
        maybeGenerateBlock(ctx, 0.05f, x0 + 1, y1, z0 + 1, withProperty(ctx, "wall_torch", "facing", "north"));
    }
}

// StructurePiece.setPlanksBlock: a floor plank, written straight into the world (no canBeReplaced and no turning), where the
// column is interior and the block it would sit under is not solid.
void setPlanksBlock(Ctx& ctx, Block state, int x, int y, int z) {
    if (!isInterior(ctx, x, y, z)) return;
    const int wx = worldX(ctx.piece, x, z), wy = worldY(ctx.piece, y), wz = worldZ(ctx.piece, x, z);
    if (isFaceSturdy(ctx, ctx.target.block(wx, wy, wz))) return;
    ctx.target.set(wx, wy, wz, state);
}

void corridorPostProcess(Ctx& ctx) {
    const MineshaftPiece& piece = ctx.piece;
    if (isInInvalidLocation(ctx)) return;
    const int last = piece.numSections * 5 - 1;
    const Block planks = ctx.blocks.planks;
    bool placedSpider = false;
    generateBox(ctx, 0, 0, 0, 2, 1, last, ctx.caveAir, ctx.caveAir, false);
    generateMaybeBox(ctx, 0.8f, 0, 2, 0, 2, 2, last, ctx.caveAir, ctx.caveAir, false, false);
    if (piece.spiderCorridor) generateMaybeBox(ctx, 0.6f, 0, 0, 0, 2, 1, last, defaultState(ctx, "cobweb"), ctx.caveAir, false, true);
    for (int section = 0; section < piece.numSections; ++section) {
        const int z = section * 5 + 2;
        placeSupport(ctx, 0, 0, z, 2, 2);
        maybePlaceCobWeb(ctx, 0.1f, 0, 2, z - 1);
        maybePlaceCobWeb(ctx, 0.1f, 2, 2, z - 1);
        maybePlaceCobWeb(ctx, 0.1f, 0, 2, z + 1);
        maybePlaceCobWeb(ctx, 0.1f, 2, 2, z + 1);
        maybePlaceCobWeb(ctx, 0.05f, 0, 2, z - 2);
        maybePlaceCobWeb(ctx, 0.05f, 2, 2, z - 2);
        maybePlaceCobWeb(ctx, 0.05f, 0, 2, z + 2);
        maybePlaceCobWeb(ctx, 0.05f, 2, 2, z + 2);
        if (ctx.dice.nextInt(100) == 0) (void)createChest(ctx, 2, 0, z - 1);
        if (ctx.dice.nextInt(100) == 0) (void)createChest(ctx, 0, 0, z + 1);
        // MineShaftCorridor's hasPlacedSpider is one flag per corridor; a chunk's generation is this side of one pass, so it is
        // kept here and the game's flag (which lives on with the piece) is not carried between chunks.
        if (piece.spiderCorridor && !placedSpider) {
            const int y = z - 1 + ctx.dice.nextInt(3);
            if (inside(ctx.chunk, worldX(piece, 1, y), worldY(piece, 0), worldZ(piece, 1, y)) && isInterior(ctx, 1, 0, y)) {
                // (the game writes the spawner's block entity with the cave spider in it; Falcon writes the block only)
                ctx.target.set(worldX(piece, 1, y), worldY(piece, 0), worldZ(piece, 1, y), defaultState(ctx, "spawner"));
                placedSpider = true;
            }
        }
    }
    for (int x = 0; x <= 2; ++x) {
        for (int z = 0; z <= last; ++z) setPlanksBlock(ctx, planks, x, -1, z);
    }
    placeDoubleLowerOrUpperSupport(ctx, 0, -1, 2);
    if (piece.numSections > 1) placeDoubleLowerOrUpperSupport(ctx, 0, -1, last - 2);
    if (piece.hasRails) {
        const Block rail = withProperty(ctx, "rail", "shape", "north_south");
        for (int i = 0; i <= last; ++i) {
            const Block under = getBlock(ctx, 1, -1, i);
            if (!isAir(ctx, under) && isSolidRender(ctx, under)) {
                maybeGenerateBlock(ctx, isInterior(ctx, 1, 0, i) ? 0.7f : 0.9f, 1, 0, i, rail);
            }
        }
    }
}

// ---- MineShaftCrossing ----------------------------------------------------------------------------------------------------

// MineShaftCrossing.placeSupportPillar: a post up to the block above, where that block is solid.
void placeSupportPillar(Ctx& ctx, int x, int y0, int z, int y1) {
    if (!isAir(ctx, getBlock(ctx, x, y1 + 1, z))) generateBox(ctx, x, y0, z, x, y1, z, ctx.blocks.planks, ctx.caveAir, false);
}

void crossingPostProcess(Ctx& ctx) {
    const MineshaftPiece& piece = ctx.piece;
    if (isInInvalidLocation(ctx)) return;
    const Block planks = ctx.blocks.planks;
    if (piece.isTwoFloored) {
        generateBox(ctx, piece.x0 + 1, piece.y0, piece.z0, piece.x1 - 1, piece.y0 + 2, piece.z1, ctx.caveAir, ctx.caveAir, false);
        generateBox(ctx, piece.x0, piece.y0, piece.z0 + 1, piece.x1, piece.y0 + 2, piece.z1 - 1, ctx.caveAir, ctx.caveAir, false);
        generateBox(ctx, piece.x0 + 1, piece.y1 - 2, piece.z0, piece.x1 - 1, piece.y1, piece.z1, ctx.caveAir, ctx.caveAir, false);
        generateBox(ctx, piece.x0, piece.y1 - 2, piece.z0 + 1, piece.x1, piece.y1, piece.z1 - 1, ctx.caveAir, ctx.caveAir, false);
    } else {
        generateBox(ctx, piece.x0 + 1, piece.y0, piece.z0, piece.x1 - 1, piece.y1, piece.z1, ctx.caveAir, ctx.caveAir, false);
        generateBox(ctx, piece.x0, piece.y0, piece.z0 + 1, piece.x1, piece.y1, piece.z1 - 1, ctx.caveAir, ctx.caveAir, false);
    }
    placeSupportPillar(ctx, piece.x0 + 1, piece.y0, piece.z0 + 1, piece.y1);
    placeSupportPillar(ctx, piece.x0 + 1, piece.y0, piece.z1 - 1, piece.y1);
    placeSupportPillar(ctx, piece.x1 - 1, piece.y0, piece.z0 + 1, piece.y1);
    placeSupportPillar(ctx, piece.x1 - 1, piece.y0, piece.z1 - 1, piece.y1);
    for (int x = piece.x0; x <= piece.x1; ++x) {
        for (int z = piece.z0; z <= piece.z1; ++z) setPlanksBlock(ctx, planks, x, piece.y0 - 1, z);
    }
}

// ---- MineShaftStairs -------------------------------------------------------------------------------------------------------

void stairsPostProcess(Ctx& ctx) {
    if (isInInvalidLocation(ctx)) return;
    generateBox(ctx, 0, 5, 0, 2, 7, 1, ctx.caveAir, ctx.caveAir, false);
    generateBox(ctx, 0, 0, 7, 2, 2, 8, ctx.caveAir, ctx.caveAir, false);
    for (int i = 0; i < 5; ++i) {
        generateBox(ctx, 0, 5 - i - (i < 4 ? 1 : 0), 2 + i, 2, 7 - i, 2 + i, ctx.caveAir, ctx.caveAir, false);
    }
}

}  // namespace

// ---- the state a piece turns (BlockState.mirror + BlockState.rotate) -------------------------------------------------------

namespace {

// BaseRailBlock.mirror(Mirror.LEFT_RIGHT): the z axis flipped.
[[nodiscard]] std::string_view mirrorRailShapeLeftRight(std::string_view shape) {
    if (shape == "ascending_north") return "ascending_south";
    if (shape == "ascending_south") return "ascending_north";
    if (shape == "south_east") return "north_east";
    if (shape == "south_west") return "north_west";
    if (shape == "north_west") return "south_west";
    if (shape == "north_east") return "south_east";
    return shape;  // north_south and east_west do not change
}

// BaseRailBlock.rotate, a quarter turn clockwise (Rotation.CLOCKWISE_90).
[[nodiscard]] std::string_view rotateRailShapeClockwise(std::string_view shape) {
    if (shape == "north_south") return "east_west";
    if (shape == "east_west") return "north_south";
    if (shape == "ascending_east") return "ascending_south";
    if (shape == "ascending_west") return "ascending_north";
    if (shape == "ascending_north") return "ascending_east";
    if (shape == "ascending_south") return "ascending_west";
    if (shape == "south_east") return "south_west";
    if (shape == "south_west") return "north_west";
    if (shape == "north_west") return "north_east";
    if (shape == "north_east") return "south_east";
    return shape;
}

}  // namespace

Block rotateStructureState(const BlockRegistry& registry, Block state, int rotation, bool mirrorZ) {
    Block out = state;
    if (registry.isAir(out)) return out;
    if (mirrorZ) {
        // Mirror.LEFT_RIGHT flips the z axis: a facing on that axis turns round, a fence's or a wall's north and south
        // connectors swap, and a rail's shape mirrors (BlockState.mirror; CrossCollisionBlock.mirror; BaseRailBlock.mirror).
        if (const std::string_view facing = registry.get(out, "facing"); facing == "north") out = registry.with(out, "facing", "south");
        else if (facing == "south") out = registry.with(out, "facing", "north");
        if (const std::string_view north = registry.get(out, "north"); !north.empty()) {
            const std::string_view south = registry.get(out, "south");
            out = registry.with(out, "north", south);
            out = registry.with(out, "south", north);
        }
        if (const std::string_view shape = registry.get(out, "shape"); !shape.empty()) {
            const std::string_view mirrored = mirrorRailShapeLeftRight(shape);
            if (mirrored != shape) out = registry.with(out, "shape", mirrored);
        }
    }
    out = rotateBlockState(registry, out, rotation);
    if ((rotation & 3) != 0) {
        if (const std::string_view shape = registry.get(out, "shape"); !shape.empty()) {
            const std::string_view turned = rotateRailShapeClockwise(shape);
            if (turned != shape) out = registry.with(out, "shape", turned);
        }
    }
    return out;
}

void placeMineshaftPiece(const MineshaftPiece& piece, MineshaftType type, const MineshaftBlocks& blocks, const BlockRegistry& registry, const MineshaftBox& chunkBox,
                         MineshaftTarget& target, MineshaftDice& dice) {
    Ctx ctx{piece, type, blocks, registry, chunkBox, target, dice, registry.find("cave_air").value_or(Block::Air)};
    switch (piece.kind) {
        case MineshaftPiece::Kind::Room: roomPostProcess(ctx); break;
        case MineshaftPiece::Kind::Corridor: corridorPostProcess(ctx); break;
        case MineshaftPiece::Kind::Crossing: crossingPostProcess(ctx); break;
        case MineshaftPiece::Kind::Stairs: stairsPostProcess(ctx); break;
    }
}

}  // namespace falcon::worldgen
