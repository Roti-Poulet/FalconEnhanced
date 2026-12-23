#include "falcon/game/game_session.hpp"
#include "falcon/util/log.hpp"
#include "game_session_internal.hpp"

#include "falcon/game/block_placement.hpp"
#include "falcon/world/block_outlines.hpp"
#include "falcon/game/creative_tabs.hpp"
#include "falcon/game/item_names.hpp"
#include "falcon/game/item_render.hpp"
#include "falcon/game/menu_background.hpp"
#include "falcon/platform/memory.hpp"
#include "falcon/util/text_util.hpp"
#include "falcon/world/recipes.hpp"
#include "falcon/world/potions.hpp"
#include "falcon/world/powder_snow.hpp"
#include "falcon/world/projectile_rules.hpp"
#include "falcon/world/water_fog.hpp"
#include "falcon/worldgen/underground.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <stdexcept>
#include <thread>

#include <GLFW/glfw3.h>

// GameSession: the player's body, health, sounds and what happens to the player every tick.

namespace falcon {

// Camera.tick and AbstractClientPlayer.getFieldOfViewModifier: flying is 10% wider, and the speed against the walking speed (sprinting is +30%) widens it by half of the
// difference; the option scales it all, and what is shown follows it by half the distance every tick.
void GameSession::tickFovModifier() {
    float target = 1.0f;
    if (usingSpyglass_) {
        target = 0.1f;
    } else if (zoomKeyHeld_) {
        target = zoomFactor_;  // (the wheel moves it while the key is held, so the view follows the next tick)
    } else {
        if (player_.flying) target *= 1.1f;
        const float speed = player_.sprinting ? 1.3f : 1.0f;  // (the movement speed against the walking speed of 0.1)
        target *= (speed + 1.0f) / 2.0f;
        const float scale = static_cast<float>(services_.options.fovEffectScale);
        target = 1.0f + (target - 1.0f) * scale;
    }
    fovModifierO_ = fovModifier_;
    fovModifier_ = std::clamp(fovModifier_ + (target - fovModifier_) * 0.5f, 0.1f, 1.5f);
}

void GameSession::beginSleep(int x, int y, int z) {
    sleeping_ = true;
    sleepTicks_ = 0;
    sleepSpawnSet_ = false;
    sleepBed_ = {x + 0.5, y + 1.0, z + 0.5};
    player_.setPosition(x + 0.5, y + 0.5625, z + 0.5);  // the bed's top
    player_.vx = player_.vy = player_.vz = 0.0;
    player_.fallFlying = false;
    player_.flying = false;
    player_.setSleeping(true);
}

void GameSession::tickPlayer(double seconds, bool steering) {
    // /tick rate: how many ticks a second the world runs at (the game's own fixed 20 until the command says otherwise).
    const double tickSeconds = 1.0 / std::max(1.0, tickRate_);
    tickAccumulator_ += std::max(seconds, 0.0);
    int due = static_cast<int>(tickAccumulator_ / tickSeconds);
    tickAccumulator_ -= due * tickSeconds;
    partialTick_ = std::clamp(tickAccumulator_ / tickSeconds, 0.0, 1.0);
    if (tickFrozen_) {
        // /tick freeze: nothing of the world moves until /tick step runs the ticks it is told to. The real time that went by is dropped,
        // so unfreezing does not let a frozen minute play out at once.
        tickAccumulator_ = 0.0;
        partialTick_ = 0.0;
        due = std::min(tickSteps_, kMaxTicksPerFrame);
        tickSteps_ -= due;
    }
    if (due == 0) return;
    // A menu that does not stop the game (the inventory) takes the keys: no walking, no jumping, but the world goes on.
    const PlayerInput input = steering ? sampleInput() : PlayerInput{};
    if (steering && services_.options.toggleSprint && !input.forward) sprintLatched_ = false;  // stopping ends a toggled sprint
    // The game's own catch-up limit, on a server too: see kMaxTicksPerFrame (the server resets its one-position-a-tick count on
    // client_tick_end, which goes out after every tick here).
    for (int i = 0; i < std::min(due, kMaxTicksPerFrame); ++i) {
        playerAgeTicks_ += 1.0;
        for (int slot = 0; slot < inventory_.size(); ++slot) {
            ItemStack& stack = inventory_.item(slot);
            if (stack.popTime > 0) --stack.popTime;
        }
        if (spectateId_ >= 0) {  // /spectate: the camera rides on the mob, as SpectatorCamera's follow does
            const Mob* watched = mobSim_ ? mobSim_->find(spectateId_) : nullptr;
            if (watched == nullptr || watched->dead()) {
                spectateId_ = -1;
            } else {
                player_.setPosition(watched->x, watched->eyeY() - Player::kEyeHeight, watched->z);
                player_.vx = player_.vy = player_.vz = 0.0;
            }
        }
        if (sleeping_) {  // the player lies still while the clock and the world go on
            ++sleepTicks_;
            if (!sleepSpawnSet_ && sleepTicks_ >= 20) {
                spawn_ = sleepBed_;
                setDayTime((dayTime() / 24000 + 1) * 24000);
                sleepSpawnSet_ = true;
            }
            if (sleepTicks_ >= 60) {
                sleeping_ = false;
                player_.setSleeping(false);
            }
        }
        bool jumpedThisTick = false;
        if (!pinnedPose_ && !sleeping_) {  // (a pinned camera, for screenshots, freezes the player; the world goes on)
            const double vx = player_.vx, vy = player_.vy, vz = player_.vz;  // (what it was going at, for a splash)
            if (ridingLocalBoat() && input.shift) dismountLocalBoat();
            if (ridingLocalMinecart() && input.shift) dismountLocalMinecart();
            BoatInput boatKeys;
            boatKeys.left = input.left;
            boatKeys.right = input.right;
            boatKeys.up = input.forward;
            boatKeys.down = input.backward;
            tickLocalBoats(boatKeys, steering);
            tickLocalMinecarts();
            if (ridingLocalBoat()) {
                LocalBoat* local = localBoat(ridingBoatId_);
                player_.xo = player_.x;
                player_.yo = player_.y;
                player_.zo = player_.z;
                player_.yawO = player_.yaw;
                player_.pitchO = player_.pitch;
                player_.vx = player_.vy = player_.vz = 0.0;
                player_.fallDistance = 0.0;
                if (local != nullptr) {
                    const bool raft = local->type.size() >= 5 && local->type.compare(local->type.size() - 5, 5, "_raft") == 0;
                    const std::array<double, 3> seat = local->body.seat(raft, 0, 1);
                    // The seat itself, without Player.setPosition: that one also moves the "where the player was a tick ago" to the
                    // seat, which left the camera stepping to the boat's new place every tick instead of easing along (Entity.setPos
                    // does not touch it; the game sets the old position in baseTick).
                    player_.x = seat[0];
                    player_.y = seat[1];
                    player_.z = seat[2];
                    player_.yaw += local->body.deltaRotation;  // (AbstractBoat.positionRider: the rider turns with the boat)
                    clampRiderYaw(local->body.yaw);
                    player_.onGround = local->body.onGround;
                    player_.horizontalCollision = local->body.horizontalCollision;
                }
                player_.usingItem = false;
            } else if (ridingLocalMinecart()) {
                // Entity.positionRider on a cart: the rider goes where the cart does, and is left to look where they like (a cart turns
                // nobody, unlike a boat).
                LocalMinecart* local = localMinecart(ridingMinecartId_);
                player_.xo = player_.x;
                player_.yo = player_.y;
                player_.zo = player_.z;
                player_.yawO = player_.yaw;
                player_.pitchO = player_.pitch;
                player_.vx = player_.vy = player_.vz = 0.0;
                player_.fallDistance = 0.0;
                if (local != nullptr) {
                    const std::array<double, 3> seat = local->body.seat();
                    player_.x = seat[0];
                    player_.y = seat[1];
                    player_.z = seat[2];
                    player_.onGround = local->body.onGround;
                    player_.horizontalCollision = local->body.horizontalCollision;
                }
                player_.usingItem = false;
            } else if (riding()) {
                tickRiding(input);
            } else {
                if (ridingEntity_ >= 0 || boat_) leaveVehicle();
                tickUsingItem();
                player_.usingItem = usingItem_;
                player_.gliderEquipped = gliderUsable();
                // What the worn armour adds to the body this tick. The data files are only opened when something worn is enchanted; the
                // attributes are put back to what they were without one every tick, so taking a piece off takes its effect away.
                ItemStack& feet = inventory_.item(Inventory::kFeet);
                ItemStack& legs = inventory_.item(Inventory::kLegs);
                const bool wornEnchanted = !feet.enchantments.empty() || !legs.enchantments.empty() ||
                                           !inventory_.item(Inventory::kChest).enchantments.empty() || !inventory_.item(Inventory::kHead).enchantments.empty();
                const EnchantmentRegistry* wornRegistry = wornEnchanted ? enchantments() : nullptr;
                const auto wornAttribute = [wornRegistry](const ItemStack& piece, const char* name, float base) {
                    return wornRegistry == nullptr ? base : enchantmentAttribute(piece, name, base, *wornRegistry);
                };
                {
                    // Player.getAttributeValue: the block the feet stand on (Entity.getBlockSpeedFactor asks the same one).
                    const int footX = static_cast<int>(std::floor(player_.x)), footZ = static_cast<int>(std::floor(player_.z));
                    const int footY = static_cast<int>(std::floor(player_.y - 0.1));
                    const std::string& under = registry_->type(renderer_.level().block(footX, footY, footZ)).name;
                    // Soul speed answers #minecraft:soul_speed_blocks (soul sand and soul soil in 26.3).
                    const bool onSoul = !player_.inWater && !player_.flying && (under == "soul_sand" || under == "soul_soil");
                    // The movement_speed attribute: the base, then the enchantment's own value on it (ADD_VALUE), then speed and slowness
                    // (applyEffectAttributes' modifiers, in the same order).
                    double movement = baseMovementSpeed_ + (onSoul ? static_cast<double>(wornAttribute(feet, "movement_speed", 0.0f)) : 0.0);
                    if (const int speed = effectAmplifier("speed"); speed >= 0) movement *= 1.0 + 0.2 * (speed + 1);
                    if (const int slow = effectAmplifier("slowness"); slow >= 0) movement *= 1.0 - 0.15 * (slow + 1);
                    player_.attributes.movementSpeed = movement;
                    // Soul speed's movement_efficiency of 1 takes soul sand's own speed factor away (Player::blockSpeedFactor).
                    player_.attributes.movementEfficiency = onSoul ? static_cast<double>(wornAttribute(feet, "movement_efficiency", 0.0f)) : 0.0;
                    // Swift sneak (sneaking_speed, its base 0.3) and depth strider (water_movement_efficiency, on top of dolphin's grace).
                    player_.attributes.sneakingSpeed = static_cast<double>(wornAttribute(legs, "sneaking_speed", 0.3f));
                    const double grace = hasEffect("dolphins_grace") ? 1.0 : 0.0;  // (applyEffectAttributes sets the same 1)
                    // (the attribute's own range is 0..1: depth strider I to III is a third, two thirds, all of it)
                    player_.attributes.waterMovementEfficiency = std::min(1.0, grace + static_cast<double>(wornAttribute(feet, "water_movement_efficiency", 0.0f)));
                    if (wornRegistry != nullptr) {  // (nothing enchanted is worn: no wear and no ice)
                        // Soul speed wears the boots a point now and then while it carries the player (a chance of 0.04 a level a tick).
                        const int soulSpeed = enchantmentLevel(feet, "minecraft:soul_speed");
                        if (onSoul && soulSpeed > 0 && player_.onGround && feet.isDamageable() && (player_.vx * player_.vx + player_.vz * player_.vz) > 1.0e-4 &&
                            randomFloat() < 0.04f * static_cast<float>(soulSpeed)) {
                            if (!wearSkipped(feet)) ++feet.damage;
                            if (feet.damage >= feet.maxDamage()) feet = ItemStack();
                        }
                        // Frost walker (minecraft:location_changed's replace_disk): the surface water around the feet turns to frosted ice,
                        // in a disc of the data's radius, where the cell above the water is air. It acts as the player moves, not standing.
                        if (player_.onGround && !player_.spectator && (player_.x != player_.xo || player_.z != player_.zo)) {
                            if (const std::optional<FrostWalker> frost = enchantmentFrostWalker(feet, *wornRegistry); frost.has_value()) {
                                if (const auto ice = registry_->find(frost->block.empty() ? "frosted_ice" : frost->block)) {
                                    const int radius = std::clamp(static_cast<int>(std::lround(frost->radius)), 0, 16);
                                    const int by = static_cast<int>(std::floor(player_.y)) - 1;  // (the block the offset [0,-1,0] names)
                                    for (int dz = -radius; dz <= radius; ++dz) {
                                        for (int dx = -radius; dx <= radius; ++dx) {
                                            if (dx * dx + dz * dz > radius * radius) continue;  // (a disc, not the square)
                                            const int x = footX + dx, z = footZ + dz;
                                            if (registry_->type(renderer_.level().block(x, by, z)).name != "water") continue;
                                            if (!registry_->isAir(renderer_.level().block(x, by + 1, z))) continue;
                                            renderer_.setBlock(x, by, z, *ice);
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
                const bool wasOnGround = player_.onGround;
                player_.tick(input, renderer_.level());
                jumpedThisTick = input.jump && wasOnGround && !player_.onGround && player_.vy > 0.0;
                tickGlide();
                sendRemoteTick(input);
            }
            tickFovModifier();
            waterVisionTicks_ = nextWaterVisionTicks(waterVisionTicks_, player_.isUnderWater(), info_.gameType == 3);  // the eyes get used to the water
            if (ready_ && !dead_) {
                footsteps(input.shift);
                if (const int damage = player_.takeFallDamage(); damage > 0 && survivalBars() && !remote_) fallDamage(damage);  // (on a server it says how much it hurt)
                if (player_.inWater && !wasInWater_) splash(vx, vy, vz);
                wasInWater_ = player_.inWater;
                tickBody();
                tickStatistics(jumpedThisTick);
            }
        }
        for (ItemPickup& pickup : pickups_) pickup.tick(pickupTarget(pickup.target).value_or(pickup.pos));
        std::erase_if(pickups_, [](const ItemPickup& pickup) { return pickup.age >= ItemPickup::kLifetime; });
        if (ready_ && !pinnedPose_ && !sleeping_) pickUpItems();
        tickHealth();
        // Player.baseTick: the attack cooldown ticks up every tick, whatever the player is doing and whoever is around. Falcon used to
        // count it in tickMobs, which a server's world never runs, so on a server the attack indicator never filled.
        ++sinceAttack_;
        tickAir();
        tickBurning();
        tickFreezing();
        tickEffects();
        if (ready_ && !remote_) itemEntities_.tick(renderer_.level(), [this](int cx, int cz) { return renderer_.isChunkRendered(cx, cz); });  // (on a server the items are the server's: pumpRemote puts them there)
        if (ready_) tickDisplays();  // (a display is the client's own: a server's display entities come with its entities, and mods spawn theirs here)
        if (ready_ && !remote_) tickModEntities();  // (the entities a mod summoned: theirs to move, the world's to stop and to hurt)
        if (ready_ && !remote_) tickXpOrbs();
        if (ready_ && !remote_) tickTime();
        if (ready_ && remote_) tickRemoteTime();
        if (ready_ && !remote_) tickWeather();
        if (ready_ && remote_) tickWeatherSound();  // (the rain of a server is the server's to start; the sound the client keeps looping is its own)
        if (ready_ && !remote_) tickMobs();
        if (ready_ && !remote_) tickPortal();
        if (ready_ && !remote_) tickDragonFight();
        // The water that flows: its updates that are due this tick.
        if (!remote_) tickFluids();
        if (ready_ && physics_) physics_->tick();
        if (ready_ && redstone_) redstone_->tick();
        if (ready_ && !remote_) tickLocalHangings();
        if (ready_ && !remote_) tickFishing();
        if (ready_ && !remote_) tickPotions();
        if (ready_ && !remote_) tickPlayerTridents();  // (the tridents the player has thrown: their flight and their return)
        if (ready_) tickContainers();
        if (ready_ && !remote_) tickSpawners();
        if (ready_) tickBeacons();  // every 80 ticks a beacon hands its powers to whoever stands in its reach
        if (ready_ && !remote_) tickCrafters();  // the six ticks a crafter shows while it crafts (its pulse is redstone's)
        if (ready_) tickMaps();  // once a second, the maps the player carries fill in from what they have explored
        // The particles, twenty times a second like the world they are in (ParticleEngine.tick): they fly, fall onto the blocks below them and go out. On a
        // server too: what bursts there are the server's to ask for, but the particles themselves are the client's own. The emitters put this tick's particles
        // in first, so that everything in the pool has moved the same number of times.
        if (ready_) {
            emitters_.tick(particles_);
            particles_.tick(&renderer_.level());
        }
        if (ready_) tickMods();
        // the end-of-tick packet goes out at the end of the tick, after the level has ticked, not with
        // the movement (which is sent before the level ticks). It is not held back until the world has
        // loaded, as the movement is.
        if (remote_ && remote_->inPlay()) remote_->sendTickEnd();
    }
    // Out of the world (below the void line) the void hurts a survival player (4 a tick, through any protection) until they die; anyone else
    // starts again at the spawn.
    if (!pinnedPose_ && player_.y < static_cast<double>(kMinY) - 64.0) {
        if (survivalBars()) {
            hurt(4.0f, true, false, DamageKind::OutOfWorld);  // (minecraft:out_of_world: no protection answers it)
        } else {
            player_.setPosition(spawn_[0], spawn_[1], spawn_[2]);
            player_.vx = player_.vy = player_.vz = 0.0;
            player_.fallDistance = 0.0;
            player_.lastFallDamage = 0;
        }
    }
}

// The mobs of a singleplayer world: what they need to know of the player and the day, then a tick of all of them.
// The water and the lava that flow: the updates that are due this tick, and then what the blocks they changed do to their neighbours (lava meeting water sets, water in the Nether boils).
void GameSession::tickFluids() {
    const auto set = [this](int bx, int by, int bz, Block b) {
        if (!renderer_.setBlock(bx, by, bz, b)) return false;
        fluidTouched_.push_back({bx, by, bz});
        return true;
    };
    fluids_.tick(renderer_.level(), set);
    lavaFluids_.tick(renderer_.level(), set);
    for (std::size_t i = 0; i < fluidTouched_.size() && i < 256; ++i) fluidReact(fluidTouched_[i][0], fluidTouched_[i][1], fluidTouched_[i][2]);
    fluidTouched_.clear();
}

void GameSession::tickMobs() {
    if (!mobSim_) return;
    MobTick in;
    in.level = &renderer_.level();
    in.player = {player_.x, player_.y, player_.z};
    in.playerEyeY = player_.eyeY();
    in.playerYaw = player_.yaw;
    in.playerPitch = player_.pitch;
    in.playerTargetable = !dead_ && (info_.gameType == 0 || info_.gameType == 2);
    in.difficulty = difficulty_;
    in.dayTime = dayTime_;
    in.gameTime = gameTime_;
    in.dimension = dimension_;
    if (dimension_ == 2) in.dragonPerch = {0.5, static_cast<double>(exitPortalY_ >= 0 ? exitPortalY_ + 4 : 68), 0.5};  // (the block above the pillar of the exit podium)
    in.darkSteps = dimension_ != 0 ? 0.0f : (timeline_ ? timeline_->sky(static_cast<double>(dayTime_)) : daycycle::sky(static_cast<double>(dayTime_))).darkSteps;
    in.spawnMobs = gameRuleOn("spawn_mobs");
    in.spawnMonsters = gameRuleOn("spawn_monsters");
    in.mobGriefing = gameRuleOn("mob_griefing");
    in.renderDistance = renderDistance();
    in.simulationDistance = std::clamp(services_.options.simulationDistance, kMinRenderDistance, kMaxRenderDistance);  // (the server keeps mobs alive far out, but only ticks the ones in simulation distance)
    in.trades = tradeData_.get();
    in.foods = animalFoods_.get();  // what an animal eats (Animal.isFood, from the game's item tags)
    in.enchantments = loadedEnchantments();  // (the offers that come enchanted are all of a level past the first: no data is read here)
    in.isChunkVisible = [this](int cx, int cz) { return renderer_.isChunkVisible(cx, cz); };
    in.isChunkRendered = [this](int cx, int cz) { return renderer_.isChunkRendered(cx, cz); };
    mobSim_->tick(in);
    mobSim_->pickUpItems(itemEntities_.items());  // (what a mob that may pick loot up takes off the ground: Mob.aiStep's item scan)
    static const bool log = std::getenv("FALCON_MOB_LOG") != nullptr;  // (a test aid: what every mob does, once a second)
    if (log && gameTime_ % 20 == 0) {
        for (const Mob& m : mobSim_->mobs()) {
            std::printf("[mob] t=%lld %s #%d at %.1f %.1f %.1f hp %.1f %s%s%s path=%zu/%zu speed=%.2f fuse=%d age=%d love=%d%s%s\n", gameTime_, m.species->id, m.id, m.x, m.y, m.z,
                        static_cast<double>(m.health), m.onGround ? "ground " : "air ", m.target != 0 ? "TARGET " : "", m.dead() ? "DEAD " : "", m.pathIndex, m.path.size(),
                        static_cast<double>(m.moveSpeed), m.fuse, m.growingAge, m.love, m.baby() ? "BABY " : "", m.tamed ? "TAMED " : "");
            // What it wears and holds, and the armour that kit adds up to (the number hurt() takes the blow down by).
            const MobArmor armor = mobArmorOf(m.equipment);
            if (!m.equipment[kMobHand].isEmpty() || armor.points > 0.0f) {
                std::printf("[mob]   holds %s, wears %s %s %s %s: %d armour, %.1f toughness, %s\n", m.equipment[kMobHand].isEmpty() ? "-" : m.equipment[kMobHand].type().name.c_str(),
                            m.equipment[kMobHead].isEmpty() ? "-" : m.equipment[kMobHead].type().name.c_str(), m.equipment[kMobChest].isEmpty() ? "-" : m.equipment[kMobChest].type().name.c_str(),
                            m.equipment[kMobLegs].isEmpty() ? "-" : m.equipment[kMobLegs].type().name.c_str(), m.equipment[kMobFeet].isEmpty() ? "-" : m.equipment[kMobFeet].type().name.c_str(),
                            static_cast<int>(armor.points), static_cast<double>(armor.toughness), m.canPickUpLoot ? "picks loot up" : "takes nothing up");
            }
        }
        std::printf("[mob] player %.1f %.1f %.1f health %.1f\n", player_.x, player_.y, player_.z, static_cast<double>(vitals_.health));
    }
}

// A mob's blow lands on the player: the damage, the knock back from where it came, and the tilt of the view towards it (LivingEntity.hurt, knockback and hurtDir).
// What did the damage decides which protection answers it: a shot the mobs have in the air right where the blow came from is a projectile (its
// arrow, or a blaze's small fireball: fire), anything else is the plain kind. Thorns then answers a melee blow in kind.
void GameSession::mobHitsPlayer(float amount, double fromX, double fromZ, float knockback) {
    DamageKind kind = DamageKind::Generic;
    if (mobSim_) {
        for (const Projectile& shot : mobSim_->projectiles()) {
            if (std::abs(shot.x - fromX) > 2.0 || std::abs(shot.z - fromZ) > 2.0) continue;
            kind = shot.kind == Projectile::Kind::Arrow ? DamageKind::Projectile : DamageKind::Fire;
            break;
        }
    }
    // Player.isDamageSourceBlocked: a raised shield answers a blow from the half of the world the player looks at (a projectile with
    // piercing would go through it, and nothing a mob does bypasses a shield). What the shield takes it wears (Player.hurtCurrentlyUsedShield:
    // a point, and one more for every whole point of a blow of three or more), the attacker is pushed back half a block
    // (LivingEntity.blockUsingShield), and an axe blow takes the shield out of the fight for five seconds (Player.disableShield).
    if (blockingWithShield() && projectiles::shieldCovers(fromX, fromZ, player_.x, player_.z, player_.yaw)) {
        playWorldSound("item.shield.block", SoundSource::Players, 1.0f, 0.8f + 0.4f * randomFloat());
        ItemStack& shield = inventory_.item(usedSlot_);
        const int wear = projectiles::shieldWear(amount);
        for (int i = 0; i < wear && shield.isDamageable(); ++i) {
            if (!wearSkipped(shield)) ++shield.damage;
        }
        if (shield.isDamageable() && shield.damage >= shield.maxDamage()) {
            shield = ItemStack();
            playWorldSound("item.shield.break", SoundSource::Players, 0.8f, 0.8f + 0.4f * randomFloat());
            stopUsingItem();
        }
        bool axe = false;
        if (mobSim_ != nullptr) {
            Mob* attacker = nullptr;
            double nearest = 4.0;  // (a melee blow comes from within reach)
            for (Mob& m : mobSim_->mobs()) {
                if (m.dead()) continue;
                const double distance = std::hypot(m.x - fromX, m.z - fromZ);
                if (distance > nearest) continue;
                nearest = distance;
                attacker = &m;
            }
            if (attacker != nullptr) {
                mobSim_->push(attacker->id, 0.5f, player_.x - attacker->x, player_.z - attacker->z);  // (away from the shield)
                const std::string& inHand = attacker->equipment[kMobHand].isEmpty() ? std::string() : attacker->equipment[kMobHand].type().name;
                axe = inHand.size() > 4 && inHand.compare(inHand.size() - 4, 4, "_axe") == 0;
            }
        }
        if (axe) disableShield();
        return;  // (the blow does not reach the player: no damage, no knockback)
    }
    if (!hurt(amount, false, false, kind)) return;
    if (wasm::ModHost* wasmHost = wasmMods()) wasmHost->playerHurt(amount);  // (Falcon's own mods: kEventPlayerHurt, in hundredths of a heart)
    const double dx = fromX - player_.x, dz = fromZ - player_.z;
    const double length = std::sqrt(dx * dx + dz * dz);
    if (length > 1.0e-4) {
        player_.vx = player_.vx / 2.0 - dx / length * static_cast<double>(knockback);
        player_.vz = player_.vz / 2.0 - dz / length * static_cast<double>(knockback);
        if (player_.onGround) player_.vy = std::min(0.4, player_.vy / 2.0 + static_cast<double>(knockback));
        hurtDirection_ = static_cast<float>(std::atan2(dz, dx) * 180.0 / 3.14159265358979 - static_cast<double>(player_.yaw));
    }
    // Thorns (minecraft:post_attack, `enchanted: victim`, `affected: attacker`): a piece of armour worn gives the blow back, for the
    // data's chance (0.15 + 0.15 a level), the data's damage and the price of its own wear. The attacker is the mob nearest where the blow
    // came from; an arrow's shooter is not there, so a shot is not answered (the arrow itself, which the game hurts, is not a mob here).
    if (kind != DamageKind::Generic || !mobSim_ || dead_) return;
    int attackerId = -1;
    double nearest = 4.0;  // (a melee blow comes from within reach)
    for (const Mob& m : mobSim_->mobs()) {
        if (m.dead()) continue;
        const double distance = std::hypot(m.x - fromX, m.z - fromZ);
        if (distance > nearest) continue;
        nearest = distance;
        attackerId = m.id;
    }
    if (attackerId < 0) return;
    // (nothing enchanted is worn: the data files are not read for nothing)
    const EnchantmentRegistry* registry = nullptr;
    for (const int slot : {Inventory::kFeet, Inventory::kLegs, Inventory::kChest, Inventory::kHead}) {
        if (!inventory_.item(slot).enchantments.empty()) {
            registry = enchantments();
            break;
        }
    }
    if (registry == nullptr) return;
    for (const int slot : {Inventory::kFeet, Inventory::kLegs, Inventory::kChest, Inventory::kHead}) {
        ItemStack& piece = inventory_.item(slot);
        if (piece.isEmpty() || piece.enchantments.empty()) continue;
        const std::optional<ThornsReply> thorns = enchantmentThorns(piece, *registry);
        if (!thorns || randomFloat() >= thorns->chance) continue;
        const float damage = thorns->minDamage + randomFloat() * (thorns->maxDamage - thorns->minDamage);
        mobSim_->hurt(attackerId, damage, player_.x, player_.z, 0.0f, false);  // (not the player's own blow: no kill credit)
        for (int i = 0; i < thorns->itemDamage && piece.isDamageable(); ++i) {
            if (!wearSkipped(piece)) ++piece.damage;  // (unbreaking still saves what it saves)
        }
        if (piece.isDamageable() && piece.damage >= piece.maxDamage()) piece = ItemStack();
    }
}

void GameSession::tickTime() {
    ++gameTime_;
    if (timeFrozen_ || timePaused_ || !gameRuleOn("advance_time")) return;
    timeFraction_ += timeRate_;
    const long long whole = static_cast<long long>(timeFraction_);
    dayTime_ += whole;
    timeFraction_ -= static_cast<double>(whole);
}

// The day of a world a server runs: the server sends where its clock stands (once a second, and on every change), and between two of those the day is
// advanced here at the rate the server's clock runs at, so the sky moves every tick instead of once a second. The game rules are the server's, so only
// what the server said is asked (timePaused_ is /time pause and a server clock that stands still, which set_time says with a rate of zero).
void GameSession::tickRemoteTime() {
    ++gameTime_;
    if (timePaused_) return;
    timeFraction_ += timeRate_;
    const long long whole = static_cast<long long>(timeFraction_);
    dayTime_ += whole;
    timeFraction_ -= static_cast<double>(whole);
}

void GameSession::tickHud(double seconds) {
    hudTickAccumulator_ += std::max(seconds, 0.0);
    const int due = static_cast<int>(hudTickAccumulator_ / kTickSeconds);
    hudTickAccumulator_ -= due * kTickSeconds;
    for (int i = 0; i < std::min(due, kMaxTicksPerFrame); ++i) {
        highlight_.tick(inventory_.selectedItem(), services_.options.notificationDisplayTime);
        hand_.tick(inventory_.selectedItem(), inventory_.offhand(), player_.yaw, player_.pitch);
        chat_.tick();  // ages chat messages for the fade
    }
}

// Player.drop. Thrown from the hand: out of the face, in the direction of the look, with a little spread. Scattered (what is lost at death): up and
// out in any direction.
void GameSession::dropFromPlayer(const ItemStack& stack, bool scatter) {
    if (stack.isEmpty()) return;
    ++droppedCount_;
    double vx, vy, vz;
    if (scatter) {
        const float f = randomFloat() * 0.5f, g = randomFloat() * 6.2831855f;
        vx = -std::sin(g) * f;
        vy = 0.2;
        vz = std::cos(g) * f;
    } else {
        const float degrees = 0.017453292f;
        const float sp = std::sin(player_.pitch * degrees), cp = std::cos(player_.pitch * degrees);
        const float sy = std::sin(player_.yaw * degrees), cy = std::cos(player_.yaw * degrees);
        const float k = randomFloat() * 6.2831855f, l = 0.02f * randomFloat();
        vx = static_cast<double>(-sy * cp * 0.3f) + std::cos(k) * l;
        vy = static_cast<double>(-sp * 0.3f + 0.1f + (randomFloat() - randomFloat()) * 0.1f);
        vz = static_cast<double>(cy * cp * 0.3f) + std::sin(k) * l;
    }
    itemEntities_.spawn(stack, player_.x, player_.eyeY() - 0.3, player_.z, vx, vy, vz, 40, randomFloat() * 6.2831855f);
}

void GameSession::playWorldSound(const std::string& event, SoundSource source, float volume, float pitch, const std::array<double, 3>* at) {
    if (at != nullptr) {  // fades linearly with the distance from the head: gone at 16 blocks (more for a louder sound)
        const auto head = player_.eye();
        const double dx = (*at)[0] - head[0], dy = (*at)[1] - head[1], dz = (*at)[2] - head[2];
        const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        const double range = 16.0 * std::max(1.0f, volume);
        if (distance >= range) return;
        volume *= static_cast<float>(1.0 - std::max(0.0, distance - 1.0) / (range - 1.0));
    }
    pitch = std::clamp(pitch, 0.5f, 2.0f);
    static const bool log = std::getenv("FALCON_SOUND_LOG") != nullptr;  // (for tests, which run muted: what would have been heard)
    if (log) falcon::log::line("sound %s volume %.2f pitch %.2f\n", event.c_str(), static_cast<double>(volume), static_cast<double>(pitch));
    services_.sounds.play(event, source, volume, pitch);
}

void GameSession::playBlockSound(Block block, const char* kind, SoundMix mix, SoundSource source, const std::array<double, 3>* at) {
    const std::string& set = registry_->type(block).sound;
    if (set.empty()) return;
    playWorldSound(blockSoundEvent(set, kind), source, mix.volume, mix.pitch, at);
}

// Entity.applyMovementEmissionAndPlaySound for the player. Nothing sounds while flying or while sneaking on the ground (Player.getMovementEmission);
// otherwise the walked distance runs the clock, and a step is due when it passes the next mark: on a block (not air), with the feet on the ground
// (or edging along while sneaking), not swimming. In water the step is a swimming sound and a muffled step.
void GameSession::footsteps(bool sneakKey) {
    if (player_.flying || player_.spectator || (player_.onGround && sneakKey)) return;
    const double dx = player_.x - player_.xo, dz = player_.z - player_.zo;
    stepClock_.add(std::hypot(dx, dz));
    if (!stepClock_.due()) return;
    const int bx = static_cast<int>(std::floor(player_.x)), by = static_cast<int>(std::floor(player_.y - 0.2)), bz = static_cast<int>(std::floor(player_.z));
    const Block under = renderer_.level().block(bx, by, bz);
    if (registry_->isAir(under)) return;  // (the clock keeps running: the first step on the ground that is met sounds at once)
    const BlockType& type = registry_->type(under);
    const bool onFoot = (player_.onGround || (player_.sneaking && player_.y == player_.yo)) && !player_.isSwimming();
    if (onFoot) {
        stepClock_.played();
        // A foot on a block is a game event of its own (Entity.walkOnBlock → GameEvent.STEP), which a sculk sensor hears and a warden does.
        if (redstone_) redstone_->vibrate(bx, by, bz, vibration::step);
        if (player_.inWater) {  // WaterSwimSound, then the muffled step
            const float volume = std::min(1.0f, std::sqrt(static_cast<float>(player_.vx * player_.vx * 0.2 + player_.vy * player_.vy + player_.vz * player_.vz * 0.2)) * 0.4f);
            playWorldSound("entity.player.swim", SoundSource::Players, volume, 1.0f + (randomFloat() - randomFloat()) * 0.4f);
            const SoundMix mix = mutedStepMix(type.soundVolume, type.soundPitch);
            playBlockSound(under, "step", mix, SoundSource::Players);
        } else {
            // A thin block on top (snow, a moss carpet) is what the foot lands on, so it sounds instead of the one below.
            Block sounding = under;
            const Block above = renderer_.level().block(bx, by + 1, bz);
            if (!registry_->isAir(above)) {
                const std::string& n = registry_->type(above).name;
                if (n == "snow" || n == "moss_carpet" || n == "pale_moss_carpet") sounding = above;
            }
            const BlockType& stepType = registry_->type(sounding);
            playBlockSound(sounding, "step", stepMix(stepType.soundVolume, stepType.soundPitch), SoundSource::Players);
        }
    } else if (player_.inWater) {
        stepClock_.played();
        const float volume = std::min(1.0f, std::sqrt(static_cast<float>(player_.vx * player_.vx * 0.2 + player_.vy * player_.vy + player_.vz * player_.vz * 0.2)) * 0.4f);
        playWorldSound("entity.player.swim", SoundSource::Players, volume, 1.0f + (randomFloat() - randomFloat()) * 0.4f);
    }
}

// The harder it came down, the louder the splash (and the bigger one from 1.25 blocks a tick).
void GameSession::splash(double vx, double vy, double vz) {
    const float volume = std::min(1.0f, std::sqrt(static_cast<float>(vx * vx * 0.2 + vy * vy + vz * vz * 0.2)) * 0.2f);
    playWorldSound(volume < 0.25f ? "entity.player.splash" : "entity.player.splash.high_speed", SoundSource::Players, volume, 1.0f + (randomFloat() - randomFloat()) * 0.4f);
}

// The cry for the size of the fall, the block's fall sound, then the hurt itself.
void GameSession::fallDamage(int damage) {
    if (!gameRuleOn("fall_damage")) return;
    playWorldSound(fallDamageEvent(damage), SoundSource::Players, 1.0f, 1.0f);
    const Block under = renderer_.level().block(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.y - 0.2)), static_cast<int>(std::floor(player_.z)));
    if (!registry_->isAir(under)) {
        const BlockType& type = registry_->type(under);
        playBlockSound(under, "fall", fallMix(type.soundVolume, type.soundPitch), SoundSource::Players);
    }
    hurt(static_cast<float>(damage), false, true, DamageKind::Fall);
}

float GameSession::armorPoints() {
    float total = 0.0f;
    for (const int slot : {Inventory::kFeet, Inventory::kLegs, Inventory::kChest, Inventory::kHead}) {
        const ItemStack& stack = inventory_.item(slot);
        if (!stack.isEmpty() && stack.type().armorSlot != EquipSlot::None) total += stack.type().armor;
    }
    return total;
}

float GameSession::armorToughness() {
    float total = 0.0f;
    for (const int slot : {Inventory::kFeet, Inventory::kLegs, Inventory::kChest, Inventory::kHead}) {
        const ItemStack& stack = inventory_.item(slot);
        if (!stack.isEmpty() && stack.type().armorSlot != EquipSlot::None) total += stack.type().armorToughness;
    }
    return total;
}

bool GameSession::hurt(float amount, bool bypassCooldown, bool bypassArmor, DamageKind kind) {
    if (!survivalBars() || dead_ || amount <= 0.0f) return false;  // creative and spectator players cannot be hurt
    if (const int resistance = effectAmplifier("resistance"); resistance >= 0) {
        // ResistanceMobEffect: the hit is cut by a fifth a level (level IV takes everything).
        amount *= std::max(0.0f, 1.0f - 0.2f * static_cast<float>(std::min(resistance, 4) + 1));
        if (amount <= 0.0f) return false;
    }
    if (!bypassArmor) {  // CombatRules.getDamageAfterAbsorb: armor takes up to four fifths of a hit (more of a small one), toughness helps against big ones
        const float armor = armorPoints();
        if (armor > 0.0f) {
            const float f = 2.0f + armorToughness() / 4.0f;
            const float g = std::clamp(armor - amount / f, armor * 0.2f, 20.0f);
            amount *= 1.0f - g / 25.0f;
        }
    }
    // CombatRules.getDamageAfterMagicAbsorb with what the armor is enchanted with (EnchantmentHelper.getDamageProtection): a point of
    // protection takes 4 % off, and no more than 20 points are ever counted.
    if (const EnchantmentRegistry* registry = enchantments_.get(); registry != nullptr) {
        bool enchanted = false;
        for (const int slot : {Inventory::kFeet, Inventory::kLegs, Inventory::kChest, Inventory::kHead}) enchanted = enchanted || !inventory_.item(slot).enchantments.empty();
        if (enchanted) {
            const int points = std::min(20, enchantmentProtection(wornArmor(), kind, *registry));
            if (points > 0) amount *= static_cast<float>(25 - points) / 25.0f;
        }
    }
    float applied = amount;
    if (!bypassCooldown && invulnerableTime_ > 10) {  // In the half second after a hit only a stronger one counts, for the difference
        if (amount <= lastHurt_) return false;
        applied = amount - lastHurt_;
        lastHurt_ = amount;
    } else {
        lastHurt_ = amount;
        invulnerableTime_ = 20;
        hurtTime_ = 10;
        hurtDirection_ = randomFloat() < 0.5f ? 0.0f : 180.0f;  // (a hit with no attacker tilts the view to a random side)
        if (vitals_.health - applied > 0.0f) playWorldSound("entity.player.hurt", SoundSource::Players, 1.0f, 1.0f + (randomFloat() - randomFloat()) * 0.2f);
    }
    stats_["custom/damage_taken"] += static_cast<std::int64_t>(std::lround(applied * 10.0f));
    if (!bypassArmor && !bypassCooldown) causeExhaustion(0.1f);  // (the generic damage type's exhaustion: falls, the void and starving have none)
    // LivingEntity.actuallyHurt: the yellow hearts an absorption effect gave are spent before the player's own health, and the damage that outlives them goes on.
    if (absorption_ > 0.0f) {
        const float absorbed = std::min(absorption_, applied);
        absorption_ -= absorbed;
        applied -= absorbed;
        if (applied <= 0.0f) return true;
    }
    vitals_.health = std::max(0.0f, vitals_.health - applied);
    if (vitals_.health <= 0.0f) die();
    return true;
}

// The statistics and the advancements, once a tick (Player.checkMovementStatistics and the counters of ServerStatsCounter): the time, then how far the player went this tick and
// by what means, in centimetres, and every second the advancements are checked against what the player has.
void GameSession::tickStatistics(bool jumped) {
    ++stats_["custom/play_time"];
    ++stats_["custom/total_world_time"];
    ++stats_["custom/time_since_death"];
    if (jumped) {
        ++stats_["custom/jump"];
        causeExhaustion(player_.sprinting ? 0.2f : 0.05f);  // Player.jumpFromGround
    }
    const std::array<double, 3> now = {player_.x, player_.y, player_.z};
    if (statPositionKnown_ && !riding() && !ridingLocalBoat() && !ridingLocalMinecart()) {
        const double dx = now[0] - statPosition_[0], dy = now[1] - statPosition_[1], dz = now[2] - statPosition_[2];
        const double flat = std::hypot(dx, dz);
        if (flat < 10.0 && std::abs(dy) < 10.0) {  // (a jump of more than that is a teleport or a portal, not a walk)
            const auto add = [this](const char* key, double centimetres) {
                const auto cm = static_cast<std::int64_t>(std::lround(centimetres));
                if (cm > 0) stats_[key] += cm;
            };
            // (Player.checkMovementStatistics: 0.01 of exhaustion a block in the water, 0.1 a block sprinting on the ground, none for walking, flying or falling)
            if (player_.isUnderWater()) {
                add("custom/walk_under_water_one_cm", flat * 100.0);
                causeExhaustion(0.01f * static_cast<float>(flat));
            } else if (player_.inWater) {
                add("custom/swim_one_cm", flat * 100.0);
                causeExhaustion(0.01f * static_cast<float>(flat));
            } else if (player_.flying) add("custom/fly_one_cm", flat * 100.0);
            else if (player_.onGround) {
                if (player_.sprinting) {
                    add("custom/sprint_one_cm", flat * 100.0);
                    causeExhaustion(0.1f * static_cast<float>(flat));
                }
                else if (player_.sneaking) add("custom/crouch_one_cm", flat * 100.0);
                else add("custom/walk_one_cm", flat * 100.0);
            }
            if (dy < 0.0 && !player_.onGround && !player_.inWater && !player_.flying) add("custom/fall_one_cm", -dy * 100.0);
        }
    }
    statPosition_ = now;
    statPositionKnown_ = true;
    if (gameTime_ % 20 == 0) checkAdvancements();
}

// Every second: what the player holds and where they are, against the advancements that are not done.
void GameSession::checkAdvancements() {
    if (!advancementTree_ || remote_) return;
    AdvancementContext context;
    for (int slot = 0; slot < Inventory::kSize; ++slot) {
        const ItemStack& stack = inventory_.item(slot);
        if (!stack.isEmpty()) context.items.insert(stack.type().name);
    }
    context.dimension = dimension_ == 1 ? "the_nether" : dimension_ == 2 ? "the_end" : "overworld";
    advancementTree_->evaluate(advancements_, context, [this](const AdvancementDef& d) {
        advancements_.erase(d.id);  // (grantAdvancement adds it again and tells the chat)
        grantAdvancement(d.id);
    });
}

void GameSession::die() {
    ++stats_["custom/deaths"];
    stats_["custom/time_since_death"] = 0;
    dead_ = true;
    deathRequested_ = true;
    playWorldSound("entity.player.death", SoundSource::Players, 1.0f, 1.0f + (randomFloat() - randomFloat()) * 0.2f);
    if (remote_) return;  // (on a server what the player carried is dropped by it)
    // Player.dropExperience: the levels are left on the ground as orbs — seven points a level, a hundred at most — and the bar goes back to
    // nothing with them (`keep_inventory` keeps both the things carried and the levels).
    if (!gameRuleOn("keep_inventory")) {
        const int points = deathXpPoints(vitals_.level);
        if (points > 0) awardExperienceOrbs(points, player_.x, player_.y + 0.5, player_.z);
        vitals_.level = 0;
        vitals_.progress = 0.0f;
    }
    // Inventory.dropAll: everything the player carried is scattered where they died (unless the game rule keep_inventory is on).
    for (int slot = 0; slot < Inventory::kSize && !gameRuleOn("keep_inventory"); ++slot) {
        ItemStack& stack = inventory_.item(slot);
        if (stack.isEmpty()) continue;
        // Curse of Vanishing (the data's prevent_equipment_drop): the item goes with the player instead of being scattered.
        if (!stack.enchantments.empty()) {
            if (const EnchantmentRegistry* registry = enchantments(); registry != nullptr && enchantmentDestroysOnDeath(stack, *registry)) {
                stack = ItemStack();
                continue;
            }
        }
        dropFromPlayer(stack, true);
        stack = ItemStack();
    }
}

void GameSession::respawn() {
    if (remote_) {  // ServerboundClientCommandPacket PERFORM_RESPAWN: the server puts the player back (a position, the health, the inventory) and says so
        remote_->sendRespawn();
        dead_ = false;
        vitals_.health = vitals_.maxHealth;
        hurtTime_ = invulnerableTime_ = 0;
        return;
    }
    dead_ = false;
    vitals_.health = vitals_.maxHealth;
    vitals_.food = 20;
    vitals_.saturation = 5.0f;
    // The player comes back at the spawn, out of whatever they were sitting in (a boat or a cart would otherwise pull them back to it a tick later).
    ridingBoatId_ = -1;
    ridingMinecartId_ = -1;
    exhaustion_ = 0.0f;
    airSupply_ = 300;
    player_.freezeTime = 0;  // (the cold of powder snow is the body's: a new life starts warm)
    invulnerableTime_ = hurtTime_ = regenTimer_ = 0;
    lastHurt_ = 0.0f;
    lastHealthShown_ = displayHealth_ = static_cast<int>(vitals_.maxHealth);
    player_.setPosition(spawn_[0], spawn_[1], spawn_[2]);
    player_.vx = player_.vy = player_.vz = 0.0;
    player_.fallDistance = 0.0;
    player_.lastFallDamage = 0;
    stepClock_ = StepClock();
    if (dimension_ != 0) travelTo(0, spawn_[0], spawn_[1], spawn_[2], false);  // (home: the Overworld)
}

// With the eyes under water a player who can drown loses a point of air a tick; at -20 the air is reset to 0 and the player takes 2 damage (through armor), and again
// every second after that. Out of the water the air comes back, 4 a tick, up to 300. Respiration is the game's oxygen_bonus attribute: a level of it
// keeps a tick of air with the chance f / (f + 1), one half, two thirds and three quarters for levels I to III (LivingEntity.decreaseAirSupply).
void GameSession::tickAir() {
    constexpr int kMaxAir = 300;
    if (remote_ || dead_) return;
    // WaterBreathingMobEffect (and a conduit's power) keeps the breath from running out; the air still comes back out of the water.
    if (player_.isUnderWater() && survivalBars() && !hasEffect("water_breathing") && !hasEffect("conduit_power")) {
        bool loseAir = true;
        const ItemStack& helmet = inventory_.item(Inventory::kHead);
        if (!helmet.isEmpty() && !helmet.enchantments.empty()) {
            if (const EnchantmentRegistry* registry = enchantments()) {
                const float oxygen = enchantmentAttribute(helmet, "oxygen_bonus", 0.0f, *registry);
                loseAir = oxygen <= 0.0f || randomFloat() >= oxygen / (oxygen + 1.0f);
            }
        }
        if (loseAir && --airSupply_ <= -20) {
            airSupply_ = 0;
            hurt(2.0f, false, true);  // (drowning ignores armor)
        }
    } else if (airSupply_ < kMaxAir) {
        airSupply_ = std::min(airSupply_ + 4, kMaxAir);
    }
}

void GameSession::causeExhaustion(float amount) {
    if (survivalBars() && !dead_ && !remote_) exhaustion_ += amount;
}

// The part of a game tick that is about health: the protection and the tilt run down, then the way food is spent: what the player does tires them (exhaustion: jumping,
// sprinting, swimming, mining, hitting, being hurt), and every 4 of it takes a point of saturation, then of food. A player with a full food bar and some saturation left heals fast (a sixth of
// the saturation, up to a whole heart, every half second, which costs the saturation); one with 18 or more food heals a heart every four seconds; one with none starves, a heart every
// four seconds, down to half a heart on easy and one heart on normal (hard kills).
void GameSession::tickHealth() {
    if (invulnerableTime_ > 0) --invulnerableTime_;
    if (hurtTime_ > 0) --hurtTime_;
    if (shieldDisabled_ > 0) --shieldDisabled_;  // (Player.disableShield's five seconds, which run whether or not a shield is held)
    if (!survivalBars() || dead_ || remote_) return;  // (on a server the health is what it says)
    if (exhaustion_ > 4.0f) {
        exhaustion_ -= 4.0f;
        if (vitals_.saturation > 0.0f) vitals_.saturation = std::max(vitals_.saturation - 1.0f, 0.0f);
        else if (difficulty_ != 0) vitals_.food = std::max(vitals_.food - 1, 0);
    }
    const bool regeneration = gameRuleOn("natural_health_regeneration");
    const bool isHurt = vitals_.health > 0.0f && vitals_.health < vitals_.maxHealth;
    if (regeneration && vitals_.saturation > 0.0f && isHurt && vitals_.food >= 20) {
        if (++regenTimer_ >= 10) {
            const float spent = std::min(vitals_.saturation, 6.0f);
            vitals_.health = std::min(vitals_.maxHealth, vitals_.health + spent / 6.0f);
            exhaustion_ += spent;
            regenTimer_ = 0;
        }
    } else if (regeneration && vitals_.food >= 18 && isHurt) {
        if (++regenTimer_ >= 80) {
            vitals_.health = std::min(vitals_.maxHealth, vitals_.health + 1.0f);
            exhaustion_ += 6.0f;
            regenTimer_ = 0;
        }
    } else if (vitals_.food <= 0) {
        if (++regenTimer_ >= 80) {
            if (vitals_.health > 10.0f || difficulty_ == 3 || (vitals_.health > 1.0f && difficulty_ == 2)) hurt(1.0f, true, true);  // (starving ignores armor)
            regenTimer_ = 0;
        }
    } else {
        regenTimer_ = 0;
    }
}

// Fire and lava: standing in a fire burns for 8 seconds (1 damage a second, 2 in soul fire), lava for 15 (4 a second); water puts it out. A
// lava cauldron sets whatever stands in it alight for the same fifteen seconds, without the four points a tick of lava itself
// (LavaCauldronBlock.entityInside calls Entity.lavaHurt, which is the fire and not the lava's own damage). No flames are drawn on the screen yet
// (the burning overlay).
void GameSession::tickBurning() {
    if (remote_) {  // on a server the flames come from its word that the player burns (the entity flags), and it does the damage
        burnTicks_ = selfOnFire_ ? 20 : 0;
        return;
    }
    if (!survivalBars() || dead_) {
        burnTicks_ = 0;
        return;
    }
    const Aabb box = player_.boundingBox();
    bool inFire = false, inSoulFire = false, inLavaCauldron = false;
    for (int y = static_cast<int>(std::floor(box.minY)); y <= static_cast<int>(std::floor(box.maxY - 1.0E-7)); ++y) {
        for (int x = static_cast<int>(std::floor(box.minX)); x <= static_cast<int>(std::floor(box.maxX - 1.0E-7)); ++x) {
            for (int z = static_cast<int>(std::floor(box.minZ)); z <= static_cast<int>(std::floor(box.maxZ - 1.0E-7)); ++z) {
                const Block cell = renderer_.level().block(x, y, z);
                if (behaviours_) {
                    const int index = registry_->state(cell).block;
                    if (behaviours_->isFire(index)) {
                        inFire = true;
                        inSoulFire = inSoulFire || registry_->type(cell).name == "soul_fire";
                    }
                }
                if (registry_->type(cell).name == "lava_cauldron") inLavaCauldron = true;
            }
        }
    }
    const bool fireDamage = gameRuleOn("fire_damage") && !hasEffect("fire_resistance");  // (FireResistanceMobEffect: fire and lava do not touch the player at all)
    if (player_.isInLava()) {
        burnTicks_ = 300;
        if (fireDamage) hurt(4.0f, false, false, DamageKind::Fire);
    } else if (inFire) {
        burnTicks_ = std::max(burnTicks_, 160);
        if (fireDamage) hurt(inSoulFire ? 2.0f : 1.0f, false, false, DamageKind::Fire);
    } else if (inLavaCauldron) {
        burnTicks_ = std::max(burnTicks_, 300);
    }
    if (burnTicks_ > 0) {
        if (player_.inWater) {
            burnTicks_ = 0;
            playWorldSound("entity.generic.extinguish_fire", SoundSource::Players, 0.7f, 1.6f + (randomFloat() - randomFloat()) * 0.4f);
        } else {
            if (burnTicks_ % 20 == 0 && fireDamage) hurt(1.0f, false, false, DamageKind::Fire);
            --burnTicks_;
        }
    }
}

// Powder snow (world/powder_snow.hpp): Entity.freezeTime. The body in powder snow takes the cold a tick at a time — unless the boots of
// #minecraft:freeze_immune_wearables are on, which also hold the player on top of the block instead of letting them sink — and at 140 ticks it
// is frozen: a point of damage every 40 ticks from then on, while the game rule freeze_damage is on. Out of the snow the cold runs off twice as
// fast as it built. Powder snow also puts a burning player out (PowderSnowBlock.entityInside).
void GameSession::tickFreezing() {
    const ItemStack& feet = inventory_.item(Inventory::kFeet);
    const bool boots = !feet.isEmpty() && powdersnow::freezeImmuneBoots(feet.type().name);
    player_.powderSnowBoots = boots;  // (the collision walk reads it: the block is a floor under those boots)
    if (remote_ || dead_) {
        player_.freezeTime = 0;
        return;
    }
    const Aabb box = player_.boundingBox();
    bool inPowderSnow = false;
    for (int y = static_cast<int>(std::floor(box.minY)); y <= static_cast<int>(std::floor(box.maxY - 1.0E-7)) && !inPowderSnow; ++y) {
        for (int x = static_cast<int>(std::floor(box.minX)); x <= static_cast<int>(std::floor(box.maxX - 1.0E-7)) && !inPowderSnow; ++x) {
            for (int z = static_cast<int>(std::floor(box.minZ)); z <= static_cast<int>(std::floor(box.maxZ - 1.0E-7)); ++z) {
                if (registry_->type(renderer_.level().block(x, y, z)).name == "powder_snow") {
                    inPowderSnow = true;
                    break;
                }
            }
        }
    }
    if (inPowderSnow && burnTicks_ > 0) {  // the snow puts the fire out
        burnTicks_ = 0;
        playWorldSound("entity.generic.extinguish_fire", SoundSource::Players, 0.7f, 1.6f + (randomFloat() - randomFloat()) * 0.4f);
    }
    const bool canFreeze = !boots && info_.gameType != 3;  // (a spectator is not in a body that freezes)
    player_.freezeTime = powdersnow::freezeStep(player_.freezeTime, inPowderSnow, canFreeze);
    if (powdersnow::freezeHurts(player_.freezeTime, gameTime_) && gameRuleOn("freeze_damage") && survivalBars()) hurt(1.0f);
}

std::optional<std::array<double, 3>> GameSession::pickupTarget(int id) const {
    if (!remote_ || id == remote_->selfEntity()) return std::array{player_.x, player_.y + player_.eyeHeight() * 0.5, player_.z};
    const auto* entity = remote_->entity(id);
    if (!entity) return std::nullopt;
    const double eye = entity->pose == 3 || entity->pose == 1 ? 0.4 : (entity->sneaking ? 1.27 : 1.62);
    return std::array{entity->x, entity->y + eye * 0.5, entity->z};
}

void GameSession::startPickup(const ItemEntity& item, int target) {
    if (const auto to = pickupTarget(target)) pickups_.emplace_back(item, target, *to);
    const std::array pos{item.x, item.y, item.z};
    playWorldSound("entity.item.pickup", SoundSource::Players, 0.2f, (randomFloat() - randomFloat()) * 1.4f + 2.0f, &pos);
}

// The items the player's box, grown by a block either side and half a block up and down, touches are taken once their delay is over.
void GameSession::pickUpItems() {
    if (info_.gameType == 3 || dead_ || remote_) return;  // (on a server the server takes the items and says what is in the inventory)
    Aabb reach = player_.boundingBox();
    reach = {reach.minX - 1.0, reach.minY - 0.5, reach.minZ - 1.0, reach.maxX + 1.0, reach.maxY + 0.5, reach.maxZ + 1.0};
    for (ItemEntity& e : itemEntities_.items()) {
        if (e.pickupDelay > 0 || e.stack.isEmpty() || !e.box().intersects(reach)) continue;
        ItemStack remaining = e.stack;
        inventory_.add(remaining);
        const int taken = e.stack.count - remaining.count;
        if (taken <= 0) continue;
        stats_["picked_up/" + e.stack.type().name] += taken;
        startPickup(e, -1);
        e.stack = std::move(remaining);
    }
}

// The experience orbs of this world (ExperienceOrb.tick): they are pulled to the player within eight blocks and taken on touch, and the points
// of a taken one go through addExperience, the same way a trade or a furnace pays. A server's orbs come with its entities; a dead player's
// experience is left lying where it fell.
void GameSession::tickXpOrbs() {
    XpOrbTarget target;
    if (!dead_ && info_.gameType != 3) {  // (a spectator is not pulled to, and takes nothing)
        target.reach = xpOrbReach(player_.boundingBox());
        target.eyes = {player_.x, player_.y + static_cast<double>(player_.eyeHeight()) / 2.0, player_.z};  // (the middle of the eyes, as ExperienceOrb.tick takes it)
        target.present = true;
    }
    xpOrbs_.tick(renderer_.level(), target, [this](int cx, int cz) { return renderer_.isChunkRendered(cx, cz); },
                 [this](int points, const XpOrb& taken) {
                     falcon::log::line("xp: collected %d point(s) at %.1f %.1f %.1f\n", points, taken.x, taken.y, taken.z);
                     addExperience(points);
                 });
    if (static const bool orbLog = std::getenv("FALCON_TEST_XP_LOG") != nullptr; orbLog && !xpOrbs_.orbs().empty()) {  // (a test aid)
        static long long ticks = 0;
        if (++ticks % 10 == 0) {
            const XpOrb& o = xpOrbs_.orbs().front();
            falcon::log::line("xp: %zu orb(s); first worth %d at %.4f %.4f %.4f, %s, %.2f blocks from the player, v %.4f %.4f %.4f, target %s\n", xpOrbs_.orbs().size(), o.points(),
                              o.x, o.y, o.z, o.onGround ? "on the ground" : "in the air", std::hypot(o.x - player_.x, o.z - player_.z), o.vx, o.vy, o.vz,
                              target.present ? "present" : "absent");
        }
    }
}

// The walk cycle and where the body faces (LivingEntity.tick and tickHeadTurn): the body turns towards where the player is going, never more than
// 75 degrees away from where the head looks.
void GameSession::wearTestItem() {
    static const char* const name = std::getenv("FALCON_TEST_WEAR");
    static bool done = false;
    if (name == nullptr || done || !ready_) return;
    done = true;
    const auto item = itemRegistry().find(name);
    if (!item || *item == Item::Air) return;
    const ItemStack stack(*item, 1);
    const EquipSlot slot = stack.type().equipSlot;
    const int index = slot == EquipSlot::Head ? Inventory::kHead : slot == EquipSlot::Chest ? Inventory::kChest : slot == EquipSlot::Legs ? Inventory::kLegs : slot == EquipSlot::Feet ? Inventory::kFeet : -1;
    if (index >= 0) inventory_.item(index) = stack;
}

bool GameSession::gliderUsable() {
    const ItemStack& chest = inventory_.item(Inventory::kChest);
    return !chest.isEmpty() && chest.type().name == "elytra" && chest.damage + 1 < chest.maxDamage();
}

// The glide as the game sees it each tick: every 20 ticks in the air the elytra lose a point (not in creative), a crash into a wall at speed hurts through armor, and a server is
// told when the wings open.
void GameSession::tickGlide() {
    if (player_.gliderDamageDue) {
        player_.gliderDamageDue = false;
        ItemStack& chest = inventory_.item(Inventory::kChest);
        if (!remote_ && !creative() && !chest.isEmpty()) chest.damage += 1;
    }
    if (const int wall = player_.takeFlyIntoWallDamage(); wall > 0 && !remote_ && survivalBars()) {
        playWorldSound(fallDamageEvent(wall), SoundSource::Players, 1.0f, 1.0f);
        hurt(static_cast<float>(wall), false, true);
    }
}

void GameSession::tickBody() {
    // The wings go toward where they are held (folded, spread by the dive, or tucked in when crouching) by three tenths a tick.
    elytraXO_ = elytraX_;
    elytraYO_ = elytraY_;
    elytraZO_ = elytraZ_;
    {
        float targetX = 0.2617994f, targetZ = -0.2617994f, targetY = 0.0f;
        if (player_.fallFlying) {
            float spread = 1.0f;
            const double length = std::sqrt(player_.vx * player_.vx + player_.vy * player_.vy + player_.vz * player_.vz);
            if (player_.vy < 0.0 && length > 0.0) spread = 1.0f - static_cast<float>(std::pow(-player_.vy / length, 1.5));
            targetX = spread * 0.34906584f + (1.0f - spread) * targetX;
            targetZ = spread * -1.5707964f + (1.0f - spread) * targetZ;
        } else if (player_.sneaking) {
            targetX = 0.6981317f;
            targetZ = -0.7853982f;
            targetY = 0.08726646f;
        }
        elytraX_ += (targetX - elytraX_) * 0.3f;
        elytraY_ += (targetY - elytraY_) * 0.3f;
        elytraZ_ += (targetZ - elytraZ_) * 0.3f;
    }
    cloak_.tick(player_.x, player_.y, player_.z, player_.x - player_.xo, player_.z - player_.zo, player_.onGround && !player_.isSwimming() && !player_.fallFlying);  // (the cape)
    swimAmountOld_ = swimAmount_;  // Player.updateSwimAmount
    swimAmount_ = player_.isVisuallySwimming() ? std::min(1.0f, swimAmount_ + 0.09f) : std::max(0.0f, swimAmount_ - 0.09f);
    const double dx = player_.x - player_.xo, dz = player_.z - player_.zo;
    walkSpeedOld_ = walkSpeed_;
    walkSpeed_ += (std::min(static_cast<float>(std::sqrt(dx * dx + dz * dz)) * 4.0f, 1.0f) - walkSpeed_) * 0.4f;
    walkPosition_ += walkSpeed_;
    const auto wrap = [](float degrees) {
        float d = std::fmod(degrees, 360.0f);
        if (d >= 180.0f) d -= 360.0f;
        if (d < -180.0f) d += 360.0f;
        return d;
    };
    bodyYawOld_ = bodyYaw_;
    float target = bodyYaw_;
    if (dx * dx + dz * dz > 0.0025000002) {
        const float heading = static_cast<float>(std::atan2(dz, dx) * 57.29577951308232) - 90.0f;
        const float away = std::abs(wrap(player_.yaw) - heading);
        target = (95.0f < away && away < 265.0f) ? heading - 180.0f : heading;  // walking backwards faces the other way round
    }
    if (hand_.swingProgress(0.0, hand_.swingOffHand()) > 0.0f) target = player_.yaw;  // an attack or a placed block faces the way the player looks
    bodyYaw_ += wrap(target - bodyYaw_) * 0.3f;
    float diff = std::clamp(wrap(player_.yaw - bodyYaw_), -75.0f, 75.0f);
    bodyYaw_ = player_.yaw - diff;
    if (diff * diff > 2500.0f) bodyYaw_ += diff * 0.2f;
}

bool GameSession::giveItem(const std::string& spec) {
    // "item", "item:count", "item:count:wear", "item:count:wear:RRGGBB" (the colour of dyed leather or of a potion, for a look at it) or
    // "item:count:wear:RRGGBB:potions" (what a bottle holds, as a brewing stand would have made it — "strength", "long_swiftness").
    std::vector<std::string> parts;
    for (std::size_t from = 0;;) {
        const std::size_t colon = spec.find(':', from);
        parts.push_back(spec.substr(from, colon == std::string::npos ? std::string::npos : colon - from));
        if (colon == std::string::npos) break;
        from = colon + 1;
    }
    // "minecraft:stone:5" and "examplemod:ruby:5" start with a namespace: the second part is a name, not a count; join it back.
    if (parts.size() >= 2 && (parts[0] == "minecraft" || parts[1].find_first_not_of("0123456789") != std::string::npos)) {
        parts[1] = parts[0] + ":" + parts[1];
        parts.erase(parts.begin());
    }
    const int count = parts.size() > 1 ? std::max(1, std::atoi(parts[1].c_str())) : 1;
    const int wear = parts.size() > 2 ? std::max(0, std::atoi(parts[2].c_str())) : 0;
    const auto item = itemRegistry().find(parts[0]);
    if (!item || *item == Item::Air) return false;
    ItemStack stack(*item, count);
    stack.damage = std::min(wear, std::max(0, stack.maxDamage() - 1));
    if (parts.size() > 3 && !parts[3].empty()) stack.tintColor = static_cast<int>(std::strtol(parts[3].c_str(), nullptr, 16) & 0xFFFFFF);
    if (parts.size() > 4 && !parts[4].empty()) {  // a bottle: its potion decides the effects, the name and (unless a colour was given) the tint
        stack.potion = makePotionContents(parts[4]);
        if (stack.potion.isEmpty()) falcon::log::line("--give: no potion called '%s'\n", parts[4].c_str());
        else if (parts[3].empty()) stack.tintColor = stack.potion.color;
    }
    const int max = stack.maxStackSize();
    while (!stack.isEmpty()) {  // as many full stacks as it takes
        ItemStack part = stack.split(std::min(stack.count, max));
        if (!inventory_.add(part)) break;
    }
    return true;
}

}  // namespace falcon
