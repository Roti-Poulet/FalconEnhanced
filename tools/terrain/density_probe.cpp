// One column of the Overworld's density function, term by term (a development tool, not part of the game).
//
// Where a block is stone or air is decided in overworld/final_density.json: below the `range_choice` threshold the
// density is the terrain (`min(sloped_cheese, entrances * 5)`), above it are the caves
// (`min(min(4 * cave_layer^2 + clamps, entrances), spaghetti_2d + spaghetti_roughness)`, floored by `pillars`), and
// the result is squeezed, min'ed with the noodles and added to the beardifier. A block is air when that final density
// is <= 0. This prints the final density the fill sees (the volume path: exactly what NoiseBasedChunkGenerator.doFill
// receives) next to the value of every sub-term (the point path), so a "the game has air here and we have stone" can be
// read as "this term crossed zero, or did not".
//
//   falcon_density_probe --data <folder with data/> [--seed 12345] --chunk <cx>,<cz> --column <x>,<z> [--y -60,10]
//
// --column is chunk-local (0..15). The noises are printed where the tree reads them (a noise's xz_scale and y_scale
// applied to the block position), so they can be checked against the game's own NormalNoise one for one.
#include "falcon/assets/asset_locator.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/worldgen/noise_router.hpp"
#include "falcon/worldgen/random_state.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace {

[[nodiscard]] float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

}  // namespace

int main(int argc, char** argv) {
    std::filesystem::path dataDir;
    std::int64_t seed = 12345;
    int chunkX = 0, chunkZ = 0;
    int colX = 0, colZ = 0;
    int yLo = -64, yHi = 63;
    bool everyBlock = true;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--data" && i + 1 < argc) dataDir = argv[++i];
        else if (a == "--seed" && i + 1 < argc) seed = std::strtoll(argv[++i], nullptr, 10);
        else if (a == "--chunk" && i + 1 < argc) std::sscanf(argv[++i], "%d,%d", &chunkX, &chunkZ);
        else if (a == "--column" && i + 1 < argc) std::sscanf(argv[++i], "%d,%d", &colX, &colZ);
        else if (a == "--y" && i + 1 < argc) std::sscanf(argv[++i], "%d,%d", &yLo, &yHi);
        else if (a == "--corners") everyBlock = false;
        else {
            std::fputs("usage: falcon_density_probe --data <folder> --chunk cx,cz --column x,z [--seed n] [--y lo,hi] [--corners]\n", stderr);
            return 2;
        }
    }
    if (dataDir.empty()) {
        std::fputs("--data <the folder holding data/> is required\n", stderr);
        return 2;
    }

    std::string error;
    const std::filesystem::path worldgenDir = dataDir / "data" / "minecraft" / "worldgen";
    const std::vector<std::string> extras = {"minecraft:overworld/sloped_cheese",
                                             "minecraft:overworld/caves/entrances",
                                             "minecraft:overworld/caves/spaghetti_2d",
                                             "minecraft:overworld/caves/spaghetti_roughness_function",
                                             "minecraft:overworld/caves/pillars",
                                             "minecraft:overworld/caves/noodle",
                                             "minecraft:overworld/offset",
                                             "minecraft:overworld/factor",
                                             "minecraft:overworld/base_3d_noise",
                                             "minecraft:overworld/preliminary_surface_level",
                                             "minecraft:overworld/erosion",
                                             "minecraft:overworld/depth"};
    const auto router = falcon::worldgen::NoiseRouter::create(worldgenDir, seed, error, "minecraft:overworld", extras);
    if (!router) {
        std::fprintf(stderr, "router: %s\n", error.c_str());
        return 2;
    }
    const auto state = router->randomState();
    struct Named {
        const char* key;
        const falcon::worldgen::NormalNoise* noise;
    };
    // Every noise the cave side of final_density reads, at the scale the JSON gives it (see printNoise below).
    std::vector<Named> noises;
    for (const char* key : {"minecraft:cave_cheese", "minecraft:cave_layer", "minecraft:cave_entrance", "minecraft:spaghetti_roughness",
                            "minecraft:spaghetti_roughness_modulator", "minecraft:spaghetti_3d_1", "minecraft:spaghetti_3d_2",
                            "minecraft:spaghetti_3d_rarity", "minecraft:spaghetti_3d_thickness", "minecraft:spaghetti_2d_elevation",
                            "minecraft:aquifer_fluid_level_floodedness", "minecraft:aquifer_fluid_level_spread"}) {
        const falcon::worldgen::NormalNoise* n = state->noise(key, error);
        if (n == nullptr) {
            std::fprintf(stderr, "noise %s: %s\n", key, error.c_str());
            return 2;
        }
        noises.push_back({key, n});
    }
    const falcon::worldgen::NormalNoise* cheese = noises[0].noise;
    const falcon::worldgen::NormalNoise* layer = noises[1].noise;
    const falcon::worldgen::NormalNoise* spag3d1 = noises[5].noise;
    const falcon::worldgen::NormalNoise* spag3d2 = noises[6].noise;
    const falcon::worldgen::NormalNoise* spag3dRarity = noises[7].noise;

    const auto fn = [&](const char* ref) { return router->function(ref); };
    const falcon::worldgen::DensityFunction sloped = fn("minecraft:overworld/sloped_cheese");
    const falcon::worldgen::DensityFunction entrances = fn("minecraft:overworld/caves/entrances");
    const falcon::worldgen::DensityFunction spag2d = fn("minecraft:overworld/caves/spaghetti_2d");
    const falcon::worldgen::DensityFunction roughness = fn("minecraft:overworld/caves/spaghetti_roughness_function");
    const falcon::worldgen::DensityFunction pillars = fn("minecraft:overworld/caves/pillars");
    const falcon::worldgen::DensityFunction noodle = fn("minecraft:overworld/caves/noodle");
    const falcon::worldgen::DensityFunction offset = fn("minecraft:overworld/offset");
    const falcon::worldgen::DensityFunction factor = fn("minecraft:overworld/factor");
    const falcon::worldgen::DensityFunction base = fn("minecraft:overworld/base_3d_noise");
    const falcon::worldgen::DensityFunction prelim = fn("minecraft:overworld/preliminary_surface_level");

    const std::vector<float> volume = router->finalDensityVolume(chunkX, chunkZ);
    const int height = router->settings().height, minY = router->settings().minY;
    const std::size_t off = static_cast<std::size_t>(height) * (static_cast<std::size_t>(colX) + 16u * static_cast<std::size_t>(colZ));
    const int wx = chunkX * 16 + colX, wz = chunkZ * 16 + colZ;
    yHi = std::min(yHi, minY + height - 1);
    yLo = std::max(yLo, minY);

    std::printf("chunk %d,%d  column local %d,%d (world %d,%d)   preliminary surface level %d\n", chunkX, chunkZ, colX, colZ, wx, wz,
                static_cast<int>(std::floor(prelim.compute(wx, 0, wz))));
    const int step = everyBlock ? 1 : 8;
    for (int y = yHi; y >= yLo; y -= step) {
        const float fv = volume[off + static_cast<std::size_t>(y - minY)];
        const float fp = router->finalDensity().compute(wx, y, wz);
        const float s = sloped.compute(wx, y, wz);
        const float e = entrances.compute(wx, y, wz);
        const float sp = spag2d.compute(wx, y, wz);
        const float rg = roughness.compute(wx, y, wz);
        const float nl = noodle.compute(wx, y, wz);
        const float pl = pillars.compute(wx, y, wz);
        // cave_cheese reads the noise at (x, y * 2/3, z); cave_layer at (x, y * 8, z).
        const float ch = cheese->get(static_cast<double>(wx), static_cast<double>(y) * 0.6666666666666666, static_cast<double>(wz));
        const float ly = layer->get(static_cast<double>(wx), static_cast<double>(y) * 8.0, static_cast<double>(wz));
        // The three operands of when_out_of_range and the min/max that combines them.
        const float cheeseTerm = 4.0f * ly * ly + clampf(ch + 0.27f, -1.0f, 1.0f) + clampf(1.5f - 0.64f * s, 0.0f, 0.5f);
        const float spagSum = sp + rg;
        const float pillarsChoice = (pl >= -1000000.0f && pl < 0.03f) ? -1000000.0f : pl;
        const float whenOut = std::max(std::min(std::min(cheeseTerm, e), spagSum), pillarsChoice);
        std::printf("%5d final %+9.6f (vol) %+9.6f (pt)   sloped %+9.4f  cheese %+8.4f (4L2 %+7.4f, clamp(C+0.27) %+7.4f)  entrances %+8.4f  "
                    "spagSum %+8.4f  whenOut %+8.4f  noodle %+8.4f  (when_in would be %+8.4f)\n",
                    y, fv, fp, s, cheeseTerm, 4.0f * ly * ly, clampf(ch + 0.27f, -1.0f, 1.0f), e, spagSum, whenOut, nl, std::min(s, e * 5.0f));
        std::printf("      sloped_cheese: offset %+8.4f  factor %+8.4f  base_3d_noise %+8.4f\n", offset.compute(wx, y, wz), factor.compute(wx, y, wz),
                    base.compute(wx, y, wz));
        // spagSum's two halves, and the 2D spaghetti slab that decides spaghetti_2d.
        const float slabGrad = 8.0f + static_cast<float>(std::clamp(y, -64, 320) + 64) * (-48.0f / 384.0f);
        std::printf("      spaghetti_2d %+8.4f  roughness %+8.4f  | slab |elev*8 + y_gradient| %+8.4f  (elev*8 %+7.4f, y_gradient %+7.4f)\n", sp, rg,
                    std::fabs(8.0f * static_cast<float>(noises[9].noise->get(static_cast<double>(wx), 0.0, static_cast<double>(wz))) + slabGrad),
                    8.0f * static_cast<float>(noises[9].noise->get(static_cast<double>(wx), 0.0, static_cast<double>(wz))), slabGrad);
        // The 3D spaghetti: which of the four scales, and the shell test |a|,|b| near zero.
        const float rarity = spag3dRarity->get(static_cast<double>(wx) * 2.0, static_cast<double>(y), static_cast<double>(wz) * 2.0);
        const double selScale = rarity < -0.5f ? 1.3333333333333333 : rarity < 0.0f ? 1.0 : rarity < 0.5f ? 0.6666666666666666 : 0.5;
        const double selMul = rarity < -0.5f ? 0.75 : rarity < 0.0f ? 1.0 : rarity < 0.5f ? 1.5 : 2.0;
        const float a3 = static_cast<float>(selMul) * spag3d1->get(static_cast<double>(wx) * selScale, static_cast<double>(y) * selScale, static_cast<double>(wz) * selScale);
        const float b3 = static_cast<float>(selMul) * spag3d2->get(static_cast<double>(wx) * selScale, static_cast<double>(y) * selScale, static_cast<double>(wz) * selScale);
        const float thick3d = noises[8].noise->get(wx, y, wz);
        std::printf("      3d: scale %.3f  a %+7.4f  b %+7.4f  thickness %+7.4f -> max(|a|,|b|) - 0.0765 - 0.0115t = %+8.4f\n", selScale, a3, b3, thick3d,
                    std::max(std::fabs(a3), std::fabs(b3)) - 0.011500001f * thick3d - 0.0765f);
        std::printf("      aquarium: erosion %+8.4f  depth %+8.4f  exclusion %+8.4f  floodedness %+8.4f  surface level %+8.4f\n",
                    router->erosion().compute(wx, y, wz), router->depth().compute(wx, y, wz), static_cast<double>(router->aquiferExclusion().compute(wx, y, wz)),
                    static_cast<double>(router->aquiferFluidLevelFloodedness().compute(wx, y, wz)), static_cast<double>(router->aquiferSurfaceLevel().compute(wx & ~3, 0, wz & ~3)));
    }
    return 0;
}
