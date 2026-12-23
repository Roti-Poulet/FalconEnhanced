#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/game/block_placement.hpp"
#include "falcon/game/effect_rules.hpp"
#include "falcon/world/block_outlines.hpp"
#include "falcon/game/creative_tabs.hpp"
#include "falcon/game/item_names.hpp"
#include "falcon/game/item_render.hpp"
#include "falcon/game/menu_background.hpp"
#include "falcon/platform/memory.hpp"
#include "falcon/util/log.hpp"
#include "falcon/util/text_util.hpp"
#include "falcon/world/recipes.hpp"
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
#include <vector>

#include <GLFW/glfw3.h>

// GameSession: what the player does to blocks: digging, drops, placing, fire starters, the right click.

namespace falcon {

// A block broken in survival drops its item into the world (Block.popResource): a little above the middle of the block, thrown up a little.
// What drops is the block's loot table (data/minecraft/loot_table/blocks), and only when the tool in the hand is the right one for the block
// (a block of stone dug by hand gives nothing; with a pickaxe it gives cobblestone).
void GameSession::collectDrop(Block broken, int x, int y, int z, const ItemStack& tool, bool correctTool) {
    if (!correctTool) return;
    std::vector<ItemStack> drops;
    if (loot_) {
        // (the luck effect weighs what the table picks; the tool's own fortune and silk touch are read by the table itself, in
        // world/loot.cpp: the table_bonus chances, the apply_bonus formulas and the tool/can_silk_touch predicate)
        drops = loot_->drops(broken, tool, rng_, lootLuck());
    } else if (const Item own = itemRegistry().itemOfBlock(registry_->state(broken).block); own != Item::Air) {
        drops.emplace_back(own, 1);
    }
    const auto jitter = [this] { return static_cast<double>(randomFloat()) * 0.5 - 0.25; };
    for (const ItemStack& drop : drops) {
        itemEntities_.spawn(drop, x + 0.5 + jitter(), y + 0.5 + jitter() - 0.125, z + 0.5 + jitter(), static_cast<double>(randomFloat()) * 0.2 - 0.1, 0.2,
                            static_cast<double>(randomFloat()) * 0.2 - 0.1, 10, randomFloat() * 6.2831855f);
    }
}

// --hurt: a scripted blow to every mob of one type, in place (no knockback). The frames of invulnerability a blow leaves behind are cleared
// first, so two blows a few seconds apart both count and a run can wear the dragon down to nothing. It counts as the player's blow, so what
// a mob pays for dying (its experience, as orbs) is dropped here as it is for a kill by hand.
int GameSession::hurtMobsOfType(const std::string& species, float amount) {
    if (!mobSim_) return 0;
    int hit = 0;
    for (Mob& mob : mobSim_->mobs()) {
        if (mob.dead() || mob.species == nullptr || mob.species->id != species) continue;
        mob.invulnerable = 0;
        mobSim_->hurt(mob.id, amount, mob.x, mob.z, 0.0f, true);
        ++hit;
    }
    return hit;
}

// Player.attack's damage: the item's damage (with the strength effect's own addition) scaled by how far the attack cooldown has come (0.2 to 1), half as much
// again for a critical hit (falling, in the open, once the cooldown is nearly up), and a falling mace's smash.
GameSession::Blow GameSession::blowDamage() {
    const ItemStack& held = inventory_.selectedItem();
    Blow blow;
    // MobEffects.DAMAGE_BOOST puts +3 on the ATTACK_DAMAGE attribute a level (the "effect.strength" modifier): it is part of the base the cooldown scales.
    const float base = (held.isEmpty() ? 1.0f : held.type().attackDamage()) + effectAttackDamageBonus(effectAmplifier("strength"));
    const float speed = held.isEmpty() ? 4.0f : held.type().attackSpeed();
    blow.strength = std::clamp((static_cast<float>(sinceAttack_) + 0.5f) / (20.0f / speed), 0.0f, 1.0f);
    blow.damage = base * (0.2f + blow.strength * blow.strength * 0.8f);
    blow.crit = blow.strength > 0.9f && player_.fallDistance > 0.0 && !player_.onGround && !player_.inWater && !player_.sprinting;
    if (blow.crit) blow.damage *= 1.5f;
    // MaceItem: a falling smash adds the smash_damage_per_fallen_block attribute a block fallen (4 points, three blocks of fall being
    // all the game counts) and uses the fall up. Density is that attribute: +0.5 a level from the data.
    if (!held.isEmpty() && held.type().name == "mace" && player_.fallDistance > 0.0 && !player_.onGround) {
        float perBlock = 4.0f;
        if (!held.enchantments.empty()) {
            if (const EnchantmentRegistry* registry = enchantments()) perBlock += enchantmentEffectValue(held, "minecraft:smash_damage_per_fallen_block", *registry);
        }
        const float fallen = static_cast<float>(std::min(player_.fallDistance, 3.0));
        blow.damage += perBlock * fallen;
        player_.fallDistance = 0.0;
        playWorldSound("item.mace.smash_ground", SoundSource::Players, 1.0f, 1.0f);
    }
    return blow;
}

// The player hits a mob: the blow, a push away that is stronger when sprinting, the weapon's own enchantments (knockback, fire aspect,
// sweeping edge), the sounds, and a weapon that wears a little.
void GameSession::attackMob(int id) {
    const ItemStack& held = inventory_.selectedItem();
    const Blow blow = blowDamage();
    const bool strong = blow.strength > 0.9f;
    const bool crit = blow.crit;
    const bool sprintHit = strong && player_.sprinting;
    std::string species;  // what is being hit: smite bites only the undead, bane of arthropods only arthropods (EnchantmentHelper.modifyDamage)
    bool wasAlive = false;
    double mobX = player_.x, mobZ = player_.z;  // where the victim stands: what a push is measured away from
    Aabb victimBox{player_.x - 0.3, player_.y, player_.z - 0.3, player_.x + 0.3, player_.y + 1.8, player_.z + 0.3};
    if (mobSim_) {
        for (const Mob& m : mobSim_->mobs()) {
            if (m.id != id) continue;
            wasAlive = !m.dead();
            if (m.species != nullptr) species = m.species->id;
            mobX = m.x;
            mobZ = m.z;
            victimBox = m.box();
        }
    }
    float damage = blow.damage;
    float knockback = 0.0f, igniteSeconds = 0.0f, sweeping = 0.0f;
    const EnchantmentRegistry* registry = held.enchantments.empty() ? nullptr : enchantments();
    if (registry != nullptr) {
        // sharpness, smite and bane of arthropods add to the blow after the cooldown and a crit have scaled it; impaling answers the
        // aquatic (#sensitive_to_impaling) the same way.
        damage += enchantmentAttackBonus(held, species, *registry);
        // minecraft:knockback pushes a second time, away from the player (EnchantmentHelper.modifyKnockback, the game's 0.5 a level).
        knockback = enchantmentEffectValue(held, "minecraft:knockback", *registry) * 0.5f;
        // fire aspect's minecraft:post_attack ignite: four seconds a level, on the victim (its direct attacker being this player).
        igniteSeconds = enchantmentIgniteSeconds(held, *registry);
        // sweeping edge's damage ratio (a fraction of the data: 0.5, 2/3 and 3/4 for levels I to III).
        sweeping = enchantmentAttribute(held, "sweeping_damage_ratio", 0.0f, *registry);
    }
    const std::string sound = crit ? "entity.player.attack.crit" : strong ? (player_.sprinting ? "entity.player.attack.knockback" : "entity.player.attack.strong") : "entity.player.attack.weak";
    playWorldSound(sound, SoundSource::Players, 1.0f, 1.0f);
    if (crit) {  // the stars of a critical hit around the victim's box (the server asks the client to show them with the animate packet)
        particles_.spawnAttack((victimBox.minX + victimBox.maxX) * 0.5, victimBox.minY, (victimBox.minZ + victimBox.maxZ) * 0.5,
                               victimBox.maxX - victimBox.minX, victimBox.maxY - victimBox.minY, false);
    }
    causeExhaustion(0.1f);  //
    bool hurtLanded = false;
    if (mobSim_) {
        // Two pushes, as the game does (LivingEntity.hurtServer: 0.4 away from the player; Player.attack: another 0.5 along where they look when they sprint): the second keeps only half of the first.
        hurtLanded = mobSim_->hurt(id, damage, player_.x, player_.z, 0.4f, true);
        if (hurtLanded && sprintHit) {
            const double yaw = static_cast<double>(player_.yaw) * 3.14159265358979 / 180.0;
            mobSim_->push(id, 0.5f, std::sin(yaw), -std::cos(yaw));
        }
        if (hurtLanded && knockback > 0.0f) mobSim_->push(id, knockback, player_.x - mobX, player_.z - mobZ);
        if (hurtLanded && igniteSeconds > 0.0f) {
            if (Mob* victim = mobSim_->find(id); victim != nullptr) victim->burn = std::max(victim->burn, static_cast<int>(std::lround(igniteSeconds * 20.0f)));
        }
        stats_["custom/damage_dealt"] += static_cast<std::int64_t>(std::lround(damage * 10.0f));
        if (wasAlive) {
            for (const Mob& m : mobSim_->mobs()) {
                if (m.id == id && (m.dead() || ((m.species->traits & kMobDragon) != 0 && m.dragonPhase == 9))) {
                    ++stats_["custom/mob_kills"];
                    ++stats_["killed/" + species];
                }
            }
        }
        // Sweeping edge (Player.attack): a charged sword blow also cuts what stands beside the victim — the victim's box grown by a
        // block each way and a quarter up and down — for 1 + the ratio of the blow's own damage, and pushes it away.
        if (sweeping > 0.0f && strong && !player_.sprinting) {
            const Aabb reach{victimBox.minX - 1.0, victimBox.minY - 0.25, victimBox.minZ - 1.0, victimBox.maxX + 1.0, victimBox.maxY + 0.25, victimBox.maxZ + 1.0};
            const float sweepDamage = 1.0f + sweeping * (held.isEmpty() ? 1.0f : held.type().attackDamage());
            std::vector<int> beside;  // (the ids first: a blow can take a mob out of the list the loop is walking)
            for (const Mob& m : mobSim_->mobs()) {
                if (m.id != id && !m.dead() && m.box().intersects(reach)) beside.push_back(m.id);
            }
            bool swept = false;
            for (const int other : beside) swept = mobSim_->hurt(other, sweepDamage, player_.x, player_.z, 0.4f, true) || swept;
            if (swept) playWorldSound("entity.player.attack.sweep", SoundSource::Players, 1.0f, 1.0f);
        }
    }
    if (!creative()) damageHeldTool(held.type().maxDamage > 0 && held.type().attackDamageBonus > 0.0f ? 1 : 0);
}

// How far the attack has charged, 0 to 1, over the 20 / attack speed ticks the held item takes (4 when the hand is empty).
// The attack indicator and the damage of a hit are both this.
float GameSession::attackStrengthScale() {
    const ItemStack& held = inventory_.selectedItem();
    const float speed = held.isEmpty() ? 4.0f : held.type().attackSpeed();
    return std::clamp((static_cast<float>(sinceAttack_) + static_cast<float>(partialTick_)) / (20.0f / speed), 0.0f, 1.0f);
}

void GameSession::damageHeldTool(int amount) {
    ItemStack& tool = inventory_.selectedItem();
    if (tool.isEmpty() || !tool.isDamageable() || amount <= 0) return;
    // A point of wear each, except what unbreaking saves (its remove_binomial roll).
    int wear = 0;
    for (int i = 0; i < amount; ++i) wear += wearSkipped(tool) ? 0 : 1;
    if (wear == 0) return;
    tool.damage += wear;
    if (tool.damage >= tool.maxDamage()) {  // worn out: it breaks, with its sound
        tool = ItemStack();
        playWorldSound("entity.item.break", SoundSource::Players, 0.8f, 0.8f + 0.4f * randomFloat());
    }
}

// TerrainParticle's colour in the game: 0.6 times the block's first tint source at the block's place (BlockColors.getTintSource(state, 0).colorAsTerrainParticle,
// then the particle's constructor). A grass block's tint source answers -1 there (BiomeColors is not asked: its bits are dirt, untinted), most blocks have no
// tint source at all; foliage, stems, sugar cane and water take their biome's colour.
void GameSession::spawnBlockBreakParticles(Block broken, int x, int y, int z) {
    const StateRender& state = models_.render(broken);
    if (registry_->isAir(broken)) return;
    std::uint32_t tint = 0xFFFFFF;
    if (registry_->type(broken).name != "grass_block") {
        int biome = -1;
        if (const Chunk* chunk = renderer_.level().chunk({chunkOf(x), chunkOf(z)}); chunk != nullptr && chunk->biomes) {
            biome = chunk->biomes->at(x & 15, y, z & 15);
        }
        tint = models_.tintColorForBiome(state, biome, x, z);
    }
    particles_.spawnTerrainParticles(x, y, z, static_cast<int>(state.particleLayer), tint, blockOutlines().shape(broken).boxes);
}

void GameSession::breakBlockAt(int x, int y, int z, bool survival) {
    const Block broken = renderer_.level().block(x, y, z);
    // Block.playerWillDestroy, which ServerPlayerGameMode.destroyBlock calls just before the block goes (the creative instant break goes through the
    // same call): a piece of string cut with shears in the main hand is left disarmed, which is what lets a tripwire line be taken apart without letting
    // it off. It has to run while the string is still there. (On a server the break is the server's: it disarms the line and this client is told.)
    if (redstone_ && !remote_ && !registry_->isAir(broken)) {
        redstone_->playerWillDestroy(x, y, z, inventory_.selectedItem().type().name == "shears");
    }
    setBlock(x, y, z, Block::Air);
    swingArm();
    if (registry_->isAir(broken)) return;
    // A sculk sensor within eight blocks hears the block come apart (VibrationSystem: BLOCK_DESTROY).
    if (redstone_) redstone_->vibrate(x, y, z, vibration::blockDestroy);
    // Falcon's own mods hear of it (kEventBlockBroken), by the name the game gives the block ("minecraft:stone").
    if (wasm::ModHost* wasmHost = wasmMods()) {
        const std::string& id = registry_->type(broken).name;
        wasmHost->blockBroken(x, y, z, id.find(':') == std::string::npos ? "minecraft:" + id : id);
    }
    ++stats_["mined/" + registry_->type(broken).name];
    if (survival) causeExhaustion(0.005f);  // (Player.destroyBlock's food exhaustion)
    {  // the break sound of the block, heard where it was (a fire put out hisses instead)
        const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
        const BlockType& type = registry_->type(broken);
        if (behaviours_ && behaviours_->isFire(registry_->state(broken).block)) {
            playWorldSound("block.fire.extinguish", SoundSource::Blocks, 0.5f, 2.6f + (randomFloat() - randomFloat()) * 0.8f, &where);
        } else {
            playBlockSound(broken, "break", breakOrPlaceMix(type.soundVolume, type.soundPitch), SoundSource::Blocks, &where);
        }
    }
    // Video Settings' Particles does not touch these: a broken block always throws its bits (ClientLevel.addDestroyBlockEffect is called straight from the
    // break event, past ClientLevel.addParticle). On a server that event comes with the server's answer, so it is not done twice here.
    if (!remote_) spawnBlockBreakParticles(broken, x, y, z);
    if (!survival || remote_ || !gameRuleOn("block_drops")) return;  // (on a server the loot is the server's)
    const ItemStack tool = inventory_.selectedItem();
    collectDrop(broken, x, y, z, tool, !mining_ || mining_->correctForDrops(tool, broken));
    // A tool wears by one use (more for some) from a block that was not instant to dig.
    if (!tool.isEmpty() && tool.type().isTool && registry_->state(broken).hardness != 0.0f) damageHeldTool(tool.type().toolDamagePerBlock);
}

// FlintAndSteelItem.useOn / FireChargeItem.useOn, and TntBlock.useItemOn for TNT: the block clicked decides.
bool GameSession::useFireStarter(const std::string& item, const BlockHit& hit) {
    if (!physics_ || !behaviours_) return false;
    const bool flint = item == "flint_and_steel";
    const Block clicked = renderer_.level().block(hit.x, hit.y, hit.z);
    const int index = registry_->state(clicked).block;
    const std::array<double, 3> where = {hit.x + 0.5, hit.y + 0.5, hit.z + 0.5};
    const auto spend = [&] {
        if (creative()) return;
        if (flint) {
            damageHeldTool(1);
        } else {
            ItemStack& held = inventory_.selectedItem();
            held.shrink(1);
            if (held.isEmpty()) held = ItemStack();
        }
    };
    if (behaviours_->isTnt(index)) {  // the TNT is lit where it stands: it becomes primed TNT
        setBlock(hit.x, hit.y, hit.z, Block::Air);
        physics_->primeTnt(hit.x, hit.y, hit.z);
        swingArm();
        spend();
        return true;
    }
    const std::string& name = registry_->type(index).name;
    if ((name.find("campfire") != std::string::npos || name.find("candle") != std::string::npos) && registry_->get(clicked, "lit") == "false" &&
        registry_->get(clicked, "waterlogged") != "true") {  // CampfireBlock.canLight, CandleBlock.canLight
        setBlock(hit.x, hit.y, hit.z, registry_->with(clicked, "lit", "true"));
        playWorldSound(flint ? "item.flintandsteel.use" : "item.firecharge.use", SoundSource::Blocks, 1.0f, flint ? randomFloat() * 0.4f + 0.8f : (randomFloat() - randomFloat()) * 0.2f + 1.0f, &where);
        swingArm();
        spend();
        return true;
    }
    const std::array<int, 3> at = hit.placePosition();
    if (!physics_->canPlaceFireAt(at[0], at[1], at[2])) return false;
    const std::array<double, 3> fireAt = {at[0] + 0.5, at[1] + 0.5, at[2] + 0.5};
    playWorldSound(flint ? "item.flintandsteel.use" : "item.firecharge.use", SoundSource::Blocks, 1.0f, flint ? randomFloat() * 0.4f + 0.8f : (randomFloat() - randomFloat()) * 0.2f + 1.0f, &fireAt);
    setBlock(at[0], at[1], at[2], physics_->fireStateAt(at[0], at[1], at[2]));
    swingArm();
    spend();
    return true;
}

void GameSession::swingArm(bool offhand) {
    hand_.swing(offhand);
    if (remote_) remote_->sendSwing();
}

// MultiPlayerGameMode.stopDestroyBlock: a dig that is let go of before it is done is told to the server as aborted.
void GameSession::stopDigging(bool abort) {
    if (abort && digPos_ && remote_) remote_->sendDig(net::kActionAbortDestroy, (*digPos_)[0], (*digPos_)[1], (*digPos_)[2], digFace_);
    digPos_.reset();
    digProgress_ = 0.0f;
    digTicks_ = 0;
}

// Survival digging, as MultiPlayerGameMode does it. The click starts it (a block that is instant to dig goes at once); each game tick after that takes
// another share off the block until it is gone, then comes a pause of 5 ticks. Aiming at another block, or another item in the hand, starts over.
void GameSession::digSurvival(double dt, bool fresh) {
    ItemStack& tool = inventory_.selectedItem();
    if (!target_ || (digPos_ && (*digPos_ != std::array<int, 3>{target_->x, target_->y, target_->z} || digItem_ != tool.item))) stopDigging();
    if (!target_) return;
    const std::array<int, 3> pos = {target_->x, target_->y, target_->z};
    // The submerged mining speed attribute (Player.getAttributeValue): a fifth of the dig speed with the eyes under water, and aqua
    // affinity's add_multiplied_total of 4 takes it back to all of it (the game's 0.2 * (1 + 4)).
    float submerged = 0.2f;
    const ItemStack& helmet = inventory_.item(Inventory::kHead);
    if (!helmet.isEmpty() && !helmet.enchantments.empty()) {
        if (const EnchantmentRegistry* registry = enchantments()) submerged = enchantmentAttribute(helmet, "submerged_mining_speed", 0.2f, *registry);
    }
    const auto perTick = [&](Block b) {
        // (haste and mining fatigue, and what the tool's efficiency adds: Player.getDigSpeed)
        return mining_ ? mining_->progressPerTick(tool, b, player_.onGround, player_.isUnderWater(), digSpeedMultiplier(), toolEfficiencyBonus(tool), submerged) : 1.0f;
    };
    if (fresh) digClock_ = 0.0;
    digClock_ += dt;
    int ticks = static_cast<int>(digClock_ / kTickSeconds);
    digClock_ -= ticks * kTickSeconds;
    for (; ticks > 0 && digDelay_ > 0; --ticks) --digDelay_;  // (the pause only runs while the button is held)
    if (!digPos_) {
        const Block block = renderer_.level().block(pos[0], pos[1], pos[2]);
        if (registry_->isAir(block) || pos[1] <= kMinY) return;
        if (digDelay_ > 0 && !fresh) return;
        digFace_ = target_->face;
        if (remote_) remote_->sendDig(net::kActionStartDestroy, pos[0], pos[1], pos[2], digFace_);  // (also for a block that goes at once)
        if (perTick(block) >= 1.0f) {
            breakBlockAt(pos[0], pos[1], pos[2], true);
            return;
        }
        digPos_ = pos;
        digProgress_ = 0.0f;
        digTicks_ = 0;
        digItem_ = tool.item;
        swingArm();
        return;
    }
    for (; ticks > 0 && digPos_; --ticks) {
        const Block block = renderer_.level().block(pos[0], pos[1], pos[2]);
        if (registry_->isAir(block)) {
            stopDigging();
            break;
        }
        digProgress_ += perTick(block);
        if (digTicks_ % 4 == 0) {  // the hit sound, every fourth tick: quieter and lower than the break
            const std::array<double, 3> where = {pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5};
            const BlockType& type = registry_->type(block);
            playBlockSound(block, "hit", {(type.soundVolume + 1.0f) / 8.0f, type.soundPitch * 0.5f}, SoundSource::Blocks, &where);
        }
        ++digTicks_;
        swingArm();
        if (digProgress_ >= 1.0f) {
            if (remote_) remote_->sendDig(net::kActionStopDestroy, pos[0], pos[1], pos[2], digFace_);  // the block is done
            breakBlockAt(pos[0], pos[1], pos[2], true);
            stopDigging(false);
            digDelay_ = 5;
        }
    }
}

// MultiPlayerGameMode.useItemOn on a server: the click is told with where on the block it hit; the server decides what it does (opens a door, puts the block
// down ...) and says so in block changes. True when the click can also be played out here at once (a block in the hand put down on a block that does not answer to
// a click, or any block when sneaking), so that the new block does not wait for the answer.
bool GameSession::useItemRemote() {
    const std::array<double, 3> eye = player_.eyePosition(partialTick_);
    const auto look = Look{player_.yaw, player_.pitch}.forward();
    // The main hand first; when it holds nothing that can be put down and the offhand does, the offhand is the one the server is told about
    // (A use press walks the two hands in that order until one of them does something).
    const bool offHand = inventory_.selectedItem().type().blockIndex < 0 && inventory_.offhand().type().blockIndex >= 0;
    remote_->sendUseItemOn(target_->x, target_->y, target_->z, target_->face, eye[0] + look[0] * target_->distance - target_->x, eye[1] + look[1] * target_->distance - target_->y,
                           eye[2] + look[2] * target_->distance - target_->z, offHand);
    const ItemStack& held = offHand ? inventory_.offhand() : inventory_.selectedItem();
    if (player_.sneaking && !held.isEmpty()) return true;
    const std::string& name = registry_->type(registry_->state(renderer_.level().block(target_->x, target_->y, target_->z)).block).name;
    static const char* const kAnswers[] = {"door", "trapdoor", "button", "lever", "chest", "barrel", "furnace", "smoker", "crafting_table", "anvil", "_bed", "shulker_box", "hopper",
                                           "dispenser", "dropper", "note_block", "jukebox", "cauldron", "composter", "lectern", "loom", "grindstone", "stonecutter", "cartography_table",
                                           "smithing_table", "enchanting_table", "brewing_stand", "beacon", "command_block", "repeater", "comparator", "daylight_detector", "fence_gate",
                                           "_sign", "bell", "respawn_anchor", "cake", "flower_pot", "ender_chest", "crafter", "vault", "decorated_pot", "candle", "campfire", "end_portal_frame"};
    for (const char* part : kAnswers) {
        if (name.find(part) != std::string::npos) {
            swingArm(offHand);
            return false;
        }
    }
    return true;
}

void GameSession::interact(double dt, bool active) {
    if (sleeping_) return;
    const auto look = Look{player_.yaw, player_.pitch}.forward();
    const std::array<double, 3> eye = player_.eyePosition(partialTick_);
    target_ = raycastBlocks(renderer_.level(), eye, look, kReach);
    // End portal frames have a raised outline. If a stale or minimal outline table omitted that shape, the normal ray
    // would miss the frame and the EnderEyeItem fallback would launch the eye. A frame-specific cell probe keeps the
    // interaction reliable without changing how any other block is aimed at.
    const bool holdingEye = inventory_.selectedItem().type().name == "ender_eye" || inventory_.offhand().type().name == "ender_eye";
    if (holdingEye) {
        const double probeLimit = target_ ? std::min(kReach, target_->distance + 0.05) : kReach;
        for (double distance = 0.0; distance <= probeLimit; distance += 0.025) {
            const int bx = static_cast<int>(std::floor(eye[0] + look[0] * distance));
            const int by = static_cast<int>(std::floor(eye[1] + look[1] * distance));
            const int bz = static_cast<int>(std::floor(eye[2] + look[2] * distance));
            if (by < kMinY || by >= kMaxY) continue;
            if (!isBlockNamed(renderer_.level().block(bx, by, bz), "end_portal_frame")) continue;
            const int face = std::abs(look[0]) >= std::abs(look[1]) && std::abs(look[0]) >= std::abs(look[2]) ? (look[0] > 0.0 ? kWest : kEast) :
                             std::abs(look[1]) >= std::abs(look[2]) ? (look[1] > 0.0 ? kDown : kUp) : (look[2] > 0.0 ? kNorth : kSouth);
            target_ = BlockHit{bx, by, bz, face, distance};
            if (std::getenv("FALCON_USE_LOG") != nullptr) falcon::log::line("--use: Ender Eye targeted frame %d %d %d at %.3f\n", bx, by, bz, distance);
            break;
        }
    }
    breakCooldown_ = std::max(0.0, breakCooldown_ - dt);
    placeCooldown_ = std::max(0.0, placeCooldown_ - dt);
    if (!active) {  // a screen open lets go of a toggled key
        attackLatched_ = useLatched_ = attackRawO_ = useRawO_ = false;
        useHeld_ = false;
        interactionWasActive_ = false;
        if (usingSpyglass_) stopUsingSpyglass();
        return;
    }
    // Spectators do nothing; adventure players cannot break or place blocks (on a server they can still hit).
    if (info_.gameType == 3 || (info_.gameType == 2 && !remote_)) return;

    if (!interactionWasActive_) {  // a screen has just closed: the button that closed it is not an attack or a use
        interactionWasActive_ = true;
        attackHoldOff_ = isDown("key.attack");
        useHoldOff_ = isDown("key.use");
    }
    // ToggleKeyMapping: with the option on a press switches the action on or off instead of holding it.
    const bool attackRaw = isDown("key.attack"), useRaw = isDown("key.use");
    if (attackHoldOff_ && !attackRaw) attackHoldOff_ = false;
    if (useHoldOff_ && !useRaw) useHoldOff_ = false;
    const bool attackDown = attackRaw && !attackHoldOff_;
    const bool useDown = useRaw && !useHoldOff_;
    if (attackDown && !attackRawO_) attackLatched_ = !attackLatched_;
    if (useDown && !useRawO_) useLatched_ = !useLatched_;
    attackRawO_ = attackDown;
    useRawO_ = useDown;
    bool attack = services_.options.toggleAttack ? attackLatched_ : attackDown;
    const bool use = services_.options.toggleUse ? useLatched_ : useDown;
    if (std::getenv("FALCON_USE_LOG") != nullptr) {  // (a test aid: the use key and whether a screen is taking the tick)
        static int lastUseState = -1, lastActiveState = -1;
        if (static_cast<int>(use) != lastUseState || static_cast<int>(active) != lastActiveState) {
            lastUseState = use ? 1 : 0;
            lastActiveState = active ? 1 : 0;
            falcon::log::line("--use: use %d, active %d, using %d, held %d\n", use ? 1 : 0, active ? 1 : 0, usingRemote_ ? 1 : 0, useHeld_ ? 1 : 0);
        }
    }
    bool hitEntity = false;  // this click hit a mob, not the block behind it
    useHeld_ = use;
    const bool pressed = attack;
    const bool freshPress = pressed && !digHeld_;
    // Spears reach four blocks (the game's item attribute): the entity pick, not the block ray,
    // uses this.
    const ItemStack& aimed = inventory_.selectedItem();
    const std::string& aimedName = aimed.type().name;
    const bool spear = !aimed.isEmpty() && aimedName.size() > 6 && aimedName.compare(aimedName.size() - 6, 6, "_spear") == 0;
    const double entityReach = spear ? 4.0 : 3.0;
    // A use press walks the two hands: the main hand first, then the offhand when the
    // main one has nothing that can be used (a sword or a pickaxe, say) or is empty.
    ItemStack& mainStack = inventory_.selectedItem();
    const std::string mainName = mainStack.isEmpty() ? std::string() : mainStack.type().name;
    bool mainUse = false;
    if (!mainStack.isEmpty()) {
        mainUse = mainStack.type().blockIndex >= 0 || mainStack.type().consumable || mainStack.type().armorSlot != EquipSlot::None ||
                  !mainStack.type().spawnEntityOrDerived().empty();
        static const char* const kUseItems[] = {"compass", "spyglass", "goat_horn", "firework_rocket", "flint_and_steel", "fire_charge", "ender_eye", "bucket", "water_bucket",
                                                "lava_bucket", "milk_bucket", "powder_snow_bucket", "shield", "trident", "bow", "crossbow", "fishing_rod", "lead", "brush",
                                                "shears", "honey_bottle", "saddle", "name_tag", "bone", "item_frame", "glow_item_frame", "painting", "armor_stand",
                                                "end_crystal", "egg", "snowball", "ender_pearl", "experience_bottle", "wind_charge", "minecart", "oak_boat", "splash_potion",
                                                "lingering_potion", "glass_bottle"};
        for (const char* name : kUseItems) if (mainName == name) mainUse = true;
        if (mainName.ends_with("_boat") || mainName.ends_with("_raft") || mainName.ends_with("_minecart") || mainName.ends_with("_bucket") || mainName.ends_with("_shovel") ||
            mainName.ends_with("_hoe") || mainName.ends_with("_spear")) mainUse = true;
        if (mainName.ends_with("_sword") || mainName.ends_with("_pickaxe") || mainName == "mace") mainUse = false;
        if (mainName.ends_with("_axe")) {  // the axe strips only a log, wood, stem or hyphae; elsewhere the offhand may act
            mainUse = false;
            if (target_) {
                const std::string& clicked = registry_->type(registry_->state(renderer_.level().block(target_->x, target_->y, target_->z)).block).name;
                mainUse = clicked.find("_log") != std::string::npos || clicked.find("_wood") != std::string::npos ||
                          clicked.find("_stem") != std::string::npos || clicked.find("_hyphae") != std::string::npos || clicked == "bamboo_block";
            }
        }
    }
    const bool useOffHand = !mainUse && !inventory_.offhand().isEmpty();
    ItemStack& useStack = useOffHand ? inventory_.offhand() : mainStack;
    const bool useSpear = !useStack.isEmpty() && useStack.type().name.size() > 6 && useStack.type().name.compare(useStack.type().name.size() - 6, 6, "_spear") == 0;
    // EndPortalFrameBlock.useItemOn must run before ThrowableItemProjectile.use. The frame is a raised block and
    // stale outline data can otherwise leave the generic Ender Eye path with the click, launching the eye instead.
    if (use && !remote_ && !useStack.isEmpty() && useStack.type().name == "ender_eye" && target_) {
        const Block frame = renderer_.level().block(target_->x, target_->y, target_->z);
        if (isBlockNamed(frame, "end_portal_frame") && registry_->get(frame, "eye") != "true") {
            if (std::getenv("FALCON_USE_LOG") != nullptr) falcon::log::line("--use: filling End Portal frame %d %d %d\n", target_->x, target_->y, target_->z);
            setBlock(target_->x, target_->y, target_->z, registry_->with(frame, "eye", "true"));
            const std::array<double, 3> where = {target_->x + 0.5, target_->y + 0.5, target_->z + 0.5};
            playWorldSound("block.end_portal_frame.fill", SoundSource::Blocks, 1.0f, 1.0f, &where);
            swingArm(useOffHand);
            if (!creative()) {
                useStack.shrink(1);
                if (useStack.isEmpty()) useStack = ItemStack();
            }
            tryActivateEndPortal(target_->x, target_->y, target_->z);
            placeCooldown_ = kPlaceDelay;
            return;
        }
    }
    if (remote_ && attack) {  // a player or mob under the crosshair, nearer than what is behind it, is hit (not dug at): the server is told, the arm swings, the attack timer starts over
        const int entity = entityUnderCrosshair(eye, look, std::min(entityReach, target_ ? target_->distance : entityReach));
        if (entity >= 0) {
            stopDigging();
            if (freshPress) {
                remote_->sendAttack(entity);
                swingArm();
                hand_.resetAttackStrength();
                sinceAttack_ = 0;  // the cooldown starts over on the client too, like the server's answer
            }
            attack = false;
            hitEntity = true;
            breakCooldown_ = kRepeatDelay;  // one click = one hit, not two
        }
    }
    // A left click at nothing still swings the arm, and the server is told (ServerboundSwingPacket): a plugin that answers a swing - a lobby selector that
    // reacts to the air, a "hit it to use it" item - hears it exactly as it does from the game, which swings whether or not something is in reach.
    if (remote_ && attack && freshPress && !hitEntity && !target_.has_value()) swingArm();
    if (!remote_ && attack && info_.gameType != 3 && (mobSim_ || !localBoats_.empty() || !localMinecarts_.empty() || !localHangings_.empty() || !modEntities().empty())) {  // a mob, boat, cart, painting or mod entity under the crosshair, nearer than what is behind it, is hit (not dug at)
        const double pickReach = std::min(entityReach, target_ ? target_->distance : entityReach);
        double mobDistance = pickReach, boatDistance = pickReach, cartDistance = pickReach, hangingDistance = pickReach, modEntityDistance = pickReach;
        const int mob = mobSim_ ? mobSim_->pick(eye, look, pickReach, &mobDistance) : -1;
        const int boat = localBoatUnderCrosshair(eye, look, pickReach, &boatDistance);
        const int cart = localMinecartUnderCrosshair(eye, look, pickReach, &cartDistance);
        const int hanging = localHangingUnderCrosshair(eye, look, pickReach, &hangingDistance);
        const int modEntity = modEntityUnderCrosshair(eye, look, pickReach, &modEntityDistance);
        // Whichever of them the line meets first is the one that is hit.
        int nearest = -1;
        double nearestDistance = pickReach;
        const auto consider = [&](int kind, int id, double distance) {
            if (id >= 0 && distance <= nearestDistance) {
                nearest = kind;
                nearestDistance = distance;
            }
        };
        consider(0, mob, mobDistance);
        consider(1, boat, boatDistance);
        consider(2, cart, cartDistance);
        consider(3, hanging, hangingDistance);
        consider(4, modEntity, modEntityDistance);
        if (nearest >= 0) {
            stopDigging();
            if (freshPress) {
                if (nearest == 0) attackMob(mob);
                else if (nearest == 1) attackLocalBoat(boat);
                else if (nearest == 2) attackLocalMinecart(cart);
                else if (nearest == 4) attackModEntity(modEntity);  // (a mod's own entity: the mod hears of the blow before it lands)
                else hitLocalHanging(hanging);  // (a painting breaks; a frame gives up its item, then breaks)
                swingArm();
                hand_.resetAttackStrength();
                sinceAttack_ = 0;
            }
            attack = false;
            hitEntity = true;
            breakCooldown_ = kRepeatDelay;  // one click = one hit, not two
        }
    }
    digHeld_ = pressed;
    if (remote_ && use && placeCooldown_ <= 0.0 && info_.gameType != 3) {  // MultiPlayerGameMode.interact: a thing under the crosshair, nearer than any block, gets the click
        double distance = 0.0;
        const int entity = entityUnderCrosshair(eye, look, std::min(entityReach, target_ ? target_->distance : entityReach), &distance);
        if (entity >= 0) {
            const auto found = remote_->players().find(entity);
            if (found != remote_->players().end()) {
                const net::RemotePlayer& thing = found->second;
                const double hx = eye[0] + look[0] * distance, hy = eye[1] + look[1] * distance, hz = eye[2] + look[2] * distance;
                const double px = thing.xo + (thing.x - thing.xo) * partialTick_, py = thing.yo + (thing.y - thing.yo) * partialTick_, pz = thing.zo + (thing.z - thing.zo) * partialTick_;
                remote_->sendInteract(entity, hx - px, hy - py, hz - pz, player_.sneaking);
                swingArm();
                placeCooldown_ = kPlaceDelay;
                return;  // (the server's answer is the whole of it: no item is used on what is behind)
            }
        }
    }
    if (info_.gameType >= 2) return;
    if (!remote_ && use && placeCooldown_ <= 0.0 && !ridingLocalBoat() && !ridingLocalMinecart()) {
        // Mob.interact: a villager under the crosshair, nearer than the block behind it, opens its trades (Villager.mobInteract). Its own box is
        // what the line has to meet, so a click on the chest behind it is still the chest's.
        if (mobSim_ && !mobSim_->mobs().empty()) {
            const double villagerReach = target_ ? std::min(entityReach, target_->distance) : entityReach;
            const int id = mobSim_->pick(eye, look, villagerReach);
            const Mob* hit = id >= 0 ? mobSim_->find(id) : nullptr;
            if (hit != nullptr && hit->species != nullptr && std::string(hit->species->id) == "villager" && interactVillager(id)) {
                placeCooldown_ = kPlaceDelay;
                swingArm(useOffHand);
                return;
            }
            // Mob.interact on an animal: the food in the hand (Animal.mobInteract's love and a baby's growth), shears or a dye on a sheep, what tames it
            // (TamableAnimal.tame), the empty hand that sits a tamed one down. An animal with nothing to say to the item leaves the click to the block.
            if (id >= 0 && interactAnimal(id, useOffHand)) {
                placeCooldown_ = kPlaceDelay;
                swingArm(useOffHand);
                return;
            }
        }
        // A right click on a picture or a frame is the frame's own (ItemFrame.interact: put the held item in, or turn what is in it),
        // then a boat or a minecart is boarded (Boat.interact, Minecart's own), with anything in the hand; then a boat item puts a boat
        // down (BoatItem.use) on the water, ice or ground that is looked at, a cart item a cart on a rail (MinecartItem.use), or a
        // picture or a frame is put on the wall (PaintingItem.useOn).
        if (!player_.sneaking) {
            const double hangingReach = target_ ? std::min(entityReach, target_->distance) : entityReach;  // (not through a wall)
            const int hangingId = localHangingUnderCrosshair(eye, look, hangingReach);
            if (hangingId >= 0) {
                interactLocalHanging(hangingId, useOffHand);
                placeCooldown_ = kPlaceDelay;
                swingArm(useOffHand);
                return;
            }
            const double boatReach = target_ ? std::min(entityReach, target_->distance) : entityReach;  // (not through a wall)
            double boatDistance = boatReach, cartDistance = boatReach;
            const int boatId = localBoatUnderCrosshair(eye, look, boatReach, &boatDistance);
            const int cartId = localMinecartUnderCrosshair(eye, look, boatReach, &cartDistance);
            if (cartId >= 0 && (boatId < 0 || cartDistance < boatDistance)) {
                boardLocalMinecart(cartId);  // (MinecartItem/Minecart.interact: a right click on a cart sits in it)
                placeCooldown_ = kPlaceDelay;
                swingArm(useOffHand);
                return;
            }
            if (boatId >= 0) {
                boardLocalBoat(boatId);
                placeCooldown_ = kPlaceDelay;
                swingArm(useOffHand);
                return;
            }
        }
        const std::string& itemName = useStack.type().name;
        const bool boatItem = !useStack.isEmpty() && itemName.size() > 5 &&
                              (itemName.compare(itemName.size() - 5, 5, "_boat") == 0 || itemName.compare(itemName.size() - 5, 5, "_raft") == 0);
        if (boatItem && placeBoat(useStack)) {
            placeCooldown_ = kPlaceDelay;
            swingArm(useOffHand);
            return;
        }
        // MinecartItem.use: a cart goes down on the rail the click is on.
        const bool minecartItem = !useStack.isEmpty() && (itemName == "minecart" || (itemName.size() > 9 && itemName.compare(itemName.size() - 9, 9, "_minecart") == 0));
        if (minecartItem && placeMinecart(useStack)) {
            placeCooldown_ = kPlaceDelay;
            swingArm(useOffHand);
            return;
        }
        if (placeHanging(useStack)) {
            placeCooldown_ = kPlaceDelay;
            swingArm(useOffHand);
            return;
        }
    }
    if (!attack && !hitEntity) {  // (a mob hit keeps the cooldown it just set, so the click cannot dig the block behind it)
        breakCooldown_ = 0.0;
        stopDigging();
    }
    // (the game's right-click delay is not cleared by letting go: clicking again at once must not place a second block, and it put gravity
    // blocks inside the one that had only just started to fall when it was)
    //
    // The order is Minecraft.startUseItem's: a block under the crosshair takes the click first (MultiPlayerGameMode.useItemOn, sent below),
    // and the item's use (ServerboundUseItemPacket) is what the click falls back to when no block took it. This block used to send the item's
    // use first, and the use cooldown it set then swallowed the block's click in the same press: a chest stayed shut (the lab's container row
    // saw no use_item_on at all), and a riptide trident's use was started and then stopped again by the block click that followed.
    const ItemStack& heldStack = useStack;
    const std::string heldName = heldStack.isEmpty() ? std::string() : heldStack.type().name;
    // On a server the packet goes for whatever is in the hand, empty or not: the server is what decides whether the item does anything (a plugin's
    // lobby selector, a written book, a menu item, an item that answers a click). Only what Falcon itself *shows* has to be recognised here.
    const bool chargeable = heldName == "bow" || heldName == "crossbow" || heldName == "shield" || heldName == "trident";
    const bool showsLocally = !heldStack.isEmpty() && (heldStack.type().food.has_value() || heldName == "spyglass" || heldStack.type().consumable ||
                                                       heldStack.type().armorSlot != EquipSlot::None || chargeable);  // (a chargeable item: the pose and the charge are predicted, the arrow is the server's)
    const auto startHeldItemUse = [&] {
        if (std::getenv("FALCON_USE_LOG") != nullptr) falcon::log::line("--use: '%s' sent, pitch %.1f\n", heldName.c_str(), player_.pitch);  // (a test aid)
        remote_->sendUseItem(player_.yaw, player_.pitch, useOffHand);
        usingRemote_ = true;
        placeCooldown_ = kPlaceDelay;
        if (heldName == "spyglass") startUsingSpyglass();
        else if (showsLocally && !usingItem_ && (!heldStack.type().consumable || canConsume(heldStack))) startUsingItem(useOffHand);  // (the bites are heard and the hand brings it up while the server counts)
    };
    if (remote_) {  // using an item (eating, drawing a bow ...) goes to the server once; letting go tells it that the use stopped
        if (use && !usingRemote_ && placeCooldown_ <= 0.0 && !target_) startHeldItemUse();  // (no block to take the click: the item is used here)
        if (!use && usingRemote_) {
            remote_->sendAction(net::kActionReleaseUse);
            usingRemote_ = false;
            if (usingSpyglass_) stopUsingSpyglass();
            if (usingItem_) releaseUsingItem();  // (a predicted bow comes down; the arrow is the server's and none is shot here)
        }
    }
    if (usingSpyglass_) {
        const ItemStack& held = useStack;
        if (!use || dead_ || info_.gameType == 3 || held.isEmpty() || held.type().name != "spyglass") {
            stopUsingSpyglass();
        } else {
            return;
        }
    }
    if (usingItem_) return;  // (with something being used, nothing is dug, hit or put down)
    if (attack && freshPress && !target_ && breakCooldown_ <= 0.0) {  // a click at the air swings once and starts the attack cooldown over (a miss counts as an attack); holding the button does not swing again and again
        breakCooldown_ = kRepeatDelay;
        swingArm();
        hand_.resetAttackStrength();
        sinceAttack_ = 0;
    }
    if (attack && !creative()) digSurvival(dt, freshPress);
    if (use && placeCooldown_ <= 0.0 && !remote_ && !useStack.isEmpty()) {  // (on a server the click goes to it)
        // FishingRodItem.use: a rod with a bobber out reels that one in, and a rod without one casts a bobber out from the eye. A block
        // that answers to the click (a chest, a lever) takes it first, as the game's useItemOn does before the item is used.
        if (useStack.type().name == "fishing_rod") {
            const bool answers = target_ && !player_.sneaking &&
                                 ((redstone_ && redstone_->use(target_->x, target_->y, target_->z)) || useBlockContainer(target_->x, target_->y, target_->z));
            if (answers || useFishingRod(useStack)) {
                placeCooldown_ = kPlaceDelay;
                swingArm(useOffHand);
                return;
            }
        }
        // SpearItem.use: a spear's right click is a jab at a mob in its four-block reach.
        if (useSpear && mobSim_ && info_.gameType != 3) {
            const int mob = mobSim_->pick(eye, look, std::min(4.0, target_ ? target_->distance : 4.0));
            if (mob >= 0) {
                attackMob(mob);
                swingArm(useOffHand);
                hand_.resetAttackStrength();
                sinceAttack_ = 0;
                placeCooldown_ = kPlaceDelay;
                return;
            }
        }
        if (!usingSpyglass_ && useStack.type().name == "spyglass") {
            if (target_ && !player_.sneaking && redstone_ && redstone_->use(target_->x, target_->y, target_->z)) {
                swingArm(useOffHand);
                placeCooldown_ = kPlaceDelay;
                return;
            }
            if (target_ && !player_.sneaking && useBlockContainer(target_->x, target_->y, target_->z)) {
                swingArm(useOffHand);
                placeCooldown_ = kPlaceDelay;
                return;
            }
            startUsingSpyglass();
            return;
        }
        // SplashPotionItem.use: a splash (or lingering) potion is thrown, not drunk — a bottle of gunpowder and a potion.
        if ((useStack.type().name == "splash_potion" || useStack.type().name == "lingering_potion") && !usingItem_ && throwPotion(useStack, useOffHand)) {
            placeCooldown_ = kPlaceDelay;
            swingArm(useOffHand);
            return;
        }
        // A block that answers the click (a chest, a furnace, a brewing stand) takes it before the item does: the game's useItemOn
        // runs before Item.use, so a potion in the hand opens the stand it is clicked on instead of being drunk at it.
        if (target_ && !player_.sneaking && useBlockContainer(target_->x, target_->y, target_->z)) {
            swingArm(useOffHand);
            placeCooldown_ = kPlaceDelay;
            return;
        }
        // LecternBlock.tryPlaceBook: a book put on a lectern that has none. (LecternBlock.use on a lectern that already has one opens it,
        // which useBlockContainer above has just done.)
        if (target_ && !player_.sneaking && (useStack.type().name == "written_book" || useStack.type().name == "writable_book")) {
            const Block clicked = renderer_.level().block(target_->x, target_->y, target_->z);
            if (registry_->type(clicked).name == "lectern") {
                BlockStorage& storage = storages_.ensure({target_->x, target_->y, target_->z}, StorageKind::Lectern);
                if (storage.items.item(0).isEmpty()) {
                    storage.items.item(0) = useStack.copyWithCount(1);
                    storage.lectern.page = 0;
                    if (!creative()) {
                        useStack.shrink(1);
                        if (useStack.isEmpty()) useStack = ItemStack();
                    }
                    const std::array<double, 3> where = {target_->x + 0.5, target_->y + 0.5, target_->z + 0.5};
                    playWorldSound("item.book.put", SoundSource::Blocks, 1.0f, 1.0f, &where);
                    swingArm(useOffHand);
                    placeCooldown_ = kPlaceDelay;
                    falcon::log::line("put a book on the lectern at %d %d %d\n", target_->x, target_->y, target_->z);
                    return;
                }
            }
        }
        // EmptyMapItem.use: an empty map becomes a map of where the player stands. WrittenBookItem.use / WritableBookItem.use: the book
        // opens on the page it was left at (the same window a lectern shows, with the Sign button for a writable one).
        if (useStack.type().name == "map" && useEmptyMap(useStack)) {
            swingArm(useOffHand);
            placeCooldown_ = kPlaceDelay;
            return;
        }
        if ((useStack.type().name == "written_book" || useStack.type().name == "writable_book") && openBook(useOffHand ? Inventory::kOffhand : inventory_.selected)) {
            swingArm(useOffHand);
            placeCooldown_ = kPlaceDelay;
            return;
        }
        // BowItem.use / CrossbowItem.use / ShieldItem.use / TridentItem.use: the click takes up the use of what the hand holds — the bow
        // is drawn, the crossbow winds itself up, the shield goes up, the trident is raised — and what they do when the key is let go is
        // releaseUsingItem. A crossbow that is already loaded fires there and then instead (CrossbowItem.use on a charged crossbow).
        const std::string& chargeName = useStack.type().name;
        if (!usingItem_ && chargeName == "crossbow" && useStack.charged && fireCrossbow(useStack, useOffHand)) {
            placeCooldown_ = kPlaceDelay;
            swingArm(useOffHand);
            return;
        }
        if (!usingItem_ && (chargeName == "bow" || chargeName == "crossbow" || chargeName == "shield" || chargeName == "trident")) {
            // TridentItem.use answers "fail" for a riptide trident outside water and rain: nothing is raised there.
            const bool riptide = chargeName == "trident" && !useStack.enchantments.empty() && enchantmentLevel(useStack, "minecraft:riptide") > 0;
            const bool wet = player_.inWater || rainsAt(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.y)), static_cast<int>(std::floor(player_.z)));
            if (!riptide || wet) {
                startUsingItem(useOffHand);
                placeCooldown_ = kPlaceDelay;
                swingArm(useOffHand);
                return;
            }
        }
        // ThrowableItemProjectile.use: a snowball, an egg, an ender pearl or a wind charge is thrown out of the eye.
        if (!usingItem_ && throwThrowable(useStack, useOffHand)) {
            placeCooldown_ = kPlaceDelay;
            swingArm(useOffHand);
            return;
        }
        // Food, a potion, milk ...: using it starts (a block item, a carrot say, is put down first when there is a place for it).
        if (!usingItem_ && useStack.type().consumable && (!target_ || useStack.type().blockIndex < 0) && canConsume(useStack)) {
            startUsingItem(useOffHand);
            placeCooldown_ = kPlaceDelay;
            return;
        }
        // Equippable.swapWithEquipmentSlot: armor used in the hand (aimed at a block or at the air) goes on, and what was worn there comes into the hand.
        const EquipSlot armorSlot = useStack.type().armorSlot;
        if (armorSlot == EquipSlot::Head || armorSlot == EquipSlot::Chest || armorSlot == EquipSlot::Legs || armorSlot == EquipSlot::Feet) {
            const int slot = armorSlot == EquipSlot::Head ? Inventory::kHead : armorSlot == EquipSlot::Chest ? Inventory::kChest : armorSlot == EquipSlot::Legs ? Inventory::kLegs : Inventory::kFeet;
            ItemStack& worn = inventory_.item(slot);
            // Curse of Binding (the data's prevent_armor_change): the piece stays on the body, and the click does nothing — outside
            // creative, which takes anything off (InventoryMenu's ArmorSlot.mayPickup).
            if (!creative() && !worn.isEmpty() && !worn.enchantments.empty()) {
                if (const EnchantmentRegistry* registry = enchantments(); registry != nullptr && enchantmentKeepsArmorOn(worn, *registry)) {
                    placeCooldown_ = kPlaceDelay;
                    return;
                }
            }
            std::swap(useStack, worn);
            placeCooldown_ = kPlaceDelay;
            playWorldSound("item.armor.equip_generic", SoundSource::Players, 1.0f, 1.0f);
            swingArm(useOffHand);
            return;
        }
        // FireworkRocketItem.use: a rocket used in the air while gliding goes off attached to the player and pushes the glide along for about a second (10 ticks of the flight duration
        // of 1, and up to 11 more by chance); it is used up (not in creative).
        if (useStack.type().name == "firework_rocket" && player_.fallFlying) {
            if (!creative()) {
                useStack.shrink(1);
                if (useStack.isEmpty()) useStack = ItemStack();
            }
            player_.rocketBoostTicks = 10 + static_cast<int>(randomFloat() * 6.0f) + static_cast<int>(randomFloat() * 7.0f);
            placeCooldown_ = kPlaceDelay;
            playWorldSound("entity.firework_rocket.launch", SoundSource::Ambient, 3.0f, 1.0f);
            swingArm(useOffHand);
            return;
        }
        // GoatHornItem.use: play the horn and wait its seven seconds.
        const std::string& hornName = useStack.type().name;
        if (hornName == "goat_horn") {
            playWorldSound("item.goat_horn.sound.0", SoundSource::Players, 1.0f, 1.0f);
            placeCooldown_ = 7.0;
            swingArm(useOffHand);
            return;
        }
        // CompassItem.useOn: a compass used on a lodestone is bound to it and becomes a lodestone compass.
        if (heldName == "compass" && target_ && isBlockNamed(renderer_.level().block(target_->x, target_->y, target_->z), "lodestone")) {
            useCompassOnLodestone(useStack, target_->x, target_->y, target_->z);
            placeCooldown_ = kPlaceDelay;
            swingArm(useOffHand);
            return;
        }
    }
    // BucketItem.use: an empty bucket scoops up a source of water or lava (or milks a cow, or takes the powder snow), a full one puts its source
    // down, and a bucket of a fish puts the fish back into the water: aimed at the air or at a block, in range.
    if (use && placeCooldown_ <= 0.0 && !remote_ && !usingItem_ && info_.gameType < 2 && !useStack.isEmpty()) {
        const std::string& bucketName = useStack.type().name;
        const bool bucketItem = bucketName == "bucket" || bucketName == "water_bucket" || bucketName == "lava_bucket" || bucketName == "powder_snow_bucket" ||
                                !fishSpeciesOfBucket(bucketName).empty();
        if (bucketItem && useBucket(eye, look, useOffHand)) {
            placeCooldown_ = kPlaceDelay;
            return;
        }
        // BottleItem.use: a glass bottle dipped in a water source becomes a bottle of water (what the brewing stand starts from).
        if (bucketName == "glass_bottle" && fillBottle(useStack, useOffHand)) {
            placeCooldown_ = kPlaceDelay;
            swingArm(useOffHand);
            return;
        }
    }
    // At night a bed sets the respawn and skips to
    // morning (the sleeping pose and the fade are not drawn).
    if (target_ && !remote_ && isBlockNamed(renderer_.level().block(target_->x, target_->y, target_->z), "_bed") &&
        !(player_.sneaking && !useStack.isEmpty())) {
        const long long t = ((dayTime() % 24000) + 24000) % 24000;
        if (t >= 12542 && t < 23460) {
            beginSleep(target_->x, target_->y, target_->z);
            swingArm(useOffHand);
            placeCooldown_ = kPlaceDelay;
            return;
        }
    }
    if (!target_) return;

    if (attack && creative() && breakCooldown_ <= 0.0) {  // creative: every block goes at once, five ticks apart
        breakCooldown_ = kRepeatDelay;
        if (target_->y > kMinY) {  // the floor of the world stays
            if (remote_) remote_->sendDig(net::kActionStartDestroy, target_->x, target_->y, target_->z, target_->face);
            breakBlockAt(target_->x, target_->y, target_->z, false);
            target_ = raycastBlocks(renderer_.level(), eye, look, kReach);
        }
    }
    if (attack && !creative()) target_ = raycastBlocks(renderer_.level(), eye, look, kReach);  // (a block that was dug is gone: aim past it)
    if (use && placeCooldown_ <= 0.0 && target_) {
        placeCooldown_ = kPlaceDelay;
        if (remote_ && !useItemRemote()) return;  // (the server answers a lever, a chest ...: only a block put down is shown at once)
        // MultiPlayerGameMode.useItemOn answered PASS (the block said nothing to the click): the press goes on to the item in the hand, as
        // Minecraft.startUseItem does. A chest, a lever or a door returns above and never reaches this; a trident, a bow or a bucket does.
        if (remote_ && use && !usingRemote_) startHeldItemUse();
        // A lever, button, door, trapdoor or fence gate answers to the right click (sneaking with something in the hand puts the item down instead).
        if (redstone_ && !(player_.sneaking && !useStack.isEmpty()) && redstone_->use(target_->x, target_->y, target_->z)) {
            swingArm(useOffHand);
            return;
        }
        // A note block: right-click cycles its note and plays it.
        if (!(player_.sneaking && !useStack.isEmpty())) {
            const Block clicked = renderer_.level().block(target_->x, target_->y, target_->z);
            if (isBlockNamed(clicked, "note_block")) {
                const std::string noteStr(registry_->get(clicked, "note"));
                int note = std::atoi(noteStr.c_str());
                note = (note + 1) % 25;
                setBlock(target_->x, target_->y, target_->z, registry_->with(clicked, "note", std::to_string(note)));
                const float pitch = static_cast<float>(std::pow(2.0, (note - 12.0) / 12.0));
                const std::array<double, 3> where = {target_->x + 0.5, target_->y + 0.5, target_->z + 0.5};
                playWorldSound("block.note_block.harp", SoundSource::Blocks, 1.0f, pitch, &where);
                swingArm(useOffHand);
                return;
            }
            // A jukebox: right-click inserts or ejects a record and plays or stops the music.
            if (isBlockNamed(clicked, "jukebox")) {
                const bool hasRecord = registry_->get(clicked, "has_record") == "true";
                setBlock(target_->x, target_->y, target_->z, registry_->with(clicked, "has_record", hasRecord ? "false" : "true"));
                const std::array<double, 3> where = {target_->x + 0.5, target_->y + 0.5, target_->z + 0.5};
                playWorldSound(hasRecord ? "block.jukebox.stop" : "block.jukebox.play", SoundSource::Blocks, 1.0f, 1.0f, &where);
                swingArm(useOffHand);
                return;
            }
            // AxeItem strips a log, wood, stem or hyphae: the stripped block keeps its axis and the
            // axe loses a point of durability (not in creative).
            if (!remote_) {
                const ItemStack& held = useStack;
                const std::string axeName = held.isEmpty() ? std::string() : held.type().name;
                if (!held.isEmpty() && axeName.size() > 4 && axeName.compare(axeName.size() - 4, 4, "_axe") == 0) {
                    const std::string blockName = registry_->type(clicked).name;
                    const std::size_t colon = blockName.find(':');
                    const std::string path = colon == std::string::npos ? blockName : blockName.substr(colon + 1);
                    const bool strippable = path.find("_log") != std::string::npos || path.find("_wood") != std::string::npos ||
                                            path.find("_stem") != std::string::npos || path.find("_hyphae") != std::string::npos || path == "bamboo_block";
                    if (strippable) {
                        const std::string nameSpace = colon == std::string::npos ? std::string("minecraft:") : blockName.substr(0, colon + 1);
                        if (const auto stripped = registry_->find(nameSpace + "stripped_" + path)) {
                            Block replaced = *stripped;
                            if (const std::string_view axis = registry_->get(clicked, "axis"); !axis.empty()) replaced = registry_->with(replaced, "axis", axis);
                            setBlock(target_->x, target_->y, target_->z, replaced);
                            const std::array<double, 3> where = {target_->x + 0.5, target_->y + 0.5, target_->z + 0.5};
                            playWorldSound("item.axe.strip", SoundSource::Blocks, 1.0f, 1.0f, &where);
                            if (!creative()) {
                                ItemStack& axe = useStack;
                                const int max = axe.maxDamage();
                                if (max > 0 && ++axe.damage >= max) axe = ItemStack();
                            }
                            swingArm(useOffHand);
                            return;
                        }
                    }
                }
            }
        }
        // A crafting table, chest, furnace ...: its window opens (sneaking with something in the hand puts the item down instead).
        if (!remote_ && !(player_.sneaking && !useStack.isEmpty()) && useBlockContainer(target_->x, target_->y, target_->z)) {
            swingArm(useOffHand);
            return;
        }
        // SpawnEggItem on a monster spawner sets the mob the spawner makes (SpawnerBlockEntity.setEntityId) instead of
        // spawning the egg's mob on top of the block.
        if (!remote_ && !useStack.isEmpty() && isBlockNamed(renderer_.level().block(target_->x, target_->y, target_->z), "spawner")) {
            const std::string& egg = useStack.type().spawnEntityOrDerived();
            if (!egg.empty() && mobSpecies(egg) != nullptr) {
                BlockStorage& storage = storages_.ensure({target_->x, target_->y, target_->z}, StorageKind::Spawner);
                storage.spawner.mob = egg;
                storage.spawner.delay = 20;
                const std::array<double, 3> where = {target_->x + 0.5, target_->y + 0.5, target_->z + 0.5};
                playWorldSound("block.spawner.place", SoundSource::Blocks, 1.0f, 1.0f, &where);
                swingArm(useOffHand);
                if (!creative()) {
                    useStack.shrink(1);
                    if (useStack.isEmpty()) useStack = ItemStack();
                }
                placeCooldown_ = kPlaceDelay;
                return;
            }
        }
        // SpawnEggItem.useOn: a spawn egg right-clicked on a block spawns its mob on top of that block.
        if (!useStack.isEmpty() && mobSim_) {
            const std::string& egg = useStack.type().spawnEntityOrDerived();
            if (!egg.empty()) {
                const std::array<double, 3> where = {target_->x + 0.5, static_cast<double>(target_->y) + 1.0, target_->z + 0.5};
                Mob* mob = mobSim_->spawn(egg, where[0], where[1], where[2], false);
                if (mob == nullptr) return;  // (no species for it: the egg is not used up)
                mob->yaw = mob->yawo = static_cast<float>(randomFloat() * 360.0f - 180.0f);
                playWorldSound("entity." + egg + ".ambient", SoundSource::Neutral, 1.0f, 1.0f, &where);
                swingArm(useOffHand);
                if (!creative()) {
                    useStack.shrink(1);
                    if (useStack.isEmpty()) useStack = ItemStack();
                }
                placeCooldown_ = kPlaceDelay;
                return;
            }
        }
        if (!useStack.isEmpty()) {
            const std::string& clickedWith = useStack.type().name;  // (a name of its own: two others are already in scope)
            if ((clickedWith == "flint_and_steel" || clickedWith == "fire_charge") && useFireStarter(clickedWith, *target_)) return;
        }
        // SlabBlock.canBeReplaced: a slab put on the open side of a half slab of the same kind makes the double slab.
        if (!useStack.isEmpty() && useStack.type().blockIndex >= 0) {
            const Block under = renderer_.level().block(target_->x, target_->y, target_->z);
            const int heldIndex = useStack.type().blockIndex;
            if (registry_->state(under).block == heldIndex && registry_->get(under, "type").size() > 0 && registry_->type(heldIndex).name.size() > 5 &&
                registry_->type(heldIndex).name.compare(registry_->type(heldIndex).name.size() - 5, 5, "_slab") == 0) {
                const std::string_view half = registry_->get(under, "type");
                if ((half == "bottom" && target_->face == kUp) || (half == "top" && target_->face == kDown)) {
                    setBlock(target_->x, target_->y, target_->z, registry_->with(under, "type", "double"));
                    const std::array<double, 3> where = {target_->x + 0.5, target_->y + 0.5, target_->z + 0.5};
                    const BlockType& slab = registry_->type(under);
                    playBlockSound(under, "place", breakOrPlaceMix(slab.soundVolume, slab.soundPitch), SoundSource::Blocks, &where);
                    swingArm(useOffHand);
                    if (!creative() && !remote_) {  // (on a server the new count comes from it)
                        useStack.shrink(1);
                        if (useStack.isEmpty()) useStack = ItemStack();
                    }
                    return;
                }
            }
        }
        // BlockPlaceContext: aiming at a block that can be replaced (grass, ferns, dead bushes, snow, water ...) puts the new block in ITS place; any other
        // block gets the new one next to the face that was hit (a flower, a torch, a slab: beside or on top of it).
        const bool replaceClicked = registry_->state(renderer_.level().block(target_->x, target_->y, target_->z)).has(kStateReplaceable);
        const auto place = replaceClicked ? std::array<int, 3>{target_->x, target_->y, target_->z} : target_->placePosition();
        const Block there = renderer_.level().block(place[0], place[1], place[2]);
        const bool inWorld = place[1] >= kMinY && place[1] < kMaxY;
        // Not into the player's own body (whatever the pose).
        const Aabb cell{static_cast<double>(place[0]), static_cast<double>(place[1]), static_cast<double>(place[2]),
                        static_cast<double>(place[0]) + 1.0, static_cast<double>(place[1]) + 1.0, static_cast<double>(place[2]) + 1.0};
        const bool insidePlayer = cell.intersects(player_.boundingBox());
        // The stack that places a block puts its block down (in the state blockStateForPlacement() chooses) and, outside creative, is used up one at a time.
        // A use press tries the main hand and then the offhand, so a stack of blocks held off hand goes down when the main hand holds nothing
        // that can be put there.
        const auto placeFrom = [&](ItemStack& placing, bool offhand) -> bool {
            const int heldBlock = placing.isEmpty() ? -1 : placing.type().blockIndex;
            if (heldBlock < 0 || !inWorld || !registry_->state(there).has(kStateReplaceable) || insidePlayer) return false;
            const std::array<double, 3> cursor = {eye[0] + look[0] * target_->distance - target_->x, eye[1] + look[1] * target_->distance - target_->y, eye[2] + look[2] * target_->distance - target_->z};
            Block placed = blockStateForPlacement({*registry_, heldBlock, *target_, player_.yaw, player_.pitch, player_.sneaking, cursor});
            // BlockItem.canPlace: a plant needs its soil, and a tall one (DoubleHighBlockItem) the cell above free as well.
            const BlockSupport::Reader at = [this](int bx, int by, int bz) { return renderer_.level().block(bx, by, bz); };
            const BlockSupport::LightReader light = [this](int lx, int ly, int lz) { return rawBrightnessAt(lx, ly, lz); };
            // RailBlock.updateDir: a rail put down beside another joins it, so a line of them runs the way it is laid.
            placed = railStateForPlacement(*registry_, placed, place[0], place[1], place[2], at);
            // A wall torch with nothing sturdy to hang on (a click on the side of a flower, say) falls back to the standing torch, as StandingAndWallBlockItem does.
            if (support_ && !support_->canSurvive(placed, place[0], place[1], place[2], at, &light) && registry_->defaultState(heldBlock) != placed) placed = registry_->defaultState(heldBlock);
            const bool tall = support_ && support_->isLowerHalf(placed);
            const bool roomAbove = !tall || (place[1] + 1 < kMaxY && registry_->state(at(place[0], place[1] + 1, place[2])).has(kStateReplaceable));
            const bool stands = !support_ || support_->canSurvive(placed, place[0], place[1], place[2], at, &light);
            if (registry_->isAir(placed) || !roomAbove || !stands) return false;
            if (tall) {  // a tall plant or a door is two blocks: the upper half first, so the lower one finds its other half
                renderer_.setBlock(place[0], place[1] + 1, place[2], support_->upperHalf(placed));
            }
            // A bed is two blocks along the way it faces; the head is put in beside the foot, or the whole bed stays out.
            std::array<int, 3> bedHead{};
            bool bed = false;
            const std::string& placedName = registry_->type(placed).name;
            if (placedName.size() > 4 && placedName.compare(placedName.size() - 4, 4, "_bed") == 0) {
                const std::string_view facing = registry_->get(placed, "facing");
                const int dx = facing == "east" ? 1 : facing == "west" ? -1 : 0;
                const int dz = facing == "south" ? 1 : facing == "north" ? -1 : 0;
                bedHead = {place[0] + dx, place[1], place[2] + dz};
                const bool bedInWorld = bedHead[1] >= kMinY && bedHead[1] < kMaxY;
                const bool bedRoom = bedInWorld && registry_->state(at(bedHead[0], bedHead[1], bedHead[2])).has(kStateReplaceable);
                const Block head = registry_->with(placed, "part", "head");
                if (!bedRoom || (support_ && !support_->canSurvive(head, bedHead[0], bedHead[1], bedHead[2], at))) return false;
                bed = true;
            }
            if (bed) renderer_.setBlock(bedHead[0], bedHead[1], bedHead[2], registry_->with(placed, "part", "head"));  // (before the foot, so it finds it)
            setBlock(place[0], place[1], place[2], placed);
            // A sculk sensor within eight blocks hears the block go down (VibrationSystem: BLOCK_PLACE).
            if (redstone_) redstone_->vibrate(place[0], place[1], place[2], vibration::blockPlace);
            if (!remote_) connectChest(place[0], place[1], place[2]);  // a chest next to a single chest makes a double one
            swingArm(offhand);
            {  // the place sound of the new block
                const std::array<double, 3> where = {place[0] + 0.5, place[1] + 0.5, place[2] + 0.5};
                const BlockType& type = registry_->type(placed);
                playBlockSound(placed, "place", breakOrPlaceMix(type.soundVolume, type.soundPitch), SoundSource::Blocks, &where);
            }
            if (!creative() && !remote_) {
                placing.shrink(1);
                if (placing.isEmpty()) placing = ItemStack();
            }
            return true;
        };
        if (!placeFrom(useStack, useOffHand)) {
            const bool otherOff = !useOffHand;
            ItemStack& other = otherOff ? inventory_.offhand() : mainStack;
            if (!placeFrom(other, otherOff)) {
                if (!usingItem_ && other.type().consumable && canConsume(other)) {
                    startUsingItem(otherOff);
                    placeCooldown_ = kPlaceDelay;
                }
            }
        }
    }
}

}  // namespace falcon
