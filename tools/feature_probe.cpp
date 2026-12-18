// What a chunk decorates (world/features.hpp): the game's placed features, step by step. A tool to compare Falcon with the
// game's own decoration without starting the game: the same chunk here and in a world the game made (--compare-vanilla)
// is a diff, not an argument.
//
//   falcon_feature_probe [--dim overworld|nether|end] [--seed S] [--chunk X Z] [--steps] [--logs] [--above Y] [--map N] [--find NAME] [--ores]
//
//   --dim     which dimension's generator and biome features to probe (the Nether's and the End's are the game's own
//             placed features too now: --dim nether --find glowstone, --dim end --find chorus)
//   --steps   what every GenerationStep.Decoration step tried and placed (and the features this port does not draw yet)
//   --logs    every log column of the chunk: the trunk's place and its height (a tree that moved shows here first)
//   --above Y blocks at or above Y, counted by name (what the chunk grows; Y defaults to the chunk's own surface)
//   --map N   a top-down map of N x N chunks round this one, one character per block, the plants drawn over the ground
//   --find N  every block whose name contains N that the decoration wrote, with its position (an ore, a glow lichen, ...);
//             give it more than once (or comma-separated) to look for several at a time: --find dripstone --find sculk --find moss
//   --ores    the same for every block ending in "_ore": where this seed's veins are, which is what an ore pass has to match
#include "falcon/assets/asset_locator.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/features.hpp"
#include "falcon/worldgen/nether_carver.hpp"
#include "falcon/worldgen/overworld_generator.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

namespace fs = std::filesystem;

int main(int argc, char** argv) {
    std::int64_t seed = 12345;
    int cx = 0, cz = 0;
    std::string dim = "overworld";
    bool steps = false, logs = false, map = false;
    int mapSize = 0;
    int aboveY = 1 << 30;
    std::vector<std::string> findNames;
    bool ores = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--seed" && i + 1 < argc) seed = std::strtoll(argv[++i], nullptr, 10);
        else if (a == "--dim" && i + 1 < argc) dim = argv[++i];
        else if (a == "--chunk" && i + 2 < argc) {
            cx = std::atoi(argv[++i]);
            cz = std::atoi(argv[++i]);
        } else if (a == "--steps") steps = true;
        else if (a == "--logs") logs = true;
        else if (a == "--above" && i + 1 < argc) aboveY = std::atoi(argv[++i]);
        else if (a == "--find" && i + 1 < argc) {
            // --find can be given more than once (and each one may be a comma-separated list): one run proves several
            // features' blocks at once -- --find dripstone --find sculk --find moss.
            std::string list = argv[++i];
            std::size_t start = 0;
            while (start <= list.size()) {
                const std::size_t comma = list.find(',', start);
                const std::string name = list.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
                if (!name.empty()) findNames.push_back(name);
                if (comma == std::string::npos) break;
                start = comma + 1;
            }
        }
        else if (a == "--ores") ores = true;
        else if (a == "--map" && i + 1 < argc) {
            map = true;
            mapSize = std::atoi(argv[++i]);
        } else {
            std::fputs("usage: falcon_feature_probe [--dim overworld|nether|end] [--seed S] [--chunk X Z] [--steps] [--logs] [--above Y] [--map N] [--find NAME]... [--ores]\n", stderr);
            return 2;
        }
    }
    const auto matchesFind = [&findNames](const std::string& name) {
        for (const std::string& find : findNames) {
            if (name.find(find) != std::string::npos) return true;
        }
        return false;
    };
    const falcon::AssetSearchResult assets = falcon::locateAssets(std::nullopt);
    if (!assets.location) {
        std::fputs("the game's assets were not found (--assets or FALCON_ASSETS_DIR)\n", stderr);
        return 1;
    }
    const fs::path root = assets.location->root.parent_path();
    std::string error;
    const auto registry = falcon::BlockRegistry::loadFromGameData(root, std::filesystem::temp_directory_path() / "falcon_feature_probe", error);
    if (!registry) {
        std::fprintf(stderr, "block registry: %s\n", error.c_str());
        return 1;
    }
    falcon::installBlockRegistry(registry);
    falcon::worldgen::GeneratorOptions options;
    if (dim == "nether") {
        options.noiseSettings = "minecraft:nether";
        options.biomePreset = "minecraft:nether";
    } else if (dim == "end") {
        options.noiseSettings = "minecraft:end";
        options.biomePreset = "minecraft:the_end";
    } else if (dim != "overworld") {
        std::fprintf(stderr, "unknown dimension '%s' (overworld, nether or end)\n", dim.c_str());
        return 2;
    }
    auto generator = falcon::worldgen::OverworldGenerator::create(root, *registry, seed, error, options);
    if (!generator) {
        std::fprintf(stderr, "generator: %s\n", error.c_str());
        return 1;
    }
    if (dim == "nether") {  // (the Nether's caves, as the game session adds them before the decoration)
        auto carver = std::make_shared<const falcon::worldgen::NetherCarver>(*registry, seed);
        generator->setChunkStage([carver](std::vector<falcon::Block>& blocks, int x, int z, falcon::worldgen::Aquifer&) { carver->apply(blocks, x, z); });
    }
    // The game's placed-feature table of this dimension (its biome source lists only its own biomes, which is what
    // FeatureSorter numbers the seeds by).
    const std::shared_ptr<const falcon::Features> features = falcon::Features::load(*generator, *registry, root, error);
    if (features == nullptr) {
        std::fprintf(stderr, "the game's feature data was not read (%s)\n", error.c_str());
        return 1;
    }
    std::printf("feature probe: %s, seed %lld, placed features read %zu, not drawn yet %zu\n", dim.c_str(), static_cast<long long>(seed),
                features->placedFeatureNames().size(), features->unsupportedFeatureNames().size());

    const int chunks = map ? std::max(1, mapSize) : 1;
    std::map<std::string, long> above;       // block name -> count, over every chunk probed
    std::vector<std::string> treeLines;
    for (int dz = 0; dz < chunks; ++dz) {
        for (int dx = 0; dx < chunks; ++dx) {
            const int chunkX = cx + dx - chunks / 2, chunkZ = cz + dz - chunks / 2;
            falcon::worldgen::ChunkExtras extras;
            auto chunk = generator->generate(chunkX, chunkZ, extras);
            const auto plain = std::make_shared<falcon::Chunk>(*chunk);  // (the terrain, to see what the decoration added)
            std::vector<falcon::Features::StepReport> report;
            features->decorate(*chunk, chunkX, chunkZ, extras, &report);
            if (steps) {
                std::printf("chunk %d,%d\n", chunkX, chunkZ);
                for (const auto& step : report) std::printf("  step %2d: tried %3d, placed %3d\n", step.step, step.tried, step.placed);
            }
            const int from = aboveY == (1 << 30) ? falcon::kMinY : aboveY;
            for (int z = 0; z < 16; ++z) {
                for (int x = 0; x < 16; ++x) {
                    for (int y = from; y < falcon::kMaxY; ++y) {
                        const falcon::Block block = chunk->at(x, y, z);
                        if (registry->isAir(block)) continue;
                        const std::string& name = registry->type(block).name;
                        if (plain->at(x, y, z) == block) continue;  // (only what the decoration wrote)
                        ++above[name];
                        const bool oreBlock = name.size() > 4 && name.compare(name.size() - 4, 4, "_ore") == 0;
                        if (matchesFind(name) || (ores && oreBlock)) {
                            std::printf("  %-26s at %d,%d,%d\n", name.c_str(), chunkX * 16 + x, y, chunkZ * 16 + z);
                        }
                        if (logs && name.size() > 4 && name.compare(name.size() - 4, 4, "_log") == 0) {
                            char line[160];
                            std::snprintf(line, sizeof(line), "  %s at %d,%d,%d (chunk %d,%d)", name.c_str(), chunkX * 16 + x, y, chunkZ * 16 + z, chunkX, chunkZ);
                            if (y == from || plain->at(x, y - 1, z) != block) treeLines.push_back(line);  // (the bottom of a trunk)
                        }
                    }
                }
            }
            if (map) {
                for (int z = 0; z < 16; ++z) {
                    std::string row;
                    for (int x = 0; x < 16; ++x) {
                        int top = falcon::kMinY - 1;
                        for (int y = falcon::kMaxY - 1; y >= falcon::kMinY; --y) {
                            if (!registry->isAir(chunk->at(x, y, z))) {
                                top = y;
                                break;
                            }
                        }
                        const std::string& name = registry->type(chunk->at(x, top, z)).name;
                        char c = '#';
                        if (name.find("_log") != std::string::npos) c = 'T';
                        else if (name.find("_leaves") != std::string::npos) c = '*';
                        else if (name.find("grass") != std::string::npos) c = '"';
                        else if (name.find("water") != std::string::npos) c = '~';
                        else if (name.find("sand") != std::string::npos) c = '.';
                        row += c;
                    }
                    std::printf("%s\n", row.c_str());
                }
            }
        }
    }
    if (steps || map) {
        std::printf("what the decoration wrote (blocks by name):\n");
        std::vector<std::pair<long, std::string>> rows;
        for (const auto& [name, count] : above) rows.emplace_back(-count, name);
        std::sort(rows.begin(), rows.end());
        for (const auto& [count, name] : rows) std::printf("  %-28s %6ld\n", name.c_str(), -count);
    }
    if (logs) {
        std::printf("trunks (%zu):\n", treeLines.size());
        for (const std::string& line : treeLines) std::printf("%s\n", line.c_str());
    }
    if (!features->unsupportedFeatureNames().empty()) {
        std::printf("placed features this port does not draw yet:\n");
        for (const std::string& name : features->unsupportedFeatureNames()) std::printf("  %s\n", name.c_str());
    }
    return 0;
}
