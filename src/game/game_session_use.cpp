#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/world/potions.hpp"
#include "falcon/world/projectile_rules.hpp"

#include <algorithm>
#include <cmath>

// GameSession: using an item that takes time: the use starts with the click and ends when the key is let go, the hotbar slot is
// changed or the time runs out (starting, updating and finishing the use of an item, with what each item can be used for). A meal is
// eaten by completeUsingItem; a bow, a crossbow, a trident and a shield are the same use state (Item.getUseAnimation), and what they do
// when the key is let go is releaseUsingItem: the bow shoots (game_session_projectiles.cpp), the trident is thrown or launches its
// thrower, and the shield simply comes down.

namespace falcon {

using namespace session;

namespace {

// Item.getUseDuration and Item.getUseAnimation, for the items whose use is not a meal. A bow, a crossbow, a trident and a shield are
// held for as long as the key is (projectiles::kLongUseTicks): what matters is the charge the use has gathered, which the hand pose and
// the shot read from useTicksLeft_. Everything else that can be used takes its consumable's time (a meal, a potion, milk).
enum class UseKind : std::uint8_t { None, Consume, Draw };

UseKind useKindOf(const ItemType& type) {
    if (type.consumable) return UseKind::Consume;
    const std::string& name = type.name;
    if (name == "bow" || name == "crossbow" || name == "trident" || name == "shield") return UseKind::Draw;
    return UseKind::None;
}

}  // namespace

// Food only when the player is hungry (or the food can always be eaten, or it is creative mode); anything else (a potion, milk) always.
bool GameSession::canConsume(const ItemStack& stack) const {
    if (stack.isEmpty() || !stack.type().consumable) return false;
    if (const auto& food = stack.type().food) return creative() || food->canAlwaysEat || vitals_.food < 20;
    return true;
}

// LivingEntity.startUsingItem for the four kinds of use Falcon has: a meal (a potion, milk), a drawn bow, a wound crossbow, a raised
// trident and a raised shield. The game's own switch is Item.getUseAnimation on what the hand holds; what a shield or a weapon does
// with the state is the item's own business (BowItem.releaseUsing and the rest).
void GameSession::startUsingItem(bool offhand) {
    ItemStack& held = offhand ? inventory_.offhand() : inventory_.selectedItem();
    if (held.isEmpty()) return;
    const ItemType& type = held.type();
    const UseKind kind = useKindOf(type);
    if (kind == UseKind::None) return;
    // Player.disableShield: an axe has taken the shield out for five seconds, and it cannot be raised until they are over.
    if (type.name == "shield" && shieldDisabled_ > 0) return;
    const int ticks = kind == UseKind::Consume ? std::max(static_cast<int>(type.consumeSeconds * 20.0f), 1) : projectiles::kLongUseTicks;
    usedSlot_ = offhand ? Inventory::kOffhand : inventory_.selected;
    usedOffhand_ = offhand;
    useTicksLeft_ = useDuration_ = ticks;
    usingItem_ = true;
    swingArm(offhand);
    // CrossbowItem.use: the crossbow starts to wind up, which is heard (a bow being drawn and a shield going up are quiet).
    if (type.name == "crossbow" && !held.charged) playWorldSound("item.crossbow.loading_start", SoundSource::Players, 0.5f, 1.0f);
    // Falcon's own mods: kEventItemUsed, for the item the player started using (the game's own definition of "using" an item: a bow
    // drawn, food being eaten).
    if (wasm::ModHost* wasmHost = wasmMods()) wasmHost->itemUsed(type.name);
}

// LivingEntity.releaseUsingItem: the use was let go (or a slot changed, or the player died), and the item does what it has gathered. A
// bow shoots an arrow with the power of its draw (BowItem.releaseUsing), a trident is thrown once ten ticks of wind-up are past
// (TridentItem.releaseUsing); a shield and a crossbow that has not finished loading do nothing at all.
void GameSession::releaseUsingItem() {
    if (!usingItem_) return;
    const int used = useDuration_ - useTicksLeft_;  // (Item.getUseDuration less the ticks the use has left)
    ItemStack& held = inventory_.item(usedSlot_);
    const bool stillThere = !held.isEmpty() && (usedOffhand_ ? usedSlot_ == Inventory::kOffhand : inventory_.selected == usedSlot_);
    if (stillThere) {
        const std::string& name = held.type().name;
        if (name == "bow") {
            fireBow(held, usedOffhand_);
        } else if (name == "trident") {
            releaseTrident(held, usedOffhand_, used);
        }
    }
    stopUsingItem();
}

void GameSession::stopUsingItem() {
    usingItem_ = false;
    useTicksLeft_ = 0;
    useDuration_ = 0;
    usedSlot_ = -1;
    usedOffhand_ = false;
}

// The use-state item properties of the stack in a hand: IsUsingItem.get (the owner is using this very stack), UseDuration.get
// (Item.getUseDuration less getUseItemRemainingTicks, the number the hand pose and the shot both read), CrossbowPull.get (the
// wind-up over the ticks the crossbow takes) and the stack's own Broken / Damaged / Charge. Everything Falcon cannot answer
// stays at its "not being used" default, which is the game's answer for a stack with no owner.
ItemModelProperties GameSession::heldItemProperties(bool offhand) const {
    ItemModelProperties properties;
    const ItemStack& stack = offhand ? inventory_.offhand() : inventory_.item(inventory_.selected);
    if (stack.isEmpty()) return properties;
    properties.charged = stack.charged;
    properties.broken = stack.isDamageable() && stack.damage >= stack.maxDamage() - 1;
    properties.damaged = stack.isDamaged();
    if (usingItem_ && usedOffhand_ == offhand && useTicksLeft_ > 0) {
        const float elapsed = static_cast<float>(useDuration_ - useTicksLeft_) + static_cast<float>(partialTick_);
        properties.usingItem = true;
        properties.useDuration = elapsed;
        properties.useRemaining = static_cast<float>(useTicksLeft_) - static_cast<float>(partialTick_) + 1.0f;
        if (stack.type().name == "crossbow" && !stack.charged) {
            const int chargeTicks = projectiles::crossbowChargeTicks(enchantmentLevel(stack, "minecraft:quick_charge"));
            properties.crossbowPull = chargeTicks > 0 ? std::clamp(elapsed / static_cast<float>(chargeTicks), 0.0f, 1.0f) : 0.0f;
        }
    }
    return properties;
}

ItemUseState GameSession::itemUseState() const {
    ItemUseState state;
    if (!usingItem_ || useTicksLeft_ <= 0) return state;
    state.used = inventory_.item(usedSlot_);
    if (state.used.isEmpty()) return state;
    state.elapsed = static_cast<float>(useDuration_ - useTicksLeft_) + static_cast<float>(partialTick_);
    state.remaining = static_cast<float>(useTicksLeft_) - static_cast<float>(partialTick_) + 1.0f;
    if (state.used.type().name == "crossbow" && !state.used.charged) {
        const int chargeTicks = projectiles::crossbowChargeTicks(enchantmentLevel(state.used, "minecraft:quick_charge"));
        state.pull = chargeTicks > 0 ? std::clamp(state.elapsed / static_cast<float>(chargeTicks), 0.0f, 1.0f) : 0.0f;
    }
    return state;
}

// A bite is quiet or loud by chance with a pitch around 1, a sip is quiet with a pitch of 0.9 to 1. (The crumbs that fly from a bite are not drawn.)
void GameSession::emitUseEffects(const ItemType& type) {
    const bool drink = type.consumeAnimation == "drink";
    const float volume = drink ? 0.5f : (randomFloat() < 0.5f ? 0.5f : 1.0f);
    const float pitch = drink ? 0.9f + randomFloat() * 0.1f : 1.0f + (randomFloat() - randomFloat()) * 0.2f;
    playWorldSound(type.consumeSound, SoundSource::Players, volume, pitch);
}

// LivingEntity.updatingUsingItem for the item that is used: a bite is heard every fourth tick once the first third of a meal is over; when
// the time is up it is eaten. A drawn bow or trident only counts its charge; a crossbow takes an arrow out of the inventory when its
// wind-up is over (CrossbowItem.onUseTick), and the use then ends with the bow loaded.
void GameSession::tickUsingItem() {
    if (!usingItem_) return;
    ItemStack& held = inventory_.item(usedSlot_);
    const bool letGo = !useHeld_ || dead_ || info_.gameType == 3 || (!usedOffhand_ && inventory_.selected != usedSlot_) || held.isEmpty();
    if (letGo) {
        releaseUsingItem();  // (a drawn bow shoots where it was: the game lets go of the use the same way)
        return;
    }
    const ItemType& type = held.type();
    if (useKindOf(type) == UseKind::None) {
        stopUsingItem();
        return;
    }
    if (type.consumable) {
        const int consumeTicks = static_cast<int>(type.consumeSeconds * 20.0f);
        const int elapsed = consumeTicks - useTicksLeft_;
        if (elapsed > static_cast<int>(static_cast<float>(consumeTicks) * 0.21875f) && useTicksLeft_ % 4 == 0) emitUseEffects(type);
        if (--useTicksLeft_ > 0) return;
        if (remote_) {  // (on a server what was eaten is the server's to say)
            stopUsingItem();
            return;
        }
        completeUsingItem();
        return;
    }
    // A draw: the charge is useDuration_ - useTicksLeft_ (the hand pose reads the same number), and a crossbow winds itself up.
    if (type.name == "crossbow" && !held.charged && !remote_) {
        const int chargeTicks = projectiles::crossbowChargeTicks(arrowHooks(held).quickCharge);
        if (useDuration_ - useTicksLeft_ >= chargeTicks && loadCrossbow(held)) {
            stopUsingItem();  // (CrossbowItem.onUseTick lets go of the use once the bolt is on)
            return;
        }
    }
    if (--useTicksLeft_ <= 0) releaseUsingItem();  // (a draw lasts 72000 ticks: this is the belt to that brace)
}

// The last bite, the food (and the sound of it), the burp, and one of the stack is gone (a potion leaves its bottle, a stew its
// bowl); creative mode uses nothing up. What the food or the potion carries with it (the effects of its consumable component: a golden apple's regeneration and
// absorption, a pufferfish's poison) is applied here too.
void GameSession::completeUsingItem() {
    ItemStack& held = inventory_.item(usedSlot_);
    const ItemStack before = held;
    const ItemType& type = before.type();
    emitUseEffects(type);
    if (const auto& food = type.food) {
        playWorldSound(type.consumeSound, SoundSource::Neutral, 1.0f, 1.0f + (randomFloat() - randomFloat()) * 0.4f);
        vitals_.food = std::min(20, vitals_.food + food->nutrition);
        vitals_.saturation = std::clamp(vitals_.saturation + food->saturation, 0.0f, static_cast<float>(vitals_.food));
        playWorldSound("entity.player.burp", SoundSource::Players, 0.5f, 0.9f + randomFloat() * 0.1f);
    }
    consumeEffectsOf(type);
    // A potion carries its effects in the bottle rather than in the item's data (the potion_contents component): PotionContents.forEachEffect,
    // which is what a sip of a brewed potion applies — whatever its kind (a mundane one does nothing, it has no effects).
    const PotionContents potion = potionOfStack(before);
    if (!potion.isEmpty()) applyPotionEffects(potion);
    // A chorus fruit does not fill the player up so much as take them somewhere else: sixteen tries, each up to eight blocks away in
    // every direction, and the first place where the body fits (two blocks of room, ground within reach, chunks that are there) wins.
    if (!remote_ && type.name == "chorus_fruit" && teleportLikeChorusFruit()) {
        playWorldSound("item.chorus_fruit.teleport", SoundSource::Players, 1.0f, 0.9f + randomFloat() * 0.2f);
    }
    if (!creative()) {
        held.shrink(1);
        const auto remainder = type.useRemainder.empty() ? std::nullopt : itemRegistry().find(type.useRemainder);
        if (held.isEmpty()) {
            held = remainder && *remainder != Item::Air ? ItemStack(*remainder, 1) : ItemStack();
        } else if (remainder && *remainder != Item::Air) {
            ItemStack left(*remainder, 1);
            inventory_.placeItemBack(left, [this](const ItemStack& s) { dropFromPlayer(s); });
        }
    }
    stopUsingItem();
}

// CompassItem.useOn: a compass clicked on a lodestone is bound to it, keeping the whole stack in creative (infinite materials) or
// when it holds one; with more, one compass is turned into the bound one and the rest stay plain.
void GameSession::useCompassOnLodestone(ItemStack& stack, int x, int y, int z) {
    playWorldSound("item.lodestone_compass.lock", SoundSource::Players, 1.0f, 1.0f);
    LodestoneTracker tracker;
    tracker.present = true;
    tracker.dimension = dimension_;
    tracker.x = x;
    tracker.y = y;
    tracker.z = z;
    if (creative() || stack.count == 1) {
        stack.lodestone = tracker;
        return;
    }
    ItemStack bound = stack.copyWithCount(1);  // (ItemStack.transmuteCopy: its name and components go with it)
    bound.lodestone = tracker;
    stack.shrink(1);
    inventory_.placeItemBack(std::move(bound), [this](const ItemStack& s) { dropFromPlayer(s); });
}

bool GameSession::teleportLikeChorusFruit() {
    const auto solid = [this](int x, int y, int z) { return registry_->state(renderer_.level().block(x, y, z)).has(kStateFullCollision); };
    for (int i = 0; i < 16; ++i) {
        const double tx = player_.x + (randomFloat() * 2.0 - 1.0) * 8.0;
        const double ty = player_.y + (randomFloat() * 2.0 - 1.0) * 8.0;
        const double tz = player_.z + (randomFloat() * 2.0 - 1.0) * 8.0;
        const int bx = static_cast<int>(std::floor(tx)), by = static_cast<int>(std::floor(ty)), bz = static_cast<int>(std::floor(tz));
        // Only into chunks that are already made, with room for the two blocks of the body and a block to stand on: a jump into the
        // End's void or into rock would be a way to die that the fruit is not supposed to offer.
        if (!renderer_.sectionReady(bx, by, bz) || !renderer_.sectionReady(bx, by + 1, bz)) continue;
        if (solid(bx, by, bz) || solid(bx, by + 1, bz) || !solid(bx, by - 1, bz)) continue;
        player_.setPosition(tx, ty, tz);
        player_.vx = player_.vy = player_.vz = 0.0;
        player_.fallDistance = 0.0;
        if (physics_) physics_->reset();
        return true;
    }
    return false;
}

}  // namespace falcon
