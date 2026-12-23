#pragma once

#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/worldgen/overworld_generator.hpp"
#include "falcon/worldgen/beardifier.hpp"
#include "falcon/worldgen/structure_jigsaw.hpp"
#include "falcon/worldgen/structure_place.hpp"
#include "falcon/worldgen/structure_placement.hpp"
#include "falcon/worldgen/structure_rings.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace falcon {

// Buildings on the generated terrain: the game's structures, drawn one by one in code.
//
// WHERE they stand is the game's own answer now. Every structure set's file gives the spacing, separation, salt, frequency
// and frequency reduction method of the grid it sits on, and `worldgen/structure_placement.hpp` evaluates them the way
// RandomSpreadStructurePlacement does (java.util.Random seeded per cell, java.util.Random the way WorldgenRandom seeds it),
// so a seed's structures start in the chunks the game starts them in: all 70 structure starts of the reference world of
// seed 12345 land on this side's grid, at the right chunk and with the right frequency roll (tests/test_world_rules.cpp
// checks it). What is still this client's own is how often a set with several structures picks one (a weight drawn from a
// hash, not from the game's per-chunk roll) and the stronghold's rings (see placeStrongholds).
//
// WHAT is built: the villages and the end city are the game's own templates (worldgen/structure_template.hpp,
// worldgen/structure_jigsaw.hpp). The trial chambers and the ancient cities are built from the game's own piece
// placement, JigsawPlacement.addPieces ported piece for piece (worldgen/structure_jigsaw_place.cpp): the structure's
// start pool, start height, start connector and size from its file, the pools' shuffled templates and the pieces'
// shuffled connectors, the max-distance box and the overlap rule. The computer comparison of seed 12345 finds every
// block of a trial chamber where the game has it (a city's walls almost: see the file's note). Everything else below is
// this client's own approximation of a shape: the placement is the game's, the geometry is not.
//
// What is here: desert pyramid, igloo, the five villages, swamp hut (swamp hut), pillager outpost, ruined portal (its
// land variants), woodland mansion, jungle pyramid, trail ruins, abandoned camp, mineshaft, monster room (dungeon), ocean monument,
// shipwreck (and the beached one), the ocean ruins and buried treasure (the Overworld); the stronghold (the Overworld, on its rings);
// the nether fortress (the Nether); the end city and its ship (the End); the trial chambers and the ancient cities from their data.
// What is NOT: bastions, nether fossils, and the Nether's and the End's ruins. The desert well is no longer a structure at all:
// in 26.3 it is the `desert_well` placed feature (world/feature_structure.cpp), as the fossils of the stone are.
// The cavern an ancient city sits in is not carved by the building: it is the density function's `beardifier` term
// (worldgen/beardifier.cpp), which this client now computes from the pieces of the structures it builds - the same for the
// stone a trial chamber closes its caves with (terrain_adaptation `encapsulate`).
// The mineshaft is the game's own now: 26.3 builds it in code (MineshaftPieces) and there are no templates for it, so
// worldgen/structure_mineshaft.cpp is a port of that code - the start room, the corridors, crossings and stairwells, the
// piece weights and every draw - and structure_mineshaft.cpp places its pieces into each chunk the way
// StructureStart.placeInChunk does, `minecraft:cave_air` fills included (that air was the biggest single block of "the game
// has air, we have stone"). What it reads of the world is this chunk and, outside it, the terrain (see there).
//
// The stronghold is still this client's shape: 26.3 builds it in code too (StrongholdPieces), its corridors and rooms here
// are an approximation, and its rings are still this client's own dice (placeStrongholds) rather than the game's
// ConcentricRingsStructurePlacement - the reference world a comparison runs against holds no stronghold at all.
//
// The inside of a building is bare: a chest placed here is empty, because the game's loot tables are not read yet.
class Structures {
public:
    // `dimension` is 0 for the Overworld, 1 for the Nether and 2 for the End: each one has its own generator (so its own biomes)
    // and its own set of structures, and a building is only ever placed in the dimension it belongs to.
    Structures(std::filesystem::path dataRoot, const worldgen::OverworldGenerator& generator, const BlockRegistry& registry, std::int64_t seed, int dimension = 0);

    // The blocks of every structure whose middle falls in this chunk. Applied after the decoration, so a building clears the grass
    // and trees where it stands.
    void decorate(Chunk& chunk, int chunkX, int chunkZ) const;
    // The same for a blank LOD chunk: only the buildings that show above ground, none of the underground ones (mineshafts,
    // trial chambers, ancient cities) whose whole shape would cost a lot and never be seen from the surface.
    void decorateLod(Chunk& chunk, int chunkX, int chunkZ) const;

    // The beardifier of one chunk (Beardifier.forStructuresInChunk): the pieces and junctions of the structures this client
    // builds that reach into it, with the structure's terrain_adaptation. The generator asks for this before it fills a
    // chunk, because the game's caverns are part of the density (worldgen/beardifier.cpp), not of the building.
    [[nodiscard]] std::shared_ptr<const worldgen::Beardifier> beardFor(int chunkX, int chunkZ) const;

    // The middle of the nearest stronghold's starting chunk, for the eye of ender. Resolves the strongholds' biome
    // searches once, on the first call, and remembers them; false in a dimension that has no stronghold.
    [[nodiscard]] bool nearestStronghold(int blockX, int blockZ, int* outX, int* outZ) const;

    // The nearest generated structure start of the requested kind, using the
    // same spread dice and biome gates as decoration.
    [[nodiscard]] bool nearestStructure(std::string_view name, int blockX, int blockZ, int* outX, int* outZ) const;

    // The kinds that were read from the data, for the log and the tests ("desert_pyramid", "village_plains", "stronghold").
    [[nodiscard]] const std::vector<std::string>& kinds() const { return kindNames_; }

    // The chunks a structure of this dimension may cover within `radiusChunks` of the given chunk, nearest first and
    // capped (the LODs build the buildings there from the seed, without generating the terrain of the whole chunk).
    [[nodiscard]] std::vector<ChunkPos> lodChunks(int centerChunkX, int centerChunkZ, int radiusChunks, std::size_t maxStarts, std::size_t maxChunks) const;

private:
    // One block of a building, in the chunk's own coordinates.
    struct Edit {
        std::uint8_t x, z;
        std::int16_t y;
        Block block;
        bool air;  // a hole: only where there is something to take away
    };

    // How a building meets the ground: on dry land, on the floor of the sea, buried in the stone, on a shore, in the open middle of
    // the Nether (the fortress stands at a fixed height there) or on the ground of one of the End's outer islands.
    // Jigsaw: a structure whose pieces are laid out from its own data (the trial chambers, the ancient cities): its
    // start_height puts it, not a heightmap, so the surface gates do not apply to it.
    enum class Anchor { Surface, SeaFloor, Underground, Beach, Nether, EndIsland, Jigsaw, NetherFossil, Portal };

    struct Kind;

    // What a building writes through: blocks by the offset from the middle of its footprint, and the ground of a column.
    struct Placer {
        const Structures& self;
        Chunk& chunk;
        int chunkX, chunkZ;
        int ox, oy, oz;  // the middle of the footprint, at the ground level the building stands on
        std::vector<Edit> edits;
        // The building's own dice, seeded from the seed and the place, so every chunk that draws a part of the same building
        // draws the same building (a chunk only keeps the edits that fall inside it).
        std::uint64_t rng = 1;

        [[nodiscard]] int groundAt(int lx, int lz) const { return self.generator_.surfaceHeightAt(ox + lx, oz + lz); }
        // Whether a part of the building that covers this local box reaches into the chunk being drawn. A big building (a
        // stronghold, an end city) asks before it draws a room, so a chunk pays for the rooms it holds and not for all of them.
        [[nodiscard]] bool touches(int lx0, int lz0, int lx1, int lz1) const;
        [[nodiscard]] bool biomeIs(int lx, int lz, const std::string& name) const;
        void put(int lx, int ly, int lz, Block block) const;
        void clear(int lx, int ly, int lz) const;
        void box(int x0, int y0, int z0, int x1, int y1, int z1, Block block) const;
        void hollow(int x0, int y0, int z0, int x1, int y1, int z1) const;
        // A post from `ly` down to the ground, so what stands on legs reaches the ground whatever the ground is doing.
        void post(int lx, int ly, int lz, Block block, int stopAboveGround = 0) const;
        // Writes into the chunk's sections, once, when the whole building is drawn.
        void apply();

        [[nodiscard]] int nextInt(int bound);
        [[nodiscard]] float nextFloat();
        [[nodiscard]] bool chance(float p) { return nextFloat() < p; }
    };

    struct Kind {
        std::string name;  // the game's structure id, "desert_pyramid"
        std::vector<std::string> biomes;  // fully qualified, from tags/worldgen/biome/has_structure/<tag>
        std::vector<bool> allowed;        // the same biomes as a mark per biome id, so a site is tested by one lookup
        Anchor anchor = Anchor::Surface;
        int radius = 8;  // how far it reaches from the middle: the chunk margin a chunk looks for a building within
        // Structure.step() as GenerationStep.Decoration's index (3 underground_structures, 4 surface_structures ...) and the
        // structure's place among the structures of that step, which is the `index` WorldgenRandom.setFeatureSeed takes
        // when the game places a structure's pieces in a chunk. Both are read from the structure files, not guessed.
        int step = 4;
        int stepIndex = 0;
        // This structure's weight in its set's file. A set with several structures picks ONE of them at a place, by weight
        // (`nether_complexes` holds the fortress at 2 and the bastion at 3), and if that one's biomes do not allow the place,
        // the place holds nothing at all - the game draws again, it does not fall back to another structure of the set.
        int weight = 1;
        // The game's jigsaw placement data, for a Jigsaw kind (read once, from worldgen/structure/<name>.json).
        worldgen::JigsawSpec jigsaw;
        bool hasJigsaw = false;
        std::function<void(const Structures&, const Kind&, Placer&)> build;
        // The few fields of a structure's own file its piece generator reads beyond the jigsaw block.
        float largeProbability = 0.3f;    // ocean_ruin: `large_probability`
        float clusterProbability = 0.9f;  // ocean_ruin: `cluster_probability`
        // ruined_portal: one `setup` of the structure's file (RuinedPortalStructure.Setup).
        struct PortalSetup {
            float weight = 1.0f;
            float airPocket = 0.0f;
            float mossiness = 0.2f;
            bool overgrown = false, vines = false, blackstone = false, canBeCold = true;
            int placement = 0;  // RuinedPortalPiece.VerticalPlacement: 0 on_land_surface, 1 partly_buried, 2 on_ocean_floor, 3 in_nether, 4 underground
        };
        std::vector<PortalSetup> portalSetups;
        bool isBeached = false;        // shipwreck is_beached
        bool oceanRuinWarm = false;    // ocean_ruin biome_temp
    };

    // A structure set: one grid of places, shared by the kinds that may stand on it (the game picks one of them by biome).
    struct Group {
        std::string set;  // "villages"
        worldgen::SpreadPlacement placement;  // the grid, its salt and frequency, exactly as the game evaluates it
        float frequency = 1.0f;  // the share of the grid's places that hold anything at all (0.2 for an outpost, 0.004 for a mineshaft)
        std::vector<Kind> kinds;
    };

    // The stronghold's set is not a grid at all (ConcentricRingsStructurePlacement): `count` strongholds on rings round the
    // world's middle, `spread` to a ring, the first ring `4 * distance` chunks out and every ring after it `6 * distance`
    // chunks further, each one jittered, and each one moved to the nearest place whose biome the game prefers.
    struct Rings {
        int count = 0;
        int distance = 32;
        int spread = 3;
        std::uint64_t salt = 0;
        std::vector<bool> preferred;  // the preferred_biomes tag, as a mark per biome id
    };

    // ---- the buildings (structure_buildings.cpp) ----
    void pyramid(Placer& at) const;
    void village(Placer& at, const std::string& variant) const;
    // The village from the game's own structure templates (worldgen/structure_jigsaw.hpp); false when the data set has no
    // templates, and the hand-made village below is drawn instead.
    bool villageFromTemplates(Placer& at, const std::string& variant) const;
    void villageApproximation(Placer& at, const std::string& variant) const;
    void swampHut(Placer& at) const;
    void mansion(Placer& at) const;
    void junglePyramid(Placer& at) const;
    void trailRuins(Placer& at) const;
    void abandonedCamp(Placer& at) const;

    // ---- the game's own template piece generators (world/structure_templates.cpp) --------------------------------------------
    // Each of these lays out one structure's pieces exactly the way the game's own class of that name does: the same
    // random draws in the same order, the same template files, the same rotations, the same processor lists, the same
    // heights (read from the game's heightmaps) and the same piece order. They write into the chunk being decorated
    // through the Placer, so a structure that spans several chunks is stamped by each of them in turn.
    void shipwreckPieces(Placer& at, bool beached) const;         // ShipwreckPieces / ShipwreckStructure
    void oceanRuinPieces(Placer& at, bool warm, float largeProbability, float clusterProbability) const;
    void ruinedPortalPieces(Placer& at, const Kind& kind) const;  // RuinedPortalStructure / RuinedPortalPiece
    void iglooPieces(Placer& at) const;                           // IglooPieces / IglooStructure
    void netherFossilPieces(Placer& at, const Kind& kind) const;   // NetherFossilPieces / NetherFossilStructure

    // One piece of a template-built structure: what the game's TemplateStructurePiece keeps (the template, its position,
    // the quarter turns and the rotation pivot) plus the processor list the piece was made with.
    struct TemplatePiece {
        std::string name;                       // "shipwreck/with_mast"
        worldgen::TemplateProcessors processors;
        int rotation = 0;                       // Rotation ordinal: 0 none, 1 clockwise 90, 2 half, 3 counterclockwise 90
        bool mirror = false;                    // Mirror.FRONT_BACK, which flips the template's x before the turn
        int x = 0, y = 0, z = 0;                // templatePosition: the corner the template is turned about
        std::array<int, 3> pivot{0, 0, 0};      // StructurePlaceSettings.getRotationPivot
        // CappedProcessor (the ocean ruins' suspicious sand): at most `cap` of the piece's blocks that are `from` become
        // `to`, drawn from a positional random over the whole piece (see stampPiece).
        int cap = 0;
        Block from = Block::Air, to = Block::Air;
    };
    // Writes one piece into `at` and answers the blocks it wrote (world positions, in the template's order).
    std::vector<std::pair<std::array<int, 3>, Block>> stampPiece(Placer& at, const TemplatePiece& piece) const;
    // The game's heightmaps over the terrain this client generates: WORLD_SURFACE_WG (the first air above the ground or the
    // sea) and OCEAN_FLOOR_WG (the first air above the ground itself). ChunkGenerator.getFirstFreeHeight, predicted from the
    // density the way the game predicts it.
    [[nodiscard]] int worldSurfaceAt(int x, int z) const;
    [[nodiscard]] int oceanFloorAt(int x, int z) const;
    // The first y from the top that is not air, the sea's surface included (Heightmap.Types.WORLD_SURFACE_WG).
    [[nodiscard]] int topOccupiedAt(int x, int z) const;
    [[nodiscard]] int surfaceHeightAt(int x, int z) const { return generator_.surfaceHeightAt(x, z); }
    // One of the game's jigsaw structures of the data (JigsawPlacement, worldgen/structure_jigsaw_place.cpp). False when
    // its layout cannot be read or it starts nowhere near this chunk.
    bool dataJigsaw(Placer& at, const std::string& name) const;
    void monument(Placer& at) const;
    void buriedTreasure(Placer& at) const;

    // ---- the structures of the dimensions (structure_stronghold.cpp, structure_nether_end.cpp) ----
    // A stronghold: a spiral stair up to the surface, stone-brick corridors and rooms off it, and the end portal room with its twelve
    // frames. Its rooms are the game's set of rooms in the game's materials; the layout is this client's own (StrongholdPieces is code,
    // and its bytecode was not at hand).
    void stronghold(Placer& at) const;
    // The nether fortress: two bridges of nether bricks crossing over the lava sea, the rooms at their ends and the blaze spawner in
    // one of them. An approximation of NetherFortressPieces, not a port (see the note in its file and in docs/GAMEPLAY.md).
    void fortress(Placer& at) const;
    // The end city: the game's own templates (structure/end_city/*.nbt) stacked into a tower, the bridges out of it, and the ship at
    // the end of one of them. The pieces are the game's; the assembly is this client's reading of EndCityPieces.
    void endCity(Placer& at) const;
    // One of the game's templates, its corner at (dx, dy, dz) from the middle of the building, turned `rotation` quarter turns,
    // with the air the template lists cleared as well. Its size is left in `size`. False when the data set has no such file.
    bool placeTemplate(Placer& at, const char* name, int dx, int dy, int dz, int rotation, std::array<int, 3>& size) const;

    [[nodiscard]] std::vector<std::string> readBiomes(const std::string& structure) const;
    [[nodiscard]] bool readSet(Group& group) const;    // The stronghold's rings, read from `structure_set/strongholds.json`; false when there is no such file or it is not a ring.
    [[nodiscard]] bool readRings(Rings& rings) const;
    // The strongholds' ring places for this seed (no biome search yet). Called once, from the constructor.
    void placeStrongholds();
    // A structure's weight in its set's file, and a set's structures put in the order that file names them (the order the
    // game's own weighted pick walks them in).
    [[nodiscard]] int weightOf(const std::string& set, const std::string& structure) const;
    void readSetOrder(Group& group) const;
    // The blocks of the strongholds whose middle falls in this chunk.
    void decorateImpl(Chunk& chunk, int chunkX, int chunkZ, bool lod) const;
    void decorateStrongholds(Chunk& chunk, int chunkX, int chunkZ) const;
    // The mineshafts: the pieces of every start whose box reaches this chunk, placed the way StructureStart.placeInChunk does
    // (the game's own piece layout, its own decoration random, its own cave_air fills). See structure_mineshaft.cpp.
    void mineshaftChunk(Chunk& chunk, int chunkX, int chunkZ) const;
    // Structure.step() and each structure's place among the structures of that step (worldgen/structure/*.json's `step`),
    // which is what WorldgenRandom.setFeatureSeed takes when the game places a structure's pieces in a chunk.
    void readSteps();
    // One layer of a roof: the edge of the rectangle is `stair` turned outward (its low step pointing away from the middle) and
    // everything inside it is `fill`.
    void roofEdge(Placer& at, int x0, int z0, int x1, int z1, int y, const char* stair, Block fill) const;

    std::filesystem::path root_;
    const worldgen::OverworldGenerator& generator_;
    const BlockRegistry& registry_;
    std::int64_t seed_ = 0;
    int dimension_ = 0;
    std::vector<Group> groups_;
    std::vector<std::string> kindNames_;
    Rings rings_;                       // (count 0: the stronghold is not placed)
    int strongholdStep_ = 3;            // Structure.step() of the stronghold, and its place among that step's structures
    int strongholdStepIndex_ = 0;
    // The strongholds' ring places, and each one's chunk once its biome search has been made (the search is done the first
    // time a chunk comes near its ring place, not for all 128 when the world opens).
    struct StrongholdPlace {
        worldgen::RingCandidate candidate;
        bool resolved = false;
        std::array<int, 2> chunk{};
    };
    mutable std::vector<StrongholdPlace> strongholdPlaces_;
    mutable std::mutex strongholdsMutex_;
    // Resolving every ring place performs a 112-block biome search for each of the
    // 128 strongholds.  It is prepared in the background so the first Eye of Ender
    // throw never makes the client thread pay that cost.
    mutable std::future<std::vector<std::array<int, 2>>> strongholdResolve_;
    mutable std::vector<std::array<int, 2>> resolvedStrongholds_;
};

}  // namespace falcon
