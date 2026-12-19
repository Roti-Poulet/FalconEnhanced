#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/game/item_names.hpp"
#include "falcon/assets/image.hpp"
#include "falcon/gfx/texture_manager.hpp"
#include "falcon/render/sprite_renderer.hpp"
#include "falcon/text/language.hpp"
#include "falcon/util/log.hpp"
#include "falcon/world/books.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/dispenser.hpp"
#include "falcon/world/maps.hpp"
#include "falcon/world/recipes.hpp"
#include "falcon/world/stations.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

// GameSession: the work stations other than the anvil, the enchanting table and the brewing stand — the stonecutter, the loom, the grindstone, the
// smithing table, the cartography table (with the maps of this world), the beacon, the lectern (with the books) and the crafter. Their windows are
// RemoteMenus and the rules are in world/stations.cpp, world/maps.cpp and world/books.cpp; this is the click that opens each one, what the window
// shows as its slots change, what taking the result spends, and what a beacon's pyramid and powers do to the player.

namespace falcon {

using namespace session;

namespace {

// The language keys of the windows the game puts over each picture.
constexpr const char* kStonecutterTitle = "container.stonecutter";
constexpr const char* kLoomTitle = "container.loom";
constexpr const char* kGrindstoneTitle = "container.grindstone_title";
constexpr const char* kSmithingTitle = "container.upgrade";
constexpr const char* kBeaconTitle = "container.beacon";

// "minecraft:bricks" -> "bricks": the picture of a banner pattern is named without its namespace.
std::string_view withoutNamespace(std::string_view name) {
    if (name.substr(0, 10) == "minecraft:") name.remove_prefix(10);
    return name;
}

bool hasItemNamed(const Inventory& inventory, std::uint16_t item) {
    for (int slot = 0; slot < Inventory::kSize; ++slot) {
        const ItemStack& stack = inventory.item(slot);
        if (!stack.isEmpty() && itemId(stack.item) == item) return true;
    }
    return false;
}

// Takes one of an item out of the player's own slots: the loom spends the pattern item the chosen pattern needs (from the slot if it is there,
// else from wherever in the inventory it is).
bool takeOneFromInventory(Inventory& inventory, std::uint16_t item) {
    for (int slot = 0; slot < Inventory::kSize; ++slot) {
        ItemStack& stack = inventory.item(slot);
        if (stack.isEmpty() || itemId(stack.item) != item) continue;
        stack.shrink(1);
        if (stack.isEmpty()) stack = ItemStack();
        return true;
    }
    return false;
}

}  // namespace

// The recipes and patterns the windows need. They are read from the game's files on the loading thread at start-up (with the recipes, as they are the
// same few thousand small files) and installed there; a window opened before that finds none, and says so.
const StationData* GameSession::stationData() {
    if (!stationData_) stationData_ = currentStationData();
    return stationData_.get();
}

// ---------------------------------------------------------------------------------------------------------------
// The stonecutter

// StonecutterBlock.useWithoutItem: the item on the left, the recipes it can be cut by on the right, and no experience for any of them.
bool GameSession::openStonecutter(int x, int y, int z) {
    if (stationData() == nullptr) return false;
    const std::array<int, 3> pos = {x, y, z};
    stonecuttingRecipe_.clear();
    openLocalMenu(RemoteMenuKind::Stonecutter, 0, nullptr, true, services_.language.get(kStonecutterTitle), StorageKind::None, &pos);
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr) return false;
    stationPos_ = pos;
    menu->onSlotsChanged = [this] { updateStonecutterResult(); };
    menu->onRecipeSelected = [this](int index) { chooseStonecutterRecipe(index); };
    menu->onCutterTaken = [this] { takeStonecutterResult(); };
    menu->onRemoved = [this] {
        remoteMenuOpen_ = false;
        openStoragePos_.reset();
        stationPos_.reset();
        stonecuttingRecipe_.clear();
    };
    updateStonecutterResult();
    falcon::log::line("stonecutter at %d %d %d\n", x, y, z);  // (a test aid: what the window opened)
    return true;
}

// StonecutterMenu.slotsChanged: the list is the recipes that take what is in the input slot; the chosen one (by its id, so that it survives the
// list being worked out again) puts what it makes in the result slot.
void GameSession::updateStonecutterResult() {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || !menu->localStonecutter()) return;
    const StationData* data = stationData();
    menu->cutterResults.clear();
    menu->cutterSelected = -1;
    if (data != nullptr) {
        const std::vector<const StonecuttingRecipe*> list = data->stonecuttingFor(menu->slot(0).getItem().item);
        for (int i = 0; i < static_cast<int>(list.size()); ++i) {
            menu->cutterResults.push_back(list[static_cast<std::size_t>(i)]->result);
            if (!stonecuttingRecipe_.empty() && list[static_cast<std::size_t>(i)]->id == stonecuttingRecipe_) menu->cutterSelected = i;
        }
        if (menu->cutterSelected < 0) stonecuttingRecipe_.clear();  // (what it was chosen for is gone)
    }
    const StonecuttingRecipe* recipe = stationData() != nullptr && !stonecuttingRecipe_.empty() ? stationData()->stonecuttingById(stonecuttingRecipe_) : nullptr;
    menu->setCutterResult(recipe != nullptr ? recipe->result : ItemStack());
}

void GameSession::chooseStonecutterRecipe(int index) {
    RemoteMenu* menu = remoteMenu_.get();
    const StationData* data = stationData();
    if (menu == nullptr || data == nullptr || !menu->localStonecutter()) return;
    const std::vector<const StonecuttingRecipe*> list = data->stonecuttingFor(menu->slot(0).getItem().item);
    if (index < 0 || index >= static_cast<int>(list.size())) return;
    stonecuttingRecipe_ = list[static_cast<std::size_t>(index)]->id;
    menu->cutterSelected = index;
    menu->setCutterResult(list[static_cast<std::size_t>(index)]->result);
    if (stationPos_) {
        const std::array<double, 3> where = {(*stationPos_)[0] + 0.5, (*stationPos_)[1] + 0.5, (*stationPos_)[2] + 0.5};
        playWorldSound("ui.stonecutter.select_recipe", SoundSource::Blocks, 0.5f, 1.0f, &where);
    }
    falcon::log::line("stonecutter: %s -> %s (%d level(s) no cost)\n", menu->slot(0).getItem().type().name.c_str(),
                      list[static_cast<std::size_t>(index)]->result.type().name.c_str(), menu->slot(0).getItem().count);
}

// StonecutterMenu's result slot onTake: one of the input is used up, and what is left of it is cut again by the same recipe.
void GameSession::takeStonecutterResult() {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || !menu->localStonecutter()) return;
    ItemStack& input = menu->slot(0).getItem();
    input.shrink(1);
    if (input.isEmpty()) input = ItemStack();
    menu->slot(0).setChanged();
    updateStonecutterResult();
    if (stationPos_) {
        const std::array<double, 3> where = {(*stationPos_)[0] + 0.5, (*stationPos_)[1] + 0.5, (*stationPos_)[2] + 0.5};
        playWorldSound("ui.stonecutter.take_result", SoundSource::Blocks, 0.5f, 1.0f, &where);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// The loom

// LoomBlock.useWithoutItem: the banner, the dye and the pattern item on the left, the pattern list in the middle and the patterned banner on the right.
bool GameSession::openLoom(int x, int y, int z) {
    if (stationData() == nullptr) return false;
    const std::array<int, 3> pos = {x, y, z};
    loomPattern_.clear();
    openLocalMenu(RemoteMenuKind::Loom, 0, nullptr, true, services_.language.get(kLoomTitle), StorageKind::None, &pos);
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr) return false;
    stationPos_ = pos;
    const StationData* data = stationData();
    menu->isBannerItem = [data](const ItemStack& stack) { return !stack.isEmpty() && data->isBanner(stack.item); };
    menu->isLoomDyeItem = [data](const ItemStack& stack) { return !stack.isEmpty() && data->isLoomDye(stack.item); };
    menu->isPatternItem = [data](const ItemStack& stack) { return !stack.isEmpty() && data->isPatternItem(stack.item); };
    menu->onSlotsChanged = [this] { updateLoomResult(); };
    menu->onPatternSelected = [this](int index) { chooseLoomPattern(index); };
    menu->onLoomTaken = [this] { takeLoomResult(); };
    menu->onRemoved = [this] {
        remoteMenuOpen_ = false;
        openStoragePos_.reset();
        stationPos_.reset();
        loomPattern_.clear();
        if (RemoteMenu* closed = remoteMenu_.get()) {
            closed->isBannerItem = nullptr;
            closed->isLoomDyeItem = nullptr;
            closed->isPatternItem = nullptr;
        }
    };
    updateLoomResult();
    falcon::log::line("loom at %d %d %d: %zu pattern(s)\n", x, y, z, stationData()->bannerPatterns().size());
    return true;
}

// LoomMenu.slotsChanged and the pattern list: the patterns this player may pick are the ones of #minecraft:banner_pattern/no_item_required and the
// ones of the pattern items they carry (the game lists exactly those, so a pattern whose item they do not have is not offered).
void GameSession::updateLoomResult() {
    RemoteMenu* menu = remoteMenu_.get();
    const StationData* data = stationData();
    if (menu == nullptr || data == nullptr || !menu->localLoom()) return;
    const auto has = [this](Item item) { return hasItemNamed(inventory_, itemId(item)); };
    menu->loomChoices.clear();
    menu->loomSelected = -1;
    for (const BannerPattern& pattern : data->bannerPatterns()) {
        // What the game's window offers: the patterns of #minecraft:banner_pattern/no_item_required, and the ones whose item the player carries (in
        // the pattern slot or anywhere in the inventory).
        const bool carried = pattern.item != 0 && has(static_cast<Item>(pattern.item));
        const bool inSlot = pattern.item != 0 && menu->slot(2).hasItem() && itemId(menu->slot(2).getItem().item) == pattern.item;
        if (!pattern.noItemRequired && !carried && !inSlot) continue;
        RemoteMenu::PatternChoice choice;
        choice.id = pattern.id;
        choice.assetId = std::string(withoutNamespace(pattern.assetId));
        choice.nameKey = pattern.translationKey;
        choice.unlocked = true;
        if (choice.id == loomPattern_) menu->loomSelected = static_cast<int>(menu->loomChoices.size());
        menu->loomChoices.push_back(std::move(choice));
    }
    if (menu->loomSelected < 0) loomPattern_.clear();
    const BannerPattern* pattern = loomPattern_.empty() ? nullptr : data->bannerPattern(loomPattern_);
    const std::optional<LoomResult> made = pattern != nullptr ? loomResult(menu->slot(0).getItem(), menu->slot(1).getItem(), *pattern, itemRegistry()) : std::nullopt;
    if (made) {
        menu->setLoomResult(made->stack, services_.language.get(made->nameKey));
        falcon::log::line("loom: %s + %s + %s -> %s\n", menu->slot(0).getItem().type().name.c_str(), menu->slot(1).getItem().type().name.c_str(),
                          pattern->id.c_str(), services_.language.get(made->nameKey).c_str());  // (a test aid: what the three slots made)
    } else {
        menu->setLoomResult(ItemStack(), std::string());
    }
}

void GameSession::chooseLoomPattern(int index) {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || !menu->localLoom() || index < 0 || index >= static_cast<int>(menu->loomChoices.size())) return;
    loomPattern_ = menu->loomChoices[static_cast<std::size_t>(index)].id;
    menu->loomSelected = index;
    updateLoomResult();
    if (stationPos_) {
        const std::array<double, 3> where = {(*stationPos_)[0] + 0.5, (*stationPos_)[1] + 0.5, (*stationPos_)[2] + 0.5};
        playWorldSound("ui.loom.select_pattern", SoundSource::Blocks, 0.5f, 1.0f, &where);
    }
}

// LoomMenu's result slot onTake: a banner, a dye, and, when the chosen pattern is not one the game gives away, one of its items.
void GameSession::takeLoomResult() {
    RemoteMenu* menu = remoteMenu_.get();
    const StationData* data = stationData();
    if (menu == nullptr || data == nullptr || !menu->localLoom()) return;
    const BannerPattern* pattern = loomPattern_.empty() ? nullptr : data->bannerPattern(loomPattern_);
    if (pattern == nullptr) return;
    for (int slot = 0; slot < 2; ++slot) {
        ItemStack& stack = menu->slot(slot).getItem();
        stack.shrink(1);
        if (stack.isEmpty()) stack = ItemStack();
        menu->slot(slot).setChanged();
    }
    if (!pattern->noItemRequired && pattern->item != 0) {
        ItemStack& patternStack = menu->slot(2).getItem();
        if (!patternStack.isEmpty() && itemId(patternStack.item) == pattern->item) {
            patternStack.shrink(1);
            if (patternStack.isEmpty()) patternStack = ItemStack();
            menu->slot(2).setChanged();
        } else {
            takeOneFromInventory(inventory_, pattern->item);  // (the game takes it from the pattern slot; a player who only carries it has it spent anyway)
        }
    }
    updateLoomResult();
    if (stationPos_) {
        const std::array<double, 3> where = {(*stationPos_)[0] + 0.5, (*stationPos_)[1] + 0.5, (*stationPos_)[2] + 0.5};
        playWorldSound("ui.loom.take_result", SoundSource::Blocks, 0.5f, 1.0f, &where);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// The grindstone

// GrindstoneBlock.useWithoutItem: two things ground into one, which loses its (non-curse) enchantments and is paid for in experience.
bool GameSession::openGrindstone(int x, int y, int z) {
    const std::array<int, 3> pos = {x, y, z};
    openLocalMenu(RemoteMenuKind::Grindstone, 0, nullptr, true, services_.language.get(kGrindstoneTitle), StorageKind::None, &pos);
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr) return false;
    stationPos_ = pos;
    menu->onSlotsChanged = [this] { updateGrindstoneResult(); };
    menu->onGrindstoneTaken = [this] { takeGrindstoneResult(); };
    menu->onRemoved = [this] {
        remoteMenuOpen_ = false;
        openStoragePos_.reset();
        stationPos_.reset();
    };
    (void)enchantments();  // (read here, so the log says whether the game's enchantment files are there)
    updateGrindstoneResult();
    falcon::log::line("grindstone at %d %d %d\n", x, y, z);
    return true;
}

// GrindstoneMenu.createResult: the result and the experience its taking pays (the min_cost of every enchantment it takes off).
void GameSession::updateGrindstoneResult() {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || !menu->localGrindstone()) return;
    const GrindstoneResult made = grindstoneResult(menu->slot(0).getItem(), menu->slot(1).getItem(), enchantments());
    menu->setGrindstoneResult(made.result, made.experience);
    if (!made.result.isEmpty()) {
        falcon::log::line("grindstone: %s + %s -> %s, %d point(s) of experience\n", menu->slot(0).getItem().type().name.c_str(),
                          menu->slot(1).hasItem() ? menu->slot(1).getItem().type().name.c_str() : "-", made.result.type().name.c_str(), made.experience);
    }
}

// GrindstoneMenu's result slot onTake: both inputs go, and the player is paid the experience of what was taken off them.
void GameSession::takeGrindstoneResult() {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || !menu->localGrindstone()) return;
    const int experience = menu->grindstoneExperience();  // (read before the inputs are cleared, which works the result out again)
    for (int slot = 0; slot < 2; ++slot) {
        menu->slot(slot).getItem() = ItemStack();
        menu->slot(slot).setChanged();
    }
    if (experience > 0) addExperience(experience);
    updateGrindstoneResult();
    if (stationPos_) {
        const std::array<double, 3> where = {(*stationPos_)[0] + 0.5, (*stationPos_)[1] + 0.5, (*stationPos_)[2] + 0.5};
        playWorldSound("block.grindstone.use", SoundSource::Blocks, 1.0f, 1.0f, &where);
    }
    falcon::log::line("grindstone used: %d point(s) of experience, level %d\n", experience, vitals_.level);
}

// ---------------------------------------------------------------------------------------------------------------
// The smithing table

// SmithingTableBlock.useWithoutItem: the template, the base and the addition, and what the game's smithing recipes make of them.
bool GameSession::openSmithingTable(int x, int y, int z) {
    if (stationData() == nullptr) return false;
    const std::array<int, 3> pos = {x, y, z};
    openLocalMenu(RemoteMenuKind::Smithing, 0, nullptr, true, services_.language.get(kSmithingTitle), StorageKind::None, &pos);
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr) return false;
    stationPos_ = pos;
    menu->onSlotsChanged = [this] { updateSmithingResult(); };
    menu->onSmithingTaken = [this] { takeSmithingResult(); };
    menu->onRemoved = [this] {
        remoteMenuOpen_ = false;
        openStoragePos_.reset();
        stationPos_.reset();
    };
    updateSmithingResult();
    falcon::log::line("smithing table at %d %d %d: %zu transform(s), %zu trim(s)\n", x, y, z, stationData()->smithingTransform().size(),
                      stationData()->smithingTrim().size());
    return true;
}

// SmithingMenu.createResult: a transform recipe (a netherite upgrade) wins over a trim one; the two are the game's own files.
void GameSession::updateSmithingResult() {
    RemoteMenu* menu = remoteMenu_.get();
    const StationData* data = stationData();
    if (menu == nullptr || !menu->localSmithing()) return;
    if (data == nullptr) {
        menu->setSmithingResult(ItemStack());
        return;
    }
    const ItemStack& templateStack = menu->slot(0).getItem();
    const ItemStack& base = menu->slot(1).getItem();
    const ItemStack& addition = menu->slot(2).getItem();
    ItemStack result;
    if (const SmithingTransformRecipe* transform = data->findSmithingTransform(templateStack, base, addition)) {
        result = smithingTransformResult(*transform, base);
    } else if (const SmithingTrimRecipe* trim = data->findSmithingTrim(templateStack, base, addition)) {
        const std::string material = data->trimMaterialOf(addition.item);
        if (!material.empty()) result = smithingTrimResult(*trim, base, material);
    }
    menu->setSmithingResult(result);
    if (!result.isEmpty()) {
        falcon::log::line("smithing: %s + %s + %s -> %s\n", templateStack.type().name.c_str(), base.type().name.c_str(), addition.type().name.c_str(),
                          result.type().name.c_str());
    }
}

// SmithingMenu's result slot onTake: one of each of the three inputs goes.
void GameSession::takeSmithingResult() {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || !menu->localSmithing()) return;
    for (int slot = 0; slot < 3; ++slot) {
        ItemStack& stack = menu->slot(slot).getItem();
        stack.shrink(1);
        if (stack.isEmpty()) stack = ItemStack();
        menu->slot(slot).setChanged();
    }
    updateSmithingResult();
    if (stationPos_) {
        const std::array<double, 3> where = {(*stationPos_)[0] + 0.5, (*stationPos_)[1] + 0.5, (*stationPos_)[2] + 0.5};
        playWorldSound("block.smithing_table.use", SoundSource::Blocks, 0.8f, 1.0f, &where);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// The beacon

int GameSession::beaconLevelAt(int x, int y, int z) const {
    if (!blockTags_) return 0;
    const auto isBase = [this, x, y, z](int dx, int dy, int dz) {
        const Block block = renderer_.level().block(x + dx, y - dy, z + dz);
        return blockTags_->contains("#minecraft:beacon_base_blocks", static_cast<std::size_t>(registry_->state(block).block));
    };
    return beaconLevelOf(isBase);
}

// BeaconBlock.useWithoutItem: the window shows the payment slot, the pyramid's level and the powers already chosen.
bool GameSession::openBeacon(int x, int y, int z) {
    const StationData* data = stationData();
    const std::array<int, 3> pos = {x, y, z};
    BlockStorage& storage = storages_.ensure(pos, StorageKind::Beacon);
    storage.beacon.level = beaconLevelAt(x, y, z);  // (it may have been built up or broken since the last time it was used)
    openLocalMenu(RemoteMenuKind::Beacon, 0, &storage.items, true, services_.language.get(kBeaconTitle), StorageKind::Beacon, &pos);
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr) return false;
    stationPos_ = pos;
    const auto indexOf = [](const std::string& id) {
        if (id.empty()) return -1;
        for (int i = 0; i < static_cast<int>(beaconPowers().size()); ++i) {
            if (beaconPowers()[static_cast<std::size_t>(i)].id == id) return i;
        }
        return -1;
    };
    beaconPendingPrimary_ = indexOf(storage.beacon.primary);
    beaconPendingSecondary_ = indexOf(storage.beacon.secondary);
    menu->isBeaconPayment = [data](const ItemStack& stack) { return !stack.isEmpty() && data != nullptr && data->isBeaconPayment(stack.item); };
    menu->onBeaconPower = [this](int index) { chooseBeaconPower(index); };
    menu->onBeaconConfirm = [this] { confirmBeaconPower(); };
    menu->onRemoved = [this] {
        remoteMenuOpen_ = false;
        openStoragePos_.reset();
        stationPos_.reset();
        beaconPendingPrimary_ = -1;
        beaconPendingSecondary_ = -1;
        if (RemoteMenu* closed = remoteMenu_.get()) closed->isBeaconPayment = nullptr;
    };
    updateBeaconWindow();
    falcon::log::line("beacon at %d %d %d: level %d, %s\n", x, y, z, storage.beacon.level, storage.beacon.primary.empty() ? "no power" : storage.beacon.primary.c_str());
    return true;
}

// BeaconMenu's numbers: the level the pyramid gives, and the power chosen in each of the window's two rows (the power's number plus one, 0 for none).
void GameSession::updateBeaconWindow() {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || !menu->localBeacon() || !stationPos_) return;
    BlockStorage* storage = storages_.find(*stationPos_);
    if (storage == nullptr || storage->kind != StorageKind::Beacon) return;
    menu->setBeaconData(storage->beacon.level, beaconPendingPrimary_ + 1, beaconPendingSecondary_ + 1);
}

// A click on one of the six power buttons: it becomes the choice of its row. A power the game only ever gives second (regeneration) goes to the second
// row when the pyramid is high enough; every other one becomes the power the beacon gives. A second click on the same one clears it. Nothing is applied
// until Confirm.
void GameSession::chooseBeaconPower(int index) {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || !menu->localBeacon() || index < 0 || index >= static_cast<int>(beaconPowers().size())) return;
    const BeaconPower& power = beaconPowers()[static_cast<std::size_t>(index)];
    if (menu->data(0) < power.level) return;  // (the pyramid is too low for it: the button is drawn disabled)
    const bool asSecondary = power.secondary && menu->data(0) >= 4;
    int& row = asSecondary ? beaconPendingSecondary_ : beaconPendingPrimary_;
    row = row == index ? -1 : index;
    if (asSecondary && beaconPendingPrimary_ == index) beaconPendingPrimary_ = -1;
    updateBeaconWindow();
    if (stationPos_) {
        const std::array<double, 3> where = {(*stationPos_)[0] + 0.5, (*stationPos_)[1] + 0.5, (*stationPos_)[2] + 0.5};
        playWorldSound("block.beacon.power_select", SoundSource::Blocks, 1.0f, 1.0f, &where);
    }
}

// BeaconMenu's confirm: it needs a payment in the slot and a level 1 pyramid at least; the payment is spent, the powers become the block's, and
// the window shuts.
void GameSession::confirmBeaconPower() {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || !menu->localBeacon() || !stationPos_) return;
    BlockStorage* storage = storages_.find(*stationPos_);
    if (storage == nullptr || storage->kind != StorageKind::Beacon) return;
    const std::array<int, 3> pos = *stationPos_;
    storage->beacon.level = beaconLevelAt(pos[0], pos[1], pos[2]);
    if (storage->beacon.level <= 0) {
        addChatMessage("\xC2\xA7" "7The beacon needs a pyramid of iron, gold, diamond, emerald or netherite blocks.");
        return;
    }
    ItemStack& payment = menu->slot(0).getItem();
    if (payment.isEmpty() || (stationData() != nullptr && !stationData()->isBeaconPayment(payment.item))) {
        // (nothing chosen and nothing paid is a beacon that keeps what it had)
        return;
    }
    const int primary = beaconPendingPrimary_;
    const int secondary = beaconPendingSecondary_;
    const BeaconPower* first = primary >= 0 ? &beaconPowers()[static_cast<std::size_t>(primary)] : nullptr;
    const BeaconPower* second = secondary >= 0 ? &beaconPowers()[static_cast<std::size_t>(secondary)] : nullptr;
    if (first == nullptr && second != nullptr) return;  // (the game gives a second power only beside a first one)
    // A power the pyramid is too low for cannot be set (the window would not have offered it).
    if (first != nullptr && storage->beacon.level < first->level) return;
    if (second != nullptr && storage->beacon.level < second->level) return;
    storage->beacon.primary = first != nullptr ? first->id : std::string();
    storage->beacon.secondary = second != nullptr ? second->id : std::string();
    if (!creative()) {  // (the payment is spent for the beacon's owner either way; a creative player's items are given back by the game)
        payment.shrink(1);
        if (payment.isEmpty()) payment = ItemStack();
        menu->slot(0).setChanged();
    }
    const std::array<double, 3> where = {pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5};
    playWorldSound(storage->beacon.primary.empty() ? "block.beacon.deactivate" : "block.beacon.activate", SoundSource::Blocks, 1.0f, 1.0f, &where);
    beaconTickTimer_ = 79;  // (the next tick is the eightieth: the power is handed out at once, as the game's beacon does)
    updateBeaconWindow();
    requestContainerClose();
    falcon::log::line("beacon confirmed: level %d, %s%s%s\n", storage->beacon.level, storage->beacon.primary.empty() ? "no power" : storage->beacon.primary.c_str(),
                      storage->beacon.secondary.empty() ? "" : " and ", storage->beacon.secondary.c_str());
}

// BeaconBlockEntity.serverTick: every 80 ticks the powers go on whoever stands in reach (level * 10 + 10 blocks across, as tall as it needs to be).
void GameSession::tickBeacons() {
    if (remote_) return;
    if (storages_.size() == 0) return;
    ++beaconTickTimer_;
    // The window that is open follows its block: the pyramid may be built up or broken while it is looked at.
    if (remoteMenuOpen_ && stationPos_ && remoteMenu_ != nullptr && remoteMenu_->localBeacon() && beaconTickTimer_ % 20 == 0) {
        if (BlockStorage* open = storages_.find(*stationPos_); open != nullptr && open->kind == StorageKind::Beacon) {
            const int level = beaconLevelAt((*stationPos_)[0], (*stationPos_)[1], (*stationPos_)[2]);
            if (level != open->beacon.level) {
                open->beacon.level = level;
                updateBeaconWindow();
            }
        }
    }
    if (beaconTickTimer_ % 80 != 0) return;
    beaconTickTimer_ = 0;
    for (auto& [pos, storage] : storages_.all()) {
        if (storage->kind != StorageKind::Beacon) continue;
        if (!renderer_.level().isLoaded(pos[0], pos[2])) continue;
        if (registry_->type(renderer_.level().block(pos[0], pos[1], pos[2])).name != "beacon") continue;  // (the block was taken away)
        const int level = beaconLevelAt(pos[0], pos[1], pos[2]);
        storage->beacon.level = level;
        const BeaconPower* first = beaconPowerById(storage->beacon.primary);
        if (level <= 0 || first == nullptr) continue;
        if (level < first->level) continue;  // (the pyramid was broken under a power it can no longer give)
        const BeaconPower* second = beaconPowerById(storage->beacon.secondary);
        // Which players are in reach: this world has one (a server's beacon effects are the server's, which this is not run for).
        const double dx = player_.x - (pos[0] + 0.5), dz = player_.z - (pos[2] + 0.5);
        const double radius = static_cast<double>(beaconRadius(level));
        if (dx * dx + dz * dz > radius * radius) continue;
        if (player_.y < static_cast<double>(pos[1]) - radius || player_.y > static_cast<double>(kMaxY) + radius) continue;
        const int duration = beaconDuration(level);
        const int amplifier = beaconAmplifier(level, first->id, storage->beacon.secondary);
        addEffect(first->id, duration, amplifier, /*showIcon=*/true, /*ambient=*/true);
        if (level >= 4 && second != nullptr && second->id != first->id) addEffect(second->id, duration, 0, /*showIcon=*/true, /*ambient=*/true);
        falcon::log::line("beacon at %d %d %d: %s %s for %d ticks\n", pos[0], pos[1], pos[2], first->id.c_str(), amplifier > 0 ? "II" : "I", duration);  // (a test aid)
    }
}

// The beams: a column of the game's beam picture from the top of each beacon with a whole pyramid, coloured by its primary power (white with none),
// up to the sky. Two crossed faces are drawn for every sixteen blocks of their length (the picture is one block of streak to each sixteen rows).
void GameSession::renderBeaconBeams(const std::array<double, 3>& camPos) {
    if (remote_ || storages_.size() == 0) return;
    if (!beaconBeamTried_) {
        beaconBeamTried_ = true;
        if (const auto image = TextureManager::decode(resources_, "entity/beacon/beacon_beam.png")) {
            // The picture is 16 x 16, sampled with clamp-to-edge: tiled sixteen times it is a run of sixteen blocks, which is one face of a
            // beam's segment.
            Image tiled;
            tiled.width = image->width;
            tiled.height = image->height * 16;
            tiled.rgba.assign(static_cast<std::size_t>(tiled.width) * static_cast<std::size_t>(tiled.height) * 4, 0);
            for (int i = 0; i < 16; ++i) {
                const std::size_t row = static_cast<std::size_t>(image->width) * 4;
                std::copy_n(image->rgba.begin(), static_cast<std::ptrdiff_t>(row * static_cast<std::size_t>(image->height)),
                            tiled.rgba.begin() + static_cast<std::ptrdiff_t>(row * static_cast<std::size_t>(image->height) * static_cast<std::size_t>(i)));
            }
            beaconBeamTexture_ = Texture2D(tiled, FilterMode::Linear);
        }
    }
    if (beaconBeamTexture_.id() == 0) return;
    // Every beam goes into the sprite batch of one frame: they share the picture, the camera and the fog, so all of them are drawn in
    // one buffer upload and one additive draw call instead of one each.
    const Matrix4f viewProj = renderer_.viewProjection();
    const std::array<float, 3> fogColor = renderer_.fogColor();
    const std::array<float, 2> fogRange = renderer_.fogRange(static_cast<float>(renderDistance()) * 16.0f);
    SpriteRenderer& sprites = renderer_.sprites();
    bool begun = false;
    for (const auto& [pos, storage] : storages_.all()) {
        if (storage->kind != StorageKind::Beacon || storage->beacon.level <= 0) continue;
        if (!renderer_.isChunkVisible(chunkOf(pos[0]), chunkOf(pos[2]))) continue;
        const BeaconPower* power = beaconPowerById(storage->beacon.primary);
        const std::uint32_t colour = power != nullptr ? power->color : 0xFFFFFFu;
        const float r = static_cast<float>((colour >> 16) & 0xFF) / 255.0f, g = static_cast<float>((colour >> 8) & 0xFF) / 255.0f,
                    b = static_cast<float>(colour & 0xFF) / 255.0f;
        const double bx = pos[0] + 0.5 - camPos[0], bz = pos[2] + 0.5 - camPos[2];
        const double y0 = pos[1] + 1 - camPos[1];
        const double top = std::min<double>(kMaxY, pos[1] + 1 + 384) - camPos[1];
        constexpr double kHalf = 0.3;
        if (!begun) {
            sprites.begin(viewProj, fogColor, fogRange, beaconBeamTexture_, nullptr, renderer_.lightmapTexture(), /*fullbright=*/true);
            begun = true;
        }
        for (double y = y0; y < top; y += 16.0) {
            const double y1 = std::min(y + 16.0, top);
            // The face seen along x and the face seen along z, so that the beam is there from any side.
            sprites.quad({static_cast<float>(bx - kHalf), static_cast<float>(y), static_cast<float>(bz)}, {static_cast<float>(bx + kHalf), static_cast<float>(y), static_cast<float>(bz)},
                         {static_cast<float>(bx + kHalf), static_cast<float>(y1), static_cast<float>(bz)}, {static_cast<float>(bx - kHalf), static_cast<float>(y1), static_cast<float>(bz)},
                         0.0f, 0.0f, 1.0f, 1.0f, {r, g, b}, 0.35f);
            sprites.quad({static_cast<float>(bx), static_cast<float>(y), static_cast<float>(bz - kHalf)}, {static_cast<float>(bx), static_cast<float>(y), static_cast<float>(bz + kHalf)},
                         {static_cast<float>(bx), static_cast<float>(y1), static_cast<float>(bz + kHalf)}, {static_cast<float>(bx), static_cast<float>(y1), static_cast<float>(bz - kHalf)},
                         0.0f, 0.0f, 1.0f, 1.0f, {r, g, b}, 0.35f);
        }
    }
    if (begun) sprites.end(false, SpriteBlend::Additive);
}

// ---------------------------------------------------------------------------------------------------------------
// The cartography table

// CartographyTableBlock.useWithoutItem: the map in the first slot, what is put with it in the second (an empty map, paper or a glass pane) and
// what the game's three rules make of them (world/maps.cpp: cartographyResult). The table keeps nothing of its own: what is left in the slots
// goes back to the player when the window shuts, as CartographyTableMenu.removed does.
bool GameSession::openCartographyTable(int x, int y, int z) {
    const std::array<int, 3> pos = {x, y, z};
    openLocalMenu(RemoteMenuKind::Cartography, 0, nullptr, true, services_.language.get("container.cartography_table"), StorageKind::None, &pos);
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr) return false;
    stationPos_ = pos;
    cartographyZoomId_ = -1;
    menu->onSlotsChanged = [this] { updateCartography(); };
    menu->onCartographyTaken = [this] { takeCartographyResult(); };
    menu->onRemoved = [this] {
        remoteMenuOpen_ = false;
        openStoragePos_.reset();
        stationPos_.reset();
        if (cartographyZoomId_ >= 0) maps_.erase(cartographyZoomId_);  // (a zoomed map nobody took is not kept)
        cartographyZoomId_ = -1;
    };
    updateCartography();
    falcon::log::line("cartography table at %d %d %d: %zu map(s) in this dimension\n", x, y, z, maps_.size());
    return true;
}

// CartographyTableMenu.updateResult: the map and what is put with it make one of the three things, or nothing. A zoom makes the new map as
// the window is worked out (so that the result can be its id); the one it replaced, and the one left behind when the window shuts, are
// dropped again rather than left in the world's save for ever.
void GameSession::updateCartography() {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || !menu->localCartography()) return;
    const CartographyResult made = cartographyResult(menu->slot(0).getItem(), menu->slot(1).getItem(), maps_);
    const int zoomed = made.operation == CartographyOperation::Zoom ? made.result.mapId : -1;
    if (cartographyZoomId_ >= 0 && cartographyZoomId_ != zoomed) maps_.erase(cartographyZoomId_);
    cartographyZoomId_ = zoomed;
    menu->cartographyOperation = made.operation == CartographyOperation::Clone  ? "clone"
                                 : made.operation == CartographyOperation::Zoom ? "zoom"
                                 : made.operation == CartographyOperation::Lock ? "lock"
                                                                               : "";
    menu->setCartographyResult(made.result);
    if (!made.result.isEmpty()) {
        falcon::log::line("cartography: map %d + %s -> %s (map %d)\n", menu->slot(0).getItem().mapId, menu->slot(1).getItem().type().name.c_str(),
                          menu->cartographyOperation.c_str(), made.result.mapId);
    }
}

// CartographyTableMenu's result slot onTake: one of what was put with the map is spent (the map itself stays in the first slot), and a lock
// takes hold of the map's own data (a locked map can never be zoomed again, and a copy of it is locked too).
void GameSession::takeCartographyResult() {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || !menu->localCartography()) return;
    const std::string operation = menu->cartographyOperation;
    ItemStack& addition = menu->slot(1).getItem();
    if (!addition.isEmpty()) {
        addition.shrink(1);
        if (addition.isEmpty()) addition = ItemStack();
        menu->slot(1).setChanged();
    }
    if (operation == "lock") {
        if (MapData* data = maps_.find(menu->slot(0).getItem().mapId)) data->locked = true;
    }
    if (operation == "zoom") cartographyZoomId_ = -1;  // (the map that was made belongs to the player who took it now)
    updateCartography();
    if (stationPos_) {
        const std::array<double, 3> where = {(*stationPos_)[0] + 0.5, (*stationPos_)[1] + 0.5, (*stationPos_)[2] + 0.5};
        playWorldSound("ui.cartography_table.take_result", SoundSource::Blocks, 0.5f, 1.0f, &where);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// The maps

// MapItem.update: once a second, every map the player carries (or has open in a window) is brought up to date from what they have explored of
// the level it pictures. A map of another dimension is left alone: its picture is of the level it was drawn in.
void GameSession::tickMaps() {
    if (remote_ || !ready_) return;
    if (++mapTickTimer_ < 20) return;
    mapTickTimer_ = 0;
    std::vector<int> ids;
    const auto add = [&ids](int id) {
        if (id >= 0 && std::find(ids.begin(), ids.end(), id) == ids.end()) ids.push_back(id);
    };
    for (int slot = 0; slot < Inventory::kSize; ++slot) add(inventory_.item(slot).mapId);
    if (RemoteMenu* menu = remoteMenu_.get()) {
        for (int slot = 0; slot < menu->slotCount(); ++slot) add(menu->slot(slot).getItem().mapId);
    }
    if (ids.empty()) return;
    MapView view;
    view.blockAt = [this](int x, int y, int z) { return renderer_.level().block(x, y, z); };
    view.surfaceY = [this](int x, int z) { return mapSurfaceY(x, z); };
    view.loaded = [this](int x, int z) { return renderer_.level().isLoaded(x, z); };
    view.mapColor = [this](Block b) { return registry_->state(b).mapColor; };
    for (const int id : ids) {
        MapData* map = maps_.find(id);
        if (map == nullptr || map->dimension != dimension_) continue;
        const int written = updateMap(*map, view);
        if (written > 0) falcon::log::line("map %d: %d pixel(s) filled in, %d of %d explored\n", map->id, written, map->exploredPixels(), kMapPixels * kMapPixels);
    }
}

// The y of the highest block of a column: what a map's pixel is taken from (BlockGetter.getHeight(WORLD_SURFACE) - 1). The sections of the
// column are walked from the top, and a section that is all air is skipped whole.
int GameSession::mapSurfaceY(int x, int z) const {
    const Chunk* chunk = renderer_.level().chunk(ChunkPos{chunkOf(x), chunkOf(z)});
    if (chunk == nullptr) return kMinY - 1;
    for (int s = kSectionCount - 1; s >= 0; --s) {
        const SectionPtr& section = chunk->sections[static_cast<std::size_t>(s)];
        if (!section) continue;
        if (section->isUniform() && registry_->isAir(section->uniform)) continue;
        const int base = kMinY + s * kSectionSize;
        for (int y = kSectionSize - 1; y >= 0; --y) {
            if (!registry_->isAir(section->at(x & 15, y, z & 15))) return base + y;
        }
    }
    return kMinY - 1;
}

// EmptyMapItem.use: an empty map becomes a map of where the player stands (a new MapItemSavedData, scale 0, centred on them). One of the
// stack, unless the player builds freely.
bool GameSession::useEmptyMap(ItemStack& stack) {
    if (remote_ || stack.isEmpty() || stack.type().name != "map") return false;
    MapData* map = maps_.create(dimension_, static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.z)));
    if (map == nullptr) {
        addChatMessage("\xC2\xA7" "7This world already holds as many maps as it can. Draw one in another world.");
        return false;
    }
    const auto filledItem = itemRegistry().find("filled_map");
    if (!filledItem || *filledItem == Item::Air) return false;
    ItemStack filled(*filledItem, 1);
    filled.mapId = map->id;
    if (creative() || stack.count == 1) {
        stack = filled;
    } else {
        stack.shrink(1);
        inventory_.placeItemBack(filled, [this](const ItemStack& s) { dropFromPlayer(s); });
    }
    playWorldSound("ui.cartography_table.take_result", SoundSource::Players, 1.0f, 1.0f);
    falcon::log::line("map %d drawn at %d %d, scale 0\n", map->id, map->centerX, map->centerZ);
    return true;
}

// Where the player is on a map's picture (the yellow cursor the game draws on a held map): the pixel they stand in, and whether they are on
// it at all -- off the map, or in another dimension, there is no marker.
bool GameSession::mapMarker(const MapData& map, int& px, int& pz) const {
    if (map.dimension != dimension_) return false;
    const int step = 1 << std::max(0, std::min(map.scale, kMaxMapScale));
    const int dx = static_cast<int>(std::floor(player_.x)) - map.centerX;
    const int dz = static_cast<int>(std::floor(player_.z)) - map.centerZ;
    px = static_cast<int>(std::floor(static_cast<double>(dx) / step)) + kMapPixels / 2;
    pz = static_cast<int>(std::floor(static_cast<double>(dz) / step)) + kMapPixels / 2;
    return px >= 0 && px < kMapPixels && pz >= 0 && pz < kMapPixels;
}

// The map's picture as a texture, made the first time it is drawn (the item frame, the cartography window, the window's preview) and made
// again when the map has filled in further: a map's texture is the map's own pixels, so it is remade as the player explores.
const Texture2D* GameSession::mapTexture(int id) {
    const MapData* map = maps_.find(id);
    if (map == nullptr) return nullptr;
    const int explored = map->exploredPixels();
    if (explored == 0) return nullptr;  // (nothing seen yet: the parchment alone is drawn)
    MapPicture& picture = mapTextures_[id];
    if (picture.texture == nullptr) picture.texture = std::make_unique<Texture2D>();
    if (picture.explored != explored) {
        Texture2D fresh(mapImage(*map), FilterMode::Nearest);  // (the pixels, swapped in so the address other frames hold stays valid)
        picture.texture->swap(fresh);
        picture.explored = explored;
    }
    return picture.texture.get();
}

// ---------------------------------------------------------------------------------------------------------------
// The lectern

// LecternBlock.useWithoutItem: a lectern with a book on it opens on the page it was left at. (The book is put on with a right click while
// holding one: LecternBlock.tryPlaceBook, in game_session_blocks.cpp.)
bool GameSession::openLectern(int x, int y, int z) {
    const std::array<int, 3> pos = {x, y, z};
    BlockStorage& storage = storages_.ensure(pos, StorageKind::Lectern);
    ItemStack& book = storage.items.item(0);
    if (book.isEmpty()) return false;  // (an empty lectern opens nothing: it is just a stand)
    readBookComponents(book);          // (a book from a server keeps its pages in its components)
    if (!book.book.present) {          // (a book with nothing written in it is still a book: one blank page)
        book.book.present = true;
        book.book.pages.push_back(StyledText{});
    }
    openLocalMenu(RemoteMenuKind::Lectern, 0, &storage.items, true, services_.language.get("container.lectern"), StorageKind::Lectern, &pos);
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr) return false;
    stationPos_ = pos;
    lecternPos_ = pos;
    menu->onBookPageTurned = [this](int delta) { turnLecternPage(delta); };
    menu->onTakeBook = [this] { takeLecternBook(); };
    menu->onBookDone = [this] {
        remoteMenuOpen_ = false;
        lecternPos_.reset();
        requestContainerClose();
    };
    menu->onRemoved = [this] {
        remoteMenuOpen_ = false;
        openStoragePos_.reset();
        stationPos_.reset();
        lecternPos_.reset();
    };
    showLecternPage();
    falcon::log::line("lectern at %d %d %d: \"%s\" by %s, %d page(s), open at %d\n", x, y, z, book.book.title.c_str(), book.book.author.c_str(),
                      book.book.pageCount(), storage.lectern.page);
    return true;
}

// The page the window shows: the block's own page of its book, with the page count and the redstone signal that page gives.
void GameSession::showLecternPage() {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || !lecternPos_) return;
    BlockStorage* storage = storages_.find(*lecternPos_);
    if (storage == nullptr || storage->kind != StorageKind::Lectern) return;
    const ItemStack& book = storage->items.item(0);
    const int pages = lecternPageCount(book.book);
    if (pages <= 0) return;
    storage->lectern.page = std::clamp(storage->lectern.page, 0, pages - 1);
    const StyledText page = storage->lectern.page < book.book.pageCount() ? book.book.pages[static_cast<std::size_t>(storage->lectern.page)] : StyledText{};
    menu->setBookPage(storage->lectern.page, pages, page, book.book.title, book.book.author);
}

// LecternBlockEntity.pageBack / pageForward: the page turns within the book (the last page cannot be passed), and is heard.
void GameSession::turnLecternPage(int delta) {
    if (!lecternPos_) return;
    BlockStorage* storage = storages_.find(*lecternPos_);
    if (storage == nullptr || storage->kind != StorageKind::Lectern) return;
    const int pages = lecternPageCount(storage->items.item(0).book);
    const int page = lecternPageTurned(storage->lectern.page, pages, delta);
    if (page == storage->lectern.page) return;
    storage->lectern.page = page;
    showLecternPage();
    const std::array<double, 3> where = {(*lecternPos_)[0] + 0.5, (*lecternPos_)[1] + 0.5, (*lecternPos_)[2] + 0.5};
    playWorldSound("item.book.page_turn", SoundSource::Blocks, 1.0f, 1.0f, &where);
    // (the redstone signal a comparator reads follows the page: LecternBlockEntity.getRedstoneSignal, read by world/redstone.cpp)
    falcon::log::line("lectern at %d %d %d: page %d of %d, signal %d\n", (*lecternPos_)[0], (*lecternPos_)[1], (*lecternPos_)[2], page + 1, pages,
                      lecternSignal(page, pages));
}

// LecternScreen's "Take Book": the book leaves the lectern for the player's inventory.
void GameSession::takeLecternBook() {
    if (!lecternPos_) return;
    BlockStorage* storage = storages_.find(*lecternPos_);
    if (storage == nullptr || storage->kind != StorageKind::Lectern) return;
    ItemStack book = storage->items.item(0);
    if (book.isEmpty()) return;
    storage->items.item(0) = ItemStack();
    storage->lectern.page = 0;
    inventory_.placeItemBack(std::move(book), [this](const ItemStack& s) { dropFromPlayer(s); });
    playWorldSound("item.book.put", SoundSource::Players, 1.0f, 1.0f);
    falcon::log::line("took the book from the lectern at %d %d %d\n", (*lecternPos_)[0], (*lecternPos_)[1], (*lecternPos_)[2]);
    requestContainerClose();
}

// ---------------------------------------------------------------------------------------------------------------
// A book in the hand

// BookViewScreen (a written book) and BookEditScreen (a writable one): the pages, and a writable book signed into a written one. A page is
// typed as one line and wrapped when it is drawn, where the game's own editor wraps as it is typed.
bool GameSession::openBook(int slot) {
    if (slot < 0 || slot >= Inventory::kSize) return false;
    ItemStack& stack = inventory_.item(slot);
    if (stack.isEmpty()) return false;
    const std::string& name = stack.type().name;
    if (name != "written_book" && name != "writable_book") return false;
    readBookComponents(stack);
    if (!stack.book.present) stack.book.present = true;
    if (stack.book.pages.empty()) stack.book.pages.push_back(StyledText{});
    bookSlot_ = slot;
    openLocalMenu(RemoteMenuKind::Book, 0, nullptr, true, services_.language.get(name == "writable_book" ? "book.edit.title" : "book.view.title"), StorageKind::None, nullptr);
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr) {
        bookSlot_ = -1;
        return false;
    }
    menu->bookEditable = name == "writable_book";
    menu->bookPage = 0;
    menu->onBookPageTurned = [this](int delta) { turnBookPage(delta); };
    menu->onBookPageTyped = [this](const std::string& text) { editBookPage(text); };
    menu->onBookSigned = [this](const std::string& title) { signBook(title); };
    menu->onBookDone = [this] {
        remoteMenuOpen_ = false;
        bookSlot_ = -1;
        requestContainerClose();
    };
    menu->onRemoved = [this] {
        remoteMenuOpen_ = false;
        bookSlot_ = -1;
    };
    showBookPage();
    falcon::log::line("opened the %s in slot %d: \"%s\", %d page(s)\n", name.c_str(), slot, stack.book.title.c_str(), stack.book.pageCount());
    return true;
}

void GameSession::showBookPage() {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || bookSlot_ < 0) return;
    const ItemStack& stack = inventory_.item(bookSlot_);
    const BookContent& book = stack.book;
    const int pages = std::max(1, book.pageCount());
    menu->bookPage = std::clamp(menu->bookPage, 0, pages - 1);
    const StyledText page = menu->bookPage < book.pageCount() ? book.pages[static_cast<std::size_t>(menu->bookPage)] : StyledText{};
    menu->setBookPage(menu->bookPage, pages, page, book.title, book.author);
}

void GameSession::turnBookPage(int delta) {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || bookSlot_ < 0) return;
    const int pages = std::max(1, inventory_.item(bookSlot_).book.pageCount());
    const int page = std::clamp(menu->bookPage + delta, 0, pages - 1);
    if (page == menu->bookPage) return;
    menu->bookPage = page;
    showBookPage();
    playWorldSound("item.book.page_turn", SoundSource::Players, 1.0f, 1.0f);
}

// The page as it was typed (one line): the game's editor keeps a page's styling, and text typed here is the page's own.
void GameSession::editBookPage(const std::string& text) {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || bookSlot_ < 0) return;
    ItemStack& stack = inventory_.item(bookSlot_);
    if (stack.type().name != "writable_book") return;
    BookContent& book = stack.book;
    if (book.pages.empty()) book.pages.push_back(StyledText{});
    const int page = std::clamp(menu->bookPage, 0, static_cast<int>(book.pages.size()) - 1);
    std::string cut = text;
    if (cut.size() > kMaxBookPageChars) cut.resize(kMaxBookPageChars);
    book.pages[static_cast<std::size_t>(page)] = parseLegacyFormatting(cut);
    stack.components = writableBookComponents(book.pages);  // (the item's own components say what is written in it, as the game's do)
}

// BookSignScreen's finalise: a writable book becomes a written one, the pages kept, under the title that was typed and the player's name.
void GameSession::signBook(const std::string& title) {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || bookSlot_ < 0) return;
    ItemStack& stack = inventory_.item(bookSlot_);
    if (stack.type().name != "writable_book") return;
    const std::string pageTitle = title.empty() ? std::string("Untitled") : title;
    const ItemStack written = signedBook(stack, pageTitle, services_.playerName);
    if (written.isEmpty()) return;
    if (stack.count <= 1) {
        stack = written;
    } else {
        stack.shrink(1);
        ItemStack copy = written;
        inventory_.placeItemBack(std::move(copy), [this](const ItemStack& s) { dropFromPlayer(s); });
    }
    playWorldSound("item.book.put", SoundSource::Players, 1.0f, 1.0f);
    falcon::log::line("signed a book: \"%s\" by %s, %d page(s)\n", pageTitle.c_str(), services_.playerName.c_str(), written.book.pageCount());
    remoteMenuOpen_ = false;
    bookSlot_ = -1;
    requestContainerClose();
}

// ---------------------------------------------------------------------------------------------------------------
// The crafter

// CrafterBlock.useWithoutItem: the 3 x 3 grid, the switch on each slot and the preview of what a pulse would make.
bool GameSession::openCrafter(int x, int y, int z) {
    const std::array<int, 3> pos = {x, y, z};
    BlockStorage& storage = storages_.ensure(pos, StorageKind::Crafter);
    openLocalMenu(RemoteMenuKind::Crafter, 0, &storage.items, true, services_.language.get("container.crafter"), StorageKind::Crafter, &pos);
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr) return false;
    stationPos_ = pos;
    menu->setCrafterDisabled(storage.crafter.disabled);
    menu->onSlotsChanged = [this] { updateCrafterPreview(); };
    menu->onCrafterToggle = [this](int slot) { toggleCrafterSlot(slot); };
    menu->onRemoved = [this] {
        remoteMenuOpen_ = false;
        openStoragePos_.reset();
        stationPos_.reset();
    };
    updateCrafterPreview();
    int switchedOff = 0;
    for (int i = 0; i < 9; ++i) {
        if (!crafterSlotEnabled(storage.crafter, i)) ++switchedOff;
    }
    falcon::log::line("crafter at %d %d %d: %d slot(s) switched off\n", x, y, z, switchedOff);
    return true;
}

// CrafterMenu's preview: the recipe the grid makes, with the slots whose switch is off read as empty (so a switched-off slot neither takes
// part in the recipe nor is spent by it). Nothing is made here: the pulse is what crafts.
void GameSession::updateCrafterPreview() {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || !menu->localCrafter() || !stationPos_) return;
    BlockStorage* storage = storages_.find(*stationPos_);
    if (storage == nullptr || storage->kind != StorageKind::Crafter) return;
    menu->crafterPreview = ItemStack();
    if (const auto recipes = currentRecipeManager()) {
        std::vector<ItemStack> grid(9);
        for (int i = 0; i < 9; ++i) {
            if (crafterSlotEnabled(storage->crafter, i)) grid[static_cast<std::size_t>(i)] = storage->items.item(i);
        }
        if (const auto match = recipes->find(CraftingInput::fromGrid(3, 3, grid)); match.has_value() && !match->result.isEmpty()) menu->crafterPreview = match->result;
    }
    menu->crafterTriggered = storage->crafter.triggered;
}

// CrafterScreen.slotClicked on an empty slot: its switch flips. A slot that holds something keeps its switch as it is (the game's screen only
// answers a click on an empty slot).
void GameSession::toggleCrafterSlot(int slot) {
    RemoteMenu* menu = remoteMenu_.get();
    if (menu == nullptr || !menu->localCrafter() || !stationPos_ || slot < 0 || slot >= 9) return;
    BlockStorage* storage = storages_.find(*stationPos_);
    if (storage == nullptr || storage->kind != StorageKind::Crafter) return;
    if (!storage->items.item(slot).isEmpty()) return;
    const bool enabled = !crafterSlotEnabled(storage->crafter, slot);
    setCrafterSlotEnabled(storage->crafter, slot, enabled);
    menu->setCrafterSlotDisabled(slot, !enabled);
    updateCrafterPreview();
}

// CrafterBlock.tick, the four-tick tick a rising redstone edge schedules (world/redstone.cpp): the grid is crafted, one of each ingredient
// goes, and what it made is thrown out of the block's front face -- into a container that is there, or onto the ground in front of it.
void GameSession::craftFrom(int x, int y, int z) {
    if (remote_) return;
    const Block here = renderer_.level().block(x, y, z);
    if (registry_->type(here).name != "crafter") return;  // (broken or replaced in the four ticks since the pulse)
    BlockStorage* storage = storages_.find({x, y, z});
    if (storage == nullptr || storage->kind != StorageKind::Crafter) return;
    const CrafterCraft craft = craftFromGrid(*storage, currentRecipeManager().get());
    const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
    if (!craft.made) {
        playWorldSound("block.crafter.fail", SoundSource::Blocks, 1.0f, 1.0f, &where);
        falcon::log::line("crafter at %d %d %d: nothing can be made of its grid\n", x, y, z);  // (a test aid)
        return;
    }
    storage->crafter.craftingTicks = 6;  // (CrafterBlockEntity.craftingTicks: the block shows it crafting for six ticks)
    storage->crafter.crafting = true;
    playWorldSound("block.crafter.craft", SoundSource::Blocks, 1.0f, 1.0f, &where);
    if (renderer_.level().isLoaded(x, z)) setBlock(x, y, z, registry_->with(here, "crafting", "true"));
    // The front is the first half of the block's `orientation` ("north_up", "up_east"): the way the crafter was put down facing.
    const std::string_view orientation = registry_->get(here, "orientation");
    const std::string_view front = orientation.substr(0, orientation.find('_'));
    const int face = dispenseFaceOf(front);
    const std::array<int, 3> cell = face >= 0 ? dispenseCell(face, x, y, z) : std::array<int, 3>{x, y, z};
    // A container in front takes the result (CrafterBlock ejects into one); otherwise it is thrown out in front.
    if (BlockStorage* target = storages_.find(cell); target != nullptr) {
        ItemStack result = craft.result;
        for (int i = 0; i < target->items.size() && !result.isEmpty(); ++i) {
            ItemStack& slot = target->items.item(i);
            if (!slot.isEmpty() && slot.item == result.item && slot.count + result.count <= slot.maxStackSize() &&
                isSameItemSameComponents(slot, result)) {
                slot.count += result.count;
                result = ItemStack();
            }
        }
        for (int i = 0; i < target->items.size() && !result.isEmpty(); ++i) {
            ItemStack& slot = target->items.item(i);
            if (slot.isEmpty()) {
                slot = result;
                result = ItemStack();
            }
        }
        if (result.isEmpty()) {
            falcon::log::line("crafter at %d %d %d: %s into the container at %d %d %d\n", x, y, z, craft.result.type().name.c_str(), cell[0], cell[1], cell[2]);
            return;
        }
        itemEntities_.spawn(result, cell[0] + 0.5, cell[1] + 0.5, cell[2] + 0.5, 0.0, 0.1, 0.0, 10, randomFloat() * 6.2831855f);
        return;
    }
    itemEntities_.spawn(craft.result, cell[0] + 0.5, cell[1] + 0.5, cell[2] + 0.5, 0.0, 0.1, 0.0, 10, randomFloat() * 6.2831855f);
    falcon::log::line("crafter at %d %d %d: made %s, thrown to %d %d %d\n", x, y, z, craft.result.type().name.c_str(), cell[0], cell[1], cell[2]);
}

// LecternRenderer: the book lying open on the lectern. The game's own book model is not in the entity models (it is built by code), so the
// book is drawn from its own picture: the open spread of textures/entity/enchantment/enchanting_table_book.png (the pages are the
// central 14 x 16 of it, the cover the rest), laid flat on the lectern's top plate and leaning with it. The page turned to is not shown
// on the paper: only the book itself is, as the game shows the spread and the window shows the words.
void GameSession::renderLecternBooks(const std::array<double, 3>& camPos) {
    if (remote_ || storages_.size() == 0) return;
    if (!lecternBookTried_) {  // the book's picture, read once (as the beacon's beam picture is)
        lecternBookTried_ = true;
        if (const auto image = TextureManager::decode(resources_, "entity/enchantment/enchanting_table_book.png")) {
            lecternBookTexture_ = Texture2D(*image, FilterMode::Nearest);
        }
    }
    if (lecternBookTexture_.id() == 0) return;
    constexpr float kPageU0 = 16.0f / 64.0f, kPageU1 = 48.0f / 64.0f;  // (the open spread: the left page, the spine, the right page)
    constexpr float kPageV0 = 8.0f / 32.0f, kPageV1 = 24.0f / 32.0f;
    const Matrix4f viewProj = renderer_.viewProjection();
    const std::array<float, 3> fogColor = renderer_.fogColor();
    const std::array<float, 2> fogRange = renderer_.fogRange(static_cast<float>(renderDistance()) * 16.0f);
    SpriteRenderer& sprites = renderer_.sprites();
    bool begun = false;
    for (const auto& [pos, storage] : storages_.all()) {
        if (storage->kind != StorageKind::Lectern) continue;
        if (storage->items.item(0).isEmpty()) continue;  // (an empty lectern has no book on it)
        if (!renderer_.isChunkVisible(chunkOf(pos[0]), chunkOf(pos[2]))) continue;
        const Block block = renderer_.level().block(pos[0], pos[1], pos[2]);
        if (registry_->type(block).name != "lectern") continue;
        // The book lies on the top plate, which leans 22.5 degrees toward the reader (the model's own rotation), and turns with the
        // lectern's facing.
        const std::string_view facing = registry_->get(block, "facing");
        const float yaw = facing == "north" ? 0.0f : facing == "east" ? 90.0f : facing == "south" ? 180.0f : 270.0f;
        const double radians = static_cast<double>(yaw) * 0.017453292519943295;
        const double cx = pos[0] + 0.5 - camPos[0], cz = pos[2] + 0.5 - camPos[2];
        const double cy = pos[1] + 0.98 - camPos[1];  // (the top of the lectern's plate)
        const double cosine = std::cos(radians), sine = std::sin(radians);
        constexpr double kHalf = 0.36;  // (the spread is 0.72 of a block across)
        constexpr double kLean = 0.13;  // (how far the far edge rises: the plate's 22.5 degrees)
        // The two edges of the book across its width, and the two along its depth, turned by the lectern's facing.
        const auto place = [&](double across, double back, double rise) {
            const double x = cx + across * cosine + back * sine;
            const double z = cz - across * sine + back * cosine;
            return std::array<float, 3>{static_cast<float>(x), static_cast<float>(cy + rise), static_cast<float>(z)};
        };
        const std::array<float, 3> left = place(-kHalf, -0.3, kLean), leftNear = place(-kHalf, 0.3, -kLean);
        const std::array<float, 3> right = place(kHalf, -0.3, kLean), rightNear = place(kHalf, 0.3, -kLean);
        int sky = 15, blockLight = 0;
        renderer_.lightAtWithCarried(pos[0], pos[1] + 1, pos[2], sky, blockLight);
        const std::array<float, 3> light = entityLightColor(sky, blockLight, static_cast<float>(services_.options.gamma));
        if (!begun) {
            sprites.begin(viewProj, fogColor, fogRange, lecternBookTexture_, nullptr, renderer_.lightmapTexture());
            begun = true;
        }
        sprites.quad(left, right, rightNear, leftNear, kPageU0, kPageV0, kPageU1, kPageV1, light, 1.0f);
    }
    if (begun) sprites.end();
}

// One game tick of every crafter: the six ticks of the crafting animation, and the block's `crafting` property following it.
void GameSession::tickCrafters() {
    if (remote_ || storages_.size() == 0) return;
    for (auto& [pos, storage] : storages_.all()) {
        if (storage->kind != StorageKind::Crafter || storage->crafter.craftingTicks <= 0) continue;
        --storage->crafter.craftingTicks;
        const bool crafting = storage->crafter.craftingTicks > 0;
        if (crafting == storage->crafter.crafting) continue;
        storage->crafter.crafting = crafting;
        if (!renderer_.level().isLoaded(pos[0], pos[2])) continue;
        const Block block = renderer_.level().block(pos[0], pos[1], pos[2]);
        if (registry_->type(block).name == "crafter") setBlock(pos[0], pos[1], pos[2], registry_->with(block, "crafting", crafting ? "true" : "false"));
    }
}

// FALCON_TEST_STATIONS=<name>[,<name>...]: a row of blocks three blocks in front of the player, at head height, each filled with something
// to open: cartography_table, lectern (a three-page written book on it), crafter (the first recipe of the recipe table in its grid). The
// player's inventory is given a written book, a writable book and two empty maps, so a scripted run can open a window and fill it. A test
// aid, as FALCON_TEST_DISPENSER is.
void GameSession::testWorkStations() {
    static const char* const spec = std::getenv("FALCON_TEST_STATIONS");
    static bool done = false;
    if (spec == nullptr || done || !ready_ || remote_) return;
    done = true;
    std::vector<std::string> names;
    const std::string list(spec);
    for (std::size_t at = 0; at < list.size();) {
        const std::size_t comma = list.find(',', at);
        const std::string name = list.substr(at, comma == std::string::npos ? std::string::npos : comma - at);
        if (!name.empty()) names.push_back(name);
        if (comma == std::string::npos) break;
        at = comma + 1;
    }
    // What the player carries: a written book to read, a writable one to sign, and two empty maps to draw.
    const auto put = [this](const ItemStack& stack) { inventory_.placeItemBack(stack, [this](const ItemStack& s) { dropFromPlayer(s); }); };
    const Item bookItem = itemRegistry().find("written_book").value_or(Item::Air);
    if (bookItem != Item::Air) {
        ItemStack book(bookItem, 1);
        book.book.present = true;
        book.book.title = "Field Notes";
        book.book.author = services_.playerName;
        book.book.pages = {parseLegacyFormatting("The first page."), parseLegacyFormatting("\xC2\xA7" "cA red page\xC2\xA7" "r, and plain words after it."),
                           parseLegacyFormatting("The last page.")};
        book.components = writtenBookComponents(book.book);
        put(book);
    }
    if (const Item writable = itemRegistry().find("writable_book").value_or(Item::Air); writable != Item::Air) put(ItemStack(writable, 1));
    if (const Item empty = itemRegistry().find("map").value_or(Item::Air); empty != Item::Air) put(ItemStack(empty, 2));
    // The row of blocks, three ahead at head height and one to the right of the next, so that each of them is in view.
    const double radians = static_cast<double>(player_.yaw) * 0.017453292519943295;
    const int aheadX = static_cast<int>(std::floor(player_.x - std::sin(radians) * 3.0));
    const int aheadZ = static_cast<int>(std::floor(player_.z + std::cos(radians) * 3.0));
    const int y = static_cast<int>(std::floor(player_.y)) + 1;
    const int rightX = static_cast<int>(std::floor(std::cos(radians) + 0.5));
    const int rightZ = static_cast<int>(std::floor(-std::sin(radians) + 0.5));
    const int quadrant = static_cast<int>(std::floor(player_.yaw / 90.0f + 0.5f)) & 3;
    static constexpr const char* kFacing[4] = {"south", "west", "north", "east"};  // (Direction.fromYRot)
    const char* facing = kFacing[quadrant];
    int step = 0;
    for (const std::string& name : names) {
        const int x = aheadX + rightX * step, z = aheadZ + rightZ * step;
        ++step;
        if (name == "lectern") {
            const auto lectern = registry_->parse(std::string("lectern[facing=") + facing + "]");
            if (!lectern) {
                falcon::log::line("FALCON_TEST_STATIONS: this game's blocks have no lectern\n");
                continue;
            }
            setBlock(x, y, z, *lectern);
            BlockStorage& storage = storages_.ensure({x, y, z}, StorageKind::Lectern);
            if (bookItem != Item::Air) {
                ItemStack book(bookItem, 1);
                book.book.present = true;
                book.book.title = "Field Notes";
                book.book.author = services_.playerName;
                book.book.pages = {parseLegacyFormatting("The lectern opens on this page."),
                                   parseLegacyFormatting("\xC2\xA7" "cA red page\xC2\xA7" "r, and plain words after it."),
                                   parseLegacyFormatting("The last page.")};
                book.components = writtenBookComponents(book.book);
                storage.items.item(0) = std::move(book);
            }
            falcon::log::line("FALCON_TEST_STATIONS: lectern at %d %d %d\n", x, y, z);
            continue;
        }
        if (name == "cartography_table") {
            const auto table = registry_->parse(std::string("cartography_table[facing=") + facing + "]");
            if (!table) {
                falcon::log::line("FALCON_TEST_STATIONS: this game's blocks have no cartography_table\n");
                continue;
            }
            setBlock(x, y, z, *table);
            // A map to copy, zoom and lock: centred here, and filled from the world by the next tick of the maps.
            if (MapData* map = maps_.create(dimension_, static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.z)))) {
                if (const Item filled = itemRegistry().find("filled_map").value_or(Item::Air); filled != Item::Air) {
                    ItemStack stack(filled, 1);
                    stack.mapId = map->id;
                    put(stack);
                }
                falcon::log::line("FALCON_TEST_STATIONS: cartography table at %d %d %d, map %d drawn\n", x, y, z, map->id);
            }
            continue;
        }
        if (name == "crafter") {
            const auto crafter = registry_->findBlock("crafter");
            if (!crafter) {
                falcon::log::line("FALCON_TEST_STATIONS: this game's blocks have no crafter\n");
                continue;
            }
            const int back = (quadrant + 2) & 3;
            Block placed = registry_->with(registry_->defaultState(*crafter), "orientation", std::string(kFacing[back]) + "_up");
            setBlock(x, y, z, placed);
            BlockStorage& storage = storages_.ensure({x, y, z}, StorageKind::Crafter);
            // The grid gets the first recipe of the table that fits a 3 x 3, so the preview and a pulse both have something to make.
            if (const auto recipes = currentRecipeManager()) {
                for (const ShapedRecipe& recipe : recipes->shaped()) {
                    if (recipe.width > 3 || recipe.height > 3) continue;
                    for (int r = 0; r < recipe.height; ++r) {
                        for (int c = 0; c < recipe.width; ++c) {
                            const Ingredient& cell = recipe.cells[static_cast<std::size_t>(r * recipe.width + c)];
                            if (cell.items.empty()) continue;  // (an empty cell of the pattern)
                            storage.items.item(r * 3 + c) = ItemStack(static_cast<Item>(cell.items.front()), 1);
                        }
                    }
                    falcon::log::line("FALCON_TEST_STATIONS: crafter at %d %d %d with %s\n", x, y, z, recipe.id.c_str());
                    break;
                }
            }
            // A button against its back, pressed: the rising edge a crafter waits for (as FALCON_TEST_DISPENSER's).
            if (redstone_) {
                const std::array<int, 3> behind = {x - rightX, y, z - rightZ};
                if (const auto button = registry_->parse(std::string("stone_button[face=wall,facing=") + facing + ",powered=false]")) {
                    setBlock(behind[0], behind[1], behind[2], *button);
                    redstone_->use(behind[0], behind[1], behind[2]);
                }
            }
            continue;
        }
        falcon::log::line("FALCON_TEST_STATIONS: %s is none of lectern, cartography_table or crafter\n", name.c_str());
    }
}

}  // namespace falcon
