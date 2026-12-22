#include "falcon/worldgen/lod_trees.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace falcon::worldgen {
namespace {

std::uint64_t mix64(std::uint64_t z) {
    z += 0x9E3779B97F4A7C15ULL;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

std::uint64_t columnHash(std::int64_t seed, int x, int z, std::uint64_t salt) {
    return mix64(static_cast<std::uint64_t>(seed) ^ mix64(static_cast<std::uint64_t>(static_cast<std::int64_t>(x)) * 0x9E3779B97F4A7C15ULL ^
                                                          static_cast<std::uint64_t>(static_cast<std::int64_t>(z)) * 0xC2B2AE3D27D4EB4FULL ^ salt));
}

double unit(std::uint64_t h) { return static_cast<double>(h >> 11) * (1.0 / 9007199254740992.0); }

std::uint64_t rnd(std::uint64_t& state, int bound) {
    state = mix64(state);
    return (state >> 33) % static_cast<std::uint64_t>(bound);
}

}  // namespace

bool lodTreeUnbeaten(std::int64_t seed, int x, int z, double u) {
    for (int dz = -2; dz <= 2; ++dz) {
        for (int dx = -2; dx <= 2; ++dx) {
            if ((dx != 0 || dz != 0) && unit(columnHash(seed, x + dx, z + dz, 0x33)) < u) return false;
        }
    }
    return true;
}

bool lodTreeCandidate(std::int64_t seed, int x, int z, double& u, std::uint64_t& h) {
    u = lodTreeChance(seed, x, z, h);
    return lodTreeUnbeaten(seed, x, z, u);
}

std::uint64_t lodTreeHash(std::int64_t seed, int x, int z) { return columnHash(seed, x, z, 0x33); }

double lodTreeUnit(std::uint64_t h) { return unit(h); }

double lodTreeChance(std::int64_t seed, int x, int z, std::uint64_t& h) {
    h = lodTreeHash(seed, x, z);
    return lodTreeUnit(h);
}

float lodTreeCoverage(float perChunk) { return std::min(0.92f, perChunk * 21.0f / 256.0f); }

std::uint8_t lodTreeKind(std::uint64_t h, const int kinds[3]) {
    const int kind = kinds[(h >> 40) % 3];
    return kind <= 0 || kind > 7 ? kLodTreeNone : static_cast<std::uint8_t>(kind);
}

int lodTreeCrownRadius(std::uint8_t kind) {
    switch (kind) {
        case 2: return 3;          // spruce: the cone's widest layer
        case 3: return 4;          // acacia: the flat table reaches four blocks
        case 4: case 6: return 3;  // jungle and dark oak: the wide crowns
        default: return 2;
    }
}

namespace {

// The trunk of a tree, in blocks of log: the shape the LOD forest draws, which is this client's own approximation of a tree, not the game's trunk
// (world/feature_tree.cpp).
int trunkHeight(std::uint64_t& state, std::uint8_t kind) {
    switch (kind) {
        case 1: return 5 + static_cast<int>(rnd(state, 3));
        case 2: return 6 + static_cast<int>(rnd(state, 4));
        case 3: return 5 + static_cast<int>(rnd(state, 3));
        case 4: return 8 + static_cast<int>(rnd(state, 6));
        case 5: return 5 + static_cast<int>(rnd(state, 2));
        case 6: return 6 + static_cast<int>(rnd(state, 3));
        default: return 4 + static_cast<int>(rnd(state, 3));
    }
}

}  // namespace

int lodTreeTop(std::uint8_t kind, std::uint64_t h) {
    // The highest leaves (one layer over the trunk), above the ground: the trunk's blocks as the decoration draws them, plus one.
    std::uint64_t state = mix64(h);
    return trunkHeight(state, kind) + 1;
}

int lodTreeCrown(std::uint8_t kind, std::uint64_t h, LodCrownColumn* out, int capacity) {
    // The crown of the LOD forest's own tree, from the tree's hash: round blobs laid layer by layer. The chunks' trees are the game's own now (world/feature_tree.cpp)
    // and do not stand at these hashes; a distant forest is a scatter of crowns of the right size and density, not the trees of the chunks. A layer is `depth` layers
    // under the highest one, and (dx, dz) its place from the trunk.
    std::uint64_t state = mix64(h);
    const int top = trunkHeight(state, kind);
    const int highest = top + 1;  // the y of the highest leaf layer, above the ground
    int lo[17][17], hi[17][17];
    for (auto& row : lo) for (int& v : row) v = 99;
    for (auto& row : hi) for (int& v : row) v = -1;
    const auto leaf = [&](int dx, int dz, int y) {  // y is the layer above the ground
        const int depth = highest - y;
        if (depth < 0 || std::abs(dx) > 8 || std::abs(dz) > 8) return;
        const int i = dx + 8, j = dz + 8;
        lo[j][i] = std::min(lo[j][i], depth);
        hi[j][i] = std::max(hi[j][i], depth);
    };
    // A blob of leaves of radius r round the trunk at layer y; its corners are left out by chance (every other one: rnd(2) == 0).
    const auto blob = [&](int y, int r) {
        for (int dz = -r; dz <= r; ++dz) {
            for (int dx = -r; dx <= r; ++dx) {
                if (std::abs(dx) == r && std::abs(dz) == r && (r == 1 || rnd(state, 2) == 0)) continue;
                leaf(dx, dz, y);
            }
        }
    };
    if (kind == 2) {  // spruce: a cone, a layer narrower going up, its layer 0 of |dx| + |dz| <= r + 1 for r > 1
        for (int y = highest; y >= 4; --y) {
            const int k = highest - y;
            const int r = k == 0 ? 0 : std::min(3, (k + 1) / 2);
            for (int dz = -r; dz <= r; ++dz) {
                for (int dx = -r; dx <= r; ++dx) {
                    if (std::abs(dx) + std::abs(dz) > r + (r > 1 ? 1 : 0)) continue;
                    leaf(dx, dz, y);
                }
            }
        }
    } else if (kind == 3) {  // acacia: a flat table, a narrower layer over it (the decoration draws it from a bent trunk, four blocks to one side)
        static constexpr int kDir[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
        const int* d = kDir[rnd(state, 4)];
        (void)rnd(state, 2);  // (how far up the trunk bends; the table sits at the trunk's top, four blocks to the bend's side)
        const int cx = d[0] * 2, cz = d[1] * 2;
        for (int dz = -4; dz <= 4; ++dz) {
            for (int dx = -4; dx <= 4; ++dx) {
                if (std::abs(dx) + std::abs(dz) > 4 || (std::abs(dx) == 3 && std::abs(dz) == 3)) continue;
                leaf(cx + dx, cz + dz, top);
            }
        }
        for (int dz = -2; dz <= 2; ++dz) {
            for (int dx = -2; dx <= 2; ++dx) {
                if (std::abs(dx) + std::abs(dz) > 3) continue;
                leaf(cx + dx, cz + dz, highest);
            }
        }
    } else if (kind == 4 || kind == 5 || kind == 6) {  // jungle, cherry, dark oak: a wide blob, its middle over the trunk
        blob(top - 2, 2);
        blob(top - 1, 3);
        blob(top, 3);
        blob(highest, 2);
    } else {  // oak and birch: a round crown of two and one, the corners of the wide layers left out at random
        blob(top - 2, 2);
        blob(top - 1, 2);
        blob(top, 1);
        blob(highest, 1);
    }
    int n = 0;
    for (int dz = -8; dz <= 8; ++dz) {
        for (int dx = -8; dx <= 8; ++dx) {
            if (hi[dz + 8][dx + 8] < 0) continue;
            if (n >= capacity) return n;
            out[n++] = {static_cast<std::int8_t>(dx), static_cast<std::int8_t>(dz), static_cast<std::int8_t>(lo[dz + 8][dx + 8]), static_cast<std::int8_t>(hi[dz + 8][dx + 8])};
        }
    }
    return n;
}

}  // namespace falcon::worldgen
