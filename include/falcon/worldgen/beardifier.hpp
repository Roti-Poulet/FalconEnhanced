#pragma once

// Beardifier (26.3): the term the noise settings' final_density adds for the structures a chunk is part of. Round a
// structure's pieces the game does not use the cave noise: it adds (or takes away) a smooth kernel, which is what makes the
// ancient city's own cavern - a room 30 blocks tall and a chunk wide that no cave noise can produce - and what closes the
// caves the trial chambers stand in.
//
// The kernel is ported bit for bit: the 24x24x24 Gaussian table of Beardifier.BEARD_KERNEL (exp(-d^2/16), the y of each
// cell half a block up), the `fastInvSqrt` of the point's distance (the Quake constant, as Java writes it), the per
// terrain_adaptation (bury/beard/encapsulate) formula, and the junctions' 0.4 share. A block outside the union box of the
// pieces (and the junctions' single-block boxes) is 0, as the game's sampleValue/sampleVolume have it.
//
// The pieces and junctions of the structures near a chunk come from the structures themselves (world/structures.hpp);
// the generator asks for them through the provider below, once per chunk, and the density graph's `beardifier` node reads
// the thread's current one.

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace falcon::worldgen {

// TerrainAdjustment, by the game's ordinals (NONE, BURY, BEARD_THIN, BEARD_BOX, ENCAPSULATE).
enum class TerrainAdjustment : std::uint8_t { None = 0, Bury = 1, BeardThin = 2, BeardBox = 3, Encapsulate = 4 };

// One piece as Beardifier.Rigid: its box, the structure's terrain adjustment, and the piece's ground level delta.
struct BeardPiece {
    int x0 = 0, y0 = 0, z0 = 0, x1 = -1, y1 = -1, z1 = -1;  // inclusive
    TerrainAdjustment adjustment = TerrainAdjustment::None;
    int groundDelta = 0;
};

// One JigsawJunction: where two pieces meet, and the ground level the join sits at.
struct BeardJunction {
    int x = 0, y = 0, z = 0;
};

class Beardifier {
public:
    Beardifier(std::vector<BeardPiece> pieces, std::vector<BeardJunction> junctions);
    [[nodiscard]] bool empty() const { return pieces_.empty() && junctions_.empty(); }
    // Beardifier.sampleValue / sampleValueUnchecked at a block position.
    [[nodiscard]] float sample(int x, int y, int z) const;

private:
    [[nodiscard]] float sampleUnchecked(int x, int y, int z) const;
    std::vector<BeardPiece> pieces_;
    std::vector<BeardJunction> junctions_;
    // The union of the pieces' boxes and the junctions' single-block boxes (Beardifier.affectedBox): a block outside it is
    // not touched, and the sample is 0 without any kernel work.
    int x0_ = 0, y0_ = 0, z0_ = 0, x1_ = -1, y1_ = -1, z1_ = -1;
};

// The beardifier of the chunk the calling thread is generating (null outside a chunk's fill).
void setThreadBeardifier(const Beardifier* beard);
[[nodiscard]] const Beardifier* threadBeardifier();

// The structures' beardifiers, by chunk: the generator asks this before it fills a chunk. Installed by whoever owns the
// buildings (world/structures.hpp), which is not something the generator knows about.
using BeardProvider = std::function<std::shared_ptr<const Beardifier>(int chunkX, int chunkZ)>;
[[nodiscard]] int setBeardProvider(BeardProvider provider);  // returns a token for clearBeardProvider
void clearBeardProvider(int token);
// The provider now in force (null when none); the generator keeps no copy of its own.
[[nodiscard]] std::shared_ptr<const BeardProvider> beardProvider();

}  // namespace falcon::worldgen
