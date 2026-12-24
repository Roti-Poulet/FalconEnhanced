// MineshaftPieces, ported from 26.3's bytecode (javap): the piece layout of a mineshaft, not its blocks. See
// include/falcon/worldgen/structure_mineshaft.hpp for what is and is not here.
//
// The class names and methods of the game are named in the comments so this can be checked against the jar again:
// MineshaftStructure.findGenerationPoint / generatePiecesAndAdjust, StructurePiecesBuilder.moveBelowSeaLevel,
// MineshaftPieces.createRandomShaftPiece / generateAndAddPiece, and the four pieces' constructors, find* and addChildren.

#include "falcon/worldgen/structure_mineshaft.hpp"

#include "falcon/util/log.hpp"
#include "falcon/worldgen/java_random.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>

namespace falcon::worldgen {
namespace {

// The direction ids of the pieces: the game's own Direction ordinals, so placeMineshaftPiece can share them.
constexpr int kNorth = 2, kSouth = 3, kWest = 4, kEast = 5;
// MineshaftPieces.MAX_DEPTH
constexpr int kMaxDepth = 8;

struct Box {
    int x0 = 0, y0 = 0, z0 = 0, x1 = -1, y1 = -1, z1 = -1;
    [[nodiscard]] int xSpan() const { return x1 - x0 + 1; }
    [[nodiscard]] int ySpan() const { return y1 - y0 + 1; }
    [[nodiscard]] int zSpan() const { return z1 - z0 + 1; }
    void move(int dx, int dy, int dz) {
        x0 += dx;
        x1 += dx;
        y0 += dy;
        y1 += dy;
        z0 += dz;
        z1 += dz;
    }
};

[[nodiscard]] bool intersects(const Box& a, const Box& b) {
    return a.x0 <= b.x1 && b.x0 <= a.x1 && a.y0 <= b.y1 && b.y0 <= a.y1 && a.z0 <= b.z1 && b.z0 <= a.z1;
}

[[nodiscard]] Box boxOf(const MineshaftPiece& p) { return Box{p.x0, p.y0, p.z0, p.x1, p.y1, p.z1}; }

[[nodiscard]] MineshaftPiece withBox(MineshaftPiece::Kind kind, int genDepth, const Box& b) {
    MineshaftPiece p;
    p.kind = kind;
    p.genDepth = genDepth;
    p.x0 = b.x0;
    p.y0 = b.y0;
    p.z0 = b.z0;
    p.x1 = b.x1;
    p.y1 = b.y1;
    p.z1 = b.z1;
    return p;
}

// The pieces as the builder holds them (StructurePiecesBuilder): the order is the order they were made, which is the order
// StructureStart.placeInChunk runs their postProcess in, and so the order whose random draws decide the shaft's blocks.
struct Builder {
    std::vector<MineshaftPiece> pieces;

    // StructurePiece.findCollisionPiece: the first piece whose box intersects `b`.
    [[nodiscard]] bool collides(const Box& b) const {
        for (const MineshaftPiece& piece : pieces) {
            if (intersects(boxOf(piece), b)) return true;
        }
        return false;
    }
    [[nodiscard]] Box boundingBox() const {
        Box box = boxOf(pieces.front());
        for (const MineshaftPiece& piece : pieces) {
            const Box b = boxOf(piece);
            box.x0 = std::min(box.x0, b.x0);
            box.y0 = std::min(box.y0, b.y0);
            box.z0 = std::min(box.z0, b.z0);
            box.x1 = std::max(box.x1, b.x1);
            box.y1 = std::max(box.y1, b.y1);
            box.z1 = std::max(box.z1, b.z1);
        }
        return box;
    }
};

// Moves every piece (and a room's entrance boxes) down by `dy`: StructurePiecesBuilder.offsetPiecesVertically.
void offsetVertically(Builder& builder, int dy) {
    for (MineshaftPiece& piece : builder.pieces) {
        piece.y0 += dy;
        piece.y1 += dy;
        for (std::array<int, 6>& entrance : piece.entrances) {
            entrance[1] += dy;
            entrance[4] += dy;
        }
    }
}

// ---- the pieces' find* methods: what box a new piece of that kind gets, after its own dice are drawn ----------------------

// MineShaftCorridor.findCorridorSize
[[nodiscard]] bool findCorridorSize(const Builder& builder, JavaRandom& random, int x, int y, int z, int direction, Box& out) {
    int i = random.nextInt(3) + 2;
    while (i > 0) {
        const int length = i * 5;
        Box box;
        switch (direction) {
            case kNorth: box = Box{0, 0, -length + 1, 2, 2, 0}; break;
            case kSouth: box = Box{0, 0, 0, 2, 2, length - 1}; break;
            case kWest: box = Box{-length + 1, 0, 0, 0, 2, 2}; break;
            default: box = Box{0, 0, 0, length - 1, 2, 2}; break;
        }
        box.move(x, y, z);
        if (!builder.collides(box)) {
            out = box;
            return true;
        }
        --i;
    }
    return false;
}

// MineShaftCrossing.findCrossing
[[nodiscard]] bool findCrossing(const Builder& builder, JavaRandom& random, int x, int y, int z, int direction, Box& out) {
    const int height = random.nextInt(4) == 0 ? 6 : 2;
    Box box;
    switch (direction) {
        case kNorth: box = Box{-1, 0, -4, 3, height, 0}; break;
        case kSouth: box = Box{-1, 0, 0, 3, height, 4}; break;
        case kWest: box = Box{-4, 0, -1, 0, height, 3}; break;
        default: box = Box{0, 0, -1, 4, height, 3}; break;
    }
    box.move(x, y, z);
    if (builder.collides(box)) return false;
    out = box;
    return true;
}

// MineShaftStairs.findStairs (no draw)
[[nodiscard]] bool findStairs(const Builder& builder, int x, int y, int z, int direction, Box& out) {
    Box box;
    switch (direction) {
        case kNorth: box = Box{0, -5, -8, 2, 2, 0}; break;
        case kSouth: box = Box{0, -5, 0, 2, 2, 8}; break;
        case kWest: box = Box{-8, -5, 0, 0, 2, 2}; break;
        default: box = Box{0, -5, 0, 8, 2, 2}; break;
    }
    box.move(x, y, z);
    if (builder.collides(box)) return false;
    out = box;
    return true;
}

// ---- the pieces' constructors ----------------------------------------------------------------------------------------------

// MineShaftCorridor(int, RandomSource, BoundingBox, Direction, Type)
[[nodiscard]] MineshaftPiece makeCorridor(int genDepth, JavaRandom& random, const Box& box, int direction) {
    MineshaftPiece piece = withBox(MineshaftPiece::Kind::Corridor, genDepth, box);
    piece.orientation = direction;
    piece.direction = direction;
    piece.hasRails = random.nextInt(3) == 0;
    piece.spiderCorridor = !piece.hasRails && random.nextInt(23) == 0;  // (Java's short-circuit: no draw when it has rails)
    const bool alongZ = direction == kNorth || direction == kSouth;
    piece.numSections = (alongZ ? box.zSpan() : box.xSpan()) / 5;
    return piece;
}

// MineShaftCrossing(int, BoundingBox, Direction, Type): it keeps its direction but (unlike the corridor and the stairwell)
// never calls setOrientation, so its positions are world coordinates already.
[[nodiscard]] MineshaftPiece makeCrossing(int genDepth, const Box& box, int direction) {
    MineshaftPiece piece = withBox(MineshaftPiece::Kind::Crossing, genDepth, box);
    piece.direction = direction;
    piece.isTwoFloored = box.ySpan() > 3;
    return piece;
}

[[nodiscard]] MineshaftPiece makeStairs(int genDepth, const Box& box, int direction) {
    MineshaftPiece piece = withBox(MineshaftPiece::Kind::Stairs, genDepth, box);
    piece.orientation = direction;
    piece.direction = direction;
    return piece;
}

// ---- the pieces' addChildren ------------------------------------------------------------------------------------------------
//
// `reference` is the piece the game threads down as addChildren's first argument: MineshaftPieces never replaces it with the
// piece being grown, so the eighty-block limit below is measured from the START ROOM's corner for every piece of the shaft,
// not from the piece that asked for the child. (It is the room's own box that StructureStart's pieces are ranged against.)

void addChildren(const MineshaftPiece& piece, const MineshaftPiece& reference, std::size_t index, Builder& builder, JavaRandom& random);

// MineshaftPieces.createRandomShaftPiece: one draw of 100 picks the kind, and a kind whose box does not fit gives nothing
// (the game does not fall back to another kind).
[[nodiscard]] bool createRandomShaftPiece(Builder& builder, JavaRandom& random, int x, int y, int z, int direction, int genDepth, MineshaftPiece& out) {
    const int roll = random.nextInt(100);
    Box box;
    if (roll >= 80) {
        if (!findCrossing(builder, random, x, y, z, direction, box)) return false;
        out = makeCrossing(genDepth, box, direction);
        return true;
    }
    if (roll >= 70) {
        if (!findStairs(builder, x, y, z, direction, box)) return false;
        out = makeStairs(genDepth, box, direction);
        return true;
    }
    if (!findCorridorSize(builder, random, x, y, z, direction, box)) return false;
    out = makeCorridor(genDepth, random, box, direction);
    return true;
}

// MineshaftPieces.generateAndAddPiece: the depth and distance limits, then the piece and its own children.
void generateAndAddPiece(const MineshaftPiece& reference, Builder& builder, JavaRandom& random, int x, int y, int z, int direction, int genDepth) {
    if (genDepth > kMaxDepth) return;
    if (std::abs(x - reference.x0) > 80 || std::abs(z - reference.z0) > 80) return;
    MineshaftPiece child;
    if (!createRandomShaftPiece(builder, random, x, y, z, direction, genDepth + 1, child)) return;  // (the child's own depth)
    builder.pieces.push_back(child);
    const std::size_t index = builder.pieces.size() - 1;
    // A copy: the children are pushed into the same vector, which moves it, and a reference into it would dangle.
    const MineshaftPiece piece = builder.pieces[index];
    addChildren(piece, reference, index, builder, random);
}

// MineShaftCorridor.addChildren
void corridorChildren(const MineshaftPiece& piece, const MineshaftPiece& reference, Builder& builder, JavaRandom& random) {
    const int depth = piece.genDepth;
    const int choice = random.nextInt(4);
    const int minX = piece.x0, maxX = piece.x1, minZ = piece.z0, maxZ = piece.z1, minY = piece.y0;
    switch (piece.orientation) {
        case kNorth:
            if (choice <= 1) generateAndAddPiece(reference, builder, random, minX, minY - 1 + random.nextInt(3), minZ - 1, kNorth, depth);
            else if (choice == 2) generateAndAddPiece(reference, builder, random, minX - 1, minY - 1 + random.nextInt(3), minZ, kWest, depth);
            else generateAndAddPiece(reference, builder, random, maxX + 1, minY - 1 + random.nextInt(3), minZ, kEast, depth);
            break;
        case kSouth:
            if (choice <= 1) generateAndAddPiece(reference, builder, random, minX, minY - 1 + random.nextInt(3), maxZ + 1, kSouth, depth);
            else if (choice == 2) generateAndAddPiece(reference, builder, random, minX - 1, minY - 1 + random.nextInt(3), maxZ - 3, kWest, depth);
            else generateAndAddPiece(reference, builder, random, maxX + 1, minY - 1 + random.nextInt(3), maxZ - 3, kEast, depth);
            break;
        case kWest:
            if (choice <= 1) generateAndAddPiece(reference, builder, random, minX - 1, minY - 1 + random.nextInt(3), minZ, kWest, depth);
            else if (choice == 2) generateAndAddPiece(reference, builder, random, minX, minY - 1 + random.nextInt(3), minZ - 1, kNorth, depth);
            else generateAndAddPiece(reference, builder, random, minX, minY - 1 + random.nextInt(3), maxZ + 1, kSouth, depth);
            break;
        default:  // kEast
            if (choice <= 1) generateAndAddPiece(reference, builder, random, maxX + 1, minY - 1 + random.nextInt(3), minZ, kEast, depth);
            else if (choice == 2) generateAndAddPiece(reference, builder, random, maxX - 3, minY - 1 + random.nextInt(3), minZ - 1, kNorth, depth);
            else generateAndAddPiece(reference, builder, random, maxX - 3, minY - 1 + random.nextInt(3), maxZ + 1, kSouth, depth);
            break;
    }
    if (depth >= kMaxDepth) return;
    if (piece.orientation == kNorth || piece.orientation == kSouth) {
        for (int z = minZ + 3; z + 3 <= maxZ; z += 5) {
            const int roll = random.nextInt(5);
            if (roll == 0) generateAndAddPiece(reference, builder, random, minX - 1, minY, z, kWest, depth + 1);
            else if (roll == 1) generateAndAddPiece(reference, builder, random, maxX + 1, minY, z, kEast, depth + 1);
        }
    } else {
        for (int x = minX + 3; x + 3 <= maxX; x += 5) {
            const int roll = random.nextInt(5);
            if (roll == 0) generateAndAddPiece(reference, builder, random, x, minY, minZ - 1, kNorth, depth + 1);
            else if (roll == 1) generateAndAddPiece(reference, builder, random, x, minY, maxZ + 1, kSouth, depth + 1);
        }
    }
}

// MineShaftCrossing.addChildren
void crossingChildren(const MineshaftPiece& piece, const MineshaftPiece& reference, Builder& builder, JavaRandom& random) {
    const int depth = piece.genDepth;
    const int minX = piece.x0, maxX = piece.x1, minZ = piece.z0, maxZ = piece.z1, minY = piece.y0;
    switch (piece.direction) {
        case kNorth:
            generateAndAddPiece(reference, builder, random, minX + 1, minY, minZ - 1, kNorth, depth);
            generateAndAddPiece(reference, builder, random, minX - 1, minY, minZ + 1, kWest, depth);
            generateAndAddPiece(reference, builder, random, maxX + 1, minY, minZ + 1, kEast, depth);
            break;
        case kSouth:
            generateAndAddPiece(reference, builder, random, minX + 1, minY, maxZ + 1, kSouth, depth);
            generateAndAddPiece(reference, builder, random, minX - 1, minY, minZ + 1, kWest, depth);
            generateAndAddPiece(reference, builder, random, maxX + 1, minY, minZ + 1, kEast, depth);
            break;
        case kWest:
            generateAndAddPiece(reference, builder, random, minX + 1, minY, minZ - 1, kNorth, depth);
            generateAndAddPiece(reference, builder, random, minX + 1, minY, maxZ + 1, kSouth, depth);
            generateAndAddPiece(reference, builder, random, minX - 1, minY, minZ + 1, kWest, depth);
            break;
        default:  // kEast
            generateAndAddPiece(reference, builder, random, minX + 1, minY, minZ - 1, kNorth, depth);
            generateAndAddPiece(reference, builder, random, minX + 1, minY, maxZ + 1, kSouth, depth);
            generateAndAddPiece(reference, builder, random, maxX + 1, minY, minZ + 1, kEast, depth);
            break;
    }
    if (!piece.isTwoFloored) return;
    // (all four rolls are drawn whether or not the child fits: the stream must not depend on the layout)
    if (random.nextBoolean()) generateAndAddPiece(reference, builder, random, minX + 1, minY + 4, minZ - 1, kNorth, depth);
    if (random.nextBoolean()) generateAndAddPiece(reference, builder, random, minX - 1, minY + 4, minZ + 1, kWest, depth);
    if (random.nextBoolean()) generateAndAddPiece(reference, builder, random, maxX + 1, minY + 4, minZ + 1, kEast, depth);
    if (random.nextBoolean()) generateAndAddPiece(reference, builder, random, minX + 1, minY + 4, maxZ + 1, kSouth, depth);
}

// MineShaftStairs.addChildren
void stairsChildren(const MineshaftPiece& piece, const MineshaftPiece& reference, Builder& builder, JavaRandom& random) {
    const int depth = piece.genDepth;
    const int minX = piece.x0, maxX = piece.x1, minZ = piece.z0, maxZ = piece.z1, minY = piece.y0;
    switch (piece.orientation) {
        case kNorth: generateAndAddPiece(reference, builder, random, minX, minY, minZ - 1, kNorth, depth); break;
        case kSouth: generateAndAddPiece(reference, builder, random, minX, minY, maxZ + 1, kSouth, depth); break;
        case kWest: generateAndAddPiece(reference, builder, random, minX - 1, minY, minZ, kWest, depth); break;
        default: generateAndAddPiece(reference, builder, random, maxX + 1, minY, minZ, kEast, depth); break;
    }
}

// MineShaftRoom.addChildren: four walls' worth of entrances, each a corridor or a crossing where one fits, and each kept as
// the box its postProcess carves (childEntranceBoxes).
void roomChildren(const MineshaftPiece& room, const MineshaftPiece& reference, std::size_t index, Builder& builder, JavaRandom& random) {
    const int depth = room.genDepth;
    int maxY = room.ySpan() - 3 - 1;
    if (maxY <= 0) maxY = 1;
    const int minX = room.x0, maxX = room.x1, minZ = room.z0, maxZ = room.z1, minY = room.y0;
    const int xSpan = room.xSpan(), zSpan = room.zSpan();
    std::vector<std::array<int, 6>> entrances;
    // The child generateAndAddPiece made (it pushes the piece and then the piece's own children, so the piece is the first one
    // the call adds, not the last).
    const auto child = [&](int x, int y, int z, int direction, int& x0, int& y0, int& z0, int& x1, int& y1, int& z1) {
        const std::size_t before = builder.pieces.size();
        generateAndAddPiece(reference, builder, random, x, y, z, direction, depth);
        if (builder.pieces.size() == before) return false;
        const MineshaftPiece& piece = builder.pieces[before];
        x0 = piece.x0;
        y0 = piece.y0;
        z0 = piece.z0;
        x1 = piece.x1;
        y1 = piece.y1;
        z1 = piece.z1;
        return true;
    };
    int a = 0, b = 0, c = 0, d = 0, e = 0, f = 0;
    for (int i = 0; i < xSpan; i += 4) {
        i += random.nextInt(xSpan);
        if (i + 3 > xSpan) break;
        if (child(minX + i, minY + random.nextInt(maxY) + 1, minZ - 1, kNorth, a, b, c, d, e, f)) entrances.push_back({a, b, minZ, d, e, minZ + 1});
    }
    for (int i = 0; i < xSpan; i += 4) {
        i += random.nextInt(xSpan);
        if (i + 3 > xSpan) break;
        if (child(minX + i, minY + random.nextInt(maxY) + 1, maxZ + 1, kSouth, a, b, c, d, e, f)) entrances.push_back({a, b, maxZ - 1, d, e, maxZ});
    }
    for (int i = 0; i < zSpan; i += 4) {
        i += random.nextInt(zSpan);
        if (i + 3 > zSpan) break;
        if (child(minX - 1, minY + random.nextInt(maxY) + 1, minZ + i, kWest, a, b, c, d, e, f)) entrances.push_back({minX, b, c, minX + 1, e, f});
    }
    for (int i = 0; i < zSpan; i += 4) {
        i += random.nextInt(zSpan);
        if (i + 3 > zSpan) break;
        if (child(maxX + 1, minY + random.nextInt(maxY) + 1, minZ + i, kEast, a, b, c, d, e, f)) entrances.push_back({maxX - 1, b, c, maxX, e, f});
    }
    builder.pieces[index].entrances = std::move(entrances);
}

void addChildren(const MineshaftPiece& piece, const MineshaftPiece& reference, std::size_t index, Builder& builder, JavaRandom& random) {
    switch (piece.kind) {
        case MineshaftPiece::Kind::Room: roomChildren(piece, reference, index, builder, random); break;
        case MineshaftPiece::Kind::Corridor: corridorChildren(piece, reference, builder, random); break;
        case MineshaftPiece::Kind::Crossing: crossingChildren(piece, reference, builder, random); break;
        case MineshaftPiece::Kind::Stairs: stairsChildren(piece, reference, builder, random); break;
    }
}

// ---- the cache -------------------------------------------------------------------------------------------------------------
// A shaft is laid out once per start chunk, and every chunk its pieces reach (up to seven either way) asks for it. The layout
// is the game's own random and nothing else, so it is kept; the chunk workers run in parallel, hence the lock. A long walk
// makes many shafts, so the cache holds the last few (a layout is a few hundred small pieces).
std::mutex& cacheMutex() {
    static std::mutex mutex;
    return mutex;
}
std::unordered_map<std::string, std::shared_ptr<const MineshaftLayout>>& cache() {
    static std::unordered_map<std::string, std::shared_ptr<const MineshaftLayout>> map;
    return map;
}
std::deque<std::string>& cacheOrder() {
    static std::deque<std::string> order;
    return order;
}

}  // namespace

std::shared_ptr<const MineshaftLayout> mineshaftLayout(const MineshaftStart& start) {
    const std::string key = std::to_string(start.seed) + ":" + std::to_string(start.chunkX) + ":" + std::to_string(start.chunkZ) + ":" +
                            (start.type == MineshaftType::Mesa ? "m" : "n") + ":" + std::to_string(start.minY);
    {
        std::lock_guard<std::mutex> lock(cacheMutex());
        const auto it = cache().find(key);
        if (it != cache().end()) return it->second;
    }
    JavaRandom random;  // Structure.GenerationContext.makeRandom: a legacy stream seeded with the start chunk
    random.setLargeFeatureSeed(start.seed, start.chunkX, start.chunkZ);
    (void)random.nextDouble();  // MineshaftStructure.findGenerationPoint draws one and throws it away
    Builder builder;
    // new MineShaftRoom(0, random, chunkPos.getBlockX(2), chunkPos.getBlockZ(2), type)
    Box roomBox;
    roomBox.x0 = start.chunkX * 16 + 2;
    roomBox.y0 = 50;
    roomBox.z0 = start.chunkZ * 16 + 2;
    roomBox.x1 = roomBox.x0 + 7 + random.nextInt(6);
    roomBox.y1 = 54 + random.nextInt(6);
    roomBox.z1 = roomBox.z0 + 7 + random.nextInt(6);
    builder.pieces.push_back(withBox(MineshaftPiece::Kind::Room, 0, roomBox));
    const MineshaftPiece room = builder.pieces.front();  // (a copy, for the same reason: the room is the reference every child is ranged against)
    addChildren(room, room, 0, builder, random);
    const Box all = builder.boundingBox();
    if (start.type == MineshaftType::Mesa) {
        // A badlands shaft is put on the plateau the middle of the layout stands over: the ground under that column
        // (getBaseHeight WORLD_SURFACE_WG), or the sea level when the ground is below it, one draw.
        const int centerX = (all.x0 + all.x1) / 2;
        const int centerZ = (all.z0 + all.z1) / 2;
        const int centerY = (all.y0 + all.y1) / 2;
        const int ground = start.worldSurface ? start.worldSurface(centerX, centerZ) : start.seaLevel;
        const int target = ground <= start.seaLevel ? start.seaLevel : random.nextIntBetweenInclusive(start.seaLevel, ground);
        offsetVertically(builder, target - centerY);
    } else {
        // StructurePiecesBuilder.moveBelowSeaLevel(seaLevel, minY, random, 10): the top of the whole layout is put somewhere
        // between the world's bottom and the sea level, one draw.
        const int limit = start.seaLevel - 10;
        int top = all.ySpan() + start.minY + 1;
        if (top < limit) top += random.nextInt(limit - top);
        offsetVertically(builder, top - all.y1);
    }
    auto layout = std::make_shared<MineshaftLayout>();
    layout->pieces = std::move(builder.pieces);
    layout->started = !layout->pieces.empty();
    if (std::getenv("FALCON_STRUCTURE_LOG") != nullptr) {
        falcon::log::line("[structure] mineshaft layout at %d %d: %zu pieces, first box %d %d %d .. %d %d %d\n", start.chunkX, start.chunkZ,
                          layout->pieces.size(), layout->pieces.front().x0, layout->pieces.front().y0, layout->pieces.front().z0,
                          layout->pieces.front().x1, layout->pieces.front().y1, layout->pieces.front().z1);
        for (std::size_t i = 0; i < layout->pieces.size() && std::getenv("FALCON_STRUCTURE_DUMP") != nullptr; ++i) {
            const MineshaftPiece& p = layout->pieces[i];
            falcon::log::line("[structure]   piece %zu %s box %d %d %d .. %d %d %d O=%d D=%d hr=%d num=%d gd=%d\n", i,
                              p.kind == MineshaftPiece::Kind::Room ? "room" : (p.kind == MineshaftPiece::Kind::Corridor ? "corridor" : (p.kind == MineshaftPiece::Kind::Crossing ? "crossing" : "stairs")),
                              p.x0, p.y0, p.z0, p.x1, p.y1, p.z1, p.orientation, p.direction, p.hasRails ? 1 : 0, p.numSections, p.genDepth);
        }
    }
    std::lock_guard<std::mutex> lock(cacheMutex());
    cache().emplace(key, layout);
    cacheOrder().push_back(key);
    constexpr std::size_t kCacheSize = 64;
    while (cacheOrder().size() > kCacheSize) {
        cache().erase(cacheOrder().front());
        cacheOrder().pop_front();
    }
    return layout;
}

}  // namespace falcon::worldgen
