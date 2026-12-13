// What grows on the rock of a cave: the multiface growths (glow lichen and the other blocks that sit on one face of a
// wall, floor or ceiling) and the vegetation patches (a disc of moss, pale moss or clay laid over a cave floor or
// ceiling, with vegetation sown on the positions whose ground it changed).

#include "feature_kinds_internal.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <utility>

namespace falcon {
namespace features {

// ---- MultifaceGrowthFeature: glow lichen and the other growths that sit on one face of a block (the six faces are
// kGrowthFaces in feature_kinds_internal.hpp).
namespace {

// Util.shuffle: Fisher-Yates from the end down, one nextInt per step (the draws are the game's).
void shuffleDirections(std::vector<int>& dirs, DecorationRandom& random) {
    for (std::size_t i = dirs.size(); i > 1; --i) {
        const std::size_t j = static_cast<std::size_t>(random.nextInt(static_cast<std::int32_t>(i)));
        std::swap(dirs[i - 1], dirs[j]);
    }
}

bool isAirOrWater(Context& context, Block block) {
    const StateInfo& info = context.registry.state(block);
    return info.has(kStateAir) || info.has(kStateWater);
}

// MultifaceGrowthFeature.placeGrowthIfPossible: the first direction whose neighbour is one of `can_be_placed_on` takes
// the growth, with its face toward that neighbour set.
bool placeGrowthIfPossible(Context& context, Block growth, const std::vector<std::string>& canBePlacedOn, int x, int y, int z,
                           const std::vector<int>& dirs) {
    const std::string& growthName = context.registry.type(growth).name;
    for (const int dir : dirs) {
        const GrowthFace& face = kGrowthFaces[dir];
        const int sx = x + face.dx, sy = y + face.dy, sz = z + face.dz;
        const Block support = context.world.get(sx, sy, sz);
        bool allowed = false;
        for (const std::string& name : canBePlacedOn) allowed = allowed || context.registry.type(support).name == name;
        if (!allowed) continue;
        const Block here = context.world.get(x, y, z);
        Block state = growth;
        if (context.registry.type(here).name == growthName) {
            state = here;  // (an existing patch keeps its faces)
        } else if (context.registry.state(here).has(kStateWater)) {
            state = context.registry.with(growth, "waterlogged", "true");
        }
        // MultifaceBlock.isValidStateForPlacement: the neighbour must have a full face toward this position. This port
        // reads that as a full collision cube (a slab or stairs would answer differently for some faces).
        if (!context.registry.state(support).has(kStateFullCollision)) return false;
        context.world.set(x, y, z, context.registry.with(state, face.property, "true"));
        // MultifaceGrowthFeature then spreads a patch from the new growth with chance_of_spreading (0.5): that spread
        // (MultifaceSpreader: its own direction shuffles and its own placements) is not ported yet, so a glow lichen is
        // one block here where the game grows a patch. The roll is still drawn so this feature's later draws are close.
        (void)context.random.nextFloat();
        return true;
    }
    return false;
}

}  // namespace

bool placeMultifaceGrowth(Context& context, const nlohmann::json& config, int x, int y, int z) {
    if (!isAirOrWater(context, context.world.get(x, y, z))) return false;
    const std::string blockName = config.value("block", std::string());
    const Block growth = blockName.empty() ? Block::Air : context.registry.parse(blockName).value_or(Block::Air);
    if (growth == Block::Air) return false;
    std::vector<std::string> canBePlacedOn;
    if (const auto list = config.find("can_be_placed_on"); list != config.end() && list->is_array()) {
        for (const auto& entry : *list) {
            if (entry.is_string()) {
                std::string name = entry.get<std::string>();
                if (name.rfind("minecraft:", 0) == 0) name.erase(0, 10);
                canBePlacedOn.push_back(name);
            }
        }
    }
    if (canBePlacedOn.empty()) return false;
    const int searchRange = std::clamp(intOf(config, "search_range", 10), 1, 64);
    // MultifaceGrowthFeature.validDirections: the ceiling, then the floor, then the four walls in the plane's order.
    std::vector<int> dirs;
    if (config.value("can_place_on_ceiling", true)) dirs.push_back(1);
    if (config.value("can_place_on_floor", true)) dirs.push_back(0);
    if (config.value("can_place_on_wall", true)) {
        dirs.push_back(2);
        dirs.push_back(5);
        dirs.push_back(3);
        dirs.push_back(4);
    }
    if (dirs.empty()) return false;
    shuffleDirections(dirs, context.random);
    if (placeGrowthIfPossible(context, growth, canBePlacedOn, x, y, z, dirs)) return true;
    const std::string& growthName = context.registry.type(growth).name;
    for (const int dir : dirs) {
        const GrowthFace& face = kGrowthFaces[dir];
        // getShuffledDirectionsExcept(random, direction.getOpposite()): (DOWN/UP, NORTH/SOUTH, WEST/EAST differ in the
        // low bit, so the opposite is the neighbour in this table).
        std::vector<int> except;
        for (const int other : dirs) {
            if (other != (dir ^ 1)) except.push_back(other);
        }
        shuffleDirections(except, context.random);
        for (int step = 0; step < searchRange; ++step) {
            // (the game sets the position from the origin on every step rather than walking on; copied as it is)
            const int px = x + face.dx, py = y + face.dy, pz = z + face.dz;
            const Block there = context.world.get(px, py, pz);
            if (!isAirOrWater(context, there) && context.registry.type(there).name != growthName) break;
            if (placeGrowthIfPossible(context, growth, canBePlacedOn, px, py, pz, except)) return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------------------------------------------
// VegetationPatchFeature / WaterloggedVegetationPatchFeature: a disc of ground (moss, pale moss, clay) laid over a cave
// floor or ceiling, with vegetation grown on it. The ground pass walks a disc, finds the surface column by column and
// replaces its first `depth` replaceable blocks; the vegetation pass walks the positions it changed and lets the
// vegetation feature place there.
namespace {

// A Java HashSet<BlockPos> orders its positions by BlockPos.hashCode and bucket; the order is the order the vegetation
// draws its blocks in, so it is emulated here rather than left to insertion order.
class PositionSet {
public:
    void add(int x, int y, int z) {
        if (size_ + 1 > static_cast<std::size_t>(threshold_)) resize();
        const int hash = (y + z * 31) * 31 + x;  // Vec3i.hashCode
        const std::uint32_t spread = static_cast<std::uint32_t>(hash) ^ (static_cast<std::uint32_t>(hash) >> 16);
        table_[spread & static_cast<std::uint32_t>(capacity_ - 1)].push_back({x, y, z});
        ++size_;
    }
    [[nodiscard]] std::vector<std::array<int, 3>> order() const {
        std::vector<std::array<int, 3>> out;
        out.reserve(size_);
        for (const auto& bucket : table_) {
            for (const auto& p : bucket) out.push_back(p);
        }
        return out;
    }
    [[nodiscard]] bool empty() const { return size_ == 0; }

private:
    void resize() {
        const int old = capacity_;
        std::vector<std::vector<std::array<int, 3>>> previous = std::move(table_);
        capacity_ = old * 2;
        threshold_ = capacity_ - capacity_ / 4;
        table_.assign(static_cast<std::size_t>(capacity_), {});
        for (const auto& bucket : previous) {
            for (const auto& p : bucket) {
                const int hash = (p[1] + p[2] * 31) * 31 + p[0];
                const std::uint32_t spread = static_cast<std::uint32_t>(hash) ^ (static_cast<std::uint32_t>(hash) >> 16);
                table_[spread & static_cast<std::uint32_t>(capacity_ - 1)].push_back(p);
            }
        }
    }
    int capacity_ = 16;
    std::size_t size_ = 0;
    int threshold_ = 12;
    std::vector<std::vector<std::array<int, 3>>> table_{std::vector<std::vector<std::array<int, 3>>>(16)};
};

// VegetationPatchFeature.placeGround: `depth` ground blocks from `y` into the rock, stopping at a block the patch may
// not replace (true unless it was the very first one).
bool vegetationPlaceGround(Context& context, const nlohmann::json& groundState, const nlohmann::json& replaceableSet, int x, int y, int z, int depth,
                           bool down) {
    const int step = down ? -1 : 1;
    for (int i = 0; i < depth; ++i) {
        const Block ground = stateOf(groundState, context.registry, context.random);
        const Block existing = context.world.get(x, y, z);
        if (sameBlock(context.registry, ground, existing)) continue;  // (no move: the game keeps sampling the same cell)
        if (!inBlockSet(context, replaceableSet, existing)) return i != 0;
        context.world.set(x, y, z, ground);
        y += step;
    }
    return true;
}

// VegetationPatchFeature.placeGroundPatch: the disc and the positions whose ground it changed.
PositionSet vegetationGroundPatch(Context& context, const nlohmann::json& config, int x, int y, int z, int radiusX, int radiusZ) {
    PositionSet changed;
    const bool down = config.value("surface", std::string("floor")) != "ceiling";  // CaveSurface: floor = DOWN, ceiling = UP
    const int step = down ? -1 : 1;
    const int search = step;         // surface.getDirection()
    const int back = -step;          // its opposite
    const int verticalRange = std::max(1, config.value("vertical_range", 5));
    const float extraEdgeColumnChance = config.value("extra_edge_column_chance", 0.0f);
    const float extraBottomBlockChance = config.value("extra_bottom_block_chance", 0.0f);
    const IntProvider depth = parseIntProvider(config.contains("depth") ? config["depth"] : nlohmann::json(1));
    const auto groundState = config.find("ground_state");
    const auto replaceableSet = config.find("replaceable");
    if (groundState == config.end() || replaceableSet == config.end()) return changed;
    for (int dx = -radiusX; dx <= radiusX; ++dx) {
        const bool edgeX = dx == -radiusX || dx == radiusX;
        for (int dz = -radiusZ; dz <= radiusZ; ++dz) {
            const bool edgeZ = dz == -radiusZ || dz == radiusZ;
            const bool corner = edgeX && edgeZ;
            const bool edge = edgeX || edgeZ;
            if (corner) continue;
            if (edge && !(context.random.nextFloat() <= extraEdgeColumnChance)) continue;
            int yy = y;
            int steps = 0;
            // Through the open cave to the surface, then back through the rock to its face (the game's two scans).
            while (isAirBlock(context, context.world.get(x + dx, yy, z + dz)) && steps < verticalRange) {
                yy += search;
                ++steps;
            }
            steps = 0;
            while (!isAirBlock(context, context.world.get(x + dx, yy, z + dz)) && steps < verticalRange) {
                yy += back;
                ++steps;
            }
            const int faceY = yy + search;  // the block of the surface itself
            const Block face = context.world.get(x + dx, faceY, z + dz);
            if (!isAirBlock(context, context.world.get(x + dx, yy, z + dz))) continue;
            if (!sturdyFace(context, face, 0)) continue;
            int count = depth.sample(context.random);
            if (extraBottomBlockChance > 0.0f && context.random.nextFloat() < extraBottomBlockChance) ++count;
            const std::array<int, 3> pos{x + dx, faceY, z + dz};
            if (vegetationPlaceGround(context, *groundState, *replaceableSet, pos[0], pos[1], pos[2], count, down)) changed.add(pos[0], pos[1], pos[2]);
        }
    }
    return changed;
}

}  // namespace

bool vegetationPatch(Context& context, const nlohmann::json& config, int x, int y, int z, bool waterlogged) {
    const auto radiusJson = config.find("xz_radius");
    if (radiusJson == config.end()) return false;
    const IntProvider radius = parseIntProvider(*radiusJson);
    const int radiusX = radius.sample(context.random) + 1;
    const int radiusZ = radius.sample(context.random) + 1;
    PositionSet changed = vegetationGroundPatch(context, config, x, y, z, radiusX, radiusZ);
    const bool down = config.value("surface", std::string("floor")) != "ceiling";
    if (waterlogged) {
        // WaterloggedVegetationPatchFeature.placeGroundPatch: the positions not exposed to a cave get water.
        std::vector<std::array<int, 3>> buried;
        for (const auto& p : changed.order()) {
            bool exposed = false;
            for (const int dir : {2, 1, 3, 4, -1}) {  // NORTH, EAST, SOUTH, WEST, DOWN
                const int nx = p[0] + (dir == 1 ? 1 : dir == 4 ? -1 : 0);
                const int ny = p[1] + (dir == -1 ? -1 : 0);
                const int nz = p[2] + (dir == 2 ? -1 : dir == 3 ? 1 : 0);
                if (!sturdyFace(context, context.world.get(nx, ny, nz), 0)) {
                    exposed = true;
                    break;
                }
            }
            if (!exposed) buried.push_back(p);
        }
        PositionSet water;
        for (const auto& p : buried) water.add(p[0], p[1], p[2]);
        const Block waterBlock = blockNamed(context, "minecraft:water");
        for (const auto& p : water.order()) context.world.set(p[0], p[1], p[2], waterBlock);
        changed = water;
    }
    // distributeVegetation: a vegetation roll per changed position, then the vegetation feature one block off the ground.
    // (waterlogged: the game calls the base placement from pos.below() and floods `pos`, which is how the dripleaf of a
    // clay pool ends up in the block the pool was cut into.)
    const auto vegetation = config.find("vegetation_feature");
    const float vegetationChance = config.value("vegetation_chance", 0.0f);
    for (const auto& p : changed.order()) {
        if (!(vegetationChance > 0.0f && context.random.nextFloat() < vegetationChance)) continue;
        const int growY = p[1] + (down ? 1 : -1) - (waterlogged ? 1 : 0);
        if (vegetation == config.end()) continue;
        if (placeInline(context, *vegetation, p[0], growY, p[2]) && waterlogged) {
            const Block here = context.world.get(p[0], p[1], p[2]);
            if (context.registry.get(here, "waterlogged") == "false") {
                context.world.set(p[0], p[1], p[2], context.registry.with(here, "waterlogged", "true"));
            }
        }
    }
    return !changed.empty();
}

}  // namespace features
}  // namespace falcon
