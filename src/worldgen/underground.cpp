#include "falcon/worldgen/underground.hpp"

#include "falcon/worldgen/aquifer.hpp"
#include "falcon/worldgen/java_math.hpp"
#include "falcon/worldgen/overworld_generator.hpp"
#include "falcon/worldgen/random.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace falcon::worldgen {

namespace {

constexpr float kPi = 3.14159265358979f;
constexpr int kTunnelRange = (4 * 2 - 1) * 16;  // (Cave/CanyonWorldCarver.carve) SectionPos.sectionToBlockCoord(getRange() * 2 - 1): the longest tunnel, 112 blocks

// The game's carving mask is a bitset of the whole chunk: CarvingMask.getMinY() + 1 to (getMaxY() - 7) - the carvers never
// touch the bottom block or the seven at the top, and carveEllipsoid clamps to what the mask can hold.
constexpr int kMaskMinY = Underground::kMinY + 1;                              // -63
constexpr int kMaskMaxY = Underground::kMinY + Underground::kHeight - 8;       // 312 (topY 319 minus the seven blocks no carver may cut)
constexpr int kMaskHeight = kMaskMaxY - kMaskMinY + 1;

// Mth.sin / Mth.cos: the game's 65536-entry table (SIN[i] = (float)Math.sin(i / 10430.378350470453)), not libm - the
// tunnel walks add these up step by step, and the positions the mask holds are the ones the table's values gave.
const std::array<float, 65536>& sineTable() {
    static const std::array<float, 65536> table = [] {
        std::array<float, 65536> values{};
        for (std::size_t i = 0; i < values.size(); ++i) values[i] = static_cast<float>(std::sin(static_cast<double>(i) / 10430.378350470453));
        // The game's table is Math.sin, and MinGW's libm rounds the one entry at pi differently (0x1.1a6264p-53 in the game,
        // 0x1.1a6000p-53 here): keep the game's bits, so every angle that lands on that index gives the game's sine.
        const std::uint32_t pi = 0x250D3132u;
        std::memcpy(&values[32768], &pi, sizeof pi);
        return values;
    }();
    return table;
}
float mthSin(double d) { return sineTable()[static_cast<std::uint32_t>(static_cast<std::int64_t>(d * 10430.378350470453)) & 65535u]; }
float mthCos(double d) { return sineTable()[static_cast<std::uint32_t>(static_cast<std::int64_t>(d * 10430.378350470453 + 16384.0)) & 65535u]; }

// WorldgenRandom.setLargeFeatureSeed.
void setLargeFeatureSeed(LegacyRandomSource& random, std::int64_t seed, int chunkX, int chunkZ) {
    random.setSeed(seed);
    const std::uint64_t a = static_cast<std::uint64_t>(random.nextLong());
    const std::uint64_t b = static_cast<std::uint64_t>(random.nextLong());
    random.setSeed(static_cast<std::int64_t>(static_cast<std::uint64_t>(static_cast<std::int64_t>(chunkX)) * a ^ static_cast<std::uint64_t>(static_cast<std::int64_t>(chunkZ)) * b ^
                                              static_cast<std::uint64_t>(seed)));
}

// UniformFloat.sample.
float uniformFloat(RandomSource& r, float min, float max) { return r.nextFloat() * (max - min) + min; }
// (a - b) * c with the draws in the order Java makes them.
float wobble(RandomSource& r, float scale) {
    const float a = r.nextFloat();
    const float b = r.nextFloat();
    const float c = r.nextFloat();
    return (a - b) * c * scale;
}

}  // namespace

// The bits the carvers of every source chunk that reaches this chunk would set: CarvingMask, one bit per block of the
// 16 x 16 x 376 volume the game's mask covers.
class CarveMask {
public:
    void set(int lx, int y, int lz) {
        bits_[static_cast<std::size_t>(y - kMaskMinY) + static_cast<std::size_t>(kMaskHeight) * static_cast<std::size_t>(lx + 16 * lz)] = 1;
    }
    [[nodiscard]] bool test(int lx, int y, int lz) const {
        return bits_[static_cast<std::size_t>(y - kMaskMinY) + static_cast<std::size_t>(kMaskHeight) * static_cast<std::size_t>(lx + 16 * lz)] != 0;
    }

private:
    std::vector<std::uint8_t> bits_ = std::vector<std::uint8_t>(static_cast<std::size_t>(16) * 16 * static_cast<std::size_t>(kMaskHeight), 0);
};

struct Underground::Context {
    std::vector<Block>& blocks;
    Aquifer& aquifer;    // the fill's aquifer for this chunk: what a block a carver cuts becomes
    int minX, minZ;      // the chunk's corner
    CarveMask mask;      // what the carvers reach into this chunk (applied in one pass, as the game does)
    [[nodiscard]] static std::size_t index(int lx, int y, int lz) { return static_cast<std::size_t>(y - kMinY) + static_cast<std::size_t>(kHeight) * static_cast<std::size_t>(lx + 16 * lz); }
};

// ---------------------------------------------------------------------------------------------------------------
// Carvers

// What the carvers of one chunk do, worked out once. A cave's tunnels and rooms start from a seed that depends on the chunk they start in and on nothing else, so every chunk
// that replays them (the 17 x 17 chunks round it do) gets the same walk; only whether a step of a walk reaches the chunk being made depends on that chunk. So the walks are made
// here, once per starting chunk, and each chunk keeps the steps that reach it (carve below) exactly as the game's loops would have.
struct Underground::SourcePlan {
    struct Shape {
        double x, y, z, hr, vr;
    };
    struct Step : Shape {
        int j;  // the step's number in its tunnel (canReach looks at how far the tunnel has come)
    };
    struct Tunnel {
        int distance = 0;
        float thickness = 0.0f;
        std::vector<Step> steps;       // the steps that carve, in order (a step the walk skips is not here)
        std::vector<Tunnel> children;  // the two branches after a split (the walk of this tunnel ends there), or none
    };
    struct Cave {
        double floorLevel = 0.0;
        bool hasRoom = false;
        Shape room{};
        std::vector<Tunnel> tunnels;
    };
    std::vector<Cave> caves;
    bool hasCanyon = false;
    int canyonDistance = 0;
    float canyonThickness = 0.0f;
    std::vector<Step> canyonSteps;
    std::array<float, kHeight> canyonWidthFactors{};
};

// The plans of the chunks that were asked for lately, shared by the threads that make chunks. The oldest are dropped when a part is full; a dropped one is only made again.
class Underground::PlanCache {
public:
    std::shared_ptr<const SourcePlan> find(std::uint64_t key) {
        Shard& s = shardOf(key);
        std::lock_guard<std::mutex> lock(s.mutex);
        const auto it = s.map.find(key);
        return it == s.map.end() ? nullptr : it->second;
    }
    void put(std::uint64_t key, std::shared_ptr<const SourcePlan> plan) {
        Shard& s = shardOf(key);
        std::lock_guard<std::mutex> lock(s.mutex);
        if (!s.map.emplace(key, std::move(plan)).second) return;  // another thread made it first
        s.order.push_back(key);
        while (s.order.size() > kPerShard) {
            s.map.erase(s.order.front());
            s.order.pop_front();
        }
    }

private:
    static constexpr std::size_t kShards = 16;
    static constexpr std::size_t kPerShard = 384;  // 6144 chunks' plans: more than the area the workers are making chunks in at any time
    struct Shard {
        std::mutex mutex;
        std::unordered_map<std::uint64_t, std::shared_ptr<const SourcePlan>> map;
        std::deque<std::uint64_t> order;
    };
    Shard& shardOf(std::uint64_t key) { return shards_[static_cast<std::size_t>((key * 0x9E3779B97F4A7C15ULL) >> 60) % kShards]; }
    std::array<Shard, kShards> shards_;
};

std::shared_ptr<const Underground::SourcePlan> Underground::planFor(int sourceX, int sourceZ) const {
    const std::uint64_t key = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(sourceX)) << 32) | static_cast<std::uint32_t>(sourceZ);
    if (std::shared_ptr<const SourcePlan> cached = plans_->find(key)) return cached;
    std::shared_ptr<const SourcePlan> plan = makePlan(sourceX, sourceZ);
    plans_->put(key, plan);
    return plan;
}

// The walks of CaveWorldCarver and CanyonWorldCarver from one chunk, written down (see SourcePlan): the game's random draws, in the game's order.
std::shared_ptr<const Underground::SourcePlan> Underground::makePlan(int sourceX, int sourceZ) const {
    using Plan = SourcePlan;
    auto plan = std::make_shared<Plan>();
    LegacyRandomSource random(0);

    // CaveWorldCarver.createTunnel: a random walk that carves an ellipsoid at most steps, and may split in two once.
    std::function<void(Plan::Tunnel&, std::int64_t, double, double, double, double, double, float, float, float, int, int)> tunnel;
    tunnel = [&](Plan::Tunnel& out, std::int64_t tunnelSeed, double x, double y, double z, double hMul, double vMul, float thickness, float yaw, float pitch, int step, int distance) {
        out.distance = distance;
        out.thickness = thickness;
        LegacyRandomSource r(tunnelSeed);
        const int splitAt = r.nextInt(distance / 2) + distance / 4;
        const bool steep = r.nextInt(6) == 0;
        float f = 0.0f, g = 0.0f;
        for (int j = step; j < distance; ++j) {
            const double d = 1.5 + static_cast<double>(mthSin(static_cast<float>(j) * kPi / static_cast<float>(distance)) * thickness);
            const double e = d;  // (cave.json has no start_vertical_radius_multiplier: the game's y scale is 1 for every tunnel here)
            const float h = mthCos(pitch);
            x += static_cast<double>(mthCos(yaw) * h);
            y += static_cast<double>(mthSin(pitch));
            z += static_cast<double>(mthSin(yaw) * h);
            pitch *= steep ? 0.92f : 0.7f;
            pitch += g * 0.1f;
            yaw += f * 0.1f;
            g *= 0.9f;
            f *= 0.75f;
            g += wobble(r, 2.0f);
            f += wobble(r, 4.0f);
            if (j == splitAt && thickness > 1.0f) {
                // The game makes both branches here, before this tunnel takes another step, so they are walked after this tunnel's steps (carve).
                const std::int64_t seedA = r.nextLong();
                const float thicknessA = r.nextFloat() * 0.5f + 0.5f;
                const std::int64_t seedB = r.nextLong();
                const float thicknessB = r.nextFloat() * 0.5f + 0.5f;
                out.children.resize(2);
                tunnel(out.children[0], seedA, x, y, z, hMul, vMul, thicknessA, yaw - kPi / 2.0f, pitch / 3.0f, j, distance);
                tunnel(out.children[1], seedB, x, y, z, hMul, vMul, thicknessB, yaw + kPi / 2.0f, pitch / 3.0f, j, distance);
                return;
            }
            if (r.nextInt(4) == 0) continue;
            out.steps.push_back({{x, y, z, d * hMul, e * vMul}, j});
        }
    };

    struct CaveSettings {
        float probability;
        int maxY;
    };
    // cave.json and cave_extra_underground.json, then canyon.json (below).
    static constexpr CaveSettings kCaves[2] = {{0.15f, 180}, {0.07f, 47}};
    for (int index = 0; index < 2; ++index) {
        setLargeFeatureSeed(random, seed_ + index, sourceX, sourceZ);
        if (!(random.nextFloat() <= kCaves[index].probability)) continue;
        // count: very_biased_to_bottom 0..14 = nextInt(nextInt(nextInt(15) + 1) + 1)
        const int count = random.nextInt(random.nextInt(random.nextInt(15) + 1) + 1);
        for (int k = 0; k < count; ++k) {
            Plan::Cave cave;
            const double x = sourceX * 16 + random.nextInt(16);
            const double y = static_cast<double>(kMinY + 8 + random.nextInt(kCaves[index].maxY - (kMinY + 8) + 1));
            const double z = sourceZ * 16 + random.nextInt(16);
            const double hMul = uniformFloat(random, 0.7f, 1.4f);
            const double vMul = uniformFloat(random, 0.8f, 1.3f);
            cave.floorLevel = uniformFloat(random, -1.0f, -0.4f);
            int tunnels = 1;
            if (random.nextInt(4) == 0) {  // a round room first, then a few more tunnels
                const double roomVertical = uniformFloat(random, 0.1f, 0.9f);
                const float roomRadius = 1.0f + random.nextFloat() * 6.0f;
                const double d = 1.5 + static_cast<double>(mthSin(1.5707963705062866) * roomRadius);
                cave.hasRoom = true;
                cave.room = {x + 1.0, y, z, d, d * roomVertical};
                tunnels += random.nextInt(4);
            }
            cave.tunnels.resize(static_cast<std::size_t>(tunnels));
            for (int p = 0; p < tunnels; ++p) {
                const float yaw = random.nextFloat() * (kPi * 2.0f);
                const float pitch = (random.nextFloat() - 0.5f) / 4.0f;
                // getThickness: trapezoid(0, 3, plateau 1), and one tunnel in ten is much fatter (weird_thickness_bias)
                const float t1 = random.nextFloat() * 2.0f;
                float thickness = t1 + random.nextFloat();
                if (random.nextInt(10) == 0) {
                    const float a = random.nextFloat();
                    const float b = random.nextFloat();
                    thickness *= a * b * 3.0f + 1.0f;
                }
                const int distance = kTunnelRange - random.nextInt(kTunnelRange / 4);
                const std::int64_t tunnelSeed = random.nextLong();
                tunnel(cave.tunnels[static_cast<std::size_t>(p)], tunnelSeed, x, y, z, hMul, vMul, thickness, yaw, pitch, 0, distance);
            }
            plan->caves.push_back(std::move(cave));
        }
    }

    // CanyonWorldCarver (canyon.json): one long, tall, narrow cut with its walls of uneven width, rarely.
    setLargeFeatureSeed(random, seed_ + 2, sourceX, sourceZ);
    if (!(random.nextFloat() <= 0.01f)) return plan;
    const double x = sourceX * 16 + random.nextInt(16);
    const double y = static_cast<double>(10 + random.nextInt(67 - 10 + 1));
    const double z = sourceZ * 16 + random.nextInt(16);
    const float yaw = random.nextFloat() * (kPi * 2.0f);
    const float pitch0 = uniformFloat(random, -0.125f, 0.125f);
    const float t1 = random.nextFloat() * 4.0f;  // thickness: trapezoid(0, 6, plateau 2)
    const float thickness = t1 + random.nextFloat() * 2.0f;
    const int distance = static_cast<int>(static_cast<float>(kTunnelRange) * uniformFloat(random, 0.75f, 1.0f));
    {
        const std::int64_t canyonSeed = random.nextLong();
        LegacyRandomSource r(canyonSeed);
        // initWidthFactors: the squared width of each layer, changing every third layer or so
        float factor = 1.0f;
        for (int i = 0; i < kHeight; ++i) {
            if (i == 0 || r.nextInt(3) == 0) {
                const float a = r.nextFloat();
                factor = 1.0f + a * r.nextFloat();
            }
            plan->canyonWidthFactors[static_cast<std::size_t>(i)] = factor * factor;
        }
        plan->hasCanyon = true;
        plan->canyonDistance = distance;
        plan->canyonThickness = thickness;
        float f = 0.0f, g = 0.0f, pitch = pitch0, yawNow = yaw;
        double px = x, py = y, pz = z;
        for (int step = 0; step < distance; ++step) {
            double hr = 1.5 + static_cast<double>(mthSin(static_cast<float>(step) * kPi / static_cast<float>(distance)) * thickness);
            double vr = hr * 3.0;  // shape.y_scale
            hr *= static_cast<double>(uniformFloat(r, 0.75f, 1.0f));
            // updateVerticalRadius: widest in the middle of the canyon (y_scale 3, center factor 0, default factor 1)
            const float mid = 1.0f - std::abs(0.5f - static_cast<float>(step) / static_cast<float>(distance)) * 2.0f;
            vr = static_cast<double>(1.0f + 0.0f * mid) * vr * static_cast<double>(uniformFloat(r, 0.75f, 1.0f));
            const float h = mthCos(pitch);
            const float p = mthSin(pitch);
            px += static_cast<double>(mthCos(yawNow) * h);
            py += static_cast<double>(p);
            pz += static_cast<double>(mthSin(yawNow) * h);
            pitch *= 0.7f;
            pitch += g * 0.05f;
            yawNow += f * 0.05f;
            g *= 0.8f;
            f *= 0.5f;
            g += wobble(r, 2.0f);
            f += wobble(r, 4.0f);
            if (r.nextInt(4) == 0) continue;
            plan->canyonSteps.push_back({{px, py, pz, hr, vr}, step});
        }
    }
    return plan;
}

// WorldCarver.carveEllipsoid: every cell of the ellipsoid that is not skipped becomes a bit of the mask (the game's carveBlock).
template <class Skip>
void Underground::carveEllipsoid(Context& c, double x, double y, double z, double hr, double vr, const Skip& skip) const {
    const int midX = c.minX + 8, midZ = c.minZ + 8;
    if (std::abs(x - midX) > 16.0 + hr * 2.0 || std::abs(z - midZ) > 16.0 + hr * 2.0) return;
    const int x0 = std::max(javaFloor(x - hr) - c.minX - 1, 0), x1 = std::min(javaFloor(x + hr) - c.minX, 15);
    const int y0 = std::max(javaFloor(y - vr) - 1, kMaskMinY), y1 = std::min(javaFloor(y + vr) + 1, kMaskMaxY);
    const int z0 = std::max(javaFloor(z - hr) - c.minZ - 1, 0), z1 = std::min(javaFloor(z + hr) - c.minZ, 15);
    for (int lx = x0; lx <= x1; ++lx) {
        const double dx = (c.minX + lx + 0.5 - x) / hr;
        for (int lz = z0; lz <= z1; ++lz) {
            const double dz = (c.minZ + lz + 0.5 - z) / hr;
            if (dx * dx + dz * dz >= 1.0) continue;
            for (int wy = y1; wy > y0; --wy) {
                const double dy = (wy - 0.5 - y) / vr;
                if (skip(dx, dy, dz, wy)) continue;
                c.mask.set(lx, wy, lz);
            }
        }
    }
}

void Underground::carve(Context& c, int sourceX, int sourceZ) const {
    const std::shared_ptr<const SourcePlan> plan = planFor(sourceX, sourceZ);
    const int midX = c.minX + 8, midZ = c.minZ + 8;
    // WorldCarver.canReach.
    const auto canReach = [&](double x, double z, int step, int distance, float thickness) {
        const double dx = midX - x, dz = midZ - z;
        const double left = distance - step;
        const double reach = thickness + 2.0f + 16.0f;
        return dx * dx + dz * dz - left * left <= reach * reach;
    };

    for (const SourcePlan::Cave& cave : plan->caves) {
        const double floorLevel = cave.floorLevel;
        const auto skip = [floorLevel](double dx, double dy, double dz, int) { return dy <= floorLevel || dx * dx + dy * dy + dz * dz >= 1.0; };
        if (cave.hasRoom) carveEllipsoid(c, cave.room.x, cave.room.y, cave.room.z, cave.room.hr, cave.room.vr, skip);
        // A step that cannot reach this chunk ends its tunnel before the split (the split is where the branches start, so the
        // branches of a tunnel that never got there do not exist); a tunnel that did reach it keeps them.
        std::function<void(const SourcePlan::Tunnel&)> run;
        run = [&](const SourcePlan::Tunnel& tunnel) {
            for (const SourcePlan::Step& s : tunnel.steps) {
                if (!canReach(s.x, s.z, s.j, tunnel.distance, tunnel.thickness)) return;
                carveEllipsoid(c, s.x, s.y, s.z, s.hr, s.vr, skip);
            }
            for (const SourcePlan::Tunnel& child : tunnel.children) run(child);
        };
        for (const SourcePlan::Tunnel& tunnel : cave.tunnels) run(tunnel);
    }

    if (!plan->hasCanyon) return;
    const std::array<float, kHeight>& widthFactors = plan->canyonWidthFactors;
    for (const SourcePlan::Step& s : plan->canyonSteps) {
        if (!canReach(s.x, s.z, s.j, plan->canyonDistance, plan->canyonThickness)) return;
        carveEllipsoid(c, s.x, s.y, s.z, s.hr, s.vr, [&widthFactors](double dx, double dy, double dz, int wy) {
            return (dx * dx + dz * dz) * static_cast<double>(widthFactors[static_cast<std::size_t>(wy - kMinY - 1)]) + dy * dy / 6.0 >= 1.0;
        });
    }
}

Underground::~Underground() = default;

Underground::Underground(const BlockRegistry& registry, std::int64_t seed) : registry_(registry), seed_(seed), plans_(std::make_unique<PlanCache>()) {
    const auto named = [&](const char* text) { return registry.parse(text).value_or(Block::Air); };
    b_.lava = named("lava");
    b_.water = named("water");
    b_.grass = named("grass_block");
    b_.mycelium = named("mycelium");
    b_.dirt = named("dirt");
    b_.bedrock = named("bedrock");

    // #minecraft:uncarvable is bedrock and nothing else, and it is the only test the game's applyCarvingMask makes before
    // it asks the aquifer: every other block in the chunk - stone, deepslate, dirt, sand, water, anything - can be cut.
    bedrock_.assign(registry.blocks().size(), 0);
    surfaceKind_.assign(registry.blocks().size(), 0);
    for (std::size_t i = 0; i < registry.blocks().size(); ++i) {
        const std::string& n = registry.blocks()[i].name;
        bedrock_[i] = n == "bedrock" ? 1 : 0;
        surfaceKind_[i] = n == "grass_block" ? 1 : n == "mycelium" ? 2 : 0;
    }
}

// NoiseBasedChunkGenerator.applyCarvingMask, after the mask of all 17 x 17 sources is complete: per column of the chunk, top
// down, every masked block is what the aquifer says for it at a density of 0 (a cave is empty, not rock), and a block the
// aquifer calls stone is left alone. A column that loses its grass or mycelium to a cave keeps a top of that kind on the
// dirt underneath.
void Underground::applyMask(Context& c) const {
    for (int lx = 0; lx < 16; ++lx) {
        for (int lz = 0; lz < 16; ++lz) {
            bool surfaceReached = false;
            Block top = b_.grass;
            for (int wy = kMaskMaxY; wy >= kMaskMinY; --wy) {
                if (!c.mask.test(lx, wy, lz)) {
                    surfaceReached = false;  // (the game visits each run of set bits of a column separately, and this is where a run ends)
                    continue;
                }
                Block& cell = c.blocks[Context::index(lx, wy, lz)];
                const std::size_t block = registry_.state(cell).block;
                if (surfaceKind_[block] != 0) {  // the game's `state.is(GRASS_BLOCK) || state.is(MYCELIUM)`
                    surfaceReached = true;
                    top = surfaceKind_[block] == 1 ? b_.grass : b_.mycelium;
                }
                const Aquifer::Substance substance = c.aquifer.computeSubstance(c.minX + lx, wy, c.minZ + lz, 0.0);
                if (substance == Aquifer::Substance::Default) continue;
                cell = substance == Aquifer::Substance::Water ? b_.water : substance == Aquifer::Substance::Lava ? b_.lava : Block::Air;
                if (surfaceReached && wy - 1 >= kMinY) {
                    Block& below = c.blocks[Context::index(lx, wy - 1, lz)];
                    if (below == b_.dirt) below = top;
                }
            }
        }
    }
}

void Underground::apply(std::vector<Block>& blocks, int chunkX, int chunkZ, const OverworldGenerator& generator, Aquifer& aquifer) const {
    (void)generator;  // (the ores that used to read the biome here are the game's placed features now)
    Context c{blocks, aquifer, chunkX * 16, chunkZ * 16, {}};
    for (int dz = -8; dz <= 8; ++dz) {  // the carvers of every chunk within eight, as the game replays them
        for (int dx = -8; dx <= 8; ++dx) carve(c, chunkX + dx, chunkZ + dz);
    }
    applyMask(c);
}

}  // namespace falcon::worldgen
