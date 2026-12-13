#pragma once

#include "falcon/world/item_stack.hpp"
#include "falcon/world/potions.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace falcon {

// What an ingredient of a recipe accepts: a set of items (one item, a list, or an item tag already resolved).
// A default ingredient accepts nothing and stands for an empty cell of a shaped recipe's pattern.
struct Ingredient {
    std::vector<std::uint16_t> items;  // sorted item ids
    [[nodiscard]] bool empty() const { return items.empty(); }
    [[nodiscard]] bool test(Item item) const { return std::binary_search(items.begin(), items.end(), itemId(item)); }
};

// The crafting grid as a recipe sees it: the part of the grid that holds items, cut to its bounding box (the game's
// CraftingInput), row by row. `left` and `top` say where that box sits in the grid.
struct CraftingInput {
    int width = 0;
    int height = 0;
    int left = 0;
    int top = 0;
    int ingredientCount = 0;  // non-empty cells
    std::vector<ItemStack> items;  // width * height

    [[nodiscard]] const ItemStack& at(int x, int y) const { return items[static_cast<std::size_t>(y * width + x)]; }
    // `grid` is gridWidth x gridHeight stacks row by row.
    [[nodiscard]] static CraftingInput fromGrid(int gridWidth, int gridHeight, const std::vector<ItemStack>& grid);
};

struct ShapedRecipe {
    std::string id;
    int width = 0;
    int height = 0;
    std::vector<Ingredient> cells;  // width * height, row by row; an empty ingredient is an empty cell
    bool symmetrical = false;       // the pattern equals its mirror image, so mirroring cannot match anything new
    ItemStack result;
    std::string group;
    int ingredientCount = 0;
    [[nodiscard]] bool matches(const CraftingInput& input) const;
};

struct ShapelessRecipe {
    std::string id;
    std::vector<Ingredient> ingredients;
    ItemStack result;
    std::string group;
    [[nodiscard]] bool matches(const CraftingInput& input) const;
};

// crafting_transmute: one `input` item and one `material` give the result item carrying the input's components
// (a shulker box or bundle being dyed).
struct TransmuteRecipe {
    std::string id;
    Ingredient input;
    Ingredient material;
    Item result = Item::Air;
    [[nodiscard]] bool matches(const CraftingInput& input) const;
};

// smelting (a furnace), blasting (a blast furnace: ores and metal), smoking (a smoker: food) and campfire cooking (a campfire) : one ingredient cooked into one
// result. No block entity of Falcon's is a campfire, so a campfire recipe is in the table and is found by findCooking, and nothing cooks in a campfire yet.
enum class CookingKind : std::uint8_t { Smelting, Blasting, Smoking, Campfire };
struct CookingRecipe {
    std::string id;
    CookingKind kind = CookingKind::Smelting;
    Ingredient ingredient;
    ItemStack result;
    int cookingTime = 200;     // ticks a furnace takes (a blast furnace and a smoker go through it twice as fast, see AbstractFurnaceBlockEntity)
    float experience = 0.0f;   // what the player gets for one result when taking it out
};

// ---------------------------------------------------------------------------------------------------------------
// What the mods add (game/mod_registration.hpp)
//
// A mod names things the way it does in its own code: an item as "minecraft:stick" or "examplemod:ruby", a tag as "#minecraft:planks". The names are looked up
// in the item registry (ItemRegistry::find) when the recipes are made, so a mod never holds an item id.

// The items one cell takes, any one of them.
using ExtraIngredient = std::vector<std::string>;

// A shaped recipe: `pattern` rows of key characters, a space for an empty cell ("RR", "RR" for a 2 x 2 block of four of them), and what each character stands
// for. `result` is an item id and `count` how many of it one craft gives.
struct ExtraShapedRecipe {
    std::string id;                       // "examplemod:ruby_block": the mod's namespace stays
    std::vector<std::string> pattern;
    std::vector<std::pair<char, ExtraIngredient>> key;
    std::string result;
    int count = 1;
    std::string group;                    // the recipe book's grouping ("" is fine)
};

// A shapeless recipe: one stack of each of `ingredients`, in any arrangement (a crafting grid holds at most 9).
struct ExtraShapelessRecipe {
    std::string id;
    std::vector<ExtraIngredient> ingredients;
    std::string result;
    int count = 1;
    std::string group;
};

// A cooking recipe: the furnace (Smelting), the blast furnace (Blasting), the smoker (Smoking) or a campfire (Campfire).
struct ExtraCookingRecipe {
    std::string id;
    CookingKind kind = CookingKind::Smelting;
    ExtraIngredient ingredient;
    std::string result;
    int count = 1;
    int cookingTime = 200;
    float experience = 0.0f;
};

// A brewing recipe (world/potions.hpp): a bottle of `input` holding `inputPotion` and one of `reagent` make a bottle of `output` holding `outputPotion`. The potion
// ids have no namespace ("water", "awkward", "strength"); a potion the game does not have can still be brewed into, but its bottle is then only named by its id.
struct ExtraBrewingRecipe {
    std::string id;
    std::string input = "minecraft:potion";   // potion, splash_potion or lingering_potion
    std::string inputPotion;
    ExtraIngredient reagent;
    std::string output = "minecraft:potion";
    std::string outputPotion;
};

// Everything the mods added to the recipes, gathered from the mods that are loaded when the tables are made.
struct ExtraRecipes {
    std::vector<ExtraShapedRecipe> shaped;
    std::vector<ExtraShapelessRecipe> shapeless;
    std::vector<ExtraCookingRecipe> cooking;
    std::vector<ExtraBrewingRecipe> brewing;
    [[nodiscard]] bool empty() const { return shaped.empty() && shapeless.empty() && cooking.empty() && brewing.empty(); }
    [[nodiscard]] std::size_t size() const { return shaped.size() + shapeless.size() + cooking.size() + brewing.size(); }
};

// The item tags of the game's data (data/minecraft/tags/item), resolved: "#minecraft:planks" -> its items.
class ItemTags {
public:
    // Reads <dataDir>/data/minecraft/tags/item/**.json. Empty (and `error`) if the folder is missing.
    static ItemTags load(const std::filesystem::path& gameDataDir, const ItemRegistry& items, std::string& error);
    // Defines a tag directly (tests).
    void define(const std::string& name, std::vector<std::uint16_t> items);
    // The sorted item ids of a tag ("minecraft:planks" or "planks"); empty for an unknown tag.
    [[nodiscard]] const std::vector<std::uint16_t>& items(std::string_view name) const;
    [[nodiscard]] bool contains(std::string_view name) const;
    // Every tag this table holds, by name without its namespace ("planks", "swords"), sorted (the map's own order).
    [[nodiscard]] std::vector<std::string> names() const;
    // The tags that name this item themselves, by name without the namespace, sorted. An item a tag holds only through a "#other" entry is not
    // in this list: the game's Holder.getTags answers the tags that list a holder, not the ones it is in through another tag.
    [[nodiscard]] std::vector<std::string> directTags(std::uint16_t item) const;
    [[nodiscard]] std::size_t size() const { return tags_.size(); }

private:
    std::map<std::string, std::vector<std::uint16_t>, std::less<>> tags_;
    std::map<std::uint16_t, std::vector<std::string>> direct_;  // item -> the tags that name it in their own values
};

// The result of looking a crafting grid up.
struct CraftingMatch {
    ItemStack result;
    int recipeIndex = -1;
};

class RecipeManager {
public:
    // Reads the crafting recipes (crafting_shaped, crafting_shapeless, crafting_transmute) of
    // <gameDataDir>/data/minecraft/recipe; item tags come from the tag folder. Reading the ~2000 small files takes seconds,
    // so the result is kept in `cacheDir` as one small file (rebuilt when the recipe or tag folders change); a recipe manager
    // made from that cache has no tags() (they are only needed to build the recipes). Null and `error` if there are none.
    [[nodiscard]] static std::shared_ptr<const RecipeManager> loadFromGameData(const std::filesystem::path& gameDataDir,
                                                                               const std::filesystem::path& cacheDir,
                                                                               const ItemRegistry& items, std::string& error);
    // A handful of recipes (planks, sticks, crafting table, torches, dyes) so tests run without the game's files.
    [[nodiscard]] static std::shared_ptr<const RecipeManager> makeMinimal(const ItemRegistry& items);
    // The manager with the mods' recipes after the game's: theirs are tried after every recipe of the game (so a mod cannot silently replace one of the game's),
    // and a recipe that names an item or a tag the tables do not have is dropped, with `dropped` counting it. The item tags are read from `gameDataDir` when a mod
    // recipe names one and the base came from the cache (a cached manager keeps no tags). Recipes made here are never written to the cache: they change with the mods.
    [[nodiscard]] static std::shared_ptr<const RecipeManager> extended(const RecipeManager& base, const ExtraRecipes& extra, const ItemRegistry& items,
                                                                     const std::filesystem::path& gameDataDir, std::size_t& dropped);

    [[nodiscard]] bool isFromGameData() const { return fromGameData_; }
    [[nodiscard]] bool isFromCache() const { return fromCache_; }
    [[nodiscard]] std::size_t recipeCount() const { return shaped_.size() + shapeless_.size() + transmute_.size() + brewing_.size(); }
    [[nodiscard]] const std::vector<ShapedRecipe>& shaped() const { return shaped_; }
    [[nodiscard]] const std::vector<ShapelessRecipe>& shapeless() const { return shapeless_; }
    [[nodiscard]] const std::vector<TransmuteRecipe>& transmute() const { return transmute_; }
    [[nodiscard]] const ItemTags& tags() const { return tags_; }
    [[nodiscard]] const std::vector<CookingRecipe>& cooking() const { return cooking_; }
    // The brewing recipes (data/minecraft/recipe/brewing/*.json): what a bottle and an ingredient make in a brewing stand.
    [[nodiscard]] const std::vector<BrewingRecipe>& brewing() const { return brewing_; }
    // The recipe a furnace of that kind cooks `input` by, or null (RecipeManager.getRecipeFor for a SingleRecipeInput).
    [[nodiscard]] const CookingRecipe* findCooking(CookingKind kind, const ItemStack& input) const;
    // The recipe a brewing stand makes of that bottle and that ingredient, or null; `potion` is what the bottle holds
    // (ItemStack::potion.type, "water" for a bottle that was just filled).
    [[nodiscard]] const BrewingRecipe* findBrewing(Item bottle, std::string_view potion, Item reagent) const {
        return falcon::findBrewing(brewing_, bottle, potion, reagent);
    }
    // Whether some brewing recipe uses this item (BrewingStandBlockEntity.canPlaceItem's ingredient).
    [[nodiscard]] bool isBrewingIngredient(Item reagent) const { return falcon::isBrewingIngredient(brewing_, reagent); }

    // The first recipe that matches the grid (RecipeManager.getRecipeFor): its assembled result.
    [[nodiscard]] std::optional<CraftingMatch> find(const CraftingInput& input) const;

private:
    friend class RecipeBuilder;
    bool fromGameData_ = false;
    bool fromCache_ = false;
    ItemTags tags_;
    std::vector<ShapedRecipe> shaped_;
    std::vector<ShapelessRecipe> shapeless_;
    std::vector<TransmuteRecipe> transmute_;
    std::vector<CookingRecipe> cooking_;
    std::vector<BrewingRecipe> brewing_;
};

// The installed recipes (null until installed; the session loads them on a background thread).
[[nodiscard]] const RecipeManager* recipeManager();
void installRecipeManager(std::shared_ptr<const RecipeManager> manager);
[[nodiscard]] std::shared_ptr<const RecipeManager> currentRecipeManager();

}  // namespace falcon
