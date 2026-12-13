#include "falcon/world/block_tags.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <set>

namespace falcon {

namespace {

std::string withoutNamespace(std::string name) {
    if (name.rfind("minecraft:", 0) == 0) name.erase(0, 10);
    return name;
}

void collect(const std::filesystem::path& dir, const BlockRegistry& registry, const std::string& tag, std::vector<std::uint8_t>& out, std::set<std::string>& seen) {
    if (!seen.insert(tag).second) return;
    std::ifstream in(dir / (tag + ".json"));
    if (!in) return;
    const nlohmann::json doc = nlohmann::json::parse(in, nullptr, /*allow_exceptions=*/false);
    if (!doc.is_object() || !doc.contains("values") || !doc["values"].is_array()) return;
    for (const nlohmann::json& v : doc["values"]) {
        std::string id;
        if (v.is_string()) id = v.get<std::string>();
        else if (v.is_object() && v.contains("id") && v["id"].is_string()) id = v["id"].get<std::string>();
        if (id.empty()) continue;
        if (id[0] == '#') {
            collect(dir, registry, withoutNamespace(id.substr(1)), out, seen);
        } else if (const auto block = registry.findBlock(id)) {
            out[static_cast<std::size_t>(*block)] = 1;
        }
    }
}

}  // namespace

const std::vector<std::uint8_t>& BlockTags::members(const std::string& tag) const {
    auto it = cache_.find(tag);
    if (it != cache_.end()) return it->second;
    std::vector<std::uint8_t> out(registry_.blocks().size(), 0);
    std::set<std::string> seen;
    collect(dir_, registry_, tag, out, seen);
    return cache_.emplace(tag, std::move(out)).first->second;
}

bool BlockTags::contains(std::string_view tag, std::size_t blockIndex) const {
    std::string name(tag);
    if (!name.empty() && name[0] == '#') name.erase(0, 1);
    name = withoutNamespace(std::move(name));
    // A mod block answers for itself (its tool class and tier), before any file is read: a mod block is in no tag file.
    if (behaviours_) {
        const int answer = behaviours_->modTagAnswer(static_cast<int>(blockIndex), name);
        if (answer >= 0) return answer == 1;
    }
    const std::vector<std::uint8_t>& set = members(name);
    return blockIndex < set.size() && set[blockIndex] != 0;
}

// The tag's own values only: a "#other" entry is not followed. (Read once per tag and kept, like the resolved set.)
const std::vector<std::uint8_t>& BlockTags::directMembers(const std::string& tag) const {
    auto it = directCache_.find(tag);
    if (it != directCache_.end()) return it->second;
    std::vector<std::uint8_t> out(registry_.blocks().size(), 0);
    std::ifstream in(dir_ / (tag + ".json"));
    if (in) {
        const nlohmann::json doc = nlohmann::json::parse(in, nullptr, /*allow_exceptions=*/false);
        if (doc.is_object() && doc.contains("values") && doc["values"].is_array()) {
            for (const nlohmann::json& v : doc["values"]) {
                std::string id;
                if (v.is_string()) id = v.get<std::string>();
                else if (v.is_object() && v.contains("id") && v["id"].is_string()) id = v["id"].get<std::string>();
                if (id.empty() || id[0] == '#') continue;
                if (const auto block = registry_.findBlock(id)) out[static_cast<std::size_t>(*block)] = 1;
            }
        }
    }
    return directCache_.emplace(tag, std::move(out)).first->second;
}

bool BlockTags::directContains(std::string_view tag, std::size_t blockIndex) const {
    std::string name(tag);
    if (!name.empty() && name[0] == '#') name.erase(0, 1);
    name = withoutNamespace(std::move(name));
    // A mod block declares its own tags: those are as direct as a file entry is.
    if (behaviours_) {
        const int answer = behaviours_->modTagAnswer(static_cast<int>(blockIndex), name);
        if (answer >= 0) return answer == 1;
    }
    const std::vector<std::uint8_t>& set = directMembers(name);
    return blockIndex < set.size() && set[blockIndex] != 0;
}

bool BlockTags::hasTag(std::string_view tag) const {
    std::string name(tag);
    if (!name.empty() && name[0] == '#') name.erase(0, 1);
    name = withoutNamespace(std::move(name));
    // A tag define() made is in the cache even though the game has no file for it; a tag that was only asked for is cached too, which is why the file is
    // what is checked below and not merely the cache.
    std::error_code ec;
    if (std::filesystem::is_regular_file(dir_ / (name + ".json"), ec)) return true;
    return !members(name).empty();
}

std::vector<std::string> BlockTags::tagNames() const {
    std::vector<std::string> out;
    std::error_code ec;
    for (std::filesystem::recursive_directory_iterator it(dir_, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file() || it->path().extension() != ".json") continue;
        std::string name = std::filesystem::relative(it->path(), dir_, ec).generic_string();
        if (name.size() <= 5) continue;  // (".json" and nothing else)
        name.erase(name.size() - 5);
        out.push_back(withoutNamespace(std::move(name)));
    }
    // The tags a mod's blocks were defined into, which are no files of the game's (only the ones the cache kept, so a tag given no member is not listed).
    for (const auto& [name, set] : cache_) {
        if (!set.empty()) out.push_back(name);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

void BlockTags::define(std::string_view tag, const std::vector<std::string>& blocks) {
    std::string name(tag);
    if (!name.empty() && name[0] == '#') name.erase(0, 1);
    name = withoutNamespace(std::move(name));
    // The game's own members first: the cache holds them after this, and the mod's are added to the same list.
    std::vector<std::uint8_t> set = members(name);
    // A mod naming its block in a tag is the tag naming it directly (not through a "#other"), so "which tags is it in" lists it.
    std::vector<std::uint8_t> direct = directMembers(name);
    bool changed = false;
    for (const std::string& block : blocks) {
        const auto index = registry_.findBlock(block);
        if (!index) continue;
        const auto i = static_cast<std::size_t>(*index);
        if (i >= set.size()) continue;
        if (i < direct.size() && direct[i] == 0) direct[i] = 1;
        if (set[i] != 0) continue;
        set[i] = 1;
        changed = true;
    }
    if (changed) cache_[name] = std::move(set);
    directCache_[name] = std::move(direct);
}

}  // namespace falcon
