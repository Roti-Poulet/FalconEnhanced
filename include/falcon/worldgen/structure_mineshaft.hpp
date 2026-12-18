#pragma once

// MineshaftPieces, the game's own mineshaft: the corridors, crossings, stairwells and the start room are built in code (26.3
// has no structure template for them), so this is a port of that code, not of a file.
//
// What is here is the LAYOUT: MineshaftStructure.generatePiecesAndAdjust (the start room at the middle of the start chunk,
// the random cutting of children, and the move below sea level) and MineshaftPieces' four piece kinds with their
// addChildren. Every draw is java.util.Random's over WorldgenRandom.setLargeFeatureSeed, exactly as the game makes it, so a
// seed's shaft is the same tangle of corridors the game cuts. The layout is a function of the seed and the start chunk only:
// it does not read the world, which is what makes it cacheable and testable (the blocks it writes do read it, see
// placeMineshaftPiece).
//
// The blocks are placed by placeMineshaftPiece below, one piece at a time, into whichever chunk is being generated: the
// game's postProcess is run per piece for every chunk whose writable area the piece's box touches, and its cave_air fills
// are clipped to that chunk (StructurePiece.placeBlock tests the writable box first).

#include "falcon/world/block_registry.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace falcon::worldgen {

// MineshaftStructure$Type: the two woods a shaft is built of. MESA is the badlands' (mineshaft_mesa.json).
enum class MineshaftType : std::uint8_t { Normal, Mesa };

// One piece of a shaft, with its box in world coordinates (inclusive on both ends) after the move below sea level. The
// Java class keeps the same fields; the ones that only matter to postProcess are kept here too because the game's random
// stream depends on them.
struct MineshaftPiece {
    enum class Kind : std::uint8_t { Room, Corridor, Crossing, Stairs };

    Kind kind = Kind::Corridor;
    int x0 = 0, y0 = 0, z0 = 0, x1 = -1, y1 = -1, z1 = -1;
    // Direction.ordinal() of the piece's orientation (NORTH 2, SOUTH 3, WEST 4, EAST 5); -1 when the piece has none: the
    // room, and the crossing, whose constructor keeps its direction in a field of its own and never calls setOrientation
    // (which is why its postProcess passes world coordinates where the corridor passes local ones).
    int orientation = -1;
    int direction = -1;  // the direction the piece's children grow in (the crossing's own field)
    int genDepth = 0;

    // MineShaftCorridor
    bool hasRails = false;
    bool spiderCorridor = false;
    bool isTwoFloored = false;  // (MineShaftCrossing)
    int numSections = 0;

    // MineShaftRoom: the boxes the entrances to its children cover (childEntranceBoxes), which its postProcess carves.
    std::vector<std::array<int, 6>> entrances;

    [[nodiscard]] int xSpan() const { return x1 - x0 + 1; }
    [[nodiscard]] int ySpan() const { return y1 - y0 + 1; }
    [[nodiscard]] int zSpan() const { return z1 - z0 + 1; }
};

struct MineshaftLayout {
    std::vector<MineshaftPiece> pieces;  // in the order the game made them (the order postProcess runs in)
    bool started = false;
};

// One start of a shaft (MineshaftStructure.findGenerationPoint): the seed and the chunk the pieces grow from, the type its
// structure file gives, the generator's own bottom (-64) and sea level (63), and the ground a badlands start is put on.
// The pieces' random is WorldgenRandom(legacy).setLargeFeatureSeed(seed, chunkX, chunkZ) with findGenerationPoint's own
// discarded nextDouble, exactly as Structure.GenerationContext.random makes it.
struct MineshaftStart {
    std::int64_t seed = 0;
    int chunkX = 0, chunkZ = 0;
    MineshaftType type = MineshaftType::Normal;
    int minY = -64;
    int seaLevel = 63;
    std::function<int(int, int)> worldSurface;  // the ground at a column (getBaseHeight WORLD_SURFACE_WG): the mesa's height
};

[[nodiscard]] std::shared_ptr<const MineshaftLayout> mineshaftLayout(const MineshaftStart& start);

// ---- the blocks -----------------------------------------------------------------------------------------------------------
// The four block states a shaft is built of, by its type. A state the data set does not have is air, and the piece that wants
// it writes nothing (a data set without oak planks draws no shaft).
struct MineshaftBlocks {
    Block planks = Block::Air;
    Block wood = Block::Air;
    Block fence = Block::Air;
};

// What a piece's postProcess reads and writes. The game reads the world it is generating into (WorldGenRegion) and writes
// only inside the chunk whose generation is running (the writable area passed to postProcess): `chunkBox` is that area, and
// `set` must drop anything outside it.
//
// The reads are: `block` (level.getBlockState, any position, including whatever this shaft has written so far),
// `oceanFloor` (the OCEAN_FLOOR_WG height of a column, which isInterior compares a position against) and
// `mineshaftBlocking` (whether the biome there is in the mineshaft_blocking tag: the deep dark). StructurePiece.getBlock -
// which returns AIR outside the writable area - is done here, over `chunkBox`.
class MineshaftTarget {
public:
    virtual ~MineshaftTarget() = default;
    [[nodiscard]] virtual Block block(int x, int y, int z) const = 0;
    [[nodiscard]] virtual int oceanFloor(int x, int z) const = 0;
    [[nodiscard]] virtual bool mineshaftBlocking(int x, int y, int z) const = 0;
    virtual void set(int x, int y, int z, Block state) = 0;
};

// The dice a postProcess draws from (RandomSource): the chunks' decoration random, re-seeded per structure
// (WorldgenRandom.setFeatureSeed), which is the stream the game hands to StructureStart.placeInChunk.
struct MineshaftDice {
    std::function<int(int bound)> nextInt;
    std::function<float()> nextFloat;
    std::function<bool()> nextBoolean;
};

// The writable area of one chunk, which the game passes to postProcess and every placeBlock tests.
struct MineshaftBox {
    int x0 = 0, y0 = 0, z0 = 0, x1 = -1, y1 = -1, z1 = -1;
};

// One piece's postProcess. `piece` must be a piece of the layout above, already in world coordinates. A corridor draws from
// `dice` (its cobwebs, torches and chests); the other kinds draw nothing.
void placeMineshaftPiece(const MineshaftPiece& piece, MineshaftType type, const MineshaftBlocks& blocks, const BlockRegistry& registry, const MineshaftBox& chunkBox,
                         MineshaftTarget& target, MineshaftDice& dice);

// A block state turned with a piece (BlockState.mirror then BlockState.rotate, as StructurePiece.placeBlock applies them).
// `rotation` is quarter turns clockwise; `mirrorZ` is Mirror.LEFT_RIGHT (the z axis flipped), the only mirror the pieces of
// a shaft use.
[[nodiscard]] Block rotateStructureState(const BlockRegistry& registry, Block state, int rotation, bool mirrorZ);

}  // namespace falcon::worldgen
