// The dispatch table of configured feature types: one line per "minecraft:..." type the game's data can name, routed
// to the file that places it, and the selector types (random_selector, weighted_random_selector,
// simple_random_selector, random_boolean_selector, sequence) that only pick another feature to place. The features
// themselves are one file each (feature_simple.cpp, feature_ores.cpp, ...), declared in feature_kinds_internal.hpp.

#include "feature_kinds_internal.hpp"

#include <algorithm>

namespace falcon {
namespace features {

bool placeConfiguredType(Context& context, std::string_view type, const nlohmann::json& doc, int x, int y, int z) {
    if (type == "minecraft:tree") return placeTree(context, doc, x, y, z);
    if (type == "minecraft:simple_block") return placeSimpleBlock(context, doc, x, y, z);
    if (type == "minecraft:block_column") return placeBlockColumn(context, doc, x, y, z);
    if (type == "minecraft:block_pile") return placeBlockPile(context, doc, x, y, z);
    if (type == "minecraft:disk") return placeDisk(context, doc, x, y, z);
    if (type == "minecraft:spring_feature") return placeSpring(context, doc, x, y, z);
    if (type == "minecraft:huge_brown_mushroom") return placeHugeMushroom(context, doc, x, y, z, false);
    if (type == "minecraft:huge_red_mushroom") return placeHugeMushroom(context, doc, x, y, z, true);
    if (type == "minecraft:block_blob") return placeBlockBlob(context, doc, x, y, z);
    if (type == "minecraft:freeze_top_layer") return placeFreezeTopLayer(context, x >> 4, z >> 4);
    if (type == "minecraft:root_system") return placeRootSystem(context, doc, x, y, z);
    if (type == "minecraft:bamboo") return placeBamboo(context, x, y, z);
    if (type == "minecraft:ore") return placeOre(context, doc, x, y, z);
    if (type == "minecraft:scattered_ore") return placeScatteredOre(context, doc, x, y, z);
    if (type == "minecraft:multiface_growth") return placeMultifaceGrowth(context, doc, x, y, z);
    if (type == "minecraft:speleothem_cluster") return placeSpeleothemCluster(context, doc, x, y, z);
    if (type == "minecraft:speleothem") return placeSpeleothem(context, doc, x, y, z);
    if (type == "minecraft:large_dripstone") return placeLargeDripstone(context, doc, x, y, z);
    if (type == "minecraft:vegetation_patch") return vegetationPatch(context, doc, x, y, z, false);
    if (type == "minecraft:waterlogged_vegetation_patch") return vegetationPatch(context, doc, x, y, z, true);
    if (type == "minecraft:chorus_plant") return placeChorusPlant(context, x, y, z);
    if (type == "minecraft:end_platform") return placeEndPlatform(context, x, y, z);
    if (type == "minecraft:end_gateway") return placeEndGateway(context, x, y, z);
    if (type == "minecraft:end_spike") return placeEndSpike(context, x, z);
    if (type == "minecraft:monster_room") return placeMonsterRoom(context, x, y, z);
    if (type == "minecraft:lake") return placeLake(context, doc, x, y, z);
    if (type == "minecraft:geode") return placeGeode(context, doc, x, y, z);
    if (type == "minecraft:iceberg") return placeIceberg(context, doc, x, y, z);
    if (type == "minecraft:sculk_patch") return placeSculkPatch(context, doc, x, y, z);
    if (type == "minecraft:end_island") return placeEndIsland(context, x, y, z);
    if (type == "minecraft:random_neighbor_spread") return placeRandomNeighborSpread(context, doc, x, y, z);
    if (type == "minecraft:overlay") return placeOverlay(context, doc, x, y, z);
    if (type == "minecraft:single_block_pillar") return placeSingleBlockPillar(context, doc, x, y, z);
    if (type == "minecraft:stepped_column_cluster") return placeSteppedColumnCluster(context, doc, x, y, z);
    if (type == "minecraft:huge_fungus") return placeHugeFungus(context, doc, x, y, z);
    if (type == "minecraft:delta_feature") return placeDelta(context, doc, x, y, z);
    if (type == "minecraft:netherrack_replace_blobs") return placeNetherrackReplaceBlobs(context, doc, x, y, z);
    if (type == "minecraft:projected_random_patchy_square") return placeProjectedRandomPatchySquare(context, doc, x, y, z);
    if (type == "minecraft:no_op") return false;
    if (type == "minecraft:vines") return placeVines(context, x, y, z);
    if (type == "minecraft:blue_ice") return placeBlueIce(context, x, y, z);
    if (type == "minecraft:spike") return placeIceSpike(context, doc, x, y, z);
    if (type == "minecraft:underwater_magma") return placeUnderwaterMagma(context, doc, x, y, z);
    if (type == "minecraft:fossil") return placeFossil(context, doc, x, y, z);
    if (type == "minecraft:template") return placeTemplateFeature(context, doc, x, y, z);
    if (type == "minecraft:fallen_tree") return placeFallenTree(context, doc, x, y, z);
    if (type == "minecraft:random_selector") {
        // RandomSelectorFeature: every entry rolls its own nextFloat and is taken when that roll is under its chance
        // (bytecode: nextFloat, fcmpg, ifge on to the next entry -- not one roll against running totals). The number
        // of draws matters as much as the pick: the chosen tree's own height and radius are drawn from the same
        // source, so the entries before the default still advance it.
        const auto features = doc.find("features");
        if (features != doc.end() && features->is_array()) {
            for (const auto& entry : *features) {
                const float chance = entry.value("chance", 0.0f);
                if (context.random.nextFloat() < chance) {
                    const auto feature = entry.find("feature");
                    return feature != entry.end() && placeInline(context, *feature, x, y, z);
                }
            }
        }
        const auto fallback = doc.find("default");
        return fallback != doc.end() && placeInline(context, *fallback, x, y, z);
    }
    if (type == "minecraft:weighted_random_selector") {
        // WeightedRandomSelectorFeature: WeightedList.getRandom -- one nextInt over the SUM of the weights (a weight-0
        // entry holds no slot in the game's flat selector, so it is never picked), then the entry whose slot it is. An
        // empty list has no selector at all and draws nothing.
        const auto features = doc.find("features");
        if (features == doc.end() || !features->is_array() || features->empty()) return false;
        int total = 0;
        for (const auto& entry : *features) total += entry.value("weight", 1);
        if (total <= 0) return false;
        int pick = context.random.nextInt(total);
        for (const auto& entry : *features) {
            const int weight = entry.value("weight", 1);
            if (pick < weight) {
                const auto data = entry.find("data");
                return data != entry.end() && placeInline(context, *data, x, y, z);
            }
            pick -= weight;
        }
        return false;
    }
    if (type == "minecraft:simple_random_selector") {
        const auto features = doc.find("features");
        if (features == doc.end() || !features->is_array() || features->empty()) return false;
        const std::size_t pick = static_cast<std::size_t>(context.random.nextInt(static_cast<std::int32_t>(features->size())));
        return placeInline(context, (*features)[pick], x, y, z);
    }
    if (type == "minecraft:random_boolean_selector") {
        // RandomBooleanSelectorFeature: one nextBoolean picks the feature (the stream advances even when the pick makes
        // no difference: the entry after it is another tree's height draw).
        const auto feature = doc.find(context.random.nextBoolean() ? "feature_true" : "feature_false");
        return feature != doc.end() && placeInline(context, *feature, x, y, z);
    }
    if (type == "minecraft:sequence") {
        // SequenceFeature: every feature in order, and the first one that places nothing ends the sequence.
        const auto features = doc.find("features");
        if (features == doc.end() || !features->is_array()) return false;
        for (const auto& entry : *features) {
            if (!placeInline(context, entry, x, y, z)) return false;
        }
        return true;
    }
    return false;
}

bool placeConfigured(Context& context, const ConfiguredFeature& feature, int x, int y, int z) {
    if (!feature.supported || !feature.doc) return false;
    return placeConfiguredType(context, feature.type, *feature.doc, x, y, z);
}

}  // namespace features
}  // namespace falcon
