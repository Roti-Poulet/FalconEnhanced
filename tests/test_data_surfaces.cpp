// The three client-side data surfaces a mod API needs and the game's own tables hold: the tags (world/tag_index.hpp), a container block's contents
// (world/container_access.hpp), and a mod's item put into one of the game's creative tabs (game/creative_tabs.hpp). No game files and no graphics card: the
// small built-in registries, a tag folder written on the spot, a level of one chunk.
#include "test_logic.hpp"

#include "falcon/game/creative_tabs.hpp"
#include "falcon/world/block_behaviours.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/container_access.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/tag_index.hpp"

#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace falcon;

void writeFile(const fs::path& file, const std::string& text) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
}

// ---- the tags ---------------------------------------------------------------------------------------------------

void testClientTagIndex() {
    const fs::path root = fs::temp_directory_path() / "falcon_tag_index_test";
    const fs::path tags = root / "data" / "minecraft" / "tags";
    writeFile(tags / "item" / "logs.json", R"({"values":["minecraft:oak_log","#minecraft:planks"]})");
    writeFile(tags / "item" / "planks.json", R"({"values":["minecraft:oak_planks","minecraft:stone"]})");
    writeFile(tags / "item" / "swords.json", R"({"values":[{"id":"minecraft:iron_sword","required":false}]})");
    writeFile(tags / "block" / "logs.json", R"({"values":["minecraft:oak_log"]})");
    writeFile(tags / "fluid" / "water.json", R"({"values":["minecraft:water","minecraft:flowing_water"]})");
    writeFile(tags / "entity_type" / "undead.json", R"({"values":["minecraft:zombie","#minecraft:skeletons"]})");
    writeFile(tags / "entity_type" / "skeletons.json", R"({"values":["minecraft:skeleton"]})");
    {  // Four thousand members: the kind of tag a small buffer must not have to hold.
        std::string huge = R"({"values":[)";
        for (int i = 0; i < 4000; ++i) huge += (i == 0 ? std::string() : std::string(",")) + "\"minecraft:fluid" + std::to_string(i) + "\"";
        huge += "]}";
        writeFile(tags / "fluid" / "huge.json", huge);
    }

    const auto blocks = BlockRegistry::makeMinimal();
    const auto items = ItemRegistry::makeMinimal(blocks.get());
    const TagIndex index(root, *blocks, *items);

    // One tag, one member, in every form the game writes them in.
    LCHECK(index.contains(TagKind::Item, "#minecraft:logs", "minecraft:oak_log") == TagAnswer::In);
    LCHECK(index.contains(TagKind::Item, "logs", "oak_log") == TagAnswer::In);
    LCHECK(index.contains(TagKind::Item, "minecraft:logs", "oak_log") == TagAnswer::In);
    LCHECK(index.contains(TagKind::Item, "logs", "oak_planks") == TagAnswer::In);  // (a "#" entry followed)
    LCHECK(index.contains(TagKind::Item, "minecraft:planks", "minecraft:stone") == TagAnswer::In);
    LCHECK(index.contains(TagKind::Item, "logs", "apple") == TagAnswer::NotIn);
    LCHECK(index.contains(TagKind::Item, "swords", "minecraft:iron_sword") == TagAnswer::In);
    // What the game does not have.
    LCHECK(index.contains(TagKind::Item, "no_such_tag", "apple") == TagAnswer::UnknownTag);
    LCHECK(index.contains(TagKind::Item, "logs", "minecraft:no_such_item") == TagAnswer::UnknownMember);
    // The other three kinds.
    LCHECK(index.contains(TagKind::Block, "minecraft:logs", "minecraft:oak_log") == TagAnswer::In);
    LCHECK(index.contains(TagKind::Block, "logs", "stone") == TagAnswer::NotIn);
    LCHECK(index.contains(TagKind::Fluid, "water", "minecraft:water") == TagAnswer::In);
    LCHECK(index.contains(TagKind::EntityType, "#minecraft:undead", "minecraft:skeleton") == TagAnswer::In);  // (through skeletons)
    LCHECK(index.contains(TagKind::EntityType, "undead", "minecraft:cow") == TagAnswer::NotIn);

    TagList list;
    LCHECK(index.members(TagKind::Item, "logs", list) == TagStatus::Ok);
    LCHECK(list.total == 3 && list.names.size() == 3);
    LCHECK(list.names.size() == 3 && list.names[0] == "minecraft:oak_log" && list.names[1] == "minecraft:oak_planks" && list.names[2] == "minecraft:stone");
    LCHECK(index.members(TagKind::Item, "no_such_tag", list) == TagStatus::UnknownTag && list.total == 0 && list.names.empty());
    // A tag of four thousand comes back cut at the cap, with its whole count, and is paged with the offset.
    LCHECK(index.members(TagKind::Fluid, "huge", list) == TagStatus::Ok);
    LCHECK(list.total == 4000 && list.names.size() == kTagListCap && list.truncated());
    LCHECK(index.members(TagKind::Fluid, "huge", list, 3999) == TagStatus::Ok && list.total == 4000 && list.names.size() == 1);
    LCHECK(list.names.size() == 1 && list.names[0].rfind("minecraft:fluid", 0) == 0);

    LCHECK(index.tagsOf(TagKind::Item, "minecraft:oak_log", list) == TagStatus::Ok);
    LCHECK(list.total == 1 && list.names.size() == 1 && list.names[0] == "minecraft:logs");
    // Direct membership, as the game's Holder.getTags has it: planks names oak_planks itself, logs only holds it through "#planks".
    LCHECK(index.tagsOf(TagKind::Item, "oak_planks", list) == TagStatus::Ok && list.total == 1 && list.names[0] == "minecraft:planks");
    LCHECK(index.contains(TagKind::Item, "logs", "oak_planks") == TagAnswer::In);  // (contains follows the "#" chain, as a resolved tag does)
    LCHECK(index.tagsOf(TagKind::Item, "minecraft:no_such_item", list) == TagStatus::UnknownMember);
    LCHECK(index.tagsOf(TagKind::EntityType, "minecraft:skeleton", list) == TagStatus::Ok);
    // skeletons names it; undead only holds it through "#skeletons", so it is not a tag the skeleton is in itself.
    LCHECK(list.total == 1 && list.names.size() == 1 && list.names[0] == "minecraft:skeletons");
    LCHECK(index.contains(TagKind::EntityType, "undead", "minecraft:skeleton") == TagAnswer::In);
    LCHECK(index.tagsOf(TagKind::Block, "minecraft:oak_log", list) == TagStatus::Ok && list.total == 1 && list.names[0] == "minecraft:logs");

    // The names a host layer is given by a mod.
    TagKind kind = TagKind::Block;
    LCHECK(tagKindOf("items", kind) && kind == TagKind::Item);
    LCHECK(tagKindOf("entity_type", kind) && kind == TagKind::EntityType);
    LCHECK(!tagKindOf("nonsense", kind));
    LCHECK(TagIndex::fullTagName("#logs") == "minecraft:logs" && TagIndex::fullMemberName("examplemod:ruby") == "examplemod:ruby");
}

// ---- the containers ---------------------------------------------------------------------------------------------

ExtraBlock extraBlock(const char* name, const char* sound) {
    ExtraBlock block;
    block.name = name;
    block.hardness = 1.0f;
    block.resistance = 1.0f;
    block.sound = sound;
    return block;
}

void testContainerAccess() {
    const auto blocks = BlockRegistry::extended(*BlockRegistry::makeMinimal(),
                                                {extraBlock("chest", "wood"), extraBlock("furnace", "stone"), extraBlock("examplemod:crate", "wood")});
    const auto items = ItemRegistry::makeMinimal(blocks.get());
    const Item stone = *items->find("stone");
    const Item dirt = *items->find("dirt");

    Level level;
    level.putChunk({0, 0}, std::make_shared<Chunk>());
    const BlockStorages::Pos chestPos{0, -59, 0};
    const BlockStorages::Pos furnacePos{1, -59, 0};
    const BlockStorages::Pos stonePos{2, -59, 0};
    level.setBlock(chestPos[0], chestPos[1], chestPos[2], *blocks->find("chest"));
    level.setBlock(furnacePos[0], furnacePos[1], furnacePos[2], *blocks->find("furnace"));
    level.setBlock(stonePos[0], stonePos[1], stonePos[2], *blocks->find("stone"));

    BlockStorages storages;
    ContainerAccess access(storages, *blocks, nullptr, level, false);

    // The slot count of what the game calls a container, and of what it does not.
    ContainerInfo info = access.info(chestPos);
    LCHECK(info.status == ContainerStatus::Ok && info.kind == StorageKind::Chest && info.slots == 27);
    LCHECK(access.info(furnacePos).slots == 3);
    LCHECK(access.info(stonePos).status == ContainerStatus::NotAContainer);
    LCHECK(access.info({1000, -59, 0}).status == ContainerStatus::NotLoaded);  // (no chunk there: nothing to touch)

    // A fresh chest is empty, and reading it makes no storage.
    ContainerRead read = access.read(chestPos, 0);
    LCHECK(read.status == ContainerStatus::Ok && read.stack.isEmpty());
    LCHECK(storages.size() == 0);
    LCHECK(access.read(chestPos, 27).status == ContainerStatus::BadSlot);

    // Take from an empty slot: nothing, and it says so.
    LCHECK(access.take(chestPos, 0).status == ContainerStatus::Empty);

    // Put a full stack in, and read it back whole.
    ContainerPut put = access.put(chestPos, 0, ItemStack(stone, 64));
    LCHECK(put.status == ContainerStatus::Ok && put.moved == 64 && put.leftover.isEmpty());
    read = access.read(chestPos, 0);
    LCHECK(read.status == ContainerStatus::Ok && read.stack.item == stone && read.stack.count == 64);

    // A monster spawner keeps its mob and timers in the same storage, and survives a save round trip.
    LCHECK(storageKindOf("spawner") == StorageKind::Spawner);
    LCHECK(storageSlotCount(StorageKind::Spawner) == 0);
    {
        BlockStorages spawners;
        BlockStorage& sp = spawners.ensure({5, 6, 7}, StorageKind::Spawner);
        sp.spawner.mob = "blaze";
        sp.spawner.delay = 123;
        sp.spawner.spawnCount = 3;
        const NbtTag savedSpawners = spawners.toNbt();
        BlockStorages loaded;
        loaded.fromNbt(savedSpawners);
        const BlockStorage* back = loaded.find({5, 6, 7});
        LCHECK(back != nullptr && back->kind == StorageKind::Spawner);
        if (back != nullptr) {
            LCHECK(back->spawner.mob == "blaze" && back->spawner.delay == 123 && back->spawner.spawnCount == 3);
        }
    }

    // A full slot takes nothing, whether the item is the same one or another.
    put = access.put(chestPos, 0, ItemStack(stone, 64));
    LCHECK(put.status == ContainerStatus::Full && put.moved == 0 && put.leftover.count == 64);
    put = access.put(chestPos, 0, ItemStack(dirt, 5));
    LCHECK(put.status == ContainerStatus::Full && put.moved == 0 && put.leftover.item == dirt && put.leftover.count == 5);

    // Taking out part of it, then putting more back: ten fit, fifty-four did not.
    read = access.take(chestPos, 0, 10);
    LCHECK(read.status == ContainerStatus::Ok && read.stack.item == stone && read.stack.count == 10);
    put = access.put(chestPos, 0, ItemStack(stone, 64));
    LCHECK(put.status == ContainerStatus::Ok && put.moved == 10 && put.leftover.item == stone && put.leftover.count == 54);
    LCHECK(access.read(chestPos, 0).stack.count == 64);

    // A chest with every one of its slots full: nothing more fits, and the rest of it is untouched.
    for (int slot = 0; slot < 27; ++slot) {
        if (slot == 0) continue;
        LCHECK(access.put(chestPos, slot, ItemStack(stone, 64)).moved == 64);
    }
    put = access.put(chestPos, 1, ItemStack(stone, 64));
    LCHECK(put.status == ContainerStatus::Full && put.moved == 0 && put.leftover.count == 64);
    LCHECK(access.take(chestPos, 0, 0).stack.count == 64);  // (count 0 takes the whole slot)
    LCHECK(access.read(chestPos, 0).stack.isEmpty());
    LCHECK(access.read(chestPos, 26).stack.count == 64);

    // A server's world, and a mod's own container: no write at all, and the block's declared slots.
    ContainerAccess remoteAccess(storages, *blocks, nullptr, level, true);
    LCHECK(remoteAccess.info(chestPos).status == ContainerStatus::Remote);
    LCHECK(remoteAccess.put(chestPos, 0, ItemStack(stone, 1)).status == ContainerStatus::Remote);
    LCHECK(remoteAccess.take(chestPos, 27).status == ContainerStatus::Remote);  // (Remote answers before the slot is looked at)

    ModBlockBehaviour crate;
    crate.name = "examplemod:crate";
    crate.containerSlots = 12;
    const auto behaviours = BlockBehaviours::withModBlocks(nullptr, *blocks, {crate});
    level.setBlock(3, -59, 0, *blocks->find("examplemod:crate"));
    ContainerAccess modAccess(storages, *blocks, behaviours.get(), level, false);
    info = modAccess.info({3, -59, 0});
    LCHECK(info.status == ContainerStatus::Ok && info.kind == StorageKind::ModContainer && info.slots == 12);
    LCHECK(modAccess.put({3, -59, 0}, 11, ItemStack(dirt, 3)).status == ContainerStatus::Ok);
    LCHECK(modAccess.read({3, -59, 0}, 11).stack.item == dirt && modAccess.read({3, -59, 0}, 11).stack.count == 3);
}

// ---- the creative tabs ------------------------------------------------------------------------------------------

void testCreativeInsertions() {
    const auto blocks = BlockRegistry::makeMinimal();
    const auto items = ItemRegistry::makeMinimal(blocks.get());
    const auto tabs = CreativeTabs::makeMinimal(*items);
    const Item apple = *items->find("apple");
    const Item stick = *items->find("stick");

    std::vector<CreativeTabs::ExtraEntry> extra;
    {  // after a game item: between oak_log and bricks in the minimal building tab
        CreativeTabs::ExtraEntry e;
        e.tab = "minecraft:building_blocks";
        e.item = "apple";
        e.displayName = "Apple";
        e.after = "minecraft:oak_log";
        extra.push_back(e);
    }
    {  // the mod's own order: a second item after the one just put in
        CreativeTabs::ExtraEntry e;
        e.tab = "minecraft:building_blocks";
        e.item = "stick";
        e.displayName = "Stick";
        e.after = "apple";
        extra.push_back(e);
    }
    {  // an anchor the tab does not list: the end, and the status says so
        CreativeTabs::ExtraEntry e;
        e.tab = "minecraft:building_blocks";
        e.item = "coal";
        e.displayName = "Coal";
        e.after = "minecraft:not_in_the_tab";
        extra.push_back(e);
    }
    {  // nothing to put it in
        CreativeTabs::ExtraEntry e;
        e.tab = "examplemod:ruby_tab";
        e.item = "dirt";
        e.displayName = "Dirt";
        extra.push_back(e);
    }
    {  // nothing to put in
        CreativeTabs::ExtraEntry e;
        e.tab = "minecraft:building_blocks";
        e.item = "examplemod:no_such_item";
        e.displayName = "Nothing";
        extra.push_back(e);
    }
    {  // the same item twice: the tab lists it once
        CreativeTabs::ExtraEntry e;
        e.tab = "minecraft:building_blocks";
        e.item = "apple";
        e.displayName = "Apple";
        extra.push_back(e);
    }

    std::vector<CreativeTabs::ExtraStatus> statuses;
    const auto extended = CreativeTabs::extended(*tabs, *items, extra, &statuses);
    LCHECK(statuses.size() == extra.size());
    LCHECK(statuses[0] == CreativeTabs::ExtraStatus::Added);
    LCHECK(statuses[1] == CreativeTabs::ExtraStatus::Added);
    LCHECK(statuses[2] == CreativeTabs::ExtraStatus::AddedAtEnd);
    LCHECK(statuses[3] == CreativeTabs::ExtraStatus::UnknownTab);
    LCHECK(statuses[4] == CreativeTabs::ExtraStatus::UnknownItem);
    LCHECK(statuses[5] == CreativeTabs::ExtraStatus::AlreadyListed);

    // The building tab's own order: stone, dirt, cobblestone, oak_planks, oak_log, bricks, stone_bricks, sandstone.
    const CreativeTab* building = extended->find("minecraft:building_blocks");
    LCHECK(building != nullptr);
    if (building != nullptr) {
        const std::vector<CreativeEntry>& entries = building->entries;
        LCHECK(entries.size() == 11);  // (8 + apple + stick + coal)
        const auto at = [&entries](std::size_t i) { return i < entries.size() ? entries[i].stack.item : Item::Air; };
        LCHECK(at(4) == *items->find("oak_log"));
        LCHECK(at(5) == apple);
        LCHECK(at(6) == stick);
        LCHECK(at(7) == *items->find("bricks"));
        LCHECK(at(10) == *items->find("coal"));
        // The game's own entries are where they were.
        LCHECK(at(0) == *items->find("stone") && at(1) == *items->find("dirt") && at(8) == *items->find("stone_bricks"));
    }

    // The search tab has each of them once, by the name the mod gave it.
    const CreativeTab* search = extended->find("minecraft:search");
    LCHECK(search != nullptr);
    if (search != nullptr) {
        int apples = 0, sticks = 0;
        for (const CreativeEntry& entry : search->entries) {
            if (entry.stack.item == apple) ++apples;
            if (entry.stack.item == stick) ++sticks;
        }
        LCHECK(apples == 1 && sticks == 1);
    }
    // And the tab's own list of what it holds is what a tooltip reads.
    const std::vector<const CreativeTab*> holding = extended->tabsContaining(ItemStack(apple, 1));
    LCHECK(holding.size() == 1 && holding[0]->id == "minecraft:building_blocks");
}

}  // namespace

void testClientDataSurfaces() {
    testClientTagIndex();
    testContainerAccess();
    testCreativeInsertions();
}
