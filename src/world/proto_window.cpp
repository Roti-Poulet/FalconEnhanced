#include "falcon/world/proto_window.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <iterator>
#include <functional>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace falcon {
namespace {

using Clock = std::chrono::steady_clock;

double millisSince(Clock::time_point since) { return std::chrono::duration<double, std::milli>(Clock::now() - since).count(); }

// The 5 x 5 chunks of terrain a chunk's finishing needs: its own and the eight around it, and the eight around those (the
// neighbours' passes read them). Indexed by the offset from the chunk being finished, -2..2.
constexpr int kSide = 5;
constexpr int kCells = kSide * kSide;
[[nodiscard]] constexpr int cell(int ix, int iz) { return (iz + 2) * kSide + (ix + 2); }

}  // namespace

struct ProtoWindow::Impl {
    Impl(const Features& featuresIn, const worldgen::OverworldGenerator& generatorIn) : features(featuresIn), generator(generatorIn) {}

    const Features& features;
    const worldgen::OverworldGenerator& generator;

    // One chunk of the window: its terrain, and what its features wrote into the chunks around it.
    struct Entry {
        ChunkPos pos;
        mutable std::mutex mutex;
        mutable std::condition_variable cv;  // (a terrain generation or a pass in progress; both always end)
        bool generating = false;
        std::shared_ptr<Chunk> terrain;    // set once, with `extras`
        worldgen::ChunkExtras extras;
        bool passRunning = false;
        bool passDone = false;             // this chunk's features have run (once)
        std::vector<Features::Write> writes;  // and what they wrote, wherever it landed
        bool finishing = false;
        bool finished = false;             // the finished chunk has been handed out
        std::shared_ptr<Chunk> result;
    };
    using EntryPtr = std::shared_ptr<Entry>;

    mutable std::mutex mapMutex;
    std::unordered_map<ChunkPos, EntryPtr, ChunkPosHash> entries;

    mutable std::mutex statsMutex;
    long terrainJobs = 0, passJobs = 0, finishedChunks = 0;
    double terrainMs = 0.0, passMs = 0.0;

    [[nodiscard]] EntryPtr entry(ChunkPos pos) {
        std::lock_guard<std::mutex> lock(mapMutex);
        EntryPtr& slot = entries[pos];
        if (!slot) {
            slot = std::make_shared<Entry>();
            slot->pos = pos;
        }
        return slot;
    }

    // The chunk's terrain, generated here or waited for when another worker is generating it. A generation never waits for
    // anything, so this wait always ends. Without `wait`, a chunk another worker is on is left to it.
    void ensureTerrain(const EntryPtr& e, bool wait = true) {
        std::unique_lock<std::mutex> lock(e->mutex);
        if (e->terrain) return;
        if (e->generating) {
            if (wait) e->cv.wait(lock, [&] { return !e->generating; });
            return;
        }
        e->generating = true;
        lock.unlock();
        const auto started = Clock::now();
        worldgen::ChunkExtras extras;
        std::shared_ptr<Chunk> terrain = generator.generate(e->pos.x, e->pos.z, extras);
        const double ms = millisSince(started);
        lock.lock();
        e->terrain = std::move(terrain);
        e->extras = std::move(extras);
        e->generating = false;
        e->cv.notify_all();
        lock.unlock();
        std::lock_guard<std::mutex> stats(statsMutex);
        ++terrainJobs;
        terrainMs += ms;
    }

    [[nodiscard]] bool allPassed(const std::array<EntryPtr, kCells>& window, int ix, int iz) const {
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
                const Entry& e = *window[cell(ix + dx, iz + dz)];
                std::lock_guard<std::mutex> lock(e.mutex);
                if (!e.passDone) return false;
            }
        }
        return true;
    }

    // The chunk at (ix, iz) of the window, finished: its terrain plus the nine passes' writes, in the game's chunk order
    // (north-west first, its own pass in the middle), so a block that two passes write is the last one's, as it was when the
    // one-chunk pipeline ran the same nine passes into one chunk.
    [[nodiscard]] std::shared_ptr<Chunk> build(const std::array<EntryPtr, kCells>& window, int ix, int iz) const {
        const Entry& centre = *window[cell(ix, iz)];
        std::shared_ptr<Chunk> terrain;
        std::array<std::uint8_t, 4 * 4 * BiomeGrid::kQuartsY> biomeIds{};
        {
            std::lock_guard<std::mutex> lock(centre.mutex);
            terrain = centre.terrain;
            std::copy(centre.extras.biomes.ids.begin(), centre.extras.biomes.ids.end(), biomeIds.begin());
        }
        auto chunk = std::make_shared<Chunk>(*terrain);
        auto grid = std::make_shared<BiomeGrid>();
        std::copy(biomeIds.begin(), biomeIds.end(), grid->ids.begin());
        chunk->biomes = std::move(grid);
        std::array<std::unique_ptr<SectionBuilder>, kSectionCount> builders;
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
                const Entry& pass = *window[cell(ix + dx, iz + dz)];
                // The pass's writes are read where they lie: a pass that has run never changes them again, and copying a
                // finished pass's few thousand writes into a local vector (nine times, a chunk) was most of what a chunk's
                // assembly cost. No builder call takes a lock, so holding the entry's for the walk is safe.
                std::lock_guard<std::mutex> lock(pass.mutex);
                for (const Features::Write& write : pass.writes) {
                    if ((write.x >> 4) != centre.pos.x || (write.z >> 4) != centre.pos.z) continue;
                    const int section = sectionOf(write.y);
                    if (!builders[static_cast<std::size_t>(section)]) {
                        builders[static_cast<std::size_t>(section)] = std::make_unique<SectionBuilder>();
                        builders[static_cast<std::size_t>(section)]->load(chunk->sections[static_cast<std::size_t>(section)]);
                    }
                    builders[static_cast<std::size_t>(section)]->set(write.x & 15, write.y - (kMinY + section * 16), write.z & 15, write.block);
                }
            }
        }
        for (int section = 0; section < kSectionCount; ++section) {
            if (builders[static_cast<std::size_t>(section)]) chunk->sections[static_cast<std::size_t>(section)] = builders[static_cast<std::size_t>(section)]->build();
        }
        return chunk;
    }

    // The terrain of every chunk of the window within `radius` of (ix, iz). Workers near each other want the same chunks: first make those that nobody
    // is making, and only then wait for the others, so that no worker sleeps while there is work of its own left. False: the job is not wanted any more.
    [[nodiscard]] bool ensureSquare(const std::array<EntryPtr, kCells>& window, int ix, int iz, int radius, const std::function<bool()>* wanted = nullptr) {
        for (const bool wait : {false, true}) {
            for (int dz = -radius; dz <= radius; ++dz) {
                for (int dx = -radius; dx <= radius; ++dx) {
                    ensureTerrain(window[cell(ix + dx, iz + dz)], wait);
                    if (wanted != nullptr && *wanted && !(*wanted)()) return false;
                }
            }
        }
        return true;
    }

    // Runs the features of the chunk at (ix, iz) of the window, once, and then sees whether that pass was the last one any
    // chunk around it was waiting for. Only the inner 3 x 3: a pass needs the nine chunks around its own, which is exactly
    // the window (a chunk two out is run by another job, which holds the window it needs).
    // False: another worker is running this pass and `wait` is off (call again later).
    bool runPass(const std::array<EntryPtr, kCells>& window, int ix, int iz, std::vector<Finished>& out, bool wait = true) {
        if (ix < -1 || ix > 1 || iz < -1 || iz > 1) return true;
        const EntryPtr centre = window[cell(ix, iz)];
        bool run = false;
        {
            std::unique_lock<std::mutex> lock(centre->mutex);
            if (centre->passDone) {
                // (nothing to do)
            } else if (centre->passRunning) {
                if (!wait) return false;
                centre->cv.wait(lock, [&] { return !centre->passRunning; });
            } else {
                centre->passRunning = true;
                run = true;
            }
        }
        if (run) {
            // Its nine chunks' terrain: the window the features write into (Features::decorateOnce).
            static_cast<void>(ensureSquare(window, ix, iz, 1));
            Features::Nine nine;
            for (int dz = -1; dz <= 1; ++dz) {
                for (int dx = -1; dx <= 1; ++dx) {
                    const Entry& e = *window[cell(ix + dx, iz + dz)];
                    std::lock_guard<std::mutex> lock(e.mutex);
                    nine.chunks[Features::Nine::index(dx, dz)] = e.terrain.get();
                    nine.extras[Features::Nine::index(dx, dz)] = &e.extras;
                }
            }
            const auto started = Clock::now();
            std::vector<Features::Write> writes;
            features.decorateOnce(nine, centre->pos.x, centre->pos.z, writes);
            const double ms = millisSince(started);
            {
                std::lock_guard<std::mutex> lock(centre->mutex);
                centre->writes = std::move(writes);
                centre->passRunning = false;
                centre->passDone = true;
                centre->cv.notify_all();
            }
            std::lock_guard<std::mutex> stats(statsMutex);
            ++passJobs;
            passMs += ms;
        }
        // Whether it ran here or had already run: the chunks around it may be finished now.
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) tryFinish(window, ix + dx, iz + dz, out);
        }
        return true;
    }

    // Finishes the chunk at (ix, iz) of the window when its own pass and the eight around it have run. Only the inner 3 x 3
    // of the window can be finished: a chunk's own nine chunks have to fit in the window the job holds (a chunk two out is
    // some other job's to finish, whose own window reaches further).
    void tryFinish(const std::array<EntryPtr, kCells>& window, int ix, int iz, std::vector<Finished>& out) {
        if (ix < -1 || ix > 1 || iz < -1 || iz > 1) return;
        const EntryPtr centre = window[cell(ix, iz)];
        {
            std::lock_guard<std::mutex> lock(centre->mutex);
            if (centre->finished || centre->finishing || !centre->terrain) return;
        }
        if (!allPassed(window, ix, iz)) return;
        {
            std::lock_guard<std::mutex> lock(centre->mutex);
            if (centre->finished || centre->finishing) return;  // (the pass that came in while we looked may have finished it)
            centre->finishing = true;
        }
        std::shared_ptr<Chunk> chunk = build(window, ix, iz);
        std::shared_ptr<Chunk> result;
        {
            std::lock_guard<std::mutex> lock(centre->mutex);
            centre->result = std::move(chunk);
            centre->finishing = false;
            centre->finished = true;
            result = centre->result;
        }
        out.push_back(Finished{centre->pos, std::move(result)});
        std::lock_guard<std::mutex> stats(statsMutex);
        ++finishedChunks;
    }
};

ProtoWindow::ProtoWindow(const Features& features, const worldgen::OverworldGenerator& generator) : impl_(std::make_unique<Impl>(features, generator)) {}
ProtoWindow::~ProtoWindow() = default;

std::vector<ProtoWindow::Finished> ProtoWindow::finish(ChunkPos pos, const std::function<bool()>& wanted) {
    Impl& self = *impl_;
    std::vector<Finished> out;
    const auto stop = [&wanted] { return wanted && !wanted(); };
    std::array<Impl::EntryPtr, kCells> window;
    for (int dz = -2; dz <= 2; ++dz) {
        for (int dx = -2; dx <= 2; ++dx) window[cell(dx, dz)] = self.entry(ChunkPos{pos.x + dx, pos.z + dz});
    }
    // 1. The chunk that was asked for: its terrain, the eight around it (its pass reads them), then its own features. This is
    //    the near chunk the player is waiting for, so it comes before everything below.
    self.ensureTerrain(window[cell(0, 0)], false);
    if (stop()) return out;
    if (!self.ensureSquare(window, 0, 0, 1, &wanted)) return out;
    self.runPass(window, 0, 0, out);
    if (!out.empty()) return out;
    // 2. The eight neighbours' passes: finishing `pos` waits for them, and each needs its own 3 x 3 of terrain, which reaches
    //    two chunks out. They finish the chunks around them on the way, which is the ring the player will walk into next.
    //    A pass another worker is running is skipped, and waited for once there is nothing else left to do here.
    if (!self.ensureSquare(window, 0, 0, 2, &wanted)) return out;
    for (const bool wait : {false, true}) {
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
                if (dx == 0 && dz == 0) continue;
                self.runPass(window, dx, dz, out, wait);  // (one that has run already costs next to nothing the second time)
                if (stop()) return out;
            }
        }
    }
    return out;
}

void ProtoWindow::evict(ChunkPos centre, int radius) {
    Impl& self = *impl_;
    std::lock_guard<std::mutex> lock(self.mapMutex);
    const int r2 = radius * radius;
    for (auto it = self.entries.begin(); it != self.entries.end();) {
        const int dx = it->first.x - centre.x, dz = it->first.z - centre.z;
        it = dx * dx + dz * dz > r2 ? self.entries.erase(it) : ++it;
    }
}

void ProtoWindow::clear() {
    Impl& self = *impl_;
    std::lock_guard<std::mutex> lock(self.mapMutex);
    self.entries.clear();
}

void ProtoWindow::forget(ChunkPos pos) {
    Impl& self = *impl_;
    Impl::EntryPtr e;
    {
        std::lock_guard<std::mutex> lock(self.mapMutex);
        const auto it = self.entries.find(pos);
        if (it == self.entries.end()) return;
        e = it->second;
    }
    std::lock_guard<std::mutex> lock(e->mutex);
    e->finished = false;
    e->result.reset();
}

ProtoWindow::Stats ProtoWindow::stats() const {
    const Impl& self = *impl_;
    Stats out;
    {
        std::lock_guard<std::mutex> lock(self.statsMutex);
        out.terrainJobs = self.terrainJobs;
        out.passJobs = self.passJobs;
        out.finished = self.finishedChunks;
        out.terrainMs = self.terrainMs;
        out.passMs = self.passMs;
    }
    {
        std::lock_guard<std::mutex> lock(self.mapMutex);
        out.chunks = self.entries.size();
    }
    return out;
}

}  // namespace falcon
