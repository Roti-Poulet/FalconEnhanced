// SculkPatchFeature: the sculk of the deep dark -- the patch's charge cursors, the walk they make, and the three
// behaviours (sculk grows a sensor or a shrieker, a vein spreads veins and halves its charge, and everything else only
// carries the charge on through the rock) with the game's own numbers. The long comment below has the details and the
// places where this port is an approximation.

#include "feature_kinds_internal.hpp"

#include "falcon/world/block_tags.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <utility>

namespace falcon {
namespace features {
namespace {

// ---------------------------------------------------------------------------------------------------------------
// SculkSpreader / SculkPatchFeature (26.3): the sculk of the deep dark.
//
// A patch keeps a list of charge cursors (SculkSpreader$ChargeCursor). Each carries a charge and walks one block at a
// time: every update lets the behaviour of the block it stands on (SculkBehaviour) spend or spread that charge, and
// then moves it to a neighbour. The patch only repeats the charge and spread rounds:
//
//   * SculkBlock (`sculk`): one update in chargeDecayRate either grows a sculk sensor or a shrieker on the block above
//     (where growth is possible) and pays growthSpawnCost for it, or -- where it cannot grow -- loses a little charge,
//     the more the further it stands from the patch's origin;
//   * SculkVeinBlock (`sculk_vein`): leaves a vein where it stands or beside it, and halves its charge;
//   * SculkBehaviour.DEFAULT (everything else, deepslate included): neither spreads nor decays. It only keeps the
//     charge, which is how a cursor travels through the rock until it reaches something to grow on.
//
// The numbers are createWorldGenSpreader's -- the feature's spreader, not the level one a sculk catalyst uses while
// playing (that one replaces SCULK_REPLACEABLE with 10, 4, 10, 5 and merges cursors, which no decoration needs).
//
// Labeled approximations, all of them the port's own limits rather than the game's rules:
//   * FeatureWorld::get answers air outside the chunk being decorated and a neighbour chunk's features are run
//     against this chunk's world (features.hpp), so a patch is cut at a chunk border: a cursor that walks out of it
//     sees no sculk there and comes to rest, and a neighbour's patch does not reach in. Within one chunk the spread is
//     the game's, and it reads back the veins the earlier cursors of the same patch left.
//   * a sturdy face and a full collision cube are read as the same thing (this file's convention elsewhere).
//   * the level's particle events the game plays while it spreads (and the sounds) are not played here: they write no
//     block. The cursor's `facings` set is kept, because it picks which spreader a plain block uses.
constexpr int kSculkGrowthSpawnCost = 50;       // SculkSpreader.createWorldGenSpreader: growthSpawnCost
constexpr int kSculkNoGrowthRadius = 1;         //                                    noGrowthRadius
constexpr int kSculkChargeDecayRate = 5;        //                                    chargeDecayRate
constexpr int kSculkAdditionalDecayRate = 10;   //                                    additionalDecayRate
constexpr int kSculkMaxCharge = 1000;           // SculkSpreader.MAX_CHARGE
constexpr int kSculkMaxCursors = 32;            // SculkSpreader.MAX_CURSORS
constexpr int kSculkMaxSpread = 12;             // ChargeCursor.MAX_WORLDGEN_SPREAD (blocks, in x and z)
constexpr int kSculkMaxCursorDistance = 1024;   // SculkSpreader.MAX_CURSOR_DISTANCE (chessboard)

// ChargeCursor.NON_CORNER_NEIGHBOURS: the 18 offsets of the 3 x 3 x 3 box that are neither a corner nor the centre,
// in the order BlockPos.betweenClosed builds them (x, then y, then z).
constexpr int kSculkNeighbours[18][3] = {
    {-1, -1, 0}, {-1, 0, -1}, {-1, 0, 0}, {-1, 0, 1}, {-1, 1, 0},
    {0, -1, -1}, {0, -1, 0},  {0, -1, 1}, {0, 0, -1},  {0, 0, 1},   {0, 1, -1}, {0, 1, 0}, {0, 1, 1},
    {1, -1, 0},  {1, 0, -1},  {1, 0, 0},  {1, 0, 1},   {1, 1, 0},
};

// Util.shuffle over a fixed array: Fisher-Yates from the end down, one nextInt per step (the game's draws).
template <std::size_t N>
void shuffleFixed(std::array<int, N>& items, DecorationRandom& random) {
    for (std::size_t i = N; i > 1; --i) {
        const std::size_t j = static_cast<std::size_t>(random.nextInt(static_cast<std::int32_t>(i)));
        std::swap(items[i - 1], items[j]);
    }
}

// Which SculkBehaviour a block has: only sculk and sculk_vein implement it in 26.3, everything else (a sculk sensor,
// a catalyst, a shrieker, deepslate, air) answers SculkBehaviour.DEFAULT.
enum class SculkRole : std::uint8_t { Default, Sculk, Vein };

// SculkSpreader$ChargeCursor
struct SculkCursor {
    int x = 0, y = 0, z = 0;
    int charge = 0;
    int updateDelay = 0;
    int decayDelay = 1;
    // ChargeCursor.facings: the faces of the last sculk block this cursor stood on (a bit per direction), and whether
    // it ever stood on one at all (a null set is not an empty one: it picks a different spreader).
    int faces = 0;
    bool hasFacings = false;
};

// MultifaceSpreader$SpreadPos, without the source position (which only the game's block events read).
struct SculkSpreadPos {
    int x = 0, y = 0, z = 0;
    int face = 0;  // an index into kGrowthFaces
};

class SculkPatch {
public:
    SculkPatch(Context& context, const nlohmann::json& config);

    // SculkPatchFeature.place
    bool place(int x, int y, int z);

private:
    [[nodiscard]] bool same(Block a, Block b) const { return sameBlock(context_.registry, a, b); }
    [[nodiscard]] const StateInfo& info(Block block) const { return context_.registry.state(block); }
    [[nodiscard]] bool isAir(Block block) const { return context_.registry.isAir(block); }
    [[nodiscard]] bool isFullBlock(Block block) const { return info(block).has(kStateFullCollision); }
    [[nodiscard]] Block at(int x, int y, int z) const { return context_.world.get(x, y, z); }
    [[nodiscard]] bool inTag(std::string_view tag, Block block) const { return context_.tags.contains(tag, info(block).block); }

    [[nodiscard]] SculkRole roleOf(Block block) const {
        if (same(block, sculk_)) return SculkRole::Sculk;
        if (same(block, vein_)) return SculkRole::Vein;
        return SculkRole::Default;
    }
    [[nodiscard]] static int opposite(int dir) { return dir ^ 1; }
    // Direction.Axis: 0 x, 1 y, 2 z (DIRECTIONS is DOWN, UP, NORTH, SOUTH, WEST, EAST).
    [[nodiscard]] static int axisOf(int dir) { return dir < 2 ? 1 : (dir < 4 ? 2 : 0); }
    [[nodiscard]] bool hasFace(Block state, int dir) const { return context_.registry.get(state, kGrowthFaces[dir].property) == "true"; }
    [[nodiscard]] bool hasAnyFace(Block state) const {
        for (int dir = 0; dir < 6; ++dir) {
            if (hasFace(state, dir)) return true;
        }
        return false;
    }

    // ---- SculkPatchFeature
    [[nodiscard]] bool canSpreadFrom(int x, int y, int z) const;
    void addCursors(int x, int y, int z, int amount);
    void updateCursors(int originX, int originY, int originZ, bool spreadVeins);

    // ---- SculkSpreader$ChargeCursor
    [[nodiscard]] bool unreasonable(const SculkCursor& cursor, int originX, int originY, int originZ) const;
    void update(SculkCursor& cursor, int originX, int originY, int originZ, bool spreadVeins);
    [[nodiscard]] bool validMovementPos(const SculkCursor& cursor, int originX, int originZ, int& outX, int& outY, int& outZ);
    [[nodiscard]] bool canMoveToPos(int x, int y, int z, int originX, int originZ) const;
    [[nodiscard]] bool isMovementUnobstructed(int x, int y, int z, int targetX, int targetY, int targetZ) const;
    [[nodiscard]] bool unobstructed(int x, int y, int z, int dir) const;
    [[nodiscard]] bool hasSubstrateAccess(Block state, int x, int y, int z) const;

    // ---- SculkBehaviour (the three, by role)
    int attemptUseCharge(SculkCursor& cursor, int originX, int originY, int originZ, bool spreadVeins, SculkRole role);
    [[nodiscard]] bool attemptSpreadVein(Block state, SculkRole role, SculkCursor& cursor);
    void onDischarged(Block state, int x, int y, int z);
    [[nodiscard]] static bool canChangeBlockStateOnSpread(SculkRole role) { return role != SculkRole::Sculk; }
    [[nodiscard]] static int updateDecayDelay(int decayDelay, SculkRole role) {
        return role == SculkRole::Default ? std::max(decayDelay - 1, 0) : 1;  // (the interface's default answers 1)
    }
    [[nodiscard]] int availableFaces(Block state) const;
    bool regrow(Block state, int x, int y, int z, int faces) const;

    // SculkBlock
    [[nodiscard]] int sculkUseCharge(const SculkCursor& cursor, int originX, int originY, int originZ);
    [[nodiscard]] bool canPlaceGrowth(int x, int y, int z) const;
    [[nodiscard]] Block randomGrowthState(int x, int y, int z);
    [[nodiscard]] static int decayPenalty(const SculkCursor& cursor, int originX, int originY, int originZ, int charge);

    // SculkVeinBlock
    [[nodiscard]] int veinUseCharge(SculkCursor& cursor, bool spreadVeins);
    bool attemptPlaceSculk(const SculkCursor& cursor);

    // MultifaceSpreader with SculkVeinBlock's SculkVeinSpreaderConfig (the vein spreader, and the same-position one
    // that SculkBehaviour.DEFAULT spreads with)
    long spreadAll(Block state, int x, int y, int z, bool samePositionOnly);
    [[nodiscard]] bool veinCanSpreadFrom(Block state, int face) const { return !same(state, vein_) || hasFace(state, face); }
    bool spreadFromFaceTowardDirection(Block state, int x, int y, int z, int face, int toward, bool samePositionOnly);
    [[nodiscard]] std::optional<SculkSpreadPos> getSpreadFromFaceTowardDirection(Block state, int x, int y, int z, int face, int toward,
                                                                                bool samePositionOnly) const;
    [[nodiscard]] static SculkSpreadPos spreadPosFor(int type, int x, int y, int z, int face, int toward);
    [[nodiscard]] bool canSpreadInto(int x, int y, int z, const SculkSpreadPos& pos) const;
    [[nodiscard]] bool stateCanBeReplaced(int x, int y, int z, const SculkSpreadPos& pos, Block target) const;
    [[nodiscard]] bool canBePlacedOn(Block state, const SculkSpreadPos& pos) const;
    [[nodiscard]] std::optional<Block> stateForPlacement(Block state, const SculkSpreadPos& pos) const;
    bool placeVein(Block state, const SculkSpreadPos& pos);

    Context& context_;
    std::vector<SculkCursor> cursors_;
    int chargeCount_ = 1, amountPerCharge_ = 1, spreadAttempts_ = 1, growthRounds_ = 0, spreadRounds_ = 0;
    Block sculk_, vein_, catalyst_, shrieker_, sensor_, water_, movingPiston_;
};

SculkPatch::SculkPatch(Context& context, const nlohmann::json& config)
    : context_(context), sculk_(blockNamed(context, "minecraft:sculk")), vein_(blockNamed(context, "minecraft:sculk_vein")),
      catalyst_(blockNamed(context, "minecraft:sculk_catalyst")), shrieker_(blockNamed(context, "minecraft:sculk_shrieker")),
      sensor_(blockNamed(context, "minecraft:sculk_sensor")), water_(blockNamed(context, "minecraft:water")),
      movingPiston_(blockNamed(context, "minecraft:moving_piston")) {
    // The codec's own ranges (Codec.intRange) are the clamp here: the game refuses data outside them.
    chargeCount_ = std::clamp(intOf(config, "charge_count", 1), 1, 32);
    amountPerCharge_ = std::clamp(intOf(config, "amount_per_charge", 1), 1, 500);
    spreadAttempts_ = std::clamp(intOf(config, "spread_attempts", 1), 1, 64);
    growthRounds_ = std::clamp(intOf(config, "growth_rounds", 0), 0, 8);
    spreadRounds_ = std::clamp(intOf(config, "spread_rounds", 0), 0, 8);
}

// SculkPatchFeature.canSpreadFrom: sculk (or a vein) spreads from itself; air or a water source spreads if a solid
// block is beside it.
bool SculkPatch::canSpreadFrom(int x, int y, int z) const {
    const Block state = at(x, y, z);
    if (roleOf(state) != SculkRole::Default) return true;
    if (!isAir(state) && !(same(state, water_) && info(state).fluidLevel == 0)) return false;
    for (int dir = 0; dir < 6; ++dir) {
        const GrowthFace& face = kGrowthFaces[dir];
        if (isFullBlock(at(x + face.dx, y + face.dy, z + face.dz))) return true;
    }
    return false;
}

// SculkSpreader.addCursors: one cursor per 1000 charge (the patch's 32 fit in one), and never more than 32 cursors.
void SculkPatch::addCursors(int x, int y, int z, int amount) {
    while (amount > 0) {
        const int charge = std::min(amount, kSculkMaxCharge);
        if (static_cast<int>(cursors_.size()) < kSculkMaxCursors) cursors_.push_back(SculkCursor{x, y, z, charge, 0, 1});
        amount -= charge;
    }
}

// SculkSpreader.updateCursors. The position-to-charge map the game builds alongside only feeds its sculk particles,
// and world generation never merges cursors, so what is kept is the cursors that still hold charge, in their order.
void SculkPatch::updateCursors(int originX, int originY, int originZ, bool spreadVeins) {
    if (cursors_.empty()) return;
    std::vector<SculkCursor> next;
    next.reserve(cursors_.size());
    for (SculkCursor cursor : cursors_) {
        if (unreasonable(cursor, originX, originY, originZ)) continue;
        update(cursor, originX, originY, originZ, spreadVeins);
        if (cursor.charge <= 0) continue;  // (the game puts its sculk charge particle here)
        next.push_back(cursor);
    }
    cursors_ = std::move(next);
}

// ChargeCursor.isPosUnreasonable: further than 1024 blocks (per axis) from the patch's origin.
bool SculkPatch::unreasonable(const SculkCursor& cursor, int originX, int originY, int originZ) const {
    const int dx = std::abs(cursor.x - originX), dy = std::abs(cursor.y - originY), dz = std::abs(cursor.z - originZ);
    return std::max(dx, std::max(dy, dz)) > kSculkMaxCursorDistance;
}

// ChargeCursor.update
void SculkPatch::update(SculkCursor& cursor, int originX, int originY, int originZ, bool spreadVeins) {
    // shouldUpdate: the world generation spreader always ticks (the level one asks whether its chunk is ticking)
    if (cursor.charge <= 0) return;
    if (cursor.updateDelay > 0) {
        --cursor.updateDelay;
        return;
    }
    Block state = at(cursor.x, cursor.y, cursor.z);
    SculkRole role = roleOf(state);
    if (spreadVeins && attemptSpreadVein(state, role, cursor)) {
        if (canChangeBlockStateOnSpread(role)) {
            state = at(cursor.x, cursor.y, cursor.z);
            role = roleOf(state);
        }
        // (the game plays SCULK_BLOCK_SPREAD here: the decoration is silent)
    }
    cursor.charge = attemptUseCharge(cursor, originX, originY, originZ, spreadVeins, role);
    if (cursor.charge <= 0) {
        onDischarged(state, cursor.x, cursor.y, cursor.z);
        return;
    }
    int nextX = 0, nextY = 0, nextZ = 0;
    if (validMovementPos(cursor, originX, originZ, nextX, nextY, nextZ)) {
        onDischarged(state, cursor.x, cursor.y, cursor.z);
        cursor.x = nextX;
        cursor.y = nextY;
        cursor.z = nextZ;
        state = at(nextX, nextY, nextZ);
    } else {
        // world generation: a cursor that cannot move is finished (the level spreader would keep it)
        onDischarged(state, cursor.x, cursor.y, cursor.z);
        cursor.charge = 0;
        return;
    }
    // (the faces of a sculk vein -- or none at all for sculk itself -- which only the spreading above reads, and the
    // level's particles)
    if (roleOf(state) != SculkRole::Default) {
        cursor.faces = availableFaces(state);
        cursor.hasFacings = true;
    }
    cursor.decayDelay = updateDecayDelay(cursor.decayDelay, role);
    cursor.updateDelay = 1;  // getSculkSpreadDelay, the same for all three behaviours
}

// ChargeCursor.getValidMovementPos: the first neighbour (the 18 offsets in a shuffled order) that is a sculk block
// within the spread's reach and unobstructed, preferring one whose vein has a substrate to grow on.
bool SculkPatch::validMovementPos(const SculkCursor& cursor, int originX, int originZ, int& outX, int& outY, int& outZ) {
    std::array<int, 18> order{};
    for (int i = 0; i < 18; ++i) order[static_cast<std::size_t>(i)] = i;
    shuffleFixed(order, context_.random);
    bool found = false;
    for (const int index : order) {
        const int x = cursor.x + kSculkNeighbours[index][0], y = cursor.y + kSculkNeighbours[index][1], z = cursor.z + kSculkNeighbours[index][2];
        if (!canMoveToPos(x, y, z, originX, originZ)) continue;
        const Block state = at(x, y, z);
        if (roleOf(state) == SculkRole::Default) continue;
        if (!isMovementUnobstructed(cursor.x, cursor.y, cursor.z, x, y, z)) continue;
        outX = x;
        outY = y;
        outZ = z;
        found = true;
        if (hasSubstrateAccess(state, x, y, z)) break;
    }
    return found;
}

// ChargeCursor.canMoveToPos: in world generation, within 12 blocks of the origin in x and z.
bool SculkPatch::canMoveToPos(int x, int y, int z, int originX, int originZ) const {
    (void)y;
    const int dx = x - originX, dz = z - originZ;
    return dx * dx + dz * dz <= kSculkMaxSpread * kSculkMaxSpread;
}

// ChargeCursor.isMovementUnobstructed: a diagonal step needs a clear way round, one of the two axes it does not move
// along must be open.
bool SculkPatch::isMovementUnobstructed(int x, int y, int z, int targetX, int targetY, int targetZ) const {
    if (std::abs(targetX - x) + std::abs(targetY - y) + std::abs(targetZ - z) == 1) return true;
    const int dx = targetX - x, dy = targetY - y, dz = targetZ - z;
    const int dirX = dx < 0 ? 4 : 5;  // WEST / EAST
    const int dirY = dy < 0 ? 0 : 1;  // DOWN / UP
    const int dirZ = dz < 0 ? 2 : 3;  // NORTH / SOUTH
    if (dx == 0) return unobstructed(x, y, z, dirY) || unobstructed(x, y, z, dirZ);
    if (dy == 0) return unobstructed(x, y, z, dirX) || unobstructed(x, y, z, dirZ);
    return unobstructed(x, y, z, dirX) || unobstructed(x, y, z, dirY);
}

// ChargeCursor.isUnobstructed: the neighbour's face toward this position is not sturdy (read as a full collision cube).
bool SculkPatch::unobstructed(int x, int y, int z, int dir) const {
    const GrowthFace& face = kGrowthFaces[dir];
    return !isFullBlock(at(x + face.dx, y + face.dy, z + face.dz));
}

// SculkVeinBlock.hasSubstrateAccess: a vein with a face toward a block the sculk may replace is worth stopping at.
bool SculkPatch::hasSubstrateAccess(Block state, int x, int y, int z) const {
    if (!same(state, vein_)) return false;
    for (int dir = 0; dir < 6; ++dir) {
        if (!hasFace(state, dir)) continue;
        const GrowthFace& face = kGrowthFaces[dir];
        if (inTag("minecraft:sculk_replaceable", at(x + face.dx, y + face.dy, z + face.dz))) return true;
    }
    return false;
}

// SculkBehaviour.attemptUseCharge, by the block's behaviour.
int SculkPatch::attemptUseCharge(SculkCursor& cursor, int originX, int originY, int originZ, bool spreadVeins, SculkRole role) {
    switch (role) {
        case SculkRole::Sculk: return sculkUseCharge(cursor, originX, originY, originZ);
        case SculkRole::Vein: return veinUseCharge(cursor, spreadVeins);
        default: return cursor.decayDelay > 0 ? cursor.charge : 0;
    }
}

// SculkBehaviour.attemptSpreadVein. A sculk block and a sculk vein use the interface's default (the vein spreader,
// three spread types). Every other block uses SculkBehaviour.DEFAULT, which picks between three branches by the faces
// of the last sculk block the cursor stood on: none at all -- the same-position spreader; some -- put the vein back
// where it stands with the faces that still hold it (SculkVeinBlock.regrow); an empty set (it stood on sculk, which has
// no faces) -- the interface default.
bool SculkPatch::attemptSpreadVein(Block state, SculkRole role, SculkCursor& cursor) {
    if (role != SculkRole::Default) return spreadAll(state, cursor.x, cursor.y, cursor.z, false) > 0;
    if (!cursor.hasFacings) return spreadAll(state, cursor.x, cursor.y, cursor.z, true) > 0;
    if (cursor.faces != 0) return (isAir(state) || info(state).has(kStateWater)) && regrow(state, cursor.x, cursor.y, cursor.z, cursor.faces);
    return spreadAll(state, cursor.x, cursor.y, cursor.z, false) > 0;
}

// MultifaceBlock.availableFaces: the faces a state has set (none at all for a block that has no faces).
int SculkPatch::availableFaces(Block state) const {
    int faces = 0;
    for (int dir = 0; dir < 6; ++dir) {
        if (hasFace(state, dir)) faces |= 1 << dir;
    }
    return faces;
}

// SculkVeinBlock.regrow: a vein where the cursor stands, its faces the ones that still have something to hold them,
// waterlogged where the position held water.
bool SculkPatch::regrow(Block state, int x, int y, int z, int faces) const {
    Block vein = vein_;
    bool any = false;
    for (int dir = 0; dir < 6; ++dir) {
        if ((faces & (1 << dir)) == 0) continue;
        const GrowthFace& face = kGrowthFaces[dir];
        // MultifaceBlock.canAttachTo(level, pos, direction): a full face toward this position
        if (!isFullBlock(at(x + face.dx, y + face.dy, z + face.dz))) continue;
        vein = context_.registry.with(vein, face.property, "true");
        any = true;
    }
    if (!any) return false;
    if (info(state).has(kStateWater) || info(state).has(kStateLava)) vein = context_.registry.with(vein, "waterlogged", "true");
    context_.world.set(x, y, z, vein);
    return true;
}

// The vein behaviour's onDischarged: take back the faces that point at sculk, and go back to air or water when no face
// is left. (SculkBlock and the default behaviour have nothing to do here.)
void SculkPatch::onDischarged(Block state, int x, int y, int z) {
    if (!same(state, vein_)) return;
    for (int dir = 0; dir < 6; ++dir) {
        if (!hasFace(state, dir)) continue;
        const GrowthFace& face = kGrowthFaces[dir];
        if (!same(at(x + face.dx, y + face.dy, z + face.dz), sculk_)) continue;
        state = context_.registry.with(state, face.property, "false");
    }
    if (!hasAnyFace(state)) state = info(at(x, y, z)).has(kStateWater) ? water_ : Block::Air;
    context_.world.set(x, y, z, state);
}

// SculkBlock.attemptUseCharge: the charge is spent growing a sculk sensor or a shrieker above, or (where it cannot
// grow) decays a little faster the further the cursor is from the patch's origin.
int SculkPatch::sculkUseCharge(const SculkCursor& cursor, int originX, int originY, int originZ) {
    const int charge = cursor.charge;
    if (charge == 0 || context_.random.nextInt(kSculkChargeDecayRate) != 0) return charge;
    const double dx = static_cast<double>(cursor.x - originX), dy = static_cast<double>(cursor.y - originY),
                 dz = static_cast<double>(cursor.z - originZ);
    const bool nearOrigin = dx * dx + dy * dy + dz * dz < static_cast<double>(kSculkNoGrowthRadius * kSculkNoGrowthRadius);
    if (!nearOrigin && canPlaceGrowth(cursor.x, cursor.y, cursor.z)) {
        if (context_.random.nextInt(kSculkGrowthSpawnCost) < charge) {
            const Block growth = randomGrowthState(cursor.x, cursor.y + 1, cursor.z);
            // (the game asks its block event here, plays the place sound, then writes the growth)
            context_.world.set(cursor.x, cursor.y + 1, cursor.z, growth);
        }
        return std::max(0, charge - kSculkGrowthSpawnCost);
    }
    return context_.random.nextInt(kSculkAdditionalDecayRate) != 0
               ? charge
               : charge - (nearOrigin ? 1 : decayPenalty(cursor, originX, originY, originZ, charge));
}

// SculkBlock.getDecayPenalty: the charge lost grows with the square of the distance from the origin, capped at half.
int SculkPatch::decayPenalty(const SculkCursor& cursor, int originX, int originY, int originZ, int charge) {
    const int radius = kSculkNoGrowthRadius;
    const double dx = static_cast<double>(cursor.x - originX), dy = static_cast<double>(cursor.y - originY),
                 dz = static_cast<double>(cursor.z - originZ);
    const float distance = static_cast<float>(std::sqrt(dx * dx + dy * dy + dz * dz)) - static_cast<float>(radius);
    const float squared = distance * distance;                           // Mth.square(float)
    const int span = (24 - radius) * (24 - radius);                      // Mth.square(int)
    const float factor = std::min(1.0f, squared / static_cast<float>(span));
    return std::max(1, static_cast<int>(static_cast<float>(charge) * factor * 0.5f));
}

// SculkBlock.canPlaceGrowth: the block above must be open, and there may be at most two growth inhibitors (a sculk
// sensor or a shrieker) in the 9 x 3 x 9 box over the position.
bool SculkPatch::canPlaceGrowth(int x, int y, int z) const {
    const Block above = at(x, y + 1, z);
    if (!isAir(above) && !(same(above, water_) && info(above).has(kStateWater))) return false;
    int inhibited = 0;
    for (int dz = -4; dz <= 4; ++dz) {
        for (int dx = -4; dx <= 4; ++dx) {
            for (int dy = 0; dy <= 2; ++dy) {
                if (inTag("minecraft:sculk_growth_inhibitors", at(x + dx, y + dy, z + dz))) ++inhibited;
            }
        }
    }
    return inhibited <= 2;  // BlockMatcher.atMostMatched(2)
}

// SculkBlock.getRandomGrowthState: a shrieker one time in eleven (it can summon in world generation), else a sensor;
// waterlogged where the position holds water.
Block SculkPatch::randomGrowthState(int x, int y, int z) {
    Block state = context_.random.nextInt(11) == 0 ? context_.registry.with(shrieker_, "can_summon", "true") : sensor_;
    const StateInfo& there = info(at(x, y, z));
    if (!context_.registry.get(state, "waterlogged").empty() && (there.has(kStateWater) || there.has(kStateLava))) {
        state = context_.registry.with(state, "waterlogged", "true");
    }
    return state;
}

// SculkVeinBlock.attemptUseCharge: leaves the sculk it spread and pays one charge for it; otherwise one time in
// chargeDecayRate it halves what it has. (The roll is not drawn when it did spread: the game's short circuit.)
int SculkPatch::veinUseCharge(SculkCursor& cursor, bool spreadVeins) {
    if (spreadVeins && attemptPlaceSculk(cursor)) return cursor.charge - 1;
    return context_.random.nextInt(kSculkChargeDecayRate) == 0 ? mthFloorF(static_cast<float>(cursor.charge) * 0.5f) : cursor.charge;
}

// SculkVeinBlock.attemptPlaceSculk: the first face of this vein that looks at a block the sculk may replace takes
// sculk, that sculk spreads veins of its own, and the veins beside it give back the faces that point at sculk.
bool SculkPatch::attemptPlaceSculk(const SculkCursor& cursor) {
    const Block state = at(cursor.x, cursor.y, cursor.z);
    std::array<int, 6> dirs{};
    for (int i = 0; i < 6; ++i) dirs[static_cast<std::size_t>(i)] = i;  // Direction.allShuffled
    shuffleFixed(dirs, context_.random);
    for (const int face : dirs) {
        if (!hasFace(state, face)) continue;
        const GrowthFace& dir = kGrowthFaces[face];
        const int x = cursor.x + dir.dx, y = cursor.y + dir.dy, z = cursor.z + dir.dz;
        if (!inTag("minecraft:sculk_replaceable_world_gen", at(x, y, z))) continue;
        // (the game asks its block event here, which always allows this in world generation, and sounds the spread)
        context_.world.set(x, y, z, sculk_);
        spreadAll(sculk_, x, y, z, false);
        for (int other = 0; other < 6; ++other) {
            if (other == opposite(face)) continue;
            const GrowthFace& side = kGrowthFaces[other];
            const int vx = x + side.dx, vy = y + side.dy, vz = z + side.dz;
            const Block there = at(vx, vy, vz);
            if (same(there, vein_)) onDischarged(there, vx, vy, vz);
        }
        return true;
    }
    return false;
}

// MultifaceSpreader.spreadAll: for every face the state can spread from, all six directions toward, in Direction's
// order. The count is how many placements it made; the caller only asks whether it made any.
long SculkPatch::spreadAll(Block state, int x, int y, int z, bool samePositionOnly) {
    long placed = 0;
    for (int face = 0; face < 6; ++face) {
        if (!veinCanSpreadFrom(state, face)) continue;
        for (int toward = 0; toward < 6; ++toward) {
            if (spreadFromFaceTowardDirection(state, x, y, z, face, toward, samePositionOnly)) ++placed;
        }
    }
    return placed;
}

// MultifaceSpreader.spreadFromFaceTowardDirection: one spread type's position, if it can be spread into.
bool SculkPatch::spreadFromFaceTowardDirection(Block state, int x, int y, int z, int face, int toward, bool samePositionOnly) {
    const std::optional<SculkSpreadPos> pos = getSpreadFromFaceTowardDirection(state, x, y, z, face, toward, samePositionOnly);
    if (!pos) return false;
    return placeVein(at(pos->x, pos->y, pos->z), *pos);
}

// MultifaceSpreader.getSpreadFromFaceTowardDirection
std::optional<SculkSpreadPos> SculkPatch::getSpreadFromFaceTowardDirection(Block state, int x, int y, int z, int face, int toward,
                                                                           bool samePositionOnly) const {
    if (axisOf(toward) == axisOf(face)) return std::nullopt;
    if (same(state, vein_) && !(hasFace(state, face) && !hasFace(state, toward))) return std::nullopt;
    // DEFAULT_SPREAD_ORDER is SAME_POSITION, SAME_PLANE, WRAP_AROUND; the same-position spreader has the first alone.
    const int types = samePositionOnly ? 1 : 3;
    for (int type = 0; type < types; ++type) {
        const SculkSpreadPos pos = spreadPosFor(type, x, y, z, face, toward);
        if (canSpreadInto(x, y, z, pos)) return pos;
    }
    return std::nullopt;
}

// MultifaceSpreader$SpreadType.getSpreadPos, with (toward, face) as the game passes them.
SculkSpreadPos SculkPatch::spreadPosFor(int type, int x, int y, int z, int face, int toward) {
    const GrowthFace& to = kGrowthFaces[toward];
    if (type == 0) return {x, y, z, toward};                                         // SAME_POSITION
    if (type == 1) return {x + to.dx, y + to.dy, z + to.dz, face};                   // SAME_PLANE
    const GrowthFace& from = kGrowthFaces[face];                                      // WRAP_AROUND
    return {x + from.dx + to.dx, y + from.dy + to.dy, z + from.dz + to.dz, opposite(toward)};
}

// SculkVeinSpreaderConfig.canSpreadInto: the target may be replaced, and a vein may sit against the block behind it.
bool SculkPatch::canSpreadInto(int x, int y, int z, const SculkSpreadPos& pos) const {
    const Block target = at(pos.x, pos.y, pos.z);
    return stateCanBeReplaced(x, y, z, pos, target) && canBePlacedOn(target, pos);
}

// SculkVeinSpreaderConfig.stateCanBeReplaced
bool SculkPatch::stateCanBeReplaced(int x, int y, int z, const SculkSpreadPos& pos, Block target) const {
    const GrowthFace& face = kGrowthFaces[pos.face];
    const Block neighbour = at(pos.x + face.dx, pos.y + face.dy, pos.z + face.dz);
    if (same(neighbour, sculk_) || same(neighbour, catalyst_) || same(neighbour, movingPiston_)) return false;
    if (std::abs(pos.x - x) + std::abs(pos.y - y) + std::abs(pos.z - z) == 2) {
        const GrowthFace& behind = kGrowthFaces[opposite(pos.face)];
        if (isFullBlock(at(x + behind.dx, y + behind.dy, z + behind.dz))) return false;
    }
    const StateInfo& there = info(target);
    const bool fluid = there.has(kStateWater) || there.has(kStateLava);
    if (fluid && !there.has(kStateWater)) return false;  // a fluid that is not water holds no vein
    if (inTag("minecraft:fire", target)) return false;
    if (there.has(kStateReplaceable)) return true;  // BlockState.canBeReplaced
    // DefaultSpreaderConfig.stateCanBeReplaced: air, a vein, or a water source
    return isAir(target) || same(target, vein_) || (same(target, water_) && there.fluidLevel == 0);
}

// MultifaceBlock.isValidStateForPlacement: the face must be free and the block behind it must hold it.
bool SculkPatch::canBePlacedOn(Block state, const SculkSpreadPos& pos) const {
    if (same(state, vein_) && hasFace(state, pos.face)) return false;
    const GrowthFace& face = kGrowthFaces[pos.face];
    // MultifaceBlock.canAttachTo: a full face toward this position (read as a full collision cube)
    return isFullBlock(at(pos.x + face.dx, pos.y + face.dy, pos.z + face.dz));
}

// SpreadConfig.getStateForPlacement: a vein with this face set, waterlogged where what it replaces was water.
std::optional<Block> SculkPatch::stateForPlacement(Block state, const SculkSpreadPos& pos) const {
    if (!canBePlacedOn(state, pos)) return std::nullopt;
    Block placed = state;
    if (!same(state, vein_)) {
        const StateInfo& there = info(state);
        placed = (there.has(kStateWater) && there.fluidLevel == 0) ? context_.registry.with(vein_, "waterlogged", "true") : vein_;
    }
    return context_.registry.with(placed, kGrowthFaces[pos.face].property, "true");
}

// SpreadConfig.placeBlock
bool SculkPatch::placeVein(Block state, const SculkSpreadPos& pos) {
    const std::optional<Block> placed = stateForPlacement(state, pos);
    if (!placed) return false;
    context_.world.set(pos.x, pos.y, pos.z, *placed);
    return true;
}

// SculkPatchFeature.place: the rounds of charge and spread.
bool SculkPatch::place(int x, int y, int z) {
    if (!canSpreadFrom(x, y, z)) return false;
    cursors_.clear();
    const int rounds = spreadRounds_ + growthRounds_;
    for (int round = 0; round < rounds; ++round) {
        for (int i = 0; i < chargeCount_; ++i) addCursors(x, y, z, amountPerCharge_);
        const bool spreadVeins = round < spreadRounds_;
        for (int attempt = 0; attempt < spreadAttempts_; ++attempt) updateCursors(x, y, z, spreadVeins);
        cursors_.clear();
    }
    return true;
}

}  // namespace

bool placeSculkPatch(Context& context, const nlohmann::json& config, int x, int y, int z) {
    SculkPatch patch(context, config);
    return patch.place(x, y, z);
}

}  // namespace features
}  // namespace falcon
