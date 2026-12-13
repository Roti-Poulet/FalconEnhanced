#include "mod_internal.hpp"

#include "falcon/util/log.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <system_error>

// The mods of the folder, loaded and kept: the rules of unloading (a mod's registrations go with it), the event fan-out, the settings file, and the budget each event
// is given. Nothing here runs on another thread: every call into a module happens on the game's own thread, so a host function never races the renderer.

namespace falcon::wasm {
namespace {

constexpr std::uint32_t kModStackBytes = 64u * 1024u;  // the interpreter's value stack for a module's calls (not the module's memory)
constexpr std::size_t kMaxCommandsPerMod = 32;

std::filesystem::path configFileFor(const std::filesystem::path& dir, const std::string& id) { return dir / (id + ".json"); }

nlohmann::json readConfigFile(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return nlohmann::json::object();
    const nlohmann::json parsed = nlohmann::json::parse(in, nullptr, /*allow_exceptions=*/false);
    return parsed.is_object() ? parsed : nlohmann::json::object();
}

void writeConfigFile(const std::filesystem::path& file, const nlohmann::json& json) {
    std::error_code ignored;
    std::filesystem::create_directories(file.parent_path(), ignored);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out) return;
    out << json.dump(2) << '\n';
}

// Whether a mod starts switched on: the player's saved answer, or on for one that has never been seen (a mod in the folder is one they installed).
bool savedEnabled(const std::filesystem::path& file) {
    const nlohmann::json json = readConfigFile(file);
    const auto it = json.find("enabled");
    return it == json.end() || !it->is_boolean() || it->get<bool>();
}

}  // namespace

// ---- one mod -----------------------------------------------------------------------------------------------------------------------

Mod::Mod(ModEntry entry, std::filesystem::path configPath, SandboxLimits limits)
    : entry_(std::move(entry)), configPath_(std::move(configPath)), limits_(limits) {}

Mod::~Mod() { unload(); }

bool Mod::load(std::vector<std::uint8_t> bytes, const std::vector<HostFunction>& table, std::string& error) {
    unload();
    bytes_ = std::move(bytes);
    entry_.state = ModState::Refused;
    if (!runtime_.create(this, kModStackBytes, error)) return false;
    if (!runtime_.load(bytes_.data(), bytes_.size(), error)) return false;
    if (!runtime_.link(table, error)) return false;
    // The export the client calls. A module without it still loads (and may be useful later), but it will never hear of anything.
    hasHandler_ = runtime_.hasFunction(kEventExport);
    if (!hasHandler_) falcon::log::line("[mod:%s] it exports no %s, so it will never be called\n", entry_.manifest.id.c_str(), kEventExport);
    entry_.state = ModState::Loaded;
    loadConfig();
    const auto started = std::chrono::steady_clock::now();
    fire(kEventInit, kApiVersion, 0);
    entry_.initMillis = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    if (entry_.state != ModState::Loaded) {  // (it broke while starting)
        error = entry_.reason;
        return false;
    }
    return true;
}

void Mod::unload() {
    // What it added to the world goes with it: its displays are taken out of the world's list, its boss bars off the screen, and its title and action bar
    // line if they were the ones showing (the client checks which mod put them there). The bridge may already be empty - the world was closed, or this is
    // the end of the run - and then there is nothing of it left to take away.
    if (const ModBridge* b = bridge_; b != nullptr) {
        if (b->removeDisplay) {
            for (const auto& entry : displays_) b->removeDisplay(entry.first);
        }
        if (b->removeBossBar) {
            for (const std::string& id : bossBars_) b->removeBossBar(id);
        }
        if (b->clearTitles) b->clearTitles(entry_.manifest.id, true);
        if (b->clearActionBar) b->clearActionBar(entry_.manifest.id);
        // Its own entities and emitters go with it: they are the mod's, not the world's (an entity it asked to be saved is the save's, and comes back
        // when the mod is loaded again).
        if (b->removeEntity) {
            for (const auto& entry : entitySpecs_) b->removeEntity(entry.first);
        }
        if (b->removeEmitter) {
            for (const auto& entry : emitters_) b->removeEmitter(static_cast<std::uint32_t>(entry.first));
        }
    }
    displays_.clear();
    bossBars_.clear();
    entitySpecs_.clear();
    emitters_.clear();
    dataKeys_.clear();
    recipes_ = ModRecipes{};
    worldWritesThisTick_ = dataWritesThisTick_ = playerWritesThisTick_ = entitySpawnsThisTick_ = 0;
    particlesThisTick_ = 0;
    runtime_.destroy();
    hasHandler_ = false;
    // What it registered goes with it: a block already in the world stays (its id no longer names a type, as with a resource pack the player removed), but nothing new
    // can be placed and its HUD and keys are gone from now on.
    blocks_.clear();
    items_.clear();
    keys_.clear();
    commands_.clear();
    hud_.clear();
    clearEvent();
    bytes_.clear();
    bytes_.shrink_to_fit();
}

void Mod::setDeadline(int millis) { deadline_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(millis); }

bool Mod::wants(int event) const {
    const std::uint32_t bit = permissionForEvent(event);
    return bit == 0 || permission(bit);
}

std::uint32_t permissionForEvent(int event) {
    switch (event) {
        case kEventInit:
        case kEventTick:
        case kEventFrame:
            return 0;  // the mod's own life cycle, always allowed
        case kEventKeyPressed:
        case kEventKeyReleased:
        case kEventKeyHeld:
            return kPermKeys;
        case kEventCommand:
            return kPermCommands;
        case kEventChatReceived:
        case kEventChatSent:
            return kPermChat;
        case kEventModEntityTick:
            return kPermDisplays;  // (a mod without displays has no entity to tick, but the group is what it belongs to)
        case kEventEntityTick:
        case kEventEntityHurt:
        case kEventEntityAttacked:
        case kEventEntityDeath:
            return kPermEntities;  // the mod's own real entities: the group that let it spawn them
        default:
            return kPermEvents;
    }
}

std::int32_t Mod::fire(int event, std::int32_t a0, std::int32_t a1) {
    if (entry_.state != ModState::Loaded || !hasHandler_) return kErrUnavailable;
    if (!wants(event)) return kErrPermission;
    if (event == kEventTick) {  // the per-tick caps start again with every tick
        particlesThisTick_ = 0;
        worldWritesThisTick_ = dataWritesThisTick_ = playerWritesThisTick_ = entitySpawnsThisTick_ = 0;
    }
    // An entity tick shares one budget with all of the tick's other entity ticks, so a mod with thousands of them cannot spend the full event budget on
    // each of them (SandboxLimits::entityTickBudgetMillis); anything else gets the event's own budget.
    if (event == kEventModEntityTick) deadline_ = entityTickDeadline_;
    else setDeadline(event == kEventInit || event == kEventWorldLoad ? limits_.initBudgetMillis : limits_.eventBudgetMillis);
    event_ = event;
    std::int32_t result = kOk;
    std::string error;
    const auto started = std::chrono::steady_clock::now();
    const bool called = runtime_.call(kEventExport, event, a0, a1, result, error);
    const double millis = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    if (event == kEventTick || event == kEventFrame) entry_.tickMillis = entry_.tickMillis * 0.9 + millis * 0.1;
    clearEvent();
    if (!called) {
        // A trap: a division by zero, an access outside its memory, an `unreachable`, an unresolved import or a stack overflow. The module is unloaded and logged; the
        // client keeps running, which is the whole point of the sandbox (docs/mods/sandbox.md).
        entry_.state = ModState::Trapped;
        entry_.reason = error.empty() ? "it trapped" : error;
        falcon::log::line("[mod:%s] stopped: %s\n", entry_.manifest.id.c_str(), entry_.reason.c_str());
        unload();
        return kErrInternal;
    }
    return result;
}

// ---- memory the mod passed -----------------------------------------------------------------------------------------------------------

bool Mod::readMemory(const void* mem, std::uint32_t memSize, std::uint32_t ptr, std::uint32_t len, std::string& out) const {
    out.clear();
    if (len == 0) return true;
    if (mem == nullptr) return false;
    if (static_cast<std::uint64_t>(ptr) + len > memSize) return false;
    out.assign(static_cast<const char*>(mem) + ptr, len);
    return true;
}

std::int32_t Mod::writeMemory(void* mem, std::uint32_t memSize, std::uint32_t ptr, std::uint32_t cap, const std::string& text) const {
    if (mem == nullptr) return kErrUnavailable;
    if (ptr > memSize) return kErrRange;
    const std::uint32_t room = std::min<std::uint32_t>(cap, memSize - ptr);
    if (text.size() > room) return kErrFull;
    if (!text.empty()) std::memcpy(static_cast<std::uint8_t*>(mem) + ptr, text.data(), text.size());
    return static_cast<std::int32_t>(text.size());
}

// ---- what a mod registers -------------------------------------------------------------------------------------------------------------

std::string Mod::namespaced(const std::string& name) const {
    std::string path = name;
    if (const std::size_t colon = path.find(':'); colon != std::string::npos) path.erase(0, colon + 1);
    // A mod's registrations are always in its own namespace, whatever it passed: two mods cannot take each other's names, and neither can take the game's.
    return entry_.manifest.id + ":" + path;
}

std::int32_t Mod::registerBlock(const std::string& id, float hardness, float resistance, int light, bool requiresTool, bool noOcclusion) {
    // The version 1 call: the same six things register_block always took, into the whole definition the version 2 records carry.
    ModBlockDef block;
    block.id = id;
    block.hardness = hardness;
    block.resistance = resistance;
    block.light = light;
    block.requiresTool = requiresTool;
    block.noOcclusion = noOcclusion;
    return defineBlock(std::move(block));
}

std::int32_t Mod::defineBlock(ModBlockDef def) {
    if (const std::int32_t status = requirePermission(kPermRegistry); status != kOk) return status;
    if (entry_.manifest.apiVersion > kApiVersion) return kErrUnavailable;
    if (blocks_.size() >= limits_.maxBlocks) return kErrFull;
    const std::string full = namespaced(def.id);
    if (full.size() <= entry_.manifest.id.size() + 1) return kErrInvalid;
    for (const ModBlockDef& existing : blocks_) {
        if (existing.id == full) return kErrInvalid;
    }
    def.id = full;
    def.hardness = std::clamp(def.hardness, 0.0f, 50.0f);
    def.resistance = std::clamp(def.resistance, 0.0f, 1200.0f);
    def.light = std::clamp(def.light, 0, 15);
    def.toolClass = std::clamp(def.toolClass, 0, 6);
    def.toolTier = std::clamp(def.toolTier, 0, 7);
    def.dropKind = std::clamp(def.dropKind, 0, 2);
    def.igniteOdds = std::clamp(def.igniteOdds, 0, 100);
    def.burnOdds = std::clamp(def.burnOdds, 0, 100);
    def.randomTick = std::clamp(def.randomTick, 0, 4);
    def.containerSlots = std::clamp(def.containerSlots, 0, 64);
    def.sound = def.sound.empty() ? "stone" : def.sound.substr(0, 64);
    if (def.drops.size() > limits_.maxDropsPerBlock) return kErrFull;  // (refused whole: a mod is told what it could not have)
    blocks_.push_back(std::move(def));
    falcon::log::line("[mod:%s] block %s\n", entry_.manifest.id.c_str(), full.c_str());
    return static_cast<std::int32_t>(blocks_.size() - 1);
}

std::int32_t Mod::blockText(int handle, int which, const std::string& text) {
    if (const std::int32_t status = requirePermission(kPermRegistry); status != kOk) return status;
    if (handle < 0 || static_cast<std::size_t>(handle) >= blocks_.size()) return kErrInvalid;
    ModBlockDef& block = blocks_[static_cast<std::size_t>(handle)];
    const std::string value = text.substr(0, kMaxHostString);
    switch (which) {
        case kBlockTextSound: block.sound = value.empty() ? "stone" : value.substr(0, 64); break;
        case kBlockTextSpreadTo: block.spreadTo = value; break;
        case kBlockTextTreeSpecies: block.treeSpecies = value.empty() ? "oak" : value.substr(0, 64); break;
        case kBlockTextContainerTitle: block.containerTitle = value.substr(0, 128); break;
        default: return kErrInvalid;
    }
    return kOk;
}

std::int32_t Mod::blockAddDrop(int handle, ModBlockDrop drop) {
    if (const std::int32_t status = requirePermission(kPermRegistry); status != kOk) return status;
    if (handle < 0 || static_cast<std::size_t>(handle) >= blocks_.size()) return kErrInvalid;
    ModBlockDef& block = blocks_[static_cast<std::size_t>(handle)];
    if (drop.item.empty()) return kErrInvalid;
    if (block.drops.size() >= limits_.maxDropsPerBlock) return kErrFull;
    drop.min = std::clamp(drop.min, 0, 64);
    drop.max = std::clamp(drop.max < drop.min ? drop.min : drop.max, 0, 64);
    drop.chance = std::clamp(drop.chance, 0.0f, 1.0f);
    block.drops.push_back(std::move(drop));
    return kOk;
}

std::int32_t Mod::registerItem(const std::string& id, int maxStack, int maxDamage, int rarity, const std::string& blockId) {
    ModItemDef item;  // (the version 1 call, into the whole definition)
    item.id = id;
    item.maxStack = maxStack;
    item.maxDamage = maxDamage;
    item.rarity = rarity;
    item.blockId = blockId;
    return defineItem(std::move(item));
}

std::int32_t Mod::defineItem(ModItemDef def) {
    if (const std::int32_t status = requirePermission(kPermRegistry); status != kOk) return status;
    if (items_.size() >= limits_.maxItems) return kErrFull;
    const std::string full = namespaced(def.id);
    if (full.size() <= entry_.manifest.id.size() + 1) return kErrInvalid;
    for (const ModItemDef& existing : items_) {
        if (existing.id == full) return kErrInvalid;
    }
    def.id = full;
    def.maxStack = std::clamp(def.maxStack <= 0 ? 64 : def.maxStack, 1, 64);
    def.maxDamage = std::clamp(def.maxDamage, 0, 100000);
    def.rarity = std::clamp(def.rarity, 0, 3);
    def.armorSlot = std::clamp(def.armorSlot, 0, 8);
    def.equipSlot = std::clamp(def.equipSlot, 0, 8);
    def.attackDamageBonus = std::clamp(def.attackDamageBonus, -1024.0f, 1024.0f);
    def.attackSpeedBonus = std::clamp(def.attackSpeedBonus, -1024.0f, 1024.0f);
    def.armor = std::clamp(def.armor, 0.0f, 100.0f);
    def.armorToughness = std::clamp(def.armorToughness, 0.0f, 100.0f);
    def.enchantability = std::clamp(def.enchantability, 0, 100);
    def.fuelBurnTicks = std::clamp(def.fuelBurnTicks, 0, 200000);
    def.consumeSeconds = std::clamp(def.consumeSeconds, 0.0f, 60.0f);
    def.foodNutrition = std::clamp(def.foodNutrition, 0, 20);
    def.foodSaturation = std::clamp(def.foodSaturation, 0.0f, 100.0f);
    def.toolDamagePerBlock = std::clamp(def.toolDamagePerBlock, 0, 100);
    if (def.toolRules.size() > limits_.maxToolRulesPerItem || def.consumeEffects.size() > limits_.maxConsumeEffectsPerItem) return kErrFull;
    items_.push_back(std::move(def));
    falcon::log::line("[mod:%s] item %s\n", entry_.manifest.id.c_str(), full.c_str());
    return static_cast<std::int32_t>(items_.size() - 1);
}

std::int32_t Mod::itemText(int handle, int which, const std::string& text) {
    if (const std::int32_t status = requirePermission(kPermRegistry); status != kOk) return status;
    if (handle < 0 || static_cast<std::size_t>(handle) >= items_.size()) return kErrInvalid;
    ModItemDef& item = items_[static_cast<std::size_t>(handle)];
    const std::string value = text.substr(0, kMaxHostString);
    switch (which) {
        case kItemTextUseRemainder: item.useRemainder = value; break;
        case kItemTextRepairItems: item.repairItems = value; break;
        case kItemTextSpawnEntity: item.spawnEntity = value.substr(0, 128); break;
        case kItemTextConsumeAnimation: item.consumeAnimation = value.empty() ? "eat" : value.substr(0, 32); break;
        case kItemTextConsumeSound: item.consumeSound = value.empty() ? "entity.generic.eat" : value.substr(0, 128); break;
        default: return kErrInvalid;
    }
    return kOk;
}

std::int32_t Mod::itemAddToolRule(int handle, ModToolRule rule) {
    if (const std::int32_t status = requirePermission(kPermRegistry); status != kOk) return status;
    if (handle < 0 || static_cast<std::size_t>(handle) >= items_.size()) return kErrInvalid;
    ModItemDef& item = items_[static_cast<std::size_t>(handle)];
    if (rule.blocks.empty()) return kErrInvalid;
    if (item.toolRules.size() >= limits_.maxToolRulesPerItem) return kErrFull;
    rule.speed = std::clamp(rule.speed, 0.0f, 100.0f);
    rule.correctForDrops = std::clamp(rule.correctForDrops, -1, 1);
    item.toolRules.push_back(std::move(rule));
    item.isTool = true;
    return kOk;
}

std::int32_t Mod::itemAddEffect(int handle, ModEffect effect) {
    if (const std::int32_t status = requirePermission(kPermRegistry); status != kOk) return status;
    if (handle < 0 || static_cast<std::size_t>(handle) >= items_.size()) return kErrInvalid;
    ModItemDef& item = items_[static_cast<std::size_t>(handle)];
    if (effect.id.empty()) return kErrInvalid;
    if (item.consumeEffects.size() >= limits_.maxConsumeEffectsPerItem) return kErrFull;
    effect.duration = std::clamp(effect.duration, 0, 1000000);
    effect.amplifier = std::clamp(effect.amplifier, 0, 255);
    effect.probability = std::clamp(effect.probability, 0.0f, 1.0f);
    item.consumeEffects.push_back(std::move(effect));
    item.consumable = true;
    return kOk;
}

// ---- recipes -------------------------------------------------------------------------------------------------------------------------
// A recipe is built by a call that makes it and then by the calls that fill it (a row, a key, an ingredient), so that a mod's strings stay range-checked
// one at a time rather than being read out of one big struct. The handle is the recipe's index in this mod's own list: a handle from another mod is not
// one of them, and is kErrInvalid.

namespace {
// The recipe's own id: "<modid>:<result path>#<index>", so that two recipes with the same result are still two recipes (the table keys them by id).
std::string recipeId(const std::string& modId, const std::string& result, std::size_t index) {
    std::string path = result;
    if (const std::size_t colon = path.find(':'); colon != std::string::npos) path.erase(0, colon + 1);
    if (path.empty()) path = "recipe";
    return modId + ":" + path + "#" + std::to_string(index);
}
}  // namespace

std::int32_t Mod::beginShapedRecipe(const std::string& result, int count, const std::string& group) {
    if (const std::int32_t status = requirePermission(kPermRegistry); status != kOk) return status;
    if (result.empty() || result.size() > 128 || group.size() > 64) return kErrInvalid;
    if (recipes_.size() >= limits_.maxRecipes) return kErrFull;
    ModShapedRecipeDef recipe;
    recipe.result = result;
    recipe.count = std::clamp(count <= 0 ? 1 : count, 1, 64);
    recipe.group = group;
    recipe.name = recipeId(entry_.manifest.id, result, recipes_.size());
    recipes_.shaped.push_back(std::move(recipe));
    return static_cast<std::int32_t>(recipes_.shaped.size() - 1);
}

std::int32_t Mod::addShapedRow(int handle, const std::string& row) {
    if (const std::int32_t status = requirePermission(kPermRegistry); status != kOk) return status;
    if (handle < 0 || static_cast<std::size_t>(handle) >= recipes_.shaped.size()) return kErrInvalid;
    ModShapedRecipeDef& recipe = recipes_.shaped[static_cast<std::size_t>(handle)];
    if (row.empty() || row.size() > 3) return kErrInvalid;  // (a crafting grid is 3 x 3)
    if (recipe.pattern.size() >= static_cast<std::size_t>(kMaxRecipeRows)) return kErrFull;
    recipe.pattern.push_back(row);
    return kOk;
}

std::int32_t Mod::addShapedKey(int handle, int symbol, const std::string& item) {
    if (const std::int32_t status = requirePermission(kPermRegistry); status != kOk) return status;
    if (handle < 0 || static_cast<std::size_t>(handle) >= recipes_.shaped.size()) return kErrInvalid;
    if (symbol <= 0 || symbol > 0x7F || item.empty() || item.size() > 128) return kErrInvalid;
    if (symbol == ' ') return kErrInvalid;  // (a space is an empty cell of the pattern)
    ModShapedRecipeDef& recipe = recipes_.shaped[static_cast<std::size_t>(handle)];
    if (recipe.key.size() >= static_cast<std::size_t>(kMaxRecipeKeysPreCall)) return kErrFull;
    recipe.key.emplace_back(static_cast<char>(symbol), std::vector<std::string>{item});
    return kOk;
}

std::int32_t Mod::beginShapelessRecipe(const std::string& result, int count, const std::string& group) {
    if (const std::int32_t status = requirePermission(kPermRegistry); status != kOk) return status;
    if (result.empty() || result.size() > 128 || group.size() > 64) return kErrInvalid;
    if (recipes_.size() >= limits_.maxRecipes) return kErrFull;
    ModShapelessRecipeDef recipe;
    recipe.result = result;
    recipe.count = std::clamp(count <= 0 ? 1 : count, 1, 64);
    recipe.group = group;
    recipe.name = recipeId(entry_.manifest.id, result, recipes_.size());
    recipes_.shapeless.push_back(std::move(recipe));
    return static_cast<std::int32_t>(recipes_.shapeless.size() - 1);
}

std::int32_t Mod::addShapelessIngredient(int handle, const std::string& item) {
    if (const std::int32_t status = requirePermission(kPermRegistry); status != kOk) return status;
    if (handle < 0 || static_cast<std::size_t>(handle) >= recipes_.shapeless.size()) return kErrInvalid;
    if (item.empty() || item.size() > 128) return kErrInvalid;
    ModShapelessRecipeDef& recipe = recipes_.shapeless[static_cast<std::size_t>(handle)];
    if (recipe.ingredients.size() >= static_cast<std::size_t>(kMaxRecipeIngredients)) return kErrFull;
    recipe.ingredients.push_back({item});
    return kOk;
}

std::int32_t Mod::addCookingRecipe(ModCookingRecipeDef def) {
    if (const std::int32_t status = requirePermission(kPermRegistry); status != kOk) return status;
    if (def.ingredient.empty() || def.result.empty()) return kErrInvalid;
    if (recipes_.size() >= limits_.maxRecipes) return kErrFull;
    def.kind = std::clamp(def.kind, 0, 3);
    def.count = std::clamp(def.count <= 0 ? 1 : def.count, 1, 64);
    def.cookingTime = std::clamp(def.cookingTime, 1, 200000);
    def.experience = std::clamp(def.experience, 0.0f, 100.0f);
    def.name = recipeId(entry_.manifest.id, def.result, recipes_.size());
    recipes_.cooking.push_back(std::move(def));
    return static_cast<std::int32_t>(recipes_.cooking.size() - 1);
}

std::int32_t Mod::addBrewingRecipe(ModBrewingRecipeDef def) {
    if (const std::int32_t status = requirePermission(kPermRegistry); status != kOk) return status;
    if (def.reagent.empty() || def.outputPotion.empty()) return kErrInvalid;
    if (recipes_.size() >= limits_.maxRecipes) return kErrFull;
    def.name = recipeId(entry_.manifest.id, def.outputPotion, recipes_.size());
    recipes_.brewing.push_back(std::move(def));
    return static_cast<std::int32_t>(recipes_.brewing.size() - 1);
}

std::int32_t Mod::registerKey(const std::string& name, const std::string& category, int defaultKey, bool mouse) {
    if (const std::int32_t status = requirePermission(kPermKeys); status != kOk) return status;
    if (keys_.size() >= limits_.maxKeys) return kErrFull;
    if (name.empty() || name.size() > 128) return kErrInvalid;
    ModKeyDef key;
    key.name = name;
    key.category = category.empty() ? "key.categories.misc" : category;
    key.defaultKey = defaultKey < 0 ? 0 : defaultKey;
    key.mouse = mouse;
    keys_.push_back(std::move(key));
    return static_cast<std::int32_t>(keys_.size() - 1);
}

std::int32_t Mod::registerCommand(const std::string& name, const std::string& usage) {
    if (const std::int32_t status = requirePermission(kPermCommands); status != kOk) return status;
    if (commands_.size() >= kMaxCommandsPerMod) return kErrFull;
    if (name.empty() || name.size() > 64) return kErrInvalid;
    for (const char c : name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return kErrInvalid;  // (the chat's own command names)
    }
    for (const ModCommandDef& existing : commands_) {
        if (existing.name == name) return kErrInvalid;
    }
    commands_.push_back(ModCommandDef{name, usage.substr(0, 64), entry_.manifest.id});
    return static_cast<std::int32_t>(commands_.size() - 1);
}

void Mod::addHud(HudCommand command) {
    if (hud_.size() >= limits_.maxHudCommands) return;
    if (command.kind == HudCommand::Kind::Sprite && command.text.size() > 256) return;
    hud_.push_back(std::move(command));
}

// ---- particles -------------------------------------------------------------------------------------------------------------------------

std::int32_t Mod::spawnParticles(const ModParticleBurst& burst) {
    if (const std::int32_t status = requirePermission(kPermParticles); status != kOk) return status;
    if (burst.count <= 0 || burst.name.empty()) return kErrInvalid;
    // A burst over the cap is refused as a whole rather than cut down, so a mod is told it asked for too much instead of silently getting half of it.
    // (The particle engine has its own cap past these; it drops the oldest, the API does not drop a call.)
    if (burst.count > limits_.maxParticlesPerCall) return kErrFull;
    if (particlesThisTick_ + burst.count > limits_.maxParticlesPerTick) return kErrFull;
    const ModBridge* b = bridge_;
    if (b == nullptr || !b->spawnParticles || !b->hasWorld()) return kErrUnavailable;
    ModParticleBurst clamped = burst;
    clamped.spread = std::clamp(burst.spread, 0.0f, 16.0f);
    clamped.speed = std::clamp(burst.speed, 0.0f, 64.0f);
    clamped.lifetime = std::clamp(burst.lifetime, 0.05f, 600.0f);
    clamped.size = std::clamp(burst.size, 0.0f, 8.0f);
    particlesThisTick_ += burst.count;
    return static_cast<std::int32_t>(b->spawnParticles(clamped));
}

// ---- displays --------------------------------------------------------------------------------------------------------------------------

std::int32_t Mod::spawnModDisplay(ModDisplay display) {
    if (const std::int32_t status = requirePermission(kPermDisplays); status != kOk) return status;
    if (displays_.size() >= limits_.maxDisplays) return kErrFull;  // (the cap a mod's own list is held to: the thousand entities of a blackhole fit, a million do not)
    const ModBridge* b = bridge_;
    if (b == nullptr || !b->spawnDisplay || !b->hasWorld()) return kErrUnavailable;
    const std::int32_t id = b->spawnDisplay(display);
    if (id <= 0) return id == 0 ? kErrInvalid : id;  // (a block or item id the game does not know)
    displays_.emplace(id, std::move(display));
    return id;
}

std::int32_t Mod::editModDisplay(int id, const std::function<void(ModDisplay&)>& edit) {
    if (const std::int32_t status = requirePermission(kPermDisplays); status != kOk) return status;
    const auto it = displays_.find(id);
    if (it == displays_.end()) return kErrInvalid;  // (not this mod's display: an id belongs to the mod that spawned it)
    const ModBridge* b = bridge_;
    if (b == nullptr || !b->updateDisplay) return kErrUnavailable;
    edit(it->second);
    const std::int32_t result = b->updateDisplay(id, it->second);
    // kErrUnavailable means the display is not in the world any more (the world was closed under it): forget it. kErrInvalid means the payload was
    // wrong (an item id that does not exist), and the display is still there.
    if (result == kErrUnavailable) displays_.erase(it);
    return result;
}

std::int32_t Mod::moveModDisplay(int id, double x, double y, double z) {
    if (const std::int32_t status = requirePermission(kPermDisplays); status != kOk) return status;
    const auto it = displays_.find(id);
    if (it == displays_.end()) return kErrInvalid;
    const ModBridge* b = bridge_;
    if (b == nullptr || !b->moveDisplay) return kErrUnavailable;
    if (!b->moveDisplay(id, x, y, z)) {
        displays_.erase(it);
        return kErrUnavailable;
    }
    it->second.x = x;
    it->second.y = y;
    it->second.z = z;
    return kOk;
}

std::int32_t Mod::removeModDisplay(int id) {
    if (const std::int32_t status = requirePermission(kPermDisplays); status != kOk) return status;
    const auto it = displays_.find(id);
    if (it == displays_.end()) return kErrInvalid;
    displays_.erase(it);
    const ModBridge* b = bridge_;
    if (b != nullptr && b->removeDisplay) b->removeDisplay(id);
    return kOk;
}

std::int32_t Mod::clearModDisplays() {
    if (const std::int32_t status = requirePermission(kPermDisplays); status != kOk) return status;
    const ModBridge* b = bridge_;
    const std::int32_t count = static_cast<std::int32_t>(displays_.size());
    if (b != nullptr && b->removeDisplay) {
        for (const auto& entry : displays_) b->removeDisplay(entry.first);
    }
    displays_.clear();
    return count;
}

float Mod::modDisplayNumber(int id, int which) const {
    if (!permission(kPermDisplays)) return 0.0f;
    if (displays_.find(id) == displays_.end()) return 0.0f;
    const ModBridge* b = bridge_;
    if (b == nullptr || !b->displayNumber) return 0.0f;
    return b->displayNumber(id, which);
}

bool Mod::modEntityTag(int id, std::int32_t& tag) const {
    if (!permission(kPermDisplays)) return false;
    const auto it = displays_.find(id);
    if (it == displays_.end() || it->second.kind != kDisplayMod) return false;
    tag = it->second.tag;
    return true;
}

// ---- the player (the `player` permission) ---------------------------------------------------------------------------------------------
// What the client does with a write is its own business (ModPlayer: hurt, addExperience, the inventory, the loading screen of a teleport); what is counted
// here is how many of them one tick may hold, so that a mod cannot teleport the player a thousand times in one tick.

std::int32_t Mod::countPlayerWrite() {
    if (const std::int32_t status = requirePermission(kPermPlayer); status != kOk) return status;
    if (playerWritesThisTick_ >= limits_.maxPlayerWritesPerTick) return kErrFull;
    ++playerWritesThisTick_;
    return kOk;
}

// ---- the world's writes: one allowance of blocks a tick ----------------------------------------------------------------------------------

std::int32_t Mod::countWorldWrites(int blocksChanged) {
    if (const std::int32_t status = requirePermission(kPermWorld); status != kOk) return status;
    if (blocksChanged <= 0) return kOk;  // (a query, or a write the world refused: nothing to count)
    if (worldWritesThisTick_ + blocksChanged > limits_.maxWorldWritesPerTick) return kErrFull;
    worldWritesThisTick_ += blocksChanged;
    return kOk;
}

// ---- what a mod keeps in the world that is open -----------------------------------------------------------------------------------------

std::int32_t Mod::dataSet(const std::string& key, const std::string& value) {
    if (const std::int32_t status = requirePermission(kPermStorage); status != kOk) return status;
    if (key.empty() || key.size() > limits_.maxDataKeyBytes || value.size() > limits_.maxDataValueBytes) return kErrInvalid;
    if (dataWritesThisTick_ >= limits_.maxDataWritesPerTick) return kErrFull;
    if (dataKeys_.count(key) == 0 && dataKeys_.size() >= limits_.maxDataKeys) return kErrFull;
    const ModBridge* b = bridge_;
    if (b == nullptr || !b->dataSet || !b->hasWorld()) return kErrUnavailable;
    ++dataWritesThisTick_;
    const std::int32_t result = b->dataSet(entry_.manifest.id, key, value);
    if (result == kOk) dataKeys_.insert(key);
    return result;
}

std::int32_t Mod::dataGet(const std::string& key, std::string& value) const {
    if (const std::int32_t status = requirePermission(kPermStorage); status != kOk) return status;
    if (key.empty() || key.size() > limits_.maxDataKeyBytes) return kErrInvalid;
    value.clear();
    const ModBridge* b = bridge_;
    if (b == nullptr || !b->dataGet || !b->hasWorld()) return kErrUnavailable;
    // A key that is not there is kErrInvalid rather than an empty value: a mod that stored "" must be able to tell the two apart.
    return b->dataGet(entry_.manifest.id, key, value) ? kOk : kErrInvalid;
}

std::int32_t Mod::dataRemove(const std::string& key) {
    if (const std::int32_t status = requirePermission(kPermStorage); status != kOk) return status;
    if (key.empty() || key.size() > limits_.maxDataKeyBytes) return kErrInvalid;
    if (dataWritesThisTick_ >= limits_.maxDataWritesPerTick) return kErrFull;
    const ModBridge* b = bridge_;
    if (b == nullptr || !b->dataRemove || !b->hasWorld()) return kErrUnavailable;
    ++dataWritesThisTick_;
    const bool had = b->dataRemove(entry_.manifest.id, key);
    dataKeys_.erase(key);
    return had ? 1 : 0;
}

std::vector<std::string> Mod::dataKeys() const {
    if (!permission(kPermStorage)) return {};
    const ModBridge* b = bridge_;
    if (b == nullptr || !b->dataKeys || !b->hasWorld()) return {};
    std::vector<std::string> keys = b->dataKeys(entry_.manifest.id);
    if (keys.size() > limits_.maxDataKeys) keys.resize(limits_.maxDataKeys);
    return keys;
}

void Mod::noteStoredKey(const std::string& key) {
    if (dataKeys_.size() < limits_.maxDataKeys) dataKeys_.insert(key);
}

// ---- real mod entities (the `entities` permission) -----------------------------------------------------------------------------------

std::int32_t Mod::spawnEntity(ModEntitySpec spec) {
    if (const std::int32_t status = requirePermission(kPermEntities); status != kOk) return status;
    if (entitySpecs_.size() >= limits_.maxEntities) return kErrFull;
    if (entitySpawnsThisTick_ >= limits_.maxEntitySpawnsPerTick) return kErrFull;
    if (spec.type.empty() || spec.type.size() > 128) return kErrInvalid;
    spec.width = std::clamp(spec.width, 0.05f, 32.0f);
    spec.height = std::clamp(spec.height, 0.05f, 32.0f);
    spec.scale = std::clamp(spec.scale, 0.01f, 16.0f);
    spec.maxHealth = std::clamp(spec.maxHealth, 1.0f, 100000.0f);
    if (spec.health <= 0.0f) spec.health = spec.maxHealth;
    spec.health = std::clamp(spec.health, 0.0f, spec.maxHealth);
    spec.lifetime = std::clamp(spec.lifetime, -1, 1000000);
    spec.gravity = std::clamp(spec.gravity, -10.0f, 10.0f);
    spec.drag = std::clamp(spec.drag, 0.0f, 1.0f);
    if (spec.parts.size() > limits_.maxDisplays) spec.parts.resize(limits_.maxDisplays);  // (a model is a handful of boxes; a million is not)
    const ModBridge* b = bridge_;
    if (b == nullptr || !b->spawnEntity || !b->hasWorld()) return kErrUnavailable;
    const std::int32_t id = b->spawnEntity(entry_.manifest.id, spec);
    if (id <= 0) return id == 0 ? kErrInvalid : id;  // (an item or block id the game does not know)
    ++entitySpawnsThisTick_;
    entitySpecs_.emplace(id, std::move(spec));
    return id;
}

std::int32_t Mod::editEntity(int id, const std::function<void(ModEntitySpec&)>& edit) {
    if (const std::int32_t status = requirePermission(kPermEntities); status != kOk) return status;
    const auto it = entitySpecs_.find(id);
    if (it == entitySpecs_.end()) return kErrInvalid;  // (not this mod's entity: an id belongs to the mod that spawned it)
    const ModBridge* b = bridge_;
    if (b == nullptr || !b->updateEntity) return kErrUnavailable;
    edit(it->second);
    if (!b->updateEntity(id, it->second)) {
        entitySpecs_.erase(it);  // (it is not in the world any more: the world was closed under it)
        return kErrUnavailable;
    }
    return kOk;
}

std::int32_t Mod::moveEntity(int id, double x, double y, double z) {
    if (const std::int32_t status = requirePermission(kPermEntities); status != kOk) return status;
    const auto it = entitySpecs_.find(id);
    if (it == entitySpecs_.end()) return kErrInvalid;
    const ModBridge* b = bridge_;
    if (b == nullptr || !b->moveEntity) return kErrUnavailable;
    if (!b->moveEntity(id, x, y, z)) {
        entitySpecs_.erase(it);
        return kErrUnavailable;
    }
    it->second.x = x;
    it->second.y = y;
    it->second.z = z;
    return kOk;
}

std::int32_t Mod::removeEntity(int id) {
    if (const std::int32_t status = requirePermission(kPermEntities); status != kOk) return status;
    const auto it = entitySpecs_.find(id);
    if (it == entitySpecs_.end()) return kErrInvalid;
    entitySpecs_.erase(it);
    const ModBridge* b = bridge_;
    if (b != nullptr && b->removeEntity) b->removeEntity(id);
    return kOk;
}

std::int32_t Mod::clearEntities() {
    if (const std::int32_t status = requirePermission(kPermEntities); status != kOk) return status;
    const ModBridge* b = bridge_;
    const std::int32_t count = static_cast<std::int32_t>(entitySpecs_.size());
    if (b != nullptr && b->removeEntity) {
        for (const auto& entry : entitySpecs_) b->removeEntity(entry.first);
    }
    entitySpecs_.clear();
    return count;
}

float Mod::entityNumber(int id, int which) const {
    if (!permission(kPermEntities)) return 0.0f;
    if (entitySpecs_.find(id) == entitySpecs_.end()) return 0.0f;
    const ModBridge* b = bridge_;
    if (b == nullptr || !b->entityNumber) return 0.0f;
    return b->entityNumber(id, which);
}

std::int32_t Mod::setEntityNumber(int id, int which, float value) {
    if (const std::int32_t status = requirePermission(kPermEntities); status != kOk) return status;
    if (entitySpecs_.find(id) == entitySpecs_.end()) return kErrInvalid;
    const ModBridge* b = bridge_;
    if (b == nullptr || !b->setEntityNumber) return kErrUnavailable;
    return b->setEntityNumber(id, which, value) ? kOk : kErrUnavailable;
}

std::int32_t Mod::setEntityFlag(int id, int flag, bool on) {
    if (const std::int32_t status = requirePermission(kPermEntities); status != kOk) return status;
    if (entitySpecs_.find(id) == entitySpecs_.end()) return kErrInvalid;
    if (flag < kEntityFlagGlowing || flag > kEntityFlagPersistent) return kErrInvalid;
    const ModBridge* b = bridge_;
    if (b == nullptr || !b->setEntityFlag) return kErrUnavailable;
    if (!b->setEntityFlag(id, flag, on)) return kErrUnavailable;
    ModEntitySpec& spec = entitySpecs_[id];
    switch (flag) {
        case kEntityFlagGlowing: spec.glowing = on; break;
        case kEntityFlagNoGravity: spec.noGravity = on; break;
        case kEntityFlagNoCollision: spec.noCollision = on; break;
        default: spec.persistent = on; break;
    }
    return kOk;
}

std::int32_t Mod::hurtEntity(int id, float amount, int source) {
    if (const std::int32_t status = requirePermission(kPermEntities); status != kOk) return status;
    if (entitySpecs_.find(id) == entitySpecs_.end()) return kErrInvalid;
    if (amount <= 0.0f) return kErrInvalid;
    const ModBridge* b = bridge_;
    if (b == nullptr || !b->hurtEntity) return kErrUnavailable;
    // The blow lands through ModEntities::hurt, so this mod's own kEventEntityHurt runs for it like any other damage (a mod may be immune to itself, if it
    // says so: the event comes back to it and it changes the amount).
    return b->hurtEntity(id, std::min(amount, 100000.0f), std::clamp(source, 0, 4)) ? 1 : 0;
}

bool Mod::entityTagOf(int id, std::int32_t& tag) const {
    if (!permission(kPermEntities)) return false;
    const auto it = entitySpecs_.find(id);
    if (it == entitySpecs_.end()) return false;
    tag = it->second.tag;
    return true;
}

bool Mod::entityTypeOf(int id, std::string& type) const {
    if (!permission(kPermEntities)) return false;
    const auto it = entitySpecs_.find(id);
    if (it == entitySpecs_.end()) return false;
    type = it->second.type;
    return true;
}

// ---- emitters (the `particles` permission) -------------------------------------------------------------------------------------------

namespace {
// What all of one mod's emitters ask for together, in particles a tick: the ones already running, with `id` (an emitter being changed) taken out, plus what
// the spec being added or set asks for.
double emitterRateOf(const std::map<int, ModEmitterSpec>& emitters, int skipId) {
    double total = 0.0;
    for (const auto& entry : emitters) {
        if (entry.first != skipId) total += std::max(0.0f, entry.second.rate);
    }
    return total;
}
}  // namespace

std::int32_t Mod::addEmitter(ModEmitterSpec spec) {
    if (const std::int32_t status = requirePermission(kPermParticles); status != kOk) return status;
    if (emitters_.size() >= limits_.maxEmitters) return kErrFull;
    if (spec.name.empty()) return kErrInvalid;
    if (emitterRateOf(emitters_, 0) + std::max(0.0f, spec.rate) > static_cast<double>(limits_.maxEmitterRatePerTick)) return kErrFull;
    const ModBridge* b = bridge_;
    if (b == nullptr || !b->addEmitter || !b->hasWorld()) return kErrUnavailable;
    const std::uint32_t id = b->addEmitter(spec);
    if (id == 0) return kErrInvalid;
    emitters_.emplace(static_cast<int>(id), std::move(spec));
    return static_cast<std::int32_t>(id);
}

std::int32_t Mod::updateEmitter(int id, ModEmitterSpec spec) {
    if (const std::int32_t status = requirePermission(kPermParticles); status != kOk) return status;
    const auto it = emitters_.find(id);
    if (it == emitters_.end()) return kErrInvalid;
    if (emitterRateOf(emitters_, id) + std::max(0.0f, spec.rate) > static_cast<double>(limits_.maxEmitterRatePerTick)) return kErrFull;
    const ModBridge* b = bridge_;
    if (b == nullptr || !b->updateEmitter) return kErrUnavailable;
    if (!b->updateEmitter(static_cast<std::uint32_t>(id), spec)) {
        emitters_.erase(it);
        return kErrUnavailable;
    }
    it->second = std::move(spec);
    return kOk;
}

std::int32_t Mod::moveEmitter(int id, double x, double y, double z) {
    if (const std::int32_t status = requirePermission(kPermParticles); status != kOk) return status;
    const auto it = emitters_.find(id);
    if (it == emitters_.end()) return kErrInvalid;
    const ModBridge* b = bridge_;
    if (b == nullptr || !b->moveEmitter) return kErrUnavailable;
    if (!b->moveEmitter(static_cast<std::uint32_t>(id), x, y, z)) {
        emitters_.erase(it);  // (it ran its duration out, or the world went)
        return kErrUnavailable;
    }
    it->second.x = x;
    it->second.y = y;
    it->second.z = z;
    return kOk;
}

std::int32_t Mod::removeEmitter(int id) {
    if (const std::int32_t status = requirePermission(kPermParticles); status != kOk) return status;
    const auto it = emitters_.find(id);
    if (it == emitters_.end()) return kErrInvalid;
    emitters_.erase(it);
    const ModBridge* b = bridge_;
    if (b != nullptr && b->removeEmitter) b->removeEmitter(static_cast<std::uint32_t>(id));
    return kOk;
}

std::int32_t Mod::clearEmitters() {
    if (const std::int32_t status = requirePermission(kPermParticles); status != kOk) return status;
    const ModBridge* b = bridge_;
    const std::int32_t count = static_cast<std::int32_t>(emitters_.size());
    if (b != nullptr && b->removeEmitter) {
        for (const auto& entry : emitters_) b->removeEmitter(static_cast<std::uint32_t>(entry.first));
    }
    emitters_.clear();
    return count;
}

// ---- the damage of the event being delivered -----------------------------------------------------------------------------------------

void Mod::setIncomingDamage(float amount) { incomingDamage_ = std::clamp(amount, 0.0f, 100000.0f); }

// ---- what is drawn over the HUD ---------------------------------------------------------------------------------------------------------

std::int32_t Mod::showTitle(const std::string& title, const std::string& subtitle, int fadeIn, int stay, int fadeOut) {
    if (const std::int32_t status = requirePermission(kPermOverlays); status != kOk) return status;
    const ModBridge* b = bridge_;
    if (b == nullptr || !b->showTitle) return kErrUnavailable;
    // Times in ticks, as the game's are: 10, 70 and 20 by default; negative counts as none, and an absurd one is capped at an hour.
    const auto ticks = [](int value) { return std::clamp(value, 0, 72000); };
    b->showTitle(entry_.manifest.id, title.substr(0, kMaxHostString), subtitle.substr(0, kMaxHostString), ticks(fadeIn), ticks(stay), ticks(fadeOut));
    return kOk;
}

std::int32_t Mod::setTitleTimes(int fadeIn, int stay, int fadeOut) {
    if (const std::int32_t status = requirePermission(kPermOverlays); status != kOk) return status;
    const ModBridge* b = bridge_;
    if (b == nullptr || !b->setTitleTimes) return kErrUnavailable;
    const auto ticks = [](int value) { return std::clamp(value, 0, 72000); };
    // There is one title on the screen, as in the game: only the mod that put it there may retime it.
    return b->setTitleTimes(entry_.manifest.id, ticks(fadeIn), ticks(stay), ticks(fadeOut)) ? kOk : kErrInvalid;
}

std::int32_t Mod::clearTitles(bool reset) {
    if (const std::int32_t status = requirePermission(kPermOverlays); status != kOk) return status;
    const ModBridge* b = bridge_;
    if (b == nullptr || !b->clearTitles) return kErrUnavailable;
    b->clearTitles(entry_.manifest.id, reset);  // (the client ignores it unless this mod's title is the one showing)
    return kOk;
}

std::int32_t Mod::showActionBar(const std::string& text) {
    if (const std::int32_t status = requirePermission(kPermOverlays); status != kOk) return status;
    const ModBridge* b = bridge_;
    if (b == nullptr || !b->showActionBar) return kErrUnavailable;
    b->showActionBar(entry_.manifest.id, text.substr(0, kMaxHostString));
    return kOk;
}

std::int32_t Mod::clearActionBar() {
    if (const std::int32_t status = requirePermission(kPermOverlays); status != kOk) return status;
    const ModBridge* b = bridge_;
    if (b == nullptr || !b->clearActionBar) return kErrUnavailable;
    b->clearActionBar(entry_.manifest.id);
    return kOk;
}

// A boss bar's id is the mod's own namespace and the id it chose: two mods' "health" bars are two bars, and neither can touch the other's. The name is
// what the bar says, and has nothing to do with the id.
std::string Mod::bossBarId(const std::string& name) const { return entry_.manifest.id + ":" + name.substr(0, 64); }

std::int32_t Mod::addBossBar(const std::string& id, const std::string& name, float progress, int colour, int style) {
    if (const std::int32_t status = requirePermission(kPermOverlays); status != kOk) return status;
    if (id.empty()) return kErrInvalid;
    if (colour < kBarPink || colour > kBarWhite || style < kBarProgress || style > kBarNotched20) return kErrInvalid;
    const std::string key = bossBarId(id);
    const auto existing = std::find(bossBars_.begin(), bossBars_.end(), key);
    if (existing == bossBars_.end() && bossBars_.size() >= limits_.maxBossBars) return kErrFull;
    const ModBridge* b = bridge_;
    if (b == nullptr || !b->addBossBar) return kErrUnavailable;
    if (existing == bossBars_.end()) bossBars_.push_back(key);
    b->addBossBar(key, name.substr(0, 64), std::clamp(progress, 0.0f, 1.0f), colour, style);
    return kOk;
}

std::int32_t Mod::setBossBarProgress(const std::string& name, float progress) {
    if (const std::int32_t status = requirePermission(kPermOverlays); status != kOk) return status;
    const ModBridge* b = bridge_;
    if (b == nullptr || !b->setBossBarProgress) return kErrUnavailable;
    return b->setBossBarProgress(bossBarId(name), std::clamp(progress, 0.0f, 1.0f)) ? kOk : kErrInvalid;
}

std::int32_t Mod::setBossBarName(const std::string& name, const std::string& text) {
    if (const std::int32_t status = requirePermission(kPermOverlays); status != kOk) return status;
    const ModBridge* b = bridge_;
    if (b == nullptr || !b->setBossBarName) return kErrUnavailable;
    return b->setBossBarName(bossBarId(name), text.substr(0, 64)) ? kOk : kErrInvalid;
}

std::int32_t Mod::setBossBarStyle(const std::string& name, int colour, int style) {
    if (const std::int32_t status = requirePermission(kPermOverlays); status != kOk) return status;
    if (colour < kBarPink || colour > kBarWhite || style < kBarProgress || style > kBarNotched20) return kErrInvalid;
    const ModBridge* b = bridge_;
    if (b == nullptr || !b->setBossBarStyle) return kErrUnavailable;
    return b->setBossBarStyle(bossBarId(name), colour, style) ? kOk : kErrInvalid;
}

std::int32_t Mod::removeBossBar(const std::string& name) {
    if (const std::int32_t status = requirePermission(kPermOverlays); status != kOk) return status;
    const std::string id = bossBarId(name);
    const auto it = std::find(bossBars_.begin(), bossBars_.end(), id);
    if (it == bossBars_.end()) return kErrInvalid;
    bossBars_.erase(it);
    const ModBridge* b = bridge_;
    if (b != nullptr && b->removeBossBar) b->removeBossBar(id);
    return kOk;
}

std::int32_t Mod::clearBossBars() {
    if (const std::int32_t status = requirePermission(kPermOverlays); status != kOk) return status;
    const ModBridge* b = bridge_;
    const std::int32_t count = static_cast<std::int32_t>(bossBars_.size());
    if (b != nullptr && b->removeBossBar) {
        for (const std::string& id : bossBars_) b->removeBossBar(id);
    }
    bossBars_.clear();
    return count;
}

void Mod::setEventNumber(int field, std::int32_t value) {
    if (field >= 0 && field < kFieldCount) numbers_[field] = value;
}

void Mod::setEventText(int field, std::string value) {
    if (field >= 0 && field < kTextCount) texts_[field] = std::move(value);
}

void Mod::clearEvent() {
    event_ = -1;
    for (std::int32_t& number : numbers_) number = 0;
    for (std::string& text : texts_) text.clear();
    incomingDamage_ = -1.0f;
}

std::int32_t Mod::eventNumber(int field) const { return field >= 0 && field < kFieldCount ? numbers_[field] : 0; }

const std::string& Mod::eventText(int field) const {
    static const std::string empty;
    return field >= 0 && field < kTextCount ? texts_[field] : empty;
}

// ---- settings -------------------------------------------------------------------------------------------------------------------------

void Mod::loadConfig() {
    config_.clear();
    const nlohmann::json json = readConfigFile(configPath_);
    const auto it = json.find("settings");
    if (it == json.end() || !it->is_object()) return;
    for (const auto& [key, value] : it->items()) {
        if (!value.is_object()) continue;
        ModConfigValue setting;
        const std::string kind = value.value("kind", "number");
        if (kind == "flag") {
            setting.kind = ModConfigValue::Kind::Flag;
            setting.flag = value.value("flag", false);
        } else if (kind == "text") {
            setting.kind = ModConfigValue::Kind::Text;
            setting.text = value.value("text", std::string());
            if (setting.text.size() > limits_.maxConfigValueBytes) setting.text.resize(limits_.maxConfigValueBytes);
        } else {
            setting.kind = ModConfigValue::Kind::Number;
            setting.number = value.value("number", 0.0);
        }
        config_[key] = std::move(setting);
    }
}

void Mod::saveConfig() const {
    nlohmann::json json = readConfigFile(configPath_);  // (so that the on/off flag the host keeps is not lost)
    if (!json.is_object()) json = nlohmann::json::object();
    nlohmann::json settings = nlohmann::json::object();
    for (const auto& [key, value] : config_) {
        nlohmann::json entry = {{"kind", value.kind == ModConfigValue::Kind::Flag ? "flag" : value.kind == ModConfigValue::Kind::Text ? "text" : "number"}};
        if (value.kind == ModConfigValue::Kind::Flag) entry["flag"] = value.flag;
        else if (value.kind == ModConfigValue::Kind::Text) entry["text"] = value.text;
        else entry["number"] = value.number;
        settings[key] = std::move(entry);
    }
    json["id"] = entry_.manifest.id;
    json["settings"] = std::move(settings);
    writeConfigFile(configPath_, json);
}

void Mod::configSet(const std::string& key, ModConfigValue value) {
    if (key.empty() || key.size() > 64) return;
    if (value.kind == ModConfigValue::Kind::Text && value.text.size() > limits_.maxConfigValueBytes) value.text.resize(limits_.maxConfigValueBytes);
    config_[key] = std::move(value);
    saveConfig();  // (a small file; a mod that sets a value every tick is bounded by the event budget, not by this)
}

const ModConfigValue* Mod::configGet(const std::string& key) const {
    const auto it = config_.find(key);
    return it == config_.end() ? nullptr : &it->second;
}

// ---- the folder of mods ---------------------------------------------------------------------------------------------------------------

struct ModHost::Impl {
    struct Found {
        ModEntry entry;
        std::unique_ptr<Mod> mod;  // null unless it is loaded
    };

    std::vector<std::filesystem::path> folders;
    std::filesystem::path configDir;
    SandboxLimits limits;
    ModBridge bridge;
    std::vector<Found> found;
    mutable std::vector<ModEntry> view;  // what mods() shows: the entries with the live state of the loaded ones
    std::vector<HudCommand> hud;
    std::string scanError;
    bool worldOpen = false;  // (so that kEventWorldLoad is delivered once when a world appears)

    void refresh() const {
        view.clear();
        view.reserve(found.size());
        for (const Found& item : found) {
            ModEntry entry = item.entry;
            if (item.mod) {
                const ModEntry& live = item.mod->entry();
                entry.state = live.state;
                entry.reason = live.reason;
                entry.initMillis = live.initMillis;
                entry.tickMillis = live.tickMillis;
                entry.blocks = item.mod->blocks().size();
                entry.items = item.mod->items().size();
                entry.keys = item.mod->keys().size();
                entry.displays = item.mod->displays();
                entry.entities = item.mod->entities();
                entry.recipes = item.mod->recipes().size();
                entry.emitters = item.mod->emitters();
            }
            view.push_back(std::move(entry));
        }
    }

    // Loads the module of an entry that is already known good (the sandbox was checked when the folder was scanned).
    bool load(Found& item) {
        std::string error;
        auto bytes = readModuleBytes(item.entry.file, limits, error);  // (not const: the module takes the bytes over)
        if (!bytes) {
            item.entry.state = ModState::Refused;
            item.entry.reason = error;
            return false;
        }
        auto mod = std::make_unique<Mod>(item.entry, configFileFor(configDir, item.entry.manifest.id), limits);
        mod->setBridge(&bridge);
        if (!mod->load(std::move(*bytes), hostFunctions(), error)) {
            // A module that traps while starting is Trapped (it ran); anything else never ran, so it is Refused.
            item.entry.state = mod->entry().state == ModState::Trapped ? ModState::Trapped : ModState::Refused;
            item.entry.reason = error.empty() ? "it could not be loaded" : error;
            falcon::log::line("[mod:%s] not loaded: %s\n", item.entry.manifest.id.c_str(), item.entry.reason.c_str());
            return false;
        }
        item.entry.state = ModState::Loaded;
        item.entry.reason.clear();
        item.mod = std::move(mod);
        return true;
    }

    void unload(Found& item) {
        if (!item.mod) return;
        item.mod.reset();
        item.entry.state = ModState::Disabled;
        item.entry.reason.clear();
        item.entry.blocks = item.entry.items = item.entry.keys = 0;
        item.entry.displays = item.entry.entities = item.entry.recipes = item.entry.emitters = 0;
    }

    // Depends first: a mod that says it needs another is loaded after it (a missing one is only a line in the log).
    void orderByDependency() {
        std::vector<std::size_t> order;
        std::vector<bool> done(found.size(), false), active(found.size(), false);
        std::function<void(std::size_t)> visit = [&](std::size_t index) {
            if (done[index] || active[index]) return;  // (a cycle keeps the file order)
            active[index] = true;
            for (const std::string& dependency : found[index].entry.manifest.depends) {
                for (std::size_t other = 0; other < found.size(); ++other) {
                    if (found[other].entry.manifest.id == dependency) visit(other);
                }
            }
            active[index] = false;
            done[index] = true;
            order.push_back(index);
        };
        for (std::size_t index = 0; index < found.size(); ++index) visit(index);
        std::vector<Found> sorted;
        sorted.reserve(found.size());
        for (const std::size_t index : order) sorted.push_back(std::move(found[index]));
        found = std::move(sorted);
        // A dependency that is not in the folder at all is worth a line: the mod will probably not work.
        for (const Found& item : found) {
            for (const std::string& dependency : item.entry.manifest.depends) {
                bool present = false;
                for (const Found& other : found) present = present || other.entry.manifest.id == dependency;
                if (!present) falcon::log::line("[mod:%s] it needs '%s', which is not installed\n", item.entry.manifest.id.c_str(), dependency.c_str());
            }
        }
    }

    // Every loaded mod that wants this event, with the details the caller sets first. `eventArg` is the event's a0.
    template <class Setup>
    void fireAll(int event, Setup&& setup) {
        for (Found& item : found) {
            Mod* mod = item.mod.get();
            if (mod == nullptr || !mod->wants(event)) continue;
            setup(*mod);
            fire(*mod, event, eventArg);
        }
    }

    std::int32_t eventArg = 0;  // the a0 of the next fireAll
    int guiWidth = 0, guiHeight = 0;  // the screen this frame is in, in GUI units (hud_size: what a mod places things against)

    // Every call into a module goes through here, so that the game can tell (busy()) that it must not start another one.
    std::int32_t fire(Mod& mod, int event, std::int32_t a0 = 0, std::int32_t a1 = 0) {
        ++depth;
        const std::int32_t result = mod.fire(event, a0, a1);
        --depth;
        return result;
    }
    int depth = 0;
};

ModHost::ModHost(std::vector<std::filesystem::path> folders, std::filesystem::path configDir) : impl_(std::make_unique<Impl>()) {
    impl_->folders = std::move(folders);
    impl_->configDir = std::move(configDir);
}

ModHost::~ModHost() = default;

void ModHost::scan() {
    impl_->found.clear();
    impl_->hud.clear();
    impl_->scanError.clear();
    // A build without the interpreter still reads the folder: a .wasm the player put there is listed, with the reason it cannot run, rather than the screen pretending
    // there is nothing there (-DFALCON_WASM_MODS=OFF).
    const bool hasRuntime = Runtime::compiledIn();
    if (!hasRuntime) impl_->scanError = "this build of Falcon has no WebAssembly runtime";
    std::error_code ec;
    std::vector<std::filesystem::path> files;
    for (const std::filesystem::path& folder : impl_->folders) {
        if (!std::filesystem::is_directory(folder, ec)) continue;
        std::vector<std::filesystem::path> here;
        for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
            if (!it->is_regular_file(ec)) continue;
            if (it->path().extension() != ".wasm") continue;
            here.push_back(it->path());
        }
        ec.clear();
        std::sort(here.begin(), here.end());
        for (const std::filesystem::path& file : here) files.push_back(file);
    }
    for (const std::filesystem::path& file : files) {
        Impl::Found item;
        item.entry.file = file;
        std::string error;
        const auto bytes = readModuleBytes(file, impl_->limits, error);
        if (!bytes) {
            item.entry.state = ModState::Refused;
            item.entry.reason = error;
            impl_->found.push_back(std::move(item));
            falcon::log::line("[mods] %s: refused, %s\n", file.filename().string().c_str(), error.c_str());
            continue;
        }
        const ModuleFile module = inspectModule(*bytes);
        for (const ModuleImport& entry : module.imports) item.entry.imports.push_back(entry.module + "." + entry.name);
        item.entry.exports = module.exports;
        item.entry.memoryPages = module.memoryPagesMax;
        // The reasons, in the order a player can act on them: a broken file, no manifest, a manifest this client cannot use, a build without the interpreter (every import
        // of a mod is "missing" there, so the sandbox's own message would be the wrong thing to say), and only then the sandbox's checks.
        std::string refusal = module.error;
        if (refusal.empty() && module.manifestJson.empty()) refusal = "it has no falcon.mod manifest section";
        if (refusal.empty()) {
            if (auto manifest = parseManifest(module.manifestJson, error)) {
                item.entry.manifest = std::move(*manifest);
                if (item.entry.manifest.apiVersion > kApiVersion) {
                    refusal = "it is for api version " + std::to_string(item.entry.manifest.apiVersion) + ", and this client speaks " + std::to_string(kApiVersion);
                } else if (!hasRuntime) {
                    refusal = impl_->scanError + " (FALCON_WASM_MODS=OFF)";
                } else {
                    refusal = checkSandbox(module, impl_->limits, hostFunctionNames());
                    for (const Impl::Found& other : impl_->found) {
                        if (refusal.empty() && other.entry.manifest.id == item.entry.manifest.id) refusal = "another mod already calls itself '" + item.entry.manifest.id + "'";
                    }
                }
            } else {
                refusal = error;
            }
        }
        if (!refusal.empty()) {
            item.entry.state = ModState::Refused;
            item.entry.reason = refusal;
            const std::string name = item.entry.manifest.id.empty() ? file.filename().string() : item.entry.manifest.id;
            falcon::log::line("[mods] %s: refused, %s\n", name.c_str(), refusal.c_str());
            impl_->found.push_back(std::move(item));
            continue;
        }
        item.entry.enabled = savedEnabled(configFileFor(impl_->configDir, item.entry.manifest.id));
        impl_->found.push_back(std::move(item));
    }
    impl_->orderByDependency();
    for (Impl::Found& item : impl_->found) {
        if (item.entry.state == ModState::Refused) continue;
        if (item.entry.enabled) {
            impl_->load(item);
        } else {
            item.entry.state = ModState::Disabled;
        }
    }
    impl_->refresh();
    std::size_t loaded = 0;
    for (const ModEntry& entry : impl_->view) loaded += entry.state == ModState::Loaded ? 1 : 0;
    std::string where;
    for (const std::filesystem::path& folder : impl_->folders) where += (where.empty() ? "" : ", ") + folder.string();
    falcon::log::line("mods (wasm): %zu loaded of %zu in %s (%s)\n", loaded, impl_->view.size(), where.c_str(), Runtime::backend());
}

void ModHost::reload() {
    // The on/off flags are in each mod's own config file, so a scan reads them back: what the player turned off stays off.
    scan();
}

bool ModHost::setEnabled(const std::string& id, bool on) {
    for (Impl::Found& item : impl_->found) {
        if (item.entry.manifest.id != id) continue;
        if (item.entry.enabled == on) return true;
        item.entry.enabled = on;
        std::filesystem::path file = configFileFor(impl_->configDir, id);
        nlohmann::json json = readConfigFile(file);
        json["id"] = id;
        json["enabled"] = on;
        writeConfigFile(file, json);
        if (on) {
            impl_->load(item);
        } else {
            impl_->unload(item);
        }
        impl_->refresh();
        return true;
    }
    return false;
}

bool ModHost::reloadMod(const std::string& id) {
    for (Impl::Found& item : impl_->found) {
        if (item.entry.manifest.id != id) continue;
        impl_->unload(item);
        item.entry.enabled = true;  // (Reload means: load it now)
        const bool loaded = impl_->load(item);
        impl_->refresh();
        return loaded;
    }
    return false;
}

const std::vector<ModEntry>& ModHost::mods() const {
    impl_->refresh();
    return impl_->view;
}

const ModEntry* ModHost::find(const std::string& id) const {
    impl_->refresh();
    for (const ModEntry& entry : impl_->view) {
        if (entry.manifest.id == id) return &entry;
    }
    return nullptr;
}

const SandboxLimits& ModHost::limits() const { return impl_->limits; }
bool ModHost::runtimeAvailable() const { return Runtime::compiledIn(); }
bool ModHost::busy() const { return impl_->depth > 0; }
const std::string& ModHost::scanError() const { return impl_->scanError; }
const std::vector<std::filesystem::path>& ModHost::folders() const { return impl_->folders; }

void ModHost::setBridge(ModBridge bridge) {
    impl_->bridge = std::move(bridge);
    for (Impl::Found& item : impl_->found) {
        if (item.mod) item.mod->setBridge(&impl_->bridge);
    }
}

void ModHost::tick() {
    // A world coming into view is what kEventWorldLoad is: the bridge says whether one is open, so the mods hear it once, from here, rather than from every place in
    // the game that can open a world.
    const bool open = impl_->bridge.worldOpen && impl_->bridge.worldOpen();
    if (open != impl_->worldOpen) {
        impl_->worldOpen = open;
        if (open) worldLoaded();
    }
    impl_->fireAll(kEventTick, [](Mod&) {});
}

void ModHost::setGuiSize(int width, int height) {
    impl_->guiWidth = width;
    impl_->guiHeight = height;
}

void ModHost::frame(double partialTick) {
    impl_->hud.clear();
    for (Impl::Found& item : impl_->found) {
        if (item.mod) item.mod->clearHud();
    }
    // a0 of kEventFrame: how far into the current tick this frame is, in thousandths (so a mod can move something smoothly).
    impl_->eventArg = static_cast<std::int32_t>(std::clamp(partialTick, 0.0, 1.0) * 1000.0);
    impl_->fireAll(kEventFrame, [](Mod&) {});
    impl_->eventArg = 0;
    for (Impl::Found& item : impl_->found) {
        if (!item.mod) continue;
        for (const HudCommand& command : item.mod->hud()) impl_->hud.push_back(command);
    }
}

void ModHost::modEntityTicks(const std::vector<int>& ids) {
    if (ids.empty()) return;
    for (Impl::Found& item : impl_->found) {
        Mod* mod = item.mod.get();
        if (mod == nullptr || !mod->wants(kEventModEntityTick)) continue;
        mod->beginEntityTicks();  // every entity tick of this tick shares one budget
        for (const int id : ids) {
            std::int32_t tag = 0;
            if (!mod->modEntityTag(id, tag)) continue;  // (an id belongs to the one mod that summoned it)
            if (mod->entityTicksSpent()) break;         // the shared budget is gone: the rest of this tick's entity ticks are not delivered
            impl_->fire(*mod, kEventModEntityTick, id, tag);
        }
    }
}

void ModHost::worldLoaded() { impl_->fireAll(kEventWorldLoad, [](Mod&) {}); }
void ModHost::worldSaved() { impl_->fireAll(kEventWorldSave, [](Mod&) {}); }

void ModHost::chatReceived(const std::string& text, const std::string& sender) {
    impl_->fireAll(kEventChatReceived, [&](Mod& mod) {
        mod.setEventText(kTextText, text);
        mod.setEventText(kTextSender, sender);
    });
}

void ModHost::chatSent(const std::string& text) {
    impl_->fireAll(kEventChatSent, [&](Mod& mod) { mod.setEventText(kTextText, text); });
}

void ModHost::blockBroken(int x, int y, int z, const std::string& block) {
    impl_->fireAll(kEventBlockBroken, [&](Mod& mod) {
        mod.setEventNumber(kFieldX, x);
        mod.setEventNumber(kFieldY, y);
        mod.setEventNumber(kFieldZ, z);
        mod.setEventText(kTextBlock, block);
    });
}

void ModHost::blockPlaced(int x, int y, int z, const std::string& block) {
    impl_->fireAll(kEventBlockPlaced, [&](Mod& mod) {
        mod.setEventNumber(kFieldX, x);
        mod.setEventNumber(kFieldY, y);
        mod.setEventNumber(kFieldZ, z);
        mod.setEventText(kTextBlock, block);
    });
}

void ModHost::itemUsed(const std::string& item) { impl_->fireAll(kEventItemUsed, [&](Mod& mod) { mod.setEventText(kTextItem, item); }); }

void ModHost::playerHurt(float amount) {
    impl_->fireAll(kEventPlayerHurt, [&](Mod& mod) { mod.setEventNumber(kFieldAmount, static_cast<std::int32_t>(amount * 100.0f)); });  // (hundredths of a heart)
}

void ModHost::dimensionChanged(const std::string& dimension) { impl_->fireAll(kEventDimensionChange, [&](Mod& mod) { mod.setEventText(kTextDetail, dimension); }); }

void ModHost::screenOpened(const std::string& screen) { impl_->fireAll(kEventScreenOpened, [&](Mod& mod) { mod.setEventText(kTextDetail, screen); }); }

// ---- the events of the second half of the API (version 2) ---------------------------------------------------------------------------------
// Each one goes to the one mod it belongs to: `owner` is the id the entity was spawned under (ModEntity::modId), so the event is delivered to that mod and
// to nothing else. A mod that is not loaded, or does not want the event, costs one lookup. The entity's own name for what it is goes in kTextEntity, so a
// mod with three kinds of blob can tell them apart in the event itself.

void ModHost::entityTick(const std::string& owner, int id, int tag) {
    for (Impl::Found& item : impl_->found) {
        Mod* mod = item.mod.get();
        if (mod == nullptr || mod->entry().manifest.id != owner || !mod->wants(kEventEntityTick)) continue;
        mod->beginEntityTicks();
        std::int32_t ignored = 0;
        if (!mod->entityTagOf(id, ignored)) return;  // (it is not this mod's any more)
        std::string type;
        if (mod->entityTypeOf(id, type)) mod->setEventText(kTextEntity, type);
        impl_->fire(*mod, kEventEntityTick, id, tag);
        return;
    }
}

float ModHost::entityHurt(const std::string& owner, int id, int tag, float amount, int source) {
    for (Impl::Found& item : impl_->found) {
        Mod* mod = item.mod.get();
        if (mod == nullptr || mod->entry().manifest.id != owner || !mod->wants(kEventEntityHurt)) continue;
        std::int32_t ignored = 0;
        if (!mod->entityTagOf(id, ignored)) return amount;
        std::string type;
        if (mod->entityTypeOf(id, type)) mod->setEventText(kTextEntity, type);
        mod->setEventNumber(kFieldAmount, static_cast<std::int32_t>(amount * 100.0f));  // (hundredths of a heart, as everywhere else)
        mod->setEventNumber(kFieldSource, source);
        mod->setEventNumber(kFieldTag, tag);
        const std::int32_t result = impl_->fire(*mod, kEventEntityHurt, id, tag);
        // What the handler let through: it changes the amount with entity_incoming_damage, and answered kOk. A status (a mod that trapped, an event it did
        // not want) leaves the blow as it was, and so does a handler that never named an amount.
        return result == kOk && mod->incomingDamage() >= 0.0f ? mod->incomingDamage() : amount;
    }
    return amount;  // (no mod, or one that does not hear of this event)
}

float ModHost::entityAttacked(const std::string& owner, int id, int tag, float amount) {
    for (Impl::Found& item : impl_->found) {
        Mod* mod = item.mod.get();
        if (mod == nullptr || mod->entry().manifest.id != owner || !mod->wants(kEventEntityAttacked)) continue;
        std::int32_t ignored = 0;
        if (!mod->entityTagOf(id, ignored)) return amount;
        std::string type;
        if (mod->entityTypeOf(id, type)) mod->setEventText(kTextEntity, type);
        mod->setEventNumber(kFieldAmount, static_cast<std::int32_t>(amount * 100.0f));
        mod->setEventNumber(kFieldTag, tag);
        const std::int32_t result = impl_->fire(*mod, kEventEntityAttacked, id, tag);
        return result == kOk && mod->incomingDamage() >= 0.0f ? mod->incomingDamage() : amount;
    }
    return amount;
}

void ModHost::entityDeath(const std::string& owner, int id, int tag, int killer) {
    for (Impl::Found& item : impl_->found) {
        Mod* mod = item.mod.get();
        if (mod == nullptr || mod->entry().manifest.id != owner || !mod->wants(kEventEntityDeath)) continue;
        std::int32_t ignored = 0;
        if (!mod->entityTagOf(id, ignored)) return;
        std::string type;
        if (mod->entityTypeOf(id, type)) mod->setEventText(kTextEntity, type);
        mod->setEventNumber(kFieldSource, killer);
        mod->setEventNumber(kFieldTag, tag);
        impl_->fire(*mod, kEventEntityDeath, id, tag);
        return;
    }
}

void ModHost::exploded(double x, double y, double z, float power, int blocks) {
    impl_->fireAll(kEventExplosion, [&](Mod& mod) {
        mod.setEventNumber(kFieldX, static_cast<std::int32_t>(x));
        mod.setEventNumber(kFieldY, static_cast<std::int32_t>(y));
        mod.setEventNumber(kFieldZ, static_cast<std::int32_t>(z));
        mod.setEventNumber(kFieldPower, static_cast<std::int32_t>(power * 100.0f));
        mod.setEventNumber(kFieldAmount, blocks);
    });
}

void ModHost::keyEvent(const std::string& name, bool pressed) {
    for (Impl::Found& item : impl_->found) {
        Mod* mod = item.mod.get();
        if (mod == nullptr) continue;
        const std::vector<ModKeyDef>& keys = mod->keys();
        for (std::size_t index = 0; index < keys.size(); ++index) {
            if (keys[index].name == name) impl_->fire(*mod, pressed ? kEventKeyPressed : kEventKeyReleased, static_cast<std::int32_t>(index));
        }
    }
}

void ModHost::keyHeld(const std::string& name) {
    for (Impl::Found& item : impl_->found) {
        Mod* mod = item.mod.get();
        if (mod == nullptr) continue;
        const std::vector<ModKeyDef>& keys = mod->keys();
        for (std::size_t index = 0; index < keys.size(); ++index) {
            if (keys[index].name == name) impl_->fire(*mod, kEventKeyHeld, static_cast<std::int32_t>(index));
        }
    }
}

bool ModHost::runCommand(const std::string& line) {
    std::string text = line;
    while (!text.empty() && text.front() == '/') text.erase(0, 1);
    if (text.empty()) return false;
    const std::size_t space = text.find(' ');
    const std::string name = text.substr(0, space);
    const std::string arguments = space == std::string::npos ? std::string() : text.substr(space + 1);
    bool answered = false;
    for (Impl::Found& item : impl_->found) {
        Mod* mod = item.mod.get();
        if (mod == nullptr) continue;
        const std::vector<ModCommandDef>& commands = mod->commands();
        for (std::size_t index = 0; index < commands.size(); ++index) {
            if (commands[index].modId + ":" + commands[index].name != name) continue;  // (a mod's commands are namespaced like everything else)
            mod->setEventText(kTextText, arguments);
            impl_->fire(*mod, kEventCommand, static_cast<std::int32_t>(index));
            answered = true;
        }
    }
    return answered;
}

std::vector<ModBlockDef> ModHost::blocks() const {
    std::vector<ModBlockDef> out;
    for (const Impl::Found& item : impl_->found) {
        if (!item.mod) continue;
        for (const ModBlockDef& block : item.mod->blocks()) out.push_back(block);
    }
    return out;
}

std::vector<ModItemDef> ModHost::items() const {
    std::vector<ModItemDef> out;
    for (const Impl::Found& item : impl_->found) {
        if (!item.mod) continue;
        for (const ModItemDef& entry : item.mod->items()) out.push_back(entry);
    }
    return out;
}

std::vector<ModKeyDef> ModHost::keys() const {
    std::vector<ModKeyDef> out;
    for (const Impl::Found& item : impl_->found) {
        if (!item.mod) continue;
        for (const ModKeyDef& key : item.mod->keys()) out.push_back(key);
    }
    return out;
}

ModRecipes ModHost::recipes() const {
    ModRecipes out;
    for (const Impl::Found& item : impl_->found) {
        if (!item.mod) continue;
        const ModRecipes& recipes = item.mod->recipes();
        out.shaped.insert(out.shaped.end(), recipes.shaped.begin(), recipes.shaped.end());
        out.shapeless.insert(out.shapeless.end(), recipes.shapeless.begin(), recipes.shapeless.end());
        out.cooking.insert(out.cooking.end(), recipes.cooking.begin(), recipes.cooking.end());
        out.brewing.insert(out.brewing.end(), recipes.brewing.begin(), recipes.brewing.end());
    }
    return out;
}

const std::vector<HudCommand>& ModHost::hud() const { return impl_->hud; }

}  // namespace falcon::wasm
