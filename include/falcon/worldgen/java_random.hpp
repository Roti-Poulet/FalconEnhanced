#pragma once

// java.util.Random / LegacyRandomSource, exactly: a 48-bit linear congruential generator whose seed is mixed with a fixed
// multiplier when it is set. The game uses it for the placement of its structures (where a structure set's grid puts its
// buildings, and how often), and every one of those places is decided by this sequence, so a world's structures are only
// where the game's are if this matches to the bit:
//
//   RandomSpreadStructurePlacement.getPotentialStructureChunk -> WorldgenRandom.setLargeFeatureWithSalt
//   the frequency reduction methods                          -> WorldgenRandom.setLargeFeatureSeed / setLargeFeatureWithSalt
//   Structure.GenerationContext.makeRandom                    -> WorldgenRandom.setLargeFeatureSeed
//
// WorldgenRandom is a LegacyRandomSource whose setSeed writes the seed as it is given (its own setSeed cancels the
// multiplier). That is what `setLargeFeature*` produce here: the state is set to the value these functions compute, and the
// draws after it are the plain LCG.

#include <cstdint>

namespace falcon::worldgen {

class JavaRandom {
public:
    JavaRandom() = default;
    explicit JavaRandom(std::int64_t seed) { setSeed(seed); }

    // java.util.Random.setSeed: state = (seed ^ multiplier) & mask.
    void setSeed(std::int64_t seed);
    // WorldgenRandom.setLargeFeatureSeed(seed, x, z): the per-chunk seed of a structure (Structure.GenerationContext.makeRandom).
    void setLargeFeatureSeed(std::int64_t seed, int x, int z);
    // WorldgenRandom.setLargeFeatureWithSalt(seed, x, z, salt): the seed of one cell of a structure set's grid.
    void setLargeFeatureWithSalt(std::int64_t seed, int x, int z, int salt);

    // The next `bits` bits, as java's next() gives them (a signed int for 32 bits).
    std::int32_t next(int bits);
    [[nodiscard]] std::int32_t nextInt() { return next(32); }
    [[nodiscard]] std::int32_t nextInt(int bound);
    [[nodiscard]] std::int64_t nextLong();
    [[nodiscard]] bool nextBoolean() { return next(1) != 0; }  // java.util.Random.nextBoolean
    [[nodiscard]] float nextFloat();
    [[nodiscard]] double nextDouble();
    // Mth.randomBetweenInclusive: a number in [lo, hi].
    [[nodiscard]] std::int32_t nextIntBetweenInclusive(std::int32_t lo, std::int32_t hi) { return nextInt(hi - lo + 1) + lo; }

private:
    // The state, as an unsigned 48-bit value: the game's seed arithmetic is signed, the mask is not.
    std::uint64_t seed_ = 0;
};

}  // namespace falcon::worldgen
