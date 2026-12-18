#pragma once

// A vanilla structure template: one of the `data/minecraft/structure/**/<name>.nbt` files the game places for its villages,
// temples, shipwrecks and so on. The file is gzip'd NBT with a `size`, a `palette` of block states and a list of `blocks`
// (position, palette index, and optionally the block entity's NBT, a chest's contents for instance). This is the data the
// jigsaw layout of a village is made of, so a village here can be the same village the game builds instead of an imitation.
//
// The templates are read as they are (positions relative to the template's corner, palette entries as the game writes them,
// "minecraft:oak_stairs[facing=east,half=bottom,shape=straight,waterlogged=false]"); turning a palette entry into the
// registry's block state is the caller's job (the registry is not part of worldgen).

#include "falcon/assets/nbt.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace falcon::worldgen {

struct StructureTemplate {
    struct Block {
        std::int16_t x = 0, y = 0, z = 0;  // from the template's own corner
        std::uint16_t palette = 0;         // index into `palette`
        bool hasNbt = false;               // a chest, a spawner, a door's half ... the game keeps its tag here
        NbtTag nbt;
    };

    std::array<int, 3> size{};       // x, y, z in blocks, as the file says
    std::vector<std::string> palette;  // the block state of each entry, exactly as written
    // A template may carry several palettes (a shipwreck's eight woods) and the game picks one per placement from the random
    // seeded with the piece's own position (StructurePlaceSettings.getRandomPalette). Empty when the file has no "palettes"
    // list; `palette` above is then the whole of it.
    std::vector<std::vector<std::string>> allPalettes;
    std::vector<Block> blocks;

    [[nodiscard]] bool empty() const { return blocks.empty() || size[0] <= 0 || size[1] <= 0 || size[2] <= 0; }
    // The palette entry of the block at a template position, or -1 when there is none (air is simply absent from the list).
    [[nodiscard]] int paletteAt(int x, int y, int z) const;

    // Parses one template's bytes (gzip'd or raw NBT, as parseNbt takes them). Nullopt if the file is not a structure
    // template at all; a template with no blocks is returned as it is (an empty piece is legal).
    [[nodiscard]] static std::optional<StructureTemplate> read(const std::vector<unsigned char>& bytes);
    // Reads a template from disk, by its path relative to the game's `data` folder:
    // `structure/village/plains/houses/plains_small_house_1.nbt`.
    [[nodiscard]] static std::optional<StructureTemplate> readFile(const std::string& dataRoot, const std::string& relativePath);
};

}  // namespace falcon::worldgen
