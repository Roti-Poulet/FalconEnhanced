#pragma once

// The game's own village layout: a jigsaw structure assembled out of the vanilla structure templates under
// data/minecraft/structure/**, joined through their jigsaw blocks the way the game's JigsawPlacement does. A piece is a
// template rotated into place; its free jigsaw connectors are filled from the template pool each connector names, until the
// structure's depth runs out or nothing fits any more. The pieces are the game's files, so a village built here is the
// village the game builds (the same pool draws, the same rotations, the same processors), not an imitation of it.
//
// What is ported: template pools (weighted single and list elements), processor lists (rule -> random block match, and
// block_rot integrity), connector matching by name/target, rotation (positions and the block states that depend on it),
// the bounding-box and max-distance checks, and the removal of the jigsaw blocks themselves (a template's jigsaw blocks
// are not placed; their final state is, as the game does with its jigsaw_replacement processor).
// What is not: terrain_matching projection (such a piece is placed rigidly for now, so streets may sit a step off on a
// slope), the beardifier / terrain_adaptation of villages, and the processors the other structures use (block_age,
// gravity, protected_blocks, ...): those are skipped with a note in the log rather than silently ignored.
//
// The exact port of the same algorithm - the game's own random, start height, named start connector, pool aliases, empty
// elements, the free-space (VoxelShape) rule and the priority order - is assembleJigsawAt below
// (worldgen/structure_jigsaw_place.cpp); the trial chambers and the ancient cities are placed by it. The village path above
// is the older one and is kept as it is: a village uses terrain matching, which that port does not do.

#include "falcon/world/block_registry.hpp"
#include "falcon/worldgen/beardifier.hpp"
#include "falcon/worldgen/structure_template.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace falcon {
class BlockTags;  // (the block tags of a data set: the protected_blocks processor asks them)

namespace worldgen {

struct JigsawSpec {
    std::string startPool;             // "minecraft:village/plains/town_centers"
    int size = 6;                      // the structure's depth
    int maxDistanceFromCenter = 80;    // blocks
    bool expansionHack = false;        // (villages: pieces one level down hang a block lower)
    std::string projectStartToHeightmap;  // "WORLD_SURFACE_WG" or empty
    // ---- the fields of the game's own placement (assembleJigsawAt) ----
    std::string startJigsawName;       // "minecraft:city_anchor": the start piece is put by this connector, not by its corner
    // start_height: the y the start piece is moved to (its box bottom is one below it, the elements' ground level delta).
    struct StartHeight {
        enum class Kind : std::uint8_t { None, Constant, Uniform };
        Kind kind = Kind::None;
        int min = 0, max = 0;  // absolute y (the anchors resolved against the dimension)
    } startHeight;
    // pool_aliases: the pools a structure renames for itself (the trial chambers' spawner contents).
    struct AliasBinding {
        enum class Kind : std::uint8_t { Direct, Random, RandomGroup };
        struct Pair {
            std::string alias, target;
            int weight = 1;
        };
        Kind kind = Kind::Direct;
        std::string alias;
        std::vector<Pair> targets;             // Direct: one; Random: weighted targets
        std::vector<std::vector<Pair>> groups;  // RandomGroup: each group is a list of Direct bindings
        std::vector<int> groupWeights;
    };
    std::vector<AliasBinding> poolAliases;
    TerrainAdjustment terrainAdjustment = TerrainAdjustment::None;  // `terrain_adaptation`: the beardifier's formula for this structure's pieces
    int dimensionPadding = 0;          // `dimension_padding`: how far a start piece must keep off the world's top and bottom
    bool ignoreWaterlogging = false;   // `liquid_settings`
    // `project_start_to_heightmap`: the start piece is lifted onto this heightmap (ChunkGenerator.getFirstFreeHeight), which
    // needs the terrain. Empty when the structure is placed at its plain start height. Set by the caller that has a generator.
    std::function<int(int, int)> firstFreeHeight;
};

struct PlacedStructureBlock {
    int x = 0, y = 0, z = 0;  // world coordinates
    Block state = Block::Air;
};

struct JigsawResult {
    std::vector<PlacedStructureBlock> blocks;
    int pieces = 0;
    int connectorsLeft = 0;  // connectors no piece could be fitted into
    bool started = false;
};

// One piece of a jigsaw structure as the game's placement leaves it (PoolElementStructurePiece): where its box is, what its
// ground level delta came out as, and the junctions where it joins its neighbours (what the beardifier carves round).
struct PlacedPiece {
    int x0 = 0, y0 = 0, z0 = 0, x1 = -1, y1 = -1, z1 = -1;  // inclusive, world
    int groundDelta = 0;
};
struct PlacedJunction {
    int x = 0, y = 0, z = 0;
    int deltaY = 0;  // (the junction's own height - the piece's, which is what Beardifier adds to its box)
};

struct JigsawPlacement {
    std::vector<PlacedStructureBlock> blocks;
    std::vector<PlacedPiece> pieces;
    std::vector<PlacedJunction> junctions;
    bool started = false;
    // The generation point the structure's biomes are tested at (Structure.GenerationContext.isValidBiome): the middle of
    // the start piece, at the start height.
    int stubX = 0, stubY = 0, stubZ = 0;
};

// JigsawPlacement.addPieces, for a structure that gives a `start_height` (the trial chambers, the ancient cities): the start
// piece is put at the structure's start chunk, at the height its start_height samples, and every free connector is filled
// from its pool in the game's own order (shuffled templates and jigsaw blocks, selection priority, the max distance box and
// the overlap rule). The random is WorldgenRandom over a legacy source seeded with the start chunk, so the layout is the
// game's and not merely a similar one.
// The layout is built once for a structure and kept (the chunk workers that cover the same structure all ask for it).
// `tags` may be null: the protected_blocks processor then keeps nothing, which is what a structure under the bedrock line
// needs (a freshly generated chunk holds none of the blocks that processor protects).
[[nodiscard]] std::shared_ptr<const JigsawPlacement> assembleJigsawAt(const JigsawSpec& spec, const std::string& dataRoot, const BlockRegistry& registry,
                                                                      const BlockTags* tags, std::int64_t seed, int chunkX, int chunkZ);

// Assembles one structure with its start piece's origin at (ox, oy, oz) — oy is the block the start piece stands on, as
// the game's heightmap projection puts it. Deterministic for a given seed and origin. `dataRoot` is the folder that holds
// `data/` (the same one StructureTemplate::readFile takes).
[[nodiscard]] JigsawResult assembleJigsaw(const JigsawSpec& spec, const std::string& dataRoot, const BlockRegistry& registry, std::uint64_t seed, int ox, int oy, int oz);

// The same for a structure read from the game's own `worldgen/structure/<name>.json` (a jigsaw type), so a caller does not
// repeat the fields by hand. Nullopt when the file is missing or is not a jigsaw structure.
[[nodiscard]] std::optional<JigsawSpec> readJigsawSpec(const std::string& dataRoot, const std::string& structureName);

// ---- turning a template --------------------------------------------------------------------------------------------------------
// The rules the jigsaw port turns every piece by, for the structures that are not jigsaw-built but are still made of the game's own
// templates (the end city): a position inside a template turned clockwise `rotation` quarter turns, the size that template takes
// once turned, and a block state turned with its piece (a stair's or a door's `facing`, a pillar's `axis`, a sign's `rotation`).
[[nodiscard]] std::array<int, 3> rotatedTemplateSize(const std::array<int, 3>& size, int rotation);
void rotateTemplatePosition(int& x, int& z, const std::array<int, 3>& size, int rotation);
[[nodiscard]] Block rotateBlockState(const BlockRegistry& registry, Block state, int rotation);

}  // namespace worldgen
}  // namespace falcon
