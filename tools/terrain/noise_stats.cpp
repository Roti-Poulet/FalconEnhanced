// The statistics of one of the game's noises as Falcon evaluates it (a development tool, not part of the game).
//
// A NormalNoise is normalised so that its values have mean 0 and a deviation of sumAbs / 3, and every threshold in the
// game's data was calibrated against that. A noise here with a mean that is not 0, or a deviation off by a factor, makes
// every threshold read a different function than the game's: the cheese caves that do not open, the aquifers that flood
// caves the game leaves dry and the Nether's basalt that comes out as netherrack are all "a noise crossing a fixed number
// the game chose", so this is the first thing to measure about them.
//
//   falcon_noise_stats --data <folder with data/> --seed 12345 --noise cave_cheese,continentalness [--samples 200000]
//
// It samples on the grid the noise is actually read at (x and z in blocks, y in the overworld's range), prints the mean,
// the deviation, the share inside +-0.5 and the extremes, and (with --histogram) a 21-bin histogram so a bias is visible.
#include "falcon/assets/asset_locator.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/worldgen/noise.hpp"
#include "falcon/worldgen/noise_router.hpp"
#include "falcon/worldgen/overworld_generator.hpp"
#include "falcon/worldgen/random_state.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace {

// A small deterministic generator for the sample points: the same run prints the same numbers.
struct Sampler {
    std::uint64_t s = 88172645463325252ull;
    std::uint32_t next() {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return static_cast<std::uint32_t>(s >> 32);
    }
    int in(int lo, int hi) { return lo + static_cast<int>(next() % static_cast<std::uint32_t>(hi - lo + 1)); }
};

}  // namespace

int main(int argc, char** argv) {
    std::filesystem::path dataDir;
    std::int64_t seed = 12345;
    std::string noises = "continentalness";
    long samples = 200000;
    bool histogram = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--data" && i + 1 < argc) dataDir = argv[++i];
        else if (a == "--seed" && i + 1 < argc) seed = std::strtoll(argv[++i], nullptr, 10);
        else if (a == "--noise" && i + 1 < argc) noises = argv[++i];
        else if (a == "--samples" && i + 1 < argc) samples = std::strtol(argv[++i], nullptr, 10);
        else if (a == "--histogram") histogram = true;
        else {
            std::fprintf(stderr, "usage: falcon_noise_stats --data <folder> [--seed n] [--noise a,b] [--samples n] [--histogram]\n");
            return 2;
        }
    }
    if (dataDir.empty()) {
        std::fputs("--data <the folder holding data/> is required\n", stderr);
        return 2;
    }
    std::string error;
    const auto registry = falcon::BlockRegistry::loadFromGameData(dataDir, dataDir / "cache", error);
    if (!registry) {
        std::fprintf(stderr, "block registry: %s\n", error.c_str());
        return 2;
    }
    falcon::worldgen::GeneratorOptions options;
    const auto generator = falcon::worldgen::OverworldGenerator::create(dataDir, *registry, seed, error, options);
    if (!generator) {
        std::fprintf(stderr, "generator: %s\n", error.c_str());
        return 2;
    }
    const auto state = generator->router().randomState();
    if (!state) {
        std::fputs("no random state: the noise registry was not loaded\n", stderr);
        return 2;
    }
    const int minY = generator->router().settings().minY, height = generator->router().settings().height;

    std::string list = noises;
    for (std::size_t at = 0; at <= list.size();) {
        const std::size_t comma = list.find(',', at);
        const std::string id = list.substr(at, comma == std::string::npos ? std::string::npos : comma - at);
        at = comma == std::string::npos ? list.size() + 1 : comma + 1;
        if (id.empty()) continue;
        const falcon::worldgen::NormalNoise* noise = state->noise(id, error);
        if (noise == nullptr) {
            std::printf("%-32s %s\n", id.c_str(), error.c_str());
            continue;
        }
        Sampler sampler;
        std::vector<double> values;
        values.reserve(static_cast<std::size_t>(samples));
        double sum = 0.0;
        for (long n = 0; n < samples; ++n) {
            const int x = sampler.in(-4096, 4096), z = sampler.in(-4096, 4096), y = sampler.in(minY, minY + height - 1);
            const double v = static_cast<double>(noise->get(static_cast<double>(x), static_cast<double>(y), static_cast<double>(z)));
            values.push_back(v);
            sum += v;
        }
        const double mean = sum / static_cast<double>(samples);
        double sq = 0.0, lo = values.front(), hi = values.front();
        long inside = 0;
        for (const double v : values) {
            sq += (v - mean) * (v - mean);
            lo = std::min(lo, v);
            hi = std::max(hi, v);
            if (v > -0.5 && v < 0.5) ++inside;
        }
        const double dev = std::sqrt(sq / static_cast<double>(samples));
        std::printf("%-32s n %6ld  mean %+9.5f  dev %8.5f  min %+8.4f  max %+8.4f  |v|<0.5 %5.1f %%\n", id.c_str(), samples, mean, dev, lo, hi,
                    100.0 * static_cast<double>(inside) / static_cast<double>(samples));
        if (histogram) {
            constexpr int kBins = 21;
            std::vector<long> bins(kBins, 0);
            for (const double v : values) {
                const int b = static_cast<int>(std::floor((std::clamp(v, -1.0, 1.0) + 1.0) / 2.0 * (kBins - 1) + 0.5));
                bins[static_cast<std::size_t>(std::clamp(b, 0, kBins - 1))]++;
            }
            long most = 1;
            for (const long c : bins) most = std::max(most, c);
            for (int b = 0; b < kBins; ++b) {
                char bar[64] = {};
                const int len = static_cast<int>(40.0 * static_cast<double>(bins[static_cast<std::size_t>(b)]) / static_cast<double>(most));
                for (int k = 0; k < len && k < 60; ++k) bar[k] = '#';
                std::printf("   %+5.2f %s\n", -1.0 + 2.0 * static_cast<double>(b) / static_cast<double>(kBins - 1), bar);
            }
        }
    }
    return 0;
}
