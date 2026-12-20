// JigsawPlacement.addPieces, piece for piece, for the structures that give a `start_height`: the trial chambers and the
// ancient cities. This is the exact port (the village path in structure_jigsaw.cpp is the older, approximate one):
//
//   * the structure's own random is WorldgenRandom over a legacy source, seeded with the start chunk
//     (Structure.GenerationContext.makeRandom), so every draw below is the game's;
//   * start_height is sampled first (findGenerationPoint), then the start piece's rotation (Rotation.getRandom), then the
//     start element (getRandomTemplate: one nextInt over the flattened, weight-expanded list);
//   * a start_jigsaw_name picks the start piece's connector from its SHUFFLED jigsaw blocks (selection priority first),
//     and the piece is moved so that connector sits on the start position (getRandomNamedJigsaw);
//   * the start piece's box is moved so its bottom is one below the start height (the elements' ground level delta), the
//     start box is cut out of the max-distance box, and the pieces are taken in the order a SequencedPriorityIterator
//     hands them out (placement priority, first in first out);
//   * every free connector of a piece draws its pool's SHUFFLED templates (pool first, then the pool's fallback), tries
//     each with the four rotations in shuffled order, and takes the first child connector that canAttach and whose box
//     lies inside what is left of the allowed space (the game's deflated VoxelShape test, a block-overlap test here);
//   * pieces are written in the order they were made; a jigsaw block becomes its final_state and a structure block is
//     dropped, and the processors draw from each block's own position, never from the layout's stream.
//
// Not done here: the liquid setting (a waterlogged block keeps the template's state as written); entities and block entities
// (no NBT is written); and the villages, which use terrain matching and the older path. The terrain_adaptation itself is not
// part of the layout: it is the density's beardifier term, built from these pieces by the buildings (Structures::beardFor)
// and read per block by worldgen/beardifier.cpp.

#include "falcon/worldgen/structure_jigsaw.hpp"

#include "falcon/util/log.hpp"
#include "falcon/world/block_tags.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/worldgen/java_random.hpp"
#include "falcon/worldgen/structure_place.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace falcon::worldgen {
namespace {

namespace fs = std::filesystem;
using json = nlohmann::json;

// Direction, in the game's order (Direction.values()): DOWN, UP, NORTH, SOUTH, WEST, EAST.
constexpr int kDown = 0, kUp = 1, kNorth = 2, kSouth = 3, kWest = 4, kEast = 5;
constexpr int kStep[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};

int opposite(int direction) { return direction ^ 1; }
int stepY(int direction) { return direction == kUp ? 1 : (direction == kDown ? -1 : 0); }
int rotateDirection(int direction, int rotation) {
    if (direction <= kUp) return direction;  // (up and down stay)
    static constexpr int kHorizontal[4] = {kNorth, kEast, kSouth, kWest};
    int index = 0;
    for (int i = 0; i < 4; ++i) {
        if (kHorizontal[i] == direction) index = i;
    }
    return kHorizontal[(index + (rotation & 3)) & 3];
}
int directionOfName(std::string_view name) {
    if (name == "down") return kDown;
    if (name == "up") return kUp;
    if (name == "north") return kNorth;
    if (name == "south") return kSouth;
    if (name == "west") return kWest;
    if (name == "east") return kEast;
    return -1;
}

std::string withoutNamespace(const std::string& id) { return id.rfind("minecraft:", 0) == 0 ? id.substr(10) : id; }

std::optional<json> readJson(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    json doc = json::parse(in, nullptr, false, true);
    if (doc.is_discarded() || !doc.is_object()) return std::nullopt;
    return doc;
}

// ---- a box of blocks (BoundingBox: inclusive on both ends) ------------------------------------------------------------------

struct Box {
    int x0 = 0, y0 = 0, z0 = 0, x1 = -1, y1 = -1, z1 = -1;
    [[nodiscard]] bool valid() const { return x1 >= x0 && y1 >= y0 && z1 >= z0; }
    [[nodiscard]] int spanY() const { return y1 - y0 + 1; }
    void move(int dy) {
        y0 += dy;
        y1 += dy;
    }
};

bool intersects(const Box& a, const Box& b) {
    return a.x0 <= b.x1 && b.x0 <= a.x1 && a.y0 <= b.y1 && b.y0 <= a.y1 && a.z0 <= b.z1 && b.z0 <= a.z1;
}

// ---- vice: the space a structure may still grow into (a VoxelShape of full boxes, minus what is taken) ------------------------

// The game keeps a VoxelShape of the region a structure may occupy and cuts every placed piece out of it, then tests a new
// piece by asking whether its box (deflated by a quarter block) lies wholly inside what is left. With integer boxes that is
// exactly "inside `allowed` and sharing no block with any taken box".
struct Space {
    Box allowed;
    std::vector<Box> taken;
};

bool fitsFree(const Space& space, const Box& candidate) {
    if (candidate.x0 < space.allowed.x0 || candidate.x1 > space.allowed.x1) return false;
    if (candidate.y0 < space.allowed.y0 || candidate.y1 > space.allowed.y1) return false;
    if (candidate.z0 < space.allowed.z0 || candidate.z1 > space.allowed.z1) return false;
    for (const Box& box : space.taken) {
        if (intersects(box, candidate)) return false;
    }
    return true;
}

// ---- the pool elements --------------------------------------------------------------------------------------------------------

struct ElementPart {
    std::shared_ptr<const StructureTemplate> templ;
    worldgen::TemplateProcessors processors;
};
struct Element {
    bool empty = false;
    // A single element has one part; a ListPoolElement has one per template it places together. Its box is the union of
    // the parts' boxes and its connectors are the FIRST part's (ListPoolElement.getShuffledJigsawBlocks: a quirk of the
    // game, kept).
    std::vector<ElementPart> parts;
    bool rigid = true;
    int weight = 1;
    [[nodiscard]] bool hasParts() const { return !parts.empty(); }
};

struct Pool {
    std::vector<Element> elements;
    std::vector<int> flat;  // one entry per weight, as StructureTemplatePool.templates
    std::string fallback = "minecraft:empty";
};

struct Jig {
    int x = 0, y = 0, z = 0;  // world
    int front = kNorth, top = kUp;
    std::string name, target, pool;
    bool rollable = false;
    int selectionPriority = 0, placementPriority = 0;
    bool hasName = false;
};

// ---- the assembler -----------------------------------------------------------------------------------------------------------

class Assembler {
public:
    Assembler(const JigsawSpec& spec, std::string dataRoot, const BlockRegistry& registry, const BlockTags* tags, std::int64_t seed, int chunkX, int chunkZ)
        : spec_(spec), dataRoot_(std::move(dataRoot)), registry_(registry), tags_(tags), seed_(seed), chunkX_(chunkX), chunkZ_(chunkZ),
          templates_(templateLibrary(dataRoot_)) {}

    JigsawPlacement run(int minY, int maxY);

private:
    const Pool& pool(const std::string& name);
    const Element* drawTemplate(const Pool& from);  // getRandomTemplate
    std::vector<int> shuffledTemplates(const Pool& from);

    // StructureTemplate.getJigsaws(pos, rotation) + Util.shuffle + the selection-priority sort.
    struct RawJig {  // the template's jigsaw blocks in its own space, read once per template
        int x = 0, y = 0, z = 0;
        int front = kNorth, top = kUp;
        bool hasFront = false, hasTop = false;
        std::string name, target, pool;
        bool rollable = false, hasName = false;
        int selectionPriority = 0, placementPriority = 0;
    };
    const std::vector<RawJig>& rawJigs(const StructureTemplate& templ);
    std::vector<Jig> jigsawsOf(const StructureTemplate& templ, int px, int py, int pz, int rotation);
    std::vector<Jig> shuffledJigsaws(const Element& element, int px, int py, int pz, int rotation);
    static void shuffle(std::vector<Jig>& list, JavaRandom& random);

    [[nodiscard]] Box templateBox(const StructureTemplate& templ, int x, int y, int z, int rotation) const;
    [[nodiscard]] Box elementBox(const Element& element, int x, int y, int z, int rotation) const;
    void tryPlacingChildren(std::size_t pieceIndex, const std::shared_ptr<Space>& space, int depth);

    std::string aliasLookup(const std::string& pool) const;
    std::unordered_map<std::string, std::string> aliasMap(int startY) const;

    const JigsawSpec& spec_;
    std::string dataRoot_;
    const BlockRegistry& registry_;
    const BlockTags* tags_;
    std::int64_t seed_;
    int chunkX_, chunkZ_;
    TemplateLibrary& templates_;
    JavaRandom random_;
    std::unordered_map<std::string, Pool> pools_;
    std::unordered_map<const StructureTemplate*, std::vector<RawJig>> jigCache_;
    std::unordered_map<std::string, std::string> alias_;
    JigsawPlacement* out_ = nullptr;

    struct PieceState {
        std::size_t piece = 0;
        std::shared_ptr<Space> space;
        int depth = 0;
    };
    // The pieces as the game keeps them: box, ground level delta, rotation, the element, and the corner it was placed at.
    struct Piece {
        const Element* element = nullptr;
        int x = 0, y = 0, z = 0;
        int rotation = 0;
        int groundDelta = 0;
        Box box;
    };
    std::vector<Piece> pieces_;
    std::map<int, std::deque<PieceState>, std::greater<int>> placing_;  // SequencedPriorityIterator
};

Box Assembler::elementBox(const Element& element, int x, int y, int z, int rotation) const {
    Box box;
    for (const ElementPart& part : element.parts) {
        const Box one = part.templ ? templateBox(*part.templ, x, y, z, rotation) : Box{};
        if (!one.valid()) continue;
        if (!box.valid()) {
            box = one;
            continue;
        }
        box.x0 = std::min(box.x0, one.x0);
        box.y0 = std::min(box.y0, one.y0);
        box.z0 = std::min(box.z0, one.z0);
        box.x1 = std::max(box.x1, one.x1);
        box.y1 = std::max(box.y1, one.y1);
        box.z1 = std::max(box.z1, one.z1);
    }
    return box;
}

Box Assembler::templateBox(const StructureTemplate& templ, int x, int y, int z, int rotation) const {
    const std::array<int, 3> a = rotateAboutCorner(0, 0, 0, rotation);
    const std::array<int, 3> b = rotateAboutCorner(templ.size[0] - 1, templ.size[1] - 1, templ.size[2] - 1, rotation);
    Box box;
    box.x0 = std::min(x + a[0], x + b[0]);
    box.y0 = std::min(y + a[1], y + b[1]);
    box.z0 = std::min(z + a[2], z + b[2]);
    box.x1 = std::max(x + a[0], x + b[0]);
    box.y1 = std::max(y + a[1], y + b[1]);
    box.z1 = std::max(z + a[2], z + b[2]);
    return box;
}

const Pool& Assembler::pool(const std::string& name) {
    const std::string trimmed = withoutNamespace(name);
    auto it = pools_.find(trimmed);
    if (it != pools_.end()) return it->second;
    Pool loaded;
    const auto doc = readJson(fs::path(dataRoot_) / "data" / "minecraft" / "worldgen" / "template_pool" / (trimmed + ".json"));
    if (!doc) return pools_.emplace(trimmed, std::move(loaded)).first->second;
    loaded.fallback = doc->value("fallback", std::string("minecraft:empty"));
    const auto makePart = [&](const json& one) {
        ElementPart part;
        part.templ = templates_.get(one.value("location", std::string{}));
        if (one.contains("processors")) part.processors = readProcessors(dataRoot_, one["processors"], registry_);
        return part;
    };
    const auto addElement = [&](const json& one, int weight, bool empty) {
        Element element;
        element.weight = weight;
        element.empty = empty;
        element.rigid = one.value("projection", std::string("rigid")) != "terrain_matching";
        if (!empty) {
            ElementPart part = makePart(one);
            if (!part.templ) return;
            element.parts.push_back(std::move(part));
        }
        const int index = static_cast<int>(loaded.elements.size());
        loaded.elements.push_back(std::move(element));
        for (int i = 0; i < weight; ++i) loaded.flat.push_back(index);
    };
    for (const json& entry : doc->value("elements", json::array())) {
        const int weight = std::max(1, entry.value("weight", 1));
        const json& elementJson = entry.value("element", json::object());
        const std::string type = withoutNamespace(elementJson.value("element_type", std::string{}));
        if (type == "empty_pool_element") {
            addElement(elementJson, weight, true);
        } else if (type == "list_pool_element") {
            Element element;
            element.weight = weight;
            element.rigid = elementJson.value("projection", std::string("rigid")) != "terrain_matching";
            for (const json& one : elementJson.value("elements", json::array())) {
                const std::string partType = withoutNamespace(one.value("element_type", std::string("single_pool_element")));
                if (partType != "single_pool_element" && partType != "legacy_single_pool_element") continue;
                ElementPart part = makePart(one);
                if (part.templ) element.parts.push_back(std::move(part));
            }
            if (element.parts.empty()) continue;
            const int index = static_cast<int>(loaded.elements.size());
            loaded.elements.push_back(std::move(element));
            for (int i = 0; i < weight; ++i) loaded.flat.push_back(index);
        } else if (type == "feature_pool_element") {
            // (a feature and no template: it places no blocks here, and it is not the empty element either -- the list
            // treats it as a candidate with nothing in it)
            addElement(elementJson, weight, true);
        } else if (type == "single_pool_element" || type == "legacy_single_pool_element") {
            addElement(elementJson, weight, false);
        }
    }
    return pools_.emplace(trimmed, std::move(loaded)).first->second;
}

const Element* Assembler::drawTemplate(const Pool& from) {
    static const Element kEmpty;  // (StructureTemplatePool.getRandomTemplate: an empty pool gives the empty element)
    if (from.flat.empty()) return &kEmpty;
    const int roll = random_.nextInt(static_cast<std::int32_t>(from.flat.size()));
    return &from.elements[static_cast<std::size_t>(from.flat[static_cast<std::size_t>(roll)])];
}

std::vector<int> Assembler::shuffledTemplates(const Pool& from) {
    std::vector<int> order = from.flat;
    for (std::size_t i = order.size(); i > 1; --i) {  // Util.shuffle
        const std::size_t j = static_cast<std::size_t>(random_.nextInt(static_cast<std::int32_t>(i)));
        std::swap(order[i - 1], order[j]);
    }
    return order;
}

void Assembler::shuffle(std::vector<Jig>& list, JavaRandom& random) {
    for (std::size_t i = list.size(); i > 1; --i) {
        const std::size_t j = static_cast<std::size_t>(random.nextInt(static_cast<std::int32_t>(i)));
        std::swap(list[i - 1], list[j]);
    }
}

const std::vector<Assembler::RawJig>& Assembler::rawJigs(const StructureTemplate& templ) {
    const auto found = jigCache_.find(&templ);
    if (found != jigCache_.end()) return found->second;
    std::vector<RawJig> list;
    // A piece is tried in up to four rotations for every template of every connector, so the template's thousands of blocks are
    // scanned once here, not for every attempt: only its jigsaw blocks matter, and their parsed state and tag never change.
    std::vector<std::int8_t> paletteKind(templ.palette.size(), -1);  // -1 unknown, 0 not jigsaw, 1 jigsaw
    for (const StructureTemplate::Block& block : templ.blocks) {
        std::int8_t& kind = paletteKind[block.palette];
        if (kind < 0) kind = templ.palette[block.palette].rfind("minecraft:jigsaw", 0) == 0 ? 1 : 0;
        if (kind == 0) continue;
        const std::string& stateText = templ.palette[block.palette];
        RawJig jig;
        jig.x = block.x;
        jig.y = block.y;
        jig.z = block.z;
        const Block state = registry_.parse(stateText).value_or(Block::Air);
        if (const std::string_view orientation = registry_.get(state, "orientation"); !orientation.empty()) {
            const std::size_t underscore = orientation.rfind('_');
            const std::string_view front = orientation.substr(0, underscore);
            const std::string_view top = underscore == std::string_view::npos ? std::string_view{} : orientation.substr(underscore + 1);
            const int frontDir = directionOfName(front);
            const int topDir = directionOfName(top);
            if (frontDir >= 0) { jig.front = frontDir; jig.hasFront = true; }
            if (topDir >= 0) { jig.top = topDir; jig.hasTop = true; }
        }
        if (block.hasNbt) {
            jig.hasName = block.nbt.get("name") != nullptr;
            jig.name = block.nbt.getString("name");
            jig.target = block.nbt.getString("target");
            jig.pool = block.nbt.getString("pool");
            jig.rollable = block.nbt.getString("joint") == "rollable";
            jig.selectionPriority = static_cast<int>(block.nbt.getInt("selection_priority", 0));
            jig.placementPriority = static_cast<int>(block.nbt.getInt("placement_priority", 0));
        }
        list.push_back(std::move(jig));
    }
    return jigCache_.emplace(&templ, std::move(list)).first->second;
}

std::vector<Jig> Assembler::jigsawsOf(const StructureTemplate& templ, int px, int py, int pz, int rotation) {
    const std::vector<RawJig>& raw = rawJigs(templ);
    std::vector<Jig> out;
    out.reserve(raw.size());
    for (const RawJig& source : raw) {
        Jig jig;
        const std::array<int, 3> local = rotateAboutCorner(source.x, source.y, source.z, rotation);
        jig.x = px + local[0];
        jig.y = py + local[1];
        jig.z = pz + local[2];
        if (source.hasFront) jig.front = rotateDirection(source.front, rotation);
        if (source.hasTop) jig.top = rotateDirection(source.top, rotation);
        jig.hasName = source.hasName;
        jig.name = source.name;
        jig.target = source.target;
        jig.pool = source.pool;
        jig.rollable = source.rollable;
        jig.selectionPriority = source.selectionPriority;
        jig.placementPriority = source.placementPriority;
        out.push_back(std::move(jig));
    }
    return out;
}

std::vector<Jig> Assembler::shuffledJigsaws(const Element& element, int px, int py, int pz, int rotation) {
    std::vector<Jig> list;
    if (element.hasParts() && element.parts.front().templ) list = jigsawsOf(*element.parts.front().templ, px, py, pz, rotation);
    shuffle(list, random_);
    // sortBySelectionPriority: stable, highest first.
    std::stable_sort(list.begin(), list.end(), [](const Jig& a, const Jig& b) { return a.selectionPriority > b.selectionPriority; });
    return list;
}

// JigsawBlock.canAttach.
bool canAttach(const Jig& parent, const Jig& child) {
    if (parent.front != opposite(child.front)) return false;
    if (!parent.rollable && parent.top != child.top) return false;
    if (child.hasName && parent.target != child.name) return false;
    return true;
}

std::unordered_map<std::string, std::string> Assembler::aliasMap(int startY) const {
    std::unordered_map<std::string, std::string> map;
    if (spec_.poolAliases.empty()) return map;
    // PoolAliasLookup.create: a legacy source from the level seed, a long off it, and a positional source for the start
    // position. None of this touches the layout's random.
    JavaRandom source(seed_);
    const std::int64_t factorySeed = source.nextLong();
    JavaRandom positional(positionSeed(chunkX_ * 16, startY, chunkZ_ * 16) ^ factorySeed);
    for (const JigsawSpec::AliasBinding& binding : spec_.poolAliases) {
        switch (binding.kind) {
            case JigsawSpec::AliasBinding::Kind::Direct:
                if (!binding.targets.empty()) map[binding.alias] = binding.targets.front().target;
                break;
            case JigsawSpec::AliasBinding::Kind::Random: {
                int total = 0;
                for (const auto& target : binding.targets) total += std::max(1, target.weight);
                if (total <= 0) break;
                int roll = positional.nextInt(total);
                for (const auto& target : binding.targets) {
                    roll -= std::max(1, target.weight);
                    if (roll < 0) {
                        map[binding.alias] = target.target;
                        break;
                    }
                }
                break;
            }
            case JigsawSpec::AliasBinding::Kind::RandomGroup: {
                int total = 0;
                for (const int weight : binding.groupWeights) total += std::max(1, weight);
                if (total <= 0) break;
                int roll = positional.nextInt(total);
                for (std::size_t g = 0; g < binding.groups.size(); ++g) {
                    roll -= std::max(1, binding.groupWeights[g]);
                    if (roll < 0) {
                        for (const auto& pair : binding.groups[g]) map[pair.alias] = pair.target;
                        break;
                    }
                }
                break;
            }
        }
    }
    return map;
}

std::string Assembler::aliasLookup(const std::string& poolName) const {
    const auto it = alias_.find(withoutNamespace(poolName));
    return it == alias_.end() ? withoutNamespace(poolName) : it->second;
}

JigsawPlacement Assembler::run(int minY, int maxY) {
    JigsawPlacement out;
    out_ = &out;
    random_.setLargeFeatureSeed(seed_, chunkX_, chunkZ_);
    if (spec_.startHeight.kind == JigsawSpec::StartHeight::Kind::None) return out;
    // findGenerationPoint: the start height (one draw for a uniform provider).
    int startY = spec_.startHeight.min;
    if (spec_.startHeight.kind == JigsawSpec::StartHeight::Kind::Uniform && spec_.startHeight.min <= spec_.startHeight.max) {
        startY = spec_.startHeight.min + random_.nextInt(spec_.startHeight.max - spec_.startHeight.min + 1);
    }
    // addPieces: the start piece's rotation, the pool aliases (their own random), then the start element.
    const int rotation = random_.nextInt(4);
    alias_ = aliasMap(startY);
    const Pool& startPool = pool(aliasLookup(spec_.startPool));
    const Element* start = drawTemplate(startPool);
    if (start == nullptr || start->empty || !start->hasParts()) return out;
    // The start piece's corner: the start position itself, or (with a named connector) the corner that puts that connector
    // on the start position (getRandomNamedJigsaw).
    const int posX = chunkX_ * 16, posZ = chunkZ_ * 16;
    int cornerX = posX, cornerY = startY, cornerZ = posZ;
    if (!spec_.startJigsawName.empty()) {
        const std::string wanted = withoutNamespace(spec_.startJigsawName);
        const std::vector<Jig> list = shuffledJigsaws(*start, posX, startY, posZ, rotation);
        const Jig* named = nullptr;
        for (const Jig& jig : list) {
            if (jig.hasName && withoutNamespace(jig.name) == wanted) {
                named = &jig;
                break;
            }
        }
        if (named == nullptr) return out;  // (the game logs "No starting jigsaw" and gives up)
        cornerX = 2 * posX - named->x;
        cornerY = 2 * startY - named->y;
        cornerZ = 2 * posZ - named->z;
    }
    Box box = elementBox(*start, cornerX, cornerY, cornerZ, rotation);
    const int centerX = (box.x0 + box.x1) / 2;
    const int centerZ = (box.z0 + box.z1) / 2;
    const int groundDelta = 1;  // StructurePoolElement.getGroundLevelDelta (26.3: every pool element reports 1)
    // The y the piece is moved to: the corner's own when there is no heightmap projection, else the corner's y plus the first
    // free height of the terrain over the middle of the piece's footprint (addPieces' `projectStartToHeightmap` branch).
    int startYY = cornerY;
    if (!spec_.projectStartToHeightmap.empty() && spec_.firstFreeHeight) {
        startYY = cornerY + spec_.firstFreeHeight(centerX, centerZ);
    }
    // The piece is moved so that its bottom (less the ground level delta) is that y, not the corner's.
    const int shift = startYY - (box.y0 + groundDelta);
    box.move(shift);
    cornerY += shift;
    // dimension_padding: a start piece that does not fit inside the world keeps its padding clear is not built.
    if (spec_.dimensionPadding > 0 && (box.y0 < minY + spec_.dimensionPadding || box.y1 > maxY - spec_.dimensionPadding)) return out;
    // The space the structure may grow into: the max-distance box (JigsawStructure.MaxDistance, a plain int means the same
    // both ways) minus the start piece, its middle at the y the start piece was moved to.
    Space space;
    space.allowed.x0 = centerX - spec_.maxDistanceFromCenter;
    space.allowed.x1 = centerX + spec_.maxDistanceFromCenter;
    space.allowed.y0 = std::max(startYY - spec_.maxDistanceFromCenter, minY + spec_.dimensionPadding);
    space.allowed.y1 = std::min(startYY + spec_.maxDistanceFromCenter, maxY - spec_.dimensionPadding);
    space.allowed.z0 = centerZ - spec_.maxDistanceFromCenter;
    space.allowed.z1 = centerZ + spec_.maxDistanceFromCenter;
    space.taken.push_back(box);
    out.stubX = centerX;
    // (the generation point is the start position plus the corner's own offset from it, which a named connector biases)
    out.stubY = startYY + (cornerY - shift - startY);
    out.stubZ = centerZ;
    auto shared = std::make_shared<Space>(space);
    Piece startPiece;
    startPiece.element = start;
    startPiece.x = cornerX;
    startPiece.y = cornerY;
    startPiece.z = cornerZ;
    startPiece.rotation = rotation;
    startPiece.groundDelta = groundDelta;
    startPiece.box = box;
    pieces_.push_back(startPiece);
    out.started = true;
    // tryPlacingChildren over the start piece, then every piece a connector added, in the priority order the game's
    // SequencedPriorityIterator hands them out.
    tryPlacingChildren(0, shared, 0);
    while (!placing_.empty()) {
        auto it = placing_.begin();
        const PieceState state = it->second.front();
        it->second.pop_front();
        if (it->second.empty()) placing_.erase(it);
        tryPlacingChildren(state.piece, state.space, state.depth);
    }
    // Write the pieces in the order they were made (the game places them into a chunk in the same order, so the last piece
    // over a block wins).
    for (const Piece& piece : pieces_) {
        worldgen::PlacementTarget target;
        // (the world is not read: protected_blocks keeps a block that is already there, and the pieces are written into a
        // fresh chunk; a piece placed over another piece's block is not a case vanilla's protected blocks covers)
        target.existing = [](int, int, int) { return Block::Air; };
        target.set = [&out](int x, int y, int z, Block state) { out.blocks.push_back(PlacedStructureBlock{x, y, z, state}); };
        for (const ElementPart& part : piece.element->parts) {
            if (part.templ) (void)placeTemplate(*part.templ, part.processors, registry_, tags_, piece.x, piece.y, piece.z, piece.rotation, target);
        }
        out.pieces.push_back(PlacedPiece{piece.box.x0, piece.box.y0, piece.box.z0, piece.box.x1, piece.box.y1, piece.box.z1, piece.groundDelta});
    }
    return out;
}

void Assembler::tryPlacingChildren(std::size_t pieceIndex, const std::shared_ptr<Space>& space, int depth) {
    const Piece parent = pieces_[pieceIndex];  // (a copy: pieces_ grows below)
    const int parentMinY = parent.box.y0;
    const int parentGroundDelta = parent.groundDelta;
    const int maxDepth = spec_.size;
    std::shared_ptr<Space> local;
    for (const Jig& parentJig : shuffledJigsaws(*parent.element, parent.x, parent.y, parent.z, parent.rotation)) {
        const int joinX = parentJig.x + kStep[parentJig.front][0];
        const int joinY = parentJig.y + kStep[parentJig.front][1];
        const int joinZ = parentJig.z + kStep[parentJig.front][2];
        const int jigY = parentJig.y - parentMinY;
        const int priority = parentJig.placementPriority;
        if (parentJig.pool.empty()) continue;
        const Pool& from = pool(aliasLookup(parentJig.pool));
        const Pool& fallback = pool(from.fallback);
        // The space this connector's children are tested against: the parent's own box when the join is inside it (a
        // connector facing into the piece), else the space the parent itself was placed into.
        std::shared_ptr<Space> free = space;
        if (joinX >= parent.box.x0 && joinX <= parent.box.x1 && joinY >= parent.box.y0 && joinY <= parent.box.y1 && joinZ >= parent.box.z0 && joinZ <= parent.box.z1) {
            if (!local) {
                local = std::make_shared<Space>();
                local->allowed = parent.box;
            }
            free = local;
        }
        std::vector<const Element*> candidates;
        if (depth != maxDepth) {
            for (const int index : shuffledTemplates(from)) candidates.push_back(&from.elements[static_cast<std::size_t>(index)]);
        }
        for (const int index : shuffledTemplates(fallback)) candidates.push_back(&fallback.elements[static_cast<std::size_t>(index)]);
        bool placed = false;
        for (const Element* child : candidates) {
            if (child->empty) break;  // (EmptyPoolElement: nothing can be placed through this connector)
            if (!child->hasParts()) continue;
            std::vector<int> rotations = {0, 1, 2, 3};  // Rotation.getShuffled
            for (std::size_t i = rotations.size(); i > 1; --i) {
                const std::size_t j = static_cast<std::size_t>(random_.nextInt(static_cast<std::int32_t>(i)));
                std::swap(rotations[i - 1], rotations[j]);
            }
            for (const int rotation : rotations) {
                const std::vector<Jig> childJigs = shuffledJigsaws(*child, 0, 0, 0, rotation);
                for (const Jig& childJig : childJigs) {
                    if (!canAttach(parentJig, childJig)) continue;
                    const int offX = joinX - childJig.x;
                    const int offY = joinY - childJig.y;
                    const int offZ = joinZ - childJig.z;
                    const Box childBox = elementBox(*child, offX, offY, offZ, rotation);
                    // Where the child's own bottom goes: a rigid child of a rigid parent hangs off the parent's floor level
                    // (`jigY - childJig.y`); anything else is set down on the heightmap at the parent's connector instead.
                    const int dy = jigY - childJig.y + stepY(parentJig.front);
                    int joinYY = 0;
                    if (parent.element->rigid && child->rigid) {
                        joinYY = parentMinY + dy;
                    } else {
                        const int ground = spec_.firstFreeHeight ? spec_.firstFreeHeight(parentJig.x, parentJig.z) : parentMinY + dy;
                        joinYY = ground - childJig.y;
                    }
                    const int shift = joinYY - childBox.y0;
                    Box moved = childBox;
                    moved.move(shift);
                    if (!fitsFree(*free, moved)) continue;
                    free->taken.push_back(moved);
                    Piece piece;
                    piece.element = child;
                    piece.x = offX;
                    piece.y = offY + shift;
                    piece.z = offZ;
                    piece.rotation = rotation;
                    piece.groundDelta = child->rigid ? parentGroundDelta - dy : 1;  // StructurePoolElement.getGroundLevelDelta
                    piece.box = moved;
                    pieces_.push_back(piece);
                    const std::size_t childIndex = pieces_.size() - 1;
                    if (depth + 1 <= maxDepth) placing_[priority].push_back(PieceState{childIndex, free, depth + 1});
                    // The junctions, for the beardifier: the parent's at its front position, the child's at the connector,
                    // both with the height difference the join makes.
                    out_->junctions.push_back(PlacedJunction{joinX, parentMinY + parentGroundDelta, joinZ, dy});
                    out_->junctions.push_back(PlacedJunction{parentJig.x, parentJig.y - childJig.y + piece.groundDelta, parentJig.z, -dy});
                    placed = true;
                    break;
                }
                if (placed) break;
            }
            if (placed) break;
        }
    }
}

}  // namespace

namespace {
struct LayoutKey {
    std::string dataRoot, startPool;
    std::int64_t seed = 0;
    int chunkX = 0, chunkZ = 0;
    bool operator==(const LayoutKey& other) const {
        return seed == other.seed && chunkX == other.chunkX && chunkZ == other.chunkZ && startPool == other.startPool && dataRoot == other.dataRoot;
    }
};
struct LayoutHash {
    std::size_t operator()(const LayoutKey& k) const {
        std::size_t h = std::hash<std::string>{}(k.startPool) ^ (std::hash<std::string>{}(k.dataRoot) << 1);
        h ^= static_cast<std::size_t>(k.seed) * 0x9E3779B97F4A7C15ULL;
        h ^= static_cast<std::size_t>(static_cast<std::uint32_t>(k.chunkX)) << 3;
        h ^= static_cast<std::size_t>(static_cast<std::uint32_t>(k.chunkZ)) << 29;
        return h;
    }
};
std::mutex& layoutMutex() {
    static std::mutex mutex;
    return mutex;
}
std::unordered_map<LayoutKey, std::shared_ptr<const JigsawPlacement>, LayoutHash>& layoutCache() {
    static std::unordered_map<LayoutKey, std::shared_ptr<const JigsawPlacement>, LayoutHash> cache;
    return cache;
}
std::deque<LayoutKey>& layoutOrder() {
    static std::deque<LayoutKey> order;
    return order;
}
}  // namespace

std::shared_ptr<const JigsawPlacement> assembleJigsawAt(const JigsawSpec& spec, const std::string& dataRoot, const BlockRegistry& registry, const BlockTags* tags,
                                                       std::int64_t seed, int chunkX, int chunkZ) {
    const LayoutKey key{dataRoot, spec.startPool, seed, chunkX, chunkZ};
    {
        std::lock_guard<std::mutex> lock(layoutMutex());
        const auto it = layoutCache().find(key);
        if (it != layoutCache().end()) return it->second;
    }
    Assembler assembler(spec, dataRoot, registry, tags, seed, chunkX, chunkZ);
    auto built = std::make_shared<const JigsawPlacement>(assembler.run(falcon::kMinY, falcon::kMaxY - 1));
    std::lock_guard<std::mutex> lock(layoutMutex());
    layoutCache().emplace(key, built);
    layoutOrder().push_back(key);
    constexpr std::size_t kCacheSize = 6;  // (a trial chamber's layout is a few hundred thousand blocks)
    while (layoutOrder().size() > kCacheSize) {
        layoutCache().erase(layoutOrder().front());
        layoutOrder().pop_front();
    }
    return built;
}

}  // namespace falcon::worldgen
