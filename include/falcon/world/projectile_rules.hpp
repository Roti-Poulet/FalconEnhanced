#pragma once

// The numbers the player's own weapons and the shield are made of, as the game's classes work them out, kept apart from the session so that
// they can be checked without a world: a bow's power curve, the speed and the spread its arrow leaves at, the damage the arrow does, how a
// crossbow winds up and a trident is thrown, how far a riptide pushes its thrower, whether a blow is behind a raised shield, and what that
// block costs the shield. The session (game_session_projectiles.cpp, game_session_use.cpp, game_session_player.cpp) reads them from here;
// tests/test_logic_projectiles.cpp checks them.
//
// Nothing here is state: every function is the game's own arithmetic, named after the class and the method it comes from.

#include <algorithm>
#include <cmath>

namespace falcon {
namespace projectiles {

inline constexpr double kPi = 3.14159265358979323846;

// Whose a shot is, in Projectile::ownerId: a mob's own number (1 and up), 0 for a dispenser's, and this for the player's own. It is the
// only negative id there is, so a shot that hits mobs rather than the player can be told from the rest.
inline constexpr int kPlayerOwner = -1;

// Item.getUseDuration for the items whose use is not a meal: the game's bow, crossbow and trident can be held for an hour of ticks (72000),
// the charge or the wind-up being what matters and not the end of the use. A shield is the same: it is up for as long as the key is held.
inline constexpr int kLongUseTicks = 72000;

// BowItem.getPowerForTime: the charge over the 20 ticks a full draw takes, squared and capped at 1. This is the curve the parent task names
// (the 1.21 game smooths the same curve as (f * f + 2f) / 3; if 26.3's own file says that, this one line is the whole change).
inline constexpr int kBowFullDrawTicks = 20;
[[nodiscard]] inline float bowPower(int chargeTicks) {
    float f = static_cast<float>(std::max(chargeTicks, 0)) / static_cast<float>(kBowFullDrawTicks);
    f = f * f;
    return std::min(f, 1.0f);
}

// BowItem.releaseUsing: the arrow leaves at three blocks a tick for a full draw (f * 3.0), and nothing is shot under a tenth of a draw.
inline constexpr double kBowSpeedAtFullDraw = 3.0;
inline constexpr float kBowMinPower = 0.1f;
[[nodiscard]] inline double bowArrowSpeed(float power) { return static_cast<double>(power) * kBowSpeedAtFullDraw; }

// Projectile.shoot: the direction gains a little noise on each axis, a triangle of 0.0075 * inaccuracy either way (the game's
// random.triangle(0.0, 0.0172275 * inaccuracy) on the normalised look, which is this triangle once the length is put back). A bow and a
// crossbow shoot with an inaccuracy of 1, the same number the skeleton's arrow uses in world/mob.cpp.
inline constexpr double kArrowInaccuracy = 1.0;
inline constexpr double kSpreadPerInaccuracy = 0.0075;

// AbstractArrow.onHitEntity: the damage is the arrow's own base damage times how fast it still is, rounded up.
inline constexpr float kArrowBaseDamage = 2.0f;  // the arrow's ATTACK_DAMAGE attribute
[[nodiscard]] inline float arrowDamage(double speed, float baseDamage) {
    return static_cast<float>(std::ceil(speed * static_cast<double>(baseDamage)));
}

// CrossbowItem: 25 ticks (1.25 s) to wind up, five ticks less a level of quick charge, and the arrow leaves at 3.15 blocks a tick.
inline constexpr int kCrossbowChargeTicks = 25;
inline constexpr int kQuickChargeTicks = 5;
inline constexpr int kCrossbowMinChargeTicks = 5;
[[nodiscard]] inline int crossbowChargeTicks(int quickChargeLevel) {
    return std::max(kCrossbowMinChargeTicks, kCrossbowChargeTicks - kQuickChargeTicks * std::max(quickChargeLevel, 0));
}
inline constexpr double kCrossbowArrowSpeed = 3.15;

// CrossbowItem's multishot: the two extra arrows leave ten degrees to either side of the one aimed.
inline constexpr float kMultishotAngle = 10.0f;

// TridentItem.releaseUsing: ten ticks of wind-up at least, then the trident leaves at 2.5 blocks a tick; a riptide trident instead
// pushes its thrower along the look by 1.5 blocks a tick, half again a level, and a block straight up when the thrower stands.
inline constexpr int kTridentMinUseTicks = 10;
inline constexpr double kTridentSpeed = 2.5;
inline constexpr float kTridentBaseDamage = 8.0f;
inline constexpr double kRiptideBaseSpeed = 1.5;
inline constexpr double kRiptidePerLevel = 0.5;
inline constexpr double kRiptideLift = 1.0;
[[nodiscard]] inline double riptideSpeed(int level) {
    return kRiptideBaseSpeed + kRiptidePerLevel * static_cast<double>(std::max(level, 0));
}

// Player.isDamageSourceBlocked: a raised shield answers a blow from the half of the world the player looks at. The game compares the
// horizontal direction from the source to the player with the view vector and blocks when it points behind the source (a dot under
// zero), which is every blow within 90 degrees of the look to either side. A source that bypasses shields (the void, starving) is not
// blocked, and neither is a piercing arrow.
[[nodiscard]] inline bool shieldCovers(double sourceX, double sourceZ, double playerX, double playerZ, float yawDegrees, bool bypassesShield = false,
                                       bool piercingArrow = false) {
    if (bypassesShield || piercingArrow) return false;
    const double lookX = -std::sin(static_cast<double>(yawDegrees) * kPi / 180.0);
    const double lookZ = std::cos(static_cast<double>(yawDegrees) * kPi / 180.0);
    const double toPlayerX = playerX - sourceX, toPlayerZ = playerZ - sourceZ;  // (source.vectorTo(player))
    return toPlayerX * lookX + toPlayerZ * lookZ < 0.0;
}

// Player.hurtCurrentlyUsedShield: a blow of three points or more wears the shield a point plus one for each whole point of it.
inline constexpr float kShieldMinWearDamage = 3.0f;
[[nodiscard]] inline int shieldWear(float amount) {
    if (amount < kShieldMinWearDamage) return 0;
    return 1 + static_cast<int>(std::floor(amount));
}

// An axe takes a shield out of the fight for five seconds (the game's cooldown on it): Player.disableShield.
inline constexpr int kShieldDisableTicks = 100;

// ThrownEnderpearl: the pearl takes its thrower where it broke, at the price of five points of damage (DamageTypes.ENDER_PEARL).
inline constexpr float kPearlDamage = 5.0f;
// ThrownEnderpearl.onHit: one pearl in twenty (random.nextFloat() < 0.05) brings an endermite with it, where the thrower stood.
inline constexpr float kPearlEndermiteChance = 0.05f;

// ThrownEgg.onHitEntity / Snowball.onHitEntity: three points against a blaze or the ender dragon, nothing against anything else (they
// are still hit, and pushed).
inline constexpr float kThrowableHurt = 3.0f;

// ThrowableItemProjectile: half a block across, gravity of a projectile (0.03 a tick), and a quarter of the flight lost a tick (a fifth
// in water) — the numbers game_session_potions.cpp flies a bottle with.
inline constexpr double kThrowableHalf = 0.125;
inline constexpr double kThrowableGravity = 0.03;

}  // namespace projectiles
}  // namespace falcon
