#include "falcon/world/tag_index.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <set>

namespace falcon {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

// The name a tag or a member is kept by: without the "#" the game writes in front of a tag, and without the "minecraft:" the game's own all share. A
// mod's namespace is kept ("examplemod:gems"), because that is what tells one of its tags from another's.
std::string keyOf(std::string_view name) {
    if (!name.empty() && name.front() == '#') name.remove_prefix(1);
    if (name.substr(0, 10) == "minecraft:") name.remove_prefix(10);
    return std::string(name);
}

std::string qualified(std::string_view name) {
    const std::string key = keyOf(name);
    return key.find(':') == std::string::npos ? "minecraft:" + key : key;
}

// The values of a tag file: the strings, and the {"id": ...} objects (the game writes an optional entry that way).
std::vector<std::string> valuesOf(const json& doc) {
    std::vector<std::string> values;
    if (!doc.is_object()) return values;
    const auto list = doc.find("values");
    if (list == doc.end() || !list->is_array()) return values;
    for (const json& entry : *list) {
        if (entry.is_string()) {
            values.push_back(entry.get<std::string>());
        } else if (entry.is_object() && entry.contains("id") && entry["id"].is_string()) {
            values.push_back(entry["id"].get<std::string>());
        }
    }
    return values;
}

void applyWindow(const std::vector<std::string>& all, TagList& out, std::size_t offset) {
    out.names.clear();
    out.total = all.size();
    if (offset >= all.size()) return;
    const std::size_t count = std::min(kTagListCap, all.size() - offset);
    out.names.assign(all.begin() + static_cast<std::ptrdiff_t>(offset), all.begin() + static_cast<std::ptrdiff_t>(offset + count));
}

}  // namespace

const char* tagKindName(TagKind kind) {
    switch (kind) {
        case TagKind::Block: return "block";
        case TagKind::Item: return "item";
        case TagKind::Fluid: return "fluid";
        case TagKind::EntityType: return "entity_type";
    }
    return "";
}

bool tagKindOf(std::string_view name, TagKind& out) {
    if (name == "block" || name == "blocks") out = TagKind::Block;
    else if (name == "item" || name == "items") out = TagKind::Item;
    else if (name == "fluid" || name == "fluids") out = TagKind::Fluid;
    else if (name == "entity_type" || name == "entity_types" || name == "entity" || name == "entitytype") out = TagKind::EntityType;
    else return false;
    return true;
}

std::string TagIndex::fullTagName(std::string_view name) { return qualified(name); }
std::string TagIndex::fullMemberName(std::string_view name) { return qualified(name); }

TagIndex::TagIndex(fs::path dataRoot, const BlockRegistry& blocks, const ItemRegistry& items, const BlockTags* blockTags)
    : dataRoot_(std::move(dataRoot)), blocks_(blocks), items_(items), blockTags_(blockTags) {
    if (blockTags_ == nullptr) ownedBlockTags_ = std::make_unique<BlockTags>(dataRoot_ / "data" / "minecraft" / "tags" / "block", blocks_);
}

void TagIndex::load(NamedTags& tags, const char* folder) const {
    if (tags.tried) return;
    tags.tried = true;
    const fs::path dir = dataRoot_ / "data" / "minecraft" / "tags" / folder;
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return;  // (no such folder: every query of this kind answers Unavailable)
    tags.available = true;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file() || it->path().extension() != ".json") continue;
        std::ifstream in(it->path());
        if (!in) continue;
        const json doc = json::parse(in, nullptr, /*allow_exceptions=*/false);
        std::string name = fs::relative(it->path(), dir, ec).generic_string();
        if (name.size() <= 5) continue;
        name.erase(name.size() - 5);  // ".json"
        std::vector<std::string> values;
        for (const std::string& value : valuesOf(doc)) {
            if (!value.empty() && value.front() == '#') values.push_back("#" + keyOf(value.substr(1)));
            else values.push_back(keyOf(value));
        }
        tags.raw[keyOf(name)] = std::move(values);
    }
    for (const auto& [name, values] : tags.raw) {
        (void)values;
        (void)resolve(tags, name);  // (every tag is resolved now, so a query is a map lookup; a "#" chain is followed here once)
    }
}

const std::vector<std::string>& TagIndex::resolve(NamedTags& tags, const std::string& name) const {
    static const std::vector<std::string> kNone;
    if (const auto done = tags.resolved.find(name); done != tags.resolved.end()) return done->second;
    const auto it = tags.raw.find(name);
    if (it == tags.raw.end() || !tags.resolving.insert(name).second) return kNone;  // (a "#tag" that names itself: the bad file stops there)
    std::vector<std::string> out;
    for (const std::string& entry : it->second) {
        if (entry.size() > 1 && entry.front() == '#') {
            const std::vector<std::string>& nested = resolve(tags, entry.substr(1));
            out.insert(out.end(), nested.begin(), nested.end());
        } else if (!entry.empty() && entry.front() != '#') {
            out.push_back(qualified(entry));
        }
    }
    tags.resolving.erase(name);
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return tags.resolved.emplace(name, std::move(out)).first->second;
}

void TagIndex::ensureItems() const {
    if (itemsTried_) return;
    itemsTried_ = true;
    std::string error;
    itemTags_ = ItemTags::load(dataRoot_, items_, error);
    itemsAvailable_ = error.empty();
}

TagAnswer TagIndex::contains(TagKind kind, std::string_view tag, std::string_view member) const {
    switch (kind) {
        case TagKind::Block: {
            // The tag first, so a bad tag and a bad block are told apart; a mod block answers from its behaviour through BlockTags.
            if (!blockTags().hasTag(tag)) return TagAnswer::UnknownTag;
            const auto block = blocks_.findBlock(member);
            if (!block) return TagAnswer::UnknownMember;
            return blockTags().contains(tag, static_cast<std::size_t>(*block)) ? TagAnswer::In : TagAnswer::NotIn;
        }
        case TagKind::Item: {
            ensureItems();
            if (!itemsAvailable_) return TagAnswer::Unavailable;
            if (!itemTags_.contains(tag)) return TagAnswer::UnknownTag;
            const auto item = items_.find(member);
            if (!item) return TagAnswer::UnknownMember;
            const std::vector<std::uint16_t>& ids = itemTags_.items(tag);
            return std::binary_search(ids.begin(), ids.end(), itemId(*item)) ? TagAnswer::In : TagAnswer::NotIn;
        }
        case TagKind::Fluid:
        case TagKind::EntityType: {
            NamedTags& tags = kind == TagKind::Fluid ? fluids_ : entities_;
            load(tags, kind == TagKind::Fluid ? "fluid" : "entity_type");
            if (!tags.available) return TagAnswer::Unavailable;
            const auto it = tags.resolved.find(keyOf(tag));
            if (it == tags.resolved.end()) return TagAnswer::UnknownTag;
            const std::string wanted = fullMemberName(member);
            return std::find(it->second.begin(), it->second.end(), wanted) != it->second.end() ? TagAnswer::In : TagAnswer::NotIn;
        }
    }
    return TagAnswer::Unavailable;
}

TagStatus TagIndex::blockMembers(std::string_view tag, std::vector<std::string>& out) const {
    if (!blockTags().hasTag(tag)) return TagStatus::UnknownTag;
    const std::vector<BlockType>& types = blocks_.blocks();
    for (std::size_t i = 0; i < types.size(); ++i) {
        if (blockTags().contains(tag, i)) out.push_back(fullMemberName(types[i].name));
    }
    return TagStatus::Ok;
}

TagStatus TagIndex::itemMembers(std::string_view tag, std::vector<std::string>& out) const {
    ensureItems();
    if (!itemsAvailable_) return TagStatus::Unavailable;
    if (!itemTags_.contains(tag)) return TagStatus::UnknownTag;
    for (const std::uint16_t id : itemTags_.items(tag)) {
        out.push_back(fullMemberName(items_.item(static_cast<Item>(id)).name));
    }
    return TagStatus::Ok;
}

TagStatus TagIndex::members(TagKind kind, std::string_view tag, TagList& out, std::size_t offset) const {
    std::vector<std::string> all;
    TagStatus status = TagStatus::Unavailable;
    switch (kind) {
        case TagKind::Block: status = blockMembers(tag, all); break;
        case TagKind::Item: status = itemMembers(tag, all); break;
        case TagKind::Fluid:
        case TagKind::EntityType: {
            NamedTags& tags = kind == TagKind::Fluid ? fluids_ : entities_;
            load(tags, kind == TagKind::Fluid ? "fluid" : "entity_type");
            if (!tags.available) { status = TagStatus::Unavailable; break; }
            const std::vector<std::string>& ids = resolve(tags, keyOf(tag));
            if (tags.raw.find(keyOf(tag)) == tags.raw.end()) { status = TagStatus::UnknownTag; break; }
            all = ids;
            status = TagStatus::Ok;
            break;
        }
    }
    if (status != TagStatus::Ok) {
        out.names.clear();
        out.total = 0;
        return status;
    }
    std::sort(all.begin(), all.end());
    all.erase(std::unique(all.begin(), all.end()), all.end());
    applyWindow(all, out, offset);
    return TagStatus::Ok;
}

TagStatus TagIndex::tagsOf(TagKind kind, std::string_view member, TagList& out, std::size_t offset) const {
    std::vector<std::string> all;
    TagStatus status = TagStatus::Unavailable;
    switch (kind) {
        case TagKind::Block: {
            const auto block = blocks_.findBlock(member);
            if (!block) { status = TagStatus::UnknownMember; break; }
            // What names the block itself (a mod block: its own declared tags), not the tags it is only in through a "#other" entry.
            for (const std::string& name : blockTags().tagNames()) {
                if (blockTags().directContains(name, static_cast<std::size_t>(*block))) all.push_back(fullTagName(name));
            }
            status = TagStatus::Ok;
            break;
        }
        case TagKind::Item: {
            ensureItems();
            if (!itemsAvailable_) { status = TagStatus::Unavailable; break; }
            const auto item = items_.find(member);
            if (!item) { status = TagStatus::UnknownMember; break; }
            for (const std::string& name : itemTags_.directTags(itemId(*item))) all.push_back(fullTagName(name));
            status = TagStatus::Ok;
            break;
        }
        case TagKind::Fluid:
        case TagKind::EntityType: {
            NamedTags& tags = kind == TagKind::Fluid ? fluids_ : entities_;
            load(tags, kind == TagKind::Fluid ? "fluid" : "entity_type");
            if (!tags.available) { status = TagStatus::Unavailable; break; }
            // The tags that name it themselves: entries of the tag's own file, not the ones it is in through "#other".
            const std::string wanted = keyOf(member);
            for (const auto& [name, values] : tags.raw) {
                for (const std::string& entry : values) {
                    if (!entry.empty() && entry.front() == '#') continue;
                    if (entry == wanted) {
                        all.push_back(fullTagName(name));
                        break;
                    }
                }
            }
            status = TagStatus::Ok;
            break;
        }
    }
    if (status != TagStatus::Ok) {
        out.names.clear();
        out.total = 0;
        return status;
    }
    std::sort(all.begin(), all.end());
    all.erase(std::unique(all.begin(), all.end()), all.end());
    applyWindow(all, out, offset);
    return TagStatus::Ok;
}

}  // namespace falcon
