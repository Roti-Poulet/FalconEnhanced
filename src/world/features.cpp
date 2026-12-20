#include "falcon/world/features.hpp"

#include "features_internal.hpp"

#include "falcon/util/log.hpp"
#include "falcon/world/block_support.hpp"
#include "falcon/world/block_tags.hpp"
#include "falcon/worldgen/legacy_noise.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <unordered_set>

namespace falcon {
namespace features {

constexpr int kSeaLevel = 63;

// The probes features.hpp documents, read once when the program starts (a function-local static's guard is an atomic
// load on every use, and set() and the placement modifiers run thousands of times a pass). Nothing sets these at run
// time: they are in the environment before the process starts.
struct FeatureProbes {
    struct BlockTrace {
        bool active = false;
        int x = 0, y = 0, z = 0;
    } blockTrace;
    bool trace = std::getenv("FALCON_FEATURE_TRACE") != nullptr;
    bool traceAll = std::getenv("FALCON_FEATURE_TRACE_ALL") != nullptr;
    bool countTrace = std::getenv("FALCON_FEATURE_COUNT_TRACE") != nullptr;
    bool biomeTrace = std::getenv("FALCON_FEATURE_BIOME_TRACE") != nullptr;

    FeatureProbes() {
        if (const char* at = std::getenv("FALCON_BLOCK_TRACE")) {
            blockTrace.active = std::sscanf(at, "%d,%d,%d", &blockTrace.x, &blockTrace.y, &blockTrace.z) == 3;
        }
    }
};

namespace {

const FeatureProbes g_probes;

}  // namespace

// (runFeaturePass and decorateOnce are in the namespace of Features, not of features: they ask through here)
const FeatureProbes& featureProbes() { return g_probes; }

int floorDiv(int a, int b) { return a >= 0 ? a / b : -(((-a) + b - 1) / b); }

// Mth.randomBetweenInclusive
int betweenInclusive(DecorationRandom& r, int min, int max) { return r.nextInt(max - min + 1) + min; }

std::optional<nlohmann::json> readJson(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    nlohmann::json doc = nlohmann::json::parse(in, nullptr, false, true);
    if (doc.is_discarded() || !doc.is_object()) return std::nullopt;
    return doc;
}

bool endsWith(std::string_view s, std::string_view suffix) { return s.size() >= suffix.size() && s.substr(s.size() - suffix.size()) == suffix; }

std::string withoutNamespace(std::string_view id) {
    std::string out(id);
    if (out.rfind("minecraft:", 0) == 0) out.erase(0, 10);
    return out;
}

// "minecraft:oak" out of "oak" or "minecraft:oak".
std::string withNamespace(std::string_view id) {
    std::string out(id);
    if (out.empty()) return out;
    if (out.rfind("minecraft:", 0) == 0) return out;
    return "minecraft:" + out;
}

// An anchor of a height provider ("absolute", "above_bottom", "below_top", "relative_to_sea_level") to a block y. The
// anchors count from the dimension's own bottom, height and sea level (NoiseSettings.minY / height / sea_level), not
// from this world's -64..319: the Nether's "below_top" is 128 - n and its "relative_to_sea_level" is 32 + n.
bool anchorY(const nlohmann::json& anchor, int& out, const HeightBounds& bounds) {
    if (anchor.is_number()) {
        out = anchor.get<int>();
        return true;
    }
    if (!anchor.is_object()) return false;
    int value = 0;
    if (anchor.contains("absolute")) {
        value = anchor["absolute"].get<int>();
        out = value;
        return true;
    }
    if (anchor.contains("above_bottom")) {
        value = anchor["above_bottom"].get<int>();
        out = bounds.minY + value;
        return true;
    }
    if (anchor.contains("below_top")) {
        value = anchor["below_top"].get<int>();
        // VerticalAnchor.BelowTop.resolveY: getMinGenY() + getGenDepth() - 1 - offset. The -1 is the game's: "below_top
        // 0" is the world's last layer (319), not the first one above it. Without it every height_range that ends
        // "below_top" (all of the ores but granite) drew nextInt(385) where the game draws nextInt(384): the draws stay
        // in step -- one call either way -- but the vein's y comes out another number, so the vein lands elsewhere.
        out = bounds.minY + bounds.height - 1 - value;
        return true;
    }
    if (anchor.contains("relative_to_sea_level")) {  // (VerticalAnchor.aboveSeaLevel: the basalt columns of the deltas)
        value = anchor["relative_to_sea_level"].get<int>();
        out = bounds.seaLevel + value;
        return true;
    }
    return false;
}

int intOf(const nlohmann::json& j, const char* key, int fallback) {
    const auto it = j.find(key);
    if (it == j.end() || !it->is_number()) return fallback;
    return it->get<int>();
}
float floatOf(const nlohmann::json& j, const char* key, float fallback) {
    const auto it = j.find(key);
    if (it == j.end() || !it->is_number()) return fallback;
    return it->get<float>();
}
double doubleOf(const nlohmann::json& j, const char* key, double fallback) {
    const auto it = j.find(key);
    if (it == j.end() || !it->is_number()) return fallback;
    return it->get<double>();
}

IntProvider parseIntProvider(const nlohmann::json& j) {
    IntProvider out;
    if (j.is_number()) {
        out.kind = IntProvider::Kind::Constant;
        out.min = out.max = j.get<int>();
        return out;
    }
    if (!j.is_object()) return out;
    const std::string type = j.value("type", std::string());
    if (type.empty()) {  // (an int provider written as {"min_inclusive":..} means uniform)
        out.kind = IntProvider::Kind::Uniform;
        out.min = intOf(j, "min_inclusive", 0);
        out.max = intOf(j, "max_inclusive", out.min);
        return out;
    }
    if (type == "minecraft:constant") {
        out.kind = IntProvider::Kind::Constant;
        out.min = out.max = intOf(j, "value", 0);
    } else if (type == "minecraft:uniform") {
        out.kind = IntProvider::Kind::Uniform;
        out.min = intOf(j, "min_inclusive", 0);
        out.max = intOf(j, "max_inclusive", out.min);
    } else if (type == "minecraft:biased_to_bottom") {
        out.kind = IntProvider::Kind::BiasedToBottom;
        out.min = intOf(j, "min_inclusive", 0);
        out.max = intOf(j, "max_inclusive", out.min);
    } else if (type == "minecraft:trapezoid") {
        out.kind = IntProvider::Kind::Trapezoid;
        // (TrapezoidInt is the one provider whose bounds are "min" and "max"; every other one says "min_inclusive" and
        // "max_inclusive". Both spellings are read so the data of either shape lands right.)
        out.min = j.contains("min") ? intOf(j, "min", 0) : intOf(j, "min_inclusive", 0);
        out.max = j.contains("max") ? intOf(j, "max", out.min) : intOf(j, "max_inclusive", out.min);
        out.plateau = intOf(j, "plateau", 0);
    } else if (type == "minecraft:clamped") {
        out.kind = IntProvider::Kind::Clamped;
        out.min = intOf(j, "min_inclusive", 0);
        out.max = intOf(j, "max_inclusive", out.min);
        const auto source = j.find("source");
        // The provider it clamps keeps its own distribution: large_dripstone's column_radius is a uniform 3..19 clamped
        // to 3..16, and clamping each draw is not the same as clamping the range.
        out.source = source == j.end() ? nullptr : std::make_shared<const IntProvider>(parseIntProvider(*source));
    } else if (type == "minecraft:clamped_normal") {
        out.kind = IntProvider::Kind::ClampedNormal;
        out.min = intOf(j, "min_inclusive", 0);
        out.max = intOf(j, "max_inclusive", out.min);
        out.normalMean = floatOf(j, "mean", 0.0f);
        out.normalDeviation = floatOf(j, "deviation", 1.0f);
    } else if (type == "minecraft:weighted_list") {
        out.kind = IntProvider::Kind::Weighted;
        const auto distribution = j.find("distribution");
        if (distribution != j.end() && distribution->is_array()) {
            for (const auto& entry : *distribution) {
                if (!entry.is_object()) continue;
                const auto data = entry.find("data");
                if (data == entry.end()) continue;
                // (WeightedListInt: the data is a provider; a bare number in the JSON is a constant one)
                out.weighted.emplace_back(std::make_shared<const IntProvider>(parseIntProvider(*data)), std::max(1, entry.value("weight", 1)));
            }
        }
    }
    return out;
}

HeightProvider parseHeightProvider(const nlohmann::json& j, const HeightBounds& bounds) {
    HeightProvider out;
    if (j.is_number()) {
        out.kind = HeightProvider::Kind::Constant;
        out.min = out.max = j.get<int>();
        return out;
    }
    if (!j.is_object()) return out;
    const std::string type = j.value("type", std::string("minecraft:uniform"));
    auto readRange = [&out, &j, &bounds]() {
        const auto lo = j.find("min_inclusive"), hi = j.find("max_inclusive");
        if (lo != j.end() && hi != j.end()) {
            int a = 0, b = 0;
            if (anchorY(*lo, a, bounds) && anchorY(*hi, b, bounds)) {
                out.min = a;
                out.max = b;
            }
        } else if (lo != j.end()) {
            int a = 0;
            if (anchorY(*lo, a, bounds)) out.min = out.max = a;
        }
    };
    if (type == "minecraft:constant") {
        out.kind = HeightProvider::Kind::Constant;
        out.min = out.max = intOf(j, "value", 0);
        const auto value = j.find("value");
        if (value != j.end()) {
            int a = 0;
            if (anchorY(*value, a, bounds)) out.min = out.max = a;
        }
    } else if (type == "minecraft:uniform") {
        out.kind = HeightProvider::Kind::Uniform;
        readRange();
    } else if (type == "minecraft:trapezoid") {
        out.kind = HeightProvider::Kind::Trapezoid;
        readRange();
    } else if (type == "minecraft:very_biased_to_bottom") {
        out.kind = HeightProvider::Kind::VeryBiasedToBottom;
        readRange();
    }
    return out;
}

// A block state out of a JSON entry: "minecraft:oak_log", {"id": ..., "properties": {...}}, or a state provider
// (weighted / randomized). Air for what this does not read.
Block stateFromJson(const nlohmann::json& entry, const BlockRegistry& registry, DecorationRandom& random);

namespace {

std::atomic<std::uint64_t> g_dataEpoch{1};

// The plain (no provider type: nothing to draw, nothing to test) states of the loaded table, resolved once a node.
//
// (A thread's memo is reached through a pointer that is constant-initialised, not held by value: MinGW's emulated TLS
// runs a thread_local object's dynamic initialisation behind a guard variable that is NOT per thread, so a second thread
// would find its copy uninitialised -- a std::string or a std::vector full of garbage -- and the first assignment into
// it corrupted the heap.)
thread_local NodeMemo<Block, 1024>* g_states = nullptr;

// Whether this node is a state provider whose answer is one fixed block: a string (a block name) or a state object with
// no provider type. Only those may be resolved once -- a weighted or randomized provider draws from the decoration random
// for every placement, and a rule_based one tests the world for every placement, so both have to run every time.
bool plainStateNode(const nlohmann::json& entry) {
    if (entry.is_string()) return true;
    if (!entry.is_object()) return false;
    const auto type = entry.find("type");
    return type == entry.end() || !type->is_string() || type->get_ref<const std::string&>().empty();
}

}  // namespace

std::uint64_t dataEpoch() { return g_dataEpoch.load(std::memory_order_relaxed); }
void bumpDataEpoch() { g_dataEpoch.fetch_add(1, std::memory_order_relaxed); }

bool plainState(const nlohmann::json& entry, const BlockRegistry& registry, Block& out) {
    if (!plainStateNode(entry)) return false;
    static DecorationRandom unusedRandom(0);  // (a plain state's answer does not depend on the random, and draws nothing)
    out = stateFromJson(entry, registry, unusedRandom);
    return true;
}

Block stateFromJson(const nlohmann::json& entry, const BlockRegistry& registry, DecorationRandom& random) {
    // (see NodeMemo: the answer for a plain state is the same every time, and resolving it is a name parse)
    if (g_states == nullptr) g_states = new NodeMemo<Block, 1024>();  // (one per thread, for as long as the process runs)
    if (const Block* known = g_states->find(&entry)) return *known;
    const Block answer = [&] {
        if (entry.is_string()) return registry.parse(entry.get<std::string>()).value_or(Block::Air);
        if (!entry.is_object()) return Block::Air;
        const std::string type = entry.value("type", std::string());
        if (type == "minecraft:weighted_state_provider" || type == "minecraft:weighted") {
            const auto entries = entry.find("entries");
            int total = 0;
            if (entries != entry.end() && entries->is_array()) {
                for (const auto& e : *entries) total += std::max(1, e.value("weight", 1));
            }
            if (total <= 0) return Block::Air;
            int pick = random.nextInt(total);
            for (const auto& e : *entries) {
                pick -= std::max(1, e.value("weight", 1));
                if (pick < 0) {
                    const auto data = e.find("data");
                    return data == e.end() ? Block::Air : stateFromJson(*data, registry, random);
                }
            }
            return Block::Air;
        }
        if (type == "minecraft:randomized_block_state_provider") {  // (not read: the data uses the weighted one)
            const auto source = entry.find("source");
            return source == entry.end() ? Block::Air : stateFromJson(*source, registry, random);
        }
        if (type == "minecraft:randomized_int") {
            // RandomizedIntStateProvider.getState: the source's state with one integer property set to a drawn value (the
            // weeping vines' `age` on the tip of a hanging column). The property is looked up by name on that state.
            const auto source = entry.find("source");
            Block state = source == entry.end() ? Block::Air : stateFromJson(*source, registry, random);
            if (state == Block::Air) return Block::Air;
            std::string property = entry.value("property", std::string());
            if (property.empty()) return state;
            if (registry.get(state, property).empty()) return state;  // (the game returns the state unchanged when it has none)
            const auto values = entry.find("values");
            const int value = values == entry.end() ? 0 : parseIntProvider(*values).sample(random);
            return registry.with(state, property, std::to_string(value));
        }
        if (type == "minecraft:rule_based") {
            // A RuleBasedStateProvider needs the world its rules test: stateOptional (below) reads it. Reaching this with a
            // plain stateOf means a caller that cannot ask, so the fallback is all it gets.
            const auto fallback = entry.find("fallback");
            return fallback == entry.end() ? Block::Air : stateFromJson(*fallback, registry, random);
        }
        // A plain state: {"id": ..., "properties": {...}} (26.x) or {"Name": ..., "Properties": {...}}.
        std::string name = entry.value("id", std::string());
        if (name.empty()) name = entry.value("Name", std::string());
        if (name.empty()) name = entry.value("state", std::string());
        if (name.empty()) {
            // (to_place sometimes holds the state object itself under "state")
            const auto state = entry.find("state");
            if (state != entry.end() && state->is_object()) return stateFromJson(*state, registry, random);
            return Block::Air;
        }
        std::string text = name;
        const nlohmann::json* props = nullptr;
        const auto p = entry.find("properties");
        if (p != entry.end() && p->is_object()) props = &*p;
        const auto capP = entry.find("Properties");
        if (capP != entry.end() && capP->is_object()) props = &*capP;
        if (props != nullptr && !props->empty()) {
            text += '[';
            bool first = true;
            for (auto it = props->begin(); it != props->end(); ++it) {
                if (!first) text += ',';
                first = false;
                text += it.key() + "=" + (it.value().is_string() ? it.value().get<std::string>() : it.value().dump());
            }
            text += ']';
        }
        return registry.parse(text).value_or(Block::Air);
    }();
    if (plainStateNode(entry)) g_states->add(&entry) = answer;
    return answer;
}

// ---------------------------------------------------------------------------------------------------------------
// Predicates

BlockPredicate parsePredicate(const nlohmann::json& j, const HeightBounds& bounds) {
    BlockPredicate out;
    if (!j.is_object()) return out;
    // A block predicate (a placement's predicate) names its type "type"; the rule test of an ore feature's target names
    // it "predicate_type". 26.3 writes both.
    std::string type = j.value("type", std::string());
    if (type.empty()) type = j.value("predicate_type", std::string());
    auto readOffset = [&out, &j]() {
        const auto offset = j.find("offset");
        if (offset == j.end() || !offset->is_array() || offset->size() != 3) return;
        out.dx = (*offset)[0].get<int>();
        out.dy = (*offset)[1].get<int>();
        out.dz = (*offset)[2].get<int>();
    };
    readOffset();
    if (type == "minecraft:would_survive") {
        out.kind = BlockPredicate::Kind::WouldSurvive;
        // (the state is read when the predicate is built, see Features::load: the registry is not here)
        out.tag = j.value("state", std::string());
    } else if (type == "minecraft:matching_block_tag" || type == "minecraft:tag_match") {
        // (matching_block_tag is a block predicate; tag_match is the same test written as a rule test, which is what an
        // ore feature's target is made of)
        out.kind = BlockPredicate::Kind::MatchingBlockTag;
        out.tag = j.value("tag", std::string());
    } else if (type == "minecraft:matching_blocks") {
        out.kind = BlockPredicate::Kind::MatchingBlocks;
        // `blocks` is one block, a `#tag`, or a LIST of blocks (the disks' targets are lists: dirt and grass_block,
        // and every one of those features used to place nothing because an empty list matches no block at all).
        const auto blocks = j.find("blocks");
        if (blocks != j.end()) {
            const auto addName = [&out](const nlohmann::json& entry) {
                if (entry.is_string()) out.names.push_back(entry.get<std::string>());
            };
            if (blocks->is_array()) {
                for (const auto& entry : *blocks) addName(entry);
            } else {
                addName(*blocks);  // (replaced by the loader: one name)
            }
            if (out.names.size() == 1) {
                out.tag = out.names.front();
                out.names.clear();
            } else {
                out.blocks.assign(out.names.size(), Block::Air);  // (a placeholder, so the list is not empty)
            }
        }
    } else if (type == "minecraft:block_match" || type == "minecraft:blockstate_match") {
        // A rule test's block match. blockstate_match also names properties; they are not read (the block is), which is
        // the same answer for every target this data writes.
        out.kind = BlockPredicate::Kind::MatchingBlocks;
        out.tag = j.value("block", std::string());
    } else if (type == "minecraft:always_true" || type == "minecraft:true") {
        out.kind = BlockPredicate::Kind::AlwaysTrue;
    } else if (type == "minecraft:matching_fluids" || type == "minecraft:fluid_match") {
        out.kind = BlockPredicate::Kind::MatchingFluids;
        const auto fluids = j.find(type == "minecraft:fluid_match" ? "fluid" : "fluids");
        if (fluids != j.end()) {
            // A holder set can be one id or a list. A source and its flowing variant are distinct ids.
            for (const auto& entry : *fluids) {
                if (!entry.is_string()) continue;
                const auto id = withoutNamespace(entry.get_ref<const std::string&>());
                if (id == "water") out.fluids |= BlockPredicate::Water;
                else if (id == "flowing_water") out.fluids |= BlockPredicate::FlowingWater;
                else if (id == "lava") out.fluids |= BlockPredicate::Lava;
                else if (id == "flowing_lava") out.fluids |= BlockPredicate::FlowingLava;
                else if (id == "empty") out.fluids |= BlockPredicate::Empty;
            }
        }
    } else if (type == "minecraft:all_of" || type == "minecraft:any_of") {
        out.kind = type == "minecraft:all_of" ? BlockPredicate::Kind::AllOf : BlockPredicate::Kind::AnyOf;
        // (a block predicate names its children "predicates"; a rule test names them "rules")
        const nlohmann::json* list = nullptr;
        if (const auto predicates = j.find("predicates"); predicates != j.end()) list = &*predicates;
        else if (const auto rules = j.find("rules"); rules != j.end()) list = &*rules;
        if (list != nullptr && list->is_array()) {
            for (const auto& p : *list) out.children.push_back(parsePredicate(p, bounds));
        }
    } else if (type == "minecraft:not") {
        out.kind = BlockPredicate::Kind::Not;
        // ("predicate" for a block predicate, "rule" for a rule test)
        const auto inner = j.contains("predicate") ? j.find("predicate") : j.find("rule");
        if (inner != j.end()) out.children.push_back(parsePredicate(*inner, bounds));
    } else if (type == "minecraft:solid") {
        out.kind = BlockPredicate::Kind::Solid;
    } else if (type == "minecraft:replaceable") {
        out.kind = BlockPredicate::Kind::Replaceable;
    } else if (type == "minecraft:has_sturdy_face") {
        out.kind = BlockPredicate::Kind::HasSturdyFace;
        const std::string dir = j.value("direction", std::string("up"));
        out.direction = dir == "down" ? 1 : 0;
    } else if (type == "minecraft:height_match") {
        // The height a vein may replace rock at (0..2031 for stone, -2032..8 for deepslate): the rule test of an ore.
        out.kind = BlockPredicate::Kind::HeightMatch;
        if (j.contains("min_inclusive") && j["min_inclusive"].is_number()) out.heightMin = j["min_inclusive"].get<int>();
        if (j.contains("max_inclusive") && j["max_inclusive"].is_number()) out.heightMax = j["max_inclusive"].get<int>();
    } else if (type == "minecraft:height_range") {
        // HeightRangePredicate.test: the position's y is between the two anchors' resolved heights, inclusive. The
        // basalt columns of the deltas use it inside their can_replace ("lava under the sea").
        out.kind = BlockPredicate::Kind::HeightMatch;
        int lo = 0, hi = 0;
        if (const auto min = j.find("min_inclusive"); min != j.end() && anchorY(*min, lo, bounds)) out.heightMin = lo;
        if (const auto max = j.find("max_inclusive"); max != j.end() && anchorY(*max, hi, bounds)) out.heightMax = hi;
    } else if (type == "minecraft:inside_world_bounds") {
        out.kind = BlockPredicate::Kind::InsideWorldBounds;
    } else {
        out.kind = BlockPredicate::Kind::Unsupported;
    }
    return out;
}

bool testPredicate(const BlockPredicate& predicate, Context& context, int x, int y, int z);

namespace {

// Whether one block is in one tag, kept for the thread: an ore vein asks the same two tags about every one of its
// candidate blocks (a tag lookup is a string-keyed map walk, and an ore asks a few thousand a placement). The tag itself
// is compared, not its address: a predicate parsed for a single placement (stateOptional's rules, a selector's inline
// modifier) dies with it, and the next one's tag may be built at the very same address.
class TagMemo {
public:
    [[nodiscard]] bool contains(const BlockTags& tags, const std::string& tag, std::uint16_t block) {
        Slot& slot = slots_[(reinterpret_cast<std::uintptr_t>(tag.data()) >> 3) & (kSlots - 1)];
        if (slot.block == block && slot.tag == tag) return slot.member != 0;
        const bool member = tags.contains(tag, block);
        slot.tag = tag;
        slot.block = block;
        slot.member = member ? 1 : 0;
        return member;
    }

private:
    struct Slot {
        std::string tag;
        std::uint16_t block = 0xFFFF;
        std::uint8_t member = 0;
    };
    static constexpr std::size_t kSlots = 512;
    std::array<Slot, kSlots> slots_{};
};

thread_local TagMemo* g_tagMemo = nullptr;  // (through a pointer: see the note on g_states for why)

}  // namespace

bool testPredicate(const BlockPredicate& p, Context& context, int x, int y, int z) {
    const int px = x + p.dx, py = y + p.dy, pz = z + p.dz;
    // Only the kinds that look at the block read it: an ore's target is an all_of of a tag test and a height test, and
    // every one of the thousands of cells a vein looks at tests both -- reading the block for the height test as well is
    // a world lookup and a state-table walk for a test that cannot use them.
    const auto blockAt = [&] { return context.world.get(px, py, pz); };
    const auto infoAt = [&](Block block) -> const StateInfo& { return context.registry.state(block); };
    switch (p.kind) {
        case BlockPredicate::Kind::WouldSurvive: {
            if (p.state == Block::Air) return false;
            auto reader = [&context](int rx, int ry, int rz) { return context.world.get(rx, ry, rz); };
            return context.support.canSurvive(p.state, px, py, pz, reader);
        }
        case BlockPredicate::Kind::MatchingBlockTag:
            if (g_tagMemo == nullptr) g_tagMemo = new TagMemo();
            return g_tagMemo->contains(context.tags, p.tag, infoAt(blockAt()).block);
        case BlockPredicate::Kind::MatchingBlocks: {
            const Block block = blockAt();
            for (const Block wanted : p.blocks) {
                if (context.registry.type(wanted).name == context.registry.type(block).name) return true;
            }
            return false;
        }
        case BlockPredicate::Kind::MatchingFluids: {
            const StateInfo& info = infoAt(blockAt());
            auto fluid = BlockPredicate::Empty;
            if (info.has(kStateWater)) fluid = info.fluidLevel == 0 ? BlockPredicate::Water : BlockPredicate::FlowingWater;
            else if (info.has(kStateLava)) fluid = info.fluidLevel == 0 ? BlockPredicate::Lava : BlockPredicate::FlowingLava;
            return (p.fluids & fluid) != 0;
        }
        case BlockPredicate::Kind::AllOf: {
            for (const auto& child : p.children) {
                if (!testPredicate(child, context, x, y, z)) return false;
            }
            return true;
        }
        case BlockPredicate::Kind::AnyOf: {
            for (const auto& child : p.children) {
                if (testPredicate(child, context, x, y, z)) return true;
            }
            return false;
        }
        case BlockPredicate::Kind::Not:
            return p.children.empty() ? false : !testPredicate(p.children[0], context, x, y, z);
        case BlockPredicate::Kind::Solid:
            return infoAt(blockAt()).has(kStateFullCollision);
        case BlockPredicate::Kind::Replaceable: {
            const StateInfo& info = infoAt(blockAt());
            return info.has(kStateAir) || info.has(kStateReplaceable) || info.has(kStateLiquid);
        }
        case BlockPredicate::Kind::AlwaysTrue:
            return true;
        case BlockPredicate::Kind::HeightMatch:
            return py >= p.heightMin && py <= p.heightMax;
        case BlockPredicate::Kind::InsideWorldBounds:
            return py >= context.bounds.minY && py < context.bounds.minY + context.bounds.height;
        case BlockPredicate::Kind::HasSturdyFace:
            return infoAt(blockAt()).has(kStateFullCollision);  // (the face below the block, which is full for a full block)
        default:
            return false;
    }
}

Modifier parseModifier(const nlohmann::json& j, const HeightBounds& bounds) {
    Modifier out;
    if (!j.is_object()) return out;
    const std::string type = j.value("type", std::string());
    if (type == "minecraft:count") {
        out.kind = Modifier::Kind::Count;
        const auto count = j.find("count");
        if (count != j.end()) out.count = parseIntProvider(*count);
    } else if (type == "minecraft:rarity_filter") {
        out.kind = Modifier::Kind::RarityFilter;
        out.chance = std::max(1, intOf(j, "chance", 1));
    } else if (type == "minecraft:in_square") {
        out.kind = Modifier::Kind::InSquare;
    } else if (type == "minecraft:heightmap") {
        out.kind = Modifier::Kind::Heightmap;
        const std::string name = j.value("heightmap", std::string("WORLD_SURFACE_WG"));
        out.heightmap = name == "OCEAN_FLOOR" || name == "OCEAN_FLOOR_WG" ? FeatureWorld::OceanFloor
                       : name == "MOTION_BLOCKING" ? FeatureWorld::MotionBlocking
                       : name == "MOTION_BLOCKING_NO_LEAVES" ? FeatureWorld::MotionBlockingNoLeaves
                                                             : FeatureWorld::WorldSurface;
    } else if (type == "minecraft:height_range") {
        out.kind = Modifier::Kind::HeightRange;
        const auto height = j.find("height");
        if (height != j.end()) out.height = parseHeightProvider(*height, bounds);
    } else if (type == "minecraft:offset") {
        out.kind = Modifier::Kind::Offset;
        if (j.contains("x")) out.offX = parseIntProvider(j["x"]);
        if (j.contains("y")) out.offY = parseIntProvider(j["y"]);
        if (j.contains("z")) out.offZ = parseIntProvider(j["z"]);
    } else if (type == "minecraft:block_predicate_filter") {
        out.kind = Modifier::Kind::BlockPredicate;
        const auto predicate = j.find("predicate");
        if (predicate != j.end()) out.predicate = parsePredicate(*predicate, bounds);
    } else if (type == "minecraft:biome") {
        out.kind = Modifier::Kind::Biome;
    } else if (type == "minecraft:surface_water_depth_filter") {
        out.kind = Modifier::Kind::SurfaceWaterDepth;
        out.maxWaterDepth = intOf(j, "max_water_depth", 0);
    } else if (type == "minecraft:surface_relative_threshold_filter") {
        out.kind = Modifier::Kind::SurfaceRelative;
        const std::string name = j.value("heightmap", std::string("OCEAN_FLOOR_WG"));
        out.heightmap = name == "WORLD_SURFACE" || name == "WORLD_SURFACE_WG" ? FeatureWorld::WorldSurface
                       : name == "MOTION_BLOCKING" ? FeatureWorld::MotionBlocking
                       : name == "MOTION_BLOCKING_NO_LEAVES" ? FeatureWorld::MotionBlockingNoLeaves
                                                             : FeatureWorld::OceanFloor;
        // (26.3 names them max_inclusive/min_inclusive; the optional one that is absent is unbounded, as the game's
        // OptionalInt is. Reading "max"/"min" left the filter open -- every position passed, and underwater_magma, whose
        // only filter is this one, ran where the game's seafloor was too shallow.)
        const auto minIt = j.find("min_inclusive");
        const auto maxIt = j.find("max_inclusive");
        out.relMin = minIt != j.end() && minIt->is_number() ? minIt->get<int>() : (j.contains("min") ? intOf(j, "min", 0) : -1000000);
        out.relMax = maxIt != j.end() && maxIt->is_number() ? maxIt->get<int>() : (j.contains("max") ? intOf(j, "max", 0) : 1000000);
    } else if (type == "minecraft:noise_threshold_count") {
        out.kind = Modifier::Kind::NoiseThresholdCount;
        out.noiseLevel = doubleOf(j, "noise_level", 0.0);
        out.belowNoise = intOf(j, "below_noise", 0);
        out.aboveNoise = intOf(j, "above_noise", 0);
    } else if (type == "minecraft:noise_based_count") {
        out.kind = Modifier::Kind::NoiseBasedCount;
        out.noiseToCountRatio = intOf(j, "noise_to_count_ratio", 0);
        out.noiseFactor = doubleOf(j, "noise_factor", 1.0);
        out.noiseOffset = doubleOf(j, "noise_offset", 0.0);
    } else if (type == "minecraft:count_on_every_layer") {
        out.kind = Modifier::Kind::CountOnEveryLayer;
        const auto count = j.find("count");
        if (count != j.end()) out.count = parseIntProvider(*count);
    } else if (type == "minecraft:environment_scan") {
        // EnvironmentScanPlacement: from the position, look along one vertical direction through air for a place that
        // matches the target condition (a cave's ceiling for a cave vine, the floor under a lava lake).
        out.kind = Modifier::Kind::EnvironmentScan;
        out.direction = j.value("direction_of_search", std::string("down")) == "up" ? 0 : 1;
        out.maxSteps = std::max(1, intOf(j, "max_steps", 1));
        const auto target = j.find("target_condition");
        if (target != j.end()) out.predicate = parsePredicate(*target, bounds);
        const auto allowed = j.find("allowed_search_condition");
        if (allowed != j.end()) out.allowed = parsePredicate(*allowed, bounds);
    } else if (type == "minecraft:random_chance") {
        out.kind = Modifier::Kind::RandomChance;
        out.chanceFraction = floatOf(j, "chance", 0.0f);
    } else if (type == "minecraft:randomly_selected") {
        out.kind = Modifier::Kind::RandomlySelected;
        const auto list = j.find("placements");
        if (list != j.end() && list->is_array()) {
            for (const auto& m : *list) out.selected.push_back(parseModifier(m, bounds));
        }
    } else if (type == "minecraft:fixed_placement") {
        out.kind = Modifier::Kind::FixedPlacement;
        // FixedPlacement: absolute positions the feature is placed at (the data puts this modifier first; the modifiers
        // after it run from each of them, which is how the_end's end_platform lands at 100,49,0).
        const auto positions = j.find("positions");
        if (positions != j.end() && positions->is_array()) {
            for (const auto& entry : *positions) {
                if (entry.is_array() && entry.size() == 3) out.positions.push_back({entry[0].get<int>(), entry[1].get<int>(), entry[2].get<int>()});
            }
        }
    } else {
        out.kind = Modifier::Kind::Unsupported;
    }
    return out;
}

// ---------------------------------------------------------------------------------------------------------------
// The random

// (WorldgenRandom extends LegacyRandomSource, so the decoration's draws are the legacy ones: nextInt() is next(32),
// nextInt(bound) is java.util.Random's, nextDouble is two draws -- and next(bits) is the *wrapped* source's, which for
// the decoration is a XoroshiroRandomSource: its nextBits, the top `bits` of one 64-bit draw.)
std::int32_t DecorationRandom::next(int bits) { return static_cast<std::int32_t>(static_cast<std::uint64_t>(source_.nextLong()) >> (64 - bits)); }

std::int32_t DecorationRandom::nextInt() { return next(32); }

std::int32_t DecorationRandom::nextInt(std::int32_t bound) {
    if (bound <= 0) return 0;
    if ((bound & -bound) == bound) return static_cast<std::int32_t>((static_cast<std::int64_t>(bound) * static_cast<std::int64_t>(next(31))) >> 31);
    std::int32_t bits;
    std::int32_t value;
    do {
        bits = next(31);
        value = bits % bound;
    } while (static_cast<std::int32_t>(static_cast<std::uint32_t>(bits) - static_cast<std::uint32_t>(value) + static_cast<std::uint32_t>(bound - 1)) < 0);
    return value;
}

bool DecorationRandom::nextBoolean() { return next(1) != 0; }

float DecorationRandom::nextFloat() { return static_cast<float>(next(24)) * 5.9604645E-8f; }

double DecorationRandom::nextDouble() {
    const std::int64_t a = next(26);
    const std::int64_t b = next(27);
    return static_cast<double>((static_cast<std::uint64_t>(a) << 27) + static_cast<std::uint64_t>(b)) * 1.1102230246251565E-16;
}

// MarsagliaPolarGaussian.nextGaussian: a spare number is kept, and the polar loop redraws while the point is outside
// the unit circle (or exactly the origin).
double DecorationRandom::nextGaussian() {
    if (haveNextGaussian_) {
        haveNextGaussian_ = false;
        return nextNextGaussian_;
    }
    double x;
    double y;
    double r;
    do {
        x = 2.0 * nextDouble() - 1.0;
        y = 2.0 * nextDouble() - 1.0;
        r = x * x + y * y;
    } while (r >= 1.0 || r == 0.0);
    const double f = std::sqrt(-2.0 * std::log(r) / r);
    nextNextGaussian_ = y * f;
    haveNextGaussian_ = true;
    return x * f;
}

std::int64_t DecorationRandom::setDecorationSeed(std::int64_t levelSeed, int minBlockX, int minBlockZ) {
    setSeed(levelSeed);
    const std::int64_t i = nextLong() | 1L;
    const std::int64_t j = nextLong() | 1L;
    const std::int64_t k = (static_cast<std::int64_t>(minBlockX) * i + static_cast<std::int64_t>(minBlockZ) * j) ^ levelSeed;
    setSeed(k);
    return k;
}

void DecorationRandom::setFeatureSeed(std::int64_t decorationSeed, int index, int step) {
    setSeed(decorationSeed + static_cast<std::int64_t>(index) + static_cast<std::int64_t>(10000 * step));
}

// ---------------------------------------------------------------------------------------------------------------
// The providers

int IntProvider::sample(DecorationRandom& random) const {
    switch (kind) {
        case Kind::Constant: return min;
        case Kind::Uniform: return betweenInclusive(random, min, max);
        case Kind::BiasedToBottom: return min + random.nextInt(random.nextInt(max - min + 1) + 1);
        case Kind::Trapezoid:
            if (plateau == 0 && max == -min) return random.nextInt(max + 1) - random.nextInt(max + 1);
            {
                const int span = max - min;
                if (plateau == span) return betweenInclusive(random, min, max);
                const int low = (span - plateau) / 2;
                const int high = span - low;
                return min + betweenInclusive(random, 0, high) + betweenInclusive(random, 0, low);
            }
        case Kind::Clamped: {
            if (!source) return min;
            return std::clamp(source->sample(random), min, max);
        }
        case Kind::ClampedNormal: {
            // ClampedNormalInt.sample: Mth.clamp(Mth.normal(random, mean, deviation), min, max), then cast to int.
            const float n = normalMean + static_cast<float>(random.nextGaussian()) * normalDeviation;
            return static_cast<int>(std::clamp(n, static_cast<float>(min), static_cast<float>(max)));
        }
        case Kind::Weighted: {
            if (weighted.empty()) return 0;
            int total = 0;
            for (const auto& entry : weighted) total += entry.second;
            int pick = random.nextInt(total);
            for (const auto& entry : weighted) {
                pick -= entry.second;
                if (pick < 0) return entry.first->sample(random);
            }
            return weighted.back().first->sample(random);
        }
    }
    return 0;
}

double IntProvider::mean() const {
    switch (kind) {
        case Kind::Constant: return static_cast<double>(min);
        case Kind::Uniform: return 0.5 * static_cast<double>(min + max);
        case Kind::BiasedToBottom: {
            // E[min + nextInt(nextInt(n) + 1)] with n = max - min + 1: the second draw is uniform on 0..k, so E = (n+1)/4.
            const double n = static_cast<double>(max - min + 1);
            return static_cast<double>(min) + (n - 1.0) * 0.25 + 0.25;
        }
        case Kind::Trapezoid: return 0.5 * static_cast<double>(min + max);
        case Kind::Clamped: {
            if (!source) return static_cast<double>(min);
            return std::clamp(source->mean(), static_cast<double>(min), static_cast<double>(max));
        }
        case Kind::ClampedNormal: return std::clamp(static_cast<double>(normalMean), static_cast<double>(min), static_cast<double>(max));
        case Kind::Weighted: {
            double total = 0.0, sum = 0.0;
            for (const auto& entry : weighted) {
                total += static_cast<double>(entry.second);
                sum += entry.first->mean() * static_cast<double>(entry.second);
            }
            return total > 0.0 ? sum / total : 0.0;
        }
    }
    return 0.0;
}

int HeightProvider::sample(DecorationRandom& random) const {
    switch (kind) {
        case Kind::Constant: return min;
        case Kind::Uniform: {
            // TEMPORARY measurement hook: FALCON_ORE_BOUND=<n> forces the uniform draw's bound.
            static const int forced = std::getenv("FALCON_ORE_BOUND") ? std::atoi(std::getenv("FALCON_ORE_BOUND")) : 0;
            if (forced > 0) return min + random.nextInt(forced);
            return betweenInclusive(random, min, max);
        }
        case Kind::VeryBiasedToBottom: return min + random.nextInt(random.nextInt(max - min + 1) + 1);
        case Kind::Trapezoid: {
            const int span = max - min;
            const int low = span / 2;
            const int high = span - low;
            return min + betweenInclusive(random, 0, high) + betweenInclusive(random, 0, low);
        }
    }
    return 0;
}

// FloatProviders (26.3): a constant, a uniform [min, max) drawn as Mth.randomBetween, a clamped normal
// (ClampedNormalFloat: Mth.clamp(Mth.normal(random, mean, deviation), min, max)), and a trapezoid.
FloatProvider parseFloatProvider(const nlohmann::json& j) {
    FloatProvider out;
    if (j.is_number()) {
        out.kind = FloatProvider::Kind::Constant;
        out.value = j.get<float>();
        return out;
    }
    if (!j.is_object()) return out;
    const std::string type = j.value("type", std::string());
    if (type == "minecraft:uniform") {
        out.kind = FloatProvider::Kind::Uniform;
        out.min = floatOf(j, "min_inclusive", 0.0f);
        out.max = floatOf(j, "max_exclusive", floatOf(j, "max_inclusive", out.min));
    } else if (type == "minecraft:clamped_normal") {
        out.kind = FloatProvider::Kind::ClampedNormal;
        out.min = floatOf(j, "min", 0.0f);
        out.max = floatOf(j, "max", 1.0f);
        out.mean = floatOf(j, "mean", 0.0f);
        out.deviation = floatOf(j, "deviation", 1.0f);
    } else if (type == "minecraft:trapezoid") {
        out.kind = FloatProvider::Kind::Trapezoid;
        out.min = floatOf(j, "min", 0.0f);
        out.max = floatOf(j, "max", 1.0f);
        out.plateau = floatOf(j, "plateau", 0.0f);
    } else if (type == "minecraft:constant" || type.empty()) {
        out.kind = FloatProvider::Kind::Constant;
        out.value = floatOf(j, "value", 0.0f);
    }
    return out;
}

float FloatProvider::sample(DecorationRandom& random) const {
    switch (kind) {
        case Kind::Constant: return value;
        case Kind::Uniform: return random.nextFloat() * (max - min) + min;  // Mth.randomBetween
        case Kind::ClampedNormal: {
            const float n = mean + static_cast<float>(random.nextGaussian()) * deviation;  // Mth.normal
            return std::clamp(n, min, max);
        }
        case Kind::Trapezoid: {
            // TrapezoidFloat.sample
            const float span = max - min;
            const float middle = (span - plateau) / 2.0f;
            const float side = span - middle;
            return min + random.nextFloat() * side + random.nextFloat() * middle;
        }
    }
    return 0.0f;
}

// ---------------------------------------------------------------------------------------------------------------
// The world of the nine chunks a pass writes into

namespace {

// The block buffer a pass writes into, kept on its thread for the next one. Every pass fills all 48 x 48 x 384 of them
// from its nine chunks before it places anything, so nothing here has to be cleared between passes, and a thread-local
// buffer means the 1.7 MB is allocated once a thread instead of once a pass. It is handed out by a thread_local pointer
// and never given back: a thread's copy of a thread_local object with a dynamic initialisation is not constructed on
// MinGW (the guard variable is not per thread), so this cannot be a `thread_local std::vector` by value.
thread_local Block* g_arenaBlocks = nullptr;
thread_local std::size_t g_arenaSize = 0;

Block* takeArenaBlocks(std::size_t count) {
    if (count > g_arenaSize) {
        delete[] g_arenaBlocks;
        g_arenaBlocks = new Block[count]();  // (air, so a window chunk that is missing reads as air)
        g_arenaSize = count;
    }
    return g_arenaBlocks;
}

// One chunk of the window into the block buffer: section by section, so the copy is a decoded 16 x 16 x 16 block array
// and a row of 16 blocks at a time, not 98 304 calls of Chunk::at each working out which section it is in.
void loadChunk(Block* blocks, int width, int columns, int originX, int originZ, int x0, int z0, const Chunk& chunk) {
    std::array<Block, kSectionVolume> section;
    Block* first = blocks + (z0 - originZ) * width + (x0 - originX);  // (the chunk's corner at kMinY: index(x0, kMinY, z0))
    for (int sy = 0; sy < kSectionCount; ++sy, first += kSectionSize * columns) {
        const SectionPtr& source = chunk.sections[static_cast<std::size_t>(sy)];
        if (!source) {  // (no section: the whole 16 x 16 x 16 of it is air, as Chunk::at said)
            for (int ly = 0; ly < 16; ++ly) {
                for (int lz = 0; lz < 16; ++lz) std::fill_n(first + ly * columns + lz * width, 16, Block::Air);
            }
            continue;
        }
        source->decode(section.data());
        for (int ly = 0; ly < 16; ++ly) {
            for (int lz = 0; lz < 16; ++lz) {
                std::memcpy(first + ly * columns + lz * width, &section[static_cast<std::size_t>((ly << 8) | (lz << 4))], 16 * sizeof(Block));
            }
        }
    }
}

}  // namespace

FeatureWorld::FeatureWorld(const Features::Nine& nine, int chunkX, int chunkZ, const worldgen::OverworldGenerator& generator, const BlockRegistry& registry,
                           const BlockTags& tags, std::vector<Features::Write>* writes)
    : chunkX_(chunkX), chunkZ_(chunkZ), generator_(generator), registry_(registry), tags_(tags), writes_(writes) {
    // The window: the nine chunks around this one for a pass of the game's model (a feature may read and write any of them,
    // so a tree of the next chunk reads the ground it stands on and a vein can leave its blocks here), or just this one chunk
    // for the old path.
    if (writes != nullptr) {
        width_ = kWidth;
        columns_ = kColumns;
        originX_ = (chunkX - 1) * 16;
        originZ_ = (chunkZ - 1) * 16;
        blocks_ = takeArenaBlocks(static_cast<std::size_t>(kWorldHeight) * columns_);
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
                const std::size_t slot = Features::Nine::index(dx, dz);
                extras_[slot] = nine.extras[slot];  // (biomeAt reads a chunk's own quart map)
                const Chunk* chunk = nine.chunks[slot];
                const int x0 = (chunkX + dx) * 16, z0 = (chunkZ + dz) * 16;
                if (chunk == nullptr) {
                    // (a window without that chunk: air, and writes there are dropped)
                    for (int y = kMinY; y < kMaxY; ++y) {
                        for (int z = 0; z < 16; ++z) {
                            std::fill_n(&blocks_[static_cast<std::size_t>(index(x0, y, z0 + z))], 16, Block::Air);
                        }
                    }
                    continue;
                }
                loadChunk(blocks_, width_, columns_, originX_, originZ_, x0, z0, *chunk);
                // The heightmaps the game keeps while it decorates (the chunk's own are the ones the surface stage left it):
                // a pass must start from its neighbours' real heightmaps, not from an estimate of the ground.
                const worldgen::ChunkExtras* extras = nine.extras[slot];
                if (extras == nullptr) continue;
                for (int z = 0; z < 16; ++z) {
                    for (int x = 0; x < 16; ++x) {
                        const std::size_t source = static_cast<std::size_t>(x + 16 * z);
                        const std::size_t col = static_cast<std::size_t>((z0 + z - originZ_) * width_ + (x0 + x - originX_));
                        heights_[0 * kColumns + col] = extras->heightmaps.worldSurface[source];
                        heights_[1 * kColumns + col] = extras->heightmaps.oceanFloor[source];
                        heights_[2 * kColumns + col] = extras->heightmaps.motionBlocking[source];
                        heightKnown_[0 * kColumns + col] = heightKnown_[1 * kColumns + col] = heightKnown_[2 * kColumns + col] = true;
                        heightKnown_[3 * kColumns + col] = false;  // (MOTION_BLOCKING_NO_LEAVES: made on first use)
                    }
                }
            }
        }
        return;
    }
    width_ = 16;
    columns_ = 256;
    originX_ = chunkX * 16;
    originZ_ = chunkZ * 16;
    blocks_ = takeArenaBlocks(static_cast<std::size_t>(kWorldHeight) * columns_);
    const Chunk* chunk = nine.chunks[Features::Nine::index(0, 0)];
    const worldgen::ChunkExtras* extras = nine.extras[Features::Nine::index(0, 0)];
    extras_[Features::Nine::index(0, 0)] = extras;  // (biomeAt reads this chunk's own quart map)
    if (chunk != nullptr) {
        loadChunk(blocks_, width_, columns_, originX_, originZ_, originX_, originZ_, *chunk);
    } else {
        std::fill_n(blocks_, static_cast<std::size_t>(kWorldHeight) * columns_, Block::Air);  // (the buffer may hold the last chunk's)
    }
    if (extras != nullptr) {
        for (int z = 0; z < 16; ++z) {
            for (int x = 0; x < 16; ++x) {
                const std::size_t source = static_cast<std::size_t>(x + 16 * z);
                const std::size_t col = static_cast<std::size_t>(z * 16 + x);
                heights_[0 * kColumns + col] = extras->heightmaps.worldSurface[source];
                heights_[1 * kColumns + col] = extras->heightmaps.oceanFloor[source];
                heights_[2 * kColumns + col] = extras->heightmaps.motionBlocking[source];
                heightKnown_[0 * kColumns + col] = heightKnown_[1 * kColumns + col] = heightKnown_[2 * kColumns + col] = true;
                heightKnown_[3 * kColumns + col] = false;
            }
        }
    }
}

bool FeatureWorld::counts(int kind, Block block, int y) const {
    (void)y;
    return (countMask(block) >> kind) & 1u;
}

// The four heightmap answers of one block, as bits. Heightmap.Types in 26.3 asks the tags, not the shape: WORLD_SURFACE
// is "not air", OCEAN_FLOOR and MOTION_BLOCKING are `#minecraft:blocks_motion_in_heightmap` (which is
// `#blocks_motion_no_leaves` plus `#minecraft:leaves`, so a LEAF counts and a tree may be placed on top of another tree's
// crown) or a fluid, and MOTION_BLOCKING_NO_LEAVES is the same without the leaves. Reading the shape instead put a snowy or
// a leafy column at the wrong height: the tag also holds blocks that are not full cubes (chests, fences, panes, sculk
// veins) and leaves it out the other way.
//
// The two tag answers are the expensive part -- a string-keyed lookup each -- and every block a feature writes asks for
// both of them (and OceanFloor wants the one MotionBlocking wants), so they are worked out once per block for the pass: a
// pass touches a few dozen kinds of block at most.
std::uint8_t FeatureWorld::countMask(Block block) const {
    const StateInfo& info = registry_.state(block);
    CountSlot& slot = countSlots_[info.block & (kCountSlots - 1)];
    if (slot.block == info.block) return slot.mask;
    const bool liquid = info.has(kStateLiquid);
    std::uint8_t mask = 0;
    if (!info.has(kStateAir)) mask |= 1u << WorldSurface;
    if (liquid || tags_.contains("minecraft:blocks_motion_in_heightmap", info.block)) mask |= (1u << OceanFloor) | (1u << MotionBlocking);
    if (liquid || tags_.contains("minecraft:blocks_motion_in_heightmap_no_leaves", info.block)) mask |= 1u << MotionBlockingNoLeaves;
    slot.block = info.block;
    slot.mask = mask;
    return mask;
}

void FeatureWorld::setHeight(int x, int z, int y) {
    const std::size_t col = static_cast<std::size_t>((z - originZ_) * width_ + (x - originX_));
    const std::uint8_t mask = countMask(blocks_[static_cast<std::size_t>(index(x, y, z))]);
    for (int kind = 0; kind < 4; ++kind) {
        if (!heightKnown_[static_cast<std::size_t>(kind * kColumns + col)]) continue;
        std::int16_t& h = heights_[static_cast<std::size_t>(kind * kColumns + col)];
        const bool countsHere = ((mask >> kind) & 1u) != 0;
        if (countsHere) {
            if (y + 1 > h) h = static_cast<std::int16_t>(y + 1);
        } else if (y + 1 == h) {
            int scan = y - 1;
            while (scan >= kMinY) {
                if (counts(kind, blocks_[static_cast<std::size_t>(index(x, scan, z))], scan)) break;
                --scan;
            }
            h = static_cast<std::int16_t>(scan + 1);
        }
    }
}

void FeatureWorld::set(int x, int y, int z, Block block) {
    if (y < kMinY || y >= kMaxY || !inside(x, z)) return;
    const std::size_t i = static_cast<std::size_t>(index(x, y, z));
    if (blocks_[i] == block) return;
    // FALCON_BLOCK_TRACE=x,y,z: every write to one position, with the pass that made it and what it replaced. The line
    // that names the pass a contested block came from (a tree decorator and a neighbour's crown, say).
    if (g_probes.blockTrace.active && x == g_probes.blockTrace.x && y == g_probes.blockTrace.y && z == g_probes.blockTrace.z) {
        std::fprintf(stderr, "[block] %d,%d,%d pass %d,%d: %s -> %s\n", x, y, z, chunkX_, chunkZ_, registry_.type(blocks_[i]).name.c_str(),
                     registry_.type(block).name.c_str());
    }
    blocks_[i] = block;
    ++changes_;
    if (writes_ != nullptr) {
        // What the pass wrote, in the world's own coordinates: the chunk it falls in gets it when that chunk is finished
        // (world/proto_window.hpp). The pass itself keeps reading the block out of its own window, so the features after it
        // see it, as they do in the game.
        writes_->push_back(Features::Write{x, y, z, block});
    } else {
        touched_[static_cast<std::size_t>(sectionOf(y))] = true;  // (the old path: written back into the chunk below)
    }
    setHeight(x, z, y);
}

namespace {

// The generator's surface estimate for one column, kept across chunks and across the eight neighbour passes of a chunk.
// The estimate reads the density functions and nothing a decoration wrote, so it is the same number however often it
// is asked for and whatever order the chunks are decorated in: a cache here cannot change a block, only save the walk.
// A chunk's eight neighbour passes ask for about 1,300 columns, and two chunks near each other share six of their nine
// neighbours, so most of those were worked out for the chunk decorated just before.
//
// The table is direct-mapped and a slot holds a whole chunk's 256 columns: many more slots than the pipeline has
// chunks in flight, and a collision only costs the recomputation of the one column that was asked for.
class SurfaceColumnCache {
public:
    [[nodiscard]] int surface(const worldgen::OverworldGenerator& generator, int x, int z) {
        const int cx = floorDiv(x, 16), cz = floorDiv(z, 16);
        const std::uint32_t hash = static_cast<std::uint32_t>(cx) * 0x9E3779B1u ^ static_cast<std::uint32_t>(cz) * 0x85EBCA77u;
        Slot& slot = slots_[(hash >> 16) & (kSlots - 1)];
        if (slot.generator != &generator || slot.cx != cx || slot.cz != cz) {
            slot.generator = &generator;
            slot.cx = cx;
            slot.cz = cz;
            slot.known.fill(0);
        }
        // (a chunk's local column: FeatureWorld indexes its own blocks the same way, x & 15 for a negative x too)
        const std::size_t column = static_cast<std::size_t>((z & 15) * 16 + (x & 15));
        if ((slot.known[column >> 6] & (std::uint64_t{1} << (column & 63))) == 0) {
            slot.heights[column] = static_cast<std::int16_t>(generator.surfaceHeightAt(x, z) + 1);
            slot.known[column >> 6] |= std::uint64_t{1} << (column & 63);
        }
        return slot.heights[column];
    }

private:
    static constexpr std::size_t kSlots = 256;
    struct Slot {
        const worldgen::OverworldGenerator* generator = nullptr;
        int cx = 0, cz = 0;
        std::array<std::int16_t, 256> heights{};
        std::array<std::uint64_t, 4> known{};
    };
    std::array<Slot, kSlots> slots_{};
};

thread_local SurfaceColumnCache g_surfaceColumns;

}  // namespace

// (see SurfaceColumnCache: the estimator behind FeatureWorld::height for a column of another chunk)
int surfaceColumnHeight(const worldgen::OverworldGenerator& generator, int x, int z) { return g_surfaceColumns.surface(generator, x, z); }

int FeatureWorld::height(int kind, int x, int z) const {
    if (!inside(x, z)) {
        // A column beyond the nine chunks: the generator's own estimate of the highest solid terrain block (it knows no
        // plants and no water, which is what a heightmap placement means on the surface anyway). It costs a whole density
        // column, which is why the answer is kept across chunks (SurfaceColumnCache).
        return surfaceColumnHeight(generator_, x, z);
    }
    const std::size_t col = static_cast<std::size_t>((z - originZ_) * width_ + (x - originX_));
    if (!heightKnown_[static_cast<std::size_t>(kind * kColumns + col)]) {
        int scan = kMaxY - 1;
        while (scan >= kMinY) {
            if (counts(kind, blocks_[static_cast<std::size_t>(index(x, scan, z))], scan)) break;
            --scan;
        }
        heights_[static_cast<std::size_t>(kind * kColumns + col)] = static_cast<std::int16_t>(scan + 1);
        heightKnown_[static_cast<std::size_t>(kind * kColumns + col)] = true;
    }
    return heights_[static_cast<std::size_t>(kind * kColumns + col)];
}

worldgen::BiomeId FeatureWorld::biomeAt(int x, int y, int z) const {
    // BiomeManager.getBiome: the quart the position falls in, with its fuzz, and the noise biome of that quart. The zoom
    // picks among the eight quarts around the position from its low bits and the zoom seed, so a position of a chunk can
    // land in the quart of the chunk next to it -- but only ever one quart out, which for a pass of the game's model is
    // still inside the nine-chunk window.
    //
    // A chunk's own biome map holds tree_.searchCanonical of every one of its 4x4x4 cells, and searchCanonical is a pure
    // function of the target (the R-tree's cache only makes it faster), so the answer for a fuzzed quart that one of the
    // nine chunks owns IS the cell its map stores. Reading it is exact and costs a climate-noise column less: this is the
    // 3 456 R-tree searches a chunk used to make.
    const worldgen::BiomeSource::QuartPos quart = generator_.biomeSource().zoom(x, y, z);
    // (quart >> 2 is floor(quart / 4) for a negative quart too; the window is the three chunks around this one)
    const int dx = (quart.x >> 2) - (chunkX_ - 1), dz = (quart.z >> 2) - (chunkZ_ - 1);
    if (dx >= 0 && dx < 3 && dz >= 0 && dz < 3) {
        const worldgen::ChunkExtras* extras = extras_[static_cast<std::size_t>(dz * 3 + dx)];
        // (ChunkBiomes::at clamps the quart y into the world exactly as BiomeSource::noiseBiome does)
        if (extras != nullptr) return extras->biomes.at(quart.x & 3, quart.y, quart.z & 3);
    }
    return generator_.biomeSource().noiseBiome(quart.x, quart.y, quart.z);
}

void FeatureWorld::writeBack(Chunk& chunk) {
    const int x0 = chunkX_ * 16, z0 = chunkZ_ * 16;  // (the window is indexed by world x/z; this is its middle chunk)
    for (int sy = 0; sy < kSectionCount; ++sy) {
        if (!touched_[static_cast<std::size_t>(sy)]) continue;
        SectionBuilder builder;
        builder.load(chunk.sections[static_cast<std::size_t>(sy)]);
        const int y0 = kMinY + sy * 16;
        for (int ly = 0; ly < 16; ++ly) {
            for (int z = 0; z < 16; ++z) {
                for (int x = 0; x < 16; ++x) {
                    const Block block = blocks_[static_cast<std::size_t>(index(x0 + x, y0 + ly, z0 + z))];
                    if (builder.get(x, ly, z) != block) builder.set(x, ly, z, block);
                }
            }
        }
        chunk.sections[static_cast<std::size_t>(sy)] = builder.build();
    }
}

// ---------------------------------------------------------------------------------------------------------------
// The placement

namespace {

struct Pos {
    int x, y, z;
};

// PlacementModifier emission for one position (the same draws, in the same order, as the game's modify()).
void emit(Context& context, const Modifier& modifier, Pos pos, std::vector<Pos>& out) {
    switch (modifier.kind) {
        case Modifier::Kind::Count: {
            const int count = modifier.count.sample(context.random);
            const bool traceCount = g_probes.countTrace;
            if (traceCount && !context.nearOnly) {
                std::fprintf(stderr, "[%d,%d] [count] %s -> %d\n", context.world.chunkX(), context.world.chunkZ(), context.placed ? context.placed->id.c_str() : "?", count);
            }
            for (int i = 0; i < count; ++i) out.push_back(pos);
            break;
        }
        case Modifier::Kind::RarityFilter:
            if (context.random.nextFloat() < 1.0f / static_cast<float>(modifier.chance)) out.push_back(pos);
            break;
        case Modifier::Kind::InSquare:
            out.push_back({context.random.nextInt(16) + pos.x, pos.y, context.random.nextInt(16) + pos.z});
            break;
        case Modifier::Kind::Heightmap: {
            const int height = context.world.height(modifier.heightmap, pos.x, pos.z);
            const bool traceHeight = g_probes.trace;
            if (traceHeight && !context.nearOnly) {
                std::fprintf(stderr, "[%d,%d] [height] kind %d at %d,%d -> %d (%s) [%s]\n", context.world.chunkX(), context.world.chunkZ(), modifier.heightmap, pos.x, pos.z,
                             height, context.registry.describe(context.world.get(pos.x, height - 1, pos.z)).c_str(),
                             context.placed != nullptr ? context.placed->id.c_str() : "-");
            }
            if (height > kMinY) out.push_back({pos.x, height, pos.z});
            break;
        }
        case Modifier::Kind::HeightRange:
            out.push_back({pos.x, modifier.height.sample(context.random), pos.z});
            break;
        case Modifier::Kind::Offset:
            out.push_back({pos.x + modifier.offX.sample(context.random), pos.y + modifier.offY.sample(context.random), pos.z + modifier.offZ.sample(context.random)});
            break;
        case Modifier::Kind::BlockPredicate: {
            const bool passes = testPredicate(modifier.predicate, context, pos.x, pos.y, pos.z);
            const bool tracePredicate = g_probes.trace;
            if (tracePredicate && !context.nearOnly && !passes) {
                std::fprintf(stderr, "[%d,%d] [predicate] kind %d tag %s at %d,%d,%d -> %s\n", context.world.chunkX(), context.world.chunkZ(),
                             static_cast<int>(modifier.predicate.kind), modifier.predicate.tag.c_str(), pos.x, pos.y, pos.z,
                             context.registry.describe(context.world.get(pos.x, pos.y, pos.z)).c_str());
            }
            if (passes) out.push_back(pos);
            break;
        }
        case Modifier::Kind::Biome: {
            if (context.placedIndex < 0) {
                out.push_back(pos);
                break;
            }
            const bool pass = context.features.biomeHas(static_cast<std::size_t>(context.placedIndex), context.world.biomeAt(pos.x, pos.y, pos.z));
            const bool traceBiome = g_probes.biomeTrace;
            if (traceBiome && !context.nearOnly) {
                std::fprintf(stderr, "[biome] %s at %d,%d,%d -> %s %s\n", context.placed->id.c_str(), pos.x, pos.y, pos.z,
                             context.generator.biomes().name(context.world.biomeAt(pos.x, pos.y, pos.z)).c_str(), pass ? "pass" : "-");
            }
            if (pass) out.push_back(pos);
            break;
        }
        case Modifier::Kind::SurfaceWaterDepth: {
            const int floor = context.world.height(FeatureWorld::OceanFloor, pos.x, pos.z);
            const int surface = context.world.height(FeatureWorld::WorldSurface, pos.x, pos.z);
            const bool traceWater = g_probes.trace;
            if (traceWater && !context.nearOnly && surface - floor > modifier.maxWaterDepth) {
                std::fprintf(stderr, "[%d,%d] [water] %s at %d,%d floor %d surface %d (%s)\n", context.world.chunkX(), context.world.chunkZ(),
                             context.placed != nullptr ? context.placed->id.c_str() : "-", pos.x, pos.z, floor, surface,
                             context.registry.describe(context.world.get(pos.x, floor - 1, pos.z)).c_str());
            }
            if (surface - floor <= modifier.maxWaterDepth) out.push_back(pos);
            break;
        }
        case Modifier::Kind::SurfaceRelative: {
            const int height = context.world.height(modifier.heightmap, pos.x, pos.z);
            if (height + modifier.relMin <= pos.y && pos.y <= height + modifier.relMax) out.push_back(pos);
            break;
        }
        case Modifier::Kind::NoiseThresholdCount: {
            const double noise = worldgen::BiomeTemperatureNoise::instance().biomeInfo(static_cast<double>(pos.x) / 200.0, static_cast<double>(pos.z) / 200.0);
            const int count = noise < modifier.noiseLevel ? modifier.belowNoise : modifier.aboveNoise;
            for (int i = 0; i < count; ++i) out.push_back(pos);
            break;
        }
        case Modifier::Kind::NoiseBasedCount: {
            const double noise = worldgen::BiomeTemperatureNoise::instance().biomeInfo(static_cast<double>(pos.x) / modifier.noiseFactor,
                                                                                       static_cast<double>(pos.z) / modifier.noiseFactor);
            const int count = static_cast<int>(std::ceil((noise + modifier.noiseOffset) * static_cast<double>(modifier.noiseToCountRatio)));
            for (int i = 0; i < count; ++i) out.push_back(pos);
            break;
        }
        case Modifier::Kind::CountOnEveryLayer: {
            bool placedSomething = true;
            for (int layer = 0; placedSomething; ++layer) {
                placedSomething = false;
                const int count = modifier.count.sample(context.random);
                for (int i = 0; i < count; ++i) {
                    const int x = context.random.nextInt(16) + pos.x;
                    const int z = context.random.nextInt(16) + pos.z;
                    const int start = context.world.height(FeatureWorld::MotionBlocking, x, z);
                    // CountOnEveryLayerPlacement.findOnGroundYPosition
                    int state = context.world.get(x, start, z) == Block::Air ? 0 : 1;  // (0 = empty)
                    int belowY = start;
                    int ground = -1;
                    int found = 0;
                    bool hit = false;
                    for (int y = start; y >= kMinY + 1; --y) {
                        belowY = y - 1;
                        const Block below = context.world.get(x, belowY, z);
                        const bool belowEmpty = context.registry.isAir(below);
                        if (!belowEmpty && state == 0 && context.registry.type(below).name != "bedrock") {
                            if (found == layer) {
                                ground = belowY + 1;
                                hit = true;
                                break;
                            }
                            ++found;
                        }
                        state = belowEmpty ? 0 : 1;
                    }
                    if (hit) {
                        out.push_back({x, ground, z});
                        placedSomething = true;
                    }
                }
            }
            break;
        }
        case Modifier::Kind::RandomChance:
            if (context.random.nextFloat() < modifier.chanceFraction) out.push_back(pos);
            break;
        case Modifier::Kind::EnvironmentScan: {
            // EnvironmentScanPlacement.modify (26.3): walk one block at a time while the allowed condition holds, and
            // emit the first position that matches the target (a cave ceiling above a cave-vine seed, the floor under a
            // lava lake). The search stops at the world's edge, and the last position is tested once more at the end.
            const int step = modifier.direction == 0 ? 1 : -1;
            const auto allows = [&modifier](Context& ctx, int sx, int sy, int sz) {
                return modifier.allowed.kind == BlockPredicate::Kind::Unsupported || testPredicate(modifier.allowed, ctx, sx, sy, sz);
            };
            if (!allows(context, pos.x, pos.y, pos.z)) break;
            bool found = false;
            for (int i = 0; i < modifier.maxSteps; ++i) {
                if (testPredicate(modifier.predicate, context, pos.x, pos.y, pos.z)) {
                    found = true;
                    break;
                }
                pos.y += step;
                if (pos.y < context.bounds.minY || pos.y >= context.bounds.minY + context.bounds.height) break;
                if (!allows(context, pos.x, pos.y, pos.z)) break;
            }
            if (!found && testPredicate(modifier.predicate, context, pos.x, pos.y, pos.z)) found = true;
            if (found) out.push_back(pos);
            break;
        }
        case Modifier::Kind::FixedPlacement:
            // FixedPlacement.getPositions: the configuration's positions replace the one the pass started from.
            for (const auto& p : modifier.positions) out.push_back({p[0], p[1], p[2]});
            break;
        case Modifier::Kind::Unsupported:
            break;
        case Modifier::Kind::RandomlySelected:
            if (!modifier.selected.empty()) {
                const std::size_t pick = static_cast<std::size_t>(context.random.nextInt(static_cast<std::int32_t>(modifier.selected.size())));
                emit(context, modifier.selected[pick], pos, out);
            }
            break;
    }
}

}  // namespace

bool placeFeatureJson(Context& context, const nlohmann::json& feature, int x, int y, int z) {
    if (feature.is_string()) {
        // A name here is either a placed feature (a selector's entry) or the configured feature of an inline placed
        // feature (`{"feature": "minecraft:oak_bees_005", "placement": []}`, which is how the data points at a tree
        // without a placed feature of its own).
        const std::string id = withNamespace(feature.get<std::string>());
        if (context.features.indexOf(id) >= 0) return context.features.placeByName(id, context, x, y, z);
        const ConfiguredFeature* configured = context.features.findConfigured(id);
        return configured != nullptr && placeConfigured(context, *configured, x, y, z);
    }
    if (!feature.is_object()) return false;
    const std::string type = feature.value("type", std::string());
    if (type.empty()) return false;
    return placeConfiguredType(context, type, feature, x, y, z);
}

bool placeInline(Context& context, const nlohmann::json& entry, int x, int y, int z) {
    // A placed feature written inside a selector: an id (which brings its own placement along) or {feature, placement},
    // placed from the position the enclosing feature reached (and with the same random continuing).
    if (entry.is_string()) {
        const bool placed = placeFeatureJson(context, entry, x, y, z);
        const bool traceNamed = g_probes.trace;
        if (traceNamed && !context.nearOnly) {
            std::fprintf(stderr, "[%d,%d] [inline] %s at %d,%d,%d -> %s\n", context.world.chunkX(), context.world.chunkZ(), entry.get<std::string>().c_str(), x, y, z,
                         placed ? "placed" : "-");
        }
        return placed;
    }
    if (!entry.is_object()) return false;
    const nlohmann::json* feature = nullptr;
    std::vector<Modifier> placement;
    const auto named = entry.find("feature");
    if (named != entry.end()) {
        feature = &*named;
        const auto list = entry.find("placement");
        if (list != entry.end() && list->is_array()) {
            for (const auto& m : *list) placement.push_back(parseModifier(m));
        }
    } else if (entry.contains("type")) {
        feature = &entry;
    }
    if (feature == nullptr) return false;
    bool any = false;
    int calls = 0;
    std::function<void(std::size_t, Pos)> run = [&](std::size_t index, Pos pos) {
        if (index >= placement.size()) {
            if (!context.nearTarget(pos.x, pos.z)) return;
            ++calls;
            const bool placed = placeFeatureJson(context, *feature, pos.x, pos.y, pos.z);
            const bool traceInline = g_probes.trace;
            if (traceInline && !context.nearOnly) {
                std::fprintf(stderr, "[inline] %s at %d,%d,%d -> %s\n", feature->is_string() ? feature->get<std::string>().c_str() : "<inline>", pos.x, pos.y, pos.z,
                             placed ? "placed" : "-");
            }
            if (placed) any = true;
            return;
        }
        std::vector<Pos> next;
        emit(context, placement[index], pos, next);
        for (const Pos& p : next) run(index + 1, p);
    };
    run(0, {x, y, z});
    (void)calls;
    return any;
}

}  // namespace features

// ---------------------------------------------------------------------------------------------------------------
// The table

namespace features {

void resolvePredicateStates(BlockPredicate& predicate, const BlockRegistry& registry) {
    if (predicate.kind == BlockPredicate::Kind::WouldSurvive && !predicate.tag.empty()) {
        predicate.state = registry.parse(predicate.tag).value_or(Block::Air);
    } else if (predicate.kind == BlockPredicate::Kind::MatchingBlocks && !predicate.tag.empty()) {
        const std::string name = predicate.tag;
        predicate.blocks.clear();
        if (!name.empty() && name[0] == '#') {
            // (a tag of blocks: kept by name, tested through BlockTags)
            predicate.kind = BlockPredicate::Kind::MatchingBlockTag;
            predicate.tag = name;
        } else {
            if (const auto block = registry.parse(withNamespace(name))) predicate.blocks.push_back(*block);
        }
        predicate.tag.clear();
    }
    if (predicate.kind == BlockPredicate::Kind::MatchingBlocks && !predicate.names.empty()) {
        // A list of blocks: every name resolved, and a '#' entry makes it a tag test (none of 26.3's lists has one).
        predicate.blocks.clear();
        for (const std::string& name : predicate.names) {
            if (!name.empty() && name[0] == '#') {
                predicate.kind = BlockPredicate::Kind::MatchingBlockTag;
                predicate.tag = name;
                predicate.names.clear();
                predicate.blocks.clear();
                break;
            }
            if (const auto block = registry.parse(withNamespace(name))) predicate.blocks.push_back(*block);
        }
        predicate.names.clear();
    }
    for (auto& child : predicate.children) resolvePredicateStates(child, registry);
}

}  // namespace features
}  // namespace falcon

namespace falcon {

namespace fs = std::filesystem;

namespace features {
namespace {

bool configuredTypeSupported(const std::string& type) {
    static const std::set<std::string> kDone = {
        "minecraft:tree", "minecraft:random_selector", "minecraft:weighted_random_selector", "minecraft:simple_random_selector",
        "minecraft:random_boolean_selector", "minecraft:sequence", "minecraft:simple_block", "minecraft:block_column", "minecraft:block_pile",
        "minecraft:block_blob", "minecraft:disk", "minecraft:freeze_top_layer", "minecraft:huge_brown_mushroom", "minecraft:huge_red_mushroom",
        "minecraft:bamboo", "minecraft:spring_feature", "minecraft:root_system", "minecraft:no_op", "minecraft:ore", "minecraft:scattered_ore",
        "minecraft:multiface_growth", "minecraft:speleothem_cluster", "minecraft:speleothem", "minecraft:large_dripstone", "minecraft:vegetation_patch",
        "minecraft:waterlogged_vegetation_patch", "minecraft:chorus_plant", "minecraft:end_platform", "minecraft:end_gateway",
        "minecraft:end_spike", "minecraft:monster_room", "minecraft:lake", "minecraft:geode", "minecraft:iceberg", "minecraft:sculk_patch",
        // The Nether's own (feature_nether.cpp): the ceiling glowstone and the wart of the vines, the basalt pillars and the
        // stepped columns of the deltas, the huge fungi, the lava deltas and the blobs that replace the netherrack.
        "minecraft:random_neighbor_spread", "minecraft:overlay", "minecraft:single_block_pillar", "minecraft:stepped_column_cluster",
        "minecraft:huge_fungus", "minecraft:delta_feature", "minecraft:netherrack_replace_blobs", "minecraft:projected_random_patchy_square",
        // The End's small islands (feature_end.cpp).
        "minecraft:end_island",
        // The small one-off Overworld features (feature_extra.cpp): the vines of the caves and the swamps, the blue ice of
        // a frozen ocean's floor, the ice spike of the ice spikes biome, the magma under a seafloor and the fallen trees.
        "minecraft:vines", "minecraft:blue_ice", "minecraft:spike", "minecraft:underwater_magma", "minecraft:fallen_tree",
        // The features made of the game's own structure templates (feature_structure.cpp): the fossils of the Overworld's
        // stone and the desert well.
        "minecraft:fossil", "minecraft:template"};
    return kDone.count(type) != 0;
}

std::string stem(const fs::path& p) { return p.stem().string(); }

// The ids a HolderSet of placed features names: a plain id, a list of ids, or "#tag".
void appendPlacedIds(const nlohmann::json& entry, const fs::path& tagDir, std::vector<std::string>& out, int depth) {
    if (depth > 3) return;
    if (entry.is_string()) {
        std::string id = entry.get<std::string>();
        if (!id.empty() && id[0] == '#') {
            const auto doc = readJson(tagDir / (withoutNamespace(id) + ".json"));
            if (!doc) return;
            const auto values = doc->find("values");
            if (values == doc->end() || !values->is_array()) return;
            for (const auto& v : *values) appendPlacedIds(v, tagDir, out, depth + 1);
            return;
        }
        out.push_back(withNamespace(id));
        return;
    }
    if (entry.is_array()) {
        for (const auto& e : entry) appendPlacedIds(e, tagDir, out, depth + 1);
        return;
    }
    if (entry.is_object()) {
        // (the inline {feature, placement} form: the feature it names)
        const auto feature = entry.find("feature");
        if (feature != entry.end()) appendPlacedIds(*feature, tagDir, out, depth + 1);
    }
}

}  // namespace

// FeatureSorter.buildFeaturesPerStep: the game sorts every placed feature of every step so that one feature always comes
// after the features that precede it in a biome's list; that sorted position is the `index` setFeatureSeed uses. A depth
// first search over the "comes before" edges. Both the map and the edges are a TreeMap/TreeSet whose comparator is
// Comparator.comparingInt(FeatureData::step).thenComparingInt(FeatureData::featureIndex), so every place the order of
// that search can be read from -- the vertices it starts from and the successors it walks -- is step first, then id.
// (It was id first for a long time, which starts the search at another vertex and so gives each step another order: the
// seeds keep the right counts and the features land at the wrong places.)
void sortFeatures(Features::Impl& impl, const std::vector<std::vector<std::vector<int>>>& biomeStepLists, std::size_t biomeCount) {
    (void)biomeCount;
    std::unordered_map<int, int> idOf;  // placed index -> first-seen id
    int nextId = 0;
    using Key = std::pair<int, int>;    // (step, first-seen id) — the game's comparator
    struct Data {
        Key key;
        int placed;
        int step;
    };
    std::map<std::pair<int, int>, std::set<std::pair<int, int>>> edges;
    std::map<std::pair<int, int>, Data> nodes;
    for (const auto& steps : biomeStepLists) {
        std::vector<Data> list;
        for (std::size_t step = 0; step < steps.size(); ++step) {
            for (int placedIndex : steps[step]) {
                const auto [it, inserted] = idOf.emplace(placedIndex, nextId);
                if (inserted) ++nextId;
                Data data{{static_cast<int>(step), it->second}, placedIndex, static_cast<int>(step)};
                list.push_back(data);
                nodes[data.key] = data;
            }
        }
        for (std::size_t i = 0; i + 1 < list.size(); ++i) edges[list[i].key].insert(list[i + 1].key);
    }
    std::vector<Data> sorted;
    std::set<Key> visiting, done;
    std::function<void(const Key&)> visit = [&](const Key& key) {
        if (done.count(key) != 0) return;
        visiting.insert(key);
        const auto it = edges.find(key);
        if (it != edges.end()) {
            for (const Key& next : it->second) {
                if (visiting.count(next) != 0) continue;  // (a cycle: the game's data has none; stop instead of crashing)
                visit(next);
            }
        }
        visiting.erase(key);
        done.insert(key);
        sorted.push_back(nodes[key]);
    };
    for (const auto& [key, data] : nodes) {
        (void)data;
        visit(key);
    }
    // The depth first search adds a feature after the features it must follow, so the game reverses the list (a feature
    // is placed before the ones that come after it in a biome's list). The order of a step IS this list: a patch of
    // grass before the trees would put a plant on every column, and every tree after it would fail the water filter.
    std::reverse(sorted.begin(), sorted.end());
    impl.stepFeatures.assign(Features::kSteps, {});
    impl.stepIndex.assign(Features::kSteps, {});
    for (const Data& data : sorted) {
        if (data.step < 0 || data.step >= Features::kSteps) continue;
        impl.stepIndex[static_cast<std::size_t>(data.step)][data.placed] = static_cast<std::int32_t>(impl.stepFeatures[static_cast<std::size_t>(data.step)].size());
        impl.stepFeatures[static_cast<std::size_t>(data.step)].push_back(data.placed);
    }
}

}  // namespace features

std::shared_ptr<const Features> Features::load(const worldgen::OverworldGenerator& generator, const BlockRegistry& registry,
                                              const std::filesystem::path& dataRoot, std::string& error) {
    auto impl = std::make_unique<Impl>();
    impl->generator = &generator;
    impl->registry = &registry;
    std::filesystem::path root = dataRoot;
    if (root.empty()) {
        const auto state = generator.router().randomState();
        if (state) root = state->worldgenDir().parent_path().parent_path().parent_path();
    }
    impl->dataRoot = root;
    const std::filesystem::path worldgen = root / "data" / "minecraft" / "worldgen";
    if (!std::filesystem::exists(worldgen / "feature")) {
        error = "the game's feature data is not in " + worldgen.string();
        return nullptr;
    }
    // The block behaviours and tags the predicates read (the game's own canSurvive for would_survive).
    std::string supportError;
    impl->support = BlockSupport::loadFromGameData(root, registry, supportError);
    if (!impl->support) {
        error = "block behaviours: " + supportError;
        return nullptr;
    }
    impl->tags = std::make_shared<const BlockTags>(root / "data" / "minecraft" / "tags" / "block", registry);
    // The dimension's vertical extent (the Nether and the End are 0..128): every "above_bottom" / "below_top" /
    // "relative_to_sea_level" anchor and every height_match of this table counts from it.
    impl->bounds.minY = generator.router().settings().minY;
    impl->bounds.height = generator.router().settings().height;
    impl->bounds.seaLevel = generator.router().settings().seaLevel;

    // Configured features.
    std::unordered_map<std::string, int> configuredByName;
    std::error_code ec;
    // The block_state_provider registry: a tree's `below_trunk_provider` (and a decorator's `provider`) can be a *string*
    // naming a file here ("minecraft:soil_beneath_tree") rather than a block state. Resolved once, at load, so the feature
    // code reads the provider's own rule_based JSON.
    std::unordered_map<std::string, nlohmann::json> providers;
    for (const auto& entry : std::filesystem::directory_iterator(worldgen / "block_state_provider", ec)) {
        if (entry.path().extension() != ".json") continue;
        if (auto doc = features::readJson(entry.path())) providers.emplace("minecraft:" + features::stem(entry.path()), std::move(*doc));
    }
    const auto resolveProvider = [&providers](nlohmann::json& node, const char* key) {
        auto value = node.find(key);
        if (value == node.end() || !value->is_string()) return;
        const auto provider = providers.find(features::withNamespace(value->get<std::string>()));
        if (provider != providers.end()) *value = provider->second;
    };
    for (const auto& entry : std::filesystem::directory_iterator(worldgen / "feature", ec)) {
        if (!entry.is_regular_file() || entry.path().extension() != ".json") continue;
        auto doc = features::readJson(entry.path());
        if (!doc) continue;
        resolveProvider(*doc, "below_trunk_provider");
        if (const auto decorators = doc->find("decorators"); decorators != doc->end() && decorators->is_array()) {
            for (auto& decorator : *decorators) resolveProvider(decorator, "provider");
        }
        features::ConfiguredFeature configured;
        configured.id = "minecraft:" + features::stem(entry.path());
        configured.type = doc->value("type", std::string());
        configured.doc = std::make_shared<const nlohmann::json>(std::move(*doc));
        configured.supported = features::configuredTypeSupported(configured.type);
        configuredByName[configured.id] = static_cast<int>(impl->configured.size());
        impl->configuredId[configured.id] = static_cast<std::int32_t>(impl->configured.size());
        impl->configured.push_back(std::move(configured));
    }
    // Placed features.
    std::unordered_map<std::string, int> placedByName;
    for (const auto& entry : std::filesystem::directory_iterator(worldgen / "placed_feature", ec)) {
        if (!entry.is_regular_file() || entry.path().extension() != ".json") continue;
        const auto doc = features::readJson(entry.path());
        if (!doc) continue;
        features::PlacedFeature placed;
        placed.id = "minecraft:" + features::stem(entry.path());
        const std::string featureId = doc->value("feature", std::string());
        const auto it = configuredByName.find(features::withNamespace(featureId));
        if (it == configuredByName.end()) continue;
        placed.configured = it->second;
        const auto placement = doc->find("placement");
        if (placement != doc->end() && placement->is_array()) {
            for (const auto& m : *placement) {
                features::Modifier modifier = features::parseModifier(m, impl->bounds);
                if (modifier.kind == features::Modifier::Kind::Unsupported) placed.supported = false;
                features::resolvePredicateStates(modifier.predicate, registry);
                features::resolvePredicateStates(modifier.allowed, registry);
                for (auto& inner : modifier.selected) {
                    features::resolvePredicateStates(inner.predicate, registry);
                    features::resolvePredicateStates(inner.allowed, registry);
                }
                placed.placement.push_back(modifier);
            }
        }
        if (!impl->configured[static_cast<std::size_t>(placed.configured)].supported) placed.supported = false;
        placedByName[placed.id] = static_cast<int>(impl->placed.size());
        impl->placedId[placed.id] = static_cast<std::int32_t>(impl->placed.size());
        impl->placedNames.push_back(placed.id);
        if (!placed.supported) impl->unsupportedNames.push_back(placed.id);
        impl->placed.push_back(std::move(placed));
    }
    // The biome lists, in the order the biome source can produce them (FeatureSorter's ids depend on it): the game's
    // BiomeSource.possibleBiomes, which for the End is its five biomes and not the whole registry.
    const std::vector<worldgen::BiomeId> order = generator.biomeSource().possibleBiomes();
    const std::filesystem::path placedTagDir = root / "data" / "minecraft" / "tags" / "worldgen" / "placed_feature";
    impl->biomeSteps.assign(generator.biomes().size() * static_cast<std::size_t>(kSteps), Impl::BiomeStep{});
    impl->biomeHasFeature.assign(impl->placed.size(), std::vector<std::uint8_t>(generator.biomes().size(), 0));
    std::vector<std::vector<std::vector<int>>> biomeStepLists;
    for (worldgen::BiomeId biome : order) {
        const std::string name = features::withoutNamespace(generator.biomes().name(biome));
        const auto doc = features::readJson(worldgen / "biome" / (name + ".json"));
        if (!doc) continue;
        // The biome's generation settings: one list per decoration step. 26.3 writes `features` as an array of eleven
        // lists (older data keyed them "0".."10"); both are read.
        const auto list = doc->find("features");
        if (list == doc->end()) continue;
        std::vector<std::vector<int>> steps(static_cast<std::size_t>(kSteps));
        for (int step = 0; step < kSteps; ++step) {
            const nlohmann::json* stepList = nullptr;
            if (list->is_array()) {
                if (static_cast<std::size_t>(step) < list->size()) stepList = &(*list)[static_cast<std::size_t>(step)];
            } else if (list->is_object()) {
                const auto entry = list->find(std::to_string(step));
                if (entry != list->end()) stepList = &*entry;
            }
            if (stepList == nullptr || !stepList->is_array()) continue;
            for (const auto& holderSet : *stepList) {
                std::vector<std::string> ids;
                features::appendPlacedIds(holderSet, placedTagDir, ids, 0);
                for (const std::string& id : ids) {
                    const auto placed = placedByName.find(id);
                    if (placed == placedByName.end()) continue;
                    steps[static_cast<std::size_t>(step)].push_back(placed->second);
                    impl->biomeHasFeature[static_cast<std::size_t>(placed->second)][biome] = 1;
                }
            }
        }
        // The biome's own ranges into the flat list.
        for (int step = 0; step < kSteps; ++step) {
            Impl::BiomeStep& out = impl->biomeSteps[static_cast<std::size_t>(biome) * static_cast<std::size_t>(kSteps) + static_cast<std::size_t>(step)];
            out.first = static_cast<std::uint32_t>(impl->biomeFeatures.size());
            out.count = static_cast<std::uint32_t>(steps[static_cast<std::size_t>(step)].size());
            for (int placedIndex : steps[static_cast<std::size_t>(step)]) impl->biomeFeatures.push_back(placedIndex);
        }
        biomeStepLists.push_back(std::move(steps));
    }
    features::sortFeatures(*impl, biomeStepLists, order.size());
    impl->treeFacts.assign(generator.biomes().size(), Impl::TreeFact{});
    // Every memo of a node of the last table is about an address that means something else now (see NodeMemo).
    features::bumpDataEpoch();
    return std::shared_ptr<const Features>(new Features(std::move(impl)));
}

Features::Features(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Features::~Features() = default;

const std::vector<std::string>& Features::placedFeatureNames() const { return impl_->placedNames; }
const std::vector<std::string>& Features::unsupportedFeatureNames() const { return impl_->unsupportedNames; }

void Features::decorate(Chunk& chunk, int chunkX, int chunkZ, const worldgen::ChunkExtras& extras, std::vector<StepReport>* report) const {
    decorateFiltered(chunk, chunkX, chunkZ, extras, report, nullptr);
}

void Features::decorateOnly(Chunk& chunk, int chunkX, int chunkZ, const worldgen::ChunkExtras& extras, std::string_view configuredType) const {
    const std::string filter(configuredType);
    decorateFiltered(chunk, chunkX, chunkZ, extras, nullptr, &filter);
}

namespace {

// The biomes a chunk decorates with, from its own generated biome map.
std::vector<worldgen::BiomeId> ownBiomes(const worldgen::ChunkExtras& extras) {
    std::vector<worldgen::BiomeId> biomes;
    for (const std::uint8_t id : extras.biomes.ids) {
        if (std::find(biomes.begin(), biomes.end(), static_cast<worldgen::BiomeId>(id)) == biomes.end()) biomes.push_back(static_cast<worldgen::BiomeId>(id));
    }
    return biomes;
}

// A neighbour chunk's three biomes (the middle column at three heights, see decorateFiltered). Finding them costs a whole
// density column for the surface height, and the same neighbour is asked for by the eight chunks around it, so the answer
// is kept per generator and chunk on this thread: the decoration is a pure function of the seed and the position, so the
// cache cannot go stale, and the biomes a chunk decorates with are the same wherever they are asked for.
// (Tried and left out: the chunk's exact set, from all 1536 quart cells of its biome map. It is what the game lists -- and
//  what the guess gets wrong when a cave biome sits in the middle of the chunk -- but it is 1536 climate evaluations for
// every chunk that arrives, and on a 9 x 9 chunk rectangle around chunk -22,16 it moved the match by 0.00 points in both
// directions. Not worth a slow decoration until something shows it matters.)
const std::vector<worldgen::BiomeId>& neighbourBiomes(const Features::Impl& impl, int cx, int cz) {
    struct Entry {
        const Features::Impl* owner;
        int cx, cz;
        std::vector<worldgen::BiomeId> biomes;
    };
    // (a thread_local pointer: MinGW emulates thread-local storage and runs a thread_local constructor on one thread
    // only, so a plain vector here is garbage on every other decoration worker -- see density.cpp threadEvaluator)
    static thread_local std::vector<Entry>* cachePtr = nullptr;
    if (cachePtr == nullptr) cachePtr = new std::vector<Entry>();
    std::vector<Entry>& cache = *cachePtr;
    for (const Entry& entry : cache) {
        if (entry.owner == &impl && entry.cx == cx && entry.cz == cz) return entry.biomes;
    }
    if (cache.size() >= 1024) cache.clear();  // (a long journey: the oldest answers go)
    const int midX = cx * 16 + 8, midZ = cz * 16 + 8;
    const int surface = features::surfaceColumnHeight(*impl.generator, midX, midZ) - 1;
    Entry entry{&impl, cx, cz, {}};
    for (int y : {kMinY + 8, surface, surface + 40}) {
        const worldgen::BiomeId id = impl.generator->biomeAt(midX, y, midZ);
        if (std::find(entry.biomes.begin(), entry.biomes.end(), id) == entry.biomes.end()) entry.biomes.push_back(id);
    }
    cache.push_back(std::move(entry));
    return cache.back().biomes;
}

}  // namespace

// One chunk's features, run once: its own decoration seed, its own biomes, from its own corner, into `world` (the nine
// chunks around it for decorateOnce, the one chunk for the old path). Both paths share this, so the two cannot drift.
namespace {

struct PassTarget {
    int cx = 0, cz = 0;                             // the chunk whose features these are
    const std::vector<worldgen::BiomeId>* biomes = nullptr;
    bool own = true;                                // its writes are the ones the report counts and FALCON_FEATURE_TRACE shows
    bool nearOnly = false;                          // (the old path: only the origins near `targetX, targetZ`)
    int targetX = 0, targetZ = 0;
};

void runFeaturePass(const Features::Impl& impl, features::FeatureWorld& world, const PassTarget& pass, const std::string* configuredType,
                    std::vector<Features::StepReport>* report) {
    features::DecorationRandom random(0);  // (the initial seed is overwritten by setDecorationSeed below)
    features::Context context{world, random, *impl.generator, *impl.registry, *impl.support, *impl.tags, impl};
    context.bounds = impl.bounds;
    context.nearOnly = pass.nearOnly;
    context.targetX = pass.targetX;
    context.targetZ = pass.targetZ;
    const std::int64_t decorationSeed = random.setDecorationSeed(impl.generator->seed(), pass.cx * 16, pass.cz * 16);
    const std::vector<worldgen::BiomeId>& biomes = *pass.biomes;
    const bool traceBiomes = features::featureProbes().biomeTrace;
    if (traceBiomes && pass.own) {
        std::string names;
        for (worldgen::BiomeId biome : biomes) names += impl.generator->biomes().name(biome) + std::string(" ");
        std::fprintf(stderr, "[biomes] chunk %d,%d: %s\n", pass.cx, pass.cz, names.c_str());
    }
    for (int step = 0; step < Features::kSteps; ++step) {
        std::vector<std::int32_t> sortedPositions;
        for (worldgen::BiomeId biome : biomes) {
            if (biome >= impl.generator->biomes().size()) continue;
            const Features::Impl::BiomeStep& range =
                impl.biomeSteps[static_cast<std::size_t>(biome) * static_cast<std::size_t>(Features::kSteps) + static_cast<std::size_t>(step)];
            for (std::uint32_t i = 0; i < range.count; ++i) {
                const std::int32_t placedIndex = impl.biomeFeatures[range.first + i];
                const auto& index = impl.stepIndex[static_cast<std::size_t>(step)];
                const auto it = index.find(placedIndex);
                if (it != index.end()) sortedPositions.push_back(it->second);
            }
        }
        std::sort(sortedPositions.begin(), sortedPositions.end());
        sortedPositions.erase(std::unique(sortedPositions.begin(), sortedPositions.end()), sortedPositions.end());
        if (report != nullptr && pass.own) report->push_back(Features::StepReport{step, static_cast<int>(sortedPositions.size()), 0});
        for (const std::int32_t sortedPosition : sortedPositions) {
            const std::int32_t placedIndex = impl.stepFeatures[static_cast<std::size_t>(step)][static_cast<std::size_t>(sortedPosition)];
            if (static_cast<std::size_t>(placedIndex) >= impl.placed.size() || !impl.placed[static_cast<std::size_t>(placedIndex)].supported) continue;
            if (configuredType != nullptr && impl.configuredOf(impl.placed[static_cast<std::size_t>(placedIndex)]).type != *configuredType) continue;
            // FALCON_FEATURE_INDEX=<part of a placed feature's id>=<n>: place that feature as if its sorted position
            // in this step were n. A measurement tool for the one thing about FeatureSorter that cannot be read out
            // of the data (the order it gives the features of a step): the game's own chunk then says which n it used.
            std::int32_t featureIndex = sortedPosition;
            if (const char* forced = std::getenv("FALCON_FEATURE_INDEX")) {
                const std::string want(forced);
                const std::size_t eq = want.rfind('=');
                if (eq != std::string::npos && impl.placed[static_cast<std::size_t>(placedIndex)].id.find(want.substr(0, eq)) != std::string::npos) {
                    featureIndex = static_cast<std::int32_t>(std::atoi(want.c_str() + eq + 1));
                }
            }
            random.setFeatureSeed(decorationSeed, featureIndex, step);
            // The feature is placed from the corner of the chunk it belongs to (the pass's), not from the corner of the
            // chunk being finished: a neighbour's tree stands where the neighbour puts it. Running it from the other
            // corner instead would grow a second, third ... copy of every feature there.
            // (the origin's y is the dimension's own bottom: every feature of this data sets its y through a
            // heightmap or a height range, so only a feature without one would read it)
            const int changedBefore = world.changes();
            const bool placed = impl.place(placedIndex, context, pass.cx * 16, impl.bounds.minY, pass.cz * 16);
            const int placedBlocks = world.changes() - changedBefore;
            if (report != nullptr && pass.own) report->back().placed += placed ? 1 : 0;
            // FALCON_FEATURE_TRACE=1: every placed feature of the chunk that is being decorated, whether it wrote
            // anything, and how many blocks it wrote. The line a disagreement with the game's decoration is read
            // from first.
            static const bool trace = features::featureProbes().trace;
            static const bool traceAll = features::featureProbes().traceAll;  // (every pass, not only this chunk's own)
            if (trace && (pass.own || traceAll)) {
                std::fprintf(stderr, "[features] pass %d,%d into chunk %d,%d step %2d index %3d %-42s %s (%d blocks)\n", pass.cx, pass.cz, pass.targetX / 16,
                             pass.targetZ / 16, step, sortedPosition, impl.placed[static_cast<std::size_t>(placedIndex)].id.c_str(), placed ? "placed" : "-", placedBlocks);
            }
        }
    }
}

}  // namespace

void Features::decorateOnce(const Nine& nine, int chunkX, int chunkZ, std::vector<Write>& writes, std::vector<StepReport>* report) const {
    const Impl& impl = *impl_;
    features::FeatureWorld world(nine, chunkX, chunkZ, *impl.generator, *impl.registry, *impl.tags, &writes);
    const worldgen::ChunkExtras* extras = nine.extras[Nine::index(0, 0)];
    if (extras == nullptr) return;
    // The chunk's own biomes, and no margin: this pass is the game's, it writes into the whole window, so every feature of
    // the chunk runs and every block it writes is kept (features.hpp).
    const std::vector<worldgen::BiomeId> biomes = ownBiomes(*extras);
    runFeaturePass(impl, world, PassTarget{chunkX, chunkZ, &biomes, true, false, chunkX * 16, chunkZ * 16}, nullptr, report);
}

void Features::decorateFiltered(Chunk& chunk, int chunkX, int chunkZ, const worldgen::ChunkExtras& extras, std::vector<StepReport>* report,
                                const std::string* configuredType) const {
    const Impl& impl = *impl_;
    // The old path: the world of this chunk alone (nothing of the neighbours is read or written), decorated by running the
    // features of the nine chunks around it and keeping the part of them that lands here.
    Nine nine;
    nine.chunks[Nine::index(0, 0)] = &chunk;
    nine.extras[Nine::index(0, 0)] = &extras;
    features::FeatureWorld world(nine, chunkX, chunkZ, *impl.generator, *impl.registry, *impl.tags, nullptr);
    // (the neighbour pass is what keeps a tree of the next chunk from being cut off at the border; it can be turned off
    // to measure what it costs)
    bool border = true;
    if (const char* env = std::getenv("FALCON_FEATURE_BORDER")) border = std::atoi(env) != 0;
    for (int dz = -1; dz <= 1; ++dz) {
        for (int dx = -1; dx <= 1; ++dx) {
            if ((dx != 0 || dz != 0) && !border) continue;
            const int cx = chunkX + dx, cz = chunkZ + dz;
            const bool own = dx == 0 && dz == 0;
            // The biomes whose features this chunk asks for: its own 3 x 3 neighbourhood's (the game collects every biome
            // of the 3 x 3 chunks and filters each position by the biome there). This chunk's own cells are exact; a
            // neighbour's come from the biome at its middle, which is the small approximation this port makes.
            const std::vector<worldgen::BiomeId> biomes = own ? ownBiomes(extras) : neighbourBiomes(impl, cx, cz);
            runFeaturePass(impl, world, PassTarget{cx, cz, &biomes, own, !own, chunkX * 16, chunkZ * 16}, configuredType, report);
        }
    }
    world.writeBack(chunk);
}

bool Features::treeFacts(worldgen::BiomeId biome, int& kind, int kinds[3], float& perChunk) const {
    const Impl& impl = *impl_;
    if (biome >= impl.treeFacts.size() || biome >= impl.generator->biomes().size()) return false;
    // What the biome's own feature lists say: the tree placed feature with the most trees a chunk (the data sends its
    // trees through a random_selector, so the kinds come from the selector's features and the count from the placed
    // feature's `count`).
    double bestPerChunk = 0.0;
    int bestKind = 0;
    int bestKinds[3] = {0, 0, 0};
    for (int step = 0; step < kSteps; ++step) {
        const Impl::BiomeStep& range = impl.biomeSteps[static_cast<std::size_t>(biome) * static_cast<std::size_t>(kSteps) + static_cast<std::size_t>(step)];
        for (std::uint32_t i = 0; i < range.count; ++i) {
            const features::PlacedFeature& placed = impl.placed[static_cast<std::size_t>(impl.biomeFeatures[range.first + i])];
            double count = 0.0;
            for (const features::Modifier& modifier : placed.placement) {
                if (modifier.kind == features::Modifier::Kind::Count) count = modifier.count.mean();
            }
            if (count <= bestPerChunk) continue;
            // The kinds of the trees it names (through a selector, one level deep).
            int found[3] = {0, 0, 0};
            int foundCount = 0;
            const auto collect = [&](const features::ConfiguredFeature& configured) {
                const auto& doc = *configured.doc;
                const auto read = [&](const std::string& id) {
                    const auto it = std::find_if(impl.configured.begin(), impl.configured.end(), [&id](const features::ConfiguredFeature& c) { return c.id == id; });
                    if (it == impl.configured.end() || foundCount >= 3) return;
                    if (it->type == "minecraft:tree") {
                        const auto provider = it->doc->find("trunk_provider");
                        if (provider == it->doc->end()) return;
                        const std::string name = provider->is_string() ? provider->get<std::string>() : provider->value("id", std::string());
                        found[foundCount++] = features::treeKindOf(name);
                    }
                };
                if (configured.type == "minecraft:tree") {
                    read(configured.id);
                    return;
                }
                if (configured.type == "minecraft:random_selector" || configured.type == "minecraft:weighted_random_selector" ||
                    configured.type == "minecraft:simple_random_selector" || configured.type == "minecraft:sequence") {
                    const auto features = doc.find("features");
                    if (features != doc.end() && features->is_array()) {
                        for (const auto& entry : *features) {
                            if (entry.is_string()) read(features::withNamespace(entry.get<std::string>()));
                            else if (entry.is_object()) {
                                if (entry.contains("feature")) {
                                    const auto& f = entry["feature"];
                                    if (f.is_string()) read(features::withNamespace(f.get<std::string>()));
                                    else if (f.is_object() && f.contains("feature") && f["feature"].is_string()) read(features::withNamespace(f["feature"].get<std::string>()));
                                }
                            }
                        }
                    }
                    if (doc.contains("default")) {
                        const auto& f = doc["default"];
                        if (f.is_string()) read(features::withNamespace(f.get<std::string>()));
                        else if (f.is_object() && f.contains("feature") && f["feature"].is_string()) read(features::withNamespace(f["feature"].get<std::string>()));
                    }
                }
            };
            collect(impl.configuredOf(placed));
            if (foundCount == 0) continue;
            bestPerChunk = count;
            bestKind = found[0];
            for (int k = 0; k < 3; ++k) bestKinds[k] = found[k];
        }
    }
    if (bestKind == 0) return false;
    kind = bestKind;
    for (int k = 0; k < 3; ++k) kinds[k] = bestKinds[k];
    perChunk = static_cast<float>(std::max(0.0, bestPerChunk));
    return true;
}

namespace features {

Block stateOf(const nlohmann::json& entry, const BlockRegistry& registry, DecorationRandom& random) {
    return stateFromJson(entry, registry, random);
}

// RuleBasedStateProvider.getOptionalState: the first rule whose predicate holds gives its state (or nothing, and the
// next rule is tried); with no rule left, the fallback (or nothing at all). Only a caller that can write nothing needs
// this: the basalt pillars' caps are basalt over the rock and nothing over the air.
bool stateOptional(Context& context, const nlohmann::json& entry, int x, int y, int z, Block& out) {
    if (entry.is_object() && entry.value("type", std::string()) == "minecraft:rule_based") {
        const auto rules = entry.find("rules");
        if (rules != entry.end() && rules->is_array()) {
            for (const auto& rule : *rules) {
                const auto ifTrue = rule.find("if_true");
                const auto then = rule.find("then");
                if (ifTrue == rule.end() || then == rule.end()) continue;
                BlockPredicate predicate = parsePredicate(*ifTrue, context.bounds);
                resolvePredicateStates(predicate, context.registry);
                if (!testPredicate(predicate, context, x, y, z)) continue;
                if (stateOptional(context, *then, x, y, z, out)) return true;
            }
        }
        const auto fallback = entry.find("fallback");
        if (fallback != entry.end()) return stateOptional(context, *fallback, x, y, z, out);
        return false;
    }
    out = stateFromJson(entry, context.registry, context.random);
    return true;
}

int treeKindOf(std::string_view blockName) {
    std::string name(blockName);
    if (name.rfind("minecraft:", 0) == 0) name.erase(0, 10);
    if (name == "oak_log") return 1;
    if (name == "birch_log") return 2;
    if (name == "spruce_log") return 3;
    if (name == "acacia_log") return 4;
    if (name == "jungle_log") return 5;
    if (name == "cherry_log") return 6;
    if (name == "dark_oak_log" || name == "pale_oak_log") return 7;
    // The trees the LODs have no kind for (mangrove, poplar) are drawn as the commonest broadleaf: their crowns are
    // round and green, which is what a distant forest shows.
    if (name == "mangrove_log" || name == "poplar_log") return 1;
    return 0;
}

}  // namespace features

}  // namespace falcon

namespace falcon {
// (the members of Features::Impl are written in the namespace of the class, with the model of features:: in reach)
using namespace falcon::features;

bool Features::Impl::place(int placedIndex, Context& context, int x, int y, int z) const {
    if (placedIndex < 0 || static_cast<std::size_t>(placedIndex) >= placed.size()) return false;
    const PlacedFeature& feature = placed[static_cast<std::size_t>(placedIndex)];
    // A selector places a placed feature from inside another one; when it returns, the enclosing feature is the one its
    // own modifiers belong to again. The game keeps them apart this way (PlacedFeature.place for the nested one, and the
    // biome filter of the enclosing one still asks about the ENCLOSING feature): a stale `placed` here made every tree
    // after the first in a pass fail the biome filter, because the nested tree's feature is listed in no biome.
    const PlacedFeature* const outerPlaced = context.placed;
    const std::int32_t outerIndex = context.placedIndex;
    struct Restore {
        Context& context;
        const PlacedFeature* placed;
        std::int32_t index;
        ~Restore() {
            context.placed = placed;
            context.placedIndex = index;
        }
    } restore{context, outerPlaced, outerIndex};
    context.placed = &feature;
    context.placedIndex = placedIndex;
    const ConfiguredFeature& shape = configuredOf(feature);
    if (!feature.supported || !shape.supported) return false;
    const Pos origin{x, y, z};

    bool any = false;
    // FeaturePlacer.place: one modifier after the other, depth first, positions in the order they are emitted.
    std::function<void(std::size_t, Pos)> run = [&](std::size_t index, Pos pos) {
        if (index >= feature.placement.size()) {
            if (!context.nearTarget(pos.x, pos.z)) return;
            if (placeConfigured(context, shape, pos.x, pos.y, pos.z)) any = true;
            return;
        }
        std::vector<Pos> next;
        emit(context, feature.placement[index], pos, next);
        for (const Pos& p : next) run(index + 1, p);
    };
    run(0, origin);
    return any;
}

std::int32_t Features::Impl::indexOf(std::string_view id) const {
    const auto it = placedId.find(id);
    return it == placedId.end() ? -1 : it->second;
}

bool Features::Impl::placeByName(std::string_view id, Context& context, int x, int y, int z) const {
    const std::int32_t index = indexOf(id);
    if (index < 0) return false;
    return place(index, context, x, y, z);
}


}  // namespace falcon
