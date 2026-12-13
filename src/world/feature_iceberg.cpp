// IcebergFeature: the two icebergs of a cold ocean (packed and snowy, or blue), as the IcebergShape that stacks the
// sections, smooths them and carves the bay. The comment below has the shape's rules and the order of the draws.

#include "feature_kinds_internal.hpp"

#include <algorithm>
#include <cmath>

namespace falcon {
namespace features {
namespace {

// ---------------------------------------------------------------------------------------------------------------
// IcebergFeature (26.3): the iceberg of a cold ocean, blue (`iceberg_blue`) or packed and snowy (`iceberg_packed`).
// The shape is a stack of horizontal sections whose radius shrinks with height (heightDependentRadiusRound for a
// round one, heightDependentRadiusEllipse for an ellipse), a smoothing pass that clears the rims, and a "cut out"
// pass that hollows a bay into one side from below.
//
// The draws are the game's, in the game's order and at the game's places: the two `nextDouble() > 0.7` choices, the
// angle, the height (with its own extra roll), the two radii, then one radius draw per block; the cut-out scan draws
// `nextInt(5)` on every step of its loop condition, and signedDistanceCircle draws a wobble every time it is asked.
// Math.sin/cos here are the platform's: the game's intrinsic may differ by one unit in the last place, which can only
// matter for a block exactly on an edge.

struct IcebergShape {
    IcebergShape(Context& context_, Block state_)
        : context(context_), state(state_), snowBlock(blockNamed(context_, "minecraft:snow_block")),
          snowLayer(blockNamed(context_, "minecraft:snow")), ice(blockNamed(context_, "minecraft:ice")),
          water(blockNamed(context_, "minecraft:water")), packedIce(blockNamed(context_, "minecraft:packed_ice")),
          blueIce(blockNamed(context_, "minecraft:blue_ice")) {}

    Context& context;
    Block state;  // the configured `state`
    Block snowBlock, snowLayer, ice, water, packedIce, blueIce;

    [[nodiscard]] bool is(Block a, Block b) const { return sameBlock(context.registry, a, b); }
    // IcebergFeature.isIcebergState
    [[nodiscard]] bool isIcebergState(Block block) const { return is(block, packedIce) || is(block, snowBlock) || is(block, blueIce); }
    [[nodiscard]] Block at(int x, int y, int z) const { return context.world.get(x, y, z); }
    void put(int x, int y, int z, Block block) { context.world.set(x, y, z, block); }

    // IcebergFeature.getEllipseC: the z radius of the top of the ellipse, four blocks narrower where the layer is
    // within three of the top.
    [[nodiscard]] static int getEllipseC(int a, int b, int c) {
        int d = c;
        if (a > 0 && b - a <= 3) d -= 4 - (b - a);
        return d;
    }

    // IcebergFeature.signedDistanceCircle. The game passes BlockPos.ZERO as the centre, so the offsets are x and z.
    [[nodiscard]] double signedDistanceCircle(int x, int z, int radius) const {
        const float f = 10.0f * worldgen::clampf(context.random.nextFloat(), 0.2f, 0.8f) / static_cast<float>(radius);
        return static_cast<double>(f) + std::pow(static_cast<double>(x), 2.0) + std::pow(static_cast<double>(z), 2.0) -
               std::pow(static_cast<double>(radius), 2.0);
    }

    // IcebergFeature.signedDistanceEllipse: negative inside the ellipse of radii rx (x) and rz (z), turned by `angle`.
    [[nodiscard]] static double signedDistanceEllipse(int x, int z, int centreX, int centreZ, int rx, int rz, double angle) {
        const double dx = static_cast<double>(x - centreX);
        const double dz = static_cast<double>(z - centreZ);
        const double a = (dx * std::cos(angle) - dz * std::sin(angle)) / static_cast<double>(rx);
        const double b = (dx * std::sin(angle) + dz * std::cos(angle)) / static_cast<double>(rz);
        return std::pow(a, 2.0) + std::pow(b, 2.0) - 1.0;
    }

    // IcebergFeature.heightDependentRadiusRound: the section radius at height y of an iceberg `height` tall, with a
    // random thinning near the top (and a second, sharper one for the tallest icebergs).
    [[nodiscard]] int heightDependentRadiusRound(int y, int height, int radius) const {
        const float f = 3.5f - context.random.nextFloat();
        float g = (1.0f - static_cast<float>(std::pow(static_cast<double>(y), 2.0)) / (static_cast<float>(height) * f)) * static_cast<float>(radius);
        if (height > 15 + context.random.nextInt(5)) {
            const int h = y < 3 + context.random.nextInt(6) ? y / 2 : y;
            g = (1.0f - static_cast<float>(h) / (static_cast<float>(height) * f * 0.4f)) * static_cast<float>(radius);
        }
        return mthCeilF(g / 2.0f);
    }

    // IcebergFeature.heightDependentRadiusEllipse
    [[nodiscard]] static int heightDependentRadiusEllipse(int y, int height, int radius) {
        const float f = 1.0f - static_cast<float>(std::pow(static_cast<double>(y), 2.0)) / (static_cast<float>(height) * 1.0f);
        return mthCeilF(f * static_cast<float>(radius) / 2.0f);
    }

    // IcebergFeature.heightDependentRadiusSteep: the same for the part under the sea, which narrows faster.
    [[nodiscard]] int heightDependentRadiusSteep(int y, int height, int radius) const {
        const float f = 1.0f + context.random.nextFloat() / 2.0f;
        return mthCeilF((1.0f - static_cast<float>(y) / (static_cast<float>(height) * f)) * static_cast<float>(radius) / 2.0f);
    }

    // IcebergFeature.setIcebergBlock: one block of the shape, over what air, snow, ice or water left free, and the
    // snowy (packed) icebergs sprinkle snow blocks over their upper part instead of the state.
    void setIcebergBlock(int x, int y, int z, int height, int aboveBase, bool ellipse, bool snowy) {
        const Block there = at(x, y, z);
        if (!context.registry.isAir(there) && !is(there, snowBlock) && !is(there, ice) && !is(there, water)) return;
        // (`chance` is drawn before the snow question: the game's short circuit keeps that order)
        const bool chance = !ellipse || context.random.nextDouble() > 0.05;
        const int ratio = ellipse ? 3 : 2;
        if (snowy && !is(there, water) &&
            static_cast<double>(aboveBase) <=
                static_cast<double>(context.random.nextInt(std::max(1, height / ratio))) + static_cast<double>(height) * 0.6 &&
            chance) {
            put(x, y, z, snowBlock);
        } else {
            put(x, y, z, state);
        }
    }

    // IcebergFeature.removeFloatingSnowLayer: the snow layer directly above a block that was cleared is cleared too.
    void removeFloatingSnowLayer(int x, int y, int z) {
        if (is(at(x, y + 1, z), snowLayer)) put(x, y + 1, z, Block::Air);
    }

    [[nodiscard]] bool belowIsAir(int x, int y, int z) const { return context.registry.isAir(at(x, y - 1, z)); }

    // IcebergFeature.generateIcebergBlock: one section block, if the (tilted) circle or ellipse of this layer reaches it.
    void generateIcebergBlock(int posX, int posY, int posZ, int height, int x, int y, int z, int radius, int extent, bool ellipse, int smallRadius,
                              double angle, bool snowy) {
        const double distance = ellipse ? signedDistanceEllipse(x, z, 0, 0, extent, getEllipseC(y, height, smallRadius), angle)
                                        : signedDistanceCircle(x, z, radius);
        if (distance >= 0.0) return;
        const double limit = ellipse ? -0.5 : static_cast<double>(-6 - context.random.nextInt(3));
        if (distance > limit && context.random.nextDouble() > 0.9) return;
        setIcebergBlock(posX + x, posY + y, posZ + z, height, height - y, ellipse, snowy);
    }

    // IcebergFeature.smooth: above sea level (or one block above for the round kind's own radius), the blocks of the
    // shape that hang in the air are cleared, and so is one enclosed by three sides that are not ice.
    void smooth(int posX, int posY, int posZ, int belowRadius, int height, bool ellipse, int smallRadius) {
        const int radius = ellipse ? smallRadius : belowRadius / 2;
        for (int x = -radius; x <= radius; ++x) {
            for (int z = -radius; z <= radius; ++z) {
                for (int y = 0; y <= height; ++y) {
                    const int bx = posX + x, by = posY + y, bz = posZ + z;
                    const Block there = at(bx, by, bz);
                    if (!isIcebergState(there) && !is(there, snowLayer)) continue;
                    if (belowIsAir(bx, by, bz)) {
                        put(bx, by, bz, Block::Air);
                        put(bx, by + 1, bz, Block::Air);
                    } else if (isIcebergState(there)) {
                        int plain = 0;
                        for (const int dir : {2, 3, 4, 5}) {  // (the four sides: north, south, west, east)
                            const GrowthFace& face = kGrowthFaces[dir];
                            if (!isIcebergState(at(bx + face.dx, by + face.dy, bz + face.dz))) ++plain;
                        }
                        if (plain >= 3) put(bx, by, bz, Block::Air);
                    }
                }
            }
        }
    }

    // IcebergFeature.carve: the bay the cut-out pass takes out of the side, an ellipse in the horizontal plane that
    // turns everything it meets into water or air.
    void carve(int posX, int posY, int posZ, int radius, int y, bool flood, double angle, int centreX, int centreZ, int base) {
        const int m = radius + 1 + base / 3;
        const int n = std::min(radius - 3, 3) + base / 2 - 1;
        for (int x = -m; x < m; ++x) {
            for (int z = -m; z < m; ++z) {
                if (signedDistanceEllipse(x, z, centreX, centreZ, m, n, angle) >= 0.0) continue;
                const int bx = posX + x, by = posY + y, bz = posZ + z;
                const Block there = at(bx, by, bz);
                if (!isIcebergState(there) && !is(there, snowBlock)) continue;
                if (flood) {
                    put(bx, by, bz, water);
                } else {
                    put(bx, by, bz, Block::Air);
                    removeFloatingSnowLayer(bx, by, bz);
                }
            }
        }
    }

    // IcebergFeature.generateCutOut: the bay, on a side picked by two sign rolls and an offset along it.
    void generateCutOut(int posX, int posY, int posZ, int belowRadius, int height, bool ellipse, int smallRadius, double angle, int base) {
        const int signX = context.random.nextBoolean() ? -1 : 1;
        const int signZ = context.random.nextBoolean() ? -1 : 1;
        int o = context.random.nextInt(std::max(belowRadius / 2 - 2, 1));
        if (context.random.nextBoolean()) o = (belowRadius / 2 + 1) - context.random.nextInt(std::max(1, belowRadius - belowRadius / 2 - 1));
        int p = context.random.nextInt(std::max(belowRadius / 2 - 2, 1));
        if (context.random.nextBoolean()) p = (belowRadius / 2 + 1) - context.random.nextInt(std::max(1, belowRadius - belowRadius / 2 - 1));
        if (ellipse) {
            const int both = context.random.nextInt(std::max(1, smallRadius - 5));
            o = both;
            p = both;
        }
        const int centreX = signX * o, centreZ = signZ * p;
        const double turn = ellipse ? angle + 1.5707963267948966 : context.random.nextDouble() * 2.0 * 3.141592653589793;
        for (int y = 0; y < height - 3; ++y) {
            carve(posX, posY, posZ, heightDependentRadiusRound(y, height, belowRadius), y, false, turn, centreX, centreZ, base);
        }
        // (the condition draws nextInt(5) on every step, the last one included: the draws are the game's)
        for (int y = -1; y > -height + context.random.nextInt(5); --y) {
            carve(posX, posY, posZ, heightDependentRadiusSteep(-y, height, belowRadius), y, true, turn, centreX, centreZ, base);
        }
    }

    // IcebergFeature.place. The iceberg's origin is the placed position at sea level (ChunkGenerator.getSeaLevel, 63
    // in the Overworld), and the feature always reports it placed.
    bool place(int x, int z) {
        const int posX = x, posY = kSeaLevel, posZ = z;
        const bool snowy = context.random.nextDouble() > 0.7;  // (bl)
        const double angle = context.random.nextDouble() * 2.0 * 3.141592653589793;
        const int smallRadius = 11 - context.random.nextInt(5);  // (i)
        const int base = 3 + context.random.nextInt(3);          // (j)
        const bool ellipse = context.random.nextDouble() > 0.7;  // (bl2)
        int height = ellipse ? context.random.nextInt(6) + 6 : context.random.nextInt(15) + 3;  // (l)
        if (!ellipse && context.random.nextDouble() > 0.9) height += context.random.nextInt(19) + 7;
        const int above = std::min(height + context.random.nextInt(11), 18);                            // (m)
        const int below = std::min(height + context.random.nextInt(7) - context.random.nextInt(5), 11);  // (n)
        const int extent = ellipse ? smallRadius : 11;                                                   // (o)
        for (int px = -extent; px < extent; ++px) {
            for (int pz = -extent; pz < extent; ++pz) {
                for (int py = 0; py < height; ++py) {
                    const int radius = ellipse ? heightDependentRadiusEllipse(py, height, below) : heightDependentRadiusRound(py, height, below);
                    if (ellipse || px < radius) {
                        generateIcebergBlock(posX, posY, posZ, height, px, py, pz, radius, extent, ellipse, base, angle, snowy);
                    }
                }
            }
        }
        smooth(posX, posY, posZ, below, height, ellipse, smallRadius);
        for (int px = -extent; px < extent; ++px) {
            for (int pz = -extent; pz < extent; ++pz) {
                for (int py = -1; py > -above; --py) {
                    const int taper = ellipse ? mthCeilF(static_cast<float>(extent) *
                                                         (1.0f - static_cast<float>(std::pow(static_cast<double>(py), 2.0)) / (static_cast<float>(above) * 8.0f)))
                                              : extent;
                    const int radius = heightDependentRadiusSteep(-py, above, below);
                    if (px < radius) {
                        generateIcebergBlock(posX, posY, posZ, above, px, py, pz, radius, taper, ellipse, base, angle, snowy);
                    }
                }
            }
        }
        const bool cutOut = ellipse ? context.random.nextDouble() > 0.1 : context.random.nextDouble() > 0.7;
        if (cutOut) generateCutOut(posX, posY, posZ, below, height, ellipse, smallRadius, angle, base);
        return true;
    }
};

}  // namespace

bool placeIceberg(Context& context, const nlohmann::json& config, int x, int y, int z) {
    (void)y;  // (the iceberg stands on the sea, not on the position's own y)
    const auto stateJson = config.find("state");
    if (stateJson == config.end()) return false;
    const Block state = stateOf(*stateJson, context.registry, context.random);
    if (state == Block::Air) return false;
    IcebergShape shape(context, state);
    return shape.place(x, z);
}

}  // namespace features
}  // namespace falcon
