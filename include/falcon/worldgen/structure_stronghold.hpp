#pragma once

// StrongholdPieces, the game's own stronghold: 26.3 builds it in code (there is no structure template for it), so this is a
// port of that code - the piece table and its weights (Straight 40, PrisonHall 5/5, LeftTurn 20, RightTurn 20, RoomCrossing
// 10/6, StraightStairsDown 5/5, StairsDown 5/5, FiveCrossing 5/4, ChestCorridor 5/4, Library 10/2, PortalRoom 20/1), the
// start stair, the children each piece grows, and every draw of the layout.
//
// The chain is StrongholdStructure.generatePieces:
//   do { builder.clear();
//        random.setLargeFeatureSeed(seed + i++, startChunk);
//        resetPieces();
//        start = new StartPiece(random, chunkX * 16 + 2, chunkZ * 16 + 2);   // a StairsDown with the START type
//        builder.addPiece(start);
//        start.addChildren(...);                                             // five crossings are imposed on the first child
//        while (!start.pendingChildren.isEmpty()) { pick one at random, let it add its children }
//        builder.moveBelowSeaLevel(seaLevel, minY, random, 10);
//   } while (builder.isEmpty() || start.portalRoomPiece == null);
//
// Two of the draws are shared state in Java (currentPieces, imposedPiece, totalWeight are static on StrongholdPieces) and
// are reset at the top of every attempt here, which is what makes a layout a pure function of (seed, start chunk).
//
// The blocks are placed by placeStrongholdPiece, one piece at a time, into whichever chunk is being generated, the way
// StructureStart.placeInChunk runs each piece's postProcess whose box intersects the chunk.

#include "falcon/world/block_registry.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace falcon::worldgen {

// StrongholdPiece.SmallDoorType: how a doorway between two pieces is drawn.
enum class StrongholdDoor : std::uint8_t { Opening, WoodDoor, Grates, IronDoor };

// One piece of a stronghold, its box in world coordinates (inclusive on both ends). Every field that decides a draw or a
// block is here; the ones that only matter to postProcess are kept because the game's own random stream depends on them.
struct StrongholdPiece {
    enum class Kind : std::uint8_t {
        Start, Straight, PrisonHall, LeftTurn, RightTurn, RoomCrossing, StraightStairsDown, StairsDown, FiveCrossing, ChestCorridor, FillerCorridor, Library, PortalRoom
    };

    Kind kind = Kind::Straight;
    int x0 = 0, y0 = 0, z0 = 0, x1 = -1, y1 = -1, z1 = -1;
    // Direction.ordinal(): NORTH 2, SOUTH 3, WEST 4, EAST 5; -1 when the piece has none (only the StartPiece subtype keeps
    // one, but every stronghold piece calls setOrientation, so -1 only shows up if a piece were built without one).
    int orientation = -1;
    int genDepth = 0;
    StrongholdDoor entryDoor = StrongholdDoor::Opening;

    int roomType = 0;                                  // RoomCrossing
    bool leftChild = false, rightChild = false;        // Straight
    bool leftLow = false, leftHigh = false, rightLow = false, rightHigh = false;  // FiveCrossing
    bool isTall = false;                               // Library
    bool isSource = false;                             // StairsDown (true on the start piece)
    int steps = 0;                                     // FillerCorridor
    bool hasPlacedChest = false;                       // ChestCorridor
    bool hasPlacedSpawner = false;                     // PortalRoom

    [[nodiscard]] int xSpan() const { return x1 - x0 + 1; }
    [[nodiscard]] int ySpan() const { return y1 - y0 + 1; }
    [[nodiscard]] int zSpan() const { return z1 - z0 + 1; }
};

struct StrongholdLayout {
    std::vector<StrongholdPiece> pieces;  // in the order the game made them (the order postProcess runs in)
    int portalRoom = -1;                  // index of the portal room, -1 when the game gave up (which loops, so never here)
    bool started = false;
};

// One stronghold: the seed, the chunk ConcentricRingsStructurePlacement put it in, and the world's own sea level and bottom
// (the layout is moved below the sea, StructurePiecesBuilder.moveBelowSeaLevel).
struct StrongholdStart {
    std::int64_t seed = 0;
    int chunkX = 0, chunkZ = 0;
    int seaLevel = 63;
    int minY = -64;
};

[[nodiscard]] std::shared_ptr<const StrongholdLayout> strongholdLayout(const StrongholdStart& start);

// ---- the blocks -----------------------------------------------------------------------------------------------------------
// Every state a stronghold is built of, read once from the registry. A state the data set does not have is air, and the
// piece that wants it writes nothing.
struct StrongholdBlocks {
    Block stoneBricks = Block::Air, cracked = Block::Air, mossy = Block::Air, infested = Block::Air;
    Block smoothSlab = Block::Air, smoothSlabDouble = Block::Air, brickSlab = Block::Air;
    Block stairsSouth = Block::Air, stairsWest = Block::Air;
    Block planks = Block::Air, bookshelf = Block::Air, cobweb = Block::Air;
    Block oakDoorLower = Block::Air, oakDoorUpper = Block::Air;
    Block ironDoorLower = Block::Air, ironDoorUpper = Block::Air;
    Block bars[5] = {};  // {none, west, east, westEast, northSouth}
    Block torchNorth = Block::Air, torchSouth = Block::Air, torchEast = Block::Air, torchWest = Block::Air;
    Block ladderWest = Block::Air;
    Block ladderSouth = Block::Air;
    Block lava = Block::Air, water = Block::Air;
    Block chest = Block::Air, spawner = Block::Air;
    Block cobblestone = Block::Air;
    Block caveAir = Block::Air;
    Block fenceEW = Block::Air, fenceNS = Block::Air, fenceEastNorth = Block::Air, fenceEastSouth = Block::Air, fenceWestNorth = Block::Air, fenceWestSouth = Block::Air;
    Block buttonNorth = Block::Air, buttonSouth = Block::Air;
    Block portalFrameNorth = Block::Air, portalFrameSouth = Block::Air, portalFrameEast = Block::Air, portalFrameWest = Block::Air;
    Block portalFrameNorthEye = Block::Air, portalFrameSouthEye = Block::Air, portalFrameEastEye = Block::Air, portalFrameWestEye = Block::Air;
    Block endPortal = Block::Air;
};

[[nodiscard]] StrongholdBlocks strongholdBlocks(const BlockRegistry& registry);

// What a piece's postProcess reads and writes. The game reads the world it is generating into and writes only inside the
// chunk whose generation is running, which is `chunkBox`: `set` must drop anything outside it, and `block` answers what is
// there now (the air test some of the fills make).
class StrongholdTarget {
public:
    virtual ~StrongholdTarget() = default;
    [[nodiscard]] virtual Block block(int x, int y, int z) const = 0;
    virtual void set(int x, int y, int z, Block state) = 0;
};

// The writable area of one chunk (StructurePiece placeBlock's `box`).
struct StrongholdBox {
    int x0 = 0, y0 = 0, z0 = 0, x1 = -1, y1 = -1, z1 = -1;
};

// The random a postProcess draws from (the chunk's decoration random, reseeded per structure), plus the two draws the
// portal room makes on its own.
struct StrongholdDice {
    std::function<int(int bound)> nextInt;
    std::function<float()> nextFloat;
};

// One piece's postProcess. The piece must already be in world coordinates. Only the pieces that draw from `dice` (the
// RoomCrossing, the ChestCorridor and the Library's cobwebs, the PortalRoom's eyes, every smooth-stone fill) use it.
void placeStrongholdPiece(const StrongholdPiece& piece, const StrongholdBlocks& blocks, const StrongholdBox& chunkBox, StrongholdTarget& target,
                          StrongholdDice& dice);

}  // namespace falcon::worldgen
