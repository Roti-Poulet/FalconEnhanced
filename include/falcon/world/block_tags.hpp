#pragma once

#include "falcon/world/block_behaviours.hpp"
#include "falcon/world/block_registry.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace falcon {

// The game's block tags (data/minecraft/tags/block/**/*.json), read when first asked for and kept: "which blocks does #minecraft:mineable/pickaxe hold?".
// A tag may name blocks and other tags; both are followed. A block a mod registered answers for itself first: from the tool class and tier it declared in its
// behaviour (BlockBehaviours::modTagAnswer), or from a tag it was put in by define(). Main thread only.
class BlockTags {
public:
    BlockTags(std::filesystem::path tagDirectory, const BlockRegistry& registry, std::shared_ptr<const BlockBehaviours> behaviours = nullptr)
        : dir_(std::move(tagDirectory)), registry_(registry), behaviours_(std::move(behaviours)) {}

    // `tag` is "#minecraft:mineable/pickaxe" (or without the # or the namespace); `blockIndex` an index into BlockRegistry::blocks().
    [[nodiscard]] bool contains(std::string_view tag, std::size_t blockIndex) const;
    // Whether the tag names this block in its own values, rather than holding it through a "#other" entry (or than a mod block answering for its tool class
    // and tier): the game's Holder.getTags answers the tags that list a holder, not the ones it inherits. What "which tags is this in" means.
    [[nodiscard]] bool directContains(std::string_view tag, std::size_t blockIndex) const;
    // Whether there is a tag of this name at all: a file under the tag folder, or one define() made (so a mod's own tag, which is no file, is known once it
    // has been given members). "minecraft:planks", "planks" and "#minecraft:planks" are the same tag here.
    [[nodiscard]] bool hasTag(std::string_view tag) const;
    // Every tag it knows, by the name the folder gives it ("mineable/pickaxe", "logs"), sorted and once each. It walks the tag folder, so it is not a
    // cheap call: it is for the list a mod asks for, not for every tick.
    [[nodiscard]] std::vector<std::string> tagNames() const;
    // Puts blocks into a tag before anything asks for it: a mod's block in "minecraft:mineable/pickaxe", so that the game's own pickaxes are fast on it and it
    // needs one to drop. The tag's own file (if the game has one) is read first and the blocks are added to it; a name the registry does not have is ignored.
    void define(std::string_view tag, const std::vector<std::string>& blocks);

private:
    const std::vector<std::uint8_t>& members(const std::string& tag) const;
    const std::vector<std::uint8_t>& directMembers(const std::string& tag) const;

    std::filesystem::path dir_;
    const BlockRegistry& registry_;
    std::shared_ptr<const BlockBehaviours> behaviours_;  // may be null: only the game's blocks and define() answer
    mutable std::unordered_map<std::string, std::vector<std::uint8_t>> cache_;
    mutable std::unordered_map<std::string, std::vector<std::uint8_t>> directCache_;  // only what a tag's own file names (and what define() added)
};

}  // namespace falcon
