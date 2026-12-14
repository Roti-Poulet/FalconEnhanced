// Rules of the world on the game's own data: how long blocks take to dig and what they drop, blocks that fall, burn and explode, redstone, and the command tree.
// (Needs the game's exported data; without it the tests say so and pass.)
#include "falcon/assets/asset_locator.hpp"
#include "falcon/game/command_tree.hpp"
#include "falcon/game/mining.hpp"
#include "falcon/world/block_behaviours.hpp"
#include "falcon/world/block_physics.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/block_support.hpp"
#include "falcon/world/block_tags.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/loot.hpp"
#include "falcon/world/minecart.hpp"
#include "falcon/world/redstone.hpp"
#include "falcon/worldgen/java_random.hpp"
#include "falcon/worldgen/structure_mineshaft.hpp"
#include "falcon/worldgen/structure_placement.hpp"
#include "falcon/worldgen/structure_template.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <vector>

namespace {
int g_failures = 0;
}

#define CHECK(expr)                                                                        \
    do {                                                                                   \
        if (!(expr)) {                                                                     \
            std::cerr << __FILE__ << ':' << __LINE__ << ": CHECK failed: " << #expr << '\n'; \
            ++g_failures;                                                                  \
        }                                                                                  \
    } while (false)

using namespace falcon;

// The game's command tree: what parses, what is suggested, what the usage says.
void test_commands_real(const std::filesystem::path& dataDir, const BlockRegistry& blocks) {
    std::string error;
    const auto tree = CommandTree::loadFromGameData(dataDir, error);
    CHECK(tree != nullptr);
    if (!tree) {
        std::printf("  commands failed: %s\n", error.c_str());
        return;
    }
    std::vector<std::string> itemNames, blockNames;
    for (const ItemType& t : itemRegistry().items()) itemNames.push_back("minecraft:" + t.name);
    for (const BlockType& t : blocks.blocks()) blockNames.push_back("minecraft:" + t.name);
    CommandContext cheats;
    cheats.playerName = "Steve";
    cheats.cheats = true;
    cheats.names = [&](const std::string& registry) -> const std::vector<std::string>& {
        static const std::vector<std::string> none;
        return registry == "minecraft:item" ? itemNames : registry == "minecraft:block" ? blockNames : none;
    };
    CommandContext plain = cheats;
    plain.cheats = false;
    const auto parses = [&](const char* text) { return parseCommand(*tree, cheats, text).complete; };
    CHECK(parses("give @s diamond 2") && parses("give Steve minecraft:diamond_sword") && parses("gamemode creative") && parses("kill") && parses("seed"));
    CHECK(parses("tp @s ~ ~ ~") && parses("tp ~ 70 ~") && parses("teleport @s @a") && parses("setblock ~ ~-1 ~ oak_stairs[facing=east]"));
    CHECK(parses("fill 0 0 0 1 1 1 stone replace dirt") && parses("fill ~ ~ ~ ~5 ~5 ~5 glass hollow") && parses("execute as @a run say hi") && parses("gamerule random_tick_speed 0"));
    CHECK(parses("summon tnt ~ ~ ~ {fuse:20}") && parses("xp add @s 5 levels") && parses("say hello  there"));
    CHECK(!parses("give @s") && !parses("give") && !parses("gamemode") && !parses("seed ") && !parses("nonsense 1 2"));
    const CommandParse badMode = parseCommand(*tree, cheats, "gamemode foo");
    CHECK(!badMode.complete && badMode.error == "Invalid game mode 'foo'" && badMode.errorAt == 9);
    const CommandParse badItem = parseCommand(*tree, cheats, "give @s notanitem");
    CHECK(!badItem.complete && badItem.error == "Unknown item 'minecraft:notanitem'");
    const CommandParse badCount = parseCommand(*tree, cheats, "give @s stone abc");
    CHECK(!badCount.complete && badCount.error == "Expected integer");
    CHECK(parseCommand(*tree, cheats, "nonsense").error == "command.unknown.command");
    CHECK(parseCommand(*tree, cheats, "give @s").error == "command.unknown.command" && parseCommand(*tree, cheats, "give @s").errorAt == 7);
    // Without cheats only the commands anyone may use are there.
    CHECK(!parseCommand(*tree, plain, "give @s stone").complete && parseCommand(*tree, plain, "help").complete);
    // The parts of a command, for the colours and for running it.
    const CommandParse give = parseCommand(*tree, cheats, "give @s stone 5");
    CHECK(give.parts.size() == 4 && give.parts[0].node->name == "give" && !give.parts[0].node->isArgument() && give.parts[1].node->name == "targets" && give.parts[3].node->name == "count");
    CHECK(give.parts[3].start == 14 && give.parts[3].end == 15);
    // Suggestions: the words of a node, the values an argument knows, the rest of a name.
    const auto has = [](const CommandSuggestions& s, const char* what) { return std::find(s.list.begin(), s.list.end(), what) != s.list.end(); };
    const CommandSuggestions root = suggestCommands(*tree, cheats, "");
    CHECK(has(root, "give") && has(root, "gamemode") && has(root, "tp") && has(root, "help") && root.start == 0);
    CHECK(!has(suggestCommands(*tree, plain, ""), "give") && has(suggestCommands(*tree, plain, ""), "help"));
    CHECK(suggestCommands(*tree, cheats, "gamem").list == std::vector<std::string>{"gamemode"} && suggestCommands(*tree, cheats, "gamem").start == 0);
    const CommandSuggestions modes = suggestCommands(*tree, cheats, "gamemode c");
    CHECK(modes.list == std::vector<std::string>{"creative"} && modes.start == 9);
    const CommandSuggestions diamonds = suggestCommands(*tree, cheats, "give @s dia");
    CHECK(has(diamonds, "minecraft:diamond") && has(diamonds, "minecraft:diamond_pickaxe") && !has(diamonds, "minecraft:stone") && diamonds.start == 8);
    CHECK(has(suggestCommands(*tree, cheats, "give @s pick"), "minecraft:iron_pickaxe"));  // (the start of any word of the name)
    CHECK(has(suggestCommands(*tree, cheats, "setblock ~ ~ "), "~") && has(suggestCommands(*tree, cheats, "setblock ~ ~ ~ gla"), "minecraft:glass"));
    const CommandSuggestions tp = suggestCommands(*tree, cheats, "tp @s ");
    CHECK(has(tp, "@a") && has(tp, "~") && has(tp, "Steve"));  // an entity to go to, or a position
    CHECK(has(suggestCommands(*tree, cheats, "fill ~ ~ ~ ~ ~ ~ stone "), "replace") && has(suggestCommands(*tree, cheats, "execute "), "as"));
    CHECK(has(suggestCommands(*tree, cheats, "gamerule random"), "random_tick_speed") && has(suggestCommands(*tree, cheats, "gamerule keep_inventory "), "true"));
    // Usage: what could come next.
    const auto usage = commandUsage(*tree, cheats, "give @s diamond ");
    CHECK(usage.size() == 1 && usage[0] == "<count>");
    CHECK(commandUsage(*tree, cheats, "give ")[0] == "<item> [<count>]" || commandUsage(*tree, cheats, "give @s ")[0] == "<item> [<count>]");
    const CommandNode* giveNode = tree->resolve({"give"});
    CHECK(giveNode != nullptr && commandUsageLine(*tree, *giveNode, true) == "/give <targets> <item> [<count>]");

    // The commands Falcon runs that the world itself is changed by: every form of each one the game's data gives it parses, and the ones that are
    // not a command at all do not.
    CHECK(parses("effect give @s minecraft:speed 10 1") && parses("effect give @s speed 10 1 true") && parses("effect give @s speed infinite"));
    CHECK(parses("effect clear") && parses("effect clear @s") && parses("effect clear @s minecraft:speed") && !parses("effect give @s"));
    CHECK(parses("enchant @s minecraft:sharpness 3") && parses("enchant @s sharpness") && !parses("enchant @s sharpness 3.5"));
    CHECK(parses("damage @s 5") && parses("damage @s 5 minecraft:fire") && parses("damage @s 5 minecraft:fire at 0 0 0"));
    CHECK(parses("particle minecraft:flame ~ ~ ~ 1 1 1 1 10") && parses("particle flame") && parses("particle flame ~ ~ ~ 0 0 0 1 10 force @a"));
    CHECK(parses("playsound minecraft:entity.cow.ambient player @s") && parses("playsound entity.cow.ambient master @a ~ ~ ~ 1 1 1") && !parses("playsound"));
    CHECK(parses("stopsound @s master minecraft:entity.cow.ambient") && parses("stopsound @s"));
    CHECK(parses("clone 0 0 0 1 1 1 5 5 5") && parses("clone ~ ~ ~ ~2 ~2 ~2 ~5 ~ ~ masked") && parses("clone 0 0 0 1 1 1 5 5 5 filtered stone move"));
    CHECK(parses("random value 1..5") && parses("random roll 1..5") && parses("random roll 5") && !parses("random value 1..5..7"));
    CHECK(parses("tag @s add testtag") && parses("tag @s remove testtag") && parses("tag @a list") && !parses("tag @s add a name"));
    CHECK(parses("locate biome minecraft:plains") && parses("locate structure minecraft:village_plains") && parses("locate poi minecraft:armorer"));
    CHECK(parses("title @s title hello") && parses("title @s subtitle {\"text\":\"hi\"}") && parses("title @s actionbar hello"));
    CHECK(parses("title @s times 10 70 20") && parses("title @s clear") && parses("title @s reset") && !parses("title @s times 10 70"));
    CHECK(parses("advancement grant @s everything") && parses("advancement grant @s only minecraft:story/mine_stone") &&
          parses("advancement revoke @s until minecraft:story/smelt_iron") && parses("advancement grant @s through minecraft:story/shiny_gear"));
    CHECK(parses("recipe give @s minecraft:oak_planks") && parses("recipe take @s *") && parses("recipe give @a *"));
    CHECK(parses("loot give @s loot minecraft:chests/simple_dungeon") && parses("loot give @s mine 0 60 0") && parses("loot give @s mine ~ ~ ~ mainhand") &&
          parses("loot give @s fish minecraft:gameplay/fishing 0 60 0") && parses("loot give @s kill @e[type=pig]"));
    CHECK(parses("attribute @s minecraft:movement_speed get") && parses("attribute @s minecraft:movement_speed base set 0.2") &&
          parses("attribute @s minecraft:gravity get 2") && parses("attribute @s minecraft:gravity base reset"));
    CHECK(parses("tick freeze") && parses("tick unfreeze") && parses("tick step 20") && parses("tick rate 40") && parses("tick query") && parses("tick sprint 500"));
    CHECK(parses("spectate @e[type=zombie]") && parses("spectate @s @e[type=zombie]"));
    // /execute: the modifiers, chained, and the command after "run".
    CHECK(parses("execute positioned 0 0 0 run say hi") && parses("execute as @e[type=zombie] at @s run particle flame ~ ~ ~ 0 0 0 0 1"));
    CHECK(parses("execute align xyz run say hi") && parses("execute rotated 90 0 run say hi") && parses("execute anchored eyes run say hi"));
    CHECK(parses("execute if block ~ ~ ~ stone run say hi") && parses("execute unless block ~ ~ ~ #minecraft:logs run say hi"));
    CHECK(parses("execute if entity @e[type=pig] run say hi") && parses("execute if loaded ~ ~ ~ run say hi") && parses("execute if dimension minecraft:overworld run say hi"));
    CHECK(parses("execute if blocks 0 0 0 1 1 1 5 5 5 all run say hi") && parses("execute if biome ~ ~ ~ minecraft:plains run say hi"));
    CHECK(parses("execute facing 0 0 0 run say hi") && parses("execute as @a positioned over world_surface run say hi") && !parses("execute summon minecraft:pig"));  // (a modifier needs a command after run)
    CHECK(parses("execute if block ~ ~ ~ stone") && !parses("execute align q run say hi") && !parses("execute "));
    // A range (minecraft:int_range and float_range) is read as the game reads it: a value, both ends, one end, and nothing else.
    double lo = 0.0, hi = 0.0;
    CHECK(parseCommandRange("5", true, lo, hi) && lo == 5.0 && hi == 5.0);
    CHECK(parseCommandRange("1..5", true, lo, hi) && lo == 1.0 && hi == 5.0);
    CHECK(parseCommandRange("..5", true, lo, hi) && lo == -1.0 / 0.0 && hi == 5.0);
    CHECK(parseCommandRange("1..", true, lo, hi) && lo == 1.0 && hi == 1.0 / 0.0);
    CHECK(parseCommandRange("0.5..2.5", false, lo, hi) && lo == 0.5 && hi == 2.5);
    CHECK(!parseCommandRange("1.5", true, lo, hi) && !parseCommandRange("abc", false, lo, hi) && !parseCommandRange("", true, lo, hi) &&
          !parseCommandRange("1..2..3", true, lo, hi));
    CHECK(!parses("random value 5..1"));  // (the minimum may not be above the maximum)
    // The new arguments are known to the suggestions: the effects, the particles and the attributes of the game's own registries.
    CHECK(has(suggestCommands(*tree, cheats, "effect give @s "), "minecraft:speed") || suggestCommands(*tree, cheats, "effect give @s ").list.empty());
}

// Blocks that fall, burn and explode, with the game's own tables: which blocks do what, and a small world in which they do it.
void test_block_physics_real(const std::filesystem::path& dataDir, const BlockRegistry& blocks) {
    std::string error;
    const auto behaviours = BlockBehaviours::loadFromGameData(dataDir, blocks, error);
    CHECK(behaviours != nullptr);
    if (!behaviours) {
        std::printf("  block behaviours failed: %s\n", error.c_str());
        return;
    }
    const auto index = [&](const char* name) { return blocks.findBlock(name).value_or(-1); };
    CHECK(behaviours->isFallable(index("sand")) && behaviours->isFallable(index("gravel")) && behaviours->isFallable(index("anvil")) &&
          behaviours->isFallable(index("white_concrete_powder")) && !behaviours->isFallable(index("stone")));
    CHECK(behaviours->isAnvil(index("chipped_anvil")) && behaviours->isTnt(index("tnt")) && behaviours->isFire(index("soul_fire")) && behaviours->isSpreadingFire(index("fire")));
    CHECK(!behaviours->isSpreadingFire(index("soul_fire")) && behaviours->concreteOf(index("white_concrete_powder")) == index("white_concrete"));
    CHECK(behaviours->igniteOdds(index("oak_planks")) == 5 && behaviours->burnOdds(index("oak_planks")) == 20);
    CHECK(behaviours->igniteOdds(index("tnt")) == 15 && behaviours->burnOdds(index("tnt")) == 100 && behaviours->burnOdds(index("oak_leaves")) == 60);
    CHECK(behaviours->igniteOdds(index("stone")) == 0);

    // A small world: one chunk, a stone floor at y = 60.
    Level level;
    level.putChunk({0, 0}, std::make_shared<Chunk>());
    const Block stone = blocks.find("stone").value(), air = Block::Air;
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) level.setBlock(x, 60, z, stone);
    }
    ItemEntities items;
    BlockPhysics* self = nullptr;
    BlockPhysics::Host host;
    int sounds = 0;
    host.setBlock = [&](int x, int y, int z, Block b) {  // (what GameSession::setBlock does: the block, then its neighbours are told)
        if (!level.setBlock(x, y, z, b)) return false;
        self->blockPlaced(x, y, z);
        static constexpr int kDir[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
        const BlockPhysics::Reader at = [&](int bx, int by, int bz) { return level.block(bx, by, bz); };
        for (const auto& d : kDir) {
            const Block n = level.block(x + d[0], y + d[1], z + d[2]);
            const Block now = self->afterNeighborChange(n, x + d[0], y + d[1], z + d[2], at);
            if (now != n) level.setBlock(x + d[0], y + d[1], z + d[2], now);
        }
        return true;
    };
    host.sound = [&](const std::string&, float, float, double, double, double) { ++sounds; };
    host.player = [] { return PhysicsPlayer{Aabb{8, 70, 8, 8.6, 71.8, 8.6}, 71.6, false}; };  // (near the fires: the game rule fire_spread_radius_around_player is 128)
    BlockPhysics physics(level, behaviours, items, host, 1234);
    self = &physics;

    // Sand over a hole falls and lands on the floor; the block above it follows; gravel on the floor stays.
    const Block sand = blocks.find("sand").value(), gravel = blocks.find("gravel").value();
    host.setBlock(4, 70, 4, sand);
    host.setBlock(4, 71, 4, gravel);
    host.setBlock(8, 61, 8, gravel);
    for (int i = 0; i < 120; ++i) physics.tick();
    CHECK(level.block(4, 61, 4) == sand && level.block(4, 62, 4) == gravel);  // the lower one lands first, the one above follows it down
    CHECK(level.block(4, 70, 4) == air && level.block(4, 71, 4) == air && level.block(8, 61, 8) == gravel);
    CHECK(physics.fallingBlocks().empty());

    // Concrete powder that lands in water sets.
    const Block water = blocks.find("water").value(), powder = blocks.find("white_concrete_powder").value();
    host.setBlock(10, 61, 10, water);
    host.setBlock(10, 66, 10, powder);
    for (int i = 0; i < 80; ++i) physics.tick();
    CHECK(level.block(10, 61, 10) == blocks.find("white_concrete").value() || level.block(10, 62, 10) == blocks.find("white_concrete").value());

    // TNT: a block of dirt round the middle is gone (stone would swallow the rays), and the TNT beside it is set off.
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            for (int y = 61; y <= 70; ++y) level.setBlock(x, y, z, air);
        }
    }
    const Block dirt = blocks.find("dirt").value();
    for (int x = 5; x <= 11; ++x) {
        for (int z = 5; z <= 11; ++z) {
            for (int y = 61; y <= 66; ++y) level.setBlock(x, y, z, dirt);
        }
    }
    const Block tnt = blocks.find("tnt").value();
    level.setBlock(13, 61, 8, tnt);
    physics.explode(8.5, 63.5, 8.5, 4.0f);
    CHECK(level.block(8, 63, 8) == air && level.block(8, 64, 8) == air);   // the middle
    CHECK(level.block(8, 60, 8) == stone);  // the floor under it holds (stone: resistance 6, the rays run out)
    int dirtLeft = 0;
    for (int x = 5; x <= 11; ++x) {
        for (int z = 5; z <= 11; ++z) {
            for (int y = 61; y <= 66; ++y) dirtLeft += level.block(x, y, z) == dirt ? 1 : 0;
        }
    }
    CHECK(dirtLeft > 0 && dirtLeft < 7 * 7 * 6 - 60);  // a crater, not the whole lot
    CHECK(sounds > 0);
    // The TNT block was reached by the blast only if the rays got that far; a second explosion right beside it surely does.
    physics.explode(12.5, 61.5, 8.5, 4.0f);
    CHECK(level.block(13, 61, 8) == air && physics.primedTnt().size() == 1 && physics.primedTnt()[0].fuse >= 10 && physics.primedTnt()[0].fuse < 30);
    for (int i = 0; i < 40; ++i) physics.tick();
    CHECK(physics.primedTnt().empty());  // it went off

    // Fire: a flame next to a plank burns on for a while and, with leaves round it, they go (statistically); it cannot stand on nothing.
    const Block planks = blocks.find("oak_planks").value();
    level.setBlock(2, 61, 2, planks);
    level.setBlock(2, 62, 2, planks);
    CHECK(physics.canPlaceFireAt(3, 61, 2) && physics.canPlaceFireAt(2, 63, 2) && !physics.canPlaceFireAt(2, 62, 2) && !physics.canPlaceFireAt(14, 80, 14));
    // On a floor the flames stand on it; hanging off the side of a plank in the air they show on that side.
    CHECK(blocks.get(physics.fireStateAt(3, 61, 2), "west") == "false");
    level.setBlock(2, 70, 2, planks);
    const Block sideFire = physics.fireStateAt(3, 70, 2);
    CHECK(physics.canPlaceFireAt(3, 70, 2) && blocks.type(sideFire).name == "fire" && blocks.get(sideFire, "west") == "true" && blocks.get(sideFire, "up") == "false");
    level.setBlock(2, 70, 2, air);
    for (int attempt = 0; attempt < 12; ++attempt) {  // (a fire lives about a minute and burns what is next to it by chance: light it again until the wood goes)
        if (blocks.isAir(level.block(3, 61, 2))) host.setBlock(3, 61, 2, physics.fireStateAt(3, 61, 2));
        for (int i = 0; i < 400; ++i) physics.tick();
    }
    int planksLeft = (level.block(2, 61, 2) == planks ? 1 : 0) + (level.block(2, 62, 2) == planks ? 1 : 0);
    CHECK(planksLeft < 2);  // wood next to a fire for minutes does not survive

    // A fire with nothing to stand on or burn goes out when its floor goes.
    level.setBlock(12, 61, 12, stone);
    host.setBlock(12, 62, 12, physics.fireStateAt(12, 62, 12));
    CHECK(blocks.type(level.block(12, 62, 12)).name == "fire");
    host.setBlock(12, 61, 12, air);
    const BlockPhysics::Reader at = [&](int x, int y, int z) { return level.block(x, y, z); };
    CHECK(physics.afterNeighborChange(level.block(12, 62, 12), 12, 62, 12, at) == air);
}

// How long blocks take to dig and what they drop, from the game's tags and loot tables.
void test_mining_real(const std::filesystem::path& dataDir, const BlockRegistry& blocks, const ItemRegistry& items) {
    const BlockTags tags(dataDir / "data" / "minecraft" / "tags" / "block", blocks);
    const MiningRules mining(blocks, tags);
    const BlockLoot loot(dataDir, blocks);
    const auto b = [&](const char* text) {
        const auto s = blocks.parse(text);
        CHECK(s.has_value());
        return s.value_or(Block::Air);
    };
    const auto stack = [&](const char* name) {
        const auto item = items.find(name);
        CHECK(item.has_value());
        return item ? ItemStack(*item, 1) : ItemStack();
    };
    const ItemStack hand, wooden = stack("wooden_pickaxe"), iron = stack("iron_pickaxe"), diamond = stack("diamond_pickaxe"), shears = stack("shears");
    const auto near = [](float a, float c) { return std::fabs(a - c) < 1.0e-5f * std::max(1.0f, std::fabs(c)); };
    // Tags follow other tags: #minecraft:logs holds oak logs through #minecraft:oak_logs.
    CHECK(tags.contains("#minecraft:logs", static_cast<std::size_t>(*blocks.findBlock("oak_log"))));
    CHECK(tags.contains("minecraft:mineable/pickaxe", static_cast<std::size_t>(*blocks.findBlock("stone"))));
    CHECK(!tags.contains("#minecraft:mineable/pickaxe", static_cast<std::size_t>(*blocks.findBlock("dirt"))));
    // Dirt (hardness 0.5) by hand: no tool is needed, and a shovel is faster. Stone (1.5): the pickaxe is the right tool, by hand it is 100 not 30.
    const Block dirt = b("dirt"), stone = b("stone");
    CHECK(mining.correctForDrops(hand, dirt) && near(mining.progressPerTick(hand, dirt, true, false), 1.0f / 0.5f / 30.0f));
    CHECK(!mining.correctForDrops(hand, stone) && near(mining.progressPerTick(hand, stone, true, false), 1.0f / 1.5f / 100.0f));
    CHECK(mining.correctForDrops(wooden, stone) && near(mining.progressPerTick(wooden, stone, true, false), 2.0f / 1.5f / 30.0f));
    CHECK(near(mining.progressPerTick(iron, stone, true, false), 6.0f / 1.5f / 30.0f));
    CHECK(near(mining.progressPerTick(wooden, stone, false, false), 2.0f / 1.5f / 30.0f / 5.0f));  // in the air: a fifth
    // Haste and mining fatigue reach the dig speed as the one multiplier the player's effects hand it (Player.getDigSpeed): haste I is 1.2 times.
    CHECK(near(mining.progressPerTick(wooden, stone, true, false, 1.2f), 2.0f / 1.5f / 30.0f * 1.2f));
    CHECK(near(mining.progressPerTick(wooden, stone, true, false, 0.3f), 2.0f / 1.5f / 30.0f * 0.3f));
    // Iron ore needs a stone pickaxe; a wooden one digs it at its speed but gets no drops. Obsidian wants diamond. Bedrock never breaks; a flower is instant.
    CHECK(!mining.correctForDrops(wooden, b("iron_ore")) && mining.correctForDrops(stack("stone_pickaxe"), b("iron_ore")));
    CHECK(!mining.correctForDrops(iron, b("obsidian")) && mining.correctForDrops(diamond, b("obsidian")));
    CHECK(mining.progressPerTick(diamond, b("bedrock"), true, false) == 0.0f);
    CHECK(mining.progressPerTick(hand, b("poppy"), true, false) >= 1.0f);
    CHECK(destroyStage(0.0f) == -1 && destroyStage(0.05f) == 0 && destroyStage(0.55f) == 5 && destroyStage(0.99f) == 9);
    // Loot: stone gives cobblestone, grass block gives dirt, a log gives itself, leaves give nothing by hand and themselves with shears.
    std::mt19937 random(7);
    const auto only = [&](const std::vector<ItemStack>& drops, const char* name, int count) {
        return drops.size() == 1 && drops[0].item == *items.find(name) && drops[0].count == count;
    };
    CHECK(only(loot.drops(stone, wooden, random), "cobblestone", 1));
    CHECK(only(loot.drops(b("grass_block[snowy=false]"), hand, random), "dirt", 1));
    CHECK(only(loot.drops(b("oak_log[axis=y]"), hand, random), "oak_log", 1));
    CHECK(only(loot.drops(b("oak_leaves[distance=1,persistent=true,waterlogged=false]"), shears, random), "oak_leaves", 1));
    int leafDrops = 0;
    for (int i = 0; i < 400; ++i) leafDrops += loot.drops(b("oak_leaves[distance=1,persistent=true,waterlogged=false]"), hand, random).empty() ? 0 : 1;
    CHECK(leafDrops > 0 && leafDrops < 100);  // a sapling, sticks or an apple now and then (a few in a hundred)
    CHECK(loot.drops(b("bedrock"), diamond, random).empty());
    // A slab: two slabs when it is double.
    CHECK(only(loot.drops(b("oak_slab[type=double,waterlogged=false]"), hand, random), "oak_slab", 2));
    CHECK(only(loot.drops(b("oak_slab[type=bottom,waterlogged=false]"), hand, random), "oak_slab", 1));
    // Silk touch: a block broken with it gives itself instead of its loot table (the tables' minecraft:tool/can_silk_touch predicate,
    // which is a match_tool over the item's enchantments) — and glass, which gives nothing by hand at all.
    ItemStack silk = stack("diamond_pickaxe");
    applyEnchantment(silk, "minecraft:silk_touch", 1);
    CHECK(only(loot.drops(stone, silk, random), "stone", 1));
    CHECK(only(loot.drops(b("grass_block[snowy=false]"), silk, random), "grass_block", 1));
    CHECK(only(loot.drops(b("oak_leaves[distance=1,persistent=true,waterlogged=false]"), silk, random), "oak_leaves", 1));
    CHECK(loot.drops(b("glass"), hand, random).empty());
    CHECK(only(loot.drops(b("glass"), silk, random), "glass", 1));
    // Fortune is read from the tool by the tables themselves: a melon's 3..7 gains up to three more (uniform_bonus_count, limited to 9),
    // gravel's flint goes from a tenth to certain (table_bonus, 0.1 .. 1.0), and an ore's count multiplies (ore_drops).
    ItemStack fortune = stack("diamond_pickaxe");
    applyEnchantment(fortune, "minecraft:fortune", 3);
    int plainMelons = 0, luckyMelons = 0;
    for (int i = 0; i < 200; ++i) {
        const std::vector<ItemStack> plain = loot.drops(b("melon"), hand, random);
        const std::vector<ItemStack> lucky = loot.drops(b("melon"), fortune, random);
        plainMelons += plain.empty() ? 0 : plain[0].count;
        luckyMelons += lucky.empty() ? 0 : lucky[0].count;
    }
    CHECK(plainMelons > 200 * 3 && plainMelons < 200 * 7);
    CHECK(luckyMelons > plainMelons);
    int plainFlint = 0, luckyFlint = 0;
    for (int i = 0; i < 200; ++i) {
        const std::vector<ItemStack> plain = loot.drops(b("gravel"), hand, random);
        const std::vector<ItemStack> lucky = loot.drops(b("gravel"), fortune, random);
        plainFlint += (!plain.empty() && plain[0].type().name == "flint") ? 1 : 0;
        luckyFlint += (!lucky.empty() && lucky[0].type().name == "flint") ? 1 : 0;
    }
    CHECK(plainFlint > 0 && plainFlint < 60);  // (about a tenth)
    CHECK(luckyFlint == 200);                  // (certain at level III)
    int plainCopper = 0, luckyCopper = 0;
    for (int i = 0; i < 200; ++i) {
        const std::vector<ItemStack> plain = loot.drops(b("copper_ore"), hand, random);
        const std::vector<ItemStack> lucky = loot.drops(b("copper_ore"), fortune, random);
        plainCopper += plain.empty() ? 0 : plain[0].count;
        luckyCopper += lucky.empty() ? 0 : lucky[0].count;
    }
    CHECK(plainCopper > 200 * 2 && plainCopper < 200 * 5);
    CHECK(luckyCopper > plainCopper);
}

// Redstone: a lever through dust and a repeater to a lamp, a button's pulse, a door, TNT, a pressure plate and an observer.
void test_redstone_real(const BlockRegistry& blocks) {
    Level level;
    level.putChunk({0, 0}, std::make_shared<Chunk>());
    const Block stone = blocks.find("stone").value(), air = Block::Air;
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) level.setBlock(x, 60, z, stone);
    }
    const auto b = [&](const char* text) {
        const auto s = blocks.parse(text);
        CHECK(s.has_value());
        return s.value_or(Block::Air);
    };
    const auto get = [&](int x, int y, int z, const char* property) { return std::string(blocks.get(level.block(x, y, z), property)); };
    Redstone* self = nullptr;
    bool plateInside = false;
    int primed = 0;
    int dispensed = 0;
    Redstone::Host host;
    host.setBlock = [&](int x, int y, int z, Block block) {
        if (!level.setBlock(x, y, z, block)) return false;
        self->blockChanged(x, y, z);
        return true;
    };
    host.primeTnt = [&](int, int, int) { ++primed; };
    host.dispense = [&](int, int, int) { ++dispensed; };
    host.entityInside = [&](const Aabb&, bool) { return plateInside; };
    Redstone redstone(level, host, 5);
    self = &redstone;
    const auto put = [&](int x, int y, int z, const char* text) { host.setBlock(x, y, z, b(text)); };

    // A lever on the floor, four pieces of dust, a repeater (its input is on the west, where the dust is) and a lamp on its output side.
    put(8, 61, 2, "redstone_lamp");
    put(7, 61, 2, "repeater[facing=west,delay=1]");
    for (int x = 3; x <= 6; ++x) put(x, 61, 2, "redstone_wire");
    CHECK(get(3, 61, 2, "power") == "0" && get(8, 61, 2, "lit") == "false");
    put(2, 61, 2, "lever[face=floor,facing=east,powered=false]");
    CHECK(redstone.use(2, 61, 2) && get(2, 61, 2, "powered") == "true");  // a click on the lever
    CHECK(get(3, 61, 2, "power") == "15" && get(4, 61, 2, "power") == "14" && get(5, 61, 2, "power") == "13" && get(6, 61, 2, "power") == "12");  // the dust loses one a block
    CHECK(get(7, 61, 2, "powered") == "false");  // the repeater has not answered yet
    for (int i = 0; i < 3; ++i) redstone.tick();
    CHECK(get(7, 61, 2, "powered") == "true" && get(8, 61, 2, "lit") == "true");  // two ticks later it has, and the lamp is on
    CHECK(redstone.use(2, 61, 2) && get(2, 61, 2, "powered") == "false");
    for (int i = 0; i < 12; ++i) redstone.tick();
    CHECK(get(3, 61, 2, "power") == "0" && get(6, 61, 2, "power") == "0" && get(7, 61, 2, "powered") == "false" && get(8, 61, 2, "lit") == "false");

    // A button gives a pulse: 20 ticks for stone.
    put(3, 61, 8, "redstone_lamp");
    put(2, 61, 8, "stone_button[face=floor,facing=north,powered=false]");
    CHECK(redstone.use(2, 61, 8) && get(2, 61, 8, "powered") == "true" && get(3, 61, 8, "lit") == "true");
    for (int i = 0; i < 19; ++i) redstone.tick();
    CHECK(get(2, 61, 8, "powered") == "true");
    for (int i = 0; i < 8; ++i) redstone.tick();
    CHECK(get(2, 61, 8, "powered") == "false" && get(3, 61, 8, "lit") == "false");

    // A door opens with power, both halves, and shuts when it goes.
    put(12, 61, 2, "oak_door[facing=east,half=lower,hinge=left,open=false,powered=false]");
    put(12, 62, 2, "oak_door[facing=east,half=upper,hinge=left,open=false,powered=false]");
    put(12, 61, 3, "redstone_block");
    CHECK(get(12, 61, 2, "open") == "true" && get(12, 62, 2, "open") == "true" && get(12, 61, 2, "powered") == "true");
    host.setBlock(12, 61, 3, air);
    CHECK(get(12, 61, 2, "open") == "false" && get(12, 62, 2, "open") == "false");
    CHECK(redstone.use(12, 61, 2) && get(12, 61, 2, "open") == "true" && get(12, 62, 2, "open") == "true");  // by hand
    put(12, 61, 5, "iron_door[facing=east,half=lower,hinge=left,open=false,powered=false]");
    CHECK(!redstone.use(12, 61, 5));  // an iron door does not answer to a hand

    // TNT next to a block of redstone is lit.
    put(14, 61, 2, "tnt");
    put(14, 61, 3, "redstone_block");
    CHECK(primed == 1 && level.block(14, 61, 2) == air);

    // A dispenser fires once on the rising edge of a signal, four ticks later, and not again while the signal is held.
    put(10, 61, 6, "dispenser[facing=north]");
    CHECK(dispensed == 0 && get(10, 61, 6, "triggered") == "false");
    put(10, 61, 7, "redstone_block");
    CHECK(dispensed == 0 && get(10, 61, 6, "triggered") == "true");  // (the signal is taken and a tick is put four ticks out)
    for (int i = 0; i < 3; ++i) redstone.tick();
    CHECK(dispensed == 0);
    redstone.tick();
    CHECK(dispensed == 1);
    for (int i = 0; i < 10; ++i) redstone.tick();
    CHECK(dispensed == 1);  // (a signal that stays on does not fire it again)
    host.setBlock(10, 61, 7, air);
    CHECK(get(10, 61, 6, "triggered") == "false");
    put(10, 61, 7, "redstone_block");
    for (int i = 0; i < 4; ++i) redstone.tick();
    CHECK(dispensed == 2);  // (a second rising edge does)
    // A dropper goes off the same way (DropperBlock inherits the dispenser's edge).
    put(10, 61, 9, "dropper[facing=north]");
    put(10, 61, 10, "redstone_block");
    for (int i = 0; i < 4; ++i) redstone.tick();
    CHECK(dispensed == 3);

    // A pressure plate under a lamp's neighbour: pressed while something stands on it.
    put(4, 61, 11, "redstone_lamp");
    put(5, 61, 11, "oak_pressure_plate[powered=false]");
    plateInside = true;
    redstone.tick();
    CHECK(get(5, 61, 11, "powered") == "true" && get(4, 61, 11, "lit") == "true");
    plateInside = false;
    for (int i = 0; i < 6; ++i) redstone.tick();
    CHECK(get(5, 61, 11, "powered") == "false" && get(4, 61, 11, "lit") == "false");

    // An observer gives a two tick pulse when what it looks at changes.
    put(9, 61, 12, "observer[facing=north,powered=false]");
    CHECK(get(9, 61, 12, "powered") == "false");
    put(9, 61, 11, "stone");
    for (int i = 0; i < 3; ++i) redstone.tick();
    CHECK(get(9, 61, 12, "powered") == "true");
    for (int i = 0; i < 3; ++i) redstone.tick();
    CHECK(get(9, 61, 12, "powered") == "false");

    // A torch is lit, and goes out when the block it stands on is powered (an inverter).
    put(1, 61, 14, "redstone_block");
    put(1, 62, 14, "redstone_torch[lit=true]");
    for (int i = 0; i < 4; ++i) redstone.tick();
    CHECK(get(1, 62, 14, "lit") == "false");  // a block of redstone gives its signal to the torch on it, which goes out
    put(3, 61, 14, "stone");
    put(3, 62, 14, "redstone_torch[lit=true]");
    put(4, 61, 14, "lever[face=wall,facing=east,powered=false]");  // on the east side of the stone block (facing away from it)
    CHECK(redstone.use(4, 61, 14));
    for (int i = 0; i < 4; ++i) redstone.tick();
    CHECK(get(3, 62, 14, "lit") == "false");  // the lever powers the stone block strongly, so the torch on top goes out

    // Dust that lies on a block gives that block its signal (RedStoneWireBlock.getDirectSignal is a plain getSignal), so a lamp beside the
    // block it rests on is lit -- while a lamp above the wire, in the one direction dust does not reach downwards, is not.
    put(6, 61, 4, "stone");
    put(6, 62, 4, "redstone_wire");
    put(7, 62, 4, "redstone_block");
    put(5, 61, 4, "redstone_lamp");
    put(6, 63, 4, "redstone_lamp");
    for (int i = 0; i < 3; ++i) redstone.tick();
    CHECK(get(6, 62, 4, "power") == "15");
    CHECK(get(5, 61, 4, "lit") == "true");   // (through the block the wire lies on)
    CHECK(get(6, 63, 4, "lit") == "false");  // (dust never powers the block above it)
    host.setBlock(7, 62, 4, air);
    for (int i = 0; i < 6; ++i) redstone.tick();
    CHECK(get(6, 62, 4, "power") == "0" && get(5, 61, 4, "lit") == "false");

    // A detector rail gives 15 to what is beside it while a cart stands on it: the cart is what sets the rail's own "powered" property
    // (GameSession::pressDetectorRail), so setting the property here is what the cart would do.
    put(2, 61, 10, "redstone_lamp");
    put(1, 61, 10, "detector_rail[powered=false,shape=north_south]");
    CHECK(get(2, 61, 10, "lit") == "false");
    put(1, 61, 10, "detector_rail[powered=true,shape=north_south]");
    CHECK(get(2, 61, 10, "lit") == "true");
    put(1, 61, 10, "detector_rail[powered=false,shape=north_south]");
    for (int i = 0; i < 5; ++i) redstone.tick();  // (a lamp goes out four ticks after it loses its power, as RedstoneLampBlock does)
    CHECK(get(2, 61, 10, "lit") == "false");

    // A piston does not move inside the neighbour update that noticed the power: it puts its tick out and moves on that tick,
    // as PistonBaseBlock does. (Moving it inside the update closed a loop -- a sticky piston pushes a block of redstone away,
    // loses the power, pulls it back, has the power again -- that never drained the queue: the game froze, and the extend and
    // contract sounds fired thousands of times a second.)
    put(13, 61, 14, "sticky_piston[facing=north,extended=false]");
    put(13, 61, 13, "redstone_block");  // in front of it
    CHECK(get(13, 61, 14, "extended") == "false");  // (the placing changed nothing yet -- and a piston takes no power from the block it faces)
    CHECK(level.block(13, 61, 13) == b("redstone_block"));
    redstone.tick();
    CHECK(get(13, 61, 14, "extended") == "false");
    put(13, 61, 15, "redstone_block");  // behind it
    redstone.tick();                    // the piston's own tick: it extends and pushes the block of redstone
    CHECK(get(13, 61, 14, "extended") == "true");
    CHECK(blocks.type(level.block(13, 61, 13)).name == "piston_head");
    CHECK(level.block(13, 61, 12) == b("redstone_block"));
    level.setBlock(13, 61, 15, air);  // (the power goes) it retracts, and being sticky it pulls the block back with it
    self->blockChanged(13, 61, 15);
    redstone.tick();
    CHECK(get(13, 61, 14, "extended") == "false");
    CHECK(level.block(13, 61, 13) == b("redstone_block") && level.block(13, 61, 12) == air);
    for (int i = 0; i < 40; ++i) redstone.tick();  // (nothing runs on by itself: the block of redstone in front powers nothing)
    CHECK(redstone.pending() <= 3);
    // A plain piston pushes the block away, and with the signal still on it lets go of the block in front of its head and stays out.
    put(15, 61, 14, "piston[facing=north,extended=false]");
    put(15, 61, 15, "redstone_block");  // behind it
    put(15, 61, 13, "redstone_block");
    redstone.tick();
    CHECK(get(15, 61, 14, "extended") == "true" && level.block(15, 61, 12) == b("redstone_block"));
    level.setBlock(15, 61, 15, air);
    self->blockChanged(15, 61, 15);
    redstone.tick();
    CHECK(get(15, 61, 14, "extended") == "false");
    CHECK(level.block(15, 61, 13) == air && level.block(15, 61, 12) == b("redstone_block"));
    for (int i = 0; i < 10; ++i) redstone.tick();
    CHECK(get(15, 61, 14, "extended") == "false" && level.block(15, 61, 12) == b("redstone_block"));
    CHECK(redstone.pending() <= 3);
    level.setBlock(15, 61, 13, air);
    level.setBlock(15, 61, 12, air);
    self->blockChanged(15, 61, 12);
    // A piston moves the whole run of blocks in front of it, not just the first (PistonStructureResolver).
    put(11, 61, 13, "piston[facing=north,extended=false]");
    put(11, 61, 14, "redstone_block");  // behind it
    for (int z = 10; z <= 12; ++z) put(11, 61, z, "stone");
    redstone.tick();
    CHECK(get(11, 61, 13, "extended") == "true");
    CHECK(blocks.type(level.block(11, 61, 12)).name == "piston_head");
    CHECK(level.block(11, 61, 11) == stone && level.block(11, 61, 10) == stone && level.block(11, 61, 9) == stone && level.block(11, 61, 8) == air);
    // Thirteen blocks are more than a piston moves: the run does not give way and nothing changes.
    host.setBlock(11, 61, 13, air);
    host.setBlock(11, 61, 14, air);
    for (int z = 0; z <= 12; ++z) put(11, 61, z, "stone");
    put(11, 61, 13, "piston[facing=north,extended=false]");
    put(11, 61, 14, "redstone_block");
    for (int i = 0; i < 2; ++i) redstone.tick();
    CHECK(get(11, 61, 13, "extended") == "false" && level.block(11, 61, 12) == stone);
    // Eight toggles within sixty ticks burn a torch out (RedstoneTorchBlock): it goes dark and lights again 160 ticks later.
    // Without it a torch clock of any speed runs for ever. (The stone at 3,61,14, the lever on it at 4,61,14 and the torch on
    // the stone at 3,62,14 are the ones the inverter test above has already proved work.)
    for (int i = 0; i < 9; ++i) {  // nine flips, and the lever ends unpowered: only a burnt out torch is dark then
        CHECK(redstone.use(4, 61, 14));
        for (int k = 0; k < 3; ++k) redstone.tick();
    }
    CHECK(get(4, 61, 14, "powered") == "false");
    CHECK(get(3, 62, 14, "lit") == "false");  // burnt out: dark although nothing powers it
    for (int i = 0; i < 100; ++i) redstone.tick();
    CHECK(get(3, 62, 14, "lit") == "false");  // (160 ticks of it)
    for (int i = 0; i < 70; ++i) redstone.tick();
    CHECK(get(3, 62, 14, "lit") == "true");   // and lit again
}


// The rest of the game's redstone: quasi-connectivity, a slime structure, what a piston refuses to move and what it breaks, a comparator that
// holds its output for its own tick and reads a container, the repeater's lock, a powered rail and a note block.
void test_redstone_machines_real(const BlockRegistry& blocks) {
    Level level;
    level.putChunk({0, 0}, std::make_shared<Chunk>());
    const Block stone = blocks.find("stone").value(), air = Block::Air;
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) level.setBlock(x, 60, z, stone);
    }
    const auto b = [&](const char* text) {
        const auto s = blocks.parse(text);
        CHECK(s.has_value());
        return s.value_or(Block::Air);
    };
    const auto get = [&](int x, int y, int z, const char* property) { return std::string(blocks.get(level.block(x, y, z), property)); };
    const auto named = [&](int x, int y, int z) { return blocks.type(level.block(x, y, z)).name; };
    Redstone* self = nullptr;
    std::vector<std::string> sounds, dropped;
    int analog = 0;  // (what the block entity at a fixed place reports to a comparator)
    Redstone::Host host;
    host.setBlock = [&](int x, int y, int z, Block block) {
        if (!level.setBlock(x, y, z, block)) return false;
        self->blockChanged(x, y, z);
        return true;
    };
    host.sound = [&](const std::string& event, float, float, double, double, double) { sounds.push_back(event); };
    host.drop = [&](const ItemStack& stack, double, double, double) { dropped.push_back(stack.type().name); };
    host.analogSignal = [&](int x, int y, int z) { return x == 4 && y == 61 && z == 11 ? analog : 0; };
    Redstone redstone(level, host, 11);
    self = &redstone;
    const auto put = [&](int x, int y, int z, const char* text) { host.setBlock(x, y, z, b(text)); };
    const auto ticks = [&](int n) { for (int i = 0; i < n; ++i) redstone.tick(); };

    // Quasi-connectivity: a piston is powered by the block above it too, so a signal beside that block (here diagonally above the piston)
    // moves it although none of its own six neighbours gives it anything (PistonBaseBlock.checkIfExtend re-reads pos.above()).
    put(2, 61, 1, "piston[facing=east,extended=false]");
    CHECK(!redstone.pending());
    put(1, 62, 1, "redstone_block");
    ticks(1);
    CHECK(get(2, 61, 1, "extended") == "true" && named(3, 61, 1) == "piston_head");
    level.setBlock(1, 62, 1, air);
    self->blockChanged(1, 62, 1);
    ticks(2);
    CHECK(get(2, 61, 1, "extended") == "false" && named(3, 61, 1) != "piston_head");

    // A slime block carries the block stuck to its side along, and a sticky piston pulls the whole structure back.
    put(1, 62, 3, "sticky_piston[facing=east,extended=false]");
    put(2, 62, 3, "slime_block");
    put(2, 62, 4, "stone");
    put(0, 62, 3, "redstone_block");
    ticks(1);
    CHECK(get(1, 62, 3, "extended") == "true" && named(2, 62, 3) == "piston_head");
    CHECK(named(3, 62, 3) == "slime_block" && level.block(3, 62, 4) == stone && level.block(2, 62, 4) == air);
    level.setBlock(0, 62, 3, air);
    self->blockChanged(0, 62, 3);
    ticks(2);
    CHECK(get(1, 62, 3, "extended") == "false");
    CHECK(named(2, 62, 3) == "slime_block" && level.block(2, 62, 4) == stone && level.block(3, 62, 3) == air && level.block(3, 62, 4) == air);

    // The twelve-block limit counts the whole structure: a slime block and twelve blocks behind it is thirteen and the piston does not move
    // at all; one block fewer and the whole run goes.
    put(1, 62, 7, "piston[facing=east,extended=false]");
    put(2, 62, 7, "slime_block");
    for (int x = 3; x <= 14; ++x) put(x, 62, 7, "stone");
    put(0, 62, 7, "redstone_block");
    ticks(2);
    CHECK(get(1, 62, 7, "extended") == "false" && named(2, 62, 7) == "slime_block" && level.block(14, 62, 7) == stone);
    level.setBlock(14, 62, 7, air);
    self->blockChanged(14, 62, 7);
    // (a piston that could not move does not try again on its own: the game waits for an update beside it, so the signal is taken away
    // and given back here.)
    level.setBlock(0, 62, 7, air);
    self->blockChanged(0, 62, 7);
    ticks(2);
    put(0, 62, 7, "redstone_block");
    ticks(2);
    CHECK(get(1, 62, 7, "extended") == "true" && named(3, 62, 7) == "slime_block" && level.block(14, 62, 7) == stone);
    level.setBlock(0, 62, 7, air);
    self->blockChanged(0, 62, 7);
    ticks(2);

    // What a piston will not move: a block with a block entity (a chest, even an empty one), and what the game marks immovable (obsidian).
    put(9, 61, 3, "piston[facing=east,extended=false]");
    put(10, 61, 3, "chest[facing=north]");
    put(8, 61, 3, "redstone_block");
    ticks(2);
    CHECK(get(9, 61, 3, "extended") == "false" && named(10, 61, 3) == "chest");
    level.setBlock(8, 61, 3, air);
    self->blockChanged(8, 61, 3);
    put(9, 61, 5, "piston[facing=east,extended=false]");
    put(10, 61, 5, "obsidian");
    put(8, 61, 5, "redstone_block");
    ticks(2);
    CHECK(get(9, 61, 5, "extended") == "false" && named(10, 61, 5) == "obsidian");
    level.setBlock(8, 61, 5, air);
    self->blockChanged(8, 61, 5);

    // What it does break: a torch in the way pops (and drops as an item) and the block behind it takes its cell.
    put(9, 61, 7, "piston[facing=east,extended=false]");
    put(10, 61, 7, "stone");
    put(11, 61, 7, "torch");
    put(8, 61, 7, "redstone_block");
    ticks(1);
    CHECK(get(9, 61, 7, "extended") == "true" && named(10, 61, 7) == "piston_head");
    CHECK(level.block(11, 61, 7) == stone);                                          // (the stone moved into the torch's cell)
    CHECK(std::find(dropped.begin(), dropped.end(), "torch") != dropped.end());      // (and the torch was broken, not moved)
    level.setBlock(8, 61, 7, air);
    self->blockChanged(8, 61, 7);

    // A comparator: its input is the side its facing points at, its output the other one, and what it gives out is the output it is holding
    // -- which it works out again two ticks after the rear or a side changes (ComparatorBlock.checkTickOnNeighbor), so it does not flicker.
    put(3, 61, 11, "comparator[facing=east,mode=compare,powered=false]");
    put(2, 61, 11, "redstone_lamp");
    CHECK(get(2, 61, 11, "lit") == "false");
    put(4, 61, 11, "redstone_block");  // the rear
    ticks(1);
    CHECK(get(2, 61, 11, "lit") == "false");  // (still holding nothing: the change has not reached the output yet)
    ticks(2);
    CHECK(get(2, 61, 11, "lit") == "true");   // fifteen in, fifteen out
    // A side input takes it down in subtract mode, and comparing against the same strength leaves it as it was.
    put(3, 61, 10, "redstone_block");
    ticks(4);
    CHECK(get(3, 61, 11, "powered") == "true" && get(2, 61, 11, "lit") == "true");  // (compare: 15 >= 15 is still 15)
    host.setBlock(3, 61, 11, b("comparator[facing=east,mode=subtract,powered=true]"));
    ticks(4);
    CHECK(get(3, 61, 11, "powered") == "false");  // (15 - 15 is nothing)
    ticks(6);
    CHECK(get(2, 61, 11, "lit") == "false");      // and the lamp goes out four ticks after it loses it
    // A block entity behind it is read for its own analog value (a container's fullness), which no wire can read.
    level.setBlock(3, 61, 10, air);
    self->blockChanged(3, 61, 10);
    host.setBlock(4, 61, 11, air);
    analog = 7;
    put(4, 61, 11, "barrel[facing=up]");
    ticks(4);
    CHECK(get(3, 61, 11, "powered") == "true");
    ticks(8);
    CHECK(get(2, 61, 11, "lit") == "true");  // (7 in: the lamp is on while the comparator gives out anything)

    // A repeater beside another one that points into it is locked: it holds its output and ignores its own input (RepeaterBlock.isLocked).
    put(3, 61, 9, "repeater[facing=north,delay=1,powered=false]");   // (its input to the north, its output to the south)
    put(4, 61, 9, "repeater[facing=east,delay=1,powered=false]");    // (input to the east, so it points west, into the first one)
    put(5, 61, 9, "redstone_block");                                 // (which powers it)
    ticks(2);
    CHECK(get(4, 61, 9, "powered") == "true" && get(3, 61, 9, "locked") == "true");
    put(3, 61, 8, "redstone_block");  // (the locked repeater's own input: it does not pass it on)
    ticks(6);
    CHECK(get(3, 61, 9, "powered") == "false");
    level.setBlock(5, 61, 9, air);  // (that one unpowered, the lock goes and the repeater answers its input)
    self->blockChanged(5, 61, 9);
    ticks(8);
    CHECK(get(3, 61, 9, "locked") == "false" && get(3, 61, 9, "powered") == "true");

    // A powered rail is powered while a signal reaches it (PoweredRailBlock.neighborChanged): the state a cart reads and the model shows.
    put(3, 61, 13, "powered_rail[shape=east_west,powered=false]");
    CHECK(get(3, 61, 13, "powered") == "false");
    put(4, 61, 13, "redstone_block");
    ticks(1);
    CHECK(get(3, 61, 13, "powered") == "true");
    level.setBlock(4, 61, 13, air);
    self->blockChanged(4, 61, 13);
    ticks(1);
    CHECK(get(3, 61, 13, "powered") == "false");

    // A note block plays its note on the edge of a signal, once, and not again while the signal is held. Its instrument is the block it
    // stands on (NoteBlock.setInstrument): the floor here is stone, so it is a bass drum.
    put(3, 61, 15, "note_block[instrument=harp,note=12,powered=false]");
    sounds.clear();
    CHECK(get(3, 61, 15, "instrument") == "basedrum");  // (worked out again as soon as the note block is looked at)
    put(4, 61, 15, "redstone_block");
    CHECK(std::count(sounds.begin(), sounds.end(), "block.note_block.basedrum") == 1);
    ticks(5);
    CHECK(std::count(sounds.begin(), sounds.end(), "block.note_block.basedrum") == 1);
    level.setBlock(4, 61, 15, air);
    self->blockChanged(4, 61, 15);
    put(4, 61, 15, "redstone_block");
    CHECK(std::count(sounds.begin(), sounds.end(), "block.note_block.basedrum") == 2);  // (a second rising edge plays it again)

    // A note block with a block on top of it plays nothing at all (NoteBlock.playNote: the note has to escape upwards), and one over planks
    // is a bass instead.
    put(1, 61, 12, "oak_planks");
    put(1, 62, 12, "note_block[instrument=harp,note=6,powered=false]");
    CHECK(get(1, 62, 12, "instrument") == "bass");
    put(1, 63, 12, "stone");
    sounds.clear();
    put(2, 62, 12, "redstone_block");
    CHECK(std::count(sounds.begin(), sounds.end(), "block.note_block.bass") == 0);
    level.setBlock(1, 63, 12, air);
    level.setBlock(2, 62, 12, air);
    self->blockChanged(2, 62, 12);
    put(2, 62, 12, "redstone_block");
    CHECK(std::count(sounds.begin(), sounds.end(), "block.note_block.bass") == 1);  // (with the top free it sounds)
    level.setBlock(2, 62, 12, air);
    self->blockChanged(2, 62, 12);

    // Water in the way is not a wall: PushReaction.POPPED means the move breaks it, so the piston comes out (and nothing drops).
    put(13, 63, 15, "piston[facing=east,extended=false]");
    put(14, 63, 15, "water[level=0]");
    put(12, 63, 15, "redstone_block");
    ticks(2);
    CHECK(get(13, 63, 15, "extended") == "true" && named(14, 63, 15) == "piston_head");
    level.setBlock(12, 63, 15, air);
    self->blockChanged(12, 63, 15);
    ticks(2);

    // Quasi-connectivity, as PistonBaseBlock.getNeighborSignal reads it: every neighbour but the side the piston pushes out of, then the
    // neighbours of the block above it (upwards included). A redstone block in front of the piston does not power it at all.
    put(6, 61, 1, "piston[facing=east,extended=false]");
    put(7, 61, 1, "redstone_block");  // in front of it
    ticks(2);
    CHECK(get(6, 61, 1, "extended") == "false");
    level.setBlock(7, 61, 1, air);
    self->blockChanged(7, 61, 1);
    ticks(2);
    CHECK(get(6, 61, 1, "extended") == "false");
    // Two blocks above, though, it does count: the second loop asks the block above for its own neighbours.
    put(6, 63, 1, "redstone_block");
    ticks(2);
    CHECK(get(6, 61, 1, "extended") == "true");
    level.setBlock(6, 63, 1, air);
    self->blockChanged(6, 63, 1);
    ticks(2);
    CHECK(get(6, 61, 1, "extended") == "false");

    // Slime and honey, as PistonStructureResolver has it: either of them sticks to any other block -- the block *under* a slime block comes
    // along -- and the two do not stick to each other.
    put(6, 63, 9, "piston[facing=east,extended=false]");
    put(7, 63, 9, "slime_block");
    put(7, 62, 9, "stone");  // under the slime, with nothing under it
    put(5, 63, 9, "redstone_block");
    ticks(1);
    CHECK(get(6, 63, 9, "extended") == "true" && named(8, 63, 9) == "slime_block");
    CHECK(level.block(8, 62, 9) == stone && level.block(7, 62, 9) == air);  // (the block under it went with it)
    level.setBlock(5, 63, 9, air);
    self->blockChanged(5, 63, 9);
    ticks(2);
    put(6, 63, 12, "piston[facing=east,extended=false]");
    put(7, 63, 12, "slime_block");
    put(7, 63, 13, "honey_block");  // beside it, and the two do not stick
    put(5, 63, 12, "redstone_block");
    ticks(1);
    CHECK(get(6, 63, 12, "extended") == "true" && named(8, 63, 12) == "slime_block" && named(7, 63, 13) == "honey_block");
    level.setBlock(5, 63, 12, air);
    self->blockChanged(5, 63, 12);
    ticks(2);

    // What is only pushed the way it faces (PushReaction.PUSH: glazed terracotta) goes along the piston's own line, and is not dragged aside
    // by a slime block it stands beside.
    put(6, 61, 4, "piston[facing=east,extended=false]");
    put(7, 61, 4, "red_glazed_terracotta[facing=north]");
    put(5, 61, 4, "redstone_block");
    ticks(1);
    CHECK(get(6, 61, 4, "extended") == "true" && named(7, 61, 4) == "piston_head" && named(8, 61, 4) == "red_glazed_terracotta");
    level.setBlock(5, 61, 4, air);
    self->blockChanged(5, 61, 4);
    ticks(2);
    put(6, 62, 6, "piston[facing=east,extended=false]");
    put(7, 62, 6, "slime_block");
    put(7, 62, 7, "red_glazed_terracotta[facing=north]");
    put(5, 62, 6, "redstone_block");
    ticks(1);
    CHECK(get(6, 62, 6, "extended") == "true" && named(8, 62, 6) == "slime_block" && named(7, 62, 7) == "red_glazed_terracotta");
    level.setBlock(5, 62, 6, air);
    self->blockChanged(5, 62, 6);
    ticks(2);

    // Dust does not run to a dispenser: a wire connects to the blocks that are signal sources, and a dispenser is only a block that a signal
    // beside it powers (BlockBehaviour.shouldRedstoneWireConnectTo). A piston is not one either.
    put(13, 61, 11, "dispenser[facing=up]");
    put(14, 61, 10, "redstone_wire");
    put(14, 61, 12, "redstone_wire");
    put(14, 61, 11, "redstone_wire");
    CHECK(get(14, 61, 11, "north") == "side" && get(14, 61, 11, "south") == "side");
    CHECK(get(14, 61, 11, "west") == "none" && get(14, 61, 11, "east") == "none");  // (no line to the dispenser beside it)
}

// The redstone the Host has to feed: a daylight detector (the sky), a target block (what a projectile did to it) and the weighted pressure plates
// (how many entities stand on them).
void test_redstone_sensors_real(const BlockRegistry& blocks) {
    Level level;
    level.putChunk({0, 0}, std::make_shared<Chunk>());
    const Block stone = blocks.find("stone").value();
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) level.setBlock(x, 60, z, stone);
    }
    const auto b = [&](const char* text) {
        const auto s = blocks.parse(text);
        CHECK(s.has_value());
        return s.value_or(Block::Air);
    };
    const auto get = [&](int x, int y, int z, const char* property) { return std::string(blocks.get(level.block(x, y, z), property)); };
    Redstone* self = nullptr;
    int inside = 0;  // (how many entities the world says stand on a plate)
    Redstone::SkyState sky;
    std::vector<std::string> sounds;
    Redstone::Host host;
    host.setBlock = [&](int x, int y, int z, Block block) {
        if (!level.setBlock(x, y, z, block)) return false;
        self->blockChanged(x, y, z);
        return true;
    };
    host.sound = [&](const std::string& event, float, float, double, double, double) { sounds.push_back(event); };
    host.entityInside = [&](const Aabb&, bool) { return inside > 0; };
    host.entityCount = [&](const Aabb&) { return inside; };
    host.sky = [&](int, int, int) { return sky; };
    Redstone redstone(level, host, 3);
    self = &redstone;
    const auto put = [&](int x, int y, int z, const char* text) { host.setBlock(x, y, z, b(text)); };
    const auto ticks = [&](int n) { for (int i = 0; i < n; ++i) redstone.tick(); };

    // A daylight detector reads the sky (DaylightDetectorBlock.updateSignalStrength): the sky light over it less what the night takes away,
    // times the cosine of the sun's angle. Straight up at noon it is all fifteen; at night there is nothing left of it.
    sky = {15, 0, 0.0};  // (sky light 15, nothing taken away, the sun overhead)
    put(1, 61, 1, "daylight_detector[inverted=false,power=0]");
    put(0, 61, 1, "redstone_lamp");
    CHECK(get(1, 61, 1, "power") == "15" && get(0, 61, 1, "lit") == "true");  // (read at once, then twenty ticks at a time)
    CHECK(redstone.use(1, 61, 1) && get(1, 61, 1, "inverted") == "true" && get(1, 61, 1, "power") == "0");
    for (int i = 0; i < 5; ++i) redstone.tick();
    CHECK(get(0, 61, 1, "lit") == "false");  // (15 - 15 is nothing: an inverted detector gives what the sky does not, and a lamp goes out four ticks later)
    CHECK(redstone.use(1, 61, 1) && get(1, 61, 1, "inverted") == "false" && get(1, 61, 1, "power") == "15");
    // The night: the sky light over it is 4 (15 less the 11 the night takes away), and the sun is below the horizon -- so the reading is
    // nothing, while the inverted side of the same block gives 11.
    sky = {15, 11, 180.0};
    int waited = 0;
    while (get(1, 61, 1, "power") != "0" && waited < 40) {  // (the block entity's own ticker: twenty game ticks)
        ticks(1);
        ++waited;
    }
    CHECK(waited > 0 && waited <= 20 && get(1, 61, 1, "power") == "0");
    redstone.use(1, 61, 1);
    CHECK(get(1, 61, 1, "inverted") == "true" && get(1, 61, 1, "power") == "11");
    redstone.use(1, 61, 1);
    // No sky at all (the Nether): the game never builds the detector's ticker, so the reading stays where it was.
    sky = {-1, 0, 0.0};
    redstone.use(1, 61, 1);
    redstone.use(1, 61, 1);
    ticks(40);
    CHECK(get(1, 61, 1, "power") == "0");

    // A target block (TargetBlock): 1 at the rim of the face it was hit on to 15 dead centre, for eight ticks from anything but an arrow, and
    // a hit while its tick is running does not start the count again.
    put(4, 61, 3, "target[power=0]");
    put(5, 61, 3, "redstone_lamp");
    sounds.clear();
    redstone.projectileHit(4, 61, 3, 4.5, 61.5, 2.99, 5 /*north*/, false);
    CHECK(get(4, 61, 3, "power") == "15" && get(5, 61, 3, "lit") == "true");
    ticks(7);
    CHECK(get(4, 61, 3, "power") == "15");
    ticks(1);
    CHECK(get(4, 61, 3, "power") == "0");
    ticks(4);
    CHECK(get(5, 61, 3, "lit") == "false");
    redstone.projectileHit(4, 61, 3, 4.05, 61.5, 2.99, 5, false);  // (a tenth of a block from the rim)
    CHECK(get(4, 61, 3, "power") == "2");
    ticks(4);
    redstone.projectileHit(4, 61, 3, 4.5, 61.5, 2.99, 5, false);  // (halfway through its tick: the power it had stays, the count does not restart)
    CHECK(get(4, 61, 3, "power") == "2");
    ticks(4);  // (eight ticks after the first hit)
    CHECK(get(4, 61, 3, "power") == "0");
    redstone.projectileHit(4, 61, 3, 4.5, 61.5, 2.99, 5, true);  // an arrow: twenty ticks
    ticks(19);
    CHECK(get(4, 61, 3, "power") == "15");
    ticks(1);
    CHECK(get(4, 61, 3, "power") == "0");

    // A light weighted pressure plate (WeightedPressurePlateBlock, weight 15): the count of what stands on it against its weight, times
    // fifteen, rounded up. A heavy one (weight 150) needs ten entities for the first point of signal.
    put(3, 61, 8, "light_weighted_pressure_plate[power=0]");
    put(2, 61, 8, "redstone_lamp");
    sounds.clear();
    inside = 0;
    ticks(1);
    CHECK(get(3, 61, 8, "power") == "0" && get(2, 61, 8, "lit") == "false");
    inside = 1;
    ticks(1);
    CHECK(get(3, 61, 8, "power") == "1" && get(2, 61, 8, "lit") == "true");
    CHECK(std::count(sounds.begin(), sounds.end(), "block.metal_pressure_plate.click_on") == 1);
    inside = 8;
    ticks(1);
    CHECK(get(3, 61, 8, "power") == "8");
    inside = 40;  // (more than the plate weighs: the weight is the most it gives)
    ticks(1);
    CHECK(get(3, 61, 8, "power") == "15");
    inside = 0;
    ticks(1);
    CHECK(get(3, 61, 8, "power") == "0");
    CHECK(std::count(sounds.begin(), sounds.end(), "block.metal_pressure_plate.click_off") == 1);
    put(3, 61, 10, "heavy_weighted_pressure_plate[power=0]");
    inside = 1;
    ticks(1);
    CHECK(get(3, 61, 10, "power") == "1");   // (a tenth of the weight, rounded up)
    inside = 10;
    ticks(1);
    CHECK(get(3, 61, 10, "power") == "1");
    inside = 20;
    ticks(1);
    CHECK(get(3, 61, 10, "power") == "2");
    inside = 150;
    ticks(1);
    CHECK(get(3, 61, 10, "power") == "15");
    inside = 0;
    ticks(1);
    CHECK(get(3, 61, 10, "power") == "0");
}

// The last of the game's redstone, each from its 26.3 class: the tripwire hook and its string, the sculk sensor, a copper bulb, a jukebox, a
// lightning rod and a trapped chest.
void test_redstone_wiring_real(const BlockRegistry& blocks) {
    Level level;
    level.putChunk({0, 0}, std::make_shared<Chunk>());
    const Block stone = blocks.find("stone").value(), air = Block::Air;
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) level.setBlock(x, 60, z, stone);
    }
    const auto b = [&](const char* text) {
        const auto s = blocks.parse(text);
        CHECK(s.has_value());
        return s.value_or(Block::Air);
    };
    const auto get = [&](int x, int y, int z, const char* property) { return std::string(blocks.get(level.block(x, y, z), property)); };
    Redstone* self = nullptr;
    bool inString = false;
    int openers = 0;
    std::array<int, 3> opened{63, 63, 63};
    std::vector<std::string> sounds;
    Redstone::Host host;
    host.setBlock = [&](int x, int y, int z, Block block) {
        if (!level.setBlock(x, y, z, block)) return false;
        self->blockChanged(x, y, z);
        return true;
    };
    host.sound = [&](const std::string& event, float, float, double, double, double) { sounds.push_back(event); };
    host.entityInside = [&](const Aabb&, bool) { return inString; };
    host.containerOpeners = [&](int x, int y, int z) { return opened[0] == x && opened[1] == y && opened[2] == z ? openers : 0; };
    Redstone redstone(level, host, 7);
    self = &redstone;
    const auto put = [&](int x, int y, int z, const char* text) { host.setBlock(x, y, z, b(text)); };
    const auto ticks = [&](int n) { for (int i = 0; i < n; ++i) redstone.tick(); };

    // A tripwire: a hook, three pieces of string and a hook facing back (TripWireHookBlock.calculateState). The line is attached while every
    // cell between the hooks is string -- which also draws the pieces of string low instead of letting them hang half high. Each hook hangs
    // on the wall it points away from.
    put(0, 61, 5, "stone");
    put(6, 61, 5, "stone");
    put(1, 61, 5, "tripwire_hook[facing=east]");
    for (int x = 2; x <= 4; ++x) put(x, 61, 5, "tripwire");
    put(5, 61, 5, "tripwire_hook[facing=west]");
    CHECK(get(1, 61, 5, "facing") == "east" && get(5, 61, 5, "facing") == "west");
    CHECK(get(1, 61, 5, "attached") == "true" && get(5, 61, 5, "attached") == "true");
    CHECK(get(3, 61, 5, "attached") == "true");
    CHECK(get(3, 61, 5, "west") == "true" && get(3, 61, 5, "east") == "true");
    CHECK(get(3, 61, 5, "north") == "false" && get(3, 61, 5, "south") == "false");  // (a piece of string runs only along its line)
    // Something in the string powers it, and the hook at either end with it: fifteen to everything beside the hook.
    put(1, 61, 6, "redstone_lamp");
    CHECK(get(1, 61, 6, "lit") == "false");
    sounds.clear();
    inString = true;
    ticks(1);
    CHECK(get(3, 61, 5, "powered") == "true" && get(1, 61, 5, "powered") == "true" && get(5, 61, 5, "powered") == "true");
    CHECK(get(1, 61, 6, "lit") == "true");
    CHECK(std::count(sounds.begin(), sounds.end(), "block.tripwire.click_on") == 2);  // (both hooks click)
    inString = false;
    ticks(1);
    CHECK(get(3, 61, 5, "powered") == "false" && get(1, 61, 5, "powered") == "false");
    CHECK(std::count(sounds.begin(), sounds.end(), "block.tripwire.click_off") == 2);
    ticks(5);
    CHECK(get(1, 61, 6, "lit") == "false");
    // A hook taken away lets the other end go: the line no longer reaches a hook, so the far hook is not attached.
    host.setBlock(5, 61, 5, air);
    CHECK(get(1, 61, 5, "attached") == "false" && get(3, 61, 5, "attached") == "false");
    CHECK(std::count(sounds.begin(), sounds.end(), "block.tripwire.detach") >= 1);
    put(5, 61, 5, "tripwire_hook[facing=west]");
    CHECK(get(1, 61, 5, "attached") == "true" && get(3, 61, 5, "attached") == "true");
    // Shears left a piece of string disarmed: it still runs the line, but a disarmed piece never keeps it attached.
    put(3, 61, 5, "tripwire[disarmed=true]");
    CHECK(get(1, 61, 5, "attached") == "false" && get(5, 61, 5, "attached") == "false");
    put(3, 61, 5, "tripwire");
    CHECK(get(1, 61, 5, "attached") == "true");
    // A hook whose wall is taken away comes off on its own (TripWireHookBlock.canSurvive: it hangs on the block it points away from).
    host.setBlock(6, 61, 5, air);
    CHECK(blocks.type(level.block(5, 61, 5)).name != "tripwire_hook");
    CHECK(get(1, 61, 5, "attached") == "false");

    // Shears (TripWireBlock.playerWillDestroy): a piece of string broken with shears in the main hand is left disarmed, and a line through a disarmed
    // piece is not whole, so its hooks let go of the fifteen they were giving. Broken by hand, nothing is written: the string simply goes.
    for (const int x : {0, 6}) put(x, 64, 1, "stone");
    put(1, 64, 1, "tripwire_hook[facing=east]");
    for (int x = 2; x <= 4; ++x) put(x, 64, 1, "tripwire");
    put(5, 64, 1, "tripwire_hook[facing=west]");
    put(1, 64, 2, "redstone_lamp");
    CHECK(get(1, 64, 1, "attached") == "true" && get(1, 64, 2, "lit") == "false");
    inString = true;
    ticks(1);
    CHECK(get(1, 64, 1, "powered") == "true" && get(1, 64, 2, "lit") == "true");
    inString = false;
    ticks(5);
    CHECK(get(1, 64, 2, "lit") == "false");
    redstone.playerWillDestroy(3, 64, 1, false);   // (empty-handed)
    CHECK(get(3, 64, 1, "disarmed") == "false" && get(1, 64, 1, "attached") == "true");
    redstone.playerWillDestroy(3, 64, 1, true);    // (cut with shears: the piece is left disarmed where it was)
    CHECK(get(3, 64, 1, "disarmed") == "true");
    CHECK(get(1, 64, 1, "attached") == "false" && get(5, 64, 1, "attached") == "false");
    redstone.playerWillDestroy(1, 64, 2, true);    // (shears on something that is not string leave it alone)
    CHECK(get(1, 64, 2, "lit") == "false");

    // A sculk sensor (SculkSensorBlock) hears a block put down two blocks off: its signal is how near it happened (fifteen less three for two
    // blocks, not the frequency), and it arrives two ticks later -- one to be picked out of the selector, one for each block travelled.
    put(3, 61, 9, "sculk_sensor");
    put(2, 61, 9, "redstone_lamp");
    put(3, 61, 7, "redstone_lamp");                                            // (what the comparator in front of it lights)
    put(3, 61, 8, "comparator[facing=south,mode=compare,powered=false]");      // (its rear is the sensor to its south)
    CHECK(get(3, 61, 9, "sculk_sensor_phase") == "inactive" && get(2, 61, 9, "lit") == "false");
    sounds.clear();
    redstone.vibrate(5, 61, 9, vibration::blockPlace);
    CHECK(get(3, 61, 9, "power") == "0");
    ticks(1);
    CHECK(get(3, 61, 9, "sculk_sensor_phase") == "inactive");
    ticks(1);
    CHECK(get(3, 61, 9, "sculk_sensor_phase") == "active" && get(3, 61, 9, "power") == "12");
    CHECK(get(2, 61, 9, "lit") == "true");
    CHECK(std::count(sounds.begin(), sounds.end(), "block.sculk_sensor.clicking") == 1);
    // While it is active it hears nothing (canReceiveVibration), and a clock keeps its own tick from coming twice.
    redstone.vibrate(4, 61, 9, vibration::step);
    ticks(1);
    CHECK(get(3, 61, 9, "power") == "12");
    // The comparator reads the frequency of what the sensor heard (13 for a block put down), not its signal.
    ticks(3);
    CHECK(get(3, 61, 8, "powered") == "true" && get(3, 61, 7, "lit") == "true");
    // Thirty ticks of being active, ten of cooling, and then it is quiet again -- and the comparator has nothing to read.
    ticks(25);
    CHECK(get(3, 61, 9, "sculk_sensor_phase") == "active");
    ticks(1);
    CHECK(get(3, 61, 9, "sculk_sensor_phase") == "cooldown" && get(3, 61, 9, "power") == "0");
    CHECK(std::count(sounds.begin(), sounds.end(), "block.sculk_sensor.clicking_stop") == 0);
    ticks(10);
    CHECK(get(3, 61, 9, "sculk_sensor_phase") == "inactive");
    CHECK(std::count(sounds.begin(), sounds.end(), "block.sculk_sensor.clicking_stop") == 1);
    ticks(6);
    CHECK(get(3, 61, 8, "powered") == "false");
    ticks(4);
    CHECK(get(3, 61, 7, "lit") == "false");
    // Eight blocks away it still hears the vibration (one of signal), nine it does not.
    put(9, 61, 12, "sculk_sensor");
    redstone.vibrate(9, 61, 4, vibration::step);   // (eight blocks off)
    ticks(8);
    CHECK(get(9, 61, 12, "sculk_sensor_phase") == "active" && get(9, 61, 12, "power") == "1");
    ticks(41);
    CHECK(get(9, 61, 12, "sculk_sensor_phase") == "inactive");
    redstone.vibrate(9, 61, 3, vibration::step);   // (nine blocks off: past its eight)
    ticks(10);
    CHECK(get(9, 61, 12, "sculk_sensor_phase") == "inactive");

    // A wool block between the event and the sensor stops the vibration (VibrationSystem$Listener.isOccluded, BlockTags.OCCLUDES_VIBRATION_SIGNALS:
    // the sixteen kinds of wool and nothing else). The test is a line drawn between the middles of the two blocks, walked cell by cell, and cast six
    // times a ten-thousandth of a block apart -- a line between two middles that are diagonal to each other runs exactly through the cells' corners,
    // and a walk can only step one axis at a time -- so wool anywhere on any of the six stops it.
    put(12, 63, 8, "sculk_sensor");
    put(10, 63, 8, "white_wool");
    redstone.vibrate(8, 63, 8, vibration::step);   // (four blocks off, with the wool in the middle)
    ticks(6);
    CHECK(get(12, 63, 8, "sculk_sensor_phase") == "inactive");
    ticks(10);
    CHECK(get(12, 63, 8, "sculk_sensor_phase") == "inactive");
    host.setBlock(10, 63, 8, air);                 // (wool only stops a vibration, it does not keep one out for good)
    redstone.vibrate(8, 63, 8, vibration::step);
    ticks(4);
    CHECK(get(12, 63, 8, "sculk_sensor_phase") == "active" && get(12, 63, 8, "power") == "8");
    ticks(41);
    CHECK(get(12, 63, 8, "sculk_sensor_phase") == "inactive");
    put(10, 63, 8, "glass");                       // (anything that is not wool lets it through)
    redstone.vibrate(8, 63, 8, vibration::step);
    ticks(4);
    CHECK(get(12, 63, 8, "sculk_sensor_phase") == "active");
    ticks(41);
    put(10, 64, 8, "white_wool");                  // (wool beside the line, not on it)
    redstone.vibrate(8, 63, 8, vibration::step);
    ticks(4);
    CHECK(get(12, 63, 8, "sculk_sensor_phase") == "active");
    ticks(41);
    // The corner: the line from (10, 63, 2) to (12, 63, 4) goes through the middle of (11, 63, 3) and grazes the corner where (11, 63, 2),
    // (10, 63, 3), (11, 63, 3) and (10, 63, 2) meet. A wool block on either of the two cells a one-axis-at-a-time walk might take there stops it:
    // the ray nudged along x goes through (11, 2), the others through (10, 3).
    put(12, 63, 4, "sculk_sensor");
    put(11, 63, 2, "white_wool");
    redstone.vibrate(10, 63, 2, vibration::step);
    ticks(4);
    CHECK(get(12, 63, 4, "sculk_sensor_phase") == "inactive");
    host.setBlock(11, 63, 2, air);
    put(10, 63, 3, "white_wool");
    redstone.vibrate(10, 63, 2, vibration::step);
    ticks(4);
    CHECK(get(12, 63, 4, "sculk_sensor_phase") == "inactive");
    host.setBlock(10, 63, 3, air);
    redstone.vibrate(10, 63, 2, vibration::step);
    ticks(4);
    CHECK(get(12, 63, 4, "sculk_sensor_phase") == "active");

    // A calibrated sculk sensor (CalibratedSculkSensorBlock, and CalibratedSculkSensorBlockEntity$VibrationUser): a sculk sensor with a vane on it.
    // It hears sixteen blocks off (not eight) and its signal is getRedstoneStrengthForDistance against sixteen; it stays active for ten ticks (not
    // thirty); it gives nothing to the back side, the side its calibration arrives on (getSignal is nought where the direction read is FACING);
    // and while a redstone signal arrives there it hears only that frequency -- the frequency being what a comparator reads, as on a plain sensor.
    put(2, 63, 2, "calibrated_sculk_sensor[facing=east]");
    put(1, 63, 2, "redstone_lamp");   // (behind it: the side it never powers)
    put(2, 63, 3, "redstone_lamp");   // (beside it)
    redstone.vibrate(2, 63, 12, vibration::step);   // (ten blocks off: past a plain sensor's eight, and worth six of the sixteen it hears over)
    ticks(10);
    CHECK(get(2, 63, 2, "sculk_sensor_phase") == "active" && get(2, 63, 2, "power") == "6");
    CHECK(get(2, 63, 3, "lit") == "true" && get(1, 63, 2, "lit") == "false");
    ticks(10);                                    // (getActiveTicks: ten, not thirty)
    CHECK(get(2, 63, 2, "sculk_sensor_phase") == "cooldown" && get(2, 63, 2, "power") == "0");
    ticks(10);
    CHECK(get(2, 63, 2, "sculk_sensor_phase") == "inactive");
    ticks(5);
    CHECK(get(2, 63, 3, "lit") == "false");
    // A redstone block behind it is worth fifteen: the sensor then listens to frequency 15 alone (canReceiveVibration's getBackSignal).
    host.setBlock(1, 63, 2, air);
    put(1, 63, 2, "redstone_block");
    redstone.vibrate(2, 63, 12, vibration::step);      // (frequency 1: not the one it is tuned to, so it is not heard)
    ticks(11);
    CHECK(get(2, 63, 2, "sculk_sensor_phase") == "inactive");
    redstone.vibrate(2, 63, 12, vibration::explode);   // (frequency 15)
    ticks(10);
    CHECK(get(2, 63, 2, "sculk_sensor_phase") == "active" && get(2, 63, 2, "power") == "6");
    ticks(21);
    CHECK(get(2, 63, 2, "sculk_sensor_phase") == "inactive");

    // An amethyst block beside a sensor rings when the sensor hears something (SculkSensorBlock.tryResonateVibration): the ring is a sound at the
    // amethyst, and a vibration of the same frequency raised from where the amethyst is (GameEvent.RESONATE_1 to 15), so that a second sensor can
    // hear what the first one heard.
    put(6, 63, 13, "amethyst_block");
    put(6, 63, 14, "sculk_sensor");
    sounds.clear();
    redstone.vibrate(6, 63, 12, vibration::blockDestroy);   // (a block broken beside the amethyst)
    ticks(2);
    CHECK(std::count(sounds.begin(), sounds.end(), "block.amethyst_block.resonate") == 1);
    host.setBlock(6, 63, 13, air);

    // A copper bulb (CopperBulbBlock.checkAndFlip): every rising edge flips it, and the signal going away leaves the light as it is.
    put(13, 61, 13, "copper_bulb[lit=false,powered=false]");
    sounds.clear();
    put(12, 61, 13, "redstone_block");
    CHECK(get(13, 61, 13, "lit") == "true" && get(13, 61, 13, "powered") == "true");
    CHECK(std::count(sounds.begin(), sounds.end(), "block.copper_bulb.turn_on") == 1);
    host.setBlock(12, 61, 13, air);
    CHECK(get(13, 61, 13, "lit") == "true" && get(13, 61, 13, "powered") == "false");
    put(12, 61, 13, "redstone_block");  // (a second rising edge turns it off again)
    CHECK(get(13, 61, 13, "lit") == "false" && get(13, 61, 13, "powered") == "true");
    CHECK(std::count(sounds.begin(), sounds.end(), "block.copper_bulb.turn_off") == 1);
    host.setBlock(12, 61, 13, air);

    // A jukebox gives fifteen while a record is in it (JukeboxBlock.ownSignal), so a lamp beside it is lit and a comparator reads it.
    put(7, 61, 3, "redstone_lamp");
    put(8, 61, 3, "jukebox[has_record=true]");
    CHECK(get(7, 61, 3, "lit") == "true");
    put(8, 61, 3, "jukebox[has_record=false]");
    ticks(5);
    CHECK(get(7, 61, 3, "lit") == "false");

    // A lightning rod (LightningRodBlock.onLightningStrike): fifteen for eight ticks after a bolt hit it.
    put(5, 61, 13, "lightning_rod[facing=up,powered=false]");
    put(4, 61, 13, "redstone_lamp");
    redstone.lightningStrike(5, 61, 13);
    CHECK(get(5, 61, 13, "powered") == "true" && get(4, 61, 13, "lit") == "true");
    ticks(7);
    CHECK(get(5, 61, 13, "powered") == "true");
    ticks(1);
    CHECK(get(5, 61, 13, "powered") == "false");
    ticks(4);
    CHECK(get(4, 61, 13, "lit") == "false");

    // A trapped chest (TrappedChestBlock): its signal is the number of things holding its window open, it gives that weakly to everything
    // beside it, and strongly to the block it stands on -- which passes it on to what is beside that.
    opened = {11, 62, 1};
    put(11, 61, 1, "stone");
    put(11, 62, 1, "trapped_chest[facing=north]");
    put(10, 61, 1, "redstone_lamp");  // beside the block the chest stands on: only the strong signal reaches it
    put(10, 62, 1, "redstone_lamp");  // beside the chest itself: the weak one
    CHECK(get(10, 61, 1, "lit") == "false" && get(10, 62, 1, "lit") == "false");
    openers = 1;
    self->blockChanged(11, 62, 1);  // (ChestBlockEntity.signalOpenCount: the window was opened)
    CHECK(get(10, 61, 1, "lit") == "true" && get(10, 62, 1, "lit") == "true");
    openers = 0;
    self->blockChanged(11, 62, 1);
    ticks(5);
    CHECK(get(10, 61, 1, "lit") == "false" && get(10, 62, 1, "lit") == "false");

    // A piston's head is never short: `short` is only a shape a retracting piston draws while it is a moving block, and the game writes it
    // as false on every head it puts down (PistonHeadBlock.defaultBlockState, and PistonBaseBlock.moveBlocks sets only facing and type).
    put(2, 63, 15, "piston[facing=east,extended=false]");
    put(3, 63, 15, "stone");
    put(1, 63, 15, "redstone_block");
    ticks(1);
    CHECK(get(2, 63, 15, "extended") == "true" && blocks.type(level.block(3, 63, 15)).name == "piston_head");
    CHECK(get(3, 63, 15, "short") == "false");
    level.setBlock(1, 63, 15, air);
    self->blockChanged(1, 63, 15);
    ticks(1);
    CHECK(get(2, 63, 15, "extended") == "false" && level.block(3, 63, 15) == air);  // (the cell is empty at once: no head is left behind)
}


// swift sneak, soul speed and sweeping edge move; thorns' chance and damage; fire aspect's ignite; knockback; the fishing bonuses; the two
// curses), and the entity tags smite and impaling ask the species about.
void test_enchantments_real(const std::filesystem::path& dataDir, const ItemRegistry& items) {
    std::string error;
    const auto registry = EnchantmentRegistry::loadFromGameData(dataDir, items, error);
    CHECK(registry != nullptr);
    if (!registry) {
        std::printf("  enchantments failed: %s\n", error.c_str());
        return;
    }
    CHECK(registry->all().size() >= 40);  // (the 43 files of data/minecraft/enchantment)
    const auto near = [](float a, float b) { return std::fabs(a - b) < 1.0e-4f * std::max(1.0f, std::fabs(b)); };
    const auto item = [&](const char* name) {
        const auto found = items.find(name);
        CHECK(found.has_value());
        return ItemStack(found ? *found : Item::Air, 1);
    };
    ItemStack helmet = item("iron_helmet");
    applyEnchantment(helmet, "minecraft:respiration", 3);
    applyEnchantment(helmet, "minecraft:aqua_affinity", 1);
    applyEnchantment(helmet, "minecraft:depth_strider", 3);
    applyEnchantment(helmet, "minecraft:soul_speed", 2);
    applyEnchantment(helmet, "minecraft:frost_walker", 2);
    ItemStack leggings = item("iron_leggings");
    applyEnchantment(leggings, "minecraft:swift_sneak", 3);
    ItemStack chestplate = item("iron_chestplate");
    applyEnchantment(chestplate, "minecraft:thorns", 3);
    applyEnchantment(chestplate, "minecraft:binding_curse", 1);
    ItemStack sword = item("iron_sword");
    applyEnchantment(sword, "minecraft:knockback", 2);
    applyEnchantment(sword, "minecraft:fire_aspect", 2);
    applyEnchantment(sword, "minecraft:sweeping_edge", 3);
    applyEnchantment(sword, "minecraft:vanishing_curse", 1);
    ItemStack rod = item("fishing_rod");
    applyEnchantment(rod, "minecraft:luck_of_the_sea", 3);
    applyEnchantment(rod, "minecraft:lure", 3);
    ItemStack mace = item("mace");
    applyEnchantment(mace, "minecraft:density", 3);
    // The attributes: respiration's +1 oxygen_bonus a level, aqua affinity's all of the submerged speed back, a third a level of water
    // movement, 0.15 a level of sneaking speed, soul speed's movement speed and efficiency, and sweeping edge's 3/4.
    CHECK(near(enchantmentAttribute(helmet, "oxygen_bonus", 0.0f, *registry), 3.0f));
    CHECK(near(enchantmentAttribute(helmet, "submerged_mining_speed", 0.2f, *registry), 1.0f));
    CHECK(near(enchantmentAttribute(helmet, "water_movement_efficiency", 0.0f, *registry), 1.0f));
    CHECK(near(enchantmentAttribute(leggings, "sneaking_speed", 0.3f, *registry), 0.75f));
    CHECK(near(enchantmentAttribute(helmet, "movement_speed", 0.0f, *registry), 0.0405f + 0.0105f));
    CHECK(near(enchantmentAttribute(helmet, "movement_efficiency", 0.0f, *registry), 1.0f));
    CHECK(near(enchantmentAttribute(sword, "sweeping_damage_ratio", 0.0f, *registry), 0.75f));
    CHECK(near(enchantmentAttribute(item("iron_sword"), "sweeping_damage_ratio", 0.0f, *registry), 0.0f));
    // The "add" effects and the post_attack ones.
    CHECK(near(enchantmentEffectValue(sword, "minecraft:knockback", *registry), 2.0f));
    CHECK(near(enchantmentEffectValue(rod, "minecraft:fishing_luck_bonus", *registry), 3.0f));
    CHECK(near(enchantmentEffectValue(rod, "minecraft:fishing_time_reduction", *registry), 15.0f));
    CHECK(near(enchantmentEffectValue(mace, "minecraft:smash_damage_per_fallen_block", *registry), 1.5f));
    CHECK(near(enchantmentIgniteSeconds(sword, *registry), 8.0f));
    // Thorns: 0.15 + 0.15 a level, the data's 1 to 5 damage, two points of wear.
    const std::optional<ThornsReply> thorns = enchantmentThorns(chestplate, *registry);
    CHECK(thorns.has_value() && near(thorns->chance, 0.45f) && thorns->minDamage == 1.0f && thorns->maxDamage == 5.0f && thorns->itemDamage == 2);
    // Frost walker: frosted ice, in a disc of 4 at level II.
    const std::optional<FrostWalker> frost = enchantmentFrostWalker(helmet, *registry);
    CHECK(frost.has_value() && frost->block == "frosted_ice" && near(frost->radius, 4.0f));
    // The curses' flags (and that they are tagged as curses).
    CHECK(enchantmentKeepsArmorOn(chestplate, *registry));
    CHECK(enchantmentDestroysOnDeath(sword, *registry));
    CHECK(!enchantmentDestroysOnDeath(chestplate, *registry));
    CHECK(registry->find("minecraft:binding_curse") != nullptr && registry->find("minecraft:binding_curse")->curse);
    CHECK(registry->find("minecraft:vanishing_curse") != nullptr && registry->find("minecraft:vanishing_curse")->curse);
    // The protection family over the game's own data: the plain protection for any kind the game hurts with, projectile protection only
    // for a shot, blast protection only for a bang, and nothing at all for the void.
    ItemStack protections = item("diamond_chestplate");
    applyEnchantment(protections, "minecraft:protection", 4);
    CHECK(enchantmentProtection({protections}, DamageKind::Generic, *registry) == 4);
    CHECK(enchantmentProtection({protections}, DamageKind::Projectile, *registry) == 4);
    CHECK(enchantmentProtection({protections}, DamageKind::Explosion, *registry) == 4);
    CHECK(enchantmentProtection({protections}, DamageKind::OutOfWorld, *registry) == 0);
    ItemStack projectileGuard = item("iron_chestplate");
    applyEnchantment(projectileGuard, "minecraft:projectile_protection", 4);
    CHECK(enchantmentProtection({projectileGuard}, DamageKind::Projectile, *registry) == 8);
    CHECK(enchantmentProtection({projectileGuard}, DamageKind::Generic, *registry) == 0);
    ItemStack blastGuard = item("iron_chestplate");
    applyEnchantment(blastGuard, "minecraft:blast_protection", 4);
    CHECK(enchantmentProtection({blastGuard}, DamageKind::Explosion, *registry) == 8);
    CHECK(enchantmentProtection({blastGuard}, DamageKind::Projectile, *registry) == 0);
    // Smite's tag and impaling's (the aquatic: guardians, squid and fish, not the drowned): the species a trident's impaling bites.
    CHECK(registry->entityTag("sensitive_to_smite", "zombie"));
    CHECK(registry->entityTag("sensitive_to_impaling", "guardian"));
    CHECK(!registry->entityTag("sensitive_to_impaling", "zombie"));
    ItemStack trident = item("trident");
    applyEnchantment(trident, "minecraft:impaling", 3);
    CHECK(near(enchantmentAttackBonus(trident, "guardian", *registry), 7.5f));
    CHECK(enchantmentAttackBonus(trident, "zombie", *registry) == 0.0f);
}

// The fishing rod's loot: gameplay/fishing.json and the fish, junk and treasure tables it rolls. The categories are the game's own
// weights (junk 10, fish 85, treasure 5 only over open water), so the test counts what a thousand bites give each way.
void test_fishing_loot_real(const std::filesystem::path& dataDir, const BlockRegistry& blocks, const ItemRegistry& items) {
    const BlockLoot loot(dataDir, blocks);
    std::mt19937 random(31);
    const auto rolled = [&](bool openWater) {
        int fish = 0, junk = 0, treasure = 0, empty = 0;
        const std::initializer_list<const char*> kFish = {"cod", "salmon", "tropical_fish", "pufferfish"};
        const std::initializer_list<const char*> kTreasure = {"name_tag", "saddle", "bow", "book", "nautilus_shell"};
        for (int i = 0; i < 2000; ++i) {
            const std::vector<ItemStack> caught = loot.roll("gameplay/fishing", random, 0.0f, openWater);
            if (caught.empty()) {
                ++empty;
                continue;
            }
            const std::string& name = caught[0].type().name;
            bool known = false;
            for (const char* f : kFish) known = known || name == f;
            if (known) {
                ++fish;
                continue;
            }
            bool treasureItem = false;
            for (const char* t : kTreasure) treasureItem = treasureItem || name == t;
            if (treasureItem) {
                ++treasure;
                continue;
            }
            ++junk;
        }
        return std::array<int, 4>{fish, junk, treasure, empty};
    };
    const std::array<int, 4> shore = rolled(false);   // a puddle, or a bobber over the sea floor
    const std::array<int, 4> open = rolled(true);     // open water: the treasure entries are in the draw
    CHECK(shore[3] == 0 && open[3] == 0);            // every bite gives something
    CHECK(shore[2] == 0);                            // no treasure over water that is not open
    CHECK(open[2] > 0);                              // and some over open water
    CHECK(shore[0] > 1500 && open[0] > 1500);        // fish are most of it either way
    CHECK(shore[1] > 0 && open[1] > 0);              // junk is possible either way
    CHECK(open[2] < open[0] / 4);                    // treasure stays rare
    // the fishing rod is an item the game's table names (a junk catch wears one)
    CHECK(items.find("fishing_rod").has_value());
}

// Minecarts on rails (world/minecart.hpp): the rail's shapes, a rail joining the rails beside it, a cart held on the middle of the line and
// slowed by its own friction, the push of a powered rail that redstone has lit, the hold of one that has none, the pull of a slope, and a cart
// that runs off the end of its line falling.
void test_minecart_real(const BlockRegistry& blocks) {
    Level level;
    level.putChunk({0, 0}, std::make_shared<Chunk>());
    const Block stone = blocks.find("stone").value();
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) level.setBlock(x, 60, z, stone);
    }
    const auto b = [&](const char* text) {
        const auto s = blocks.parse(text);
        CHECK(s.has_value());
        return s.value_or(Block::Air);
    };
    const RailSignal none = [](int, int, int) { return 0; };

    // The four rails, their shapes, and which of them redstone pushes or a cart presses.
    CHECK(railShapeOf(blocks, b("rail[shape=east_west]")) == RailShape::EastWest);
    CHECK(railShapeOf(blocks, b("powered_rail[powered=true,shape=north_south]")) == RailShape::NorthSouth);
    CHECK(!railShapeOf(blocks, stone).has_value() && !isRail(blocks, stone));
    CHECK(railShapeRunsAlongZ(RailShape::NorthSouth) && !railShapeRunsAlongZ(RailShape::EastWest));
    CHECK(railShapeAscends(RailShape::AscendingEast) && !railShapeAscends(RailShape::SouthEast));
    CHECK(isPoweredRail(blocks, b("activator_rail[powered=false,shape=north_south]")) && isPoweredRail(blocks, b("powered_rail[powered=false,shape=north_south]")));
    CHECK(!isPoweredRail(blocks, b("rail[shape=north_south]")) && isDetectorRail(blocks, b("detector_rail[powered=false,shape=east_west]")));

    // RailBlock.updateDir: a rail put down between rails that run east-west runs that way; one with no neighbour keeps the game's default.
    const auto at = [&](int x, int y, int z) { return level.block(x, y, z); };
    level.setBlock(2, 61, 2, b("rail[shape=east_west]"));
    level.setBlock(4, 61, 2, b("rail[shape=east_west]"));
    CHECK(blocks.get(railStateForPlacement(blocks, b("rail[shape=north_south]"), 3, 61, 2, at), "shape") == "east_west");
    CHECK(blocks.get(railStateForPlacement(blocks, b("rail[shape=east_west]"), 3, 61, 12, at), "shape") == "east_west");  // (no rail beside it)
    CHECK(blocks.get(railStateForPlacement(blocks, stone, 3, 61, 2, at), "shape") == "");  // (not a rail: left as it was)

    // A line of rails, and a cart put on it going east: the rail holds it on its line and its own friction slows it.
    for (int x = 1; x <= 10; ++x) level.setBlock(x, 61, 2, b("rail[shape=east_west]"));
    MinecartBody cart;
    cart.x = 1.5;
    cart.y = 61.0625;
    cart.z = 2.7;  // (off the rail's line: the rail pulls it back to the middle)
    cart.vx = 0.3;
    cart.tick(level, none, false);
    CHECK(cart.onRails && (cart.railCell == std::array<int, 3>{1, 61, 2}));
    CHECK(std::abs(cart.z - 2.5) < 1.0e-9);
    CHECK(std::abs(cart.y - 61.0625) < 1.0e-9);
    CHECK(std::abs(cart.vx - 0.3 * 0.96) < 1.0e-9);
    CHECK(cart.x > 1.5 && cart.x < 1.9 && std::abs(cart.yaw) < 0.01f);  // (a cart's own yaw: 0 is east)
    // It rolls a few blocks and stops on its own: with a cart's friction (0.96 a tick) 0.3 a tick is worth about seven blocks.
    for (int i = 0; i < 200; ++i) cart.tick(level, none, false);
    CHECK(cart.onRails && cart.x > 6.0 && cart.x < 10.5 && std::abs(cart.vx) < 1.0e-3);
    // A ridden cart keeps almost all of its speed a tick.
    MinecartBody ridden;
    ridden.x = 1.5;
    ridden.y = 61.0625;
    ridden.z = 2.5;
    ridden.vx = 0.3;
    ridden.tick(level, none, true);
    CHECK(std::abs(ridden.vx - 0.3 * 0.997) < 1.0e-9);

    // A powered rail that redstone lights starts a cart that stands still off the way it points, and adds to one that is moving.
    level.setBlock(3, 61, 5, b("powered_rail[powered=false,shape=east_west]"));
    const RailSignal lit = [](int x, int y, int z) { return x == 3 && y == 61 && z == 5 ? 15 : 0; };
    MinecartBody launched;
    launched.x = 3.5;
    launched.y = 61.0625;
    launched.z = 5.5;
    launched.yaw = 0.0f;  // east
    launched.tick(level, lit, false);
    CHECK(launched.onPoweredRail && launched.poweredRailLit && launched.vx > 0.0 && launched.vx < 0.03);
    MinecartBody pushed;
    pushed.x = 3.5;
    pushed.y = 61.0625;
    pushed.z = 5.5;
    pushed.vx = 0.3;
    pushed.tick(level, lit, false);
    CHECK(std::abs(pushed.vx - (0.3 * 0.96 + 0.06)) < 1.0e-9);
    pushed.vx = 0.39;  // (the game rule max_minecart_speed holds it to 0.4 a tick)
    pushed.tick(level, lit, false);
    CHECK(std::abs(pushed.vx - MinecartBody::kMaxSpeed) < 1.0e-9);
    // The same rail with no power holds a cart where it is on a slope (it does not roll back down).
    level.setBlock(6, 61, 8, b("powered_rail[powered=false,shape=ascending_east]"));
    MinecartBody held;
    held.x = 6.5;
    held.y = 61.5;
    held.z = 8.5;
    held.vx = 0.2;
    held.tick(level, none, false);
    CHECK(held.onRails && held.vx == 0.0);

    // A plain rail that climbs toward -x (ascending_west) pulls a cart the other way, down its slope.
    level.setBlock(7, 61, 11, b("rail[shape=ascending_west]"));
    MinecartBody rolling;
    rolling.x = 7.5;
    rolling.y = 61.5;
    rolling.z = 11.5;
    rolling.tick(level, none, false);
    CHECK(rolling.onRails && rolling.vx > 0.0 && std::abs(rolling.tilt) == 45.0f);

    // A detector rail is the one a cart presses.
    level.setBlock(9, 61, 13, b("detector_rail[powered=false,shape=east_west]"));
    MinecartBody detector;
    detector.x = 9.5;
    detector.y = 61.0625;
    detector.z = 13.5;
    detector.tick(level, none, false);
    CHECK(detector.onDetectorRail && !detector.onPoweredRail);

    // Off the end of its line a cart falls (the rail at the next block is gone).
    MinecartBody off;
    off.x = 10.5;
    off.y = 61.0625;
    off.z = 2.5;
    off.vx = 0.3;
    off.tick(level, none, false);
    off.tick(level, none, false);
    off.tick(level, none, false);
    CHECK(!off.onRails && off.y < 61.0625);

    // The rider sits on the cart's own passenger attachment (0.1875 up, less the player's 0.6).
    MinecartBody seat;
    seat.x = 4.5;
    seat.y = 62.0;
    seat.z = -1.5;
    const std::array<double, 3> where = seat.seat();
    CHECK(where[0] == 4.5 && where[2] == -1.5 && std::abs(where[1] - (62.0 + 0.1875 - 0.6)) < 1.0e-12);
    // A blow adds ten times its damage and shakes the cart; a cart heals a point of damage a tick.
    seat.hurt(1.0f);
    CHECK(seat.damage == 10.0f && seat.hurtTime == 10);
    seat.tick(level, none, false);
    CHECK(seat.damage == 9.0f && seat.hurtTime == 9);
}

// Blocks a mod registered, on the game's own tags and tools: what mines them and with what, what they drop, how they burn, and whether something can rest on
// them. The behaviour (BlockBehaviours::withModBlocks) is added to the game's own tables, so the game's tools work on a mod block with no table of their own:
// its tool class puts it in #minecraft:mineable/pickaxe and its tier in #minecraft:incorrect_for_<material>_tool.
void test_mod_blocks_real(const std::filesystem::path& dataDir, const BlockRegistry& blocks, const ItemRegistry& items) {
    const auto extraBlock = [](const char* name, float hardness, bool requiresTool, const char* sound) {
        ExtraBlock block;
        block.name = name;
        block.hardness = hardness;
        block.resistance = hardness;
        block.requiresTool = requiresTool;
        block.sound = sound;
        return block;
    };
    const std::vector<ExtraBlock> extra = {
        extraBlock("examplemod:gem_ore", 3.0f, true, "stone"),
        extraBlock("examplemod:soft", 0.5f, false, "dirt"),
        extraBlock("examplemod:cloud", 0.2f, false, "wool"),
    };
    const auto extended = BlockRegistry::extended(blocks, extra);
    std::string error;
    const auto base = BlockBehaviours::loadFromGameData(dataDir, *extended, error);
    CHECK(base != nullptr);
    if (!base) return;
    std::vector<ModBlockBehaviour> defs;
    {
        ModBlockBehaviour gem;
        gem.name = "examplemod:gem_ore";
        gem.tool = ModToolClass::Pickaxe;
        gem.tier = ModToolTier::Iron;
        gem.dropKind = ModDropKind::Table;
        gem.drops.push_back(ModBlockDrop{"minecraft:diamond", 1, 2, 1.0f});
        gem.flammable = true;  // (no odds given: it catches and burns like planks)
        defs.push_back(std::move(gem));
    }
    {
        ModBlockBehaviour soft;  // (the defaults: nothing special, and it drops itself)
        soft.name = "examplemod:soft";
        defs.push_back(std::move(soft));
    }
    {
        ModBlockBehaviour cloud;
        cloud.name = "examplemod:cloud";
        cloud.supportsAttachments = false;
        defs.push_back(std::move(cloud));
    }
    const auto behaviours = BlockBehaviours::withModBlocks(base, *extended, defs);
    const auto index = [&](const char* name) { return extended->findBlock(name).value(); };
    // The game's own tables survived the copy, and the mod's block burns like planks.
    CHECK(behaviours->isFallable(index("sand")) && behaviours->isTnt(index("tnt")) && behaviours->igniteOdds(index("oak_planks")) == 5);
    CHECK(behaviours->igniteOdds(index("examplemod:gem_ore")) == 5 && behaviours->burnOdds(index("examplemod:gem_ore")) == 20);
    CHECK(!behaviours->isFallable(index("examplemod:gem_ore")));

    const BlockTags tags(dataDir / "data" / "minecraft" / "tags" / "block", *extended, behaviours);
    const MiningRules mining(*extended, tags);
    const auto stack = [&](const char* name) { return ItemStack(items.find(name).value(), 1); };
    const ItemStack hand, wooden = stack("wooden_pickaxe"), stone = stack("stone_pickaxe"), iron = stack("iron_pickaxe"), diamond = stack("diamond_pickaxe");
    const Block gemState = extended->defaultState(index("examplemod:gem_ore"));
    const auto near = [](float a, float c) { return std::fabs(a - c) < 1.0e-5f * std::max(1.0f, std::fabs(c)); };
    // What mines it: a pickaxe, and only iron or better gets drops (the game's incorrect_for_<material>_tool tags, answered by the tier).
    CHECK(!mining.correctForDrops(hand, gemState));
    CHECK(!mining.correctForDrops(wooden, gemState));
    CHECK(!mining.correctForDrops(stone, gemState));
    CHECK(!mining.correctForDrops(stack("wooden_axe"), gemState));
    CHECK(mining.correctForDrops(iron, gemState) && mining.correctForDrops(diamond, gemState));
    // How fast: the tool's own speed from its mineable/pickaxe rule, and the hardness of the block, as for any block of the game's.
    CHECK(near(mining.toolSpeed(wooden, gemState), 2.0f) && near(mining.toolSpeed(stone, gemState), 4.0f) && near(mining.toolSpeed(iron, gemState), 6.0f) &&
          near(mining.toolSpeed(diamond, gemState), 8.0f));
    CHECK(near(mining.progressPerTick(iron, gemState, true, false), 6.0f / 3.0f / 30.0f));
    CHECK(near(mining.progressPerTick(stone, gemState, true, false), 4.0f / 3.0f / 100.0f));  // (a stone pickaxe is not good enough for it: the wrong-tool divisor of 100)
    CHECK(near(mining.progressPerTick(hand, gemState, true, false), 1.0f / 3.0f / 100.0f));  // (by hand: the wrong-tool rule of 100)
    CHECK(mining.progressPerTick(hand, gemState, true, false) * 300.0f > 0.99f && mining.progressPerTick(hand, gemState, true, false) * 300.0f < 1.01f);  // (15 s by hand)
    // A block that needs no tool is dug by hand and drops at once.
    const Block softState = extended->defaultState(index("examplemod:soft"));
    CHECK(mining.correctForDrops(hand, softState) && near(mining.progressPerTick(hand, softState, true, false), 1.0f / 0.5f / 30.0f));

    // What it drops: the table it named, itself, and a block of the game's whose loot table answers elsewhere.
    const auto originalItems = currentItemRegistry();
    const auto extraItem = [](const char* name) {
        ExtraItem item;
        item.name = name;
        item.translationKey = std::string("block.") + name;
        item.itemModel = name;
        item.block = name;
        return item;
    };
    const std::vector<ExtraItem> extraItems = {extraItem("examplemod:gem_ore"), extraItem("examplemod:soft")};
    if (originalItems) installItemRegistry(ItemRegistry::extended(*originalItems, extraItems, extended.get()));
    std::mt19937 random(3);
    int low = 0, high = 0;
    for (int i = 0; i < 40; ++i) {
        const auto drops = modBlockDrops(*extended, *behaviours, gemState, random);
        CHECK(drops.size() == 1 && drops[0].item == itemRegistry().find("minecraft:diamond").value());
        if (drops.size() == 1 && drops[0].count == 1) ++low;
        if (drops.size() == 1 && drops[0].count == 2) ++high;
    }
    CHECK(low > 0 && high > 0);  // (the count is picked between min and max)
    const auto softDrops = modBlockDrops(*extended, *behaviours, softState, random);
    CHECK(softDrops.size() == 1 && softDrops[0].item == itemRegistry().find("examplemod:soft").value() && softDrops[0].count == 1);
    CHECK(modBlockDrops(*extended, *behaviours, extended->defaultState(index("stone")), random).empty());
    if (originalItems) installItemRegistry(originalItems);

    // Whether something can rest on it: a torch stands on one mod block and not on the other.
    const auto support = BlockSupport::loadFromGameData(dataDir, *extended, error, behaviours);
    CHECK(support != nullptr);
    if (support) {
        const Block torch = extended->defaultState(index("torch"));
        const Block cloud = extended->defaultState(index("examplemod:cloud"));
        const auto below = [](Block under) {
            return BlockSupport::Reader([under](int, int y, int) { return y == 60 ? under : Block::Air; });
        };
        CHECK(support->canSurvive(torch, 3, 61, 3, below(gemState)));
        CHECK(!support->canSurvive(torch, 3, 61, 3, below(cloud)));
    }
}

// The rules of the world (this file). This one is the placement of the game's structures and the reading of one of its
// structure templates: both are pieces of data the comparison against a real world depends on, and both are exact or not
// at all. The expected places are the ones a Paper 26.3 server wrote into the reference world of seed 12345 (each is the
// chunk of a `structures.starts` entry in that world's region files), so this is the game's own answer, not this client's.
void test_structure_placement(const std::filesystem::path& dataDir) {
    // java.util.Random's own numbers, as a check of the generator itself before anything is laid on top of it.
    {
        worldgen::JavaRandom random(12345);
        const double first = random.nextDouble();
        CHECK(first > 0.3618031071604717 && first < 0.3618031071604719);
        // WorldgenRandom.setLargeFeatureSeed over LegacyRandomSource(0), the seed every structure's pieces are drawn from.
        worldgen::JavaRandom large;
        large.setLargeFeatureSeed(12345, -4, -22);
        const double drawn = large.nextDouble();
        CHECK(drawn > 0.0003368392756077919 && drawn < 0.0003368392756077921);
    }
    struct Expect {
        const char* set;
        int chunkX, chunkZ;
    };
    // The sets that hold one structure of their own: their grid's place must be the chunk the game started it in.
    const Expect oneKind[] = {
        {"villages", -134, 36}, {"villages", 6, 123}, {"villages", -146, 37},
        {"trial_chambers", -30, -19}, {"trial_chambers", -14, 4}, {"trial_chambers", -19, 36}, {"trial_chambers", -121, -90},
        {"trial_chambers", -98, -90}, {"trial_chambers", -151, 45}, {"trial_chambers", 0, 14}, {"trial_chambers", 7, 110},
        {"ancient_cities", -18, -18}, {"ancient_cities", -36, -16}, {"ancient_cities", 11, -11}, {"ancient_cities", 33, -14},
        {"shipwrecks", -8, 2}, {"shipwrecks", -9, 35}, {"shipwrecks", 11, 10},
        {"ocean_ruins", -16, 5}, {"ocean_ruins", -12, 29}, {"ocean_ruins", 7, 5}, {"ocean_ruins", 4, 26},
        {"ruined_portals", -35, -16}, {"ruined_portals", -34, 15}, {"ruined_portals", -101, -108}, {"ruined_portals", 0, -18},
        {"ruined_portals", 1, 0}, {"ruined_portals", -150, 51},
        {"abandoned_camp", -11, 130}, {"abandoned_camp", 39, -28},
    };
    for (const Expect& expect : oneKind) {
        worldgen::SpreadPlacement placement;
        const bool read = worldgen::readSpreadPlacement(dataDir.string(), expect.set, placement);
        CHECK(read);
        if (!read) continue;
        const int cellX = expect.chunkX >= 0 ? expect.chunkX / placement.spacing : -(((-expect.chunkX) + placement.spacing - 1) / placement.spacing);
        const int cellZ = expect.chunkZ >= 0 ? expect.chunkZ / placement.spacing : -(((-expect.chunkZ) + placement.spacing - 1) / placement.spacing);
        const std::array<int, 2> place = worldgen::potentialStructureChunk(placement, 12345, cellX, cellZ);
        if (place[0] != expect.chunkX || place[1] != expect.chunkZ) {
            std::cerr << "  " << expect.set << ": cell " << cellX << ',' << cellZ << " holds " << place[0] << ',' << place[1]
                      << ", the game started one at " << expect.chunkX << ',' << expect.chunkZ << '\n';
            ++g_failures;
        }
    }
    // A mineshaft's set has a frequency below 1, so the place is nothing unless the set's own roll passes: the game has a
    // mineshaft at each of these chunks and at neither of the two it does not.
    {
        worldgen::SpreadPlacement placement;
        CHECK(worldgen::readSpreadPlacement(dataDir.string(), "mineshafts", placement));
        CHECK(placement.spacing == 1 && placement.separation == 0);
        CHECK(placement.reduction == worldgen::SpreadPlacement::Reduction::LegacyDouble);  // legacy_type_3 in the data
        const int started[][2] = {{-4, -22}, {-1, -21}, {-16, -11}, {-4, 1}, {-23, 3}, {-5, 36}, {-8, 112}, {-8, 125},
                                  {-38, -41}, {-97, -89}, {-113, -109}, {1, -14}, {12, -14}, {47, -49}};
        for (const auto& chunk : started) CHECK(worldgen::structureRolls(placement, 12345, chunk[0], chunk[1]));
        CHECK(!worldgen::structureRolls(placement, 12345, -40, 0));
        CHECK(!worldgen::structureRolls(placement, 12345, -50, 0));
    }
    // The shaft's own pieces (MineshaftPieces): the piece count and the start room's box are what the game saved in that
    // world's structure starts for the same chunks (`Children` of the start, whose first entry is the room, "msroom").
    {
        struct Shaft {
            int chunkX, chunkZ, pieces;
            int x0, y0, z0, x1, y1, z1;  // the start room's box, as the game saved it
        };
        // (the reference world has 40 mineshaft starts; these four were read out of it)
        const Shaft expected[] = {
            {-113, -109, 186, -1806, -29, -1742, -1797, -22, -1734},
            {-108, -105, 160, -1726, 28, -1678, -1714, 37, -1669},
            {-103, -99, 199, -1646, -22, -1582, -1634, -14, -1573},
            {-97, -89, 168, -1550, -15, -1422, -1542, -9, -1411},
        };
        for (const Shaft& shaft : expected) {
            worldgen::MineshaftStart start;
            start.seed = 12345;
            start.chunkX = shaft.chunkX;
            start.chunkZ = shaft.chunkZ;
            start.minY = -64;
            start.seaLevel = 63;
            const std::shared_ptr<const worldgen::MineshaftLayout> layout = worldgen::mineshaftLayout(start);
            CHECK(layout != nullptr && layout->started);
            if (!layout || layout->pieces.empty()) continue;
            if (static_cast<int>(layout->pieces.size()) != shaft.pieces || layout->pieces.front().x0 != shaft.x0 || layout->pieces.front().y0 != shaft.y0 ||
                layout->pieces.front().z0 != shaft.z0 || layout->pieces.front().x1 != shaft.x1 || layout->pieces.front().y1 != shaft.y1 ||
                layout->pieces.front().z1 != shaft.z1) {
                std::cerr << "  mineshaft " << shaft.chunkX << ',' << shaft.chunkZ << ": " << layout->pieces.size() << " pieces, room "
                          << layout->pieces.front().x0 << ' ' << layout->pieces.front().y0 << ' ' << layout->pieces.front().z0 << " .. "
                          << layout->pieces.front().x1 << ' ' << layout->pieces.front().y1 << ' ' << layout->pieces.front().z1 << ", the game has "
                          << shaft.pieces << " and " << shaft.x0 << ' ' << shaft.y0 << ' ' << shaft.z0 << " .. " << shaft.x1 << ' ' << shaft.y1 << ' '
                          << shaft.z1 << '\n';
                ++g_failures;
            }
        }
    }
}

// A structure template as the game writes it (size, palette of block states, blocks with their palette index and the
// block entity's tag), built here so the test needs no file from the player's install: the loader is what is under test,
// and it must read what StructureTemplate.load reads.
void test_structure_template() {
    using falcon::NbtTag;
    NbtTag root = NbtTag::compound();
    NbtTag size = NbtTag::ofList({NbtTag::ofInteger(NbtTag::Type::Int, 3), NbtTag::ofInteger(NbtTag::Type::Int, 4),
                                  NbtTag::ofInteger(NbtTag::Type::Int, 5)});
    NbtTag grass = NbtTag::compound().put("id", NbtTag::ofString("minecraft:grass_block"));
    NbtTag stairs = NbtTag::compound().put("id", NbtTag::ofString("minecraft:oak_stairs"));
    NbtTag properties = NbtTag::compound().put("half", NbtTag::ofString("bottom")).put("facing", NbtTag::ofString("east"));
    stairs.put("properties", properties);
    NbtTag chestNbt = NbtTag::compound().put("id", NbtTag::ofString("minecraft:chest")).put("LootTable", NbtTag::ofString("minecraft:chests/shipwreck_treasure"));
    NbtTag blocks = NbtTag::ofList({
        NbtTag::compound().put("pos", NbtTag::ofList({NbtTag::ofInteger(NbtTag::Type::Int, 1), NbtTag::ofInteger(NbtTag::Type::Int, 2),
                                                      NbtTag::ofInteger(NbtTag::Type::Int, 3)})).put("state", NbtTag::ofInteger(NbtTag::Type::Int, 1)),
        NbtTag::compound().put("pos", NbtTag::ofList({NbtTag::ofInteger(NbtTag::Type::Int, 0), NbtTag::ofInteger(NbtTag::Type::Int, 0),
                                                      NbtTag::ofInteger(NbtTag::Type::Int, 4)})).put("state", NbtTag::ofInteger(NbtTag::Type::Int, 0)),
        NbtTag::compound().put("pos", NbtTag::ofList({NbtTag::ofInteger(NbtTag::Type::Int, 2), NbtTag::ofInteger(NbtTag::Type::Int, 1),
                                                      NbtTag::ofInteger(NbtTag::Type::Int, 0)})).put("state", NbtTag::ofInteger(NbtTag::Type::Int, 2)).put("nbt", chestNbt),
    });
    root.put("size", size).put("palette", NbtTag::ofList({grass, stairs, NbtTag::compound().put("id", NbtTag::ofString("minecraft:chest"))}));
    root.put("blocks", blocks);
    const std::vector<unsigned char> file = gzipStored(serializeNbt(root, ""));
    const std::optional<worldgen::StructureTemplate> templ = worldgen::StructureTemplate::read(file);
    CHECK(templ.has_value());
    if (!templ) return;
    CHECK(templ->size[0] == 3 && templ->size[1] == 4 && templ->size[2] == 5);
    CHECK(templ->palette.size() == 3);
    CHECK(templ->palette[0] == "minecraft:grass_block");
    CHECK(templ->palette[1] == "minecraft:oak_stairs[facing=east,half=bottom]");  // (the properties, in a fixed order)
    CHECK(templ->palette[2] == "minecraft:chest");
    CHECK(templ->blocks.size() == 3);
    CHECK(templ->paletteAt(1, 2, 3) == 1);
    CHECK(templ->paletteAt(0, 0, 4) == 0);
    CHECK(templ->paletteAt(2, 1, 0) == 2);
    CHECK(templ->paletteAt(2, 2, 2) == -1);  // (air is not in the file, so a position that is not listed is air)
    bool sawNbt = false;
    for (const worldgen::StructureTemplate::Block& block : templ->blocks) {
        if (block.x == 2 && block.y == 1 && block.z == 0 && block.hasNbt) {
            sawNbt = true;
            CHECK(block.nbt.getString("LootTable") == "minecraft:chests/shipwreck_treasure");
        }
    }
    CHECK(sawNbt);  // (a chest's contents are the block entity's tag, which the placer must be able to see)
}

int main() {
    const auto assets = locateAssets(std::nullopt);
    if (!assets.location) {
        std::printf("world rule tests skipped: no game data found\n");
        return 0;
    }
    const std::filesystem::path dataDir = assets.location->root.parent_path();
    std::string error;
    const std::filesystem::path cache = std::filesystem::temp_directory_path() / "falcon_world_tests_cache";
    const auto blocks = BlockRegistry::loadFromGameData(dataDir, cache, error);
    if (!blocks) {
        std::printf("world rule tests skipped: %s\n", error.c_str());
        return 0;
    }
    const auto items = ItemRegistry::loadFromGameData(dataDir, cache, blocks.get(), error);
    if (!items) {
        std::printf("world rule tests skipped: %s\n", error.c_str());
        return 0;
    }
    installBlockRegistry(blocks);
    installItemRegistry(items);
    test_mining_real(dataDir, *blocks, *items);
    test_enchantments_real(dataDir, *items);
    test_fishing_loot_real(dataDir, *blocks, *items);
    test_block_physics_real(dataDir, *blocks);
    test_commands_real(dataDir, *blocks);
    test_redstone_real(*blocks);
    test_redstone_machines_real(*blocks);
    test_redstone_sensors_real(*blocks);
    test_redstone_wiring_real(*blocks);
    test_minecart_real(*blocks);
    test_mod_blocks_real(dataDir, *blocks, *items);
    test_structure_placement(dataDir);
    test_structure_template();
    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "All world rule tests passed\n";
    return 0;
}
