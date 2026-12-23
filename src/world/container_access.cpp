#include "falcon/world/container_access.hpp"

#include <algorithm>

namespace falcon {

namespace {

// The kinds whose contents are a plain list of slots a mod may read and write. A beacon's one slot (its payment), a lectern's (its book) and the crafter's
// nine (its grid) are the block's own state, and the ender chest's are the player's: their windows have rules this would go around.
bool holdsPlainItems(StorageKind kind) {
    switch (kind) {
        case StorageKind::Chest:
        case StorageKind::Barrel:
        case StorageKind::Shulker:
        case StorageKind::Hopper:
        case StorageKind::Dispenser:
        case StorageKind::Furnace:
        case StorageKind::BlastFurnace:
        case StorageKind::Smoker:
        case StorageKind::BrewingStand:
        case StorageKind::ModContainer: return true;
        case StorageKind::None:
        case StorageKind::EnderChest:
        case StorageKind::Beacon:
        case StorageKind::Lectern:
        case StorageKind::Crafter:
        case StorageKind::Spawner: return false;
    }
    return false;
}

}  // namespace

ContainerStatus ContainerAccess::kindAt(const BlockStorages::Pos& pos, StorageKind& kind, int& slots) const {
    if (remote_) return ContainerStatus::Remote;
    if (!level_.isLoaded(pos[0], pos[2])) return ContainerStatus::NotLoaded;
    const Block block = level_.block(pos[0], pos[1], pos[2]);
    int modSlots = 0;
    const StorageKind found = behaviours_ != nullptr ? storageKindOf(registry_, *behaviours_, block, &modSlots) : storageKindOf(registry_.type(block).name);
    if (!holdsPlainItems(found)) return ContainerStatus::NotAContainer;
    const int count = found == StorageKind::ModContainer ? std::clamp(modSlots, 0, kMaxContainerSlots) : storageSlotCount(found);
    if (count <= 0) return ContainerStatus::NotAContainer;
    // A storage of another kind kept at that position is one the block left behind (the session drops it when the block is replaced): it is not this
    // block's to read, and making a fresh one here would throw those items away.
    if (const BlockStorage* existing = storages_.find(pos); existing != nullptr && existing->kind != found) return ContainerStatus::NotAContainer;
    kind = found;
    slots = count;
    return ContainerStatus::Ok;
}

ContainerInfo ContainerAccess::info(const BlockStorages::Pos& pos) const {
    ContainerInfo out;
    out.status = kindAt(pos, out.kind, out.slots);
    if (out.status != ContainerStatus::Ok) {
        out.kind = StorageKind::None;
        out.slots = 0;
    }
    return out;
}

ContainerRead ContainerAccess::read(const BlockStorages::Pos& pos, int slot) const {
    ContainerRead out;
    StorageKind kind = StorageKind::None;
    int slots = 0;
    out.status = kindAt(pos, kind, slots);
    if (out.status != ContainerStatus::Ok) return out;
    if (slot < 0 || slot >= slots) {
        out.status = ContainerStatus::BadSlot;
        return out;
    }
    if (BlockStorage* storage = storages_.find(pos); storage != nullptr) out.stack = storage->items.item(slot);
    return out;
}

ContainerRead ContainerAccess::take(const BlockStorages::Pos& pos, int slot, int count) {
    ContainerRead out;
    StorageKind kind = StorageKind::None;
    int slots = 0;
    out.status = kindAt(pos, kind, slots);
    if (out.status != ContainerStatus::Ok) return out;
    if (slot < 0 || slot >= slots) {
        out.status = ContainerStatus::BadSlot;
        return out;
    }
    BlockStorage* storage = storages_.find(pos);
    if (storage == nullptr) {
        out.status = ContainerStatus::Empty;  // (never opened, and nothing was ever put in: it holds nothing)
        return out;
    }
    ItemStack& stack = storage->items.item(slot);
    if (stack.isEmpty()) {
        out.status = ContainerStatus::Empty;
        return out;
    }
    const int wanted = count <= 0 ? stack.count : std::min({count, kMaxContainerMove, stack.count});
    if (wanted <= 0) {
        out.status = ContainerStatus::Empty;
        return out;
    }
    out.stack = stack.split(wanted);
    storage->items.setChanged();
    return out;
}

ContainerPut ContainerAccess::put(const BlockStorages::Pos& pos, int slot, const ItemStack& stack) {
    ContainerPut out;
    out.leftover = stack;
    StorageKind kind = StorageKind::None;
    int slots = 0;
    out.status = kindAt(pos, kind, slots);
    if (out.status != ContainerStatus::Ok) return out;
    if (stack.isEmpty()) {
        out.leftover = ItemStack();  // (nothing to put: it all "fitted")
        return out;
    }
    if (slot < 0 || slot >= slots) {
        out.status = ContainerStatus::BadSlot;
        return out;
    }
    // The block's own storage (made empty for a container nobody has opened yet, as opening its window would make it).
    BlockStorage& storage = kind == StorageKind::ModContainer ? storages_.ensure(pos, kind, slots) : storages_.ensure(pos, kind);
    ItemStack& destination = storage.items.item(slot);
    const int maxStack = std::max(1, stack.maxStackSize());
    int moved = 0;
    if (destination.isEmpty()) {
        moved = std::min(stack.count, maxStack);
        destination = stack.copyWithCount(moved);
    } else if (isSameItemSameComponents(destination, stack)) {
        const int room = std::max(0, maxStack - destination.count);
        moved = std::min(stack.count, room);
        if (moved > 0) destination.grow(moved);
    } else {
        out.status = ContainerStatus::Full;  // the slot holds another item: none of this one fits
        return out;
    }
    if (moved <= 0) {
        out.status = ContainerStatus::Full;
        return out;
    }
    storage.items.setChanged();
    out.moved = moved;
    out.leftover = stack.copyWithCount(stack.count - moved);
    return out;
}

}  // namespace falcon
