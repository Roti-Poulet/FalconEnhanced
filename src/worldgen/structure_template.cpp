#include "falcon/worldgen/structure_template.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>

namespace falcon::worldgen {
namespace {

std::int64_t intOf(const NbtTag& list, std::size_t index) {
    return index < list.items.size() && list.items[index].isNumber() ? static_cast<std::int64_t>(list.items[index].integer) : 0;
}

}  // namespace

int StructureTemplate::paletteAt(int x, int y, int z) const {
    for (const Block& block : blocks) {
        if (block.x == x && block.y == y && block.z == z) return static_cast<int>(block.palette);
    }
    return -1;  // (the list holds no air: a position that is not in it is air)
}

std::optional<StructureTemplate> StructureTemplate::read(const std::vector<unsigned char>& bytes) {
    const std::optional<NbtTag> root = parseNbt(bytes);
    if (!root || root->type != NbtTag::Type::Compound) return std::nullopt;
    const NbtTag* size = root->get("size");
    const NbtTag* palette = root->get("palette");
    const NbtTag* palettes = root->get("palettes");
    if (size == nullptr || size->items.size() != 3 || (palette == nullptr && palettes == nullptr)) return std::nullopt;

    StructureTemplate out;
    out.size = {static_cast<int>(intOf(*size, 0)), static_cast<int>(intOf(*size, 1)), static_cast<int>(intOf(*size, 2))};
    // One palette entry: 26.3 writes {id: "minecraft:grass_block", properties: {...}}; older formats wrote
    // {Name, Properties}. Both are read, and the properties become the state string the registry speaks
    // ("minecraft:oak_stairs[facing=east,half=bottom]"), keys in a fixed order so two reads of one file are the same.
    const auto readPalette = [](const NbtTag& list, std::vector<std::string>& into) {
        into.reserve(list.items.size());
        for (const NbtTag& entry : list.items) {
            std::string state = entry.getString("id", entry.getString("Name"));
            const NbtTag* properties = entry.get("properties") != nullptr ? entry.get("properties") : entry.get("Properties");
            if (properties != nullptr && !properties->fields.empty()) {
                std::vector<std::pair<std::string, std::string>> pairs;
                pairs.reserve(properties->fields.size());
                for (const auto& [key, value] : properties->fields) {
                    pairs.emplace_back(key, value.type == NbtTag::Type::String ? value.text : std::to_string(value.integer));
                }
                std::sort(pairs.begin(), pairs.end());
                state += '[';
                for (std::size_t i = 0; i < pairs.size(); ++i) {
                    if (i != 0) state += ',';
                    state += pairs[i].first + "=" + pairs[i].second;
                }
                state += ']';
            }
            into.push_back(std::move(state));
        }
    };
    if (palette != nullptr) readPalette(*palette, out.palette);
    if (palettes != nullptr) {
        for (const NbtTag& one : palettes->items) {
            out.allPalettes.emplace_back();
            readPalette(one, out.allPalettes.back());
        }
        if (out.palette.empty() && !out.allPalettes.empty()) out.palette = out.allPalettes.front();
    }

    const NbtTag* blocks = root->get("blocks");
    if (blocks == nullptr) return out;  // (a piece with nothing in it)
    out.blocks.reserve(blocks->items.size());
    for (const NbtTag& item : blocks->items) {
        const NbtTag* pos = item.get("pos");
        if (pos == nullptr || pos->items.size() != 3) continue;
        Block block;
        block.x = static_cast<std::int16_t>(intOf(*pos, 0));
        block.y = static_cast<std::int16_t>(intOf(*pos, 1));
        block.z = static_cast<std::int16_t>(intOf(*pos, 2));
        block.palette = static_cast<std::uint16_t>(std::max<std::int64_t>(0, item.getInt("state", 0)));
        if (const NbtTag* nbt = item.get("nbt")) {  // a chest's contents, a spawner's, a door's
            block.hasNbt = true;
            block.nbt = *nbt;
        }
        if (block.palette >= out.palette.size()) continue;  // (a file that does not make sense: leave the block out)
        out.blocks.push_back(std::move(block));
    }
    return out;
}

std::optional<StructureTemplate> StructureTemplate::readFile(const std::string& dataRoot, const std::string& relativePath) {
    namespace fs = std::filesystem;
    const fs::path path = fs::path(dataRoot) / "data" / "minecraft" / fs::path(relativePath);
    std::ifstream file(path, std::ios::binary);
    if (!file) return std::nullopt;
    std::vector<unsigned char> bytes;
    file.seekg(0, std::ios::end);
    const std::streamoff length = file.tellg();
    if (length <= 0) return std::nullopt;
    bytes.resize(static_cast<std::size_t>(length));
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) return std::nullopt;
    return read(bytes);
}

}  // namespace falcon::worldgen
