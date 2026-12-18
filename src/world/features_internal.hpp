#pragma once

// The data model behind world/features.hpp: the numbers and shapes the game's feature JSON carries, the decoration
// random, and the per-chunk world the features read and write. Only features.cpp, feature_tree.cpp and the feature_*.cpp
// files (feature_kinds.cpp's dispatch table and the one file per kind of feature it routes to) see this.

#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/features.hpp"
#include "falcon/worldgen/random.hpp"
#include "falcon/worldgen/java_math.hpp"

#include <nlohmann/json.hpp>

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace falcon {
class BlockSupport;
class BlockTags;

namespace features {

// ---------------------------------------------------------------------------------------------------------------
// WorldgenRandom over XoroshiroRandomSource: the game's decoration random. WorldgenRandom extends LegacyRandomSource and
// only overrides next(int) (and setSeed), so every draw goes through the LEGACY formulas (next(31) % bound for
// nextInt(bound), next(24) * 2^-24 for nextFloat ...) over the Xoroshiro bit stream. Using the Xoroshiro drawing rules
// here instead would make every feature land somewhere else.
class DecorationRandom {
public:
    explicit DecorationRandom(std::int64_t uniqueSeed) : source_(uniqueSeed) {}
    // (a new seed also drops a spare gaussian: LegacyRandomSource.setSeed resets its MarsagliaPolarGaussian)
    void setSeed(std::int64_t seed) {
        source_.setSeed(seed);
        haveNextGaussian_ = false;
    }
    [[nodiscard]] std::int32_t nextInt();
    [[nodiscard]] std::int32_t nextInt(std::int32_t bound);
    [[nodiscard]] std::int64_t nextLong() { return (static_cast<std::int64_t>(next(32)) << 32) + next(32); }
    [[nodiscard]] bool nextBoolean();
    [[nodiscard]] float nextFloat();
    [[nodiscard]] double nextDouble();
    // LegacyRandomSource.nextGaussian (its MarsagliaPolarGaussian, over this source's nextDouble): the one feature that
    // draws a normal number, the dripstone cluster's wetness/density and offset providers, goes through it.
    [[nodiscard]] double nextGaussian();
    // The chunk's seed (WorldgenRandom.setDecorationSeed).
    [[nodiscard]] std::int64_t setDecorationSeed(std::int64_t levelSeed, int minBlockX, int minBlockZ);
    // One placed feature's seed (WorldgenRandom.setFeatureSeed: decorationSeed + index + 10000 * step).
    void setFeatureSeed(std::int64_t decorationSeed, int index, int step);

private:
    [[nodiscard]] std::int32_t next(int bits);
    worldgen::XoroshiroRandomSource source_;
    double nextNextGaussian_ = 0.0;
    bool haveNextGaussian_ = false;
};

// ---------------------------------------------------------------------------------------------------------------
// The vertical extent of a dimension's generator (NoiseSettings.minY / height): the Overworld's -64..320, the
// Nether's and the End's 0..128. A height provider's anchors ("above_bottom", "below_top") and the height_match rule
// test are resolved against it when the data is read, so the same JSON gives the game's numbers in every dimension.
// `seaLevel` is that dimension's own (NoiseSettings.sea_level: 63, the Nether's 32, the End's 0), which
// "relative_to_sea_level" anchors count from.
struct HeightBounds {
    int minY = kMinY;
    int height = kWorldHeight;
    int seaLevel = 63;
};
inline constexpr HeightBounds kOverworldBounds{};

// ---------------------------------------------------------------------------------------------------------------
// A number provider (IntProvider) and a height provider (HeightProvider). Anchors ("above_bottom", "below_top") are
// resolved to block heights when the data is read.
struct IntProvider {
    enum class Kind : std::uint8_t { Constant, Uniform, Weighted, Clamped, BiasedToBottom, Trapezoid, ClampedNormal };
    // A weighted list's entries are providers (WeightedListInt holds IntProviders): the data writes a plain number for a
    // constant one and a whole provider for the cave vines' heights.
    Kind kind = Kind::Constant;
    int min = 0, max = 0, plateau = 0;
    float normalMean = 0.0f, normalDeviation = 1.0f;  // clamped_normal
    // A clamped provider keeps its own distribution: the dripstone's large column radius is a uniform 3..19 clamped to
    // 3..16, so the clamp cannot be folded into a constant.
    std::shared_ptr<const IntProvider> source;
    std::vector<std::pair<std::shared_ptr<const IntProvider>, int>> weighted;  // (provider, weight)
    [[nodiscard]] int sample(DecorationRandom& random) const;
    // The average, for the LODs (a feature's "how many a chunk").
    [[nodiscard]] double mean() const;
};

// A float provider (FloatProvider): the dripstone cluster's density and wetness, and the large dripstone's height
// scale and wind speed.
struct FloatProvider {
    enum class Kind : std::uint8_t { Constant, Uniform, ClampedNormal, Trapezoid };
    Kind kind = Kind::Constant;
    float value = 0.0f;
    float min = 0.0f, max = 0.0f, mean = 0.0f, deviation = 1.0f, plateau = 0.0f;
    [[nodiscard]] float sample(DecorationRandom& random) const;
};
[[nodiscard]] FloatProvider parseFloatProvider(const nlohmann::json& j);

struct HeightProvider {
    enum class Kind : std::uint8_t { Constant, Uniform, Trapezoid, VeryBiasedToBottom };
    Kind kind = Kind::Constant;
    int min = 0, max = 0;
    [[nodiscard]] int sample(DecorationRandom& random) const;
};

// ---------------------------------------------------------------------------------------------------------------
// A block predicate (BlockPredicate) and a placement modifier (PlacementModifier), as the data names them.
struct BlockPredicate {
    enum class Kind : std::uint8_t {
        WouldSurvive, MatchingBlockTag, MatchingBlocks, MatchingFluids, AllOf, AnyOf, Not, Solid, HasSturdyFace, HeightMatch, Replaceable,
        InsideWorldBounds, AlwaysTrue, Unsupported
    };
    Kind kind = Kind::Unsupported;
    int dx = 0, dy = 0, dz = 0;
    int direction = 0;           // has_sturdy_face: 0 up, 1 down
    int heightMin = -1000000;    // height_match: the block's y (absolute)
    int heightMax = 1000000;
    enum Fluid : std::uint8_t { Empty = 1, Water = 2, FlowingWater = 4, Lava = 8, FlowingLava = 16 };
    std::uint8_t fluids = 0;      // matching_fluids: a set of fluid types, not just wet or dry
    Block state = Block::Air;    // would_survive
    std::string tag;             // matching_block_tag
    std::vector<Block> blocks;   // matching_blocks
    std::vector<std::string> names;  // matching_blocks with a list of block names, until the loader resolves them
    std::vector<BlockPredicate> children;
};

struct Modifier {
    enum class Kind : std::uint8_t {
        Count, RarityFilter, InSquare, Heightmap, HeightRange, Offset, BlockPredicate, Biome, SurfaceWaterDepth, SurfaceRelative,
        NoiseThresholdCount, NoiseBasedCount, CountOnEveryLayer, EnvironmentScan, RandomChance, RandomlySelected, FixedPlacement,
        Unsupported
    };
    Kind kind = Kind::Unsupported;
    IntProvider count, offX, offY, offZ;
    HeightProvider height;
    int heightmap = 0;                 // Heightmap playground: 0 WORLD_SURFACE, 1 OCEAN_FLOOR, 2 MOTION_BLOCKING, 3 .._NO_LEAVES
    int chance = 0;
    float chanceFraction = 0.0f;
    int maxWaterDepth = 0, relMin = 0, relMax = 0;
    double noiseLevel = 0.0, noiseFactor = 0.0, noiseOffset = 0.0;
    int belowNoise = 0, aboveNoise = 0, noiseToCountRatio = 0;
    BlockPredicate predicate;
    BlockPredicate allowed;             // environment_scan: the allowed_search_condition (always true when the data omits it)
    int direction = 0;                 // environment_scan: 0 up, 1 down
    int maxSteps = 0;
    std::vector<std::array<int, 3>> positions;  // fixed_placement: the positions it emits (the End's platform)
    std::vector<Modifier> selected;    // randomly_selected
};

// ---------------------------------------------------------------------------------------------------------------
struct PlacedFeature {
    std::string id;
    int configured = -1;               // index into the configured features of the table
    std::vector<Modifier> placement;
    bool supported = true;             // false: an unimplemented feature type or modifier (named in the unsupported list)
};

struct ConfiguredFeature {
    std::string id;
    std::string type;                  // "minecraft:tree" ...
    std::shared_ptr<const nlohmann::json> doc;
    bool supported = true;             // false: a type this port does not place
};

// ---------------------------------------------------------------------------------------------------------------
// The window of nine chunks being decorated (Features::Nine): the blocks themselves, with the game's heightmaps kept up
// to date, so that every feature sees what the features before it did (a flower lands on the ground, not inside a trunk).
class FeatureWorld {
public:
    enum HeightmapKind : std::uint8_t { WorldSurface = 0, OceanFloor = 1, MotionBlocking = 2, MotionBlockingNoLeaves = 3 };

    static constexpr int kWidth = 48;           // blocks across the nine chunks (a pass of the game's model)
    static constexpr int kColumns = kWidth * kWidth;

    FeatureWorld(const Features::Nine& nine, int chunkX, int chunkZ, const worldgen::OverworldGenerator& generator, const BlockRegistry& registry,
                 const BlockTags& tags, std::vector<Features::Write>* writes);
    // Writes the blocks back into the chunk (one rebuilt section per touched section).
    void writeBack(Chunk& chunk);

    [[nodiscard]] int chunkX() const { return chunkX_; }
    [[nodiscard]] int chunkZ() const { return chunkZ_; }
    // (inside() and get() are here, not in features.cpp: a feature body asks them thousands of times a placement, and a
    // call it cannot see the body of is a call per block of a tree or a vein.)
    [[nodiscard]] bool inside(int x, int z) const {
        if (writes_ == nullptr) return (x >> 4) == chunkX_ && (z >> 4) == chunkZ_;  // (the old path: this chunk only)
        return x >= originX_ && x < originX_ + width_ && z >= originZ_ && z < originZ_ + width_;
    }
    [[nodiscard]] Block get(int x, int y, int z) const {
        if (y < kMinY || y >= kMaxY) return Block::Air;
        if (!inside(x, z)) return Block::Air;
        return blocks_[static_cast<std::size_t>(index(x, y, z))];
    }
    // Out of the world or out of the nine chunks: dropped (see the comment in features.hpp).
    void set(int x, int y, int z, Block block);
    // Heightmap.getFirstAvailable (the y of the first free block above the highest that counts), for an x/z anywhere:
    // a column of the eight neighbours comes from its own chunk's heightmap, one beyond them from the generator's own
    // surface estimate.
    [[nodiscard]] int height(int kind, int x, int z) const;
    // The biome the game's BiomeManager answers for a block position (nullptr when no biome data is available).
    [[nodiscard]] worldgen::BiomeId biomeAt(int x, int y, int z) const;

    [[nodiscard]] int changes() const { return changes_; }

private:
    [[nodiscard]] int index(int x, int y, int z) const { return (y - kMinY) * columns_ + (z - originZ_) * width_ + (x - originX_); }
    [[nodiscard]] bool counts(int kind, Block block, int y) const;
    // The four heightmaps' answers for one block, as bits (counts() reads them; see the note in features.cpp).
    [[nodiscard]] std::uint8_t countMask(Block block) const;
    void setHeight(int x, int z, int y);

    // The heightmap bits of the blocks this pass has asked about, by the block's index in the registry (the two it holds
    // are the two tag lookups of the game's Heightmap.Types). Bit `kind` is that heightmap's answer; 0xFFFF is an empty
    // slot, and no block registry has that many blocks.
    static constexpr std::size_t kCountSlots = 256;
    struct CountSlot {
        std::uint16_t block = 0xFFFF;
        std::uint8_t mask = 0;
    };
    mutable std::array<CountSlot, kCountSlots> countSlots_{};

    // The window's blocks, height first (index()): a thread-local buffer of the pass's own thread, reused by the next
    // pass, because every pass fills all of it from its nine chunks and a fresh 1.7 MB buffer a pass is a cost with
    // nothing to show for it (see takeArenaBlocks in features.cpp).
    Block* blocks_ = nullptr;
    mutable std::array<std::int16_t, 4 * kColumns> heights_{};  // (sized for the nine chunks; the old path uses one of them)
    mutable std::array<bool, 4 * kColumns> heightKnown_{};
    int chunkX_ = 0, chunkZ_ = 0;
    // The window's size: the nine chunks around this one (a pass of the game's model), or just this one (the old path, whose
    // world is one chunk and which keeps only what lands inside it). 48 x 48 blocks against 16 x 16: the nine-chunk window is
    // nine times the memory for the same columns of one chunk, so the old path keeps the small one.
    int width_ = 16, columns_ = 256;
    int originX_ = 0, originZ_ = 0;  // the world x/z of the window's first block (the north-west chunk's corner)
    int changes_ = 0;
    const worldgen::OverworldGenerator& generator_;
    const BlockRegistry& registry_;
    const BlockTags& tags_;   // the heightmaps of 26.3 are tag-based (see counts())
    std::vector<Features::Write>* writes_ = nullptr;  // the pass's writes, for the chunk they fall in (features.hpp)
    std::array<bool, kSectionCount> touched_{};  // (the old path: the sections that changed, for writeBack)
    // The nine chunks' quart-resolution biome maps (north-west first), for biomeAt: a chunk's map holds
    // tree_.searchCanonical of every 4x4x4 cell of it, which is exactly what the zoomed lookup asks the R-tree for, so a
    // position whose fuzzed quart falls in one of the nine is answered from the map instead of from the climate noises.
    // Null where the caller gave no extras (and for the eight neighbours on the old one-chunk path).
    std::array<const worldgen::ChunkExtras*, 9> extras_{};
};

// The table itself. One per world (shared by the threads that decorate chunks; everything here is read-only after
// load()). Defined in the namespace of the class it belongs to (a nested class cannot be defined in another namespace).
}  // namespace features

namespace features { struct Context; }

struct Features::Impl {
    std::vector<features::ConfiguredFeature> configured;
    std::vector<features::PlacedFeature> placed;
    std::vector<std::string> placedNames, unsupportedNames;
    // FeatureSorter: per step, every placed feature of the world in the game's sorted order (this is what setFeatureSeed
    // numbers), and each feature's index in it.
    std::vector<std::vector<std::int32_t>> stepFeatures;
    std::vector<std::unordered_map<std::int32_t, std::int32_t>> stepIndex;
    // Per biome: which placed features it lists, at which step (BiomeGenerationSettings.features()).
    struct BiomeStep {
        std::uint32_t first = 0, count = 0;  // into biomeFeatures
    };
    std::vector<BiomeStep> biomeSteps;                    // by biome id, kSteps entries each
    std::vector<std::int32_t> biomeFeatures;              // the placed features the biome lists, step by step
    std::vector<std::vector<std::uint8_t>> biomeHasFeature;  // by placed feature: a byte per biome (BiomeFilter)
    // The trees a biome grows, for the LODs (treeFacts).
    struct TreeFact {
        int kind = 0;
        int kinds[3] = {0, 0, 0};
        float perChunk = 0.0f;
    };
    std::vector<TreeFact> treeFacts;  // by biome id

    const worldgen::OverworldGenerator* generator = nullptr;
    const BlockRegistry* registry = nullptr;
    std::shared_ptr<const BlockSupport> support;
    std::shared_ptr<const BlockTags> tags;
    std::filesystem::path dataRoot;
    features::HeightBounds bounds{};   // the dimension's min y and height (NoiseSettings)
    // The two id -> index tables: a selector names another feature by id at every tree it grows (random_selector is how
    // the data grows a forest), and looking one up by walking the list is 1 800 string compares a call. The hash takes a
    // string_view, so the lookup does not build a std::string for the id either.
    struct StringHash {
        using is_transparent = void;
        [[nodiscard]] std::size_t operator()(std::string_view text) const { return std::hash<std::string_view>{}(text); }
    };
    std::unordered_map<std::string, std::int32_t, StringHash, std::equal_to<>> configuredId;
    std::unordered_map<std::string, std::int32_t, StringHash, std::equal_to<>> placedId;

    [[nodiscard]] const features::ConfiguredFeature& configuredOf(const features::PlacedFeature& feature) const {
        return configured[static_cast<std::size_t>(feature.configured)];
    }
    // A configured feature by id (an inline placed feature inside a selector names one this way), null when there is none.
    [[nodiscard]] const features::ConfiguredFeature* findConfigured(std::string_view id) const {
        const auto it = configuredId.find(id);
        return it == configuredId.end() ? nullptr : &configured[static_cast<std::size_t>(it->second)];
    }
    [[nodiscard]] bool biomeHas(std::size_t featureIndex, worldgen::BiomeId biome) const {
        return featureIndex < biomeHasFeature.size() && biome < biomeHasFeature[featureIndex].size() && biomeHasFeature[featureIndex][biome] != 0;
    }
    // Places `feature` through its placement modifiers and then the feature itself (FeaturePlacer::placeWithBiomeCheck).
    bool place(int placedIndex, features::Context& context, int x, int y, int z) const;
    // The same for a placed feature named inside a selector's config.
    bool placeByName(std::string_view id, features::Context& context, int x, int y, int z) const;
    [[nodiscard]] std::int32_t indexOf(std::string_view id) const;
};

namespace features {

// What a feature places with: the world, the random, the chunk generator and the tables it reads.
struct Context {
    FeatureWorld& world;
    DecorationRandom& random;
    const worldgen::OverworldGenerator& generator;
    const BlockRegistry& registry;
    const BlockSupport& support;     // BlockBehaviour.canSurvive (the would_survive predicate)
    const BlockTags& tags;
    const Features::Impl& features;
    // The vertical extent of the dimension being decorated ("above_bottom" anchors and height_match were resolved with
    // the same bounds when the table was read; the scan and the feature itself read it for the world's edge).
    HeightBounds bounds{};
    // The placed feature being placed (the biome filter asks whether the biome there grows it).
    const PlacedFeature* placed = nullptr;
    std::int32_t placedIndex = -1;
    // Only the old one-chunk-at-a-time path uses these (Features::decorate, for the tools and the tests): it runs a
    // neighbour's features itself and keeps the part of them that lands in this chunk, so a feature is only worth running
    // for an origin near the chunk. A pass of the game's own model (Features::decorateOnce) writes into the whole nine-chunk
    // window and needs no margin: nearOnly stays false and every feature is run.
    bool nearOnly = false;
    int targetX = 0, targetZ = 0;
    // How far outside this chunk a feature's origin may be and still be worth running in a neighbour pass. A feature's
    // blocks reach further than its origin: an ore vein's box is 2 * (ceil(size / 8) + ceil((size / 16 * 2 + 1) / 2))
    // wide (13 blocks for a size-64 vein), a tree's crown 3 to 6, a lake's basin more. 8 was too small for the ores:
    // the granite a vein of the south neighbour leaves at z 608..611 was lost, because its origin sat 9 to 13 blocks
    // into that neighbour and the feature was never run. 16 is what the ores need and what the old path now pays for: a
    // border pass runs every feature whose origin is within the margin, so doubling it took the eight neighbour passes of a
    // chunk from ~38 to ~81 ms (measured: tools/bench_chunks --old-decoration --size 8, 74.9 against 116.7 ms a chunk).
    // The dimensions that still use this path (the Nether and the End) go through world/proto_window.hpp instead, where the
    // margin does not exist (a pass writes into the whole nine-chunk window).
    static constexpr int kBorderMargin = 16;

    [[nodiscard]] bool nearTarget(int x, int z) const {
        return !nearOnly || (x >= targetX - kBorderMargin && x < targetX + 16 + kBorderMargin && z >= targetZ - kBorderMargin && z < targetZ + 16 + kBorderMargin);
    }
    [[nodiscard]] worldgen::BiomeId biomeAt(int x, int y, int z) const { return world.biomeAt(x, y, z); }
};

// feature_tree.cpp
[[nodiscard]] bool placeTree(Context& context, const nlohmann::json& config, int x, int y, int z);

// ---------------------------------------------------------------------------------------------------------------
// What one node of the game's data says, worked out once instead of once per placement.
//
// A configured feature's JSON is read from disk once (Features::load) and never changes again, so the same node is asked
// the same question a thousand times: a tree resolves its trunk and foliage providers at every tree, an ore re-reads its
// targets at every vein, a patch resolves its plant at every block. Resolving one is a name parse (BlockRegistry::parse:
// build the state's text, hash it, walk the registry's tables).
//
// NodeMemo keeps the answer to one such question, keyed by the node's address, in a small direct-mapped table per thread
// (a collision only costs the parse again). An address is only stable while its table lives, so every memo also carries
// the epoch: Features::load bumps it, and a memo made for another table -- the previous world's -- is dropped whole.
[[nodiscard]] std::uint64_t dataEpoch();
void bumpDataEpoch();  // (Features::load: the addresses of the last table mean nothing now)

template <typename T, std::size_t kSlots = 512>
class NodeMemo {
public:
    [[nodiscard]] const T* find(const void* node) const {
        sync();
        const Slot& slot = slots_[slotOf(node)];
        return slot.owner == node ? &slot.value : nullptr;
    }
    // The slot for `node`, emptied and ready to be filled.
    T& add(const void* node) {
        sync();
        Slot& slot = slots_[slotOf(node)];
        slot.owner = node;
        slot.value = T{};
        return slot.value;
    }

private:
    struct Slot {
        const void* owner = nullptr;
        T value{};
    };
    static std::size_t slotOf(const void* node) { return (reinterpret_cast<std::uintptr_t>(node) >> 4) & (kSlots - 1); }
    void sync() const {
        const std::uint64_t now = dataEpoch();
        if (seen_ == now) return;
        for (Slot& slot : slots_) slot.owner = nullptr;
        seen_ = now;
    }
    mutable std::uint64_t seen_ = 0;
    mutable std::array<Slot, kSlots> slots_{};
};

// A block state provider's answer for one node, when that answer is a fixed block: see stateOf.
[[nodiscard]] bool plainState(const nlohmann::json& entry, const BlockRegistry& registry, Block& out);
// The probes of features.hpp, read once at start-up (see features.cpp).
struct FeatureProbes;
[[nodiscard]] const FeatureProbes& featureProbes();
// The three sets a tree decorator reads (TreeDecorator.Context): the logs and the leaves of what was placed, and the
// positions the decorators themselves wrote (TreeFeature's own fourth set). FallenTreeFeature hands a decorator its
// stump or its fallen log with no leaves and no roots, so the runner is shared.
struct TreeDecoratorLists {
    std::vector<std::array<int, 3>> logs{}, leaves{}, decorated{};
};
// TreeDecorator.place over a list of decorators, in the data's order (feature_tree.cpp).
void runDecorators(Context& context, const nlohmann::json& decorators, TreeDecoratorLists& lists);
// feature_kinds.cpp
[[nodiscard]] bool placeConfigured(Context& context, const ConfiguredFeature& feature, int x, int y, int z);
[[nodiscard]] bool placeConfiguredType(Context& context, std::string_view type, const nlohmann::json& doc, int x, int y, int z);

// features.cpp: the data of one placement modifier / predicate, and a placed feature written inside a selector's config.
[[nodiscard]] IntProvider parseIntProvider(const nlohmann::json& j);
[[nodiscard]] BlockPredicate parsePredicate(const nlohmann::json& j, const HeightBounds& bounds = kOverworldBounds);
void resolvePredicateStates(BlockPredicate& predicate, const BlockRegistry& registry);
[[nodiscard]] bool testPredicate(const BlockPredicate& predicate, Context& context, int x, int y, int z);
[[nodiscard]] Modifier parseModifier(const nlohmann::json& j, const HeightBounds& bounds = kOverworldBounds);
// `entry` is a placed-feature form (an id, or {feature, placement}) seen inside a selector, placed from (x, y, z).
[[nodiscard]] bool placeInline(Context& context, const nlohmann::json& entry, int x, int y, int z);
// A configured feature as JSON (an id, or the feature itself).
[[nodiscard]] bool placeFeatureJson(Context& context, const nlohmann::json& feature, int x, int y, int z);

// A block state out of the game's JSON: a plain id, a {id, properties} object, or a weighted provider (which draws from
// `random`). Air when the entry is of a kind this port does not read.
[[nodiscard]] Block stateOf(const nlohmann::json& entry, const BlockRegistry& registry, DecorationRandom& random);
// BlockStateProvider.getOptionalState: the state a provider gives, and false when it gives none. Only a rule_based
// provider can give none (no rule matched and it has no fallback), which a caller that must write nothing reads.
[[nodiscard]] bool stateOptional(Context& context, const nlohmann::json& entry, int x, int y, int z, Block& out);
// The generator's surface estimate for one column (+1), kept across the chunks this thread decorates: it is what
// FeatureWorld::height answers for a column of another chunk (see features.cpp).
[[nodiscard]] int surfaceColumnHeight(const worldgen::OverworldGenerator& generator, int x, int z);
// The log kind a tree's trunk provider is (worldgen/lod_trees.hpp numbering: 1 oak ... 7 dark oak), 0 for another block.
[[nodiscard]] int treeKindOf(std::string_view blockName);

}  // namespace features
}  // namespace falcon
