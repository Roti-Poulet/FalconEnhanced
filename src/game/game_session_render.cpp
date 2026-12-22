#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/game/block_placement.hpp"
#include "falcon/world/block_outlines.hpp"
#include "falcon/game/creative_tabs.hpp"
#include "falcon/game/item_names.hpp"
#include "falcon/game/item_render.hpp"
#include "falcon/game/menu_background.hpp"
#include "falcon/version.hpp"
#include "falcon/platform/memory.hpp"
#include "falcon/util/text_util.hpp"
#include "falcon/world/recipes.hpp"
#include "falcon/world/water_fog.hpp"
#include "falcon/world/projectile_rules.hpp"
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

// GameSession: drawing the world, the HUD, the debug screen and the loading screen.

namespace falcon {

// The entity frustum cull for this frame. Every entity gets a conservative bounding sphere (larger than the model, its armour and anything it
// holds) centred on the pose the frame draws it at; the spheres are tested on the culling worker while the frame thread submits the terrain,
// and the result is taken back in finishEntityCull before the entities are drawn. A sphere wholly outside the view frustum cannot put a
// pixel on the screen, so skipping it leaves the picture the same. The same checks run on the frame thread when the worker is off.
void GameSession::beginEntityCull(const Matrix4f& viewProj, const std::array<double, 3>& camPos) {
    if (entityCullPending_) {
        entityCullWorker_.wait();
        entityCullPending_ = false;
    }
    entityCullSpheres_.clear();
    entityCullFlags_.clear();
    entityCullProjectileBegin_ = 0;
    entityCullRemoteBegin_ = 0;
    if (!ready_) return;
    static const bool enabled = std::getenv("FALCON_NO_ENTITY_CULL") == nullptr;
    if (!enabled) return;
    const auto add = [&](double x, double y, double z, float radius) {
        entityCullSpheres_.push_back({static_cast<float>(x - camPos[0]), static_cast<float>(y - camPos[1]), static_cast<float>(z - camPos[2]), radius});
    };
    const double t = std::clamp(partialTick_, 0.0, 1.0);
    if (mobSim_ && mobs_ && !remote_) {
        for (const Mob& m : mobSim_->mobs()) {
            add(m.xo + (m.x - m.xo) * t, m.yo + (m.y - m.yo) * t + static_cast<double>(m.height) * 0.5, m.zo + (m.z - m.zo) * t, std::max(m.width, m.height) + 2.0f);
        }
        entityCullProjectileBegin_ = entityCullSpheres_.size();
        for (const Projectile& p : mobSim_->projectiles()) add(p.xo + (p.x - p.xo) * t, p.yo + (p.y - p.yo) * t + 0.3, p.zo + (p.z - p.zo) * t, 2.0f);
    } else if (remote_) {
        for (const auto& [id, p] : remote_->players()) {
            (void)id;
            add(p.xo + (p.x - p.xo) * t, p.yo + (p.y - p.yo) * t + 1.0, p.zo + (p.z - p.zo) * t, 5.0f);  // (item frames, paintings, players and mobs are all in the same list; a painting is up to four blocks square)
        }
    }
    if (entityCullSpheres_.empty()) return;
    entityCullFlags_.assign(entityCullSpheres_.size(), 1);
    const Frustum frustum = pushedOutFrustum(extractFrustum(viewProj), 0.0f);
    static const bool async = std::getenv("FALCON_NO_ASYNC_CULL") == nullptr;
    if (async && entityCullWorker_.start([this, frustum] { runEntityCull(frustum); })) {
        entityCullPending_ = true;
    } else {
        runEntityCull(frustum);
    }
}

void GameSession::runEntityCull(const Frustum& frustum) {
    for (std::size_t i = 0; i < entityCullSpheres_.size() && i < entityCullFlags_.size(); ++i) {
        const EntityCullSphere& s = entityCullSpheres_[i];
        entityCullFlags_[i] = frustumContainsSphere(frustum, s.x, s.y, s.z, s.r) ? 1 : 0;
    }
}

void GameSession::finishEntityCull() {
    if (!entityCullPending_) return;
    entityCullWorker_.wait();
    entityCullPending_ = false;
}

bool GameSession::entityCullAllows(std::size_t index) const {
    return index >= entityCullFlags_.size() || entityCullFlags_[index] != 0;
}

// The mobs of a singleplayer world and what they shoot, drawn from where they were a tick ago to where they are.
void GameSession::renderLocalMobs(const std::array<double, 3>& camPos) {
    if (!mobSim_ || !mobs_ || remote_) return;
    const float partial = static_cast<float>(partialTick_);
    const auto wrap = [](float d) {
        d = std::fmod(d, 360.0f);
        if (d >= 180.0f) d -= 360.0f;
        if (d < -180.0f) d += 360.0f;
        return d;
    };
    const Matrix4f viewProj = renderer_.viewProjection();
    const double maxDist = static_cast<double>(renderDistance()) * 16.0;
    const double maxDistSq = maxDist * maxDist;
    const auto envFog = renderer_.envFog();
    const float fogEnd = static_cast<float>(renderDistance()) * 16.0f;
    // The game fogs everything by the camera and not by what is being drawn (FogRenderer.setupFog is once a frame): a mob fades into
    // the sky's horizon at the render distance, or into the water's colour when the player's eyes are under water, wherever the mob
    // itself stands. Painting the fog black and the range as the dimension's fog left every mob out at the horizon black.
    const std::array<float, 3> mobFogColor = renderer_.fogColor();
    const std::array<float, 2> mobFogRange = renderer_.fogRange(fogEnd);
    const std::vector<Mob>& mobList = mobSim_->mobs();
    for (std::size_t mobIndex = 0; mobIndex < mobList.size(); ++mobIndex) {
        const Mob& m = mobList[mobIndex];
        if (!entityCullAllows(mobIndex)) continue;
        const bool dragon = (m.species->traits & kMobDragon) != 0;
        if ((m.dead() && m.deathTime >= (dragon ? 200 : 20)) || !MobRenderer::supports(m.species->id)) continue;  // (a mob's fall is a second; the dragon dies over ten)
        const int cx = chunkOf(static_cast<int>(std::floor(m.x)));
        const int cz = chunkOf(static_cast<int>(std::floor(m.z)));
        if (!renderer_.isChunkVisible(cx, cz)) continue;
        const double dx = m.x - camPos[0], dz = m.z - camPos[2];
        if (dx * dx + dz * dz > maxDistSq) continue;
        MobPose pose;
        pose.position = {m.xo + (m.x - m.xo) * partialTick_, m.yo + (m.y - m.yo) * partialTick_, m.zo + (m.z - m.zo) * partialTick_};
        if (services_.options.entityShadows) renderer_.addEntityShadow(pose.position[0], pose.position[1], pose.position[2], 0.45);
        pose.bodyYaw = m.yawo + wrap(m.yaw - m.yawo) * partial;
        pose.headYaw = m.headYaw;
        pose.headPitch = m.headPitch;
        pose.walkPosition = m.limbPos - m.limbSpeed * (1.0f - partial);
        pose.walkSpeed = std::min(1.0f, m.limbSpeedO + (m.limbSpeed - m.limbSpeedO) * partial);
        pose.ageTicks = static_cast<double>(m.age) + partialTick_;
        // An animal that has not grown up is drawn at half the size, from the game's own baby model and picture; a shorn sheep has no fleece and a
        // dyed one's is its dye (AgeableMob's scale, Sheep's color).
        pose.baby = m.baby();
        pose.scale = animalScale(m.growingAge);
        pose.tamed = m.tamed;
        pose.sheared = m.sheared;
        pose.woolColor = kAnimalDyes[static_cast<std::size_t>(std::clamp(m.woolColor, 0, static_cast<int>(kAnimalDyes.size()) - 1))].color;
        // What it wears: the item's name per armour slot, head first (the renderer draws them as the mob model's own armour layers).
        for (std::size_t piece = 0; piece < 4; ++piece) {
            const ItemStack& armor = m.equipment[static_cast<std::size_t>(kMobHead) + piece];
            pose.armor[piece] = armor.isEmpty() ? std::string() : armor.type().name;
        }
        pose.hurt = m.hurtTime > 0 || (m.dead() && !dragon) ? (static_cast<float>(m.hurtTime) - partial) / 10.0f : 0.0f;
        if (m.dead() && !dragon) pose.hurt = 1.0f;
        pose.death = m.dead() ? static_cast<float>(m.deathTime) + partial + 1.0f : 0.0f;
        pose.flapTime = m.oFlapTime + (m.flapTime - m.oFlapTime) * partial;
        pose.swell = m.fuse > 0 ? (static_cast<float>(m.fuse) + (m.fuseDir > 0 ? partial : -partial)) / 28.0f : 0.0f;
        int sky = 15, block = 0;
        renderer_.lightAtWithCarried(static_cast<int>(std::floor(pose.position[0])), static_cast<int>(std::floor(pose.position[1] + 1.0)), static_cast<int>(std::floor(pose.position[2])), sky, block);
        pose.light = entityLightColor(sky, block, effectiveGamma());
        pose.skyLight = sky;
        pose.blockLight = block;
        mobs_->render(viewProj, camPos, m.species->id, pose, mobFogColor, mobFogRange, envFog);
        // A mob that is on fire wears the game's flames (EntityRenderDispatcher draws them for every entity that is burning, whatever set it alight: the sun, lava or a blow).
        if (m.burn > 0 && !m.dead()) {
            mobs_->renderFlame(viewProj, camPos, pose.position, m.width, m.height, static_cast<long long>(playerAgeTicks_ + partialTick_), mobFogColor, mobFogRange, envFog);
        }
    }
    std::vector<ItemEntity> fireballs;  // (a fireball is drawn as the item of the fire charge, a sprite: the game has a model of its own)
    const std::vector<Projectile>& projectileList = mobSim_->projectiles();
    for (std::size_t projectileIndex = 0; projectileIndex < projectileList.size(); ++projectileIndex) {
        const Projectile& p = projectileList[projectileIndex];
        if (!entityCullAllows(entityCullProjectileBegin_ + projectileIndex)) continue;
        const int cx = chunkOf(static_cast<int>(std::floor(p.x)));
        const int cz = chunkOf(static_cast<int>(std::floor(p.z)));
        if (!renderer_.isChunkVisible(cx, cz)) continue;
        const double dx = p.x - camPos[0], dz = p.z - camPos[2];
        if (dx * dx + dz * dz > maxDistSq) continue;
        if (p.kind == Projectile::Kind::Arrow) {
            MobPose pose;
            pose.position = {p.xo + (p.x - p.xo) * partialTick_, p.yo + (p.y - p.yo) * partialTick_, p.zo + (p.z - p.zo) * partialTick_};
            const double horizontal = std::sqrt(p.vx * p.vx + p.vz * p.vz);
            pose.bodyYaw = static_cast<float>(std::atan2(p.vx, p.vz) * 180.0 / 3.14159265358979);
            pose.headPitch = static_cast<float>(std::atan2(p.vy, horizontal) * 180.0 / 3.14159265358979);
            int sky = 15, block = 0;
            renderer_.lightAtWithCarried(static_cast<int>(std::floor(pose.position[0])), static_cast<int>(std::floor(pose.position[1])), static_cast<int>(std::floor(pose.position[2])), sky, block);
            pose.light = entityLightColor(sky, block, effectiveGamma());
            if (p.stuck > 0) pose.bodyYaw = pose.headPitch = 0.0f;  // (an arrow in a block keeps where it was pointing: the velocity is gone, so it stands up; hide that)
            if (p.stuck == 0) mobs_->render(viewProj, camPos, "arrow", pose, mobFogColor, mobFogRange, envFog);
        } else if (p.kind == Projectile::Kind::Fangs) {  // an evoker's fang, standing where it was raised (it does not move)
            MobPose pose;
            pose.position = {p.x, p.y, p.z};
            int sky = 15, block = 0;
            renderer_.lightAtWithCarried(static_cast<int>(std::floor(p.x)), static_cast<int>(std::floor(p.y + 0.5)), static_cast<int>(std::floor(p.z)), sky, block);
            pose.light = entityLightColor(sky, block, effectiveGamma());
            if (p.age < p.warmup + 20) mobs_->render(viewProj, camPos, "evoker_fangs", pose, mobFogColor, mobFogRange, envFog);
        } else {
            const auto charge = itemRegistry().find("fire_charge");
            if (!charge) continue;
            ItemEntity e;
            e.stack = ItemStack(*charge, 1);
            e.x = p.x;
            e.y = p.y - 0.12;
            e.z = p.z;
            e.xo = p.xo;
            e.yo = p.yo - 0.12;
            e.zo = p.zo;
            e.age = p.age;
            e.pickupDelay = ItemEntity::kNeverPickUp;
            fireballs.push_back(std::move(e));
        }
    }
    if (!fireballs.empty()) hand_.renderGroundItems(renderer_, viewProj, camPos, fireballs, partialTick_);
    renderDragonBeams(camPos);
}

void GameSession::renderWorld(int framebufferWidth, int framebufferHeight) {
    const Camera cam = camera();
    if (framebufferWidth > 0 && framebufferHeight > 0) lastAspect_ = static_cast<float>(framebufferWidth) / static_cast<float>(framebufferHeight);
    // What the player is doing with the item in their hand, for every icon the GUI draws this frame: the game's own GUI hands
    // the local player to the item model resolver for each item it draws, so a bow drawn on the hotbar (or in a container's
    // slots, or a raised shield) is the same picture here as in the hand.
    itemIcons_.setUseState(itemUseState());
    if (ready_) {  // start culling the entities and particles on the workers while the terrain is prepared and drawn
        const float aspect = framebufferWidth > 0 && framebufferHeight > 0 ? static_cast<float>(framebufferWidth) / static_cast<float>(framebufferHeight) : lastAspect_;
        const float farPlane = WorldRenderer::farPlaneFor(renderer_.drawRadius(renderDistance()), cam.y);
        const float nearPlane = cam.y > 256.0 ? std::clamp(farPlane / 4096.0f, 0.05f, 0.25f) : 0.05f;
        const Matrix4f frameViewProj = falcon::perspective(cam.fov, aspect, nearPlane, farPlane) * cameraView(cam);
        const std::array<double, 3> frameCamPos = {cam.x, cam.y, cam.z};
        beginEntityCull(frameViewProj, frameCamPos);
        particles_.beginFrame(frameViewProj, frameCamPos, static_cast<float>(partialTick_));
    }
    // A torch (or any light-giving block) in the hand lights the blocks round the player while it is held.
    // (the main hand or the offhand: either one lights the way)
    const int carried = ready_ && info_.gameType != 3 ? std::max(carriedLightLevel(inventory_.selectedItem()), carriedLightLevel(inventory_.offhand())) : 0;
    renderer_.setCarriedLight(static_cast<int>(std::floor(cam.x)), static_cast<int>(std::floor(cam.y)), static_cast<int>(std::floor(cam.z)), carried);
    // Under water the sky is gone and the world fades into the biome's water fog (see water_fog.hpp).
    const bool eyesInWater = ready_ && player_.isUnderWater();
    if (eyesInWater) {
        const std::string_view biome = activeGenerator() ? activeGenerator()->biomeNameAt(static_cast<int>(std::floor(cam.x)), static_cast<int>(std::floor(cam.y)), static_cast<int>(std::floor(cam.z)))
                                                  : std::string_view();
        const WaterFog& fog = waterFogs_.forBiome(biome);
        const float vision = waterVision(waterVisionTicks_, true);
        renderer_.setUnderwater(true, underwaterFogColor(fog.color, vision), kWaterFogStart, underwaterFogEnd(fog.endFactor, vision));
    } else {
        renderer_.setUnderwater(false);
    }
    // The sky of the time of day (a tick and the part of it that has passed, while the clock runs), with the weather over it: a storm dims it
    // and a bolt turns it white for the ticks of its flash.
    const double skyTime = static_cast<double>(dayTime_) + (timeFrozen_ || timePaused_ || !gameRuleOn("advance_time") ? 0.0 : partialTick_ * timeRate_);
    daycycle::Sky skyNow = dimension_ != 0 ? dimensionSky(cam) : timeline_ ? timeline_->sky(skyTime) : daycycle::sky(skyTime);
    if (dimension_ == 0) weather::applyToSky(skyNow, weather_);
    // The fog of the dimension, and the one blindness and darkness pull in to a few blocks (FogRenderer.setupFog gives blindness a fog from 5 blocks out; darkness
    // is close behind it). Whichever ends first is the one the world fades into, so this is set as the dimension's own fog.
    float fogStart = dimension_ == 1 ? 10.0f : 1.0e9f, fogEnd = dimension_ == 1 ? 96.0f : 2.0e9f;
    if (hasEffect("blindness")) {
        fogStart = 1.0f;
        fogEnd = 5.0f;
    } else if (hasEffect("darkness")) {
        fogStart = 2.0f;
        fogEnd = 8.0f;
    }
    renderer_.setEnvironmentFog(fogStart, fogEnd);
    renderer_.setSky(skyNow);
    renderer_.setGameTime(skyTime);
    renderer_.setSkyElements(services_.options.skyEnabled, services_.options.sunEnabled, services_.options.moonEnabled, services_.options.starsEnabled);
    // (the Nether and the End have no sky to hang clouds in: the game draws them only under an open Overworld sky)
    renderer_.setClouds(dimension_ == 0 && services_.options.cloudStatus != CloudStatus::Off, services_.options.cloudStatus == CloudStatus::Fancy, services_.options.cloudRange);
    // The rain (or the snow, where the biome under the camera is below the snow line): as strong as the level the weather has eased to, and none at all
    // where the biome has no precipitation (a desert is dry while it rains elsewhere: Level.getPrecipitationAt decides per place).
    const weather::Precipitation falling = precipitationAt(static_cast<int>(std::floor(cam.x)), static_cast<int>(std::floor(cam.y)), static_cast<int>(std::floor(cam.z)));
    renderer_.setWeather(falling == weather::Precipitation::None ? 0.0f : weather_.rainLevel, falling == weather::Precipitation::Snow, services_.options.weatherRadius);
    renderer_.setBlockTextureMipmaps(services_.options.mipmapLevels);
    renderer_.setChunkFade(services_.options.chunkSectionFadeInTime);
    setEntitySkyLight(skyNow.skyLightFactor, skyNow.skyLightColor, skyNow.ambient);
    // The one fog of this frame: the water's when the eyes are under water, otherwise the sky's horizon out to the render distance.
    // The hand and the body of a third-person view fade into it like the world does (renderLocalMobs takes the same fog).
    const std::array<float, 3> cameraFogColor = renderer_.fogColor();
    const std::array<float, 2> cameraFogRange = renderer_.fogRange(static_cast<float>(renderDistance()) * 16.0f);
    hand_.setFog(cameraFogColor, cameraFogRange, renderer_.envFog());
    // The pack whose gbuffers_entities program draws the mobs and the body seen from outside (null
    // until one is loaded; the renderers fall back to their own shader).
    if (mobs_) mobs_->setPack(renderer_.iris());
    if (perspective_ != 0 || remote_) ensurePlayerBody();  // (F5 and the players of a server: made when first looked at)
    if (body_) body_->setPack(renderer_.iris());
    // The game draws the entities after the solid and cutout terrain and before the translucent terrain: water then blends over a mob
    // that is in it instead of the mob being painted on top of the water (and through it, from outside).
    const auto drawEntities = [&] {
        if (!ready_) return;
        finishEntityCull();
        const std::array<double, 3> camPos = {cam.x, cam.y, cam.z};
        hand_.renderGroundItems(renderer_, renderer_.viewProjection(), camPos, itemEntities_.items(), partialTick_, pickups_);
        if (mobs_ != nullptr) mobs_->renderExperienceOrbs(renderer_.viewProjection(), camPos, xpOrbs_.orbs(), partialTick_, cameraFogColor, cameraFogRange, renderer_.envFog());
        renderRemotePlayers(camPos);
        renderLocalMobs(camPos);
        renderLocalBoats(camPos);
        renderLocalMinecarts(camPos);
        renderLocalHangings(camPos);
        renderLecternBooks(camPos);  // the book lying open on each lectern of this world, drawn the way LecternRenderer does

        renderFishingRod(cam);
        renderPotions(camPos);
        renderTestMobs(camPos);
        renderDisplays(camPos);  // the block, item and text displays, and the entities a mod spawned
        renderModEntities(camPos);  // the entities a mod summoned, which the world moves: a block, an item or the mod's own boxes
        // (a pack can turn the beams off in shaders.properties: "beacon=off")
        if (renderer_.iris() == nullptr || renderer_.iris()->packSwitch("beacon")) renderBeaconBeams(camPos);  // the columns of light of the beacons of this world, under the terrain drawn after them
        if (physics_) hand_.renderBlockEntities(renderer_, renderer_.viewProjection(), physics_->fallingBlocks(), physics_->primedTnt(), camPos, partialTick_);
        if (perspective_ != 0 && body_ && info_.gameType != 3) {  // F5: the player seen from outside
            const float t = static_cast<float>(partialTick_);
            const auto wrap = [](float degrees) {
                float d = std::fmod(degrees, 360.0f);
                if (d >= 180.0f) d -= 360.0f;
                if (d < -180.0f) d += 360.0f;
                return d;
            };
            BodyPose pose;
            pose.position = player_.position(partialTick_);
            // On a boat the body faces the way the boat does (AbstractBoat.clampRotation sets the rider's body yaw to the boat's), and only the
            // head turns with the look.
            const LocalBoat* riding = ridingLocalBoat() ? localBoat(ridingBoatId_) : nullptr;
            pose.bodyYaw = riding != nullptr ? riding->yawo + wrap(riding->body.yaw - riding->yawo) * t : bodyYawOld_ + wrap(bodyYaw_ - bodyYawOld_) * t;
            pose.headYaw = wrap(viewYaw() - pose.bodyYaw);
            pose.headPitch = player_.pitch;
            pose.walkPosition = walkPosition_ - walkSpeed_ * (1.0f - t);
            pose.walkSpeed = std::min(1.0f, walkSpeedOld_ + (walkSpeed_ - walkSpeedOld_) * t);
            pose.attackProgress = hand_.swingProgress(partialTick_, hand_.swingOffHand());
            pose.swingOffHand = hand_.swingOffHand();
            pose.crouching = player_.sneaking;
            pose.invisible = hasEffect("invisibility");  // (the game draws no body for an invisible player: only what is in their hands is seen)
            pose.riding = ridingLocalBoat() || ridingLocalMinecart();  // (sitting on the boat or in the cart: the legs go forward)
            pose.ageTicks = playerAgeTicks_ + partialTick_;
            pose.parts = services_.options.modelParts;
            if (const char* skin = std::getenv("FALCON_BODY_SKIN")) pose.skin = std::atoi(skin);  // (tests: one of the default skins, 0-17)
            if (!localSkinHash_.empty()) {  // the account's own skin
                if (const auto texture = skinTextures_.find(localSkinHash_); texture != skinTextures_.end()) {
                    pose.customSkin = texture->second.get();
                    pose.customSlim = skinSlim_[localSkinHash_];
                }
            }
            pose.swimAmount = swimAmountOld_ + (swimAmount_ - swimAmountOld_) * t;
            pose.visuallySwimming = player_.isVisuallySwimming();
            if (player_.fallFlying) poseGliding(pose, static_cast<float>(player_.fallFlyTicks) + t, player_.yaw, player_.pitch, player_.vx, player_.vy, player_.vz);
            pose.cape = capeFor(localCapeHash_);
            if (pose.cape != nullptr) {
                const float flown = static_cast<float>(player_.fallFlyTicks) + t;
                const CapeAngles angles = capeAngles(cloak_, t, player_.xo, player_.x, player_.yo, player_.y, player_.zo, player_.z, bodyYawOld_, bodyYaw_, player_.fallFlying ? std::clamp(flown * flown / 100.0f, 0.0f, 1.0f) : 0.0f);
                pose.capeFlap = angles.flap;
                pose.capeLean = angles.lean;
                pose.capeLean2 = angles.lean2;
            }
            pose.elytra = !inventory_.item(Inventory::kChest).isEmpty() && inventory_.item(Inventory::kChest).type().name == "elytra";
            pose.elytraX = elytraXO_ + (elytraX_ - elytraXO_) * t;
            pose.elytraY = elytraYO_ + (elytraY_ - elytraYO_) * t;
            pose.elytraZ = elytraZO_ + (elytraZ_ - elytraZO_) * t;
            pose.inWater = player_.inWater;
            for (std::size_t i = 0; i < 4; ++i) {  // head, chest, legs, feet
                static constexpr int kSlots[4] = {Inventory::kHead, Inventory::kChest, Inventory::kLegs, Inventory::kFeet};
                const ItemStack& worn = inventory_.item(kSlots[i]);
                if (!worn.isEmpty() && worn.type().armorSlot != EquipSlot::None) pose.armor[i] = worn.type().name;
            }
            int sky = 15, block = 0;
            renderer_.lightAtWithCarried(static_cast<int>(std::floor(pose.position[0])), static_cast<int>(std::floor(pose.position[1] + 1.0)), static_cast<int>(std::floor(pose.position[2])), sky, block);
            pose.light = entityLightColor(sky, block, effectiveGamma());
            pose.skyLight = sky;
            pose.blockLight = block;
            pose.leftHanded = !services_.options.mainHandRight;  // the attack swing, and the main arm, follow the option
            // How each arm is held: AvatarRenderer.getArmPose. A hand holds its item forward (ITEM), a loaded crossbow is held up
            // (CROSSBOW_HOLD), and a hand that is using its item takes the pose of what it is doing — a shield up (BLOCK), a bow
            // drawn (BOW_AND_ARROW), a crossbow winding up (CROSSBOW_CHARGE), a trident raised (THROW_TRIDENT), a meal to the
            // mouth. A two-handed pose (the drawn bow, the crossbow either way) leaves the other hand holding its item plainly,
            // because the game has the body pose both arms from the one that is drawing.
            const bool mainRight = services_.options.mainHandRight;
            const auto poseOf = [&](const ItemStack& stack, bool offhand) {
                if (stack.isEmpty()) return ArmPose::Empty;
                if (!hand_.swinging() && stack.type().name == "crossbow" && stack.charged) return ArmPose::CrossbowHold;
                if (usingItem_ && usedOffhand_ == offhand && useTicksLeft_ > 0) {
                    const ItemType& type = stack.type();
                    if (type.name == "shield") return ArmPose::Block;
                    if (type.name == "bow") return ArmPose::BowAndArrow;
                    if (type.name == "trident") return ArmPose::ThrowTrident;
                    if (type.name == "crossbow") return ArmPose::CrossbowCharge;
                    if (type.consumable) return type.consumeAnimation == "drink" ? ArmPose::Drinking : ArmPose::Eating;
                }
                return ArmPose::Item;
            };
            const ArmPose mainPose = poseOf(inventory_.selectedItem(), false);
            ArmPose offPose = poseOf(inventory_.offhand(), true);
            const auto twoHanded = [](ArmPose a) { return a == ArmPose::BowAndArrow || a == ArmPose::CrossbowHold || a == ArmPose::CrossbowCharge; };
            if (twoHanded(mainPose)) offPose = inventory_.offhand().isEmpty() ? ArmPose::Empty : ArmPose::Item;
            pose.rightArmPose = mainRight ? mainPose : offPose;
            pose.leftArmPose = mainRight ? offPose : mainPose;
            // Elbow angles of a crossbow being wound up: AnimationUtils.animateCrossbowCharge reads how many ticks it has been
            // drawn against how many it takes (CrossbowItem.getChargeDuration, five less a level of quick charge).
            const ItemStack& wound = usedOffhand_ ? inventory_.offhand() : inventory_.selectedItem();
            pose.crossbowMax = static_cast<float>(projectiles::crossbowChargeTicks(enchantmentLevel(wound, "minecraft:quick_charge")));
            pose.crossbowTicks = static_cast<float>(useDuration_ - useTicksLeft_) + t;
            if (usingSpyglass_) {  // the spyglass is its own use state in the game too (Player.isScoping): the arm holding it comes up
                if (mainRight) {
                    pose.rightArmPose = ArmPose::Spyglass;
                    pose.leftArmPose = inventory_.offhand().isEmpty() ? ArmPose::Empty : ArmPose::Item;
                } else {
                    pose.leftArmPose = ArmPose::Spyglass;
                    pose.rightArmPose = inventory_.selectedItem().isEmpty() ? ArmPose::Empty : ArmPose::Item;
                }
            }
            BodyHands hands;
            body_->setFog(cameraFogColor, cameraFogRange, renderer_.envFog());
            body_->render(renderer_.viewProjection(), camPos, pose, &hands);
            if (hands.valid) {
                // The selected item goes in the main arm (Main Hand option) and the offhand in the other, each with its own
                // side's display transform and its own use state: a bow being drawn is drawn pulled in the body's hand as well.
                hand_.renderItemInHand(renderer_, renderer_.viewProjection(), inventory_.selectedItem(), mainRight ? hands.right : hands.left, !mainRight, sky, block,
                                       heldItemProperties(false));
                hand_.renderItemInHand(renderer_, renderer_.viewProjection(), inventory_.offhand(), mainRight ? hands.left : hands.right, mainRight, sky, block,
                                       heldItemProperties(true));
            }
        }
    };
    renderer_.render(cam, framebufferWidth, framebufferHeight, renderDistance(), drawEntities);
    // The particles over the finished world and under the hand, where the game draws its ParticleEngine: the frame is drawn between the tick it is on and the
    // next one (partialTick_), sorted back to front and blended over the water and glass as well as the stone (they are drawn after every layer of the world).
    if (ready_) {
        particles_.setBrightness(effectiveGamma());
        const std::array<double, 3> camPos = {cam.x, cam.y, cam.z};
        particles_.render(renderer_.viewProjection(), camPos, cameraFogColor, cameraFogRange, models_.pictures(), renderer_.lightmapTexture(), static_cast<float>(partialTick_));
    }
    if (ready_ && target_) renderer_.drawSelection(cam, framebufferWidth, framebufferHeight, target_->x, target_->y, target_->z);
    if (ready_ && digPos_ && destroyStage(digProgress_) >= 0) renderer_.drawBreakOverlay(cam, framebufferWidth, framebufferHeight, (*digPos_)[0], (*digPos_)[1], (*digPos_)[2], destroyStage(digProgress_));
    if (ready_ && (showHitboxes_ || showChunkBorders_)) renderer_.drawDebugLines(cam, framebufferWidth, framebufferHeight, debugGizmos());  // (after the entities: the lines are not drawn into the depth)
    if (ready_) renderModLevel(cam, framebufferWidth, framebufferHeight);  // what the mods draw in the level
    // What a mod draws in the world itself (render/mod_world_draw.hpp): after the world's own geometry is finished and before the hand, so a mod's marker is in
    // the world it marks and not over the HUD. It is fogged like the world (fogRange has the water, blindness and darkness in it) and lit by the light of the
    // block each primitive stands in. The drawing empties the list, so nothing a mod added survives into the next frame - and with nothing in it there is no
    // pass at all, no program compiled and no GL state touched, which keeps the world of a player with no mods the frame it was.
    if (ready_) {
        if (modWorldDrawTestAid()) {  // FALCON_TEST_MOD_WORLD_DRAW: one of every kind, in a row in front of the player
            addTestModWorldDraw(modWorldDraw_, {cam.x, cam.y, cam.z}, viewYaw(), player_.pitch);
        }
        if (!modWorldDraw_.empty()) {
            ModWorldDrawFrame modFrame;
            modFrame.viewProj = renderer_.viewProjection();
            modFrame.cameraPosition = {cam.x, cam.y, cam.z};
            modFrame.fogColor = cameraFogColor;
            modFrame.fogRange = cameraFogRange;
            modFrame.lightmap = renderer_.lightmapTexture();
            // (what a pixel is at one block from the eyes: a line's width is pixels, as the game's own debug lines are)
            modFrame.pixelSize = 2.0f * std::tan(cam.fov * 0.5f * 0.017453292f) / static_cast<float>(std::max(1, framebufferHeight));
            modFrame.brightness = effectiveGamma();
            modWorldDraw_.render(modFrame);
        }
    }
    if (ready_ && perspective_ == 0 && !hudHidden_ && info_.gameType != 3 && !usingSpyglass_) {  // the hand (F1 hides it, and spectators have none; spyglass view hides hand)
        HandFrame frame;
        frame.width = framebufferWidth;
        frame.height = framebufferHeight;
        frame.partialTick = partialTick_;
        frame.yaw = viewYaw();
        frame.pitch = player_.pitch;
        frame.player = {player_.x, player_.y, player_.z};
        frame.spawn = spawn_;
        frame.dimension = dimension_;
        frame.rightHanded = services_.options.mainHandRight;
        frame.underwater = eyesInWater;
        frame.sleeve = services_.options.modelParts[frame.rightHanded ? 3 : 2];  // right_sleeve, left_sleeve
        frame.brightness = effectiveGamma();
        frame.preserveDepth = services_.shaderActive && services_.shaderActive();
        renderer_.lightAt(static_cast<int>(std::floor(cam.x)), static_cast<int>(std::floor(cam.y)), static_cast<int>(std::floor(cam.z)), frame.sky, frame.block);
        frame.block = std::max(frame.block, carried);  // the hand holding the torch is lit by it
        if (cam.bobX != 0.0f || cam.bobY != 0.0f || cam.bobRollDegrees != 0.0f || cam.bobPitchDegrees != 0.0f) {
            frame.bob = bobTransform(cam.bobX, cam.bobY, cam.bobRollDegrees, cam.bobPitchDegrees);
        }
        // A filled map is drawn as the map itself in the hand, not as the flat parchment its item model is (ItemInHandRenderer
        // takes a stack carrying a map_id out of the item's own model): the picture the world has filled in, which
        // GameSession::mapTexture already keeps for the frame and the cartography window.
        const ItemStack& mapHeld = inventory_.selectedItem();
        const ItemStack& mapOff = inventory_.offhand();
        if (!mapHeld.isEmpty() && mapHeld.type().name == "filled_map" && mapHeld.mapId >= 0) frame.mapMain = mapTexture(mapHeld.mapId);
        if (!mapOff.isEmpty() && mapOff.type().name == "filled_map" && mapOff.mapId >= 0) frame.mapOff = mapTexture(mapOff.mapId);
        if (usingItem_ && useDuration_ > 0) {
            frame.useDuration = useDuration_;
            frame.useRemaining = static_cast<float>(useTicksLeft_) - static_cast<float>(partialTick_) + 1.0f;
            frame.useOffhand = usedOffhand_;
        }
        // The hand is at the camera, so fog never reaches it: it fades into the same colour and span as the world anyway, as the
        // game's own shader fog does, rather than into black.
        frame.fogRange = cameraFogRange;
        frame.fogColor = cameraFogColor;
        frame.envFog = renderer_.envFog();
        hand_.render(renderer_, frame);
    }
    renderer_.endFrame();
}

std::vector<std::string> GameSession::debugLines() const {
    const RenderStats s = renderer_.stats();
    const auto eye = player_.eye();
    std::vector<std::string> lines;
    lines.push_back(format("Falcon " FALCON_VERSION_STRING " (Minecraft 26.4) - %s", info_.name.c_str()));
    lines.push_back(format("%.0f fps (%.1f ms)  cpu %.1f  gpu %.1f", fps_, frameMillis_, cpuMillis_, renderer_.gpuMillis()));
    lines.push_back("");
    const int bx = static_cast<int>(std::floor(player_.x));
    const int by = static_cast<int>(std::floor(player_.y));
    const int bz = static_cast<int>(std::floor(player_.z));
    if (services_.options.reducedDebugInfo) {  // "Reduced Debug Info": no position, direction or biome, only where in its chunk the player is
        lines.push_back(format("Chunk-relative: %d %d %d", bx & 15, by & 15, bz & 15));
    } else {
        lines.push_back(format("XYZ: %.3f / %.3f / %.3f", player_.x, player_.y, player_.z));
        lines.push_back(format("Block: %d %d %d   Chunk: %d %d in %d %d", bx, by, bz, bx & 15, bz & 15, chunkOf(bx), chunkOf(bz)));
        lines.push_back(format("Facing: %s (%.1f / %.1f)", facing(player_.yaw), static_cast<double>(player_.yaw), static_cast<double>(player_.pitch)));
    }
    if (activeGenerator() && !services_.options.reducedDebugInfo) {
        const std::string_view biome = activeGenerator()->biomeNameAt(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.y)), static_cast<int>(std::floor(player_.z)));
        lines.push_back("Biome: " + std::string(biome));
    }
    lines.push_back(format("%s%s%s%s%s%s", player_.flying ? "flying " : "", player_.onGround ? "on ground " : "", player_.inWater ? "in water " : "",
                           player_.isSwimming() ? "swimming " : "", player_.sprinting ? "sprinting " : "", player_.sneaking ? "sneaking" : ""));
    lines.push_back(format("Speed: %.2f blocks/s   fall distance: %.1f", std::hypot(player_.x - player_.xo, player_.z - player_.zo) * 20.0, player_.fallDistance));
    lines.push_back("");
    lines.push_back(format("Render distance: %d  chunks: %d", renderDistance(), s.chunksLoaded));
    lines.push_back(format("Sections drawn: %d / %d", s.sectionsDrawn, s.sectionsLoaded));
    lines.push_back(format("Quads: %zu / %zu", s.quadsDrawn, s.quadsTotal));
    lines.push_back(format("Jobs waiting: %d  uploads: %d", s.jobsWaiting, s.uploadsThisFrame));
    lines.push_back(format("Water: %zu waiting (tick %lld)", fluids_.pending(), fluids_.gameTime()));
    if (mobSim_) lines.push_back(format("Mobs: %zu (%d hostile), shots: %zu", mobSim_->mobs().size(), mobSim_->count(MobKind::Hostile), mobSim_->projectiles().size()));
    lines.push_back(format("Time: %lld (day %lld), moon phase %d", dayTime_ % daycycle::kTicksPerDay, dayTime_ / daycycle::kTicksPerDay, daycycle::moonPhase(dayTime_)));
    lines.push_back(format("RAM: %.0f MB  block data %.1f MB", megabytes(processWorkingSetBytes()), megabytes(s.levelBytes)));
    lines.push_back(format("GPU: meshes %.1f MB, textures %.2f MB", megabytes(s.meshBytes), megabytes(s.textureBytes)));
    if (services_.options.lodOverlay && services_.options.lodsEnabled && renderer_.lodStats().tilesLoaded + renderer_.lodStats().tilesBuilding > 0) {
        const LodStats lod = renderer_.lodStats();
        const double realPercent = lod.totalColumnsDrawn > 0 ? 100.0 * static_cast<double>(lod.realColumnsDrawn) / static_cast<double>(lod.totalColumnsDrawn) : 0.0;
        lines.push_back(format("LODs: %d tiles drawn of %d (%d building), %d levels, %.1f MB", lod.tilesDrawn, lod.tilesLoaded, lod.tilesBuilding, lod.levels, lod.megabytes));
        lines.push_back(format("LOD source: %d real (%d full, %d partial), %d pred, %ld/%ld real columns (%.1f%%), cell %d, %d summaries",
                               lod.realTilesDrawn, lod.fullRealTilesDrawn, lod.partialRealTilesDrawn, lod.predictedTilesDrawn, lod.realColumnsDrawn, lod.totalColumnsDrawn, realPercent,
                               lod.detailCellMin, lod.realSummaries));
    }
    lines.push_back(format("Chunk cache: %zu chunks, %.1f MB", s.cachedChunks, megabytes(s.cacheBytes)));
    (void)eye;
    return lines;
}

// The graphics lines are read once (the OpenGL strings and the card's own memory never change); the window's size is not one of them.
void GameSession::refreshSystemLines() {
    if (systemMemory_.total == 0) systemMemory_ = systemMemory();
    if (!gpuLines_.empty()) return;
    const auto glString = [](GLenum name) {
        const char* text = reinterpret_cast<const char*>(gl::GetString(name));
        return std::string(text != nullptr ? text : "");
    };
    gpuVendor_ = glString(gl::VENDOR);
    const std::string renderer = glString(gl::RENDERER), version = glString(gl::VERSION);
    gpuLines_.push_back(renderer);
    if (const auto adapter = findGpuAdapter(renderer); adapter && adapter->dedicatedBytes > 0) gpuLines_.push_back("Video memory: " + formatByteSize(adapter->dedicatedBytes));
    gpuLines_.push_back(version.rfind("Vulkan", 0) == 0 ? version : "OpenGL " + version);
}

// The right-hand side (vanilla's too): the program, the PC, the screen and the card, and the block looked at.
std::vector<std::string> GameSession::debugLinesRight() const {
    std::vector<std::string> lines;
    const SystemInfo& pc = systemInfo();
    lines.push_back(format("C++20 (GCC %d.%d.%d), %d bit", __GNUC__, __GNUC_MINOR__, __GNUC_PATCHLEVEL__, static_cast<int>(sizeof(void*) * 8)));
    if (systemMemory_.total > 0) {
        lines.push_back("System RAM: " + formatByteSize(systemMemory_.total) + " (" + formatByteSize(systemMemory_.available) + " free)");
    }
    lines.push_back("");
    if (!pc.cpu.empty()) lines.push_back(format("CPU: %dx %s", pc.logicalProcessors, pc.cpu.c_str()));
    lines.push_back("OS: " + pc.os);
    lines.push_back("");
    lines.push_back(format("Display: %dx%d (%s)", framebufferWidth_, framebufferHeight_, gpuVendor_.c_str()));
    lines.insert(lines.end(), gpuLines_.begin(), gpuLines_.end());
    if (target_ && !services_.options.reducedDebugInfo) {
        const Block b = renderer_.level().block(target_->x, target_->y, target_->z);
        lines.push_back("");
        lines.push_back(format("Targeted Block: %d, %d, %d", target_->x, target_->y, target_->z));
        const std::string state = registry_->describe(b);  // "oak_log[axis=y]": the name, then one line a property
        const std::size_t open = state.find('[');
        lines.push_back("minecraft:" + state.substr(0, open));
        for (std::size_t at = open == std::string::npos ? state.size() : open + 1; at < state.size();) {
            std::size_t end = state.find_first_of(",]", at);
            if (end == std::string::npos) end = state.size();
            std::string property = state.substr(at, end - at);
            if (const std::size_t eq = property.find('='); eq != std::string::npos) property.replace(eq, 1, ": ");
            lines.push_back(property);
            at = end + 1;
        }
    }
    return lines;
}

// Draws the two columns, each line on its translucent strip. A right-hand line that would run into the left-hand one of its row is cut with
// "..." so the two columns never write over each other.
void GameSession::drawDebugScreen(GuiGraphics& g, int guiWidth) {
    refreshSystemLines();
    const std::vector<std::string> left = debugLines();
    std::vector<int> leftWidth(left.size(), 0);
    float y = 2.0f;
    for (std::size_t i = 0; i < left.size(); ++i, y += 10.0f) {
        if (left[i].empty()) continue;
        leftWidth[i] = g.textWidth(left[i]);
        g.fill(1, static_cast<int>(y) - 1, 2 + leftWidth[i] + 1, static_cast<int>(y) + 9, 0x90505050u);
        g.text(left[i], 2.0f, y, 0xFFE0E0E0u);
    }
    const std::vector<std::string> right = debugLinesRight();
    y = 2.0f;
    for (std::size_t i = 0; i < right.size(); ++i, y += 10.0f) {
        std::string line = right[i];
        if (line.empty()) continue;
        const int room = guiWidth - 4 - (i < leftWidth.size() && leftWidth[i] > 0 ? leftWidth[i] + 6 : 0);
        if (g.textWidth(line) > room) {
            while (line.size() > 1 && g.textWidth(line + "...") > room) line.pop_back();
            line += "...";
        }
        const int w = g.textWidth(line);
        const int x = guiWidth - 2 - w;
        g.fill(x - 1, static_cast<int>(y) - 1, x + w + 1, static_cast<int>(y) + 9, 0x90505050u);
        g.text(line, static_cast<float>(x), y, 0xFFE0E0E0u);
    }
}

void GameSession::renderLoading(GuiGraphics& g, int guiWidth, int guiHeight, float deltaTicks) {
    // A world opened on this PC is usually ready in a fraction of a second: the terrain streaming in is the feedback (it is drawn
    // behind this already), so the screen only comes up when the wait would be noticed, or when the game asked for it (a server, a
    // portal, a teleport, --hold-loading). This is why opening a world goes straight to the world.
    if (!remote_ && !loadingScreenShown_ && minLoadSeconds_ <= 0.0 && loadElapsed_ < 0.4) return;
    // LevelLoadingScreen, as the game draws it when a world opens (the "other" reason: not a portal): the panorama blurred by the
    // Menu Background Blur option with the menu tint on top; then, centred, a map of the chunks around the spawn with the text
    // above it and a 200 x 2 progress bar under the text.
    renderMenuBackground(g, services_.panorama, services_.options, guiWidth, guiHeight, deltaTicks);

    constexpr int kCell = 2;            // one chunk is a 2 x 2 square
    constexpr int kMapRadius = 5 + 11 + 1;  // max(5, 3) + ChunkLevel.RADIUS_AROUND_FULL_CHUNK (11) + 1: chunks either side of the middle
    constexpr int kMapCells = kMapRadius * 2 + 1;
    constexpr int kMapSize = kMapCells * kCell;
    constexpr int kLineHeight = 9;
    constexpr int kBarWidth = 200;
    const int cx = guiWidth / 2, cy = guiHeight / 2;

    // ConnectScreen: while the server is still answering, the game says where the connection is, centred fifty units above the middle
    // ("Connecting to the server...", "Encrypting...", "Joining world..."); only once it has let the player in does the level's own
    // screen ("Loading terrain..." and the chunk map) take over.
    if (const char* statusKey = remoteConnectStatus(); statusKey[0] != '\0') {
        const std::string status = services_.language.get(statusKey);
        g.text(status, static_cast<float>(cx - g.textWidth(status) / 2), static_cast<float>(cy - 50), kWhite);
        return;
    }

    // The chunk map: the colour of each chunk's status. Where nothing has been asked for yet it is black, like an unknown status.
    // (The game's colours for EMPTY, FEATURES, LIGHT and FULL: our chunks are made, lit and drawn in that order.)
    const auto stateColor = [](ChunkLoadState state) -> std::uint32_t {
        switch (state) {
            case ChunkLoadState::Queued: return 0xFF000000u | 5526612u;       // EMPTY
            case ChunkLoadState::Generated: return 0xFF000000u | 2213376u;    // FEATURES
            case ChunkLoadState::Lit: return 0xFF000000u | 16769184u;         // LIGHT
            case ChunkLoadState::Ready: return 0xFF000000u | 16777215u;       // FULL
            case ChunkLoadState::None: break;
        }
        return 0xFF000000u;
    };
    const int centerChunkX = chunkOf(static_cast<int>(std::floor(player_.x)));
    const int centerChunkZ = chunkOf(static_cast<int>(std::floor(player_.z)));
    const int left = cx - kMapSize / 2, top = cy - kMapSize / 2;
    for (int mx = 0; mx < kMapCells; ++mx) {
        for (int mz = 0; mz < kMapCells; ++mz) {
            const ChunkLoadState state = renderer_.chunkLoadState({centerChunkX + mx - kMapRadius, centerChunkZ + mz - kMapRadius});
            const int px = left + mx * kCell, py = top + mz * kCell;
            g.fill(px, py, px + kCell, py + kCell, stateColor(state));
        }
    }

    // The text sits above the map (map radius * 2 + three lines up from the middle); the bar right under the text.
    const std::string text = services_.language.get("multiplayer.downloadingTerrain");
    const int textY = cy - kMapRadius * 2 - kLineHeight * 3;
    g.text(text, static_cast<float>(cx - g.textWidth(text) / 2), static_cast<float>(textY), kWhite);
    const int barX = cx - kBarWidth / 2, barY = textY + kLineHeight + 3;
    g.fill(barX, barY, barX + kBarWidth, barY + 2, 0xFF000000u);
    g.fill(barX, barY, barX + static_cast<int>(std::lround(std::clamp(smoothedProgress_, 0.0f, 1.0f) * static_cast<float>(kBarWidth))), barY + 2, 0xFF00FF00u);
}

void GameSession::renderHud(GuiGraphics& g, int guiWidth, int guiHeight, bool chatFocused) {
    chatFont_ = &g.font();  // so a sent message can be word-wrapped
    if (!ready_) return;  // the loading screen (renderLoading) takes the place of the HUD until the world is ready

    drawFireOverlay(g, guiWidth, guiHeight);
    drawPortalOverlay(g, guiWidth, guiHeight);
    drawSpyglassOverlay(g, guiWidth, guiHeight);
    drawBossBars(g, guiWidth, guiHeight);

    // F1 hides the crosshair and the hotbar (the debug screen stays, which is what people take screenshots with).
    if (!hudHidden_ && !usingSpyglass_) {
        // Crosshair: 15x15 in the middle (only in first person), with the attack indicator under it while the attack is still charging.
        if (perspective_ == 0) {
            g.blitSprite("hud/crosshair", (guiWidth - 15) / 2, (guiHeight - 15) / 2, 15, 15);
            if (services_.options.attackIndicator == AttackIndicator::Crosshair) {
                const float strength = attackStrengthScale();
                if (strength < 1.0f) {
                    const int x = guiWidth / 2 - 8, y = guiHeight / 2 - 7 + 16;
                    const int filled = std::min(16, static_cast<int>(strength * 17.0f));
                    g.blitSprite("hud/crosshair_attack_indicator_background", x, y, 16, 4);
                    if (filled > 0) g.blitSpriteRegion("hud/crosshair_attack_indicator_progress", 0, 0, filled, 4, x, y, filled, 4);
                }
            }
        }
        if (info_.gameType != 3) drawHotbar(g, guiWidth, guiHeight);  // (a spectator has no hotbar: no inventory)
        drawActionBar(g, guiWidth, guiHeight);  // the server's or a mod's line just over the hotbar
        if (survivalBars()) drawSurvivalBars(g, guiWidth, guiHeight);
        drawEffectIcons(g, guiWidth);
        drawNameTags(g, guiWidth, guiHeight, camera());
        renderModHud(g, guiWidth, guiHeight);
    }
    drawScoreboard(g, guiWidth, guiHeight);
    drawPlayerList(g, guiWidth);
    drawTitles(g, guiWidth, guiHeight);

    if (showDebug_) drawDebugScreen(g, guiWidth);

    // The chat: faded on the HUD, full and scrollable when its screen is open (F1 hides it unless it is open).
    if (!hudHidden_ || chatFocused) chat_.render(g, guiWidth, guiHeight, services_.options, chatFocused);

    if (sleeping_) {  // the sleep fade: in over the first second, held, out over the last
        const float t = static_cast<float>(sleepTicks_) / 20.0f;
        const float fade = t < 1.0f ? t : (t < 2.0f ? 1.0f : std::max(0.0f, 3.0f - t));
        const auto alpha = static_cast<std::uint32_t>(std::lround(std::clamp(fade, 0.0f, 1.0f) * 255.0f));
        if (alpha > 0) g.fill(0, 0, guiWidth, guiHeight, alpha << 24);
    }
}

void GameSession::drawSpyglassOverlay(GuiGraphics& g, int guiWidth, int guiHeight) {
    if (!usingSpyglass_ || perspective_ != 0 || info_.gameType == 3 || guiHeight <= 0 || guiWidth <= 0) return;

    const int scopeSize = std::min(guiWidth, guiHeight);
    const int x0 = (guiWidth - scopeSize) / 2;
    const int y0 = (guiHeight - scopeSize) / 2;
    const int x1 = x0 + scopeSize;
    const int y1 = y0 + scopeSize;

    // Solid black outer borders covering pillarboxes / letterboxes
    if (x0 > 0) {
        g.fill(0, 0, x0, guiHeight, 0xFF000000u);
        g.fill(x1, 0, guiWidth, guiHeight, 0xFF000000u);
    }
    if (y0 > 0) {
        g.fill(0, 0, guiWidth, y0, 0xFF000000u);
        g.fill(0, y1, guiWidth, guiHeight, 0xFF000000u);
    }

    static bool checked = false;
    static bool hasTexture = false;
    if (!checked) {
        checked = true;
        hasTexture = resources_.readBytes(TextureManager::locationOf("misc/spyglass_scope.png")).has_value();
    }

    if (hasTexture) {
        const Texture2D& scope = g.textures().get("misc/spyglass_scope.png");
        g.blit(scope, x0, y0, 0.0f, 0.0f, scopeSize, scopeSize, scope.width(), scope.height(), scope.width(), scope.height(), 0xFFFFFFFFu);
    } else {
        // Fallback: draw circular aperture vignette
        const double cx = static_cast<double>(guiWidth) * 0.5;
        const double cy = static_cast<double>(guiHeight) * 0.5;
        const double radius = static_cast<double>(scopeSize) * 0.5;
        const double r2 = radius * radius;
        for (int y = y0; y < y1; ++y) {
            const double dy = static_cast<double>(y) + 0.5 - cy;
            const double dy2 = dy * dy;
            if (dy2 >= r2) {
                g.fill(x0, y, x1, y + 1, 0xFF000000u);
            } else {
                const double dx = std::sqrt(r2 - dy2);
                const int left = static_cast<int>(std::round(cx - dx));
                const int right = static_cast<int>(std::round(cx + dx));
                if (left > x0) g.fill(x0, y, left, y + 1, 0xFF000000u);
                if (right < x1) g.fill(right, y, x1, y + 1, 0xFF000000u);
            }
        }
    }
}

// ScreenEffectRenderer.renderFire: while the player burns, two quads of the fire picture (block/fire_1, its frames played one a tick) stand half a block in front
// of the eyes, 0.3 below the middle and 0.24 either side, turned 10 degrees outwards, so the flames fill the lower part of the screen. They are put on the screen
// here by projecting the corners with the view's field of view; not seen in first person only when the camera is behind the player (F5).
void GameSession::drawFireOverlay(GuiGraphics& g, int guiWidth, int guiHeight) {
    if (burnTicks_ <= 0 || perspective_ != 0 || info_.gameType == 3 || guiHeight <= 0) return;
    const Texture2D& fire = g.textures().get("block/fire_1.png");
    if (fire.width() <= 0 || fire.height() < fire.width()) return;
    const int frames = fire.height() / fire.width();
    const int frame = static_cast<int>(static_cast<long long>(playerAgeTicks_ + partialTick_)) % frames;
    const double tanHalf = std::tan(static_cast<double>(services_.options.fov) * 0.5 * 3.14159265358979 / 180.0);
    const double aspect = static_cast<double>(guiWidth) / static_cast<double>(guiHeight);
    for (int i = 0; i < 2; ++i) {
        const double side = i * 2 - 1, angle = side * 10.0 * 3.14159265358979 / 180.0;
        const auto corner = [&](double x, double y, double& sx, double& sy) {  // (x, y) of the quad, z = -0.5, then turned and moved
            const double vx = x * std::cos(angle) - 0.5 * std::sin(angle) - side * 0.24;
            const double depth = std::max(0.05, x * std::sin(angle) + 0.5 * std::cos(angle));
            sx = (vx / (depth * tanHalf * aspect) * 0.5 + 0.5) * guiWidth;
            sy = (0.5 - (y - 0.3) / (depth * tanHalf) * 0.5) * guiHeight;
        };
        double left = 0, top = 0, right = 0, bottom = 0, unused = 0;
        corner(-0.5, 0.5, left, top);
        corner(0.5, -0.5, right, bottom);
        corner(0.5, 0.5, unused, top);
        if (right <= left || bottom <= top) continue;
        g.blit(fire, static_cast<int>(left), static_cast<int>(top), 0.0f, static_cast<float>(frame * fire.width()), static_cast<int>(right - left), static_cast<int>(bottom - top),
               fire.width(), fire.width(), fire.width(), fire.height(), 0xE5FFFFFFu);
    }
}

// The 182x22 bar at the bottom middle with the nine hotbar stacks, the selected
// slot ringed, the offhand stack in its own little frame to the left, and the fading name of the held item above.
void GameSession::drawHotbar(GuiGraphics& g, int guiWidth, int guiHeight) {
    const HotbarLayout layout = computeHotbarLayout(guiWidth, guiHeight, survivalBars());  // (the name sits higher where the bars are)
    g.blitSprite("hud/hotbar", layout.left, layout.top, 182, 22);
    // The attack indicator beside the hotbar: a bar that fills from the bottom, 18 pixels tall, while the attack is charging.
    if (services_.options.attackIndicator == AttackIndicator::Hotbar) {
        const float strength = attackStrengthScale();
        if (strength < 1.0f) {
            const int x = guiWidth / 2 - 91 - 22, y = guiHeight - 20;
            const int filled = std::min(18, static_cast<int>(strength * 19.0f));
            g.blitSprite("hud/hotbar_attack_indicator_background", x, y, 18, 18);
            if (filled > 0) g.blitSpriteRegion("hud/hotbar_attack_indicator_progress", 0, 18 - filled, 18, filled, x, y + 18 - filled, 18, filled);
        }
    }
    g.blitSprite("hud/hotbar_selection", layout.selectionX(inventory_.selected), layout.selectionY(), 24, 23);
    // Hud.renderSlot: only the picture stretches. The count and durability bar stay in place.
    const auto drawSlot = [&](const ItemStack& stack, int x, int y) {
        const float pop = static_cast<float>(stack.popTime - partialTick_);
        if (pop <= 0.0f) return drawItemStack(g, itemIcons_, stack, x, y);
        const float squeeze = 1.0f + pop / 5.0f;
        const float cx = static_cast<float>(x + 8), cy = static_cast<float>(y + 12);
        g.pushPose();
        g.pose().translate(cx, cy).scale(1.0f / squeeze, (squeeze + 1.0f) * 0.5f).translate(-cx, -cy);
        drawItem(g, itemIcons_, stack, x, y);
        g.popPose();
        drawItemDecorations(g, stack, x, y);
    };
    const ItemStack& offhand = inventory_.offhand();
    if (!offhand.isEmpty()) {
        g.blitSprite("hud/hotbar_offhand_left", layout.offhandSpriteX, layout.offhandSpriteY, 29, 24);
        drawSlot(offhand, layout.offhandItemX, layout.offhandItemY);
    }
    for (int slot = 0; slot < Inventory::kHotbarSize; ++slot) drawSlot(inventory_.item(slot), layout.slotX(slot), layout.slotY());

    const int alpha = highlight_.alpha();
    if (alpha > 0) {
        const ItemStack& stack = highlight_.stack();
        // An item with a name of its own (an anvil name) shows it in italics.
        // The name as styled text: a server's custom name keeps its own colours (and the game's italics), and no formatting
        // code is ever drawn as characters.
        const StyledText name = itemNameStyled(stack, services_.language, rarityColor(stack.type().rarity));
        int width = 0;
        for (const TextSpan& span : name) width += g.textWidth(span.text, span.bold);
        const int x = (guiWidth - width) / 2;
        // textWithBackdrop: the box behind the text is the background colour of the "text background" option, which only reaches the HUD when it is set to
        // "Everywhere" (by default it is for the chat alone, and the name stands on the world without a box); it fades with the name.
        if (!services_.options.backgroundForChatOnly) {
            const int background = static_cast<int>(static_cast<float>(services_.options.textBackgroundOpacity) * 255.0f);
            if (background > 0) g.fill(x - 2, layout.nameY - 2, x + width + 2, layout.nameY + Font::kLineHeight + 2, static_cast<std::uint32_t>(background * alpha / 255) << 24);
        }
        float pen = static_cast<float>(x);
        for (const TextSpan& span : name) {
            const std::uint32_t rgb = span.hasColor ? span.rgb : rarityColor(stack.type().rarity);
            g.text(span.text, pen, static_cast<float>(layout.nameY), (static_cast<std::uint32_t>(alpha) << 24) | (rgb & 0xFFFFFFu));
            pen += static_cast<float>(g.textWidth(span.text, span.bold));
        }
    }
}

// Hud.extractPlayerHealth (hearts and food, 9x9 sprites) and ExperienceBar (the 182x5 strip, the level in green with a black outline above it).
void GameSession::drawSurvivalBars(GuiGraphics& g, int guiWidth, int guiHeight) {
    const long long tick = static_cast<long long>(playerAgeTicks_);
    const bool hardcore = info_.hardcore;
    // The hearts blink after a hit or a heal, and the hearts just lost stay white for a moment (the game's own bookkeeping in extractPlayerHealth).
    const int health = static_cast<int>(std::ceil(vitals_.health));
    const bool blink = healthBlinkTime_ > tick && ((healthBlinkTime_ - tick) / 3) % 2 == 1;
    const double now = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (health < lastHealthShown_ && invulnerableTime_ > 0) {
        lastHealthMillis_ = now;
        healthBlinkTime_ = tick + 20;
    } else if (health > lastHealthShown_ && invulnerableTime_ > 0) {
        lastHealthMillis_ = now;
        healthBlinkTime_ = tick + 10;
    }
    if (now - lastHealthMillis_ > 1000.0) {
        displayHealth_ = health;
        lastHealthMillis_ = now;
    }
    lastHealthShown_ = health;
    // The absorption the player is carrying (a golden apple's shield) is drawn as its own hearts after the health ones: Hud.extractHearts counts the
    // health up to the larger of the attribute and what is shown, adds ceil(absorption / 2) hearts onto the end and fills those from the absorption left.
    const float absorption = absorption_;
    const int absorptionPoints = static_cast<int>(std::ceil(absorption));
    const float maxHealthF = std::max(vitals_.maxHealth, static_cast<float>(std::max(displayHealth_, health)));
    const int rows = static_cast<int>(std::ceil((maxHealthF + static_cast<float>(absorptionPoints)) / 2.0f / 10.0f));
    const SurvivalLayout l = computeSurvivalLayoutRows(guiWidth, guiHeight, rows);
    const int maxHearts = static_cast<int>(std::ceil(maxHealthF / 2.0f));
    const int absorptionHearts = static_cast<int>(std::ceil(absorption / 2.0f));
    // Regeneration makes the heart that is being refilled jump up two pixels (Hud.extractPlayerHealth's `k`).
    const int regenerating = hasEffect("regeneration") ? static_cast<int>(tick % static_cast<long long>(std::ceil(maxHealthF + 5.0f))) : -1;
    const auto heartSprite = [hardcore](const char* kind, bool blinking) {
        return std::string("hud/heart/") + (hardcore ? "hardcore_" : "") + kind + (blinking ? "_blinking" : "");
    };
    // The armor bar above the hearts: ten icons, each two points, only while something is worn.
    if (const int armor = static_cast<int>(armorPoints()); armor > 0) {
        const int armorY = l.rowY - (rows - 1) * l.rowHeight - 10;
        for (int i = 0; i < 10; ++i) {
            const int x = l.left + i * 8;
            const int k = i * 2 + 1;
            g.blitSprite(k < armor ? "hud/armor_full" : k == armor ? "hud/armor_half" : "hud/armor_empty", x, armorY, 9, 9);
        }
    }
    for (int heart = maxHearts + absorptionHearts - 1; heart >= 0; --heart) {
        int y = l.heartY(heart);
        if (health + absorptionPoints <= 4) y += tickJitter(tick, heart, 2);
        if (heart < maxHearts && heart == regenerating) y -= 2;
        const int x = l.heartX(heart);
        g.blitSprite(std::string("hud/heart/container") + (hardcore ? "_hardcore" : "") + (blink ? "_blinking" : ""), x, y, 9, 9);
        const int points = heart * 2;  // the health this heart starts at, so the last heart of the bar covers points+1
        if (heart >= maxHearts) {
            const int absorbed = points - maxHearts * 2;  // the absorption this heart covers, out of all of it
            if (absorbed < absorptionPoints) g.blitSprite(heartSprite(absorbed + 1 == absorptionPoints ? "absorbing_half" : "absorbing_full", false), x, y, 9, 9);
        }
        if (blink && points < displayHealth_) g.blitSprite(heartSprite(points + 1 == displayHealth_ ? "half" : "full", true), x, y, 9, 9);
        if (points < health) g.blitSprite(heartSprite(points + 1 == health ? "half" : "full", false), x, y, 9, 9);
    }
    for (int icon = 0; icon < 10; ++icon) {
        int y = l.rowY;
        if (foodShakes(vitals_.saturation, vitals_.food, tick)) y += tickJitter(tick, icon, 3) - 1;
        const int x = l.foodX(icon);
        g.blitSprite("hud/food_empty", x, y, 9, 9);
        const BarFill fill = foodFill(icon, vitals_.food);
        if (fill != BarFill::Empty) g.blitSprite(fill == BarFill::Full ? "hud/food_full" : "hud/food_half", x, y, 9, 9);
    }
    // The air bubbles above the food bar: shown under water and while the breath is coming back; a bubble that has just gone pops.
    // (FALCON_TEST_AIR=<0..300> shows that much breath whatever the player is doing: a pinned camera, --cam, has no ticks to use any up.)
    static const char* const testAir = std::getenv("FALCON_TEST_AIR");
    const int shownAir = testAir != nullptr ? std::clamp(std::atoi(testAir), -20, 300) : airSupply_;
    if (const int maxAir = 300; player_.isUnderWater() || shownAir < maxAir) {
        const int air = std::max(shownAir, 0);
        const int bubbles = std::max(static_cast<int>(std::ceil((air - 2) * 10.0 / maxAir)), 0);
        const int popping = std::max(static_cast<int>(std::ceil(air * 10.0 / maxAir)) - bubbles, 0);
        for (int i = 0; i < bubbles + popping; ++i) g.blitSprite(i < bubbles ? "hud/air" : "hud/air_bursting", l.foodX(i), l.rowY - 10, 9, 9);
    }
    // The experience strip: the sprite is 182 wide and only the filled part of it is drawn.
    g.blitSprite("hud/experience_bar_background", l.xpLeft, l.xpTop, 182, 5);
    if (const int filled = experienceFillWidth(vitals_.progress); filled > 0) {
        g.pushScissor(l.xpLeft, l.xpTop, l.xpLeft + filled, l.xpTop + 5);
        g.blitSprite("hud/experience_bar_progress", l.xpLeft, l.xpTop, 182, 5);
        g.popScissor();
    }
    if (vitals_.level > 0) {
        const std::string level = std::to_string(vitals_.level);
        const float x = static_cast<float>((guiWidth - g.textWidth(level)) / 2);
        const float y = static_cast<float>(l.levelBaselineY);
        for (const auto& [dx, dy] : {std::pair{1.0f, 0.0f}, std::pair{-1.0f, 0.0f}, std::pair{0.0f, 1.0f}, std::pair{0.0f, -1.0f}}) g.text(level, x + dx, y + dy, 0xFF000000u, false);
        g.text(level, x, y, 0xFF80FF20u, false);
    }
}

// Hud.extractEffects: the effect icons in the top right corner, the beneficial ones in one column and everything else 26 lower in a second, 25 apart across and
// each a 24x24 background (ambient effects, which a beacon gives, get the one with the blue edge) with the effect's own 18x18 picture inside. An effect that is
// nearly over blinks, the way the game draws it out of its own ticks left.
void GameSession::drawEffectIcons(GuiGraphics& g, int guiWidth) {
    if (effects_.empty()) return;
    std::vector<const ActiveEffect*> shown;
    for (const ActiveEffect& e : effects_) {
        if (e.showIcon) shown.push_back(&e);
    }
    // MobEffectInstance.compareTo (reversed, as Hud.extractEffects sorts): an ambient effect after the others, else the one that lasts longest first; the game breaks
    // the tie with the effect's colour, which is not carried here, so the id does.
    std::sort(shown.begin(), shown.end(), [](const ActiveEffect* a, const ActiveEffect* b) {
        if (a->ambient != b->ambient) return a->ambient;
        if (a->duration != b->duration) return a->duration > b->duration;
        return a->id > b->id;
    });
    int beneficial = 0, harmful = 0;
    for (const ActiveEffect* e : shown) {
        int x = guiWidth;
        int y = 1;
        if (isBeneficialEffect(e->id)) {
            x -= 25 * ++beneficial;
        } else {
            x -= 25 * ++harmful;
            y += 26;
        }
        float alpha = 1.0f;
        if (e->ambient) {
            g.blitSprite("hud/effect_background_ambient", x, y, 24, 24);
        } else {
            g.blitSprite("hud/effect_background", x, y, 24, 24);
            if (e->duration < 200) {  // MobEffectInstance.endsWithin(200): the blink that says it is running out
                const int duration = e->duration;
                const int pulses = 10 - duration / 20;
                alpha = std::clamp(static_cast<float>(duration) / 10.0f / 5.0f * 0.5f, 0.0f, 0.5f) +
                        std::clamp(std::cos(static_cast<float>(duration) * 3.1415927f / 5.0f) * static_cast<float>(pulses) / 10.0f * 0.25f, 0.0f, 0.25f);
                alpha = std::clamp(alpha, 0.0f, 1.0f);
            }
        }
        const auto tint = (static_cast<std::uint32_t>(std::lround(alpha * 255.0f)) << 24) | 0xFFFFFFu;
        // The effect's own picture is a plain texture (textures/mob_effect/<id>.png: the game's own MobEffectTextureManager, not the GUI sprites), and an effect a
        // mod added may have no picture at all: that one is simply left out.
        try {
            const Texture2D& icon = g.textures().get("mob_effect/" + e->id + ".png");
            g.blit(icon, x + 3, y + 3, 0.0f, 0.0f, 18, 18, icon.width(), icon.height(), tint);
        } catch (const std::exception&) {
        }
    }
}

}  // namespace falcon
