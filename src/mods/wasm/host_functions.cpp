#include "mod_internal.hpp"

#include "falcon/util/log.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

// The functions a mod may call: the whole of Falcon's mod API as seen from the module side. They are ordinary C-shaped functions, linked into a module as the
// "falcon" import module; there is nothing else for a mod to reach (no WASI, no libc, no other module: see module_file.cpp).
//
// Rules every one of them keeps, so that nothing a mod does can take the client down:
//   * a pointer and a length are checked against the module's own memory before a byte is read or written (kErrRange otherwise);
//   * a permission the manifest did not ask for is kErrPermission, before anything else happens;
//   * once the event's budget is spent they stop working and answer kErrBudget, so a mod spinning through the API cannot hold the frame;
//   * nothing here throws: no allocation failure, no bad id and no missing world becomes a C++ exception across the module boundary.

#if defined(FALCON_HAS_WASM3)
#include "wasm3.h"

namespace falcon::wasm {
namespace {

// The mod whose event is running (wasm3 keeps it as the runtime's userdata). Never null: a host function cannot run outside a call into a module.
Mod* modOf(void* runtime) { return static_cast<Mod*>(m3_GetUserData(static_cast<IM3Runtime>(runtime))); }

std::uint32_t memorySizeOf(void* runtime) { return m3_GetMemorySize(static_cast<IM3Runtime>(runtime)); }

// The arguments of a raw call, in order: the return slot first, then one 64-bit slot per argument (an i32 lives in the low half of its slot).
struct Args {
    std::uint64_t* sp;
    std::int32_t i32() { return static_cast<std::int32_t>(*reinterpret_cast<std::uint32_t*>(sp++)); }
    float f32() { return *reinterpret_cast<float*>(sp++); }
};

#define FALCON_HOST(NAME) static const void* NAME([[maybe_unused]] void* rt, [[maybe_unused]] void* ctx, std::uint64_t* sp, [[maybe_unused]] void* memory)
#define FALCON_BEGIN()                                                                                     \
    auto* const ret = reinterpret_cast<std::uint32_t*>(sp);                                                 \
    Mod* const mod = modOf(rt);                                                                            \
    if (mod == nullptr) {                                                                                  \
        *ret = static_cast<std::uint32_t>(kErrInternal);                                                    \
        return nullptr;                                                                                    \
    }                                                                                                      \
    const std::uint32_t memSize = memorySizeOf(rt);                                                         \
    Args args(sp + 1);                                                                                      \
    (void)memSize;                                                                                         \
    (void)args;                                                                                            \
    if (mod->budgetSpent()) {                                                                               \
        *ret = static_cast<std::uint32_t>(kErrBudget);                                                      \
        return nullptr;                                                                                     \
    }

// A pointer into the module's memory, as a string. False when it is outside the module or the string is absurdly long.
bool stringOf(Mod* mod, void* memory, std::uint32_t memSize, std::uint32_t ptr, std::uint32_t length, std::string& out) {
    if (length > kMaxHostString) return false;
    return mod->readMemory(memory, memSize, ptr, length, out);
}

// What a mod writes to the log is its own line, prefixed with its id, and one line: a newline or a control character in it would let it forge Falcon's own lines.
std::string logSafe(const std::string& text) {
    std::string out = text.substr(0, 512);
    for (char& c : out) {
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F) c = ' ';
    }
    return out;
}

// A definition a mod wrote into its own memory (api.hpp's BlockDefRecord and the rest). The first word is how many bytes the mod wrote, and that is what is
// read: every field past it is the default the caller gave, so a record can grow at the end without an older mod's shorter one being misread. A record whose
// size word is outside the module is kErrRange; one whose size is not a size at all (under 4, over the buffer, or absurdly long) is kErrInvalid. Nothing
// here reads past the size the mod declared, so a truncated record is legal.
class Record {
public:
    Record(Mod* mod, void* memory, std::uint32_t memSize, std::uint32_t ptr, std::uint32_t len) : mod_(mod), memory_(memory), memSize_(memSize), ptr_(ptr) {
        if (len < 4) return;  // (no size word: the call's own buffer is too small to hold a record)
        // The size word itself is read straight from the module's memory: `word` already holds the record to a size, and this is the one that sets it.
        std::string raw;
        if (!mod->readMemory(memory, memSize, ptr, 4, raw) || raw.size() != 4) return;  // (the pointer is outside the module)
        const std::uint32_t size = static_cast<std::uint32_t>(static_cast<unsigned char>(raw[0])) | static_cast<std::uint32_t>(static_cast<unsigned char>(raw[1])) << 8 |
                                   static_cast<std::uint32_t>(static_cast<unsigned char>(raw[2])) << 16 | static_cast<std::uint32_t>(static_cast<unsigned char>(raw[3])) << 24;
        if (size < 4 || size > len || size > (64u << 10)) return;  // (not a size this client will read: a mod is told, not trusted)
        size_ = size;
        valid_ = true;
    }
    [[nodiscard]] bool valid() const { return valid_; }
    [[nodiscard]] std::int32_t i32(std::uint32_t offset, std::int32_t fallback) const {
        std::uint32_t value = 0;
        return word(offset, value) ? static_cast<std::int32_t>(value) : fallback;
    }
    [[nodiscard]] float f32(std::uint32_t offset, float fallback) const {
        std::uint32_t value = 0;
        if (!word(offset, value)) return fallback;
        float out = fallback;
        std::memcpy(&out, &value, sizeof(out));
        return out;
    }

private:
    // The little-endian word at an offset, when both the offset and the record's own size allow it.
    [[nodiscard]] bool word(std::uint32_t offset, std::uint32_t& value) const {
        if (offset + 4 > size_) return false;
        std::string raw;
        if (!mod_->readMemory(memory_, memSize_, ptr_ + offset, 4, raw) || raw.size() != 4) return false;
        value = static_cast<std::uint32_t>(static_cast<unsigned char>(raw[0])) | static_cast<std::uint32_t>(static_cast<unsigned char>(raw[1])) << 8 |
                static_cast<std::uint32_t>(static_cast<unsigned char>(raw[2])) << 16 | static_cast<std::uint32_t>(static_cast<unsigned char>(raw[3])) << 24;
        return true;
    }

    Mod* mod_;
    void* memory_;
    std::uint32_t memSize_;
    std::uint32_t ptr_;
    std::uint32_t size_ = 0;
    bool valid_ = false;
};

// The colour a mod passes as an ARGB word (the HUD's own format), as three floats a particle or an emitter tints with.
std::array<float, 3> tintOf(std::uint32_t argb) {
    return {static_cast<float>((argb >> 16) & 0xFFu) / 255.0f, static_cast<float>((argb >> 8) & 0xFFu) / 255.0f, static_cast<float>(argb & 0xFFu) / 255.0f};
}

// ---- the API itself ----------------------------------------------------------------------------------------------------------------

FALCON_HOST(host_api_version) {
    FALCON_BEGIN();
    *ret = static_cast<std::uint32_t>(kApiVersion);
    return nullptr;
}

FALCON_HOST(host_has_permission) {
    FALCON_BEGIN();
    const std::uint32_t bit = static_cast<std::uint32_t>(args.i32());
    *ret = static_cast<std::uint32_t>((bit != 0 && (bit & ~kPermAll) == 0 && mod->permission(bit)) ? 1 : 0);
    return nullptr;
}

FALCON_HOST(host_log) {
    FALCON_BEGIN();
    const int level = args.i32();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    std::string text;
    if (!stringOf(mod, memory, memSize, ptr, length, text)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    const char* tag = level >= 2 ? "error" : level == 1 ? "warn" : "info";
    falcon::log::line("[mod:%s] %s: %s\n", mod->entry().manifest.id.c_str(), tag, logSafe(text).c_str());
    *ret = static_cast<std::uint32_t>(kOk);
    return nullptr;
}

// ---- what the mod registered ------------------------------------------------------------------------------------------------------

FALCON_HOST(host_register_block) {
    FALCON_BEGIN();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    const float hardness = args.f32();
    const float resistance = args.f32();
    const int light = args.i32();
    const int flags = args.i32();
    std::string id;
    if (!stringOf(mod, memory, memSize, ptr, length, id)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->registerBlock(id, hardness, resistance, light, (flags & 1) != 0, (flags & 2) != 0));
    return nullptr;
}

FALCON_HOST(host_register_item) {
    FALCON_BEGIN();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    const int maxStack = args.i32();
    const int maxDamage = args.i32();
    const int rarity = args.i32();
    const int blockHandle = args.i32();
    std::string id;
    if (!stringOf(mod, memory, memSize, ptr, length, id)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    std::string blockId;
    if (blockHandle >= 0 && static_cast<std::size_t>(blockHandle) < mod->blocks().size()) blockId = mod->blocks()[static_cast<std::size_t>(blockHandle)].id;
    *ret = static_cast<std::uint32_t>(mod->registerItem(id, maxStack, maxDamage, rarity, blockId));
    return nullptr;
}

FALCON_HOST(host_register_key) {
    FALCON_BEGIN();
    const std::uint32_t namePtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t nameLen = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t categoryPtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t categoryLen = static_cast<std::uint32_t>(args.i32());
    const int defaultKey = args.i32();
    const int mouse = args.i32();
    std::string name, category;
    if (!stringOf(mod, memory, memSize, namePtr, nameLen, name) || !stringOf(mod, memory, memSize, categoryPtr, categoryLen, category)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->registerKey(name, category, defaultKey, mouse != 0));
    return nullptr;
}

// ---- a definition, the whole of it (version 2) -------------------------------------------------------------------------------------------
// The record in the mod's memory says the numbers (api.hpp's BlockDefRecord and ItemDefRecord); the calls after it say the strings and the lists, each with
// its own (pointer, length), so a definition is never one big read of a mod's memory. A handle that is not one of this mod's own is kErrInvalid.

FALCON_HOST(host_block_define) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermRegistry); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t len = static_cast<std::uint32_t>(args.i32());
    const Record record(mod, memory, memSize, ptr, len);
    if (!record.valid()) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    ModBlockDef def;
    def.hardness = record.f32(4, def.hardness);
    def.resistance = record.f32(8, def.resistance);
    def.light = record.i32(12, 0);
    // A record too short to carry the flags word keeps the definition's own defaults (a plain solid block that a torch may stand on and that carries power).
    if (const std::int32_t flags = record.i32(16, -1); flags >= 0) {
        def.requiresTool = (flags & kBlockFlagRequiresTool) != 0;
        def.noOcclusion = (flags & kBlockFlagNoOcclusion) != 0;
        def.flammable = (flags & kBlockFlagFlammable) != 0;
        def.replaceable = (flags & kBlockFlagReplaceable) != 0;
        def.collision = (flags & kBlockFlagCollision) != 0;
        def.supportsAttachments = (flags & kBlockFlagSupportsAttachments) != 0;
        def.conductsRedstone = (flags & kBlockFlagConductsRedstone) != 0;
        def.ticksEveryTick = (flags & kBlockFlagTicksEveryTick) != 0;
    }
    def.toolClass = record.i32(20, 0);
    def.toolTier = record.i32(24, 0);
    def.dropKind = record.i32(28, 0);
    def.igniteOdds = record.i32(32, 0);
    def.burnOdds = record.i32(36, 0);
    def.randomTick = record.i32(40, 0);
    def.containerSlots = record.i32(44, 0);
    // The name comes from the call's own string: the record has no room for one (api.hpp's BlockDefRecord says so).
    const std::uint32_t idPtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t idLen = static_cast<std::uint32_t>(args.i32());
    std::string id;
    if (!stringOf(mod, memory, memSize, idPtr, idLen, id)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    def.id = id;
    *ret = static_cast<std::uint32_t>(mod->defineBlock(std::move(def)));
    return nullptr;
}

FALCON_HOST(host_block_set_text) {
    FALCON_BEGIN();
    const int handle = args.i32();
    const int which = args.i32();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t len = static_cast<std::uint32_t>(args.i32());
    std::string text;
    if (!stringOf(mod, memory, memSize, ptr, len, text)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->blockText(handle, which, text));
    return nullptr;
}

FALCON_HOST(host_block_add_drop) {
    FALCON_BEGIN();
    const int handle = args.i32();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t len = static_cast<std::uint32_t>(args.i32());
    const int minimum = args.i32();
    const int maximum = args.i32();
    const float chance = args.f32();
    ModBlockDrop drop;
    if (!stringOf(mod, memory, memSize, ptr, len, drop.item)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    drop.min = minimum;
    drop.max = maximum;
    drop.chance = chance;
    *ret = static_cast<std::uint32_t>(mod->blockAddDrop(handle, std::move(drop)));
    return nullptr;
}

FALCON_HOST(host_item_define) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermRegistry); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t len = static_cast<std::uint32_t>(args.i32());
    const Record record(mod, memory, memSize, ptr, len);
    if (!record.valid()) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    ModItemDef def;
    def.maxStack = record.i32(4, def.maxStack);
    def.maxDamage = record.i32(8, 0);
    def.rarity = record.i32(12, 0);
    if (const std::int32_t flags = record.i32(16, -1); flags >= 0) {
        def.fireResistant = (flags & kItemFlagFireResistant) != 0;
        def.glint = (flags & kItemFlagGlint) != 0;
        def.isTool = (flags & kItemFlagIsTool) != 0;
        def.consumable = (flags & kItemFlagConsumable) != 0;
        def.hasAttackModifiers = (flags & kItemFlagHasAttackModifiers) != 0;
    }
    def.attackDamageBonus = record.f32(20, 0.0f);
    def.attackSpeedBonus = record.f32(24, 0.0f);
    def.armor = record.f32(28, 0.0f);
    def.armorToughness = record.f32(32, 0.0f);
    def.armorSlot = record.i32(36, 0);
    def.equipSlot = record.i32(40, 0);
    def.enchantability = record.i32(44, 0);
    def.fuelBurnTicks = record.i32(48, 0);
    def.consumeSeconds = record.f32(52, def.consumeSeconds);
    if (const std::int32_t flags = record.i32(56, -1); flags >= 0) def.consumeParticles = (flags & 1) != 0;
    def.foodNutrition = record.i32(60, 0);
    def.foodSaturation = record.f32(64, 0.0f);
    if (const std::int32_t flags = record.i32(68, -1); flags >= 0) def.canAlwaysEat = (flags & 1) != 0;
    def.toolDamagePerBlock = record.i32(72, 1);
    // The block it places, by the handle block_define answered (-1 for one that is not a block item).
    const int blockHandle = record.i32(76, -1);
    if (blockHandle >= 0 && static_cast<std::size_t>(blockHandle) < mod->blocks().size()) def.blockId = mod->blocks()[static_cast<std::size_t>(blockHandle)].id;
    const std::uint32_t idPtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t idLen = static_cast<std::uint32_t>(args.i32());
    std::string id;
    if (!stringOf(mod, memory, memSize, idPtr, idLen, id)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    def.id = id;
    *ret = static_cast<std::uint32_t>(mod->defineItem(std::move(def)));
    return nullptr;
}

FALCON_HOST(host_item_set_text) {
    FALCON_BEGIN();
    const int handle = args.i32();
    const int which = args.i32();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t len = static_cast<std::uint32_t>(args.i32());
    std::string text;
    if (!stringOf(mod, memory, memSize, ptr, len, text)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->itemText(handle, which, text));
    return nullptr;
}

FALCON_HOST(host_item_add_tool_rule) {
    FALCON_BEGIN();
    const int handle = args.i32();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t len = static_cast<std::uint32_t>(args.i32());
    const float speed = args.f32();
    const int correctForDrops = args.i32();
    ModToolRule rule;
    if (!stringOf(mod, memory, memSize, ptr, len, rule.blocks)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    rule.hasSpeed = speed >= 0.0f;  // (-1: the rule says nothing about the speed, only about what drops)
    rule.speed = speed < 0.0f ? 1.0f : speed;
    rule.correctForDrops = correctForDrops;
    *ret = static_cast<std::uint32_t>(mod->itemAddToolRule(handle, std::move(rule)));
    return nullptr;
}

FALCON_HOST(host_item_add_effect) {
    FALCON_BEGIN();
    const int handle = args.i32();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t len = static_cast<std::uint32_t>(args.i32());
    const int duration = args.i32();
    const int amplifier = args.i32();
    const int flags = args.i32();
    const float probability = args.f32();
    ModEffect effect;
    if (!stringOf(mod, memory, memSize, ptr, len, effect.id)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    effect.duration = duration;
    effect.amplifier = amplifier;
    effect.showIcon = (flags & 1) != 0;
    effect.probability = probability;
    *ret = static_cast<std::uint32_t>(mod->itemAddEffect(handle, std::move(effect)));
    return nullptr;
}

// ---- recipes -----------------------------------------------------------------------------------------------------------------------------

FALCON_HOST(host_recipe_shaped) {
    FALCON_BEGIN();
    const std::uint32_t resultPtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t resultLen = static_cast<std::uint32_t>(args.i32());
    const int count = args.i32();
    const std::uint32_t groupPtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t groupLen = static_cast<std::uint32_t>(args.i32());
    std::string result, group;
    if (!stringOf(mod, memory, memSize, resultPtr, resultLen, result) || !stringOf(mod, memory, memSize, groupPtr, groupLen, group)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->beginShapedRecipe(result, count, group));
    return nullptr;
}

FALCON_HOST(host_recipe_shaped_row) {
    FALCON_BEGIN();
    const int handle = args.i32();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t len = static_cast<std::uint32_t>(args.i32());
    std::string row;
    if (!stringOf(mod, memory, memSize, ptr, len, row)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->addShapedRow(handle, row));
    return nullptr;
}

FALCON_HOST(host_recipe_shaped_key) {
    FALCON_BEGIN();
    const int handle = args.i32();
    const int symbol = args.i32();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t len = static_cast<std::uint32_t>(args.i32());
    std::string item;
    if (!stringOf(mod, memory, memSize, ptr, len, item)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->addShapedKey(handle, symbol, item));
    return nullptr;
}

FALCON_HOST(host_recipe_shapeless) {
    FALCON_BEGIN();
    const std::uint32_t resultPtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t resultLen = static_cast<std::uint32_t>(args.i32());
    const int count = args.i32();
    const std::uint32_t groupPtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t groupLen = static_cast<std::uint32_t>(args.i32());
    std::string result, group;
    if (!stringOf(mod, memory, memSize, resultPtr, resultLen, result) || !stringOf(mod, memory, memSize, groupPtr, groupLen, group)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->beginShapelessRecipe(result, count, group));
    return nullptr;
}

FALCON_HOST(host_recipe_shapeless_add) {
    FALCON_BEGIN();
    const int handle = args.i32();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t len = static_cast<std::uint32_t>(args.i32());
    std::string item;
    if (!stringOf(mod, memory, memSize, ptr, len, item)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->addShapelessIngredient(handle, item));
    return nullptr;
}

FALCON_HOST(host_recipe_cooking) {
    FALCON_BEGIN();
    const int kind = args.i32();
    const std::uint32_t ingredientPtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t ingredientLen = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t resultPtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t resultLen = static_cast<std::uint32_t>(args.i32());
    const int count = args.i32();
    const int cookingTime = args.i32();
    const float experience = args.f32();
    ModCookingRecipeDef def;
    std::string ingredient, result;
    if (!stringOf(mod, memory, memSize, ingredientPtr, ingredientLen, ingredient) || !stringOf(mod, memory, memSize, resultPtr, resultLen, result)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    def.kind = kind;
    def.ingredient = {ingredient};  // (one item or tag, as a furnace's own recipe takes)
    def.result = result;
    def.count = count;
    def.cookingTime = cookingTime;
    def.experience = experience;
    *ret = static_cast<std::uint32_t>(mod->addCookingRecipe(std::move(def)));
    return nullptr;
}

FALCON_HOST(host_recipe_brewing) {
    FALCON_BEGIN();
    const std::uint32_t inputPtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t inputLen = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t reagentPtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t reagentLen = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t outputPtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t outputLen = static_cast<std::uint32_t>(args.i32());
    ModBrewingRecipeDef def;
    std::string reagent;
    if (!stringOf(mod, memory, memSize, inputPtr, inputLen, def.inputPotion) || !stringOf(mod, memory, memSize, reagentPtr, reagentLen, reagent) ||
        !stringOf(mod, memory, memSize, outputPtr, outputLen, def.outputPotion)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    def.reagent = {reagent};
    *ret = static_cast<std::uint32_t>(mod->addBrewingRecipe(std::move(def)));
    return nullptr;
}

// ---- the HUD -----------------------------------------------------------------------------------------------------------------------

FALCON_HOST(host_hud_size) {
    FALCON_BEGIN();
    // Two i32s: the width and the height of the screen this frame is drawn in, in GUI units - the same space hud_rect and hud_item take. A mod needs it
    // to place something against the edge or beside the hotbar, which is centred, so its position depends on the width.
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t cap = static_cast<std::uint32_t>(args.i32());
    auto* out = static_cast<std::uint8_t*>(memory);
    if (out == nullptr || static_cast<std::uint64_t>(ptr) + 8 > memSize) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    if (cap < 8) {
        *ret = static_cast<std::uint32_t>(kErrFull);
        return nullptr;
    }
    const ModBridge* bridge = mod->bridge();
    int width = 0, height = 0;
    if (bridge != nullptr && bridge->hudSize) bridge->hudSize(width, height);
    const std::int32_t numbers[2] = {static_cast<std::int32_t>(width), static_cast<std::int32_t>(height)};
    for (int i = 0; i < 2; ++i) {
        for (int byte = 0; byte < 4; ++byte) out[ptr + static_cast<std::uint32_t>(i * 4 + byte)] = static_cast<std::uint8_t>((static_cast<std::uint32_t>(numbers[i]) >> (byte * 8)) & 0xFFu);
    }
    *ret = 8;
    return nullptr;
}

FALCON_HOST(host_hud_clear) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermHud); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    mod->clearHud();
    *ret = static_cast<std::uint32_t>(kOk);
    return nullptr;
}

FALCON_HOST(host_hud_text) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermHud); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    HudCommand command;
    command.kind = HudCommand::Kind::Text;
    command.align = args.i32();
    command.x0 = static_cast<float>(args.i32());
    command.y0 = static_cast<float>(args.i32());
    command.color = static_cast<std::uint32_t>(args.i32());
    command.shadow = args.i32() != 0;
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    if (!stringOf(mod, memory, memSize, ptr, length, command.text)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    mod->addHud(std::move(command));
    *ret = static_cast<std::uint32_t>(kOk);
    return nullptr;
}

FALCON_HOST(host_hud_rect) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermHud); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    HudCommand command;
    command.kind = HudCommand::Kind::Rect;
    command.x0 = static_cast<float>(args.i32());
    command.y0 = static_cast<float>(args.i32());
    command.x1 = static_cast<float>(args.i32());
    command.y1 = static_cast<float>(args.i32());
    command.color = static_cast<std::uint32_t>(args.i32());
    mod->addHud(std::move(command));
    *ret = static_cast<std::uint32_t>(kOk);
    return nullptr;
}

FALCON_HOST(host_hud_gradient) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermHud); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    HudCommand command;
    command.kind = HudCommand::Kind::Gradient;
    command.x0 = static_cast<float>(args.i32());
    command.y0 = static_cast<float>(args.i32());
    command.x1 = static_cast<float>(args.i32());
    command.y1 = static_cast<float>(args.i32());
    command.color = static_cast<std::uint32_t>(args.i32());
    command.color2 = static_cast<std::uint32_t>(args.i32());
    mod->addHud(std::move(command));
    *ret = static_cast<std::uint32_t>(kOk);
    return nullptr;
}

FALCON_HOST(host_hud_sprite) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermHud); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    HudCommand command;
    command.kind = HudCommand::Kind::Sprite;
    command.x0 = static_cast<float>(args.i32());
    command.y0 = static_cast<float>(args.i32());
    command.x1 = static_cast<float>(args.i32());
    command.y1 = static_cast<float>(args.i32());
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    if (!stringOf(mod, memory, memSize, ptr, length, command.text)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    mod->addHud(std::move(command));
    *ret = static_cast<std::uint32_t>(kOk);
    return nullptr;
}

// hud_item: the picture of what one inventory slot holds, at (x, y), 16 x 16 like the game's own slot - its icon, its wear bar and its count. Only `hud` is
// asked for: it draws what the HUD already shows, and it answers no id (a mod that wants to know what it is drawing reads player_slot, behind `player`).
// The slot is checked here, where a status can still be answered; the client reads the stack itself where it draws, so what appears is the item the player has
// in that slot this frame.
FALCON_HOST(host_hud_item) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermHud); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const int slot = args.i32();
    HudCommand command;
    command.kind = HudCommand::Kind::Item;
    command.align = args.i32();
    command.x0 = static_cast<float>(args.i32());
    command.y0 = static_cast<float>(args.i32());
    command.shadow = args.i32() != 0;
    const ModBridge* bridge = mod->bridge();
    std::string item;
    int count = 0;
    if (bridge == nullptr || !bridge->playerSlot || !bridge->hasWorld()) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    if (bridge->playerSlot(slot, item, count) < 0) {  // (a slot the inventory does not have; an empty one is fine and draws nothing)
        *ret = static_cast<std::uint32_t>(kErrInvalid);
        return nullptr;
    }
    command.slot = slot;
    mod->addHud(std::move(command));
    *ret = static_cast<std::uint32_t>(kOk);
    return nullptr;
}

// ---- particles ---------------------------------------------------------------------------------------------------------------------------

FALCON_HOST(host_particles_spawn) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermParticles); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    ModParticleBurst burst;
    burst.x = static_cast<double>(args.f32());
    burst.y = static_cast<double>(args.f32());
    burst.z = static_cast<double>(args.f32());
    burst.vx = static_cast<double>(args.f32());
    burst.vy = static_cast<double>(args.f32());
    burst.vz = static_cast<double>(args.f32());
    burst.count = args.i32();
    burst.spread = args.f32();
    burst.speed = args.f32();
    burst.lifetime = args.f32();
    burst.size = args.f32();
    const std::uint32_t colour = static_cast<std::uint32_t>(args.i32());
    const int flags = args.i32();
    if (!stringOf(mod, memory, memSize, ptr, length, burst.name)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    // The tint is an ARGB colour as the HUD's are, and the alpha is not used (a particle's own picture says how solid it is).
    burst.colour = {static_cast<float>((colour >> 16) & 0xFFu) / 255.0f, static_cast<float>((colour >> 8) & 0xFFu) / 255.0f,
                    static_cast<float>(colour & 0xFFu) / 255.0f};
    burst.fullBright = (flags & 1) != 0;
    *ret = static_cast<std::uint32_t>(mod->spawnParticles(burst));
    return nullptr;
}

// ---- displays ----------------------------------------------------------------------------------------------------------------------------
// Every one of them reads its payload first (a name, or nothing for a mod entity), then the place it is put in; then the display is the mod's, by id.

// The name and the place a block, item or text display starts with.
bool readDisplayPlace(Mod* mod, void* memory, std::uint32_t memSize, Args& args, ModDisplay& display) {
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    display.x = static_cast<double>(args.f32());
    display.y = static_cast<double>(args.f32());
    display.z = static_cast<double>(args.f32());
    return stringOf(mod, memory, memSize, ptr, length, display.name);
}

FALCON_HOST(host_display_spawn_block) {
    FALCON_BEGIN();
    ModDisplay display;
    display.kind = kDisplayBlock;
    if (!readDisplayPlace(mod, memory, memSize, args, display)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->spawnModDisplay(std::move(display)));
    return nullptr;
}

FALCON_HOST(host_display_spawn_item) {
    FALCON_BEGIN();
    ModDisplay display;
    display.kind = kDisplayItem;
    if (!readDisplayPlace(mod, memory, memSize, args, display)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->spawnModDisplay(std::move(display)));
    return nullptr;
}

FALCON_HOST(host_display_spawn_text) {
    FALCON_BEGIN();
    ModDisplay display;
    display.kind = kDisplayText;
    if (!readDisplayPlace(mod, memory, memSize, args, display)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->spawnModDisplay(std::move(display)));
    return nullptr;
}

FALCON_HOST(host_display_spawn_mod) {
    FALCON_BEGIN();
    ModDisplay display;
    display.kind = kDisplayMod;
    display.tag = args.i32();  // the mod's own number, given back to it in kEventModEntityTick
    display.x = static_cast<double>(args.f32());
    display.y = static_cast<double>(args.f32());
    display.z = static_cast<double>(args.f32());
    *ret = static_cast<std::uint32_t>(mod->spawnModDisplay(std::move(display)));
    return nullptr;
}

FALCON_HOST(host_display_set_transform) {
    FALCON_BEGIN();
    const int id = args.i32();
    const std::array<float, 3> translation{args.f32(), args.f32(), args.f32()};
    const std::array<float, 4> rotation{args.f32(), args.f32(), args.f32(), args.f32()};  // a quaternion: x, y, z, w
    const std::array<float, 3> scale{args.f32(), args.f32(), args.f32()};
    const int ticks = args.i32();
    *ret = static_cast<std::uint32_t>(mod->editModDisplay(id, [translation, rotation, scale, ticks](ModDisplay& display) {
        display.translation = translation;
        display.rotation = rotation;
        display.scale = scale;
        display.interpolationTicks = std::max(0, ticks);  // (how many ticks the change is eased over)
    }));
    return nullptr;
}

FALCON_HOST(host_display_set_right_rotation) {
    FALCON_BEGIN();
    const int id = args.i32();
    const std::array<float, 4> rotation{args.f32(), args.f32(), args.f32(), args.f32()};
    *ret = static_cast<std::uint32_t>(mod->editModDisplay(id, [rotation](ModDisplay& display) { display.rightRotation = rotation; }));
    return nullptr;
}

FALCON_HOST(host_display_set_billboard) {
    FALCON_BEGIN();
    const int id = args.i32();
    const int mode = args.i32();
    if (mode < kBillboardFixed || mode > kBillboardCenter) {
        *ret = static_cast<std::uint32_t>(kErrInvalid);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->editModDisplay(id, [mode](ModDisplay& display) { display.billboard = mode; }));
    return nullptr;
}

FALCON_HOST(host_display_set_text) {
    FALCON_BEGIN();
    const int id = args.i32();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    std::string text;
    if (!stringOf(mod, memory, memSize, ptr, length, text)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->editModDisplay(id, [&text](ModDisplay& display) { display.name = text; }));
    return nullptr;
}

FALCON_HOST(host_display_set_text_style) {
    FALCON_BEGIN();
    const int id = args.i32();
    const std::uint32_t background = static_cast<std::uint32_t>(args.i32());
    const int opacity = args.i32();
    const int lineWidth = args.i32();
    const int flags = args.i32();
    *ret = static_cast<std::uint32_t>(mod->editModDisplay(id, [background, opacity, lineWidth, flags](ModDisplay& display) {
        display.background = background;
        display.opacity = std::clamp(opacity, 0, 255);
        display.lineWidth = std::clamp(lineWidth, 0, 2000);
        display.shadow = (flags & 1) != 0;
        display.seeThrough = (flags & 2) != 0;
    }));
    return nullptr;
}

FALCON_HOST(host_display_set_brightness) {
    FALCON_BEGIN();
    const int id = args.i32();
    const int brightness = args.i32();
    if (brightness > 255 || brightness < -1) {  // (-1: the light of the world; else (block << 4) | sky, 0..15 each)
        *ret = static_cast<std::uint32_t>(kErrInvalid);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->editModDisplay(id, [brightness](ModDisplay& display) { display.brightness = brightness; }));
    return nullptr;
}

FALCON_HOST(host_display_set_model) {
    FALCON_BEGIN();
    const int id = args.i32();
    const int model = args.i32();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    const float scale = args.f32();
    const float yaw = args.f32();
    if (model < kModelNone || model > kModelBlock) {
        *ret = static_cast<std::uint32_t>(kErrInvalid);
        return nullptr;
    }
    std::string name;
    if (!stringOf(mod, memory, memSize, ptr, length, name)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->editModDisplay(id, [model, &name, scale, yaw](ModDisplay& display) {
        display.model = model;
        display.name = name;
        display.modelScale = std::clamp(scale, 0.01f, 16.0f);
        display.modelYaw = std::clamp(yaw, -36000.0f, 36000.0f);
    }));
    return nullptr;
}

FALCON_HOST(host_display_move) {
    FALCON_BEGIN();
    const int id = args.i32();
    const double x = static_cast<double>(args.f32());
    const double y = static_cast<double>(args.f32());
    const double z = static_cast<double>(args.f32());
    *ret = static_cast<std::uint32_t>(mod->moveModDisplay(id, x, y, z));
    return nullptr;
}

FALCON_HOST(host_display_remove) {
    FALCON_BEGIN();
    *ret = static_cast<std::uint32_t>(mod->removeModDisplay(args.i32()));
    return nullptr;
}

FALCON_HOST(host_display_clear) {
    FALCON_BEGIN();
    *ret = static_cast<std::uint32_t>(mod->clearModDisplays());
    return nullptr;
}

FALCON_HOST(host_display_number) {
    FALCON_BEGIN();
    const int id = args.i32();
    const int which = args.i32();
    *reinterpret_cast<float*>(ret) = mod->modDisplayNumber(id, which);  // (an f32 return: the same slot)
    return nullptr;
}

// ---- the world and the player ------------------------------------------------------------------------------------------------------

FALCON_HOST(host_world_open) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermWorld); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const ModBridge* bridge = mod->bridge();
    *ret = static_cast<std::uint32_t>((bridge && bridge->hasWorld()) ? 1 : 0);
    return nullptr;
}

FALCON_HOST(host_world_block) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermWorld); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const int x = args.i32(), y = args.i32(), z = args.i32();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t cap = static_cast<std::uint32_t>(args.i32());
    const ModBridge* bridge = mod->bridge();
    std::string name;
    if (bridge == nullptr || !bridge->blockAt || !bridge->hasWorld() || !bridge->blockAt(x, y, z, name)) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->writeMemory(memory, memSize, ptr, cap, name));
    return nullptr;
}

FALCON_HOST(host_world_set_block) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermWorld); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const int x = args.i32(), y = args.i32(), z = args.i32();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    std::string name;
    if (!stringOf(mod, memory, memSize, ptr, length, name)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->setBlock || !bridge->hasWorld()) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    if (const std::int32_t status = mod->countWorldWrites(1); status != kOk) {  // (this tick's allowance of block writes, docs/mods/sandbox.md)
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const bool changed = bridge->setBlock(x, y, z, name);
    *ret = static_cast<std::uint32_t>(changed ? kOk : kErrInvalid);
    return nullptr;
}

FALCON_HOST(host_world_spawn_item) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermWorld); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    const int count = args.i32();
    const double x = static_cast<double>(args.f32());
    const double y = static_cast<double>(args.f32());
    const double z = static_cast<double>(args.f32());
    std::string item;
    if (!stringOf(mod, memory, memSize, ptr, length, item)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->spawnItem || !bridge->hasWorld()) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(bridge->spawnItem(item, std::clamp(count, 1, 64), x, y, z) ? kOk : kErrInvalid);
    return nullptr;
}

FALCON_HOST(host_world_time) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermWorld); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    // The world's own clock (the day's tick count), through the bridge: there is no world at all without a session.
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->worldTime || !bridge->hasWorld()) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(static_cast<std::int32_t>(bridge->worldTime()));
    return nullptr;
}

FALCON_HOST(host_world_text) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermWorld); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const int which = args.i32();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t cap = static_cast<std::uint32_t>(args.i32());
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->worldText || !bridge->hasWorld()) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->writeMemory(memory, memSize, ptr, cap, bridge->worldText(which)));
    return nullptr;
}

FALCON_HOST(host_player_number) {
    FALCON_BEGIN();
    const int which = args.i32();
    // The first numbers are the version 1 ones, behind `world` as they always were; the rest are behind `player` (api.hpp's PlayerNumber says which).
    if (const std::int32_t status = mod->requirePermission(which < kPlayerMaxHealth ? kPermWorld : kPermPlayer); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->playerNumber) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    const float value = bridge->playerNumber(which);
    *reinterpret_cast<float*>(ret) = value;  // (an f32 return: the same slot, read as a float by the module)
    return nullptr;
}

// ---- the world, version 2: the writes and the queries the façade has (world/mod_world.hpp) ------------------------------------------------
// Every one of them needs the `world` permission, and every write is counted against this tick's allowance (SandboxLimits::maxWorldWritesPerTick) before it
// happens: a mod that asks for one fill too many is refused whole, not given a part of it.

FALCON_HOST(host_world_fill) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermWorld); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const int x0 = args.i32(), y0 = args.i32(), z0 = args.i32(), x1 = args.i32(), y1 = args.i32(), z1 = args.i32();
    const std::uint32_t statePtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t stateLen = static_cast<std::uint32_t>(args.i32());
    const int mode = args.i32();
    const std::uint32_t filterPtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t filterLen = static_cast<std::uint32_t>(args.i32());
    std::string state, filter;
    if (!stringOf(mod, memory, memSize, statePtr, stateLen, state) || !stringOf(mod, memory, memSize, filterPtr, filterLen, filter)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->fill || !bridge->hasWorld()) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    if (mode < 0 || mode > 4) {
        *ret = static_cast<std::uint32_t>(kErrInvalid);
        return nullptr;
    }
    // The box counts against this tick's allowance before it is written (in 64 bits: two corners a mod passes may be an int apart from overflowing).
    const auto side = [](int a, int b) { return static_cast<long long>(std::llabs(static_cast<long long>(a) - static_cast<long long>(b))) + 1; };
    const long long volume = side(x1, x0) * side(y1, y0) * side(z1, z0);
    const std::int32_t refusal = mod->countWorldWrites(volume > static_cast<long long>(mod->limits().maxWorldWritesPerTick)
                                                           ? mod->limits().maxWorldWritesPerTick + 1
                                                           : static_cast<int>(volume));
    if (refusal != kOk) {
        *ret = static_cast<std::uint32_t>(refusal);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(bridge->fill(x0, y0, z0, x1, y1, z1, state, mode, filter));
    return nullptr;
}

FALCON_HOST(host_world_break_block) {
    FALCON_BEGIN();
    const int x = args.i32(), y = args.i32(), z = args.i32();
    if (const std::int32_t status = mod->countWorldWrites(1); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->breakBlock || !bridge->hasWorld()) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(bridge->breakBlock(x, y, z) ? kOk : kErrInvalid);
    return nullptr;
}

FALCON_HOST(host_world_explode) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermWorld); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const double x = static_cast<double>(args.f32());
    const double y = static_cast<double>(args.f32());
    const double z = static_cast<double>(args.f32());
    const float power = args.f32();
    const bool fire = args.i32() != 0;
    if (power <= 0.0f) {
        *ret = static_cast<std::uint32_t>(kErrInvalid);
        return nullptr;
    }
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->explode || !bridge->hasWorld()) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    // A bang is its own cost: the façade refuses one over kModMaxExplosionPower (four TNT) as a whole, and what it destroyed counts against the tick.
    const int destroyed = bridge->explode(x, y, z, power, fire);
    if (destroyed < 0) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(destroyed);
    return nullptr;
}

FALCON_HOST(host_world_spawn_mob) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermWorld); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t len = static_cast<std::uint32_t>(args.i32());
    const double x = static_cast<double>(args.f32());
    const double y = static_cast<double>(args.f32());
    const double z = static_cast<double>(args.f32());
    std::string type;
    if (!stringOf(mod, memory, memSize, ptr, len, type)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->spawnMob || !bridge->hasWorld()) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    const int id = bridge->spawnMob(type, x, y, z);
    *ret = static_cast<std::uint32_t>(id > 0 ? id : kErrInvalid);
    return nullptr;
}

FALCON_HOST(host_world_light) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermWorld); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const int x = args.i32(), y = args.i32(), z = args.i32();
    const ModBridge* bridge = mod->bridge();
    int sky = 0, block = 0;
    if (bridge == nullptr || !bridge->light || !bridge->hasWorld() || !bridge->light(x, y, z, sky, block)) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    // The two lights of a cell as one number: the sky's in bits 8-11, the blocks' in bits 0-3 (so a call answers a value, never a buffer to fill).
    *ret = static_cast<std::uint32_t>((std::clamp(sky, 0, 15) << 8) | std::clamp(block, 0, 15));
    return nullptr;
}

FALCON_HOST(host_world_biome) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermWorld); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const int x = args.i32(), y = args.i32(), z = args.i32();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t cap = static_cast<std::uint32_t>(args.i32());
    const ModBridge* bridge = mod->bridge();
    std::string name;
    if (bridge == nullptr || !bridge->biome || !bridge->hasWorld() || !bridge->biome(x, y, z, name)) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->writeMemory(memory, memSize, ptr, cap, name));
    return nullptr;
}

FALCON_HOST(host_world_block_state) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermWorld); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const int x = args.i32(), y = args.i32(), z = args.i32();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t cap = static_cast<std::uint32_t>(args.i32());
    const ModBridge* bridge = mod->bridge();
    std::string name;
    if (bridge == nullptr || !bridge->blockState || !bridge->hasWorld() || !bridge->blockState(x, y, z, name)) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->writeMemory(memory, memSize, ptr, cap, name));
    return nullptr;
}

FALCON_HOST(host_world_chunk_loaded) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermWorld); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const int x = args.i32(), z = args.i32();
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->hasWorld()) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    // A column is loaded when its block can be read at all: the block at the bottom of it is the world's own answer to that.
    std::string ignored;
    *ret = static_cast<std::uint32_t>(bridge->blockAt && bridge->blockAt(x, 0, z, ignored) ? 1 : 0);
    return nullptr;
}

FALCON_HOST(host_world_top) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermWorld); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const int x = args.i32(), z = args.i32();
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->topAt || !bridge->hasWorld()) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(bridge->topAt(x, z));
    return nullptr;
}

FALCON_HOST(host_world_raycast) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermWorld); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const std::array<double, 3> origin{static_cast<double>(args.f32()), static_cast<double>(args.f32()), static_cast<double>(args.f32())};
    const std::array<double, 3> direction{static_cast<double>(args.f32()), static_cast<double>(args.f32()), static_cast<double>(args.f32())};
    const double reach = static_cast<double>(args.f32());
    const std::uint32_t numPtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t blockPtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t blockCap = static_cast<std::uint32_t>(args.i32());
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->raycast || !bridge->hasWorld()) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    ModWorldHit hit;
    if (!bridge->raycast(origin, direction, reach, hit)) {
        *ret = 0;  // (nothing was hit: not an error)
        return nullptr;
    }
    // The numbers go where the mod asked for them: eight i32/f32 words (x, y, z, face, distance as f32, and the place a block would go).
    const std::array<std::int32_t, 8> numbers{hit.x, hit.y, hit.z, hit.face, 0, hit.place[0], hit.place[1], hit.place[2]};
    auto* out = static_cast<std::uint8_t*>(memory);
    if (out == nullptr || static_cast<std::uint64_t>(numPtr) + numbers.size() * 4 > memSize) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    for (std::size_t i = 0; i < numbers.size(); ++i) {
        std::uint32_t bits = 0;
        if (i == 4) {
            const float distance = static_cast<float>(hit.distance);
            std::memcpy(&bits, &distance, sizeof(bits));
        } else {
            bits = static_cast<std::uint32_t>(numbers[i]);
        }
        for (int byte = 0; byte < 4; ++byte) out[numPtr + i * 4 + static_cast<std::size_t>(byte)] = static_cast<std::uint8_t>((bits >> (byte * 8)) & 0xFFu);
    }
    *ret = static_cast<std::uint32_t>(mod->writeMemory(memory, memSize, blockPtr, blockCap, hit.block));
    return nullptr;
}

FALCON_HOST(host_world_dimension_loaded) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermWorld); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const int which = args.i32();
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->dimensionLoaded || !bridge->hasWorld()) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(bridge->dimensionLoaded(which) ? 1 : 0);
    return nullptr;
}

// ---- the player, version 2: the reads go through player_number, these are the writes and the inventory -----------------------------------------

FALCON_HOST(host_player_set_number) {
    FALCON_BEGIN();
    const int which = args.i32();
    const float value = args.f32();
    if (const std::int32_t status = mod->countPlayerWrite(); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    if (which != kPlayerHealth && which != kPlayerFood && which != kPlayerSaturation && which != kPlayerGameType && which != kPlayerSelectedSlot) {
        *ret = static_cast<std::uint32_t>(kErrInvalid);  // (the position and the velocity have calls of their own)
        return nullptr;
    }
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->setPlayerNumber || !bridge->hasWorld()) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(bridge->setPlayerNumber(which, value) ? kOk : kErrUnavailable);
    return nullptr;
}

FALCON_HOST(host_player_add_experience) {
    FALCON_BEGIN();
    const int points = args.i32();
    if (const std::int32_t status = mod->countPlayerWrite(); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->addExperience || !bridge->hasWorld()) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(bridge->addExperience(points > 0 ? std::min(points, 100000) : 0) ? kOk : kErrUnavailable);
    return nullptr;
}

FALCON_HOST(host_player_teleport) {
    FALCON_BEGIN();
    const double x = static_cast<double>(args.f32());
    const double y = static_cast<double>(args.f32());
    const double z = static_cast<double>(args.f32());
    const float yaw = args.f32();
    const float pitch = args.f32();
    const bool turn = args.i32() != 0;
    if (const std::int32_t status = mod->countPlayerWrite(); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->teleport || !bridge->hasWorld()) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(bridge->teleport(x, y, z, turn, yaw, pitch) ? kOk : kErrUnavailable);
    return nullptr;
}

FALCON_HOST(host_player_set_velocity) {
    FALCON_BEGIN();
    const double vx = static_cast<double>(args.f32());
    const double vy = static_cast<double>(args.f32());
    const double vz = static_cast<double>(args.f32());
    if (const std::int32_t status = mod->countPlayerWrite(); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->setVelocity || !bridge->hasWorld()) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(bridge->setVelocity(vx, vy, vz) ? kOk : kErrUnavailable);
    return nullptr;
}

FALCON_HOST(host_player_slot) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermPlayer); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const int slot = args.i32();
    const std::uint32_t numPtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t namePtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t nameCap = static_cast<std::uint32_t>(args.i32());
    const ModBridge* bridge = mod->bridge();
    std::string item;
    int count = 0;
    if (bridge == nullptr || !bridge->playerSlot || !bridge->hasWorld()) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    const int answer = bridge->playerSlot(slot, item, count);
    if (answer < 0) {
        *ret = static_cast<std::uint32_t>(kErrInvalid);  // (a slot the inventory does not have)
        return nullptr;
    }
    // The count goes in a buffer as one i32: the call answers whether there is anything there (so an empty slot and a bad slot are two answers).
    auto* out = static_cast<std::uint8_t*>(memory);
    if (out == nullptr || static_cast<std::uint64_t>(numPtr) + 4 > memSize) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    const std::uint32_t bits = static_cast<std::uint32_t>(count);
    for (int byte = 0; byte < 4; ++byte) out[numPtr + static_cast<std::uint32_t>(byte)] = static_cast<std::uint8_t>((bits >> (byte * 8)) & 0xFFu);
    if (answer == 0) {  // (an empty slot: nothing to write, and the id is "")
        *ret = 0;
        return nullptr;
    }
    const std::int32_t written = mod->writeMemory(memory, memSize, namePtr, nameCap, item);
    *ret = static_cast<std::uint32_t>(written < 0 ? written : 1);
    return nullptr;
}

// player_slot_damage: how worn what a slot holds is. `which` picks the number - 0 the wear, 1 the item's own maximum (0 for an item that cannot be damaged) -
// rather than one packed word, because the two do not fit: register_item takes a maxDamage up to 100000, more than the 16 bits a packed half would leave, and a
// mod that draws a wear bar needs the two numbers apart anyway (damage / maxDamage is the fraction). An empty slot answers 0 for both: there is nothing there
// and it is not worn, so a mod can walk the armour slots without asking player_slot first.
FALCON_HOST(host_player_slot_damage) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermPlayer); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const int slot = args.i32();
    const int which = args.i32();
    if (which != 0 && which != 1) {
        *ret = static_cast<std::uint32_t>(kErrInvalid);  // (neither the wear nor the maximum: not a question this call can answer)
        return nullptr;
    }
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->playerSlotDamage || !bridge->hasWorld()) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    int damage = 0, maxDamage = 0;
    if (bridge->playerSlotDamage(slot, damage, maxDamage) < 0) {
        *ret = static_cast<std::uint32_t>(kErrInvalid);  // (a slot the inventory does not have)
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(which == 0 ? damage : maxDamage);
    return nullptr;
}

FALCON_HOST(host_player_count) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermPlayer); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t len = static_cast<std::uint32_t>(args.i32());
    std::string item;
    if (!stringOf(mod, memory, memSize, ptr, len, item)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->countItem || !bridge->hasWorld()) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(std::max(0, bridge->countItem(item)));
    return nullptr;
}

FALCON_HOST(host_player_give) {
    FALCON_BEGIN();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t len = static_cast<std::uint32_t>(args.i32());
    const int count = args.i32();
    std::string item;
    if (!stringOf(mod, memory, memSize, ptr, len, item)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    if (const std::int32_t status = mod->countPlayerWrite(); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->giveItem || !bridge->hasWorld()) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    if (count <= 0 || count > 6400) {
        *ret = static_cast<std::uint32_t>(kErrInvalid);  // (a hundred stacks is not a give, it is a mistake)
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(std::max(0, bridge->giveItem(item, count)));
    return nullptr;
}

FALCON_HOST(host_player_take) {
    FALCON_BEGIN();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t len = static_cast<std::uint32_t>(args.i32());
    const int count = args.i32();
    std::string item;
    if (!stringOf(mod, memory, memSize, ptr, len, item)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    if (const std::int32_t status = mod->countPlayerWrite(); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->takeItem || !bridge->hasWorld()) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(std::max(0, bridge->takeItem(item, std::clamp(count, 1, 6400))));
    return nullptr;
}

FALCON_HOST(host_player_set_slot) {
    FALCON_BEGIN();
    const int slot = args.i32();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t len = static_cast<std::uint32_t>(args.i32());
    const int count = args.i32();
    std::string item;
    if (!stringOf(mod, memory, memSize, ptr, len, item)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    if (const std::int32_t status = mod->countPlayerWrite(); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->setSlot || !bridge->hasWorld()) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(bridge->setSlot(slot, item, std::clamp(count, 1, 64)) ? kOk : kErrInvalid);
    return nullptr;
}

// ---- the data a mod keeps in the world that is open (the `storage` permission) --------------------------------------------------------------

FALCON_HOST(host_data_set) {
    FALCON_BEGIN();
    const std::uint32_t keyPtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t keyLen = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t valPtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t valLen = static_cast<std::uint32_t>(args.i32());
    std::string key, value;
    if (!stringOf(mod, memory, memSize, keyPtr, keyLen, key)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    if (valLen > kMaxHostString * 16) {  // (a value is a small thing: what a mod keeps of a structure is not its data store)
        *ret = static_cast<std::uint32_t>(kErrFull);
        return nullptr;
    }
    if (!stringOf(mod, memory, memSize, valPtr, valLen, value)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->dataSet(key, value));
    return nullptr;
}

FALCON_HOST(host_data_get) {
    FALCON_BEGIN();
    const std::uint32_t keyPtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t keyLen = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t valPtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t valCap = static_cast<std::uint32_t>(args.i32());
    std::string key, value;
    if (!stringOf(mod, memory, memSize, keyPtr, keyLen, key)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    const std::int32_t status = mod->dataGet(key, value);
    if (status != kOk) {  // (kErrInvalid: this mod has no such key. The value's buffer is left as it was.)
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->writeMemory(memory, memSize, valPtr, valCap, value));
    return nullptr;
}

FALCON_HOST(host_data_remove) {
    FALCON_BEGIN();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t len = static_cast<std::uint32_t>(args.i32());
    std::string key;
    if (!stringOf(mod, memory, memSize, ptr, len, key)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->dataRemove(key));
    return nullptr;
}

FALCON_HOST(host_data_keys) {
    FALCON_BEGIN();
    const int index = args.i32();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t cap = static_cast<std::uint32_t>(args.i32());
    if (mod->requirePermission(kPermStorage) != kOk) {
        *ret = static_cast<std::uint32_t>(kErrPermission);
        return nullptr;
    }
    if (index < 0) {
        *ret = static_cast<std::uint32_t>(kErrInvalid);
        return nullptr;
    }
    const std::vector<std::string> keys = mod->dataKeys();
    if (static_cast<std::size_t>(index) >= keys.size()) {
        *ret = static_cast<std::uint32_t>(kErrInvalid);  // (past the last key: how a mod walks them)
        return nullptr;
    }
    mod->noteStoredKey(keys[static_cast<std::size_t>(index)]);
    *ret = static_cast<std::uint32_t>(mod->writeMemory(memory, memSize, ptr, cap, keys[static_cast<std::size_t>(index)]));
    return nullptr;
}

FALCON_HOST(host_data_count) {
    FALCON_BEGIN();
    if (mod->requirePermission(kPermStorage) != kOk) {
        *ret = static_cast<std::uint32_t>(kErrPermission);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->dataKeys().size());
    return nullptr;
}

// ---- the mod's own entities (the `entities` permission) ------------------------------------------------------------------------------------

FALCON_HOST(host_entity_spawn) {
    FALCON_BEGIN();
    if (mod->requirePermission(kPermEntities) != kOk) {
        *ret = static_cast<std::uint32_t>(kErrPermission);
        return nullptr;
    }
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t len = static_cast<std::uint32_t>(args.i32());
    const double x = static_cast<double>(args.f32());
    const double y = static_cast<double>(args.f32());
    const double z = static_cast<double>(args.f32());
    const int tag = args.i32();
    ModEntitySpec spec;
    if (!stringOf(mod, memory, memSize, ptr, len, spec.type)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    spec.tag = tag;
    spec.x = x;
    spec.y = y;
    spec.z = z;
    *ret = static_cast<std::uint32_t>(mod->spawnEntity(std::move(spec)));
    return nullptr;
}

FALCON_HOST(host_entity_set_text) {
    FALCON_BEGIN();
    const int id = args.i32();
    const int which = args.i32();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t len = static_cast<std::uint32_t>(args.i32());
    std::string text;
    if (!stringOf(mod, memory, memSize, ptr, len, text)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    // 0: what it is called (the mod's own name for it, which the save keeps), 1: the picture of its own model.
    *ret = static_cast<std::uint32_t>(mod->editEntity(id, [which, &text](ModEntitySpec& spec) {
        if (which == 0) spec.type = text;
        else spec.texture = text;
    }));
    return nullptr;
}

FALCON_HOST(host_entity_set_model) {
    FALCON_BEGIN();
    const int id = args.i32();
    const int kind = args.i32();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t len = static_cast<std::uint32_t>(args.i32());
    if (kind < kEntityModelNone || kind > kEntityModelCustom) {
        *ret = static_cast<std::uint32_t>(kErrInvalid);
        return nullptr;
    }
    std::string name;
    if (!stringOf(mod, memory, memSize, ptr, len, name)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->editEntity(id, [kind, &name](ModEntitySpec& spec) {
        spec.modelKind = kind;
        if (kind != kEntityModelCustom) spec.name = name;  // (an item's or a block's id; the boxes of a model of its own are its parts)
    }));
    return nullptr;
}

FALCON_HOST(host_entity_model_part) {
    FALCON_BEGIN();
    const int id = args.i32();
    const int index = args.i32();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t len = static_cast<std::uint32_t>(args.i32());
    const Record record(mod, memory, memSize, ptr, len);
    if (!record.valid()) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    ModEntityPart part;
    part.pivot = {record.f32(4, 0.0f), record.f32(8, 0.0f), record.f32(12, 0.0f)};
    part.rotation = {record.f32(16, 0.0f), record.f32(20, 0.0f), record.f32(24, 0.0f)};
    part.origin = {record.f32(28, -2.0f), record.f32(32, 0.0f), record.f32(36, -2.0f)};
    part.size = {record.f32(40, 4.0f), record.f32(44, 24.0f), record.f32(48, 4.0f)};
    part.tint = {record.f32(52, 1.0f), record.f32(56, 1.0f), record.f32(60, 1.0f)};
    part.uv = {record.f32(64, 0.0f), record.f32(68, 0.0f)};
    part.textureSize = {record.f32(72, 64.0f), record.f32(76, 64.0f)};
    if (index < 0) {
        *ret = static_cast<std::uint32_t>(kErrInvalid);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->editEntity(id, [index, &part](ModEntitySpec& spec) {
        spec.modelKind = kEntityModelCustom;
        if (static_cast<std::size_t>(index) >= spec.parts.size()) spec.parts.resize(static_cast<std::size_t>(index) + 1);  // (a part is put where the mod says)
        spec.parts[static_cast<std::size_t>(index)] = part;
    }));
    return nullptr;
}

FALCON_HOST(host_entity_model_clear) {
    FALCON_BEGIN();
    const int id = args.i32();
    *ret = static_cast<std::uint32_t>(mod->editEntity(id, [](ModEntitySpec& spec) {
        spec.parts.clear();
        spec.modelKind = kEntityModelCustom;  // (cleared: a model of nothing, until a part is put in it)
    }));
    return nullptr;
}

FALCON_HOST(host_entity_number) {
    FALCON_BEGIN();
    const int id = args.i32();
    const int which = args.i32();
    *reinterpret_cast<float*>(ret) = mod->entityNumber(id, which);
    return nullptr;
}

FALCON_HOST(host_entity_set_number) {
    FALCON_BEGIN();
    const int id = args.i32();
    const int which = args.i32();
    const float value = args.f32();
    if (which < 0 || which >= kEntityCount) {
        *ret = static_cast<std::uint32_t>(kErrInvalid);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->setEntityNumber(id, which, value));
    return nullptr;
}

FALCON_HOST(host_entity_set_flag) {
    FALCON_BEGIN();
    const int id = args.i32();
    const int flag = args.i32();
    const bool on = args.i32() != 0;
    *ret = static_cast<std::uint32_t>(mod->setEntityFlag(id, flag, on));
    return nullptr;
}

FALCON_HOST(host_entity_move) {
    FALCON_BEGIN();
    const int id = args.i32();
    const double x = static_cast<double>(args.f32());
    const double y = static_cast<double>(args.f32());
    const double z = static_cast<double>(args.f32());
    *ret = static_cast<std::uint32_t>(mod->moveEntity(id, x, y, z));
    return nullptr;
}

FALCON_HOST(host_entity_hurt) {
    FALCON_BEGIN();
    const int id = args.i32();
    const float amount = args.f32();
    const int source = args.i32();
    *ret = static_cast<std::uint32_t>(mod->hurtEntity(id, amount, source));
    return nullptr;
}

FALCON_HOST(host_entity_remove) {
    FALCON_BEGIN();
    *ret = static_cast<std::uint32_t>(mod->removeEntity(args.i32()));
    return nullptr;
}

FALCON_HOST(host_entity_clear) {
    FALCON_BEGIN();
    *ret = static_cast<std::uint32_t>(mod->clearEntities());
    return nullptr;
}

// What the event being delivered may do to a blow its entity takes: the amount the mod lets through, in the world's own health points (2 is a heart). It
// only means anything inside kEventEntityHurt or kEventEntityAttacked, and the client reads it back once the handler has answered.
FALCON_HOST(host_entity_incoming_damage) {
    FALCON_BEGIN();
    if (mod->requirePermission(kPermEntities) != kOk) {
        *ret = static_cast<std::uint32_t>(kErrPermission);
        return nullptr;
    }
    mod->setIncomingDamage(args.f32());
    *ret = static_cast<std::uint32_t>(kOk);
    return nullptr;
}

// ---- emitters (the `particles` permission) ---------------------------------------------------------------------------------------------

// The spec in the mod's memory (api.hpp's EmitterRecord), with the particle's name as the call's own string.
ModEmitterSpec readEmitterSpec(Mod* mod, void* memory, std::uint32_t memSize, Args& args, bool& ok) {
    const std::uint32_t namePtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t nameLen = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t len = static_cast<std::uint32_t>(args.i32());
    ModEmitterSpec spec;
    const Record record(mod, memory, memSize, ptr, len);
    ok = record.valid() && stringOf(mod, memory, memSize, namePtr, nameLen, spec.name);
    if (!ok) return spec;
    spec.shape = record.i32(4, 0);
    spec.motion = record.i32(8, 0);
    spec.anchor = record.i32(12, 0);
    spec.x = static_cast<double>(record.f32(16, 0.0f));
    spec.y = static_cast<double>(record.f32(20, 0.0f));
    spec.z = static_cast<double>(record.f32(24, 0.0f));
    spec.axis = {static_cast<double>(record.f32(28, 0.0f)), static_cast<double>(record.f32(32, 1.0f)), static_cast<double>(record.f32(36, 0.0f))};
    spec.radius = static_cast<double>(record.f32(40, 0.5f));
    spec.length = static_cast<double>(record.f32(44, 1.0f));
    spec.halfExtents = {static_cast<double>(record.f32(48, 0.5f)), static_cast<double>(record.f32(52, 0.5f)), static_cast<double>(record.f32(56, 0.5f))};
    spec.velocity = {static_cast<double>(record.f32(60, 0.0f)), static_cast<double>(record.f32(64, 0.0f)), static_cast<double>(record.f32(68, 0.0f))};
    spec.rate = record.f32(72, 10.0f);
    spec.speedMin = record.f32(76, 0.05f);
    spec.speedMax = record.f32(80, 0.1f);
    spec.spread = record.f32(84, 0.0f);
    spec.lifetimeMin = record.f32(88, 0.5f);
    spec.lifetimeMax = record.f32(92, 1.0f);
    spec.sizeMin = record.f32(96, 0.1f);
    spec.sizeMax = record.f32(100, 0.1f);
    spec.colour = tintOf(static_cast<std::uint32_t>(record.i32(104, 0x00FFFFFF)));
    spec.colourEnd = tintOf(static_cast<std::uint32_t>(record.i32(108, record.i32(104, 0x00FFFFFF))));
    spec.alpha = record.f32(112, 1.0f);
    if (const std::int32_t flags = record.i32(116, -1); flags >= 0) {
        spec.fullBright = (flags & 1) != 0;
        spec.collide = (flags & 2) != 0;
    }
    spec.gravity = record.f32(120, 0.04f);
    spec.drag = record.f32(124, 0.98f);
    spec.groundDrag = record.f32(128, 0.7f);
    spec.bounce = record.f32(132, 0.0f);
    spec.pull = record.f32(136, 0.0f);
    spec.sizeCurve = record.i32(140, 0);
    spec.alphaCurve = record.i32(144, 0);
    spec.blend = record.i32(148, 0);
    spec.facing = record.i32(152, 0);
    spec.duration = static_cast<double>(record.f32(156, 10.0f));
    spec.layer = record.i32(160, -1);
    return spec;
}

FALCON_HOST(host_emitter_add) {
    FALCON_BEGIN();
    if (mod->requirePermission(kPermParticles) != kOk) {
        *ret = static_cast<std::uint32_t>(kErrPermission);
        return nullptr;
    }
    bool ok = false;
    ModEmitterSpec spec = readEmitterSpec(mod, memory, memSize, args, ok);
    if (!ok) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->addEmitter(std::move(spec)));
    return nullptr;
}

FALCON_HOST(host_emitter_update) {
    FALCON_BEGIN();
    if (mod->requirePermission(kPermParticles) != kOk) {
        *ret = static_cast<std::uint32_t>(kErrPermission);
        return nullptr;
    }
    const int id = args.i32();
    bool ok = false;
    ModEmitterSpec spec = readEmitterSpec(mod, memory, memSize, args, ok);
    if (!ok) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->updateEmitter(id, std::move(spec)));
    return nullptr;
}

FALCON_HOST(host_emitter_move) {
    FALCON_BEGIN();
    const int id = args.i32();
    const double x = static_cast<double>(args.f32());
    const double y = static_cast<double>(args.f32());
    const double z = static_cast<double>(args.f32());
    *ret = static_cast<std::uint32_t>(mod->moveEmitter(id, x, y, z));
    return nullptr;
}

FALCON_HOST(host_emitter_remove) {
    FALCON_BEGIN();
    *ret = static_cast<std::uint32_t>(mod->removeEmitter(args.i32()));
    return nullptr;
}

FALCON_HOST(host_emitter_clear) {
    FALCON_BEGIN();
    *ret = static_cast<std::uint32_t>(mod->clearEmitters());
    return nullptr;
}

// ---- the chat, commands and sounds ------------------------------------------------------------------------------------------------

FALCON_HOST(host_chat_send) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermChat); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    std::string text;
    if (!stringOf(mod, memory, memSize, ptr, length, text)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->chat) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    bridge->chat(text.substr(0, 256));
    *ret = static_cast<std::uint32_t>(kOk);
    return nullptr;
}

FALCON_HOST(host_command_register) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermCommands); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const std::uint32_t namePtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t nameLen = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t usagePtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t usageLen = static_cast<std::uint32_t>(args.i32());
    std::string name, usage;
    if (!stringOf(mod, memory, memSize, namePtr, nameLen, name) || !stringOf(mod, memory, memSize, usagePtr, usageLen, usage)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->registerCommand(name, usage));
    return nullptr;
}

FALCON_HOST(host_sound_play) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermSound); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    const float volume = args.f32();
    const float pitch = args.f32();
    std::string event;
    if (!stringOf(mod, memory, memSize, ptr, length, event)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    const ModBridge* bridge = mod->bridge();
    if (bridge == nullptr || !bridge->playSound) {
        *ret = static_cast<std::uint32_t>(kErrUnavailable);
        return nullptr;
    }
    bridge->playSound(event, std::clamp(volume, 0.0f, 4.0f), std::clamp(pitch, 0.5f, 2.0f));
    *ret = static_cast<std::uint32_t>(kOk);
    return nullptr;
}

// ---- what is drawn over the HUD -------------------------------------------------------------------------------------------------------

FALCON_HOST(host_title_show) {
    FALCON_BEGIN();
    const std::uint32_t titlePtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t titleLen = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t subtitlePtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t subtitleLen = static_cast<std::uint32_t>(args.i32());
    const int fadeIn = args.i32(), stay = args.i32(), fadeOut = args.i32();
    std::string title, subtitle;
    if (!stringOf(mod, memory, memSize, titlePtr, titleLen, title) || !stringOf(mod, memory, memSize, subtitlePtr, subtitleLen, subtitle)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->showTitle(title, subtitle, fadeIn, stay, fadeOut));
    return nullptr;
}

FALCON_HOST(host_title_times) {
    FALCON_BEGIN();
    const int fadeIn = args.i32(), stay = args.i32(), fadeOut = args.i32();
    *ret = static_cast<std::uint32_t>(mod->setTitleTimes(fadeIn, stay, fadeOut));
    return nullptr;
}

FALCON_HOST(host_title_clear) {
    FALCON_BEGIN();
    const int reset = args.i32();
    *ret = static_cast<std::uint32_t>(mod->clearTitles(reset != 0));
    return nullptr;
}

FALCON_HOST(host_action_bar_set) {
    FALCON_BEGIN();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    std::string text;
    if (!stringOf(mod, memory, memSize, ptr, length, text)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->showActionBar(text));
    return nullptr;
}

FALCON_HOST(host_action_bar_clear) {
    FALCON_BEGIN();
    *ret = static_cast<std::uint32_t>(mod->clearActionBar());
    return nullptr;
}

FALCON_HOST(host_bossbar_add) {
    FALCON_BEGIN();
    const std::uint32_t idPtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t idLen = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t namePtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t nameLen = static_cast<std::uint32_t>(args.i32());
    const float progress = args.f32();
    const int colour = args.i32();
    const int style = args.i32();
    std::string id, name;
    if (!stringOf(mod, memory, memSize, idPtr, idLen, id) || !stringOf(mod, memory, memSize, namePtr, nameLen, name)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->addBossBar(id, name, progress, colour, style));
    return nullptr;
}

FALCON_HOST(host_bossbar_progress) {
    FALCON_BEGIN();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    const float progress = args.f32();
    std::string id;
    if (!stringOf(mod, memory, memSize, ptr, length, id)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->setBossBarProgress(id, progress));
    return nullptr;
}

FALCON_HOST(host_bossbar_name) {
    FALCON_BEGIN();
    const std::uint32_t idPtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t idLen = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    std::string id, name;
    if (!stringOf(mod, memory, memSize, idPtr, idLen, id) || !stringOf(mod, memory, memSize, ptr, length, name)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->setBossBarName(id, name));
    return nullptr;
}

FALCON_HOST(host_bossbar_style) {
    FALCON_BEGIN();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    const int colour = args.i32();
    const int style = args.i32();
    std::string id;
    if (!stringOf(mod, memory, memSize, ptr, length, id)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->setBossBarStyle(id, colour, style));
    return nullptr;
}

FALCON_HOST(host_bossbar_remove) {
    FALCON_BEGIN();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    std::string id;
    if (!stringOf(mod, memory, memSize, ptr, length, id)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    *ret = static_cast<std::uint32_t>(mod->removeBossBar(id));
    return nullptr;
}

FALCON_HOST(host_bossbar_clear) {
    FALCON_BEGIN();
    *ret = static_cast<std::uint32_t>(mod->clearBossBars());
    return nullptr;
}

// The number a boss bar's colour or style goes by, from its name: the game's own names ("pink", "notched_10", game/overlays.hpp), which falcon_base
// cannot include, so the table is here. kErrInvalid for a name that is not one of them.
FALCON_HOST(host_bossbar_color_from_name) {
    FALCON_BEGIN();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    std::string name;
    if (!stringOf(mod, memory, memSize, ptr, length, name)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    static constexpr const char* kNames[7] = {"pink", "blue", "red", "green", "yellow", "purple", "white"};
    for (int i = 0; i < 7; ++i) {
        if (name == kNames[i]) {
            *ret = static_cast<std::uint32_t>(i);
            return nullptr;
        }
    }
    *ret = static_cast<std::uint32_t>(kErrInvalid);
    return nullptr;
}

FALCON_HOST(host_bossbar_style_from_name) {
    FALCON_BEGIN();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    std::string name;
    if (!stringOf(mod, memory, memSize, ptr, length, name)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    static constexpr const char* kNames[5] = {"progress", "notched_6", "notched_10", "notched_12", "notched_20"};
    for (int i = 0; i < 5; ++i) {
        if (name == kNames[i]) {
            *ret = static_cast<std::uint32_t>(i);
            return nullptr;
        }
    }
    *ret = static_cast<std::uint32_t>(kErrInvalid);
    return nullptr;
}

// ---- settings ------------------------------------------------------------------------------------------------------------------------

FALCON_HOST(host_config_set_number) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermStorage); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    const float value = args.f32();
    std::string key;
    if (!stringOf(mod, memory, memSize, ptr, length, key)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    ModConfigValue setting;
    setting.kind = ModConfigValue::Kind::Number;
    setting.number = value;
    mod->configSet(key, std::move(setting));
    *ret = static_cast<std::uint32_t>(kOk);
    return nullptr;
}

FALCON_HOST(host_config_set_flag) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermStorage); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    const int value = args.i32();
    std::string key;
    if (!stringOf(mod, memory, memSize, ptr, length, key)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    ModConfigValue setting;
    setting.kind = ModConfigValue::Kind::Flag;
    setting.flag = value != 0;
    mod->configSet(key, std::move(setting));
    *ret = static_cast<std::uint32_t>(kOk);
    return nullptr;
}

FALCON_HOST(host_config_set_text) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermStorage); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const std::uint32_t keyPtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t keyLen = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    std::string key, text;
    if (!stringOf(mod, memory, memSize, keyPtr, keyLen, key) || !stringOf(mod, memory, memSize, ptr, length, text)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    if (text.size() > mod->limits().maxConfigValueBytes) {
        *ret = static_cast<std::uint32_t>(kErrFull);
        return nullptr;
    }
    ModConfigValue setting;
    setting.kind = ModConfigValue::Kind::Text;
    setting.text = std::move(text);
    mod->configSet(key, std::move(setting));
    *ret = static_cast<std::uint32_t>(kOk);
    return nullptr;
}

FALCON_HOST(host_config_get_number) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermStorage); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    std::string key;
    if (!stringOf(mod, memory, memSize, ptr, length, key)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    const ModConfigValue* setting = mod->configGet(key);
    *reinterpret_cast<float*>(ret) = setting != nullptr && setting->kind == ModConfigValue::Kind::Number ? static_cast<float>(setting->number) : 0.0f;
    return nullptr;
}

FALCON_HOST(host_config_get_flag) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermStorage); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t length = static_cast<std::uint32_t>(args.i32());
    std::string key;
    if (!stringOf(mod, memory, memSize, ptr, length, key)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    const ModConfigValue* setting = mod->configGet(key);
    *ret = static_cast<std::uint32_t>((setting != nullptr && setting->kind == ModConfigValue::Kind::Flag && setting->flag) ? 1 : 0);
    return nullptr;
}

FALCON_HOST(host_config_get_text) {
    FALCON_BEGIN();
    if (const std::int32_t status = mod->requirePermission(kPermStorage); status != kOk) {
        *ret = static_cast<std::uint32_t>(status);
        return nullptr;
    }
    const std::uint32_t keyPtr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t keyLen = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t cap = static_cast<std::uint32_t>(args.i32());
    std::string key;
    if (!stringOf(mod, memory, memSize, keyPtr, keyLen, key)) {
        *ret = static_cast<std::uint32_t>(kErrRange);
        return nullptr;
    }
    const ModConfigValue* setting = mod->configGet(key);
    *ret = static_cast<std::uint32_t>(mod->writeMemory(memory, memSize, ptr, cap, setting != nullptr && setting->kind == ModConfigValue::Kind::Text ? setting->text : std::string()));
    return nullptr;
}

// ---- the details of the event being delivered ----------------------------------------------------------------------------------------

FALCON_HOST(host_event_number) {
    FALCON_BEGIN();
    *ret = static_cast<std::uint32_t>(mod->eventNumber(args.i32()));
    return nullptr;
}

FALCON_HOST(host_event_string) {
    FALCON_BEGIN();
    const int field = args.i32();
    const std::uint32_t ptr = static_cast<std::uint32_t>(args.i32());
    const std::uint32_t cap = static_cast<std::uint32_t>(args.i32());
    *ret = static_cast<std::uint32_t>(mod->writeMemory(memory, memSize, ptr, cap, mod->eventText(field)));
    return nullptr;
}

}  // namespace

// The table: every import a mod may name, with the signature it must declare. The signature is wasm3's spelling of the function's type - its return type, then the
// arguments in brackets - and a module that declares one of these with a different type is refused rather than called with the wrong stack (runtime.hpp's link()).
const std::vector<HostFunction>& hostFunctions() {
    static const std::vector<HostFunction> table{
        // the module itself
        {"api_version", "i()", host_api_version},
        {"has_permission", "i(i)", host_has_permission},
        {"log", "i(iii)", host_log},
        // what it registers
        {"register_block", "i(iiffii)", host_register_block},
        {"register_item", "i(iiiiii)", host_register_item},
        {"register_key", "i(iiiiii)", host_register_key},
        // a whole definition (version 2): the record's numbers, then the calls that fill in its strings and lists
        {"block_define", "i(iiii)", host_block_define},
        {"block_set_text", "i(iiii)", host_block_set_text},
        {"block_add_drop", "i(iiiiif)", host_block_add_drop},
        {"item_define", "i(iiii)", host_item_define},
        {"item_set_text", "i(iiii)", host_item_set_text},
        {"item_add_tool_rule", "i(iiifi)", host_item_add_tool_rule},
        {"item_add_effect", "i(iiiiiif)", host_item_add_effect},
        // the four kinds of recipe
        {"recipe_shaped", "i(iiiii)", host_recipe_shaped},
        {"recipe_shaped_row", "i(iii)", host_recipe_shaped_row},
        {"recipe_shaped_key", "i(iiii)", host_recipe_shaped_key},
        {"recipe_shapeless", "i(iiiii)", host_recipe_shapeless},
        {"recipe_shapeless_add", "i(iii)", host_recipe_shapeless_add},
        {"recipe_cooking", "i(iiiiiiif)", host_recipe_cooking},
        {"recipe_brewing", "i(iiiiii)", host_recipe_brewing},
        // the HUD
        {"hud_size", "i(ii)", host_hud_size},
        {"hud_clear", "i()", host_hud_clear},
        {"hud_text", "i(iiiiiii)", host_hud_text},
        {"hud_rect", "i(iiiii)", host_hud_rect},
        {"hud_gradient", "i(iiiiii)", host_hud_gradient},
        {"hud_sprite", "i(iiiiii)", host_hud_sprite},
        {"hud_item", "i(iiiii)", host_hud_item},
        // particles
        {"particles_spawn", "i(iiffffffiffffii)", host_particles_spawn},
        // displays
        {"display_spawn_block", "i(iifff)", host_display_spawn_block},
        {"display_spawn_item", "i(iifff)", host_display_spawn_item},
        {"display_spawn_text", "i(iifff)", host_display_spawn_text},
        {"display_spawn_mod", "i(ifff)", host_display_spawn_mod},
        {"display_set_transform", "i(iffffffffffi)", host_display_set_transform},
        {"display_set_right_rotation", "i(iffff)", host_display_set_right_rotation},
        {"display_set_billboard", "i(ii)", host_display_set_billboard},
        {"display_set_text", "i(iii)", host_display_set_text},
        {"display_set_text_style", "i(iiiii)", host_display_set_text_style},
        {"display_set_brightness", "i(ii)", host_display_set_brightness},
        {"display_set_model", "i(iiiiff)", host_display_set_model},
        {"display_move", "i(ifff)", host_display_move},
        {"display_remove", "i(i)", host_display_remove},
        {"display_clear", "i()", host_display_clear},
        {"display_number", "f(ii)", host_display_number},
        // the world and the player
        {"world_open", "i()", host_world_open},
        {"world_block", "i(iiiii)", host_world_block},
        {"world_set_block", "i(iiiii)", host_world_set_block},
        {"world_spawn_item", "i(iiifff)", host_world_spawn_item},
        {"world_time", "i()", host_world_time},
        {"world_text", "i(iii)", host_world_text},
        {"player_number", "f(i)", host_player_number},
        // the world's other writes and queries (version 2)
        {"world_fill", "i(iiiiiiiiiii)", host_world_fill},
        {"world_break_block", "i(iii)", host_world_break_block},
        {"world_explode", "i(ffffi)", host_world_explode},
        {"world_spawn_mob", "i(iifff)", host_world_spawn_mob},
        {"world_light", "i(iii)", host_world_light},
        {"world_biome", "i(iiiii)", host_world_biome},
        {"world_block_state", "i(iiiii)", host_world_block_state},
        {"world_chunk_loaded", "i(ii)", host_world_chunk_loaded},
        {"world_top", "i(ii)", host_world_top},
        {"world_raycast", "i(fffffffiii)", host_world_raycast},
        {"world_dimension_loaded", "i(i)", host_world_dimension_loaded},
        // the player's writes and the inventory (version 2)
        {"player_set_number", "i(if)", host_player_set_number},
        {"player_add_experience", "i(i)", host_player_add_experience},
        {"player_teleport", "i(fffffi)", host_player_teleport},
        {"player_set_velocity", "i(fff)", host_player_set_velocity},
        {"player_slot", "i(iiii)", host_player_slot},
        {"player_slot_damage", "i(ii)", host_player_slot_damage},
        {"player_count", "i(ii)", host_player_count},
        {"player_give", "i(iii)", host_player_give},
        {"player_take", "i(iii)", host_player_take},
        {"player_set_slot", "i(iiii)", host_player_set_slot},
        // what a mod keeps in the world that is open (version 2)
        {"data_set", "i(iiii)", host_data_set},
        {"data_get", "i(iiii)", host_data_get},
        {"data_remove", "i(ii)", host_data_remove},
        {"data_keys", "i(iii)", host_data_keys},
        {"data_count", "i()", host_data_count},
        // the mod's own entities (version 2)
        {"entity_spawn", "i(iifffi)", host_entity_spawn},
        {"entity_set_text", "i(iiii)", host_entity_set_text},
        {"entity_set_model", "i(iiii)", host_entity_set_model},
        {"entity_model_part", "i(iiii)", host_entity_model_part},
        {"entity_model_clear", "i(i)", host_entity_model_clear},
        {"entity_number", "f(ii)", host_entity_number},
        {"entity_set_number", "i(iif)", host_entity_set_number},
        {"entity_set_flag", "i(iii)", host_entity_set_flag},
        {"entity_move", "i(ifff)", host_entity_move},
        {"entity_hurt", "i(ifi)", host_entity_hurt},
        {"entity_remove", "i(i)", host_entity_remove},
        {"entity_clear", "i()", host_entity_clear},
        {"entity_incoming_damage", "i(f)", host_entity_incoming_damage},
        // the emitters (version 2)
        {"emitter_add", "i(iiii)", host_emitter_add},
        {"emitter_update", "i(iiiii)", host_emitter_update},
        {"emitter_move", "i(ifff)", host_emitter_move},
        {"emitter_remove", "i(i)", host_emitter_remove},
        {"emitter_clear", "i()", host_emitter_clear},
        // the chat, commands and sounds
        {"chat_send", "i(ii)", host_chat_send},
        {"command_register", "i(iiii)", host_command_register},
        {"sound_play", "i(iiff)", host_sound_play},
        // what is drawn over the HUD
        {"title_show", "i(iiiiiii)", host_title_show},
        {"title_times", "i(iii)", host_title_times},
        {"title_clear", "i(i)", host_title_clear},
        {"action_bar_set", "i(ii)", host_action_bar_set},
        {"action_bar_clear", "i()", host_action_bar_clear},
        {"bossbar_add", "i(iiiifii)", host_bossbar_add},
        {"bossbar_progress", "i(iif)", host_bossbar_progress},
        {"bossbar_name", "i(iiii)", host_bossbar_name},
        {"bossbar_style", "i(iiii)", host_bossbar_style},
        {"bossbar_remove", "i(ii)", host_bossbar_remove},
        {"bossbar_clear", "i()", host_bossbar_clear},
        {"bossbar_color_from_name", "i(ii)", host_bossbar_color_from_name},
        {"bossbar_style_from_name", "i(ii)", host_bossbar_style_from_name},
        // settings
        {"config_set_number", "i(iif)", host_config_set_number},
        {"config_set_flag", "i(iii)", host_config_set_flag},
        {"config_set_text", "i(iiii)", host_config_set_text},
        {"config_get_number", "f(ii)", host_config_get_number},
        {"config_get_flag", "i(ii)", host_config_get_flag},
        {"config_get_text", "i(iiii)", host_config_get_text},
        // what the event being delivered carries
        {"event_number", "i(i)", host_event_number},
        {"event_string", "i(iii)", host_event_string},
    };
    return table;
}

std::vector<std::string> hostFunctionNames() {
    std::vector<std::string> names;
    for (const HostFunction& entry : hostFunctions()) names.emplace_back(entry.name);
    return names;
}

}  // namespace falcon::wasm

#else  // a build with no WebAssembly runtime: the table is empty, and every module is refused for the imports it would need

namespace falcon::wasm {

const std::vector<HostFunction>& hostFunctions() {
    static const std::vector<HostFunction> empty;
    return empty;
}

std::vector<std::string> hostFunctionNames() { return {}; }

}  // namespace falcon::wasm

#endif
