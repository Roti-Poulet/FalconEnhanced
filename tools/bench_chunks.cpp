// How fast chunks are made, and a hash of what is made: for speeding up terrain generation without changing a single block.
//
//   falcon_bench_chunks [--size N] [--threads T (0 or left out: every logical processor)] [--seed S] [--light] [--no-caves] [--no-decorate] [--lod-bench] [--sample gen|light <file>]
//
// Makes the N x N chunks round the spawn of the seed the way the game's workers do (terrain, the caves and ores, the decoration), on T threads, then (with --light) the light of
// the ones that have all their neighbours. Prints the time per chunk and a hash of every block, biome and light value: the hash is the same for any T and must stay the same
// when something is only made faster. FALCON_PROFILE_WORLDGEN=1 adds where the time of the terrain went. It reads the game's data the way the tests do (locateAssets).
#include "falcon/assets/asset_locator.hpp"
#include "falcon/platform/sampling_profiler.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/decoration.hpp"
#include "falcon/world/proto_window.hpp"
#include "falcon/world/light.hpp"
#include "falcon/render/lod_renderer.hpp"
#include "falcon/worldgen/lod_surface.hpp"
#include "falcon/worldgen/noise_router.hpp"
#include "falcon/worldgen/overworld_generator.hpp"
#include "falcon/worldgen/underground.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using Clock = std::chrono::steady_clock;

namespace {

double millisSince(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

struct Hasher {
    std::uint64_t h = 0xcbf29ce484222325ull;
    void add(std::uint64_t v) {
        h ^= v;
        h *= 0x100000001b3ull;
    }
};

// One value that depends on the chunk's place and everything in it; the sum over the chunks does not depend on the order they were made in.
std::uint64_t hashChunk(int cx, int cz, const falcon::Chunk& chunk) {
    Hasher h;
    h.add(static_cast<std::uint64_t>(static_cast<std::uint32_t>(cx)) << 32 | static_cast<std::uint32_t>(cz));
    std::vector<falcon::Block> blocks(falcon::kSectionVolume);
    for (const falcon::SectionPtr& section : chunk.sections) {
        if (!section) {
            h.add(0xFFFFFFFFull);
            continue;
        }
        section->decode(blocks.data());
        for (const falcon::Block b : blocks) h.add(static_cast<std::uint64_t>(falcon::stateId(b)));
    }
    if (chunk.biomes) {
        for (const std::uint8_t id : chunk.biomes->ids) h.add(id);
    }
    return h.h;
}

std::uint64_t hashLight(int cx, int cz, const falcon::ChunkLight& light) {
    Hasher h;
    h.add(static_cast<std::uint64_t>(static_cast<std::uint32_t>(cx)) << 32 | static_cast<std::uint32_t>(cz));
    for (int s = 0; s < falcon::kSectionCount; ++s) {
        const auto i = static_cast<std::size_t>(s);
        h.add(light.skyFill[i]);
        h.add(light.blockFill[i]);
        for (const auto* arrays : {&light.sky, &light.block}) {
            const auto& a = (*arrays)[i];
            h.add(a ? 1u : 0u);
            if (a) {
                for (const std::uint8_t byte : a->data) h.add(byte);
            }
        }
    }
    return h.h;
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);  // (the lines show up as they are made, also into a file)
    int size = 12;
    unsigned threads = 0;  // (0: every logical processor - the pipeline is asynchronous, so this is what the game runs)
    std::int64_t seed = 12345;
    bool withLight = false, withCaves = true, withDecoration = true, lodBench = false, oldDecoration = false, diffLegacy = false;
    std::string samplePhase, sampleFile;  // --sample gen|light <file>
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--size" && i + 1 < argc) size = std::atoi(argv[++i]);
        else if (a == "--threads" && i + 1 < argc) threads = static_cast<unsigned>(std::atoi(argv[++i]));
        else if (a == "--seed" && i + 1 < argc) seed = std::strtoll(argv[++i], nullptr, 10);
        else if (a == "--light") withLight = true;
        else if (a == "--no-caves") withCaves = false;
        else if (a == "--no-decorate") withDecoration = false;
        else if (a == "--old-decoration") oldDecoration = true;  // (the one-chunk path, nine passes a chunk: for comparison)
        else if (a == "--diff-legacy") diffLegacy = true;        // (both models, block for block: what the new one changed)
        else if (a == "--lod-bench") lodBench = true;
        else if (a == "--sample" && i + 2 < argc) {
            samplePhase = argv[++i];
            sampleFile = argv[++i];
        }
        else {
            std::fputs("usage: falcon_bench_chunks [--size N] [--threads T] [--seed S] [--light] [--no-caves] [--no-decorate] [--old-decoration] [--lod-bench] [--sample gen|light <file>]\n", stderr);
            return 2;
        }
    }
    if (threads == 0) threads = std::max(2u, std::thread::hardware_concurrency());
    threads = std::max(1u, threads);
    if (!sampleFile.empty()) {
#ifdef _WIN32
        _putenv_s("FALCON_SAMPLE", sampleFile.c_str());
#else
        setenv("FALCON_SAMPLE", sampleFile.c_str(), 1);
#endif
    }

    const falcon::AssetSearchResult assets = falcon::locateAssets(std::nullopt);
    if (!assets.location) {
        std::fputs("the game's assets were not found (the tests look in the same places)\n", stderr);
        return 1;
    }
    const std::filesystem::path root = assets.location->root.parent_path();
    std::string error;
    const auto registry = falcon::BlockRegistry::loadFromGameData(root, std::filesystem::temp_directory_path() / "falcon_bench_chunks", error);
    if (!registry) {
        std::fprintf(stderr, "block registry: %s\n", error.c_str());
        return 1;
    }
    auto generator = falcon::worldgen::OverworldGenerator::create(root, *registry, seed, error);
    if (!generator) {
        std::fprintf(stderr, "generator: %s\n", error.c_str());
        return 1;
    }
    const falcon::worldgen::Underground underground(*registry, seed);
    if (withCaves) {
        const falcon::worldgen::OverworldGenerator* self = generator.get();
        generator->setChunkStage([&underground, self](std::vector<falcon::Block>& blocks, int cx, int cz, falcon::worldgen::Aquifer& aquifer) { underground.apply(blocks, cx, cz, *self, aquifer); });
    }
    const falcon::Decorator decorator(*generator, *registry, seed, root);  // (the buildings too: the client's decoration, not only the plants)

    if (lodBench) {
        // What the LODs are drawn from (worldgen/lod_surface.hpp): how long a column takes to predict, and how close the prediction is to the chunks the game makes.
        const auto where = generator->findSpawn();
        const int cx0 = static_cast<int>(std::floor(where.x)) >> 4, cz0 = static_cast<int>(std::floor(where.z)) >> 4;
        const std::shared_ptr<const falcon::worldgen::OverworldGenerator> shared(std::move(generator));
        const falcon::worldgen::LodSurface lod(shared);
        using falcon::worldgen::LodPredictor;
        const int columns = 20000;
        const auto t1 = Clock::now();
        long exact = 0;
        for (int i = 0; i < columns / 10; ++i) exact += shared->surfaceHeightAt(static_cast<int>(where.x) + (i % 200) * 16, static_cast<int>(where.z) + (i / 200) * 16);
        std::printf("full scan (the old density scan): %.1f microseconds a column (checksum %ld)\n", millisSince(t1) * 1000.0 / (columns / 10), exact);
        const auto tb = Clock::now();
        long biomes = 0;
        for (int i = 0; i < columns; ++i) biomes += shared->biomeAt(static_cast<int>(where.x) + (i % 200) * 16, 70, static_cast<int>(where.z) + (i / 200) * 16);
        std::printf("biome alone      : %.1f microseconds a column (checksum %ld)\n", millisSince(tb) * 1000.0 / columns, biomes);
        for (const LodPredictor how : {LodPredictor::Preliminary, LodPredictor::Density}) {
            const auto t0 = Clock::now();
            long sum = 0;
            for (int i = 0; i < columns; ++i) sum += lod.column(static_cast<int>(where.x) + (i % 200) * 16, static_cast<int>(where.z) + (i / 200) * 16, how).height;
            std::printf("%s: %.1f microseconds a column (checksum %ld)\n", how == LodPredictor::Preliminary ? "preliminary surface" : "density scan      ", millisSince(t0) * 1000.0 / columns, sum);
        }

        // Against real chunks: the top of the terrain each predictor says, and the top block the generator made (trees and the caves stage left out).
        const int radius = 6;
        for (const LodPredictor how : {LodPredictor::Preliminary, LodPredictor::Density}) {
            long total = 0, within1 = 0, within4 = 0, within12 = 0;
            double absolute = 0.0;
            for (int cz = cz0 - radius; cz <= cz0 + radius; ++cz) {
                for (int cx = cx0 - radius; cx <= cx0 + radius; ++cx) {
                    falcon::worldgen::ChunkExtras extras;
                    (void)shared->generate(cx, cz, extras);
                    for (int i = 0; i < 256; ++i) {
                        const int real = extras.heightmaps.worldSurface[static_cast<std::size_t>(i)] - 1;  // the top block (the sea's surface over water)
                        const int guess = lod.column(cx * 16 + (i & 15), cz * 16 + (i >> 4), how).height;
                        const int off = std::abs(guess - real);
                        ++total;
                        absolute += off;
                        within1 += off <= 1;
                        within4 += off <= 4;
                        within12 += off <= 12;
                    }
                }
            }
            std::printf("%s against %ld real columns: mean error %.2f blocks; within 1 block %.0f%%, within 4 %.0f%%, within 12 %.0f%%\n",
                        how == LodPredictor::Preliminary ? "preliminary surface" : "density scan      ", total, absolute / static_cast<double>(total),
                        100.0 * static_cast<double>(within1) / static_cast<double>(total), 100.0 * static_cast<double>(within4) / static_cast<double>(total),
                        100.0 * static_cast<double>(within12) / static_cast<double>(total));
        }

        // The grids a tile is made of, each way of getting the heights, against the same real columns: a square of 13 x 13 chunks, sampled every 8 and every 16 blocks.
        const int span = (2 * radius + 1) * 16;
        std::vector<int> realTop(static_cast<std::size_t>(span) * static_cast<std::size_t>(span), 0);
        for (int cz = cz0 - radius; cz <= cz0 + radius; ++cz) {
            for (int cx = cx0 - radius; cx <= cx0 + radius; ++cx) {
                falcon::worldgen::ChunkExtras extras;
                (void)shared->generate(cx, cz, extras);
                for (int i = 0; i < 256; ++i) {
                    realTop[static_cast<std::size_t>(((cz - (cz0 - radius)) * 16 + (i >> 4)) * span + (cx - (cx0 - radius)) * 16 + (i & 15))] =
                        extras.heightmaps.worldSurface[static_cast<std::size_t>(i)] - 1;
                }
            }
        }
        for (const int cell : {8, 2, 1}) {
            const int cells = (span - cell / 2) / cell - 1;  // the whole square
            for (const falcon::worldgen::LodMode mode : {falcon::worldgen::LodMode::Preliminary, falcon::worldgen::LodMode::Approximate, falcon::worldgen::LodMode::Residual,
                                                          falcon::worldgen::LodMode::Direct, falcon::worldgen::LodMode::Chunk}) {
                const auto t = Clock::now();
                const falcon::worldgen::LodGrid grid = lod.grid((cx0 - radius) * 16, (cz0 - radius) * 16, cell, cells, mode);
                const double ms = millisSince(t);
                double absolute = 0.0;
                long within4 = 0, total = 0, land = 0, landLost = 0;
                for (int j = 0; j < cells; ++j) {
                    for (int i = 0; i < cells; ++i) {
                        const int real = realTop[static_cast<std::size_t>((j * cell + cell / 2) * span + i * cell + cell / 2)];
                        const int off = std::abs(grid.at(i, j).height - real);
                        absolute += off;
                        within4 += off <= 4;
                        ++total;
                        if (real >= 63) {  // dry land: does the LOD keep it out of the sea?
                            ++land;
                            landLost += grid.at(i, j).water;
                        }
                    }
                }
                std::printf("grid, cell %2d, %-11s: %7.1f ms for %ld columns (%.1f microseconds each), mean error %.2f blocks, within 4 blocks %.0f%%, land drowned %.1f%% of %ld\n", cell,
                            mode == falcon::worldgen::LodMode::Preliminary ? "preliminary" : mode == falcon::worldgen::LodMode::Approximate ? "approximate" :
                            mode == falcon::worldgen::LodMode::Residual ? "residual" : mode == falcon::worldgen::LodMode::Direct ? "direct" : "chunk", ms,
                            static_cast<long>(grid.columns.size()), ms * 1000.0 / static_cast<double>(grid.columns.size()), absolute / static_cast<double>(total),
                            100.0 * static_cast<double>(within4) / static_cast<double>(total), 100.0 * static_cast<double>(landLost) / static_cast<double>(std::max(1L, land)), land);
            }
        }

        // Whole LOD tiles, the way the renderer makes them: a 32 x 32-cell grid (plus its ring) and
        // the mesh built from it. Each zone uses the source the renderer gives it: the near circle the
        // exact Direct heights, the middle the sparse Residual ones, the far end the Preliminary
        // surface. 512, 1024, 2048 and 4096 tiles, on the requested number of threads.
        struct LodTileBench {
            const char* name;
            int cell;
            falcon::worldgen::LodMode mode;
        };
        const LodTileBench kinds[] = {
            {"near   cell  1 direct     ", 1, falcon::worldgen::LodMode::Direct},
            {"middle cell  8 residual   ", 8, falcon::worldgen::LodMode::Residual},
            {"far    cell 32 residual   ", 32, falcon::worldgen::LodMode::Residual},
        };
        const int counts[] = {512, 1024, 2048, 4096};
        const unsigned lodThreads = std::max(1u, threads);
        const falcon::LodTextures layers{};  // (the mesher only needs the layer ids; this bench never draws)
        std::printf("LOD tiles (seedgen + mesh, 32 x 32 cells) on %u thread%s:\n", lodThreads, lodThreads == 1 ? "" : "s");
        for (const LodTileBench& kind : kinds) {
            for (const int count : counts) {
                const int side = static_cast<int>(std::ceil(std::sqrt(static_cast<double>(count))));
                const int tileBlocks = falcon::LodRenderer::kCells * kind.cell;
                const int baseX = static_cast<int>(std::floor(where.x / tileBlocks)) * tileBlocks - (side / 2) * tileBlocks;
                const int baseZ = static_cast<int>(std::floor(where.z / tileBlocks)) * tileBlocks - (side / 2) * tileBlocks;
                std::atomic<int> next{0};
                std::atomic<long long> checksum{0};
                const auto started = Clock::now();
                std::vector<std::thread> workers;
                workers.reserve(lodThreads);
                for (unsigned t = 0; t < lodThreads; ++t) {
                    workers.emplace_back([&] {
                        for (;;) {
                            const int index = next.fetch_add(1);
                            if (index >= count) return;
                            const int tx = index % side, tz = index / side;
                            const falcon::worldgen::LodGrid grid =
                                lod.grid(baseX + tx * tileBlocks, baseZ + tz * tileBlocks, kind.cell, falcon::LodRenderer::kCells, kind.mode);
                            float low = 0.0f, high = 0.0f;
                            const auto vertices = falcon::LodRenderer::buildColumns(grid, kind.cell, layers, low, high);
                            checksum.fetch_add(static_cast<long long>(vertices.size()) + static_cast<long long>(grid.columns.size()) +
                                               static_cast<long long>(low + high));
                        }
                    });
                }
                for (std::thread& worker : workers) worker.join();
                const double ms = millisSince(started);
                std::printf("%s, %4d tiles: %8.1f ms (%6.0f us a tile, %7ld columns, checksum %lld)\n", kind.name, count, ms,
                            ms * 1000.0 / static_cast<double>(count), static_cast<long>(static_cast<long long>(count) * 35 * 35), checksum.load());
            }
        }
        return 0;
    }

    const auto spawn = generator->findSpawn();
    const int baseX = (static_cast<int>(std::floor(spawn.x)) >> 4) - size / 2, baseZ = (static_cast<int>(std::floor(spawn.z)) >> 4) - size / 2;
    const int count = size * size;
    std::vector<std::shared_ptr<falcon::Chunk>> chunks(static_cast<std::size_t>(count));
    std::vector<std::uint64_t> hashes(static_cast<std::size_t>(count));

    // Warm-up on one chunk elsewhere: first-use costs (tables, thread-local buffers) are not what is measured.
    {
        falcon::worldgen::ChunkExtras extras;
        (void)generator->generate(baseX + 1000, baseZ + 1000, extras);
    }

    std::atomic<int> next{0};
    // The game's own decoration model (world/proto_window.hpp): a chunk's features run once, into the eight chunks around
    // it, and a chunk is finished when the nine around it have run. A worker's job can therefore finish chunks other than
    // the one it asked for, which is why the chunks are collected by position rather than by job.
    const falcon::Features* features = decorator.features();
    const bool pipeline = withDecoration && !oldDecoration && features != nullptr;
    std::unique_ptr<falcon::ProtoWindow> window;
    if (pipeline) window = std::make_unique<falcon::ProtoWindow>(*features, *generator);
    if (diffLegacy) {
        // What the model changed, block for block: the two models' chunks side by side for every chunk of the square, and the
        // differing blocks counted by how far they are from the chunk's own border (a spill from a neighbour lands at the
        // edge; a tree's crown reaches six blocks in). Anything further in would be a change of content, not of borders.
        std::array<long long, 9> byDistance{};
        long long differing = 0, compared = 0, changedChunks = 0;
        std::string blockNames;  // (the commonest changes, by the new model's block name)
        std::map<std::pair<std::string, std::string>, long long> kinds;
        for (int cz = baseZ; cz < baseZ + size; ++cz) {
            for (int cx = baseX; cx < baseX + size; ++cx) {
                falcon::worldgen::ChunkExtras extras;
                std::shared_ptr<falcon::Chunk> cave = generator->generate(cx, cz, extras);
                falcon::Chunk old = *cave;
                if (features != nullptr) decorator.decorate(old, cx, cz, extras);
                decorator.build(old, cx, cz);
                std::shared_ptr<falcon::Chunk> fresh;
                for (const falcon::ProtoWindow::Finished& f : window->finish({cx, cz})) {
                    if (f.pos.x == cx && f.pos.z == cz) fresh = f.chunk;
                }
                if (!fresh) {
                    std::fprintf(stderr, "chunk %d,%d was never finished\n", cx, cz);
                    continue;
                }
                decorator.build(*fresh, cx, cz);
                ++compared;
                long long here = 0;
                for (int y = falcon::kMinY; y < falcon::kMaxY; ++y) {
                    for (int z = 0; z < 16; ++z) {
                        for (int x = 0; x < 16; ++x) {
                            const falcon::Block a = old.at(x, y, z), b = fresh->at(x, y, z);
                            if (a == b) continue;
                            ++here;
                            const int edge = std::min(std::min(x, 15 - x), std::min(z, 15 - z));
                            ++byDistance[static_cast<std::size_t>(std::min(edge, 8))];
                            ++kinds[{registry->type(a).name, registry->type(b).name}];
                        }
                    }
                }
                differing += here;
                if (here > 0) ++changedChunks;
            }
        }
        std::printf("%lld chunks compared with the one-chunk model: %lld differ, %lld blocks differ (%.3f%% of the blocks)\n", compared, changedChunks, differing,
                    100.0 * static_cast<double>(differing) / static_cast<double>(std::max(1LL, compared * 16 * 16 * falcon::kWorldHeight)));
        std::printf("  differing blocks by distance from the chunk's edge: ");
        for (std::size_t d = 0; d < byDistance.size(); ++d) std::printf("%s%zu:%lld", d == 0 ? "" : " ", d, byDistance[d]);
        std::printf("\n");
        std::vector<std::pair<long long, std::pair<std::string, std::string>>> top;
        top.reserve(kinds.size());
        for (const auto& entry : kinds) top.emplace_back(entry.second, entry.first);
        std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        for (std::size_t i = 0; i < top.size() && i < 12; ++i) std::printf("  %8lld  %s -> %s\n", top[i].first, top[i].second.first.c_str(), top[i].second.second.c_str());
        return 0;
    }
    std::mutex collectMutex;
    const auto indexOf = [&](int cx, int cz) { return (cz - baseZ) * size + (cx - baseX); };
    if (samplePhase == "gen") falcon::profiler::start();
    const auto started = Clock::now();
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < threads; ++t) {
        pool.emplace_back([&] {
            if (samplePhase == "gen") falcon::profiler::registerThread("gen");
            for (int i = next++; i < count; i = next++) {
                const int cx = baseX + i % size, cz = baseZ + i / size;
                if (pipeline) {
                    std::vector<falcon::ProtoWindow::Finished> finished = window->finish({cx, cz});
                    std::lock_guard<std::mutex> lock(collectMutex);
                    for (falcon::ProtoWindow::Finished& f : finished) {
                        const int at = indexOf(f.pos.x, f.pos.z);
                        if (at < 0 || at >= count) continue;  // (a ring chunk beyond the measured square: nothing to hash there)
                        decorator.build(*f.chunk, f.pos.x, f.pos.z);  // the buildings, last, on the chunk they belong to
                        chunks[static_cast<std::size_t>(at)] = std::move(f.chunk);
                    }
                    continue;
                }
                falcon::worldgen::ChunkExtras extras;
                std::shared_ptr<falcon::Chunk> chunk = generator->generate(cx, cz, extras);
                if (withDecoration) decorator.decorate(*chunk, cx, cz, extras);
                auto grid = std::make_shared<falcon::BiomeGrid>();
                std::copy(extras.biomes.ids.begin(), extras.biomes.ids.end(), grid->ids.begin());
                chunk->biomes = std::move(grid);
                chunks[static_cast<std::size_t>(i)] = std::move(chunk);
            }
        });
    }
    for (std::thread& t : pool) t.join();
    const double wall = millisSince(started);
    if (samplePhase == "gen") falcon::profiler::finish();
    // A chunk no job finished (the ring's last ones, if a neighbour's pass did not come) is finished here, so that the hash
    // always covers the whole square; it is not part of the measured time.
    int late = 0;
    if (pipeline) {
        for (int i = 0; i < count; ++i) {
            if (chunks[static_cast<std::size_t>(i)]) continue;
            const int cx = baseX + i % size, cz = baseZ + i / size;
            for (falcon::ProtoWindow::Finished& f : window->finish({cx, cz})) {
                const int at = indexOf(f.pos.x, f.pos.z);
                if (at < 0 || at >= count || chunks[static_cast<std::size_t>(at)]) continue;
                ++late;
                decorator.build(*f.chunk, f.pos.x, f.pos.z);
                chunks[static_cast<std::size_t>(at)] = std::move(f.chunk);
            }
        }
        if (late > 0) std::printf("(%d chunks finished after the timed part)\n", late);
    }
    std::uint64_t total = 0;
    for (int i = 0; i < count; ++i) {
        if (!chunks[static_cast<std::size_t>(i)]) {
            std::fprintf(stderr, "chunk %d,%d was never finished\n", baseX + i % size, baseZ + i / size);
            continue;
        }
        total += hashChunk(baseX + i % size, baseZ + i / size, *chunks[static_cast<std::size_t>(i)]);
    }
    std::printf("%d chunks on %u thread%s: %.2f ms of wall time per chunk (%.1f chunks/s), %.2f ms of thread time per chunk; blocks hash %016llx\n", count, threads, threads == 1 ? "" : "s",
                wall / count, count * 1000.0 / wall, wall * threads / count, static_cast<unsigned long long>(total));
    if (window) {
        const falcon::ProtoWindow::Stats stats = window->stats();
        std::printf("decoration: %ld terrain chunks and %ld passes for %ld finished chunks (%zu still in the window): %.2f ms of terrain and %.2f ms of a pass a chunk\n",
                    stats.terrainJobs, stats.passJobs, stats.finished, stats.chunks, stats.terrainMs / static_cast<double>(std::max(1L, stats.terrainJobs)),
                    stats.passMs / static_cast<double>(std::max(1L, stats.passJobs)));
    }

    if (withLight) {
        falcon::Level level;
        for (int i = 0; i < count; ++i) level.putChunk({baseX + i % size, baseZ + i / size}, chunks[static_cast<std::size_t>(i)]);
        std::vector<std::uint64_t> lightHashes(static_cast<std::size_t>(count), 0);
        std::atomic<int> nextLight{0};
        if (samplePhase == "light") falcon::profiler::start();
        const auto lightStart = Clock::now();
        std::vector<std::thread> lightPool;
        for (unsigned t = 0; t < threads; ++t) {
            lightPool.emplace_back([&] {
                if (samplePhase == "light") falcon::profiler::registerThread("light");
                for (int i = nextLight++; i < count; i = nextLight++) {
                    const int x = i % size, z = i / size;
                    if (x == 0 || z == 0 || x == size - 1 || z == size - 1) continue;  // needs all eight neighbours
                    const auto light = falcon::computeChunkLight(falcon::snapshotLightInput(level, baseX + x, baseZ + z));
                    lightHashes[static_cast<std::size_t>(i)] = hashLight(baseX + x, baseZ + z, *light);
                }
            });
        }
        for (std::thread& t : lightPool) t.join();
        const double lightWall = millisSince(lightStart);
        if (samplePhase == "light") falcon::profiler::finish();
        const int lit = (size - 2) * (size - 2);
        std::uint64_t lightTotal = 0;
        for (const std::uint64_t h : lightHashes) lightTotal += h;
        std::printf("light of %d chunks: %.2f ms of wall time per chunk, %.2f ms of thread time per chunk; light hash %016llx\n", lit, lightWall / lit, lightWall * threads / lit,
                    static_cast<unsigned long long>(lightTotal));
    }
    return 0;
}
