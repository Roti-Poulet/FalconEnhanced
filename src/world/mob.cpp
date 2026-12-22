#include "falcon/world/mob.hpp"

#include "falcon/render/mob_renderer.hpp"
#include "falcon/util/log.hpp"
#include "falcon/world/player.hpp"
#include "falcon/world/world_save.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <string_view>

namespace falcon {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr float kDegrees = 57.29577951308232f;

int fl(double v) { return static_cast<int>(std::floor(v)); }

// The mobs Falcon knows. Health, speed, damage, follow range and drops are the game's.
const std::vector<MobSpecies>& makeSpecies() {
    static const std::vector<MobSpecies> table = {
        {"pig", MobKind::Passive, 10.0f, 0.25f, 0.0f, 16.0f, 0, 1, {{{"porkchop", 1, 3, 1.0f}}}},
        {"cow", MobKind::Passive, 10.0f, 0.2f, 0.0f, 16.0f, 0, 1, {{{"beef", 1, 3, 1.0f}, {"leather", 0, 2, 1.0f}}}},
        {"sheep", MobKind::Passive, 8.0f, 0.23f, 0.0f, 16.0f, 0, 1, {{{"mutton", 1, 2, 1.0f}, {"white_wool", 1, 1, 1.0f}}}},
        {"chicken", MobKind::Passive, 4.0f, 0.25f, 0.0f, 16.0f, kMobNoFallDamage | kMobLaysEggs | kMobSlowFall, 1, {{{"chicken", 1, 1, 1.0f}, {"feather", 0, 2, 1.0f}}}},
        {"copper_golem", MobKind::Passive, 10.0f, 0.2f, 0.0f, 16.0f, 0, 1, {{{"copper_ingot", 0, 1, 1.0f}}}},
        {"zombie", MobKind::Hostile, 20.0f, 0.23f, 3.0f, 35.0f, kMobBurnsInDaylight, 5, {{{"rotten_flesh", 0, 2, 1.0f}, {"iron_ingot", 1, 1, 0.025f}}}},
        {"husk", MobKind::Hostile, 20.0f, 0.23f, 3.0f, 35.0f, 0, 5, {{{"rotten_flesh", 0, 2, 1.0f}, {"iron_ingot", 1, 1, 0.025f}}}},
        {"skeleton", MobKind::Hostile, 20.0f, 0.25f, 2.0f, 16.0f, kMobBurnsInDaylight | kMobArcher, 5, {{{"arrow", 0, 2, 1.0f}, {"bone", 0, 2, 1.0f}}}},
        {"stray", MobKind::Hostile, 20.0f, 0.25f, 2.0f, 16.0f, kMobBurnsInDaylight | kMobArcher, 5, {{{"arrow", 0, 2, 1.0f}, {"bone", 0, 2, 1.0f}}}},
        {"bogged", MobKind::Hostile, 20.0f, 0.25f, 2.0f, 16.0f, kMobBurnsInDaylight | kMobArcher, 5, {{{"arrow", 0, 2, 1.0f}, {"bone", 0, 2, 1.0f}}}},
        {"wither_skeleton", MobKind::Hostile, 20.0f, 0.25f, 3.0f, 16.0f, kMobFireImmune, 5, {{{"coal", 0, 1, 1.0f}, {"bone", 0, 2, 1.0f}}}},
        {"creeper", MobKind::Hostile, 20.0f, 0.25f, 0.0f, 16.0f, kMobCreeper, 5, {{{"gunpowder", 0, 2, 1.0f}}}},
        {"spider", MobKind::Hostile, 16.0f, 0.3f, 2.0f, 16.0f, kMobNeutralInDaylight | kMobLeaps | kMobClimbs, 5, {{{"string", 0, 2, 1.0f}, {"spider_eye", 1, 1, 0.33f}}}},
        {"cave_spider", MobKind::Hostile, 12.0f, 0.3f, 2.0f, 16.0f, kMobLeaps | kMobClimbs, 5, {{{"string", 0, 2, 1.0f}, {"spider_eye", 1, 1, 0.33f}}}},
        {"iron_golem", MobKind::Neutral, 100.0f, 0.25f, 7.0f, 16.0f, kMobAngryWhenHurt, 5, {{{"iron_ingot", 0, 2, 1.0f}, {"poppy", 0, 2, 1.0f}}}},
        {"snow_golem", MobKind::Passive, 4.0f, 0.2f, 0.0f, 16.0f, kMobNoFallDamage, 1, {{{"snowball", 0, 15, 1.0f}}}},
        {"piglin", MobKind::Neutral, 16.0f, 0.23f, 5.0f, 35.0f, kMobAngryWhenHurt | kMobFireImmune, 5, {{{"gold_nugget", 0, 1, 1.0f}}}},
        {"piglin_brute", MobKind::Hostile, 50.0f, 0.23f, 7.0f, 35.0f, kMobFireImmune, 5, {{{"gold_nugget", 0, 1, 1.0f}}}},
        {"drowned", MobKind::Hostile, 20.0f, 0.23f, 3.0f, 35.0f, 0, 5, {{{"rotten_flesh", 0, 2, 1.0f}, {"copper_ingot", 1, 1, 0.11f}}}},
        {"zombie_villager", MobKind::Hostile, 20.0f, 0.23f, 3.0f, 35.0f, kMobBurnsInDaylight, 5, {{{"rotten_flesh", 0, 2, 1.0f}}}},
        {"villager", MobKind::Passive, 20.0f, 0.5f, 0.0f, 16.0f, 0, 1, {{}}},
        {"wandering_trader", MobKind::Passive, 20.0f, 0.5f, 0.0f, 16.0f, 0, 1, {{}}},
        {"pillager", MobKind::Hostile, 24.0f, 0.35f, 5.0f, 35.0f, kMobArcher, 5, {{{"arrow", 0, 2, 1.0f}, {"emerald", 0, 1, 1.0f}}}},
        {"vindicator", MobKind::Hostile, 24.0f, 0.35f, 5.0f, 35.0f, 0, 5, {{{"emerald", 0, 1, 1.0f}}}},
        {"evoker", MobKind::Hostile, 24.0f, 0.5f, 5.0f, 35.0f, kMobFangs, 10, {{{"emerald", 0, 1, 1.0f}}}},
        {"illusioner", MobKind::Hostile, 32.0f, 0.5f, 5.0f, 35.0f, 0, 5, {{}}},
        {"witch", MobKind::Hostile, 26.0f, 0.25f, 0.0f, 35.0f, 0, 5, {{{"glowstone_dust", 0, 1, 0.5f}, {"redstone", 0, 1, 0.5f}}}},
        {"mooshroom", MobKind::Passive, 10.0f, 0.2f, 0.0f, 16.0f, 0, 1, {{{"beef", 1, 3, 1.0f}, {"leather", 0, 2, 1.0f}}}},
        {"wolf", MobKind::Neutral, 8.0f, 0.3f, 3.0f, 16.0f, kMobAngryWhenHurt, 1, {{}}},
        {"horse", MobKind::Passive, 15.0f, 0.2f, 0.0f, 16.0f, 0, 1, {{{"leather", 0, 2, 1.0f}}}},
        {"donkey", MobKind::Passive, 15.0f, 0.2f, 0.0f, 16.0f, 0, 1, {{{"leather", 0, 2, 1.0f}}}},
        {"mule", MobKind::Passive, 15.0f, 0.2f, 0.0f, 16.0f, 0, 1, {{{"leather", 0, 2, 1.0f}}}},
        {"goat", MobKind::Neutral, 10.0f, 0.2f, 2.0f, 16.0f, kMobAngryWhenHurt, 1, {{{"mutton", 1, 2, 1.0f}}}},
        {"fox", MobKind::Passive, 10.0f, 0.3f, 0.0f, 16.0f, kMobNoFallDamage, 1, {{}}},
        {"ocelot", MobKind::Passive, 10.0f, 0.3f, 0.0f, 16.0f, kMobNoFallDamage, 1, {{}}},
        {"cat", MobKind::Passive, 10.0f, 0.3f, 0.0f, 16.0f, kMobNoFallDamage, 1, {{}}},
        {"llama", MobKind::Neutral, 30.0f, 0.2f, 2.0f, 16.0f, kMobAngryWhenHurt, 1, {{{"leather", 0, 2, 1.0f}}}},
        {"polar_bear", MobKind::Neutral, 30.0f, 0.25f, 6.0f, 16.0f, kMobAngryWhenHurt, 1, {{{"cod", 0, 2, 1.0f}}}},
        {"panda", MobKind::Passive, 20.0f, 0.15f, 0.0f, 16.0f, 0, 1, {{{"bamboo", 0, 2, 1.0f}}}},
        {"hoglin", MobKind::Hostile, 40.0f, 0.3f, 6.0f, 35.0f, kMobFireImmune, 5, {{{"porkchop", 1, 3, 1.0f}, {"leather", 0, 2, 1.0f}}}},
        {"rabbit", MobKind::Passive, 3.0f, 0.3f, 0.0f, 16.0f, kMobNoFallDamage, 1, {{{"rabbit", 0, 1, 1.0f}, {"rabbit_hide", 0, 1, 1.0f}}}},
        {"bat", MobKind::Passive, 6.0f, 0.1f, 0.0f, 16.0f, kMobFlies | kMobNoFallDamage, 0, {{}}},
        {"silverfish", MobKind::Hostile, 8.0f, 0.3f, 1.0f, 16.0f, 0, 5, {{}}},
        {"endermite", MobKind::Hostile, 8.0f, 0.3f, 2.0f, 16.0f, 0, 3, {{}}},
        {"slime", MobKind::Hostile, 16.0f, 0.2f, 0.0f, 16.0f, kMobLeaps, 1, {{{"slime_ball", 0, 2, 1.0f}}}},
        {"squid", MobKind::Passive, 10.0f, 0.2f, 0.0f, 16.0f, 0, 1, {{{"ink_sac", 1, 3, 1.0f}}}},
        {"turtle", MobKind::Passive, 30.0f, 0.1f, 0.0f, 16.0f, 0, 1, {{{"seagrass", 0, 2, 1.0f}}}},
        {"parrot", MobKind::Passive, 6.0f, 0.3f, 0.0f, 16.0f, kMobFlies | kMobNoFallDamage, 1, {{{"feather", 1, 2, 1.0f}}}},
        {"bee", MobKind::Passive, 10.0f, 0.3f, 0.0f, 16.0f, kMobFlies | kMobNoFallDamage, 1, {{}}},
        {"strider", MobKind::Passive, 20.0f, 0.2f, 0.0f, 16.0f, kMobFireImmune, 1, {{{"string", 2, 5, 1.0f}}}},
        {"phantom", MobKind::Hostile, 20.0f, 0.3f, 2.0f, 35.0f, kMobFlies | kMobNoFallDamage, 5, {{{"phantom_membrane", 0, 1, 1.0f}}}},
        {"warden", MobKind::Hostile, 500.0f, 0.3f, 30.0f, 35.0f, 0, 5, {{{"sculk_catalyst", 1, 1, 1.0f}}}},
        {"enderman", MobKind::Neutral, 40.0f, 0.3f, 7.0f, 64.0f, kMobTeleports | kMobAngryWhenLookedAt | kMobHurtByWater, 5, {{{"ender_pearl", 0, 1, 1.0f}}}},
        {"zombified_piglin", MobKind::Neutral, 20.0f, 0.23f, 5.0f, 35.0f, kMobAngryWhenHurt | kMobFireImmune, 5, {{{"rotten_flesh", 0, 1, 1.0f}, {"gold_nugget", 0, 1, 1.0f}}}},
        {"blaze", MobKind::Hostile, 20.0f, 0.23f, 6.0f, 48.0f, kMobFlies | kMobFireballs | kMobFireImmune | kMobNoFallDamage, 10, {{{"blaze_rod", 0, 1, 1.0f}}}},
        {"ender_dragon", MobKind::Hostile, 200.0f, 0.4f, 10.0f, 150.0f, kMobFlies | kMobFireImmune | kMobNoFallDamage | kMobDragon, 0, {{}}},  // (its experience and their timing are EnderDragon.tickDeath's: EnderDragon has no loot table)
        {"end_crystal", MobKind::Passive, 1.0f, 0.0f, 0.0f, 0.0f, kMobCrystal | kMobFireImmune | kMobNoFallDamage, 0, {{}}},
        {"ghast", MobKind::Hostile, 10.0f, 0.1f, 0.0f, 100.0f, kMobFlies | kMobFireballs | kMobFireImmune | kMobNoFallDamage, 5, {{{"ghast_tear", 0, 1, 1.0f}, {"gunpowder", 0, 2, 1.0f}}}},
        // The four fish a bucket carries (MobBucketItem). They are fish: no attack, no brain worth the name, and what a catch gives.
        {"cod", MobKind::Passive, 3.0f, 0.2f, 0.0f, 16.0f, 0, 1, {{{"cod", 1, 1, 1.0f}}}},
        {"salmon", MobKind::Passive, 3.0f, 0.2f, 0.0f, 16.0f, 0, 1, {{{"salmon", 1, 1, 1.0f}}}},
        {"pufferfish", MobKind::Passive, 3.0f, 0.2f, 0.0f, 16.0f, 0, 1, {{{"pufferfish", 1, 1, 1.0f}}}},
        {"tropical_fish", MobKind::Passive, 3.0f, 0.2f, 0.0f, 16.0f, 0, 1, {{}}},
    };
    return table;
}

float scaleForDifficulty(float damage, int difficulty) {  // What a mob's hit does on each difficulty
    if (difficulty <= 0) return 0.0f;
    if (difficulty == 1) return std::min(damage / 2.0f + 1.0f, damage);
    if (difficulty == 3) return damage * 3.0f / 2.0f;
    return damage;
}

float wrapDegrees(float d) {
    d = std::fmod(d, 360.0f);
    if (d >= 180.0f) d -= 360.0f;
    if (d < -180.0f) d += 360.0f;
    return d;
}

float yawTo(double dx, double dz) { return static_cast<float>(std::atan2(-dx, dz)) * kDegrees; }  // 0 faces south (+z), 90 west

bool isDay(long long dayTime) {  // timeline gameplay/monsters_burn: from 23460 round to 12542
    const long long t = ((dayTime % 24000) + 24000) % 24000;
    return t >= 23460 || t < 12542;
}

bool lineClear(const Level& level, double x0, double y0, double z0, double x1, double y1, double z1) {
    const double dx = x1 - x0, dy = y1 - y0, dz = z1 - z0;
    const double length = std::sqrt(dx * dx + dy * dy + dz * dz);
    const int steps = std::max(1, static_cast<int>(length / 0.4));
    for (int i = 1; i < steps; ++i) {
        const double t = static_cast<double>(i) / steps;
        if (mobBlocks(level.block(fl(x0 + dx * t), fl(y0 + dy * t), fl(z0 + dz * t)))) return false;
    }
    return true;
}

// Entity.move with a step up of 0.6 (maxUpStep): the way it can go, and where it ended.
void moveBody(const Level& level, Mob& m, double dx, double dy, double dz, bool step) {
    const Aabb box = m.box();
    std::array<double, 3> actual = collideAabb(level, box, dx, dy, dz);
    // (Entity.move: a difference under 1.0E-5 is no collision, Mth.equal. A leftover sideways speed of a billionth, which the collision routine rounds away on the ground, was one before,
    // and a mob walking in a straight line hopped over nothing every few steps.)
    const bool hitX = std::abs(dx - actual[0]) > 1.0e-5, hitZ = std::abs(dz - actual[2]) > 1.0e-5;
    const bool groundedAfter = m.onGround || (dy < 0.0 && std::abs(dy - actual[1]) > 1.0e-9);
    if (step && groundedAfter && (hitX || hitZ)) {
        const double up = collideAabb(level, box, 0.0, 0.6, 0.0)[1];
        if (up > 0.0) {
            const auto over = collideAabb(level, box.moved(0.0, up, 0.0), dx, 0.0, dz);
            if (over[0] * over[0] + over[2] * over[2] > actual[0] * actual[0] + actual[2] * actual[2]) {
                const auto down = collideAabb(level, box.moved(over[0], up, over[2]), 0.0, -up, 0.0);
                actual = {over[0], up + down[1], over[2]};
            }
        }
    }
    m.x += actual[0];
    m.y += actual[1];
    m.z += actual[2];
    m.horizontalCollision = hitX || hitZ;
    const bool hitY = std::abs(dy - actual[1]) > 1.0e-9;
    m.onGround = hitY && dy < 0.0;
    if (hitX) m.vx = 0.0;
    if (hitZ) m.vz = 0.0;
    if (hitY) m.vy = 0.0;
    // Falling: the distance adds up in the air and is settled on landing.
    if (m.onGround) {
        // (settled by the caller, which knows the species)
    } else if (actual[1] < 0.0) {
        m.fallDistance -= actual[1];
    }
}

}  // namespace

const MobSpecies* mobSpecies(const std::string& id) {
    for (const MobSpecies& s : makeSpecies()) {
        if (id == s.id) return &s;
    }
    return nullptr;
}
const std::vector<MobSpecies>& allMobSpecies() { return makeSpecies(); }

// MobBucketItem's own pairs (the item a fish is carried in) and their way back.
namespace {
constexpr struct {
    const char* species;
    const char* bucket;
} kFishBuckets[4] = {{"cod", "cod_bucket"}, {"salmon", "salmon_bucket"}, {"pufferfish", "pufferfish_bucket"}, {"tropical_fish", "tropical_fish_bucket"}};
}  // namespace

std::string fishBucketItem(const std::string& species) {
    for (const auto& pair : kFishBuckets) {
        if (species == pair.species) return pair.bucket;
    }
    return std::string();
}

std::string fishSpeciesOfBucket(const std::string& itemName) {
    for (const auto& pair : kFishBuckets) {
        if (itemName == pair.bucket) return pair.species;
    }
    return std::string();
}

// ---------------------------------------------------------------------------------------------------------------
// What a mob wears and holds

namespace {

// Mob.populateDefaultEquipmentSlots, which every mob that comes with a kit overrides. `hand` is what it always carries, or carries with
// `handChance`; `hand2` is the other half of a 50/50 choice (a piglin's golden sword or its crossbow); `armor` is the difficulty-scaled roll the
// zombie, the skeleton and their kin share; `pickUp` is Mob.canPickUpLoot brought with it: 1 always, 0 never, -1 by the difficulty.
struct KitRule {
    const char* type;
    const char* hand = nullptr;
    const char* hand2 = nullptr;
    float handChance = 1.0f;
    float handDrop = 0.085f;  // Mob.setDropChance for the hand; the game's DEFAULT_EQUIPMENT_DROP_CHANCE unless the mob sets its own
    bool armor = false;
    int pickUp = 0;
};

// The four tiers a mob's armour set comes in, [material][head, chest, legs, feet], in the game's own order (a zombie's getArmorItemForSlot: leather,
// chainmail, iron, diamond). The whole set is one material: a mob wears a matching set, never a mix.
constexpr const char* kArmorSets[4][4] = {
    {"leather_helmet", "leather_chestplate", "leather_leggings", "leather_boots"},
    {"chainmail_helmet", "chainmail_chestplate", "chainmail_leggings", "chainmail_boots"},
    {"iron_helmet", "iron_chestplate", "iron_leggings", "iron_boots"},
    {"diamond_helmet", "diamond_chestplate", "diamond_leggings", "diamond_boots"},
};

// The kits of the species Falcon has. The armour roll and the 0.55 pick-up roll are the zombie's and the skeleton's (the game gives both the same
// numbers); a zombie's iron sword is set to a drop chance of 2.0, which the game reads as "always drops", and that is where its iron comes from.
const KitRule kKits[] = {
    {"zombie", "iron_sword", nullptr, 0.05f, 2.0f, true, -1},
    {"husk", "iron_sword", nullptr, 0.05f, 2.0f, true, -1},
    {"drowned", "iron_sword", nullptr, 0.05f, 2.0f, true, -1},
    {"zombie_villager", "iron_sword", nullptr, 0.05f, 2.0f, true, -1},
    {"skeleton", "bow", nullptr, 1.0f, 0.085f, true, -1},  // (an archer carries its bow: it shoots through the archer brain, not this)
    {"stray", "bow", nullptr, 1.0f, 0.085f, true, -1},
    {"bogged", "bow", nullptr, 1.0f, 0.085f, true, -1},
    {"wither_skeleton", "stone_sword", nullptr, 1.0f, 0.085f, false, 0},
    {"piglin", "golden_sword", "crossbow", 1.0f, 0.085f, false, 1},
    {"piglin_brute", "golden_axe", nullptr, 1.0f, 0.085f, false, 1},
    {"pillager", "crossbow", nullptr, 1.0f, 0.085f, false, 0},
    {"vindicator", "iron_axe", nullptr, 1.0f, 0.085f, false, 0},
};

const KitRule* kitRuleOf(const std::string& type) {
    for (const KitRule& rule : kKits) {
        if (type == rule.type) return &rule;
    }
    return nullptr;
}

bool mobLogEnabled() {
    static const bool on = std::getenv("FALCON_MOB_LOG") != nullptr;  // (the same aid game_session_player.cpp prints under)
    return on;
}

// FALCON_TEST_MOB_KIT=peaceful|easy|normal|hard: the difficulty a mob spawned is equipped at, whatever the world's says (a test aid: a scripted
// capture cannot wait in a hard world for a roll that comes up as a full set, and a picture of a zombie in leather at Normal says little). -1: none.
int kitDifficultyOverride() {
    static const int value = [] {
        const char* const text = std::getenv("FALCON_TEST_MOB_KIT");
        if (text == nullptr) return -1;
        const std::string_view name(text);
        if (name == "peaceful") return 0;
        if (name == "easy") return 1;
        if (name == "normal") return 2;
        return 3;
    }();
    return value;
}

}  // namespace

MobSlot mobSlotFor(const ItemStack& stack) {
    if (stack.isEmpty()) return kMobSlotCount;
    const ItemType& type = stack.type();
    const EquipSlot wear = type.equipSlot != EquipSlot::None ? type.equipSlot : type.armorSlot;
    switch (wear) {
        case EquipSlot::Head: return kMobHead;
        case EquipSlot::Chest: return kMobChest;
        case EquipSlot::Legs: return kMobLegs;
        case EquipSlot::Feet: return kMobFeet;
        default: break;
    }
    // Anything else it could swing: a sword, an axe, a bow. A mob does not take blocks, food or a tool it has no use for (Mob.canHoldItem), and it
    // has no off hand here.
    if (type.attackDamageBonus > 0.0f || type.isTool) return kMobHand;
    return kMobSlotCount;
}

bool mobWantsItem(const std::array<ItemStack, kMobSlotCount>& items, const ItemStack& stack, MobSlot* slot) {
    const MobSlot where = mobSlotFor(stack);
    if (where == kMobSlotCount) return false;
    const ItemStack& held = items[static_cast<std::size_t>(where)];
    bool better = held.isEmpty();
    if (!better && !isSameItem(held, stack)) {  // (a mob never swaps one of a kind for another of the same kind)
        const ItemType& fresh = stack.type();
        const ItemType& worn = held.type();
        // Mob.canReplaceCurrentItem: a weapon by the damage it adds, an armour piece by what it is worth worn (its armour and its toughness).
        better = where == kMobHand ? fresh.attackDamageBonus > worn.attackDamageBonus : fresh.armor + fresh.armorToughness > worn.armor + worn.armorToughness;
    }
    if (better && slot != nullptr) *slot = where;
    return better;
}

MobKit rollMobKit(const std::string& type, int difficulty, const std::function<float()>& random) {
    MobKit kit;
    const KitRule* rule = kitRuleOf(type);
    if (rule == nullptr || !random) return kit;
    // DifficultyInstance.getSpecialMultiplier: nothing on Peaceful, 0.75 on Easy, 1.0 on Normal, 1.5 on Hard. (The game's own adds to it with the
    // time a chunk has been inhabited and the phase of the moon; Falcon keeps neither, so the difficulty is the whole of it here.)
    const float special = difficulty <= 0 ? 0.0f : difficulty == 1 ? 0.75f : difficulty == 2 ? 1.0f : 1.5f;
    if (rule->pickUp != 0) kit.canPickUpLoot = rule->pickUp > 0 || random() < 0.55f * special;
    if (rule->hand2 != nullptr) {
        kit.hand = random() < 0.5f ? rule->hand : rule->hand2;
    } else if (rule->hand != nullptr && (rule->handChance >= 1.0f || random() < rule->handChance * special)) {
        kit.hand = rule->hand;
    }
    if (kit.hand != nullptr) kit.handDropChance = rule->handDrop;
    if (!rule->armor || special <= 0.0f || random() >= 0.15f * special) return kit;
    // The armour itself: a tier to start in (leather or chainmail), three rolls of 9.5 % that move the set up a tier each, and then the pieces
    // from the head down, a side chance (a quarter of the set on Easy and Normal, a tenth on Hard) of stopping at each one.
    int tier = random() < 0.5f ? 0 : 1;
    if (random() < 0.095f) ++tier;
    if (random() < 0.095f) ++tier;
    if (random() < 0.095f) ++tier;
    tier = std::min(tier, 3);
    const float stop = difficulty >= 3 ? 0.1f : 0.25f;
    for (int piece = 0; piece < 4; ++piece) {
        if (piece > 0 && random() < stop) break;
        kit.armor[static_cast<std::size_t>(piece)] = kArmorSets[tier][piece];
    }
    return kit;
}

MobArmor mobArmorOf(const std::array<ItemStack, kMobSlotCount>& items) {
    MobArmor armor;
    for (std::size_t slot = static_cast<std::size_t>(kMobHead); slot <= static_cast<std::size_t>(kMobFeet); ++slot) {
        const ItemStack& stack = items[slot];
        if (stack.isEmpty()) continue;
        armor.points += stack.type().armor;
        armor.toughness += stack.type().armorToughness;
    }
    return armor;
}

// CombatRules.getDamageAfterAbsorb, the same arithmetic GameSession::hurt does with the player's own kit.
float mobDamageThroughArmor(float amount, const MobArmor& armor) {
    if (amount <= 0.0f || armor.points <= 0.0f) return amount;
    const float f = 2.0f + armor.toughness / 4.0f;
    const float g = std::clamp(armor.points - amount / f, armor.points * 0.2f, 20.0f);
    return amount * (1.0f - g / 25.0f);
}

// ---------------------------------------------------------------------------------------------------------------

Mobs::Mobs(MobsHost host, std::uint64_t seed)
    : host_(std::move(host)), rng_(seed ^ 0x6d6f62734d6f6273ull), equipRng_(seed ^ 0x65717569706b6974ull),
      tradeRng_(static_cast<std::mt19937::result_type>(seed ^ 0x7472616465526e67ull)) {
    if (const int override = kitDifficultyOverride(); override >= 0) kitDifficulty_ = override;  // (a test aid: see kitDifficultyOverride)
}

// Mob.finalizeSpawn's equipment half: the kit the species comes with, put on a mob that has just been made. The game rolls it once, when a mob is
// spawned (by the world, by /summon or by a spawn egg); so does this, from the difficulty of the world it is spawned into.
void Mobs::rollEquipment(Mob& m) {
    if (m.species == nullptr || m.baby()) return;  // (a baby carries nothing: the game's babies come without equipment)
    const MobKit kit = rollMobKit(m.species->id, kitDifficulty_, [this] { return equipUniform_(equipRng_); });
    m.canPickUpLoot = kit.canPickUpLoot;
    for (std::size_t piece = 0; piece < 4; ++piece) {
        if (kit.armor[piece] == nullptr) continue;
        const auto item = itemRegistry().find(kit.armor[piece]);
        if (!item || *item == Item::Air) continue;
        m.equipment[static_cast<std::size_t>(kMobHead) + piece] = ItemStack(*item, 1);
    }
    if (kit.hand != nullptr) {
        if (const auto item = itemRegistry().find(kit.hand); item && *item != Item::Air) {
            m.equipment[kMobHand] = ItemStack(*item, 1);
            m.equipmentDropChance[kMobHand] = kit.handDropChance;
        }
    }
    if (mobLogEnabled()) {
        const MobArmor armor = mobArmorOf(m.equipment);
        falcon::log::line("mob: %s #%d equipped: hand %s (drop %.3f), armour %s %s %s %s (%d points of armour, %.1f of toughness), %s\n", m.species->id, m.id,
                          m.equipment[kMobHand].isEmpty() ? "-" : m.equipment[kMobHand].type().name.c_str(), static_cast<double>(m.equipmentDropChance[kMobHand]),
                          m.equipment[kMobHead].isEmpty() ? "-" : m.equipment[kMobHead].type().name.c_str(), m.equipment[kMobChest].isEmpty() ? "-" : m.equipment[kMobChest].type().name.c_str(),
                          m.equipment[kMobLegs].isEmpty() ? "-" : m.equipment[kMobLegs].type().name.c_str(), m.equipment[kMobFeet].isEmpty() ? "-" : m.equipment[kMobFeet].type().name.c_str(),
                          static_cast<int>(armor.points), static_cast<double>(armor.toughness), m.canPickUpLoot ? "picks loot up" : "takes nothing off the ground");
    }
}

Mob* Mobs::spawn(const std::string& type, double x, double y, double z, bool persistent) {
    const MobSpecies* species = mobSpecies(type);
    if (species == nullptr) return nullptr;
    Mob m;
    m.id = nextId_++;
    m.species = species;
    float w = 0.6f, h = 1.8f;
    if (MobRenderer::sizeOf(type, w, h)) {
        m.width = w;
        m.height = h;
    }
    m.x = m.xo = x;
    m.y = m.yo = y;
    m.z = m.zo = z;
    m.yaw = m.yawo = random() * 360.0f - 180.0f;
    m.health = species->health;
    m.persistent = persistent;
    m.ambientTimer = -randomInt(80);
    m.eggTimer = 6000 + randomInt(6000);
    m.flyAngle = random() * 6.28318f;
    if (type == "villager") m.trader.emplace();  // (a villager is born with no job: it takes one from a workstation, Villager.assignProfessionWhenSpawned)
    rollEquipment(m);
    mobs_.push_back(std::move(m));
    return &mobs_.back();
}

Mob* Mobs::find(int id) {
    for (Mob& m : mobs_) {
        if (m.id == id) return &m;
    }
    return nullptr;
}

int Mobs::count(MobKind kind) const {
    int n = 0;
    for (const Mob& m : mobs_) {
        if (m.species->kind == kind && !m.dead()) ++n;
    }
    return n;
}

int Mobs::remove(const std::function<bool(const Mob&)>& which) {
    const std::size_t before = mobs_.size();
    mobs_.erase(std::remove_if(mobs_.begin(), mobs_.end(), which), mobs_.end());
    return static_cast<int>(before - mobs_.size());
}

void Mobs::clear() {
    mobs_.clear();
    shots_.clear();
}

int Mobs::pick(const std::array<double, 3>& eye, const std::array<double, 3>& look, double maxDistance, double* distance) const {
    int found = -1;
    double best = maxDistance;
    for (const Mob& m : mobs_) {
        if (m.dead()) continue;
        const Aabb b = m.box();
        const double lo[3] = {b.minX, b.minY, b.minZ}, hi[3] = {b.maxX, b.maxY, b.maxZ};
        double tNear = 0.0, tFar = best;
        bool hit = true;
        for (int axis = 0; axis < 3 && hit; ++axis) {
            const std::size_t a = static_cast<std::size_t>(axis);
            if (std::abs(look[a]) < 1.0e-9) {
                if (eye[a] < lo[axis] || eye[a] > hi[axis]) hit = false;
                continue;
            }
            double t0 = (lo[axis] - eye[a]) / look[a], t1 = (hi[axis] - eye[a]) / look[a];
            if (t0 > t1) std::swap(t0, t1);
            tNear = std::max(tNear, t0);
            tFar = std::min(tFar, t1);
            if (tNear > tFar) hit = false;
        }
        if (hit && tNear < best) {
            best = tNear;
            found = m.id;
        }
    }
    if (found >= 0 && distance != nullptr) *distance = best;
    return found;
}

// ---------------------------------------------------------------------------------------------------------------
// Hurting and dying

// Half of what it moved at is kept, and it is pushed away from (towardX, towardZ), the direction of what pushes it; up too, when it stands on the ground.
void Mobs::push(int id, float strength, double towardX, double towardZ) {
    Mob* m = find(id);
    if (m == nullptr || strength <= 0.0f) return;
    const double length = std::sqrt(towardX * towardX + towardZ * towardZ);
    if (length <= 1.0e-4) return;
    const double dx = towardX / length, dz = towardZ / length;
    m->vx = m->vx / 2.0 - dx * static_cast<double>(strength);
    m->vz = m->vz / 2.0 - dz * static_cast<double>(strength);
    if (m->onGround) m->vy = std::min(0.4, m->vy / 2.0 + static_cast<double>(strength));
}

bool Mobs::hurt(int id, float amount, double fromX, double fromZ, float knockback, bool byPlayer, bool bypassArmor) {
    Mob* m = find(id);
    if (m == nullptr || m->dead() || amount <= 0.0f) return false;
    const bool dragon = (m->species->traits & kMobDragon) != 0;
    if (dragon && m->dragonPhase == 9) return false;  // (EnderDragon.hurt: a dying dragon takes no more blows)
    // What it wears takes its share first (CombatRules.getDamageAfterAbsorb, in LivingEntity.actuallyHurt before the half second of invulnerability
    // is looked at), so a blow of the same strength does the same to an armoured mob as to an armoured player.
    float applied = bypassArmor ? amount : mobDamageThroughArmor(amount, mobArmorOf(m->equipment));
    if (applied <= 0.0f) return false;
    if (m->invulnerable > 10) {  // In the half second after a hit only a stronger one counts, for the difference
        if (applied <= m->lastHurt) return false;
        const float difference = applied - m->lastHurt;
        m->lastHurt = applied;
        applied = difference;
    } else {
        m->lastHurt = applied;
        m->invulnerable = 20;
        m->hurtTime = 10;
    }
    m->health -= applied;
    if (knockback > 0.0f && !dragon) push(id, knockback, fromX - m->x, fromZ - m->z);  // (pushed away from where the blow came from; the dragon keeps its course)
    const bool hostile = m->species->kind != MobKind::Passive;
    const std::string base = std::string("entity.") + m->species->id + ".";
    if (host_.sound && !m->dead()) host_.sound(base + "hurt", m->x, m->y + 0.5, m->z, 1.0f, 1.0f + (random() - random()) * 0.2f, hostile);
    if (dragon) {
        // EnderDragon.hurt / handleKillingBlow: a sitting dragon that has taken more than a quarter of its health in a perch gets up; a killing blow while sitting ends
        // it there, while one in the air leaves it at one health in the DYING phase, to fly down to the podium and die there.
        const bool sitting = m->dragonPhase == 5 || m->dragonPhase == 6 || m->dragonPhase == 7;
        if (m->health <= 0.0f) {
            m->dragonPhase = 9;
            m->dragonPhaseTicks = 0;
            m->deathTime = 0;
            if (sitting) {
                m->health = 0.0f;
                m->vx = m->vy = m->vz = 0.0;
                if (byPlayer) m->lastHurt = -1.0f;
            } else {
                m->health = 1.0f;
            }
        } else if (sitting) {
            m->sittingDamageReceived += applied;
            if (m->sittingDamageReceived > 0.25f * m->healthValue()) {
                m->sittingDamageReceived = 0.0f;
                m->dragonPhase = 4;  // TAKEOFF
                m->dragonPhaseTicks = 0;
            }
        }
        return true;
    }
    // What the blow makes it do.
    if (m->species->kind == MobKind::Passive) {
        m->panic = 100;
        m->path.clear();
    } else {
        m->target = 1;
        if ((m->species->traits & (kMobAngryWhenHurt | kMobAngryWhenLookedAt | kMobNeutralInDaylight)) != 0 && byPlayer) m->angry = 600 + randomInt(400);
        if ((m->species->traits & kMobAngryWhenHurt) != 0) {  // the others near it join in
            for (Mob& other : mobs_) {
                if (&other != m && other.species == m->species && std::abs(other.x - m->x) < 16.0 && std::abs(other.z - m->z) < 16.0 && std::abs(other.y - m->y) < 10.0) {
                    other.angry = 600 + randomInt(400);
                    other.target = 1;
                }
            }
        }
    }
    if (m->dead()) {
        if (byPlayer) m->lastHurt = -1.0f;  // (marks who did it, for the drops and the experience)
        die(*m);
    }
    return true;
}

void Mobs::die(Mob& m) {
    m.health = 0.0f;
    m.deathTime = 0;
    m.path.clear();
    if ((m.species->traits & kMobCrystal) != 0) {  // an end crystal blows up (EndCrystal.hurt: an explosion of power 6)
        if (host_.explode) host_.explode(m.x, m.y + 0.5, m.z, 6.0f);
        m.deathTime = 100;
        return;
    }
    if ((m.species->traits & kMobDragon) != 0) {  // the dragon's death is EnderDragon.tickDeath's: no loot, and its experience comes in orbs over the last seconds
        m.dragonPhase = 9;
        m.deathTime = 0;
        m.vx = m.vy = m.vz = 0.0;
        return;
    }
    const bool byPlayer = m.lastHurt < 0.0f;
    const bool hostile = m.species->kind != MobKind::Passive;
    if (host_.sound) host_.sound(std::string("entity.") + m.species->id + ".death", m.x, m.y + 0.5, m.z, 1.0f, 1.0f + (random() - random()) * 0.2f, hostile);
    // A baby leaves nothing behind: an animal that has not grown up drops no loot and pays no experience (the game's baby mobs drop neither).
    if (m.baby()) return;
    if (host_.dropItem) {
        // What it wore and held (Mob.dropCustomDeathLoot): every slot with something in it is rolled for, the game's DEFAULT_EQUIPMENT_DROP_CHANCE
        // of 8.5 % a piece, and a slot the mob set to 1 or more always drops (a zombie's iron sword is set to 2.0). What is taken up off the ground
        // is dropped the same way, so a mob's kit is a thing to go and collect.
        for (std::size_t slot = 0; slot < static_cast<std::size_t>(kMobSlotCount); ++slot) {
            if (m.equipment[slot].isEmpty()) continue;
            const float chance = m.equipmentDropChance[slot];
            if (chance < 1.0f && random() >= chance) continue;
            host_.dropItem(m.equipment[slot], m.x, m.y + 0.3, m.z);
            if (mobLogEnabled()) falcon::log::line("mob: %s #%d dropped its %s (chance %.3f)\n", m.species->id, m.id, m.equipment[slot].type().name.c_str(), static_cast<double>(chance));
        }
        for (const MobDrop& drop : m.species->drops) {
            if (drop.item == nullptr) break;
            if (random() >= drop.chance) continue;
            const int n = drop.min + (drop.max > drop.min ? randomInt(drop.max - drop.min + 1) : 0);
            const auto item = itemRegistry().find(drop.item);
            if (n <= 0 || !item) continue;
            host_.dropItem(ItemStack(*item, n), m.x, m.y + 0.3, m.z);
        }
    }
    // The experience a kill pays is dropped where the mob fell, as orbs that have to be walked into (LivingEntity.die and
    // ExperienceOrb.award); it is not added to the bar from here.
    if (byPlayer && host_.addExperience) host_.addExperience(m.species->xp > 1 ? m.species->xp : 1 + randomInt(3), m.x, m.y + 0.5, m.z);
}

// ---------------------------------------------------------------------------------------------------------------
// What a mob takes off the ground

// Mob.aiStep's item scan, and Mob.canPickUpLoot: a mob that may pick loot up looks at the items inside its box grown by a block each way and half a
// block up and down, and takes the first one its own slot would take and that is better than what it has (see mobWantsItem). One item entity a tick,
// as the game's own scan does, and it is the one thing of it that goes on — a mob wears one helmet.
void Mobs::pickUpItems(std::vector<ItemEntity>& items) {
    if (items.empty()) return;
    for (Mob& m : mobs_) {
        if (!m.canPickUpLoot || m.dead()) continue;
        const Aabb box = m.box();
        const Aabb reach{box.minX - 1.0, box.minY - 0.5, box.minZ - 1.0, box.maxX + 1.0, box.maxY + 0.5, box.maxZ + 1.0};
        for (ItemEntity& item : items) {
            if (item.pickupDelay > 0 || item.stack.isEmpty()) continue;
            if (!item.box().intersects(reach)) continue;
            MobSlot slot = kMobSlotCount;
            if (!mobWantsItem(m.equipment, item.stack, &slot)) continue;
            if (mobLogEnabled()) {
                const std::string held = m.equipment[static_cast<std::size_t>(slot)].isEmpty()
                                             ? std::string("an empty slot")
                                             : "better than its " + m.equipment[static_cast<std::size_t>(slot)].type().name;
                falcon::log::line("mob: %s #%d took a %s off the ground for slot %d (%s)\n", m.species->id, m.id, item.stack.type().name.c_str(), static_cast<int>(slot), held.c_str());
            }
            m.equipment[static_cast<std::size_t>(slot)] = item.stack.copyWithCount(1);
            item.stack.shrink(1);
            if (item.stack.isEmpty()) item.stack = ItemStack();
            if (host_.sound) host_.sound("entity.item.pickup", m.x, m.y, m.z, 0.2f, 2.0f, false);
            break;
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------
// The animals (world/breeding.hpp)

// AgeableMob's box: a baby's is half of the size its species' renderer gives.
void Mobs::applyAgeSize(Mob& m) const {
    float w = 0.0f, h = 0.0f;
    if (m.species == nullptr || !MobRenderer::sizeOf(m.species->id, w, h)) return;
    const float scale = animalScale(m.growingAge);
    m.width = w * scale;
    m.height = h * scale;
}

// AgeableMob.setAge from outside: the age the animal is given, and the box that goes with it.
void Mobs::setAge(int id, int growingAge) {
    Mob* m = find(id);
    if (m == nullptr) return;
    m->growingAge = growingAge;
    if (m->growingAge != 0) m->love = 0;
    applyAgeSize(*m);
}

// Animal.mobInteract with a food: a grown animal that is not already in love and not in its cooldown falls in love (600 ticks of hearts), and a baby
// grows a tenth of the way it had left. Anything else takes the food for nothing, which the caller answers by not using one up.
Mobs::Fed Mobs::feed(int id) {
    Mob* m = find(id);
    if (m == nullptr || m->dead()) return Fed::Nothing;
    if (m->baby()) {
        m->growingAge += animalGrowthPerFeeding(m->growingAge);
        if (m->growingAge >= 0) {  // (fed all the way up: it is grown now)
            m->growingAge = 0;
            applyAgeSize(*m);
        }
        falcon::log::line("animal: %s #%d grew a little (age %d)\n", m->species->id, m->id, m->growingAge);
        return Fed::Grown;
    }
    if (!animalCanFallInLove(m->growingAge, m->love)) return Fed::Nothing;
    m->love = kAnimalLoveTicks;
    falcon::log::line("animal: %s #%d is in love\n", m->species->id, m->id);
    return Fed::InLove;
}

// TamableAnimal.tame, with the chance of the species (Wolf, Cat and Ocelot one in three, Parrot one in ten, the ridden horse family one in three). The
// caller rolls nothing: the attempt has already cost it the bone, the cod or the seeds, as the game does.
bool Mobs::tame(int id) {
    Mob* m = find(id);
    if (m == nullptr || m->dead() || m->tamed) return false;
    const AnimalRule* rule = animalRule(m->species->id);
    if (rule == nullptr || rule->tameOneIn <= 0) return false;
    if (randomInt(rule->tameOneIn) != 0) return false;  // (the game's smoke instead of hearts)
    m->tamed = true;
    m->sitting = false;
    m->collarColor = std::string_view(m->species->id) == "wolf" ? kWolfCollarRed : kSheepWoolWhite;  // (a wolf's collar is red, a cat's white)
    falcon::log::line("animal: %s #%d tamed\n", m->species->id, m->id);
    return true;
}

void Mobs::setSitting(int id, bool sitting) {
    Mob* m = find(id);
    if (m == nullptr || !m->tamed) return;
    m->sitting = sitting;
    if (sitting) {
        m->moveSpeed = 0.0f;
        m->path.clear();
        m->target = 0;
    }
    falcon::log::line("animal: %s #%d %s\n", m->species->id, m->id, sitting ? "sits down" : "comes along");
}

// Sheep.shear: one to three wool of its colour (Sheep.shear's 1 + random(3)), and it is left shorn until it has eaten some grass.
int Mobs::shear(int id) {
    Mob* m = find(id);
    if (m == nullptr || m->dead() || std::string_view(m->species->id) != "sheep") return 0;
    if (m->sheared || m->baby()) return 0;
    m->sheared = true;
    m->woolTimer = kSheepRegrowTicks / 2 + randomInt(kSheepRegrowTicks);
    const int count = 1 + randomInt(3);
    falcon::log::line("animal: sheep #%d shorn (%d wool)\n", m->id, count);
    return count;
}

bool Mobs::dye(int id, int color) {
    Mob* m = find(id);
    if (m == nullptr || m->dead() || color < 0 || color >= static_cast<int>(kAnimalDyes.size())) return false;
    const std::string_view species = m->species->id;
    if (species == "sheep") {
        if (m->woolColor == color) return false;
        m->woolColor = color;
    } else if (m->tamed && (species == "wolf" || species == "cat")) {  // (the collar of a tamed one: TamableAnimal's collar dye)
        if (m->collarColor == color) return false;
        m->collarColor = color;
    } else {
        return false;
    }
    falcon::log::line("animal: %s #%d dyed %s\n", m->species->id, m->id, kAnimalDyes[static_cast<std::size_t>(color)].name);
    return true;
}

// Animal.spawnChildFromBreeding's first half: the two parents are done with their love and go into the five-minute cooldown, and the baby waits for the
// end of this tick (see finishBirths).
void Mobs::breed(Mob& a, Mob& b) {
    a.love = b.love = 0;
    a.growingAge = b.growingAge = kAnimalBreedCooldown;
    births_.push_back({a.id, b.id});
}

// And its second half: the baby between them, at half the size, with the mean of their speed and health (Animal's attribute inheritance, drawn a
// twentieth either way), and the player paid the one to seven points a new animal is worth.
void Mobs::finishBirths() {
    for (const std::array<int, 2>& birth : births_) {
        const Mob* a = find(birth[0]);
        const Mob* b = find(birth[1]);
        if (a == nullptr || b == nullptr || a->dead() || b->dead() || a->species != b->species) continue;
        // Everything the baby needs of its parents is read before it is put into the list: that list is what holds them, and it may move.
        const std::string type = a->species->id;
        const int idA = a->id, idB = b->id;
        const float speed = animalInherit(a->speedValue(), b->speedValue(), random());
        const float healthMax = animalInherit(a->healthValue(), b->healthValue(), random());
        const double x = (a->x + b->x) * 0.5, y = a->y, z = (a->z + b->z) * 0.5;
        Mob* baby = spawn(type, x, y, z);
        if (baby == nullptr) continue;
        baby->growingAge = kAnimalBabyAge;
        baby->baseSpeed = speed;
        baby->baseHealth = healthMax;
        baby->health = baby->healthValue();
        applyAgeSize(*baby);
        // Animal.spawnChildFromBreeding drops the one to seven points a new animal is worth as an ExperienceOrb between its parents.
        if (host_.addExperience) host_.addExperience(kAnimalBreedXpMin + randomInt(kAnimalBreedXpMax - kAnimalBreedXpMin + 1), x, y + 0.5, z);
        falcon::log::line("animal: %s #%d born of #%d and #%d at %.1f %.1f %.1f (speed %.2f, health %.1f)\n", baby->species->id, baby->id, idA, idB, baby->x, baby->y, baby->z,
                          static_cast<double>(baby->speedValue()), static_cast<double>(baby->healthValue()));
    }
    births_.clear();
}

// ---------------------------------------------------------------------------------------------------------------
// The brain

struct MobBrain {
    Mobs& mobs;
    Mob& m;
    const MobTick& in;
    const Level& level;
    double dx, dy, dz, distSq;  // to the player's feet

    MobBrain(Mobs& mobs_, Mob& m_, const MobTick& in_) : mobs(mobs_), m(m_), in(in_), level(*in_.level) {
        dx = in.player[0] - m.x;
        dy = in.player[1] - m.y;
        dz = in.player[2] - m.z;
        distSq = dx * dx + dy * dy + dz * dz;
    }
    [[nodiscard]] const MobSpecies& sp() const { return *m.species; }
    [[nodiscard]] bool has(std::uint32_t trait) const { return (sp().traits & trait) != 0; }

    [[nodiscard]] bool canSeePlayer() const {
        return lineClear(level, m.x, m.eyeY(), m.z, in.player[0], in.playerEyeY, in.player[2]);
    }

    void stop() {
        m.moveSpeed = 0.0f;
        m.path.clear();
    }

    // A path was found: the walk starts from here, and the stuck check starts counting from here too.
    void takePath(std::vector<std::array<int, 3>> path, const std::array<int, 3>& goal) {
        m.path = std::move(path);
        m.pathIndex = 0;
        m.pathGoal = goal;
        m.stuckCheckTimer = 0;
        m.stuckCheckX = m.x;
        m.stuckCheckZ = m.z;
    }

    // Walks towards a cell with a path, found again now and then (a path takes some time to make: only a few are made each tick).
    void walkTo(double tx, double ty, double tz, float speed) {
        const std::array<int, 3> goal{fl(tx), fl(ty), fl(tz)};
        const double goalMoved = std::abs(goal[0] - m.pathGoal[0]) + std::abs(goal[1] - m.pathGoal[1]) + std::abs(goal[2] - m.pathGoal[2]);
        const bool done = m.pathIndex >= m.path.size();
        if (--m.repathTimer <= 0 || (done && goalMoved > 0) || goalMoved > 3) {
            if (mobs.pathBudget_ > 0) {
                --mobs.pathBudget_;
                takePath(findMobPath(level, {fl(m.x), fl(m.y + 0.05), fl(m.z)}, goal, m.width, m.height, mobPathBudget(sp()), false), goal);
                m.repathTimer = 10 + mobs.randomInt(10);
            } else {
                m.repathTimer = 1;
            }
        }
        follow(speed);
        // Nothing left of the path but the goal is close: straight at it.
        if (m.pathIndex >= m.path.size() && std::abs(tx - m.x) + std::abs(tz - m.z) < 3.0) {
            const double ddx = tx - m.x, ddz = tz - m.z;
            if (ddx * ddx + ddz * ddz > 0.04) {
                m.moveSpeed = speed;
                turnBody(yawTo(ddx, ddz), 90.0f);
                if (m.horizontalCollision && m.onGround) m.wantsJump = true;
            }
        }
    }

    void follow(float speed) {
        // PathNavigation.doStuckDetection: every five seconds, a mob that has not got a block and a half away from where it was has its path thrown away and thinks again
        // (it is pushing against something the path did not know about).
        if (++m.stuckCheckTimer > 100) {
            const double sx = m.x - m.stuckCheckX, sz = m.z - m.stuckCheckZ;
            m.stuckCheckTimer = 0;
            m.stuckCheckX = m.x;
            m.stuckCheckZ = m.z;
            if (sx * sx + sz * sz < 2.25) {
                stop();
                m.repathTimer = 0;
                return;
            }
        }
        while (m.pathIndex < m.path.size()) {
            const auto& node = m.path[m.pathIndex];
            const double nx = node[0] + 0.5, nz = node[2] + 0.5;
            const double ddx = nx - m.x, ddz = nz - m.z;
            if (ddx * ddx + ddz * ddz < 0.25 && std::abs(node[1] - m.y) < 1.1) {
                ++m.pathIndex;
                continue;
            }
            m.moveSpeed = speed;
            turnBody(yawTo(ddx, ddz), 90.0f);
            // Jump when a wall stops it, or when the next cell is a block higher and it is nearly there (a mob climbs one block; a step of 0.6 needs no jump).
            const bool stepUp = node[1] > m.y + 0.5;
            if (m.onGround && (m.horizontalCollision || (stepUp && ddx * ddx + ddz * ddz < 2.25))) m.wantsJump = true;
            return;
        }
    }

    void turnBody(float target, float maxStep) {
        const float d = std::clamp(wrapDegrees(target - m.yaw), -maxStep, maxStep);
        m.yaw += d;
    }

    // The head follows what the mob looks at (the player, or straight ahead), at most 75 degrees off the body.
    void lookAt(double tx, double ty, double tz) {
        const double ddx = tx - m.x, ddz = tz - m.z, ddy = ty - m.eyeY();
        const float wantYaw = std::clamp(wrapDegrees(yawTo(ddx, ddz) - m.yaw), -75.0f, 75.0f);
        const float wantPitch = std::clamp(static_cast<float>(-std::atan2(ddy, std::sqrt(ddx * ddx + ddz * ddz))) * kDegrees, -40.0f, 40.0f);
        m.headYaw += std::clamp(wantYaw - m.headYaw, -30.0f, 30.0f);
        m.headPitch += std::clamp(wantPitch - m.headPitch, -20.0f, 20.0f);
    }
    void lookAhead() {
        m.headYaw *= 0.8f;
        m.headPitch *= 0.8f;
    }

    // ---- the animals (world/breeding.hpp): Animal's love, FollowParentGoal and FollowOwnerGoal ----
    // True when one of them moved the mob, so that the stroll stays out of the way. A tamed one that was told to sit does not move at all, whatever
    // else it would like to do.
    bool animalGoals() {
        if (m.sitting) {
            stop();
            lookAhead();
            return true;
        }
        if (animalRule(sp().id) == nullptr) return false;
        if (m.baby()) return followParent();
        if (m.love > 0) return seekPartner();
        if (m.tamed) return followOwner();
        return false;
    }

    // Animal.getBreedingPartner (what BreedGoal asks for): the nearest of its kind that is in love too, within eight blocks. At a block and a half the
    // two make their baby; further off it walks to it, turning as it goes.
    bool seekPartner() {
        Mob* partner = nullptr;
        const double reach = kAnimalLoveRange * kAnimalLoveRange;
        double best = reach;
        for (Mob& other : mobs.mobs_) {
            if (&other == &m || other.dead() || other.species != m.species) continue;
            if (!animalCanMate(m.growingAge, m.love, other.growingAge, other.love)) continue;
            if (std::abs(other.y - m.y) > 4.0) continue;
            const double ddx = other.x - m.x, ddz = other.z - m.z;
            const double d2 = ddx * ddx + ddz * ddz;
            if (d2 < best) {
                best = d2;
                partner = &other;
            }
        }
        if (partner == nullptr) return false;  // (in love on its own: it wanders until one of its kind comes along)
        if (best > kAnimalBreedDistance * kAnimalBreedDistance) {
            walkTo(partner->x, partner->y, partner->z, 1.0f);
            return true;
        }
        m.moveSpeed = 0.0f;
        m.path.clear();
        turnBody(yawTo(partner->x - m.x, partner->z - m.z), 30.0f);
        lookAt(partner->x, partner->y + static_cast<double>(partner->height) * 0.5, partner->z);
        mobs.breed(m, *partner);  // (the baby is made once every mob has thought: see Mobs::finishBirths)
        return true;
    }

    // FollowParentGoal: a baby walks after the nearest grown one of its kind within eight blocks, and stops once it is within three, so that it is not
    // left behind. With no grown one about it wanders like any animal.
    bool followParent() {
        const Mob* parent = nullptr;
        double best = 64.0;
        for (const Mob& other : mobs.mobs_) {
            if (&other == &m || other.dead() || other.species != m.species || other.baby()) continue;
            if (std::abs(other.y - m.y) > 4.0) continue;
            const double ddx = other.x - m.x, ddz = other.z - m.z;
            const double d2 = ddx * ddx + ddz * ddz;
            if (d2 < best) {
                best = d2;
                parent = &other;
            }
        }
        if (parent == nullptr) return false;
        if (best < 9.0) return false;  // (near enough: it can look about on its own)
        walkTo(parent->x, parent->y, parent->z, 1.0f);
        return true;
    }

    // FollowOwnerGoal: a tamed animal keeps near the player — it comes past ten blocks and is put beside them past twelve — and a wolf or a cat that ran
    // to the player's side turns its head to them as it stands there.
    bool followOwner() {
        if (distSq > kAnimalTeleportOwner * kAnimalTeleportOwner) {
            if (++m.teleportTimer >= 10) {  // (FollowOwnerGoal waits between its tries at the spot beside the player)
                m.teleportTimer = 0;
                teleportNear(in.player[0], in.player[1], in.player[2]);
            }
            return true;
        }
        m.teleportTimer = 0;
        if (distSq > kAnimalFollowOwner * kAnimalFollowOwner) {
            walkTo(in.player[0], in.player[1], in.player[2], 1.0f);
            return true;
        }
        if (distSq < 25.0) lookAt(in.player[0], in.playerEyeY, in.player[2]);
        return false;
    }

    // ---- passive ----
    void passive() {
        if (m.sitting) {  // (a tamed animal that was told to sit stays where it is)
            stop();
            lookAhead();
            return;
        }
        if (m.panic > 0) {
            --m.panic;
            if (m.pathIndex >= m.path.size()) {  // away: a point five to seven blocks off in a random direction
                const double a = static_cast<double>(mobs.random()) * 2.0 * kPi, r = 5.0 + static_cast<double>(mobs.random()) * 3.0;
                walkTo(m.x + std::cos(a) * r, m.y, m.z + std::sin(a) * r, 1.4f);
            } else {
                follow(1.4f);
            }
            lookAhead();
            return;
        }
        if (animalGoals()) return;
        if (m.pathIndex < m.path.size()) {
            follow(1.0f);
            if (++m.stuckTimer > 100) stop();
        } else {
            m.stuckTimer = 0;
            // RandomStrollGoal: now and then one random place within ten blocks.
            if (mobs.randomInt(120) == 0 && mobs.pathBudget_ > 0) {
                const int tx = fl(m.x) + mobs.randomInt(21) - 10, tz = fl(m.z) + mobs.randomInt(21) - 10;
                if (level.isLoaded(tx, tz)) {
                    --mobs.pathBudget_;
                    const std::array<int, 3> goal{tx, fl(m.y), tz};
                    takePath(findMobPath(level, {fl(m.x), fl(m.y + 0.05), fl(m.z)}, goal, m.width, m.height, mobPathBudget(sp()), false), goal);
                }
            }
        }
        if (distSq < 36.0 && in.playerTargetable && mobs.randomInt(50) < 3) m.flyTimer = 40;  // LookAtPlayerGoal: it looks for two seconds
        if (m.flyTimer > 0) {
            --m.flyTimer;
            lookAt(in.player[0], in.playerEyeY, in.player[2]);
        } else {
            lookAhead();
        }
        if (has(kMobLaysEggs) && --m.eggTimer <= 0) {
            m.eggTimer = 6000 + mobs.randomInt(6000);
            if (mobs.host_.sound) mobs.host_.sound("entity.chicken.egg", m.x, m.y, m.z, 1.0f, 1.0f + (mobs.random() - mobs.random()) * 0.2f, false);
            const auto egg = itemRegistry().find("egg");
            if (egg && mobs.host_.dropItem) mobs.host_.dropItem(ItemStack(*egg, 1), m.x, m.y + 0.1, m.z);
        }
    }

    // ---- who it hunts ----
    bool wantsPlayer() {
        if (!in.playerTargetable || in.difficulty == 0) return false;
        const float follow = sp().follow;
        if (distSq > static_cast<double>(follow) * static_cast<double>(follow)) return false;
        if (m.angry > 0) return true;
        if (has(kMobAngryWhenLookedAt)) {  // EnderMan.isLookingAtMe: the player's view is on its head and it can be seen
            const double ddx = m.x - in.player[0], ddy = m.eyeY() - in.playerEyeY, ddz = m.z - in.player[2];
            const double length = std::sqrt(ddx * ddx + ddy * ddy + ddz * ddz);
            if (length < 1.0e-6) return false;
            const double yawRad = static_cast<double>(in.playerYaw) / static_cast<double>(kDegrees), pitchRad = static_cast<double>(in.playerPitch) / static_cast<double>(kDegrees);
            const double lx = -std::sin(yawRad) * std::cos(pitchRad), ly = -std::sin(pitchRad), lz = std::cos(yawRad) * std::cos(pitchRad);
            const double dot = (lx * ddx + ly * ddy + lz * ddz) / length;
            if (dot > 1.0 - 0.025 / length && canSeePlayer()) {
                if (mobs.host_.sound) mobs.host_.sound("entity.enderman.stare", m.x, m.eyeY(), m.z, 2.5f, 1.0f, true);
                m.angry = 600;
                return true;
            }
            return false;
        }
        if (has(kMobAngryWhenHurt)) return false;
        if (has(kMobNeutralInDaylight)) {  // a spider only hunts where it is dim (or once it was hit)
            int sky = 0, block = 0;
            if (mobs.host_.light) mobs.host_.light(fl(m.x), fl(m.y + 0.5), fl(m.z), sky, block);
            const float brightness = static_cast<float>(std::max(block, static_cast<int>(std::max(0.0f, static_cast<float>(sky) - in.darkSteps)))) / 15.0f;
            if (brightness > 0.5f && mobs.randomInt(100) != 0) return false;
        }
        return m.target != 0 || canSeePlayer();
    }

    // ---- hostile and neutral ----
    void hostile() {
        const bool wants = wantsPlayer();
        if (wants) {
            m.target = 1;
            m.unseen = 0;
        } else if (m.target != 0) {
            if (distSq > static_cast<double>(sp().follow) * static_cast<double>(sp().follow) * 1.2 || !in.playerTargetable || ++m.unseen > 60) m.target = 0;
        }
        if (m.angry > 0) --m.angry;
        if (m.target == 0) {
            if (has(kMobCreeper)) m.fuseDir = -1;
            if (animalGoals()) return;  // (a wolf or a llama in love, a tamed one that sits: it does not wander)
            wander();
            return;
        }
        lookAt(in.player[0], in.playerEyeY, in.player[2]);
        const double dist = std::sqrt(distSq);
        if (has(kMobCreeper)) return creeper(dist);
        if (has(kMobArcher)) return archer(dist);
        if (has(kMobFireballs)) return;  // (the flying brains steer themselves)
        if (has(kMobFangs)) caster(dist);
        // Melee: along a path to the player, and a blow when it is near enough (MeleeAttackGoal). What it holds adds to the blow: the weapon's own
        // attack damage, as the game's ATTACK_DAMAGE attribute adds the item's modifier to the mob's base.
        walkTo(in.player[0], in.player[1], in.player[2], 1.0f);
        if (m.attackCooldown > 0) --m.attackCooldown;
        const double reach = static_cast<double>(m.width) * 2.0;
        if (distSq <= reach * reach + static_cast<double>(in.playerWidth) && std::abs(dy) < 1.6 && m.attackCooldown <= 0) {
            m.attackCooldown = 20;
            const ItemStack& held = m.equipment[kMobHand];
            const float weapon = held.isEmpty() ? 0.0f : held.type().attackDamageBonus;
            if (mobs.host_.hurtPlayer) mobs.host_.hurtPlayer(scaleForDifficulty(sp().attack + weapon, in.difficulty), m.x, m.z, 0.4f);
        }
        if (has(kMobLeaps) && m.onGround && dist > 2.0 && dist < 4.0 && std::abs(dy) < 1.5 && mobs.randomInt(10) == 0) {  // LeapAtTargetGoal
            m.vx += dx / dist * 0.4 + m.vx * 0.2;
            m.vz += dz / dist * 0.4 + m.vz * 0.2;
            m.vy = 0.4;
        }
        if (has(kMobTeleports)) enderman(dist);
    }

    void wander() {
        if (m.pathIndex < m.path.size()) {
            follow(0.8f);
            if (++m.stuckTimer > 100) stop();
        } else {
            m.stuckTimer = 0;
            if (mobs.randomInt(120) == 0 && mobs.pathBudget_ > 0) {  // (RandomStrollGoal, at 0.8)
                const int tx = fl(m.x) + mobs.randomInt(21) - 10, tz = fl(m.z) + mobs.randomInt(21) - 10;
                if (level.isLoaded(tx, tz)) {
                    --mobs.pathBudget_;
                    const std::array<int, 3> goal{tx, fl(m.y), tz};
                    takePath(findMobPath(level, {fl(m.x), fl(m.y + 0.05), fl(m.z)}, goal, m.width, m.height, mobPathBudget(sp()), false), goal);
                }
            }
        }
        // LookAtPlayerGoal: a hostile one that is not hunting still turns its head to a player within eight blocks for two seconds.
        if (distSq < 64.0 && in.playerTargetable && mobs.randomInt(50) < 3) m.flyTimer = 40;
        if (m.flyTimer > 0) {
            --m.flyTimer;
            lookAt(in.player[0], in.playerEyeY, in.player[2]);
        } else {
            lookAhead();
        }
    }

    void creeper(double dist) {
        // Swell.Goal: within three blocks (or already swelling and within seven, in sight) it swells, otherwise it calms.
        const bool swell = dist < 3.0 || (m.fuse > 0 && dist < 7.0 && canSeePlayer());
        const int before = m.fuseDir;
        m.fuseDir = swell ? 1 : -1;
        if (swell) {
            m.moveSpeed = 0.0f;
            m.path.clear();
            if (before < 0 && mobs.host_.sound) mobs.host_.sound("entity.creeper.primed", m.x, m.y, m.z, 1.0f, 0.5f, true);
        } else {
            walkTo(in.player[0], in.player[1], in.player[2], 1.0f);
        }
    }

    void archer(double dist) {
        const bool sees = canSeePlayer();
        if (dist > 14.0 || !sees) {
            walkTo(in.player[0], in.player[1], in.player[2], 1.0f);
        } else {
            m.moveSpeed = 0.0f;
            m.path.clear();
            turnBody(yawTo(dx, dz), 30.0f);
            if (dist < 5.0 && m.onGround) {  // too close: back off
                m.moveSpeed = 0.6f;
                m.yaw = yawTo(-dx, -dz);
            }
        }
        if (m.shootCooldown > 0) --m.shootCooldown;
        if (sees && dist < 15.0 && m.shootCooldown <= 0) {
            m.shootCooldown = 20;  // (RangedBowAttackGoal: one arrow a second at every difficulty; the difficulty only spoils the aim)
            const double ax = in.player[0] - m.x, az = in.player[2] - m.z;
            const double ay = (in.playerEyeY - 0.2) - (m.eyeY() - 0.1);
            const double horizontal = std::sqrt(ax * ax + az * az);
            const double inaccuracy = static_cast<double>(14 - in.difficulty * 4);
            const double dirY = ay + horizontal * 0.2;
            const double len = std::sqrt(ax * ax + dirY * dirY + az * az);
            const auto gauss = [&] { return static_cast<double>(mobs.random() + mobs.random() + mobs.random() - 1.5f) * 1.15; };
            const double speed = 1.6;
            mobs.shoot(Projectile::Kind::Arrow, m.x, m.eyeY() - 0.1, m.z, (ax / len + gauss() * 0.0075 * inaccuracy) * speed, (dirY / len + gauss() * 0.0075 * inaccuracy) * speed,
                       (az / len + gauss() * 0.0075 * inaccuracy) * speed, 2.0f, m.id);
            if (mobs.host_.sound) mobs.host_.sound("entity.skeleton.shoot", m.x, m.eyeY(), m.z, 1.0f, 1.0f / (mobs.random() * 0.4f + 0.8f), true);
        }
    }

    // Evoker's attack spell (Evoker.EvokerAttackSpellGoal and Evoker.createSpellEntity): a line of sixteen fangs raised out of the ground from its
    // feet towards its target, 1.25 blocks apart, each one a tick later than the last, and each biting for six when it has come up. The spell takes
    // a moment and leaves it open, so it only casts with the player three blocks off or more, and it still swings at anything that comes closer.
    void caster(double dist) {
        if (m.shootCooldown > 0) --m.shootCooldown;
        if (m.shootCooldown > 0 || dist < 3.0 || dist > 16.0 || !canSeePlayer()) return;
        m.shootCooldown = 100;  // (three seconds between spells; SpellcasterIllager's own timer)
        const double angle = std::atan2(dz, dx);
        const double ca = std::cos(angle), sa = std::sin(angle);
        for (int i = 0; i < 16; ++i) {
            const double reach = 1.25 * static_cast<double>(i + 1);
            const double fx = m.x + ca * reach, fz = m.z + sa * reach;
            const double along = dist > 1.0e-3 ? std::clamp(reach / dist, 0.0, 1.0) : 0.0;
            double fy = m.y + (in.player[1] - m.y) * along;
            // It comes up out of the ground, so it is put on the floor of its own column (a fang that floats would bite nothing).
            const int bx = fl(fx), bz = fl(fz);
            if (level.isLoaded(bx, bz)) {
                int by = fl(fy);
                for (int step = 0; step < 4 && by > kMinY && !mobBlocks(level.block(bx, by - 1, bz)); ++step) --by;
                fy = static_cast<double>(by);
            }
            mobs.shoot(Projectile::Kind::Fangs, fx, fy, fz, 0.0, 0.0, 0.0, 6.0f, m.id, i + 1);
        }
        if (mobs.host_.sound) mobs.host_.sound("entity.evoker.cast_spell", m.x, m.y, m.z, 1.0f, 1.0f, true);
    }

    void enderman(double dist) {
        // EndermanLookForPlayerGoal.tick: stared at from close by, it steps away; far off, it appears beside the player.
        if (++m.teleportTimer >= 30 && dist > 16.0 && wantsLookTeleport()) {
            m.teleportTimer = 0;
            teleportNear(in.player[0], in.player[1], in.player[2]);
        } else if (dist < 4.0 && m.teleportTimer > 40 && mobs.randomInt(30) == 0) {
            m.teleportTimer = 0;
            teleportRandom();
        }
    }
    bool wantsLookTeleport() { return mobs.randomInt(3) == 0; }

    bool teleportTo(double x, double y, double z) {
        // EnderMan.teleport: down to the ground, in a place with room and no water.
        int by = fl(y);
        const int bx = fl(x), bz = fl(z);
        if (!level.isLoaded(bx, bz)) return false;
        while (by > kMinY && !mobBlocks(level.block(bx, by - 1, bz))) --by;
        const BlockRegistry& registry = blockRegistry();
        for (int i = 0; i < 3; ++i) {
            if (mobBlocks(level.block(bx, by + i, bz)) || registry.state(level.block(bx, by + i, bz)).has(kStateLiquid)) return false;
        }
        if (registry.state(level.block(bx, by - 1, bz)).has(kStateLiquid)) return false;
        const double ox = m.x, oy = m.y, oz = m.z;
        m.x = bx + 0.5;
        m.y = by;
        m.z = bz + 0.5;
        m.path.clear();
        m.vx = m.vz = 0.0;
        m.vy = 0.0;
        if (mobs.host_.sound) {
            mobs.host_.sound("entity.enderman.teleport", ox, oy, oz, 1.0f, 1.0f, true);
            mobs.host_.sound("entity.enderman.teleport", m.x, m.y, m.z, 1.0f, 1.0f, true);
        }
        return true;
    }
    bool teleportRandom() {
        for (int tries = 0; tries < 6; ++tries) {
            if (teleportTo(m.x + (static_cast<double>(mobs.random()) - 0.5) * 64.0, m.y + static_cast<double>(mobs.randomInt(64)) - 32.0, m.z + (static_cast<double>(mobs.random()) - 0.5) * 64.0)) return true;
        }
        return false;
    }
    bool teleportNear(double px, double py, double pz) {
        for (int tries = 0; tries < 6; ++tries) {
            const double a = static_cast<double>(mobs.random()) * 2.0 * kPi, r = 3.0 + static_cast<double>(mobs.random()) * 3.0;
            if (teleportTo(px + std::cos(a) * r, py + 1.0, pz + std::sin(a) * r)) return true;
        }
        return false;
    }

    // ---- the Ender Dragon (EnderDragon's phase manager: DragonHoldingPatternPhase, DragonStrafePlayerPhase, DragonLandingApproachPhase, DragonLandingPhase, the three
    // sitting phases, DragonTakeoffPhase, DragonChargePlayerPhase and DragonDeathPhase; the heal of EnderDragon.checkCrystals) ----
    void dragon() {
        const bool hasPlayer = in.playerTargetable && in.dimension == 2;
        m.target = hasPlayer ? 1 : 0;
        ++m.dragonPhaseTicks;
        if (m.attackCooldown > 0) --m.attackCooldown;
        if (m.shootCooldown > 0) --m.shootCooldown;
        const auto setPhase = [&](int phase) {
            m.dragonPhase = phase;
            m.dragonPhaseTicks = 0;
        };
        const double px = in.player[0], py = in.player[1], pz = in.player[2];
        const double perchX = in.dragonPerch[0], perchY = in.dragonPerch[1], perchZ = in.dragonPerch[2];
        const auto fireAtPlayer = [&]() {
            if (m.shootCooldown > 0 || !hasPlayer) return;
            const double vx = px - m.x, vy = py + 1.0 - (m.y - 2.0), vz = pz - m.z;
            const double length = std::sqrt(vx * vx + vy * vy + vz * vz);
            if (length < 1.0e-6) return;
            mobs.shoot(Projectile::Kind::LargeFireball, m.x, m.y - 2.0, m.z, vx / length, vy / length, vz / length, 6.0f, m.id);
            if (mobs.host_.sound) mobs.host_.sound("entity.ender_dragon.shoot", m.x, m.y, m.z, 5.0f, 1.0f, true);
            m.shootCooldown = 40;
        };
        // EnderDragon.checkCrystals: the nearest crystal within its bounding box grown by 32 heals it one point every ten ticks, found again one tick in ten.
        if (m.dragonCrystalId >= 0) {
            const Mob* crystal = mobs.find(m.dragonCrystalId);
            if (crystal == nullptr || crystal->dead() || (crystal->species->traits & kMobCrystal) == 0) m.dragonCrystalId = -1;
        }
        if (m.dragonCrystalId >= 0 && m.health < m.healthValue() && m.age % 10 == 0) m.health = std::min(m.healthValue(), m.health + 1.0f);
        if (mobs.randomInt(10) == 0) {
            const double reachX = static_cast<double>(m.width) * 0.5 + 32.0, reachY = static_cast<double>(m.height) * 0.5 + 32.0;
            int nearest = -1;
            double nearestDistance = 0.0;
            for (const Mob& other : mobs.mobs_) {
                if ((other.species->traits & kMobCrystal) == 0 || other.dead()) continue;
                const double ox = other.x - m.x, oy = other.y - m.y, oz = other.z - m.z;
                if (std::abs(ox) > reachX || std::abs(oz) > reachX || std::abs(oy) > reachY) continue;
                const double distance = ox * ox + oy * oy + oz * oz;
                if (nearest < 0 || distance < nearestDistance) {
                    nearest = other.id;
                    nearestDistance = distance;
                }
            }
            m.dragonCrystalId = nearest;
        }
        double tx = m.x, ty = m.y, tz = m.z, speed = 1.0, accel = 0.06;
        bool move = true;
        const auto playerDistanceSq = [&]() {
            const double ddx = px - m.x, ddy = py - m.y, ddz = pz - m.z;
            return ddx * ddx + ddy * ddy + ddz * ddz;
        };
        switch (m.dragonPhase) {
        case 0: {  // HOLDING_PATTERN: a ring of forty-eight blocks round the island, up and down
            m.flyAngle += 0.018f;
            const double a = static_cast<double>(m.flyAngle);
            tx = std::cos(a) * 48.0;
            tz = std::sin(a) * 48.0;
            ty = 82.0 + std::sin(a * 3.0) * 8.0;
            speed = 1.1;
            if (hasPlayer && m.dragonPhaseTicks > 80 && m.dragonPhaseTicks % 20 == 0 && mobs.randomInt(8) == 0) {
                setPhase(1);  // DragonHoldingPatternPhase.strafePlayer
            } else if (hasPlayer && m.dragonPhaseTicks > 200 && m.dragonPhaseTicks % 40 == 0) {
                int crystals = 0;
                for (const Mob& other : mobs.mobs_) {
                    if ((other.species->traits & kMobCrystal) != 0 && !other.dead()) ++crystals;
                }
                const int chance = crystals == 0 || m.health < m.healthValue() * 0.75f ? 2 : 1;
                if (mobs.randomInt(3) < chance) setPhase(2);  // DragonLandingApproachPhase
            }
            break;
        }
        case 1: {  // STRAFE_PLAYER: a tighter, faster arc while it shoots at the player
            m.flyAngle += 0.022f;
            const double a = static_cast<double>(m.flyAngle);
            tx = std::cos(a) * 44.0;
            tz = std::sin(a) * 44.0;
            ty = 82.0 + std::sin(a * 3.0) * 6.0;
            speed = 1.25;
            if (hasPlayer && playerDistanceSq() < 100.0 * 100.0) fireAtPlayer();
            if (!hasPlayer || m.dragonPhaseTicks > 160) setPhase(0);
            break;
        }
        case 2: {  // LANDING_APPROACH: down towards the middle of the island
            tx = perchX;
            ty = perchY + 1.5;
            tz = perchZ;
            speed = 1.5;
            accel = 0.08;
            const double ddx = tx - m.x, ddy = ty - m.y, ddz = tz - m.z;
            if (ddx * ddx + ddy * ddy + ddz * ddz < 180.0 || m.dragonPhaseTicks > 240) setPhase(3);
            break;
        }
        case 3: {  // LANDING: onto the pillar of the exit portal
            tx = perchX;
            ty = perchY;
            tz = perchZ;
            speed = 1.2;
            accel = 0.12;
            const double ddx = tx - m.x, ddy = ty - m.y, ddz = tz - m.z;
            if (ddx * ddx + ddy * ddy + ddz * ddz < 2.25 || m.dragonPhaseTicks > 240) {
                m.x = tx;
                m.y = ty;
                m.z = tz;
                m.vx = m.vy = m.vz = 0.0;
                m.sittingDamageReceived = 0.0f;
                m.dragonFlameCount = 0;  // resetFlameCount
                setPhase(6);
            }
            break;
        }
        case 4: {  // TAKEOFF: straight up off the pillar, then the holding pattern again
            tx = perchX;
            ty = perchY + 12.0;
            tz = perchZ;
            speed = 1.8;
            accel = 0.10;
            const double ddx = tx - m.x, ddy = ty - m.y, ddz = tz - m.z;
            if (m.dragonPhaseTicks > 45 || ddx * ddx + ddy * ddy + ddz * ddz < 9.0) setPhase(0);
            break;
        }
        case 5: {  // SITTING_FLAMING: 200 ticks, a breath cloud five blocks ahead at tick 10
            move = false;
            m.vx = m.vy = m.vz = 0.0;
            m.x = perchX;
            m.y = perchY;
            m.z = perchZ;
            if (m.dragonPhaseTicks == 10) {
                const double yaw = static_cast<double>(m.yaw) * 0.017453292519943295;
                m.dragonBreathX = m.x - std::sin(yaw) * 5.0;
                m.dragonBreathY = m.y;
                m.dragonBreathZ = m.z + std::cos(yaw) * 5.0;
                if (mobs.host_.sound) mobs.host_.sound("entity.ender_dragon.shoot", m.x, m.y + 2.0, m.z, 2.5f, 0.8f + mobs.random() * 0.3f, true);
            }
            if (hasPlayer && m.dragonPhaseTicks >= 10 && m.dragonPhaseTicks < 210 && (m.dragonPhaseTicks - 10) % 20 == 0 && mobs.host_.hurtPlayer) {
                const double bdx = px - m.dragonBreathX, bdy = py - m.dragonBreathY, bdz = pz - m.dragonBreathZ;
                if (bdx * bdx + bdz * bdz <= 30.0 && std::abs(bdy) < 6.0) mobs.host_.hurtPlayer(3.0f, m.dragonBreathX, m.dragonBreathZ, 0.0f);
            }
            if (m.dragonPhaseTicks >= 200) {
                if (m.dragonFlameCount >= 4) setPhase(4);  // four attacks, then it takes off
                else setPhase(6);
            }
            break;
        }
        case 6: {  // SITTING_SCANNING: turns to a player within twenty blocks (and ten up or down); after 100 ticks without one it leaves
            move = false;
            m.vx = m.vy = m.vz = 0.0;
            m.x = perchX;
            m.y = perchY;
            m.z = perchZ;
            const double ddx = px - m.x, ddy = py - m.y, ddz = pz - m.z;
            const double distanceSq = ddx * ddx + ddy * ddy + ddz * ddz;
            const bool playerNear = hasPlayer && distanceSq <= 20.0 * 20.0 && std::abs(ddy) <= 10.0;
            if (playerNear) {
                turnBody(yawTo(ddx, ddz), 10.0f);
                if (m.dragonPhaseTicks > 25) setPhase(7);
            } else if (m.dragonPhaseTicks >= 100) {
                if (hasPlayer && distanceSq <= 150.0 * 150.0 && std::abs(ddy) <= 10.0) {
                    m.dragonTargetX = px;
                    m.dragonTargetY = py + 0.5;
                    m.dragonTargetZ = pz;
                    setPhase(8);
                } else {
                    setPhase(4);
                }
            }
            break;
        }
        case 7: {  // SITTING_ATTACKING: the growl, 40 ticks, then the breath
            move = false;
            m.vx = m.vy = m.vz = 0.0;
            m.x = perchX;
            m.y = perchY;
            m.z = perchZ;
            if (m.dragonPhaseTicks == 1 && mobs.host_.sound) mobs.host_.sound("entity.ender_dragon.growl", m.x, m.y + 2.0, m.z, 2.5f, 0.8f + mobs.random() * 0.3f, true);
            if (m.dragonPhaseTicks >= 40) {
                ++m.dragonFlameCount;
                setPhase(5);
            }
            break;
        }
        case 8: {  // CHARGING_PLAYER: at where the player stood, and a blow when it gets there
            tx = m.dragonTargetX;
            ty = m.dragonTargetY;
            tz = m.dragonTargetZ;
            speed = 3.0;
            accel = 0.15;
            if (hasPlayer && playerDistanceSq() < 64.0 && m.attackCooldown <= 0) {
                m.attackCooldown = 40;
                if (mobs.host_.hurtPlayer) mobs.host_.hurtPlayer(scaleForDifficulty(10.0f, in.difficulty), m.x, m.z, 1.6f);
                if (mobs.host_.sound) mobs.host_.sound("entity.ender_dragon.growl", m.x, m.y, m.z, 5.0f, 0.8f + mobs.random() * 0.3f, true);
            }
            const double ddx = tx - m.x, ddy = ty - m.y, ddz = tz - m.z;
            if (ddx * ddx + ddy * ddy + ddz * ddz < 100.0 || m.dragonPhaseTicks > 200) setPhase(0);
            break;
        }
        case 9: {  // DYING: DragonDeathPhase flies down to the podium; at ten blocks it dies (health 0, the death tick goes on from there)
            if (m.health <= 0.0f) {
                move = false;
                m.vx = m.vy = m.vz = 0.0;
                break;
            }
            tx = perchX;
            ty = perchY;
            tz = perchZ;
            speed = 3.0;
            accel = 0.15;
            const double ddx = tx - m.x, ddy = ty - m.y, ddz = tz - m.z;
            if (ddx * ddx + ddy * ddy + ddz * ddz < 100.0) {
                m.health = 0.0f;
                m.deathTime = 0;
                m.vx = m.vy = m.vz = 0.0;
                move = false;
            }
            break;
        }
        default:
            setPhase(0);
            break;
        }
        if (move) {
            const double ddx = tx - m.x, ddy = ty - m.y, ddz = tz - m.z;
            const double length = std::sqrt(ddx * ddx + ddy * ddy + ddz * ddz);
            if (length > 0.05) {
                m.vx += (ddx / length * speed - m.vx) * accel;
                m.vy += (ddy / length * speed - m.vy) * accel;
                m.vz += (ddz / length * speed - m.vz) * accel;
            }
            const double horizontal = std::sqrt(m.vx * m.vx + m.vz * m.vz);
            if (horizontal > 0.05) turnBody(yawTo(m.vx, m.vz), m.dragonPhase == 8 || m.dragonPhase == 9 ? 12.0f : 6.0f);
            m.headPitch = std::clamp(static_cast<float>(-std::atan2(m.vy, std::max(horizontal, 0.05))) * kDegrees, -30.0f, 30.0f);
        } else if (m.dragonPhase >= 5 && m.dragonPhase <= 7) {
            m.headPitch = 0.0f;
        }
        if (m.age % 200 == 0 && m.dragonPhase != 9 && mobs.host_.sound) mobs.host_.sound("entity.ender_dragon.ambient", m.x, m.y, m.z, 5.0f, 1.0f, true);
    }

    // ---- the ones that fly ----
    void flyer() {
        const bool ghast = std::string(sp().id) == "ghast";
        const bool hunting = m.target != 0 || (in.playerTargetable && in.difficulty > 0 && distSq < static_cast<double>(sp().follow) * static_cast<double>(sp().follow) && canSeePlayer());
        if (hunting && in.playerTargetable && in.difficulty > 0) m.target = 1;
        else m.target = 0;
        // Where it drifts: a point round the player (or round itself), changed now and then (a blaze hovers about three blocks above the player's head height).
        if (--m.flyTimer <= 0 || (m.flyTargetX - m.x) * (m.flyTargetX - m.x) + (m.flyTargetZ - m.z) * (m.flyTargetZ - m.z) < 4.0) {
            m.flyTimer = 60 + mobs.randomInt(60);
            const double cx = m.target != 0 ? in.player[0] : m.x, cy = m.target != 0 ? in.player[1] : m.y, cz = m.target != 0 ? in.player[2] : m.z;
            const double a = static_cast<double>(mobs.random()) * 2.0 * kPi, r = ghast ? 12.0 + static_cast<double>(mobs.random()) * 8.0 : 4.0 + static_cast<double>(mobs.random()) * 4.0;
            m.flyTargetX = cx + std::cos(a) * r;
            m.flyTargetZ = cz + std::sin(a) * r;
            m.flyTargetY = cy + (ghast ? 6.0 + static_cast<double>(mobs.random()) * 6.0 : 1.0 + static_cast<double>(mobs.random()) * 3.0);
        }
        double tx = m.flyTargetX - m.x, ty = m.flyTargetY - m.y, tz = m.flyTargetZ - m.z;
        const double length = std::max(1.0e-6, std::sqrt(tx * tx + ty * ty + tz * tz));
        const double accel = ghast ? 0.05 : 0.04;
        m.vx += tx / length * accel;
        m.vy += ty / length * accel * 0.7;
        m.vz += tz / length * accel;
        const double speed = std::sqrt(m.vx * m.vx + m.vy * m.vy + m.vz * m.vz);
        const double limit = ghast ? 0.25 : 0.2;
        if (speed > limit) {
            m.vx *= limit / speed;
            m.vy *= limit / speed;
            m.vz *= limit / speed;
        }
        if (m.target != 0) {
            turnBody(yawTo(dx, dz), 20.0f);
            lookAt(in.player[0], in.playerEyeY, in.player[2]);
        } else if (speed > 0.02) {
            turnBody(yawTo(m.vx, m.vz), 10.0f);
        }
        if (m.target == 0 || !canSeePlayer()) {
            m.shootCooldown = std::max(m.shootCooldown, ghast ? -40 : 0);
            return;
        }
        const double dist = std::sqrt(distSq);
        if (ghast) {  // a long look, then a fireball: it charges for a second, shoots, and rests two
            if (dist > 64.0) return;
            ++m.shootCooldown;
            if (m.shootCooldown == 10 && mobs.host_.sound) mobs.host_.sound("entity.ghast.warn", m.x, m.y, m.z, 10.0f, 1.0f, true);
            if (m.shootCooldown >= 20) {
                m.shootCooldown = -40;
                const double vx = in.player[0] - m.x, vy = in.player[1] + 1.0 - (m.y + static_cast<double>(m.height) / 2.0), vz = in.player[2] - m.z;
                const double l = std::sqrt(vx * vx + vy * vy + vz * vz);
                mobs.shoot(Projectile::Kind::LargeFireball, m.x, m.y + static_cast<double>(m.height) / 2.0, m.z, vx / l * 1.0, vy / l * 1.0, vz / l * 1.0, 6.0f, m.id);
                if (mobs.host_.sound) mobs.host_.sound("entity.ghast.shoot", m.x, m.y, m.z, 10.0f, 1.0f, true);
            }
        } else {  // blaze: volleys of three small fireballs, a few seconds apart
            if (dist > 40.0) return;
            if (m.attackCooldown > 0) --m.attackCooldown;
            if (m.burst == 0 && m.attackCooldown <= 0) {
                m.burst = 3;
                m.attackCooldown = 100;
                m.shootCooldown = 0;
            }
            if (m.burst > 0 && --m.shootCooldown <= 0) {
                m.shootCooldown = 6;
                --m.burst;
                const double vx = in.player[0] - m.x, vy = in.player[1] + 0.5 - (m.y + static_cast<double>(m.height) / 2.0), vz = in.player[2] - m.z;
                const double l = std::sqrt(vx * vx + vy * vy + vz * vz);
                mobs.shoot(Projectile::Kind::SmallFireball, m.x, m.y + static_cast<double>(m.height) * 0.6, m.z, vx / l * 0.9, vy / l * 0.9, vz / l * 0.9, 5.0f, m.id);
                if (mobs.host_.sound) mobs.host_.sound("entity.blaze.shoot", m.x, m.y, m.z, 2.0f, (mobs.random() - mobs.random()) * 0.2f + 1.0f, true);
            }
        }
    }
};

// ---------------------------------------------------------------------------------------------------------------
// One tick of one mob

void Mobs::tickMob(Mob& m, const MobTick& in) {
    const Level& level = *in.level;
    m.xo = m.x;
    m.yo = m.y;
    m.zo = m.z;
    m.yawo = m.yaw;
    ++m.age;
    if (m.hurtTime > 0) --m.hurtTime;
    if (m.invulnerable > 0) --m.invulnerable;
    const MobSpecies& sp = *m.species;
    const bool flies = (sp.traits & kMobFlies) != 0;
    if ((sp.traits & kMobCrystal) != 0) return;  // (an end crystal hangs where it is until something hurts it)

    // ---- AgeableMob's age, and Animal's love ----
    // The age counts towards 0: a baby's up to being grown (twenty minutes), a parent's down through the five minutes it takes to be ready again. At 0
    // it has grown up, and its box is the species' again.
    if (m.growingAge != 0) {
        m.growingAge += m.growingAge < 0 ? 1 : -1;
        if (m.growingAge == 0) applyAgeSize(m);
    }
    if (m.growingAge != 0) m.love = 0;  // (Animal.aiStep: hearts are only for a grown animal that is not in a cooldown)
    if (m.love > 0) --m.love;           // (the hearts of the game are particles Falcon does not draw: the clock is what matters)

    if ((sp.traits & kMobDragon) != 0) {  // EnderDragon.tick: the wing beat (flapTime) is eased from oFlapTime each frame; a perched dragon beats slowly
        m.oFlapTime = m.flapTime;
        if (!m.dead()) {
            const bool perched = m.dragonPhase == 5 || m.dragonPhase == 6 || m.dragonPhase == 7;
            if (perched) {
                m.flapTime += 0.1f;
            } else {
                const double horizontal = std::sqrt(m.vx * m.vx + m.vz * m.vz);
                float beat = 0.2f / (static_cast<float>(horizontal) * 10.0f + 1.0f);
                beat *= static_cast<float>(std::pow(2.0, m.vy));
                m.flapTime += beat;
            }
        }
    }
    if (m.dead()) {  // the fall to its side: it lies there for a second, then it is gone
        if ((sp.traits & kMobDragon) != 0) {  // EnderDragon.tickDeath: 200 ticks rising, the death sound at the first, its experience in orbs over the last fifty
            ++m.deathTime;
            if (m.deathTime == 1 && host_.sound) host_.sound("entity.ender_dragon.death", m.x, m.y + 0.5, m.z, 5.0f, 1.0f, true);
            if (host_.addExperience) {
                if (m.deathTime > 150 && m.deathTime % 5 == 0) host_.addExperience(static_cast<int>(std::floor(static_cast<float>(m.dragonXp) * 0.08f)), m.x, m.y + 0.5, m.z);
                if (m.deathTime >= 200) host_.addExperience(static_cast<int>(std::floor(static_cast<float>(m.dragonXp) * 0.2f)), m.x, m.y + 0.5, m.z);
            }
            m.vx = m.vy = m.vz = 0.0;
            m.y += 0.1;
        } else {
            ++m.deathTime;
        }
        m.moveSpeed = 0.0f;
    } else {
        MobBrain brain(*this, m, in);
        m.moveSpeed = 0.0f;
        m.wantsJump = false;
        if (sp.kind == MobKind::Passive) brain.passive();
        else if ((sp.traits & kMobDragon) != 0) brain.dragon();
        else if (flies) brain.flyer();
        else brain.hostile();
        // Creeper: the fuse swells or calms; at 30 (a second and a half) it goes off. Creeper.explodeCreeper: power 3, and Explosion's hurt for the player and the mobs alike
        // ((impact² + impact) / 2 * 7 * power + 1 at the middle of the blast, nothing past six blocks); only the blocks themselves are held back by mobGriefing.
        if ((sp.traits & kMobCreeper) != 0) {
            m.fuse = std::clamp(m.fuse + m.fuseDir, 0, 30);
            if (m.fuse >= 30) {
                constexpr float kPower = 3.0f;
                constexpr double kReach = 6.0;
                const double ex = m.x, ey = m.y + static_cast<double>(m.height) / 2.0, ez = m.z;
                m.health = 0.0f;
                m.deathTime = 100;  // (gone at once)
                if (host_.explode && in.mobGriefing) host_.explode(ex, ey, ez, kPower);
                const auto blast = [&](double cx, double cy, double cz) {
                    const double bx = cx - ex, by = cy - ey, bz = cz - ez;
                    const double dist = std::sqrt(bx * bx + by * by + bz * bz);
                    if (dist >= kReach) return 0.0f;
                    const double impact = 1.0 - dist / kReach;
                    return static_cast<float>((impact * impact + impact) / 2.0 * 7.0 * static_cast<double>(kPower) + 1.0);
                };
                if (in.playerTargetable && host_.hurtPlayer) {
                    const float amount = blast(in.player[0], in.player[1] + static_cast<double>(in.playerHeight) / 2.0, in.player[2]);
                    if (amount > 0.0f) host_.hurtPlayer(amount, ex, ez, 0.4f);
                }
                // The other mobs near it are hurt by the explosion itself (BlockPhysics::explode, Explosion.hurtEntities, which asks the client for the
                // living things around): doing it here as well would hit each of them twice.
                return;
            }
        }
    }

    // ---- the world's effects ----
    const BlockRegistry& registry = blockRegistry();
    const Block atFeet = level.block(fl(m.x), fl(m.y + 0.1), fl(m.z));
    const Block atBody = level.block(fl(m.x), fl(m.y + static_cast<double>(m.height) * 0.5), fl(m.z));
    m.inWater = registry.state(atFeet).has(kStateWater);
    m.inLava = registry.state(atFeet).has(kStateLava) || registry.state(atBody).has(kStateLava);

    if (!m.dead()) {
        // Sheep: a shorn one grows its wool back after a while, and eats the grass it stands on to do it (EatBlockGoal and Sheep.eat's turning the grass
        // into dirt; Falcon checks what is under it instead of hunting for a grass block, and has its own timer for how long that takes).
        if (m.sheared && std::string_view(sp.id) == "sheep" && !m.baby()) {
            if (m.woolTimer > 0 && --m.woolTimer == 0) {
                const int gx = fl(m.x), gy = fl(m.y - 0.5), gz = fl(m.z);
                if (level.isLoaded(gx, gz) && std::string_view(registry.type(level.block(gx, gy, gz)).name) == "grass_block") {
                    const auto dirt = registry.find("dirt");
                    if (dirt && host_.setBlock) host_.setBlock(gx, gy, gz, *dirt);
                    m.sheared = false;
                } else {
                    m.woolTimer = 200 + randomInt(200);  // (no grass under it yet: it tries again later)
                }
            }
        }
        // (Every blow the world itself deals goes through the armour: `#minecraft:bypasses_armor` holds in_fire, on_fire, lava, fall and the void, and
        // an enderman's water is the game's magic, which armour does not stop either. Only what a player, a mob or an explosion does is absorbed.)
        const bool fireImmune = (sp.traits & kMobFireImmune) != 0;
        if (m.inLava && !fireImmune) {
            if (m.age % 10 == 0) hurt(m.id, 4.0f, m.x, m.z, 0.0f, false, /*bypassArmor=*/true);
            m.burn = 300;
        }
        if (m.burn > 0) {
            --m.burn;
            if (m.inWater) m.burn = 0;
            if (m.burn % 20 == 0 && !fireImmune) {
                m.invulnerable = 0;
                hurt(m.id, 1.0f, m.x, m.z, 0.0f, false, /*bypassArmor=*/true);
            }
        }
        if ((sp.traits & kMobBurnsInDaylight) != 0 && in.daylightBurns && isDay(in.dayTime) && !m.inWater && host_.light) {
            int sky = 0, block = 0;
            host_.light(fl(m.x), fl(m.y + static_cast<double>(m.height) - 0.1), fl(m.z), sky, block);
            if (sky >= 15) m.burn = std::max(m.burn, 160);  // (sunlight on its head: Zombie.isSunBurnTick)
        }
        if ((sp.traits & kMobHurtByWater) != 0 && m.inWater && m.age % 10 == 0) {
            hurt(m.id, 1.0f, m.x, m.z, 0.0f, false, /*bypassArmor=*/true);
            MobBrain brain(*this, m, in);
            (void)brain.teleportRandom();
        }
        if (m.y < static_cast<double>(kMinY) - 64.0) {
            m.invulnerable = 0;
            hurt(m.id, 4.0f, m.x, m.z, 0.0f, false, /*bypassArmor=*/true);
        }
        // Ambient sounds: LivingEntity ambient timer (one in a thousand a tick, once the counter is up).
        if (randomInt(1000) < m.ambientTimer++) {
            m.ambientTimer = -80;
            if (host_.sound) host_.sound(std::string("entity.") + sp.id + ".ambient", m.x, m.y + 0.5, m.z, 1.0f, 1.0f + (random() - random()) * 0.2f, sp.kind != MobKind::Passive);
        }
    }

    // ---- motion ----
    if ((sp.traits & kMobDragon) != 0) {  // (it flies through the blocks it meets; the dying one hangs there)
        if (m.dead()) m.vx = m.vy = m.vz = 0.0;
        m.x += m.vx;
        m.y += m.vy;
        m.z += m.vz;
    } else if (flies) {
        moveBody(level, m, m.vx, m.vy, m.vz, false);
        m.vx *= 0.91;
        m.vy *= 0.91;
        m.vz *= 0.91;
        if (m.dead()) m.vy -= 0.04;
    } else {
        const double yawRad = static_cast<double>(m.yaw) / static_cast<double>(kDegrees);
        const double fx = -std::sin(yawRad), fz = std::cos(yawRad);
        // FloatGoal: an animal in water with its eyes under it paddles up, so it rises to the surface and bobs there instead of walking about the sea floor
        // (the paddling is the jump the game's goal asks for, and the water's own drag and -0.02 below turn it into the bobbing).
        const bool eyesUnderWater =
            m.inWater && registry.state(level.block(fl(m.x), fl(m.y + static_cast<double>(m.height) * 0.85), fl(m.z))).has(kStateWater);
        if (m.inWater && (m.wantsJump || eyesUnderWater)) {
            m.vy += 0.04;  // FloatGoal / JumpControl: it paddles up
        } else if (m.wantsJump && m.onGround) {
            m.vy = 0.42 * static_cast<double>(registry.state(level.block(fl(m.x), fl(m.y - 0.5), fl(m.z))).jumpFactor);
        }
        if ((sp.traits & kMobClimbs) != 0 && m.horizontalCollision && m.target != 0) m.vy = std::max(m.vy, 0.2);  // a spider climbs a wall
        const float speed = m.speedValue() * m.moveSpeed;
        // What a walking mob pushes itself with: Mob.setSpeed makes its forward input its speed too, and the input is 0.98 of that, so it speeds up by its speed times itself (a player's
        // input is 1, so a player speeds up by the speed alone): a zombie (0.23) walks at about 2.3 blocks a second, a panicking pig at about 4.
        const double input = static_cast<double>(speed) * 0.98;
        if (m.inWater) {
            if (m.moveSpeed > 0.0f) { m.vx += fx * 0.02 * input; m.vz += fz * 0.02 * input; }
            if (m.moveSpeed > 0.0f && m.horizontalCollision) m.vy += 0.04;
            moveBody(level, m, m.vx, m.vy, m.vz, true);
            m.vx *= 0.8;
            m.vz *= 0.8;
            m.vy = m.vy * 0.8 - 0.02;
            m.fallDistance = 0.0;
        } else if (m.inLava) {
            if (m.moveSpeed > 0.0f) { m.vx += fx * 0.02 * input; m.vz += fz * 0.02 * input; }
            moveBody(level, m, m.vx, m.vy, m.vz, true);
            m.vx *= 0.5;
            m.vz *= 0.5;
            m.vy = m.vy * 0.5 - 0.02;
            m.fallDistance = 0.0;
        } else {
            const float blockFriction = m.onGround ? registry.state(level.block(fl(m.x), fl(m.y - 0.500001), fl(m.z))).friction : 1.0f;
            const double friction = static_cast<double>(blockFriction) * 0.91;
            // On slippery ground (more than 0.6) the speed is cut by the cube of the BLOCK's friction (not of the block's times 0.91); in the air 0.02.
            const double groundSpeed = blockFriction > 0.6f ? static_cast<double>(speed) * (0.21600002 / (static_cast<double>(blockFriction) * blockFriction * blockFriction)) : static_cast<double>(speed);
            const double accel = (m.onGround ? groundSpeed : 0.02) * input;
            m.vx += fx * accel;
            m.vz += fz * accel;
            const bool wasGround = m.onGround;
            moveBody(level, m, m.vx, m.vy, m.vz, true);
            if (m.onGround && !wasGround) {  // landed: the fall is paid for
                const double fall = m.fallDistance;
                if (fall > 3.0 && (sp.traits & kMobNoFallDamage) == 0 && !m.dead()) {
                    m.invulnerable = 0;
                    hurt(m.id, static_cast<float>(std::ceil(fall - 3.0)), m.x, m.z, 0.0f, false, /*bypassArmor=*/true);
                }
            }
            if (m.onGround) m.fallDistance = 0.0;
            m.vy = (m.vy - 0.08) * 0.98;
            if ((sp.traits & kMobSlowFall) != 0 && m.vy < -0.1) m.vy = -0.1;  // a chicken flaps
            m.vx *= friction;
            m.vz *= friction;
        }
        // (A path the mob cannot walk — a wall it did not know about — is given up in follow(), as PathNavigation.doStuckDetection does.)
    }

    // ---- looks ----
    // The body turns to face where it is going; the head's turn pulls the body round when it is beyond 75 degrees (kept by lookAt).
    const double travelled = std::sqrt((m.x - m.xo) * (m.x - m.xo) + (m.z - m.zo) * (m.z - m.zo));
    m.limbSpeedO = m.limbSpeed;
    m.limbPosO = m.limbPos;
    m.limbSpeed += (std::min(static_cast<float>(travelled) * 4.0f, 1.0f) - m.limbSpeed) * 0.4f;
    m.limbPos += m.limbSpeed;
    // Footsteps: every 1.7 blocks or so (Entity.walkDist and nextStep).
    if (!m.dead() && m.onGround && !m.inWater && travelled > 0.0) {
        m.stepDist += travelled;
        if (m.stepDist > 1.7) {
            m.stepDist = 0.0;
            if (host_.sound) host_.sound(std::string("entity.") + sp.id + ".step", m.x, m.y, m.z, 0.15f, 1.0f, sp.kind != MobKind::Passive);
        }
    }

    if (m.trader) tickVillager(m, in);
}

// ---------------------------------------------------------------------------------------------------------------
// The villagers' jobs

// Whether another live villager already works at this block (the POI claim: one job site, one villager).
bool Mobs::workstationClaimed(int selfId, const std::array<int, 3>& pos) const {
    for (const Mob& other : mobs_) {
        if (other.id == selfId || other.dead() || !other.trader) continue;
        if (other.trader->workstation == pos) return true;
    }
    return false;
}

// Villager.updateTrades: the offers of one level of its profession, drawn from the game's trade sets, added to the ones it already makes.
bool Mobs::addTrades(Mob& m, int level, const MobTick& in) {
    if (in.trades == nullptr || !m.trader || m.trader->profession.empty()) return false;
    std::vector<MerchantOffer> offers = in.trades->rollOffers(m.trader->profession, level, tradeRng_, in.enchantments);
    if (offers.empty()) return false;
    m.trader->offers.insert(m.trader->offers.end(), std::make_move_iterator(offers.begin()), std::make_move_iterator(offers.end()));
    return true;
}

// The job of a villager, once a second: a free workstation within sixteen blocks gives it a profession and the two offers of a novice
// (Villager.assignProfessionWhenSpawned and the "acquire_job" behaviour, PoiManager's sixteen-block search); a workstation that is gone takes
// the job and its offers away; and a used-up offer comes back twice a day (Villager.restock, its restock timer and its two a day).
void Mobs::tickVillager(Mob& m, const MobTick& in) {
    if (!m.trader || in.level == nullptr || m.dead()) return;
    VillagerTrader& trader = *m.trader;
    const Level& level = *in.level;
    const bool check = m.age % 20 == 0;

    if (check && trader.profession.empty() && in.trades != nullptr) {
        const int bx = fl(m.x), by = fl(m.y), bz = fl(m.z);
        std::array<int, 3> best{-1, -1, -1};
        std::string profession;
        int bestDistance = std::numeric_limits<int>::max();
        for (int dy = -4; dy <= 3; ++dy) {
            for (int dz = -16; dz <= 16; ++dz) {
                for (int dx = -16; dx <= 16; ++dx) {
                    const int distance = dx * dx + dz * dz;
                    if (distance > 16 * 16 || distance >= bestDistance) continue;
                    if (!level.isLoaded(bx + dx, bz + dz)) continue;
                    const Block block = level.block(bx + dx, by + dy, bz + dz);
                    const char* job = professionOfWorkstation(blockRegistry().type(block).name);
                    if (job == nullptr || *job == '\0') continue;
                    const std::array<int, 3> pos{bx + dx, by + dy, bz + dz};
                    if (workstationClaimed(m.id, pos)) continue;
                    best = pos;
                    bestDistance = distance;
                    profession = job;
                }
            }
        }
        if (best[0] >= 0 && !profession.empty()) {  // a free job site: it takes the profession the block gives, and becomes a novice
            trader.workstation = best;
            trader.profession = profession;
            trader.level = 1;
            trader.xp = 0;
            trader.offers.clear();
            addTrades(m, 1, in);
            falcon::log::line("villager #%d took the job of %s at %d %d %d\n", m.id, profession.c_str(), best[0], best[1], best[2]);
        }
    }

    if (check && !trader.profession.empty() && trader.workstation[0] >= 0) {  // the job site is still there, and still the same job
        const std::array<int, 3> pos = trader.workstation;
        if (level.isLoaded(pos[0], pos[2])) {
            const char* job = professionOfWorkstation(blockRegistry().type(level.block(pos[0], pos[1], pos[2])).name);
            if (job == nullptr || *job == '\0' || trader.profession != job) {  // Villager loses its job when its workstation is gone
                falcon::log::line("villager #%d lost the job of %s\n", m.id, trader.profession.c_str());
                trader.profession.clear();
                trader.level = 0;
                trader.xp = 0;
                trader.workstation = {-1, -1, -1};
                trader.offers.clear();
            }
        }
    }

    if (trader.offers.empty()) return;
    // Restock: twice a day, 2400 ticks apart, and only when something has been used (Villager.shouldRestock / restock).
    const int day = static_cast<int>(in.gameTime / 24000);
    if (trader.lastRestockDay != day) {
        trader.lastRestockDay = day;
        trader.restocksToday = 0;
    }
    if (trader.restocksToday >= 2 || in.gameTime - trader.lastRestock < 2400) return;
    const bool used = std::any_of(trader.offers.begin(), trader.offers.end(), [](const MerchantOffer& offer) { return offer.uses > 0; });
    if (!used) return;
    for (MerchantOffer& offer : trader.offers) offer.resetUses();
    ++trader.restocksToday;
    trader.lastRestock = static_cast<int>(in.gameTime);
    falcon::log::line("villager #%d restocked (%d of 2 today)\n", m.id, trader.restocksToday);
}

// ---------------------------------------------------------------------------------------------------------------
// Shots

void Mobs::shoot(Projectile::Kind kind, double x, double y, double z, double vx, double vy, double vz, float damage, int ownerId, int warmup) {
    Projectile p;
    p.kind = kind;
    p.id = nextId_++;
    p.x = p.xo = x;
    p.y = p.yo = y;
    p.z = p.zo = z;
    p.vx = vx;
    p.vy = vy;
    p.vz = vz;
    p.damage = damage;
    p.ownerId = ownerId;
    p.warmup = warmup;
    shots_.push_back(p);
}

void Mobs::tickShots(const MobTick& in) {
    const Level& level = *in.level;
    for (Projectile& p : shots_) {
        const int pcx = chunkOf(fl(p.x));
        const int pcz = chunkOf(fl(p.z));
        if (in.isChunkRendered && !in.isChunkRendered(pcx, pcz)) {
            p.age = 10000;
            continue;
        }
        p.xo = p.x;
        p.yo = p.y;
        p.zo = p.z;
        ++p.age;
        if (p.kind == Projectile::Kind::Fangs) {
            // EvokerFangs.tick: it stands where it was raised, bites eight ticks after coming up, and is gone twelve ticks after that. The bite is a
            // box of its own against the player's, six damage scaled by the difficulty (EvokerFangs.damage), and a shout.
            if (p.age == p.warmup + 8) {
                if (mobLogEnabled()) falcon::log::line("mob: a fang bites at %.2f %.2f %.2f\n", p.x, p.y, p.z);
                const double half = 0.5 + static_cast<double>(in.playerWidth) / 2.0;
                if (in.playerTargetable && std::abs(p.x - in.player[0]) < half && std::abs(p.z - in.player[2]) < half && in.player[1] < p.y + 1.5 &&
                    in.player[1] + static_cast<double>(in.playerHeight) > p.y) {
                    if (host_.hurtPlayer) host_.hurtPlayer(scaleForDifficulty(p.damage, in.difficulty), p.x, p.z, 0.5f);
                    if (host_.sound) host_.sound("entity.evoker_fangs.attack", p.x, p.y + 0.2, p.z, 1.0f, 1.0f, true);
                }
            }
            if (p.age > p.warmup + 20) p.age = 100000;
            continue;
        }
        if (p.kind == Projectile::Kind::Arrow && p.stuck > 0) {
            ++p.stuck;
            continue;
        }
        // Two half steps, so a fast arrow does not jump through a wall.
        bool hitBlock = false;
        int hitX = 0, hitY = 0, hitZ = 0;  // (the block, once one is met: the arrow is backed out of it below)
        for (int step = 0; step < 2 && !hitBlock; ++step) {
            p.x += p.vx / 2.0;
            p.y += p.vy / 2.0;
            p.z += p.vz / 2.0;
            if (mobBlocks(level.block(fl(p.x), fl(p.y), fl(p.z)))) {
                hitBlock = true;
                hitX = fl(p.x);
                hitY = fl(p.y);
                hitZ = fl(p.z);
                p.x -= p.vx / 2.0;
                p.y -= p.vy / 2.0;
                p.z -= p.vz / 2.0;
            }
        }
        // TargetBlock.onProjectileHit: the block it came to, the face it struck (it was flying along the axis of that face), and the point of
        // the hit -- the arrow's own, just short of the block again, which is the point TargetBlock reads its strength from.
        if (hitBlock && host_.projectileHitBlock) {
            const double ax = std::fabs(p.vx), ay = std::fabs(p.vy), az = std::fabs(p.vz);
            const int face = ax >= ay && ax >= az ? (p.vx > 0.0 ? 1 : 0) : ay >= az ? (p.vy > 0.0 ? 3 : 2) : (p.vz > 0.0 ? 5 : 4);
            host_.projectileHitBlock(hitX, hitY, hitZ, face, p.x, p.y, p.z, p.kind == Projectile::Kind::Arrow);
        }
        // The player's own arrow (projectiles::kPlayerOwner, a negative id): what it meets is a mob, and the blow counts as the player's
        // (Mobs::hurt's byPlayer, so a kill drops its loot and pays its experience exactly as a blow by hand does). A piercing arrow goes
        // through the body and on to the next.
        if (p.ownerId < 0) {
            const Aabb point{p.x - 0.25, p.y - 0.25, p.z - 0.25, p.x + 0.25, p.y + 0.25, p.z + 0.25};
            for (Mob& m : mobs_) {
                if (m.dead() || !point.intersects(m.box())) continue;
                // AbstractArrow.onHitEntity: the damage is the arrow's own base damage times the speed it still has, and a critical arrow
                // (a full draw) gains a random part of half of it again.
                const double speed = std::sqrt(p.vx * p.vx + p.vy * p.vy + p.vz * p.vz);
                float amount = static_cast<float>(std::ceil(speed * static_cast<double>(p.damage)));
                if (p.crit) amount += static_cast<float>(randomInt(static_cast<int>(amount) / 2 + 2));
                hurt(m.id, amount, p.x - p.vx, p.z - p.vz, 0.4f + p.knockback, /*byPlayer=*/true);
                if (p.flame) m.burn = std::max(m.burn, 100);  // (flame: four seconds alight, as fire aspect's own)
                if (host_.sound) host_.sound("entity.arrow.hit_player", p.x, p.y, p.z, 1.0f, 1.2f / (random() * 0.2f + 0.9f), true);
                if (p.pierce > 0) {
                    --p.pierce;
                    continue;  // (through it, to the next body)
                }
                p.age = 100000;  // (gone)
                break;
            }
            if (p.age > 600) continue;
        }
        // The player: the arrow's point within the box (a little larger than it).
        if (in.playerTargetable && p.ownerId >= 0) {
            const double hw = static_cast<double>(in.playerWidth) / 2.0 + 0.2;
            if (std::abs(p.x - in.player[0]) < hw && std::abs(p.z - in.player[2]) < hw && p.y > in.player[1] - 0.2 && p.y < in.player[1] + static_cast<double>(in.playerHeight) + 0.2) {
                if (p.kind == Projectile::Kind::Arrow) {
                    const double speed = std::sqrt(p.vx * p.vx + p.vy * p.vy + p.vz * p.vz);
                    const float amount = static_cast<float>(std::ceil(speed * static_cast<double>(p.damage)));
                    if (host_.hurtPlayer) host_.hurtPlayer(scaleForDifficulty(amount, in.difficulty), p.x - p.vx, p.z - p.vz, 0.1f);
                    p.age = 100000;  // (gone)
                    if (host_.sound) host_.sound("entity.arrow.hit_player", in.player[0], in.player[1], in.player[2], 1.0f, 1.0f, true);
                } else if (p.kind == Projectile::Kind::SmallFireball) {
                    if (host_.hurtPlayer) host_.hurtPlayer(scaleForDifficulty(p.damage, in.difficulty), p.x - p.vx, p.z - p.vz, 0.2f);
                    if (host_.burnPlayer) host_.burnPlayer(100);
                    p.age = 100000;
                } else {
                    hitBlock = true;  // a ghast's fireball goes off on the player
                }
                continue;
            }
        }
        if (hitBlock) {
            if (p.kind == Projectile::Kind::Arrow) {
                p.stuck = 1;
                p.vx = p.vy = p.vz = 0.0;
                if (host_.sound) host_.sound("entity.arrow.hit", p.x, p.y, p.z, 1.0f, 1.2f / (random() * 0.2f + 0.9f), true);
            } else if (p.kind == Projectile::Kind::LargeFireball) {
                if (host_.explode) host_.explode(p.x, p.y, p.z, 1.0f);
                p.age = 100000;
            } else {
                p.age = 100000;  // (a small fireball sets fire to what it hits: no fire is lit yet)
            }
            continue;
        }
        if (p.kind == Projectile::Kind::Arrow) {
            const bool wet = blockRegistry().state(level.block(fl(p.x), fl(p.y), fl(p.z))).has(kStateWater);
            const double drag = wet ? 0.6 : 0.99;
            p.vx *= drag;
            p.vy = p.vy * drag - 0.05;
            p.vz *= drag;
        }
    }
    shots_.erase(std::remove_if(shots_.begin(), shots_.end(),
                                [](const Projectile& p) { return p.age > 600 || (p.kind == Projectile::Kind::Arrow && p.stuck > 1200); }),
                 shots_.end());
}

// ---------------------------------------------------------------------------------------------------------------

void Mobs::tick(const MobTick& in) {
    if (in.level == nullptr) return;
    if (kitDifficultyOverride() < 0) kitDifficulty_ = in.difficulty;  // (a mob spawned between ticks is equipped at the world's difficulty)
    ++tickCount_;
    pathBudget_ = 3;
    openTestPack(in);
    for (Mob& m : mobs_) {
        const int mcx = chunkOf(fl(m.x));
        const int mcz = chunkOf(fl(m.z));
        if (in.isChunkRendered && !in.isChunkRendered(mcx, mcz)) continue;
        if (!in.level->isLoaded(fl(m.x), fl(m.z))) continue;  // (frozen where nothing is loaded)
        const double dx = m.x - in.player[0], dz = m.z - in.player[2];
        // Entity.tickInChunk: a mob lives in the loaded chunks, but its AI and physics only run within the simulation distance of the
        // player (the server sends mobs beyond it too, frozen; the game keeps passive animals the same way).
        const int tickChunks = in.simulationDistance > 0 ? in.simulationDistance : in.renderDistance;
        const double maxTickDist = tickChunks > 0 ? static_cast<double>(tickChunks) * 16.0 : 128.0;
        // The Ender Dragon is the boss of the arena: it ticks with its loaded chunk wherever its fight is, as the game's boss keeps to its own chunk ticket.
        if ((m.species->traits & kMobDragon) == 0 && dx * dx + dz * dz > maxTickDist * maxTickDist) continue;
        tickMob(m, in);
    }
    finishBirths();  // (Animal.spawnChildFromBreeding's baby: a new mob goes in once every one of them has thought this tick)
    tickShots(in);
    despawn(in);
    mobs_.erase(std::remove_if(mobs_.begin(), mobs_.end(), [](const Mob& m) { return m.dead() && m.deathTime >= ((m.species->traits & kMobDragon) != 0 ? 200 : 20); }), mobs_.end());
    if (in.difficulty == 0) {  // peaceful: the hostile ones are gone (not the Ender Dragon or its crystals: the boss fight is not a natural monster)
        mobs_.erase(std::remove_if(mobs_.begin(), mobs_.end(),
                                   [](const Mob& m) {
                                       return m.species->kind == MobKind::Hostile && (m.species->traits & (kMobDragon | kMobCrystal)) == 0;
                                   }),
                    mobs_.end());
    }
    naturalSpawning(in);
    populateChunks(in);
}

// ---------------------------------------------------------------------------------------------------------------
// A test aid

// FALCON_TEST_MOB_PACK="zombie,husk,evoker": a row of real mobs three blocks in front of the player, a little apart, put down on the first tick
// (a scripted capture cannot type /summon, and what a mob is rolled to wear is what a picture of it is for; FALCON_TEST_MOB_KIT below says at what
// difficulty that roll happens). Nothing is done for a species the table does not have.
void Mobs::openTestPack(const MobTick& in) {
    static const char* const list = std::getenv("FALCON_TEST_MOB_PACK");
    static bool done = false;
    if (list == nullptr || done) return;
    done = true;
    const double yaw = static_cast<double>(in.playerYaw) / static_cast<double>(kDegrees);
    const double fx = -std::sin(yaw), fz = std::cos(yaw);  // where the player looks
    const double sx = fz, sz = -fx;                        // and the row's own direction, across it
    std::string rest(list);
    int index = 0;
    while (!rest.empty()) {
        const std::size_t comma = rest.find(',');
        const std::string name = rest.substr(0, comma);
        rest = comma == std::string::npos ? std::string() : rest.substr(comma + 1);
        if (name.empty()) continue;
        const double across = static_cast<double>(index) * 1.2;
        const double x = in.player[0] + fx * 3.0 + sx * across, z = in.player[2] + fz * 3.0 + sz * across;
        ++index;
        if (Mob* mob = spawn(name, x, in.player[1] + 0.1, z, /*persistent=*/true); mob != nullptr) {
            mob->yaw = mob->yawo = in.playerYaw + 180.0f;  // (it looks at the player)
            falcon::log::line("FALCON_TEST_MOB_PACK: %s #%d at %.1f %.1f %.1f\n", mob->species->id, mob->id, mob->x, mob->y, mob->z);
        } else {
            falcon::log::line("FALCON_TEST_MOB_PACK: no mob called '%s'\n", name.c_str());
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Saving

NbtTag Mobs::toNbt() const {
    NbtTag root = NbtTag::compound();
    std::vector<NbtTag> list;
    const auto dbl = [](double v) {
        NbtTag t;
        t.type = NbtTag::Type::Double;
        t.real = v;
        return t;
    };
    const auto flt = [](double v) {
        NbtTag t;
        t.type = NbtTag::Type::Float;
        t.real = v;
        return t;
    };
    for (const Mob& m : mobs_) {
        if (m.dead()) continue;
        NbtTag t = NbtTag::compound();
        t.put("id", NbtTag::ofString(m.species->id));
        t.put("x", dbl(m.x)).put("y", dbl(m.y)).put("z", dbl(m.z));
        t.put("yaw", flt(static_cast<double>(m.yaw)));
        t.put("health", flt(static_cast<double>(m.health)));
        t.put("persistent", NbtTag::ofBool(m.persistent));
        t.put("burn", NbtTag::ofInteger(NbtTag::Type::Int, m.burn));
        t.put("angry", NbtTag::ofInteger(NbtTag::Type::Int, m.angry));
        // The animals: AgeableMob's age (a baby's is negative), Animal's love, TamableAnimal's taming and sitting, and what a sheep or a collar was dyed
        // (the game's own tag names: Age, InLove, Tame, Sitting, CollarColor, Color, Sheared).
        t.put("Age", NbtTag::ofInteger(NbtTag::Type::Int, m.growingAge));
        t.put("InLove", NbtTag::ofInteger(NbtTag::Type::Int, m.love));
        t.put("Tame", NbtTag::ofBool(m.tamed));
        t.put("Sitting", NbtTag::ofBool(m.sitting));
        t.put("CollarColor", NbtTag::ofInteger(NbtTag::Type::Int, m.collarColor));
        t.put("Color", NbtTag::ofInteger(NbtTag::Type::Int, m.woolColor));
        t.put("Sheared", NbtTag::ofBool(m.sheared));
        if (m.baseSpeed > 0.0f) t.put("SpeedAttr", flt(static_cast<double>(m.baseSpeed)));
        if (m.baseHealth > 0.0f) t.put("HealthAttr", flt(static_cast<double>(m.baseHealth)));
        {  // what it wears and holds (Mob's own tags: HandItems and ArmorItems, CanPickUpLoot, and the drop chance of every slot the game keeps)
            NbtTag kit = NbtTag::compound();
            for (std::size_t slot = 0; slot < static_cast<std::size_t>(kMobSlotCount); ++slot) {
                if (m.equipment[slot].isEmpty()) continue;
                kit.put("slot" + std::to_string(slot), stackToNbt(m.equipment[slot]));
                kit.put("drop" + std::to_string(slot), flt(static_cast<double>(m.equipmentDropChance[slot])));
            }
            if (m.canPickUpLoot) kit.put("canPickUpLoot", NbtTag::ofBool(true));
            if (!kit.fields.empty()) t.put("equipment", std::move(kit));
        }
        if ((m.species->traits & kMobDragon) != 0) {  // EnderDragon's own tags: DragonPhase, sitting_damage_received, and the wing beat
            t.put("DragonPhase", NbtTag::ofInteger(NbtTag::Type::Int, m.dragonPhase));
            t.put("DragonPhaseTicks", NbtTag::ofInteger(NbtTag::Type::Int, m.dragonPhaseTicks));
            t.put("DragonFlameCount", NbtTag::ofInteger(NbtTag::Type::Int, m.dragonFlameCount));
            t.put("DragonXp", NbtTag::ofInteger(NbtTag::Type::Int, m.dragonXp));
            t.put("sitting_damage_received", flt(static_cast<double>(m.sittingDamageReceived)));
            t.put("FlapTime", flt(static_cast<double>(m.flapTime)));
            if (m.dragonPhase == 8) t.put("DragonTarget", NbtTag::ofList(std::vector<NbtTag>{dbl(m.dragonTargetX), dbl(m.dragonTargetY), dbl(m.dragonTargetZ)}));
        }
        if (m.trader) {  // a villager's job, its experience, its job site and its offers (Villager's own NBT: Profession, Xp, Offers)
            const VillagerTrader& trader = *m.trader;
            NbtTag job = NbtTag::compound();
            if (!trader.profession.empty()) job.put("profession", NbtTag::ofString(trader.profession));
            job.put("level", NbtTag::ofInteger(NbtTag::Type::Int, trader.level)).put("xp", NbtTag::ofInteger(NbtTag::Type::Int, trader.xp));
            if (trader.workstation[0] >= 0) {
                NbtTag site;
                site.type = NbtTag::Type::IntArray;
                for (const int part : trader.workstation) site.numbers.push_back(part);
                job.put("workstation", std::move(site));
            }
            std::vector<NbtTag> offers;
            for (const MerchantOffer& offer : trader.offers) {
                NbtTag o = NbtTag::compound();
                o.put("a", stackToNbt(offer.costA)).put("b", stackToNbt(offer.costB)).put("result", stackToNbt(offer.result));
                o.put("uses", NbtTag::ofInteger(NbtTag::Type::Int, offer.uses)).put("maxUses", NbtTag::ofInteger(NbtTag::Type::Int, offer.maxUses));
                o.put("xp", NbtTag::ofInteger(NbtTag::Type::Int, offer.xp)).put("demand", NbtTag::ofInteger(NbtTag::Type::Int, offer.demand));
                o.put("price", flt(static_cast<double>(offer.priceMultiplier)));
                o.put("special", NbtTag::ofInteger(NbtTag::Type::Int, offer.specialPriceDiff)).put("rewardExp", NbtTag::ofBool(offer.rewardExp));
                offers.push_back(std::move(o));
            }
            if (!offers.empty()) job.put("offers", NbtTag::ofList(std::move(offers)));
            job.put("restocksToday", NbtTag::ofInteger(NbtTag::Type::Int, trader.restocksToday));
            job.put("lastRestock", NbtTag::ofInteger(NbtTag::Type::Int, trader.lastRestock));
            job.put("lastRestockDay", NbtTag::ofInteger(NbtTag::Type::Int, trader.lastRestockDay));
            t.put("trader", std::move(job));
        }
        list.push_back(std::move(t));
    }
    if (!list.empty()) root.put("mobs", NbtTag::ofList(std::move(list)));
    NbtTag chunks;
    chunks.type = NbtTag::Type::IntArray;
    for (const auto& c : populated_) {
        chunks.numbers.push_back(c.first);
        chunks.numbers.push_back(c.second);
    }
    root.put("populated", std::move(chunks));
    return root;
}

void Mobs::fromNbt(const NbtTag& tag) {
    mobs_.clear();
    populated_.clear();
    if (const NbtTag* list = tag.get("mobs"); list != nullptr) {
        for (const NbtTag& t : list->items) {
            Mob* m = spawn(t.getString("id"), t.getDouble("x"), t.getDouble("y"), t.getDouble("z"), t.getBool("persistent"));
            if (m == nullptr) continue;
            m->yaw = m->yawo = static_cast<float>(t.getDouble("yaw"));
            m->burn = static_cast<int>(t.getInt("burn"));
            m->angry = static_cast<int>(t.getInt("angry"));
            m->growingAge = std::clamp(static_cast<int>(t.getInt("Age")), kAnimalBabyAge, kAnimalBreedCooldown);
            m->love = std::max(0, static_cast<int>(t.getInt("InLove")));
            m->tamed = t.getBool("Tame");
            m->sitting = t.getBool("Sitting");
            m->collarColor = std::clamp(static_cast<int>(t.getInt("CollarColor", kWolfCollarRed)), 0, static_cast<int>(kAnimalDyes.size()) - 1);
            m->woolColor = std::clamp(static_cast<int>(t.getInt("Color")), 0, static_cast<int>(kAnimalDyes.size()) - 1);
            m->sheared = t.getBool("Sheared");
            if (m->sheared) m->woolTimer = kSheepRegrowTicks / 2;
            m->baseSpeed = static_cast<float>(t.getDouble("SpeedAttr"));
            m->baseHealth = static_cast<float>(t.getDouble("HealthAttr"));
            // What it wears and holds, as it was saved: the kit a loaded mob has is the saved one (the roll at spawn is overwritten, as the game's
            // own NBT overwrites the equipment of a mob it reads), so a zombie in an iron helmet does not come back in leather.
            m->equipment = {};
            m->equipmentDropChance = {{0.085f, 0.085f, 0.085f, 0.085f, 0.085f}};
            m->canPickUpLoot = false;
            if (const NbtTag* kit = t.get("equipment"); kit != nullptr && kit->type == NbtTag::Type::Compound) {
                for (std::size_t slot = 0; slot < static_cast<std::size_t>(kMobSlotCount); ++slot) {
                    const std::string name = "slot" + std::to_string(slot);
                    if (const NbtTag* stack = kit->get(name); stack != nullptr) m->equipment[slot] = stackFromNbt(*stack);
                    m->equipmentDropChance[slot] = static_cast<float>(kit->getDouble("drop" + std::to_string(slot), 0.085));
                }
                m->canPickUpLoot = kit->getBool("canPickUpLoot");
            }
            m->health = std::min(static_cast<float>(t.getDouble("health", static_cast<double>(m->health))), m->healthValue());
            applyAgeSize(*m);  // (a baby's box is half its species' again)
            if ((m->species->traits & kMobDragon) != 0) {
                m->dragonPhase = std::clamp(static_cast<int>(t.getInt("DragonPhase")), 0, 9);
                m->dragonPhaseTicks = static_cast<int>(t.getInt("DragonPhaseTicks"));
                m->dragonFlameCount = static_cast<int>(t.getInt("DragonFlameCount"));
                m->dragonXp = static_cast<int>(t.getInt("DragonXp", 12000));
                m->sittingDamageReceived = static_cast<float>(t.getDouble("sitting_damage_received"));
                m->flapTime = m->oFlapTime = static_cast<float>(t.getDouble("FlapTime"));
                m->dragonCrystalId = -1;
                if (const NbtTag* target = t.get("DragonTarget"); target != nullptr && target->items.size() == 3) {
                    m->dragonTargetX = target->items[0].real;
                    m->dragonTargetY = target->items[1].real;
                    m->dragonTargetZ = target->items[2].real;
                }
            }
            const NbtTag* job = t.get("trader");
            if (job == nullptr || job->type != NbtTag::Type::Compound || !m->trader) continue;
            VillagerTrader& trader = *m->trader;
            trader.profession = job->getString("profession");
            trader.level = static_cast<int>(job->getInt("level"));
            trader.xp = static_cast<int>(job->getInt("xp"));
            trader.restocksToday = static_cast<int>(job->getInt("restocksToday"));
            trader.lastRestock = static_cast<int>(job->getInt("lastRestock"));
            trader.lastRestockDay = static_cast<int>(job->getInt("lastRestockDay", -1));
            trader.workstation = {-1, -1, -1};
            if (const NbtTag* site = job->get("workstation"); site != nullptr && site->numbers.size() == 3) {
                trader.workstation = {static_cast<int>(site->numbers[0]), static_cast<int>(site->numbers[1]), static_cast<int>(site->numbers[2])};
            }
            trader.offers.clear();
            if (const NbtTag* offers = job->get("offers"); offers != nullptr) {
                for (const NbtTag& o : offers->items) {
                    MerchantOffer offer;
                    if (const NbtTag* a = o.get("a")) offer.costA = stackFromNbt(*a);
                    if (const NbtTag* b = o.get("b")) offer.costB = stackFromNbt(*b);
                    if (const NbtTag* result = o.get("result")) offer.result = stackFromNbt(*result);
                    if (offer.result.isEmpty()) continue;  // (an item this game does not know any more)
                    offer.uses = static_cast<int>(o.getInt("uses"));
                    offer.maxUses = static_cast<int>(o.getInt("maxUses", 1));
                    offer.xp = static_cast<int>(o.getInt("xp"));
                    offer.demand = static_cast<int>(o.getInt("demand"));
                    offer.specialPriceDiff = static_cast<int>(o.getInt("special"));
                    offer.priceMultiplier = static_cast<float>(o.getDouble("price"));
                    offer.rewardExp = o.getBool("rewardExp", true);
                    trader.offers.push_back(std::move(offer));
                }
            }
        }
    }
    if (const NbtTag* chunks = tag.get("populated"); chunks != nullptr) {
        for (std::size_t i = 0; i + 1 < chunks->numbers.size(); i += 2) populated_.emplace(static_cast<int>(chunks->numbers[i]), static_cast<int>(chunks->numbers[i + 1]));
    }
}

}  // namespace falcon
