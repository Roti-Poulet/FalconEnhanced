#pragma once

// The trees of a patch of the world, decided from the seed and the biome alone, without making the chunk they stand in. The chunks' own decoration (world/decoration.cpp) and the
// levels of detail (worldgen/lod_surface.cpp) both ask this, so that a forest drawn far away is the forest the player walks into: the same trunk at the same column, the same kind,
// the same height and the same crown.
//
// A candidate is tried at every column (the game's putTreeDecorations: 1 in 2 blocks), and the candidates whose hash is beaten by a tree within two blocks are dropped, so trunks
// never stand crowded and a forest comes in patches with bare ground between them (a chunk of oak forest grows about nine trees in 256 columns). What a tree looks like above the
// ground follows the game's own features (OakTreeFeature and its neighbours) as far as a height needs it.

#include <cstdint>

namespace falcon::worldgen {

// The kind of a tree as LodTrees::kind has it (0 oak, 1 birch, 2 spruce, 3 acacia, 4 jungle, 5 cherry, 6 dark oak; 255 none).
inline constexpr std::uint8_t kLodTreeNone = 255;

// Is there a tree candidate at (x, z) that no tree within two blocks beats? `u` is the candidate's own number in 0..1 (the smaller it is, the more it wins): compared with the
// biome's tree density, it decides whether a tree really grows here.
[[nodiscard]] bool lodTreeCandidate(std::int64_t seed, int x, int z, double& u, std::uint64_t& h);

// The second half of that test alone: is the candidate whose number is `u` unbeaten by the trees within two blocks (24 hashes)? A column with a low density turns down
// almost every candidate by its own number, and the caller that knows the density asks for the number first and only then pays for the neighbourhood (a forest column used
// to cost 25 hashes a candidate, twenty-five times over).
[[nodiscard]] bool lodTreeUnbeaten(std::int64_t seed, int x, int z, double u);

// The candidate's own number in 0..1 at a column (and its hash), for a whole cell of a far LOD, which is wider than a crown: how much of the forest's canopy covers it. The
// same number lodTreeCandidate starts from, so the far cells and the near columns agree.
[[nodiscard]] double lodTreeChance(std::int64_t seed, int x, int z, std::uint64_t& h);
// The candidate's own hash and its number in 0..1 on their own (lodTreeChance's two halves): the same values, for a caller that keeps them per column of a tile.
[[nodiscard]] std::uint64_t lodTreeHash(std::int64_t seed, int x, int z);
[[nodiscard]] double lodTreeUnit(std::uint64_t h);

// The share of the ground a biome's trees cover with leaves, from its trees a chunk (each crown about 21 columns of a chunk's 256).
[[nodiscard]] float lodTreeCoverage(float perChunk);

// The kind of the tree of a candidate, from its hash and the three kinds the biome grows (0 none).
[[nodiscard]] std::uint8_t lodTreeKind(std::uint64_t h, const int kinds[3]);

// How many blocks above its ground the highest leaves of a tree of `kind` stand: its trunk and the layers of leaves over it.
[[nodiscard]] int lodTreeTop(std::uint8_t kind, std::uint64_t h);

// The widest block a crown reaches from its trunk.
[[nodiscard]] int lodTreeCrownRadius(std::uint8_t kind);

// One column of a crown: how far it is from the trunk, and the y of its lowest and highest leaves, counted down from the tree's top (0 is the tree's highest column, so a value
// of 0 is the top layer and 1 the one under it).
struct LodCrownColumn {
    std::int8_t dx, dz;
    std::int8_t low, high;  // the depth of the lowest leaf and of the highest (high <= low, both >= 0)
};

// The crown of a tree of `kind`: its leaf columns (the corners of a round crown left out at random, from the tree's hash), and how many.
[[nodiscard]] int lodTreeCrown(std::uint8_t kind, std::uint64_t h, LodCrownColumn* out, int capacity);

}  // namespace falcon::worldgen
