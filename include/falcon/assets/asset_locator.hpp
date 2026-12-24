#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace falcon {

// A directory laid out like the "assets" folder of an unpacked client:
//   <root>/minecraft/textures/..., <root>/minecraft/lang/..., <root>/minecraft/font/...
struct AssetLocation {
    std::filesystem::path root;
    std::string source;  // where it was found, for the startup log
};

struct AssetSearchResult {
    std::optional<AssetLocation> location;
    std::vector<std::string> notes;  // what was tried, for error messages
};

// True when `root` contains the files the title screen needs.
[[nodiscard]] bool isValidAssetRoot(const std::filesystem::path& root);

// Looks for the game assets, in this order:
//   1. `explicitDir` (from --assets) - authoritative: no fallback if it is invalid
//   2. $FALCON_ASSETS_DIR - authoritative as well
//   3. the Falcon launcher's own install, %LOCALAPPDATA%\Falcon\game\<version>\assets, then %APPDATA%\Falcon\... (Windows only)
//   4. the newest 26.4 asset tree that some other launcher has already unpacked under %APPDATA% (Windows only, development)
[[nodiscard]] AssetSearchResult locateAssets(const std::optional<std::filesystem::path>& explicitDir);

}  // namespace falcon
