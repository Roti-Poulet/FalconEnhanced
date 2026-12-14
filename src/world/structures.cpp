#include "falcon/world/structures.hpp"

#include "falcon/util/log.hpp"
#include "falcon/worldgen/structure_rings.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <unordered_set>

namespace falcon {
namespace {

constexpr int kSeaLevel = 63;

std::uint64_t mix64(std::uint64_t z) {
    z += 0x9E3779B97F4A7C15ULL;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

int floorDiv(int a, int b) { return a >= 0 ? a / b : -(((-a) + b - 1) / b); }

std::optional<nlohmann::json> readJson(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    nlohmann::json doc = nlohmann::json::parse(in, nullptr, false, true);
    if (doc.is_discarded() || !doc.is_object()) return std::nullopt;
    return doc;
}

// The biomes behind a tag of biomes: "#minecraft:has_structure/igloo" is a file under tags/worldgen/biome, whose own values may
// name further tags (the villages are named by groups such as `#minecraft:is_taiga`).
void collectBiomes(const std::filesystem::path& tagRoot, const std::string& ref, std::vector<std::string>& out, int depth) {
    if (depth > 3) return;
    std::string name = ref;
    if (!name.empty() && name[0] == '#') name.erase(0, 1);
    if (name.rfind("minecraft:", 0) == 0) name = name.substr(10);
    const auto doc = readJson(tagRoot / (name + ".json"));
    if (!doc) return;
    const auto values = doc->find("values");
    if (values == doc->end() || !values->is_array()) return;
    for (const auto& value : *values) {
        if (!value.is_string()) continue;
        const std::string entry = value.get<std::string>();
        if (entry.empty()) continue;
        if (entry[0] == '#') {
            collectBiomes(tagRoot, entry, out, depth + 1);
            continue;
        }
        out.push_back(entry.rfind("minecraft:", 0) == 0 ? entry : "minecraft:" + entry);
    }
}

// The structures drawn here: the game's own id for the building and the structure_set the game places it by, with the anchor it is
// planted on (Structures::Anchor) and how far it reaches from its middle. Where a building may stand is not in this table: it is in
// the game's structure file, which names the biomes or the tag of biomes the structure may stand in.
struct Entry {
    const char* name;
    const char* set;
    int anchor;
    int radius;
};

constexpr int kSurface = 0, kSeaFloor = 1, kUnderground = 2, kBeach = 3, kNether = 4, kEndIsland = 5, kJigsaw = 6;

// The game's eighteen abandoned camps share one little camp here (they differ only in the ground they are drawn on).
const char* const kCamps[] = {"abandoned_camp_bamboo_jungle", "abandoned_camp_birch_forest", "abandoned_camp_cherry_grove", "abandoned_camp_dappled_forest",
                              "abandoned_camp_flower_forest",    "abandoned_camp_forest",        "abandoned_camp_meadow",        "abandoned_camp_old_growth_birch_forest",
                              "abandoned_camp_old_growth_pine_taiga", "abandoned_camp_old_growth_spruce_taiga", "abandoned_camp_pale_garden", "abandoned_camp_savanna",
                              "abandoned_camp_snowy_taiga",      "abandoned_camp_sparse_jungle", "abandoned_camp_swamp",         "abandoned_camp_taiga",
                              "abandoned_camp_windswept_forest", "abandoned_camp_wooded_badlands"};

}  // namespace

Structures::Structures(std::filesystem::path dataRoot, const worldgen::OverworldGenerator& generator, const BlockRegistry& registry, std::int64_t seed, int dimension)
    : root_(std::move(dataRoot)), generator_(generator), registry_(registry), seed_(seed), dimension_(dimension) {
    // The Overworld's structures. The stronghold is not here: it is on its rings, not on a grid (see placeStrongholds below).
    const Entry overworld[] = {
        {"desert_pyramid", "desert_pyramids", kSurface, 11},
        {"igloo", "igloos", kSurface, 5},
        {"village_plains", "villages", kSurface, 24},
        {"village_desert", "villages", kSurface, 24},
        {"village_savanna", "villages", kSurface, 24},
        {"village_snowy", "villages", kSurface, 24},
        {"village_taiga", "villages", kSurface, 24},
        {"swamp_hut", "swamp_huts", kSurface, 7},
        {"pillager_outpost", "pillager_outposts", kSurface, 9},
        {"ruined_portal", "ruined_portals", kSurface, 7},
        {"ruined_portal_desert", "ruined_portals", kSurface, 7},
        {"ruined_portal_jungle", "ruined_portals", kSurface, 7},
        {"ruined_portal_swamp", "ruined_portals", kSurface, 7},
        {"ruined_portal_mountain", "ruined_portals", kSurface, 7},
        {"ruined_portal_ocean", "ruined_portals", kSeaFloor, 7},
        {"mansion", "woodland_mansions", kSurface, 15},
        {"jungle_pyramid", "jungle_temples", kSurface, 9},
        {"trail_ruins", "trail_ruins", kSurface, 12},
        {"mineshaft", "mineshafts", kUnderground, 10},
        {"mineshaft_mesa", "mineshafts", kUnderground, 10},
        // (a monster room is not a structure in 26.3: it is the monster_room feature, placed ten times a chunk; it lives in
        // world/feature_geology.cpp now, so there is no grid here for it)
        {"shipwreck", "shipwrecks", kSeaFloor, 12},
        {"shipwreck_beached", "shipwrecks", kBeach, 12},
        {"monument", "ocean_monuments", kSeaFloor, 30},
        {"ocean_ruin_cold", "ocean_ruins", kSeaFloor, 10},
        {"ocean_ruin_warm", "ocean_ruins", kSeaFloor, 10},
        {"buried_treasure", "buried_treasures", kBeach, 4},
        // The two jigsaw structures of the game's own data: pieces laid out by JigsawPlacement at the structure's own
        // start_height (worldgen/structure_jigsaw_place.cpp). They reach max_distance_from_center 116 blocks out.
        {"trial_chambers", "trial_chambers", kJigsaw, 132},
        {"ancient_city", "ancient_cities", kJigsaw, 132},
    };
    // The Nether's: the fortress stands in the open middle of the Nether, at the game's height for it, and reaches seventy blocks
    // around that middle (the long bridge is sixty blocks of span, with its room at the end).
    const Entry nether[] = {
        {"fortress", "nether_complexes", kNether, 72},
    };
    // The End's: the city stands on the ground of an outer island, a tower plus the bridges out of it (and the ship at the end of one).
    const Entry end[] = {
        {"end_city", "end_cities", kEndIsland, 64},
    };
    std::vector<Entry> entries;
    if (dimension_ == 1) entries.assign(std::begin(nether), std::end(nether));
    else if (dimension_ == 2) entries.assign(std::begin(end), std::end(end));
    else entries.assign(std::begin(overworld), std::end(overworld));

    // What each kind is drawn as. The name is captured so one function can serve the kinds that differ only by biome.
    const auto buildFor = [](const std::string& name) {
        return std::function<void(const Structures&, Placer&)>([name](const Structures& self, Placer& at) {
            if (name == "desert_pyramid") return self.pyramid(at);
            if (name == "igloo") return self.igloo(at);
            if (name.rfind("village_", 0) == 0) return self.village(at, name);
            if (name == "swamp_hut") return self.swampHut(at);
            if (name == "pillager_outpost") return self.pillagerOutpost(at);
            if (name.rfind("ruined_portal", 0) == 0) return self.ruinedPortal(at, name);
            if (name == "mansion") return self.mansion(at);
            if (name == "jungle_pyramid") return self.junglePyramid(at);
            if (name == "trail_ruins") return self.trailRuins(at);
            if (name.rfind("abandoned_camp", 0) == 0) return self.abandonedCamp(at);
            if (name == "monument") return self.monument(at);
            if (name.rfind("shipwreck", 0) == 0) return self.shipwreck(at, name == "shipwreck_beached");
            if (name.rfind("ocean_ruin", 0) == 0) return self.oceanRuin(at, name == "ocean_ruin_warm");
            if (name == "buried_treasure") return self.buriedTreasure(at);
            if (name == "trial_chambers" || name == "ancient_city") return (void)self.dataJigsaw(at, name);
            if (name == "fortress") return self.fortress(at);
            if (name == "end_city") return self.endCity(at);
        });
    };

    const auto groupFor = [this](const std::string& set) -> Group& {
        for (Group& group : groups_) {
            if (group.set == set) return group;
        }
        groups_.push_back(Group{});
        groups_.back().set = set;
        return groups_.back();
    };

    // A kind joins the set it is placed by; every set is made before any kind is added to one, so no reference is left dangling.
    std::vector<std::pair<const char*, const char*>> order;
    for (const Entry& entry : entries) order.emplace_back(entry.name, entry.set);
    if (dimension_ == 0) {
        for (const char* camp : kCamps) order.emplace_back(camp, "abandoned_camp");
    }
    for (const auto& [name, set] : order) groupFor(set);

    const auto add = [&](const char* name, const char* set, int anchor, int radius) {
        Kind kind;
        kind.name = name;
        kind.anchor = static_cast<Anchor>(anchor);
        kind.radius = radius;
        kind.allowed.assign(generator_.biomes().size(), false);
        // Where it may stand: the game's own structure file names the biomes (or, more often, a tag of biomes).
        // (a desert well is no longer here: in 26.3 it is the desert_well placed feature, a `template` feature built from
        // the game's own structure/desert_well/*.nbt -- see world/feature_structure.cpp)
        kind.biomes = readBiomes(name);
        for (const std::string& biome : kind.biomes) {
            const auto id = generator_.biomes().find(biome);
            if (id != worldgen::kNoBiome) kind.allowed[id] = true;
        }
        if (kind.biomes.empty()) {
            falcon::log::line("the biomes of %s cannot be read; it will not be placed\n", name);
            return;
        }
        kind.share = shareOf(set, name);
        if (kind.anchor == Anchor::Jigsaw) {
            // The game's own piece placement: its start pool, start height, pool aliases and size, from the structure file.
            const auto spec = worldgen::readJigsawSpec(root_.string(), name);
            if (!spec) {
                falcon::log::line("the piece data of %s cannot be read; it will not be placed\n", name);
                return;
            }
            kind.jigsaw = *spec;
            kind.hasJigsaw = true;
        }
        kind.build = buildFor(name);
        kindNames_.push_back(name);
        groupFor(set).kinds.push_back(std::move(kind));
    };
    for (const Entry& entry : entries) add(entry.name, entry.set, entry.anchor, entry.radius);
    if (dimension_ == 0) {
        for (const char* camp : kCamps) add(camp, "abandoned_camp", kSurface, 8);
    }

    // Each set's grid, read from the game's own structure_set file.
    for (auto it = groups_.begin(); it != groups_.end();) {
        if (readSet(*it)) {
            ++it;
            continue;
        }
        falcon::log::line("the placement of %s cannot be read; nothing on its grid will be placed\n", it->set.c_str());
        for (const Kind& kind : it->kinds) kindNames_.erase(std::remove(kindNames_.begin(), kindNames_.end(), kind.name), kindNames_.end());
        it = groups_.erase(it);
    }
    groups_.erase(std::remove_if(groups_.begin(), groups_.end(), [](const Group& g) { return g.kinds.empty(); }), groups_.end());
    readSteps();
    // The stronghold: on its rings, in the Overworld only. Its frames are the one thing in this file a player needs to finish the
    // game, so a data set that cannot say where the rings are gets the game's own numbers (128 strongholds, 32 chunks between rings).
    if (dimension_ == 0) {
        if (!readRings(rings_)) {
            rings_ = Rings{};
            rings_.count = 128;
            rings_.distance = 32;
            rings_.spread = 3;
            falcon::log::line("the stronghold's rings cannot be read; the game's own numbers are used\n");
        }
        kindNames_.push_back("stronghold");
    }
    // A test aid: FALCON_STRUCTURE_DENSE divides the spacing of every grid, so a run that wants to look at a village or a monument
    // finds one near the spawn instead of crossing a thousand chunks. It changes where buildings land, so it is for screenshots only.
    if (const char* dense = std::getenv("FALCON_STRUCTURE_DENSE"); dense != nullptr) {
        const int divisor = std::max(1, std::atoi(dense));
        for (Group& group : groups_) {
            group.placement.spacing = std::max(1, group.placement.spacing / divisor);
            group.placement.separation = std::min(group.placement.separation, group.placement.spacing - 1);
        }
        // The stronghold's rings shrink too, so a screenshot run finds one at the spawn: the first ring is 4 * distance chunks out.
        rings_.distance = std::max(1, rings_.distance / divisor);
    }
    if (dimension_ == 0) placeStrongholds();
    falcon::log::line("structures: %zu kinds on %zu grids read from %s%s\n", kindNames_.size(), groups_.size(), root_.string().c_str(),
                      strongholds_.empty() ? "" : (", and " + std::to_string(strongholds_.size()) + " strongholds on their rings").c_str());
}


// Where a structure may stand: the game's own structure file names it, either as a biome or, more often, as a tag of biomes.
std::vector<std::string> Structures::readBiomes(const std::string& structure) const {
    std::vector<std::string> names;
    const auto doc = readJson(root_ / "data" / "minecraft" / "worldgen" / "structure" / (structure + ".json"));
    if (!doc) return names;
    const auto biomes = doc->find("biomes");
    if (biomes == doc->end()) return names;
    const std::filesystem::path tagRoot = root_ / "data" / "minecraft" / "tags" / "worldgen" / "biome";
    const auto one = [&](const std::string& ref) {
        if (!ref.empty() && ref[0] == '#') {
            collectBiomes(tagRoot, ref, names, 0);
            return;
        }
        names.push_back(ref.rfind("minecraft:", 0) == 0 ? ref : "minecraft:" + ref);
    };
    if (biomes->is_string()) one(biomes->get<std::string>());
    else if (biomes->is_array()) {
        for (const auto& value : *biomes) {
            if (value.is_string()) one(value.get<std::string>());
        }
    }
    return names;
}

bool Structures::readSet(Group& group) const {
    worldgen::SpreadPlacement placement;
    if (!worldgen::readSpreadPlacement(root_.string(), group.set, placement)) return false;
    group.placement = placement;
    group.frequency = placement.frequency;
    return true;
}

bool Structures::Placer::biomeIs(int lx, int lz, const std::string& name) const {
    const int wx = ox + lx, wz = oz + lz;
    const auto id = self.generator_.biomeAt(wx, self.generator_.surfaceHeightAt(wx, wz), wz);
    return self.generator_.biomes().name(id) == name;
}

// Whether a part of the building covering this local box reaches into the chunk being drawn. The stronghold and the end city ask
// before they lay out a room: without it every chunk a city covers would pay for the whole city.
bool Structures::Placer::touches(int lx0, int lz0, int lx1, int lz1) const {
    const int x0 = ox + std::min(lx0, lx1), x1 = ox + std::max(lx0, lx1);
    const int z0 = oz + std::min(lz0, lz1), z1 = oz + std::max(lz0, lz1);
    return x1 >= chunkX * 16 && x0 <= chunkX * 16 + 15 && z1 >= chunkZ * 16 && z0 <= chunkZ * 16 + 15;
}

// The share of a set's dice one structure takes: `nether_complexes` names the fortress at weight 2 and the bastion at weight 3, so a
// place on that grid holds a fortress two times out of five. A set that names only one structure, or whose file cannot be read, is
// all of it.
float Structures::shareOf(const std::string& set, const std::string& structure) const {
    const auto doc = readJson(root_ / "data" / "minecraft" / "worldgen" / "structure_set" / (set + ".json"));
    if (!doc) return 1.0f;
    const auto list = doc->find("structures");
    if (list == doc->end() || !list->is_array() || list->empty()) return 1.0f;
    double total = 0.0, mine = 0.0;
    bool found = false;
    for (const auto& entry : *list) {
        if (!entry.is_object()) continue;
        const std::string name = entry.value("structure", std::string());
        const double weight = std::max(1, entry.value("weight", 1));
        total += weight;
        if (name == "minecraft:" + structure || name == structure) {
            mine = weight;
            found = true;
        }
    }
    if (!found || total <= 0.0) return 1.0f;
    return static_cast<float>(mine / total);
}

// Where a structure's pieces sit in the game's own order: Structure.step() names the decoration step they are placed in, and
// the game seeds a chunk's random again for each structure of that step (WorldgenRandom.setFeatureSeed(decorationSeed,
// index, step)). The step is in the structure's file; the index is the structure's place in the registry, which holds the
// files sorted by name.
void Structures::readSteps() {
    static constexpr const char* kSteps[] = {"raw_generation", "lakes", "local_modifications", "underground_structures", "surface_structures",
                                             "strongholds", "underground_ores", "underground_decoration", "fluid_springs", "vegetal_decoration",
                                             "top_layer_modification"};
    std::map<std::string, std::string> stepOf;  // (a map: sorted, which is the registry's own order)
    std::error_code ec;
    const std::filesystem::path dir = root_ / "data" / "minecraft" / "worldgen" / "structure";
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file(ec) || entry.path().extension() != ".json") continue;
        const auto doc = readJson(entry.path());
        if (!doc) continue;
        stepOf[entry.path().stem().string()] = doc->value("step", std::string("surface_structures"));
    }
    if (stepOf.empty()) {
        falcon::log::line("the structures' steps cannot be read; their pieces are seeded as surface structures\n");
    }
    for (Group& group : groups_) {
        for (Kind& kind : group.kinds) {
            const auto it = stepOf.find(kind.name);
            const std::string step = it != stepOf.end() ? it->second : std::string("surface_structures");
            kind.step = 4;
            for (int i = 0; i < static_cast<int>(std::size(kSteps)); ++i) {
                if (step == kSteps[i]) kind.step = i;
            }
            int place = 0;
            for (const auto& [name, other] : stepOf) {
                if (name < kind.name && other == step) ++place;
            }
            kind.stepIndex = place;
        }
    }
    {
        // The stronghold is not on a grid, so it is not in a group: its step and its place in that step are read the same way.
        const auto it = stepOf.find("stronghold");
        const std::string step = it != stepOf.end() ? it->second : std::string("strongholds");
        strongholdStep_ = 4;
        for (int i = 0; i < static_cast<int>(std::size(kSteps)); ++i) {
            if (step == kSteps[i]) strongholdStep_ = i;
        }
        int place = 0;
        for (const auto& [name, other] : stepOf) {
            if (name < "stronghold" && other == step) ++place;
        }
        strongholdStepIndex_ = place;
    }
}

// ConcentricRingsStructurePlacement: the strongholds are not on a grid but on rings round the world's middle.
bool Structures::readRings(Rings& rings) const {
    const auto doc = readJson(root_ / "data" / "minecraft" / "worldgen" / "structure_set" / "strongholds.json");
    if (!doc) return false;
    const auto placement = doc->find("placement");
    if (placement == doc->end() || !placement->is_object()) return false;
    if (placement->value("type", std::string()) != "minecraft:concentric_rings") return false;
    rings.count = placement->value("count", 128);
    rings.distance = std::max(1, placement->value("distance", 32));
    rings.spread = std::max(1, placement->value("spread", 3));
    rings.salt = placement->value("salt", std::uint64_t{0});
    // The biomes the game likes a stronghold in (`preferred_biomes`, "#minecraft:stronghold_biased_to"), as a mark per biome.
    rings.preferred.assign(generator_.biomes().size(), false);
    std::vector<std::string> names;
    if (const auto preferred = placement->find("preferred_biomes"); preferred != placement->end()) {
        const std::filesystem::path tagRoot = root_ / "data" / "minecraft" / "tags" / "worldgen" / "biome";
        const auto one = [&](const std::string& ref) {
            if (!ref.empty() && ref[0] == '#') {
                collectBiomes(tagRoot, ref, names, 0);
                return;
            }
            names.push_back(ref.rfind("minecraft:", 0) == 0 ? ref : "minecraft:" + ref);
        };
        if (preferred->is_string()) one(preferred->get<std::string>());
        else if (preferred->is_array()) {
            for (const auto& value : *preferred) {
                if (value.is_string()) one(value.get<std::string>());
            }
        }
    }
    for (const std::string& name : names) {
        const auto id = generator_.biomes().find(name);
        if (id != worldgen::kNoBiome) rings.preferred[id] = true;
    }
    if (std::none_of(rings.preferred.begin(), rings.preferred.end(), [](bool mark) { return mark; })) {
        rings.preferred.assign(generator_.biomes().size(), true);  // (no tag to go by: any place in the Overworld will do)
    }
    return true;
}

// The stronghold's places: ConcentricRingsStructurePlacement's own sequence (worldgen/structure_rings.cpp), so a seed's
// strongholds are in the chunks the game puts them in - the same answer /locate structure stronghold gives on a 26.3 server.
// The placement's salt is never read (the game seeds the sequence with the level seed), and the biome search that follows it
// picks the preferred-biome chunk the game's own reservoir sample picks, out of the 112-block square round each ring place.
void Structures::placeStrongholds() {
    worldgen::RingPlacement placement;
    placement.count = rings_.count;
    placement.distance = rings_.distance;
    placement.spread = rings_.spread;
    strongholds_.clear();
    strongholdChunks_.clear();
    for (const auto& position : worldgen::generateRingPositions(generator_, placement, seed_, rings_.preferred)) {
        strongholdChunks_.push_back(position);
        strongholds_.push_back({position[0] * 16 + 8, position[1] * 16 + 8});
    }
    if (std::getenv("FALCON_STRUCTURE_LOG") != nullptr) {
        for (const auto& position : strongholdChunks_) falcon::log::line("[structure] stronghold ring chunk %d %d\n", position[0], position[1]);
    }
}

void Structures::roofEdge(Placer& at, int x0, int z0, int x1, int z1, int y, const char* stairName, Block fill) const {
    const Block north = registry_.parse(std::string(stairName) + "[facing=north]").value_or(fill);
    const Block south = registry_.parse(std::string(stairName) + "[facing=south]").value_or(fill);
    const Block west = registry_.parse(std::string(stairName) + "[facing=west]").value_or(fill);
    const Block east = registry_.parse(std::string(stairName) + "[facing=east]").value_or(fill);
    for (int z = z0; z <= z1; ++z) {
        for (int x = x0; x <= x1; ++x) {
            const bool edgeZ = z == z0 || z == z1, edgeX = x == x0 || x == x1;
            if (!edgeZ && !edgeX) {
                at.put(x, y, z, fill);
                continue;
            }
            // A stair on the corner turns with the longer side of the roof, so a corner never shows its back.
            if (edgeZ) at.put(x, y, z, z == z0 ? north : south);
            else at.put(x, y, z, x == x0 ? west : east);
        }
    }
}

void Structures::Placer::put(int lx, int ly, int lz, Block block) const {
    const int x = ox + lx - chunkX * 16, z = oz + lz - chunkZ * 16;
    if (x < 0 || x > 15 || z < 0 || z > 15 || ly < kMinY || ly >= kMaxY) return;
    const_cast<Placer*>(this)->edits.push_back({static_cast<std::uint8_t>(x), static_cast<std::uint8_t>(z), static_cast<std::int16_t>(ly), block, false});
}

void Structures::Placer::clear(int lx, int ly, int lz) const {
    const int x = ox + lx - chunkX * 16, z = oz + lz - chunkZ * 16;
    if (x < 0 || x > 15 || z < 0 || z > 15 || ly < kMinY || ly >= kMaxY) return;
    const_cast<Placer*>(this)->edits.push_back({static_cast<std::uint8_t>(x), static_cast<std::uint8_t>(z), static_cast<std::int16_t>(ly), Block::Air, true});
}

void Structures::Placer::box(int x0, int y0, int z0, int x1, int y1, int z1, Block block) const {
    for (int y = std::min(y0, y1); y <= std::max(y0, y1); ++y) {
        for (int z = std::min(z0, z1); z <= std::max(z0, z1); ++z) {
            for (int x = std::min(x0, x1); x <= std::max(x0, x1); ++x) put(x, y, z, block);
        }
    }
}

void Structures::Placer::hollow(int x0, int y0, int z0, int x1, int y1, int z1) const {
    for (int y = std::min(y0, y1); y <= std::max(y0, y1); ++y) {
        for (int z = std::min(z0, z1); z <= std::max(z0, z1); ++z) {
            for (int x = std::min(x0, x1); x <= std::max(x0, x1); ++x) clear(x, y, z);
        }
    }
}

void Structures::Placer::post(int lx, int ly, int lz, Block block, int stopAboveGround) const {
    const int ground = groundAt(lx, lz) + stopAboveGround;
    for (int y = ly; y >= ground; --y) put(lx, y, lz, block);
}

// One rebuilt section for every section the building touched, lowest first.
void Structures::Placer::apply() {
    if (edits.empty()) return;
    // Sections lowest first, and the edits of one section in the order they were made: `sort` alone would put two edits of the same
    // section in any order, and a building that lays a wall down and then cuts a doorway through it depends on the order.
    std::stable_sort(edits.begin(), edits.end(), [](const Edit& a, const Edit& b) { return sectionOf(a.y) < sectionOf(b.y); });
    std::size_t i = 0;
    while (i < edits.size()) {
        const int sy = sectionOf(edits[i].y);
        SectionBuilder builder;
        builder.load(chunk.sections[static_cast<std::size_t>(sy)]);
        for (; i < edits.size() && sectionOf(edits[i].y) == sy; ++i) {
            const Edit& e = edits[i];
            const int ly = (e.y - kMinY) & 15;
            if (e.air && self.registry_.isAir(builder.get(e.x, ly, e.z))) continue;
            builder.set(e.x, ly, e.z, e.block);
        }
        chunk.sections[static_cast<std::size_t>(sy)] = builder.build();
    }
}

int Structures::Placer::nextInt(int bound) {
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return bound > 0 ? static_cast<int>((rng >> 33) % static_cast<std::uint64_t>(bound)) : 0;
}

float Structures::Placer::nextFloat() {
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return static_cast<float>((rng >> 40) & 0xFFFFFFu) / static_cast<float>(0x1000000);
}

// One of the game's jigsaw structures (JigsawPlacement): the assembled layout is kept by worldgen, so the chunks that
// cover the same structure lay it out once. Only the blocks of this chunk are written (Placer::put drops the rest).
bool Structures::dataJigsaw(Placer& at, const std::string& name) const {
    const Kind* found = nullptr;
    for (const Group& group : groups_) {
        for (const Kind& kind : group.kinds) {
            if (kind.name == name) found = &kind;
        }
    }
    if (found == nullptr || !found->hasJigsaw) return false;
    // (the world is not read while the pieces are placed, so protected_blocks keeps nothing: an underground structure's
    // chunk holds none of the blocks that processor protects -- see assembleJigsawAt)
    const std::shared_ptr<const worldgen::JigsawPlacement> layout =
        worldgen::assembleJigsawAt(found->jigsaw, root_.string(), registry_, nullptr, seed_, at.ox >> 4, at.oz >> 4);
    if (!layout || !layout->started || layout->blocks.empty()) return false;
    // Where the structure may stand is asked at its own generation point (Structure.GenerationContext.isValidBiome): the
    // middle of the start piece, at the start height - deep down for these, not the ground above it.
    {
        const auto id = generator_.biomeAt(layout->stubX, layout->stubY, layout->stubZ);
        if (id >= found->allowed.size() || !found->allowed[id]) return false;
    }
    for (const worldgen::PlacedStructureBlock& block : layout->blocks) at.put(block.x - at.ox, block.y, block.z - at.oz, block.state);
    if (std::getenv("FALCON_STRUCTURE_LOG") != nullptr) {
        falcon::log::line("[structure] %s layout: %zu pieces, %zu blocks, %zu junctions (start chunk %d %d)\n", name.c_str(), layout->pieces.size(),
                          layout->blocks.size(), layout->junctions.size(), at.ox >> 4, at.oz >> 4);
    }
    return !layout->blocks.empty();
}

std::shared_ptr<const worldgen::Beardifier> Structures::beardFor(int chunkX, int chunkZ) const {
    // The structures of the grid whose pieces can reach this chunk: the same cells decorate walks, the same frequency roll,
    // the same generation point - a cavern is only carved round a structure this client actually builds.
    std::vector<worldgen::BeardPiece> pieces;
    std::vector<worldgen::BeardJunction> junctions;
    const int chunkMinX = chunkX * 16, chunkMinZ = chunkZ * 16;
    for (const Group& group : groups_) {
        const Kind* jigsawKind = nullptr;
        for (const Kind& kind : group.kinds) {
            if (kind.anchor == Anchor::Jigsaw && kind.hasJigsaw) jigsawKind = &kind;
        }
        if (jigsawKind == nullptr) continue;
        const int margin = std::max(1, jigsawKind->radius / 16 + 1);
        const int spacing = group.placement.spacing;
        for (int cellX = floorDiv(chunkX - margin, spacing); cellX <= floorDiv(chunkX + margin, spacing); ++cellX) {
            for (int cellZ = floorDiv(chunkZ - margin, spacing); cellZ <= floorDiv(chunkZ + margin, spacing); ++cellZ) {
                const std::array<int, 2> place = worldgen::potentialStructureChunk(group.placement, seed_, cellX, cellZ);
                const int sx = place[0], sz = place[1];
                if (std::abs(sx - chunkX) > margin || std::abs(sz - chunkZ) > margin) continue;
                if (!worldgen::structureRolls(group.placement, seed_, sx, sz)) continue;
                const std::shared_ptr<const worldgen::JigsawPlacement> layout = worldgen::assembleJigsawAt(jigsawKind->jigsaw, root_.string(), registry_, nullptr, seed_, sx, sz);
                if (!layout || !layout->started) continue;
                {
                    const auto id = generator_.biomeAt(layout->stubX, layout->stubY, layout->stubZ);
                    if (id >= jigsawKind->allowed.size() || !jigsawKind->allowed[id]) continue;
                }
                // StructurePiece.isCloseToChunk(chunkPos, 12): a piece that keeps 12 blocks off the chunk does not reach it.
                const auto close = [&](int x0, int z0, int x1, int z1) {
                    return x1 >= chunkMinX - 12 && x0 <= chunkMinX + 15 + 12 && z1 >= chunkMinZ - 12 && z0 <= chunkMinZ + 15 + 12;
                };
                for (const worldgen::PlacedPiece& piece : layout->pieces) {
                    if (!close(piece.x0, piece.z0, piece.x1, piece.z1)) continue;
                    pieces.push_back(worldgen::BeardPiece{piece.x0, piece.y0, piece.z0, piece.x1, piece.y1, piece.z1, jigsawKind->jigsaw.terrainAdjustment, piece.groundDelta});
                }
                for (const worldgen::PlacedJunction& junction : layout->junctions) {
                    // (the game keeps a junction only when it is within 12 blocks of the chunk, exclusive)
                    if (junction.x <= chunkMinX - 12 || junction.z <= chunkMinZ - 12 || junction.x >= chunkMinX + 27 || junction.z >= chunkMinZ + 27) continue;
                    junctions.push_back(worldgen::BeardJunction{junction.x, junction.y, junction.z});
                }
            }
        }
    }
    if (pieces.empty() && junctions.empty()) return nullptr;
    return std::make_shared<const worldgen::Beardifier>(std::move(pieces), std::move(junctions));
}

void Structures::decorate(Chunk& chunk, int chunkX, int chunkZ) const {
    // FALCON_STRUCTURE_LEGACY_GRID puts the buildings back where this client used to put them (a hash of the cell, not
    // the game's dice), so the comparison tool can measure what the game's own placement is worth on the same binary.
    static const bool legacyGrid = std::getenv("FALCON_STRUCTURE_LEGACY_GRID") != nullptr;
    for (const Group& group : groups_) {
        int margin = 1;
        for (const Kind& kind : group.kinds) margin = std::max(margin, kind.radius / 16 + 1);
        // The grid of this set, cell by cell around the chunk. Each cell's one place is the game's own
        // (RandomSpreadStructurePlacement.getPotentialStructureChunk), so the buildings stand where the game's do.
        const int spacing = group.placement.spacing;
        for (int cellX = floorDiv(chunkX - margin, spacing); cellX <= floorDiv(chunkX + margin, spacing); ++cellX) {
            for (int cellZ = floorDiv(chunkZ - margin, spacing); cellZ <= floorDiv(chunkZ + margin, spacing); ++cellZ) {
                std::array<int, 2> place = worldgen::potentialStructureChunk(group.placement, seed_, cellX, cellZ);
                std::uint64_t legacyHash = 0;
                if (legacyGrid) {
                    const int range = std::max(1, group.placement.spacing - group.placement.separation);
                    legacyHash = mix64(static_cast<std::uint64_t>(seed_) ^ static_cast<std::uint64_t>(group.placement.salt) ^
                                       (static_cast<std::uint64_t>(static_cast<std::uint32_t>(cellX)) * 341873128712ULL) ^
                                       (static_cast<std::uint64_t>(static_cast<std::uint32_t>(cellZ)) * 132897987541ULL));
                    place = {cellX * group.placement.spacing + static_cast<int>(legacyHash % static_cast<std::uint64_t>(range)),
                             cellZ * group.placement.spacing + static_cast<int>((legacyHash >> 32) % static_cast<std::uint64_t>(range))};
                }
                const int sx = place[0], sz = place[1];
                if (std::abs(sx - chunkX) > margin || std::abs(sz - chunkZ) > margin) continue;
                // Whether this place holds anything at all: the game rolls the set's frequency there.
                if (legacyGrid ? (group.frequency < 1.0f &&
                                  static_cast<float>((mix64(legacyHash) >> 40) & 0xFFFFFFu) / static_cast<float>(0x1000000) >= group.frequency)
                               : !worldgen::structureRolls(group.placement, seed_, sx, sz))
                    continue;
                const int ox = sx * 16 + 8;
                const int oz = sz * 16 + 8;
                for (const Kind& kind : group.kinds) {
                    // The mineshaft (and, in time, the stronghold) lays its pieces out from its start chunk instead of drawing
                    // a shape at the middle it was told of, and its pieces reach chunks either side of that middle: see
                    // mineshaftChunk below.
                    if (kind.anchor == Anchor::Underground) continue;
                    // What it stands on: dry land, the floor of the sea, a shore, a depth in the stone, the open middle of the
                    // Nether (a fortress stands at the game's height for it there, not on the ground), or an outer island's ground.
                    int oy = 0;
                    if (kind.anchor == Anchor::Nether) {
                        oy = 64;  // (the game starts a fortress at y 64, the middle of the Nether's 0..127: its bridges go out from there)
                    } else if (kind.anchor == Anchor::EndIsland) {
                        oy = generator_.surfaceHeightAt(ox, oz);
                        if (oy < 40) continue;  // (the End's void between its islands: nothing to stand on)
                    } else if (kind.anchor == Anchor::Jigsaw) {
                        // (its own start_height puts it: no ground to stand on is not a reason to skip it)
                        oy = 0;
                    } else {
                        oy = generator_.surfaceHeightAt(ox, oz);
                        if (kind.anchor == Anchor::Surface && (oy < kSeaLevel - 2 || oy >= 200)) continue;
                        if (kind.anchor == Anchor::SeaFloor && (oy > kSeaLevel - 2 || oy <= kMinY + 8)) continue;
                        if (kind.anchor == Anchor::Beach && (oy < kSeaLevel - 4 || oy > kSeaLevel + 4)) continue;
                    }
                    // The biome the game asks about is the one at the middle of the place (onTopOfChunkCenter), not every
                    // corner of the footprint: a village may straddle a border, and one that the game built must be built.
                    if (kind.anchor != Anchor::Jigsaw) {  // (a jigsaw structure tests its biome at its own generation point, in dataJigsaw)
                        const auto id = generator_.biomeAt(ox, generator_.surfaceHeightAt(ox, oz), oz);
                        if (id >= kind.allowed.size() || !kind.allowed[id]) continue;
                    }
                    // A set may hold several structures that stand everywhere in it (the Nether's fortress and bastion): each takes
                    // the share of a place that its weight in the set's file gives it, and nothing else is drawn in that place.
                    if (kind.share < 1.0f) {
                        const std::uint64_t h = mix64(static_cast<std::uint64_t>(seed_) ^ (static_cast<std::uint64_t>(static_cast<std::uint32_t>(sx)) << 32) ^
                                                      static_cast<std::uint64_t>(static_cast<std::uint32_t>(sz)));
                        const float roll = static_cast<float>((h >> 40) & 0xFFFFFFu) / static_cast<float>(0x1000000);
                        if (roll >= kind.share) continue;
                    }
                    Placer at{*this, chunk, chunkX, chunkZ, ox, oy, oz, {}, mix64(static_cast<std::uint64_t>(seed_) ^ (static_cast<std::uint64_t>(static_cast<std::uint32_t>(ox)) << 32) ^
                                                                                static_cast<std::uint64_t>(static_cast<std::uint32_t>(oz)))};
                    kind.build(*this, at);
                    if (at.edits.empty()) continue;  // (a building that found the site unfitting writes nothing)
                    at.apply();
                    if (std::getenv("FALCON_STRUCTURE_LOG") != nullptr) falcon::log::line("[structure] %s at %d %d %d\n", kind.name.c_str(), ox, oy, oz);
                    break;  // one building to a place: this is the structure whose biome this is, and the others keep off it
                }
            }
        }
    }
    decorateStrongholds(chunk, chunkX, chunkZ);
    mineshaftChunk(chunk, chunkX, chunkZ);
}

}  // namespace falcon
