// LakeFeature (the lake of lava_lava): a pool of lava or water in a hollow of ellipsoids, written into the ground it
// fits. The shape of the mask it draws, and the ice a cold biome puts on its water, are in placeLake's comment below.

#include "feature_kinds_internal.hpp"

#include <optional>

namespace falcon {
namespace features {

// ---------------------------------------------------------------------------------------------------------------
// LakeFeature (lake_lava): a pool of lava in a hollow of ellipsoids. The lake is drawn as a 16 x 16 x 8 mask of
// ellipsoid interiors, its shell replaced by the fluid (below the middle) and air (above), the wall of the shell made
// of the barrier block where the rock is, and its water surface frozen in a cold biome.
bool placeLake(Context& context, const nlohmann::json& config, int x, int y, int z) {
    if (y <= context.bounds.minY + 4) return false;
    const int baseX = x - 8, baseY = y - 4, baseZ = z - 8;
    const auto fluidJson = config.find("fluid");
    if (fluidJson == config.end()) return false;
    const Block fluid = stateOf(*fluidJson, context.registry, context.random);
    if (fluid == Block::Air) return false;
    const auto barrierJson = config.find("barrier");
    const Block barrier = barrierJson == config.end() ? Block::Air : stateOf(*barrierJson, context.registry, context.random);
    std::optional<BlockPredicate> canPlaceFeature, canReplaceWithAirOrFluid, canReplaceWithBarrier;
    if (const auto p = config.find("can_place_feature"); p != config.end()) canPlaceFeature = parsePredicate(*p);
    if (const auto p = config.find("can_replace_with_air_or_fluid"); p != config.end()) canReplaceWithAirOrFluid = parsePredicate(*p);
    if (const auto p = config.find("can_replace_with_barrier"); p != config.end()) canReplaceWithBarrier = parsePredicate(*p);

    bool mask[16 * 16 * 8] = {};
    const int count = context.random.nextInt(4) + 4;
    for (int i = 0; i < count; ++i) {
        const double sx = context.random.nextDouble() * 6.0 + 3.0;
        const double sy = context.random.nextDouble() * 4.0 + 2.0;
        const double sz = context.random.nextDouble() * 6.0 + 3.0;
        const double cx = context.random.nextDouble() * (16.0 - sx - 2.0) + 1.0 + sx / 2.0;
        const double cy = context.random.nextDouble() * (8.0 - sy - 4.0) + 2.0 + sy / 2.0;
        const double cz = context.random.nextDouble() * (16.0 - sz - 2.0) + 1.0 + sz / 2.0;
        for (int lx = 1; lx < 15; ++lx) {
            for (int lz = 1; lz < 15; ++lz) {
                for (int ly = 1; ly < 7; ++ly) {
                    const double nx = (static_cast<double>(lx) - cx) / (sx / 2.0);
                    const double ny = (static_cast<double>(ly) - cy) / (sy / 2.0);
                    const double nz = (static_cast<double>(lz) - cz) / (sz / 2.0);
                    if (nx * nx + ny * ny + nz * nz < 1.0) mask[(lx * 16 + lz) * 8 + ly] = true;
                }
            }
        }
    }
    // The shell check: a cell outside the mask only counts if a masked cell is next to it.
    const auto nearLake = [&](int lx, int ly, int lz) {
        return (lx < 15 && mask[((lx + 1) * 16 + lz) * 8 + ly]) || (lx > 0 && mask[((lx - 1) * 16 + lz) * 8 + ly]) ||
               (lz < 15 && mask[(lx * 16 + lz + 1) * 8 + ly]) || (lz > 0 && mask[(lx * 16 + lz - 1) * 8 + ly]) ||
               (ly < 7 && mask[(lx * 16 + lz) * 8 + ly + 1]) || (ly > 0 && mask[(lx * 16 + lz) * 8 + ly - 1]);
    };
    const auto isSolid = [&](int px, int py, int pz) { return context.registry.state(context.world.get(px, py, pz)).has(kStateFullCollision); };
    const auto isLiquid = [&](Block block) {
        const StateInfo& info = context.registry.state(block);
        return info.has(kStateWater) || info.has(kStateLava);
    };
    // The shell may not sit in a liquid above the lake or in open air below it, nor over a block the feature may not be on.
    for (int lx = 0; lx < 16; ++lx) {
        for (int lz = 0; lz < 16; ++lz) {
            for (int ly = 0; ly < 8; ++ly) {
                if (mask[(lx * 16 + lz) * 8 + ly] || !nearLake(lx, ly, lz)) continue;
                const int px = baseX + lx, py = baseY + ly, pz = baseZ + lz;
                const Block here = context.world.get(px, py, pz);
                if (ly >= 4 && isLiquid(here)) return false;
                if (ly < 4 && !isSolid(px, py, pz) && !sameBlock(context.registry, here, fluid)) return false;
                if (canPlaceFeature && !testPredicate(*canPlaceFeature, context, px, py, pz)) return false;
            }
        }
    }
    // The fluid below the middle and air above it, then the barrier wall where the rock is.
    for (int lx = 0; lx < 16; ++lx) {
        for (int lz = 0; lz < 16; ++lz) {
            for (int ly = 0; ly < 8; ++ly) {
                if (!mask[(lx * 16 + lz) * 8 + ly]) continue;
                const int px = baseX + lx, py = baseY + ly, pz = baseZ + lz;
                if (canReplaceWithAirOrFluid && !testPredicate(*canReplaceWithAirOrFluid, context, px, py, pz)) continue;
                context.world.set(px, py, pz, ly >= 4 ? Block::Air : fluid);
            }
        }
    }
    if (barrier != Block::Air) {
        for (int lx = 0; lx < 16; ++lx) {
            for (int lz = 0; lz < 16; ++lz) {
                for (int ly = 0; ly < 8; ++ly) {
                    if (mask[(lx * 16 + lz) * 8 + ly] || !nearLake(lx, ly, lz)) continue;
                    if (ly >= 4 && context.random.nextInt(2) == 0) continue;
                    const int px = baseX + lx, py = baseY + ly, pz = baseZ + lz;
                    if (!isSolid(px, py, pz)) continue;
                    if (canReplaceWithBarrier && !testPredicate(*canReplaceWithBarrier, context, px, py, pz)) continue;
                    context.world.set(px, py, pz, barrier);
                }
            }
        }
    }
    // A water lake freezes over in a cold biome.
    const StateInfo& fluidInfo = context.registry.state(fluid);
    if (fluidInfo.has(kStateWater)) {
        const Block ice = blockNamed(context, "minecraft:ice");
        for (int lx = 0; lx < 16; ++lx) {
            for (int lz = 0; lz < 16; ++lz) {
                const int px = baseX + lx, py = baseY + 4, pz = baseZ + lz;
                const worldgen::BiomeId biome = context.world.biomeAt(px, py, pz);
                if (biome >= context.generator.biomes().size()) continue;
                float temperature = context.generator.biomes().info(biome).temperature;
                if (py > kSeaLevel + 17) temperature -= (static_cast<float>(py) - (kSeaLevel + 17)) * 0.00125f;
                if (!(temperature < 0.15f)) continue;  // Biome.warmEnoughToRain is the other way round
                if (!isLiquid(context.world.get(px, py, pz))) continue;
                if (ice != Block::Air) context.world.set(px, py, pz, ice);
            }
        }
    }
    return true;
}

}  // namespace features
}  // namespace falcon
