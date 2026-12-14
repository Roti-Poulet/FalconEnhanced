// The aquifer's own decisions, cell by cell (a development tool, not part of the game).
//
// A block whose density is <= 0 is not stone: the aquifer decides water, lava or air for it from the four aquifer cells
// nearest to it, and each cell's status comes from the floodedness noise read at that cell's centre. When Falcon and the
// game disagree about the fluid of a block (but not about whether the block is stone), one of these has to be wrong:
//
//   S <quart x> <quart z> <level>   the preliminary surface level of a quart column (the other input of a cell's status)
//   C <gx> <gy> <gz> <cx> <cy> <cz> <level> <type> <floodedness at the centre>
//
// The cell grid, the centres and the calls are those of Aquifer$NoiseBasedAquifer (javap -c -p -constants on the 26.3
// jar's net/minecraft/world/level/levelgen/Aquifer$NoiseBasedAquifer), so a line can be read next to the bytecode that
// made it. `--cells` prints one line per cell of the chunk's grid, `--column x,z` the same for one chunk column with the
// four nearest cells each block sees, `--quart` only the surface-level table.
//
// This is how the fluid in a cave was found not to be the aquifer's own business: the carvers ask computeSubstance() with
// a density of 0.0 and a null (stone) means "leave the block as the fill made it" (see worldgen/underground.hpp).
//
//   falcon_aquifer_probe --data <folder with data/> [--seed 12345] --chunk cx,cz [--cells | --column x,z | --quart]
#include "falcon/assets/asset_locator.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/worldgen/aquifer.hpp"
#include "falcon/worldgen/java_math.hpp"
#include "falcon/worldgen/noise_router.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

using namespace falcon::worldgen;

namespace {

const char* typeName(Fluid f) { return f == Fluid::Water ? "water" : f == Fluid::Lava ? "lava" : "air"; }

}  // namespace

int main(int argc, char** argv) {
    std::filesystem::path dataDir;
    std::int64_t seed = 12345;
    int chunkX = 0, chunkZ = 0;
    int colX = -1, colZ = -1;
    bool cells = false, quartOnly = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--data" && i + 1 < argc) dataDir = argv[++i];
        else if (a == "--seed" && i + 1 < argc) seed = std::strtoll(argv[++i], nullptr, 10);
        else if (a == "--chunk" && i + 1 < argc) std::sscanf(argv[++i], "%d,%d", &chunkX, &chunkZ);
        else if (a == "--column" && i + 1 < argc) std::sscanf(argv[++i], "%d,%d", &colX, &colZ);
        else if (a == "--cells") cells = true;
        else if (a == "--quart") quartOnly = true;
        else {
            std::fputs("usage: falcon_aquifer_probe --data <folder> --chunk cx,cz [--seed n] [--cells|--column x,z|--quart]\n", stderr);
            return 2;
        }
    }
    if (dataDir.empty()) {
        std::fputs("--data <the folder holding data/> is required\n", stderr);
        return 2;
    }

    std::string error;
    const auto router = NoiseRouter::create(dataDir / "data" / "minecraft" / "worldgen", seed, error, "minecraft:overworld");
    if (!router) {
        std::fprintf(stderr, "router: %s\n", error.c_str());
        return 2;
    }
    const auto shared = AquiferShared::create(*router, error);
    if (!shared) {
        std::fprintf(stderr, "aquifer: %s\n", error.c_str());
        return 2;
    }
    Aquifer aquifer(*shared);

    // The grid window, exactly as Aquifer::begin computes it.
    const int minY = router->settings().minY, height = router->settings().height;
    const int minBlockX = chunkX * 16, minBlockZ = chunkZ * 16;
    const int minGX = (minBlockX - 5) >> 4, maxGX = ((minBlockX + 15 - 5) >> 4) + 1;
    const int minGZ = (minBlockZ - 5) >> 4, maxGZ = ((minBlockZ + 15 - 5) >> 4) + 1;
    const int minGY = floorDiv(minY + 1, 12) - 1, maxGY = floorDiv(minY + height - 1 + 1, 12) + 1;

    // The surface levels the cells' statuses read: every quart column the chunk's cells can reach (a centre is up to 9
    // blocks inside its cell, and computeFluid looks up to 3 chunks away). Rounded out to a fixed window so the same
    // range can be printed again by the Java oracle.
    const int qLoX = ((minGX << 4) - 96) >> 2, qHiX = (((maxGX << 4) + 9) + 96) >> 2;
    const int qLoZ = ((minGZ << 4) - 96) >> 2, qHiZ = (((maxGZ << 4) + 9) + 96) >> 2;
    if (cells || quartOnly) {
        for (int qz = qLoZ; qz <= qHiZ; ++qz) {
            for (int qx = qLoX; qx <= qHiX; ++qx) std::printf("S %d %d %d\n", qx, qz, shared->surfaceLevelAt(qx * 4, qz * 4));
        }
    }
    if (quartOnly) return 0;

    aquifer.begin(chunkX, chunkZ);
    if (cells) {
        for (int gy = minGY; gy <= maxGY; ++gy) {
            for (int gz = minGZ; gz <= maxGZ; ++gz) {
                for (int gx = minGX; gx <= maxGX; ++gx) {
                    const Aquifer::Center c = aquifer.cellCenter(gx, gy, gz);
                    const FluidStatus s = aquifer.cellStatus(gx, gy, gz);
                    const double flooded = static_cast<double>(router->aquiferFluidLevelFloodedness().compute(c.x, c.y, c.z));
                    std::printf("C %d %d %d %d %d %d %d %s %.9f\n", gx, gy, gz, c.x, c.y, c.z, s.level, typeName(s.type), flooded);
                }
            }
        }
        return 0;
    }

    // One chunk column: for every block whose density is <= 0, the four nearest cells the aquifer picks.
    if (colX < 0) colX = 8;
    if (colZ < 0) colZ = 8;
    const std::vector<float> density = router->finalDensityVolume(chunkX, chunkZ);
    const int wx = minBlockX + colX, wz = minBlockZ + colZ;
    std::printf("# column %d,%d of chunk %d,%d (world %d,%d), density <= 0 only\n", colX, colZ, chunkX, chunkZ, wx, wz);
    for (int y = minY + height - 1; y >= minY; --y) {
        const double d = static_cast<double>(density[static_cast<std::size_t>(y - minY) + static_cast<std::size_t>(height) * (static_cast<std::size_t>(colX) + 16u * static_cast<std::size_t>(colZ))]);
        if (d > 0.0) continue;
        const int gx = (wx - 5) >> 4, gy = floorDiv(y + 1, 12), gz = (wz - 5) >> 4;
        struct Near {
            int dist, gx, gy, gz, cx, cy, cz, level;
            const char* type;
        };
        // The game's four-slot insertion (Aquifer$NoiseBasedAquifer.computeSubstance): a cell at the same distance as the
        // nearest pushes it down, so the later cell of a tie is the nearer one.
        Near found[4];
        int dists[4] = {INT32_MAX, INT32_MAX, INT32_MAX, INT32_MAX};
        for (int dx = 0; dx <= 1; ++dx) {
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dz = 0; dz <= 1; ++dz) {
                    const Aquifer::Center c = aquifer.cellCenter(gx + dx, gy + dy, gz + dz);
                    const FluidStatus s = aquifer.cellStatus(gx + dx, gy + dy, gz + dz);
                    const int ex = c.x - wx, ey = c.y - y, ez = c.z - wz;
                    const int dist = ex * ex + ey * ey + ez * ez;
                    const Near n{dist, gx + dx, gy + dy, gz + dz, c.x, c.y, c.z, s.level, typeName(s.type)};
                    int slot = -1;
                    for (int k = 0; k < 4; ++k) {
                        if (dist <= dists[k]) { slot = k; break; }  // <= : a tie goes in front of the equal one
                    }
                    if (slot < 0) continue;
                    for (int k = 3; k > slot; --k) { found[k] = found[k - 1]; dists[k] = dists[k - 1]; }
                    found[slot] = n;
                    dists[slot] = dist;
                }
            }
        }
        const Aquifer::Substance sub = aquifer.computeSubstance(wx, y, wz, d);
        std::printf("y %5d density %+9.6f -> %s   nearest:", y, d, sub == Aquifer::Substance::Water ? "water" : sub == Aquifer::Substance::Lava ? "lava" : sub == Aquifer::Substance::Air ? "air" : "stone");
        for (int k = 0; k < 4; ++k) {
            const Near& n = found[static_cast<std::size_t>(k)];
            std::printf("  [d2 %4d cell %d,%d,%d centre %d,%d,%d level %d %s flood %+.4f]", n.dist, n.gx, n.gy, n.gz, n.cx, n.cy, n.cz, n.level, n.type,
                        static_cast<double>(router->aquiferFluidLevelFloodedness().compute(n.cx, n.cy, n.cz)));
        }
        std::printf("\n");
    }
    return 0;
}
