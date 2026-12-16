#include "falcon/worldgen/structure_place.hpp"

#include "falcon/util/log.hpp"
#include "falcon/world/block_tags.hpp"
#include "falcon/worldgen/java_random.hpp"

#include <filesystem>
#include <fstream>
#include <mutex>
#include <unordered_map>

namespace falcon::worldgen {
namespace {

namespace fs = std::filesystem;

std::string withoutNamespace(const std::string& id) { return id.rfind("minecraft:", 0) == 0 ? id.substr(10) : id; }

std::mutex& libraryMutex() {
    static std::mutex mutex;
    return mutex;
}

std::unordered_map<std::string, std::unique_ptr<TemplateLibrary>>& libraryMap() {
    static std::unordered_map<std::string, std::unique_ptr<TemplateLibrary>> map;
    return map;
}

std::mutex& cacheMutex() {
    static std::mutex mutex;
    return mutex;
}

std::unordered_map<std::string, std::shared_ptr<const StructureTemplate>>& fileCache() {
    static std::unordered_map<std::string, std::shared_ptr<const StructureTemplate>> cache;
    return cache;
}

}  // namespace

std::shared_ptr<const StructureTemplate> TemplateLibrary::get(const std::string& id) const {
    const std::string key = dataRoot_ + '\n' + withoutNamespace(id);
    {
        std::lock_guard<std::mutex> lock(cacheMutex());
        const auto it = fileCache().find(key);
        if (it != fileCache().end()) return it->second;
    }
    auto read = StructureTemplate::readFile(dataRoot_, "structure/" + withoutNamespace(id) + ".nbt");
    std::shared_ptr<const StructureTemplate> templ;
    if (read && !read->empty()) templ = std::make_shared<const StructureTemplate>(std::move(*read));
    std::lock_guard<std::mutex> lock(cacheMutex());
    fileCache().emplace(key, templ);
    return templ;
}

TemplateLibrary& templateLibrary(const std::string& dataRoot) {
    std::lock_guard<std::mutex> lock(libraryMutex());
    std::unique_ptr<TemplateLibrary>& slot = libraryMap()[dataRoot];
    if (!slot) slot = std::make_unique<TemplateLibrary>(dataRoot);
    return *slot;
}

// ---- processors -------------------------------------------------------------------------------------------------------------

namespace {

TemplateProcessors::Step readProcessor(const nlohmann::json& processor, const BlockRegistry& registry) {
    TemplateProcessors::Step step;
    const std::string type = withoutNamespace(processor.value("processor_type", std::string{}));
    if (type == "block_rot") {
        step.kind = TemplateProcessors::Step::Kind::BlockRot;
        step.integrity = processor.value("integrity", 1.0f);
        return step;
    }
    if (type == "protected_blocks") {
        step.kind = TemplateProcessors::Step::Kind::ProtectedBlocks;
        step.protectedTag = processor.value("value", std::string{});
        return step;
    }
    step.kind = TemplateProcessors::Step::Kind::RuleList;
    if (type != "rule") {
        static std::mutex notedMutex;
        static std::unordered_map<std::string, bool> noted;
        bool first = false;
        {
            std::lock_guard<std::mutex> lock(notedMutex);
            first = noted.emplace(type, true).second;
        }
        if (first) falcon::log::line("structure templates: the %s processor is not ported\n", type.c_str());
        return step;
    }
    for (const nlohmann::json& ruleJson : processor.value("rules", nlohmann::json::array())) {
        TemplateProcessors::Rule rule;
        const nlohmann::json predicate = ruleJson.value("input_predicate", nlohmann::json::object());
        const std::string predicateType = withoutNamespace(predicate.value("predicate_type", std::string{}));
        if (predicateType == "block_match") {
            rule.input = TemplateProcessors::Rule::Input::BlockMatch;
            rule.inputBlock = withoutNamespace(predicate.value("block", std::string{}));
        } else if (predicateType == "random_block_match") {
            rule.input = TemplateProcessors::Rule::Input::RandomBlockMatch;
            rule.inputBlock = withoutNamespace(predicate.value("block", std::string{}));
            rule.probability = predicate.value("probability", 1.0f);
        } else if (predicateType != "always_true") {
            continue;  // (a predicate this port does not know: the rule never matches)
        }
        const nlohmann::json locationPredicate = ruleJson.value("location_predicate", nlohmann::json::object());
        const std::string locationType = withoutNamespace(locationPredicate.value("predicate_type", std::string{}));
        if (locationType == "block_match") {
            rule.locationBlock = withoutNamespace(locationPredicate.value("block", std::string{}));
        } else if (locationType != "always_true") {
            continue;
        }
        if (!ruleJson.contains("output_state")) continue;
        const nlohmann::json& output = ruleJson["output_state"];
        // (the data writes a plain id or {id, properties}; the second form is turned into the state string the registry speaks)
        if (output.is_object()) {
            std::string text = output.value("id", std::string{});
            const auto properties = output.find("properties");
            if (properties != output.end() && properties->is_object()) {
                text += '[';
                bool first = true;
                for (const auto& [key, value] : properties->items()) {
                    if (!first) text += ',';
                    first = false;
                    text += key + "=" + (value.is_string() ? value.get<std::string>() : value.dump());
                }
                text += ']';
            }
            rule.output = registry.parse(text).value_or(Block::Air);
        } else {
            rule.output = registry.parse(output.get<std::string>()).value_or(Block::Air);
        }
        step.rules.push_back(std::move(rule));
    }
    return step;
}

TemplateProcessors readProcessorList(const nlohmann::json& list, const BlockRegistry& registry) {
    TemplateProcessors out;
    std::vector<nlohmann::json> entries;
    if (list.is_array()) {
        entries.assign(list.begin(), list.end());
    } else if (list.is_object()) {
        entries = list.value("processors", nlohmann::json::array()).get<std::vector<nlohmann::json>>();
    }
    for (const nlohmann::json& processor : entries) out.steps.push_back(readProcessor(processor, registry));
    return out;
}

}  // namespace

TemplateProcessors readProcessorListNamed(const std::string& dataRoot, const std::string& name, const BlockRegistry& registry) {
    TemplateProcessors out;
    const fs::path path = fs::path(dataRoot) / "data" / "minecraft" / "worldgen" / "processor_list" / (withoutNamespace(name) + ".json");
    std::ifstream in(path, std::ios::binary);
    if (!in) return out;
    nlohmann::json doc = nlohmann::json::parse(in, nullptr, false, true);
    if (doc.is_discarded() || !doc.is_object()) return out;
    return readProcessorList(doc, registry);
}

TemplateProcessors readProcessors(const std::string& dataRoot, const nlohmann::json& field, const BlockRegistry& registry) {
    if (field.is_string()) return readProcessorListNamed(dataRoot, field.get<std::string>(), registry);
    return readProcessorList(field, registry);
}

// ---- placing ------------------------------------------------------------------------------------------------------------------

std::array<int, 3> rotateAboutCorner(int x, int y, int z, int rotation) {
    switch (rotation & 3) {
        case 1: return {-z, y, x};   // CLOCKWISE_90
        case 2: return {-x, y, -z};  // CLOCKWISE_180
        case 3: return {z, y, -x};   // COUNTERCLOCKWISE_90
        default: return {x, y, z};
    }
}

std::array<int, 3> zeroPositionOffset(const std::array<int, 3>& size, int rotation) {
    switch (rotation & 3) {
        case 1: return {size[2], 0, 0};
        case 2: return {size[0] - 1, 0, size[2] - 1};
        case 3: return {0, 0, size[0] - 1};
        default: return {0, 0, 0};
    }
}

std::int64_t positionSeed(int x, int y, int z) {
    std::int64_t seed = static_cast<std::int64_t>(static_cast<std::int32_t>(x * 3129871)) ^ (static_cast<std::int64_t>(z) * 116129781LL) ^ static_cast<std::int64_t>(y);
    seed = seed * seed * 42317861LL + seed * 11LL;
    return seed >> 16;
}

// Mirror.FRONT_BACK, which is the mirror the game's structures use: it flips the x axis, so a state's east and west swap and
// a stair's handedness turns over (Mirror.getRotation is a half turn for the blocks that face along that axis).
Block mirrorBlockState(const BlockRegistry& registry, Block state) {
    Block out = state;
    if (const std::string_view facing = registry.get(out, "facing"); facing == "east" || facing == "west") {
        out = registry.with(out, "facing", facing == "east" ? "west" : "east");
    }
    if (const std::string_view shape = registry.get(out, "shape"); !shape.empty()) {
        if (shape == "inner_left") out = registry.with(out, "shape", "inner_right");
        else if (shape == "inner_right") out = registry.with(out, "shape", "inner_left");
        else if (shape == "outer_left") out = registry.with(out, "shape", "outer_right");
        else if (shape == "outer_right") out = registry.with(out, "shape", "outer_left");
    }
    // The four-way blocks (iron bars, walls, fences): the east and west connections swap.
    const std::string_view east = registry.get(out, "east"), west = registry.get(out, "west");
    if (!east.empty() && !west.empty()) {
        out = registry.with(out, "east", std::string(west));
        out = registry.with(out, "west", std::string(east));
    }
    return out;
}

PlacementStats placeTemplate(const StructureTemplate& templ, const TemplateProcessors& processors, const BlockRegistry& registry, const BlockTags* tags, int zeroX,
                             int zeroY, int zeroZ, int rotation, const PlacementTarget& target, int mirror, int palette) {
    PlacementStats stats;
    const int quarter = rotation & 3;
    // StructurePlaceSettings.getRandomPalette: a template with several palettes (a shipwreck's eight woods) places the one the
    // caller drew for this piece.
    const std::vector<std::string>& states = templ.allPalettes.size() > 1 ? templ.allPalettes[static_cast<std::size_t>(palette) % templ.allPalettes.size()] : templ.palette;
    for (const StructureTemplate::Block& block : templ.blocks) {
        // StructureTemplate.transform mirrors the position before it turns it (Mirror.FRONT_BACK: x = -x).
        const int bx = mirror != 0 ? -block.x : block.x;
        const std::array<int, 3> local = rotateAboutCorner(bx, block.y, block.z, quarter);
        const int x = zeroX + local[0], y = zeroY + local[1], z = zeroZ + local[2];
        const std::string& paletteText = states[block.palette];
        // BlockIgnoreProcessor.STRUCTURE_BLOCK: a structure block is never placed.
        if (paletteText.rfind("minecraft:structure_block", 0) == 0) continue;
        Block state = registry.parse(paletteText).value_or(Block::Air);
        if (paletteText.rfind("minecraft:jigsaw", 0) == 0) {
            // JigsawReplacementProcessor: the connector is replaced by its block entity's final_state (air when the file
            // does not write one), and the element's own processors then run on that state.
            state = Block::Air;
            if (block.hasNbt) {
                const std::string finalState = block.nbt.getString("final_state");
                if (!finalState.empty() && finalState != "minecraft:air") state = registry.parse(finalState).value_or(Block::Air);
            }
        }
        bool dropped = false;
        JavaRandom positionDice;  // (made when a rule first needs it: RuleProcessor's RandomSource.create(Mth.getSeed(pos)))
        bool haveDice = false;
        for (const TemplateProcessors::Step& step : processors.steps) {
            if (step.kind == TemplateProcessors::Step::Kind::BlockRot) {
                // BlockRotProcessor draws from settings.getRandom(pos): the feature's own stream when one was set (the
                // fossil sets it), else a random seeded with the block's position (every structure piece).
                const float roll = target.nextFloat ? target.nextFloat() : JavaRandom(positionSeed(x, y, z)).nextFloat();
                if (roll > step.integrity) dropped = true;
            } else if (step.kind == TemplateProcessors::Step::Kind::ProtectedBlocks) {
                if (tags != nullptr && target.existing && !step.protectedTag.empty()) {
                    const Block existing = target.existing(x, y, z);
                    if (tags->contains(step.protectedTag, registry.state(existing).block)) dropped = true;
                }
            } else {
                if (step.rules.empty()) continue;
                if (!haveDice) {
                    positionDice = JavaRandom(positionSeed(x, y, z));
                    haveDice = true;
                }
                const std::string stateName = registry.type(state).name;
                for (const TemplateProcessors::Rule& rule : step.rules) {
                    // ProcessorRule.test: the input predicate first (a random_block_match draws only when the block
                    // matches), then the location predicate -- both share the block's random.
                    if (rule.input != TemplateProcessors::Rule::Input::Any && rule.inputBlock != stateName) continue;
                    if (rule.input == TemplateProcessors::Rule::Input::RandomBlockMatch && !(positionDice.nextFloat() < rule.probability)) continue;
                    if (!rule.locationBlock.empty() && target.existing && rule.locationBlock != registry.type(target.existing(x, y, z)).name) continue;
                    state = rule.output;
                    break;
                }
            }
            if (dropped) break;
        }
        if (dropped) continue;
        // StructurePlaceSettings' processors run on the template's own state; the world state written is the mirrored and
        // turned one (Mirror then Rotation, as the game orders them).
        if (mirror != 0) state = mirrorBlockState(registry, state);
        target.set(x, y, z, rotateBlockState(registry, state, quarter));
        ++stats.placed;
        if (stats.maxX < stats.minX) {
            stats.minX = stats.maxX = x;
            stats.minY = stats.maxY = y;
            stats.minZ = stats.maxZ = z;
        } else {
            stats.minX = std::min(stats.minX, x);
            stats.minY = std::min(stats.minY, y);
            stats.minZ = std::min(stats.minZ, z);
            stats.maxX = std::max(stats.maxX, x);
            stats.maxY = std::max(stats.maxY, y);
            stats.maxZ = std::max(stats.maxZ, z);
        }
    }
    return stats;
}

}  // namespace falcon::worldgen
