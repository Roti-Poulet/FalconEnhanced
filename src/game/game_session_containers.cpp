#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/world/block_render.hpp"
#include "falcon/world/recipes.hpp"
#include "falcon/util/log.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>

// GameSession: the blocks of a world played here that hold items or open a window: a crafting table, chests (single and double), barrels, shulker boxes, hoppers, dispensers and droppers,
// the player's ender chest, furnaces, blast furnaces and smokers that burn fuel and cook, and the anvil (whose own rules and window work are in game_session_anvil.cpp). The stonecutter,
// loom, grindstone, smithing table and beacon, and the three blocks that still say what they need (the cartography table, the lectern and the crafter), are game_session_stations.cpp's.

namespace falcon {

using namespace session;

namespace {

// The four horizontal directions in the order the game turns them clockwise (Direction.getClockWise): north, east, south, west.
constexpr int kStepX[4] = {0, 1, 0, -1};
constexpr int kStepZ[4] = {-1, 0, 1, 0};
constexpr const char* kDirectionName[4] = {"north", "east", "south", "west"};

int directionOf(std::string_view name) {
    for (int i = 0; i < 4; ++i) {
        if (name == kDirectionName[i]) return i;
    }
    return -1;
}
int clockwise(int d) { return (d + 1) % 4; }
int counterClockwise(int d) { return (d + 3) % 4; }
int opposite(int d) { return (d + 2) % 4; }
// The horizontal direction of a block face (-1 for up and down).
int directionOfFace(int face) {
    switch (face) {
        case kEast: return 1;
        case kWest: return 3;
        case kSouth: return 2;
        case kNorth: return 0;
        default: return -1;
    }
}

}  // namespace

// ChestBlock.getConnectedDirection: where the other half of a double chest is.
static int connectedDirection(int facing, std::string_view type) { return type == "left" ? clockwise(facing) : counterClockwise(facing); }

// A chest that was just put down joins a single chest of the same facing next to it (ChestBlock.getStateForPlacement), and that chest becomes the other half
// (ChestBlock.updateShape). Sneaking joins only the chest that was clicked on the side.
void GameSession::connectChest(int x, int y, int z) {
    const Block placed = renderer_.level().block(x, y, z);
    if (storageKindOf(registry_->type(placed).name) != StorageKind::Chest || registry_->get(placed, "type").empty()) return;
    const int block = registry_->state(placed).block;
    const auto candidate = [&](int dir) -> int {  // ChestBlock.candidatePartnerFacing: the facing of a single chest of this block on that side, or -1
        const Block there = renderer_.level().block(x + kStepX[dir], y, z + kStepZ[dir]);
        if (registry_->state(there).block != block || registry_->get(there, "type") != "single") return -1;
        return directionOf(registry_->get(there, "facing"));
    };
    int facing = directionOf(registry_->get(placed, "facing"));
    if (facing < 0) return;
    std::string type = "single";
    const bool secondary = player_.sneaking;
    const int clicked = target_ ? directionOfFace(target_->face) : -1;
    if (clicked >= 0 && secondary) {
        const int connected = candidate(opposite(clicked));
        if (connected >= 0 && (connected % 2) != (clicked % 2)) {
            facing = connected;
            type = counterClockwise(connected) == opposite(clicked) ? "right" : "left";
        }
    }
    if (type == "single" && !secondary) {
        if (facing == candidate(clockwise(facing))) type = "left";
        else if (facing == candidate(counterClockwise(facing))) type = "right";
    }
    if (type == "single") return;
    Block now = registry_->with(placed, "facing", kDirectionName[facing]);
    now = registry_->with(now, "type", type);
    setBlock(x, y, z, now);
    const int side = connectedDirection(facing, type);
    const int px = x + kStepX[side], pz = z + kStepZ[side];
    const Block partner = renderer_.level().block(px, y, pz);
    setBlock(px, y, pz, registry_->with(partner, "type", type == "left" ? "right" : "left"));
}

// A block that held items was taken away or turned into another block: what it held falls out (Containers.dropContents), and the other half of a double chest is a single chest again.
void GameSession::storageBlockReplaced(Block old, Block now, int x, int y, int z) {
    if (registry_->state(old).block == registry_->state(now).block) return;
    // The window of a station belongs to its block: when that block goes (the game's menus ask stillValid every tick), the window shuts.
    if (openStoragePos_ && *openStoragePos_ == std::array<int, 3>{x, y, z}) containerCloseRequested_ = true;
    // A beacon has a block entity of its own even before its window is opened (BeaconBlockEntity): it is put down with its pyramid's level already counted,
    // and a block of the pyramid being put down or broken counts it again, so that its beam is there without anyone having to look at it.
    if (registry_->type(now).name == "beacon") {
        storages_.ensure({x, y, z}, StorageKind::Beacon).beacon.level = beaconLevelAt(x, y, z);
    } else {
        const auto isBase = [&](Block b) {
            return blockTags_ != nullptr && blockTags_->contains("#minecraft:beacon_base_blocks", static_cast<std::size_t>(registry_->state(b).block));
        };
        if (isBase(old) || isBase(now)) {
            for (int dy = 1; dy <= 4; ++dy) {
                if (registry_->type(renderer_.level().block(x, y + dy, z)).name != "beacon") continue;
                storages_.ensure({x, y + dy, z}, StorageKind::Beacon).beacon.level = beaconLevelAt(x, y + dy, z);
                break;
            }
        }
    }
    // A block a mod registered that holds items is not flagged as a block entity by the registry: its behaviour says it holds them.
    const StorageKind kind = behaviours_ ? storageKindOf(*registry_, *behaviours_, old) : storageKindOf(registry_->type(old).name);
    // (a mod's container and a beacon keep their things whether or not the registry flags the state as one with a block entity)
    if (kind == StorageKind::None || (!registry_->state(old).has(kStateBlockEntity) && kind != StorageKind::ModContainer && kind != StorageKind::Beacon && kind != StorageKind::Spawner)) return;
    if (kind == StorageKind::Chest) {
        const std::string_view type = registry_->get(old, "type");
        const int facing = directionOf(registry_->get(old, "facing"));
        if ((type == "left" || type == "right") && facing >= 0) {
            const int side = connectedDirection(facing, type);
            const int px = x + kStepX[side], pz = z + kStepZ[side];
            const Block partner = renderer_.level().block(px, y, pz);
            if (registry_->state(partner).block == registry_->state(old).block && registry_->get(partner, "type") != "single") setBlock(px, y, pz, registry_->with(partner, "type", "single"));
        }
    }
    const auto storage = storages_.take({x, y, z});
    if (openStoragePos_ && *openStoragePos_ == std::array<int, 3>{x, y, z}) containerCloseRequested_ = true;
    if (!storage) return;
    for (int i = 0; i < storage->items.size(); ++i) {
        ItemStack stack = storage->items.item(i);
        while (!stack.isEmpty()) {  // Containers.dropItemStack: in pieces of 10 to 30, spread over the cell
            const double px = x + 0.125 + randomFloat() * 0.75, py = y + randomFloat() * 0.75, pz = z + 0.125 + randomFloat() * 0.75;
            const ItemStack piece = stack.split(10 + static_cast<int>(randomFloat() * 21.0f));
            itemEntities_.spawn(piece, px, py, pz, (randomFloat() - randomFloat()) * 0.115, 0.2 + (randomFloat() - randomFloat()) * 0.115, (randomFloat() - randomFloat()) * 0.115, 10,
                                randomFloat() * 6.2831855f);
        }
    }
}

// Player.giveExperiencePoints: the bar fills and the level rises, and the orb that was picked up is heard. This is the one place experience
// reaches the bar, whether it came from an orb the player walked into (tickXpOrbs) or from something that pays straight into it as the game
// does: a villager trade (MerchantResultSlot.onTake), a furnace's stored experience, a fishing catch, the enchanting table, /experience.
void GameSession::addExperience(int points) {
    if (points <= 0) return;
    repairWithMending(points);  // (Player.giveExperiencePoints repairs what has mending with some of the experience first)
    if (points <= 0) return;
    const auto needed = [](int level) { return level >= 30 ? 112 + (level - 30) * 9 : level >= 15 ? 37 + (level - 15) * 5 : 7 + level * 2; };
    vitals_.progress += static_cast<float>(points) / static_cast<float>(needed(vitals_.level));
    while (vitals_.progress >= 1.0f) {
        vitals_.progress = (vitals_.progress - 1.0f) * static_cast<float>(needed(vitals_.level));
        ++vitals_.level;
        vitals_.progress /= static_cast<float>(needed(vitals_.level));
    }
    vitals_.progress = std::clamp(vitals_.progress, 0.0f, 0.999f);
    playWorldSound("entity.experience_orb.pickup", SoundSource::Players, 0.1f, 0.5f * ((randomFloat() - randomFloat()) * 0.7f + 1.8f));
}

// ExperienceOrb.award: experience that is dropped in the world instead of paid into the bar. It lies there as the orbs its value ladder makes
// of it until the player is near enough for them to fly over (tickXpOrbs), which is what a kill and a birth do.
void GameSession::awardExperienceOrbs(int points, double x, double y, double z) {
    if (points <= 0 || remote_) return;  // (on a server the experience is the server's to drop)
    const int orbs = xpOrbs_.award(points, x, y, z);
    falcon::log::line("xp: %d point(s) dropped at %.1f %.1f %.1f as %d orb(s), %zu lying in the world\n", points, x, y, z, orbs, xpOrbs_.orbs().size());
}

// The experience a furnace owes for what it made is paid when something is taken out of its output.
void GameSession::awardFurnaceExperience(BlockStorage& storage) {
    const auto recipes = currentRecipeManager();
    addExperience(collectFurnaceExperience(storage.furnace, recipes.get(), randomFloat()));
}

void GameSession::openLocalMenu(RemoteMenuKind kind, int rows, Container* storage, bool local, const std::string& title, StorageKind storageKind, const std::array<int, 3>* at) {
    remoteMenu_.reset();
    remoteMenu_ = std::make_unique<RemoteMenu>(inventoryMenu_->player(), kind, rows, 1, storage, local);
    const std::string soundBase = storageKind == StorageKind::Chest      ? "block.chest"
                                  : storageKind == StorageKind::EnderChest ? "block.ender_chest"
                                  : storageKind == StorageKind::Barrel    ? "block.barrel"
                                  : storageKind == StorageKind::Shulker   ? "block.shulker_box"
                                                                          : std::string();
    std::array<double, 3> where = {0.0, 0.0, 0.0};
    if (at != nullptr) where = {(*at)[0] + 0.5, (*at)[1] + 0.5, (*at)[2] + 0.5};
    const std::optional<std::array<int, 3>> menuAt = at != nullptr ? std::optional<std::array<int, 3>>(*at) : std::nullopt;
    remoteMenu_->onRemoved = [this, soundBase, where, menuAt] {
        remoteMenuOpen_ = false;
        openStoragePos_.reset();
        // ChestBlockEntity.signalOpenCount: a trapped chest tells its neighbours that its window shut (its signal is how many are open).
        if (redstone_ && menuAt) redstone_->blockChanged((*menuAt)[0], (*menuAt)[1], (*menuAt)[2]);
        if (!soundBase.empty()) playWorldSound(soundBase + ".close", SoundSource::Blocks, 0.5f, randomFloat() * 0.1f + 0.9f, &where);
    };
    remoteMenu_->experienceLevel = [this] { return vitals_.level; };
    if (isFurnaceKind(storageKind) && at != nullptr) {
        const std::array<int, 3> pos = *at;
        remoteMenu_->isFuel = [storageKind](const ItemStack& s) { return fuelBurnTicks(s, storageKind) > 0; };
        remoteMenu_->canSmelt = [storageKind](const ItemStack& s) {
            const auto recipes = currentRecipeManager();
            return recipes && recipes->findCooking(cookingKindOf(storageKind), s) != nullptr;
        };
        remoteMenu_->onOutputTaken = [this, pos] {
            if (BlockStorage* s = storages_.find(pos)) awardFurnaceExperience(*s);
        };
    }
    if (storageKind == StorageKind::BrewingStand) {
        // BrewingStandBlockEntity.canPlaceItem(3): the ingredient slot takes what some brewing recipe uses.
        remoteMenu_->isBrewIngredient = [](const ItemStack& s) {
            const auto recipes = currentRecipeManager();
            return !s.isEmpty() && recipes && recipes->isBrewingIngredient(s.item);
        };
    }
    remoteMenuTitle_ = title;
    remoteMenuOpen_ = true;
    containerOpenRequested_ = true;
    if (at != nullptr) openStoragePos_ = *at;
    // ChestBlockEntity.signalOpenCount: a trapped chest tells its neighbours that it was opened (its signal is how many are open).
    if (redstone_ && at != nullptr) redstone_->blockChanged((*at)[0], (*at)[1], (*at)[2]);
    if (!soundBase.empty()) playWorldSound(soundBase + ".open", SoundSource::Blocks, 0.5f, randomFloat() * 0.1f + 0.9f, &where);
}

// The right click on a block that opens a window: true if it was one (the click is used up, nothing is put down).
bool GameSession::useBlockContainer(int x, int y, int z) {
    if (remote_) return false;
    const Block block = renderer_.level().block(x, y, z);
    const std::string& name = registry_->type(block).name;
    const auto text = [this](const std::string& key) { return services_.language.get(key); };
    if (name == "crafting_table") {
        openLocalMenu(RemoteMenuKind::Crafting, 0, nullptr, true, text("container.crafting"), StorageKind::None, nullptr);
        return true;
    }
    if (name == "anvil" || name == "chipped_anvil" || name == "damaged_anvil") {  // AnvilBlock.use: the window; how worn the block is only
        openAnvil(x, y, z);                                                     // changes its picture (and one use in eight wears it further)
        return true;
    }
    if (name == "enchanting_table") {  // EnchantingTableBlock.useWithoutItem: the three offers of what is put in it
        if (!openEnchantingTable(x, y, z)) addChatMessage("\xC2\xA7" "7The game's enchantment files are missing: this table offers nothing.");
        return true;
    }
    // The work stations (game_session_stations.cpp): each opens the game's own window for it.
    if (name == "stonecutter") {  // StonecutterBlock.useWithoutItem
        if (!openStonecutter(x, y, z)) addChatMessage("\xC2\xA7" "7The game's recipe files are missing: this stonecutter has nothing to cut.");
        return true;
    }
    if (name == "loom") {  // LoomBlock.useWithoutItem
        if (!openLoom(x, y, z)) addChatMessage("\xC2\xA7" "7The game's banner patterns are missing: this loom has none to offer.");
        return true;
    }
    if (name == "grindstone") {  // GrindstoneBlock.useWithoutItem
        openGrindstone(x, y, z);
        return true;
    }
    if (name == "smithing_table") {  // SmithingTableBlock.useWithoutItem
        if (!openSmithingTable(x, y, z)) addChatMessage("\xC2\xA7" "7The game's smithing recipes are missing: this table makes nothing.");
        return true;
    }
    if (name == "beacon") {  // BeaconBlock.useWithoutItem
        openBeacon(x, y, z);
        return true;
    }
    if (name == "cartography_table") {  // CartographyTableBlock.useWithoutItem: the map, what is put with it, and what it becomes
        openCartographyTable(x, y, z);
        return true;
    }
    if (name == "lectern") {  // LecternBlock.useWithoutItem: the page the book was left open at; an empty lectern takes the click no way
        if (openLectern(x, y, z)) return true;
        return false;  // (the click goes on: a book in the hand is put on it, LecternBlock.tryPlaceBook)
    }
    if (name == "crafter") {  // CrafterBlock.useWithoutItem: the grid, its switches and the preview of what a pulse would make
        openCrafter(x, y, z);
        return true;
    }
    int modSlots = 0;
    std::string modTitle;
    const StorageKind kind = behaviours_ ? storageKindOf(*registry_, *behaviours_, block, &modSlots, &modTitle) : storageKindOf(name);
    if (kind == StorageKind::None) return false;  // (every block that opens a window of its own is answered above; the rest is a plain right click)
    const std::array<int, 3> pos = {x, y, z};
    const auto blockedAbove = [this](int bx, int by, int bz) { return registry_->state(renderer_.level().block(bx, by + 1, bz)).has(kStateOpaqueCube); };
    switch (kind) {
        case StorageKind::EnderChest:
            if (blockedAbove(x, y, z)) return true;
            openLocalMenu(RemoteMenuKind::Chest, 3, &enderChest_, false, text("container.enderchest"), kind, &pos);
            return true;
        case StorageKind::Chest: {
            if (blockedAbove(x, y, z)) return true;  // ChestBlock.isChestBlockedAt: a solid block on top keeps it shut
            BlockStorage& self = storages_.ensure(pos, kind);
            const std::string_view type = registry_->get(block, "type");
            const int facing = directionOf(registry_->get(block, "facing"));
            if ((type == "left" || type == "right") && facing >= 0) {
                const int side = connectedDirection(facing, type);
                const int px = x + kStepX[side], pz = z + kStepZ[side];
                const Block other = renderer_.level().block(px, y, pz);
                if (registry_->state(other).block == registry_->state(block).block && registry_->get(other, "type") != "single") {
                    if (blockedAbove(px, y, pz)) return true;
                    BlockStorage& partner = storages_.ensure({px, y, pz}, kind);
                    // The right half is the first of the two (DoubleBlockCombiner: the "first" block of a double chest is the right one).
                    openCompound_ = type == "right" ? std::make_unique<CompoundContainer>(self.items, partner.items) : std::make_unique<CompoundContainer>(partner.items, self.items);
                    openLocalMenu(RemoteMenuKind::Chest, 6, openCompound_.get(), false, text("container.chestDouble"), kind, &pos);
                    return true;
                }
            }
            openLocalMenu(RemoteMenuKind::Chest, 3, &self.items, false, text("container.chest"), kind, &pos);
            return true;
        }
        case StorageKind::Barrel:
            openLocalMenu(RemoteMenuKind::Chest, 3, &storages_.ensure(pos, kind).items, false, text("container.barrel"), kind, &pos);
            return true;
        case StorageKind::Shulker:
            openLocalMenu(RemoteMenuKind::Shulker, 3, &storages_.ensure(pos, kind).items, false, text("block.minecraft." + name), kind, &pos);
            return true;
        case StorageKind::Hopper:
            openLocalMenu(RemoteMenuKind::Hopper, 0, &storages_.ensure(pos, kind).items, false, text("container.hopper"), kind, &pos);
            return true;
        case StorageKind::Dispenser:
            openLocalMenu(RemoteMenuKind::Dispenser, 0, &storages_.ensure(pos, kind).items, false, text(name == "dropper" ? "container.dropper" : "container.dispenser"), kind, &pos);
            return true;
        case StorageKind::Furnace:
        case StorageKind::BlastFurnace:
        case StorageKind::Smoker: {
            const RemoteMenuKind menuKind = kind == StorageKind::Furnace ? RemoteMenuKind::Furnace : kind == StorageKind::BlastFurnace ? RemoteMenuKind::BlastFurnace : RemoteMenuKind::Smoker;
            openLocalMenu(menuKind, 0, &storages_.ensure(pos, kind).items, false, text(kind == StorageKind::Furnace ? "container.furnace" : kind == StorageKind::BlastFurnace ? "container.blast_furnace" : "container.smoker"),
                          kind, &pos);
            return true;
        }
        case StorageKind::BrewingStand:  // BrewingStandBlock.useWithoutItem: no sound of its own, the window just opens
            openLocalMenu(RemoteMenuKind::BrewingStand, 0, &storages_.ensure(pos, kind).items, false, text("container.brewing"), kind, &pos);
            return true;
        case StorageKind::ModContainer: {
            // A block a mod registered that holds items: as many rows as its slots need, titled by the key its behaviour gave.
            if (modSlots <= 0) return false;
            BlockStorage& storage = storages_.ensure(pos, kind, modSlots);
            openLocalMenu(RemoteMenuKind::Chest, std::clamp((modSlots + 8) / 9, 1, 6), &storage.items, false, text(modTitle), kind, &pos);
            return true;
        }
        case StorageKind::Beacon:  // (a beacon's window is opened above: its payment slot is the block's and its powers are not a container)
            break;
        case StorageKind::Lectern:  // (a lectern's window is opened above too: its slot is the book and its page is the block's)
        case StorageKind::Crafter:  // (and the crafter's: its grid is the block's and its switches are the window's)
        case StorageKind::Spawner:  // (a spawner opens no window)
            break;
        case StorageKind::None: break;
    }
    return false;
}

// One game tick of every furnace whose chunk is loaded: fuel burns, food and ore cook, the block's flame follows; and the numbers a furnace window shows are brought up to date.
void GameSession::tickContainers() {
    if (remote_) return;
    // A villager's window follows the villager: a restock (twice a day) puts an offer that was used up back in stock, and the result slot has to
    // be there again for the next click, as the game's menu re-reads its offers every slot change.
    if (remoteMenuOpen_ && remoteMenu_ != nullptr && remoteMenu_->localMerchant()) refreshTradeSlots();
    if (storages_.size() == 0) return;
    const auto recipes = currentRecipeManager();
    std::vector<std::pair<std::array<int, 3>, bool>> flips;
    for (auto& [pos, storage] : storages_.all()) {
        if (!isFurnaceKind(storage->kind) && storage->kind != StorageKind::BrewingStand) continue;
        if (!renderer_.level().isLoaded(pos[0], pos[2])) continue;
        const std::string& type = registry_->type(renderer_.level().block(pos[0], pos[1], pos[2])).name;
        if (storageKindOf(type) != storage->kind) continue;
        if (storage->kind == StorageKind::BrewingStand) {
            const BrewingTickResult r = tickBrewingStand(*storage, recipes.get());
            if (r.brewed) {
                const std::array<double, 3> where = {pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5};
                playWorldSound("block.brewing_stand.brew", SoundSource::Blocks, 1.0f, 1.0f, &where);
                falcon::log::line("brewed at %d %d %d\n", pos[0], pos[1], pos[2]);  // (a test aid: what a scripted run made)
            }
            // The block shows which of its three bottles are there (BrewingStandBlockEntity's has_bottle_0..2).
            Block block = renderer_.level().block(pos[0], pos[1], pos[2]);
            for (int slot = 0; slot < 3; ++slot) {
                const std::string name = "has_bottle_" + std::to_string(slot);
                const std::string_view was = registry_->get(block, name);
                const std::string now = storage->items.item(slot).isEmpty() ? "false" : "true";
                if (was != now) block = registry_->with(block, name, now);
            }
            if (block != renderer_.level().block(pos[0], pos[1], pos[2])) setBlock(pos[0], pos[1], pos[2], block);
            continue;
        }
        if (!isFurnaceKind(storage->kind)) continue;
        const FurnaceTickResult r = tickFurnace(*storage, recipes.get());
        if (r.litChanged) flips.emplace_back(pos, r.lit);
    }
    for (const auto& [pos, lit] : flips) {
        const Block block = renderer_.level().block(pos[0], pos[1], pos[2]);
        setBlock(pos[0], pos[1], pos[2], registry_->with(block, "lit", lit ? "true" : "false"));
    }
    if (remoteMenuOpen_ && openStoragePos_ && remoteMenu_ != nullptr) {
        if (const BlockStorage* s = storages_.find(*openStoragePos_); s != nullptr && isFurnaceKind(s->kind)) {
            remoteMenu_->setData(0, s->furnace.litTimeRemaining);
            remoteMenu_->setData(1, s->furnace.litTotalTime);
            remoteMenu_->setData(2, s->furnace.cookingProgress);
            remoteMenu_->setData(3, s->furnace.cookingTotalTime);
        } else if (s != nullptr && s->kind == StorageKind::BrewingStand) {
            remoteMenu_->setData(0, s->brewing.brewTime);  // (BrewingStandMenu's two numbers)
            remoteMenu_->setData(1, s->brewing.fuel);
        }
    }
}

}  // namespace falcon
