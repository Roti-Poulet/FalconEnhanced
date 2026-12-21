#include "falcon/world/block_support.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>

namespace falcon {

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

std::string stripNamespace(std::string name) {
    if (name.rfind("minecraft:", 0) == 0) name.erase(0, 10);
    return name;
}

// The blocks of a block tag, following `#minecraft:other_tag` references.
void collectTag(const fs::path& tagDir, const BlockRegistry& registry, const std::string& tag, std::vector<std::uint8_t>& out, std::set<std::string>& seen) {
    if (!seen.insert(tag).second) return;
    std::ifstream in(tagDir / (tag + ".json"));
    if (!in) return;
    json doc = json::parse(in, nullptr, /*allow_exceptions=*/false);
    if (!doc.is_object() || !doc.contains("values") || !doc["values"].is_array()) return;
    for (const json& v : doc["values"]) {
        std::string id;
        if (v.is_string()) id = v.get<std::string>();
        else if (v.is_object() && v.contains("id") && v["id"].is_string()) id = v["id"].get<std::string>();
        if (id.empty()) continue;
        if (id[0] == '#') {
            collectTag(tagDir, registry, stripNamespace(id.substr(1)), out, seen);
        } else if (const auto block = registry.findBlock(id)) {
            out[static_cast<std::size_t>(*block)] = 1;
        }
    }
}

std::vector<std::uint8_t> tagBlocks(const fs::path& tagDir, const BlockRegistry& registry, const std::string& tag) {
    std::vector<std::uint8_t> out(registry.blocks().size(), 0);
    std::set<std::string> seen;
    collectTag(tagDir, registry, tag, out, seen);
    return out;
}

// A class chain of block-behaviours.json: has("FlowerBlock") for ["FlowerBlock","VegetationBlock","Block"].
using HasClass = std::function<bool(const char*)>;

}  // namespace

std::shared_ptr<const BlockSupport> BlockSupport::loadFromGameData(const fs::path& dir, const BlockRegistry& registry, std::string& error,
                                                                 std::shared_ptr<const BlockBehaviours> behaviours) {
    std::ifstream in(dir / "block-behaviours.json", std::ios::binary);
    if (!in) {
        error = "block-behaviours.json is not in " + dir.string();
        return nullptr;
    }
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());

    auto out = std::shared_ptr<BlockSupport>(new BlockSupport());
    out->registry_ = &registry;
    out->behaviours_ = std::move(behaviours);
    const std::size_t n = registry.blocks().size();
    out->rule_.assign(n, Rule::None);
    out->supportTag_.assign(n, -1);
    out->doublePlant_.assign(n, 0);
    out->halfProperty_.assign(n, 0);
    out->partProperty_.assign(n, 0);
    out->torchKind_.assign(n, 0);
    out->bars_.assign(n, 0);
    out->snowLayer_.assign(n, 0);

    // Every block tag the rules read, loaded once at the end.
    std::map<std::string, std::int16_t> tagIds;
    std::vector<std::string> tagNames;
    const auto tagIndex = [&](const std::string& name) -> std::int16_t {
        if (name.empty()) return -1;
        const auto [it, inserted] = tagIds.emplace(name, static_cast<std::int16_t>(tagNames.size()));
        if (inserted) tagNames.push_back(name);
        return it->second;
    };

    // The class chain of each block: {"name":"minecraft:tall_grass","class":["DoublePlantBlock","VegetationBlock","Block"], ...
    // (a plain scan: the file is 2 MB and this runs when a world opens). The fields near the class name name the tag a few classes
    // built around (the stems, the nether fungi and roots).
    static const std::string kName = "{\"name\":\"minecraft:";
    std::size_t at = 0;
    while ((at = text.find(kName, at)) != std::string::npos) {
        at += kName.size();
        const std::size_t nameEnd = text.find('"', at);
        if (nameEnd == std::string::npos) break;
        const std::string name = text.substr(at, nameEnd - at);
        const std::size_t classAt = text.find("\"class\":[", nameEnd);
        const std::size_t classEnd = classAt == std::string::npos ? std::string::npos : text.find(']', classAt);
        if (classAt == std::string::npos || classEnd == std::string::npos) break;
        const std::string chain = text.substr(classAt + 9, classEnd - classAt - 9);
        const std::size_t nextAt = text.find(kName, classEnd);
        const std::string_view fields(text.data() + classEnd, (nextAt == std::string::npos ? text.size() : nextAt) - classEnd);
        at = classEnd;
        const auto block = registry.findBlock(name);
        if (!block) continue;
        const auto has = [&](const char* cls) { return chain.find(std::string("\"") + cls + "\"") != std::string::npos; };
        const auto fieldTag = [&](const char* key) -> std::string {
            const std::string needle = std::string("\"") + key + "\":\"#minecraft:";
            const std::size_t p = fields.find(needle);
            if (p == std::string_view::npos) return {};
            const std::size_t begin = p + needle.size();
            const std::size_t end = fields.find('"', begin);
            return end == std::string_view::npos ? std::string() : std::string(fields.substr(begin, end - begin));
        };
        const std::size_t i = static_cast<std::size_t>(*block);
        if (has("DoublePlantBlock")) out->doublePlant_[i] = 1;
        Rule rule = Rule::None;
        std::string tag;
        // The order matters: a subclass names the rule its own class (or the nearest base that overrides mayPlaceOn) has.
        if (has("SugarCaneBlock")) {
            rule = Rule::SugarCane;
            tag = "supports_sugar_cane";
        } else if (has("CactusBlock")) {
            rule = Rule::Cactus;
            tag = "supports_cactus";
        } else if (has("LilyPadBlock")) {
            rule = Rule::LilyPad;
            tag = "supports_lily_pad";
        } else if (has("TallSeagrassBlock")) {
            rule = Rule::TallSeagrass;
            tag = "cannot_support_seagrass";
        } else if (has("SeagrassBlock")) {
            rule = Rule::Seagrass;
            tag = "cannot_support_seagrass";
        } else if (has("SeaPickleBlock")) {
            rule = Rule::SeaPickle;
        } else if (has("BambooSaplingBlock") || has("BambooStalkBlock")) {
            rule = Rule::Tag;
            tag = "supports_bamboo";
        } else if (has("AttachedStemBlock")) {
            rule = Rule::Tag;
            tag = fieldTag("supportBlocks");
        } else if (has("StemBlock")) {
            rule = Rule::Tag;
            tag = fieldTag("stemSupportBlocks");
        } else if (has("PitcherCropBlock") || has("CropBlock")) {
            rule = Rule::Crops;
            tag = "supports_crops";
        } else if (has("SmallDripleafBlock")) {
            rule = Rule::SmallDripleaf;
            tag = "supports_small_dripleaf";
        } else if (has("BigDripleafStemBlock")) {
            rule = Rule::BigDripleafStem;
            tag = "supports_big_dripleaf";
        } else if (has("BigDripleafBlock")) {
            rule = Rule::BigDripleaf;
            tag = "supports_big_dripleaf";
        } else if (has("MangrovePropaguleBlock")) {
            rule = Rule::Mangrove;
            tag = "supports_mangrove_propagule";
        } else if (has("AzaleaBlock")) {
            rule = Rule::Tag;
            tag = "supports_azalea";
        } else if (has("CactusFlowerBlock")) {
            rule = Rule::CactusFlower;
            tag = "support_override_cactus_flower";
        } else if (has("LeafLitterBlock")) {
            rule = Rule::LeafLitter;
        } else if (has("MushroomBlock")) {
            rule = Rule::Mushroom;
            tag = "overrides_mushroom_light_requirement";
        } else if (has("NetherFungusBlock") || has("NetherRootsBlock")) {
            rule = Rule::Tag;
            tag = fieldTag("supportBlocks");
        } else if (has("NetherSproutsBlock")) {
            rule = Rule::Tag;
            tag = "supports_nether_sprouts";
        } else if (has("NetherWartBlock")) {
            rule = Rule::Tag;
            tag = "supports_nether_wart";
        } else if (has("WitherRoseBlock")) {
            rule = Rule::Tag;
            tag = "supports_wither_rose";
        } else if (has("DryVegetationBlock")) {
            rule = Rule::Tag;
            tag = "supports_dry_vegetation";
        } else if (has("VegetationBlock")) {
            rule = Rule::Tag;
            tag = "supports_vegetation";
        }
        out->rule_[i] = rule;
        out->supportTag_[i] = tagIndex(tag);
        if (has("SnowLayerBlock")) out->snowLayer_[i] = 1;
    }
    out->vegetationTag_ = tagIndex("supports_vegetation");
    out->sugarCaneSideTag_ = tagIndex("supports_sugar_cane_adjacently");
    out->hangingMangroveTag_ = tagIndex("supports_hanging_mangrove_propagule");
    out->cannotSupportSnowTag_ = tagIndex("cannot_support_snow_layer");
    out->supportOverrideSnowTag_ = tagIndex("support_override_snow_layer");
    const fs::path tagDir = dir / "data" / "minecraft" / "tags" / "block";
    out->tags_.resize(tagNames.size());
    for (std::size_t i = 0; i < tagNames.size(); ++i) out->tags_[i] = tagBlocks(tagDir, registry, tagNames[i]);
    for (std::size_t i = 0; i < n; ++i) {
        const std::string& blockName = registry.blocks()[i].name;
        if (blockName.size() >= 5 && blockName.compare(blockName.size() - 5, 5, "torch") == 0) out->torchKind_[i] = blockName.find("wall_torch") != std::string::npos ? 2 : 1;
        if (blockName.find("_bars") != std::string::npos) out->bars_[i] = 1;  // iron and copper bars: their four sides follow what they meet
        for (const BlockProperty& p : registry.blocks()[i].properties) {
            if (p.name == "half" && std::find(p.values.begin(), p.values.end(), "lower") != p.values.end()) out->halfProperty_[i] = 1;
            if (p.name == "part" && std::find(p.values.begin(), p.values.end(), "head") != p.values.end()) out->partProperty_[i] = 1;
        }
    }
    return out;
}

bool BlockSupport::isDoubleHalf(Block block) const {
    const int b = registry_->state(block).block;
    return halfProperty_[static_cast<std::size_t>(b)] != 0;
}

bool BlockSupport::isLowerHalf(Block block) const { return isDoubleHalf(block) && registry_->get(block, "half") == "lower"; }

bool BlockSupport::isDoublePlant(Block block) const {
    const std::size_t b = static_cast<std::size_t>(registry_->state(block).block);
    return b < doublePlant_.size() && doublePlant_[b] != 0;
}

Block BlockSupport::upperHalf(Block lower) const { return registry_->with(lower, "half", "upper"); }

bool BlockSupport::needsSoil(Block block) const {
    const std::size_t b = static_cast<std::size_t>(registry_->state(block).block);
    return b < rule_.size() && rule_[b] != Rule::None;
}

bool BlockSupport::canSurvive(Block block, int x, int y, int z, const Reader& at, const LightReader* light) const {
    const std::size_t index = static_cast<std::size_t>(registry_->state(block).block);
    // The upper half of a double block stands on its lower half; everything else on its soil.
    if (halfProperty_[index] != 0 && registry_->get(block, "half") == "upper") {
        const Block below = at(x, y - 1, z);
        return registry_->state(below).block == registry_->state(block).block && registry_->get(below, "half") == "lower";
    }
    if (torchKind_[index] != 0) {  // TorchBlock.canSurvive: a sturdy block below; WallTorchBlock: one behind (opposite to where it faces)
        int dx = 0, dy = 0, dz = 0;
        if (torchKind_[index] == 1) {
            dy = -1;
        } else {
            const std::string_view facing = registry_->get(block, "facing");
            dx = facing == "east" ? -1 : facing == "west" ? 1 : 0;
            dz = facing == "south" ? -1 : facing == "north" ? 1 : 0;
        }
        return isSupport(at(x + dx, y + dy, z + dz));
    }
    if (partProperty_[index] != 0) return isSupport(at(x, y - 1, z));  // a bed rests on a block that can hold it
    const Rule rule = rule_[index];
    if (rule == Rule::None) return true;
    const auto info = [&](int bx, int by, int bz) -> const StateInfo& { return registry_->state(at(bx, by, bz)); };
    const StateInfo& belowInfo = info(x, y - 1, z);
    const std::size_t belowBlock = static_cast<std::size_t>(belowInfo.block);
    const auto inTag = [&](std::int16_t tag, std::size_t b) {
        return tag >= 0 && static_cast<std::size_t>(tag) < tags_.size() && b < tags_[static_cast<std::size_t>(tag)].size() && tags_[static_cast<std::size_t>(tag)][b] != 0;
    };
    // A sturdy top face (isFaceSturdy UP): a full cube (the game's collision shapes of the plants' soils are all full cubes).
    const auto sturdyTop = [&](const StateInfo& s) { return s.has(kStateFullCollision) || s.has(kStateOpaqueCube); };
    const std::int16_t tag = supportTag_[index];
    switch (rule) {
        case Rule::Tag: return inTag(tag, belowBlock);
        case Rule::Crops: {
            if (light != nullptr && *light && (*light)(x, y, z) < 8) return false;  // CropBlock.hasSufficientLight
            return inTag(tag, belowBlock);
        }
        case Rule::CactusFlower: return inTag(tag, belowBlock) || sturdyTop(belowInfo);
        case Rule::LeafLitter: return sturdyTop(belowInfo);
        case Rule::LilyPad: {
            // (possibly a block of the tag below, with no fluid in the lily pad's own cell)
            const StateInfo& here = info(x, y, z);
            const bool fluidHere = here.has(kStateWater) || here.has(kStateLava);
            return (belowInfo.has(kStateWater) || inTag(tag, belowBlock)) && !fluidHere;
        }
        case Rule::Seagrass: return sturdyTop(belowInfo) && !inTag(tag, belowBlock);
        case Rule::TallSeagrass: {
            if (!sturdyTop(belowInfo) || inTag(tag, belowBlock)) return false;
            const StateInfo& here = info(x, y, z);
            return here.has(kStateWater) && here.fluidLevel == 0;  // a full water source
        }
        case Rule::SeaPickle: return belowInfo.has(kStateFullCollision) || belowInfo.has(kStateOpaqueCube);
        case Rule::SugarCane: {
            // SugarCaneBlock.canSurvive: on itself, or on supports_sugar_cane with water or supports_sugar_cane_adjacently beside the block below.
            if (belowInfo.block == static_cast<std::uint16_t>(index)) return true;
            if (!inTag(tag, belowBlock)) return false;
            static constexpr int kSides[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
            for (const auto& d : kSides) {
                const StateInfo& side = info(x + d[0], y - 1, z + d[1]);
                if (side.has(kStateWater) || inTag(sugarCaneSideTag_, static_cast<std::size_t>(side.block))) return true;
            }
            return false;
        }
        case Rule::Cactus: {
            static constexpr int kSides[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
            for (const auto& d : kSides) {
                const StateInfo& side = info(x + d[0], y, z + d[1]);
                if (side.has(kStateFullCollision) || side.has(kStateOpaqueCube) || side.has(kStateLava)) return false;
            }
            const bool belowOk = belowInfo.block == static_cast<std::uint16_t>(index) || inTag(tag, belowBlock);
            return belowOk && !info(x, y + 1, z).has(kStateLiquid);
        }
        case Rule::Mushroom: {
            // MushroomBlock.canSurvive: on overrides_mushroom_light_requirement, or below 13 light on a solid-render block.
            if (inTag(tag, belowBlock)) return true;
            const int brightness = light != nullptr && *light ? (*light)(x, y, z) : 0;
            return brightness < 13 && belowInfo.has(kStateOpaqueCube);
        }
        case Rule::BigDripleaf:
            return rule_[belowBlock] == Rule::BigDripleaf || rule_[belowBlock] == Rule::BigDripleafStem || inTag(tag, belowBlock);
        case Rule::BigDripleafStem: {
            const bool belowOk = rule_[belowBlock] == Rule::BigDripleafStem || inTag(tag, belowBlock);
            const std::size_t aboveBlock = static_cast<std::size_t>(info(x, y + 1, z).block);
            return belowOk && (rule_[aboveBlock] == Rule::BigDripleafStem || rule_[aboveBlock] == Rule::BigDripleaf);
        }
        case Rule::SmallDripleaf: {
            if (inTag(tag, belowBlock)) return true;
            // or in a water source (the cell above the block it stands on) on supports_vegetation
            const StateInfo& here = info(x, y, z);
            return here.has(kStateWater) && here.fluidLevel == 0 && inTag(vegetationTag_, belowBlock);
        }
        case Rule::Mangrove: {
            if (registry_->get(block, "hanging") == "true") {
                const std::size_t aboveBlock = static_cast<std::size_t>(info(x, y + 1, z).block);
                return inTag(hangingMangroveTag_, aboveBlock);
            }
            return inTag(tag, belowBlock);
        }
        case Rule::None: break;
    }
    return true;
}

Block BlockSupport::afterNeighborChange(Block block, int x, int y, int z, const Reader& at, const LightReader* light) const {
    if (registry_->isAir(block)) return block;
    const std::size_t index = static_cast<std::size_t>(registry_->state(block).block);
    if (partProperty_[index] != 0) {
        // The head and the foot of a bed stand beside each other, one block along the way the bed faces.
        const std::string_view facing = registry_->get(block, "facing");
        const int stepX = facing == "east" ? 1 : facing == "west" ? -1 : 0;
        const int stepZ = facing == "south" ? 1 : facing == "north" ? -1 : 0;
        const bool head = registry_->get(block, "part") == "head";
        const Block other = at(x + (head ? -stepX : stepX), y, z + (head ? -stepZ : stepZ));
        if (registry_->state(other).block != registry_->state(block).block || registry_->get(other, "part") == registry_->get(block, "part")) {
            return commonBlocks().air;
        }
        return canSurvive(block, x, y, z, at, light) ? block : commonBlocks().air;
    }
    if (halfProperty_[index] != 0) {
        // DoublePlantBlock.updateShape / DoorBlock.updateShape: each half needs the other one, of the same block; and the lower
        // half of a plant still needs its soil (VegetationBlock.updateShape).
        const bool lower = registry_->get(block, "half") == "lower";
        const Block other = at(x, y + (lower ? 1 : -1), z);
        if (registry_->state(other).block != registry_->state(block).block || registry_->get(other, "half") == registry_->get(block, "half")) {
            return commonBlocks().air;
        }
        if (lower && rule_[index] != Rule::None && !canSurvive(block, x, y, z, at, light)) return commonBlocks().air;
        return block;
    }
    if (bars_[index] != 0) return connectedState(block, x, y, z, at);  // a bar's sides follow what is beside it now
    if (snowLayer_[index] != 0) {
        // SnowLayerBlock.canSurvive: the cell below must not be in cannot_support_snow_layer, and must be in support_override_snow_layer, have a
        // full collision face on top (a full block), or be a snow layer at its full eight layers. Removing the block under a snow layer drops the layer.
        const Block below = at(x, y - 1, z);
        const std::size_t b = static_cast<std::size_t>(registry_->state(below).block);
        const auto inSnowTag = [&](std::int16_t tag) { return tag >= 0 && static_cast<std::size_t>(tag) < tags_.size() && b < tags_[static_cast<std::size_t>(tag)].size() && tags_[static_cast<std::size_t>(tag)][b] != 0; };
        const bool cannot = inSnowTag(cannotSupportSnowTag_);
        const bool override = inSnowTag(supportOverrideSnowTag_);
        const bool same = b == index;
        int layers = 0;
        if (same) {
            const std::string_view written = registry_->get(below, "layers");
            char buffer[16] = {};
            const std::size_t len = std::min<std::size_t>(written.size(), sizeof(buffer) - 1);
            for (std::size_t i = 0; i < len; ++i) buffer[i] = written[i];
            layers = len == 0 ? 0 : std::atoi(buffer);
        }
        const bool fullBelow = registry_->state(below).has(kStateFullCollision);
        if (cannot || !(override || fullBelow || (same && layers == 8))) return commonBlocks().air;
        return block;
    }
    if ((rule_[index] != Rule::None || torchKind_[index] != 0) && !canSurvive(block, x, y, z, at, light)) return commonBlocks().air;
    return block;
}

bool BlockSupport::isTorch(Block block) const { return torchKind_[static_cast<std::size_t>(registry_->state(block).block)] != 0; }

// A full block holds a torch, the other half of a bed and anything hanging under it; a mod block says whether it does (a leaf-like block does not, even
// though it is drawn as a cube). A block of the game's is asked exactly what it was asked before: its full collision box.
bool BlockSupport::isSupport(Block block) const {
    const std::size_t index = static_cast<std::size_t>(registry_->state(block).block);
    if (behaviours_) {
        if (const ModBlockBehaviour* mod = behaviours_->modBlock(static_cast<int>(index)); mod != nullptr) return mod->supportsAttachments;
    }
    return registry_->state(block).has(kStateFullCollision);
}

// A bar reaches for the block beside it when that is another bar or has a solid face there, so a run of them draws joined and a bar
// put against stone meets it; nothing beside it leaves that side open. (Walls are in the same family in the game; Falcon follows the
// bars, whose model is exactly these four sides.)
Block BlockSupport::connectedState(Block block, int x, int y, int z, const Reader& at) const {
    const std::size_t index = static_cast<std::size_t>(registry_->state(block).block);
    if (index >= bars_.size() || bars_[index] == 0) return block;
    static constexpr struct {
        const char* name;
        int dx, dz;
    } kSides[4] = {{"north", 0, -1}, {"south", 0, 1}, {"east", 1, 0}, {"west", -1, 0}};
    Block out = block;
    for (const auto& side : kSides) {
        const StateInfo& neighbour = registry_->state(at(x + side.dx, y, z + side.dz));
        const auto other = static_cast<std::size_t>(neighbour.block);
        const bool joined = other < bars_.size() && bars_[other] != 0;  // (a block id is unsigned: there is no negative one to test for)
        out = registry_->with(out, side.name, (joined || isSupport(at(x + side.dx, y, z + side.dz))) ? "true" : "false");
    }
    return out;
}

}  // namespace falcon
