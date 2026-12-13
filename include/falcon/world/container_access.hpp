#pragma once

// A container block's contents, by position, as a mod sees them: how many slots it has, what one slot holds, taking a stack out and putting one in. It is
// the same BlockStorage the container windows use (world/block_containers.hpp, GameSession::storages_), not a second copy: a chest, barrel, shulker box,
// hopper, dispenser or dropper, furnace, blast furnace, smoker, brewing stand, or a block a mod registered that said it holds items.
//
// Consistency with an open window. The window's menu (RemoteMenu) holds a Container* that is the very BlockStorage::items of the block — or, for a double
// chest, a CompoundContainer over the two halves' — so a write here is in the slots the window reads on its next frame, and the window's own clicks land in
// the same stack this reads. Nothing is copied in either direction. The positions whose storage a window might hold are never replaced: a storage is made
// again only for a kind that is not there or when a mod block's slot count changed (BlockStorages::ensure), and this refuses a position whose stored kind no
// longer matches the block standing there (the session drops such a storage when the block is replaced, and shuts the window).
//
// The rules the calls keep (like world/mod_world.hpp's):
//   * a chunk that is not loaded is answered NotLoaded and nothing is read or written; a block that holds no plain items answers NotAContainer;
//   * a world that is a server's answers Remote: its containers are the server's, and a client-side write would only make the two disagree;
//   * a slot outside the container, or a stack that does not fit, answers BadSlot / Full and nothing changes (a partial put moves what fits and says so);
//   * a double chest is asked of by either of its two positions, and each is its own 27 slots (the game's DoubleBlockCombiner: the two halves are one
//     window, and a write to one half is in that window's first or second 27, as its position is the "first" or the "second" block).
//
// The three blocks whose window is a block's own state rather than a plain container are not opened here: a beacon's payment slot, a lectern's book and the
// crafter's grid answer NotAContainer (their windows keep to rules of their own); the ender chest's 27 slots are the player's, not a block's.
#include "falcon/world/block_behaviours.hpp"
#include "falcon/world/block_containers.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/item_stack.hpp"

#include <array>
#include <cstdint>

namespace falcon {

// What a mod's call answered. Ok means done; every other value means nothing (or, for a put, only part) was done.
enum class ContainerStatus : std::int32_t {
    Ok = 0,
    NotLoaded = -1,      // no chunk at that position: nothing was read or written
    NotAContainer = -2,  // the block there holds no plain container of items (or holds them in a window of its own rules: beacon, lectern, crafter)
    Remote = -3,         // the world is a server's: what its containers hold is the server's to say
    BadSlot = -4,        // the slot is outside the container
    Empty = -5,          // the slot was empty: nothing to take
    Full = -6,           // nothing fitted (the slot holds another item, or is a full stack of this one)
};

// The most slots one container block can have here: six rows of nine, the most a mod container's window shows.
inline constexpr int kMaxContainerSlots = 54;
// The most one take or put call moves in one slot (one stack of the game's widest, 99); a count above it is clamped.
inline constexpr int kMaxContainerMove = 99;

// The container at one position: what it is and how many slots it has (0 with any status but Ok).
struct ContainerInfo {
    ContainerStatus status = ContainerStatus::Ok;
    StorageKind kind = StorageKind::None;
    int slots = 0;
};

// One slot read, or taken out. `stack` is empty (an empty stack, count 0) when the slot was empty or the call failed.
struct ContainerRead {
    ContainerStatus status = ContainerStatus::Ok;
    ItemStack stack;
};

// A put: `moved` items went in (0 with Full), and `leftover` is what did not fit (empty when it all went in). A partial put answers Ok with a leftover.
struct ContainerPut {
    ContainerStatus status = ContainerStatus::Ok;
    ItemStack leftover;
    int moved = 0;
};

class ContainerAccess {
public:
    // `storages` is the session's (or a test's), `level` the world the block stands in, `behaviours` what a mod block declared (may be null), and
    // `remote` true when the open world is a server's. Main thread only, like every other part of the session.
    ContainerAccess(BlockStorages& storages, const BlockRegistry& registry, const BlockBehaviours* behaviours, const Level& level, bool remote)
        : storages_(storages), registry_(registry), behaviours_(behaviours), level_(level), remote_(remote) {}

    // What the block at `pos` holds: the kind of container, and its slot count.
    [[nodiscard]] ContainerInfo info(const BlockStorages::Pos& pos) const;
    // The stack in one slot, copied (the container is never handed out). An empty slot answers Ok with an empty stack.
    [[nodiscard]] ContainerRead read(const BlockStorages::Pos& pos, int slot) const;
    // Up to `count` of a slot taken out; count <= 0 takes the whole slot. Empty if the slot was empty.
    [[nodiscard]] ContainerRead take(const BlockStorages::Pos& pos, int slot, int count = 0);
    // `stack` put into one slot: onto a stack of the same item and components, or into an empty slot. The slot's own stack size is the limit.
    [[nodiscard]] ContainerPut put(const BlockStorages::Pos& pos, int slot, const ItemStack& stack);

private:
    // The kind and slot count of the block at `pos`, or the status that keeps it from being used.
    [[nodiscard]] ContainerStatus kindAt(const BlockStorages::Pos& pos, StorageKind& kind, int& slots) const;

    BlockStorages& storages_;
    const BlockRegistry& registry_;
    const BlockBehaviours* behaviours_;
    const Level& level_;
    bool remote_;
};

}  // namespace falcon
