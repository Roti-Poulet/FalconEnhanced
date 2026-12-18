// The two features of 26.3 that are the game's own structure templates rather than a shape of code:
//
//   minecraft:fossil    FossilFeature: one of sixteen fossil templates (a spine or a skull, in the stone or under the
//                       sand), turned, dropped to a depth worked out from the ocean floor, its corners tested so a fossil
//                       is only built where it is at least half buried, then the same shape again in an overlay
//                       (fossil_coal / fossil_diamonds) rolled down to the ore spots.
//   minecraft:template  TemplateFeature: a weighted pick of templates, turned, centred on the position, with the
//                       feature's processor list (the desert well is this, wrapped in an overlay of three placed features).
//
// Both go through StructureTemplate.placeInWorld as the game does (worldgen/structure_place.cpp): a template position
// turned about its corner, the palette state turned with the piece, the processor list rolled in the template's own block
// order. The draws come from the feature's own random, so a fossil is where the game's is: rotation (nextInt(4)), shape
// (nextInt(8)), depth (nextInt(10)); the processors then draw from each block's own position, not from this stream.

#include "feature_kinds_internal.hpp"

#include "falcon/worldgen/structure_place.hpp"

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace falcon {
namespace features {
namespace {

worldgen::TemplateLibrary& library(Context& context) { return worldgen::templateLibrary(context.features.dataRoot.string()); }

// countEmptyCorners: how many of the eight corners of a box are air, lava or water.
int countEmptyCorners(Context& context, int x0, int y0, int z0, int x1, int y1, int z1) {
    int empty = 0;
    for (int i = 0; i < 8; ++i) {
        const int x = (i & 1) != 0 ? x1 : x0;
        const int y = (i & 2) != 0 ? y1 : y0;
        const int z = (i & 4) != 0 ? z1 : z0;
        const Block block = context.world.get(x, y, z);
        if (context.registry.isAir(block) || isLavaBlock(context, block) || isWaterAt(context, block)) ++empty;
    }
    return empty;
}

worldgen::PlacementTarget targetOf(Context& context) {
    return worldgen::PlacementTarget{[&context](int x, int y, int z) { return context.world.get(x, y, z); },
                                     [&context](int x, int y, int z, Block state) { context.world.set(x, y, z, state); },
                                     [&context]() { return context.random.nextFloat(); }};
}

// StructureTemplate.getBoundingBox(settings, zero): the box a template takes at a zero position, from the two opposite
// corners of its own volume (the rotation maps a box to a box).
void templateBox(const worldgen::StructureTemplate& templ, int zeroX, int zeroY, int zeroZ, int rotation, int& x0, int& y0, int& z0, int& x1, int& y1, int& z1) {
    const std::array<int, 3> a = worldgen::rotateAboutCorner(0, 0, 0, rotation);
    const std::array<int, 3> b = worldgen::rotateAboutCorner(templ.size[0] - 1, templ.size[1] - 1, templ.size[2] - 1, rotation);
    x0 = std::min(zeroX + a[0], zeroX + b[0]);
    y0 = std::min(zeroY + a[1], zeroY + b[1]);
    z0 = std::min(zeroZ + a[2], zeroZ + b[2]);
    x1 = std::max(zeroX + a[0], zeroX + b[0]);
    y1 = std::max(zeroY + a[1], zeroY + b[1]);
    z1 = std::max(zeroZ + a[2], zeroZ + b[2]);
}

}  // namespace

// FossilFeature.place: the game's own draws, in the game's own order.
bool placeFossil(Context& context, const nlohmann::json& config, int x, int y, int z) {
    std::vector<std::string> fossil, overlay;
    for (const nlohmann::json& entry : config.value("fossil_structures", nlohmann::json::array())) {
        if (entry.is_string()) fossil.push_back(entry.get<std::string>());
    }
    for (const nlohmann::json& entry : config.value("overlay_structures", nlohmann::json::array())) {
        if (entry.is_string()) overlay.push_back(entry.get<std::string>());
    }
    if (fossil.empty() || overlay.size() != fossil.size()) return false;
    const int rotation = context.random.nextInt(4);  // Rotation.getRandom
    const int index = context.random.nextInt(static_cast<std::int32_t>(fossil.size()));
    worldgen::TemplateLibrary& templates = library(context);
    const std::shared_ptr<const worldgen::StructureTemplate> templ = templates.get(fossil[static_cast<std::size_t>(index)]);
    const std::shared_ptr<const worldgen::StructureTemplate> cover = templates.get(overlay[static_cast<std::size_t>(index)]);
    if (!templ || !cover) return false;
    // The fossil is centred on the feature's position horizontally (over its turned size), and its depth is worked out
    // from the ocean floor under it: the lowest floor of the footprint, 15 blocks up, less up to 10 more, and never within
    // 10 of the world's bottom.
    const std::array<int, 3> size = worldgen::rotatedTemplateSize(templ->size, rotation);
    const int cornerX = x - size[0] / 2, cornerZ = z - size[2] / 2;
    int floor = y;
    for (int dz = 0; dz < size[2]; ++dz) {
        for (int dx = 0; dx < size[0]; ++dx) floor = std::min(floor, context.world.height(FeatureWorld::OceanFloor, cornerX + dx, cornerZ + dz));
    }
    // (the draw is made whether or not it changes the depth: it is part of the feature's stream)
    const int dig = context.random.nextInt(10);
    const int placedY = std::max(floor - 15 - dig, context.bounds.minY + 10);
    const std::array<int, 3> offset = worldgen::zeroPositionOffset(templ->size, rotation);
    const int zeroX = cornerX + offset[0], zeroZ = cornerZ + offset[2];
    int x0, y0, z0, x1, y1, z1;
    templateBox(*templ, zeroX, placedY, zeroZ, rotation, x0, y0, z0, x1, y1, z1);
    if (countEmptyCorners(context, x0, y0, z0, x1, y1, z1) > config.value("max_empty_corners_allowed", 4)) return false;
    const std::string& dataRoot = context.features.dataRoot.string();
    const nlohmann::json fossilProcessors = config.value("fossil_processors", nlohmann::json{});
    const nlohmann::json overlayProcessors = config.value("overlay_processors", nlohmann::json{});
    const worldgen::PlacementTarget target = targetOf(context);
    (void)worldgen::placeTemplate(*templ, worldgen::readProcessors(dataRoot, fossilProcessors, context.registry), context.registry, &context.tags, zeroX, placedY, zeroZ,
                                  rotation, target);
    (void)worldgen::placeTemplate(*cover, worldgen::readProcessors(dataRoot, overlayProcessors, context.registry), context.registry, &context.tags, zeroX, placedY, zeroZ,
                                  rotation, target);
    return true;
}

// TemplateFeature.place: a weighted template, one of its rotations, the template centred on the position by half its size
// along the rotated axes, then StructureTemplate.placeInWorld with the feature's processor list.
bool placeTemplateFeature(Context& context, const nlohmann::json& config, int x, int y, int z) {
    struct Entry {
        std::string location;
        std::vector<int> rotations;
        int weight = 1;
    };
    std::vector<Entry> entries;
    int total = 0;
    for (const nlohmann::json& item : config.value("templates", nlohmann::json::array())) {
        const nlohmann::json data = item.value("data", nlohmann::json::object());
        const std::string id = data.value("id", std::string{});
        if (id.empty()) continue;
        Entry entry;
        entry.location = id;
        entry.weight = std::max(1, item.value("weight", 1));
        if (data.contains("rotations")) {
            for (const nlohmann::json& rotation : data["rotations"]) {
                if (!rotation.is_string()) continue;
                const std::string name = rotation.get<std::string>();
                if (name == "none") entry.rotations.push_back(0);
                else if (name == "clockwise_90") entry.rotations.push_back(1);
                else if (name == "180") entry.rotations.push_back(2);
                else if (name == "counterclockwise_90") entry.rotations.push_back(3);
            }
        }
        if (entry.rotations.empty()) entry.rotations = {0, 1, 2, 3};  // (TemplateEntry's default: every Rotation)
        entries.push_back(std::move(entry));
        total += entry.weight;
    }
    if (entries.empty() || total <= 0) return false;
    int roll = context.random.nextInt(total);  // WeightedList.getRandom: one draw over the flattened list
    const Entry* picked = nullptr;
    for (const Entry& entry : entries) {
        roll -= entry.weight;
        if (roll < 0) {
            picked = &entry;
            break;
        }
    }
    if (picked == nullptr) return false;
    const int rotation = picked->rotations[static_cast<std::size_t>(context.random.nextInt(static_cast<std::int32_t>(picked->rotations.size())))];
    const std::shared_ptr<const worldgen::StructureTemplate> templ = library(context).get(picked->location);
    if (!templ) return false;
    // getRotatedOffset(rotation, Axis.X/Z, template): the rotated negative axis times half the template's own size. WEST is
    // -x and NORTH is -z; a quarter turn at a time walks them round (the game's Rotation.rotate).
    static constexpr int kAxisX[4][3] = {{-1, 0, 0}, {0, 0, -1}, {1, 0, 0}, {0, 0, 1}};  // WEST turned 0/90/180/270
    static constexpr int kAxisZ[4][3] = {{0, 0, -1}, {1, 0, 0}, {0, 0, 1}, {-1, 0, 0}};    // NORTH turned 0/90/180/270
    const int quarter = rotation & 3;
    const int zeroX = x + kAxisX[quarter][0] * (templ->size[0] / 2) + kAxisZ[quarter][0] * (templ->size[2] / 2);
    const int zeroZ = z + kAxisX[quarter][2] * (templ->size[0] / 2) + kAxisZ[quarter][2] * (templ->size[2] / 2);
    worldgen::TemplateProcessors processors;
    if (const auto field = config.find("processors"); field != config.end()) processors = worldgen::readProcessors(context.features.dataRoot.string(), *field, context.registry);
    const worldgen::PlacementStats placed = worldgen::placeTemplate(*templ, processors, context.registry, &context.tags, zeroX, y, zeroZ, quarter, targetOf(context));
    return placed.placed > 0;
}

}  // namespace features
}  // namespace falcon
