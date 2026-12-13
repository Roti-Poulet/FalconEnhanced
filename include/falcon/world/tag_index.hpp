#pragma once

// The game's tags, asked by name: is this block, item, fluid or entity type in #minecraft:logs, and what is in a tag, and what is a thing in? The four
// folders the game keeps them in (data/minecraft/tags/block, /item, /fluid, /entity_type) are read from the game's own data, never from a table in the
// code; block tags are asked of the session's own BlockTags when one is given, so that a block a mod registered answers with the tags its behaviour gave it.
//
// What a name may look like (the game writes a tag as "#minecraft:logs" when it names one, and an id as "minecraft:oak_log"):
//   tag    "minecraft:logs", "logs", "#minecraft:logs" and "#logs" are one tag; a mod's namespace is kept ("examplemod:gems"), and the files are only the
//          game's own, so a tag of a mod's that no block behaviour defined is unknown;
//   member "minecraft:oak_log" and "oak_log" are one item (a block, a fluid, an entity type); a mod's "examplemod:ruby" keeps its namespace.
// What comes back is always the full name ("minecraft:logs", "minecraft:oak_log"), so a caller never has to guess which form it got.
//
// Every list is cut at kTagListCap and says how many there are in all, so a tag of four thousand members can be paged through into a small buffer instead of
// being written into it whole. A query that names something the game does not have answers a status (UnknownTag, UnknownMember) and never fails.
//
// contains and members follow a "#other" entry (the game flattens a tag where it resolves it, so an oak plank is in #minecraft:logs through #minecraft:planks);
// tagsOf answers what the game's Holder.getTags answers: only the tags that name the member themselves, never the ones it is in through another tag.
//
// Main thread only: the files are read the first time a kind is asked for, and the block enumeration walks the registry.
#include "falcon/world/block_tags.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/recipes.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace falcon {

// The four tag kinds the game loads: the folders of data/minecraft/tags the client reads.
enum class TagKind : std::uint8_t { Block = 0, Item = 1, Fluid = 2, EntityType = 3 };
inline constexpr int kTagKindCount = 4;

// The folder a kind is read from ("block", "item", "fluid", "entity_type").
[[nodiscard]] const char* tagKindName(TagKind kind);
// A kind by the name a mod calls it: "block"/"blocks", "item"/"items", "fluid"/"fluids", "entity_type"/"entity_types"/"entity"/"entitytype". False for
// anything else (the caller answers a status rather than guessing).
[[nodiscard]] bool tagKindOf(std::string_view name, TagKind& out);

// What "is it in this tag?" answered. In is 1 and NotIn is 0, so a host that hands it to a mod as a number needs no table.
enum class TagAnswer : std::int32_t {
    NotIn = 0,
    In = 1,
    UnknownTag = -2,     // the game has no such tag (or that kind's tag files are not in this data folder: see Unavailable)
    UnknownMember = -3,  // no block or item of that name (a fluid or an entity type the client cannot check against a registry answers NotIn)
    Unavailable = -4,    // the game's tag files of that kind are not there to read
};

// What a list question answered.
enum class TagStatus : std::int32_t {
    Ok = 0,             // the tag (or the member) is there: `names` holds as much of it as the cap allowed, `total` all of it
    UnknownTag = -1,
    UnknownMember = -2,
    Unavailable = -3,
};

// The names one call hands out: at most kTagListCap of them. `total` says how many there are in all, so a longer list is paged with `offset`.
inline constexpr std::size_t kTagListCap = 256;
struct TagList {
    std::vector<std::string> names;
    std::size_t total = 0;
    [[nodiscard]] bool truncated() const { return names.size() < total; }
};

class TagIndex {
public:
    // `dataRoot` is the folder that holds `data/` (the same one GameSession reads its data tables from). `blockTags` may be null: the block tags are then
    // read from <dataRoot>/data/minecraft/tags/block like the other three, and a block a mod registered answers only for the tags it is defined into there.
    // The item tags are read here too: the recipe manager's are dropped when it comes from its cache.
    TagIndex(std::filesystem::path dataRoot, const BlockRegistry& blocks, const ItemRegistry& items, const BlockTags* blockTags = nullptr);

    TagIndex(const TagIndex&) = delete;
    TagIndex& operator=(const TagIndex&) = delete;

    // Is `member` in `tag`? The tag is looked for first (so a query with both names wrong says which), then the member.
    [[nodiscard]] TagAnswer contains(TagKind kind, std::string_view tag, std::string_view member) const;
    // The members of a tag, from `offset`, at most kTagListCap of them; `total` is how many the tag has. The names are sorted.
    [[nodiscard]] TagStatus members(TagKind kind, std::string_view tag, TagList& out, std::size_t offset = 0) const;
    // The tags a member is in themselves (the tags that name it, not the ones that hold it through a "#other"), from `offset`, at most kTagListCap of them:
    // "#minecraft:logs" as "minecraft:logs". The names are sorted.
    [[nodiscard]] TagStatus tagsOf(TagKind kind, std::string_view member, TagList& out, std::size_t offset = 0) const;

    // The game's full name of a tag or a member: "minecraft:logs" for "logs", "#minecraft:logs" or "minecraft:logs"; a mod's "examplemod:x" as it is.
    [[nodiscard]] static std::string fullTagName(std::string_view name);
    [[nodiscard]] static std::string fullMemberName(std::string_view name);

private:
    // The block tags the session gave, or this index's own copy of the folder.
    [[nodiscard]] const BlockTags& blockTags() const { return blockTags_ != nullptr ? *blockTags_ : *ownedBlockTags_; }
    // A tag folder whose members are ids rather than registry entries (fluid, entity_type): read at once, then resolved tag by tag so a "#other" can be
    // followed. `available` is false when the folder is not in this data folder, which is what a query answers Unavailable for.
    struct NamedTags {
        bool tried = false;
        bool available = false;
        std::map<std::string, std::vector<std::string>> raw;       // name -> the values as the files give them ("oak_log", "#grove")
        std::map<std::string, std::vector<std::string>> resolved;  // name -> its ids, "#" entries followed and sorted
        std::set<std::string> resolving;                           // only while one tag is being resolved (a file that names itself stops there)
    };
    void load(NamedTags& tags, const char* folder) const;
    [[nodiscard]] const std::vector<std::string>& resolve(NamedTags& tags, const std::string& name) const;
    void ensureItems() const;
    [[nodiscard]] TagStatus blockMembers(std::string_view tag, std::vector<std::string>& out) const;
    [[nodiscard]] TagStatus itemMembers(std::string_view tag, std::vector<std::string>& out) const;

    std::filesystem::path dataRoot_;
    const BlockRegistry& blocks_;
    const ItemRegistry& items_;
    const BlockTags* blockTags_;  // may be null (a standalone index: tests, tools)
    std::unique_ptr<BlockTags> ownedBlockTags_;

    // Read the first time a kind is asked for, and kept.
    mutable bool itemsTried_ = false;
    mutable bool itemsAvailable_ = false;
    mutable ItemTags itemTags_;
    mutable NamedTags fluids_, entities_;
};

}  // namespace falcon
