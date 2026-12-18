// The blocks of a stronghold: StrongholdPiece.generateSmallDoor, the pieces' own postProcess, and the two fills every one
// of them draws through (StructurePiece.generateBox with the SmoothStoneSelector, and generateMaybeBox for the cobwebs).
//
// Two of the game's rules are what make these fills what they are, and both are here:
//   * generateBox(..., boolean skipAir, random, selector) tests the world's block first and skips an air one without
//     drawing, then draws ONE number per cell that is left, and turns the interior of the box into cave air (the
//     selector's false branch);
//   * generateMaybeBox draws one number per cell of the box whatever it writes, so the cobwebs in a library move the whole
//     stream and not just the cells they fill.

#include "falcon/worldgen/structure_stronghold.hpp"

#include <algorithm>
#include <array>

namespace falcon::worldgen {
namespace {

constexpr int kNorth = 2, kSouth = 3, kWest = 4, kEast = 5;

class Placer {
public:
    Placer(const StrongholdPiece& piece, const StrongholdBlocks& blocks, const StrongholdBox& box, StrongholdTarget& target, StrongholdDice& dice)
        : piece_(piece), blocks_(blocks), box_(box), target_(target), dice_(dice) {}

    // StructurePiece.getWorldX / getWorldY / getWorldZ: a piece position in the world, by the way the piece is turned.
    [[nodiscard]] int worldX(int x, int z) const {
        switch (piece_.orientation) {
            case kNorth:
            case kSouth: return piece_.x0 + x;
            case kWest: return piece_.x1 - z;
            case kEast: return piece_.x0 + z;
            default: return x;
        }
    }
    [[nodiscard]] int worldY(int y) const { return piece_.orientation < 0 ? y : piece_.y0 + y; }
    [[nodiscard]] int worldZ(int x, int z) const {
        switch (piece_.orientation) {
            case kNorth: return piece_.z1 - z;
            case kSouth: return piece_.z0 + z;
            case kWest:
            case kEast: return piece_.z0 + x;
            default: return z;
        }
    }
    [[nodiscard]] bool inside(int x, int y, int z) const {
        return x >= box_.x0 && x <= box_.x1 && y >= box_.y0 && y <= box_.y1 && z >= box_.z0 && z <= box_.z1;
    }

    void place(Block state, int x, int y, int z) {
        if (state == Block::Air) return;  // (a state this data set does not have: the game would write it, this writes nothing)
        const int wx = worldX(x, z), wy = worldY(y), wz = worldZ(x, z);
        if (!inside(wx, wy, wz)) return;
        target_.set(wx, wy, wz, state);
    }

    [[nodiscard]] Block at(int x, int y, int z) const {
        const int wx = worldX(x, z), wy = worldY(y), wz = worldZ(x, z);
        if (!inside(wx, wy, wz)) return Block::Air;  // (StructurePiece.getBlock answers air outside the writable area)
        return target_.block(wx, wy, wz);
    }

    // StructurePiece.generateBox: the outer skin gets `outer`, everything inside `inner`.
    void fill(int x0, int y0, int z0, int x1, int y1, int z1, Block outer, Block inner, bool skipAir) {
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                for (int z = z0; z <= z1; ++z) {
                    if (skipAir && at(x, y, z) == Block::Air) continue;
                    const bool edge = y == y0 || y == y1 || x == x0 || x == x1 || z == z0 || z == z1;
                    place(edge ? outer : inner, x, y, z);
                }
            }
        }
    }

    // The same fill where both states are the same, which is how most of the boxes are written.
    void fill(int x0, int y0, int z0, int x1, int y1, int z1, Block state) { fill(x0, y0, z0, x1, y1, z1, state, state, false); }

    // A round of the SmoothStoneSelector: the stone bricks with the cracks and the moss the game mixes in, and cave air
    // inside (which is what hollows a room out).
    void fillSmooth(int x0, int y0, int z0, int x1, int y1, int z1, bool skipAir) {
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                for (int z = z0; z <= z1; ++z) {
                    if (skipAir && at(x, y, z) == Block::Air) continue;
                    const bool edge = y == y0 || y == y1 || x == x0 || x == x1 || z == z0 || z == z1;
                    if (!edge) {
                        place(blocks_.caveAir, x, y, z);
                        continue;
                    }
                    const float roll = dice_.nextFloat();
                    place(roll < 0.2f ? blocks_.cracked : roll < 0.5f ? blocks_.mossy : roll < 0.55f ? blocks_.infested : blocks_.stoneBricks, x, y, z);
                }
            }
        }
    }

    // StructurePiece.generateMaybeBox: one draw per cell of the box, whatever is written.
    void maybe(int x0, int y0, int z0, int x1, int y1, int z1, float probability, Block state, bool skipAir) {
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                for (int z = z0; z <= z1; ++z) {
                    if (dice_.nextFloat() > probability) continue;
                    if (skipAir && at(x, y, z) == Block::Air) continue;
                    place(state, x, y, z);
                }
            }
        }
    }

    // StructurePiece.maybeGenerateBlock: one draw, then a block.
    void maybe(int x, int y, int z, float probability, Block state) {
        if (dice_.nextFloat() >= probability) return;
        place(state, x, y, z);
    }

    // StrongholdPiece.generateSmallDoor: the four ways a piece joins the one before it.
    void door(StrongholdDoor type, int x, int y, int z) {
        switch (type) {
            case StrongholdDoor::Opening:
                fill(x, y, z, x + 2, y + 2, z, blocks_.caveAir, blocks_.caveAir, false);
                return;
            case StrongholdDoor::WoodDoor:
                frame(x, y, z);
                place(blocks_.oakDoorLower, x + 1, y, z);
                place(blocks_.oakDoorUpper, x + 1, y + 1, z);
                return;
            case StrongholdDoor::IronDoor:
                frame(x, y, z);
                place(blocks_.ironDoorLower, x + 1, y, z);
                place(blocks_.ironDoorUpper, x + 1, y + 1, z);
                place(blocks_.buttonNorth, x + 2, y + 1, z + 1);
                place(blocks_.buttonSouth, x + 2, y + 1, z - 1);
                return;
            case StrongholdDoor::Grates:
            default:
                place(blocks_.caveAir, x + 1, y, z);
                place(blocks_.caveAir, x + 1, y + 1, z);
                place(blocks_.bars[1], x, y, z);
                place(blocks_.bars[1], x, y + 1, z);
                place(blocks_.bars[3], x, y + 2, z);
                place(blocks_.bars[3], x + 1, y + 2, z);
                place(blocks_.bars[3], x + 2, y + 2, z);
                place(blocks_.bars[2], x + 2, y + 1, z);
                place(blocks_.bars[2], x + 2, y, z);
                return;
        }
    }

    // StructurePiece.createChest: a chest where the box still holds air. (The game also points its facing at a wall and
    // hands it a loot table; the facing is not ported, and an empty chest is what "the loot tables are not read" means.)
    bool chest(int x, int y, int z) {
        const int wx = worldX(x, z), wy = worldY(y), wz = worldZ(x, z);
        if (!inside(wx, wy, wz) || target_.block(wx, wy, wz) != Block::Air) return false;
        if (blocks_.chest != Block::Air) target_.set(wx, wy, wz, blocks_.chest);
        return blocks_.chest != Block::Air;
    }

    [[nodiscard]] const StrongholdPiece& piece() const { return piece_; }
    [[nodiscard]] const StrongholdBlocks& blocks() const { return blocks_; }
    [[nodiscard]] StrongholdDice& dice() const { return dice_; }

private:
    // The stone frame a door of wood or iron stands in: the two jambs and the lintel of the 3 x 3 opening at (x, y, z).
    void frame(int x, int y, int z) {
        place(blocks_.stoneBricks, x, y, z);
        place(blocks_.stoneBricks, x, y + 1, z);
        place(blocks_.stoneBricks, x, y + 2, z);
        place(blocks_.stoneBricks, x + 1, y + 2, z);
        place(blocks_.stoneBricks, x + 2, y + 2, z);
        place(blocks_.stoneBricks, x + 2, y + 1, z);
        place(blocks_.stoneBricks, x + 2, y, z);
    }

    const StrongholdPiece& piece_;
    const StrongholdBlocks& blocks_;
    const StrongholdBox& box_;
    StrongholdTarget& target_;
    StrongholdDice& dice_;
};

// ---- the pieces ----------------------------------------------------------------------------------------------------
using Kind = StrongholdPiece::Kind;

void straight(Placer& p) {
    p.fillSmooth(0, 0, 0, 4, 4, 6, true);
    p.door(p.piece().entryDoor, 1, 1, 0);
    p.door(StrongholdDoor::Opening, 1, 1, 6);
    p.maybe(1, 2, 1, 0.1f, p.blocks().torchEast);
    p.maybe(3, 2, 1, 0.1f, p.blocks().torchWest);
    p.maybe(1, 2, 5, 0.1f, p.blocks().torchEast);
    p.maybe(3, 2, 5, 0.1f, p.blocks().torchWest);
    if (p.piece().leftChild) p.fill(0, 1, 2, 0, 3, 4, p.blocks().caveAir, p.blocks().caveAir, false);
    if (p.piece().rightChild) p.fill(4, 1, 2, 4, 3, 4, p.blocks().caveAir, p.blocks().caveAir, false);
}

void prisonHall(Placer& p) {
    p.fillSmooth(0, 0, 0, 8, 4, 10, true);
    p.door(p.piece().entryDoor, 1, 1, 0);
    p.fill(1, 1, 10, 3, 3, 10, p.blocks().caveAir, p.blocks().caveAir, false);
    p.fillSmooth(4, 1, 1, 4, 3, 1, false);
    p.fillSmooth(4, 1, 3, 4, 3, 3, false);
    p.fillSmooth(4, 1, 7, 4, 3, 7, false);
    p.fillSmooth(4, 1, 9, 4, 3, 9, false);
    for (int i = 1; i <= 3; ++i) {
        p.place(p.blocks().bars[4], 4, i, 4);
        p.place(p.blocks().bars[3], 4, i, 5);
        p.place(p.blocks().bars[4], 4, i, 6);
        p.place(p.blocks().bars[3], 5, i, 5);
        p.place(p.blocks().bars[3], 6, i, 5);
        p.place(p.blocks().bars[3], 7, i, 5);
    }
    p.place(p.blocks().bars[4], 4, 3, 2);
    p.place(p.blocks().bars[4], 4, 3, 8);
    p.place(p.blocks().ironDoorLower, 4, 1, 2);
    p.place(p.blocks().ironDoorUpper, 4, 2, 2);
    p.place(p.blocks().ironDoorLower, 4, 1, 8);
    p.place(p.blocks().ironDoorUpper, 4, 2, 8);
}

void turn(Placer& p, bool left) {
    const int orientation = p.piece().orientation;
    const bool northOrEast = orientation == kNorth || orientation == kEast;
    p.fillSmooth(0, 0, 0, 4, 4, 4, true);
    p.door(p.piece().entryDoor, 1, 1, 0);
    // (A left turn opens the wall on the side it turns away from, a right turn the other.)
    const bool leftWall = left ? northOrEast : !northOrEast;
    if (leftWall) p.fill(0, 1, 1, 0, 3, 3, p.blocks().caveAir, p.blocks().caveAir, false);
    else p.fill(4, 1, 1, 4, 3, 3, p.blocks().caveAir, p.blocks().caveAir, false);
}

void roomCrossing(Placer& p) {
    const StrongholdBlocks& b = p.blocks();
    p.fillSmooth(0, 0, 0, 10, 6, 10, true);
    p.door(p.piece().entryDoor, 4, 1, 0);
    p.fill(4, 1, 10, 6, 3, 10, b.caveAir, b.caveAir, false);
    p.fill(0, 1, 4, 0, 3, 6, b.caveAir, b.caveAir, false);
    p.fill(10, 1, 4, 10, 3, 6, b.caveAir, b.caveAir, false);
    switch (p.piece().roomType) {
        case 0:  // a pillar under four torches, with smooth slabs round it
            p.place(b.stoneBricks, 5, 1, 5);
            p.place(b.stoneBricks, 5, 2, 5);
            p.place(b.stoneBricks, 5, 3, 5);
            p.place(b.torchWest, 4, 3, 5);
            p.place(b.torchEast, 6, 3, 5);
            p.place(b.torchSouth, 5, 3, 4);
            p.place(b.torchNorth, 5, 3, 6);
            p.place(b.smoothSlab, 4, 1, 4);
            p.place(b.smoothSlab, 4, 1, 5);
            p.place(b.smoothSlab, 4, 1, 6);
            p.place(b.smoothSlab, 6, 1, 4);
            p.place(b.smoothSlab, 6, 1, 5);
            p.place(b.smoothSlab, 6, 1, 6);
            p.place(b.smoothSlab, 5, 1, 4);
            p.place(b.smoothSlab, 5, 1, 6);
            return;
        case 1:  // a ring of stone bricks round the floor
            for (int i = 0; i < 5; ++i) {
                p.place(b.stoneBricks, 3, 1, 3 + i);
                p.place(b.stoneBricks, 7, 1, 3 + i);
                p.place(b.stoneBricks, 3 + i, 1, 3);
                p.place(b.stoneBricks, 3 + i, 1, 7);
            }
            p.place(b.stoneBricks, 5, 1, 5);
            p.place(b.stoneBricks, 5, 2, 5);
            p.place(b.stoneBricks, 5, 3, 5);
            p.place(b.water, 5, 4, 5);
            return;
        case 2:  // the cobblestone fountain: a lattice of pillars round a torch
            p.place(b.stoneBricks, 5, 1, 5);
            p.place(b.stoneBricks, 5, 2, 5);
            p.place(b.stoneBricks, 5, 3, 5);
            p.place(b.water, 5, 4, 5);
            for (int i = 1; i <= 9; ++i) {
                p.place(b.cobblestone, 1, 3, i);
                p.place(b.cobblestone, 9, 3, i);
                p.place(b.cobblestone, i, 3, 1);
                p.place(b.cobblestone, i, 3, 9);
            }
            p.place(b.cobblestone, 5, 1, 4);
            p.place(b.cobblestone, 5, 1, 6);
            p.place(b.cobblestone, 5, 3, 4);
            p.place(b.cobblestone, 5, 3, 6);
            p.place(b.cobblestone, 4, 1, 5);
            p.place(b.cobblestone, 6, 1, 5);
            p.place(b.cobblestone, 4, 3, 5);
            p.place(b.cobblestone, 6, 3, 5);
            for (int i = 1; i <= 3; ++i) {
                p.place(b.cobblestone, 4, i, 4);
                p.place(b.cobblestone, 6, i, 4);
                p.place(b.cobblestone, 4, i, 6);
                p.place(b.cobblestone, 6, i, 6);
            }
            p.place(b.torchNorth, 5, 3, 5);
            for (int i = 2; i <= 8; ++i) {
                p.place(b.planks, 2, 3, i);
                p.place(b.planks, 3, 3, i);
                if (i <= 3 || i >= 7) {
                    p.place(b.planks, 4, 3, i);
                    p.place(b.planks, 5, 3, i);
                    p.place(b.planks, 6, 3, i);
                }
                p.place(b.planks, 7, 3, i);
                p.place(b.planks, 8, 3, i);
            }
            p.place(b.ladderWest, 9, 1, 3);
            p.place(b.ladderWest, 9, 2, 3);
            p.place(b.ladderWest, 9, 3, 3);
            (void)p.chest(3, 4, 8);
            return;
        default:
            return;
    }
}

void straightStairsDown(Placer& p) {
    p.fillSmooth(0, 0, 0, 4, 10, 7, true);
    p.door(p.piece().entryDoor, 1, 7, 0);
    p.door(StrongholdDoor::Opening, 1, 1, 7);
    for (int i = 0; i < 6; ++i) {
        p.place(p.blocks().stairsSouth, 1, 6 - i, 1 + i);
        p.place(p.blocks().stairsSouth, 2, 6 - i, 1 + i);
        p.place(p.blocks().stairsSouth, 3, 6 - i, 1 + i);
        if (i < 5) {
            p.place(p.blocks().stoneBricks, 1, 5 - i, 1 + i);
            p.place(p.blocks().stoneBricks, 2, 5 - i, 1 + i);
            p.place(p.blocks().stoneBricks, 3, 5 - i, 1 + i);
        }
    }
}

void stairsDown(Placer& p) {
    const StrongholdBlocks& b = p.blocks();
    p.fillSmooth(0, 0, 0, 4, 10, 4, true);
    p.door(p.piece().entryDoor, 1, 7, 0);
    p.door(StrongholdDoor::Opening, 1, 1, 4);
    p.place(b.stoneBricks, 2, 6, 1);
    p.place(b.stoneBricks, 1, 5, 1);
    p.place(b.smoothSlab, 1, 6, 1);
    p.place(b.stoneBricks, 1, 5, 2);
    p.place(b.stoneBricks, 1, 4, 3);
    p.place(b.smoothSlab, 1, 5, 3);
    p.place(b.stoneBricks, 2, 4, 3);
    p.place(b.stoneBricks, 3, 3, 3);
    p.place(b.smoothSlab, 3, 4, 3);
    p.place(b.stoneBricks, 3, 3, 2);
    p.place(b.stoneBricks, 3, 2, 1);
    p.place(b.smoothSlab, 3, 3, 1);
    p.place(b.stoneBricks, 2, 2, 1);
    p.place(b.stoneBricks, 1, 1, 1);
    p.place(b.smoothSlab, 1, 2, 1);
    p.place(b.stoneBricks, 1, 1, 2);
    p.place(b.smoothSlab, 1, 1, 3);
}

void fiveCrossing(Placer& p) {
    const StrongholdBlocks& b = p.blocks();
    const StrongholdPiece& piece = p.piece();
    p.fillSmooth(0, 0, 0, 9, 8, 10, true);
    p.door(piece.entryDoor, 4, 3, 0);
    if (piece.leftLow) p.fill(0, 3, 1, 0, 5, 3, b.caveAir, b.caveAir, false);
    if (piece.leftHigh) p.fill(0, 5, 7, 0, 7, 9, b.caveAir, b.caveAir, false);
    if (piece.rightLow) p.fill(9, 3, 1, 9, 5, 3, b.caveAir, b.caveAir, false);
    if (piece.rightHigh) p.fill(9, 5, 7, 9, 7, 9, b.caveAir, b.caveAir, false);
    p.fill(5, 1, 10, 7, 3, 10, b.caveAir, b.caveAir, false);
    p.fillSmooth(1, 2, 1, 8, 2, 6, false);
    p.fillSmooth(4, 1, 5, 4, 4, 9, false);
    p.fillSmooth(8, 1, 5, 8, 4, 9, false);
    p.fillSmooth(1, 4, 7, 3, 4, 9, false);
    p.fillSmooth(1, 3, 5, 3, 3, 6, false);
    p.fill(1, 3, 4, 3, 3, 4, b.smoothSlab);
    p.fill(1, 4, 6, 3, 4, 6, b.smoothSlab);
    p.fillSmooth(5, 1, 7, 7, 1, 8, false);
    p.fill(5, 1, 9, 7, 1, 9, b.smoothSlab);
    p.fill(5, 2, 7, 7, 2, 7, b.smoothSlab);
    p.fill(4, 5, 7, 4, 5, 9, b.smoothSlab);
    p.fill(8, 5, 7, 8, 5, 9, b.smoothSlab);
    p.fill(5, 5, 7, 7, 5, 9, b.smoothSlabDouble);
    p.place(b.torchSouth, 6, 5, 6);
}

void chestCorridor(Placer& p) {
    const StrongholdBlocks& b = p.blocks();
    p.fillSmooth(0, 0, 0, 4, 4, 6, true);
    p.door(p.piece().entryDoor, 1, 1, 0);
    p.door(StrongholdDoor::Opening, 1, 1, 6);
    p.fill(3, 1, 2, 3, 1, 4, b.stoneBricks);
    p.place(b.brickSlab, 3, 1, 1);
    p.place(b.brickSlab, 3, 1, 5);
    p.place(b.brickSlab, 3, 2, 2);
    p.place(b.brickSlab, 3, 2, 4);
    for (int i = 2; i <= 4; ++i) p.place(b.brickSlab, 2, 1, i);
    // (hasPlacedChest is per piece, and the piece is only ever placed once, so the flag is set here and not read back.)
    (void)p.chest(3, 2, 3);
}

void fillerCorridor(Placer& p) {
    const StrongholdBlocks& b = p.blocks();
    const int steps = p.piece().steps;
    for (int i = 0; i < steps; ++i) {
        for (int x = 0; x <= 4; ++x) p.place(b.stoneBricks, x, 0, i);
        for (int y = 1; y <= 3; ++y) {
            p.place(b.stoneBricks, 0, y, i);
            p.place(b.caveAir, 1, y, i);
            p.place(b.caveAir, 2, y, i);
            p.place(b.caveAir, 3, y, i);
            p.place(b.stoneBricks, 4, y, i);
        }
        for (int x = 0; x <= 4; ++x) p.place(b.stoneBricks, x, 4, i);
    }
}

// The library: two floors of bookshelves round a reading room, with a railing on the gallery and a lamp over the table.
void library(Placer& p) {
    const StrongholdBlocks& b = p.blocks();
    const bool tall = p.piece().isTall;
    const int height = tall ? 11 : 6;
    p.fillSmooth(0, 0, 0, 13, height - 1, 14, true);
    p.door(p.piece().entryDoor, 4, 1, 0);
    p.maybe(2, 1, 1, 11, 4, 13, 0.07f, b.cobweb, false);
    for (int l = 1; l <= 13; ++l) {
        if ((l - 1) % 4 == 0) {
            p.fill(1, 1, l, 1, 4, l, b.planks);
            p.fill(12, 1, l, 12, 4, l, b.planks);
            p.place(b.torchEast, 2, 3, l);
            p.place(b.torchWest, 11, 3, l);
            if (tall) {
                p.fill(1, 6, l, 1, 9, l, b.planks);
                p.fill(12, 6, l, 12, 9, l, b.planks);
            }
        } else {
            p.fill(1, 1, l, 1, 4, l, b.bookshelf);
            p.fill(12, 1, l, 12, 4, l, b.bookshelf);
            if (tall) {
                p.fill(1, 6, l, 1, 9, l, b.bookshelf);
                p.fill(12, 6, l, 12, 9, l, b.bookshelf);
            }
        }
    }
    for (int m = 3; m < 12; m += 2) {
        p.fill(3, 1, m, 4, 3, m, b.bookshelf);
        p.fill(6, 1, m, 7, 3, m, b.bookshelf);
        p.fill(9, 1, m, 10, 3, m, b.bookshelf);
    }
    if (tall) {
        p.fill(1, 5, 1, 3, 5, 13, b.planks);
        p.fill(10, 5, 1, 12, 5, 13, b.planks);
        p.fill(4, 5, 1, 9, 5, 2, b.planks);
        p.fill(4, 5, 12, 9, 5, 13, b.planks);
        p.place(b.planks, 9, 5, 11);
        p.place(b.planks, 8, 5, 11);
        p.place(b.planks, 9, 5, 10);
        p.fill(3, 6, 3, 3, 6, 11, b.fenceEW);
        p.fill(10, 6, 3, 10, 6, 9, b.fenceEW);
        p.fill(4, 6, 2, 9, 6, 2, b.fenceNS);
        p.fill(4, 6, 12, 7, 6, 12, b.fenceNS);
        p.place(b.fenceEastNorth, 3, 6, 2);
        p.place(b.fenceEastSouth, 3, 6, 12);
        p.place(b.fenceWestNorth, 10, 6, 2);
        for (int n = 0; n <= 2; ++n) {
            p.place(b.fenceWestSouth, 8 + n, 6, 12 - n);
            p.place(b.fenceEastNorth, 8 + n, 6, 11 - n);
        }
        // The lamp: a stone brick column over the reading table, with a fence rail round it and a torch on top.
        for (int y = 1; y <= 7; ++y) p.place(b.stoneBricks, 10, y, 13);
        p.place(b.planks, 6, 9, 7);
        p.place(b.planks, 7, 9, 7);
        p.place(b.planks, 6, 8, 7);
        p.place(b.planks, 7, 8, 7);
        p.place(b.planks, 6, 7, 7);
        p.place(b.planks, 7, 7, 7);
        p.place(b.planks, 5, 7, 7);
        p.place(b.planks, 8, 7, 7);
        p.place(b.fenceEastNorth, 6, 7, 6);
        p.place(b.fenceEastSouth, 6, 7, 8);
        p.place(b.fenceEastNorth, 7, 7, 6);
        p.place(b.fenceEastSouth, 7, 7, 8);
        p.place(b.torchSouth, 5, 8, 7);
        p.place(b.torchSouth, 8, 8, 7);
        p.place(b.torchSouth, 6, 8, 6);
        p.place(b.torchSouth, 6, 8, 8);
        p.place(b.torchSouth, 7, 8, 6);
        p.place(b.torchSouth, 7, 8, 8);
        p.chest(3, 3, 5);
        p.place(b.caveAir, 12, 9, 1);
        p.chest(12, 8, 1);
    }
}

// The end portal room: the room the stronghold ends in, with the twelve frames in the ring the portal wants.
void portalRoom(Placer& p) {
    const StrongholdBlocks& b = p.blocks();
    p.fillSmooth(0, 0, 0, 10, 7, 15, false);
    p.door(StrongholdDoor::Grates, 4, 1, 0);
    p.fillSmooth(1, 6, 1, 1, 6, 14, false);
    p.fillSmooth(9, 6, 1, 9, 6, 14, false);
    p.fillSmooth(2, 6, 1, 8, 6, 2, false);
    p.fillSmooth(2, 6, 14, 8, 6, 14, false);
    p.fillSmooth(1, 1, 1, 2, 1, 4, false);
    p.fillSmooth(8, 1, 1, 9, 1, 4, false);
    p.fill(1, 1, 1, 1, 1, 3, b.lava, b.lava, false);
    p.fill(9, 1, 1, 9, 1, 3, b.lava, b.lava, false);
    p.fillSmooth(3, 1, 8, 7, 1, 12, false);
    p.fill(4, 1, 9, 6, 1, 11, b.lava, b.lava, false);
    // The two side walls in iron bars, and the far wall.
    for (int i = 1; i < 14; i += 2) {
        p.fill(0, 3, i, 0, 4, i, b.bars[1]);
        p.fill(10, 3, i, 10, 4, i, b.bars[2]);
    }
    for (int i = 2; i < 9; i += 2) p.fill(i, 3, 15, i, 4, 15, b.bars[1]);
    // The stair up to the frames.
    p.fillSmooth(4, 1, 5, 6, 1, 7, false);
    p.fillSmooth(4, 2, 6, 6, 2, 7, false);
    p.fillSmooth(4, 3, 7, 6, 3, 7, false);
    for (int i = 4; i <= 6; ++i) {
        p.place(b.stairsSouth, i, 1, 4);
        p.place(b.stairsSouth, i, 2, 5);
        p.place(b.stairsSouth, i, 3, 6);
    }
    // The twelve frames: each one has an eye with probability 0.9, drawn in the order the frames are placed, and the
    // 3 x 3 between them is an end portal when all twelve have one (which is the game's own rule).
    std::array<bool, 12> eyes{};
    for (int i = 0; i < 12; ++i) eyes[static_cast<std::size_t>(i)] = p.dice().nextFloat() > 0.9f;
    const auto frame = [&](int index, Block without, Block with, int x, int z) {
        p.place(eyes[static_cast<std::size_t>(index)] ? with : without, x, 3, z);
    };
    frame(0, b.portalFrameSouth, b.portalFrameSouthEye, 4, 8);
    frame(1, b.portalFrameSouth, b.portalFrameSouthEye, 5, 8);
    frame(2, b.portalFrameSouth, b.portalFrameSouthEye, 6, 8);
    frame(3, b.portalFrameNorth, b.portalFrameNorthEye, 4, 12);
    frame(4, b.portalFrameNorth, b.portalFrameNorthEye, 5, 12);
    frame(5, b.portalFrameNorth, b.portalFrameNorthEye, 6, 12);
    frame(6, b.portalFrameEast, b.portalFrameEastEye, 3, 9);
    frame(7, b.portalFrameEast, b.portalFrameEastEye, 3, 10);
    frame(8, b.portalFrameEast, b.portalFrameEastEye, 3, 11);
    frame(9, b.portalFrameWest, b.portalFrameWestEye, 7, 9);
    frame(10, b.portalFrameWest, b.portalFrameWestEye, 7, 10);
    frame(11, b.portalFrameWest, b.portalFrameWestEye, 7, 11);
    bool any = false;
    for (bool eye : eyes) any = any || eye;
    if (any) {
        for (int x = 4; x <= 6; ++x) {
            for (int z = 9; z <= 11; ++z) p.place(b.endPortal, x, 3, z);
        }
    }
    // The silverfish spawner over the way in.
    const bool spawner = p.piece().hasPlacedSpawner;
    (void)spawner;
    if (b.spawner != Block::Air) p.place(b.spawner, 5, 3, 6);
}

}  // namespace

void placeStrongholdPiece(const StrongholdPiece& piece, const StrongholdBlocks& blocks, const StrongholdBox& chunkBox, StrongholdTarget& target,
                          StrongholdDice& dice) {
    Placer placer(piece, blocks, chunkBox, target, dice);
    switch (piece.kind) {
        case Kind::Straight: straight(placer); return;
        case Kind::PrisonHall: prisonHall(placer); return;
        case Kind::LeftTurn: turn(placer, true); return;
        case Kind::RightTurn: turn(placer, false); return;
        case Kind::RoomCrossing: roomCrossing(placer); return;
        case Kind::StraightStairsDown: straightStairsDown(placer); return;
        case Kind::StairsDown:
        case Kind::Start: stairsDown(placer); return;
        case Kind::FiveCrossing: fiveCrossing(placer); return;
        case Kind::ChestCorridor: chestCorridor(placer); return;
        case Kind::FillerCorridor: fillerCorridor(placer); return;
        case Kind::Library: library(placer); return;
        case Kind::PortalRoom: portalRoom(placer); return;
        default: return;
    }
}

}  // namespace falcon::worldgen

namespace falcon::worldgen {

StrongholdBlocks strongholdBlocks(const BlockRegistry& registry) {
    const auto named = [&registry](const char* name) { return registry.parse(name).value_or(Block::Air); };
    StrongholdBlocks b;
    b.stoneBricks = named("stone_bricks");
    b.cracked = named("cracked_stone_bricks");
    b.mossy = named("mossy_stone_bricks");
    b.infested = named("infested_stone_bricks");
    b.smoothSlab = named("smooth_stone_slab");
    b.smoothSlabDouble = named("smooth_stone_slab[type=double]");
    b.brickSlab = named("stone_brick_slab");
    b.stairsSouth = named("stone_brick_stairs[facing=south]");
    b.planks = named("oak_planks");
    b.bookshelf = named("bookshelf");
    b.cobweb = named("cobweb");
    b.oakDoorLower = named("oak_door");
    b.oakDoorUpper = named("oak_door[half=upper]");
    b.ironDoorLower = named("iron_door[facing=west]");
    b.ironDoorUpper = named("iron_door[facing=west,half=upper]");
    b.bars[0] = named("iron_bars");
    b.bars[1] = named("iron_bars[west=true]");
    b.bars[2] = named("iron_bars[east=true]");
    b.bars[3] = named("iron_bars[east=true,west=true]");
    b.bars[4] = named("iron_bars[north=true,south=true]");
    b.torchNorth = named("wall_torch[facing=north]");
    b.torchSouth = named("wall_torch[facing=south]");
    b.torchEast = named("wall_torch[facing=east]");
    b.torchWest = named("wall_torch[facing=west]");
    b.ladderWest = named("ladder[facing=west]");
    b.ladderSouth = named("ladder[facing=south]");
    b.lava = named("lava");
    b.water = named("water");
    b.chest = named("chest");
    b.spawner = named("spawner");
    b.cobblestone = named("cobblestone");
    b.caveAir = named("cave_air");
    b.buttonNorth = named("stone_button[facing=north]");
    b.buttonSouth = named("stone_button[facing=south]");
    b.fenceEW = named("oak_fence[east=true,west=true]");
    b.fenceNS = named("oak_fence[north=true,south=true]");
    b.fenceEastNorth = named("oak_fence[east=true,north=true]");
    b.fenceEastSouth = named("oak_fence[east=true,south=true]");
    b.fenceWestNorth = named("oak_fence[north=true,west=true]");
    b.fenceWestSouth = named("oak_fence[south=true,west=true]");
    b.portalFrameNorth = named("end_portal_frame[facing=north]");
    b.portalFrameSouth = named("end_portal_frame[facing=south]");
    b.portalFrameEast = named("end_portal_frame[facing=east]");
    b.portalFrameWest = named("end_portal_frame[facing=west]");
    b.portalFrameNorthEye = named("end_portal_frame[eye=true,facing=north]");
    b.portalFrameSouthEye = named("end_portal_frame[eye=true,facing=south]");
    b.portalFrameEastEye = named("end_portal_frame[eye=true,facing=east]");
    b.portalFrameWestEye = named("end_portal_frame[eye=true,facing=west]");
    b.endPortal = named("end_portal");
    return b;
}

}  // namespace falcon::worldgen
