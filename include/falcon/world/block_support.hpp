#pragma once

#include "falcon/world/block_behaviours.hpp"
#include "falcon/world/block_registry.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace falcon {

// What keeps a plant in the world, from the game's own rules (VegetationBlock.canSurvive, DoublePlantBlock.updateShape, DoorBlock):
//   * flowers, grass, ferns, saplings, sweet berry bushes need a block of the tag `supports_vegetation` below them (dirt, grass,
//     podzol, farmland, ...); crops `supports_crops` (farmland); dead bushes and the like `supports_dry_vegetation` (sand, terracotta,
//     dirt);
//   * a block with a `half` of lower/upper (tall grass, large ferns, sunflowers, lilacs, roses, peonies, tall seagrass, doors) is
//     two blocks: when one half is gone the other half goes too.
// The block classes come from the game's `block-behaviours.json`, the tags from `data/minecraft/tags/block`. A block this does not
// know is left alone. A block a mod registered answers for itself whether something may rest on it or hang under it.
class BlockSupport {
public:
    // Null (and `error`) if the game's files are not there. `behaviours` may be null (only the game's blocks answer).
    [[nodiscard]] static std::shared_ptr<const BlockSupport> loadFromGameData(const std::filesystem::path& gameDataDir, const BlockRegistry& registry,
                                                                              std::string& error, std::shared_ptr<const BlockBehaviours> behaviours = nullptr);

    // `block` is a state that is about to be, or is, at (x, y, z); `at(x, y, z)` reads the world. True if it may stay there.
    using Reader = std::function<Block(int, int, int)>;
    [[nodiscard]] bool canSurvive(Block block, int x, int y, int z, const Reader& at) const;
    // The state `block` at (x, y, z) must become when a neighbour changed: itself, or air if it cannot stay any more.
    [[nodiscard]] Block afterNeighborChange(Block block, int x, int y, int z, const Reader& at) const;
    // A block that is the lower half of a two-block-high block (tall grass, a door ...); its upper half is `upperHalf(block)`.
    [[nodiscard]] bool isLowerHalf(Block block) const;
    [[nodiscard]] Block upperHalf(Block lower) const;
    [[nodiscard]] bool isDoubleHalf(Block block) const;  // lower or upper
    // A plant that needs soil under it (flowers, grass, saplings, crops ...).
    [[nodiscard]] bool needsSoil(Block block) const;
    // A torch (standing or on a wall), which needs a full block to rest against.
    [[nodiscard]] bool isTorch(Block block) const;
    // Somewhere something can rest: a torch stands on it and the other half of a bed or a hanging block rests against it. A full block is one, unless a
    // mod block said it cannot hold attachments.
    [[nodiscard]] bool isSupport(Block block) const;
    // A bar block (iron and copper bars): `block` with its north/south/east/west sides set to what they meet — another bar or a
    // block with a solid face — so a run of them draws joined and one beside stone reaches it. Any other block comes back as it is.
    [[nodiscard]] Block connectedState(Block block, int x, int y, int z, const Reader& at) const;

private:
    enum class Soil : std::uint8_t { None, Vegetation, Crops, Dry };
    const BlockRegistry* registry_ = nullptr;
    std::shared_ptr<const BlockBehaviours> behaviours_;  // may be null: only the game's blocks answer
    std::vector<Soil> soil_;                  // per block index
    std::vector<std::uint8_t> halfProperty_;  // per block index: 1 if it has a half = lower/upper
    std::vector<std::uint8_t> partProperty_;  // per block index: 1 if it has a part = head/foot (a bed, whose two halves stand beside each other)
    std::vector<std::uint8_t> torchKind_;     // per block index: 1 a torch standing on the block below, 2 a wall torch hanging on the block behind it
    std::vector<std::uint8_t> bars_;          // per block index: 1 if it is a bars block (its four sides follow its neighbours)
    std::vector<std::uint8_t> sugarCane_;     // per block index: 1 if it is SugarCaneBlock (its own canSurvive: soil or water beside)
    std::vector<std::uint8_t> sugarCaneBelow_, sugarCaneSide_;  // the two block tags its rule reads
    std::vector<std::uint8_t> vegetationTag_, cropsTag_, dryTag_;  // per block index: 1 if the tag holds it
    std::vector<std::uint8_t> snowLayer_;     // per block index: 1 if it is SnowLayerBlock (the snow layer, its layers 1..8)
    std::vector<std::uint8_t> cannotSupportSnow_, supportOverrideSnow_;  // per block index: the two tags SnowLayerBlock.canSurvive reads
};

}  // namespace falcon
