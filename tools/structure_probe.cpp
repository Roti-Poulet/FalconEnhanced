// Where a seed's strongholds are (worldgen/structure_rings.hpp), without starting the game: the chunks
// ConcentricRingsStructurePlacement puts them in, which is what a 26.3 server's `/locate structure stronghold` answers with.
// Used to check the port: run it for a seed and compare the list with the server's own answer.
//
//   falcon_structure_probe --seed 12345 --data <the folder holding data/>
#include "falcon/world/block_registry.hpp"
#include "falcon/worldgen/biome.hpp"
#include "falcon/worldgen/overworld_generator.hpp"
#include "falcon/worldgen/structure_rings.hpp"

#include <nlohmann/json.hpp>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

// The RingPlacement a structure set's file gives, and the biomes it prefers as a mark per biome id.
bool readStrongholdRings(const fs::path& dataRoot, const falcon::worldgen::BiomeRegistry& biomes, falcon::worldgen::RingPlacement& out,
                         std::vector<bool>& preferred) {
    std::ifstream in(dataRoot / "data" / "minecraft" / "worldgen" / "structure_set" / "strongholds.json", std::ios::binary);
    if (!in) return false;
    nlohmann::json doc = nlohmann::json::parse(in, nullptr, false, true);
    if (doc.is_discarded()) return false;
    const auto placement = doc.find("placement");
    if (placement == doc.end()) return false;
    out.count = placement->value("count", 128);
    out.distance = placement->value("distance", 32);
    out.spread = placement->value("spread", 3);
    preferred.assign(biomes.size(), false);
    if (const auto tag = placement->find("preferred_biomes"); tag != placement->end() && tag->is_string()) {
        std::string name = tag->get<std::string>();
        if (name.rfind("#minecraft:", 0) == 0) name = name.substr(11);
        else if (name.rfind("#", 0) == 0) name = name.substr(1);
        std::ifstream tagFile(dataRoot / "data" / "minecraft" / "tags" / "worldgen" / "biome" / (name + ".json"), std::ios::binary);
        if (tagFile) {
            nlohmann::json list = nlohmann::json::parse(tagFile, nullptr, false, true);
            if (!list.is_discarded()) {
                for (const auto& value : list.value("values", nlohmann::json::array())) {
                    const std::string id = value.is_string() ? value.get<std::string>() : std::string();
                    const auto found = biomes.find(id);
                    if (found != falcon::worldgen::kNoBiome) preferred[found] = true;
                }
            }
        }
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    std::int64_t seed = 12345;
    std::string data;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--seed" && i + 1 < argc) seed = std::strtoll(argv[++i], nullptr, 10);
        else if (a == "--data" && i + 1 < argc) data = argv[++i];
        else {
            std::fputs("usage: falcon_structure_probe --seed <n> --data <dir>\n", stderr);
            return 2;
        }
    }
    if (data.empty()) {
        std::fputs("pass --data <the folder holding data/>\n", stderr);
        return 2;
    }
    const fs::path dataRoot = data;
    std::string error;
    const auto registry = falcon::BlockRegistry::loadFromGameData(dataRoot, fs::temp_directory_path() / "falcon_structure_probe", error);
    if (!registry) {
        std::fprintf(stderr, "block registry: %s\n", error.c_str());
        return 1;
    }
    falcon::installBlockRegistry(registry);
    auto generator = falcon::worldgen::OverworldGenerator::create(dataRoot, *registry, seed, error, {});
    if (!generator) {
        std::fprintf(stderr, "generator: %s\n", error.c_str());
        return 1;
    }
    falcon::worldgen::RingPlacement placement;
    std::vector<bool> preferred;
    if (!readStrongholdRings(dataRoot, generator->biomes(), placement, preferred)) {
        std::fputs("the stronghold's ring placement was not read\n", stderr);
        return 1;
    }
    const auto positions = falcon::worldgen::generateRingPositions(*generator, placement, seed, preferred);
    std::printf("# seed %lld: %zu strongholds (%d to a ring, %d chunks apart, %d to a ring)\n", static_cast<long long>(seed), positions.size(), placement.count,
                placement.distance, placement.spread);
    for (const auto& position : positions) std::printf("%d %d\n", position[0], position[1]);
    return 0;
}
