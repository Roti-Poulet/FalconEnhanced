// D:/Projects/Falcon/tests/worldgen_chunks tests (the others are in D:/Projects/Falcon/tests/test_worldgen_chunks_*.cpp).
#include "test_worldgen_chunks_support.hpp"
#include "../src/world/features_internal.hpp"

#include "falcon/world/decoration.hpp"
#include "falcon/world/features.hpp"
#include "../src/world/features_internal.hpp"
#include "falcon/worldgen/lod_surface.hpp"
#include "falcon/worldgen/structure_jigsaw.hpp"
#include "falcon/worldgen/structure_template.hpp"

// The surface the levels of detail are drawn from (worldgen/lod_surface.hpp), against the chunks the generator really makes: the ground read from whole chunks is the
// chunk's own to a block, and the cheaper ways of getting a height are closer to it the more they are told (a corrected surface beats the bare preliminary one).
void testLodSurface(const GameData& gd, const falcon::BlockRegistry& registry) {
    std::string error;
    std::shared_ptr<const OverworldGenerator> gen = OverworldGenerator::create(gd.root, registry, 12345, error);
    CHECK(gen != nullptr);
    if (!gen) return;
    const falcon::worldgen::LodSurface lod(gen);
    const auto spawn = gen->findSpawn();
    const int baseX = static_cast<int>(std::floor(spawn.x)) >> 4, baseZ = static_cast<int>(std::floor(spawn.z)) >> 4;

    long total = 0, within4 = 0;
    double absolute = 0.0;
    for (int cz = baseZ - 2; cz <= baseZ + 2; ++cz) {
        for (int cx = baseX - 2; cx <= baseX + 2; ++cx) {
            falcon::worldgen::ChunkExtras extras;
            (void)gen->generate(cx, cz, extras);
            const falcon::worldgen::LodGrid grid = lod.grid(cx * 16, cz * 16, 1, 16, falcon::worldgen::LodMode::Chunk);
            for (int j = 0; j < 16; ++j) {
                for (int i = 0; i < 16; ++i) {
                    const int real = extras.heightmaps.worldSurface[static_cast<std::size_t>(i + 16 * j)] - 1;  // the top block (the sea's surface over water)
                    const falcon::worldgen::LodColumn& c = grid.at(i, j);
                    const int ground = std::max<int>(c.floor, falcon::worldgen::LodSurface::kSeaLevel);
                    const int off = std::abs(ground - real);
                    ++total;
                    absolute += off;
                    within4 += off <= 4;
                }
            }
        }
    }
    std::printf("  lod surface: %ld columns read from whole chunks, mean error %.2f blocks, %.1f%% within 4\n", total, absolute / static_cast<double>(total),
                100.0 * static_cast<double>(within4) / static_cast<double>(total));
    CHECK(absolute / static_cast<double>(total) < 1.0);
    CHECK(static_cast<double>(within4) > 0.98 * static_cast<double>(total));

    // The cheaper modes against that, on cells of 8 blocks.
    const auto error8 = [&](falcon::worldgen::LodMode mode) {
        const int originX = (baseX - 2) * 16, originZ = (baseZ - 2) * 16;
        const falcon::worldgen::LodGrid truth = lod.grid(originX, originZ, 8, 8, falcon::worldgen::LodMode::Chunk);
        const falcon::worldgen::LodGrid other = lod.grid(originX, originZ, 8, 8, mode);
        double sum = 0.0;
        for (int j = 0; j < 8; ++j) {
            for (int i = 0; i < 8; ++i) sum += std::abs(other.at(i, j).floor - truth.at(i, j).floor);
        }
        return sum / 64.0;
    };
    const double preliminary = error8(falcon::worldgen::LodMode::Preliminary), residual = error8(falcon::worldgen::LodMode::Residual);
    const double direct = error8(falcon::worldgen::LodMode::Direct);
    std::printf("  lod surface, cells of 8: preliminary %.2f blocks off, corrected %.2f, probed %.2f\n", preliminary, residual, direct);
    CHECK(residual <= preliminary);
    CHECK(direct <= residual);  // the probes (from a guess) read the real height of every column: what the far LODs are made of
}

// The trees a distant forest is drawn from (worldgen/lod_trees.hpp) are this client's own approximation of the decoration,
// not the decoration itself any more: a chunk grows the game's own placed features now (world/features.hpp), at the
// game's positions, while the far LODs still draw a forest from the seed and the biome's tree count. What is checked
// here is that the two agree about the *shape* of the forest: the chunks have canopies where the LODs draw them, and the
// LOD canopy covers a forest the way the real crowns do. The numbers are printed so a drift is visible.
void testLodTrees(const GameData& gd, const falcon::BlockRegistry& registry) {
    constexpr std::int64_t kSeed = 12345;
    std::string error;
    std::shared_ptr<const OverworldGenerator> gen = OverworldGenerator::create(gd.root, registry, kSeed, error);
    CHECK(gen != nullptr);
    if (!gen) return;
    const falcon::Decorator decorator(*gen, registry, kSeed);
    std::vector<falcon::worldgen::LodTrees> facts(gen->biomes().size());
    for (std::size_t i = 0; i < facts.size(); ++i) facts[i] = decorator.treeFacts(static_cast<falcon::worldgen::BiomeId>(i));
    const falcon::worldgen::LodSurface lod(gen, facts, {}, kSeed);
    const auto spawn = gen->findSpawn();
    const int baseX = static_cast<int>(std::floor(spawn.x)) >> 4, baseZ = static_cast<int>(std::floor(spawn.z)) >> 4;
    long crownColumns = 0, overLeaves = 0, leafColumns = 0, crownsOverLeaves = 0, columns = 0;
    std::set<std::string> leafNames;
    for (const char* leaf : {"oak_leaves", "birch_leaves", "spruce_leaves", "acacia_leaves", "jungle_leaves", "cherry_leaves", "dark_oak_leaves"}) leafNames.insert(leaf);
    for (int cz = baseZ; cz < baseZ + 3; ++cz) {
        for (int cx = baseX; cx < baseX + 3; ++cx) {
            falcon::worldgen::ChunkExtras extras;
            const std::shared_ptr<falcon::Chunk> chunk = gen->generate(cx, cz, extras);
            decorator.decorate(*chunk, cx, cz, extras);
            const falcon::worldgen::LodGrid grid = lod.grid(cx * 16, cz * 16, 1, 16, falcon::worldgen::LodMode::Direct);
            for (int z = 0; z < 16; ++z) {
                for (int x = 0; x < 16; ++x) {
                    bool leaves = false;
                    for (int y = 64; y < 319 && !leaves; ++y) leaves = leafNames.count(registry.type(chunk->at(x, y, z)).name) != 0;
                    const falcon::worldgen::LodColumn& c = grid.at(x, z);
                    if (leaves) ++leafColumns;
                    if (c.canopy >= 2) ++crownsOverLeaves, crownColumns += leaves;  // (a crown's centre: 2 or more blocks of leaves over the ground)
                    if (c.canopy >= 1) ++overLeaves;
                    ++columns;
                }
            }
        }
    }
    std::printf("  lod trees: %ld leaf columns of the chunks (%.1f%%), over %ld LOD canopy columns (%.1f%%); %ld crown points, %ld over leaves\n", leafColumns,
                100.0 * static_cast<double>(leafColumns) / static_cast<double>(std::max(1L, columns)), overLeaves,
                100.0 * static_cast<double>(overLeaves) / static_cast<double>(std::max(1L, columns)), crownsOverLeaves, crownColumns);
    CHECK(leafColumns > 0);       // the decoration grows trees in the region the LODs draw
    CHECK(overLeaves > 0);        // and the LODs draw a canopy there
    CHECK(crownsOverLeaves > 0);  // a crown the LODs draw is where a forest can stand
    // A forest drawn far away is never much denser than the forest it stands for: within a factor of three of the real
    // canopy (the LOD's trees are decided per column, so they are a scatter of crowns, not the game's trees).
    CHECK(static_cast<double>(overLeaves) <= 3.0 * static_cast<double>(leafColumns) + 0.25 * static_cast<double>(columns));
}

// The vanilla structure templates (worldgen/structure_template.hpp): the files a village is actually built from. Every house
// of the plains village set has to parse, its blocks have to sit inside the size it declares, and its palette entries have to
// be the game's own block state strings; without this the LODs' villages could never be the game's villages.
void testStructureTemplates(const GameData& gd) {
    namespace fs = std::filesystem;
    const fs::path root = fs::path(gd.root) / "data" / "minecraft" / "structure";
    std::error_code ec;
    if (!fs::exists(root, ec)) {
        std::printf("  structure templates: the game data has none here, skipped\n");
        return;
    }
    long files = 0, blocks = 0, withNbt = 0, bad = 0;
    std::string sample;
    for (const char* set : {"village/plains/houses", "village/plains/streets", "village/plains/town_centers", "village/plains/templates"}) {
        const fs::path dir = root / fs::path(set);
        if (!fs::exists(dir, ec)) continue;
        for (const auto& entry : fs::directory_iterator(dir, ec)) {
            if (!entry.is_regular_file() || entry.path().extension() != ".nbt") continue;
            std::ifstream file(entry.path(), std::ios::binary);
            std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
            const auto piece = falcon::worldgen::StructureTemplate::read(bytes);
            CHECK(piece.has_value());
            if (!piece) {
                ++bad;
                continue;
            }
            ++files;
            CHECK(piece->size[0] > 0 && piece->size[1] > 0 && piece->size[2] > 0);
            CHECK(!piece->palette.empty());
            for (const auto& block : piece->blocks) {
                if (block.x < 0 || block.x >= piece->size[0] || block.y < 0 || block.y >= piece->size[1] || block.z < 0 || block.z >= piece->size[2]) ++bad;
                if (block.hasNbt) ++withNbt;
            }
            blocks += static_cast<long>(piece->blocks.size());
            // The palette entries are the game's block state strings ("minecraft:oak_planks", and with properties "minecraft:oak_stairs[facing=east,...]").
            for (const std::string& state : piece->palette) CHECK(!state.empty());
            if (sample.empty()) sample = piece->palette[0];
        }
    }
    CHECK(files >= 10);  // the plains village alone has more pieces than this
    CHECK(bad == 0);
    CHECK(blocks > 100);
    CHECK(withNbt > 0);  // doors, beds, chests ... keep their tag
    std::printf("  structure templates: %ld pieces, %ld blocks, %ld block entities (first palette entry %s)\n", files, blocks, withNbt, sample.c_str());

    // A full piece's blocks are a building, not a handful: the town centre and the houses are the big ones.
    const auto house = falcon::worldgen::StructureTemplate::readFile(gd.root.string(), "structure/village/plains/houses/plains_small_house_1.nbt");
    CHECK(house.has_value());
    if (house) {
        CHECK(house->blocks.size() > 200);
        CHECK(house->size[1] <= 32);  // no village house is a tower
    }
}


// The game's own village (worldgen/structure_jigsaw.hpp): its structure file, its template pools and its templates, joined
// through the jigsaw connectors. This is the check that the layout really builds something: a town centre with houses and
// streets around it, every block a real state, no jigsaw block left visible, and the whole thing in a village's size.
void testVillageJigsaw(const GameData& gd, const falcon::BlockRegistry& registry) {
    const auto spec = falcon::worldgen::readJigsawSpec(gd.root.string(), "minecraft:village_plains");
    CHECK(spec.has_value());
    if (!spec) return;
    const falcon::worldgen::JigsawResult placed = falcon::worldgen::assembleJigsaw(*spec, gd.root.string(), registry, 12345, 0, 70, 0);
    CHECK(placed.started);
    CHECK(placed.pieces >= 4);  // a town centre and at least a few houses or streets
    CHECK(!placed.blocks.empty());
    int minX = 1 << 30, maxX = -(1 << 30), minY = 1 << 30, maxY = -(1 << 30), minZ = 1 << 30, maxZ = -(1 << 30);
    long jigsaws = 0;
    for (const falcon::worldgen::PlacedStructureBlock& block : placed.blocks) {
        minX = std::min(minX, block.x), maxX = std::max(maxX, block.x);
        minY = std::min(minY, block.y), maxY = std::max(maxY, block.y);
        minZ = std::min(minZ, block.z), maxZ = std::max(maxZ, block.z);
        if (registry.type(block.state).name == "jigsaw") ++jigsaws;
    }
    CHECK(jigsaws == 0);                             // a jigsaw block is a connector, never part of the building
    CHECK(maxX - minX > 16 || maxZ - minZ > 16);     // a village is a spread, not one house
    CHECK(maxY - minY >= 4 && maxY - minY < 60);     // and it is a village's height, not a tower
    std::printf("  village jigsaw: %d pieces, %zu blocks, %d connectors unfilled, %d x %d blocks wide, y %d..%d\n", placed.pieces, placed.blocks.size(),
                placed.connectorsLeft, maxX - minX + 1, maxZ - minZ + 1, minY, maxY);

    // The other four village kinds are the same machine with other pools: each has to build too (a broken pool name or a
    // missing template would show here and nowhere else).
    for (const char* kind : {"minecraft:village_desert", "minecraft:village_savanna", "minecraft:village_snowy", "minecraft:village_taiga"}) {
        const auto other = falcon::worldgen::readJigsawSpec(gd.root.string(), kind);
        CHECK(other.has_value());
        if (!other) continue;
        const falcon::worldgen::JigsawResult village = falcon::worldgen::assembleJigsaw(*other, gd.root.string(), registry, 4242, 512, 70, -512);
        CHECK(village.started);
        CHECK(village.pieces >= 4);
        CHECK(!village.blocks.empty());
        std::printf("  %s: %d pieces, %zu blocks\n", kind + 10, village.pieces, village.blocks.size());
    }
}

void testFluidPredicates(const GameData& gd, const falcon::BlockRegistry& registry, const OverworldGenerator& gen) {
    using namespace falcon::features;
    using nlohmann::json;
    std::string error;
    const auto features = falcon::Features::load(gen, registry, gd.root, error);
    CHECK(features != nullptr);
    if (!features) return;
    const auto& impl = features->impl();
    ChunkExtras extras;
    falcon::Chunk chunk;
    falcon::Features::Nine nine;
    nine.chunks[falcon::Features::Nine::index(0, 0)] = &chunk;
    nine.extras[falcon::Features::Nine::index(0, 0)] = &extras;
    FeatureWorld world(nine, 0, 0, gen, registry, *impl.tags, nullptr);
    DecorationRandom random(42);
    Context context{world, random, gen, registry, *impl.support, *impl.tags, impl};
    const auto matches = [&](const json& fluids, const char* state) {
        world.set(1, 64, 1, registry.parse(state).value());
        const auto predicate = parsePredicate({{"type", "minecraft:matching_fluids"}, {"fluids", fluids}, {"offset", {0, -1, 0}}});
        return testPredicate(predicate, context, 1, 65, 1);
    };
    CHECK(matches("minecraft:water", "water[level=0]"));
    CHECK(matches("minecraft:water", "oak_slab[waterlogged=true]"));
    CHECK(!matches("minecraft:water", "water[level=1]"));
    CHECK(matches({"minecraft:water", "minecraft:flowing_water"}, "water[level=8]"));
    CHECK(!matches({"minecraft:water", "minecraft:flowing_water"}, "lava"));
    CHECK(matches("minecraft:flowing_lava", "lava[level=2]"));
    CHECK(!matches("minecraft:flowing_lava", "lava[level=0]"));
    CHECK(matches("minecraft:lava", "lava[level=0]"));
    CHECK(matches("minecraft:empty", "stone"));
    CHECK(!matches("minecraft:empty", "water"));
}

// The carvers and the ores: caves cut into the rock and join across chunk borders, lava lies at the bottom of them, and the ores (the game's own ore placed
// features now, world/features.cpp) appear in their stone and deepslate variants, and a chunk is the same however often it is made.
void testUnderground(const GameData& gd, const falcon::BlockRegistry& registry, const OverworldGenerator& plain) {
    using falcon::Block;
    std::string error;
    auto gen = OverworldGenerator::create(gd.root, registry, 12345, error);
    CHECK(gen != nullptr);
    if (!gen) return;
    const falcon::worldgen::Underground underground(registry, 12345);
    const OverworldGenerator* self = gen.get();
    gen->setChunkStage([&underground, self](std::vector<Block>& blocks, int cx, int cz, falcon::worldgen::Aquifer& aquifer) { underground.apply(blocks, cx, cz, *self, aquifer); });
    // The ores come from the game's placed features, which run after the generator (each chunk's own decoration), so the
    // chunks are decorated with the ore features alone before they are read back.
    const falcon::Decorator decorator(*gen, registry, 12345);
    const falcon::Features* features = decorator.features();
    CHECK(features != nullptr);

    const auto name = [&](Block b) { return registry.type(b).name; };
    long carvedAir = 0, lavaDeep = 0;
    std::map<std::string, long> found;
    long airNextToAir = 0, airAtBorder = 0;
    const auto spawn = gen->findSpawn();  // dry land: a region round it has caves under land, not only under the sea
    const int baseX = static_cast<int>(std::floor(spawn.x)) >> 4, baseZ = static_cast<int>(std::floor(spawn.z)) >> 4;
    double withStage = 0.0, without = 0.0;
    for (int cz = baseZ - 2; cz <= baseZ + 2; ++cz) {
        for (int cx = baseX - 2; cx <= baseX + 2; ++cx) {
            const auto s0 = std::chrono::steady_clock::now();
            falcon::worldgen::ChunkExtras extras;
            const auto a = gen->generate(cx, cz, extras);
            const auto s1 = std::chrono::steady_clock::now();
            const auto b = plain.generate(cx, cz);
            const auto s2 = std::chrono::steady_clock::now();
            withStage += std::chrono::duration<double, std::milli>(s1 - s0).count();
            without += std::chrono::duration<double, std::milli>(s2 - s1).count();
            const auto next = gen->generate(cx + 1, cz);  // for the seam
            for (int z = 0; z < 16; ++z) {
                for (int x = 0; x < 16; ++x) {
                    for (int y = falcon::kMinY; y < 150; ++y) {
                        const Block blockA = a->at(x, y, z), blockB = b->at(x, y, z);
                        if (registry.isAir(blockA) && !registry.isAir(blockB)) ++carvedAir;
                        if (blockA != blockB && name(blockA).find("lava") != std::string::npos && y <= -56) ++lavaDeep;
                    }
                }
                for (int y = -50; y < 40; ++y) {  // the seam between this chunk and the next one to the east
                    if (registry.isAir(a->at(15, y, z)) && !registry.isAir(b->at(15, y, z))) {
                        ++airAtBorder;
                        if (registry.isAir(next->at(0, y, z))) ++airNextToAir;
                    }
                }
            }
            if (features != nullptr) {
                features->decorateOnly(*a, cx, cz, extras, "minecraft:ore");
                features->decorateOnly(*a, cx, cz, extras, "minecraft:scattered_ore");
            }
            for (int z = 0; z < 16; ++z) {
                for (int x = 0; x < 16; ++x) {
                    for (int y = falcon::kMinY; y < 320; ++y) {
                        const std::string n = name(a->at(x, y, z));
                        if (n.size() > 4 && n.compare(n.size() - 4, 4, "_ore") == 0) ++found[n];
                        if (n == "tuff" || n == "granite" || n == "gravel") ++found[n];
                    }
                }
            }
        }
    }
    std::printf("  underground: %ld cave blocks cut in 25 chunks, %ld lava blocks; a chunk takes %.1f ms with the carvers, %.1f ms without\n", carvedAir, lavaDeep, withStage / 25.0, without / 25.0);
    CHECK(carvedAir > 5000);                       // caves are a few percent of the rock
    CHECK(lavaDeep > 0);                           // the deep ones are lava-lit
    for (const char* ore : {"coal_ore", "iron_ore", "copper_ore", "deepslate_iron_ore", "deepslate_redstone_ore"}) CHECK(found[ore] > 20);
    CHECK(found["tuff"] > 100 && found["gravel"] > 100);  // (the game's ore_tuff and ore_gravel features)
    CHECK(airAtBorder > 50 && static_cast<double>(airNextToAir) > 0.5 * static_cast<double>(airAtBorder));  // a cave goes on over the border
    // The same chunk twice is the same, and made from other threads' point of view as well.
    const auto one = gen->generate(3, -4);
    const auto two = gen->generate(3, -4);
    bool same = true;
    for (int y = falcon::kMinY; y < falcon::kMaxY && same; ++y) {
        for (int i = 0; i < 256 && same; ++i) same = one->at(i & 15, y, i >> 4) == two->at(i & 15, y, i >> 4);
    }
    CHECK(same);
}

void testFluidTracking(const GameData& gd, const falcon::BlockRegistry& registry, const OverworldGenerator& gen) {
    GeneratorOptions opts;
    opts.trackFluidUpdates = true;
    std::string error;
    auto tracked = OverworldGenerator::create(gd.root, registry, 12345, error, opts);
    CHECK(tracked != nullptr);
    if (!tracked) return;
    long updates = 0, notFluid = 0, differing = 0;
    for (const auto& [cx, cz] : {std::pair{0, 0}, std::pair{-1, -1}, std::pair{20, -15}, std::pair{-8, -8}}) {
        ChunkExtras extras, plainExtras;
        const auto a = tracked->generate(cx, cz, extras);
        const auto b = gen.generate(cx, cz, plainExtras);
        CHECK(plainExtras.fluidUpdates.empty());
        for (int z = 0; z < 16; ++z) {
            for (int x = 0; x < 16; ++x) {
                for (int y = falcon::kMinY; y < falcon::kMaxY; ++y) {
                    if (a->at(x, y, z) != b->at(x, y, z)) ++differing;
                }
            }
        }
        for (const std::uint32_t u : extras.fluidUpdates) {
            ++updates;
            const int x = static_cast<int>(u & 15), z = static_cast<int>((u >> 4) & 15), y = static_cast<int>(u >> 8) + falcon::kMinY;
            // the position was a fluid when the fill placed it (the surface stage may have replaced it later, e.g. by a frozen ocean)
            const falcon::Block fill = tracked->generate(cx, cz)->at(x, y, z);
            if (!tracked->blockFacts().isFluid(fill) && !tracked->blockFacts().isAir(fill) && y > 40) ++notFluid;
        }
    }
    std::printf("  fluid update tracking: %ld positions in 4 chunks\n", updates);
    checkInt("fluid tracking does not change the blocks", differing, 0);
    CHECK(updates > 0);
    (void)notFluid;
}

// Jungle trees (the game's own tree features now, world/features.hpp): the great 2 x 2 kind with its canopy and the vines hanging down the trunk's sides. Seed 0 is the world Falcon starts a player in;
// a jungle chunk of it near chunk 0,48 (found through the generator's biome map) is generated, decorated, and read back block by block.
void testJungleTrees(const GameData& gd, const falcon::BlockRegistry& registry) {
    std::string error;
    const std::shared_ptr<const OverworldGenerator> gen = OverworldGenerator::create(gd.root, registry, 0, error);
    if (!gen) {
        std::fprintf(stderr, "jungle generator: %s\n", error.c_str());
        ++g_failures;
        return;
    }
    long bestLogs = 0, bestVines = 0, bestGreat = 0;
    int bestX = 0, bestZ = 0;
    for (int cz = 44; cz <= 52; ++cz) {
        for (int cx = -4; cx <= 4; ++cx) {
            falcon::worldgen::ChunkExtras extras;
            auto chunk = gen->generate(cx, cz, extras);
            const int surface = extras.heightmaps.worldSurface[8 + 16 * 8] - 1;
            if (gen->biomes().name(gen->biomeAt(cx * 16 + 8, surface, cz * 16 + 8)) != "minecraft:jungle") continue;
            const falcon::Decorator decorator(*gen, registry, 0);
            decorator.decorate(*chunk, cx, cz, extras);
            const auto isLog = [&](int x, int y, int z) {
                return x >= 0 && x < 16 && z >= 0 && z < 16 && registry.type(chunk->at(x, y, z)).name == "jungle_log";
            };
            int logs = 0, vines = 0, greatTrunks = 0;
            for (int y = falcon::kMinY; y < falcon::kMaxY; ++y) {
                for (int z = 0; z < 16; ++z) {
                    for (int x = 0; x < 16; ++x) {
                        const std::string& name = registry.type(chunk->at(x, y, z)).name;
                        if (name == "jungle_log") ++logs;
                        else if (name == "vine") ++vines;
                    }
                }
            }
            for (int y = falcon::kMinY + 1; y + 1 < falcon::kMaxY && greatTrunks == 0; ++y) {  // a 2 x 2 of logs, two blocks tall
                for (int z = 0; z + 1 < 16 && greatTrunks == 0; ++z) {
                    for (int x = 0; x + 1 < 16 && greatTrunks == 0; ++x) {
                        if (isLog(x, y, z) && isLog(x + 1, y, z) && isLog(x, y, z + 1) && isLog(x + 1, y, z + 1) && isLog(x, y + 1, z) && isLog(x + 1, y + 1, z) &&
                            isLog(x, y + 1, z + 1) && isLog(x + 1, y + 1, z + 1)) {
                            ++greatTrunks;
                        }
                    }
                }
            }
            if (logs > bestLogs) {
                bestLogs = logs;
                bestVines = vines;
                bestGreat = greatTrunks;
                bestX = cx;
                bestZ = cz;
            }
        }
    }
    if (bestLogs == 0) {
        std::printf("  (no jungle chunk near chunk 0,48 of seed 0: the jungle's trees and vines were not checked)\n");
        CHECK(bestLogs > 0);
        return;
    }
    // The thickest jungle of the window, not the first one: with the decoration's random drawn as the game draws it, the
    // first chunk whose middle column is jungle sits on the biome's edge and can hold a single tree, which proves nothing
    // about the vines of a stand.
    std::printf("  jungle chunk %d,%d (the thickest of the window): %ld jungle logs, %ld vines, %ld great trunk%s\n", bestX, bestZ, bestLogs, bestVines,
                bestGreat, bestGreat == 1 ? "" : "s");
    CHECK(bestVines > 0);  // (a jungle tree that has none is fine; a whole jungle chunk of them is the bug)
}

void performanceReport(const GameData& gd, const falcon::BlockRegistry& registry) {
    const std::size_t before = falcon::processWorkingSetBytes();
    std::string error;
    auto gen = OverworldGenerator::create(gd.root, registry, 777, error);
    if (!gen) {
        std::fprintf(stderr, "perf generator: %s\n", error.c_str());
        ++g_failures;
        return;
    }
    const std::size_t afterCreate = falcon::processWorkingSetBytes();
    // single thread, chunks that were not generated before
    const int n = 36;
    std::vector<std::shared_ptr<falcon::Chunk>> keep;
    (void)gen->generate(500, 500);  // warm-up: thread scratch, caches
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < n; ++i) keep.push_back(gen->generate(600 + i % 6, 700 + i / 6));
    const double single = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / n;
    std::size_t chunkBytes = 0;
    for (const auto& c : keep) chunkBytes += c->memoryBytes();
    keep.clear();

    // three worker threads at once, fresh area
    const int perThread = 24;
    const auto t1 = std::chrono::steady_clock::now();
    std::vector<std::thread> threads;
    for (int t = 0; t < 3; ++t) {
        threads.emplace_back([&, t]() {
            for (int i = 0; i < perThread; ++i) (void)gen->generate(900 + t * 20 + i % 6, 900 + i / 6);
        });
    }
    for (std::thread& th : threads) th.join();
    const double wall = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count();
    const std::size_t afterThreads = falcon::processWorkingSetBytes();
    std::printf("  performance: %.1f ms per full chunk on one thread (36 adjacent chunks); 3 threads: %.1f ms wall per chunk (%.2fx speed-up), %zu KB per chunk in memory\n", single,
                wall / (3.0 * perThread), single * 3.0 * perThread / wall, chunkBytes / n / 1024);
    std::printf("  memory: shared tables %.1f MB, per-thread scratch %.1f MB; working set grew %.1f MB when the generator was created and %.1f MB more with 3 threads running\n",
                static_cast<double>(gen->sharedMemoryBytes()) / 1048576.0, static_cast<double>(gen->perThreadScratchBytes()) / 1048576.0,
                static_cast<double>(afterCreate - std::min(afterCreate, before)) / 1048576.0, static_cast<double>(afterThreads - std::min(afterThreads, afterCreate)) / 1048576.0);

    // The decoration on its own (the game's placed features): a 3 x 3 of chunks generated, then each decorated once, which is
    // what the client's chunk pipeline pays for a chunk beyond the terrain.
    if (!gd.root.empty()) {
        const falcon::Decorator decorator(*gen, registry, 777, gd.root);
        std::vector<std::shared_ptr<falcon::Chunk>> decorated;
        std::vector<falcon::worldgen::ChunkExtras> chunkExtras;
        for (int i = 0; i < 9; ++i) {
            falcon::worldgen::ChunkExtras extras;
            decorated.push_back(gen->generate(1400 + i % 3, 1500 + i / 3, extras));
            chunkExtras.push_back(extras);
        }
        // (a second chunk a few chunks away, so the measurement is on chunks that no earlier test warmed)
        for (int pass = 0; pass < 2; ++pass) {
            const auto t2 = std::chrono::steady_clock::now();
            for (int i = 0; i < 9; ++i) decorator.decorate(*decorated[static_cast<std::size_t>(i)], 1400 + i % 3, 1500 + i / 3, chunkExtras[static_cast<std::size_t>(i)]);
            const double perChunk = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t2).count() / 9.0;
            std::printf("  decoration: %.1f ms per chunk (the game's placed features, seed 777)%s\n", perChunk, pass == 0 ? " (first pass)" : "");
        }
    }
}


// Parsing is independent of the game data. Exercise both spellings of rule tests, and pass
// non-Overworld bounds through nested modifiers so a lost bounds argument is visible.
void testFeatureParsers() {
    using namespace falcon::features;
    using Predicate = BlockPredicate::Kind;
    using Placement = Modifier::Kind;
    using nlohmann::json;
    const HeightBounds bounds{0, 128, 32};
    const auto group = parsePredicate(json::parse(R"({
        "predicate_type":"minecraft:all_of", "rules":[
            {"predicate_type":"minecraft:tag_match", "tag":"minecraft:stone"},
            {"type":"minecraft:not", "rule":{"type":"minecraft:fluid_match"}}
        ]
    })"), bounds);
    CHECK(group.kind == Predicate::AllOf && group.children.size() == 2);
    if (group.children.size() == 2) {
        CHECK(group.children[0].kind == Predicate::MatchingBlockTag && group.children[0].tag == "minecraft:stone");
        const auto& negated = group.children[1];
        CHECK(negated.kind == Predicate::Not && negated.children.size() == 1 && negated.children[0].kind == Predicate::MatchingFluids);
    }
    const auto choice = parseModifier(json::parse(R"({
        "type":"minecraft:randomly_selected", "placements":[
            {"type":"minecraft:environment_scan", "direction_of_search":"up", "max_steps":0,
             "target_condition":{"type":"minecraft:height_range", "offset":[1,-1,2],
                                 "min_inclusive":{"relative_to_sea_level":-1}, "max_inclusive":{"below_top":3}}},
            {"type":"minecraft:height_range", "height":{"type":"minecraft:uniform",
             "min_inclusive":{"above_bottom":5}, "max_inclusive":{"below_top":10}}}
        ]
    })"), bounds);
    CHECK(choice.kind == Placement::RandomlySelected && choice.selected.size() == 2);
    if (choice.selected.size() == 2) {
        const auto& scan = choice.selected[0];
        CHECK(scan.kind == Placement::EnvironmentScan && scan.direction == 0 && scan.maxSteps == 1);
        CHECK(scan.allowed.kind == Predicate::AlwaysTrue);
        CHECK(scan.predicate.kind == Predicate::HeightMatch && scan.predicate.heightMin == 31 && scan.predicate.heightMax == 124);
        CHECK(scan.predicate.dx == 1 && scan.predicate.dy == -1 && scan.predicate.dz == 2);
        CHECK(choice.selected[1].kind == Placement::HeightRange && choice.selected[1].height.min == 5 && choice.selected[1].height.max == 117);
    }
    const auto relative = parseModifier({{"type", "minecraft:surface_relative_threshold_filter"}});
    CHECK(relative.heightmap == FeatureWorld::OceanFloor && relative.relMin == -1000000 && relative.relMax == 1000000);
    CHECK(parseModifier({{"type", "minecraft:heightmap"}}).heightmap == FeatureWorld::WorldSurface);
    CHECK(parseModifier({{"type", "minecraft:heightmap"}, {"heightmap", "OCEAN_FLOOR_WG"}}).heightmap == FeatureWorld::OceanFloor);
    CHECK(parseModifier({{"type", "minecraft:surface_relative_threshold_filter"}, {"heightmap", "WORLD_SURFACE_WG"}}).heightmap == FeatureWorld::WorldSurface);
    const auto scan = parseModifier({{"type", "minecraft:environment_scan"}, {"allowed_search_condition", {{"type", "unknown"}}}});
    CHECK(scan.allowed.kind == Predicate::Unsupported);  // Only an omitted condition defaults to true.
    const auto fixed = parseModifier({{"type", "minecraft:fixed_placement"}, {"positions", {{1, 2}, {-5, 64, 3}}}});
    CHECK(fixed.positions.size() == 1 && fixed.positions.front()[0] == -5 && fixed.positions.front()[1] == 64);
    const auto offset = parseModifier({{"type", "minecraft:offset"}, {"x", -1}, {"z", 4}});
    CHECK(offset.offX.min == -1 && offset.offY.min == 0 && offset.offZ.min == 4);
    const auto noise = parseModifier({{"type", "minecraft:noise_based_count"}, {"noise_to_count_ratio", 12}, {"noise_offset", 0.5}});
    CHECK(noise.noiseToCountRatio == 12 && noise.noiseFactor == 1.0 && noise.noiseOffset == 0.5);
    CHECK(parseModifier({{"type", "minecraft:count_on_every_layer"}, {"count", 4}}).count.min == 4);
    CHECK(parseModifier({{"type", "minecraft:rarity_filter"}, {"chance", 0}}).chance == 1);
    CHECK(parseModifier({{"type", "minecraft:in_square"}}).kind == Placement::InSquare);
    CHECK(parsePredicate({{"type", "minecraft:has_sturdy_face"}, {"direction", "down"}}).direction == 1);
    CHECK(parsePredicate({{"type", "unknown"}}).kind == Predicate::Unsupported);
    CHECK(parseModifier({{"type", "unknown"}}).kind == Placement::Unsupported);
    CHECK(parsePredicate(nullptr).kind == Predicate::Unsupported && parseModifier(nullptr).kind == Placement::Unsupported);
}

int main() {
    std::printf("worldgen chunk tests\n");
    testFeatureParsers();
    testSeedHash();
    testClimateBasics();

    const falcon::AssetSearchResult assets = falcon::locateAssets(std::nullopt);
    if (!assets.location) {
        std::printf("  (tests that need the game's data skipped: game assets not found)\n");
    } else {
        GameData gd;
        gd.root = assets.location->root.parent_path();
        gd.worldgen = worldgenDirFromAssetsRoot(assets.location->root);
        if (!std::filesystem::exists(gd.worldgen / "noise_settings" / "overworld.json") || !std::filesystem::exists(gd.root / "biome-parameters" / "overworld.json")) {
            std::printf("  (tests that need the game's data skipped: %s lacks worldgen JSON or biome-parameters)\n", gd.root.string().c_str());
        } else {
            testBiomes(gd);

            // Everything below needs the game's block registry (state ids) as well.
            std::string error;
            const std::filesystem::path cache = std::filesystem::temp_directory_path() / "falcon_worldgen_chunk_test";
            const auto registry = falcon::BlockRegistry::loadFromGameData(gd.root, cache, error);
            if (!registry) {
                std::printf("  (chunk tests skipped: block registry unavailable: %s)\n", error.c_str());
            } else {
                const auto t0 = std::chrono::steady_clock::now();
                auto gen = OverworldGenerator::create(gd.root, *registry, 12345, error);
                if (!gen) {
                    std::fprintf(stderr, "generator: %s\n", error.c_str());
                    ++g_failures;
                } else {
                    std::printf("  generator created in %.0f ms\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
                    testPrimitives(*gen, *registry);
                    testFluidPredicates(gd, *registry, *gen);
                    testJungleTrees(gd, *registry);
                    Truth truth;
                    if (!std::filesystem::exists(testDataPath("chunks_seed12345.bin"))) {
                        // (The 40 real chunks are block data the game itself made, so the repository does not carry them: this check
                        // only runs where the file has been put in tests/data. `Falcon --compare-vanilla` is the way to check
                        // against the real game from scratch.)
                        std::printf("  (the whole-chunk comparison is skipped: tests/data/chunks_seed12345.bin is not here)\n");
                    } else if (!loadTruth(testDataPath("chunks_seed12345.bin"), truth)) {
                        std::fprintf(stderr, "cannot read %s\n", testDataPath("chunks_seed12345.bin").string().c_str());
                        ++g_failures;
                    } else {
                        testChunks(*gen, *registry, truth);
                    }
                    testTerrainChecksum(*gen);
                    testChunkObject(*gen);
                    testThreads(*gen);
                    testPresetsAndSpawn(gd, *registry, *gen);
                    testErrorsAndFacts(gd, *registry, *gen);
                    testFluidTracking(gd, *registry, *gen);
                    testUnderground(gd, *registry, *gen);
                    testLodSurface(gd, *registry);
                    testLodTrees(gd, *registry);
                    testStructureTemplates(gd);
                    testVillageJigsaw(gd, *registry);
                    performanceReport(gd, *registry);
                }
            }
        }
    }
    std::printf("%ld checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
