#include "falcon/worldgen/structure_jigsaw.hpp"

#include "falcon/util/log.hpp"
#include "falcon/world/chunk.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <random>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace falcon::worldgen {
namespace {

namespace fs = std::filesystem;
using json = nlohmann::json;

// ---- rotation --------------------------------------------------------------------------------------------------------------------

const char* const kDirectionNames[4] = {"north", "east", "south", "west"};  // 0 -z, 1 +x, 2 +z, 3 -x

int directionOfName(std::string_view name) {
    for (int i = 0; i < 4; ++i)
        if (name == kDirectionNames[i]) return i;
    return -1;
}

int rotateDirection(int direction, int rotation) { return (direction + (rotation & 3)) & 3; }

// A template position (0-based, inside its own size) turned clockwise `rotation` quarter turns.
void rotatePosition(int& x, int& z, const std::array<int, 3>& size, int rotation) {
    const int sx = size[0], sz = size[2];
    switch (rotation & 3) {
        case 1: {
            const int nx = sz - 1 - z;
            z = x;
            x = nx;
            break;
        }
        case 2:
            x = sx - 1 - x;
            z = sz - 1 - z;
            break;
        case 3: {
            const int nz = sx - 1 - x;
            x = z;
            z = nz;
            break;
        }
        default: break;
    }
}

std::array<int, 3> rotatedSize(const std::array<int, 3>& size, int rotation) {
    return (rotation & 3) == 1 || (rotation & 3) == 3 ? std::array<int, 3>{size[2], size[1], size[0]} : size;
}

// A block state turned with its piece: the properties that name a direction turn, everything else (half, open,
// waterlogged, shape, part ...) stays. The game rotates each block state itself; this is the same rule read off the
// property names, which covers every block a village is made of.
Block rotateState(const BlockRegistry& registry, Block state, int rotation) {
    const int quarter = rotation & 3;
    if (quarter == 0) return state;
    Block out = state;
    if (const std::string_view facing = registry.get(out, "facing"); !facing.empty()) {
        const int direction = directionOfName(facing);
        if (direction >= 0) out = registry.with(out, "facing", kDirectionNames[rotateDirection(direction, quarter)]);
    }
    if (const std::string_view orientation = registry.get(out, "orientation"); !orientation.empty()) {  // a jigsaw's FrontAndTop
        const std::size_t underscore = orientation.rfind('_');
        const std::string front(orientation.substr(0, underscore == std::string_view::npos ? orientation.size() : underscore));
        const std::string top(underscore == std::string_view::npos ? std::string{} : std::string(orientation.substr(underscore)));
        const int direction = directionOfName(front);
        if (direction >= 0) out = registry.with(out, "orientation", std::string(kDirectionNames[rotateDirection(direction, quarter)]) + top);
    }
    if (const std::string_view axis = registry.get(out, "axis"); !axis.empty() && (axis == "x" || axis == "z") && (quarter & 1) != 0) {
        out = registry.with(out, "axis", axis == "x" ? "z" : "x");
    }
    if (const std::string_view turn = registry.get(out, "rotation"); !turn.empty()) {  // signs and banners: 0..15
        const int value = std::atoi(std::string(turn).c_str());
        if (value >= 0 && value < 16) out = registry.with(out, "rotation", std::to_string((value + 4 * quarter) & 15));
    }
    // A stair's corner turns with its piece (StairBlock.rotate: a quarter turn swaps left and right; a half turn does not).
    if ((quarter & 1) != 0) {
        if (const std::string_view shape = registry.get(out, "shape"); !shape.empty()) {
            if (shape == "inner_left") out = registry.with(out, "shape", "inner_right");
            else if (shape == "inner_right") out = registry.with(out, "shape", "inner_left");
            else if (shape == "outer_left") out = registry.with(out, "shape", "outer_right");
            else if (shape == "outer_right") out = registry.with(out, "shape", "outer_left");
        }
    }
    std::array<std::string, 4> sides;
    bool connectors = true;
    for (int i = 0; i < 4; ++i) {
        const std::string_view value = registry.get(out, kDirectionNames[i]);
        if (value.empty()) {
            connectors = false;
            break;
        }
        sides[static_cast<std::size_t>(i)] = std::string(value);
    }
    if (connectors) {
        for (int i = 0; i < 4; ++i) out = registry.with(out, kDirectionNames[rotateDirection(i, quarter)], sides[static_cast<std::size_t>(i)]);
    }
    return out;
}

// ---- reading the game's files ----------------------------------------------------------------------------------------------------

std::string pathOf(const std::string& name) {  // "minecraft:village/plains/houses" -> "village/plains/houses"
    return name.rfind("minecraft:", 0) == 0 ? name.substr(10) : name;
}

std::optional<json> readJson(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    json doc = json::parse(in, nullptr, false, true);
    if (doc.is_discarded() || !doc.is_object()) return std::nullopt;
    return doc;
}

std::string blockNameOf(const std::string& stateText) { return pathOf(stateText.substr(0, stateText.find('['))); }

// ---- processors ------------------------------------------------------------------------------------------------------------------

struct Rule {
    std::string inputBlock;  // empty: any block
    float probability = 1.0f;
    Block output = Block::Air;
};

struct Processors {
    std::vector<Rule> rules;
    float integrity = 1.0f;  // block_rot: a block is dropped with probability 1 - integrity
};

Processors loadProcessors(const json& list, const BlockRegistry& registry, const std::string& dataRoot) {
    Processors out;
    std::vector<json> entries;
    if (list.is_array()) {
        entries.assign(list.begin(), list.end());
    } else if (list.is_object()) {
        entries = list.value("processors", json::array()).get<std::vector<json>>();
    }
    static std::unordered_set<std::string> noted;
    for (const json& processor : entries) {
        const std::string type = pathOf(processor.value("processor_type", std::string{}));
        if (type == "rule") {
            for (const json& ruleJson : processor.value("rules", json::array())) {
                const json& predicate = ruleJson.value("input_predicate", json::object());
                const std::string predicateType = pathOf(predicate.value("predicate_type", std::string{}));
                Rule rule;
                if (predicateType == "block_match" || predicateType == "random_block_match") {
                    rule.inputBlock = blockNameOf(predicate.value("block", std::string{}));
                    rule.probability = predicateType == "block_match" ? 1.0f : predicate.value("probability", 1.0f);
                } else if (predicateType != "always_true") {
                    continue;  // a predicate this port does not know: leave the block as the template has it
                }
                if (!ruleJson.contains("output_state")) continue;
                rule.output = registry.parse(ruleJson.value("output_state", std::string{})).value_or(Block::Air);
                out.rules.push_back(std::move(rule));
            }
        } else if (type == "block_rot") {
            out.integrity = processor.value("integrity", 1.0f);
        } else if (!noted.contains(type)) {
            noted.insert(type);
            falcon::log::line("structure processors: %s is not ported (its pieces are placed whole)\n", type.c_str());
        }
    }
    (void)dataRoot;
    return out;
}

// A template pool: weighted elements, each a template and the processors its placement rolls.
struct Element {
    std::string location;  // "village/plains/houses/plains_small_house_1"
    std::string processorsName;  // a processor list name, or empty
    json processorsInline;       // an inline "processors" array, or empty
    bool hasProcessors = false;
    int weight = 1;
};

struct Pool {
    std::vector<Element> elements;
    int totalWeight = 0;
};

Pool loadPool(const std::string& dataRoot, const std::string& name) {
    Pool pool;
    const auto doc = readJson(fs::path(dataRoot) / "data" / "minecraft" / "worldgen" / "template_pool" / (pathOf(name) + ".json"));
    if (!doc) return pool;
    for (const json& entry : doc->value("elements", json::array())) {
        const int weight = entry.value("weight", 1);
        const json& element = entry.value("element", json::object());
        const std::string type = pathOf(element.value("element_type", std::string{}));
        const auto add = [&](const json& one) {
            const std::string location = pathOf(one.value("location", std::string{}));
            if (location.empty()) return;
            Element e;
            e.location = location;
            e.weight = weight;
            if (one.contains("processors")) {
                e.hasProcessors = true;
                if (one["processors"].is_string()) e.processorsName = pathOf(one["processors"].get<std::string>());
                else e.processorsInline = one["processors"];
            }
            pool.elements.push_back(std::move(e));
        };
        if (type == "single_pool_element" || type == "legacy_single_pool_element") add(element);
        else if (type == "list_pool_element")
            for (const json& one : element.value("elements", json::array())) add(one);
        // feature_pool_element and empty_pool_element place no template: they cannot be a piece here.
    }
    for (const Element& e : pool.elements) pool.totalWeight += std::max(1, e.weight);
    return pool;
}

// ---- templates and connectors ----------------------------------------------------------------------------------------------------

struct CachedTemplate {
    std::optional<StructureTemplate> value;
};

class Templates {
public:
    explicit Templates(std::string dataRoot) : dataRoot_(std::move(dataRoot)) {}

    const StructureTemplate* get(const std::string& location) {
        auto it = cache_.find(location);
        if (it == cache_.end()) {
            it = cache_.emplace(location, CachedTemplate{StructureTemplate::readFile(dataRoot_, "structure/" + location + ".nbt")}).first;
        }
        return it->second.value ? &*it->second.value : nullptr;
    }

private:
    std::string dataRoot_;
    std::unordered_map<std::string, CachedTemplate> cache_;
};

struct Connector {
    int x = 0, y = 0, z = 0;     // inside the template
    int direction = 0;           // where the jigsaw faces, out of the piece
    std::string name, target, pool;
    Block finalState = Block::Air;
    bool used = false;
};

// The jigsaw blocks of a template: each names its target and the pool a child comes from, and the state's `orientation`
// says which way it faces. A template's jigsaw blocks are never placed themselves: their final state is.
std::vector<Connector> connectorsOf(const StructureTemplate& templ, const BlockRegistry& registry) {
    std::vector<Connector> out;
    for (const StructureTemplate::Block& block : templ.blocks) {
        const std::string& stateText = templ.palette[block.palette];
        if (stateText.rfind("minecraft:jigsaw", 0) != 0) continue;
        Connector connector;
        connector.x = block.x;
        connector.y = block.y;
        connector.z = block.z;
        if (!block.hasNbt) continue;
        connector.name = block.nbt.getString("name");
        connector.target = block.nbt.getString("target");
        connector.pool = block.nbt.getString("pool");
        if (const std::string finalState = block.nbt.getString("final_state"); !finalState.empty() && finalState != "minecraft:air") {
            connector.finalState = registry.parse(finalState).value_or(Block::Air);
        }
        const Block state = registry.parse(stateText).value_or(Block::Air);
        if (const std::string_view facing = registry.get(state, "orientation"); !facing.empty()) {
            const std::string_view front = facing.substr(0, facing.rfind('_'));
            connector.direction = std::max(0, directionOfName(front));
        } else if (const std::string_view horizontal = registry.get(state, "facing"); !horizontal.empty()) {
            connector.direction = std::max(0, directionOfName(horizontal));
        }
        out.push_back(std::move(connector));
    }
    return out;
}

// ---- pieces ----------------------------------------------------------------------------------------------------------------------

struct Box {
    int x0 = 0, y0 = 0, z0 = 0, x1 = -1, y1 = -1, z1 = -1;  // inclusive
    [[nodiscard]] bool valid() const { return x1 >= x0 && y1 >= y0 && z1 >= z0; }
    // The game's own rule: touching faces are fine, sharing blocks is not.
    [[nodiscard]] bool intersects(const Box& other) const { return x0 < other.x1 && x1 > other.x0 && y0 < other.y1 && y1 > other.y0 && z0 < other.z1 && z1 > other.z0; }
    [[nodiscard]] bool isInside(int cx, int cy, int cz, int distance) const {
        return x0 >= cx - distance && x1 <= cx + distance && y0 >= cy - distance && y1 <= cy + distance && z0 >= cz - distance && z1 <= cz + distance;
    }
};

struct Piece {
    const StructureTemplate* templ = nullptr;
    int rotation = 0;
    int x = 0, y = 0, z = 0;  // the template's corner, in structure-local blocks (the start piece is 0,0,0)
    int depth = 0;
    Box box;
    std::vector<Connector> connectors;  // positions and directions already turned with the piece
    Processors processors;
};

struct Rng {
    std::mt19937_64 state;
    explicit Rng(std::uint64_t seed) : state(seed) {}
    std::uint32_t next() { return static_cast<std::uint32_t>(state() >> 32); }
    int below(int bound) { return bound <= 0 ? 0 : static_cast<int>(next() % static_cast<std::uint32_t>(bound)); }
    float unit() { return static_cast<float>(next() & 0xFFFFFF) / static_cast<float>(0x1000000); }
};

std::uint64_t mix(std::uint64_t z) {
    z += 0x9E3779B97F4A7C15ULL;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

}  // namespace

namespace {
// (the layout itself, below; kept behind a small cache so a village is laid out once, not once per chunk it covers)
JigsawResult buildJigsaw(const JigsawSpec& spec, const std::string& dataRoot, const BlockRegistry& registry, std::uint64_t seed, int ox, int oy, int oz);
}  // namespace

JigsawResult assembleJigsaw(const JigsawSpec& spec, const std::string& dataRoot, const BlockRegistry& registry, std::uint64_t seed, int ox, int oy, int oz) {
    // A village is asked for once per chunk it covers (thirty times or so), by chunk workers running in parallel, and every
    // one of those calls would read and lay out the same forty pieces again. The last few results are kept here instead:
    // the answer for one place is one answer, and a chunk only stamps the blocks inside itself.
    struct Key {
        std::string dataRoot, startPool;
        std::uint64_t seed = 0;
        int ox = 0, oy = 0, oz = 0;
        bool operator==(const Key& other) const {
            return seed == other.seed && ox == other.ox && oy == other.oy && oz == other.oz && startPool == other.startPool && dataRoot == other.dataRoot;
        }
    };
    struct KeyHash {
        std::size_t operator()(const Key& k) const {
            std::size_t h = std::hash<std::string>{}(k.startPool) ^ (std::hash<std::string>{}(k.dataRoot) << 1);
            h ^= static_cast<std::size_t>(k.seed) * 0x9E3779B97F4A7C15ULL;
            h ^= (static_cast<std::size_t>(static_cast<std::uint32_t>(k.ox)) << 3) ^ (static_cast<std::size_t>(static_cast<std::uint32_t>(k.oy)) << 17) ^
                 (static_cast<std::size_t>(static_cast<std::uint32_t>(k.oz)) << 31);
            return h;
        }
    };
    static std::mutex cacheMutex;
    static std::unordered_map<Key, JigsawResult, KeyHash> cache;
    static std::deque<Key> cacheOrder;
    constexpr std::size_t kCacheSize = 12;
    const Key key{dataRoot, spec.startPool, seed, ox, oy, oz};
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        if (const auto it = cache.find(key); it != cache.end()) return it->second;
    }
    JigsawResult result = buildJigsaw(spec, dataRoot, registry, seed, ox, oy, oz);
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        cache.emplace(key, result);
        cacheOrder.push_back(key);
        while (cacheOrder.size() > kCacheSize) {
            cache.erase(cacheOrder.front());
            cacheOrder.pop_front();
        }
    }
    return result;
}

namespace {

JigsawResult buildJigsaw(const JigsawSpec& spec, const std::string& dataRoot, const BlockRegistry& registry, std::uint64_t seed, int ox, int oy, int oz) {
    JigsawResult result;
    Templates templates(dataRoot);
    std::unordered_map<std::string, Pool> pools;
    std::unordered_map<std::string, Processors> processorLists;
    std::unordered_map<const StructureTemplate*, std::vector<Connector>> connectorCache;
    const auto pool = [&](const std::string& name) -> const Pool& {
        auto it = pools.find(name);
        if (it == pools.end()) it = pools.emplace(name, loadPool(dataRoot, name)).first;
        return it->second;
    };
    const auto connectorsFor = [&](const StructureTemplate& templ) -> const std::vector<Connector>& {
        auto it = connectorCache.find(&templ);
        if (it == connectorCache.end()) it = connectorCache.emplace(&templ, connectorsOf(templ, registry)).first;
        return it->second;
    };
    const auto processorsFor = [&](const Element& element) -> Processors {
        if (!element.hasProcessors) return Processors{};
        if (!element.processorsName.empty()) {
            auto it = processorLists.find(element.processorsName);
            if (it == processorLists.end()) {
                const auto doc = readJson(fs::path(dataRoot) / "data" / "minecraft" / "worldgen" / "processor_list" / (element.processorsName + ".json"));
                it = processorLists.emplace(element.processorsName, doc ? loadProcessors(*doc, registry, dataRoot) : Processors{}).first;
            }
            return it->second;
        }
        return loadProcessors(element.processorsInline, registry, dataRoot);
    };

    Rng rng(mix(seed ^ (static_cast<std::uint64_t>(ox) << 40) ^ (static_cast<std::uint64_t>(oy) << 20) ^ static_cast<std::uint64_t>(oz) ^ 0x9A6F2D1C3B4E5ULL));

    const auto drawElement = [&](const Pool& from) -> const Element* {
        if (from.elements.empty() || from.totalWeight <= 0) return nullptr;
        int roll = rng.below(from.totalWeight);
        for (const Element& element : from.elements) {
            roll -= std::max(1, element.weight);
            if (roll < 0) return &element;
        }
        return &from.elements.back();
    };
    const auto makePiece = [&](const Element& element, int rotation, int x, int y, int z, int depth) -> std::optional<Piece> {
        const StructureTemplate* templ = templates.get(element.location);
        if (templ == nullptr || templ->empty()) return std::nullopt;
        Piece piece;
        piece.templ = templ;
        piece.rotation = rotation & 3;
        piece.x = x;
        piece.y = y;
        piece.z = z;
        piece.depth = depth;
        piece.processors = processorsFor(element);
        const std::array<int, 3> size = rotatedSize(templ->size, piece.rotation);
        piece.box = Box{x, y, z, x + size[0] - 1, y + size[1] - 1, z + size[2] - 1};
        for (Connector connector : connectorsFor(*templ)) {
            int cx = connector.x, cz = connector.z;
            rotatePosition(cx, cz, templ->size, piece.rotation);
            connector.x = cx;
            connector.z = cz;
            connector.direction = rotateDirection(connector.direction, piece.rotation);
            piece.connectors.push_back(std::move(connector));
        }
        return piece;
    };

    const Pool& startPool = pool(spec.startPool);
    if (startPool.elements.empty()) return result;
    std::vector<Piece> pieces;
    std::vector<std::size_t> frontier;
    {
        const Element* start = drawElement(startPool);
        if (start == nullptr) return result;
        auto piece = makePiece(*start, rng.below(4), 0, 0, 0, 0);
        if (!piece) return result;
        pieces.push_back(std::move(*piece));
        frontier.push_back(0);
    }
    result.started = true;

    const int maxDepth = std::clamp(spec.size, 1, 20);
    const int maxDistance = std::clamp(spec.maxDistanceFromCenter, 16, 512);
    std::vector<std::size_t> next;
    for (int depth = 0; depth < maxDepth && !frontier.empty(); ++depth) {
        next.clear();
        for (const std::size_t parentIndex : frontier) {
            for (std::size_t k = 0; k < pieces[parentIndex].connectors.size(); ++k) {
                if (pieces[parentIndex].connectors[k].used) continue;
                const Connector connector = pieces[parentIndex].connectors[k];  // (a copy: pieces grows below)
                const Piece parent = pieces[parentIndex];
                const std::string poolName = connector.pool.empty() ? spec.startPool : connector.pool;
                const Pool& from = pool(poolName);
                if (from.elements.empty()) {
                    ++result.connectorsLeft;
                    continue;
                }
                const int wantDirection = (connector.direction + 2) & 3;
                const int stepX = connector.direction == 1 ? 1 : connector.direction == 3 ? -1 : 0;
                const int stepZ = connector.direction == 2 ? 1 : connector.direction == 0 ? -1 : 0;
                const int joinX = parent.x + connector.x + stepX;
                const int joinY = parent.y + connector.y;
                const int joinZ = parent.z + connector.z + stepZ;
                bool placed = false;
                for (int attempt = 0; attempt < 16 && !placed; ++attempt) {
                    const Element* element = drawElement(from);
                    if (element == nullptr) break;
                    const StructureTemplate* templ = templates.get(element->location);
                    if (templ == nullptr || templ->empty()) continue;
                    for (int rotation = 0; rotation < 4 && !placed; ++rotation) {
                        for (const Connector& childRaw : connectorsFor(*templ)) {
                            if (!connector.target.empty() && childRaw.name != connector.target) continue;
                            if (rotateDirection(childRaw.direction, rotation) != wantDirection) continue;
                            int lx = childRaw.x, lz = childRaw.z;
                            rotatePosition(lx, lz, templ->size, rotation);
                            const int cx = joinX - lx, cy = joinY - childRaw.y, cz = joinZ - lz;
                            auto made = makePiece(*element, rotation, cx, cy, cz, depth + 1);
                            if (!made) continue;
                            Piece child = std::move(*made);
                            if (!child.box.isInside(0, 0, 0, maxDistance)) continue;
                            bool clash = false;
                            for (const Piece& other : pieces) {
                                if (child.box.intersects(other.box)) {
                                    clash = true;
                                    break;
                                }
                            }
                            if (clash) continue;
                            // The child's connector that joined is the one at the join position: it is used now too.
                            int joined = -1;
                            for (std::size_t c = 0; c < child.connectors.size(); ++c) {
                                const Connector& candidate = child.connectors[c];
                                if (child.x + candidate.x == joinX && child.y + candidate.y == joinY && child.z + candidate.z == joinZ && candidate.direction == wantDirection) {
                                    joined = static_cast<int>(c);
                                    break;
                                }
                            }
                            if (joined < 0) continue;
                            pieces[parentIndex].connectors[k].used = true;
                            child.connectors[static_cast<std::size_t>(joined)].used = true;
                            pieces.push_back(std::move(child));
                            next.push_back(pieces.size() - 1);
                            placed = true;
                            break;
                        }
                    }
                }
                if (!placed) ++result.connectorsLeft;
            }
        }
        frontier = next;
    }

    // Stamp the pieces, in the order they were made (the game places them the same way, so the last piece over a block wins):
    // every block turned with its piece, a template's jigsaw blocks replaced by their final state, the processors rolled.
    result.pieces = static_cast<int>(pieces.size());
    for (const Piece& piece : pieces) {
        for (const StructureTemplate::Block& block : piece.templ->blocks) {
            int lx = block.x, lz = block.z;
            const int ly = block.y;
            rotatePosition(lx, lz, piece.templ->size, piece.rotation);
            const int wx = ox + piece.x + lx, wy = oy + piece.y + ly, wz = oz + piece.z + lz;
            const std::string& stateText = piece.templ->palette[block.palette];
            Block state;
            if (stateText.rfind("minecraft:jigsaw", 0) == 0) {
                // A jigsaw block is never placed: the game's jigsaw_replacement processor puts the block entity's final
                // state there, and air when it has none.
                state = Block::Air;
                if (block.hasNbt) {
                    const std::string finalState = block.nbt.getString("final_state");
                    if (!finalState.empty() && finalState != "minecraft:air") state = registry.parse(finalState).value_or(Block::Air);
                }
            } else {
                state = rotateState(registry, registry.parse(stateText).value_or(Block::Air), piece.rotation);
                if (piece.processors.integrity < 1.0f && rng.unit() > piece.processors.integrity) continue;  // block_rot dropped it
                const std::string name = registry.type(state).name;
                for (const Rule& rule : piece.processors.rules) {
                    if (!rule.inputBlock.empty() && rule.inputBlock != name) continue;
                    if (rule.probability < 1.0f && rng.unit() >= rule.probability) continue;
                    state = rule.output;
                    break;
                }
            }
            if (state == Block::Air) continue;
            result.blocks.push_back(PlacedStructureBlock{wx, wy, wz, state});
        }
    }
    return result;
}

}  // namespace

std::optional<JigsawSpec> readJigsawSpec(const std::string& dataRoot, const std::string& structureName) {
    const auto doc = readJson(fs::path(dataRoot) / "data" / "minecraft" / "worldgen" / "structure" / (pathOf(structureName) + ".json"));
    if (!doc) return std::nullopt;
    if (pathOf(doc->value("type", std::string{})) != "jigsaw") return std::nullopt;
    JigsawSpec spec;
    spec.startPool = doc->value("start_pool", std::string{});
    spec.size = doc->value("size", 6);
    spec.maxDistanceFromCenter = doc->value("max_distance_from_center", 80);
    spec.expansionHack = doc->value("use_expansion_hack", false);
    spec.projectStartToHeightmap = doc->value("project_start_to_heightmap", std::string{});
    spec.startJigsawName = doc->value("start_jigsaw_name", std::string{});
    spec.ignoreWaterlogging = doc->value("liquid_settings", std::string{}) == "ignore_waterlogging";
    {
        const std::string adaptation = doc->value("terrain_adaptation", std::string("none"));
        spec.terrainAdjustment = adaptation == "bury" ? TerrainAdjustment::Bury
                                 : adaptation == "beard_thin" ? TerrainAdjustment::BeardThin
                                 : adaptation == "beard_box" ? TerrainAdjustment::BeardBox
                                 : adaptation == "encapsulate" ? TerrainAdjustment::Encapsulate
                                 : TerrainAdjustment::None;
    }
    // dimension_padding: an int for both ends, or {bottom, top}.
    if (const auto padding = doc->find("dimension_padding"); padding != doc->end()) {
        if (padding->is_number()) spec.dimensionPadding = padding->get<int>();
        else if (padding->is_object()) spec.dimensionPadding = std::max(padding->value("bottom", 0), padding->value("top", 0));
    }
    // start_height: a VerticalAnchor (constant) or a uniform one; the anchors resolved against the Overworld's extent.
    const auto resolveAnchor = [](const json& anchor) {
        if (anchor.is_object()) {
            if (anchor.contains("absolute")) return anchor.value("absolute", 0);
            if (anchor.contains("above_bottom")) return falcon::kMinY + anchor.value("above_bottom", 0);
            if (anchor.contains("below_top")) return falcon::kMinY + falcon::kWorldHeight - 1 - anchor.value("below_top", 0);
        }
        return 0;
    };
    if (const auto height = doc->find("start_height"); height != doc->end()) {
        if (height->is_object() && height->value("type", std::string("")) == "minecraft:uniform") {
            spec.startHeight.kind = JigsawSpec::StartHeight::Kind::Uniform;
            spec.startHeight.min = resolveAnchor((*height)["min_inclusive"]);
            spec.startHeight.max = resolveAnchor((*height)["max_inclusive"]);
        } else {
            spec.startHeight.kind = JigsawSpec::StartHeight::Kind::Constant;
            spec.startHeight.min = spec.startHeight.max = resolveAnchor(*height);
        }
    }
    // pool_aliases: the pools this structure renames for itself.
    for (const json& binding : doc->value("pool_aliases", json::array())) {
        const std::string type = pathOf(binding.value("type", std::string{}));
        JigsawSpec::AliasBinding alias;
        alias.alias = pathOf(binding.value("alias", std::string{}));
        if (type == "direct") {
            alias.kind = JigsawSpec::AliasBinding::Kind::Direct;
            alias.targets.push_back({pathOf(binding.value("alias", std::string{})), pathOf(binding.value("target", std::string{})), 1});
        } else if (type == "random") {
            alias.kind = JigsawSpec::AliasBinding::Kind::Random;
            for (const json& target : binding.value("targets", json::array())) {
                alias.targets.push_back({alias.alias, pathOf(target.value("data", std::string{})), target.value("weight", 1)});
            }
        } else if (type == "random_group") {
            alias.kind = JigsawSpec::AliasBinding::Kind::RandomGroup;
            for (const json& group : binding.value("groups", json::array())) {
                std::vector<JigsawSpec::AliasBinding::Pair> pairs;
                for (const json& pair : group.value("data", json::array())) {
                    pairs.push_back({pathOf(pair.value("alias", std::string{})), pathOf(pair.value("target", std::string{})), 1});
                }
                alias.groups.push_back(std::move(pairs));
                alias.groupWeights.push_back(group.value("weight", 1));
            }
        } else {
            continue;
        }
        spec.poolAliases.push_back(std::move(alias));
    }
    if (spec.startPool.empty()) return std::nullopt;
    return spec;
}

// ---- turning a template -----------------------------------------------------------------------------------------------------------
// The jigsaw port's own rotation rules, out where the other users of the game's templates can reach them (see the header).

std::array<int, 3> rotatedTemplateSize(const std::array<int, 3>& size, int rotation) { return rotatedSize(size, rotation); }

void rotateTemplatePosition(int& x, int& z, const std::array<int, 3>& size, int rotation) { rotatePosition(x, z, size, rotation); }

Block rotateBlockState(const BlockRegistry& registry, Block state, int rotation) { return rotateState(registry, state, rotation); }

}  // namespace falcon::worldgen
