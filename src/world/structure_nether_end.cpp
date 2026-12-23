#include "falcon/world/structures.hpp"

#include "falcon/util/log.hpp"
#include "falcon/worldgen/structure_jigsaw.hpp"
#include "falcon/worldgen/structure_template.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <deque>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

// The two structures of the other dimensions: the nether fortress and the end city (and its ship).
//
// What is a port and what is not:
//  - The END CITY is made of the game's own templates: `data/minecraft/structure/end_city/*.nbt` (base_floor, tower_base, tower_piece,
//    second_floor_1/2, fat_tower_*, bridge_*, ship, the roofs), read by worldgen/structure_template.hpp and turned the way the jigsaw
//    port turns a piece (worldgen/structure_jigsaw.hpp). Its blocks, its rooms, its chests and its ship are therefore the game's own
//    geometry. What is this client's own is the ASSEMBLY: 26.3 puts an end city together in code (EndCityPieces: a tower of a kind,
//    the floors of that kind stacked on it, the bridges out of it, one ship at the end of a bridge), not through a template pool, and
//    that bytecode was not at hand here (the game's jar is not installed on the machine this was written on, so `javap` could not be
//    run). So the pieces are the game's and the order, the stacking height and the placing of the bridges are this client's reading of
//    it, labelled as such. The data markers the game fills with treasure ("Chest", "Elytra") become an empty chest: the loot tables
//    are not read.
//  - The NETHER FORTRESS is an approximation, not a port: it has no templates either (NetherFortressPieces is code), so the two
//    crossing bridges, the rooms at their ends, the fences and the blaze spawners below are the game's kind of building in the game's
//    materials, laid out by this client. It is labelled as an approximation in docs/GAMEPLAY.md.

namespace falcon {
namespace {

std::uint64_t mix64(std::uint64_t z) {
    z += 0x9E3779B97F4A7C15ULL;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

Block named(const BlockRegistry& registry, const char* name) { return registry.parse(name).value_or(Block::Air); }

// The game's templates, read once. A city covers some thirty chunks and every one of them lays the same few pieces out again, so the
// files are kept here instead of being read and parsed thirty times. The entries are shared pointers: a caller stamping a piece keeps
// it alive even if another chunk's read has just pushed it out of the cache.
std::shared_ptr<const worldgen::StructureTemplate> cachedTemplate(const std::string& dataRoot, const std::string& name) {
    static std::mutex mutex;
    static std::unordered_map<std::string, std::shared_ptr<const worldgen::StructureTemplate>> cache;
    static std::deque<std::string> order;
    const std::string key = dataRoot + '|' + name;
    std::lock_guard<std::mutex> lock(mutex);
    if (const auto it = cache.find(key); it != cache.end()) return it->second;
    std::shared_ptr<const worldgen::StructureTemplate> templ;
    if (const std::optional<worldgen::StructureTemplate> read = worldgen::StructureTemplate::readFile(dataRoot, "structure/" + name + ".nbt")) {
        templ = std::make_shared<const worldgen::StructureTemplate>(*read);
    } else {
        templ = std::make_shared<const worldgen::StructureTemplate>();  // (a data set without the file: remembered as empty)
    }
    cache.emplace(key, templ);
    order.push_back(key);
    while (order.size() > 24) {
        cache.erase(order.front());
        order.pop_front();
    }
    return templ;
}

// A quarter turn about the middle of a building, for a point (and so for the corner of a piece): the same sense as
// worldgen::rotateTemplatePosition, so a piece's blocks and its corner turn together.
void turnPoint(int x, int z, int rotation, int& outX, int& outZ) {
    switch (rotation & 3) {
        case 1: outX = -z; outZ = x; break;
        case 2: outX = -x; outZ = -z; break;
        case 3: outX = z; outZ = -x; break;
        default: outX = x; outZ = z; break;
    }
}

// The corner a box (own corner (dx, dz), `sx` by `sz`) has once the whole building is turned: the lowest coordinate of its four
// turned corners.
void turnedCorner(int dx, int dz, int sx, int sz, int rotation, int& outX, int& outZ) {
    int lowX = std::numeric_limits<int>::max(), lowZ = std::numeric_limits<int>::max();
    for (int i = 0; i < 4; ++i) {
        int px = 0, pz = 0;
        turnPoint(dx + (i & 1) * (sx - 1), dz + (i >> 1) * (sz - 1), rotation, px, pz);
        lowX = std::min(lowX, px);
        lowZ = std::min(lowZ, pz);
    }
    outX = lowX;
    outZ = lowZ;
}

}  // namespace

bool Structures::placeTemplate(Placer& at, const char* name, int dx, int dy, int dz, int rotation, std::array<int, 3>& size) const {
    const std::shared_ptr<const worldgen::StructureTemplate> templ = cachedTemplate(root_.string(), name);
    size = templ->size;
    if (templ->empty()) return false;
    const int quarter = rotation & 3;
    const std::array<int, 3> turned = worldgen::rotatedTemplateSize(templ->size, quarter);
    // A chunk of a city only pays for the pieces that reach into it.
    if (!at.touches(dx, dz, dx + turned[0] - 1, dz + turned[2] - 1)) return true;
    for (const worldgen::StructureTemplate::Block& block : templ->blocks) {
        int lx = block.x, lz = block.z;
        const int ly = block.y;
        worldgen::rotateTemplatePosition(lx, lz, templ->size, quarter);
        const std::string& stateText = templ->palette[block.palette];
        // A data marker is not a block of the template: the game's EndCityPieces reads it and puts a chest (with the ship's treasure)
        // where it stands. With the loot tables unread, a chest marker becomes an empty chest.
        if (stateText.rfind("minecraft:structure_block", 0) == 0) {
            if (!block.hasNbt) continue;
            const std::string marker = block.nbt.getString("metadata");
            if (marker == "Chest" || marker == "Elytra") at.put(dx + lx, dy + ly, dz + lz, named(registry_, "chest"));
            continue;
        }
        const Block state = worldgen::rotateBlockState(registry_, registry_.parse(stateText).value_or(Block::Air), quarter);
        // The templates list their air as well (a city's rooms are cut out with it), so air is written as a hole.
        if (registry_.isAir(state)) at.clear(dx + lx, dy + ly, dz + lz);
        else at.put(dx + lx, dy + ly, dz + lz, state);
    }
    return true;
}

// ---- the end city -----------------------------------------------------------------------------------------------------------------
// The game's own pieces (structure/end_city/*.nbt), stacked by this client's rule: a tower of one of the game's three kinds, the
// floors of that kind on its base and its roof on top of them, one or two bridges out of it, and the ship at the end of the first
// bridge (the game puts exactly one ship in every city, and that is where the elytra is). The whole city is turned a quarter turn by
// the dice, so a world's cities do not all run the same way.
void Structures::endCity(Placer& at) const {
    const int ground = at.groundAt(0, 0);
    if (ground < 40) return;  // (the End's void: no island here to build on)

    std::uint64_t rng = at.rng;
    const auto roll = [&rng](int bound) {
        rng ^= rng << 13;
        rng ^= rng >> 7;
        rng ^= rng << 17;
        return bound > 0 ? static_cast<int>((rng >> 33) % static_cast<std::uint64_t>(bound)) : 0;
    };
    const int kind = roll(3);         // 0 a house tower, 1 a fat tower, 2 a thin spire
    const int rotation = roll(4);     // (which way the city runs)
    const int floors = 1 + roll(3);   // how many floors the tower has
    const int bridges = 1 + roll(2);  // how many bridges leave it
    const int odd = roll(2);          // (which of the two floors of a kind every other one is)
    const int base = ground + 1;      // (the ground the city stands on)

    // One piece of the game's templates: its corner given in the city's own (unturned) coordinates, turned with the city. The whole
    // size is handed back, so the next piece can be stacked on it.
    const auto piece = [&](const char* name, int dx, int dy, int dz) -> std::array<int, 3> {
        std::array<int, 3> size{};
        const std::shared_ptr<const worldgen::StructureTemplate> templ = cachedTemplate(root_.string(), name);
        if (templ->empty()) return size;
        int cornerX = 0, cornerZ = 0;
        turnedCorner(dx, dz, templ->size[0], templ->size[2], rotation, cornerX, cornerZ);
        placeTemplate(at, name, cornerX, dy, cornerZ, rotation, size);
        return size;
    };
    const auto depthOf = [&](const char* name) { return cachedTemplate(root_.string(), name)->size[2]; };

    // The tower, from the ground up. Every piece is centred on the middle of the city, as the game's are centred on the piece below.
    int y = base;
    if (kind == 0) {
        y += piece("base_floor", -5, y, -5)[1];
        for (int i = 0; i < floors; ++i) y += piece((i + odd) % 2 == 0 ? "second_floor_1" : "second_floor_2", -6, y, -6)[1];
        piece("second_roof", -7, y, -7);
    } else if (kind == 1) {
        y += piece("fat_tower_base", -6, y, -6)[1];
        for (int i = 0; i < floors; ++i) y += piece("fat_tower_middle", -6, y, -6)[1];
        piece("fat_tower_top", -8, y, -8);
    } else {
        y += piece("tower_base", -3, y, -3)[1];
        for (int i = 0; i < floors; ++i) y += piece((i + odd) % 2 == 0 ? "tower_floor" : "tower_piece", -3, y, -3)[1];
        piece("tower_top", -4, y, -4);
    }

    // The bridges: out of the tower at the height of its second floor, three pieces of span and the end piece last, and the ship
    // hanging under the end of the first one.
    const int bridgeY = std::max(base + 4, y - 12);
    const int towerHalf = kind == 2 ? 4 : 7;  // (how far the tower's own pieces reach from the middle: the bridges start there)
    for (int b = 0; b < bridges; ++b) {
        const int direction = b == 0 ? 1 : -1;  // (one bridge each way)
        int edge = towerHalf;                   // (how far out from the middle the bridge has reached)
        for (int i = 0; i < 3; ++i) {
            const int depth = depthOf("bridge_piece");
            piece("bridge_piece", -2, bridgeY, direction > 0 ? edge : -(edge + depth));
            edge += depth;
        }
        const int endDepth = depthOf("bridge_end");
        piece("bridge_end", -2, bridgeY, direction > 0 ? edge : -(edge + endDepth));
        edge += endDepth;
        if (b == 0) {
            // The ship: hanging under the end of the first bridge, its mast standing a few blocks above the walk.
            const int shipDepth = depthOf("ship");
            piece("ship", -6, bridgeY - 20, direction > 0 ? edge : -(edge + shipDepth));
        }
    }
    if (std::getenv("FALCON_STRUCTURE_LOG") != nullptr) {
        falcon::log::line("end city: kind %d, %d floors, %d bridges, turned %d\n", kind, floors, bridges, rotation);
    }
}

// ---- the nether fortress ----------------------------------------------------------------------------------------------------------
// NOT a port (see the note at the top of the file): the game's fortress is code, not templates, and its bytecode was not at hand.
// This is the game's kind of building in the game's materials: two bridges of nether bricks crossing over the lava sea on arches that
// reach down to the ground, railings of nether brick fence, rooms at the ends of the bridges with the walls patched in nether wart
// blocks, a blaze spawner on the platform in one of them, and a chest (empty: the loot tables are not read).
void Structures::fortress(Placer& at) const {
    const Block bricks = named(registry_, "nether_bricks");
    if (registry_.isAir(bricks)) return;
    const Block fence = named(registry_, "nether_brick_fence");
    const Block wart = named(registry_, "nether_wart_block");
    const Block spawner = named(registry_, "spawner");
    const Block chest = named(registry_, "chest");
    const Block soulsand = named(registry_, "soul_sand");

    std::uint64_t rng = at.rng;
    const auto roll = [&rng](int bound) {
        rng ^= rng << 13;
        rng ^= rng >> 7;
        rng ^= rng << 17;
        return bound > 0 ? static_cast<int>((rng >> 33) % static_cast<std::uint64_t>(bound)) : 0;
    };
    const int lengthZ = 28 + roll(8);  // (how far the long bridge runs each way)
    const int lengthX = 18 + roll(6);
    const int blazeEnd = roll(2) == 0 ? -1 : 1;  // (which end of the long bridge holds the blaze room)
    const bool secondBlaze = roll(2) == 0;       // (a short bridge's room can hold another blaze spawner, as a fortress's do)

    // A block of the fortress: nether bricks, with a patch of nether wart blocks where the game's own bridges have them.
    const auto brick = [&](int lx, int ly, int lz) {
        const std::uint64_t h = mix64(static_cast<std::uint64_t>(seed_) ^
                                      (static_cast<std::uint64_t>(static_cast<std::uint32_t>(at.ox + lx)) * 0x9E3779B97F4A7C15ULL) ^
                                      (static_cast<std::uint64_t>(static_cast<std::uint32_t>(at.oy + ly)) * 0xC2B2AE3D27D4EB4FULL) ^
                                      (static_cast<std::uint64_t>(static_cast<std::uint32_t>(at.oz + lz)) * 0x165667B19E3779F9ULL));
        return h % 100 < 12 ? wart : bricks;
    };
    // The arch a bridge stands on: twelve blocks of nether bricks down into whatever is below (the ground, or the lava sea). The
    // game's bridges are arches that stop in the air; the Nether's surface height is not a reliable floor to reach for, so this is a
    // fixed drop.
    const auto support = [&](int lx, int lz) {
        for (int y = at.oy - 1; y >= at.oy - 12; --y) at.put(lx, y, lz, bricks);
    };

    // A bridge five wide along z: a walking floor at oy-1, railings of fence on both edges, arches every eight blocks. Nothing above:
    // the game's bridges are open to the Nether's ceiling.
    const auto bridgeZ = [&](int xc, int za, int zb) {
        const int z0 = std::min(za, zb), z1 = std::max(za, zb);
        if (!at.touches(xc - 3, z0 - 1, xc + 3, z1 + 1)) return;
        at.hollow(xc - 2, at.oy, z0, xc + 2, at.oy + 5, z1);
        for (int z = z0; z <= z1; ++z) {
            for (int x = xc - 2; x <= xc + 2; ++x) {
                at.put(x, at.oy - 1, z, brick(x, at.oy - 1, z));
                const bool edge = x == xc - 2 || x == xc + 2;
                if (edge && !registry_.isAir(fence)) {
                    at.put(x, at.oy, z, fence);
                    at.put(x, at.oy + 1, z, fence);
                }
            }
            if (((z - z0) % 8) == 0) {
                support(xc - 2, z);
                support(xc + 2, z);
            }
        }
    };
    const auto bridgeX = [&](int zc, int xa, int xb) {
        const int x0 = std::min(xa, xb), x1 = std::max(xa, xb);
        if (!at.touches(x0 - 1, zc - 3, x1 + 1, zc + 3)) return;
        at.hollow(x0, at.oy, zc - 2, x1, at.oy + 5, zc + 2);
        for (int x = x0; x <= x1; ++x) {
            for (int z = zc - 2; z <= zc + 2; ++z) {
                at.put(x, at.oy - 1, z, brick(x, at.oy - 1, z));
                const bool edge = z == zc - 2 || z == zc + 2;
                if (edge && !registry_.isAir(fence)) {
                    at.put(x, at.oy, z, fence);
                    at.put(x, at.oy + 1, z, fence);
                }
            }
            if (((x - x0) % 8) == 0) {
                support(x, zc - 2);
                support(x, zc + 2);
            }
        }
    };
    // A room: a floor at oy-1, walls of nether bricks four high, a roof, and a doorway through each wall that `doors` names
    // (1 +x, 2 -x, 4 +z, 8 -z).
    const auto room = [&](int xc, int zc, int halfX, int halfZ, int doors, bool blaze) {
        if (!at.touches(xc - halfX - 1, zc - halfZ - 1, xc + halfX + 1, zc + halfZ + 1)) return;
        at.hollow(xc - halfX, at.oy, zc - halfZ, xc + halfX, at.oy + 3, zc + halfZ);
        for (int z = zc - halfZ - 1; z <= zc + halfZ + 1; ++z) {
            for (int x = xc - halfX - 1; x <= xc + halfX + 1; ++x) {
                const bool wall = std::abs(x - xc) == halfX + 1 || std::abs(z - zc) == halfZ + 1;
                at.put(x, at.oy - 1, z, brick(x, at.oy - 1, z));
                at.put(x, at.oy + 4, z, bricks);
                if (!wall) continue;
                for (int yy = at.oy; yy <= at.oy + 3; ++yy) at.put(x, yy, z, brick(x, yy, z));
            }
        }
        for (int i = -1; i <= 1; ++i) {
            for (int yy = at.oy; yy <= at.oy + 2; ++yy) {
                if ((doors & 1) != 0) at.clear(xc + halfX + 1, yy, zc + i);
                if ((doors & 2) != 0) at.clear(xc - halfX - 1, yy, zc + i);
                if ((doors & 4) != 0) at.clear(xc + i, yy, zc + halfZ + 1);
                if ((doors & 8) != 0) at.clear(xc + i, yy, zc - halfZ - 1);
            }
        }
        if (blaze) {
            // The blaze spawner on a platform in the middle of the room, with a fence round it (the block only: the mob a spawner
            // makes is a block entity, which is not written).
            if (!registry_.isAir(spawner)) at.put(xc, at.oy, zc, spawner);
            if (!registry_.isAir(fence) && halfX >= 3 && halfZ >= 3) {
                for (int i = -2; i <= 2; ++i) {
                    at.put(xc + i, at.oy, zc - 2, fence);
                    at.put(xc + i, at.oy, zc + 2, fence);
                    at.put(xc - 2, at.oy, zc + i, fence);
                    at.put(xc + 2, at.oy, zc + i, fence);
                }
            }
        }
        if (!registry_.isAir(chest)) at.put(xc + halfX - 1, at.oy, zc + halfZ - 1, chest);
        if (!registry_.isAir(soulsand)) at.put(xc - halfX + 1, at.oy - 1, zc + halfZ - 1, soulsand);
    };

    // The two bridges, crossing at the middle of the fortress, and the two spurs that reach the rooms at the ends of the long one.
    bridgeZ(0, -lengthZ, lengthZ);
    bridgeX(0, -lengthX, lengthX);
    bridgeZ(0, -lengthZ - 9, -lengthZ - 1);
    bridgeZ(0, lengthZ + 1, lengthZ + 9);
    // The rooms: one at each end of the long bridge (the blaze room at one of them), and a small one at each end of the short one.
    room(0, blazeEnd < 0 ? -lengthZ - 14 : lengthZ + 14, 4, 4, blazeEnd < 0 ? 4 : 8, true);
    room(0, blazeEnd < 0 ? lengthZ + 14 : -lengthZ - 14, 4, 4, blazeEnd < 0 ? 8 : 4, false);
    room(lengthX + 4, 0, 2, 2, 2, secondBlaze);
    room(-lengthX - 4, 0, 2, 2, 1, false);

    if (std::getenv("FALCON_STRUCTURE_LOG") != nullptr) {
        falcon::log::line("nether fortress: bridges %d and %d long, the blaze room to the %s\n", lengthZ, lengthX, blazeEnd < 0 ? "north" : "south");
    }
}

}  // namespace falcon
