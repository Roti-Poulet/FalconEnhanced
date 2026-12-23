#include "game_session_internal.hpp"
#include "falcon/util/log.hpp"

#include <cmath>
#include <string>

namespace falcon {

namespace {

bool isSpawnerBlock(const BlockRegistry& registry, Block b) { return registry.type(b).name == "spawner"; }

std::uint32_t hashPos(int x, int y, int z) {
    std::uint32_t h = static_cast<std::uint32_t>(x) * 0x9E3779B1u;
    h ^= static_cast<std::uint32_t>(y) * 0x85EBCA77u;
    h ^= static_cast<std::uint32_t>(z) * 0xC2B2AE3Du;
    h ^= h >> 15;
    return h;
}

}  // namespace

std::string GameSession::defaultSpawnerMob(int x, int y, int z) const {
    if (dimension_ == 1) return "blaze";  // (a fortress's blaze spawner; the Nether has no other natural spawner)
    if (dimension_ == 2) return "endermite";
    // A spawner's mob is the building's own (the game writes it in the block entity): the stronghold's rooms hold
    // silverfish, a mineshaft's cave spiders, and a dungeon's zombie, skeleton or spider is the random one. The
    // structure blocks around it are the clue here, since the chunk's decoration does not carry block entities.
    const Level& level = renderer_.level();
    bool stronghold = false, mineshaft = false;
    for (int dy = -3; dy <= 3 && !(stronghold && mineshaft); ++dy) {
        for (int dz = -4; dz <= 4 && !(stronghold && mineshaft); ++dz) {
            for (int dx = -4; dx <= 4; ++dx) {
                const Block block = level.block(x + dx, y + dy, z + dz);
                if (registry_->isAir(block)) continue;
                const std::string& name = registry_->type(registry_->state(block).block).name;
                if (name.find("stone_bricks") != std::string::npos || name == "iron_bars") {
                    stronghold = true;
                    break;
                }
                if (name == "oak_planks" || name == "oak_fence" || name == "rail" || name == "powered_rail" || name == "detector_rail") mineshaft = true;
            }
        }
    }
    if (stronghold) return "silverfish";
    if (mineshaft || (y < -8 && (hashPos(x, y, z) & 3u) == 0)) return "cave_spider";
    static constexpr const char* kOverworld[] = {"zombie", "skeleton", "spider"};
    return kOverworld[hashPos(x, y, z) % 3];
}

// BaseSpawner: the monster spawner block. Its state lives in the block storages (BlockStorage::spawner), so it is saved
// with the world like a chest's contents. A spawner block that the player has not touched (a fortress's blaze spawner,
// a dungeon's, a stronghold's) gets its mob the first time its chunk is searched for spawners.
void GameSession::tickSpawners() {
    if (remote_ || !mobSim_ || !registry_) return;
    const Level& level = renderer_.level();
    const Block spawnerState = registry_->parse("spawner").value_or(Block::Air);
    if (spawnerState == Block::Air) return;
    const std::uint16_t spawnerBlock = registry_->state(spawnerState).block;
    // Search newly loaded chunks a few at a time. Only the heights where structures put spawners are walked.
    if (gameTime_ % 10 == 0) {
        const int pcx = chunkOf(static_cast<int>(std::floor(player_.x))), pcz = chunkOf(static_cast<int>(std::floor(player_.z)));
        const int reach = std::max(2, renderDistance() + 1);
        int scanned = 0;
        for (const auto& [cp, chunk] : level.chunks()) {
            if (scanned >= 8) break;
            if (chunk == nullptr) continue;
            if (std::abs(cp.x - pcx) > reach || std::abs(cp.z - pcz) > reach) continue;
            if (!spawnerScanned_.insert(cp).second) continue;
            ++scanned;
            const int sy0 = dimension_ == 1 ? 4 : (dimension_ == 2 ? 6 : 0);
            const int sy1 = dimension_ == 2 ? 11 : 11;
            std::array<Block, kSectionVolume> decoded{};
            for (int sy = sy0; sy <= sy1; ++sy) {
                const SectionPtr& sec = chunk->sections[static_cast<std::size_t>(sy)];
                if (sec == nullptr || sec->isUniform()) continue;
                sec->decode(decoded.data());
                for (int idx = 0; idx < kSectionVolume; ++idx) {
                    if (registry_->state(decoded[static_cast<std::size_t>(idx)]).block != spawnerBlock) continue;
                    const int lx = idx & 15, lz = (idx >> 4) & 15, ly = idx >> 8;
                    const std::array<int, 3> pos{cp.x * 16 + lx, kMinY + sy * 16 + ly, cp.z * 16 + lz};
                    BlockStorage& storage = storages_.ensure(pos, StorageKind::Spawner);
                    if (storage.spawner.mob.empty()) storage.spawner.mob = defaultSpawnerMob(pos[0], pos[1], pos[2]);
                }
            }
        }
    }
    if (!gameRuleOn("spawner_blocks_work") || storages_.size() == 0) return;
    for (auto& [pos, allocation] : storages_.all()) {
        BlockStorage& storage = *allocation;
        if (storage.kind != StorageKind::Spawner) continue;
        if (!level.isLoaded(pos[0], pos[2])) continue;
        if (!isSpawnerBlock(*registry_, level.block(pos[0], pos[1], pos[2]))) continue;
        SpawnerState& sp = storage.spawner;
        static const bool logSpawners = std::getenv("FALCON_SPAWNER_LOG") != nullptr;
        if (sp.mob.empty() || mobSpecies(sp.mob) == nullptr) { sp.delay = 20; continue; }
        const double cx = pos[0] + 0.5, cy = pos[1] + 0.5, cz = pos[2] + 0.5;
        const double pdx = player_.x - cx, pdy = player_.eyeY() - cy, pdz = player_.z - cz;
        const bool near = pdx * pdx + pdy * pdy + pdz * pdz <= static_cast<double>(sp.requiredPlayerRange) * sp.requiredPlayerRange;
        if (logSpawners && gameTime_ % 20 == 0) falcon::log::line("spawner %d %d %d: %s delay %d near %d\n", pos[0], pos[1], pos[2], sp.mob.c_str(), sp.delay, near ? 1 : 0);
        if (!near) { if (sp.delay > 20) sp.delay = 20; continue; }
        if (sp.delay > 0) { --sp.delay; continue; }
        // Count the same kind within the spawner's reach: BaseSpawner.maxNearbyEntities.
        int nearby = 0;
        const double reach = sp.spawnRange + 2.0;
        for (const Mob& m : mobSim_->mobs()) {
            if (m.dead() || m.species == nullptr || sp.mob != m.species->id) continue;
            const double dx = m.x - cx, dy = m.y - cy, dz = m.z - cz;
            if (dx * dx + dy * dy + dz * dz <= reach * reach) ++nearby;
        }
        if (nearby < sp.maxNearby) {
            bool spawnedAny = false;
            for (int attempt = 0; attempt < sp.spawnCount; ++attempt) {
                const double sx = cx + (static_cast<double>(randomFloat()) - randomFloat()) * sp.spawnRange;
                const double sy = static_cast<double>(pos[1]) + (static_cast<double>(randomFloat()) - randomFloat()) * 2.0;
                const double sz = cz + (static_cast<double>(randomFloat()) - randomFloat()) * sp.spawnRange;
                const int bx = static_cast<int>(std::floor(sx)), by = static_cast<int>(std::floor(sy)), bz = static_cast<int>(std::floor(sz));
                if (by <= kMinY || by >= kMaxY - 2) continue;
                const Block feet = level.block(bx, by, bz), head = level.block(bx, by + 1, bz);
                if (!(registry_->isAir(feet) || registry_->state(feet).has(kStateReplaceable)) || !registry_->isAir(head)) continue;
                if (std::abs(sx - player_.x) < 0.8 && std::abs(sz - player_.z) < 0.8 && std::abs(sy - player_.y) < 1.8) continue;
                Mob* mob = mobSim_->spawn(sp.mob, sx, sy, sz, false);
                if (mob == nullptr) break;
                mob->yaw = mob->yawo = static_cast<float>(randomFloat() * 360.0 - 180.0);
                spawnedAny = true;
                if (logSpawners) falcon::log::line("spawner spawned %s at %.1f %.1f %.1f\n", sp.mob.c_str(), sx, sy, sz);
            }
            if (spawnedAny) {
                const std::array<double, 3> where = {cx, cy, cz};
                playWorldSound("entity." + sp.mob + ".ambient", SoundSource::Hostile, 1.0f, 0.8f + randomFloat() * 0.4f, &where);
                for (int i = 0; i < 8; ++i) {
                    const double ox = (randomFloat() - 0.5) * 1.2, oy = (randomFloat() - 0.5) * 1.2, oz = (randomFloat() - 0.5) * 1.2;
                    particles_.spawnNamed("smoke", cx + ox, cy + oy, cz + oz, ox * 0.1, oy * 0.1, oz * 0.1, true);
                }
            }
        }
        sp.delay = 200 + static_cast<int>(randomFloat() * 601.0f);  // BaseSpawner: minSpawnDelay 200, maxSpawnDelay 800
    }
}

}  // namespace falcon
