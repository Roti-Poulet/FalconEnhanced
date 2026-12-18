#pragma once

#include "falcon/assets/image.hpp"
#include "falcon/assets/resource_source.hpp"
#include "falcon/text/language.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace falcon {

// Whether a pack's declared format range includes the game's resource pack format.
enum class PackCompatibility { Compatible, TooOld, TooNew, Broken };

struct PackInfo {
    std::string id;               // "vanilla", "high_contrast", "programmer_art", "file/<name>", "server/<hash>.zip"
    std::string title;
    std::string description;      // as shown, including any "(built-in)" suffix
    std::uint32_t descriptionColor = 0xFF808080u;
    bool required = false;        // cannot be unselected (the Default pack, and a pack the server requires)
    bool builtIn = false;
    // A pack the server sent while this client is joined to it (ServerPack): it is above the player's own packs, cannot be turned off and is
    // gone when the server is left. Its file is in <game dir>/server-resource-packs.
    bool server = false;
    // A pack a mod ships in its own folder (<mods>/<modid>/, next to the mod's .wasm; ModPackStore): it comes and goes with the mod, is above the player's own packs and
    // under a server's, and is not the player's to order or turn off. It can only change the game's files and its own (mod_packs.hpp).
    bool mod = false;
    PackCompatibility compatibility = PackCompatibility::Compatible;
    std::optional<Image> icon;    // decoded pack.png, if the pack has one
    std::filesystem::path path;   // a pack the player put in a folder: where it is (a folder or a .zip)
};

// The packs the Resource Packs screen can list: the game's three built-in packs plus anything in
// <game dir>/resourcepacks and in the extra folders (Falcon's own, %LOCALAPPDATA%\Falcon\resourcepacks): folders and .zip files.
class PackRepository {
public:
    static constexpr int kResourcePackFormat = 104;  // 26.4 (SharedConstants.RESOURCE_PACK_FORMAT_MAJOR)
    static constexpr int kResourcePackFormatMinor = 0;

    // `assetsRoot` is the unpacked "assets" folder (it holds minecraft/resourcepacks/*.zip and,
    // next to it, the Default pack's pack.png). `gameDir` is the .minecraft folder.
    static PackRepository load(const Language& language, const std::filesystem::path& assetsRoot,
                               const std::filesystem::path& gameDir, std::vector<std::filesystem::path> extraPackDirectories = {});

    // Looks in the pack folders again (a pack that was put there while the game ran, or taken away). True when the list of packs changed.
    bool refresh();
    // Takes in the packs the server the client is joined to has sent, and takes away the ones it no longer has (they live in
    // <game dir>/server-resource-packs and are kept in the ServerPackStore). Called before the packs are loaded, and by refresh().
    void syncServerPacks();
    // The same for the packs the mods ship (ModPackStore): a mod switched on or off at run time brings its pack or takes it away. Called beside syncServerPacks().
    void syncModPacks();
    // The ids of those packs, in id order. Every one of them is laid over the player's selection (the resource reloader appends them), the
    // later ones above the earlier ones. Empty while no server sends one.
    [[nodiscard]] std::vector<std::string> serverPackIds() const;
    // The ids of the mods' packs ("mod/<modid>"), in id order. The reloader puts them above the player's own packs and under the server's.
    [[nodiscard]] std::vector<std::string> modPackIds() const;
    // Counts the changes to those packs, so that the reloader can tell that the stack it has is not the one that should be on.
    [[nodiscard]] std::uint64_t serverPackRevision() const;
    [[nodiscard]] std::uint64_t modPackRevision() const;
    // The folders the packs are looked for in, the game's first: a pack of the same name in a later one is not listed.
    [[nodiscard]] std::vector<std::filesystem::path> packDirectories() const;

    // Packs keyed and ordered by id, like the game's repository.
    [[nodiscard]] const std::map<std::string, PackInfo>& packs() const { return packs_; }
    [[nodiscard]] const PackInfo* find(const std::string& id) const;
    [[nodiscard]] std::filesystem::path packDirectory() const { return gameDir_ / "resourcepacks"; }

    // Opens a pack's files so they can be layered over the game's resources (zips are
    // memory-mapped, so this is instant). Null for "vanilla" (the base assets themselves), for an
    // unknown id, and for a pack that cannot be opened.
    [[nodiscard]] std::shared_ptr<const ResourceSource> openSource(const std::string& id) const;

    // Compatibility of a pack.mcmeta "pack" block: min_format/max_format if present, else
    // pack_format (which must match exactly).
    [[nodiscard]] static PackCompatibility checkFormat(const std::string& mcmetaJson);
    // The pack.mcmeta description as plain text (a string or a {"text": ...} component).
    [[nodiscard]] static std::string readDescription(const std::string& mcmetaJson);
    // The overlay folders of a pack.mcmeta that are for this game's format, in the order the pack lists them.
    [[nodiscard]] static std::vector<std::string> overlaysOf(const std::string& mcmetaJson);

private:
    std::map<std::string, PackInfo> packs_;
    std::filesystem::path assetsRoot_;
    std::filesystem::path gameDir_;
    std::vector<std::filesystem::path> extraDirectories_;
    // The game's own words for a pack's line in the list ("<description> (Built-in)"), what a server's pack is called there and where it says it
    // came from; read once, because a pack that comes in with a connection has no language to ask.
    std::string nameAndSource_;
    std::string serverSource_;
    std::string serverPackName_;
    void scanFolders();  // adds the packs of the folders (not the built-in ones)
};

}  // namespace falcon
