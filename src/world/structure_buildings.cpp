#include "falcon/world/structures.hpp"

#include "falcon/util/log.hpp"
#include "falcon/worldgen/structure_jigsaw.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <string>
#include <tuple>

// Every building this client draws in code, one function each. They are approximations of the game's own buildings (the game reads
// them out of template files inside its jar, which this client does not read), but the shape and the materials are the game's, and
// wherever a building has a rule the game states in data — where it stands, how deep, how big — that rule is followed.
//
// A build is handed a Placer whose `oy` is the level the building stands on (the ground, the floor of the sea, or a depth in the
// stone) and whose `ox`/`oz` are the middle of its footprint. It writes blocks by their offset from that middle; anything that falls
// outside the chunk being decorated is dropped by the Placer itself. The dice (`at.nextInt`, `at.chance`) are seeded from the seed and
// the place, never from the chunk, so the same building comes out the same in every chunk it reaches into.

namespace falcon {
namespace {

constexpr int kSeaLevel = 63;

Block named(const BlockRegistry& registry, const char* name) { return registry.parse(name).value_or(Block::Air); }

}  // namespace

// The desert pyramid (the game's is 21 blocks square, three tiers of sandstone steps, a hidden room under it): a stepped block of
// sandstone on levelled ground, a treasure room at its foot with four chests, and a shaft from the top down into it.
void Structures::pyramid(Placer& at) const {
    const Block sandstone = registry_.parse("sandstone").value_or(Block::Air);
    const Block cut = registry_.parse("cut_sandstone").value_or(sandstone);
    const Block chiseled = registry_.parse("chiseled_sandstone").value_or(cut);
    const Block chest = registry_.parse("chest").value_or(Block::Air);
    if (registry_.isAir(sandstone)) return;
    // The ground under the footprint: the pyramid stands on the LOWEST of it and the terrain above is left alone. Levelling every
    // column to one height used to cut a hillside down to the base (a cliff around a flat plateau) and to raise a sandstone plinth
    // where the ground fell away. A site whose foot would be buried too deep in a slope is not built on at all.
    constexpr int kMaxRelief = 4;  // (blocks of ground variation the pyramid's foot may sink into)
    int oy = at.groundAt(0, 0), highest = oy;
    for (int z = -10; z <= 10; ++z) {
        for (int x = -10; x <= 10; ++x) {
            const int ground = at.groundAt(x, z);
            oy = std::min(oy, ground);
            highest = std::max(highest, ground);
        }
    }
    if (highest - oy > kMaxRelief) return;
    // Three tiers: 21 wide and three blocks tall, 15 wide, 9 wide, then a small cap.
    at.box(-10, oy, -10, 10, oy + 2, 10, sandstone);
    at.box(-7, oy + 3, -7, 7, oy + 5, 7, sandstone);
    at.box(-4, oy + 6, -4, 4, oy + 8, 4, cut);
    at.box(-2, oy + 9, -2, 2, oy + 10, 2, cut);
    at.box(-1, oy + 11, -1, 1, oy + 11, 1, chiseled);
    // The cut edges of each tier, so the steps read as steps.
    for (const int tier : {3, 6, 9}) {
        const int half = tier == 3 ? 7 : tier == 6 ? 4 : 2;
        for (int i = -half; i <= half; ++i) {
            at.put(i, oy + tier, -half, cut);
            at.put(i, oy + tier, half, cut);
            at.put(-half, oy + tier, i, cut);
            at.put(half, oy + tier, i, cut);
        }
    }
    // The treasure room: a 7 by 7 chamber in the foot of the pyramid, with a chest in each corner.
    at.hollow(-3, oy + 1, -3, 3, oy + 3, 3);
    at.box(-3, oy, -3, 3, oy, 3, sandstone);
    if (!registry_.isAir(chest)) {
        for (const auto& [x, z] : {std::pair{-2, -2}, std::pair{2, -2}, std::pair{-2, 2}, std::pair{2, 2}}) at.put(x, oy + 1, z, chest);
    }
    // The shaft: three blocks square from the top of the pyramid down into the room, with its neck one block wide at the top.
    at.hollow(0, oy + 4, 0, 0, oy + 11, 0);
    at.hollow(-1, oy + 4, -1, 1, oy + 4, 1);
    at.box(0, oy + 12, 0, 0, oy + 12, 0, chiseled);  // (the cap, broken open by the shaft)
    at.clear(0, oy + 12, 0);
}

// The igloo (the game's is a dome of snow seven blocks round, 4 high, with a room under its floor reached by a ladder against the
// wall): a snow dome with a doorway, a floor, and a small cellar under it with a chest and a ladder up to the opening.
void Structures::igloo(Placer& at) const {
    const Block snow = registry_.parse("snow_block").value_or(Block::Air);
    const Block chest = registry_.parse("chest").value_or(Block::Air);
    const Block ladder = registry_.parse("ladder").value_or(Block::Air);
    if (registry_.isAir(snow)) return;
    const int oy = at.oy;
    for (int z = -3; z <= 3; ++z) {
        for (int x = -3; x <= 3; ++x) {
            if (std::abs(x) == 3 && std::abs(z) == 3) continue;  // (the corners cut away, as a round dome has none)
            const int ground = at.groundAt(x, z);
            for (int y = std::max(ground + 1, oy - 6); y <= oy; ++y) at.put(x, y, z, snow);
            for (int y = oy + 1; y <= ground; ++y) at.clear(x, y, z);
        }
    }
    // Walls 2 high round a 5 by 5 inside, then a ring of snow stepping in for the roof.
    at.box(-3, oy + 1, -3, 3, oy + 2, 3, snow);
    at.hollow(-2, oy + 1, -2, 2, oy + 2, 2);
    at.box(-2, oy + 3, -2, 2, oy + 3, 2, snow);
    at.box(-1, oy + 4, -1, 1, oy + 4, 1, snow);
    at.hollow(-1, oy + 3, -1, 1, oy + 3, 1);
    // The doorway, on the south side.
    at.clear(0, oy + 1, 3);
    at.clear(0, oy + 2, 3);
    // The floor, with the way down in the middle of the north wall, and the cellar under it.
    at.box(-2, oy, -2, 2, oy, 2, snow);
    at.clear(0, oy, -2);
    at.hollow(-2, oy - 3, -2, 2, oy - 1, 2);
    at.box(-2, oy - 4, -2, 2, oy - 4, 2, snow);
    if (!registry_.isAir(ladder)) {
        const Block against = registry_.with(ladder, "facing", "south");  // (a ladder in the shaft, its back to the north wall)
        for (int y = oy - 3; y <= oy; ++y) at.put(0, y, -2, against);
    }
    if (!registry_.isAir(chest)) at.put(1, oy - 3, 1, chest);
}

// A village, from the game's own pieces (worldgen/structure_jigsaw.hpp): the town-centre template that its structure file
// names, its houses, streets and terminators drawn from the game's template pools and joined through their jigsaw blocks,
// turned as the game turns them and processed as its processor lists say. The old hand-made village below stays as the
// fallback for a data set that has no templates at all (a bare install), so a village still appears there.
void Structures::village(Placer& at, const std::string& variant) const {
    if (villageFromTemplates(at, variant)) return;
    villageApproximation(at, variant);
}

bool Structures::villageFromTemplates(Placer& at, const std::string& variant) const {
    const std::optional<worldgen::JigsawSpec> spec = worldgen::readJigsawSpec(root_.string(), "minecraft:" + variant);
    if (!spec) return false;
    const int ground = at.groundAt(0, 0);
    // The game's project_start_to_heightmap puts the start piece's corner on the first air above the ground.
    const worldgen::JigsawResult placed = worldgen::assembleJigsaw(*spec, root_.string(), registry_, static_cast<std::uint64_t>(seed_) ^ std::uint64_t{0x5EED},
                                                                  at.ox, ground + 1, at.oz);
    if (!placed.started || placed.blocks.empty()) return false;
    falcon::log::line("structure: %s from the game's templates: %d pieces, %zu blocks, %d connectors unfilled\n", variant.c_str(), placed.pieces,
                      placed.blocks.size(), placed.connectorsLeft);
    for (const worldgen::PlacedStructureBlock& block : placed.blocks) at.put(block.x - at.ox, block.y, block.z - at.oz, block.state);
    return true;
}

void Structures::villageApproximation(Placer& at, const std::string& variant) const {
    const bool desert = variant == "village_desert", savanna = variant == "village_savanna";
    const bool snowy = variant == "village_snowy", taiga = variant == "village_taiga";
    const bool conifer = snowy || taiga;
    const Block log = named(registry_, desert ? "cut_sandstone" : savanna ? "acacia_log" : conifer ? "spruce_log" : "oak_log");
    const Block plank = named(registry_, desert ? "smooth_sandstone" : savanna ? "acacia_planks" : conifer ? "spruce_planks" : "oak_planks");
    const Block base = named(registry_, desert ? "sandstone" : savanna ? "terracotta" : "cobblestone");
    const Block path = named(registry_, desert ? "smooth_sandstone" : "dirt_path");
    const Block pane = named(registry_, "glass_pane");
    const Block lantern = named(registry_, "lantern");
    const Block water = named(registry_, "water");
    const Block farmland = named(registry_, "farmland");
    const Block hay = named(registry_, "hay_block");
    const Block crop[3] = {registry_.parse("wheat[age=7]").value_or(Block::Air), registry_.parse("carrots[age=7]").value_or(Block::Air),
                           registry_.parse("potatoes[age=7]").value_or(Block::Air)};
    if (registry_.isAir(plank) || registry_.isAir(log) || registry_.isAir(base)) return;

    // A path of the village's own ground from one place to another, with the grass and the trees over it taken away.
    const auto pathTo = [&](int x0, int z0, int x1, int z1) {
        const int steps = std::max(std::abs(x1 - x0), std::abs(z1 - z0));
        for (int i = 0; i <= steps; ++i) {
            const int x = x0 + (x1 - x0) * i / std::max(1, steps), z = z0 + (z1 - z0) * i / std::max(1, steps);
            const int ground = at.groundAt(x, z);
            at.put(x, ground, z, path);
            at.clear(x, ground + 1, z);
            at.clear(x, ground + 2, z);
        }
    };

    // A house: floor, walls of the biome's wood with the corners in its log, windows, a doorway on the side that faces the well,
    // and a roof that steps in twice. The foundation goes down to whatever the ground is doing, so no house floats on a slope.
    const auto house = [&](int hx, int hz, int doorX, int doorZ) {
        const int gy = at.groundAt(hx, hz);
        for (int z = -3; z <= 3; ++z) {
            for (int x = -3; x <= 3; ++x) at.post(hx + x, gy - 1, hz + z, base);
        }
        at.box(hx - 3, gy, hz - 3, hx + 3, gy, hz + 3, plank);
        at.hollow(hx - 2, gy + 1, hz - 2, hx + 2, gy + 4, hz + 2);
        for (int y = gy + 1; y <= gy + 3; ++y) {
            for (int i = -3; i <= 3; ++i) {
                const bool end = std::abs(i) == 3;
                at.put(hx + i, y, hz - 3, end ? log : plank);
                at.put(hx + i, y, hz + 3, end ? log : plank);
                at.put(hx - 3, y, hz + i, end ? log : plank);
                at.put(hx + 3, y, hz + i, end ? log : plank);
            }
        }
        at.put(hx, gy + 2, hz - 3, pane);
        at.put(hx, gy + 2, hz + 3, pane);
        at.put(hx - 3, gy + 2, hz, pane);
        at.put(hx + 3, gy + 2, hz, pane);
        // The doorway (two blocks high, in the wall the path arrives at) and the light inside.
        at.clear(hx + doorX, gy + 1, hz + doorZ);
        at.clear(hx + doorX, gy + 2, hz + doorZ);
        if (!registry_.isAir(lantern)) at.put(hx - doorX, gy + 3, hz - doorZ, lantern);
        roofEdge(at, hx - 4, hz - 4, hx + 4, hz + 4, gy + 4, desert ? "smooth_sandstone_stairs" : savanna ? "acacia_stairs" : conifer ? "spruce_stairs" : "oak_stairs", plank);
        roofEdge(at, hx - 2, hz - 2, hx + 2, hz + 2, gy + 5, desert ? "smooth_sandstone_stairs" : savanna ? "acacia_stairs" : conifer ? "spruce_stairs" : "oak_stairs", plank);
        at.box(hx, gy + 6, hz, hx, gy + 6, hz, plank);
        if (!registry_.isAir(lantern)) at.put(hx + doorX, gy + 3, hz + doorZ, lantern);
    };

    // The well: a ring of the village's stone with a pool of water in it, four posts and a flat roof over them.
    const int wy = at.groundAt(0, 0);
    at.box(-2, wy, -2, 2, wy, 2, base);
    at.hollow(-1, wy, -1, 1, wy, 1);
    at.put(-1, wy - 1, -1, water);
    at.put(0, wy - 1, -1, water);
    at.put(1, wy - 1, -1, water);
    at.put(-1, wy - 1, 0, water);
    at.put(0, wy - 1, 0, water);
    at.put(1, wy - 1, 0, water);
    at.put(-1, wy - 1, 1, water);
    at.put(0, wy - 1, 1, water);
    at.put(1, wy - 1, 1, water);
    for (const auto& [x, z] : {std::pair{-2, -2}, std::pair{2, -2}, std::pair{-2, 2}, std::pair{2, 2}}) {
        at.put(x, wy + 1, z, log);
        at.put(x, wy + 2, z, log);
    }
    for (int i = -2; i <= 2; ++i) {
        if (std::abs(i) == 2) continue;  // (the middle stays open, as a well's roof does)
        at.put(i, wy + 3, -2, base);
        at.put(i, wy + 3, 2, base);
        at.put(-2, wy + 3, i, base);
        at.put(2, wy + 3, i, base);
    }

    // Five houses round the well, a path to each, and a farm beside one of them.
    const std::array<std::array<int, 4>, 5> houses{{{-11, -3, 3, 0}, {3, -12, 0, 3}, {-3, 12, 0, -3}, {12, 3, -3, 0}, {-17, 17, 0, 3}}};
    for (const auto& h : houses) {
        house(h[0], h[1], h[2], h[3]);
        pathTo(0, 0, h[0] + h[2], h[1] + h[3]);
    }
    const int fx = -14, fz = 5;
    const int fy = at.groundAt(fx, fz);
    at.box(fx - 3, fy, fz - 3, fx + 3, fy, fz + 3, farmland);
    for (int i = -3; i <= 3; ++i) {
        at.put(fx - 3, fy + 1, fz + i, log);
        at.put(fx + 3, fy + 1, fz + i, log);
        at.put(fx + i, fy + 1, fz - 3, log);
        at.put(fx + i, fy + 1, fz + 3, log);
        at.put(fx, fy, fz + i, water);  // (the channel the crop rows are watered from)
    }
    for (int z = -2; z <= 2; ++z) {
        for (int x = -2; x <= 2; ++x) {
            if (x == 0) continue;
            at.put(fx + x, fy + 1, fz + z, crop[static_cast<std::size_t>(at.nextInt(3))]);
        }
    }
    pathTo(0, 0, fx, fz + 4);
    if (!registry_.isAir(hay)) {
        at.put(fx + 2, fy + 1, fz - 2, hay);
        at.put(fx + 2, fy + 2, fz - 2, hay);
    }
}

// The witch hut (a hut on legs over the water of a swamp): a floor of spruce on four posts, walls with a doorway, a roof of spruce
// stepping up to a point, and a cauldron and a crafting table inside. The game's is where a witch lives; here it is the hut alone.
void Structures::swampHut(Placer& at) const {
    const Block log = named(registry_, "spruce_log");
    const Block plank = named(registry_, "spruce_planks");
    const Block stair = named(registry_, "spruce_stairs");
    const Block cauldron = named(registry_, "cauldron");
    const Block table = named(registry_, "crafting_table");
    if (registry_.isAir(plank) || registry_.isAir(log)) return;
    const int floor = at.oy + 1;
    for (const auto& [x, z] : {std::pair{-3, -3}, std::pair{3, -3}, std::pair{-3, 3}, std::pair{3, 3}}) at.post(x, floor - 1, z, log);  // (the legs, down into the water)
    at.box(-3, floor, -3, 3, floor, 3, plank);
    at.hollow(-2, floor + 1, -2, 2, floor + 3, 2);
    for (int y = floor + 1; y <= floor + 2; ++y) {
        at.box(-3, y, -3, 3, y, 3, plank);
        at.hollow(-2, y, -2, 2, y, 2);
        at.box(-3, y, -3, -3, y, -3, log);
        at.box(3, y, 3, 3, y, 3, log);
        at.box(-3, y, 3, -3, y, 3, log);
        at.box(3, y, -3, 3, y, -3, log);
    }
    at.clear(0, floor + 1, 3);
    at.clear(0, floor + 2, 3);  // (the doorway)
    roofEdge(at, -4, -4, 4, 4, floor + 3, "spruce_stairs", plank);
    roofEdge(at, -2, -2, 2, 2, floor + 4, "spruce_stairs", plank);
    at.box(-1, floor + 5, -1, 1, floor + 5, 1, plank);
    at.box(0, floor + 6, 0, 0, floor + 6, 0, plank);
    if (!registry_.isAir(cauldron)) at.put(1, floor + 1, 1, cauldron);
    if (!registry_.isAir(table)) at.put(-1, floor + 1, -1, table);
    (void)stair;
}

// A pillager outpost: a tower of dark oak three floors tall with a ladder up it and a railed platform on top, and a wool tent with a
// campfire beside it, which is what the game's outpost is (its tower is a template with four floors; this one has three).
void Structures::pillagerOutpost(Placer& at) const {
    const Block log = named(registry_, "dark_oak_log");
    const Block plank = named(registry_, "dark_oak_planks");
    const Block fence = named(registry_, "dark_oak_fence");
    const Block ladder = named(registry_, "ladder");
    const Block wool = named(registry_, "white_wool");
    const Block campfire = named(registry_, "campfire");
    const Block hay = named(registry_, "hay_block");
    const Block chest = named(registry_, "chest");
    if (registry_.isAir(plank) || registry_.isAir(log)) return;
    const int gy = at.oy;
    // The tower: a 5 by 5 shaft, four blocks to a floor, with a window on every floor and the corners in log.
    for (int y = gy + 1; y <= gy + 12; ++y) {
        for (int z = -2; z <= 2; ++z) {
            for (int x = -2; x <= 2; ++x) {
                const bool corner = std::abs(x) == 2 && std::abs(z) == 2;
                const bool edge = std::abs(x) == 2 || std::abs(z) == 2;
                if (!edge) continue;
                at.put(x, y, z, corner ? log : plank);
            }
        }
    }
    at.hollow(-1, gy + 1, -1, 1, gy + 12, 1);
    for (const int y : {gy + 3, gy + 7, gy + 11}) {
        at.put(0, y, -2, fence);
        at.put(0, y, 2, fence);
        at.put(-2, y, 0, fence);
        at.put(2, y, 0, fence);
    }
    if (!registry_.isAir(ladder)) {
        const Block up = registry_.with(ladder, "facing", "south");
        for (int y = gy + 1; y <= gy + 12; ++y) at.put(0, y, 1, up);
    }
    // The platform on top, its railing, and the little roof over the middle of it.
    at.box(-3, gy + 13, -3, 3, gy + 13, 3, plank);
    for (int i = -3; i <= 3; ++i) {
        for (const auto& [x, z] : {std::pair{i, -3}, std::pair{i, 3}, std::pair{-3, i}, std::pair{3, i}}) {
            if (!registry_.isAir(fence)) at.put(x, gy + 14, z, fence);
        }
    }
    at.box(-2, gy + 16, -2, 2, gy + 16, 2, plank);
    for (const auto& [x, z] : {std::pair{-2, -2}, std::pair{2, -2}, std::pair{-2, 2}, std::pair{2, 2}}) {
        for (int y = gy + 14; y <= gy + 15; ++y) at.put(x, y, z, log);
    }
    // The tent and the camp: a wool roof on fence posts, a campfire, a chest and hay under it.
    const int tx = 6, tz = 2;
    const int ty = at.groundAt(tx, tz);
    for (const auto& [x, z] : {std::pair{-2, -2}, std::pair{2, -2}, std::pair{-2, 2}, std::pair{2, 2}}) {
        if (!registry_.isAir(fence)) {
            at.put(tx + x, ty + 1, tz + z, fence);
            at.put(tx + x, ty + 2, tz + z, fence);
        }
    }
    if (!registry_.isAir(wool)) {
        at.box(tx - 2, ty + 3, tz - 2, tx + 2, ty + 3, tz + 2, wool);
        at.put(tx, ty + 4, tz, wool);
    }
    if (!registry_.isAir(campfire)) at.put(tx, ty + 1, tz, campfire);
    if (!registry_.isAir(chest)) at.put(tx - 2, ty + 1, tz, chest);
    if (!registry_.isAir(hay)) at.put(tx + 2, ty + 1, tz + 2, hay);
}

// A ruined portal: the obsidian frame of a nether portal with a quarter of it turned to crying obsidian and some of it broken away,
// standing in a patch of the Nether that came through with it (netherrack, magma and a block of gold), which is what the game's is.
void Structures::ruinedPortal(Placer& at, const std::string& variant) const {
    const Block obsidian = named(registry_, "obsidian");
    const Block crying = named(registry_, "crying_obsidian");
    const Block netherrack = named(registry_, "netherrack");
    const Block magma = named(registry_, "magma_block");
    const Block gold = named(registry_, "gold_block");
    const Block chest = named(registry_, "chest");
    if (registry_.isAir(obsidian)) return;
    const bool jungle = variant == "ruined_portal_jungle";
    const int oy = at.oy;
    // The frame: four blocks wide and five tall, so the mouth is two by three, with a quarter of its blocks crying and some gone.
    int standing = 0;
    for (int y = 0; y <= 4; ++y) {
        for (int x = -1; x <= 2; ++x) {
            const bool frame = y == 0 || y == 4 || x == -1 || x == 2;
            if (!frame) continue;
            if (at.chance(0.18f)) continue;  // (broken away)
            const Block block = at.chance(0.25f) && !registry_.isAir(crying) ? crying : obsidian;
            at.put(x, oy + y, 0, block);
            ++standing;
        }
    }
    // The ground that came with it: a patch of netherrack, a block of magma, and a block of gold or a chest beside the frame.
    const int gx = 7, gz = 7;
    for (int x = -2; x <= 3; ++x) {
        for (int z = -2; z <= 2; ++z) {
            if (at.chance(0.35f)) continue;
            const int ground = at.groundAt(x, z);
            at.put(x, ground, z, at.chance(0.12f) && !registry_.isAir(magma) ? magma : netherrack);
            at.clear(x, ground + 1, z);
        }
    }
    if (!registry_.isAir(gold) && at.chance(0.3f)) at.put(3, at.groundAt(3, 2) + 1, 2, gold);
    else if (!registry_.isAir(chest) && standing < 12) at.put(3, at.groundAt(3, 2) + 1, 2, chest);
    if (jungle && !registry_.isAir(netherrack)) {
        for (int i = 0; i < 6; ++i) {
            const int x = at.nextInt(gx) - 2, z = at.nextInt(gz) - 3;
            at.put(x, at.groundAt(x, z) + 1, z, named(registry_, "mossy_cobblestone"));
        }
    }
}

// A woodland mansion: a keep of dark oak twenty by sixteen and three floors tall, with a doorway at the front, windows, and rooms
// inside parted by walls of planks. The game's mansion is far bigger and made of many templates; this is the same wood and shape.
void Structures::mansion(Placer& at) const {
    const Block log = named(registry_, "dark_oak_log");
    const Block plank = named(registry_, "dark_oak_planks");
    const Block base = named(registry_, "cobblestone");
    const Block pane = named(registry_, "glass_pane");
    const Block cobweb = named(registry_, "cobweb");
    const Block chest = named(registry_, "chest");
    const Block lantern = named(registry_, "lantern");
    if (registry_.isAir(plank) || registry_.isAir(log)) return;
    constexpr int kx = 9, kz = 7, kFloor = 4;
    const int oy = at.oy;
    // The foundation, then the three floors (walls, windows and a parting wall to each).
    for (int z = -kz; z <= kz; ++z) {
        for (int x = -kx; x <= kx; ++x) at.post(x, oy - 1, z, base);
    }
    for (int floorIndex = 0; floorIndex < 3; ++floorIndex) {
        const int y0 = oy + floorIndex * (kFloor + 1);
        at.box(-kx, y0, -kz, kx, y0, kz, plank);
        at.hollow(-kx + 1, y0 + 1, -kz + 1, kx - 1, y0 + kFloor, kz - 1);
        for (int y = y0 + 1; y <= y0 + kFloor; ++y) {
            for (int i = -kx; i <= kx; ++i) {
                at.put(i, y, -kz, plank);
                at.put(i, y, kz, plank);
            }
            for (int i = -kz; i <= kz; ++i) {
                at.put(-kx, y, i, plank);
                at.put(kx, y, i, plank);
            }
            for (const auto& [x, z] : {std::pair{-kx, -kz}, std::pair{kx, -kz}, std::pair{-kx, kz}, std::pair{kx, kz}}) at.put(x, y, z, log);
        }
        for (int i = -2; i <= 2; i += 4) {
            at.put(i, y0 + 2, -kz, pane);
            at.put(i, y0 + 2, kz, pane);
            at.put(-kx, y0 + 2, i, pane);
            at.put(kx, y0 + 2, i, pane);
        }
        // A parting wall, with a way through it, and the webs and the lanterns of a place nobody has kept up.
        for (int z = -kz + 1; z <= kz - 1; ++z) {
            at.put(0, y0 + 1, z, plank);
            at.put(0, y0 + 2, z, plank);
        }
        at.clear(0, y0 + 1, 0);
        at.clear(0, y0 + 2, 0);
        if (!registry_.isAir(cobweb)) {
            for (int i = 0; i < 4; ++i) at.put(at.nextInt(2 * kx - 2) - kx + 1, y0 + kFloor, at.nextInt(2 * kz - 2) - kz + 1, cobweb);
        }
        if (!registry_.isAir(lantern)) at.put(kx - 1, y0 + kFloor, kz - 1, lantern);
    }
    // The doorway at the front (south), a chest in a back room, and the roof stepping in over the top floor.
    const int top = oy + 2 * (kFloor + 1) + kFloor;
    at.clear(0, oy + 1, kz);
    at.clear(1, oy + 1, kz);
    at.clear(0, oy + 2, kz);
    at.clear(1, oy + 2, kz);
    if (!registry_.isAir(chest)) at.put(kx - 1, oy + 1, -kz + 1, chest);
    for (int i = 0; i < 3; ++i) {
        const int x0 = -kx + i * 2, x1 = kx - i * 2, z0 = -kz + i * 2, z1 = kz - i * 2;
        if (x0 > x1 || z0 > z1) break;
        at.box(x0, top + 1 + i, z0, x1, top + 1 + i, z1, i == 2 ? log : plank);
    }
}

// A jungle pyramid (the game's is a temple of mossy cobblestone in tiers with a treasure room inside and a staircase up one side).
void Structures::junglePyramid(Placer& at) const {
    const Block mossy = named(registry_, "mossy_cobblestone");
    const Block cobble = named(registry_, "cobblestone");
    const Block chiseled = named(registry_, "chiseled_stone_bricks");
    const Block stair = named(registry_, "cobblestone_stairs");
    const Block chest = named(registry_, "chest");
    const Block vine = named(registry_, "vine");
    if (registry_.isAir(mossy) || registry_.isAir(cobble)) return;
    const int oy = at.oy;
    // Three tiers, 11 then 7 then 3 square, the lower two of mossy cobblestone and the top of chiseled stone.
    at.box(-5, oy, -5, 5, oy + 2, 5, mossy);
    at.box(-3, oy + 3, -3, 3, oy + 5, 3, mossy);
    at.box(-1, oy + 6, -1, 1, oy + 8, 1, registry_.isAir(chiseled) ? cobble : chiseled);
    for (int i = -5; i <= 5; ++i) {
        for (const auto& [x, z] : {std::pair{i, -5}, std::pair{i, 5}, std::pair{-5, i}, std::pair{5, i}}) {
            if (at.chance(0.18f)) at.put(x, oy + 2, z, cobble);  // (the moss worn off, or the stone cracked)
        }
    }
    // The staircase up the south side, and the treasure room under the middle with two chests.
    if (!registry_.isAir(stair)) {
        for (int i = 0; i < 3; ++i) {
            at.put(0, oy + 1 + i, 4 - i, registry_.parse("cobblestone_stairs[facing=south]").value_or(stair));
        }
    }
    at.hollow(-2, oy + 1, -2, 2, oy + 3, 2);
    if (!registry_.isAir(chest)) {
        at.put(-1, oy + 4, -1, chest);
        at.put(1, oy + 4, 1, chest);
    }
    at.hollow(0, oy + 4, 0, 0, oy + 6, 0);  // (the shaft from the top down into it)
    if (!registry_.isAir(vine)) {
        const Block hanging = registry_.with(vine, "south", "true");
        for (int i = -4; i <= 4; i += 2) {
            at.put(i, oy + 2, -5, hanging);
            at.put(-5, oy + 2, i, hanging);
        }
    }
}

// Trail ruins: what is left of a building of mud bricks on a mound of gravel and coarse dirt, with the terracotta floor of a room
// and a few of its walls still standing. The game's are five buried templates of mud brick and terracotta.
void Structures::trailRuins(Placer& at) const {
    const Block gravel = named(registry_, "gravel");
    const Block dirt = named(registry_, "coarse_dirt");
    const Block mud = named(registry_, "mud_bricks");
    const Block packedMud = named(registry_, "packed_mud");
    const Block terracotta = named(registry_, "terracotta");
    if (registry_.isAir(gravel) || registry_.isAir(dirt)) return;
    const int oy = at.oy;
    // The mound: a four by four of gravel and coarse dirt with one block of mud brick showing through.
    for (int x = -4; x <= 4; ++x) {
        for (int z = -4; z <= 4; ++z) {
            if (at.chance(0.25f)) continue;
            const int ground = at.groundAt(x, z);
            at.put(x, ground, z, at.chance(0.3f) ? dirt : gravel);
        }
    }
    // The tower: a three by three of mud bricks four high, with two thirds of it fallen away.
    for (int y = oy; y <= oy + 4; ++y) {
        for (int x = -1; x <= 1; ++x) {
            for (int z = -1; z <= 1; ++z) {
                if (x == 0 && z == 0) continue;
                if (at.chance(0.55f)) continue;
                at.put(x, y, z, registry_.isAir(mud) ? gravel : mud);
            }
        }
    }
    // The floor of a room beside it, in squares of terracotta, with the odd course of packed mud.
    for (int x = 2; x <= 5; ++x) {
        for (int z = -3; z <= 0; ++z) {
            const int ground = at.groundAt(x, z);
            if (packedMud != Block::Air && (x + z) % 3 == 0) at.put(x, ground, z, packedMud);
            else if (terracotta != Block::Air) at.put(x, ground, z, terracotta);
            else at.put(x, ground, z, gravel);
        }
    }
    for (int z = -3; z <= 0; ++z) {
        if (at.chance(0.5f)) continue;
        const int ground = at.groundAt(5, z);
        at.put(5, ground + 1, z, terracotta != Block::Air ? terracotta : gravel);
    }
}

// An abandoned camp: a tent of white wool on posts, a campfire still burning in front of it, a chest and a barrel left behind, and
// hay for the animal that is gone. The game's camps are eighteen small templates, one for each wood; this is one of them.
void Structures::abandonedCamp(Placer& at) const {
    const Block wool = named(registry_, "white_wool");
    const Block fence = named(registry_, "oak_fence");
    const Block campfire = named(registry_, "campfire");
    const Block chest = named(registry_, "chest");
    const Block barrel = named(registry_, "barrel");
    const Block hay = named(registry_, "hay_block");
    const Block log = named(registry_, "stripped_oak_log");
    if (registry_.isAir(wool)) return;
    const int oy = at.oy;
    // The tent: four posts with a wool roof over them and the front left open.
    for (const auto& [x, z] : {std::pair{-1, -1}, std::pair{1, -1}, std::pair{-1, 2}, std::pair{1, 2}}) {
        if (!registry_.isAir(fence)) {
            at.put(x, oy + 1, z, fence);
            at.put(x, oy + 2, z, fence);
        }
    }
    at.box(-2, oy + 3, -2, 2, oy + 3, 3, wool);
    at.box(-1, oy + 4, -1, 1, oy + 4, 2, wool);
    at.put(0, oy + 5, 0, wool);
    // The camp: the fire, the chest under the tent, the barrel and the hay beside it, and a log to sit on.
    if (!registry_.isAir(campfire)) at.put(0, oy + 1, 3, campfire);
    if (!registry_.isAir(chest)) at.put(1, oy + 1, 1, chest);
    if (!registry_.isAir(barrel)) at.put(4, oy + 1, 0, barrel);
    if (!registry_.isAir(hay)) {
        at.put(0, oy + 1, -1, hay);
        at.put(0, oy + 2, -1, hay);
    }
    if (!registry_.isAir(log)) {
        for (int i = -1; i <= 1; ++i) at.put(3 + i, oy + 1, 2, log);
    }
}

// An ocean monument (the game's is a hall of prismarine fifty-eight blocks square with three tiers of wings and a room of gold in
// the middle): a prismarine keep with sea lanterns in its walls and a room of gold at its heart. Guardians are not in yet.
void Structures::monument(Placer& at) const {
    const Block prismarine = named(registry_, "prismarine");
    const Block bricks = named(registry_, "prismarine_bricks");
    const Block dark = named(registry_, "dark_prismarine");
    const Block lantern = named(registry_, "sea_lantern");
    const Block gold = named(registry_, "gold_block");
    if (registry_.isAir(bricks) || registry_.isAir(dark)) return;
    const int oy = at.oy;
    // Three tiers of walls, 25 then 21 then 17 square, the lower one of bricks and the others of prismarine, on a floor of dark
    // prismarine. The inside is left clear, with the room of gold at the bottom of it.
    at.box(-12, oy - 1, -12, 12, oy, 12, dark);
    at.box(-12, oy + 1, -12, 12, oy + 5, 12, bricks);
    at.hollow(-11, oy + 1, -11, 11, oy + 5, 11);
    at.box(-10, oy + 6, -10, 10, oy + 8, 10, prismarine);
    at.hollow(-9, oy + 6, -9, 9, oy + 8, 9);
    at.box(-8, oy + 9, -8, 8, oy + 10, 8, prismarine);
    at.hollow(-7, oy + 9, -7, 7, oy + 10, 7);
    at.box(-4, oy + 11, -4, 4, oy + 13, 4, prismarine);
    at.hollow(-3, oy + 11, -3, 3, oy + 13, 3);
    at.box(-2, oy + 14, -2, 2, oy + 15, 2, prismarine);
    at.box(-1, oy + 16, -1, 1, oy + 16, 1, bricks);
    // The wings on the four corners, each two blocks of dark prismarine and a lantern.
    for (const auto& [x, z] : {std::pair{-9, -9}, std::pair{9, -9}, std::pair{-9, 9}, std::pair{9, 9}}) {
        at.box(x - 1, oy + 1, z - 1, x + 1, oy + 6, z + 1, dark);
        at.hollow(x, oy + 1, z, x, oy + 5, z);
        if (!registry_.isAir(lantern)) at.put(x, oy + 6, z, lantern);
    }
    if (!registry_.isAir(lantern)) {
        for (int i = -11; i <= 11; i += 5) {
            at.put(i, oy + 4, -12, lantern);
            at.put(i, oy + 4, 12, lantern);
            at.put(-12, oy + 4, i, lantern);
            at.put(12, oy + 4, i, lantern);
        }
    }
    // The room of gold: a shell of prismarine with gold on every face of it, in the middle of the hall.
    at.box(-2, oy + 1, -2, 2, oy + 4, 2, prismarine);
    at.hollow(-1, oy + 2, -1, 1, oy + 3, 1);
    if (!registry_.isAir(gold)) {
        for (const auto& [x, y, z] : {std::tuple{-2, 2, 0}, std::tuple{2, 2, 0}, std::tuple{0, 2, -2}, std::tuple{0, 2, 2}, std::tuple{0, 3, 0}, std::tuple{-1, 2, -1}, std::tuple{1, 3, 1}}) {
            at.put(x, oy + y, z, gold);
        }
    }
}

// A shipwreck: a hull of planks with a deck, a mast and a cabin, broken open in places, which is what the game's wrecks are (they
// come in three woods and one of them is beached; this one is the oak-and-dark-oak hull of the game's, whole enough to walk on).
void Structures::shipwreck(Placer& at, bool beached) const {
    const Block plank = named(registry_, "dark_oak_planks");
    const Block hull = named(registry_, "spruce_planks");
    const Block log = named(registry_, "dark_oak_log");
    const Block mast = named(registry_, "spruce_log");
    const Block fence = named(registry_, "spruce_fence");
    const Block chest = named(registry_, "chest");
    const Block wool = named(registry_, "white_wool");
    if (registry_.isAir(plank) || registry_.isAir(hull)) return;
    const int oy = at.oy;
    // The hull: a bottom three blocks wide, two courses of sides five wide with the hold hollowed out of them, and a deck over it
    // with a hole where the sea came in.
    at.box(-5, oy, -1, 5, oy, 1, hull);
    for (int y = 1; y <= 2; ++y) {
        at.box(-5, oy + y, -2, 5, oy + y, 2, hull);
        for (int x = -4; x <= 4; ++x) {
            for (int z = -1; z <= 1; ++z) at.clear(x, oy + y, z);
        }
    }
    for (int x = -5; x <= 5; ++x) {
        for (const int side : {-2, 2}) {
            if (at.chance(0.12f)) continue;  // (the side stoved in)
            at.put(x, oy + 1, side, hull);
            at.put(x, oy + 2, side, hull);
        }
        // (the bow and the stern come to a point)
        if (std::abs(x) >= 3) {
            for (int y = 1; y <= 2; ++y) {
                at.put(x, oy + y, -1, hull);
                at.put(x, oy + y, 0, hull);
                at.put(x, oy + y, 1, hull);
            }
        }
    }
    // The deck, with a hole in it for the hold, and the mast with two sails on it.
    for (int x = -5; x <= 5; ++x) {
        for (int z = -2; z <= 2; ++z) {
            if (at.chance(0.18f)) continue;
            at.put(x, oy + 3, z, plank);
        }
    }
    if (!registry_.isAir(mast)) {
        for (int y = oy + 4; y <= oy + 8; ++y) at.put(-1, y, 0, mast);
        if (!registry_.isAir(fence)) at.put(-1, oy + 9, 0, fence);
        if (!registry_.isAir(wool)) {
            for (const int y : {oy + 5, oy + 7}) {
                for (const int x : {-2, -1, 0}) at.put(x, y, 0, wool);
            }
        }
    }
    // The cabin at the stern, and the chests of whoever went down with it.
    at.box(2, oy + 4, -2, 4, oy + 5, 2, plank);
    at.hollow(2, oy + 4, -1, 4, oy + 5, 1);
    at.clear(2, oy + 4, 2);
    at.clear(2, oy + 5, 2);
    if (!registry_.isAir(chest)) {
        at.put(3, oy + 4, 0, chest);
        if (at.chance(0.7f)) at.put(-3, oy + 4, 1, chest);
    }
    if (!registry_.isAir(log)) {
        for (int y = oy + 3; y <= oy + 4; ++y) {
            at.put(-5, y, -2, log);
            at.put(-5, y, 2, log);
        }
    }
    if (beached) {  // (a wreck on the sand is half buried in it)
        for (int x = -5; x <= 5; ++x) {
            for (int z = -2; z <= 2; ++z) {
                if (at.chance(0.5f)) at.put(x, oy - 1, z, named(registry_, "sand"));
            }
        }
    }
}

// An ocean ruin: two or three small buildings of stone brick (cold water) or sandstone (warm water) on the sea floor, mostly fallen
// down, with a chest in one of them. The game's are one template of a few rooms; this is the same stone and the same state of repair.
void Structures::oceanRuin(Placer& at, bool warm) const {
    const Block wall = named(registry_, warm ? "cut_sandstone" : "stone_bricks");
    const Block floor = named(registry_, warm ? "sandstone" : "stone_bricks");
    const Block cracked = named(registry_, warm ? "chiseled_sandstone" : "cracked_stone_bricks");
    const Block chest = named(registry_, "chest");
    if (registry_.isAir(wall) || registry_.isAir(floor)) return;
    const int oy = at.oy;
    const int count = 2 + at.nextInt(2);
    for (int building = 0; building < count; ++building) {
        const int bx = -6 + at.nextInt(13), bz = -6 + at.nextInt(13);
        const int half = 2 + at.nextInt(2);
        for (int z = -half; z <= half; ++z) {
            for (int x = -half; x <= half; ++x) {
                const bool edge = std::abs(x) == half || std::abs(z) == half;
                if (!edge && at.chance(0.3f)) continue;
                at.put(bx + x, oy, bz + z, floor);
                if (!edge) continue;
                const int height = 1 + at.nextInt(3);
                for (int dy = 1; dy <= height; ++dy) {
                    if (at.chance(0.45f)) continue;  // (fallen down)
                    at.put(bx + x, oy + dy, bz + z, at.chance(0.25f) && !registry_.isAir(cracked) ? cracked : wall);
                }
            }
        }
        if (building == 0 && !registry_.isAir(chest)) at.put(bx, oy + 1, bz, chest);
    }
}

// Buried treasure: a chest under the sand of a beach, which is what the game buries (it is found by following a treasure map; here
// it is simply under the sand, four blocks down, in the middle of a beach).
void Structures::buriedTreasure(Placer& at) const {
    const Block chest = named(registry_, "chest");
    const Block sand = named(registry_, "sand");
    if (registry_.isAir(chest)) return;
    const int oy = at.oy;
    at.put(0, oy - 3, 0, chest);
    at.clear(0, oy - 2, 0);
    at.put(0, oy - 1, 0, sand);
    at.put(0, oy, 0, sand);
    at.put(0, oy + 1, 0, sand);
}

}  // namespace falcon
