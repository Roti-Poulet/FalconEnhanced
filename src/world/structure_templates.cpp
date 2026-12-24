// The game's own template-built structures: the pieces its code lays out (ShipwreckPieces, OceanRuinPieces, IglooPieces,
// NetherFossilPieces), ported from the 26.3 bytecode draw for draw.
//
// Every one of them follows the same shape, because the game's do: the structure's random is the WorldgenRandom seeded with
// the start chunk (Structure.GenerationContext.makeRandom), it draws a rotation, a template and whatever else the structure
// needs, and each template becomes a piece with a `templatePosition` - the corner the game turns the template about, which is
// NOT the corner the piece covers, since a quarter turn moves it (StructureTemplate.getBoundingBox turns the template's two
// opposite corners about the settings' rotation pivot). The piece's own y is then corrected against the terrain: the mean of
// the four corner heights of its footprint (a shipwreck at sea), the lowest of them less half its height (a wreck on the
// sand), the lowest ground under its footprint (an ocean ruin) or one probe column (an igloo).
//
// The block-level rules are the game's too (worldgen/structure_place.cpp: StructureTemplate.placeInWorld), and the piece order
// matters as it does in the game: a later piece overwrites an earlier one, so the igloo's top is stamped after the laboratory
// underneath it.
//
// Not ported here: the loot inside the chests and barrels (the loot tables are not read yet), the data markers (a shipwreck's
// map chest, an igloo's chest are placed as their templates have them), the entities, and the density work a
// `terrain_adaptation` would ask for (the Nether fossil's beard_thin: this client's Nether has no beardifier).

#include "falcon/world/structures.hpp"

#include "falcon/util/log.hpp"
#include "falcon/worldgen/java_random.hpp"
#include "falcon/worldgen/structure_place.hpp"

#include "features_internal.hpp"  // features::DecorationRandom: the stream the game's postProcess draws from

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace falcon {
namespace {

// StructureTemplate.transform(pos, Mirror.NONE, rotation, pivot): a position inside a template turned about the settings'
// rotation pivot, in the game's own Rotation order.
std::array<int, 3> transformAboutPivot(int x, int y, int z, const std::array<int, 3>& pivot, int rotation) {
    const int px = pivot[0], pz = pivot[2];
    switch (rotation & 3) {
        case 1: return {px + pz - z, y, pz - px + x};   // CLOCKWISE_90
        case 2: return {2 * px - x, y, 2 * pz - z};     // CLOCKWISE_180
        case 3: return {px - pz + z, y, px + pz - x};   // COUNTERCLOCKWISE_90
        default: return {x, y, z};
    }
}

// The `zero` corner placeTemplate wants for a piece whose template is turned about `pivot`: turning about the pivot is
// turning about the corner and moving the corner by (pivot - rotation(pivot)).
std::array<int, 3> zeroForPivot(int x, int y, int z, const std::array<int, 3>& pivot, int rotation) {
    const std::array<int, 3> turned = transformAboutPivot(pivot[0], 0, pivot[2], {0, 0, 0}, rotation);
    return {x + pivot[0] - turned[0], y + pivot[1] - turned[1], z + pivot[2] - turned[2]};
}

// StructureTemplate.getBoundingBox(pos, rotation, pivot, Mirror.NONE): the box a piece covers.
std::array<int, 6> pieceBox(const worldgen::StructureTemplate& templ, int x, int y, int z, const std::array<int, 3>& pivot, int rotation) {
    const std::array<int, 3> a = transformAboutPivot(0, 0, 0, pivot, rotation);
    const std::array<int, 3> b = transformAboutPivot(templ.size[0] - 1, templ.size[1] - 1, templ.size[2] - 1, pivot, rotation);
    return {x + std::min(a[0], b[0]), y + std::min(a[1], b[1]), z + std::min(a[2], b[2]),
            x + std::max(a[0], b[0]), y + std::max(a[1], b[1]), z + std::max(a[2], b[2])};
}

// The same box for a piece placed with Mirror.FRONT_BACK, which flips the template's x before the turn.
std::array<int, 6> mirroredPieceBox(const worldgen::StructureTemplate& templ, int x, int y, int z, const std::array<int, 3>& pivot, int rotation) {
    const std::array<int, 3> a = transformAboutPivot(0, 0, 0, pivot, rotation);
    const std::array<int, 3> b = transformAboutPivot(-(templ.size[0] - 1), templ.size[1] - 1, templ.size[2] - 1, pivot, rotation);
    return {x + std::min(a[0], b[0]), y + std::min(a[1], b[1]), z + std::min(a[2], b[2]),
            x + std::max(a[0], b[0]), y + std::max(a[1], b[1]), z + std::max(a[2], b[2])};
}

// A position inside a box, as one key: the portal's spread asks what the portal itself wrote at a place.
std::int64_t blockKey(int x, int y, int z) {
    return (static_cast<std::int64_t>(x & 0x3FFFFFF) << 38) | (static_cast<std::int64_t>(z & 0x3FFFFFF) << 12) | static_cast<std::int64_t>(y & 0xFFF);
}

// Util.getRandom(array, random): one of the entries, by one nextInt.
const std::string& pickOne(const std::vector<std::string>& list, worldgen::JavaRandom& random) {
    return list[static_cast<std::size_t>(random.nextInt(static_cast<std::int32_t>(list.size())))];
}

// Mth.nextInt(random, lo, hi): a number in [lo, hi].
int nextIntBetween(worldgen::JavaRandom& random, int lo, int hi) { return random.nextInt(hi - lo + 1) + lo; }

// The shipwreck templates, in the game's own arrays (ShipwreckPieces.STRUCTURE_LOCATION_BEACHED / _OCEAN).
const std::vector<std::string>& shipwreckTemplates(bool beached) {
    static const std::vector<std::string> beach = {
        "shipwreck/with_mast", "shipwreck/sideways_full", "shipwreck/sideways_fronthalf", "shipwreck/sideways_backhalf",
        "shipwreck/rightsideup_full", "shipwreck/rightsideup_fronthalf", "shipwreck/rightsideup_backhalf",
        "shipwreck/with_mast_degraded", "shipwreck/rightsideup_full_degraded", "shipwreck/rightsideup_fronthalf_degraded",
        "shipwreck/rightsideup_backhalf_degraded"};
    static const std::vector<std::string> ocean = {
        "shipwreck/with_mast", "shipwreck/upsidedown_full", "shipwreck/upsidedown_fronthalf", "shipwreck/upsidedown_backhalf",
        "shipwreck/sideways_full", "shipwreck/sideways_fronthalf", "shipwreck/sideways_backhalf",
        "shipwreck/rightsideup_full", "shipwreck/rightsideup_fronthalf", "shipwreck/rightsideup_backhalf",
        "shipwreck/with_mast_degraded", "shipwreck/upsidedown_full_degraded", "shipwreck/upsidedown_fronthalf_degraded",
        "shipwreck/upsidedown_backhalf_degraded", "shipwreck/sideways_full_degraded", "shipwreck/sideways_fronthalf_degraded",
        "shipwreck/sideways_backhalf_degraded", "shipwreck/rightsideup_full_degraded", "shipwreck/rightsideup_fronthalf_degraded",
        "shipwreck/rightsideup_backhalf_degraded"};
    return beached ? beach : ocean;
}

// The ocean ruin templates (OceanRuinPieces.WARM_RUINS, BIG_WARM_RUINS, RUINS_BRICK, ... and their big variants).
const std::vector<std::string>& warmRuins(bool big) {
    static const std::vector<std::string> small = {"underwater_ruin/warm_1", "underwater_ruin/warm_2", "underwater_ruin/warm_3",
                                                   "underwater_ruin/warm_4", "underwater_ruin/warm_5", "underwater_ruin/warm_6",
                                                   "underwater_ruin/warm_7", "underwater_ruin/warm_8"};
    static const std::vector<std::string> large = {"underwater_ruin/big_warm_4", "underwater_ruin/big_warm_5", "underwater_ruin/big_warm_6",
                                                   "underwater_ruin/big_warm_7"};
    return big ? large : small;
}
const std::vector<std::string>& coldRuins(bool big, int kind) {
    static const std::vector<std::string> brick = {"underwater_ruin/brick_1", "underwater_ruin/brick_2", "underwater_ruin/brick_3",
                                                   "underwater_ruin/brick_4", "underwater_ruin/brick_5", "underwater_ruin/brick_6",
                                                   "underwater_ruin/brick_7", "underwater_ruin/brick_8"};
    static const std::vector<std::string> bigBrick = {"underwater_ruin/big_brick_1", "underwater_ruin/big_brick_2",
                                                      "underwater_ruin/big_brick_3", "underwater_ruin/big_brick_8"};
    static const std::vector<std::string> cracked = {"underwater_ruin/cracked_1", "underwater_ruin/cracked_2", "underwater_ruin/cracked_3",
                                                     "underwater_ruin/cracked_4", "underwater_ruin/cracked_5", "underwater_ruin/cracked_6",
                                                     "underwater_ruin/cracked_7", "underwater_ruin/cracked_8"};
    static const std::vector<std::string> bigCracked = {"underwater_ruin/big_cracked_1", "underwater_ruin/big_cracked_2",
                                                        "underwater_ruin/big_cracked_3", "underwater_ruin/big_cracked_8"};
    static const std::vector<std::string> mossy = {"underwater_ruin/mossy_1", "underwater_ruin/mossy_2", "underwater_ruin/mossy_3",
                                                   "underwater_ruin/mossy_4", "underwater_ruin/mossy_5", "underwater_ruin/mossy_6",
                                                   "underwater_ruin/mossy_7", "underwater_ruin/mossy_8"};
    static const std::vector<std::string> bigMossy = {"underwater_ruin/big_mossy_1", "underwater_ruin/big_mossy_2",
                                                      "underwater_ruin/big_mossy_3", "underwater_ruin/big_mossy_8"};
    if (kind == 1) return big ? bigCracked : cracked;
    if (kind == 2) return big ? bigMossy : mossy;
    return big ? bigBrick : brick;
}

// The nether fossils (NetherFossilPieces.FOSSILS).
const std::vector<std::string>& netherFossils() {
    static const std::vector<std::string> list = [] {
        std::vector<std::string> out;
        for (int i = 1; i <= 14; ++i) out.push_back("nether_fossils/fossil_" + std::to_string(i));
        return out;
    }();
    return list;
}

// The ruined portal templates (RuinedPortalStructure.STRUCTURE_LOCATION_PORTALS / _GIANT_PORTALS).
const std::vector<std::string>& portalTemplates(bool giant) {
    static const std::vector<std::string> all = [] {
        std::vector<std::string> out;
        for (int i = 1; i <= 10; ++i) out.push_back("ruined_portal/portal_" + std::to_string(i));
        for (int i = 1; i <= 3; ++i) out.push_back("ruined_portal/giant_portal_" + std::to_string(i));
        return out;
    }();
    static const std::vector<std::string> small(all.begin(), all.begin() + 10);
    static const std::vector<std::string> large(all.begin() + 10, all.end());
    return giant ? large : small;
}

}  // namespace

// ChunkGenerator.getFirstOccupiedHeight over the terrain this client generates: the y of the ground itself (not the water
// over it). A structure's four corners and its probe column are read with it: seed 12345's ocean shipwreck at chunk -8,2
// sits at y 55, the mean of its corners, and not at the sea's surface.
int Structures::worldSurfaceAt(int x, int z) const { return generator_.surfaceHeightAt(x, z) + 1; }

// ChunkGenerator.getBaseHeight with Heightmap.Types.WORLD_SURFACE_WG: the first y from the top that is not air, so the sea's
// surface over a drowned column (a ruined portal is placed against it, and the walk findSuitableY takes stops where three of
// the four corners of its box are that high).
int Structures::topOccupiedAt(int x, int z) const {
    return std::max(generator_.surfaceHeightAt(x, z), generator_.seaLevel() - 1) + 1;
}

int Structures::oceanFloorAt(int x, int z) const { return generator_.surfaceHeightAt(x, z) + 1; }

// One piece of a template-built structure, into the chunk being decorated. Returns the blocks it wrote, in the template's
// order, at world positions: the ocean ruins' CappedProcessor and the Nether fossil's dried ghast both need them.
std::vector<std::pair<std::array<int, 3>, Block>> Structures::stampPiece(Placer& at, const TemplatePiece& piece) const {
    std::vector<std::pair<std::array<int, 3>, Block>> placed;
    const std::shared_ptr<const worldgen::StructureTemplate> templ = worldgen::templateLibrary(root_.string()).get(piece.name);
    if (!templ) {
        falcon::log::line("the template %s cannot be read; its piece is not built\n", piece.name.c_str());
        return placed;
    }
    const std::array<int, 3> zero = zeroForPivot(piece.x, piece.y, piece.z, piece.pivot, piece.rotation);
    if (std::getenv("FALCON_STRUCTURE_DUMP") != nullptr) {
        std::fprintf(stderr, "[piece] %s at %d %d %d rotation %d%s (zero %d %d %d)\n", piece.name.c_str(), piece.x, piece.y, piece.z, piece.rotation,
                     piece.mirror ? " mirrored" : "", zero[0], zero[1], zero[2]);
    }
    // StructurePlaceSettings.getRandomPalette: the palette index is drawn from a random seeded with the piece's own position.
    int palette = 0;
    if (templ->allPalettes.size() > 1) {
        worldgen::JavaRandom random(worldgen::positionSeed(piece.x, piece.y, piece.z));
        palette = random.nextInt(static_cast<std::int32_t>(templ->allPalettes.size()));
    }
    worldgen::PlacementTarget target;
    target.existing = [](int, int, int) { return Block::Air; };  // (the world is not read: nothing here protects a block)
    target.set = [&](int x, int y, int z, Block state) {
        placed.push_back({{x, y, z}, state});
        at.put(x - at.ox, y, z - at.oz, state);
    };
    (void)worldgen::placeTemplate(*templ, piece.processors, registry_, nullptr, zero[0], zero[1], zero[2], piece.rotation, target,
                                  piece.mirror ? 2 : 0, palette);
    if (piece.cap <= 0 || placed.empty()) return placed;
    // CappedProcessor.finalizeProcessing: one positional random over the piece's own position picks `cap` of the piece's
    // blocks, in a shuffled order, and the rule runs on those; every other block keeps what the template gave it.
    worldgen::JavaRandom random(worldgen::positionSeed(piece.x, piece.y, piece.z) ^ seed_);
    const int count = std::min(piece.cap, static_cast<int>(placed.size()));
    std::vector<std::size_t> order(placed.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
    for (std::size_t i = order.size(); i > 1; --i) {  // Util.toShuffledList
        const std::size_t j = static_cast<std::size_t>(random.nextInt(static_cast<std::int32_t>(i)));
        std::swap(order[i - 1], order[j]);
    }
    const std::string fromName = registry_.type(piece.from).name;
    for (int i = 0; i < count; ++i) {
        auto& entry = placed[order[static_cast<std::size_t>(i)]];
        if (registry_.type(entry.second).name != fromName) continue;
        entry.second = piece.to;
        at.put(entry.first[0] - at.ox, entry.first[1], entry.first[2] - at.oz, entry.second);
    }
    return placed;
}

// ShipwreckPieces + ShipwreckStructure: onTopOfChunkCenter, then a rotation, a template out of the game's array, and a piece
// whose y is the mean of the four heights of its footprint - or, beached, the lowest of them less half its height and less a
// draw of 0..2 (ShipwreckPiece.calculateBeachedPosition), so a wreck on the sand lies half buried.
void Structures::shipwreckPieces(Placer& at, bool beached) const {
    worldgen::JavaRandom random;
    random.setLargeFeatureSeed(seed_, at.ox >> 4, at.oz >> 4);
    const int rotation = random.nextInt(4);  // Rotation.getRandom
    const std::string& name = pickOne(shipwreckTemplates(beached), random);
    const auto templ = worldgen::templateLibrary(root_.string()).get(name);
    if (!templ) {
        falcon::log::line("the template %s cannot be read; the shipwreck is not built\n", name.c_str());
        return;
    }
    const int chunkMinX = (at.ox >> 4) << 4, chunkMinZ = (at.oz >> 4) << 4;
    const std::array<int, 3> pivot{4, 0, 15};  // ShipwreckPieces.PIVOT
    // The piece is made at y 90, and the box it covers there is what the height correction is measured over.
    const std::array<int, 6> box = pieceBox(*templ, chunkMinX, 90, chunkMinZ, pivot, rotation);
    const int xSpan = box[3] - box[0], zSpan = box[5] - box[2];
    // Structure.getCornerHeights(ctx, minX, xSpan, minZ, zSpan), WORLD_SURFACE_WG at the four corners of that box.
    const int c0 = worldSurfaceAt(box[0], box[2]);
    const int c1 = worldSurfaceAt(box[0], box[2] + zSpan);
    const int c2 = worldSurfaceAt(box[0] + xSpan, box[2]);
    const int c3 = worldSurfaceAt(box[0] + xSpan, box[2] + zSpan);
    int y = (c0 + c1 + c2 + c3) / 4;  // Structure.getMeanFirstOccupiedHeight
    if (beached) y = std::min(std::min(c0, c1), std::min(c2, c3)) - templ->size[1] / 2 - random.nextInt(3);
    TemplatePiece piece;
    piece.name = name;
    piece.rotation = rotation;
    piece.x = chunkMinX;
    piece.y = y;
    piece.z = chunkMinZ;
    piece.pivot = pivot;
    stampPiece(at, piece);
}

// OceanRuinPieces + OceanRuinStructure: one ruin, large or small, and - nine times in ten, for a large one - a cluster of up
// to eight small ruins round it. Each piece is sunk onto the ground under its own footprint (OceanRuinPiece.postProcess and
// getHeight): the first solid block of every column, and the whole piece drops to the lowest of them when the ground under it
// is more than two blocks out of level.
void Structures::oceanRuinPieces(Placer& at, bool warm, float largeProbability, float clusterProbability) const {
    worldgen::JavaRandom random;
    random.setLargeFeatureSeed(seed_, at.ox >> 4, at.oz >> 4);
    const int chunkMinX = (at.ox >> 4) << 4, chunkMinZ = (at.oz >> 4) << 4;
    const int baseRotation = random.nextInt(4);
    const bool large = random.nextFloat() <= largeProbability;
    const float integrity = large ? 0.9f : 0.8f;

    // Every ocean ruin piece is placed with a block_rot of its own integrity (and BlockIgnoreProcessor.STRUCTURE_AND_AIR,
    // which this client's template placement does by itself).
    const auto processorsFor = [](float blockRot) {
        worldgen::TemplateProcessors processors;
        worldgen::TemplateProcessors::Step rot;
        rot.kind = worldgen::TemplateProcessors::Step::Kind::BlockRot;
        rot.integrity = blockRot;
        processors.steps.push_back(rot);
        return processors;
    };
    const Block suspiciousFrom = registry_.parse(warm ? "sand" : "gravel").value_or(Block::Air);
    const Block suspiciousTo = registry_.parse(warm ? "suspicious_sand" : "suspicious_gravel").value_or(Block::Air);

    const auto addPiece = [&](const std::string& name, int x, int z, int rotation, float blockRot) {
        const auto templ = worldgen::templateLibrary(root_.string()).get(name);
        if (!templ) return;
        // OceanRuinPiece.postProcess: the sea floor at the piece's own corner, then getHeight over the box it covers.
        const int floorY = oceanFloorAt(x, z);
        const std::array<int, 3> far = transformAboutPivot(templ->size[0] - 1, 0, templ->size[2] - 1, {0, 0, 0}, rotation);
        const int x1 = x + far[0], z1 = z + far[2];
        int lowest = 512;
        int below = 0;
        for (int cz = std::min(z, z1); cz <= std::max(z, z1); ++cz) {
            for (int cx = std::min(x, x1); cx <= std::max(x, x1); ++cx) {
                const int ground = std::min(floorY - 1, surfaceHeightAt(cx, cz));  // (the walk down from floorY - 1)
                lowest = std::min(lowest, ground);
                if (ground < floorY - 3) ++below;
            }
        }
        int y = floorY;
        if (floorY - 1 - lowest > 2 && below > std::abs(x - x1) - 2) y = lowest + 1;
        TemplatePiece piece;
        piece.name = name;
        piece.processors = processorsFor(blockRot);
        piece.rotation = rotation;
        piece.x = x;
        piece.y = y;
        piece.z = z;
        piece.cap = 5;  // CappedProcessor(RuleProcessor(...), ConstantInt.of(5))
        piece.from = suspiciousFrom;
        piece.to = suspiciousTo;
        stampPiece(at, piece);
    };

    if (warm) {
        addPiece(pickOne(warmRuins(large), random), chunkMinX, chunkMinZ, baseRotation, integrity);
    } else {
        const auto& brick = coldRuins(large, 0);
        const int index = random.nextInt(static_cast<std::int32_t>(brick.size()));  // (8 small ruins, only 4 big ones)
        addPiece(brick[static_cast<std::size_t>(index)], chunkMinX, chunkMinZ, baseRotation, integrity);
        if (large) {
            // The same ruin again in cracked and in mossy stone, at the same place, each more broken than the last.
            addPiece(coldRuins(true, 1)[static_cast<std::size_t>(index)], chunkMinX, chunkMinZ, baseRotation, 0.7f);
            addPiece(coldRuins(true, 2)[static_cast<std::size_t>(index)], chunkMinX, chunkMinZ, baseRotation, 0.5f);
        }
    }
    if (!large || random.nextFloat() > clusterProbability) return;
    // OceanRuinPieces.addClusterRuins: eight places round the ruin, then four to eight tries at one of them - each a small
    // ruin of a random rotation, kept only while it stays clear of the big ruin's 16x16 box.
    std::vector<std::array<int, 2>> places;
    places.push_back({chunkMinX - 16 + nextIntBetween(random, 1, 8), chunkMinZ + 16 + nextIntBetween(random, 1, 7)});
    places.push_back({chunkMinX - 16 + nextIntBetween(random, 1, 8), chunkMinZ + nextIntBetween(random, 1, 7)});
    places.push_back({chunkMinX - 16 + nextIntBetween(random, 1, 8), chunkMinZ - 16 + nextIntBetween(random, 4, 8)});
    places.push_back({chunkMinX + nextIntBetween(random, 1, 7), chunkMinZ + 16 + nextIntBetween(random, 1, 7)});
    places.push_back({chunkMinX + nextIntBetween(random, 1, 7), chunkMinZ - 16 + nextIntBetween(random, 4, 6)});
    places.push_back({chunkMinX + 16 + nextIntBetween(random, 1, 7), chunkMinZ + 16 + nextIntBetween(random, 3, 8)});
    places.push_back({chunkMinX + 16 + nextIntBetween(random, 1, 7), chunkMinZ + nextIntBetween(random, 1, 7)});
    places.push_back({chunkMinX + 16 + nextIntBetween(random, 1, 7), chunkMinZ - 16 + nextIntBetween(random, 4, 8)});
    // The big ruin's own box: fromCorners((x, 90, z), transform((15, 0, 15), baseRotation) + (x, 90, z)).
    const std::array<int, 3> big = transformAboutPivot(15, 0, 15, {0, 0, 0}, baseRotation);
    const int bx0 = std::min(chunkMinX, chunkMinX + big[0]), bx1 = std::max(chunkMinX, chunkMinX + big[0]);
    const int bz0 = std::min(chunkMinZ, chunkMinZ + big[2]), bz1 = std::max(chunkMinZ, chunkMinZ + big[2]);
    const int tries = nextIntBetween(random, 4, 8);
    for (int i = 0; i < tries; ++i) {
        if (places.empty()) break;
        const std::size_t which = static_cast<std::size_t>(random.nextInt(static_cast<std::int32_t>(places.size())));
        const std::array<int, 2> place = places[which];
        places.erase(places.begin() + static_cast<std::ptrdiff_t>(which));
        const int rotation = random.nextInt(4);
        // The small ruin's box: fromCorners(place, transform((5, 0, 6), rotation) + place).
        const std::array<int, 3> near = transformAboutPivot(5, 0, 6, {0, 0, 0}, rotation);
        const int px0 = std::min(place[0], place[0] + near[0]), px1 = std::max(place[0], place[0] + near[0]);
        const int pz0 = std::min(place[1], place[1] + near[2]), pz1 = std::max(place[1], place[1] + near[2]);
        if (px0 <= bx1 && bx0 <= px1 && pz0 <= bz1 && bz0 <= pz1) continue;  // (it would stand in the big one)
        addPiece(pickOne(coldRuins(false, 0), random), place[0], place[1], rotation, 0.8f);
    }
}

// NetherFossilPieces + NetherFossilStructure: one of the fourteen fossils, at a random corner of the chunk and at the height
// its height provider samples, walked down to the first block of a cave floor above the lava sea.
void Structures::netherFossilPieces(Placer& at, const Kind& kind) const {
    (void)kind;
    // (the Nether's own extent: 0..127, its lava sea at 32)
    constexpr int kNetherMinY = 0, kNetherHeight = 128, kNetherSeaLevel = 32;
    worldgen::JavaRandom random;
    random.setLargeFeatureSeed(seed_, at.ox >> 4, at.oz >> 4);
    const int x = ((at.ox >> 4) << 4) + random.nextInt(16);
    const int z = ((at.oz >> 4) << 4) + random.nextInt(16);
    // `height`: uniform(absolute 32 .. below_top 2) over the Nether's extent.
    int y = nextIntBetween(random, 32, kNetherMinY + kNetherHeight - 1 - 2);
    // The noise column under (x, z): walk down while the block above is not air, or the block below is no floor.
    const auto solid = [&](int yy) { return generator_.router().finalDensity().compute(x, yy, z) > 0.0f; };
    while (y > kNetherSeaLevel) {
        const bool aboveIsAir = !solid(y);
        --y;
        if (aboveIsAir && solid(y)) break;
    }
    if (y <= kNetherSeaLevel) return;  // (no cave floor above the lava: no fossil)
    // Structure.GenerationContext.isValidBiome at the fossil's own generation point: the cave floor it was walked down to.
    {
        const auto id = generator_.biomeAt(x, y, z);
        if (id >= kind.allowed.size() || !kind.allowed[id]) return;
    }
    const int rotation = random.nextInt(4);
    TemplatePiece piece;
    piece.name = pickOne(netherFossils(), random);
    piece.rotation = rotation;
    piece.x = x;
    piece.y = y;
    piece.z = z;
    const auto placed = stampPiece(at, piece);
    // NetherFossilPiece.placeDriedGhast: half the time, a dried ghast on the fossil's own bottom layer, drawn from a random
    // seeded with the middle of the piece.
    const std::array<int, 6> box = pieceBox(*worldgen::templateLibrary(root_.string()).get(piece.name), piece.x, piece.y, piece.z, piece.pivot, piece.rotation);
    worldgen::JavaRandom ghast(worldgen::positionSeed((box[0] + box[3]) / 2, (box[1] + box[4]) / 2, (box[2] + box[5]) / 2) ^ seed_);
    if (ghast.nextFloat() >= 0.5f) return;
    const int gx = box[0] + ghast.nextInt(box[3] - box[0] + 1);
    const int gz = box[2] + ghast.nextInt(box[5] - box[2] + 1);
    const int gy = box[1];
    const int gRotation = ghast.nextInt(4);
    for (const auto& [pos, state] : placed) {
        if (pos[0] == gx && pos[1] == gy && pos[2] == gz) return;  // (only where the template left air)
        (void)state;
    }
    Block block = registry_.parse("dried_ghast").value_or(Block::Air);
    if (registry_.isAir(block)) return;
    // (the block's own `facing`: a dried ghast faces one of the four ways)
    static const char* const kFacings[4] = {"north", "east", "south", "west"};
    block = registry_.with(block, "facing", kFacings[gRotation & 3]);
    at.put(gx - at.ox, gy, gz - at.oz, block);
}

// IglooPieces + IglooStructure: an igloo, half the time over a laboratory reached by a ladder shaft three to ten decks down.
// Every piece is shifted by the same amount - the height of the one column they all share - so the shaft lines up.
void Structures::iglooPieces(Placer& at) const {
    worldgen::JavaRandom random;
    random.setLargeFeatureSeed(seed_, at.ox >> 4, at.oz >> 4);
    const int rotation = random.nextInt(4);
    const int baseX = (at.ox >> 4) << 4, baseZ = (at.oz >> 4) << 4;
    // IglooPieces.PIVOTS (the pivot) and OFFSETS (where each piece stands from the igloo's corner).
    struct Part {
        std::string name;
        std::array<int, 3> offset, pivot;
        int below = 0;
    };
    const Part top{"igloo/top", {0, 0, 0}, {3, 5, 5}, 0};
    const Part ladder{"igloo/middle", {2, -3, 4}, {1, 3, 1}, 0};
    const Part bottom{"igloo/bottom", {0, -3, -2}, {3, 6, 7}, 0};
    std::vector<Part> parts;
    if (random.nextDouble() < 0.5) {
        const int decks = random.nextInt(8) + 4;
        Part first = bottom;
        first.below = decks * 3;  // (IglooPieces.addPieces: the laboratory is `count * 3` blocks down)
        parts.push_back(first);
        for (int i = 0; i < decks - 1; ++i) {
            Part middle = ladder;
            middle.below = i * 3;
            parts.push_back(middle);
        }
    }
    parts.push_back(top);
    // The reference column of the top piece - the shaft itself - and the shift every piece takes from it:
    // templatePosition.y += worldSurface(reference) - 90 - 1. The other pieces' reference columns are the same world
    // column by construction, so one shift serves them all.
    const std::array<int, 3> ref = transformAboutPivot(3 - top.offset[0], 0, -top.offset[2], top.pivot, rotation);
    const int shift = worldSurfaceAt(baseX + ref[0], baseZ + ref[2]) - 90 - 1;
    std::vector<std::pair<std::array<int, 3>, Block>> topPlaced;
    for (const Part& part : parts) {
        TemplatePiece piece;
        piece.name = part.name;
        piece.rotation = rotation;
        piece.pivot = part.pivot;
        piece.x = baseX + part.offset[0];
        piece.y = 90 + part.offset[1] - part.below + shift;
        piece.z = baseZ + part.offset[2];
        if (part.name == top.name) topPlaced = stampPiece(at, piece);
        else (void)stampPiece(at, piece);
    }
    // IglooPiece.postProcess: a snow block under the middle of the igloo's floor, unless the template left that place empty
    // or put a ladder there.
    const int snowX = baseX + top.offset[0] + ref[0];
    const int snowY = 90 + shift - 1;
    const int snowZ = baseZ + top.offset[2] + ref[2];
    for (const auto& [pos, state] : topPlaced) {
        if (pos[0] == snowX && pos[1] == snowY && pos[2] == snowZ) {
            if (registry_.type(state).name == "minecraft:ladder" || registry_.isAir(state)) return;
            break;
        }
    }
    const Block snow = registry_.parse("snow_block").value_or(Block::Air);
    if (!registry_.isAir(snow)) at.put(snowX - at.ox, snowY, snowZ - at.oz, snow);
}

// RuinedPortalStructure + RuinedPortalPiece: one of the game's thirteen portal templates, mirrored half the time and turned,
// set into the ground at a height its vertical placement decides, and - once, by the chunk the portal's middle is in - the
// patch of netherrack that came through the portal with it (spreadNetherrack and its drip columns).
//
// Not ported: BlockAgeProcessor (the mossiness: a share of the stone bricks become cracked or mossy, and slabs and stairs are
// eaten away), LavaSubmergedBlockProcessor, ProtectedBlockProcessor (a structure here never stands on a world that is already
// built), and the vines and leaves an overgrown portal grows (those templates are not in the world this client generates).
void Structures::ruinedPortalPieces(Placer& at, const Kind& kind) const {
    if (kind.portalSetups.empty()) return;
    worldgen::JavaRandom random;
    random.setLargeFeatureSeed(seed_, at.ox >> 4, at.oz >> 4);
    // The setup: one roll over the weights of the structure's own file (>= and < both matter: the roll is shared).
    const Kind::PortalSetup* setup = &kind.portalSetups.front();
    if (kind.portalSetups.size() > 1) {
        float total = 0.0f;
        for (const Kind::PortalSetup& one : kind.portalSetups) total += one.weight;
        float roll = random.nextFloat();
        for (const Kind::PortalSetup& one : kind.portalSetups) {
            roll -= one.weight / total;
            if (roll < 0.0f) {
                setup = &one;
                break;
            }
        }
    }
    // sample(random, p): the draw is only made when the probability is neither 0 nor 1.
    const bool airPocket = setup->airPocket == 0.0f ? false : setup->airPocket == 1.0f ? true : random.nextFloat() < setup->airPocket;
    const float giantRoll = random.nextFloat();
    const bool giant = giantRoll < 0.05f;
    if (std::getenv("FALCON_STRUCTURE_DUMP") != nullptr) {
        std::fprintf(stderr, "[portal] setups %zu setup %d placement %d airPocket %d giant %d (roll %.6f)\n", kind.portalSetups.size(),
                     static_cast<int>(setup - &kind.portalSetups.front()), setup->placement, airPocket ? 1 : 0, giant ? 1 : 0, static_cast<double>(giantRoll));
    }
    const std::string& name = pickOne(portalTemplates(giant), random);
    const int rotation = random.nextInt(4);
    const bool mirror = random.nextFloat() >= 0.5f;  // (Mirror.NONE when the draw is under a half, FRONT_BACK over it)
    const auto templ = worldgen::templateLibrary(root_.string()).get(name);
    if (!templ) {
        falcon::log::line("the template %s cannot be read; the ruined portal is not built\n", name.c_str());
        return;
    }
    const std::array<int, 3> pivot{templ->size[0] / 2, 0, templ->size[2] / 2};
    const int chunkMinX = (at.ox >> 4) << 4, chunkMinZ = (at.oz >> 4) << 4;
    // The box the portal would cover at y 0: its middle is where the ground height is read, its span the height a partly
    // buried portal is sunk by.
    std::array<int, 6> box = mirror ? mirroredPieceBox(*templ, chunkMinX, 0, chunkMinZ, pivot, rotation) : pieceBox(*templ, chunkMinX, 0, chunkMinZ, pivot, rotation);
    // BoundingBox.getCenter: minX + (span + 1) / 2, the middle block of an odd span and the upper middle of an even one.
    const int centerX = box[0] + (box[3] - box[0] + 1) / 2, centerZ = box[2] + (box[5] - box[2] + 1) / 2;
    const bool onOceanFloor = setup->placement == 2;  // RuinedPortalPiece.VerticalPlacement.ON_OCEAN_FLOOR
    // findGenerationPoint: getBaseHeight at the middle of the box, less one (the top block of the ground).
    const int groundY = (onOceanFloor ? oceanFloorAt(centerX, centerZ) : topOccupiedAt(centerX, centerZ)) - 1;
    const int ySpan = templ->size[1];
    // RuinedPortalStructure.findSuitableY: the height the placement asks for, then down to where three of the four corners
    // of the box are solid ground.
    const auto withinInterval = [&](int lo, int hi) { return lo < hi ? nextIntBetween(random, lo, hi) : hi; };
    int y = groundY;
    switch (setup->placement) {
        case 3:  // in_nether
            if (airPocket) y = nextIntBetween(random, 32, 100);
            else y = random.nextFloat() < 0.5f ? nextIntBetween(random, 27, 29) : nextIntBetween(random, 29, 100);
            break;
        case 4:  // underground
            y = withinInterval(falcon::kMinY + 15, groundY - ySpan);
            if (std::getenv("FALCON_STRUCTURE_DUMP") != nullptr) {
                std::fprintf(stderr, "[portal] underground %d..%d -> %d (center %d %d ground %d ySpan %d)\n", falcon::kMinY + 15, groundY - ySpan, y, centerX, centerZ, groundY, ySpan);
            }
            break;
        case 1:  // partly_buried
            y = groundY - ySpan + nextIntBetween(random, 2, 8);
            break;
        default: y = groundY; break;  // on_land_surface, on_ocean_floor
    }
    {
        // The corners of the box, as the y the walk starts from.
        const int corners[4][2] = {{box[0], box[2]}, {box[3], box[2]}, {box[0], box[5]}, {box[3], box[5]}};
        int walk = y;
        const int minY15 = falcon::kMinY + 15;
        while (walk > minY15) {
            int solid = 0;
            for (const auto& corner : corners) {
                // (the heightmap's own predicate over the noise column: water counts for WORLD_SURFACE_WG)
                const int top = onOceanFloor ? surfaceHeightAt(corner[0], corner[1]) : topOccupiedAt(corner[0], corner[1]) - 1;
                if (std::getenv("FALCON_STRUCTURE_DUMP") != nullptr) {
                    std::fprintf(stderr, "[portal] walk %d corner %d %d top %d\n", walk, corner[0], corner[1], top);
                }
                if (walk <= top) ++solid;
                if (solid == 3) break;
            }
            if (solid == 3) break;
            --walk;
        }
        y = walk;
    }
    TemplatePiece piece;
    piece.name = name;
    piece.rotation = rotation;
    piece.mirror = mirror;
    piece.pivot = pivot;
    piece.x = chunkMinX;
    piece.y = y;
    piece.z = chunkMinZ;
    // Structure.GenerationContext.isValidBiome at the portal's own generation point: the corner of the chunk, at the height
    // the placement found (findGenerationPoint's stub). A place whose biome is not the portal's holds nothing.
    {
        const auto id = generator_.biomeAt(chunkMinX, y, chunkMinZ);
        if (id >= kind.allowed.size() || !kind.allowed[id]) return;
    }
    // The processor list of RuinedPortalPiece.makeSettings: the gold is gone three times in ten, the lava came through as
    // netherrack (or as magma for an ocean portal), and some of the netherrack turned to magma unless the portal is cold.
    worldgen::TemplateProcessors::Step rules;
    rules.kind = worldgen::TemplateProcessors::Step::Kind::RuleList;
    const auto addRule = [&](worldgen::TemplateProcessors::Rule::Input input, const char* block, float probability, const char* output) {
        worldgen::TemplateProcessors::Rule rule;
        rule.input = input;
        rule.inputBlock = block;
        rule.probability = probability;
        rule.output = registry_.parse(output).value_or(Block::Air);
        rules.rules.push_back(std::move(rule));
    };
    addRule(worldgen::TemplateProcessors::Rule::Input::RandomBlockMatch, "gold_block", 0.3f, "air");
    if (onOceanFloor) addRule(worldgen::TemplateProcessors::Rule::Input::BlockMatch, "lava", 1.0f, "magma_block");
    else if (setup->canBeCold) addRule(worldgen::TemplateProcessors::Rule::Input::BlockMatch, "lava", 1.0f, "netherrack");
    else addRule(worldgen::TemplateProcessors::Rule::Input::RandomBlockMatch, "lava", 0.2f, "magma_block");
    if (!setup->canBeCold) addRule(worldgen::TemplateProcessors::Rule::Input::RandomBlockMatch, "netherrack", 0.07f, "magma_block");
    piece.processors.steps.push_back(std::move(rules));
    const auto placed = stampPiece(at, piece);
    // RuinedPortalPiece.postProcess: the spread only happens in the one chunk the portal's middle is in.
    const std::array<int, 6> finalBox = mirror ? mirroredPieceBox(*templ, piece.x, piece.y, piece.z, pivot, rotation) : pieceBox(*templ, piece.x, piece.y, piece.z, pivot, rotation);
    const int mid[3] = {finalBox[0] + (finalBox[3] - finalBox[0] + 1) / 2, finalBox[1] + (finalBox[4] - finalBox[1] + 1) / 2,
                       finalBox[2] + (finalBox[5] - finalBox[2] + 1) / 2};
    if (mid[0] < at.chunkX * 16 || mid[0] > at.chunkX * 16 + 15 || mid[2] < at.chunkZ * 16 || mid[2] > at.chunkZ * 16 + 15) return;
    // The stream the game's postProcess draws from: the chunk's decoration random, re-seeded for this structure's step.
    features::DecorationRandom random2(0);
    const std::int64_t decorationSeed = random2.setDecorationSeed(seed_, at.chunkX * 16, at.chunkZ * 16);
    random2.setFeatureSeed(decorationSeed, kind.stepIndex, kind.step);
    // What the portal wrote, by position: the spread replaces the ground (or the portal's own netherrack) and never air.
    std::unordered_map<std::int64_t, Block> written;
    for (const auto& [pos, state] : placed) written[blockKey(pos[0], pos[1], pos[2])] = state;
    const auto solidThere = [&](int bx, int by, int bz) {
        const auto it = written.find(blockKey(bx, by, bz));
        if (it != written.end()) return !registry_.isAir(it->second);
        return by <= surfaceHeightAt(bx, bz);
    };
    const auto netherrackOrMagma = [&](int bx, int by, int bz) {
        if (!solidThere(bx, by, bz)) return;
        if (const auto it = written.find(blockKey(bx, by, bz)); it != written.end() && registry_.type(it->second).name == "minecraft:obsidian") return;
        if (!setup->canBeCold && random2.nextFloat() < 0.07f) {
            at.put(bx - at.ox, by, bz - at.oz, registry_.parse("magma_block").value_or(Block::Air));
        } else {
            at.put(bx - at.ox, by, bz - at.oz, registry_.parse("netherrack").value_or(Block::Air));
        }
    };
    // spreadNetherrack: a 29x29 square round the middle, the inner rings sure and the outer ones thinning out.
    static constexpr double kProbability[14] = {1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 0.9, 0.9, 0.8, 0.7, 0.6, 0.4, 0.2};
    const bool onSurface = setup->placement == 0 || setup->placement == 2;  // (on_land_surface, on_ocean_floor)
    const int radius = 14;                                                 // kProbability's length
    const int span = (finalBox[3] - finalBox[0] + finalBox[5] - finalBox[2] + 2) / 2;
    const int offset = random2.nextInt(std::max(1, 8 - span / 2));
    for (int dx = -radius; dx <= radius; ++dx) {
        for (int dz = -radius; dz <= radius; ++dz) {
            const int distance = std::max(0, std::abs(dx) + std::abs(dz) + offset);
            if (distance >= radius) continue;
            if (random2.nextDouble() >= kProbability[distance]) continue;
            const int x = mid[0] + dx, z = mid[2] + dz;
            const int surfaceY = (onOceanFloor ? oceanFloorAt(x, z) : topOccupiedAt(x, z)) - 1;
            int placeY = onSurface ? surfaceY : std::min(finalBox[1], surfaceY);
            if (std::abs(placeY - finalBox[1]) > 3) continue;
            // addNetherrackDripColumn: the block itself, then a drip below it that carries on half the time, eight at most.
            netherrackOrMagma(x, placeY, z);
            for (int depth = 8; depth > 0 && random2.nextFloat() < 0.5f; --depth) {
                --placeY;
                netherrackOrMagma(x, placeY, z);
            }
        }
    }
    // addNetherrackDripColumnsBelowPortal: a drip under every netherrack of the portal's own bottom layer.
    for (int x = finalBox[0] + 1; x < finalBox[3]; ++x) {
        for (int z = finalBox[2] + 1; z < finalBox[5]; ++z) {
            const auto it = written.find(blockKey(x, finalBox[1], z));
            if (it == written.end() || registry_.type(it->second).name != "minecraft:netherrack") continue;
            int below = finalBox[1];
            for (int depth = 8; depth > 0 && random2.nextFloat() < 0.5f; --depth) {
                --below;
                netherrackOrMagma(x, below, z);
            }
        }
    }
}

}  // namespace falcon
