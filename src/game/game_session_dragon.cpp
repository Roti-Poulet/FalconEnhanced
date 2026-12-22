// GameSession: the fight in the End. The first time the player arrives the Ender Dragon is there, with an end crystal on top of each of the ten pillars; the crystals heal it; when it is
// dead the exit portal opens at the middle of the island, with the dragon egg above it, and the first gateway of the ring appears. (the phases of the dragon are in world/mob.cpp; the
// gateways and their outer islands are here too: TheEndGatewayBlockEntity and EndPodiumFeature.)
#include "game_session_internal.hpp"

#include "falcon/util/log.hpp"

#include "falcon/gfx/texture_manager.hpp"
#include "falcon/render/hand_renderer.hpp"
#include "falcon/render/sprite_renderer.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/nether_decoration.hpp"
#include "falcon/worldgen/overworld_generator.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <random>
#include <utility>

namespace falcon {
namespace {

constexpr double kPiD = 3.14159265358979323846;
// EnderDragonFight.gateways: the twenty angles of the ring of gateways round the central island (2 * (-PI + i * PI / 20)).
constexpr double kGatewayAngleStep = 0.15707963267948966;

const Mob* findDragon(const Mobs& mobs) {
    for (const Mob& m : mobs.mobs()) {
        if (std::string(m.species->id) == "ender_dragon") return &m;
    }
    return nullptr;
}

int countCrystals(const Mobs& mobs) {
    int n = 0;
    for (const Mob& m : mobs.mobs()) {
        if (!m.dead() && (m.species->traits & kMobCrystal) != 0) ++n;
    }
    return n;
}

std::array<int, 3> hubGatewayPos(int index) {
    const double angle = 2.0 * (-kPiD + kGatewayAngleStep * static_cast<double>(index));
    return {static_cast<int>(std::floor(96.0 * std::cos(angle))), 75, static_cast<int>(std::floor(96.0 * std::sin(angle)))};
}

bool isBlockNamedIn(const BlockRegistry& registry, Block b, std::string_view name) {
    return b != Block::Air && registry.type(registry.state(b).block).name == name;
}

}  // namespace

void GameSession::startDragonFight() {
    if (!mobSim_ || dimension_ != 2) return;
    const Level& level = renderer_.level();
    if (!level.isLoaded(0, 0)) return;  // (the arena's middle is made before its podium and the dragon: tickDragonFight asks again)
    if (!exitPortalBuilt_) {
        // EnderDragonFight.scanState: no active exit portal and no portal found yet -> the inactive podium (the bedrock fountain that opens when the dragon dies).
        makeExitPortal(dragonDead_);
        exitPortalBuilt_ = true;
    }
    if (dragonDead_) return;
    const bool wasStarted = dragonStarted_;
    dragonStarted_ = true;
    if (findDragon(*mobSim_) != nullptr) return;  // (it is there already: saved with the End, or this is a return to it)
    // EnderDragonFight.createNewDragon: at the origin, 128 blocks up, facing a random way, in the holding pattern. The first fight's experience is 12000 (a later one 500).
    if (Mob* dragon = mobSim_->spawn("ender_dragon", 0.0, 128.0, 0.0, true)) {
        dragon->yaw = dragon->yawo = randomFloat() * 360.0f;
        dragon->dragonPhase = 0;
        dragon->dragonPhaseTicks = 0;
        dragon->dragonXp = 12000;
    }
    if (!wasStarted || countCrystals(*mobSim_) == 0) {
        for (const EndSpike& spike : endSpikes(info_.seed)) mobSim_->spawn("end_crystal", spike.centerX + 0.5, static_cast<double>(spike.height) + 1.0, spike.centerZ + 0.5, true);
    }
    falcon::log::line("the Ender Dragon and its ten crystals are in the End\n");
}

// EndPodiumFeature.place: the bedrock dish at the middle of the island (PODIUM_RADIUS 4, the rim within 3.5, the inner 2.5 bedrock below and portal/air at the podium's level), the
// four-block pillar in the middle with a torch on each side, and the clearing above it. Active: the ring within 2.5 is the exit portal and what stood above is cleared.
void GameSession::makeExitPortal(bool active) {
    const auto bedrock = registry_->find("bedrock"), endStone = registry_->find("end_stone"), portal = registry_->find("end_portal"), torch = registry_->find("wall_torch");
    if (!bedrock || !endStone || !portal) return;
    const Level& level = renderer_.level();
    if (!level.isLoaded(0, 0)) return;
    if (exitPortalY_ < 0) {
        // EnderDragonFight.spawnExitPortal: the heightmap at (0, 0), less one, down past any bedrock (but not below 63), at least minY + 1.
        int top = kMaxY - 1;
        while (top > kMinY && (level.block(0, top, 0) == Block::Air || registry_->isAir(level.block(0, top, 0)))) --top;
        int y0 = top;  // getHeightmapPos(...).below(): the highest blocking block itself
        while (y0 > 63 && isBlockNamed(level.block(0, y0, 0), "bedrock")) --y0;
        exitPortalY_ = std::max(kMinY + 1, y0);
    }
    const int y0 = exitPortalY_;
    portalEdit_ = true;
    for (int dx = -4; dx <= 4; ++dx) {
        for (int dz = -4; dz <= 4; ++dz) {
            const double distance = std::sqrt(static_cast<double>(dx * dx + dz * dz));
            const bool inside25 = distance <= 2.5;
            const bool inside35 = distance <= 3.5;
            if (!inside25 && !inside35) continue;
            for (int dy = -1; dy <= 32; ++dy) {
                Block put = Block::Air;
                if (dy < 0) put = inside25 ? *bedrock : *endStone;
                else if (dy > 0) put = Block::Air;
                else if (!inside25) put = *bedrock;
                else put = active ? *portal : Block::Air;
                setBlock(dx, y0 + dy, dz, put);
            }
        }
    }
    for (int i = 0; i < 4; ++i) setBlock(0, y0 + i, 0, *bedrock);  // the pillar in the middle (it overwrites the portal's centre at its level)
    if (torch) {
        const char* facing[4] = {"north", "south", "west", "east"};
        const int offset[4][2] = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};
        for (int i = 0; i < 4; ++i) setBlock(offset[i][0], y0 + 2, offset[i][1], registry_->with(*torch, "facing", facing[i]));
    }
    portalEdit_ = false;
}

// EnderDragonFight.setDragonKilled: on the first kill the dragon egg goes on the pillar (the game places it at the heightmap position above the podium).
void GameSession::placeDragonEgg() {
    if (dragonEggPlaced_ || exitPortalY_ < 0) return;
    const auto egg = registry_->find("dragon_egg");
    if (!egg) return;
    portalEdit_ = true;
    setBlock(0, exitPortalY_ + 4, 0, *egg);
    portalEdit_ = false;
    dragonEggPlaced_ = true;
}

// A block written for the End's own structures: straight into the world when the chunk is loaded (so it is lit and meshed), else into the dimension's edits, which the
// chunk gets back when it is made.
bool GameSession::writeEndBlock(int x, int y, int z, Block block) {
    if (y < kMinY || y >= kMaxY) return false;
    if (renderer_.level().isLoaded(x, z)) return setBlock(x, y, z, block);
    if (!edits_) return false;
    edits_->set(x, y, z, block);
    return true;
}

// EndGatewayFeature.place: the gateway block between its bedrock caps, in a 3 x 5 x 3 box of air.
void GameSession::placeEndGatewayAt(int x, int y, int z) {
    const auto gateway = registry_->find("end_gateway");
    const auto bedrock = registry_->find("bedrock");
    if (!gateway || !bedrock) return;
    portalEdit_ = true;
    for (int dy = -2; dy <= 2; ++dy) {
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
                const bool sameX = dx == 0, sameY = dy == 0, sameZ = dz == 0;
                Block wanted;
                if (sameX && sameY && sameZ) wanted = *gateway;
                else if (sameY) wanted = Block::Air;
                else if (std::abs(dy) == 2 && sameX && sameZ) wanted = *bedrock;
                else if ((sameX || sameZ) && std::abs(dy) != 2) wanted = *bedrock;
                else wanted = Block::Air;
                writeEndBlock(x + dx, y + dy, z + dz, wanted);
            }
        }
    }
    portalEdit_ = false;
    endGatewayPositions_.push_back({x, y, z});
    const std::array<double, 3> at = {x + 0.5, y + 0.5, z + 0.5};
    playWorldSound("block.end_gateway.spawn", SoundSource::Blocks, 1.0f, 1.0f, &at);
}

// EndIslandFeature: the little ball of end stone a gateway makes when its far end falls in the void (a radius of 4 to 6, each layer a block lower and half a block smaller).
void GameSession::placeEndIslandAt(int x, int y, int z) {
    const auto endStone = registry_->find("end_stone");
    if (!endStone) return;
    float size = static_cast<float>(rng_() % 3u) + 4.0f;
    int layer = 0;
    while (size > 0.5f) {
        for (int dx = static_cast<int>(std::floor(-size)); dx <= static_cast<int>(std::ceil(size)); ++dx) {
            for (int dz = static_cast<int>(std::floor(-size)); dz <= static_cast<int>(std::ceil(size)); ++dz) {
                if (static_cast<float>(dx * dx + dz * dz) <= (size + 1.0f) * (size + 1.0f)) writeEndBlock(x + dx, y + layer, z + dz, *endStone);
            }
        }
        size -= static_cast<float>(rng_() % 2u) + 0.5f;
        --layer;
    }
}

// EnderDragonFight.spawnNewGateway: one of the twenty places of the ring at radius 96 (the indices shuffled; the last taken), at y 75.
void GameSession::spawnNewGateway() {
    if (dragonGatewayOrder_.empty()) {
        dragonGatewayOrder_.resize(20);
        for (int i = 0; i < 20; ++i) dragonGatewayOrder_[static_cast<std::size_t>(i)] = i;
        std::shuffle(dragonGatewayOrder_.begin(), dragonGatewayOrder_.end(), rng_);
    }
    const int index = dragonGatewayOrder_.back();
    dragonGatewayOrder_.pop_back();
    const std::array<int, 3> pos = hubGatewayPos(index);
    placeEndGatewayAt(pos[0], pos[1], pos[2]);
    falcon::log::line("end gateway at %d %d %d\n", pos[0], pos[1], pos[2]);
}

// TheEndGatewayBlockEntity, in the End only. A gateway of the inner ring takes the player to the outer islands (creating an island and a gateway back when there is nothing
// there yet: findOrCreateValidTeleportPos + spawnGatewayPortal); one of the outer islands brings them back to the ground near the gateway of the inner ring it belongs to
// (its exit is that gateway's position, and findExitPosition picks the tallest block round it). x/y/z is the gateway block entered.
bool GameSession::endGatewayDestination(int x, int, int z, std::array<double, 3>& out) {
    if (dimension_ != 2 || !registry_) return false;
    const BlockRegistry& registry = *registry_;
    const worldgen::OverworldGenerator* generator = activeGenerator();
    if (generator == nullptr) return false;
    std::map<std::pair<int, int>, std::shared_ptr<Chunk>> chunks;
    const WorldEdits* editStore = edits_.get();
    const auto generated = [&](int cx, int cz) -> const Chunk* {
        const auto key = std::make_pair(cx, cz);
        const auto known = chunks.find(key);
        if (known != chunks.end()) return known->second.get();
        std::shared_ptr<Chunk> chunk = generator->generate(cx, cz);
        const Chunk* raw = chunk.get();
        chunks.emplace(key, std::move(chunk));
        return raw;
    };
    const auto blockAt = [&](int bx, int by, int bz) -> Block {
        if (by < kMinY || by >= kMaxY) return Block::Air;
        if (renderer_.level().isLoaded(bx, bz)) return renderer_.level().block(bx, by, bz);
        if (editStore != nullptr) {
            const Block edited = editStore->get(bx, by, bz, Block::Air);
            if (edited != Block::Air) return edited;
        }
        const Chunk* chunk = generated(chunkOf(bx), chunkOf(bz));
        return chunk != nullptr ? chunk->at(bx & 15, by, bz & 15) : Block::Air;
    };
    const auto isFull = [&](Block b) { return b != Block::Air && registry.state(b).has(kStateFullCollision); };
    const auto isBedrock = [&](Block b) { return isBlockNamedIn(registry, b, "bedrock"); };
    const auto isGateway = [&](Block b) { return isBlockNamedIn(registry, b, "end_gateway"); };
    // TheEndGatewayBlockEntity.findTallestBlock: the highest full block in the square of `radius` columns round (ix, iz) that is not the gateway itself (the centre is skipped
    // when includeBedrock is false, as in the game), from the top of the world down; the bedrock is taken only when told to (and never the gateway block, which the game's
    // own pass has not placed when it first looks).
    const auto tallest = [&](int ix, int iy, int iz, int radius, bool includeBedrock, bool skipCentre) -> std::array<int, 3> {
        bool found = false;
        int bx = ix, by = iy, bz = iz;
        for (int dz = -radius; dz <= radius; ++dz) {
            for (int dx = -radius; dx <= radius; ++dx) {
                if (skipCentre && dx == 0 && dz == 0) continue;
                for (int scanY = kMaxY - 1; scanY > (found ? by : kMinY); --scanY) {
                    const Block b = blockAt(ix + dx, scanY, iz + dz);
                    if (!isFull(b) || isGateway(b) || (!includeBedrock && isBedrock(b))) continue;
                    if (!found || scanY > by) {
                        found = true;
                        by = scanY;
                        bx = ix + dx;
                        bz = iz + dz;
                    }
                    break;
                }
            }
        }
        return {bx, by, bz};
    };
    const auto findExitPosition = [&](const std::array<int, 3>& exitPortal) -> std::array<double, 3> {
        // EndGatewayBlockEntity.findExitPosition: the tallest block near the portal (its own cell passed over, bedrock not counted), and the first free block above it.
        const std::array<int, 3> tallestBlock = tallest(exitPortal[0], exitPortal[1] + 2, exitPortal[2], 5, false, true);
        return {static_cast<double>(tallestBlock[0]) + 0.5, static_cast<double>(tallestBlock[1] + 1), static_cast<double>(tallestBlock[2]) + 0.5};
    };
    const double radial = std::sqrt(static_cast<double>(x) * x + static_cast<double>(z) * z);
    if (radial < 300.0) {
        // A gateway of the inner ring: the far end on the ring of outer islands (TheEndGatewayBlockEntity.findOrCreateValidTeleportPos and spawnGatewayPortal).
        if (radial < 1.0e-6) return false;
        const double dirX = static_cast<double>(x) / radial, dirZ = static_cast<double>(z) / radial;
        double tentX = dirX * 1024.0, tentZ = dirZ * 1024.0;
        const auto chunkEmpty = [&](double px, double pz) -> bool {
            const Chunk* chunk = generated(static_cast<int>(std::floor(px / 16.0)), static_cast<int>(std::floor(pz / 16.0)));
            if (chunk == nullptr) return true;
            for (const SectionPtr& section : chunk->sections) {
                if (section && (!section->isUniform() || section->uniform != Block::Air)) return false;
            }
            return true;
        };
        // Back past a non-empty chunk, then forward past the empty ones to the first that has land (up to 16 steps each, as the game does).
        int tries = 16;
        while (!chunkEmpty(tentX, tentZ)) {
            if (--tries <= 0) break;
            tentX -= dirX * 16.0;
            tentZ -= dirZ * 16.0;
        }
        tries = 16;
        while (chunkEmpty(tentX, tentZ)) {
            if (--tries <= 0) break;
            tentX += dirX * 16.0;
            tentZ += dirZ * 16.0;
        }
        const int chunkX = static_cast<int>(std::floor(tentX / 16.0)), chunkZ = static_cast<int>(std::floor(tentZ / 16.0));
        const auto endStone = registry.find("end_stone");
        // findValidSpawnInChunk: end stone with two blocks of room above it, nearest to the origin of the world.
        bool foundSpawn = false;
        int spawnX = 0, spawnZ = 0;
        double bestDistance = 0.0;
        if (endStone) {
            const int minX = chunkX * 16, minZ = chunkZ * 16;
            int topSection = -1;
            const auto known = chunks.find({chunkX, chunkZ});
            if (known != chunks.end() && known->second) {
                for (int s = kSectionCount - 1; s >= 0; --s) {
                    if (known->second->sections[static_cast<std::size_t>(s)]) {
                        topSection = s;
                        break;
                    }
                }
            } else if (const Chunk* chunk = generated(chunkX, chunkZ)) {
                for (int s = kSectionCount - 1; s >= 0; --s) {
                    if (chunk->sections[static_cast<std::size_t>(s)]) {
                        topSection = s;
                        break;
                    }
                }
            }
            const int topY = topSection >= 0 ? std::min(kMaxY - 1, kMinY + (topSection + 1) * kSectionSize) : 30;
            for (int bz = minZ; bz < minZ + 16; ++bz) {
                for (int bx = minX; bx < minX + 16; ++bx) {
                    for (int by = 30; by <= topY; ++by) {
                        if (!isBlockNamedIn(registry, blockAt(bx, by, bz), "end_stone")) continue;
                        if (isFull(blockAt(bx, by + 1, bz)) || isFull(blockAt(bx, by + 2, bz))) continue;
                        const double ox = bx + 0.5, oy = by + 0.5, oz = bz + 0.5;
                        const double distance = ox * ox + oy * oy + oz * oz;
                        if (!foundSpawn || distance < bestDistance) {
                            foundSpawn = true;
                            bestDistance = distance;
                            spawnX = bx;
                            spawnZ = bz;
                        }
                    }
                }
            }
        }
        int baseX = spawnX, baseZ = spawnZ;
        if (!foundSpawn) {
            // EndIslandFeature, at the block containing (tentX + 0.5, 75, tentZ + 0.5): made only when the island is not there yet (the first use of this gateway).
            baseX = static_cast<int>(std::floor(tentX + 0.5));
            baseZ = static_cast<int>(std::floor(tentZ + 0.5));
            bool islandThere = false;
            if (endStone) {
                for (int dy = 0; dy >= -8 && !islandThere; --dy) islandThere = blockAt(baseX, 75 + dy, baseZ) == *endStone;
            }
            if (!islandThere) placeEndIslandAt(baseX, 75, baseZ);
        }
        // The tallest ground around the chunk's spawn or the island (no bedrock: the outer islands have none, and this keeps the answer the same once the return gateway stands there).
        const std::array<int, 3> ground = tallest(baseX, 75, baseZ, 16, false, false);
        const int gatewayX = ground[0], gatewayZ = ground[2];
        const int gatewayY = ground[1] + 10;
        if (!isBlockNamedIn(registry, blockAt(gatewayX, gatewayY, gatewayZ), "end_gateway")) {
            placeEndGatewayAt(gatewayX, gatewayY, gatewayZ);
            falcon::log::line("end gateway: an outer island portal at %d %d %d\n", gatewayX, gatewayY, gatewayZ);
        }
        out = findExitPosition({gatewayX, gatewayY, gatewayZ});
        return true;
    }
    // A gateway of the outer islands: back to the ground near the inner ring's gateway whose ray it lies on (the block entity keeps that gateway as its exit).
    const double angle = std::atan2(static_cast<double>(z), static_cast<double>(x));
    int bestIndex = 0;
    double bestDot = -2.0;
    for (int i = 0; i < 20; ++i) {
        const double candidate = 2.0 * (-kPiD + kGatewayAngleStep * static_cast<double>(i));
        const double dot = std::cos(candidate) * std::cos(angle) + std::sin(candidate) * std::sin(angle);
        if (dot > bestDot) {
            bestDot = dot;
            bestIndex = i;
        }
    }
    out = findExitPosition(hubGatewayPos(bestIndex));
    return true;
}

// TheEndGatewayBlockEntity's teleportation: the player is put on the ground at the far portal, at rest, and the gateway stays dark for its cooldown (40 ticks). The
// chunks there may have to be loaded first, so the loading screen holds them, as a /tp does.
void GameSession::teleportInEnd(double x, double y, double z) {
    const std::array<double, 3> from = {player_.x, player_.y, player_.z};
    player_.setPosition(x, y, z);
    player_.vx = player_.vy = player_.vz = 0.0;
    player_.fallDistance = 0.0;
    if (physics_) physics_->reset();
    gatewayCooldown_ = 40;
    playWorldSound("block.portal.travel", SoundSource::Players, 0.25f, randomFloat() * 0.4f + 0.8f, &from);
    holdForLoading();
    falcon::log::line("end gateway: the player is at %.2f %.2f %.2f\n", x, y, z);  // (a test aid)
}

void GameSession::tickDragonFight() {
    if (!mobSim_ || dimension_ != 2) return;
    if (!exitPortalBuilt_ || (!dragonStarted_ && !dragonDead_)) startDragonFight();
    if (!exitPortalBuilt_) return;
    const Mob* dragon = findDragon(*mobSim_);
    if (dragon != nullptr && dragon->dead() && (dragon->species->traits & kMobDragon) != 0 && dragon->dragonPhase == 9 && dragon->deathTime >= 180 && dragon->deathTime <= 200) {
        // EnderDragon.tickDeath: the explosions all round it over the last second.
        const double px = dragon->x + (static_cast<double>(randomFloat()) - 0.5) * 8.0;
        const double py = dragon->y + 2.0 + (static_cast<double>(randomFloat()) - 0.5) * 4.0;
        const double pz = dragon->z + (static_cast<double>(randomFloat()) - 0.5) * 8.0;
        particles_.spawnNamed("explosion", px, py, pz, 0.0, 0.0, 0.0, true);
    }
    if (dragon != nullptr && !dragon->dead() && dragon->dragonPhase == 5 && dragon->dragonPhaseTicks >= 10 && dragon->dragonPhaseTicks < 210) {
        // DragonSittingFlamingPhase.doClientTick: the breath cloud's particles round the point it was breathed at.
        for (int i = 0; i < 3; ++i) {
            const double ox = (static_cast<double>(randomFloat()) - 0.5) * 2.0, oy = (static_cast<double>(randomFloat()) - 0.5) * 2.0, oz = (static_cast<double>(randomFloat()) - 0.5) * 2.0;
            particles_.spawnNamed("dragon_breath", dragon->dragonBreathX + ox, dragon->dragonBreathY + 1.0 + oy, dragon->dragonBreathZ + oz,
                                  (static_cast<double>(randomFloat()) - 0.5) * 0.1, static_cast<double>(randomFloat()) * 0.2, (static_cast<double>(randomFloat()) - 0.5) * 0.1, true);
        }
    }
    if (dragonDead_ && exitPortalY_ >= 0) {
        // EndPortalBlock.animateTick: a portal swirl over a block of the open exit portal's ring.
        for (int tries = 0; tries < 4; ++tries) {
            const int dx = static_cast<int>(randomFloat() * 5.0f) - 2, dz = static_cast<int>(randomFloat() * 5.0f) - 2;
            if (dx == 0 && dz == 0) continue;
            if (dx * dx + dz * dz > 6) continue;
            particles_.spawnNamed("portal", static_cast<double>(dx) + randomFloat(), static_cast<double>(exitPortalY_) + randomFloat() * 0.5, static_cast<double>(dz) + randomFloat(),
                                  (static_cast<double>(randomFloat()) - 0.5) * 0.6, (static_cast<double>(randomFloat()) - 0.5) * 0.4, (static_cast<double>(randomFloat()) - 0.5) * 0.6, true);
            break;
        }
    }
    for (const std::array<int, 3>& gateway : endGatewayPositions_) {
        const double gx = gateway[0] + 0.5 - player_.x, gy = gateway[1] + 0.5 - player_.y, gz = gateway[2] + 0.5 - player_.z;
        if (gx * gx + gy * gy + gz * gz > 64.0 * 64.0) continue;
        // EndGatewayBlock.animateTick: the portal swirls of a gateway, drawn in towards its middle.
        for (int i = 0; i < 2; ++i) {
            const double ox = static_cast<double>(randomFloat()) - 0.5, oy = static_cast<double>(randomFloat()) - 0.5, oz = static_cast<double>(randomFloat()) - 0.5;
            particles_.spawnNamed("portal", gateway[0] + 0.5 + ox * 1.4, gateway[1] + 0.5 + oy * 1.4, gateway[2] + 0.5 + oz * 1.4, -ox * 0.25, -oy * 0.25, -oz * 0.25, true);
        }
    }
    if (dragonDead_ || !dragonStarted_) return;
    if (dragon == nullptr) {  // it is gone (it was removed 200 ticks after its death): the fight is won
        dragonDead_ = true;
        makeExitPortal(true);
        placeDragonEgg();
        spawnNewGateway();
        falcon::log::line("the Ender Dragon is dead: the exit portal is open\n");
    }
}

// EnderDragonRenderer.submitCrystalBeams: the beam from the crystal nearest the dragon (the one healing it) to the dragon, drawn as two crossed additive faces of
// the game's beam picture, full of its white-violet streaks.
void GameSession::renderDragonBeams(const std::array<double, 3>& camPos) {
    if (!mobSim_ || dimension_ != 2) return;
    const Mob* dragon = nullptr;
    for (const Mob& m : mobSim_->mobs()) {
        if ((m.species->traits & kMobDragon) != 0) {
            dragon = &m;
            break;
        }
    }
    if (dragon == nullptr || dragon->dead() || dragon->dragonCrystalId < 0) return;
    const Mob* crystal = mobSim_->find(dragon->dragonCrystalId);
    if (crystal == nullptr || crystal->dead()) return;
    if (!crystalBeamTried_) {
        crystalBeamTried_ = true;
        if (const auto image = TextureManager::decode(resources_, "entity/end_crystal/end_crystal_beam.png")) crystalBeamTexture_ = Texture2D(*image, FilterMode::Linear);
    }
    if (crystalBeamTexture_.id() == 0) return;
    const double sx = crystal->x, sy = crystal->y + 1.0 + std::sin(static_cast<double>(crystal->age) * 0.2) * 0.1, sz = crystal->z;
    const double ex = dragon->x, ey = dragon->y + 2.0, ez = dragon->z;
    double dx = ex - sx, dy = ey - sy, dz = ez - sz;
    const double length = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (length < 1.0e-3) return;
    dx /= length;
    dy /= length;
    dz /= length;
    double ux, uy, uz;
    if (std::abs(dy) > 0.9) {  // cross(dir, (1, 0, 0))
        ux = 0.0;
        uy = dz;
        uz = -dy;
    } else {  // cross(dir, (0, 1, 0))
        ux = -dz;
        uy = 0.0;
        uz = dx;
    }
    {
        const double ul = std::sqrt(ux * ux + uy * uy + uz * uz);
        ux /= ul;
        uy /= ul;
        uz /= ul;
    }
    const double vx = dy * uz - dz * uy, vy = dz * ux - dx * uz, vz = dx * uy - dy * ux;
    constexpr double kHalf = 0.25;
    const auto rel = [&](double x, double y, double z) {
        return std::array<float, 3>{static_cast<float>(x - camPos[0]), static_cast<float>(y - camPos[1]), static_cast<float>(z - camPos[2])};
    };
    const Matrix4f viewProj = renderer_.viewProjection();
    const std::array<float, 3> fogColor = renderer_.fogColor();
    const std::array<float, 2> fogRange = renderer_.fogRange(static_cast<float>(renderDistance()) * 16.0f);
    SpriteRenderer& sprites = renderer_.sprites();
    sprites.begin(viewProj, fogColor, fogRange, crystalBeamTexture_, nullptr, renderer_.lightmapTexture(), /*fullbright=*/true);
    for (int plane = 0; plane < 2; ++plane) {
        const double px = plane == 0 ? ux : vx, py = plane == 0 ? uy : vy, pz = plane == 0 ? uz : vz;
        sprites.quad(rel(sx + px * kHalf, sy + py * kHalf, sz + pz * kHalf), rel(sx - px * kHalf, sy - py * kHalf, sz - pz * kHalf),
                     rel(ex - px * kHalf, ey - py * kHalf, ez - pz * kHalf), rel(ex + px * kHalf, ey + py * kHalf, ez + pz * kHalf),
                     0.0f, 0.0f, 1.0f, 1.0f, {1.0f, 0.62f, 1.0f}, 0.8f);
    }
    sprites.end(false, SpriteBlend::Additive);
}

// BossHealthOverlay.render: every boss bar, twelve units from the top and nineteen apart, its name centred over it and its fill drawn as far as the
// progress. The Ender Dragon's own bar is one of them - the game's server adds a boss event for the fight, so there is one drawing for the dragon and for
// whatever a mod puts up, not two - and it is the first, because the fight started before anything a mod added.
void GameSession::drawBossBars(GuiGraphics& g, int guiWidth, int guiHeight) {
    std::vector<BossBar> withDragon;  // (only built when the fight is on: otherwise the list is used as it is)
    const std::vector<BossBar>* bars = &overlays_.bossBars().bars();
    const Mob* dragon = mobSim_ != nullptr && dimension_ == 2 ? findDragon(*mobSim_) : nullptr;
    if (dragon != nullptr && !dragon->dead() && dragon->dragonPhase != 9) {
        BossBar bar;
        bar.id = "falcon:ender_dragon";
        bar.name = plainStyledText(services_.language.get("entity.minecraft.ender_dragon"));
        bar.progress = dragon->species->health > 0.0f ? dragon->health / dragon->species->health : 0.0f;
        bar.color = BossBarColor::Pink;
        withDragon.push_back(std::move(bar));
        withDragon.insert(withDragon.end(), bars->begin(), bars->end());
        bars = &withDragon;
    }
    if (bars->empty()) return;
    const std::vector<BossBarSlot> slots = bossBarSlots(guiWidth, guiHeight, bars->size());
    for (std::size_t i = 0; i < slots.size(); ++i) {
        const BossBar& bar = (*bars)[i];
        const BossBarSlot& slot = slots[i];
        if (!bar.name.empty()) {  // the name, centred over the bar (BossHealthOverlay draws it after the bar, nine above it)
            drawStyled(g, bar.name, static_cast<float>(guiWidth / 2 - styledWidth(g, bar.name) / 2), static_cast<float>(slot.nameY), 0xFFFFFF, true);
        }
        g.blitSprite(bossBarBackgroundSprite(bar.color, bar.style), slot.x, slot.y, slot.width, slot.height);
        const int filled = bossBarFill(bar.progress);
        if (filled > 0) {  // only the filled part of the progress picture, cut at the edge rather than squashed into it
            g.pushScissor(slot.x, slot.y, slot.x + filled, slot.y + slot.height);
            g.blitSprite(bossBarProgressSprite(bar.color), slot.x, slot.y, slot.width, slot.height);
            g.popScissor();
        }
    }
}

}  // namespace falcon
