#include "falcon/world/recipes.hpp"

#include "falcon/util/log.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <functional>
#include <mutex>
#include <set>

namespace falcon {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

std::string_view stripNamespace(std::string_view name) {
    if (name.substr(0, 10) == "minecraft:") name.remove_prefix(10);
    return name;
}

std::optional<json> readJson(const fs::path& file) {
    std::ifstream in(file);
    if (!in) return std::nullopt;
    json doc = json::parse(in, nullptr, false);
    if (doc.is_discarded()) return std::nullopt;
    return doc;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------
// Tags

void ItemTags::define(const std::string& name, std::vector<std::uint16_t> items) {
    std::sort(items.begin(), items.end());
    items.erase(std::unique(items.begin(), items.end()), items.end());
    const std::string key = std::string(stripNamespace(name));
    for (const std::uint16_t item : items) {
        std::vector<std::string>& tags = direct_[item];
        if (std::find(tags.begin(), tags.end(), key) == tags.end()) tags.push_back(key);
    }
    tags_[key] = std::move(items);
}

const std::vector<std::uint16_t>& ItemTags::items(std::string_view name) const {
    static const std::vector<std::uint16_t> kNone;
    if (!name.empty() && name.front() == '#') name.remove_prefix(1);
    const auto it = tags_.find(stripNamespace(name));
    return it == tags_.end() ? kNone : it->second;
}

bool ItemTags::contains(std::string_view name) const {
    if (!name.empty() && name.front() == '#') name.remove_prefix(1);
    return tags_.find(stripNamespace(name)) != tags_.end();
}

std::vector<std::string> ItemTags::names() const {
    std::vector<std::string> out;
    out.reserve(tags_.size());
    for (const auto& [name, ids] : tags_) {
        (void)ids;
        out.push_back(name);
    }
    return out;
}

std::vector<std::string> ItemTags::directTags(std::uint16_t item) const {
    const auto it = direct_.find(item);
    return it == direct_.end() ? std::vector<std::string>() : it->second;
}

ItemTags ItemTags::load(const fs::path& gameDataDir, const ItemRegistry& items, std::string& error) {
    ItemTags out;
    const fs::path root = gameDataDir / "data" / "minecraft" / "tags" / "item";
    std::error_code ec;
    if (!fs::is_directory(root, ec)) {
        error = "no item tags in " + root.string();
        return out;
    }
    // Raw tag files: name -> the entries ("minecraft:oak_planks", "#minecraft:logs").
    std::map<std::string, std::vector<std::string>> raw;
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file() || it->path().extension() != ".json") continue;
        const auto doc = readJson(it->path());
        if (!doc || !doc->is_object()) continue;
        std::string name = fs::relative(it->path(), root, ec).generic_string();
        name.erase(name.size() - 5);  // ".json"
        std::vector<std::string> values;
        if (const auto v = doc->find("values"); v != doc->end() && v->is_array()) {
            for (const json& e : *v) {
                if (e.is_string()) {
                    values.push_back(e.get<std::string>());
                } else if (e.is_object() && e.contains("id") && e["id"].is_string()) {
                    values.push_back(e["id"].get<std::string>());
                }
            }
        }
        raw[name] = std::move(values);
    }
    std::set<std::string> resolving;
    std::function<const std::vector<std::uint16_t>&(const std::string&)> resolve = [&](const std::string& name) -> const std::vector<std::uint16_t>& {
        static const std::vector<std::uint16_t> kNone;
        if (const auto done = out.tags_.find(name); done != out.tags_.end()) return done->second;
        const auto it = raw.find(name);
        if (it == raw.end() || !resolving.insert(name).second) return kNone;
        std::vector<std::uint16_t> result;
        for (const std::string& entry : it->second) {
            if (!entry.empty() && entry[0] == '#') {
                const std::vector<std::uint16_t>& nested = resolve(std::string(stripNamespace(std::string_view(entry).substr(1))));
                result.insert(result.end(), nested.begin(), nested.end());
            } else if (const auto item = items.find(entry)) {
                result.push_back(itemId(*item));
            }
        }
        resolving.erase(name);
        std::sort(result.begin(), result.end());
        result.erase(std::unique(result.begin(), result.end()), result.end());
        return out.tags_.emplace(name, std::move(result)).first->second;
    };
    for (const auto& [name, values] : raw) {
        (void)values;
        resolve(name);
    }
    // What each tag names itself (an entry that is not a "#other"): the answer to "which tags is this item in", as the game's Holder.getTags gives it.
    for (const auto& [name, values] : raw) {
        for (const std::string& entry : values) {
            if (!entry.empty() && entry.front() == '#') continue;
            if (const auto item = items.find(entry)) out.direct_[itemId(*item)].push_back(name);
        }
    }
    for (auto& [item, names] : out.direct_) {
        std::sort(names.begin(), names.end());
        names.erase(std::unique(names.begin(), names.end()), names.end());
    }
    return out;
}

// ---------------------------------------------------------------------------------------------------------------
// Matching

CraftingInput CraftingInput::fromGrid(int gridWidth, int gridHeight, const std::vector<ItemStack>& grid) {
    int minX = gridWidth, minY = gridHeight, maxX = -1, maxY = -1, count = 0;
    for (int y = 0; y < gridHeight; ++y) {
        for (int x = 0; x < gridWidth; ++x) {
            if (grid[static_cast<std::size_t>(y * gridWidth + x)].isEmpty()) continue;
            minX = std::min(minX, x);
            minY = std::min(minY, y);
            maxX = std::max(maxX, x);
            maxY = std::max(maxY, y);
            ++count;
        }
    }
    CraftingInput in;
    if (count == 0) return in;
    in.width = maxX - minX + 1;
    in.height = maxY - minY + 1;
    in.left = minX;
    in.top = minY;
    in.ingredientCount = count;
    for (int y = 0; y < in.height; ++y) {
        for (int x = 0; x < in.width; ++x) in.items.push_back(grid[static_cast<std::size_t>((y + minY) * gridWidth + x + minX)]);
    }
    return in;
}

namespace {
bool cellMatches(const Ingredient& ingredient, const ItemStack& stack) {
    if (ingredient.empty()) return stack.isEmpty();
    return !stack.isEmpty() && ingredient.test(stack.item);
}
}  // namespace

bool ShapedRecipe::matches(const CraftingInput& input) const {
    if (input.ingredientCount != ingredientCount || input.width != width || input.height != height) return false;
    const auto oriented = [&](bool mirrored) {
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                const Ingredient& ingredient = cells[static_cast<std::size_t>(mirrored ? width - x - 1 + y * width : x + y * width)];
                if (!cellMatches(ingredient, input.at(x, y))) return false;
            }
        }
        return true;
    };
    if (!symmetrical && oriented(true)) return true;
    return oriented(false);
}

bool ShapelessRecipe::matches(const CraftingInput& input) const {
    if (input.ingredientCount != static_cast<int>(ingredients.size())) return false;
    // Every item must be given to a different ingredient that accepts it: a small bipartite matching.
    std::vector<const ItemStack*> stacks;
    for (const ItemStack& s : input.items) {
        if (!s.isEmpty()) stacks.push_back(&s);
    }
    std::vector<int> owner(ingredients.size(), -1);  // ingredient -> the stack index using it
    std::function<bool(int, std::vector<char>&)> assign = [&](int stack, std::vector<char>& seen) {
        for (std::size_t i = 0; i < ingredients.size(); ++i) {
            if (seen[i] || !ingredients[i].test(stacks[static_cast<std::size_t>(stack)]->item)) continue;
            seen[i] = 1;
            if (owner[i] == -1 || assign(owner[i], seen)) {
                owner[i] = stack;
                return true;
            }
        }
        return false;
    };
    for (std::size_t s = 0; s < stacks.size(); ++s) {
        std::vector<char> seen(ingredients.size(), 0);
        if (!assign(static_cast<int>(s), seen)) return false;
    }
    return true;
}

bool TransmuteRecipe::matches(const CraftingInput& grid) const {
    if (grid.ingredientCount != 2) return false;
    std::vector<const ItemStack*> stacks;
    for (const ItemStack& s : grid.items) {
        if (!s.isEmpty()) stacks.push_back(&s);
    }
    if (stacks.size() != 2) return false;
    return (input.test(stacks[0]->item) && material.test(stacks[1]->item)) || (input.test(stacks[1]->item) && material.test(stacks[0]->item));
}

std::optional<CraftingMatch> RecipeManager::find(const CraftingInput& input) const {
    if (input.ingredientCount == 0) return std::nullopt;
    int index = 0;
    for (const ShapedRecipe& r : shaped_) {
        if (r.matches(input)) return CraftingMatch{r.result, index};
        ++index;
    }
    for (const ShapelessRecipe& r : shapeless_) {
        if (r.matches(input)) return CraftingMatch{r.result, index};
        ++index;
    }
    for (const TransmuteRecipe& r : transmute_) {
        if (!r.matches(input)) continue;
        // The result item takes over the components (and name) of the item that was transmuted.
        ItemStack out(r.result, 1);
        for (const ItemStack& s : input.items) {
            if (!s.isEmpty() && r.input.test(s.item)) {
                out.customName = s.customName;
                out.components = s.components;
                break;
            }
        }
        return CraftingMatch{out, index};
    }
    return std::nullopt;
}

// ---------------------------------------------------------------------------------------------------------------
// Loading

namespace {
constexpr char kRecipeCacheMagic[4] = {'F', 'R', 'C', '4'};  // (4: the table holds campfire recipes too, so a cache written by 3 is rebuilt)
}  // namespace

class RecipeBuilder {
public:
    RecipeBuilder(RecipeManager& manager, const ItemRegistry& items) : m_(manager), items_(items) {}

    // ---- the binary cache: one small file instead of ~2000 small ones (which take seconds to open) ----
    struct Fingerprint {
        std::uint64_t registrySize = 0;
        std::int64_t registryTime = 0;
        std::int64_t recipeDirTime = 0;
        std::int64_t brewingDirTime = 0;
        std::int64_t tagDirTime = 0;
        std::uint32_t itemCount = 0;
        bool operator==(const Fingerprint&) const = default;
    };
    static std::optional<Fingerprint> fingerprintOf(const fs::path& dir, const ItemRegistry& items) {
        Fingerprint f;
        std::error_code ec;
        f.registrySize = fs::file_size(dir / "registries.json", ec);
        if (ec) return std::nullopt;
        f.registryTime = static_cast<std::int64_t>(fs::last_write_time(dir / "registries.json", ec).time_since_epoch().count());
        f.recipeDirTime = static_cast<std::int64_t>(fs::last_write_time(dir / "data" / "minecraft" / "recipe", ec).time_since_epoch().count());
        // (a game whose folder has no brewing recipes still caches: it just has none)
        std::error_code brewEc;
        const fs::path brewingDir = dir / "data" / "minecraft" / "recipe" / "brewing";
        if (fs::is_directory(brewingDir, brewEc)) f.brewingDirTime = static_cast<std::int64_t>(fs::last_write_time(brewingDir, brewEc).time_since_epoch().count());
        f.tagDirTime = static_cast<std::int64_t>(fs::last_write_time(dir / "data" / "minecraft" / "tags" / "item", ec).time_since_epoch().count());
        f.itemCount = static_cast<std::uint32_t>(items.size());
        return f;
    }
    template <typename T>
    static void put(std::ostream& out, const T& v) {
        out.write(reinterpret_cast<const char*>(&v), sizeof(T));
    }
    template <typename T>
    static bool get(std::istream& in, T& v) {
        in.read(reinterpret_cast<char*>(&v), sizeof(T));
        return static_cast<bool>(in);
    }
    static void putString(std::ostream& out, const std::string& s) {
        put(out, static_cast<std::uint16_t>(s.size()));
        out.write(s.data(), static_cast<std::streamsize>(s.size()));
    }
    static bool getString(std::istream& in, std::string& s) {
        std::uint16_t n = 0;
        if (!get(in, n)) return false;
        s.resize(n);
        in.read(s.data(), n);
        return static_cast<bool>(in);
    }
    static void putResult(std::ostream& out, const ItemStack& s) {
        put(out, itemId(s.item));
        put(out, static_cast<std::int32_t>(s.count));
    }
    static bool getResult(std::istream& in, ItemStack& s) {
        std::uint16_t id = 0;
        std::int32_t count = 0;
        if (!get(in, id) || !get(in, count)) return false;
        s = ItemStack(static_cast<Item>(id), count);
        return true;
    }

    static void writeCache(const fs::path& path, const Fingerprint& fp, const RecipeManager& m) {
        std::error_code ec;
        fs::create_directories(path.parent_path(), ec);
        const fs::path tmp = path.string() + ".tmp";
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return;
        // Every distinct ingredient once; recipes point at them (0 is the empty ingredient).
        std::map<std::vector<std::uint16_t>, std::uint32_t> table;
        std::vector<const std::vector<std::uint16_t>*> ordered;
        const auto indexOf = [&](const Ingredient& ing) -> std::uint32_t {
            if (ing.empty()) return 0;
            const auto it = table.emplace(ing.items, static_cast<std::uint32_t>(table.size() + 1));
            if (it.second) ordered.push_back(&it.first->first);
            return it.first->second;
        };
        for (const ShapedRecipe& r : m.shaped_) {
            for (const Ingredient& i : r.cells) (void)indexOf(i);
        }
        for (const ShapelessRecipe& r : m.shapeless_) {
            for (const Ingredient& i : r.ingredients) (void)indexOf(i);
        }
        for (const TransmuteRecipe& r : m.transmute_) {
            (void)indexOf(r.input);
            (void)indexOf(r.material);
        }
        for (const CookingRecipe& r : m.cooking_) (void)indexOf(r.ingredient);
        out.write(kRecipeCacheMagic, 4);
        put(out, fp);
        put(out, static_cast<std::uint32_t>(ordered.size()));
        for (const auto* items : ordered) {
            put(out, static_cast<std::uint16_t>(items->size()));
            out.write(reinterpret_cast<const char*>(items->data()), static_cast<std::streamsize>(items->size() * sizeof(std::uint16_t)));
        }
        put(out, static_cast<std::uint32_t>(m.shaped_.size()));
        for (const ShapedRecipe& r : m.shaped_) {
            putString(out, r.id);
            put(out, static_cast<std::uint8_t>(r.width));
            put(out, static_cast<std::uint8_t>(r.height));
            put(out, static_cast<std::uint8_t>(r.symmetrical));
            put(out, static_cast<std::uint8_t>(r.ingredientCount));
            for (const Ingredient& i : r.cells) put(out, indexOf(i));
            putResult(out, r.result);
        }
        put(out, static_cast<std::uint32_t>(m.shapeless_.size()));
        for (const ShapelessRecipe& r : m.shapeless_) {
            putString(out, r.id);
            put(out, static_cast<std::uint8_t>(r.ingredients.size()));
            for (const Ingredient& i : r.ingredients) put(out, indexOf(i));
            putResult(out, r.result);
        }
        put(out, static_cast<std::uint32_t>(m.transmute_.size()));
        for (const TransmuteRecipe& r : m.transmute_) {
            putString(out, r.id);
            put(out, indexOf(r.input));
            put(out, indexOf(r.material));
            put(out, itemId(r.result));
        }
        put(out, static_cast<std::uint32_t>(m.cooking_.size()));
        for (const CookingRecipe& r : m.cooking_) {
            putString(out, r.id);
            put(out, static_cast<std::uint8_t>(r.kind));
            put(out, indexOf(r.ingredient));
            putResult(out, r.result);
            put(out, static_cast<std::int32_t>(r.cookingTime));
            put(out, r.experience);
        }
        put(out, static_cast<std::uint32_t>(m.brewing_.size()));
        for (const BrewingRecipe& r : m.brewing_) {
            putString(out, r.id);
            put(out, itemId(r.input));
            putString(out, r.inputPotion);
            put(out, static_cast<std::uint16_t>(r.reagent.size()));
            out.write(reinterpret_cast<const char*>(r.reagent.data()), static_cast<std::streamsize>(r.reagent.size() * sizeof(std::uint16_t)));
            put(out, itemId(r.output));
            putString(out, r.outputPotion);
        }
        out.close();
        if (out) {
            fs::rename(tmp, path, ec);
            if (ec) fs::remove(tmp, ec);
        }
    }

    static bool readCache(const fs::path& path, const Fingerprint& fp, RecipeManager& m) {
        std::ifstream in(path, std::ios::binary);
        char magic[4] = {};
        Fingerprint stored;
        std::uint32_t tableSize = 0;
        if (!in.read(magic, 4) || std::memcmp(magic, kRecipeCacheMagic, 4) != 0 || !get(in, stored) || !(stored == fp) || !get(in, tableSize) || tableSize > 100000) return false;
        std::vector<Ingredient> table(tableSize + 1);
        for (std::uint32_t i = 1; i <= tableSize; ++i) {
            std::uint16_t n = 0;
            if (!get(in, n)) return false;
            table[i].items.resize(n);
            in.read(reinterpret_cast<char*>(table[i].items.data()), static_cast<std::streamsize>(n * sizeof(std::uint16_t)));
            if (!in) return false;
        }
        const auto ingredientAt = [&](std::uint32_t index, Ingredient& out) {
            if (index > tableSize) return false;
            out = table[index];
            return true;
        };
        std::uint32_t count = 0;
        if (!get(in, count) || count > 100000) return false;
        for (std::uint32_t k = 0; k < count; ++k) {
            ShapedRecipe r;
            std::uint8_t w = 0, h = 0, sym = 0, ing = 0;
            if (!getString(in, r.id) || !get(in, w) || !get(in, h) || !get(in, sym) || !get(in, ing)) return false;
            r.width = w;
            r.height = h;
            r.symmetrical = sym != 0;
            r.ingredientCount = ing;
            r.cells.resize(static_cast<std::size_t>(w * h));
            for (Ingredient& cell : r.cells) {
                std::uint32_t index = 0;
                if (!get(in, index) || !ingredientAt(index, cell)) return false;
            }
            if (!getResult(in, r.result)) return false;
            m.shaped_.push_back(std::move(r));
        }
        if (!get(in, count) || count > 100000) return false;
        for (std::uint32_t k = 0; k < count; ++k) {
            ShapelessRecipe r;
            std::uint8_t n = 0;
            if (!getString(in, r.id) || !get(in, n)) return false;
            r.ingredients.resize(n);
            for (Ingredient& cell : r.ingredients) {
                std::uint32_t index = 0;
                if (!get(in, index) || !ingredientAt(index, cell)) return false;
            }
            if (!getResult(in, r.result)) return false;
            m.shapeless_.push_back(std::move(r));
        }
        if (!get(in, count) || count > 100000) return false;
        for (std::uint32_t k = 0; k < count; ++k) {
            TransmuteRecipe r;
            std::uint32_t a = 0, b = 0;
            std::uint16_t result = 0;
            if (!getString(in, r.id) || !get(in, a) || !get(in, b) || !get(in, result) || !ingredientAt(a, r.input) || !ingredientAt(b, r.material)) return false;
            r.result = static_cast<Item>(result);
            m.transmute_.push_back(std::move(r));
        }
        if (!get(in, count) || count > 100000) return false;
        for (std::uint32_t k = 0; k < count; ++k) {
            CookingRecipe r;
            std::uint8_t kind = 0;
            std::uint32_t a = 0;
            std::int32_t time = 0;
            if (!getString(in, r.id) || !get(in, kind) || kind > 3 || !get(in, a) || !ingredientAt(a, r.ingredient) || !getResult(in, r.result) || !get(in, time) || !get(in, r.experience)) return false;
            r.kind = static_cast<CookingKind>(kind);
            r.cookingTime = time;
            m.cooking_.push_back(std::move(r));
        }
        if (!get(in, count) || count > 100000) return false;
        for (std::uint32_t k = 0; k < count; ++k) {
            BrewingRecipe r;
            std::uint16_t input = 0, output = 0, reagents = 0;
            if (!getString(in, r.id) || !get(in, input) || !getString(in, r.inputPotion) || !get(in, reagents) || reagents > 4096) return false;
            r.reagent.resize(reagents);
            in.read(reinterpret_cast<char*>(r.reagent.data()), static_cast<std::streamsize>(reagents * sizeof(std::uint16_t)));
            if (!in) return false;
            if (!get(in, output) || !getString(in, r.outputPotion)) return false;
            r.input = static_cast<Item>(input);
            r.output = static_cast<Item>(output);
            m.brewing_.push_back(std::move(r));
        }
        return true;
    }

    // An ingredient: an item id, "#tag", a list of them, or the game's {"item": ...} / {"tag": ...} form (what a brewing
    // recipe's reagent is written as). False if it names nothing that exists.
    bool ingredient(const json& node, Ingredient& out) const {
        std::vector<std::uint16_t> items;
        const std::function<void(const json&)> add = [&](const json& n) {
            if (n.is_string()) {
                const std::string s = n.get<std::string>();
                if (!s.empty() && s[0] == '#') {
                    const auto& tagItems = m_.tags_.items(s);
                    items.insert(items.end(), tagItems.begin(), tagItems.end());
                } else if (const auto item = items_.find(s)) {
                    items.push_back(itemId(*item));
                }
            } else if (n.is_array()) {
                for (const json& e : n) add(e);
            } else if (n.is_object()) {
                const bool isTag = n.contains("tag");
                const char* key = isTag ? "tag" : "item";
                if (!n.contains(key) || !n[key].is_string()) return;
                std::string s = n[key].get<std::string>();
                if (isTag && (s.empty() || s[0] != '#')) s.insert(s.begin(), '#');
                add(json(s));
            }
        };
        add(node);
        std::sort(items.begin(), items.end());
        items.erase(std::unique(items.begin(), items.end()), items.end());
        out.items = std::move(items);
        return !out.items.empty();
    }

    bool result(const json& node, ItemStack& out) const {
        if (!node.is_object() || !node.contains("id") || !node["id"].is_string()) return false;
        const auto item = items_.find(node["id"].get<std::string>());
        if (!item) return false;
        out = ItemStack(*item, node.value("count", 1));
        return true;
    }

    void shaped(const std::string& id, const json& doc) const {
        if (!doc.contains("pattern") || !doc["pattern"].is_array() || !doc.contains("key") || !doc["key"].is_object()) return;
        ShapedRecipe r;
        r.id = id;
        r.group = doc.value("group", std::string());
        std::vector<std::string> rows;
        for (const json& row : doc["pattern"]) {
            if (!row.is_string()) return;
            rows.push_back(row.get<std::string>());
        }
        if (rows.empty()) return;
        r.height = static_cast<int>(rows.size());
        for (const std::string& row : rows) r.width = std::max(r.width, static_cast<int>(row.size()));
        std::map<char, Ingredient> key;
        for (auto it = doc["key"].begin(); it != doc["key"].end(); ++it) {
            Ingredient ing;
            if (it.key().size() != 1 || !ingredient(it.value(), ing)) return;
            key[it.key()[0]] = std::move(ing);
        }
        r.cells.resize(static_cast<std::size_t>(r.width * r.height));
        for (int y = 0; y < r.height; ++y) {
            for (int x = 0; x < r.width; ++x) {
                const char c = x < static_cast<int>(rows[static_cast<std::size_t>(y)].size()) ? rows[static_cast<std::size_t>(y)][static_cast<std::size_t>(x)] : ' ';
                if (c == ' ') continue;
                const auto k = key.find(c);
                if (k == key.end()) return;
                r.cells[static_cast<std::size_t>(y * r.width + x)] = k->second;
                ++r.ingredientCount;
            }
        }
        r.symmetrical = true;
        for (int y = 0; y < r.height && r.symmetrical; ++y) {
            for (int x = 0; x < r.width; ++x) {
                if (r.cells[static_cast<std::size_t>(y * r.width + x)].items != r.cells[static_cast<std::size_t>(y * r.width + r.width - x - 1)].items) {
                    r.symmetrical = false;
                    break;
                }
            }
        }
        if (!result(doc.value("result", json()), r.result)) return;
        m_.shaped_.push_back(std::move(r));
    }

    void shapeless(const std::string& id, const json& doc) const {
        if (!doc.contains("ingredients") || !doc["ingredients"].is_array()) return;
        ShapelessRecipe r;
        r.id = id;
        r.group = doc.value("group", std::string());
        for (const json& n : doc["ingredients"]) {
            Ingredient ing;
            if (!ingredient(n, ing)) return;
            r.ingredients.push_back(std::move(ing));
        }
        if (r.ingredients.empty() || r.ingredients.size() > 9) return;
        if (!result(doc.value("result", json()), r.result)) return;
        m_.shapeless_.push_back(std::move(r));
    }

    void transmute(const std::string& id, const json& doc) const {
        TransmuteRecipe r;
        r.id = id;
        if (!doc.contains("input") || !doc.contains("material") || !ingredient(doc["input"], r.input) || !ingredient(doc["material"], r.material)) return;
        ItemStack out;
        if (!result(doc.value("result", json()), out)) return;
        r.result = out.item;
        m_.transmute_.push_back(std::move(r));
    }

    void cooking(const std::string& id, CookingKind kind, const json& doc) const {
        CookingRecipe r;
        r.id = id;
        r.kind = kind;
        if (!doc.contains("ingredient") || !ingredient(doc["ingredient"], r.ingredient)) return;
        if (!result(doc.value("result", json()), r.result)) return;
        r.cookingTime = doc.value("cookingtime", 200);
        r.experience = doc.value("experience", 0.0f);
        m_.cooking_.push_back(std::move(r));
    }

    // A brewing recipe (the game's type "minecraft:brewing"): a bottle holding one potion and one reagent make a bottle of
    // another potion. Written as {"input": {"item": ..., "potion_contents": {"potions": ...}}, "reagent": {"item": ...},
    // "output": {"id": ..., "components": {"minecraft:potion_contents": {"potion": ...}}}}.
    void brewing(const std::string& id, const json& doc) const {
        if (!doc.contains("input") || !doc["input"].is_object() || !doc.contains("reagent") || !doc.contains("output")) return;
        const json& in = doc["input"];
        if (!in.contains("item") || !in["item"].is_string()) return;
        const auto bottle = items_.find(in["item"].get<std::string>());
        if (!bottle) return;
        Ingredient reagent;
        if (!ingredient(doc["reagent"], reagent)) return;
        const json& out = doc["output"];
        const auto itemOut = out.contains("id") && out["id"].is_string() ? items_.find(out["id"].get<std::string>()) : std::nullopt;
        if (!itemOut) return;
        // The potion of a side: the input keeps it in its own potion_contents, the output under its components (where the key has its
        // namespace, "minecraft:potion_contents"); either one string or a list of them.
        const auto potionOf = [](const json& node) -> std::string {
            if (!node.is_object()) return {};
            const json* holder = &node;
            if (const auto components = node.find("components"); components != node.end() && components->is_object()) holder = &*components;
            for (auto it = holder->begin(); it != holder->end(); ++it) {
                std::string_view key = it.key();
                if (key.size() < 15 || key.substr(key.size() - 15) != "potion_contents" || !it.value().is_object()) continue;
                for (const char* name : {"potion", "potions"}) {
                    const auto value = it.value().find(name);
                    if (value == it.value().end()) continue;
                    if (value->is_string()) return value->get<std::string>();
                    if (value->is_array() && !value->empty() && (*value)[0].is_string()) return (*value)[0].get<std::string>();
                }
            }
            return {};
        };
        BrewingRecipe r;
        r.id = id;
        r.input = *bottle;
        r.inputPotion = std::string(stripNamespace(potionOf(in)));
        r.reagent = reagent.items;
        r.output = *itemOut;
        r.outputPotion = std::string(stripNamespace(potionOf(out)));
        if (r.outputPotion.empty()) return;
        m_.brewing_.push_back(std::move(r));
    }

    static void addShaped(RecipeManager& m, ShapedRecipe r) { m.shaped_.push_back(std::move(r)); }    static void addCooking(RecipeManager& m, CookingRecipe r) { m.cooking_.push_back(std::move(r)); }
    static void addShapeless(RecipeManager& m, ShapelessRecipe r) { m.shapeless_.push_back(std::move(r)); }
    static void addBrewing(RecipeManager& m, BrewingRecipe r) { m.brewing_.push_back(std::move(r)); }
    static ItemTags& tags(RecipeManager& m) { return m.tags_; }

private:
    RecipeManager& m_;
    const ItemRegistry& items_;
};

std::shared_ptr<const RecipeManager> RecipeManager::loadFromGameData(const fs::path& dir, const fs::path& cacheDir, const ItemRegistry& items, std::string& error) {
    auto manager = std::make_shared<RecipeManager>();
    const auto fingerprint = RecipeBuilder::fingerprintOf(dir, items);
    const fs::path cachePath = cacheDir / "recipes.cache";
    if (fingerprint && RecipeBuilder::readCache(cachePath, *fingerprint, *manager)) {
        manager->fromGameData_ = true;
        manager->fromCache_ = true;
        return manager;
    }
    manager = std::make_shared<RecipeManager>();
    std::string tagError;
    manager->tags_ = ItemTags::load(dir, items, tagError);
    const fs::path root = dir / "data" / "minecraft" / "recipe";
    std::error_code ec;
    if (!fs::is_directory(root, ec)) {
        error = "no recipes in " + root.string();
        return nullptr;
    }
    std::vector<fs::path> files;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->is_regular_file() && it->path().extension() == ".json") files.push_back(it->path());
    }
    std::sort(files.begin(), files.end());
    RecipeBuilder builder(*manager, items);
    for (const fs::path& file : files) {
        const auto doc = readJson(file);
        if (!doc || !doc->is_object()) continue;
        const std::string type = std::string(stripNamespace(doc->value("type", std::string())));
        const std::string id = file.stem().string();
        if (type == "crafting_shaped") {
            builder.shaped(id, *doc);
        } else if (type == "crafting_shapeless") {
            builder.shapeless(id, *doc);
        } else if (type == "crafting_transmute") {
            builder.transmute(id, *doc);
        } else if (type == "smelting") {
            builder.cooking(id, CookingKind::Smelting, *doc);
        } else if (type == "blasting") {
            builder.cooking(id, CookingKind::Blasting, *doc);
        } else if (type == "smoking") {
            builder.cooking(id, CookingKind::Smoking, *doc);
        } else if (type == "campfire_cooking") {
            builder.cooking(id, CookingKind::Campfire, *doc);
        } else if (type == "brewing") {
            builder.brewing(id, *doc);
        }
    }
    // The game keeps its brewing recipes in a folder of their own (data/minecraft/recipe/brewing): 279 small files.
    std::error_code brewEc;
    const fs::path brewingRoot = root / "brewing";
    std::vector<fs::path> brewFiles;
    for (fs::directory_iterator it(brewingRoot, brewEc), end; !brewEc && it != end; it.increment(brewEc)) {
        if (it->is_regular_file() && it->path().extension() == ".json") brewFiles.push_back(it->path());
    }
    std::sort(brewFiles.begin(), brewFiles.end());
    for (const fs::path& file : brewFiles) {
        const auto doc = readJson(file);
        if (!doc || !doc->is_object()) continue;
        if (std::string(stripNamespace(doc->value("type", std::string()))) != "brewing") continue;
        builder.brewing(file.stem().string(), *doc);
    }
    if (manager->recipeCount() == 0) {
        error = "no crafting recipe could be read from " + root.string();
        return nullptr;
    }
    manager->fromGameData_ = true;
    if (fingerprint) RecipeBuilder::writeCache(cachePath, *fingerprint, *manager);
    return manager;
}

const CookingRecipe* RecipeManager::findCooking(CookingKind kind, const ItemStack& input) const {
    if (input.isEmpty()) return nullptr;
    for (const CookingRecipe& r : cooking_) {
        if (r.kind == kind && r.ingredient.test(input.item)) return &r;
    }
    return nullptr;
}

std::shared_ptr<const RecipeManager> RecipeManager::makeMinimal(const ItemRegistry& items) {
    auto manager = std::make_shared<RecipeManager>();
    const auto id = [&](const char* name) { return itemId(items.find(name).value_or(Item::Air)); };
    ItemTags& tags = RecipeBuilder::tags(*manager);
    tags.define("planks", {id("oak_planks")});
    tags.define("oak_logs", {id("oak_log")});
    Ingredient planks;
    planks.items = tags.items("planks");
    Ingredient logs;
    logs.items = tags.items("oak_logs");
    const auto stack = [&](const char* name, int count) { return ItemStack(items.find(name).value_or(Item::Air), count); };

    ShapelessRecipe oakPlanks;
    oakPlanks.id = "oak_planks";
    oakPlanks.ingredients = {logs};
    oakPlanks.result = stack("oak_planks", 4);
    RecipeBuilder::addShapeless(*manager, oakPlanks);

    ShapedRecipe sticks;
    sticks.id = "stick";
    sticks.width = 1;
    sticks.height = 2;
    sticks.cells = {planks, planks};
    sticks.symmetrical = true;
    sticks.ingredientCount = 2;
    sticks.result = stack("stick", 4);
    RecipeBuilder::addShaped(*manager, sticks);

    ShapedRecipe table;
    table.id = "crafting_table";
    table.width = 2;
    table.height = 2;
    table.cells = {planks, planks, planks, planks};
    table.symmetrical = true;
    table.ingredientCount = 4;
    table.result = stack("crafting_table", 1);
    RecipeBuilder::addShaped(*manager, table);

    const auto single = [&](const char* name) {
        Ingredient i;
        i.items = {id(name)};
        return i;
    };
    ShapelessRecipe whiteDye;
    whiteDye.id = "white_dye";
    whiteDye.ingredients = {single("bone_meal")};
    whiteDye.result = stack("white_dye", 1);
    RecipeBuilder::addShapeless(*manager, whiteDye);

    ShapelessRecipe magenta;
    magenta.id = "magenta_dye_from_blue_red_pink";
    magenta.ingredients = {single("blue_dye"), single("red_dye"), single("pink_dye")};
    magenta.result = stack("magenta_dye", 3);
    RecipeBuilder::addShapeless(*manager, magenta);

    // Something to cook (the furnace tests): cobblestone in a furnace or a blast furnace (not in a smoker, which only takes food).
    const auto cook = [&](const char* from, const char* to, CookingKind kind, int time, float xp) {
        if (!items.find(from) || !items.find(to)) return;
        CookingRecipe r;
        r.id = std::string(to) + "_from_" + from + (kind == CookingKind::Blasting ? "_blasting" : "");
        r.kind = kind;
        r.ingredient = single(from);
        r.result = stack(to, 1);
        r.cookingTime = time;
        r.experience = xp;
        RecipeBuilder::addCooking(*manager, std::move(r));
    };
    cook("cobblestone", "stone", CookingKind::Smelting, 200, 0.1f);
    cook("cobblestone", "stone", CookingKind::Blasting, 200, 0.1f);  // (the game's blasting recipes say 200 too: the blast furnace goes through it twice as fast)

    // Three brewing recipes (the game's own): a water bottle and nether wart make an awkward potion, that and blaze powder
    // make one of strength, and gunpowder turns a potion of strength into a splash potion of it.
    const auto brew = [&](const char* inputItem, const char* inputPotion, const char* reagent, const char* outputItem, const char* outputPotion) {
        if (!items.find(inputItem) || !items.find(reagent) || !items.find(outputItem)) return;
        BrewingRecipe r;
        r.id = std::string(outputPotion) + "_from_" + inputPotion;
        r.input = *items.find(inputItem);
        r.inputPotion = inputPotion;
        r.reagent = {itemId(*items.find(reagent))};
        r.output = *items.find(outputItem);
        r.outputPotion = outputPotion;
        RecipeBuilder::addBrewing(*manager, std::move(r));
    };
    brew("potion", "water", "nether_wart", "potion", "awkward");
    brew("potion", "awkward", "blaze_powder", "potion", "strength");
    brew("potion", "strength", "gunpowder", "splash_potion", "strength");
    return manager;
}

// ---------------------------------------------------------------------------------------------------------------
// The mods' recipes

namespace {

// The items one of a mod's ingredients names: an item id ("minecraft:stick", "examplemod:ruby") or an item tag ("#minecraft:planks"). False when it names
// nothing that exists: the whole recipe is then dropped, because one of its cells could never be filled.
bool extraIngredient(const ExtraIngredient& names, const ItemRegistry& items, const ItemTags& tags, Ingredient& out) {
    std::vector<std::uint16_t> ids;
    for (const std::string& name : names) {
        if (!name.empty() && name.front() == '#') {
            const std::vector<std::uint16_t>& members = tags.items(name);
            ids.insert(ids.end(), members.begin(), members.end());
        } else if (const auto item = items.find(name)) {
            ids.push_back(itemId(*item));
        }
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    out.items = std::move(ids);
    return !out.items.empty();
}

bool namesTag(const ExtraIngredient& names) {
    for (const std::string& name : names) {
        if (!name.empty() && name.front() == '#') return true;
    }
    return false;
}

// A mod names a bottle by its item ("minecraft:potion"); what a brewing stand takes is one of the game's three.
bool isBottleName(const ItemRegistry& items, const std::string& name) {
    const auto item = items.find(name);
    if (!item) return false;
    const std::string& bare = items.item(*item).name;
    return bare == "potion" || bare == "splash_potion" || bare == "lingering_potion";
}

Item resultItemOf(const ItemRegistry& items, const std::string& name) { return items.find(name).value_or(Item::Air); }

}  // namespace

std::shared_ptr<const RecipeManager> RecipeManager::extended(const RecipeManager& base, const ExtraRecipes& extra, const ItemRegistry& items,
                                                             const fs::path& gameDataDir, std::size_t& dropped) {
    dropped = 0;
    if (extra.empty()) return std::make_shared<const RecipeManager>(base);
    auto m = std::make_shared<RecipeManager>(base);
    // A manager read from the cache keeps no tags, and a mod's "#minecraft:planks" needs them: they are read from the game's own folder here, once, only when a
    // recipe names one.
    bool needsTags = false;
    for (const ExtraShapedRecipe& r : extra.shaped) {
        for (const auto& key : r.key) needsTags = needsTags || namesTag(key.second);
    }
    for (const ExtraShapelessRecipe& r : extra.shapeless) {
        for (const ExtraIngredient& names : r.ingredients) needsTags = needsTags || namesTag(names);
    }
    for (const ExtraCookingRecipe& r : extra.cooking) needsTags = needsTags || namesTag(r.ingredient);
    for (const ExtraBrewingRecipe& r : extra.brewing) needsTags = needsTags || namesTag(r.reagent);
    if (needsTags && m->tags_.size() == 0) {
        std::string error;
        m->tags_ = ItemTags::load(gameDataDir, items, error);
    }
    const ItemTags& tags = m->tags_;

    for (const ExtraShapedRecipe& def : extra.shaped) {
        if (def.pattern.empty() || def.pattern.size() > 3) {
            ++dropped;
            continue;
        }
        ShapedRecipe r;
        r.id = def.id;
        r.group = def.group;
        r.height = static_cast<int>(def.pattern.size());
        for (const std::string& row : def.pattern) r.width = std::max(r.width, static_cast<int>(row.size()));
        if (r.width < 1 || r.width > 3) {
            ++dropped;
            continue;
        }
        std::map<char, Ingredient> key;
        bool ok = true;
        for (const auto& [c, names] : def.key) {
            Ingredient ingredient;
            if (!extraIngredient(names, items, tags, ingredient)) {
                ok = false;
                break;
            }
            key[c] = std::move(ingredient);
        }
        if (!ok) {
            ++dropped;
            continue;
        }
        r.cells.resize(static_cast<std::size_t>(r.width * r.height));
        for (int y = 0; y < r.height && ok; ++y) {
            const std::string& row = def.pattern[static_cast<std::size_t>(y)];
            for (int x = 0; x < r.width; ++x) {
                const char c = x < static_cast<int>(row.size()) ? row[static_cast<std::size_t>(x)] : ' ';
                if (c == ' ') continue;
                const auto ingredient = key.find(c);
                if (ingredient == key.end()) {  // a pattern character with no key: the recipe says nothing about that cell
                    ok = false;
                    break;
                }
                r.cells[static_cast<std::size_t>(y * r.width + x)] = ingredient->second;
                ++r.ingredientCount;
            }
        }
        const Item result = resultItemOf(items, def.result);
        if (!ok || r.ingredientCount == 0 || result == Item::Air) {
            ++dropped;
            continue;
        }
        r.result = ItemStack(result, std::clamp(def.count, 1, 99));
        // The mirror image trick the game's own loader uses (ShapedRecipe.pattern): a pattern that equals its mirror cannot match anything new.
        r.symmetrical = true;
        for (int y = 0; y < r.height && r.symmetrical; ++y) {
            for (int x = 0; x < r.width; ++x) {
                if (r.cells[static_cast<std::size_t>(y * r.width + x)].items != r.cells[static_cast<std::size_t>(y * r.width + r.width - x - 1)].items) {
                    r.symmetrical = false;
                    break;
                }
            }
        }
        m->shaped_.push_back(std::move(r));
    }

    for (const ExtraShapelessRecipe& def : extra.shapeless) {
        ShapelessRecipe r;
        r.id = def.id;
        r.group = def.group;
        bool ok = !def.ingredients.empty() && def.ingredients.size() <= 9;
        for (const ExtraIngredient& names : def.ingredients) {
            Ingredient ingredient;
            if (!ok || !extraIngredient(names, items, tags, ingredient)) {
                ok = false;
                break;
            }
            r.ingredients.push_back(std::move(ingredient));
        }
        const Item result = resultItemOf(items, def.result);
        if (!ok || result == Item::Air) {
            ++dropped;
            continue;
        }
        r.result = ItemStack(result, std::clamp(def.count, 1, 99));
        m->shapeless_.push_back(std::move(r));
    }

    for (const ExtraCookingRecipe& def : extra.cooking) {
        CookingRecipe r;
        r.id = def.id;
        r.kind = def.kind;
        const Item result = resultItemOf(items, def.result);
        if (!extraIngredient(def.ingredient, items, tags, r.ingredient) || result == Item::Air) {
            ++dropped;
            continue;
        }
        r.result = ItemStack(result, std::clamp(def.count, 1, 99));
        r.cookingTime = std::max(def.cookingTime, 1);
        r.experience = std::max(def.experience, 0.0f);
        m->cooking_.push_back(std::move(r));
    }

    for (const ExtraBrewingRecipe& def : extra.brewing) {
        BrewingRecipe r;
        r.id = def.id;
        r.input = resultItemOf(items, def.input);
        r.output = resultItemOf(items, def.output);
        if (!isBottleName(items, def.input) || !isBottleName(items, def.output) || def.outputPotion.empty()) {
            ++dropped;
            continue;
        }
        Ingredient reagent;
        if (!extraIngredient(def.reagent, items, tags, reagent)) {
            ++dropped;
            continue;
        }
        r.inputPotion = std::string(stripNamespace(def.inputPotion));
        r.outputPotion = std::string(stripNamespace(def.outputPotion));
        r.reagent = std::move(reagent.items);
        m->brewing_.push_back(std::move(r));
    }
    return m;
}

// ---------------------------------------------------------------------------------------------------------------

namespace {
// The session installs the recipes from a loading thread while the main thread already plays.
std::mutex g_recipesMutex;
std::shared_ptr<const RecipeManager> g_recipes;
}  // namespace

void installRecipeManager(std::shared_ptr<const RecipeManager> manager) {
    std::lock_guard<std::mutex> lock(g_recipesMutex);
    g_recipes = std::move(manager);
}
const RecipeManager* recipeManager() {
    std::lock_guard<std::mutex> lock(g_recipesMutex);
    return g_recipes.get();
}
std::shared_ptr<const RecipeManager> currentRecipeManager() {
    std::lock_guard<std::mutex> lock(g_recipesMutex);
    return g_recipes;
}

}  // namespace falcon
