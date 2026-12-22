#include "falcon/world/decoration.hpp"

#include "falcon/world/features.hpp"
#include "falcon/worldgen/beardifier.hpp"
#include "falcon/util/log.hpp"

#include <utility>

namespace falcon {

// The decoration is the game's own placed features now (world/features.hpp): this class is the door the renderer and the
// tests come in by, holding the feature table and the buildings that are drawn after it.
Decorator::FeatureLoader::FeatureLoader(const worldgen::OverworldGenerator& generator, const BlockRegistry& registry, std::filesystem::path dataRoot) {
    thread = std::thread([this, &generator, &registry, dataRoot = std::move(dataRoot)] { features = Features::load(generator, registry, dataRoot, error); });
}
Decorator::FeatureLoader::~FeatureLoader() {
    if (thread.joinable()) thread.join();
}

Decorator::Decorator(const worldgen::OverworldGenerator& generator, const BlockRegistry& registry, std::int64_t seed, std::filesystem::path dataRoot)
    : generator_(generator), registry_(registry), seed_(seed), featureLoader_(generator, registry, dataRoot), structures_(dataRoot, generator, registry, seed) {
    // The structures carve the noise they stand in (the ancient city's cavern): the generator asks the buildings for the
    // beardifier of each chunk before it fills it (worldgen/beardifier.hpp, worldgen/density_build.cpp).
    activateBeard();
    featureLoader_.thread.join();
    features_ = std::move(featureLoader_.features);
    if (!features_) {
        log::line("the game's placed features cannot be read (%s): the world grows no trees or plants\n", featureLoader_.error.c_str());
    } else if (!features_->unsupportedFeatureNames().empty()) {
        log::line("placed features not drawn yet (unsupported feature type or placement modifier): %zu of %zu\n", features_->unsupportedFeatureNames().size(),
                  features_->placedFeatureNames().size());
    }
}

Decorator::~Decorator() { worldgen::clearBeardProvider(beardToken_); }

void Decorator::activateBeard() {
    beardToken_ = worldgen::setBeardProvider([this](int cx, int cz) { return structures_.beardFor(cx, cz); });
}

worldgen::LodTrees Decorator::treeFacts(worldgen::BiomeId biome) const {
    worldgen::LodTrees out;
    if (!features_) return out;
    int kind = 0, kinds[3] = {0, 0, 0};
    float perChunk = 0.0f;
    if (!features_->treeFacts(biome, kind, kinds, perChunk)) return out;
    out.kind = kind;
    for (int i = 0; i < 3; ++i) out.kinds[i] = kinds[i];
    out.perChunk = perChunk;
    // The height of the trunk and crown a tree of the kind usually has, for the far cells (worldgen/lod_trees.hpp draws it).
    static constexpr int kHeights[8] = {0, 6, 6, 8, 6, 11, 6, 7};
    out.height = kHeights[kind & 7];
    return out;
}

void Decorator::decorate(Chunk& chunk, int chunkX, int chunkZ, const worldgen::ChunkExtras& extras) const {
    if (features_) features_->decorate(chunk, chunkX, chunkZ, extras);
    // The buildings, last: a pyramid clears the grass and trees where it stands.
    build(chunk, chunkX, chunkZ);
}

void Decorator::build(Chunk& chunk, int chunkX, int chunkZ) const { structures_.decorate(chunk, chunkX, chunkZ); }

}  // namespace falcon
