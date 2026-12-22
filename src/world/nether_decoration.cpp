#include "falcon/world/nether_decoration.hpp"

#include "falcon/util/log.hpp"
#include "falcon/worldgen/beardifier.hpp"
#include "falcon/worldgen/random.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace falcon {

std::array<EndSpike, 10> endSpikes(std::int64_t seed) {
    // EndSpikeFeature.getSpikesForLevel: RandomSource.createThreadLocalInstance(seed).nextLong() & 65535 is the cache key,
    // and SpikeCacheLoader.load builds the ten pillars from a LegacyRandomSource with that key: Util.toShuffledList of
    // 0..9 (a Fisher-Yates from the end), then ten centres on a circle of 42 blocks, taller and wider in turn.
    worldgen::LegacyRandomSource keySource(seed);
    const std::int64_t key = keySource.nextLong() & 65535;
    worldgen::LegacyRandomSource random(key);
    std::array<int, 10> order{};
    std::iota(order.begin(), order.end(), 0);
    for (int i = 10; i > 1; --i) {
        const int j = random.nextInt(i);
        std::swap(order[static_cast<std::size_t>(i - 1)], order[static_cast<std::size_t>(j)]);
    }
    std::array<EndSpike, 10> spikes{};
    for (int i = 0; i < 10; ++i) {
        const double angle = 2.0 * (-3.14159265358979323846 + 3.14159265358979323846 / 10.0 * i);
        EndSpike& s = spikes[static_cast<std::size_t>(i)];
        const int k = order[static_cast<std::size_t>(i)];
        s.centerX = static_cast<int>(std::floor(42.0 * std::cos(angle)));
        s.centerZ = static_cast<int>(std::floor(42.0 * std::sin(angle)));
        s.radius = 2 + k / 3;
        s.height = 76 + k * 3;
        s.guarded = k == 1 || k == 2;
    }
    return spikes;
}

NetherDecorator::NetherDecorator(const worldgen::OverworldGenerator& generator, const BlockRegistry& registry, std::int64_t seed, int dimension,
                                 std::filesystem::path dataRoot)
    : generator_(generator), registry_(registry), seed_(seed), dimension_(dimension),
      structures_(dataRoot, generator, registry, seed, dimension == 2 ? 2 : 1) {  // (dataRoot is read again below: not moved)
    // The game's placed features for the dimension: the Nether's whole decoration (its biomes' lists, all eleven steps,
    // FeatureSorter's order and the game's seeds) and the End's pillars, platform, gateways, chorus plants and islands.
    std::string error;
    features_ = Features::load(generator_, registry_, dataRoot, error);
    if (!features_) {
        log::line("the %s's placed features cannot be read (%s): it will have only its structures\n", dimension_ == 2 ? "End" : "Nether", error.c_str());
    }
}

NetherDecorator::~NetherDecorator() { worldgen::clearBeardProvider(beardToken_); }

void NetherDecorator::activateBeard() {
    beardToken_ = worldgen::setBeardProvider([this](int cx, int cz) { return structures_.beardFor(cx, cz); });
}

void NetherDecorator::decorate(Chunk& chunk, int chunkX, int chunkZ, const worldgen::ChunkExtras& extras) const {
    // The game's own decoration, the same call the Overworld's chunks get: ChunkGenerator.addVanillaDecorations over the
    // biome's lists, step by step.
    if (features_) features_->decorate(chunk, chunkX, chunkZ, extras);
    build(chunk, chunkX, chunkZ);  // (the fortress, the end city and its ship, on the game's own grids)
}

}  // namespace falcon
