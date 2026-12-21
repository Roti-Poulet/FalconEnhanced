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

// What keeps a plant in the world, ported block class by block class from the game's own canSurvive / mayPlaceOn (26.3 bytecode):
//   * every VegetationBlock subclass (flowers, wildflowers and petals, grass, ferns, tall flowers and tall grass, saplings,
//     firefly bush, bush, sweet berry bush) stands on a block of `supports_vegetation` unless its class overrides mayPlaceOn:
//     crops and stems on `supports_crops` / their stem tags (and light >= 8 for crops), dead bushes and dry grass on
//     `supports_dry_vegetation`, the wither rose on `supports_wither_rose`, azaleas on `supports_azalea`, the nether plants on
//     their own tags, the mangrove propagule on `supports_mangrove_propagule` (or hanging from `supports_hanging_mangrove_propagule`);
//   * sugar cane on `supports_sugar_cane` with water or `supports_sugar_cane_adjacently` beside the block below (or on itself);
//   * cactus on `supports_cactus` with no solid or lava neighbour and no liquid above; bamboo on `supports_bamboo`;
//   * lily pad on water or `supports_lily_pad` with no fluid above; seagrass on a sturdy floor (not `cannot_support_seagrass`),
//     tall seagrass also in a full water source; sea pickles on a block whose collision reaches its top face;
//   * leaf litter on a sturdy top face; cactus flower on `support_override_cactus_flower` or a sturdy top face;
//   * small dripleaf on `supports_small_dripleaf` or in a water source on `supports_vegetation`; big dripleaf and its stem
//     on each other and `supports_big_dripleaf`;
//   * mushrooms on a solid-render block below 13 light, or anywhere on `overrides_mushroom_light_requirement`;
//   * the two halves of a double-height plant (tall grass, large ferns, sunflowers, lilacs, rose bushes, peonies, pitcher plants,
//     small dripleaf, tall seagrass, doors) need each other.
// The block classes come from the game's `block-behaviours.json`, the tags from `data/minecraft/tags/block`. A block this does not
// know is left alone. A block a mod registered answers for itself whether something may rest on it or hang under it.
class BlockSupport {
public:
    // Null (and `error`) if the game's files are not there. `behaviours` may be null (only the game's blocks answer).
    [[nodiscard]] static std::shared_ptr<const BlockSupport> loadFromGameData(const std::filesystem::path& gameDataDir, const BlockRegistry& registry,
                                                                              std::string& error, std::shared_ptr<const BlockBehaviours> behaviours = nullptr);

    // `block` is a state that is about to be, or is, at (x, y, z); `at(x, y, z)` reads the world. True if it may stay there.
    using Reader = std::function<Block(int, int, int)>;
    // LevelReader.getRawBrightness(pos, 0): the crops and mushrooms ask about the light. Null means it is not known (worldgen),
    // and then the light test is skipped (mushrooms still want their solid block; crops their soil).
    using LightReader = std::function<int(int, int, int)>;
    [[nodiscard]] bool canSurvive(Block block, int x, int y, int z, const Reader& at, const LightReader* light = nullptr) const;
    // The state `block` at (x, y, z) must become when a neighbour changed: itself, or air if it cannot stay any more.
    [[nodiscard]] Block afterNeighborChange(Block block, int x, int y, int z, const Reader& at, const LightReader* light = nullptr) const;
    // A block that is the lower half of a two-block-high block (tall grass, a door ...); its upper half is `upperHalf(block)`.
    [[nodiscard]] bool isLowerHalf(Block block) const;
    [[nodiscard]] Block upperHalf(Block lower) const;
    [[nodiscard]] bool isDoubleHalf(Block block) const;  // lower or upper
    // A block class that places two halves (DoublePlantBlock: tall grass, tall flowers, small dripleaf, tall seagrass, pitcher crop).
    [[nodiscard]] bool isDoublePlant(Block block) const;
    // A plant that needs its soil under it (anything with a rule above).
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
    enum class Rule : std::uint8_t {
        None,            // not a plant rule (left alone)
        Tag,             // the block below must be in tags_[supportTag_]
        Crops,           // light >= 8 and the block below in tags_[supportTag_] (supports_crops)
        CactusFlower,    // below in tags_[supportTag_] or a sturdy top face
        LeafLitter,      // a sturdy top face below
        LilyPad,         // water or tags_[supportTag_] below, and no fluid in its own cell
        Seagrass,        // a sturdy top face below that is not in tags_[supportTag_] (cannot_support_seagrass)
        TallSeagrass,    // seagrass, and a full water source where it stands
        SeaPickle,       // the collision of the block below reaches its top face
        SugarCane,       // on itself; or on tags_[supportTag_] with water or supports_sugar_cane_adjacently beside the block below
        Cactus,          // on itself or tags_[supportTag_], no solid or lava neighbour beside it, no liquid above
        Mushroom,        // below in tags_[supportTag_], or below 13 light on a solid-render block
        BigDripleaf,     // below is big dripleaf or its stem, or in tags_[supportTag_]
        BigDripleafStem, // below is its stem or tags_[supportTag_] and above is the stem or the big dripleaf
        SmallDripleaf,   // below in tags_[supportTag_], or a water source where it stands on supports_vegetation
        Mangrove,        // hanging: above in supports_hanging_mangrove_propagule; else below in tags_[supportTag_]
    };
    const BlockRegistry* registry_ = nullptr;
    std::shared_ptr<const BlockBehaviours> behaviours_;  // may be null: only the game's blocks answer
    std::vector<Rule> rule_;                  // per block index
    std::vector<std::int16_t> supportTag_;    // per block index: index into tags_ (rule Tag/Crops/...), or -1
    std::vector<std::vector<std::uint8_t>> tags_;  // each a block tag, by block index
    std::int16_t vegetationTag_ = -1, sugarCaneSideTag_ = -1, hangingMangroveTag_ = -1, cannotSupportSnowTag_ = -1, supportOverrideSnowTag_ = -1;
    std::vector<std::uint8_t> doublePlant_;   // per block index: 1 if its class chain has DoublePlantBlock
    std::vector<std::uint8_t> halfProperty_;  // per block index: 1 if it has a half = lower/upper
    std::vector<std::uint8_t> partProperty_;  // per block index: 1 if it has a part = head/foot (a bed, whose two halves stand beside each other)
    std::vector<std::uint8_t> torchKind_;     // per block index: 1 a torch standing on the block below, 2 a wall torch hanging on the block behind it
    std::vector<std::uint8_t> bars_;          // per block index: 1 if it is a bars block (its four sides follow its neighbours)
    std::vector<std::uint8_t> snowLayer_;     // per block index: 1 if it is SnowLayerBlock (the snow layer, its layers 1..8)
};

}  // namespace falcon
