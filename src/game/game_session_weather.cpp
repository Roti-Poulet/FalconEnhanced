#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/util/log.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

// GameSession: the weather of a world of this computer. The cycle the game keeps in its level data (ServerLevel.advanceWeatherCycle) runs
// the rain and thunder counts down and draws a new spell when they run out; the frame draws the rain and thunder levels eased towards it
// (ClientLevel); Level.isRainingAt says where the rain reaches (the biome's precipitation and temperature, the open sky) which is what the
// fire, the farmland and the fishing bobber ask; a thunder spell brings bolts down near the player (ServerLevel.tickThunder, LightningBolt),
// and the rain has a sound of its own.

namespace falcon {

using namespace session;

weather::Precipitation GameSession::precipitationAt(int x, int y, int z) const {
    if (dimension_ != 0) return weather::Precipitation::None;  // (the Nether and the End have no weather: Level.isRainingAt never holds there)
    // Level.getBiome: the generator's own biome table, or the one read for a server's chunks. Where neither knows (the simple terrain, a
    // chunk that is not loaded) it is the game's default biome, plains, which rains.
    const worldgen::OverworldGenerator* generator = activeGenerator();
    const worldgen::BiomeRegistry* biomes = generator != nullptr ? &generator->biomes() : remoteBiomes_.get();
    if (biomes == nullptr) return weather::precipitation(0.8f, true);
    worldgen::BiomeId id = worldgen::kNoBiome;
    if (generator != nullptr) {
        id = generator->biomeAt(x, y, z);
    } else if (const Chunk* chunk = renderer_.level().chunk({chunkOf(x), chunkOf(z)}); chunk != nullptr && chunk->biomes) {
        id = static_cast<worldgen::BiomeId>(chunk->biomes->at(x & 15, y, z & 15));
    }
    if (id == worldgen::kNoBiome || id >= biomes->size()) return weather::precipitation(0.8f, true);
    const worldgen::BiomeInfo& info = biomes->info(id);
    return weather::precipitation(info.temperature, info.hasPrecipitation);
}

bool GameSession::rainsAt(int x, int y, int z) const {
    if (!weather_.raining || y < kMinY || y >= kMaxY) return false;
    int sky = 15, block = 0;
    renderer_.lightAt(x, y, z, sky, block);  // (full sky light is Level.canSeeSky: nothing solid over the block takes the light away)
    return weather::fallsOn(weather_, precipitationAt(x, y, z), sky >= 15);
}

int GameSession::weatherTopAt(int x, int z) const {
    const Level& world = renderer_.level();
    if (!world.isLoaded(x, z)) return kMinY - 1;  // (no column to strike)
    for (int y = kMaxY - 1; y >= kMinY; --y) {
        if (!registry_->isAir(world.block(x, y, z))) return y;
    }
    return kMinY - 1;
}

void GameSession::tickWeather() {
    const bool strikeDue = weather::tick(weather_, rng_, gameRuleOn("advance_weather"), dimension_ == 0);
    // FALCON_TEST_LIGHTNING=<seconds>: a bolt near the player that often, for a screenshot of one (the real roll is one tick in a hundred
    // thousand, which no scripted run would ever see).
    static const char* const testStrike = std::getenv("FALCON_TEST_LIGHTNING");
    bool forced = false;
    if (testStrike != nullptr) {
        if (lightningTestTicks_ > 0) --lightningTestTicks_;
        if (lightningTestTicks_ <= 0) {
            lightningTestTicks_ = std::max(1, static_cast<int>(std::atof(testStrike) * 20.0));
            forced = true;
        }
    }
    if ((strikeDue || forced) && weather_.raining && weather_.thundering) {
        const auto target = weather::lightningTarget(player_.x, player_.z, weather::kStrikeRadius, rng_, [this](int x, int z) { return weatherTopAt(x, z); }, kMinY, kMaxY);
        if (target) strikeLightning(target->x, target->y, target->z);
    }
    tickWeatherSound();
    static const bool log = std::getenv("FALCON_WEATHER_LOG") != nullptr;  // (a test aid: the weather, once a second)
    if (log && gameTime_ % 20 == 0) {
        falcon::log::line("weather: %s%s, rain in %d ticks, thunder in %d, clear for %d, levels %.2f/%.2f\n", weather_.raining ? "rain" : "clear",
                          weather_.thundering ? " and thunder" : "", weather_.rainTime, weather_.thunderTime, weather_.clearWeatherTime,
                          static_cast<double>(weather_.rainLevel), static_cast<double>(weather_.thunderLevel));
    }
}

void GameSession::tickWeatherSound() {
    if (weatherSoundTicks_ > 0) {
        --weatherSoundTicks_;
        return;
    }
    weatherSoundTicks_ = 40;  // (the game's weather handler holds one looping sound; this plays it again every two seconds)
    if (weather_.rainLevel <= 0.05f) return;
    const int x = static_cast<int>(std::floor(player_.x)), y = static_cast<int>(std::floor(player_.y)), z = static_cast<int>(std::floor(player_.z));
    if (precipitationAt(x, y, z) == weather::Precipitation::None) return;  // (a desert is quiet, however hard it rains elsewhere)
    // weather.rain where the drops reach the player, weather.rain.above under a roof over their head (the muffled one).
    playWorldSound(rainsAt(x, y + 1, z) ? "weather.rain" : "weather.rain.above", SoundSource::Weather, 0.6f * weather_.rainLevel, 1.0f);
}

void GameSession::applyWeatherCommand(const std::string& kind, int durationTicks) {
    const weather::Kind what = kind == "rain" ? weather::Kind::Rain : kind == "thunder" ? weather::Kind::Thunder : weather::Kind::Clear;
    weather::setWeather(weather_, what, durationTicks, rng_);
    // The state a command puts the world in is the one it is drawn in at once: the levels a client eases (a drizzle, then the storm) are for a
    // weather that changes by itself, not for one that was asked for.
    weather_.rainLevel = weather_.raining ? 1.0f : 0.0f;
    weather_.thunderLevel = weather_.thundering ? 1.0f : 0.0f;
    falcon::log::line("/weather %s: rainTime %d, thunderTime %d, clear for %d ticks\n", kind.c_str(), weather_.rainTime, weather_.thunderTime,
                      weather_.clearWeatherTime);
}

// LightningBolt: the bolt itself (drawn for weather::kFlashTicks), the two sounds, the fire it starts, and what it does to the living things
// within three blocks of it.
void GameSession::strikeLightning(int x, int y, int z) {
    weather_.flashTicks = weather::kFlashTicks;
    renderer_.setLightning(x + 0.5, y + 1.0, z + 0.5, weather_.flashTicks);
    const std::array<double, 3> at = {x + 0.5, y + 0.5, z + 0.5};
    playWorldSound("entity.lightning_bolt.impact", SoundSource::Weather, 2.0f, 1.0f, &at);
    playWorldSound("entity.lightning_bolt.thunder", SoundSource::Weather, 10.0f, 1.0f);  // (it carries: the game makes it a global sound)
    falcon::log::line("lightning struck %d %d %d\n", x, y, z);
    // A rod that was the highest thing in the struck column takes the bolt's charge for eight ticks (LightningBolt.powerLightningRod: the
    // block the bolt hit, if it is one), and the strike itself is a vibration a sculk sensor near it hears.
    if (redstone_) {
        redstone_->lightningStrike(x, y, z);
        redstone_->vibrate(x, y, z, vibration::lightningStrike);
    }
    // The fire: the block the bolt hit and a third of the eight round it, where the ground can hold a flame.
    if (physics_) {
        for (int dx = -1; dx <= 1; ++dx) {
            for (int dz = -1; dz <= 1; ++dz) {
                if ((dx != 0 || dz != 0) && randomFloat() >= 1.0f / 3.0f) continue;
                const int fx = x + dx, fz = z + dz;
                const int ground = dx == 0 && dz == 0 ? y : weatherTopAt(fx, fz);
                if (ground < kMinY || ground + 1 >= kMaxY) continue;
                if (physics_->canPlaceFireAt(fx, ground + 1, fz)) setBlock(fx, ground + 1, fz, physics_->fireStateAt(fx, ground + 1, fz));
            }
        }
    }
    // Everything within three blocks of the bolt: five points of damage (two and a half hearts, LightningBolt's own) and eight seconds of
    // fire. A pig becomes a zombified piglin and a villager a witch (LightningBolt.snapTo the entity's own transformation).
    const Aabb reach{x - 3.0, y - 3.0, z - 3.0, x + 4.0, y + 7.0, z + 4.0};
    if (ready_ && !dead_ && info_.gameType != 3 && player_.boundingBox().intersects(reach)) {
        hurt(5.0f);
        burnTicks_ = std::max(burnTicks_, 160);
    }
    if (!mobSim_) return;
    struct Changed {
        int id = 0;
        std::string into;
        double x = 0.0, y = 0.0, z = 0.0;
    };
    std::vector<Changed> changes;
    for (Mob& mob : mobSim_->mobs()) {
        if (mob.dead() || !mob.box().intersects(reach)) continue;
        mob.burn = std::max(mob.burn, 160);
        mobSim_->hurt(mob.id, 5.0f, x + 0.5, z + 0.5, 0.0f, false);
        const std::string type = mob.species != nullptr ? mob.species->id : std::string();
        if (type == "pig") changes.push_back({mob.id, "zombified_piglin", mob.x, mob.y, mob.z});
        else if (type == "villager") changes.push_back({mob.id, "witch", mob.x, mob.y, mob.z});
        else if (type == "mooshroom") changes.push_back({mob.id, "cow", mob.x, mob.y, mob.z});
    }
    for (const Changed& change : changes) {  // (after the sweep: a mob put in the world while it is walked over would move the list)
        mobSim_->remove([&change](const Mob& mob) { return mob.id == change.id; });
        mobSim_->spawn(change.into, change.x, change.y, change.z);
        falcon::log::line("lightning turned a mob into %s at %.1f %.1f %.1f\n", change.into.c_str(), change.x, change.y, change.z);
    }
}

}  // namespace falcon
