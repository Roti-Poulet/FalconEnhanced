#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/util/log.hpp"
#include "falcon/world/fluids.hpp"
#include "falcon/world/projectile_rules.hpp"

#include <algorithm>
#include <cmath>

// GameSession: the player's own ranged weapons and the shield. A drawn bow shoots an arrow (BowItem.releaseUsing), a crossbow fires
// what it was wound up with (CrossbowItem.performShooting), a trident is thrown or launches its thrower (TridentItem.releaseUsing), and
// a raised shield answers a blow from the front (Player.isDamageSourceBlocked). The arrow itself is one of the world's own shots
// (Mobs::shoot with the player as its owner, drawn and flown by world/mob.cpp), so it hits mobs by the same rules a blow by hand does;
// the trident is the client's own projectile, like the bobber and a thrown bottle, and lives beside them.

namespace falcon {

using namespace session;

namespace {

// The face of the block at (bx, by, bz) that a projectile at (x, y, z) lies against: whichever axis it is furthest out on, in the Face order
// world/redstone.cpp uses (east, west, up, down, south, north).
int faceToward(int bx, int by, int bz, double x, double y, double z) {
    const double dx = x - (static_cast<double>(bx) + 0.5);
    const double dy = y - (static_cast<double>(by) + 0.5);
    const double dz = z - (static_cast<double>(bz) + 0.5);
    const double ax = std::fabs(dx), ay = std::fabs(dy), az = std::fabs(dz);
    if (ax >= ay && ax >= az) return dx < 0.0 ? 1 : 0;  // (west of it is its west face)
    if (ay >= az) return dy < 0.0 ? 3 : 2;
    return dz < 0.0 ? 5 : 4;
}

}  // namespace

// ItemStack.getEnchantments over the data of this world: what the bow or crossbow in the hand adds to its shot. It is the one place the
// enchantment side has to be filled in: power is the bow's `minecraft:damage` effect (EnchantmentDef::damage, added to the arrow's own
// damage: 1 point, and half again a level), punch is `minecraft:knockback` (the game's half a block a level), and flame, infinity,
// multishot, piercing and quick charge are read by their ids. An item with no enchantments, or a world whose files have none, adds
// nothing.
GameSession::ArrowHooks GameSession::arrowHooks(const ItemStack& weapon) {
    ArrowHooks hooks;
    if (weapon.isEmpty() || weapon.enchantments.empty()) return hooks;
    const EnchantmentRegistry* registry = enchantments();
    if (registry == nullptr) return hooks;
    // (a bow's only damage effect is power; a victim is not named, so the unconditional ones all count)
    hooks.damageBonus = enchantmentAttackBonus(weapon, std::string_view(), *registry);
    hooks.knockback = enchantmentEffectValue(weapon, "minecraft:knockback", *registry) * 0.5f;  // punch (LivingEntity.knockback's own 0.5)
    hooks.pierce = enchantmentLevel(weapon, "minecraft:piercing");
    hooks.multishot = enchantmentLevel(weapon, "minecraft:multishot");
    hooks.quickCharge = enchantmentLevel(weapon, "minecraft:quick_charge");
    hooks.flame = enchantmentLevel(weapon, "minecraft:flame") > 0;
    hooks.infinity = enchantmentLevel(weapon, "minecraft:infinity") > 0;
    return hooks;
}

// Player.getProjectile (through Inventory): one arrow out of the first slot of the 36 that holds any, used up unless the shot is free —
// creative mode hands one out without taking it, and so does an infinity bow (EnchantmentHelper's INFINITY check).
bool GameSession::takeArrow(bool freeShot) {
    if (freeShot || creative()) return true;
    for (int slot = 0; slot < Inventory::kMainSize; ++slot) {
        ItemStack& stack = inventory_.item(slot);
        if (stack.isEmpty()) continue;
        const std::string& name = stack.type().name;
        if (name != "arrow" && name != "spectral_arrow" && name != "tipped_arrow") continue;
        stack.shrink(1);
        if (stack.isEmpty()) stack = ItemStack();
        return true;
    }
    return false;
}

// Projectile.shootFromRotation, for an arrow of the player's: from the eye, along the look (`yawOffsetDegrees` aside for a multishot),
// scattered a triangle of the inaccuracy on each axis, then brought to `speed` blocks a tick. The shot goes into the world's own list as
// the player's (a negative owner id), which is what makes it hit mobs, and the enchantments it carries beyond its damage (punch,
// piercing, flame, a critical full draw) are filled into the shot itself.
void GameSession::shootArrowFromPlayer(double speed, float baseDamage, float inaccuracy, const ArrowHooks& hooks, bool crit, float yawOffsetDegrees) {
    if (mobSim_ == nullptr) return;
    const std::array<double, 3> look = Look{player_.yaw + yawOffsetDegrees, player_.pitch}.forward();
    const std::array<double, 3> eye = player_.eyePosition(partialTick_);
    double dir[3] = {look[0], look[1], look[2]};
    for (double& d : dir) d += static_cast<double>(randomFloat() - randomFloat()) * projectiles::kSpreadPerInaccuracy * static_cast<double>(inaccuracy);
    const double length = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
    if (length <= 1.0e-6) return;
    const double scale = speed / length;
    // The arrow leaves a little below the eye (AbstractArrow's own spawn: the eye less 0.1, so the crosshair is not inside the arrow's
    // first step).
    mobSim_->shoot(Projectile::Kind::Arrow, eye[0], eye[1] - 0.1, eye[2], dir[0] * scale, dir[1] * scale, dir[2] * scale, baseDamage,
                   projectiles::kPlayerOwner);
    if (mobSim_->projectiles().empty()) return;
    Projectile& shot = mobSim_->projectiles().back();  // (Mobs::shoot pushes it on)
    shot.knockback = hooks.knockback;
    shot.pierce = hooks.pierce;
    shot.flame = hooks.flame;
    shot.crit = crit;
}

// BowItem.releaseUsing: the arrow leaves at the power the draw reached (3 blocks a tick for a full draw, and nothing under a tenth of
// one), and a full draw is a critical arrow. One arrow is used up (unless the bow has infinity, or the player is creative) and the bow
// wears a point. False when nothing was shot, and then the bow is not worn either.
bool GameSession::fireBow(ItemStack& bow, bool offhand) {
    (void)offhand;
    if (remote_ || mobSim_ == nullptr || bow.isEmpty() || bow.type().name != "bow") return false;
    const ArrowHooks hooks = arrowHooks(bow);
    const float power = projectiles::bowPower(useDuration_ - useTicksLeft_);
    if (power < projectiles::kBowMinPower) return false;
    if (!takeArrow(hooks.infinity)) return false;
    const bool crit = power >= 1.0f;  // (BowItem.releaseUsing: `if (f == 1.0F) arrow.setCritArrow(true)`)
    shootArrowFromPlayer(projectiles::bowArrowSpeed(power), projectiles::kArrowBaseDamage + hooks.damageBonus,
                         static_cast<float>(projectiles::kArrowInaccuracy), hooks, crit);
    playWorldSound("item.bow.shoot", SoundSource::Players, 1.0f, 1.0f / (power * 0.4f + 1.2f) + power * 0.5f);  // (the game's own pitch)
    if (!creative()) {  // (not in creative, which uses nothing up)
        const int wear = wearSkipped(bow) ? 0 : 1;
        if (wear > 0 && bow.isDamageable()) {
            bow.damage += wear;
            if (bow.damage >= bow.maxDamage()) {  // worn out: it breaks, with its sound
                bow = ItemStack();
                playWorldSound("entity.item.break", SoundSource::Players, 0.8f, 0.8f + 0.4f * randomFloat());
            }
        }
    }
    return true;
}

// CrossbowItem.onUseTick: the wind-up is over and an arrow goes into the crossbow itself (the stack keeps it: `charged`, the game's
// loaded_projectiles component). It is used up like an arrow nocked by hand, and the crossbow is ready to fire.
bool GameSession::loadCrossbow(ItemStack& crossbow) {
    if (remote_ || crossbow.isEmpty() || crossbow.type().name != "crossbow" || crossbow.charged) return false;
    if (!takeArrow(false)) return false;
    crossbow.charged = true;
    playWorldSound("item.crossbow.loading_end", SoundSource::Players, 1.0f, 1.0f);
    return true;
}

// CrossbowItem.performShooting: what the crossbow holds leaves at 3.15 blocks a tick — multishot's two extra arrows ten degrees to either
// side — and the crossbow is empty again. It wears a point (not in creative), and if it has none left it breaks. False when it had
// nothing loaded.
bool GameSession::fireCrossbow(ItemStack& crossbow, bool offhand) {
    (void)offhand;
    if (remote_ || mobSim_ == nullptr || crossbow.isEmpty() || !crossbow.charged) return false;
    const ArrowHooks hooks = arrowHooks(crossbow);
    const int arrows = hooks.multishot > 0 ? 3 : 1;
    for (int i = 0; i < arrows; ++i) {
        const float aside = i == 0 ? 0.0f : (i == 1 ? projectiles::kMultishotAngle : -projectiles::kMultishotAngle);
        shootArrowFromPlayer(projectiles::kCrossbowArrowSpeed, projectiles::kArrowBaseDamage + hooks.damageBonus,
                             static_cast<float>(projectiles::kArrowInaccuracy), hooks, /*crit=*/false, aside);
    }
    crossbow.charged = false;
    playWorldSound("item.crossbow.shoot", SoundSource::Players, 1.0f, 1.0f);
    if (!creative()) {
        if (!wearSkipped(crossbow) && crossbow.isDamageable()) {
            ++crossbow.damage;
            if (crossbow.damage >= crossbow.maxDamage()) {
                crossbow = ItemStack();
                playWorldSound("entity.item.break", SoundSource::Players, 0.8f, 0.8f + 0.4f * randomFloat());
            }
        }
    }
    return true;
}

// TridentItem.releaseUsing: ten ticks of wind-up or nothing. A riptide trident (only in water or rain) launches its thrower along the
// look; any other leaves the hand as a ThrownTrident. The trident is gone from the hand (not in creative).
bool GameSession::releaseTrident(ItemStack& trident, bool offhand, int useTicks) {
    (void)offhand;
    if (remote_ || trident.isEmpty() || trident.type().name != "trident") return false;
    if (useTicks < projectiles::kTridentMinUseTicks) return false;
    const int riptide = trident.enchantments.empty() ? 0 : enchantmentLevel(trident, "minecraft:riptide");
    // LivingEntity.isInWaterOrRain: the body in water, or the rain falling on the block it stands in.
    const bool wet = player_.inWater || rainsAt(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.y)), static_cast<int>(std::floor(player_.z)));
    if (riptide > 0) {
        if (!wet) return false;  // (TridentItem.use refuses a riptide trident outside water and rain)
        const std::array<double, 3> look = Look{player_.yaw, player_.pitch}.forward();
        const double speed = projectiles::riptideSpeed(riptide);
        player_.vx += look[0] * speed;
        player_.vy += look[1] * speed;
        player_.vz += look[2] * speed;
        if (player_.onGround) player_.vy += projectiles::kRiptideLift;  // (the game's own push off the ground)
        player_.fallDistance = 0.0;
        playWorldSound("item.trident.riptide_" + std::to_string(std::clamp(riptide, 1, 3)), SoundSource::Players, 1.0f, 1.0f);
        log::line("trident: riptide %d launched the player at %.2f blocks a tick\n", riptide, speed);  // (a test aid)
    } else {
        const std::array<double, 3> look = Look{player_.yaw, player_.pitch}.forward();
        const std::array<double, 3> eye = player_.eyePosition(partialTick_);
        LocalTrident shot;
        shot.stack = trident.copyWithCount(1);  // (the trident itself: its wear and its enchantments come back with it)
        shot.dimension = dimension_;
        shot.x = eye[0];
        shot.y = eye[1] - 0.1;
        shot.z = eye[2];
        shot.xo = shot.x;
        shot.yo = shot.y;
        shot.zo = shot.z;
        // ThrownTrident.shootFromRotation: the look, brought to 2.5 blocks a tick, with the scatter a thrown weapon has.
        double dir[3] = {look[0], look[1], look[2]};
        for (double& d : dir) d += static_cast<double>(randomFloat() - randomFloat()) * projectiles::kSpreadPerInaccuracy;
        const double length = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
        if (length > 1.0e-6) {
            for (double& d : dir) d *= projectiles::kTridentSpeed / length;
        }
        shot.vx = dir[0];
        shot.vy = dir[1];
        shot.vz = dir[2];
        tridents_.push_back(std::move(shot));
        playWorldSound("item.trident.throw", SoundSource::Players, 1.0f, 1.0f);
    }
    if (!creative()) {  // the trident leaves the hand (a stack of one, which is all a trident is)
        trident.shrink(1);
        if (trident.isEmpty()) trident = ItemStack();
    }
    return true;
}

// ThrowableItemProjectile.use (SnowballItem, EggItem, EnderpearlItem, WindChargeItem): the throwable leaves the eye along the look at
// 1.5 blocks a tick, with the scatter of a thrown thing, and is used up (not in creative). The flight is the one game_session_potions.cpp
// gives a thrown bottle; what each breaks into is breakThrowable there.
bool GameSession::throwThrowable(ItemStack& stack, bool offhand) {
    (void)offhand;
    if (remote_ || stack.isEmpty()) return false;
    const std::string& name = stack.type().name;
    if (name != "snowball" && name != "egg" && name != "ender_pearl" && name != "wind_charge" && name != "ender_eye") return false;
    const std::array<double, 3> look = Look{player_.yaw, player_.pitch}.forward();
    const std::array<double, 3> eye = player_.eyePosition(partialTick_);
    LocalPotion shot;
    shot.throwable = name;
    shot.item = stack.item;
    shot.dimension = dimension_;
    shot.x = eye[0] + look[0] * 0.3;
    shot.y = eye[1] - 0.1;
    shot.z = eye[2] + look[2] * 0.3;
    shot.xo = shot.x;
    shot.yo = shot.y;
    shot.zo = shot.z;
    if (name != "ender_eye") {
        double dir[3] = {look[0], look[1], look[2]};
        for (double& d : dir) d += static_cast<double>(randomFloat() - randomFloat()) * 0.0172275;  // (Projectile.shoot's triangle)
        const double length = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
        if (length > 1.0e-6) {
            for (double& d : dir) d *= 1.5 / length;
        }
        shot.vx = dir[0];
        shot.vy = dir[1];
        shot.vz = dir[2];
    }
    playWorldSound(name == "ender_eye" ? "entity.ender_eye.launch" : name == "ender_pearl" ? "entity.ender_pearl.throw" : name == "egg" ? "entity.egg.throw" :
                   name == "wind_charge" ? "item.wind_charge.throw" : "entity.snowball.throw",
                   name == "ender_eye" ? SoundSource::Neutral : SoundSource::Players, 0.5f, 0.4f / (randomFloat() * 0.4f + 0.8f) + 0.1f);
    if (name == "ender_eye") {
        int sx = 0, sz = 0;
        const Structures* structures = dims_[static_cast<std::size_t>(dimension_)].structures;
        if (structures != nullptr && structures->nearestStronghold(static_cast<int>(std::floor(shot.x)), static_cast<int>(std::floor(shot.z)), &sx, &sz)) {
            // EyeOfEnder.signalTo: keep the target within twelve blocks when the
            // stronghold is far away, and start with zero velocity. The vanilla
            // entity accelerates from this target on its first tick.
            const double tx = sx + 0.5, tz = sz + 0.5;
            const double dx = tx - shot.x, dz = tz - shot.z;
            const double horizontal = std::sqrt(dx * dx + dz * dz);
            if (horizontal > 12.0) {
                shot.targetX = shot.x + dx / horizontal * 12.0;
                shot.targetY = shot.y + 8.0;
                shot.targetZ = shot.z + dz / horizontal * 12.0;
            } else {
                shot.targetX = tx;
                shot.targetY = shot.y;
                shot.targetZ = tz;
            }
            shot.hasTarget = true;
            shot.surviveAfterDeath = randomFloat() < 0.8f;
        } else {
            shot.hasTarget = false;
        }
    }
    potions_.push_back(std::move(shot));
    if (!creative()) {
        stack.shrink(1);
        if (stack.isEmpty()) stack = ItemStack();
    }
    return true;
}

// ThrownEnderpearl: the pearl takes its thrower to where it broke, at the price of five points of damage (DamageTypes.ENDER_PEARL,
// which armour does answer), and the sound of a teleport. The server does the same for its own pearls.
void GameSession::teleportToPearl(const LocalPotion& pearl) {
    if (remote_ || dead_) return;
    player_.setPosition(pearl.x, pearl.y, pearl.z);
    player_.vx = player_.vy = player_.vz = 0.0;
    player_.fallDistance = 0.0;
    if (physics_) physics_->reset();
    liftOutOfBlocks();  // (a pearl that broke in a wall: the body is put outside it, as Entity.teleportTo's own search does)
    playWorldSound("entity.player.teleport", SoundSource::Players, 1.0f, 1.0f);
    hurt(projectiles::kPearlDamage, false, false, DamageKind::Generic);
    log::line("ender pearl: the player is at %.2f %.2f %.2f\n", player_.x, player_.y, player_.z);  // (a test aid)
}

// LivingEntity.isBlocking: the use state is a shield, and no axe has just taken it out. On a server the shield is the server's; the client
// only shows it raised.
bool GameSession::blockingWithShield() const {
    if (remote_ || !usingItem_ || shieldDisabled_ > 0) return false;
    const ItemStack& held = inventory_.item(usedSlot_);
    return !held.isEmpty() && held.type().name == "shield";
}

// Player.disableShield: an axe blow takes the shield out for five seconds. It comes down at once and cannot be raised until they are over,
// and the sound is the one of a shield breaking.
void GameSession::disableShield() {
    shieldDisabled_ = projectiles::kShieldDisableTicks;
    if (usingItem_ && !inventory_.item(usedSlot_).isEmpty() && inventory_.item(usedSlot_).type().name == "shield") stopUsingItem();
    playWorldSound("item.shield.break", SoundSource::Players, 0.8f, 0.8f + 0.4f * randomFloat());
    log::line("shield: an axe took it out for %d ticks\n", projectiles::kShieldDisableTicks);  // (a test aid)
}

// The thrown tridents of this computer (ThrownTrident): the flight, what they meet, and then either loyalty's return or the trident left
// lying where it stopped as the item it is. The rules are the arrow's: the look's speed 2.5 a tick, 1% of the flight and 0.05 a tick of
// gravity lost, two half steps so a fast throw does not jump through a wall, and eight points of damage plus impaling against the aquatic.
void GameSession::tickPlayerTridents() {
    if (tridents_.empty()) return;
    const double half = 0.25;  // (a trident is narrower than a block: its box is this much either way)
    const Level& world = renderer_.level();
    for (auto it = tridents_.begin(); it != tridents_.end();) {
        LocalTrident& t = *it;
        if (t.dimension != dimension_) {  // (left behind in a dimension the player has gone from: it goes with that world)
            it = tridents_.erase(it);
            continue;
        }
        t.xo = t.x;
        t.yo = t.y;
        t.zo = t.z;
        ++t.age;
        const int blockX = static_cast<int>(std::floor(t.x)), blockZ = static_cast<int>(std::floor(t.z));
        if (!world.isLoaded(blockX, blockZ)) {  // (a trident that flew into a chunk that is not there waits where it is)
            ++it;
            continue;
        }
        bool hitBlock = false;
        int hitBlockX = 0, hitBlockY = 0, hitBlockZ = 0;
        for (int step = 0; step < 2 && !hitBlock; ++step) {
            t.x += t.vx / 2.0;
            t.y += t.vy / 2.0;
            t.z += t.vz / 2.0;
            const int bx = static_cast<int>(std::floor(t.x)), by = static_cast<int>(std::floor(t.y)), bz = static_cast<int>(std::floor(t.z));
            if (by < kMinY) {
                hitBlock = true;
            } else {
                const Block block = world.block(bx, by, bz);
                if (!registry_->isAir(block) && !FluidSimulator::waterAt(block).water) {
                    const VoxelShape shape = collisionShapes().shape(block);
                    if (!shape.empty() && shape.intersects(Aabb{t.x - half, t.y - half, t.z - half, t.x + half, t.y + half, t.z + half}, bx, by, bz)) hitBlock = true;
                }
            }
            if (hitBlock) {
                hitBlockX = bx;
                hitBlockY = by;
                hitBlockZ = bz;
                t.x -= t.vx / 2.0;
                t.y -= t.vy / 2.0;
                t.z -= t.vz / 2.0;
            }
        }
        bool hitMob = false;
        if (!hitBlock && mobSim_) {
            for (Mob& m : mobSim_->mobs()) {
                if (m.dead() || !m.box().intersects(Aabb{t.x - half, t.y - half, t.z - half, t.x + half, t.y + half, t.z + half})) continue;
                // ThrownTrident.onHitEntity: eight points (ThrownTrident's own base damage) plus what impaling gives against the aquatic.
                float amount = projectiles::kTridentBaseDamage;
                if (!t.stack.enchantments.empty()) {
                    if (const EnchantmentRegistry* registry = enchantments()) {
                        amount += enchantmentAttackBonus(t.stack, m.species != nullptr ? m.species->id : std::string(), *registry);
                    }
                }
                mobSim_->hurt(m.id, amount, t.x - t.vx, t.z - t.vz, 0.5f, true);
                hitMob = true;
                playWorldSound("item.trident.hit", SoundSource::Players, 1.0f, 1.0f);
                break;
            }
        }
        if (hitBlock || hitMob) {
            if (hitBlock) {
                playWorldSound("item.trident.hit_ground", SoundSource::Players, 1.0f, 1.0f);
                // TargetBlock.onProjectileHit: a trident is not an arrow, so it lights the block up for eight ticks.
                if (redstone_ != nullptr && registry_->type(world.block(hitBlockX, hitBlockY, hitBlockZ)).name == "target") {
                    redstone_->projectileHit(hitBlockX, hitBlockY, hitBlockZ, t.x, t.y, t.z,
                                             faceToward(hitBlockX, hitBlockY, hitBlockZ, t.x, t.y, t.z), /*arrow=*/false);
                }
            }
            // minecraft:post_attack's channeling: a bolt comes down where the trident struck, if a storm is over the place (the game
            // asks it of both what it hit and the block it stuck in).
            if (weatherState().thundering && !t.stack.enchantments.empty() && enchantmentLevel(t.stack, "minecraft:channeling") > 0) {
                strikeLightning(static_cast<int>(std::floor(t.x)), static_cast<int>(std::floor(t.y)), static_cast<int>(std::floor(t.z)));
            }
            const int loyalty = t.stack.enchantments.empty() ? 0 : enchantmentLevel(t.stack, "minecraft:loyalty");
            t.vx = t.vy = t.vz = 0.0;
            if (loyalty > 0) {  // ThrownTrident's loyalty: the trident comes back to the hand it left (or to the inventory, if that is full)
                playWorldSound("item.trident.return", SoundSource::Players, 1.0f, 1.0f);
                inventory_.placeItemBack(std::move(t.stack), [this](const ItemStack& s) { dropFromPlayer(s); });
            } else {
                // Without loyalty the trident lies where it stopped: it becomes the item it is (its wear and enchantments go with it),
                // which is what the game's ThrownTrident is once it is picked up.
                itemEntities_.spawn(t.stack, t.x, t.y, t.z, 0.0, 0.0, 0.0, 10, randomFloat() * 6.2831855f);
            }
            it = tridents_.erase(it);
            continue;
        }
        // Projectile.tick: a little of the flight lost a tick, and the fall (in water the drag is far more).
        const int bx = static_cast<int>(std::floor(t.x)), by = static_cast<int>(std::floor(t.y)), bz = static_cast<int>(std::floor(t.z));
        const bool wet = by >= kMinY && by < kMaxY && FluidSimulator::waterAt(world.block(bx, by, bz)).water;
        const double drag = wet ? 0.6 : 0.99;
        t.vx *= drag;
        t.vz *= drag;
        t.vy = t.vy * drag - 0.05;
        if (t.age > 600) {  // (a throw that met nothing for half a minute: it lies where it is)
            itemEntities_.spawn(t.stack, t.x, t.y, t.z, 0.0, 0.0, 0.0, 10, randomFloat() * 6.2831855f);
            it = tridents_.erase(it);
            continue;
        }
        ++it;
    }
}

// The tridents in the air, drawn as the item they are (a ThrownTrident is the trident's own model turning as it flies; here it is the
// item's plate, which is what the hand draws too).
void GameSession::renderPlayerTridents(const std::array<double, 3>& camPos) {
    if (remote_ || tridents_.empty()) return;
    std::vector<ItemEntity> shown;
    for (const LocalTrident& t : tridents_) {
        if (t.dimension != dimension_) continue;
        if (!renderer_.isChunkVisible(chunkOf(static_cast<int>(std::floor(t.x))), chunkOf(static_cast<int>(std::floor(t.z))))) continue;
        const double dx = t.x - camPos[0], dz = t.z - camPos[2];
        if (dx * dx + dz * dz > 64.0 * 64.0) continue;
        ItemEntity e;
        e.stack = t.stack;
        e.x = t.x;
        e.y = t.y;
        e.z = t.z;
        e.xo = t.xo;
        e.yo = t.yo;
        e.zo = t.zo;
        e.age = t.age;
        e.pickupDelay = ItemEntity::kNeverPickUp;
        shown.push_back(std::move(e));
    }
    if (!shown.empty()) hand_.renderGroundItems(renderer_, renderer_.viewProjection(), camPos, shown, partialTick_);
}

}  // namespace falcon
