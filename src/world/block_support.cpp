#include "falcon/world/block_support.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <iterator>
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
    out->soil_.assign(n, Soil::None);
    out->halfProperty_.assign(n, 0);
    out->partProperty_.assign(n, 0);
    out->torchKind_.assign(n, 0);
    out->bars_.assign(n, 0);
    out->snowLayer_.assign(n, 0);
    out->sugarCane_.assign(n, 0);

    // The class chain of each block: {"name":"minecraft:tall_grass","class":["DoublePlantBlock","VegetationBlock","Block"], ...
    // (a plain scan: the file is 2 MB and this runs when a world opens).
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
        at = classEnd;
        const auto block = registry.findBlock(name);
        if (!block) continue;
        const auto has = [&](const char* cls) { return chain.find(std::string("\"") + cls + "\"") != std::string::npos; };
        // The classes whose canSurvive is "a block of the tag below": the plain plants. (Mushrooms, nether roots, the wither rose,
        // lily pads, stems and the like have rules of their own and are left alone.)
        const bool wither = has("WitherRoseBlock");
        Soil soil = Soil::None;
        if (has("CropBlock")) soil = Soil::Crops;
        else if (has("DryVegetationBlock")) soil = Soil::Dry;
        else if (!wither && (has("DoublePlantBlock") || has("TallGrassBlock") || has("FlowerBlock") || has("SaplingBlock") || has("SweetBerryBushBlock") ||
                             has("FireflyBushBlock"))) soil = Soil::Vegetation;
        out->soil_[static_cast<std::size_t>(*block)] = soil;
        if (has("SugarCaneBlock")) out->sugarCane_[static_cast<std::size_t>(*block)] = 1;
        if (has("SnowLayerBlock")) out->snowLayer_[static_cast<std::size_t>(*block)] = 1;
    }
    for (std::size_t i = 0; i < n; ++i) {
        const std::string& blockName = registry.blocks()[i].name;
        if (blockName.size() >= 5 && blockName.compare(blockName.size() - 5, 5, "torch") == 0) out->torchKind_[i] = blockName.find("wall_torch") != std::string::npos ? 2 : 1;
        if (blockName.find("_bars") != std::string::npos) out->bars_[i] = 1;  // iron and copper bars: their four sides follow what they meet
        for (const BlockProperty& p : registry.blocks()[i].properties) {
            if (p.name == "half" && std::find(p.values.begin(), p.values.end(), "lower") != p.values.end()) out->halfProperty_[i] = 1;
            if (p.name == "part" && std::find(p.values.begin(), p.values.end(), "head") != p.values.end()) out->partProperty_[i] = 1;
        }
    }
    const fs::path tagDir = dir / "data" / "minecraft" / "tags" / "block";
    out->vegetationTag_ = tagBlocks(tagDir, registry, "supports_vegetation");
    out->cropsTag_ = tagBlocks(tagDir, registry, "supports_crops");
    out->dryTag_ = tagBlocks(tagDir, registry, "supports_dry_vegetation");
    out->sugarCaneBelow_ = tagBlocks(tagDir, registry, "supports_sugar_cane");
    out->sugarCaneSide_ = tagBlocks(tagDir, registry, "supports_sugar_cane_adjacently");
    out->cannotSupportSnow_ = tagBlocks(tagDir, registry, "cannot_support_snow_layer");
    out->supportOverrideSnow_ = tagBlocks(tagDir, registry, "support_override_snow_layer");
    return out;
}

bool BlockSupport::isDoubleHalf(Block block) const {
    const int b = registry_->state(block).block;
    return halfProperty_[static_cast<std::size_t>(b)] != 0;
}

bool BlockSupport::isLowerHalf(Block block) const { return isDoubleHalf(block) && registry_->get(block, "half") == "lower"; }

Block BlockSupport::upperHalf(Block lower) const { return registry_->with(lower, "half", "upper"); }

bool BlockSupport::needsSoil(Block block) const {
    return soil_[static_cast<std::size_t>(registry_->state(block).block)] != Soil::None;
}

bool BlockSupport::canSurvive(Block block, int x, int y, int z, const Reader& at) const {
    const std::size_t index = static_cast<std::size_t>(registry_->state(block).block);
    const Soil soil = soil_[index];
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
    if (partProperty_[index] != 0) {  // A bed rests on a block that can hold it
        return isSupport(at(x, y - 1, z));
    }
    if (sugarCane_[index] != 0) {
        // SugarCaneBlock.canSurvive: on #minecraft:supports_sugar_cane (or another sugar cane), or beside water or
        // #minecraft:supports_sugar_cane_adjacently.
        const Block below = at(x, y - 1, z);
        if (sugarCaneBelow_[static_cast<std::size_t>(registry_->state(below).block)] != 0 || registry_->state(below).block == registry_->state(block).block) {
            if (registry_->state(below).block == registry_->state(block).block) return true;
            static constexpr int kSides[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
            for (const auto& d : kSides) {
                const StateInfo& side = registry_->state(at(x + d[0], y - 1, z + d[1]));  // (beside the block it stands on, not beside the cane)
                if (sugarCaneSide_[static_cast<std::size_t>(side.block)] != 0 || side.has(kStateWater)) return true;
            }
            return false;
        }
        return false;
    }
    if (soil == Soil::None) return true;
    const std::size_t under = static_cast<std::size_t>(registry_->state(at(x, y - 1, z)).block);
    switch (soil) {
        case Soil::Vegetation: return vegetationTag_[under] != 0;
        case Soil::Crops: return cropsTag_[under] != 0;
        case Soil::Dry: return dryTag_[under] != 0;
        case Soil::None: break;
    }
    return true;
}

Block BlockSupport::afterNeighborChange(Block block, int x, int y, int z, const Reader& at) const {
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
        return canSurvive(block, x, y, z, at) ? block : commonBlocks().air;
    }
    if (halfProperty_[index] != 0) {
        // DoublePlantBlock.updateShape / DoorBlock.updateShape: each half needs the other one, of the same block.
        const bool lower = registry_->get(block, "half") == "lower";
        const Block other = at(x, y + (lower ? 1 : -1), z);
        if (registry_->state(other).block != registry_->state(block).block || registry_->get(other, "half") == registry_->get(block, "half")) {
            return commonBlocks().air;
        }
        if (lower && soil_[index] != Soil::None && !canSurvive(block, x, y, z, at)) return commonBlocks().air;  // the soil under the lower half
        return block;
    }
    if (bars_[index] != 0) return connectedState(block, x, y, z, at);  // a bar's sides follow what is beside it now
    if (snowLayer_[index] != 0) {
        // SnowLayerBlock.canSurvive: the cell below must not be in cannot_support_snow_layer, and must be in support_override_snow_layer, have a
        // full collision face on top (a full block), or be a snow layer at its full eight layers. Removing the block under a snow layer drops the layer.
        const Block below = at(x, y - 1, z);
        const std::size_t b = static_cast<std::size_t>(registry_->state(below).block);
        const bool cannot = b < cannotSupportSnow_.size() && cannotSupportSnow_[b] != 0;
        const bool override = b < supportOverrideSnow_.size() && supportOverrideSnow_[b] != 0;
        const bool same = b == index;
        int layers = 0;
        if (same) {
            const std::string_view written = registry_->get(below, "layers");
            char buffer[16] = {};
            const std::size_t n = std::min<std::size_t>(written.size(), sizeof(buffer) - 1);
            for (std::size_t i = 0; i < n; ++i) buffer[i] = written[i];
            layers = n == 0 ? 0 : std::atoi(buffer);
        }
        const bool fullBelow = registry_->state(below).has(kStateFullCollision);
        if (cannot || !(override || fullBelow || (same && layers == 8))) return commonBlocks().air;
        return block;
    }
    if ((soil_[index] != Soil::None || torchKind_[index] != 0 || sugarCane_[index] != 0) && !canSurvive(block, x, y, z, at)) return commonBlocks().air;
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
