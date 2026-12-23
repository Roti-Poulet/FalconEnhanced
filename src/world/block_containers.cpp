#include "falcon/world/block_containers.hpp"

#include "falcon/world/item_registry.hpp"
#include "falcon/world/world_save.hpp"

#include <algorithm>
#include <cmath>

namespace falcon {

namespace {

bool endsWith(std::string_view s, std::string_view suffix) { return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0; }

NbtTag integer(std::int64_t v) { return NbtTag::ofInteger(NbtTag::Type::Int, v); }

}  // namespace

StorageKind storageKindOf(std::string_view name) {
    if (name == "chest" || name == "trapped_chest" || endsWith(name, "copper_chest")) return StorageKind::Chest;
    if (name == "ender_chest") return StorageKind::EnderChest;
    if (name == "barrel") return StorageKind::Barrel;
    if (endsWith(name, "shulker_box")) return StorageKind::Shulker;
    if (name == "hopper") return StorageKind::Hopper;
    if (name == "dispenser" || name == "dropper") return StorageKind::Dispenser;
    if (name == "furnace") return StorageKind::Furnace;
    if (name == "blast_furnace") return StorageKind::BlastFurnace;
    if (name == "smoker") return StorageKind::Smoker;
    if (name == "brewing_stand") return StorageKind::BrewingStand;
    if (name == "beacon") return StorageKind::Beacon;
    if (name == "lectern") return StorageKind::Lectern;
    if (name == "crafter") return StorageKind::Crafter;
    if (name == "spawner") return StorageKind::Spawner;
    return StorageKind::None;
}

// A block a mod registered holds what its behaviour said it holds: so many slots, and a window of its own.
StorageKind storageKindOf(const BlockRegistry& registry, const BlockBehaviours& behaviours, Block block, int* slots, std::string* titleKey) {
    if (const ModBlockBehaviour* mod = behaviours.modBlock(static_cast<int>(registry.state(block).block)); mod != nullptr && mod->containerSlots > 0) {
        if (slots != nullptr) *slots = mod->containerSlots;
        if (titleKey != nullptr) *titleKey = mod->containerTitle;
        return StorageKind::ModContainer;
    }
    if (slots != nullptr) *slots = 0;
    return storageKindOf(registry.type(block).name);
}

int storageSlotCount(StorageKind kind) {
    switch (kind) {
        case StorageKind::Chest:
        case StorageKind::EnderChest:
        case StorageKind::Barrel:
        case StorageKind::Shulker: return 27;
        case StorageKind::Hopper: return 5;
        case StorageKind::Dispenser: return 9;
        case StorageKind::Furnace:
        case StorageKind::BlastFurnace:
        case StorageKind::Smoker: return 3;
        case StorageKind::BrewingStand: return 5;  // three bottles, the ingredient and the blaze powder
        case StorageKind::Beacon: return 1;        // the payment
        case StorageKind::Lectern: return 1;       // the book on it
        case StorageKind::Crafter: return 9;       // its 3 x 3 grid
        case StorageKind::Spawner: return 0;       // (a spawner keeps no slots)
        case StorageKind::ModContainer: break;     // (the count is the block's own: BlockBehaviours::containerSlots)
        case StorageKind::None: break;
    }
    return 0;
}

CookingKind cookingKindOf(StorageKind kind) {
    return kind == StorageKind::BlastFurnace ? CookingKind::Blasting : kind == StorageKind::Smoker ? CookingKind::Smoking : CookingKind::Smelting;
}

// ---------------------------------------------------------------------------------------------------------------

BlockStorage& BlockStorages::ensure(const Pos& pos, StorageKind kind) {
    auto it = storages_.find(pos);
    if (it == storages_.end() || it->second->kind != kind) it = storages_.insert_or_assign(pos, std::make_unique<BlockStorage>(kind)).first;
    return *it->second;
}

BlockStorage& BlockStorages::ensure(const Pos& pos, StorageKind kind, int slots) {
    auto it = storages_.find(pos);
    if (it == storages_.end() || it->second->kind != kind || it->second->items.size() != slots) {
        it = storages_.insert_or_assign(pos, std::make_unique<BlockStorage>(kind, slots)).first;
    }
    return *it->second;
}

BlockStorage* BlockStorages::find(const Pos& pos) {
    const auto it = storages_.find(pos);
    return it == storages_.end() ? nullptr : it->second.get();
}

std::unique_ptr<BlockStorage> BlockStorages::take(const Pos& pos) {
    const auto it = storages_.find(pos);
    if (it == storages_.end()) return nullptr;
    auto out = std::move(it->second);
    storages_.erase(it);
    return out;
}

NbtTag BlockStorages::toNbt() const {
    std::vector<NbtTag> list;
    for (const auto& [pos, storage] : storages_) {
        std::vector<NbtTag> slots;
        for (int i = 0; i < storage->items.size(); ++i) {
            const ItemStack& stack = storage->items.item(i);
            if (stack.isEmpty()) continue;
            NbtTag s = stackToNbt(stack);
            s.put("slot", integer(i));
            slots.push_back(std::move(s));
        }
        if (slots.empty() && !isFurnaceKind(storage->kind) &&  // (an empty chest is the same as none)
            !(storage->kind == StorageKind::BrewingStand && (storage->brewing.fuel > 0 || storage->brewing.brewTime > 0)) &&
            !(storage->kind == StorageKind::Beacon && (storage->beacon.level > 0 || !storage->beacon.primary.empty())) &&
            !(storage->kind == StorageKind::Lectern && storage->lectern.page > 0) &&
            !(storage->kind == StorageKind::Crafter && storage->crafter.disabled != 0) &&
            !(storage->kind == StorageKind::Spawner && !storage->spawner.mob.empty())) {
            continue;
        }
        NbtTag t = NbtTag::compound();
        t.put("x", integer(pos[0])).put("y", integer(pos[1])).put("z", integer(pos[2])).put("kind", integer(static_cast<int>(storage->kind)));
        t.put("items", NbtTag::ofList(std::move(slots)));
        if (storage->kind == StorageKind::ModContainer) t.put("slots", integer(storage->items.size()));  // (the block's own count: the kind cannot say it)
        if (isFurnaceKind(storage->kind)) {
            const FurnaceState& f = storage->furnace;
            t.put("lit", integer(f.litTimeRemaining)).put("litTotal", integer(f.litTotalTime)).put("cook", integer(f.cookingProgress)).put("cookTotal", integer(f.cookingTotalTime));
            NbtTag used = NbtTag::compound();
            for (const auto& [id, count] : f.recipesUsed) used.put(id, integer(count));
            t.put("used", std::move(used));
        }
        if (storage->kind == StorageKind::BrewingStand) {
            t.put("brewTime", integer(storage->brewing.brewTime)).put("fuel", integer(storage->brewing.fuel));
        }
        if (storage->kind == StorageKind::Beacon) {
            const BeaconState& b = storage->beacon;
            t.put("beaconLevel", integer(b.level)).put("primary", NbtTag::ofString(b.primary)).put("secondary", NbtTag::ofString(b.secondary));
        }
        if (storage->kind == StorageKind::Lectern) t.put("page", integer(storage->lectern.page));
        if (storage->kind == StorageKind::Crafter) {
            const CrafterState& c = storage->crafter;
            t.put("disabled", integer(c.disabled)).put("craftingTicks", integer(c.craftingTicks));
            t.put("crafting", NbtTag::ofBool(c.crafting)).put("triggered", NbtTag::ofBool(c.triggered));
        }
        if (storage->kind == StorageKind::Spawner) {
            const SpawnerState& s = storage->spawner;
            t.put("mob", NbtTag::ofString(s.mob)).put("delay", integer(s.delay)).put("spawnCount", integer(s.spawnCount));
            t.put("maxNearby", integer(s.maxNearby)).put("spawnRange", integer(s.spawnRange)).put("playerRange", integer(s.requiredPlayerRange));
        }
        list.push_back(std::move(t));
    }
    return NbtTag::ofList(std::move(list));
}

void BlockStorages::fromNbt(const NbtTag& list) {
    storages_.clear();
    if (list.type != NbtTag::Type::List) return;
    for (const NbtTag& t : list.items) {
        const int kindNumber = static_cast<int>(t.getInt("kind", 0));
        if (kindNumber <= 0 || kindNumber > static_cast<int>(StorageKind::Spawner)) continue;
        const auto kind = static_cast<StorageKind>(kindNumber);
        const Pos pos = {static_cast<int>(t.getInt("x")), static_cast<int>(t.getInt("y")), static_cast<int>(t.getInt("z"))};
        // A mod container was written with its own slot count; every other kind has one.
        BlockStorage& storage = kind == StorageKind::ModContainer ? ensure(pos, kind, static_cast<int>(t.getInt("slots", 9))) : ensure(pos, kind);
        if (const NbtTag* slots = t.get("items"); slots != nullptr) {
            for (const NbtTag& s : slots->items) {
                ItemStack stack = stackFromNbt(s);
                const int slot = static_cast<int>(s.getInt("slot", -1));
                if (!stack.isEmpty() && slot >= 0 && slot < storage.items.size()) storage.items.item(slot) = std::move(stack);
            }
        }
        if (isFurnaceKind(kind)) {
            FurnaceState& f = storage.furnace;
            f.litTimeRemaining = static_cast<int>(t.getInt("lit"));
            f.litTotalTime = static_cast<int>(t.getInt("litTotal"));
            f.cookingProgress = static_cast<int>(t.getInt("cook"));
            f.cookingTotalTime = static_cast<int>(t.getInt("cookTotal"));
            if (const NbtTag* used = t.get("used"); used != nullptr) {
                for (const auto& [id, count] : used->fields) f.recipesUsed[id] = static_cast<int>(count.integer);
            }
        }
        if (kind == StorageKind::BrewingStand) {
            storage.brewing.brewTime = static_cast<int>(t.getInt("brewTime"));
            storage.brewing.fuel = static_cast<int>(t.getInt("fuel"));
        }
        if (kind == StorageKind::Beacon) {
            storage.beacon.level = static_cast<int>(t.getInt("beaconLevel"));
            storage.beacon.primary = t.getString("primary");
            storage.beacon.secondary = t.getString("secondary");
        }
        if (kind == StorageKind::Lectern) storage.lectern.page = std::max(0, static_cast<int>(t.getInt("page")));
        if (kind == StorageKind::Crafter) {
            CrafterState& c = storage.crafter;
            c.disabled = static_cast<std::uint16_t>(t.getInt("disabled") & 0x1FF);
            c.craftingTicks = static_cast<int>(t.getInt("craftingTicks"));
            c.crafting = t.getBool("crafting", false);
            c.triggered = t.getBool("triggered", false);
        }
        if (kind == StorageKind::Spawner) {
            SpawnerState& s = storage.spawner;
            s.mob = t.getString("mob");
            s.delay = static_cast<int>(t.getInt("delay", 20));
            s.spawnCount = std::max(1, static_cast<int>(t.getInt("spawnCount", 4)));
            s.maxNearby = std::max(1, static_cast<int>(t.getInt("maxNearby", 6)));
            s.spawnRange = std::max(1, static_cast<int>(t.getInt("spawnRange", 4)));
            s.requiredPlayerRange = std::max(1, static_cast<int>(t.getInt("playerRange", 16)));
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Furnaces

int fuelBurnTicks(const ItemStack& stack, StorageKind kind) {
    if (stack.isEmpty()) return 0;
    const int ticks = stack.type().fuelBurnTicks;
    return kind == StorageKind::Furnace ? ticks : ticks / 2;
}

namespace {

// AbstractFurnaceBlockEntity.canBurn: there is something to cook and the output has room for what it makes.
bool canBurn(const CookingRecipe* recipe, SimpleContainer& items) {
    if (recipe == nullptr || items.item(0).isEmpty() || recipe->result.isEmpty()) return false;
    const ItemStack& out = items.item(2);
    if (out.isEmpty()) return true;
    if (!isSameItemSameComponents(out, recipe->result)) return false;
    return out.count + recipe->result.count <= out.maxStackSize();
}

// AbstractFurnaceBlockEntity.burn: one of the input becomes the result.
void burn(const CookingRecipe& recipe, SimpleContainer& items) {
    ItemStack& input = items.item(0);
    ItemStack& out = items.item(2);
    if (out.isEmpty()) {
        out = recipe.result;
    } else {
        out.grow(recipe.result.count);
    }
    input.shrink(1);
    if (input.isEmpty()) input = ItemStack();
}

}  // namespace

FurnaceTickResult tickFurnace(BlockStorage& storage, const RecipeManager* recipes) {
    FurnaceState& f = storage.furnace;
    SimpleContainer& items = storage.items;
    FurnaceTickResult result;
    const bool wasLit = f.litTimeRemaining > 0;
    // Another kind of thing in the input slot starts the cooking over (AbstractFurnaceBlockEntity.setItem).
    const int inputNow = items.item(0).isEmpty() ? 0 : static_cast<int>(itemId(items.item(0).item));
    if (f.lastInput != -1 && f.lastInput != inputNow && f.cookingProgress != 0) f.cookingProgress = 0;
    f.lastInput = inputNow;

    if (f.litTimeRemaining > 0) --f.litTimeRemaining;
    const ItemStack& fuel = items.item(1);
    const bool hasInput = !items.item(0).isEmpty();
    const bool hasFuel = !fuel.isEmpty();
    const CookingRecipe* recipe = hasInput && recipes != nullptr ? recipes->findCooking(cookingKindOf(storage.kind), items.item(0)) : nullptr;
    const int step = storage.kind == StorageKind::Furnace ? 1 : 2;  // the speed multiplier of a "fast cooking" block
    if (f.litTimeRemaining > 0 || (hasFuel && hasInput)) {
        if (recipe != nullptr) f.cookingTotalTime = recipe->cookingTime;
        if (f.litTimeRemaining <= 0 && canBurn(recipe, items)) {  // light the next piece of fuel
            const int duration = fuelBurnTicks(fuel, storage.kind);
            f.litTimeRemaining = duration;
            f.litTotalTime = duration;
            if (duration > 0) {
                ItemStack& stack = items.item(1);
                const std::string& remainder = stack.type().useRemainder;
                if (!remainder.empty() && stack.count == 1) {  // a lava bucket leaves its bucket
                    const auto item = itemRegistry().find(remainder);
                    stack = item ? ItemStack(*item, 1) : ItemStack();
                } else {
                    stack.shrink(1);
                    if (stack.isEmpty()) stack = ItemStack();
                }
            }
        }
        if (f.litTimeRemaining > 0 && canBurn(recipe, items)) {
            f.cookingProgress += step;
            if (f.cookingProgress >= f.cookingTotalTime) {
                f.cookingProgress = 0;
                f.cookingTotalTime = recipe->cookingTime;
                burn(*recipe, items);
                ++f.recipesUsed[recipe->id];
            }
        } else {
            f.cookingProgress = 0;
        }
    } else if (f.cookingProgress > 0) {  // the fire is out: the progress runs back at twice the speed
        f.cookingProgress = std::clamp(f.cookingProgress - 2, 0, std::max(f.cookingTotalTime, 0));
    }
    const bool lit = f.litTimeRemaining > 0;
    result.lit = lit;
    result.litChanged = lit != wasLit;
    return result;
}

int collectFurnaceExperience(FurnaceState& state, const RecipeManager* recipes, float random) {
    int points = 0;
    for (const auto& [id, count] : state.recipesUsed) {
        float xp = 0.0f;
        if (recipes != nullptr) {
            for (const CookingRecipe& r : recipes->cooking()) {
                if (r.id == id) {
                    xp = r.experience;
                    break;
                }
            }
        }
        const float total = static_cast<float>(count) * xp;
        int whole = static_cast<int>(std::floor(total));
        const float fraction = total - static_cast<float>(whole);
        if (fraction != 0.0f && random < fraction) ++whole;
        points += whole;
    }
    state.recipesUsed.clear();
    return points;
}

// ---------------------------------------------------------------------------------------------------------------
// Brewing stands

namespace {

// The potion a bottle holds as a recipe sees it: its own type, or "water" for a bottle that carries none (the game's
// potion_contents is never absent, and a bottle that was just filled with water is the one that has no effects).
std::string potionOf(const ItemStack& stack) { return stack.potion.isEmpty() ? std::string("water") : stack.potion.type; }

// BrewingStandBlockEntity.isBrewable: the first bottle of the three that the ingredient would brew, and if so which recipe
// that is (null when none of them can be brewed).
const BrewingRecipe* bottleRecipe(const RecipeManager& recipes, SimpleContainer& items) {
    const ItemStack& reagent = items.item(3);
    if (reagent.isEmpty()) return nullptr;
    for (int slot = 0; slot < 3; ++slot) {
        const ItemStack& bottle = items.item(slot);
        if (bottle.isEmpty() || !isPotionBottle(bottle.item)) continue;
        if (const BrewingRecipe* recipe = recipes.findBrewing(bottle.item, potionOf(bottle), reagent.item)) return recipe;
    }
    return nullptr;
}

// BrewingStandBlockEntity.doBrew: every bottle that can be brewed becomes what the ingredient makes of it (they keep the wear
// and the name they had: the game replaces the potion_contents component only), and one ingredient is used up.
void doBrew(const RecipeManager& recipes, SimpleContainer& items) {
    const ItemStack& reagent = items.item(3);
    for (int slot = 0; slot < 3; ++slot) {
        ItemStack& bottle = items.item(slot);
        if (bottle.isEmpty()) continue;
        const BrewingRecipe* recipe = recipes.findBrewing(bottle.item, potionOf(bottle), reagent.item);
        if (recipe == nullptr) continue;
        ItemStack brewed = bottle.copyWithCount(1);
        brewed.item = recipe->output;
        brewed.potion = makePotionContents(recipe->outputPotion);
        brewed.tintColor = brewed.potion.color;
        bottle = std::move(brewed);
    }
    ItemStack& ingredient = items.item(3);
    ingredient.shrink(1);
    if (ingredient.isEmpty()) ingredient = ItemStack();
}

}  // namespace

BrewingTickResult tickBrewingStand(BlockStorage& storage, const RecipeManager* recipes) {
    BrewingTickResult result;
    BrewingState& b = storage.brewing;
    SimpleContainer& items = storage.items;
    // A piece of blaze powder goes into the fuel count when there is none left, and never before (BrewingStandBlockEntity.serverTick).
    ItemStack& powder = items.item(4);
    if (b.fuel <= 0 && !powder.isEmpty() && powder.type().name == "blaze_powder") {
        b.fuel = kBrewingPerPowder;
        powder.shrink(1);
        if (powder.isEmpty()) powder = ItemStack();
    }
    const BrewingRecipe* recipe = recipes != nullptr ? bottleRecipe(*recipes, items) : nullptr;
    if (b.brewTime > 0) {
        --b.brewTime;
        if (b.brewTime == 0) {
            if (recipe != nullptr) {  // (the mix went away mid-brew: nothing is made, and the brew just stops)
                doBrew(*recipes, items);
                result.brewed = true;
            }
        } else if (recipe == nullptr) {
            b.brewTime = 0;
        }
    } else if (recipe != nullptr && b.fuel > 0) {
        --b.fuel;
        b.brewTime = kBrewingTicks;
    }
    return result;
}

void setCrafterSlotEnabled(CrafterState& crafter, int slot, bool enabled) {
    if (slot < 0 || slot >= 9) return;
    if (enabled) crafter.disabled = static_cast<std::uint16_t>(crafter.disabled & ~(1u << slot));
    else crafter.disabled = static_cast<std::uint16_t>(crafter.disabled | (1u << slot));
}

// CrafterBlockEntity.tryCraft: the grid is read with its switched-off slots empty (the game's CraftingInput ignores them), and the first
// recipe that matches is made. One of every item that took part goes; the result is handed back for the block to throw out. A grid with
// nothing in it, or one nothing can be made of, makes nothing.
CrafterCraft craftFromGrid(BlockStorage& storage, const RecipeManager* recipes) {
    CrafterCraft out;
    if (recipes == nullptr || storage.kind != StorageKind::Crafter) return out;
    std::vector<ItemStack> grid(9);
    for (int i = 0; i < 9; ++i) {
        if (crafterSlotEnabled(storage.crafter, i)) grid[static_cast<std::size_t>(i)] = storage.items.item(i);
    }
    const std::optional<CraftingMatch> match = recipes->find(CraftingInput::fromGrid(3, 3, grid));
    if (!match || match->result.isEmpty()) return out;
    int used = 0;
    for (int i = 0; i < 9; ++i) {
        if (!crafterSlotEnabled(storage.crafter, i)) continue;
        ItemStack& stack = storage.items.item(i);
        if (stack.isEmpty()) continue;
        stack.shrink(1);
        if (stack.isEmpty()) stack = ItemStack();
        ++used;
    }
    if (used == 0) return out;  // (a recipe of nothing: none the game has, and nothing to spend)
    out.made = true;
    out.result = match->result;
    return out;
}

}  // namespace falcon
