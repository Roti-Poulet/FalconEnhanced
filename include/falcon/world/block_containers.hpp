#pragma once

#include "falcon/assets/nbt.hpp"
#include "falcon/world/block_behaviours.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/inventory.hpp"
#include "falcon/world/recipes.hpp"

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace falcon {

// The blocks that hold items (the game's block entities with a container): what each one is, and so how many slots it has and which window it opens.
// ModContainer is a block a mod registered that said it holds items: its slot count and its window's title come from its behaviour, not from a kind.
// Lectern is one slot with a book on it; Crafter is the nine-slot grid a redstone pulse crafts from.
enum class StorageKind : std::uint8_t { None, Chest, EnderChest, Barrel, Shulker, Hopper, Dispenser, Furnace, BlastFurnace, Smoker, BrewingStand, ModContainer, Beacon, Lectern, Crafter, Spawner };

// The kind of a block by its name ("chest", "trapped_chest", "barrel", "red_shulker_box", "hopper", "dropper", "blast_furnace" ...); None for any other block.
[[nodiscard]] StorageKind storageKindOf(std::string_view blockName);
// The same for a block, with a mod block answered by its behaviour: ModContainer when it declared slots (which are put in `slots`) and the language key of its
// window (in `titleKey`). A block that holds nothing is None.
[[nodiscard]] StorageKind storageKindOf(const BlockRegistry& registry, const BlockBehaviours& behaviours, Block block, int* slots = nullptr, std::string* titleKey = nullptr);
[[nodiscard]] int storageSlotCount(StorageKind kind);
[[nodiscard]] inline bool isFurnaceKind(StorageKind kind) { return kind == StorageKind::Furnace || kind == StorageKind::BlastFurnace || kind == StorageKind::Smoker; }
// What a furnace of this kind cooks (RecipeType.SMELTING / BLASTING / SMOKING).
[[nodiscard]] CookingKind cookingKindOf(StorageKind kind);

// Two containers read as one (CompoundContainer): a double chest, the first half's slots then the second's.
class CompoundContainer final : public Container {
public:
    CompoundContainer(Container& first, Container& second) : first_(first), second_(second) {}
    [[nodiscard]] int size() const override { return first_.size() + second_.size(); }
    ItemStack& item(int slot) override { return slot < first_.size() ? first_.item(slot) : second_.item(slot - first_.size()); }
    void setChanged() override {
        first_.setChanged();
        second_.setChanged();
    }

private:
    Container& first_;
    Container& second_;
};

// What a furnace keeps besides its three slots (AbstractFurnaceBlockEntity): the fuel burning, the cooking, and the recipes it has made that the player is owed experience for.
struct FurnaceState {
    int litTimeRemaining = 0;  // ticks of burning left
    int litTotalTime = 0;      // what the fuel that is burning gave (the flame's height)
    int cookingProgress = 0;
    int cookingTotalTime = 0;
    std::map<std::string, int> recipesUsed;  // recipe id -> how many were made since the output was last taken
    int lastInput = -1;                      // the item in the input slot at the last tick (a new kind starts the cooking over); not saved
};

// What a brewing stand keeps (BrewingStandBlockEntity): the brew that is going and how much the blaze powder in the fuel slot
// still has. A brew takes 400 ticks and makes all three bottles at once; one piece of blaze powder is 20 of them.
inline constexpr int kBrewingTicks = 400;
inline constexpr int kBrewingPerPowder = 20;
struct BrewingState {
    int brewTime = 0;  // ticks left of the brew that is going (400 when it starts, 0 when none is)
    int fuel = 0;      // brews left of the powder in the fuel slot (20 when a piece is lit)
};

// What a beacon keeps (BeaconBlockEntity): the four layers of its pyramid that are whole (0..4) and the powers chosen for it (the effect ids
// without their namespace, "" for none). Its payment item is its one slot.
struct BeaconState {
    int level = 0;
    std::string primary, secondary;
};

// What a lectern keeps (LecternBlockEntity): the book in its one slot is in `items`, and this is how far it has been read. The redstone
// signal a comparator reads is worked out from the page (world/books.hpp: lecternSignal), so it is not stored.
struct LecternState {
    int page = 0;  // 0-based, the page the lectern is open at
};

// What a crafter keeps (CrafterBlockEntity): nine slots (`items`), the nine slots whose input is turned off (the window's little switches)
// and how far the crafting animation has got. `triggered` is the block's `triggered` property's own record, `crafting` the property the
// block shows while it works.
struct CrafterState {
    std::uint16_t disabled = 0;  // bit i: slot i takes no part in the craft
    int craftingTicks = 0;       // ticks of the craft animation left (CrafterBlockEntity.craftingTicks, 6 when a pulse starts one)
    bool crafting = false;       // the block's `crafting` property
    bool triggered = false;      // the block's `triggered` property
};

// What a monster spawner keeps (BaseSpawner): the mob it makes and the four numbers that decide when and where.
struct SpawnerState {
    std::string mob;          // "blaze", "zombie", ...; empty until set (a placed spawner or a structure's)
    int delay = 20;           // ticks until the next attempt (BaseSpawner's delay)
    int spawnCount = 4;       // entities tried each attempt
    int maxNearby = 6;        // no more of its own kind than this within spawnRange
    int spawnRange = 4;       // horizontal reach of a spawn attempt
    int requiredPlayerRange = 16;
};

// The contents of one block of the world.
struct BlockStorage {
    explicit BlockStorage(StorageKind k) : kind(k), items(storageSlotCount(k)) {}
    // A mod's container: the slot count is the block's own (BlockBehaviours: containerSlots), not a kind's.
    BlockStorage(StorageKind k, int slots) : kind(k), items(slots) {}
    StorageKind kind;
    SimpleContainer items;  // a furnace: 0 what is cooked, 1 the fuel, 2 the output; a brewing stand: 0-2 the bottles, 3 the ingredient, 4 the powder
    FurnaceState furnace;
    BrewingState brewing;
    BeaconState beacon;
    LecternState lectern;
    CrafterState crafter;
    SpawnerState spawner;
};

// Every such block that has been used or filled, by position. Saved with the world.
class BlockStorages {
public:
    using Pos = std::array<int, 3>;
    // The storage of the block at `pos`, made empty if there is none yet (or if the block there is another kind now).
    BlockStorage& ensure(const Pos& pos, StorageKind kind);
    // The same with the slot count the block's behaviour declared (a mod container), which the kind alone cannot say.
    BlockStorage& ensure(const Pos& pos, StorageKind kind, int slots);
    [[nodiscard]] BlockStorage* find(const Pos& pos);
    // Takes it out (a broken block); null if there is none.
    std::unique_ptr<BlockStorage> take(const Pos& pos);
    [[nodiscard]] std::map<Pos, std::unique_ptr<BlockStorage>>& all() { return storages_; }
    [[nodiscard]] std::size_t size() const { return storages_.size(); }
    void clear() { storages_.clear(); }

    // A list of compounds ({x, y, z, kind, items, furnace}); fromNbt replaces everything with what such a list holds (a stack of an item this game does not know is skipped).
    [[nodiscard]] NbtTag toNbt() const;
    void fromNbt(const NbtTag& list);

private:
    std::map<Pos, std::unique_ptr<BlockStorage>> storages_;
};

// The burn time of a stack as fuel in a furnace of this kind (0 if it is not a fuel): a blast furnace and a smoker burn it twice as fast (the "fast_cooking" blocks).
[[nodiscard]] int fuelBurnTicks(const ItemStack& stack, StorageKind kind);

struct FurnaceTickResult {
    bool litChanged = false;  // the fire went out or was lit: the block's `lit` property follows
    bool lit = false;
};
// AbstractFurnaceBlockEntity.serverTick: one game tick of a furnace. `recipes` may be null (nothing is cooked).
FurnaceTickResult tickFurnace(BlockStorage& storage, const RecipeManager* recipes);

// The experience owed for what a furnace made (AbstractFurnaceBlockEntity.getRecipesToAwardAndPopExperience): the sum of each recipe's experience times how often it was used,
// the fractional part kept with that chance (`random` is a number in [0, 1)); the list of used recipes is cleared.
[[nodiscard]] int collectFurnaceExperience(FurnaceState& state, const RecipeManager* recipes, float random);

struct BrewingTickResult {
    bool brewed = false;  // a brew finished this tick: the sound, and the bottles that can be taken out
};
// BrewingStandBlockEntity.serverTick: one game tick of a brewing stand — the powder goes in, a brew starts when a bottle can be
// made, and when its 400 ticks are done all three bottles turn into what the ingredient makes, using one ingredient.
BrewingTickResult tickBrewingStand(BlockStorage& storage, const RecipeManager* recipes);

// CrafterBlockEntity.tryCraft: the recipe the crafter's 3 x 3 grid makes, with the slots whose input is switched off read as empty. When
// there is one, one of each ingredient is used up here and the result is what the block throws out in front of it (the caller's part,
// since only it knows the world). Nothing happens (made is false) for a grid nothing can be made of, or when the recipe tables are missing.
struct CrafterCraft {
    bool made = false;
    ItemStack result;
};
[[nodiscard]] CrafterCraft craftFromGrid(BlockStorage& storage, const RecipeManager* recipes);

// The slot toggles the crafter's window flips (CrafterMenu.clickMenuButton): bit i of `disabled` is slot i's switch, which is drawn on
// when the slot takes part in the craft.
[[nodiscard]] inline bool crafterSlotEnabled(const CrafterState& crafter, int slot) { return slot >= 0 && slot < 9 && (crafter.disabled & (1u << slot)) == 0; }
void setCrafterSlotEnabled(CrafterState& crafter, int slot, bool enabled);

// The lectern's redstone signal is worked out from its page (world/books.hpp: lecternSignal), which is what a comparator behind it reads.

}  // namespace falcon
