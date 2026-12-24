#include "falcon/render/world_renderer.hpp"
#include "world_renderer_internal.hpp"

#include "falcon/world/block_outlines.hpp"
#include "falcon/world/block_position.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

// WorldRenderer: changing blocks, the light at a place, and what the generator says about the spawn.

namespace falcon {
namespace {

// Light reaches at most 15 blocks sideways: it loses a level a block (the sky's free move is downward
// only). So a chunk whose nearest cell is more than 15 blocks away in x+z cannot change because of an
// edit at (x, z) - the diagonal chunks usually cannot, and the ones two chunks away never can.
bool lightReaches(const ChunkPos& chunk, int x, int z) {
    const int x0 = chunk.x * 16, z0 = chunk.z * 16;
    const int dx = x < x0 ? x0 - x : (x >= x0 + 16 ? x - (x0 + 15) : 0);
    const int dz = z < z0 ? z0 - z : (z >= z0 + 16 ? z - (z0 + 15) : 0);
    return dx + dz <= 15;
}

}  // namespace

void WorldRenderer::meshNow(const SectionKey& key) {
    const ChunkPos pos{key.x, key.z};
    if (key.y < 0 || key.y >= kSectionCount || level_.chunk(pos) == nullptr || !neighborsLit(pos)) return;
    editRemesh_.erase(key);  // (this is the newest mesh of the section: a worker's older one is dropped by its generation)
    MeshResult result{key, stampOf(pos), {}, 0, 0, 0, ++meshGen_[key], {}, {}, kVisibilityOpen, {}};
    if (level_.chunk(pos)->sections[static_cast<std::size_t>(key.y)]) {
        SectionMesh mesh = meshSection(snapshotNeighborhood(level_, key.x, key.y, key.z), models_, key.x * 16, kMinY + key.y * 16, key.z * 16, smoothLighting_, cutoutLeaves_, mergeVariants_);
        result.visibility = mesh.visibility;
        packMesh(result, std::move(mesh));
    }
    meshRequested_.insert(key);
    uploadMesh(std::move(result));
}

void WorldRenderer::meshLater(const SectionKey& key) {
    const ChunkPos pos{key.x, key.z};
    if (key.y < 0 || key.y >= kSectionCount || level_.chunk(pos) == nullptr || !neighborsLit(pos)) return;
    // A section with nothing in it any more is a cheap, empty mesh (and the worker's mesher is only given sections that have something): do it here.
    if (!level_.chunk(pos)->sections[static_cast<std::size_t>(key.y)]) {
        meshNow(key);
        return;
    }
    meshRequested_.insert(key);
    editRemesh_[key] = 0;
    requestSectionMesh(key, -1.0f);  // (a negative priority stays in front of the world that is still being made)
}

void WorldRenderer::retryEditRemesh(const SectionKey& key, std::uint32_t gen) {
    const auto it = editRemesh_.find(key);
    if (it == editRemesh_.end()) return;
    const auto g = meshGen_.find(key);
    if (g == meshGen_.end() || g->second != gen) return;  // a newer request of this section is on its way
    if (++it->second > 3) {
        meshNow(key);  // (the chunk keeps changing under the workers: make it here)
        return;
    }
    requestSectionMesh(key, -1.0f);
}

bool WorldRenderer::setBlock(int x, int y, int z, Block block) {
    const Block previous = level_.block(x, y, z);
    if (!level_.setBlock(x, y, z, block)) return false;
    // The light is the fixed point of "one level less a block, more where the block dims it, plus what
    // blocks give off". Two blocks that dim and give off the same leave it exactly as it was - stone for
    // dirt, a redstone part that only changed its powered state, most furniture - so nothing is relit.
    const bool lightChanges = blockRegistry().state(previous).dampening != blockRegistry().state(block).dampening ||
                              blockRegistry().state(previous).emission != blockRegistry().state(block).emission;
    if (edits_) edits_->set(x, y, z, block);
    ++blockEdits_;  // the carried light may now reach round a corner, or stop at a wall
    // The hybrid LOD surface of this chunk is now out of date. It is made again in update(), a few chunks a frame, so
    // an edit (or a batch of them) never stalls the frame on a full column scan.
    if (lodRealWanted_.load()) realDirty_.insert(ChunkPos{chunkOf(x), chunkOf(z)});
    const int lx = x & 15;
    const int lz = z & 15;
    const int ly = (y - kMinY) & 15;
    const int cx = chunkOf(x);
    const int cz = chunkOf(z);
    const int sy = sectionOf(y);
    // The edited section and, when the block is on a border, the section next to it: their faces change too.
    std::vector<SectionKey> touched = {{cx, cz, sy}};
    if (lx == 0) touched.push_back({cx - 1, cz, sy});
    if (lx == 15) touched.push_back({cx + 1, cz, sy});
    if (lz == 0) touched.push_back({cx, cz - 1, sy});
    if (lz == 15) touched.push_back({cx, cz + 1, sy});
    if (ly == 0) touched.push_back({cx, cz, sy - 1});
    if (ly == 15) touched.push_back({cx, cz, sy + 1});
    for (const SectionKey& k : touched) ++editStamps_[{k.x, k.z}];  // any mesh still being made from older data is stale
    if (batchDepth_ > 0) {  // (see beginBatch: the meshes and the light wait for the end of the batch)
        for (const SectionKey& k : touched) {
            if (std::find(batchTouched_.begin(), batchTouched_.end(), k) == batchTouched_.end()) batchTouched_.push_back(k);
        }
        if (lightChanges) {
            for (int dz = -1; dz <= 1; ++dz) {
                for (int dx = -1; dx <= 1; ++dx) {
                    const ChunkPos c{cx + dx, cz + dz};
                    if (lightReaches(c, x, z)) batchLight_.insert(c);
                }
            }
        }
        return true;
    }
    for (const SectionKey& k : touched) meshNow(k);
    // The light changes too (a torch, a roof, a hole in the ground): redo it for the chunk and the ones
    // the edit can reach, but only if the edit changes what dims or gives off light at all.
    if (lightChanges) {
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
                const ChunkPos c{cx + dx, cz + dz};
                if (lightReaches(c, x, z)) requestLight(c, true);
            }
        }
    }
    return true;
}

void WorldRenderer::endBatch() {
    if (batchDepth_ > 0 && --batchDepth_ > 0) return;
    batchDepth_ = 0;
    std::vector<SectionKey> touched = std::move(batchTouched_);
    batchTouched_.clear();
    // A few sections are made at once, so that an edit shows in the frame it was made in. A great many (a crater, a fill, a chain of TNT) are made by the
    // worker threads, the nearest to the player first: the frame no longer waits for dozens of meshes, and the old ones are drawn for a frame or two.
    constexpr std::size_t kMeshNowMax = 4;
    if (touched.size() <= kMeshNowMax) {
        for (const SectionKey& k : touched) meshNow(k);
    } else {
        const int px = playerChunkX_.load(), pz = playerChunkZ_.load();
        std::sort(touched.begin(), touched.end(), [px, pz](const SectionKey& a, const SectionKey& b) {
            return (a.x - px) * (a.x - px) + (a.z - pz) * (a.z - pz) < (b.x - px) * (b.x - px) + (b.z - pz) * (b.z - pz);
        });
        for (const SectionKey& k : touched) meshLater(k);
    }
    for (const ChunkPos& c : batchLight_) requestLight(c, true);
    batchLight_.clear();
}

TerrainGenerator::Spawn WorldRenderer::findSpawn() const {
    if (overworld_) {
        const worldgen::OverworldGenerator::Spawn s = overworld_->findSpawn();
        return {s.x, s.y, s.z};
    }
    return generator_.findSpawn();
}

int WorldRenderer::surfaceHeight(int x, int z) const { return overworld_ ? overworld_->surfaceHeightAt(x, z) : generator_.surfaceHeight(x, z); }

void WorldRenderer::lightAt(int x, int y, int z, int& sky, int& block) const {
    sky = 15;
    block = 0;
    const Chunk* chunk = level_.chunk({chunkOf(x), chunkOf(z)});
    if (chunk == nullptr || !chunk->light) return;
    sky = chunk->light->skyAt(x & 15, y, z & 15);
    block = chunk->light->blockAt(x & 15, y, z & 15);
}

void WorldRenderer::lightAtWithCarried(int x, int y, int z, int& sky, int& block) const {
    lightAt(x, y, z, sky, block);
    if (heldLightLevel_ <= 0) return;
    const int half = kHeldLightSize / 2;  // the volume's corner is `half` blocks off the block it shines from (see setCarriedLight)
    const int cx = x - (heldLightX_ - half), cy = y - (heldLightY_ - half), cz = z - (heldLightZ_ - half);
    if (cx < 0 || cy < 0 || cz < 0 || cx >= kHeldLightSize || cy >= kHeldLightSize || cz >= kHeldLightSize) return;
    const std::size_t index = static_cast<std::size_t>(cx + kHeldLightSize * (cy + kHeldLightSize * cz));
    if (index < heldLightVolume_.size()) block = std::max(block, static_cast<int>(heldLightVolume_[index]) / 17);
}

}  // namespace falcon
