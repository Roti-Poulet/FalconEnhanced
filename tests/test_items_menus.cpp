// D:/Projects/Falcon/tests/items tests: menus.
#include "test_items_support.hpp"

#include "falcon/world/anvil.hpp"
#include "falcon/world/enchantments.hpp"

void test_item_stack_rules() {
    ItemStack stone = S("stone", 10);
    CHECK(!stone.isEmpty() && stone.maxStackSize() == 64 && stone.isStackable());
    ItemStack taken = stone.split(4);
    CHECK(taken.count == 4 && stone.count == 6 && taken.item == stone.item);
    ItemStack all = stone.split(100);  // more than there is: everything
    CHECK(all.count == 6 && stone.isEmpty());
    CHECK(ItemStack().isEmpty() && S("stone", 0).isEmpty() && !S("stone", 1).isEmpty());
    CHECK(S("apple", 3).copyWithCount(7).count == 7 && ItemStack().copyWithCount(5).isEmpty());

    ItemStack pick = S("diamond_pickaxe");
    CHECK(pick.maxStackSize() == 1 && pick.isDamageable() && !pick.isDamaged() && !pick.isStackable());
    CHECK(pick.barWidth() == 13);
    pick.damage = 1;
    CHECK(pick.isDamaged() && pick.barWidth() == 13 && pick.maxDamage() == 1561);
    pick.damage = 780;
    CHECK(pick.barWidth() == 7);  // round(13 - 780 * 13 / 1561) = round(6.5) = 7
    pick.damage = 1561;
    CHECK(pick.barWidth() == 0 && pick.barColor() == 0xFF0000);
    ItemStack fresh = S("diamond_pickaxe");
    CHECK(fresh.barColor() == 0x00FF00);

    // Like items stack only when the components match.
    ItemStack a = S("stone", 1), b = S("stone", 5);
    CHECK(isSameItemSameComponents(a, b) && isSameItem(a, b));
    b.customName = parseLegacyFormatting("Rock");
    CHECK(!isSameItemSameComponents(a, b) && isSameItem(a, b));
    CHECK(!isSameItemSameComponents(S("stone"), S("dirt")));
    CHECK(isSameItemSameComponents(ItemStack(), ItemStack()));
    ItemStack worn = S("diamond_pickaxe");
    worn.damage = 5;
    CHECK(!isSameItemSameComponents(worn, S("diamond_pickaxe")));
}

void test_inventory_add() {
    Inventory inv;
    ItemStack s = S("stone", 70);
    CHECK(inv.add(s) && s.isEmpty());
    CHECK(inv.item(0).popTime == 5 && inv.item(1).popTime == 5 && inv.item(2).popTime == 0);
    CHECK(describe(inv.item(0)) == "stonex64" && describe(inv.item(1)) == "stonex6");
    ItemStack more = S("stone", 60);
    CHECK(inv.add(more) && more.isEmpty());
    CHECK(describe(inv.item(1)) == "stonex64" && describe(inv.item(2)) == "stonex2");

    // The held slot is looked at first, then the offhand.
    Inventory held;
    held.item(4) = S("apple", 10);
    held.item(2) = S("apple", 10);
    held.selected = 4;
    ItemStack apple = S("apple", 5);
    CHECK(held.add(apple) && held.item(4).count == 15 && held.item(2).count == 10);
    held.offhand() = S("stone", 3);
    ItemStack stone = S("stone", 2);
    held.item(0) = S("stone", 9);
    held.selected = 7;
    CHECK(held.add(stone) && held.offhand().count == 5 && held.item(0).count == 9);

    // A full inventory takes nothing; what does not fit stays in the stack.
    Inventory full;
    for (int i = 0; i < Inventory::kMainSize; ++i) full.item(i) = S("dirt", 64);
    ItemStack rock = S("stone", 4);
    CHECK(!full.add(rock) && rock.count == 4);
    full.item(20) = S("stone", 62);
    full.add(rock);  // (like the game's, the return value only tells about the last round: 2 went in, 2 are left)
    CHECK(rock.count == 2 && full.item(20).count == 64);
    // Creative: always succeeds.
    Inventory creative;
    creative.infiniteMaterials = true;
    for (int i = 0; i < Inventory::kMainSize; ++i) creative.item(i) = S("dirt", 64);
    ItemStack gift = S("stone", 4);
    CHECK(creative.add(gift) && gift.isEmpty());

    // A worn tool needs a slot of its own and is never merged.
    Inventory tools;
    ItemStack wornPick = S("diamond_pickaxe");
    wornPick.damage = 10;
    CHECK(tools.add(wornPick) && wornPick.isEmpty() && tools.item(0).damage == 10);
    CHECK(tools.item(0).popTime == 5);
    ItemStack pick2 = S("diamond_pickaxe");
    CHECK(tools.add(pick2) && tools.item(1).type().name == "diamond_pickaxe");

    // Pick block: findSlotMatching, suitable hotbar slot, pickSlot, addAndPick.
    Inventory p;
    p.item(20) = S("cobblestone", 7);
    p.selected = 3;
    CHECK(p.findSlotMatching(S("cobblestone")) == 20 && p.findSlotMatching(S("dirt")) == -1);
    p.item(3) = S("dirt", 2);
    p.pickSlot(20);  // the held slot is occupied, so the next empty hotbar slot (4) gets it
    CHECK(p.selected == 4 && describe(p.item(4)) == "cobblestonex7" && p.item(20).isEmpty() && describe(p.item(3)) == "dirtx2");
    Inventory q;
    q.selected = 2;
    for (int i = 0; i < 9; ++i) q.item(i) = S("dirt", i + 1);
    q.addAndPick(S("stone"));  // no empty hotbar slot: the held one is replaced and its stack moves out of the hotbar
    CHECK(q.selected == 2 && q.item(2).type().name == "stone" && q.item(9).type().name == "dirt" && q.item(9).count == 3);
    Inventory r;
    r.selected = 5;
    r.item(5) = S("sand", 4);
    r.addAndPick(S("stone"));
    CHECK(r.selected == 6 && r.item(6).type().name == "stone" && r.item(5).count == 4);

    // Q drops one, Ctrl+Q the stack.
    Inventory d;
    d.item(0) = S("stone", 5);
    ItemStack one = d.removeFromSelected(false);
    CHECK(one.count == 1 && d.item(0).count == 4);
    ItemStack rest = d.removeFromSelected(true);
    CHECK(rest.count == 4 && d.item(0).isEmpty() && d.removeFromSelected(true).isEmpty());

    // A middle click (ServerGamePacketListenerImpl.tryPickItem, which pickActionFor works out): a hotbar stack is simply held, one
    // from the rest of the inventory is swapped into the hotbar, a player with infinite materials gets one they do not carry, and
    // anyone else gets nothing at all.
    Inventory pick;
    pick.item(0) = S("stone", 3);
    pick.item(20) = S("cobblestone", 7);
    pick.selected = 5;
    PickAction hotbar = pickActionFor(pick, S("stone"), false);
    CHECK(hotbar.kind == PickAction::Kind::Select && hotbar.slot == 0);
    PickAction carried = pickActionFor(pick, S("cobblestone"), false);
    CHECK(carried.kind == PickAction::Kind::Swap && carried.slot == 20);
    CHECK(pickActionFor(pick, S("dirt"), false).kind == PickAction::Kind::None);
    CHECK(pickActionFor(pick, S("dirt"), true).kind == PickAction::Kind::Add);
    CHECK(pickActionFor(pick, ItemStack(), true).kind == PickAction::Kind::None);  // (air is never picked)
}

// ---------------------------------------------------------------------------------------------------------------
// Menu clicks

// What a server is told of a click: the slot, the slots that changed with what they hold now, and the cursor; and that the menu was closed.
void test_menu_click_hook() {
    Rig r;
    r.put(kHot, S("stone", 20));
    int calls = 0, slot = -2;
    std::vector<std::pair<int, ItemStack>> changed;
    ItemStack carried;
    r.menu->onClicked = [&](int s, int, ClickType, const std::vector<std::pair<int, ItemStack>>& c, const ItemStack& cursor) {
        ++calls;
        slot = s;
        changed = c;
        carried = cursor;
    };
    r.click(kHot);  // picked up: the slot is empty and the cursor holds the stack
    CHECK(calls == 1 && slot == kHot);
    CHECK(changed.size() == 1 && changed[0].first == kHot && changed[0].second.isEmpty());
    CHECK(carried.count == 20);
    r.click(10);  // put down in another slot
    CHECK(calls == 2 && slot == 10);
    CHECK(changed.size() == 1 && changed[0].first == 10 && changed[0].second.count == 20);
    CHECK(carried.isEmpty());
    r.click(10, 1, ClickType::Pickup);
    CHECK(calls == 3);
    int closed = 0;
    r.menu->onRemoved = [&] { ++closed; };
    r.menu->removed();
    CHECK(closed == 1);
}

// The window of a container a server opened: its slots then the player's, the kinds that can be shown, clicks played out by the menu's rules and told on, a shift-click that
// goes the right way, and what the server says about a slot.
void test_remote_menu() {
    RemoteMenuKind kind;
    int rows = 0;
    CHECK(remoteMenuKindOf("generic_9x3", kind, rows) && kind == RemoteMenuKind::Chest && rows == 3);
    CHECK(remoteMenuKindOf("generic_9x6", kind, rows) && rows == 6);
    CHECK(remoteMenuKindOf("furnace", kind, rows) && kind == RemoteMenuKind::Furnace);
    CHECK(remoteMenuKindOf("hopper", kind, rows) && kind == RemoteMenuKind::Hopper);
    CHECK(remoteMenuKindOf("brewing_stand", kind, rows) && kind == RemoteMenuKind::BrewingStand);
    CHECK(!remoteMenuKindOf("generic_9x7", kind, rows) && !remoteMenuKindOf("", kind, rows));

    Inventory inventory;
    MenuPlayer player;
    player.inventory = &inventory;
    // The brewing stand's window: five slots (the three bottles in an arc, the ingredient above the middle one, the powder on the left) and the
    // player's own, in the picture of the game (BrewingStandMenu and BrewingStandScreen).
    {
        RemoteMenu stand(player, RemoteMenuKind::BrewingStand, 0, 8);
        CHECK(stand.containerSlots() == 5 && stand.slotCount() == 5 + 36 && stand.imageHeight() == 166);
        CHECK(stand.slot(0).x == 56 && stand.slot(0).y == 51);
        CHECK(stand.slot(1).x == 79 && stand.slot(1).y == 58);
        CHECK(stand.slot(2).x == 102 && stand.slot(2).y == 51);
        CHECK(stand.slot(3).x == 79 && stand.slot(3).y == 17);
        CHECK(stand.slot(4).x == 17 && stand.slot(4).y == 17);
        CHECK(stand.slot(5).x == 8 && stand.slot(5).y == 84);  // the inventory's first slot
    }
    RemoteMenu chest(player, RemoteMenuKind::Chest, 3, 7);
    CHECK(chest.containerId() == 7 && chest.containerSlots() == 27 && chest.slotCount() == 27 + 36 && chest.imageHeight() == 168);
    CHECK(chest.slot(0).x == 8 && chest.slot(0).y == 18 && chest.slot(26).x == 8 + 8 * 18 && chest.slot(26).y == 18 + 2 * 18);
    CHECK(chest.slot(27).y == 85 && chest.slot(27 + 27).y == 85 + 58);  // the inventory's first row, and the hotbar 58 below it
    // the server fills a slot of the container and one of the player's (menu slot 27 is the inventory's slot 9; 54 the hotbar's first)
    const Item stone = *itemRegistry().find("stone");
    CHECK(chest.setFromServer(3, ItemStack(stone, 5)) == -1);
    CHECK(chest.setFromServer(27, ItemStack(stone, 2)) == 9);
    CHECK(chest.setFromServer(54, ItemStack(stone, 3)) == 0);
    CHECK(inventory.item(9).count == 2 && inventory.item(0).count == 3);
    int told = 0;
    std::vector<std::pair<int, ItemStack>> changed;
    chest.onClicked = [&](int, int, ClickType, const std::vector<std::pair<int, ItemStack>>& c, const ItemStack&) {
        ++told;
        changed = c;
    };
    chest.clicked(3, 0, ClickType::Pickup);  // pick the stack up
    CHECK(told == 1 && chest.carried().count == 5 && !chest.slot(3).hasItem());
    CHECK(changed.size() == 1 && changed[0].first == 3);
    chest.clicked(4, 0, ClickType::Pickup);  // put it down in the next slot
    CHECK(chest.slot(4).getItem().count == 5 && chest.carried().isEmpty());
    chest.clicked(4, 0, ClickType::QuickMove);  // shift-click: into the inventory; the stack of the same item (hotbar slot 0, 3 of them) is joined first
    CHECK(!chest.slot(4).hasItem() && inventory.item(0).count == 8);
    chest.clicked(54, 0, ClickType::QuickMove);  // from the inventory into the chest: no stack of it there, so the first empty slot
    CHECK(!inventory.item(0).count && chest.slot(0).getItem().count == 8);

    RemoteMenu furnace(player, RemoteMenuKind::Furnace, 0, 8);
    CHECK(furnace.containerSlots() == 3 && furnace.slotCount() == 3 + 36 && furnace.slot(2).x == 116 && furnace.slot(2).y == 35);
    furnace.setFromServer(2, ItemStack(stone, 4));
    CHECK(!furnace.slot(2).mayPlace(ItemStack(stone, 1)));  // nothing is put into the output
    furnace.setData(2, 90);
    CHECK(furnace.data(2) == 90 && furnace.data(7) == 0);
    {  // an anvil: the result can be taken only with the levels it costs; an enchanting table: the lapis slot takes lapis only and the other one thing
        CHECK(remoteMenuKindOf("anvil", kind, rows) && kind == RemoteMenuKind::Anvil && remoteMenuKindOf("enchantment", kind, rows) && kind == RemoteMenuKind::Enchanting);
        RemoteMenu anvil(player, RemoteMenuKind::Anvil, 0, 10);
        CHECK(anvil.containerSlots() == 3 && anvil.slot(0).x == 27 && anvil.slot(1).x == 76 && anvil.slot(2).x == 134 && anvil.slot(2).y == 47);
        int level = 3;
        anvil.experienceLevel = [&level] { return level; };
        anvil.setData(0, 5);
        CHECK(!anvil.slot(2).mayPickup(anvil.player()));  // three levels, five wanted
        level = 5;
        CHECK(anvil.slot(2).mayPickup(anvil.player()));
        anvil.setData(0, 0);
        CHECK(!anvil.slot(2).mayPickup(anvil.player()));  // nothing to take
        CHECK(!anvil.slot(2).mayPlace(ItemStack(stone, 1)));
        RemoteMenu enchanting(player, RemoteMenuKind::Enchanting, 0, 11);
        CHECK(enchanting.containerSlots() == 2 && enchanting.slot(0).x == 15 && enchanting.slot(1).x == 35 && enchanting.slot(0).maxStackSize() == 1);
        CHECK(!enchanting.slot(1).mayPlace(ItemStack(stone, 1)));
        const auto lapis = itemRegistry().find("lapis_lazuli");  // (the registry of these tests may be a small one that has no lapis)
        if (lapis) CHECK(enchanting.slot(1).mayPlace(ItemStack(*lapis, 3)));
        enchanting.setData(9, 4);
        CHECK(enchanting.data(9) == 4 && enchanting.data(11) == 0);
    }
    RemoteMenu crafting(player, RemoteMenuKind::Crafting, 0, 9);
    CHECK(crafting.containerSlots() == 10 && crafting.slot(0).x == 124 && crafting.slot(1).x == 30 && crafting.slot(9).x == 30 + 2 * 18 && crafting.slot(9).y == 17 + 2 * 18);
}

void test_menu_pickup_and_place() {
    {  // left click picks up the whole stack, left click on an empty slot puts it all down
        Rig r;
        r.put(kHot, S("stone", 20));
        r.click(kHot);
        CHECK_CARRIED(r, "stonex20");
        CHECK_SLOT(r, kHot, "-");
        r.click(10);
        CHECK_CARRIED(r, "-");
        CHECK_SLOT(r, 10, "stonex20");
    }
    {  // right click picks up half, rounded up; right click on an empty slot puts one down
        Rig r;
        r.put(10, S("stone", 5));
        r.click(10, 1);
        CHECK_CARRIED(r, "stonex3");
        CHECK_SLOT(r, 10, "stonex2");
        r.click(11, 1);
        CHECK_CARRIED(r, "stonex2");
        CHECK_SLOT(r, 11, "stonex1");
        r.click(11, 1);  // onto the same item: one more
        CHECK_CARRIED(r, "stonex1");
        CHECK_SLOT(r, 11, "stonex2");
        r.click(11, 1);  // the last one
        CHECK_CARRIED(r, "-");
        CHECK_SLOT(r, 11, "stonex3");
    }
    {  // a single item right-clicked: all of it
        Rig r;
        r.put(10, S("stone", 1));
        r.click(10, 1);
        CHECK_CARRIED(r, "stonex1");
        CHECK_SLOT(r, 10, "-");
    }
    {  // left click onto the same item merges up to the stack limit
        Rig r;
        r.put(10, S("stone", 40));
        r.put(11, S("stone", 30));
        r.click(11);
        r.click(10);
        CHECK_SLOT(r, 10, "stonex64");
        CHECK_CARRIED(r, "stonex6");
    }
    {  // another item: the stacks swap
        Rig r;
        r.put(10, S("stone", 3));
        r.put(11, S("dirt", 4));
        r.click(10);
        r.click(11);
        CHECK_SLOT(r, 11, "stonex3");
        CHECK_CARRIED(r, "dirtx4");
    }
    {  // right click on another item does swap too (the carried stack fits)
        Rig r;
        r.put(10, S("stone", 3));
        r.put(11, S("dirt", 4));
        r.click(10);
        r.click(11, 1);
        CHECK_SLOT(r, 11, "stonex3");
        CHECK_CARRIED(r, "dirtx4");
    }
    {  // a tool (stack size 1) swaps and never merges
        Rig r;
        r.put(10, S("diamond_pickaxe"));
        r.put(11, S("diamond_pickaxe"));
        r.click(10);
        r.click(11);
        CHECK_SLOT(r, 11, "diamond_pickaxex1");
        CHECK_CARRIED(r, "diamond_pickaxex1");
    }
    {  // clicking an empty slot with nothing on the cursor does nothing
        Rig r;
        r.click(10);
        r.click(10, 1);
        CHECK_CARRIED(r, "-");
        CHECK_SLOT(r, 10, "-");
    }
    {  // a stack of 16 and the limit of 64: ender pearls stack to 16 only
        Rig r;
        r.put(10, S("ender_pearl", 16));
        r.put(11, S("ender_pearl", 10));
        r.click(11);
        r.click(10);
        CHECK_SLOT(r, 10, "ender_pearlx16");
        CHECK_CARRIED(r, "ender_pearlx10");
    }
}

void test_menu_armor_and_offhand() {
    {  // the helmet slot only takes helmets; the chestplate slot only chestplates
        Rig r;
        r.put(10, S("iron_chestplate"));
        r.click(10);
        r.click(5);  // helmet slot
        CHECK_SLOT(r, 5, "-");
        CHECK_CARRIED(r, "iron_chestplatex1");
        r.click(6);  // chest slot
        CHECK_SLOT(r, 6, "iron_chestplatex1");
        CHECK_CARRIED(r, "-");
        CHECK(r.inventory.item(Inventory::kChest).type().name == "iron_chestplate");
    }
    {  // the offhand takes anything, up to a full stack
        Rig r;
        r.put(10, S("stone", 30));
        r.click(10);
        r.click(kOff);
        CHECK_SLOT(r, kOff, "stonex30");
        CHECK(r.inventory.offhand().count == 30);
    }
    {  // shift-click: chestplate to the chest slot, a second one to the hotbar/inventory
        Rig r;
        r.put(9, S("iron_chestplate"));
        r.put(10, S("iron_chestplate"));
        r.click(9, 0, ClickType::QuickMove);
        CHECK_SLOT(r, 9, "-");
        CHECK_SLOT(r, 6, "iron_chestplatex1");
        r.click(10, 0, ClickType::QuickMove);  // the slot is taken: main -> hotbar
        CHECK_SLOT(r, 6, "iron_chestplatex1");
        CHECK_SLOT(r, 10, "-");
        CHECK_SLOT(r, kHot, "iron_chestplatex1");
    }
    {  // shift-click on the worn armor: back into the inventory (the inventory slots first, 9 up)
        Rig r;
        r.put(8, S("iron_helmet"));  // wrong slot content for the test, but shift-click only looks at the index
        r.click(8, 0, ClickType::QuickMove);
        CHECK_SLOT(r, 8, "-");
        CHECK_SLOT(r, 9, "iron_helmetx1");
    }
    {  // a shield goes to the offhand
        Rig r;
        r.put(kHot + 2, S("shield"));
        r.click(kHot + 2, 0, ClickType::QuickMove);
        CHECK_SLOT(r, kOff, "shieldx1");
        CHECK_SLOT(r, kHot + 2, "-");
    }
}

void test_menu_quick_move() {
    {  // hotbar -> main: the first free main slot, after merging onto stacks that have room
        Rig r;
        r.put(kHot, S("stone", 30));
        r.put(12, S("stone", 40));
        r.click(kHot, 0, ClickType::QuickMove);
        CHECK_SLOT(r, 12, "stonex64");
        CHECK_SLOT(r, 9, "stonex6");
        CHECK_SLOT(r, kHot, "-");
    }
    {  // main -> hotbar
        Rig r;
        r.put(20, S("dirt", 5));
        r.put(kHot + 1, S("dirt", 60));
        r.click(20, 0, ClickType::QuickMove);
        CHECK_SLOT(r, kHot + 1, "dirtx64");
        CHECK_SLOT(r, kHot, "dirtx1");
        CHECK_SLOT(r, 20, "-");
    }
    {  // a full destination: the stack stays where it was
        Rig r;
        for (int i = 9; i < 36; ++i) r.put(i, S("dirt", 64));
        r.put(kHot, S("stone", 5));
        r.click(kHot, 0, ClickType::QuickMove);
        CHECK_SLOT(r, kHot, "stonex5");
    }
    {  // partly moved: the rest stays
        Rig r;
        for (int i = 9; i < 36; ++i) r.put(i, S("dirt", 64));
        r.put(10, S("stone", 40));  // the only slot with room for stone
        r.put(kHot, S("stone", 50));
        r.click(kHot, 0, ClickType::QuickMove);
        CHECK_SLOT(r, 10, "stonex64");
        CHECK_SLOT(r, kHot, "stonex26");
    }
    {  // shift-click from a crafting grid slot goes to the inventory, from the main slots to the hotbar
        Rig r;
        r.put(1, S("oak_planks", 5));
        r.click(1, 0, ClickType::QuickMove);
        CHECK_SLOT(r, 1, "-");
        CHECK_SLOT(r, 9, "oak_planksx5");
    }
}

void test_menu_swap_and_throw() {
    {  // a number key swaps a hovered slot with a hotbar slot
        Rig r;
        r.put(10, S("stone", 5));
        r.put(kHot + 2, S("dirt", 3));
        r.click(10, 2, ClickType::Swap);
        CHECK_SLOT(r, 10, "dirtx3");
        CHECK_SLOT(r, kHot + 2, "stonex5");
    }
    {  // into an empty hotbar slot, and from an empty slot
        Rig r;
        r.put(10, S("stone", 5));
        r.click(10, 0, ClickType::Swap);
        CHECK_SLOT(r, kHot, "stonex5");
        CHECK_SLOT(r, 10, "-");
        r.click(11, 0, ClickType::Swap);  // hovered slot empty: the hotbar stack moves in
        CHECK_SLOT(r, 11, "stonex5");
        CHECK_SLOT(r, kHot, "-");
    }
    {  // F: swap with the offhand
        Rig r;
        r.put(10, S("stone", 5));
        r.put(kOff, S("apple", 2));
        r.click(10, 40, ClickType::Swap);
        CHECK_SLOT(r, 10, "applex2");
        CHECK_SLOT(r, kOff, "stonex5");
    }
    {  // swapping with an armor slot only works when the item fits it
        Rig r;
        r.put(kHot, S("stone", 5));
        r.click(5, 0, ClickType::Swap);  // helmet slot refuses stone
        CHECK_SLOT(r, 5, "-");
        CHECK_SLOT(r, kHot, "stonex5");
        r.put(kHot, S("iron_helmet"));
        r.click(5, 0, ClickType::Swap);
        CHECK_SLOT(r, 5, "iron_helmetx1");
        CHECK_SLOT(r, kHot, "-");
        r.click(5, 0, ClickType::Swap);  // and back
        CHECK_SLOT(r, kHot, "iron_helmetx1");
    }
    {  // Q drops one, Ctrl+Q the whole stack
        Rig r;
        r.put(10, S("stone", 5));
        r.click(10, 0, ClickType::Throw);
        CHECK_SLOT(r, 10, "stonex4");
        CHECK(r.droppedCount("stone") == 1);
        r.click(10, 1, ClickType::Throw);
        CHECK_SLOT(r, 10, "-");
        CHECK(r.droppedCount("stone") == 5);
    }
    {  // a click outside the window: left drops the carried stack, right one at a time
        Rig r;
        r.put(10, S("stone", 3));
        r.click(10);
        r.click(kOutsideSlot, 1);
        CHECK_CARRIED(r, "stonex2");
        CHECK(r.droppedCount("stone") == 1);
        r.click(kOutsideSlot, 0);
        CHECK_CARRIED(r, "-");
        CHECK(r.droppedCount("stone") == 3);
    }
    {  // Q does nothing while a stack is on the cursor
        Rig r;
        r.put(10, S("stone", 3));
        r.put(11, S("dirt", 3));
        r.click(10);
        r.click(11, 0, ClickType::Throw);
        CHECK_SLOT(r, 11, "dirtx3");
        CHECK(r.dropped.empty());
    }
    {  // middle click: a full stack in creative only
        Rig c(true);
        c.put(10, S("stone", 1));
        c.click(10, 2, ClickType::Clone);
        CHECK_CARRIED(c, "stonex64");
        CHECK_SLOT(c, 10, "stonex1");
        Rig s(false);
        s.put(10, S("stone", 1));
        s.click(10, 2, ClickType::Clone);
        CHECK_CARRIED(s, "-");
    }
}

// A drag: header 0 (start) with the type, then header 1 for each slot passed over, then header 2 (end).
void drag(Rig& r, int type, const std::vector<int>& slots) {
    r.click(kOutsideSlot, ContainerMenu::getQuickcraftMask(0, type), ClickType::QuickCraft);
    for (int s : slots) r.click(s, ContainerMenu::getQuickcraftMask(1, type), ClickType::QuickCraft);
    r.click(kOutsideSlot, ContainerMenu::getQuickcraftMask(2, type), ClickType::QuickCraft);
}

void test_menu_drag() {
    {  // left drag spreads evenly, rounding down; the rest stays on the cursor
        Rig r;
        r.put(10, S("stone", 10));
        r.click(10);
        drag(r, 0, {11, 12, 13});
        CHECK_SLOT(r, 11, "stonex3");
        CHECK_SLOT(r, 12, "stonex3");
        CHECK_SLOT(r, 13, "stonex3");
        CHECK_CARRIED(r, "stonex1");
    }
    {  // right drag gives one to each
        Rig r;
        r.put(10, S("stone", 5));
        r.click(10);
        drag(r, 1, {11, 12, 13});
        CHECK_SLOT(r, 11, "stonex1");
        CHECK_SLOT(r, 13, "stonex1");
        CHECK_CARRIED(r, "stonex2");
    }
    {  // as many slots as items: one each, nothing left
        Rig r;
        r.put(10, S("stone", 3));
        r.click(10);
        drag(r, 0, {11, 12, 13});
        CHECK_SLOT(r, 11, "stonex1");
        CHECK_CARRIED(r, "-");
    }
    {  // a slot may only be joined while there are items left for it: 2 items, 4 slots -> the first two slots
        Rig r;
        r.put(10, S("stone", 2));
        r.click(10);
        drag(r, 0, {11, 12, 13, 14});
        CHECK_SLOT(r, 11, "stonex1");
        CHECK_SLOT(r, 12, "stonex1");
        CHECK_SLOT(r, 13, "-");
        CHECK_CARRIED(r, "-");
    }
    {  // slots already holding the same item grow, capped at the stack limit; slots with another item are skipped
        Rig r;
        r.put(10, S("stone", 64));
        r.put(11, S("stone", 63));
        r.put(12, S("stone", 63));
        r.put(13, S("dirt", 5));
        r.click(10);
        drag(r, 0, {11, 12, 13});
        CHECK_SLOT(r, 11, "stonex64");
        CHECK_SLOT(r, 12, "stonex64");
        CHECK_SLOT(r, 13, "dirtx5");
        CHECK_CARRIED(r, "stonex62");
    }
    {  // dragging over one slot is just a click
        Rig r;
        r.put(10, S("stone", 10));
        r.click(10);
        drag(r, 0, {11});
        CHECK_SLOT(r, 11, "stonex10");
        CHECK_CARRIED(r, "-");
        Rig q;
        q.put(10, S("stone", 10));
        q.click(10);
        drag(q, 1, {11});  // right button: one
        CHECK_SLOT(q, 11, "stonex1");
        CHECK_CARRIED(q, "stonex9");
    }
    {  // slots that cannot take the item (armor) are not part of the drag
        Rig r;
        r.put(10, S("stone", 6));
        r.click(10);
        drag(r, 0, {5, 11, 12});
        CHECK_SLOT(r, 5, "-");
        CHECK_SLOT(r, 11, "stonex3");
        CHECK_SLOT(r, 12, "stonex3");
    }
    {  // creative: the middle button fills every slot to its maximum
        Rig c(true);
        c.put(10, S("stone", 1));
        c.click(10);
        drag(c, 2, {11, 12});
        CHECK_SLOT(c, 11, "stonex64");
        CHECK_SLOT(c, 12, "stonex64");
        Rig s(false);
        s.put(10, S("stone", 5));
        s.click(10);
        drag(s, 2, {11, 12});  // not allowed in survival: nothing happens
        CHECK_SLOT(s, 11, "-");
        CHECK_CARRIED(s, "stonex5");
    }
    {  // an empty cursor never drags
        Rig r;
        drag(r, 0, {11, 12});
        CHECK_SLOT(r, 11, "-");
    }
}

void test_menu_double_click() {
    {  // the double click gathers matching stacks onto the cursor, scanning from slot 0 up
        Rig r;
        r.put(10, S("cobblestone", 20));
        r.put(11, S("cobblestone", 30));
        r.put(12, S("dirt", 30));
        r.put(kHot, S("cobblestone", 30));
        r.put(20, S("cobblestone", 1));
        r.click(10);  // the first click picked up 20
        r.click(10, 0, ClickType::PickupAll);
        // The cursor takes up to 64: 20 + 30 (slot 11) + 14 of slot 20/hotbar in slot order (20 before 36).
        CHECK_CARRIED(r, "cobblestonex64");
        CHECK_SLOT(r, 11, "-");
        CHECK_SLOT(r, 20, "-");
        CHECK_SLOT(r, kHot, "cobblestonex17");
        CHECK_SLOT(r, 12, "dirtx30");
    }
    {  // full stacks are left for the second pass
        Rig r;
        r.put(10, S("cobblestone", 5));
        r.put(11, S("cobblestone", 64));
        r.put(12, S("cobblestone", 10));
        r.click(10);
        r.click(10, 0, ClickType::PickupAll);
        CHECK_SLOT(r, 12, "-");               // the partial stack is taken first (5 + 10 = 15)
        CHECK_SLOT(r, 11, "cobblestonex15");  // then the full one gives what is still needed: 64 - 15 = 49
        CHECK_CARRIED(r, "cobblestonex64");
    }
    {  // nothing on the cursor: nothing is gathered
        Rig r;
        r.put(10, S("cobblestone", 5));
        r.put(11, S("cobblestone", 5));
        r.click(10, 0, ClickType::PickupAll);
        CHECK_CARRIED(r, "-");
        CHECK_SLOT(r, 11, "cobblestonex5");
    }
}

void test_menu_crafting() {
    {  // one log makes four planks; taking the result uses the log up
        Rig r;
        r.put(1, S("oak_log", 3));
        CHECK_SLOT(r, kRes, "oak_planksx4");
        r.click(kRes);
        CHECK_CARRIED(r, "oak_planksx4");
        CHECK_SLOT(r, 1, "oak_logx2");
        CHECK_SLOT(r, kRes, "oak_planksx4");  // still craftable
        r.click(kRes);                       // the cursor holds planks: same item, 4 + 4
        CHECK_CARRIED(r, "oak_planksx8");
        CHECK_SLOT(r, 1, "oak_logx1");
        r.click(kRes);
        CHECK_CARRIED(r, "oak_planksx12");
        CHECK_SLOT(r, 1, "-");
        CHECK_SLOT(r, kRes, "-");
    }
    {  // the result does not fit on a different carried stack
        Rig r;
        r.put(1, S("oak_log"));
        r.put(10, S("stone", 3));
        r.click(10);
        r.click(kRes);
        CHECK_CARRIED(r, "stonex3");
        CHECK_SLOT(r, 1, "oak_logx1");
    }
    {  // the result slot cannot be filled by hand
        Rig r;
        r.put(10, S("stone", 3));
        r.click(10);
        r.click(kRes);
        CHECK_SLOT(r, kRes, "-");
        CHECK_CARRIED(r, "stonex3");
    }
    {  // a full cursor stack (64 planks) cannot take more
        Rig r;
        r.put(1, S("oak_log", 2));
        r.put(10, S("oak_planks", 62));
        r.click(10);
        r.click(kRes);
        CHECK_CARRIED(r, "oak_planksx62");  // 4 do not fit (62 + 4 > 64): refused
        CHECK_SLOT(r, 1, "oak_logx2");
    }
    {  // shift-click on the result crafts as many as the grid allows, into the inventory
        Rig r;
        r.put(2, S("oak_log", 3));
        r.click(kRes, 0, ClickType::QuickMove);
        CHECK_SLOT(r, 2, "-");
        CHECK_SLOT(r, kRes, "-");
        int planks = 0;
        for (int i = 9; i < 45; ++i) {
            if (!r.at(i).isEmpty() && r.at(i).type().name == "oak_planks") planks += r.at(i).count;
        }
        CHECK(planks == 12);
        CHECK(r.dropped.empty());
    }
    {  // shift-click crafts into the hotbar first? No: result goes to the end of the inventory, reversed (hotbar last slot first)
        Rig r;
        r.put(1, S("oak_log", 1));
        r.click(kRes, 0, ClickType::QuickMove);
        CHECK_SLOT(r, 44, "oak_planksx4");  // the result is moved into slots 9..44 from the back
    }
    {  // sticks: two planks one above the other, anywhere in the grid
        Rig r;
        r.put(1, S("oak_planks", 2));
        r.put(3, S("oak_planks", 2));
        CHECK_SLOT(r, kRes, "stickx4");
        Rig r2;
        r2.put(2, S("oak_planks"));
        r2.put(4, S("oak_planks"));
        CHECK_SLOT(r2, kRes, "stickx4");
        Rig side;  // side by side: no recipe
        side.put(1, S("oak_planks"));
        side.put(2, S("oak_planks"));
        CHECK_SLOT(side, kRes, "-");
        Rig diag;  // diagonal: none either
        diag.put(1, S("oak_planks"));
        diag.put(4, S("oak_planks"));
        CHECK_SLOT(diag, kRes, "-");
    }
    {  // a crafting table needs four planks in a square; three do not
        Rig r;
        r.put(1, S("oak_planks"));
        r.put(2, S("oak_planks"));
        r.put(3, S("oak_planks"));
        CHECK_SLOT(r, kRes, "-");
        r.put(4, S("oak_planks"));
        CHECK_SLOT(r, kRes, "crafting_tablex1");
        r.click(kRes);
        CHECK_CARRIED(r, "crafting_tablex1");
        CHECK_SLOT(r, 1, "-");
        CHECK_SLOT(r, 4, "-");
        CHECK_SLOT(r, kRes, "-");
    }
    {  // an item in the grid that has no recipe leaves the result empty, and taking items back removes the result
        Rig r;
        r.put(1, S("stone"));
        CHECK_SLOT(r, kRes, "-");
        r.put(1, S("oak_log"));
        CHECK_SLOT(r, kRes, "oak_planksx4");
        r.click(1);  // pick the log up again
        CHECK_SLOT(r, kRes, "-");
    }
    {  // closing the menu puts the grid and the cursor stack back into the inventory
        Rig r;
        r.put(1, S("stone", 5));
        r.put(10, S("dirt", 3));
        r.click(10);
        r.menu->removed();
        int stone = r.inventory.countOf(itemNamed("stone")), dirt = r.inventory.countOf(itemNamed("dirt"));
        CHECK(stone == 5 && dirt == 3 && r.dropped.empty());
        CHECK_SLOT(r, kRes, "-");
        CHECK_CARRIED(r, "-");
        // ... or drops what does not fit
        Rig f;
        for (int i = 0; i < 36; ++i) f.inventory.item(i) = S("dirt", 64);
        f.put(2, S("stone", 5));
        f.menu->removed();
        CHECK(f.droppedCount("stone") == 5);
    }
}

void test_menu_misc() {
    {  // a stack that is too big for the slot's limit is refused on swap (armor slot holds 1)
        Rig r;
        r.put(10, S("iron_helmet"));
        r.put(11, S("iron_helmet"));
        r.click(10);
        r.click(5);  // helmet slot, empty: fine
        r.click(11);
        r.click(5);  // swap a helmet with the worn one
        CHECK_SLOT(r, 5, "iron_helmetx1");
        CHECK_CARRIED(r, "iron_helmetx1");
    }
    {  // hotbar slot numbers
        CHECK(InventoryMenu::isHotbarSlot(36) && InventoryMenu::isHotbarSlot(44) && InventoryMenu::isHotbarSlot(45));
        CHECK(!InventoryMenu::isHotbarSlot(35) && !InventoryMenu::isHotbarSlot(0));
    }
    {  // slot layout of the game's InventoryMenu
        Rig r;
        const InventoryMenu& m = *r.menu;
        CHECK(m.slotCount() == 46);
        CHECK(m.slot(0).x == 154 && m.slot(0).y == 28);
        CHECK(m.slot(1).x == 98 && m.slot(1).y == 18 && m.slot(4).x == 116 && m.slot(4).y == 36);
        CHECK(m.slot(5).x == 8 && m.slot(5).y == 8 && m.slot(8).y == 62);
        CHECK(m.slot(9).x == 8 && m.slot(9).y == 84 && m.slot(35).x == 8 + 8 * 18 && m.slot(35).y == 84 + 36);
        CHECK(m.slot(36).x == 8 && m.slot(36).y == 142 && m.slot(44).x == 8 + 8 * 18);
        CHECK(m.slot(45).x == 77 && m.slot(45).y == 62);
        CHECK(m.slot(5).container == &r.inventory && m.slot(5).slot == Inventory::kHead && m.slot(8).slot == Inventory::kFeet);
        CHECK(m.slot(9).slot == 9 && m.slot(36).slot == 0 && m.slot(45).slot == Inventory::kOffhand);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Recipes

void setOne(std::vector<ItemStack>& grid, int index, const char* name) { grid[static_cast<std::size_t>(index)] = S(name); }

// The blocks of a world played here that hold items: which blocks they are, a furnace (fuel burns, things cook at the speed of its kind, the experience owed, what is saved), a double
// chest as one container, and the windows working on them: a crafting table that works out its own result and gives its grid back, a furnace window that takes only what a furnace
// takes, a chest window that shows the block's own container.
void test_local_containers() {
    CHECK(storageKindOf("chest") == StorageKind::Chest && storageKindOf("trapped_chest") == StorageKind::Chest && storageKindOf("barrel") == StorageKind::Barrel);
    CHECK(storageKindOf("red_shulker_box") == StorageKind::Shulker && storageKindOf("dropper") == StorageKind::Dispenser && storageKindOf("ender_chest") == StorageKind::EnderChest);
    CHECK(storageKindOf("blast_furnace") == StorageKind::BlastFurnace && storageKindOf("smoker") == StorageKind::Smoker && storageKindOf("stone") == StorageKind::None);
    CHECK(storageSlotCount(StorageKind::Chest) == 27 && storageSlotCount(StorageKind::Hopper) == 5 && storageSlotCount(StorageKind::Furnace) == 3);

    const auto recipes = currentRecipeManager();
    CHECK(recipes && recipes->findCooking(CookingKind::Smelting, S("cobblestone")) != nullptr && recipes->findCooking(CookingKind::Smoking, S("cobblestone")) == nullptr);

    {  // a furnace: the first tick lights the coal, 200 ticks later a stone is made, and a second one 200 after that
        BlockStorage furnace(StorageKind::Furnace);
        furnace.items.item(0) = S("cobblestone", 2);
        furnace.items.item(1) = S("coal", 1);
        FurnaceTickResult r = tickFurnace(furnace, recipes.get());
        CHECK(r.litChanged && r.lit && furnace.furnace.litTimeRemaining == 1600 && furnace.furnace.litTotalTime == 1600 && furnace.items.item(1).isEmpty());
        for (int i = 1; i < 200; ++i) r = tickFurnace(furnace, recipes.get());
        CHECK(furnace.items.item(2).count == 1 && furnace.items.item(0).count == 1 && furnace.furnace.cookingProgress == 0);
        for (int i = 0; i < 200; ++i) tickFurnace(furnace, recipes.get());
        CHECK(furnace.items.item(2).count == 2 && furnace.items.item(0).isEmpty() && furnace.furnace.recipesUsed.size() == 1 && furnace.furnace.recipesUsed.begin()->second == 2);
        bool wentOut = false;
        for (int i = 0; i < 1400; ++i) {
            r = tickFurnace(furnace, recipes.get());
            if (r.litChanged && !r.lit) wentOut = true;
        }
        CHECK(wentOut && furnace.furnace.litTimeRemaining == 0);
        // the experience owed: 2 x 0.1 = 0.2, the fraction of it paid with that chance
        FurnaceState owed = furnace.furnace;
        CHECK(collectFurnaceExperience(owed, recipes.get(), 0.1f) == 1 && owed.recipesUsed.empty());
        owed = furnace.furnace;
        CHECK(collectFurnaceExperience(owed, recipes.get(), 0.5f) == 0);
    }
    {  // a blast furnace burns fuel and cooks twice as fast; a smoker has no recipe for stone and so does not light its fuel
        BlockStorage blast(StorageKind::BlastFurnace);
        blast.items.item(0) = S("cobblestone", 1);
        blast.items.item(1) = S("coal", 1);
        tickFurnace(blast, recipes.get());
        CHECK(blast.furnace.litTimeRemaining == 800);
        for (int i = 1; i < 100; ++i) tickFurnace(blast, recipes.get());
        CHECK(blast.items.item(2).count == 1);
        BlockStorage smoker(StorageKind::Smoker);
        smoker.items.item(0) = S("cobblestone", 1);
        smoker.items.item(1) = S("coal", 1);
        tickFurnace(smoker, recipes.get());
        CHECK(smoker.furnace.litTimeRemaining == 0 && smoker.items.item(1).count == 1 && smoker.items.item(2).isEmpty());
        // a full output stops the cooking: the fuel is not lit
        BlockStorage full(StorageKind::Furnace);
        full.items.item(0) = S("cobblestone", 1);
        full.items.item(1) = S("coal", 1);
        full.items.item(2) = S("stone", 64);
        tickFurnace(full, recipes.get());
        CHECK(full.furnace.litTimeRemaining == 0 && full.items.item(1).count == 1 && full.items.item(0).count == 1);
    }
    {  // what a world keeps of them
        BlockStorages storages;
        storages.ensure({3, 64, -5}, StorageKind::Chest).items.item(4) = S("stone", 7);
        BlockStorage& f = storages.ensure({1, 70, 2}, StorageKind::Furnace);
        f.items.item(0) = S("cobblestone", 3);
        f.furnace.litTimeRemaining = 123;
        f.furnace.cookingProgress = 45;
        f.furnace.cookingTotalTime = 200;
        f.furnace.recipesUsed["stone_from_cobblestone"] = 2;
        storages.ensure({9, 9, 9}, StorageKind::Barrel);  // (empty: not kept)
        // A brewing stand: its bottles (a potion keeps what is in it), the ingredient, the powder it has left and the brew that is going.
        BlockStorage& stand = storages.ensure({4, 80, 4}, StorageKind::BrewingStand);
        ItemStack strength = S("potion", 1);
        strength.potion = makePotionContents("strength");
        strength.tintColor = strength.potion.color;
        stand.items.item(0) = strength;
        stand.items.item(3) = S("nether_wart", 2);
        stand.brewing.brewTime = 137;
        stand.brewing.fuel = 11;
        BlockStorages back;
        back.fromNbt(storages.toNbt());
        CHECK(back.size() == 3 && back.find({3, 64, -5}) != nullptr && back.find({3, 64, -5})->items.item(4).count == 7 && back.find({9, 9, 9}) == nullptr);
        BlockStorage* g = back.find({1, 70, 2});
        CHECK(g != nullptr && g->kind == StorageKind::Furnace && g->items.item(0).count == 3 && g->furnace.litTimeRemaining == 123 && g->furnace.cookingProgress == 45 &&
              g->furnace.cookingTotalTime == 200 && g->furnace.recipesUsed.at("stone_from_cobblestone") == 2);
        BlockStorage* kept = back.find({4, 80, 4});
        CHECK(kept != nullptr && kept->kind == StorageKind::BrewingStand && kept->brewing.brewTime == 137 && kept->brewing.fuel == 11);
        CHECK(kept != nullptr && kept->items.item(0).potion.type == "strength" && kept->items.item(0).potion.effects.size() == 1 &&
              kept->items.item(0).tintColor == potionType("strength")->color && kept->items.item(3).count == 2);
    }
    {  // a double chest: the first half's slots then the second's
        SimpleContainer a(27), b(27);
        CompoundContainer both(a, b);
        both.item(30) = S("stone", 2);
        both.item(5) = S("dirt", 1);
        CHECK(both.size() == 54 && b.item(3).count == 2 && a.item(5).count == 1);
    }
    Inventory inventory;
    MenuPlayer player;
    player.inventory = &inventory;
    std::vector<ItemStack> dropped;
    player.dropHook = [&](const ItemStack& s) { dropped.push_back(s); };
    {  // a crafting table: a log in the grid shows four planks, taking them uses the log; shift-click makes everything
        RemoteMenu table(player, RemoteMenuKind::Crafting, 0, 1, nullptr, true);
        CHECK(table.containerSlots() == 10 && table.slotCount() == 10 + 36 && table.slot(0).x == 124 && table.slot(1).x == 30 && table.slot(9).x == 30 + 2 * 18 && table.slot(9).y == 17 + 2 * 18);
        table.slot(1).set(S("oak_log", 3));
        CHECK(table.slot(0).getItem().count == 4 && table.slot(0).getItem().item == itemNamed("oak_planks"));
        table.clicked(0, 0, ClickType::Pickup);
        CHECK(table.carried().count == 4 && table.slot(1).getItem().count == 2 && table.slot(0).getItem().count == 4);  // (the next result is already there)
        table.clicked(kOutsideSlot, 0, ClickType::Pickup);  // drop the planks again
        CHECK(table.carried().isEmpty() && dropped.size() == 1 && dropped[0].count == 4);
        table.clicked(0, 0, ClickType::QuickMove);  // shift-click: the other two logs become eight planks in the inventory
        int planks = 0;
        for (int i = 0; i < Inventory::kSize; ++i) planks += inventory.item(i).item == itemNamed("oak_planks") ? inventory.item(i).count : 0;
        CHECK(planks == 8 && !table.slot(1).hasItem() && !table.slot(0).hasItem());
        // Nothing else went on the ground: the result that was taken is what the player is handed, not the one the grid works out next
        // (the slot's stack is the container's own storage, and taking from it recomputes into that same stack).
        CHECK(dropped.size() == 1);
        table.slot(5).set(S("stone", 3));  // closing gives the grid back
        table.removed();
        int stones = 0;
        for (int i = 0; i < Inventory::kSize; ++i) stones += inventory.item(i).item == itemNamed("stone") ? inventory.item(i).count : 0;
        CHECK(stones == 3 && !table.slot(5).hasItem());
    }
    {  // a furnace window on a furnace of the world: the fuel slot takes fuel only, shift-click sends things where they belong, taking the output pays the experience
        Inventory inv2;
        player.inventory = &inv2;
        BlockStorage furnace(StorageKind::Furnace);
        RemoteMenu menu(player, RemoteMenuKind::Furnace, 0, 1, &furnace.items, true);
        menu.isFuel = [](const ItemStack& s) { return fuelBurnTicks(s, StorageKind::Furnace) > 0; };
        menu.canSmelt = [&](const ItemStack& s) { return recipes->findCooking(CookingKind::Smelting, s) != nullptr; };
        int paid = 0;
        menu.onOutputTaken = [&] { ++paid; };
        CHECK(!menu.slot(1).mayPlace(S("stone")) && menu.slot(1).mayPlace(S("coal")) && !menu.slot(2).mayPlace(S("stone")));
        inv2.item(9) = S("coal", 4);
        inv2.item(10) = S("cobblestone", 5);
        inv2.item(11) = S("dirt", 2);
        menu.clicked(3, 0, ClickType::QuickMove);   // the coal: into the fuel slot
        menu.clicked(4, 0, ClickType::QuickMove);   // the cobblestone: into the input
        menu.clicked(5, 0, ClickType::QuickMove);   // the dirt: neither, so it moves along the inventory (to the hotbar)
        CHECK(furnace.items.item(1).count == 4 && furnace.items.item(0).count == 5 && furnace.items.item(2).isEmpty() && inv2.item(11).isEmpty() && inv2.item(0).count == 2);
        furnace.items.item(2) = S("stone", 3);
        menu.clicked(2, 0, ClickType::QuickMove);   // taking the output
        CHECK(paid >= 1 && furnace.items.item(2).isEmpty());
    }
    {  // a chest window shows the block's own container: what is moved shows there, nothing is a copy
        Inventory inv3;
        player.inventory = &inv3;
        SimpleContainer storage(27);
        RemoteMenu chest(player, RemoteMenuKind::Chest, 3, 1, &storage);
        inv3.item(9) = S("stone", 5);
        chest.clicked(27, 0, ClickType::QuickMove);
        CHECK(storage.item(0).count == 5 && inv3.item(9).isEmpty());
        chest.clicked(0, 0, ClickType::Pickup);
        chest.clicked(1, 0, ClickType::Pickup);
        CHECK(storage.item(1).count == 5 && storage.item(0).isEmpty());
    }
}

// The recipe book (the game's RecipeBookComponent): what its grid can make of the inventory, the 5 x 4 page of a crafting
// screen, where the page and the window sit, and putting a recipe into the grid.
void test_recipe_book() {
    CHECK(RecipeBook::kColumns == 5 && RecipeBook::kRows == 4 && RecipeBook::kPerPage == 20);  // RecipeBookPage: five buttons across, four down
    CHECK(RecipeBookPanel::kPageWidth == 147 && RecipeBookPanel::kPageHeight == 166 && RecipeBookPanel::kMinWidth == 379);
    Inventory inv;
    inv.item(0) = S("oak_log", 3);
    inv.item(1) = S("oak_planks", 8);
    inv.item(2) = S("stick", 8);
    {  // the page keeps to the left of the window, which steps 177 from the left of the pair while it is open
        RecipeBookPanel panel(3, 3);
        CHECK(!panel.visible() && !panel.pageShown(427));
        CHECK(panel.screenLeft(427, 176) == (427 - 176) / 2);  // nothing open: the window stays in the middle
        CHECK(RecipeBookPanel::insideButton(10, 20, 12, 22) && !RecipeBookPanel::insideButton(10, 20, 30, 22));  // a 20 x 18 button
        panel.setVisible(true, inv);
        CHECK(panel.visible() && panel.pageShown(427));
        CHECK(panel.screenLeft(427, 176) == 177 + (427 - 176 - 200) / 2);
        CHECK(panel.pageLeft(427) == (427 - 147) / 2 - 86 && panel.pageTop(240) == (240 - 166) / 2);
        CHECK(panel.insidePage(427, 240, panel.pageLeft(427) + 100, panel.pageTop(240) + 100));
        CHECK(!panel.insidePage(427, 240, panel.pageLeft(427) - 1, panel.pageTop(240)));
        CHECK(!panel.pageShown(378) && !panel.insidePage(378, 240, 200, 120));  // narrower than 379: no room, so the page stays shut
        panel.setVisible(false, inv);
        CHECK(!panel.visible());
    }
    {  // a book only lists what its own grid can make: a 1 x 1 one has less than the inventory's 2 x 2, which has the stick and the table
        RecipeBook one(1, 1), two(2, 2), three(3, 3);
        one.refresh(inv);
        two.refresh(inv);
        three.refresh(inv);
        CHECK(!one.entries().empty() && one.entries().size() < two.entries().size());
        for (const RecipeBook::Entry& e : one.entries()) CHECK(e.grid.size() <= 1);
        for (const RecipeBook::Entry& e : two.entries()) CHECK(e.grid.size() <= 4);
        CHECK(three.entries().size() >= two.entries().size());  // (the recipes these tests install hold nothing wider than 2; the game's own has the 3 x 3 ones)
        bool table = false, log = false;
        for (const RecipeBook::Entry& e : two.entries()) {
            table = table || e.result.item == itemNamed("crafting_table");
            log = log || e.result.item == itemNamed("oak_planks");
        }
        CHECK(table && log);
        one.setOpen(true, inv);
        CHECK(!one.entries().empty() && one.pageCount() >= 1);
        one.scroll(1);
        CHECK(one.page() <= std::max(0, one.pageCount() - 1));
    }
    {  // a button of the page fills the grid, taking the ingredients out of the inventory and giving back what was there
        RecipeBook big(3, 3);
        big.refresh(inv);
        int index = -1;
        for (std::size_t i = 0; i < big.entries().size(); ++i) {
            if (big.entries()[i].result.item == itemNamed("crafting_table")) index = static_cast<int>(i);
        }
        CHECK(index >= 0);
        SimpleContainer grid(9);
        grid.item(8) = S("dirt", 2);  // what the grid held
        const int before = inv.countOf(itemNamed("oak_planks"));
        bool changed = false;
        CHECK(big.place(index, grid, inv, [&] { changed = true; }));
        CHECK(changed && inv.countOf(itemNamed("oak_planks")) == before - 4);
        int inGrid = 0;
        for (int i = 0; i < 9; ++i) inGrid += grid.item(i).item == itemNamed("oak_planks") ? grid.item(i).count : 0;
        CHECK(inGrid == 4 && inv.countOf(itemNamed("dirt")) == 2);  // (the dirt went back into the inventory)
        CHECK(big.craftableCount(index, inv) == 1);                 // (four planks: one more crafting table)
        CHECK(!big.place(-1, grid, inv, nullptr) && !big.place(9999, grid, inv, nullptr));
        inv.item(1) = ItemStack();  // no planks left: the crafting table leaves the list, and its button does nothing
        RecipeBook without(3, 3);
        without.refresh(inv);
        bool listed = false;
        for (const RecipeBook::Entry& e : without.entries()) listed = listed || e.result.item == itemNamed("crafting_table");
        CHECK(!listed && without.entries().size() < big.entries().size());
        CHECK(!big.place(index, grid, inv, nullptr));  // (the ingredients are gone, so the grid is left alone)
    }
}

// The filter at the top of the page (RecipeBookComponent's filterButton): a recipe the inventory knows but cannot make right now is listed
// greyed out, and the filter hides it.
void test_recipe_book_filter() {
    Inventory inv;
    inv.item(0) = S("blue_dye", 1);  // magenta dye takes a blue, a red and a pink one: known through the blue, not craftable
    RecipeBook book(2, 2);
    book.refresh(inv);
    CHECK(book.entries().size() == 1 && book.listed().size() == 1 && book.entries()[0].result.item == itemNamed("magenta_dye"));
    CHECK(book.craftableCount(0, inv) == 0);  // (the button is drawn uncraftable)
    book.setFilterCraftable(true, inv);
    CHECK(book.entries().empty() && book.pageCount() == 0 && book.listed().size() == 1);  // hidden, not forgotten
    book.setFilterCraftable(false, inv);
    CHECK(book.entries().size() == 1);

    // Twenty planks make ten sticks and five crafting tables; the magenta dye stays listed, greyed out.
    inv.item(1) = S("oak_planks", 20);
    book.refresh(inv);
    CHECK(book.entries().size() == 3 && book.listed().size() == 3);
    CHECK(book.entries()[0].result.item == itemNamed("stick") && book.craftableCount(0, inv) == 10);
    CHECK(book.entries()[1].result.item == itemNamed("crafting_table") && book.craftableCount(1, inv) == 5);
    CHECK(book.entries()[2].result.item == itemNamed("magenta_dye") && book.craftableCount(2, inv) == 0);
    book.setFilterCraftable(true, inv);
    CHECK(book.entries().size() == 2 && book.entries()[0].result.item != itemNamed("magenta_dye") &&
          book.entries()[1].result.item != itemNamed("magenta_dye"));
    CHECK(book.craftableCount(0, inv) == 10 && book.craftableCount(1, inv) == 5);
    // The filter is a choice of the player, kept while the book is shut and opened again.
    book.setOpen(false, inv);
    book.setOpen(true, inv);
    CHECK(book.open() && book.filterCraftable() && book.entries().size() == 2);
    book.toggleFilter(inv);
    CHECK(!book.filterCraftable() && book.entries().size() == 3);
    // Only what the inventory holds is listed: the blue dye used up, the magenta dye leaves the page.
    inv.item(0) = ItemStack();
    book.refresh(inv);
    CHECK(book.entries().size() == 2);
    for (const RecipeBook::Entry& e : book.entries()) CHECK(e.result.item != itemNamed("magenta_dye"));
}

// A recipe from the page, then a shift-click on the result: the crafted things go into the inventory and the grid is used up (the path the
// book is for: find it, click it, take everything the grid allows).
void test_recipe_book_craft_all() {
    Rig r;
    r.inventory.item(0) = S("oak_log", 3);
    RecipeBook book(2, 2);
    book.refresh(r.inventory);
    int index = -1;
    for (std::size_t i = 0; i < book.entries().size(); ++i) {
        if (book.entries()[i].result.item == itemNamed("oak_planks")) index = static_cast<int>(i);
    }
    CHECK(index >= 0);
    bool changed = false;
    CHECK(book.place(index, r.menu->craftSlots(), r.inventory, [&] { r.menu->slotsChanged(); changed = true; }));
    CHECK(changed && r.inventory.countOf(itemNamed("oak_log")) == 2);  // one log out of the inventory into the grid
    CHECK_SLOT(r, kRes, "oak_planksx4");
    r.click(kRes, 0, ClickType::QuickMove);
    CHECK_SLOT(r, kRes, "-");
    CHECK(r.inventory.countOf(itemNamed("oak_planks")) == 4);  // (nothing was dropped)
    CHECK(r.inventory.countOf(itemNamed("oak_log")) == 2);
    CHECK(r.dropped.empty());
    // A stack in the grid instead: the shift-click crafts all of it. (The page puts one set in; the player then moves the rest of the logs out of
    // the inventory onto the grid cell, which is what the "craft all" is for.)
    r.menu->craftSlots().setItem(0, r.inventory.removeItem(0, 2));
    CHECK_SLOT(r, kRes, "oak_planksx4");
    r.click(kRes, 0, ClickType::QuickMove);
    CHECK_SLOT(r, kRes, "-");
    CHECK(r.inventory.countOf(itemNamed("oak_planks")) == 12);  // 4 + 8, the whole stack of logs used up
    CHECK(r.dropped.empty());
    // The book now lists sticks and a crafting table (the planks are held), not the plank recipe any more (the logs are gone).
    book.refresh(r.inventory);
    bool planks = false, sticks = false, table = false;
    for (const RecipeBook::Entry& e : book.entries()) {
        planks = planks || e.result.item == itemNamed("oak_planks");
        sticks = sticks || e.result.item == itemNamed("stick");
        table = table || e.result.item == itemNamed("crafting_table");
    }
    CHECK(!planks && sticks && table);
}

// The anvil's rules (world/anvil.hpp): what AnvilMenu.createResult makes of the two slots and the name box, for how many levels, and the
// numbers the game puts on each way of using it.
void test_anvil() {
    // A repair rule of its own: the diamond pickaxe of the built-in item set is repaired by sticks (the real data's `repairs_*` tags are
    // read in test_item_registry_and_recipes_real).
    auto materials = std::make_shared<RepairMaterials>();
    materials->define(itemNamed("diamond_pickaxe"), {itemNamed("stick")});

    {  // two of the same thing: the durability both have left plus 12 % of the maximum, for two levels (AnvilMenu.createResult)
        ItemStack worn = S("diamond_pickaxe");
        worn.damage = 1561;  // nothing left
        ItemStack other = S("diamond_pickaxe");
        other.damage = 781;  // 780 left
        const AnvilResult r = createAnvilResult(worn, other, "Diamond Pickaxe", "Diamond Pickaxe", nullptr, materials.get());
        CHECK(r.cost == 2 && r.materialsUsed == 0 && !r.renamed);
        CHECK(r.result.damage == 1561 - (780 + 1561 * 12 / 100));  // 1561 - 967 = 594
        CHECK(r.result.workPenalty == 1);                          // (its next use costs one more level)
        // A repair that would not help costs nothing: two items with nothing wrong with them.
        CHECK(createAnvilResult(S("diamond_pickaxe"), S("diamond_pickaxe"), "Diamond Pickaxe", "Diamond Pickaxe", nullptr, materials.get()).empty());
        // Two different items and nothing else to do: nothing can be made of them.
        CHECK(createAnvilResult(S("diamond_pickaxe"), S("stone"), "Diamond Pickaxe", "Diamond Pickaxe", nullptr, materials.get()).empty());
        CHECK(createAnvilResult(ItemStack(), other, "", "", nullptr, materials.get()).empty());
    }
    {  // one material puts back a quarter of the maximum durability and costs a level (AnvilMenu's repairItemCountCost)
        ItemStack pick = S("diamond_pickaxe");
        pick.damage = 1561;
        const int perUnit = 1561 / 4;  // 390
        AnvilResult r = createAnvilResult(pick, S("stick", 3), "Diamond Pickaxe", "Diamond Pickaxe", nullptr, materials.get());
        CHECK(r.materialsUsed == 3 && r.cost == 3 && r.result.damage == std::max(0, 1561 - 3 * perUnit) && r.result.damage == 391);
        // A stack of five: the last two put back what is left, and no more are used than that takes.
        r = createAnvilResult(pick, S("stick", 5), "Diamond Pickaxe", "Diamond Pickaxe", nullptr, materials.get());
        CHECK(r.materialsUsed == 5 && r.cost == 5 && r.result.damage == 0);
        // A pickaxe that is not worn takes no material at all.
        CHECK(createAnvilResult(S("diamond_pickaxe"), S("stick", 3), "Diamond Pickaxe", "Diamond Pickaxe", nullptr, materials.get()).empty());
        // A material the item does not take does nothing.
        CHECK(createAnvilResult(pick, S("stone", 3), "Diamond Pickaxe", "Diamond Pickaxe", nullptr, materials.get()).empty());
        // Without the data (no repair materials read) a material still does nothing, and the same-item repair still works.
        CHECK(createAnvilResult(pick, S("stick", 3), "Diamond Pickaxe", "Diamond Pickaxe", nullptr, nullptr).empty());
    }
    {  // the name: one level, and a box emptied of a name takes the name away (AnvilMenu.setItemName)
        AnvilResult r = createAnvilResult(S("diamond_pickaxe"), ItemStack(), "Rock", "Diamond Pickaxe", nullptr, materials.get());
        CHECK(r.cost == 1 && r.renamed && plainText(r.result.customName) == "Rock");
        CHECK(createAnvilResult(S("diamond_pickaxe"), ItemStack(), "Diamond Pickaxe", "Diamond Pickaxe", nullptr, materials.get()).empty());
        CHECK(createAnvilResult(S("diamond_pickaxe"), ItemStack(), "   ", "Diamond Pickaxe", nullptr, materials.get()).empty());  // (nothing but spaces is no name)
        ItemStack named = S("diamond_pickaxe");
        named.customName = parseLegacyFormatting("Rock");
        r = createAnvilResult(named, ItemStack(), "", "Rock", nullptr, materials.get());
        CHECK(r.cost == 1 && r.renamed && r.result.customName.empty());  // the name is taken away
        r = createAnvilResult(named, ItemStack(), "Stone", "Rock", nullptr, materials.get());
        CHECK(r.cost == 1 && plainText(r.result.customName) == "Stone" && r.result.item == named.item);
    }
    {  // the enchantments of the second: each level costs its anvil_cost, and one that cannot stand beside the first is dropped
        auto registry = std::make_shared<EnchantmentRegistry>();
        const std::uint16_t pick = itemId(itemNamed("diamond_pickaxe"));
        const auto add = [&](const char* id, int maxLevel, int anvilCost, const char* exclusive) {
            EnchantmentDef def;
            def.id = std::string("minecraft:") + id;
            def.maxLevel = maxLevel;
            def.anvilCost = anvilCost;
            def.exclusiveSet = exclusive == nullptr ? std::string() : std::string(exclusive);
            def.supportedItems = {pick};
            registry->define(std::move(def));
        };
        add("efficiency", 5, 3, "");
        add("fortune", 3, 2, "exclusive_set/mining");
        add("silk_touch", 1, 8, "exclusive_set/mining");
        registry->defineTag("exclusive_set/mining", {"fortune", "silk_touch"});

        ItemStack tool = S("diamond_pickaxe");
        tool.damage = 100;
        applyEnchantment(tool, "minecraft:efficiency", 1);
        ItemStack sacrifice = S("diamond_pickaxe");
        sacrifice.damage = 100;
        applyEnchantment(sacrifice, "minecraft:efficiency", 1);
        // the same level again makes two: 2 levels for the repair and 3 a level of efficiency's anvil_cost
        AnvilResult r = createAnvilResult(tool, sacrifice, "Diamond Pickaxe", "Diamond Pickaxe", registry.get(), nullptr);
        CHECK(r.cost == 2 + 3 * 2 && enchantmentLevel(r.result, "minecraft:efficiency") == 2);
        // at the top level there is nothing left to raise, and no repair either: nothing can be made of the two
        ItemStack maxed = S("diamond_pickaxe");
        applyEnchantment(maxed, "minecraft:efficiency", 5);
        CHECK(createAnvilResult(maxed, sacrifice, "Diamond Pickaxe", "Diamond Pickaxe", registry.get(), nullptr).empty());
        // an enchantment that shares an exclusive set with one already on the item is dropped, and the try costs a level
        ItemStack knife = S("diamond_pickaxe");
        applyEnchantment(knife, "minecraft:fortune", 1);
        ItemStack touch = S("diamond_pickaxe");
        applyEnchantment(touch, "minecraft:silk_touch", 1);
        r = createAnvilResult(knife, touch, "Diamond Pickaxe", "Diamond Pickaxe", registry.get(), nullptr);
        CHECK(r.cost == 1 && enchantmentLevel(r.result, "minecraft:silk_touch") == 0 && enchantmentLevel(r.result, "minecraft:fortune") == 1);
        // 8 levels a level of silk touch on a tool that can take it
        r = createAnvilResult(S("diamond_pickaxe"), touch, "Diamond Pickaxe", "Diamond Pickaxe", registry.get(), nullptr);
        CHECK(r.cost == 8 && enchantmentLevel(r.result, "minecraft:silk_touch") == 1);
        // an enchantment the item cannot have is not put on it (Enchantment.canEnchant)
        ItemStack chest = S("iron_chestplate");
        r = createAnvilResult(chest, touch, "Iron Chestplate", "Iron Chestplate", registry.get(), nullptr);
        CHECK(r.empty());
    }
    {  // the prior work penalty: what each stack has been through is added, and the next use doubles it (repair_cost 1, 3, 7 ...)
        CHECK(increasedRepairCost(0) == 1 && increasedRepairCost(1) == 3 && increasedRepairCost(3) == 7 && increasedRepairCost(15) == 31);
        ItemStack worked = S("diamond_pickaxe");
        worked.damage = 800;
        worked.workPenalty = 7;
        AnvilResult r = createAnvilResult(worked, ItemStack(), "Rock", "Diamond Pickaxe", nullptr, materials.get());
        CHECK(r.cost == 1 + 7 && r.result.workPenalty == 15);
        ItemStack sacrifice = S("diamond_pickaxe");
        sacrifice.damage = 800;
        sacrifice.workPenalty = 3;
        r = createAnvilResult(worked, sacrifice, "Diamond Pickaxe", "Diamond Pickaxe", nullptr, materials.get());
        CHECK(r.cost == 2 + 7 + 3 && r.result.workPenalty == 15);
    }
    {  // what can be taken: never 40 levels or more unless the player builds freely (AnvilMenu.mayPickup and the "Too Expensive!" rule)
        CHECK(anvilTakeable(1, 1, false) && anvilTakeable(39, 39, false) && !anvilTakeable(39, 38, false));
        CHECK(!anvilTakeable(40, 100, false) && !anvilTakeable(64, 100, false) && anvilTakeable(40, 0, true));
        CHECK(!anvilTakeable(0, 100, false) && !anvilTakeable(0, 100, true));
    }
    {  // the window of an anvil of this world: the result the session puts in, taking it, a shift-click and closing
        Rig rig;
        RemoteMenu anvil(rig.menu->player(), RemoteMenuKind::Anvil, 0, 5, nullptr, true);
        CHECK(anvil.localAnvil() && anvil.containerSlots() == 3 && anvil.slotCount() == 39);
        int level = 10;
        anvil.experienceLevel = [&] { return level; };
        int taken = 0;
        anvil.onAnvilTaken = [&] { ++taken; };
        anvil.slot(0).set(S("diamond_pickaxe"));
        anvil.slot(1).set(S("stick", 3));
        anvil.setAnvilResult(S("diamond_pickaxe"), 7, 3);
        CHECK(anvil.data(0) == 7 && anvil.anvilMaterialsUsed() == 3 && anvil.slot(2).hasItem());
        CHECK(anvil.slot(2).mayPickup(anvil.player()));
        anvil.clicked(2, 0, ClickType::Pickup);  // taken: the session hears it, and the cursor holds the result
        CHECK(taken == 1 && anvil.carried().item == itemNamed("diamond_pickaxe") && !anvil.slot(2).hasItem());
        // a shift-clicked result goes into the inventory and is heard too (ItemCombinerMenu.quickMoveStack)
        anvil.setCarried(ItemStack());
        anvil.setAnvilResult(S("diamond_pickaxe"), 3, 1);
        anvil.clicked(2, 0, ClickType::QuickMove);
        CHECK(taken == 2 && rig.inventory.countOf(itemNamed("diamond_pickaxe")) == 1 && !anvil.slot(2).hasItem());
        // a shift-click from the inventory fills the two input slots (ItemCombinerMenu.quickMoveStack)
        anvil.slot(0).set(ItemStack());
        anvil.slot(1).set(ItemStack());
        anvil.slot(30).set(S("cobblestone", 5));  // (the anvil's slot 30 is the inventory's own first hotbar slot)
        anvil.clicked(30, 0, ClickType::QuickMove);
        CHECK(anvil.slot(0).hasItem() && anvil.slot(0).getItem().count == 5 && rig.inventory.item(0).isEmpty());
        // 40 levels cannot be taken however many the player has
        level = 100;
        anvil.setAnvilResult(S("diamond_pickaxe"), 40, 0);
        CHECK(!anvil.slot(2).mayPickup(anvil.player()));
        anvil.clicked(2, 0, ClickType::Pickup);
        CHECK(taken == 2 && anvil.slot(2).hasItem() && anvil.carried().isEmpty());
        // closing puts the two inputs back in the inventory and throws the result away
        anvil.setAnvilResult(S("stone"), 1, 0);
        anvil.removed();
        CHECK(!anvil.slot(0).hasItem() && !anvil.slot(1).hasItem() && !anvil.slot(2).hasItem() && anvil.data(0) == 0);
        CHECK(rig.dropped.empty());
    }
}
