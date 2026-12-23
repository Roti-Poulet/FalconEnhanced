#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/util/log.hpp"
#include "falcon/world/fluids.hpp"
#include "falcon/world/potions.hpp"
#include "falcon/world/projectile_rules.hpp"

#include <algorithm>
#include <cmath>

// GameSession: potions. A brewed potion carries its effects in the bottle (ItemStack::potion, from the game's potion types in
// world/potions.hpp), so a sip of one applies them; a splash potion is not drunk but thrown (SplashPotionItem.use), and what it
// breaks on turns it into the effects for whoever stood within four blocks of it (ThrownPotion.splash).

namespace falcon {

using namespace session;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kPotionHalf = 0.125;  // the bottle's own box (ThrownPotion is a quarter of a block across)
constexpr double kPotionGravity = 0.03;  // Projectile.getGravity, which a thrown bottle does not change (a snowball falls the same)
constexpr double kPotionDrag = 0.99;      // Projectile.tick: 1% of the flight is lost a tick, 20% under water
constexpr double kPotionWaterDrag = 0.8;
constexpr int kPotionMaxAge = 2400;  // two minutes in the air with nothing hit: it breaks where it is

double radians(float degrees) { return static_cast<double>(degrees) * kPi / 180.0; }

}  // namespace

// LivingEntity.addEffect for each effect the bottle holds. A sip is at full length (PotionContents.forEachEffect); a splash gives each
// body a share of it by how close it stood, and the instant ones are applied at that share too (InstantHealthMobEffect's four points a
// level, InstantDamageMobEffect's six, SaturationMobEffect's point of food, all times the share: applyInstantenousEffect).
void GameSession::applyPotionEffects(const PotionContents& contents, double distance) {
    const float scale = splashScale(distance);
    if (scale <= 0.0f) return;
    if (distance <= 0.0) falcon::log::line("drank a potion of %s: %zu effect(s)\n", contents.type.c_str(), contents.effects.size());  // (a test aid)
    for (const MobEffectSpec& spec : contents.effects) {
        if (spec.probability < 1.0f && randomFloat() >= spec.probability) continue;
        if (distance <= 0.0) {  // a sip: the whole of it
            addEffect(spec.id, spec.duration, spec.amplifier, spec.showIcon);
            continue;
        }
        const int amplifier = std::min(spec.amplifier, 10);
        if (spec.id == "instant_health" || spec.id == "instant_damage" || spec.id == "saturation") {
            if (remote_ || dead_) continue;
            if (spec.id == "instant_health") {
                vitals_.health = std::min(vitals_.maxHealth, vitals_.health + static_cast<float>(4 << amplifier) * scale);
            } else if (spec.id == "instant_damage") {
                hurt(static_cast<float>(6 << amplifier) * scale, true);
            } else {
                vitals_.food = std::min(20, vitals_.food + static_cast<int>(static_cast<float>(amplifier + 1) * scale));
                vitals_.saturation = std::min(static_cast<float>(vitals_.food), vitals_.saturation + static_cast<float>(amplifier + 1) * scale);
            }
            continue;
        }
        // An effect too short to notice is not given at all (ThrownPotion.splash only adds one with more than 20 ticks left).
        const int ticks = splashDuration(spec.duration, distance);
        if (ticks > 0) addEffect(spec.id, ticks, spec.amplifier, spec.showIcon);
    }
}

// BottleItem.use: a glass bottle dipped in a water source becomes a bottle of water (a potion stack that holds "water", which is what a
// brewing recipe starts from). In creative the glass bottle stays and the water bottle is put in the inventory, as the game's
// ItemUtils.createFilledResult does.
bool GameSession::fillBottle(ItemStack& stack, bool offhand) {
    (void)offhand;
    if (remote_ || stack.isEmpty() || stack.type().name != "glass_bottle") return false;
    const Level& world = renderer_.level();
    const auto look = Look{player_.yaw, player_.pitch}.forward();
    const std::array<double, 3> eye = player_.eyePosition(partialTick_);
    // BottleItem on a cauldron: one of its levels of water goes into the bottle (CauldronInteraction's own WATER entry, through
    // AbstractCauldronBlock.useItemOn, which comes before the water a bottle is otherwise dipped in).
    if (useCauldron(eye, look, offhand)) return true;
    // The first water source along the look, five blocks out (BottleItem looks at the fluid it is dipped in; the same reach as a bucket).
    std::array<int, 3> found = {-1, -1, -1};
    std::array<int, 3> previous = {static_cast<int>(std::floor(eye[0])), static_cast<int>(std::floor(eye[1])), static_cast<int>(std::floor(eye[2]))};
    for (double t = 0.0; t <= kReach; t += 0.02) {
        const std::array<int, 3> cell = {static_cast<int>(std::floor(eye[0] + look[0] * t)), static_cast<int>(std::floor(eye[1] + look[1] * t)),
                                         static_cast<int>(std::floor(eye[2] + look[2] * t))};
        if (cell == previous) continue;
        if (cell[1] < kMinY || cell[1] >= kMaxY) break;
        const Block block = world.block(cell[0], cell[1], cell[2]);
        if (registry_->isAir(block)) {
            previous = cell;
            continue;
        }
        const StateInfo& info = registry_->state(block);
        if (!info.has(kStateLiquid)) break;  // a solid block is where the look stops
        if (info.has(kStateWater) && info.fluidLevel == 0) {  // (a source: flowing water cannot be dipped in)
            found = cell;
            break;
        }
        previous = cell;
    }
    if (found[0] < 0) return false;
    const auto bottle = itemRegistry().find("potion");
    if (!bottle) return false;
    ItemStack water(*bottle, 1);
    water.potion = makePotionContents("water");
    water.tintColor = water.potion.color;
    const std::array<double, 3> where = {found[0] + 0.5, found[1] + 0.5, found[2] + 0.5};
    playWorldSound("item.bottle.fill", SoundSource::Players, 1.0f, 1.0f, &where);
    if (creative()) {
        if (!inventory_.add(water)) dropFromPlayer(water);
        return true;
    }
    stack.shrink(1);
    if (stack.isEmpty()) {
        stack = std::move(water);  // (the glass bottle becomes the bottle of water)
    } else if (!inventory_.add(water)) {
        dropFromPlayer(water);
    }
    return true;
}

// SplashPotionItem.use: a splash (or lingering) potion is thrown out of the eye at half a block a tick, twenty degrees up
// (ThrownPotion's shootFromRotation), with the little scatter a throw has; the bottle is used up (not in creative).
bool GameSession::throwPotion(ItemStack& stack, bool offhand) {
    (void)offhand;
    if (remote_ || stack.isEmpty()) return false;
    const std::string& name = stack.type().name;
    if (name != "splash_potion" && name != "lingering_potion") return false;
    const PotionContents contents = potionOfStack(stack);
    const auto look = Look{player_.yaw, player_.pitch}.forward();
    const std::array<double, 3> eye = player_.eyePosition(partialTick_);
    LocalPotion potion;
    potion.contents = contents;
    potion.item = stack.item;
    potion.dimension = dimension_;
    potion.x = eye[0] + look[0] * 0.3;
    potion.y = eye[1] - 0.1;
    potion.z = eye[2] + look[2] * 0.3;
    potion.xo = potion.x;
    potion.yo = potion.y;
    potion.zo = potion.z;
    // shootFromRotation(player, pitch, yaw, -20, 0.5, 1): the way the player looks, twenty degrees up, normalised, scattered by a
    // triangle of a hundredth either way, then scaled to half a block a tick.
    const double yaw = radians(player_.yaw), pitch = radians(player_.pitch - 20.0f);
    double dir[3] = {-std::sin(yaw) * std::cos(pitch), -std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
    const double length = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
    if (length > 0.0) {
        for (double& d : dir) d /= length;
    }
    for (double& d : dir) d = (d + static_cast<double>(randomFloat() - randomFloat()) * 0.0172275) * 0.5;
    potion.vx = dir[0];
    potion.vy = dir[1];
    potion.vz = dir[2];
    potions_.push_back(std::move(potion));
    playWorldSound("entity.splash_potion.throw", SoundSource::Players, 0.5f, 0.4f / (randomFloat() * 0.4f + 0.8f) + 0.1f);
    if (!creative()) {
        stack.shrink(1);
        if (stack.isEmpty()) stack = ItemStack();
    }
    return true;
}

// One game tick of every bottle in the air (Projectile.tick with ThrowableProjectile's fall): it steps, breaks on what it runs into —
// a block, a mob, or the floor of the world — and is slowed and falls the rest of the time.
void GameSession::tickPotions() {
    if (potions_.empty()) return;
    for (auto it = potions_.begin(); it != potions_.end();) {
        LocalPotion& p = *it;
        if (p.dimension != dimension_) {  // (a bottle left behind in another dimension is gone with the world it was in)
            it = potions_.erase(it);
            continue;
        }
        p.xo = p.x;
        p.yo = p.y;
        p.zo = p.z;
        ++p.age;
        const int blockX = static_cast<int>(std::floor(p.x)), blockZ = static_cast<int>(std::floor(p.z));
        if (p.throwable == "ender_eye") {
            // EyeOfEnder.tick from vanilla 26.3: move first, then gently
            // adjust horizontal speed toward the signal target and choose the
            // vertical direction from the target height.
            const double nx = p.x + p.vx, ny = p.y + p.vy, nz = p.z + p.vz;
            if (p.hasTarget) {
                const double dx = p.targetX - nx, dz = p.targetZ - nz;
                const double horizontal = std::sqrt(dx * dx + dz * dz);
                if (horizontal > 1.0e-9) {
                    const double oldHorizontal = std::sqrt(p.vx * p.vx + p.vz * p.vz);
                    double wantedSpeed = oldHorizontal + (horizontal - oldHorizontal) * 0.0025;
                    double movementY = p.vy;
                    if (horizontal < 1.0) {
                        wantedSpeed *= 0.8;
                        movementY *= 0.8;
                    }
                    const double wantedMovementY = ny - p.vy < p.targetY ? 1.0 : -1.0;
                    p.vx = dx / horizontal * wantedSpeed;
                    p.vz = dz / horizontal * wantedSpeed;
                    p.vy = movementY + (wantedMovementY - movementY) * 0.015;
                }
            }
            p.x = nx;
            p.y = ny;
            p.z = nz;
            if (particles_.hasSprites("portal")) {
                particles_.spawnNamed("portal", nx - p.vx * 0.25, ny - p.vy * 0.25 - 0.5, nz - p.vz * 0.25, p.vx, p.vy, p.vz);
            }
            if (p.age > 80) {
                breakThrowable(p);
                it = potions_.erase(it);
                continue;
            }
            ++it;
            continue;
        }
        if (!renderer_.level().isLoaded(blockX, blockZ)) {  // (a bottle that flew into a chunk that is not there waits where it is)
            ++it;
            continue;
        }
        p.x += p.vx;
        p.y += p.vy;
        p.z += p.vz;
        const Aabb box = {p.x - kPotionHalf, p.y - kPotionHalf, p.z - kPotionHalf, p.x + kPotionHalf, p.y + kPotionHalf, p.z + kPotionHalf};
        bool hit = false;
        const Level& world = renderer_.level();
        for (int cy = static_cast<int>(std::floor(box.minY)); cy <= static_cast<int>(std::floor(box.maxY)) && !hit; ++cy) {
            for (int cx = static_cast<int>(std::floor(box.minX)); cx <= static_cast<int>(std::floor(box.maxX)) && !hit; ++cx) {
                for (int cz = static_cast<int>(std::floor(box.minZ)); cz <= static_cast<int>(std::floor(box.maxZ)) && !hit; ++cz) {
                    if (cy < kMinY) {
                        hit = true;  // the floor of the world
                        break;
                    }
                    const Block block = world.block(cx, cy, cz);
                    // Water is what a bottle falls through; a thrown snowball, egg, pearl or wind charge breaks on it (ThrowableProjectile
                    // hits the block, and water is one).
                    if (registry_->isAir(block) || (p.throwable.empty() && FluidSimulator::waterAt(block).water)) continue;
                    const VoxelShape shape = collisionShapes().shape(block);
                    if (!shape.empty() && shape.intersects(box, cx, cy, cz)) hit = true;
                }
            }
        }
        if (!hit && mobSim_) {
            for (const Mob& m : mobSim_->mobs()) {
                if (!m.dead() && box.intersects(m.box())) {
                    hit = true;
                    break;
                }
            }
        }
        const int bx = static_cast<int>(std::floor(p.x)), by = static_cast<int>(std::floor(p.y)), bz = static_cast<int>(std::floor(p.z));
        const bool water = by >= kMinY && by < kMaxY && FluidSimulator::waterAt(world.block(bx, by, bz)).water;
        const double drag = water ? kPotionWaterDrag : kPotionDrag;
        p.vx *= drag;
        p.vz *= drag;
        p.vy = p.vy * drag - kPotionGravity;
        if (hit || p.age > kPotionMaxAge) {
            if (hit) {
                if (p.throwable.empty()) splashPotion(p);
                else breakThrowable(p);
            }
            it = potions_.erase(it);
            continue;
        }
        ++it;
    }
}

// ThrownPotion.splash: the bottle breaks, and every body in the box four blocks either way and two up and down gets its effects, each
// times how close it stood. Falcon's mobs have no effects of their own (world/mob.hpp), so the player is the body here.
void GameSession::splashPotion(const LocalPotion& potion) {
    const std::array<double, 3> where = {potion.x, potion.y, potion.z};
    playWorldSound("entity.splash_potion.break", SoundSource::Neutral, 1.0f, randomFloat() * 0.1f + 0.9f, &where);
    if (remote_ || dead_) return;
    const double dx = player_.x - potion.x, dy = player_.y + 0.9 - potion.y, dz = player_.z - potion.z;
    if (std::abs(dx) >= kSplashRadius || std::abs(dz) >= kSplashRadius || std::abs(dy) >= kSplashRadius + 1.0) return;
    const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (distance >= kSplashRadius) return;  // (too far: ThrownPotion.splash gives it nothing at all)
    applyPotionEffects(potion.contents, distance);
    falcon::log::line("a thrown potion of %s broke at %.2f %.2f %.2f, %.1f blocks from the player\n", potion.contents.type.c_str(), potion.x, potion.y, potion.z,
                      distance);  // (a test aid)
}

// ThrowableItemProjectile.onHit for the four things that are not a bottle. A snowball and an egg hurt a blaze and the ender dragon for
// three points and nothing else (Snowball.onHitEntity, ThrownEgg.onHitEntity: any other body is pushed, not hurt); an ender pearl takes
// its thrower after it (ThrownEnderpearl.hitEntity); and a wind charge bursts, pushing what stands within a block and a half of it away
// without hurting it (WindCharge's explosion, which breaks no block).
void GameSession::breakThrowable(const LocalPotion& shot) {
    const std::array<double, 3> where = {shot.x, shot.y, shot.z};
    const std::string& kind = shot.throwable;
    if (kind == "ender_pearl") {
        // ThrownEnderpearl: one pearl in twenty brings an endermite with it, and it appears where the thrower *was* (the game
        // creates it at the owner's position before the teleport), and only where the world is spawning monsters at all
        // (ServerLevel.isSpawningMonsters: not on peaceful, and with doMobSpawning on).
        if (!remote_ && !dead_ && mobSim_ != nullptr && difficulty_ > 0 && gameRuleOn("spawn_monsters") &&
            randomFloat() < projectiles::kPearlEndermiteChance) {
            mobSim_->spawn("endermite", player_.x, player_.y, player_.z);  // (not persistent: it despawns like any other)
            log::line("ender pearl: an endermite came with it at %.2f %.2f %.2f\n", player_.x, player_.y, player_.z);  // (a test aid)
        }
        teleportToPearl(shot);
        return;
    }
    if (kind == "ender_eye") {
        // EyeOfEnder: it breaks with a small burst of purple and drops itself four times in five (the other throw is lost).
        playWorldSound("entity.ender_eye.death", SoundSource::Players, 0.8f, 0.8f + randomFloat() * 0.4f, &where);
        if (!remote_ && !dead_ && shot.surviveAfterDeath) {
            itemEntities_.spawn(ItemStack(shot.item, 1), shot.x, shot.y, shot.z, 0.0, 0.0, 0.0, 10, randomFloat() * 6.2831855f);
        }
        log::line("eye of ender broke at %.2f %.2f %.2f\n", shot.x, shot.y, shot.z);  // (a test aid)
        return;
    }
    if (kind == "wind_charge") {
        playWorldSound("item.wind_charge.wind_burst", SoundSource::Neutral, 1.0f, 1.0f, &where);
        constexpr double kRadius = 1.5;
        if (mobSim_ != nullptr) {
            std::vector<int> near;  // (the ids first: nothing is changed while the list is walked)
            for (const Mob& m : mobSim_->mobs()) {
                const double dx = m.x - shot.x, dy = m.y + static_cast<double>(m.height) / 2.0 - shot.y, dz = m.z - shot.z;
                if (m.dead() || dx * dx + dy * dy + dz * dz > kRadius * kRadius) continue;
                near.push_back(m.id);
            }
            for (const int id : near) {
                const Mob* m = mobSim_->find(id);
                if (m == nullptr) continue;
                mobSim_->push(id, 0.5f, shot.x - m->x, shot.z - m->z);  // (away from the burst)
            }
        }
        const double dx = player_.x - shot.x, dy = player_.y + 0.9 - shot.y, dz = player_.z - shot.z;
        const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (!remote_ && !dead_ && distance < kRadius && distance > 1.0e-4) {
            const double push = 0.5 * (1.0 - distance / kRadius) + 0.25;
            player_.vx += dx / distance * push;
            player_.vy += 0.25 + push * 0.5;
            player_.vz += dz / distance * push;
            player_.fallDistance = 0.0;
        }
        falcon::log::line("a wind charge burst at %.2f %.2f %.2f\n", shot.x, shot.y, shot.z);  // (a test aid)
        return;
    }
    // A snowball or an egg. The game's own rule: three points against a blaze or the ender dragon, nothing against any other body, and
    // every body it meets is pushed away from it.
    if (mobSim_ == nullptr) return;
    for (const Mob& m : mobSim_->mobs()) {
        if (m.dead()) continue;
        const Aabb box = m.box();
        if (shot.x < box.minX - projectiles::kThrowableHalf || shot.x > box.maxX + projectiles::kThrowableHalf || shot.z < box.minZ - projectiles::kThrowableHalf ||
            shot.z > box.maxZ + projectiles::kThrowableHalf || shot.y < box.minY - projectiles::kThrowableHalf || shot.y > box.maxY + projectiles::kThrowableHalf) {
            continue;
        }
        const std::string species = m.species != nullptr ? m.species->id : std::string();
        if (species == "blaze" || species == "ender_dragon") {
            mobSim_->hurt(m.id, projectiles::kThrowableHurt, player_.x, player_.z, 0.5f, true);
        } else {
            mobSim_->push(m.id, 0.5f, shot.x - m.x, shot.z - m.z);
        }
        falcon::log::line("a %s broke on %s #%d at %.2f %.2f %.2f\n", kind.c_str(), species.c_str(), m.id, shot.x, shot.y, shot.z);  // (a test aid)
        return;  // (ThrowableProjectile hits one body at most)
    }
}

// The bottle in the air, drawn as the item it is (the game draws a ThrownPotion as its own sprite, turning as it flies).
void GameSession::renderPotions(const std::array<double, 3>& camPos) {
    // (the thrown tridents are drawn here too: they are the other thing the player has in the air, and renderGroundItems draws both)
    renderPlayerTridents(camPos);
    if (remote_ || potions_.empty()) return;
    std::vector<ItemEntity> shown;
    for (const LocalPotion& p : potions_) {
        if (p.dimension != dimension_) continue;
        if (!renderer_.isChunkVisible(chunkOf(static_cast<int>(std::floor(p.x))), chunkOf(static_cast<int>(std::floor(p.z))))) continue;
        const double dx = p.x - camPos[0], dz = p.z - camPos[2];
        if (dx * dx + dz * dz > 64.0 * 64.0) continue;
        ItemEntity e;
        e.stack = ItemStack(p.item, 1);
        e.stack.potion = p.contents;
        if (!p.contents.isEmpty()) e.stack.tintColor = p.contents.color;
        e.x = p.x;
        e.y = p.y;
        e.z = p.z;
        e.xo = p.xo;
        e.yo = p.yo;
        e.zo = p.zo;
        e.age = p.age;
        e.pickupDelay = ItemEntity::kNeverPickUp;
        e.noBob = p.throwable == "ender_eye";
        shown.push_back(std::move(e));
    }
    if (!shown.empty()) hand_.renderGroundItems(renderer_, renderer_.viewProjection(), camPos, shown, partialTick_);
}

}  // namespace falcon
