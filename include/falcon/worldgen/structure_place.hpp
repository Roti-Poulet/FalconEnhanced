#pragma once

// StructureTemplate.placeInWorld, for everything that places the game's own templates: the fossil and `template`
// features (world/feature_structure.cpp) and the jigsaw structures (worldgen/structure_jigsaw_place.cpp).
//
// The rules here are the game's, read off 26.3's StructureTemplate:
//   * a template position is turned about the template's corner (StructureTemplate.transform with Mirror.NONE), and the
//     corner a piece actually gets is its zero position (getZeroPositionWithTransform), which is NOT the corner the
//     position was asked for on a quarter turn;
//   * the processors run on the template's own, unturned state, in the list's order, and only the state that is written
//     is turned (BlockState.rotate);
//   * a rule's random_block_match draws from ONE random seeded with the block's own position (Mth.getSeed), shared by
//     every rule of that processor and advanced only when a rule's input block matches (Java's short-circuit &&);
//   * protected_blocks keeps the world's own block when it is one of the tag's.

#include "falcon/world/block_registry.hpp"
#include "falcon/worldgen/structure_jigsaw.hpp"
#include "falcon/worldgen/structure_template.hpp"

#include <nlohmann/json.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace falcon {
class BlockTags;

namespace worldgen {

// The templates of one data folder, read once. Features and structures run on the chunk workers in parallel, so the cache
// is behind one mutex: a block state is never half-read.
class TemplateLibrary {
public:
    explicit TemplateLibrary(std::string dataRoot) : dataRoot_(std::move(dataRoot)) {}
    // "minecraft:fossil/spine_1" or "fossil/spine_1"; null when the file is missing or empty.
    [[nodiscard]] std::shared_ptr<const StructureTemplate> get(const std::string& id) const;
    [[nodiscard]] const std::string& dataRoot() const { return dataRoot_; }

private:
    std::string dataRoot_;
};

// The one library of a data folder (the features and the structures share it).
TemplateLibrary& templateLibrary(const std::string& dataRoot);

// A structure template's processor list, as far as blocks go (no block entity data).
struct TemplateProcessors {
    struct Rule {
        enum class Input : std::uint8_t { Any, BlockMatch, RandomBlockMatch };
        Input input = Input::Any;
        std::string inputBlock;  // without the namespace
        float probability = 1.0f;
        std::string locationBlock;  // a block_match on the world position; empty means always_true
        Block output = Block::Air;
    };
    struct Step {
        enum class Kind : std::uint8_t { BlockRot, ProtectedBlocks, RuleList };
        Kind kind = Kind::RuleList;
        float integrity = 1.0f;
        std::string protectedTag;
        std::vector<Rule> rules;
    };
    std::vector<Step> steps;
};

// `field` is a processor list by name ("minecraft:fossil_rot") or the list itself written out.
TemplateProcessors readProcessors(const std::string& dataRoot, const nlohmann::json& field, const BlockRegistry& registry);
TemplateProcessors readProcessorListNamed(const std::string& dataRoot, const std::string& name, const BlockRegistry& registry);

// Where a template's blocks go: `set` is called for each surviving block in the template's own order, `existing` answers
// what the world holds there (protected_blocks; may be empty, and then nothing is protected).
struct PlacementTarget {
    std::function<Block(int, int, int)> existing;
    std::function<void(int, int, int, Block)> set;
    // The placement's own random (StructurePlaceSettings.getRandom): a feature hands its stream over, and a block_rot then
    // draws from it as the game's fossil does; a structure has none and the draw is the block's own position seed. Empty
    // when there is no stream.
    std::function<float()> nextFloat;
};
struct PlacementStats {
    int placed = 0;
    int minX = 0, minY = 0, minZ = 0, maxX = -1, maxY = -1, maxZ = -1;
};

// StructureTemplate.placeInWorld's block half: every template block at `zero` (the zero position), turned `rotation`
// quarter turns, through `processors`. The random_arg is not used: a structure's processors draw from the block's own
// position, never from the piece's stream (see the note at the top).
// `mirror` is the game's Mirror as an int (1 = LEFT_RIGHT, 2 = FRONT_BACK, the ordinals' off-by-one is deliberate: 0 is
// Mirror.NONE where the game's NONE is also 0): the position's x is negated before the turn, and a block whose facing names
// the mirrored axis is turned with it (BlockState.mirror). Only the ruined portals use it.
// `palette` picks one of a template's palettes (a shipwreck carries eight, one per wood); a template with one palette ignores it.
PlacementStats placeTemplate(const StructureTemplate& templ, const TemplateProcessors& processors, const BlockRegistry& registry, const BlockTags* tags, int zeroX,
                             int zeroY, int zeroZ, int rotation, const PlacementTarget& target, int mirror = 0, int palette = 0);

// BlockState.mirror(Mirror) for the one mirror the game's structures use: FRONT_BACK, which flips the x axis (a stair's
// facing east becomes west, its left shape a right one, an iron bar's east connection its west one).
[[nodiscard]] Block mirrorBlockState(const BlockRegistry& registry, Block state);

// ---- turning a template ---------------------------------------------------------------------------------------------------
// StructureTemplate.transform(pos, Mirror.NONE, rotation, BlockPos.ZERO): a position turned about the template's corner.
[[nodiscard]] std::array<int, 3> rotateAboutCorner(int x, int y, int z, int rotation);
// StructureTemplate.getZeroPositionWithTransform(pos, Mirror.NONE, rotation) on the template's own (unrotated) size.
[[nodiscard]] std::array<int, 3> zeroPositionOffset(const std::array<int, 3>& ownSize, int rotation);
// Mth.getSeed(Vec3i), the seed a processor's positional random is made from.
[[nodiscard]] std::int64_t positionSeed(int x, int y, int z);

}  // namespace worldgen
}  // namespace falcon
