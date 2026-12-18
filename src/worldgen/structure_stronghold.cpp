#include "falcon/worldgen/structure_stronghold.hpp"

#include "falcon/worldgen/java_random.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>

namespace falcon::worldgen {
namespace {

// Direction.ordinal(), the only four a piece is ever turned to.
constexpr int kNorth = 2, kSouth = 3, kWest = 4, kEast = 5;

// StrongholdPieces.MAX_DEPTH and the reach of a start's children (generateAndAddPiece).
constexpr int kMaxDepth = 50;
constexpr int kMaxReach = 112;
// StrongholdStructure.generatePieces asks for the layout moved to this many blocks under the sea.
constexpr int kBelowSeaLevel = 10;

using Kind = StrongholdPiece::Kind;

// StrongholdPieces.PieceWeight: a piece table entry, with how many of it have been placed and how many may be. A
// maxPlaceCount of 0 means "no limit".
struct PieceWeight {
    Kind kind = Kind::Straight;
    int weight = 0;
    int maxPlaceCount = 0;
    int placeCount = 0;
};

// The table in the game's order (StrongholdPieces.<clinit>): kind index, weight, max place count.
constexpr std::array<std::array<int, 3>, 11> kWeights{{
    {0, 40, 0},   // Straight
    {1, 5, 5},    // PrisonHall
    {2, 20, 0},   // LeftTurn
    {3, 20, 0},   // RightTurn
    {4, 10, 6},   // RoomCrossing
    {5, 5, 5},    // StraightStairsDown
    {6, 5, 5},    // StairsDown
    {7, 5, 4},    // FiveCrossing
    {8, 5, 4},    // ChestCorridor
    {9, 10, 2},   // Library
    {10, 20, 1},  // PortalRoom
}};

Kind weightKind(int index) {
    switch (index) {
        case 0: return Kind::Straight;
        case 1: return Kind::PrisonHall;
        case 2: return Kind::LeftTurn;
        case 3: return Kind::RightTurn;
        case 4: return Kind::RoomCrossing;
        case 5: return Kind::StraightStairsDown;
        case 6: return Kind::StairsDown;
        case 7: return Kind::FiveCrossing;
        case 8: return Kind::ChestCorridor;
        case 9: return Kind::Library;
        default: return Kind::PortalRoom;
    }
}

// BoundingBox.orientBox: the box a piece of the given size takes when its door is put at (x, y, z) facing `direction`. The
// offsets are the piece's own (its door is not at its corner), and the sizes are the piece's along its own axes.
[[nodiscard]] StrongholdPiece orientBox(int x, int y, int z, int offX, int offY, int offZ, int sizeX, int sizeY, int sizeZ, int direction) {
    StrongholdPiece out;
    out.orientation = direction;
    switch (direction) {
        case kNorth:
            out.x0 = x + offX;
            out.y0 = y + offY;
            out.z0 = z - sizeZ + 1 + offZ;
            out.x1 = x + sizeX - 1 + offX;
            out.y1 = y + sizeY - 1 + offY;
            out.z1 = z + offZ;
            break;
        case kWest:
            out.x0 = x - sizeZ + 1 + offZ;
            out.y0 = y + offY;
            out.z0 = z + offX;
            out.x1 = x + offZ;
            out.y1 = y + sizeY - 1 + offY;
            out.z1 = z + sizeX - 1 + offX;
            break;
        case kEast:
            out.x0 = x + offZ;
            out.y0 = y + offY;
            out.z0 = z + offX;
            out.x1 = x + sizeZ - 1 + offZ;
            out.y1 = y + sizeY - 1 + offY;
            out.z1 = z + sizeX - 1 + offX;
            break;
        case kSouth:
        default:
            out.x0 = x + offX;
            out.y0 = y + offY;
            out.z0 = z + offZ;
            out.x1 = x + sizeX - 1 + offX;
            out.y1 = y + sizeY - 1 + offY;
            out.z1 = z + sizeZ - 1 + offZ;
            break;
    }
    return out;
}

// StructurePiece.makeBoundingBox: the box of a piece put at (x, y, z) with its own size, the x and z sizes swapped on a
// quarter turn.
[[nodiscard]] StrongholdPiece makeBox(int x, int y, int z, int direction, int sizeX, int sizeY, int sizeZ) {
    StrongholdPiece out;
    out.orientation = direction;
    const bool alongZ = direction == kNorth || direction == kSouth;
    out.x0 = x;
    out.y0 = y;
    out.z0 = z;
    out.x1 = x + (alongZ ? sizeX : sizeZ) - 1;
    out.y1 = y + sizeY - 1;
    out.z1 = z + (alongZ ? sizeZ : sizeX) - 1;
    return out;
}

[[nodiscard]] bool intersects(const StrongholdPiece& a, const StrongholdPiece& b) {
    return a.x1 >= b.x0 && a.x0 <= b.x1 && a.y1 >= b.y0 && a.y0 <= b.y1 && a.z1 >= b.z0 && a.z0 <= b.z1;
}

[[nodiscard]] bool isOkBox(const StrongholdPiece& box) { return box.y0 > 1; }  // (StructurePiece.isOkBox)

[[nodiscard]] bool stillMayPlace(const PieceWeight& weight) { return weight.maxPlaceCount == 0 || weight.placeCount < weight.maxPlaceCount; }

// The layout under construction: StrongholdPieces' static state (currentPieces, imposedPiece, totalWeight) and the
// StructurePiecesBuilder's two lists, in one object, so two strongholds can be built at once.
class Builder {
public:
    explicit Builder(JavaRandom& random) : random_(random) { resetPieces(); }

    void resetPieces() {
        current_.clear();
        for (const auto& entry : kWeights) {
            PieceWeight weight;
            weight.kind = weightKind(entry[0]);
            weight.weight = entry[1];
            weight.maxPlaceCount = entry[2];
            current_.push_back(weight);
        }
        totalWeight_ = 0;
        hasImposed_ = false;
        previousPiece_ = Kind::Straight;
    }

    void addPiece(const StrongholdPiece& piece) { pieces_.push_back(piece); }

    [[nodiscard]] std::vector<StrongholdPiece>& pieces() { return pieces_; }
    [[nodiscard]] std::vector<StrongholdPiece>& pending() { return pending_; }

    void setStartBox(const StrongholdPiece& start) {
        startX_ = start.x0;
        startZ_ = start.z0;
    }

    void impose(Kind kind) {
        hasImposed_ = true;
        imposed_ = kind;
    }

    // StrongholdPiece.SmallDoorType: what a doorway looks like.
    [[nodiscard]] StrongholdDoor randomSmallDoor() {
        switch (random_.nextInt(5)) {
            case 1: return StrongholdDoor::WoodDoor;
            case 2: return StrongholdDoor::Grates;
            case 3: return StrongholdDoor::IronDoor;
            default: return StrongholdDoor::Opening;
        }
    }

    // Direction.Plane.HORIZONTAL.getRandomDirection(random)
    [[nodiscard]] int randomHorizontalDirection() {
        switch (random_.nextInt(4)) {
            case 0: return kSouth;
            case 1: return kWest;
            case 2: return kNorth;
            default: return kEast;
        }
    }

    // StrongholdPieces.updatePieceWeight: whether anything may still be placed, and the total the roll is made over.
    [[nodiscard]] bool updatePieceWeight() {
        bool any = false;
        totalWeight_ = 0;
        for (const PieceWeight& weight : current_) {
            if (weight.maxPlaceCount > 0 && weight.placeCount < weight.maxPlaceCount) any = true;
            totalWeight_ += weight.weight;
        }
        return any;
    }

    // The start piece: a StairsDown of the START type at (x, z) at MAGIC_START_Y, with no depth and no entry door.
    [[nodiscard]] StrongholdPiece startPiece(int x, int z) {
        StrongholdPiece piece = makeBox(x, 64, z, randomHorizontalDirection(), 5, 11, 5);
        piece.kind = Kind::Start;
        piece.genDepth = 0;
        piece.isSource = true;
        piece.entryDoor = StrongholdDoor::Opening;
        return piece;
    }

    // StructurePiece.findCollisionPiece: the last piece of the list whose box intersects this one.
    [[nodiscard]] const StrongholdPiece* findCollision(const StrongholdPiece& box) const {
        for (auto it = pieces_.rbegin(); it != pieces_.rend(); ++it) {
            if (intersects(*it, box)) return &*it;
        }
        return nullptr;
    }

    // StrongholdPieces.findAndCreatePieceFactory: one piece of the named kind, with every draw it makes at construction.
    // Nullopt when the box is outside the world or over another piece.
    [[nodiscard]] bool create(Kind kind, int x, int y, int z, int direction, int depth, StrongholdPiece& out) {
        switch (kind) {
            case Kind::Straight:
                out = orientBox(x, y, z, -1, -1, 0, 5, 5, 7, direction);
                if (!isOkBox(out) || findCollision(out) != nullptr) return false;
                out.kind = kind;
                out.genDepth = depth;
                out.entryDoor = randomSmallDoor();
                out.leftChild = random_.nextInt(2) == 0;
                out.rightChild = random_.nextInt(2) == 0;
                return true;
            case Kind::PrisonHall:
                out = orientBox(x, y, z, -1, -1, 0, 9, 5, 11, direction);
                if (!isOkBox(out) || findCollision(out) != nullptr) return false;
                out.kind = kind;
                out.genDepth = depth;
                out.entryDoor = randomSmallDoor();
                return true;
            case Kind::LeftTurn:
            case Kind::RightTurn:
                out = orientBox(x, y, z, -1, -1, 0, 5, 5, 5, direction);
                if (!isOkBox(out) || findCollision(out) != nullptr) return false;
                out.kind = kind;
                out.genDepth = depth;
                out.entryDoor = randomSmallDoor();
                return true;
            case Kind::RoomCrossing:
                out = orientBox(x, y, z, -4, -1, 0, 11, 7, 11, direction);
                if (!isOkBox(out) || findCollision(out) != nullptr) return false;
                out.kind = kind;
                out.genDepth = depth;
                out.entryDoor = randomSmallDoor();
                out.roomType = random_.nextInt(5);
                return true;
            case Kind::StraightStairsDown:
                out = orientBox(x, y, z, -1, -7, 0, 5, 11, 8, direction);
                if (!isOkBox(out) || findCollision(out) != nullptr) return false;
                out.kind = kind;
                out.genDepth = depth;
                out.entryDoor = randomSmallDoor();
                return true;
            case Kind::StairsDown:
                out = orientBox(x, y, z, -1, -7, 0, 5, 11, 5, direction);
                if (!isOkBox(out) || findCollision(out) != nullptr) return false;
                out.kind = kind;
                out.genDepth = depth;
                out.entryDoor = randomSmallDoor();
                return true;
            case Kind::FiveCrossing:
                out = orientBox(x, y, z, -4, -3, 0, 10, 9, 11, direction);
                if (!isOkBox(out) || findCollision(out) != nullptr) return false;
                out.kind = kind;
                out.genDepth = depth;
                out.entryDoor = randomSmallDoor();
                // (Three booleans and then nextInt(3) > 0, in that order, which is part of the stream.)
                out.leftLow = random_.nextBoolean();
                out.leftHigh = random_.nextBoolean();
                out.rightLow = random_.nextBoolean();
                out.rightHigh = random_.nextInt(3) > 0;
                return true;
            case Kind::ChestCorridor:
                out = orientBox(x, y, z, -1, -1, 0, 5, 5, 7, direction);
                if (!isOkBox(out) || findCollision(out) != nullptr) return false;
                out.kind = kind;
                out.genDepth = depth;
                out.entryDoor = randomSmallDoor();
                return true;
            case Kind::Library: {
                out = orientBox(x, y, z, -4, -1, 0, 14, 11, 15, direction);
                if (!isOkBox(out) || findCollision(out) != nullptr) {
                    // (A library that does not fit at two floors is tried at one.)
                    out = orientBox(x, y, z, -4, -1, 0, 14, 6, 15, direction);
                    if (!isOkBox(out) || findCollision(out) != nullptr) return false;
                }
                out.kind = kind;
                out.genDepth = depth;
                out.entryDoor = randomSmallDoor();
                out.isTall = out.ySpan() > 6;
                return true;
            }
            case Kind::PortalRoom:
                // (The portal room draws nothing at construction: it has no entry door of its own.)
                out = orientBox(x, y, z, -4, -1, 0, 11, 8, 16, direction);
                if (!isOkBox(out) || findCollision(out) != nullptr) return false;
                out.kind = kind;
                out.genDepth = depth;
                return true;
            case Kind::FillerCorridor:
            case Kind::Start:
            default:
                return false;
        }
    }

    // FillerCorridor.findPieceBox: the box of a filler piece that reaches the piece it has to join, or false.
    [[nodiscard]] bool fillerBox(int x, int y, int z, int direction, StrongholdPiece& out) const {
        StrongholdPiece box = orientBox(x, y, z, -1, -1, 0, 5, 5, 4, direction);
        const StrongholdPiece* hit = findCollision(box);
        if (hit == nullptr || hit->y0 != box.y0) return false;
        for (int size = 2; size >= 1; --size) {
            box = orientBox(x, y, z, -1, -1, 0, 5, 5, size, direction);
            if (!intersects(*hit, box)) {
                out = orientBox(x, y, z, -1, -1, 0, 5, 5, size + 1, direction);
                return true;
            }
        }
        return false;
    }

    // StrongholdPieces.generatePieceFromSmallDoor.
    [[nodiscard]] bool pieceFromSmallDoor(int x, int y, int z, int direction, int depth, StrongholdPiece& out) {
        if (!updatePieceWeight()) return false;
        if (hasImposed_) {
            hasImposed_ = false;
            if (create(imposed_, x, y, z, direction, depth, out)) return true;
        }
        for (int attempt = 0; attempt < 5; ++attempt) {
            int roll = random_.nextInt(totalWeight_);
            for (std::size_t index = 0; index < current_.size(); ++index) {
                roll -= current_[index].weight;
                if (roll >= 0) continue;
                PieceWeight& weight = current_[index];
                // (The piece that was just placed is not placed again straight away; the attempt is abandoned when it is
                // the one drawn.)
                if (!stillMayPlace(weight) || weight.kind == previousPiece_) break;
                if (create(weight.kind, x, y, z, direction, depth, out)) {
                    ++weight.placeCount;
                    previousPiece_ = weight.kind;
                    if (!stillMayPlace(weight)) current_.erase(current_.begin() + static_cast<std::ptrdiff_t>(index));
                    return true;
                }
                break;
            }
        }
        StrongholdPiece filler;
        if (fillerBox(x, y, z, direction, filler) && filler.y0 > 1) {
            out = filler;
            out.kind = Kind::FillerCorridor;
            out.genDepth = depth;
            // FillerCorridor: how long it is, from the box it was given.
            out.steps = (direction == kNorth || direction == kSouth) ? out.zSpan() : out.xSpan();
            return true;
        }
        return false;
    }

    // StrongholdPieces.generateAndAddPiece: a child, refused past the depth limit or far from the start.
    void addChild(int x, int y, int z, int direction, int depth) {
        if (depth > kMaxDepth) return;
        if (std::abs(x - startX_) > kMaxReach || std::abs(z - startZ_) > kMaxReach) return;
        StrongholdPiece child;
        if (!pieceFromSmallDoor(x, y, z, direction, depth + 1, child)) return;
        pieces_.push_back(child);
        pending_.push_back(child);
    }

    // StrongholdPiece.generateSmallDoorChildForward / Left / Right: where the child of a piece stands, by the way the
    // piece is turned.
    void childForward(const StrongholdPiece& piece, int horizontal, int vertical) {
        const int depth = piece.genDepth;
        switch (piece.orientation) {
            case kNorth: addChild(piece.x0 + horizontal, piece.y0 + vertical, piece.z0 - 1, kNorth, depth); break;
            case kSouth: addChild(piece.x0 + horizontal, piece.y0 + vertical, piece.z1 + 1, kSouth, depth); break;
            case kWest: addChild(piece.x0 - 1, piece.y0 + vertical, piece.z0 + horizontal, kWest, depth); break;
            case kEast: addChild(piece.x1 + 1, piece.y0 + vertical, piece.z0 + horizontal, kEast, depth); break;
            default: break;
        }
    }
    void childLeft(const StrongholdPiece& piece, int horizontal, int vertical) {
        const int depth = piece.genDepth;
        switch (piece.orientation) {
            case kNorth: addChild(piece.x0 - 1, piece.y0 + vertical, piece.z0 + horizontal, kWest, depth); break;
            case kSouth: addChild(piece.x1 + 1, piece.y0 + vertical, piece.z1 - horizontal, kEast, depth); break;
            case kWest: addChild(piece.x0 + horizontal, piece.y0 + vertical, piece.z1 + 1, kSouth, depth); break;
            case kEast: addChild(piece.x0 + horizontal, piece.y0 + vertical, piece.z0 - 1, kNorth, depth); break;
            default: break;
        }
    }
    void childRight(const StrongholdPiece& piece, int horizontal, int vertical) {
        const int depth = piece.genDepth;
        switch (piece.orientation) {
            case kNorth: addChild(piece.x1 + 1, piece.y0 + vertical, piece.z1 - horizontal, kEast, depth); break;
            case kSouth: addChild(piece.x0 - 1, piece.y0 + vertical, piece.z0 + horizontal, kWest, depth); break;
            case kWest: addChild(piece.x0 + horizontal, piece.y0 + vertical, piece.z0 - 1, kNorth, depth); break;
            case kEast: addChild(piece.x0 + horizontal, piece.y0 + vertical, piece.z1 + 1, kSouth, depth); break;
            default: break;
        }
    }

    // StructurePiece.addChildren, per kind. Returns true when the piece is the portal room (which the start keeps).
    bool addChildren(const StrongholdPiece& piece) {
        const bool northOrEast = piece.orientation == kNorth || piece.orientation == kEast;
        switch (piece.kind) {
            case Kind::Start:
                // (The start's own isSource imposes a five crossing on the first child.)
                impose(Kind::FiveCrossing);
                childForward(piece, 1, 1);
                return false;
            case Kind::StairsDown:
                if (piece.isSource) impose(Kind::FiveCrossing);
                childForward(piece, 1, 1);
                return false;
            case Kind::Straight:
                childForward(piece, 1, 1);
                if (piece.leftChild) childLeft(piece, 1, 2);
                if (piece.rightChild) childRight(piece, 1, 2);
                return false;
            case Kind::PrisonHall:
                childForward(piece, 1, 1);
                return false;
            case Kind::LeftTurn:
                if (northOrEast) childLeft(piece, 1, 1);
                else childRight(piece, 1, 1);
                return false;
            case Kind::RightTurn:
                if (northOrEast) childRight(piece, 1, 1);
                else childLeft(piece, 1, 1);
                return false;
            case Kind::RoomCrossing:
                childForward(piece, 4, 1);
                childLeft(piece, 1, 4);
                childRight(piece, 1, 4);
                return false;
            case Kind::StraightStairsDown:
            case Kind::ChestCorridor:
                childForward(piece, 1, 1);
                return false;
            case Kind::FiveCrossing: {
                int across = 3, along = 5;
                if (piece.orientation == kWest || piece.orientation == kNorth) {
                    across = 8 - across;
                    along = 8 - along;
                }
                childForward(piece, 5, 1);
                if (piece.leftLow) childLeft(piece, across, 1);
                if (piece.leftHigh) childLeft(piece, along, 7);
                if (piece.rightLow) childRight(piece, across, 1);
                if (piece.rightHigh) childRight(piece, along, 7);
                return false;
            }
            case Kind::PortalRoom:
                return true;
            case Kind::Library:
            case Kind::FillerCorridor:
            default:
                return false;  // (a library is a dead end; a filler corridor joins and stops)
        }
    }

    // The union of every piece's box: StructurePiecesBuilder.getBoundingBox.
    [[nodiscard]] StrongholdPiece unionBox() const {
        StrongholdPiece box = pieces_.front();
        for (const StrongholdPiece& piece : pieces_) {
            box.x0 = std::min(box.x0, piece.x0);
            box.y0 = std::min(box.y0, piece.y0);
            box.z0 = std::min(box.z0, piece.z0);
            box.x1 = std::max(box.x1, piece.x1);
            box.y1 = std::max(box.y1, piece.y1);
            box.z1 = std::max(box.z1, piece.z1);
        }
        return box;
    }

    // StructurePiecesBuilder.moveBelowSeaLevel.
    void moveBelowSeaLevel(int seaLevel, int minY, int offset) {
        const int ceiling = seaLevel - offset;
        const StrongholdPiece box = unionBox();
        int top = box.ySpan() + minY + 1;
        if (top < ceiling) top += random_.nextInt(ceiling - top);
        const int dy = top - box.y1;
        for (StrongholdPiece& piece : pieces_) {
            piece.y0 += dy;
            piece.y1 += dy;
        }
    }

private:
    JavaRandom& random_;
    int startX_ = 0, startZ_ = 0;
    std::vector<StrongholdPiece> pieces_;
    std::vector<StrongholdPiece> pending_;
    std::vector<PieceWeight> current_;
    int totalWeight_ = 0;
    bool hasImposed_ = false;
    Kind imposed_ = Kind::FiveCrossing;
    Kind previousPiece_ = Kind::Straight;
};

}  // namespace

std::shared_ptr<const StrongholdLayout> strongholdLayout(const StrongholdStart& start) {
    auto layout = std::make_shared<StrongholdLayout>();
    JavaRandom random;
    // StrongholdStructure.generatePieces: the whole layout is thrown away and drawn again until the stronghold holds a
    // portal room, so the seed of the attempt is part of the layout.
    for (int attempt = 0; attempt < 64; ++attempt) {
        Builder builder(random);
        random.setLargeFeatureSeed(start.seed + attempt, start.chunkX, start.chunkZ);
        builder.resetPieces();
        StrongholdPiece startPiece = builder.startPiece(start.chunkX * 16 + 2, start.chunkZ * 16 + 2);
        builder.setStartBox(startPiece);
        builder.addPiece(startPiece);
        builder.addChildren(startPiece);
        int portalRoom = -1;
        // (The starts that reach one chunk are generated in the order of the set; the pieces' own order is the game's.)
        while (!builder.pending().empty()) {
            const int pick = random.nextInt(static_cast<int>(builder.pending().size()));
            const StrongholdPiece piece = builder.pending()[static_cast<std::size_t>(pick)];
            builder.pending().erase(builder.pending().begin() + pick);
            if (builder.addChildren(piece) && portalRoom < 0) {
                for (std::size_t index = builder.pieces().size(); index-- > 0;) {
                    if (builder.pieces()[index].kind == Kind::PortalRoom) {
                        portalRoom = static_cast<int>(index);
                        break;
                    }
                }
            }
        }
        builder.moveBelowSeaLevel(start.seaLevel, start.minY, kBelowSeaLevel);
        if (builder.pieces().empty() || portalRoom < 0) continue;
        layout->pieces = builder.pieces();
        layout->portalRoom = portalRoom;
        layout->started = true;
        return layout;
    }
    return layout;
}

}  // namespace falcon::worldgen
