#include "falcon/world/player.hpp"
#include "player_internal.hpp"

#include "falcon/game/effect_rules.hpp"
#include "falcon/util/log.hpp"
#include "falcon/world/fluids.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>

// The local player's physics, the part that turns keys into movement: sprinting, jumping, climbing, friction, travel in air and fluids, aiStep.

namespace falcon {

float Player::movementSpeed() const {
    double value = attributes.movementSpeed;
    if (sprinting) value *= 1.0 + 0.30000001192092896;  // the sprinting modifier: +30% (ADD_MULTIPLIED_TOTAL)
    return static_cast<float>(value);
}

void Player::computeMoveVector() {
    const float forward = keys_.forward == keys_.backward ? 0.0f : keys_.forward ? 1.0f : -1.0f;
    const float strafe = keys_.left == keys_.right ? 0.0f : keys_.left ? 1.0f : -1.0f;
    const float length = std::sqrt(strafe * strafe + forward * forward);
    if (length < 1.0E-4f) {
        moveX_ = moveY_ = 0.0f;
    } else {
        moveX_ = strafe / length;
        moveY_ = forward / length;
    }
}

bool Player::isSprintingPossible(bool flyingNow) const {
    const bool enoughFood = foodLevel > 6 || canFly;
    const bool inShallowWater = inWater && !isUnderWater();
    return enoughFood && (flyingNow || !inShallowWater);
}

bool Player::canStartSprinting() const {
    const bool slowDueToItem = usingItem && !useItemCanSprint;
    return !sprinting && hasForwardImpulse() && isSprintingPossible(flying) && !slowDueToItem && (!isMovingSlowly() || isUnderWater());
}

bool Player::shouldStopRunSprinting() const {
    return !isSprintingPossible(flying) || !hasForwardImpulse() || (horizontalCollision && !minorHorizontalCollision_);
}

bool Player::shouldStopSwimSprinting() const {
    return !isSprintingPossible(true) || !inWater || (!hasForwardImpulse() && !onGround && !keys_.shift);
}

// How the keys make a direction: at 0.98, slowed when using an item or sneaking, and the
// unit circle stretched to the unit square (a diagonal walk is a little faster than a straight one).
void Player::applyInput() {
    xxa_ = 0.0f;
    zza_ = 0.0f;
    float sx = moveX_;
    float sy = moveY_;
    if (sx * sx + sy * sy != 0.0f) {
        sx *= 0.98f;
        sy *= 0.98f;
        if (usingItem) {
            sx *= useItemSpeedMultiplier;
            sy *= useItemSpeedMultiplier;
        }
        if (isMovingSlowly()) {
            const float slow = static_cast<float>(attributes.sneakingSpeed);
            sx *= slow;
            sy *= slow;
        }
        const float length = std::sqrt(sx * sx + sy * sy);
        if (length > 0.0f) {
            const float inv = 1.0f / length;
            const float dirX = sx * inv;
            const float dirY = sy * inv;
            const float lo = std::min(std::abs(dirX), std::abs(dirY));
            const float hi = std::max(std::abs(dirX), std::abs(dirY));
            const float ratio = hi == 0.0f ? 0.0f : lo / hi;
            const float toSquare = std::sqrt(1.0f + ratio * ratio);
            const float speed = std::min(length * toSquare, 1.0f);
            sx = dirX * speed;
            sy = dirY * speed;
        }
        xxa_ = sx;
        zza_ = sy;
    }
    jumping_ = keys_.jump;
}

float Player::blockJumpFactor() {
    const BlockRegistry& registry = blockRegistry();
    const float here = registry.state(blockAtFeet()).jumpFactor;
    const BlockPos below = getOnPos(0.500001f);
    const float under = registry.state(blockAt(below.x, below.y, below.z)).jumpFactor;
    return here == 1.0f ? under : here;
}

// LivingEntity.jumpFromGround.
void Player::jumpFromGround() {
    const float power = static_cast<float>(attributes.jumpStrength) * 1.0f * blockJumpFactor() + 0.0f;
    if (power <= 1.0E-5f) return;
    vy = std::max(static_cast<double>(power), vy);
    if (sprinting) {
        const float r = yaw * kDegToRad;
        vx += static_cast<double>(-mthSin(r)) * 0.2;
        vz += static_cast<double>(mthCos(r)) * 0.2;
    }
}

bool Player::onClimbable() {
    if (spectator || flying) return false;
    const BlockRegistry& registry = blockRegistry();
    const Block here = inBlockState();
    const std::uint32_t t = traitsOf(registry, here);
    if ((t & kClimbable) != 0) return true;
    if ((t & kTrapdoor) != 0 && registry.get(here, "open") == "true") {
        // A trapdoor over a ladder it faces the same way as can be climbed.
        const Block below = blockAt(mthFloor(x), mthFloor(y) - 1, mthFloor(z));
        return (traitsOf(registry, below) & kLadder) != 0 && registry.get(below, "facing") == registry.get(here, "facing");
    }
    return false;
}

Player::Vec3 Player::handleOnClimbable(Vec3 v) {
    if (!onClimbable()) return v;
    resetFallDistance();
    constexpr double kLimit = 0.15000000596046448;
    v.x = std::clamp(v.x, -kLimit, kLimit);
    v.z = std::clamp(v.z, -kLimit, kLimit);
    v.y = std::max(v.y, -kLimit);
    if (v.y < 0.0 && (traitsOf(blockRegistry(), inBlockState()) & kScaffolding) == 0 && keys_.shift && !flying) v.y = 0.0;  // hold on to the ladder
    return v;
}

// The keys' push, turned to face the way the player looks.
void Player::moveRelative(float speed, Vec3 input) {
    const double l2 = input.lengthSqr();
    if (l2 < 1.0E-7) return;
    Vec3 v = input;
    if (l2 > 1.0) {
        const double len = std::sqrt(l2);
        v = len < 1.0E-5 ? Vec3{} : Vec3{input.x / len, input.y / len, input.z / len};
    }
    const double s = static_cast<double>(speed);
    v = {v.x * s, v.y * s, v.z * s};
    const float sn = mthSin(yaw * kDegToRad);
    const float cs = mthCos(yaw * kDegToRad);
    vx += v.x * cs - v.z * sn;
    vy += v.y;
    vz += v.z * cs + v.x * sn;
}

// The speed in the air (twice the creative flying speed when sprinting).
float Player::flyingSpeed() const {
    if (flying) return sprinting ? effectiveFlyingSpeedOfAbilities() * 2.0f : effectiveFlyingSpeedOfAbilities();
    return sprinting ? 0.025999999f : 0.02f;
}

float Player::frictionInfluencedSpeed(float friction) const {
    if (onGround) {
        return static_cast<double>(friction) > 0.6 ? movementSpeed() * (0.21600002f / (friction * friction * friction)) : movementSpeed();
    }
    return flyingSpeed();
}

Player::Vec3 Player::handleRelativeFrictionAndCalculateMovement(Vec3 input, float friction) {
    moveRelative(frictionInfluencedSpeed(friction), input);
    const Vec3 climbed = handleOnClimbable({vx, vy, vz});
    vx = climbed.x;
    vy = climbed.y;
    vz = climbed.z;
    moveSelf({vx, vy, vz});
    Vec3 v{vx, vy, vz};
    if ((horizontalCollision || jumping_) && onClimbable()) v.y = 0.2;
    return v;
}

// Entity.getLookAngle (calculateViewVector).
std::array<double, 3> Player::lookVector() const {
    const float pitchRad = pitch * kDegToRad;
    const float yawRad = -yaw * kDegToRad;
    const float yawCos = mthCos(yawRad), yawSin = mthSin(yawRad), pitchCos = mthCos(pitchRad), pitchSin = mthSin(pitchRad);
    return {static_cast<double>(yawSin * pitchCos), static_cast<double>(-pitchSin), static_cast<double>(yawCos * pitchCos)};
}

// The glide. Gravity is mostly held up by the lift of a flat body, a dive turns height into speed along the look, a climb turns speed
// into height, and the movement is pulled toward the way the player looks; then a little drag.
Player::Vec3 Player::updateFallFlyingMovement(Vec3 m) {
    const auto look = lookVector();
    const float pitchRad = pitch * 0.017453292f;
    const double lookHorizontal = std::sqrt(look[0] * look[0] + look[2] * look[2]);
    const double movingHorizontal = std::sqrt(m.x * m.x + m.z * m.z);
    const double gravity = attributes.gravity;
    const double cosine = std::cos(static_cast<double>(pitchRad));
    const double lift = cosine * cosine;
    m.y += gravity * (-1.0 + lift * 0.75);
    if (m.y < 0.0 && lookHorizontal > 0.0) {
        const double convert = m.y * -0.1 * lift;
        m.x += look[0] * convert / lookHorizontal;
        m.y += convert;
        m.z += look[2] * convert / lookHorizontal;
    }
    if (pitchRad < 0.0f && lookHorizontal > 0.0) {
        const double convert = movingHorizontal * static_cast<double>(-mthSin(pitchRad)) * 0.04;
        m.x += -look[0] * convert / lookHorizontal;
        m.y += convert * 3.2;
        m.z += -look[2] * convert / lookHorizontal;
    }
    if (lookHorizontal > 0.0) {
        m.x += (look[0] / lookHorizontal * movingHorizontal - m.x) * 0.1;
        m.z += (look[2] / lookHorizontal * movingHorizontal - m.z) * 0.1;
    }
    return {m.x * 0.9900000095367432, m.y * 0.9800000190734863, m.z * 0.9900000095367432};
}

// A ladder ends the glide; the glide moves the body, and hitting a wall at speed hurts.
void Player::travelFallFlying(Vec3 input) {
    if (onClimbable()) {
        travelInAir(input);
        fallFlying = false;
        return;
    }
    const double before = std::sqrt(vx * vx + vz * vz);
    const Vec3 next = updateFallFlyingMovement({vx, vy, vz});
    vx = next.x;
    vy = next.y;
    vz = next.z;
    if (std::getenv("FALCON_GLIDE_LOG") != nullptr) {  // (a test aid: what the glide does to the motion each tick)
        static int logged = 0;
        if (++logged % 5 == 0) falcon::log::line("glide: pitch %.1f, motion %.4f %.4f %.4f -> %.4f %.4f %.4f, glider %d\n", pitch, vx, vy, vz, next.x, next.y, next.z, gliderEquipped ? 1 : 0);
    }
    moveSelf({vx, vy, vz});
    const double after = std::sqrt(vx * vx + vz * vz);
    if (horizontalCollision) {
        const float damage = static_cast<float>((before - after) * 10.0 - 3.0);
        if (damage > 0.0f) flyIntoWallDamage = static_cast<int>(damage);
    }
}

// The fall does not add up while gliding, the glide ends when it cannot go on, and the glider wears every second.
void Player::updateFallFlying() {
    if (vy > -0.5 && fallDistance > 1.0) fallDistance = 1.0;  // checkFallDistanceAccumulation
    if (!canGlide()) {
        fallFlying = false;
        return;
    }
    if ((fallFlyTicks + 1) % 20 == 0) gliderDamageDue = true;
}

// Player.tryToStartFallFlying.
bool Player::tryToStartFallFlying() {
    if (!flying && !fallFlying && canGlide() && !(inWater || isInLava())) {
        fallFlying = true;
        return true;
    }
    return false;
}

// The parts of LivingEntity.travel that are still not here, because the system behind them is not ported: the 0.2 lift of walking over powder snow in leather
// boots (powder snow has no stand-on collision shape yet). Everything else was checked against 26.3: getFrictionInfluencedSpeed's 0.6 test and 0.21600002,
// computeModifiedFriction, the 0.91/0.98 air drag, 0.54600006 in water, and the lava's 0.5/0.8 by depth. The levitation and slow-falling effects are here:
// see slowFalling and levitation in player.hpp, set by the session from the effect amplifiers.

// Walking, falling and creative flight.
void Player::travelInAir(Vec3 input) {
    const BlockRegistry& registry = blockRegistry();
    const BlockPos below = getOnPos(0.500001f);
    const float friction = onGround ? computeModifiedFriction(registry.state(blockAt(below.x, below.y, below.z)).friction, static_cast<float>(attributes.frictionModifier)) : 1.0f;
    const Vec3 v = handleRelativeFrictionAndCalculateMovement(input, friction);
    double ny = v.y;
    // LivingEntity.getEffectiveGravity: slow falling makes the fall a hundredth of the usual, so the body drifts down.
    const double gravity = effectGravity(attributes.gravity, slowFalling);
    if (level_->isLoaded(below.x, below.z)) {
        ny -= gravity;
    } else if (y > static_cast<double>(kMinY)) {
        ny = -0.1;  // the ground has not arrived yet: sink slowly
    } else {
        ny = 0.0;
    }
    const float airDragModifier = static_cast<float>(attributes.airDragModifier);
    const float airDrag = computeModifiedFriction(0.91f, airDragModifier);
    const float horizontal = friction * airDrag;
    const float vertical = computeModifiedFriction(0.98f, airDragModifier);
    vx = v.x * static_cast<double>(horizontal);
    vy = ny * static_cast<double>(vertical);
    vz = v.z * static_cast<double>(horizontal);
    // LivingEntity.travel: levitation pulls the vertical speed toward its lift (0.05 * (level + 1) a tick) a fifth of the way each tick, after the move.
    if (levitation >= 0) vy += (effectLevitationLift(levitation) - vy) * 0.2;
}

Player::Vec3 Player::fluidFallingAdjustedMovement(double gravity, bool falling, Vec3 v) const {
    if (gravity != 0.0 && !sprinting) {
        double ny = 0.0;
        if (falling && std::abs(v.y - 0.005) >= 0.003 && std::abs(v.y - gravity / 16.0) < 0.003) {
            ny = -0.003;
        } else {
            ny = v.y - gravity / 16.0;
        }
        return {v.x, ny, v.z};
    }
    return v;
}

// A swimmer or wader pushing against a ledge pops up onto it.
void Player::jumpOutOfFluid(double yBefore) {
    if (horizontalCollision && isFree(vx, vy + 0.6000000238418579 - y + yBefore, vz)) vy = 0.30000001192092896;
}

void Player::travelInWater(Vec3 input, double gravity, bool falling, double yBefore) {
    float slow = sprinting ? 0.9f : 0.8f;
    float accel = 0.02f;
    float efficiency = static_cast<float>(attributes.waterMovementEfficiency);
    if (!onGround) efficiency *= 0.5f;
    if (efficiency > 0.0f) {
        slow += (0.54600006f - slow) * efficiency;
        accel += (movementSpeed() - accel) * efficiency;
    }
    moveRelative(accel, input);
    moveSelf({vx, vy, vz});
    Vec3 v{vx, vy, vz};
    if (horizontalCollision && onClimbable()) v.y = 0.2;
    v = {v.x * static_cast<double>(slow), v.y * 0.800000011920929, v.z * static_cast<double>(slow)};
    const Vec3 adjusted = fluidFallingAdjustedMovement(gravity, falling, v);
    vx = adjusted.x;
    vy = adjusted.y;
    vz = adjusted.z;
    jumpOutOfFluid(yBefore);
}

void Player::travelInLava(Vec3 input, double gravity, bool falling, double yBefore) {
    moveRelative(0.02f, input);
    moveSelf({vx, vy, vz});
    const double threshold = static_cast<double>(eyeHeight_) < 0.4 ? 0.0 : 0.4;
    if (lavaHeight_ <= threshold) {  // shallow lava
        const Vec3 adjusted = fluidFallingAdjustedMovement(gravity, falling, {vx * 0.5, vy * 0.800000011920929, vz * 0.5});
        vx = adjusted.x;
        vy = adjusted.y;
        vz = adjusted.z;
    } else {
        vx *= 0.5;
        vy *= 0.5;
        vz *= 0.5;
    }
    if (gravity != 0.0) vy += -gravity / 4.0;
    jumpOutOfFluid(yBefore);
}

void Player::travelInFluid(Vec3 input) {
    const bool falling = vy <= 0.0;
    const double yBefore = y;
    // (LivingEntity.getEffectiveGravity applies in the fluids too: slow falling keeps a swimmer from sinking fast.)
    const double gravity = effectGravity(attributes.gravity, slowFalling);
    if (inWater) {
        travelInWater(input, gravity, falling, yBefore);
    } else {
        travelInLava(input, gravity, falling, yBefore);
    }
}

// Swim steering by the look direction, and the creative flight wrapper (gravity is thrown away and the
// vertical velocity decays by 0.6 a tick); LivingEntity.travel picks the medium.
void Player::travel(Vec3 input) {
    if (isSwimming()) {
        const double lookY = static_cast<double>(-mthSin(pitch * kDegToRad));
        const double e = lookY < -0.2 ? 0.085 : 0.06;
        const BlockRegistry& registry = blockRegistry();
        const StateInfo& at = registry.state(blockAt(mthFloor(x), mthFloor(y + 1.0 - 0.1), mthFloor(z)));
        if (lookY <= 0.0 || jumping_ || at.has(kStateWater) || at.has(kStateLava)) vy += (lookY - vy) * e;
    }
    const auto livingTravel = [&](Vec3 in) {
        const bool inLiquid = inWater || isInLava();
        if (inLiquid && !flying) {
            travelInFluid(in);
        } else if (fallFlying) {
            travelFallFlying(in);
        } else {
            travelInAir(in);
        }
    };
    if (flying) {
        const double savedY = vy;
        livingTravel(input);
        vy = savedY * 0.6;
    } else {
        livingTravel(input);
    }
}

void Player::updateBob() {
    const float target = onGround && !isSwimming() ? std::min(0.1f, static_cast<float>(std::sqrt(vx * vx + vz * vz))) : 0.0f;
    bobO_ = bob_;
    bob_ += (target - bob_) * 0.4f;
}

// The player's tick and everything it calls, in order.
void Player::aiStep(const PlayerInput& input) {
    if (sprintTriggerTime_ > 0) --sprintTriggerTime_;
    const bool wasJumping = keys_.jump;
    const bool wasShift = keys_.shift;
    const bool hadForwardImpulse = hasForwardImpulse();
    // The crouch flag (what slows the walk) follows the shift key of the tick before.
    crouching_ = !flying && !isSwimming() && canFitIn(PlayerPose::Crouching) && (wasShift || !canFitIn(PlayerPose::Standing));
    keys_ = input;
    computeMoveVector();

    // Sprint: a double tap of forward within the window, or the sprint key; it stops when forward does.
    const bool slowDueToItem = usingItem && !useItemCanSprint;
    if (wasShift || slowDueToItem || keys_.backward) sprintTriggerTime_ = 0;
    if (canStartSprinting()) {
        if (!hadForwardImpulse) {
            if (sprintTriggerTime_ > 0) {
                sprinting = true;
            } else {
                sprintTriggerTime_ = sprintWindow;
            }
        }
        if (keys_.sprint) sprinting = true;
    }
    if (sprinting) {
        if (isSwimming()) {
            if (shouldStopSwimSprinting()) sprinting = false;
        } else if (shouldStopRunSprinting()) {
            sprinting = false;
        }
    }

    // Flying: spectators always, creative on a second tap of jump within the window.
    bool toggled = false;
    if (canFly) {
        if (spectator) {
            if (!flying) {
                flying = true;
                toggled = true;
            }
        } else if (!wasJumping && keys_.jump) {
            if (jumpTriggerTime_ == 0) {
                jumpTriggerTime_ = 7;
            } else if (!isSwimming()) {
                flying = !flying;
                if (flying && onGround) jumpFromGround();
                toggled = true;
                jumpTriggerTime_ = 0;
            }
        }
    }
    startedGliding = false;
    if (keys_.jump && !toggled && !wasJumping && !onClimbable() && tryToStartFallFlying()) startedGliding = true;  // A fresh jump in the air opens the wings
    if (keys_.jump && !wasJumping && !startedGliding) {  // (a test aid: why a jump in the air did not open the wings)
        static const bool log = std::getenv("FALCON_GLIDE_LOG") != nullptr;
        if (log) falcon::log::line("glide: jump not taken: toggled %d climbable %d onGround %d glider %d levitation %d water %d lava %d flying %d fallFlying %d\n", toggled ? 1 : 0,
                                   onClimbable() ? 1 : 0, onGround ? 1 : 0, gliderEquipped ? 1 : 0, levitation, inWater ? 1 : 0, isInLava() ? 1 : 0,
                                   flying ? 1 : 0, fallFlying ? 1 : 0);
    }
    if (inWater && keys_.shift && !flying) vy += -0.03999999910593033;  // sink
    if (flying) {
        const int dy = (keys_.shift ? -1 : 0) + (keys_.jump ? 1 : 0);
        if (dy != 0) vy += static_cast<double>(static_cast<float>(dy) * effectiveFlyingSpeedOfAbilities() * 3.0f);
    }

    updateBob();
    if (jumpTriggerTime_ > 0) --jumpTriggerTime_;
    if (flying) resetFallDistance();

    // LivingEntity.aiStep
    if (noJumpDelay_ > 0) --noJumpDelay_;
    double tx = vx;
    double ty = vy;
    double tz = vz;
    if (tx * tx + tz * tz < 9.0E-6) {  // a drift too small to see is stopped
        tx = 0.0;
        tz = 0.0;
    }
    if (std::abs(ty) < 0.003) ty = 0.0;
    vx = tx;
    vy = ty;
    vz = tz;
    applyInput();
    if (jumping_ && !flying) {
        const double fluidHeight = isInLava() ? lavaHeight_ : waterHeight_;
        const bool inWaterWithHeight = inWater && fluidHeight > 0.0;
        const double threshold = static_cast<double>(eyeHeight_) < 0.4 ? 0.0 : 0.4;
        if (inWaterWithHeight && (!onGround || fluidHeight > threshold)) {
            vy += 0.03999999910593033;
        } else if (isInLava() && (!onGround || !(lavaHeight_ <= threshold))) {
            vy += 0.03999999910593033;
        } else if ((onGround || (inWaterWithHeight && fluidHeight <= threshold)) && noJumpDelay_ == 0) {
            jumpFromGround();
            noJumpDelay_ = 10;
        }
    } else {
        noJumpDelay_ = 0;
    }
    if (fallFlying) updateFallFlying();
    travel({static_cast<double>(xxa_), 0.0, static_cast<double>(zza_)});
    applyEffectsFromBlocks();

    if (onGround && flying && !spectator) flying = false;  // landing ends creative flight
}

}  // namespace falcon
