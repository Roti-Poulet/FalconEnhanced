#include "falcon/worldgen/java_random.hpp"

#include <limits>

namespace falcon::worldgen {
namespace {

constexpr std::uint64_t kMask = (std::uint64_t{1} << 48) - 1;
constexpr std::uint64_t kMultiplier = 25214903917ULL;
constexpr std::uint64_t kIncrement = 11;

std::uint64_t wrappingMul(std::int64_t a, std::int64_t b) {
    return static_cast<std::uint64_t>(a) * static_cast<std::uint64_t>(b);
}

}  // namespace

void JavaRandom::setSeed(std::int64_t seed) { seed_ = (static_cast<std::uint64_t>(seed) ^ kMultiplier) & kMask; }

void JavaRandom::setLargeFeatureSeed(std::int64_t seed, int x, int z) {
    setSeed(seed);
    const std::int64_t a = nextLong();
    const std::int64_t b = nextLong();
    // (long)x * a ^ (long)z * b ^ seed, as WorldgenRandom.setLargeFeatureSeed writes it.
    setSeed(static_cast<std::int64_t>(wrappingMul(x, a) ^ wrappingMul(z, b) ^ static_cast<std::uint64_t>(seed)));
}

void JavaRandom::setLargeFeatureWithSalt(std::int64_t seed, int x, int z, int salt) {
    const std::uint64_t sum = static_cast<std::uint64_t>(seed) + wrappingMul(x, 341873128712LL) + wrappingMul(z, 132897987541LL) +
                              static_cast<std::uint64_t>(static_cast<std::int64_t>(salt));
    setSeed(static_cast<std::int64_t>(sum));
}

std::int32_t JavaRandom::next(int bits) {
    seed_ = (seed_ * kMultiplier + kIncrement) & kMask;
    return static_cast<std::int32_t>(seed_ >> (48 - bits));
}

std::int32_t JavaRandom::nextInt(int bound) {
    if (bound <= 0) return 0;
    if ((bound & -bound) == bound) {  // (a power of two: the top bits of one draw)
        return static_cast<std::int32_t>((static_cast<std::int64_t>(bound) * static_cast<std::int64_t>(next(31))) >> 31);
    }
    std::int32_t bits = 0, value = 0;
    do {
        bits = next(31);
        value = bits % bound;
    } while (bits - value + (bound - 1) < 0);
    return value;
}

std::int64_t JavaRandom::nextLong() {
    const std::int64_t high = next(32);
    const std::int64_t low = next(32);
    return static_cast<std::int64_t>((static_cast<std::uint64_t>(high) << 32) + static_cast<std::uint64_t>(low));
}

float JavaRandom::nextFloat() {
    // next(24) / (float)(1 << 24), as BitRandomSource.nextFloat gives it.
    return static_cast<float>(next(24)) / 16777216.0f;
}

double JavaRandom::nextDouble() {
    const std::int64_t high = next(26);
    const std::int64_t low = next(27);
    return static_cast<double>((high << 27) + low) / 9007199254740992.0;  // (2^53)
}

}  // namespace falcon::worldgen
