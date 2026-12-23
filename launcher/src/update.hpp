#pragma once

#include "http.hpp"
#include "result.hpp"

#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace launcher {

// ---------------------------------------------------------------------------------------------------------------------------
// The launcher's own copy: one installation, updated from GitHub
//
// A release build of the launcher keeps one copy of itself, <dataRoot>\FalconLauncher.exe (%LOCALAPPDATA%\Falcon on Windows,
// the folder that already holds the game's files). A launcher started from anywhere else compares itself with the installed
// copy: when the installed copy is newer it starts that one and leaves the launched file alone; otherwise it updates the
// installed copy (when this copy is newer or differs) and carries on from the copy that was started -- the file being run
// is never renamed or deleted, and the same version is never handed over to itself. The installed copy checks the project's
// latest release on GitHub at every start and, when that release is newer than the version this build carries, downloads its
// FalconLauncher.exe, checks its SHA-256 (the digest GitHub publishes for the asset, or a "<name>.sha256" next to it), swaps
// itself for it and starts it.
//
// Anything that goes wrong (no network, no digest, an answer that cannot be read, a download that does not match, a folder
// that cannot be written) is written to the log and the launch carries on with the copy that is running. Nothing in
// dataRoot() other than the launcher's own file and the update\ folder is touched: the game's files, the sign-in, the logs,
// the mods and the web view's profile stay exactly as they were.
// ---------------------------------------------------------------------------------------------------------------------------

// ---------------------------------------------------------------------------------------------------------------------------
// Versions
// ---------------------------------------------------------------------------------------------------------------------------

// The numbers of a version, from the start: "v1.4.4" -> {1,4,4}, "1.4.4.1" -> {1,4,4,1}. A suffix after a number
// ("-beta") belongs to it and is ignored; something that does not begin with a number has no parts at all.
[[nodiscard]] std::vector<int> versionParts(std::string_view text);
// <0, 0 or >0 as `a` is older than, the same as, or newer than `b`. Missing parts count as 0, so "1.4" and "1.4.0" are the
// same version.
[[nodiscard]] int compareVersions(std::string_view a, std::string_view b);
// True when a release named `releaseTag` (GitHub names them "v1.4.4") is newer than the version this build carries.
[[nodiscard]] bool releaseIsNewer(std::string_view releaseTag, std::string_view currentVersion);

// A launcher built without a version (FALCON_LAUNCHER_VERSION falls back to "0.0.0") is a development build: it stays where
// it was started from, updates nothing and adds no Start menu entry.
[[nodiscard]] bool launcherIsDevelopmentBuild();

// ---------------------------------------------------------------------------------------------------------------------------
// The latest release
// ---------------------------------------------------------------------------------------------------------------------------

struct ReleaseAsset {
    std::string name;
    std::string url;        // browser_download_url
    std::string sha256;     // from the asset's digest ("sha256:..."), when GitHub publishes one for it
    std::string sha256Url;  // a "<name>.sha256" asset of the same release, when there is one
};

struct LatestRelease {
    std::string tag;      // "v1.4.4"
    ReleaseAsset launcher;  // empty (`url` empty) when the release carries no matching launcher
};

// Reads api.github.com/repos/<owner>/<repo>/releases/latest.
[[nodiscard]] Result<LatestRelease> parseLatestRelease(std::string_view json, const std::string& assetName = "FalconLauncher.exe");

// Asks GitHub for the project's latest release. The answer is a few hundred bytes; a release with nothing for this platform
// comes back as a success with an empty `launcher`.
[[nodiscard]] Result<LatestRelease> fetchLatestRelease(HttpClient& http);

// The SHA-256 the release publishes for `asset`: its digest, or the "<name>.sha256" file next to it (the form sha256sum
// writes, "hash  name"). A release that publishes neither is refused: nothing unverified is ever put where the launcher runs.
[[nodiscard]] Result<std::string> assetSha256(HttpClient& http, const ReleaseAsset& asset);

// Downloads the asset into `folder` under a name of its own and checks the SHA-256; a download that does not match is
// deleted and refused. Returns the file, ready to be swapped in.
[[nodiscard]] Result<std::filesystem::path> downloadVerifiedLauncher(HttpClient& http, const ReleaseAsset& asset, std::string_view sha256,
                                                                    const std::filesystem::path& folder);

// ---------------------------------------------------------------------------------------------------------------------------
// The swap
// ---------------------------------------------------------------------------------------------------------------------------

// Puts `download` at `target`, keeping the file that was there as `target`.old. A running program cannot be deleted but it
// can be renamed, which is what makes this possible while this launcher is the one being replaced; the `.old` file is the
// running image, and the copy that starts next removes it. On failure the old file is put back where it was.
[[nodiscard]] Result<bool> replaceLauncherFile(const std::filesystem::path& download, const std::filesystem::path& target);

// <dataRoot>\FalconLauncher.exe: the one copy of the launcher. Empty where the platform has no such place (a Linux or Mac
// package owns the program).
[[nodiscard]] std::filesystem::path canonicalLauncherPath();

// ---------------------------------------------------------------------------------------------------------------------------
// Shortcuts
// ---------------------------------------------------------------------------------------------------------------------------

// A "Falcon Launcher.lnk" found on this machine and what it points at.
struct LauncherShortcut {
    std::filesystem::path link;
    std::filesystem::path target;
};

// The shortcuts that must go: everything named "Falcon Launcher.lnk" that does not point at the installed launcher. A
// launcher started from Downloads makes a shortcut to itself; once that copy is the installed one, that entry is a second
// "Falcon Launcher" in Windows' search and in the Start menu, which is what this removes. Shortcuts of other names, and
// the one that points at the installed launcher, are left alone.
[[nodiscard]] std::vector<std::filesystem::path> staleLauncherShortcuts(const std::vector<LauncherShortcut>& shortcuts,
                                                                        const std::filesystem::path& canonical);

// True when the two paths name the same file (Windows compares them without case).
[[nodiscard]] bool sameLauncherPath(const std::filesystem::path& a, const std::filesystem::path& b);

// ---------------------------------------------------------------------------------------------------------------------------
// Before the window opens
// ---------------------------------------------------------------------------------------------------------------------------

// What the launcher did about itself.
enum class SelfAction {
    Continue,   // carry on from this copy: the window may open
    HandedOver  // another copy (the installed one, or the updated one) was started: leave now
};

// The whole of it, when the launcher started from the installed place: removes what an earlier update left, deletes the
// copies of earlier starts, checks GitHub for a newer release, verifies and swaps itself, and starts the new copy. Started
// from anywhere else it first installs itself at canonicalLauncherPath() -- unless the copy there is newer -- and starts
// that one. Linux only updates the user-owned portable release in place, for the next launch.
// `beforeHandOver` runs just before another copy is started, so the caller can let go of the single-instance mutex (the copy
// that starts next makes its own). Never throws: everything that goes wrong is logged and the current copy carries on.
[[nodiscard]] SelfAction maintainSelf(HttpClient& http, bool autoUpdate, const std::function<void()>& beforeHandOver);

}  // namespace launcher
