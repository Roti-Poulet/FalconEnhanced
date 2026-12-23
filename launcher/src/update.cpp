#include "update.hpp"

#include "sha1.hpp"   // (sha256FileHex: the checksum a release publishes)
#include "setup.hpp"  // (ensureStartMenuShortcut)
#include "util.hpp"

#ifdef _WIN32
#include <windows.h>
#include <shlwapi.h>  // (PathGetArgsW)
#include <winver.h>
#elif defined(__linux__) && defined(__x86_64__)
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

#ifndef FALCON_LAUNCHER_VERSION
#define FALCON_LAUNCHER_VERSION "0.0.0"
#endif

namespace launcher {

namespace fs = std::filesystem;

namespace {

constexpr const char* kLatestReleaseUrl = "https://api.github.com/repos/itarqos5/Falcon/releases/latest";
#if defined(__linux__) && defined(__x86_64__)
constexpr const char* kLauncherAssetName = "FalconLauncher-linux-x86_64";
#else
constexpr const char* kLauncherAssetName = "FalconLauncher.exe";
#endif

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------------
// Versions
// ---------------------------------------------------------------------------------------------------------------------------

std::vector<int> versionParts(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' || text.front() == '\n')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n')) text.remove_suffix(1);
    std::size_t i = text.size() > 0 && (text[0] == 'v' || text[0] == 'V') ? 1 : 0;
    std::vector<int> parts;
    while (i < text.size()) {
        int value = 0;
        bool digits = false;
        while (i < text.size() && text[i] >= '0' && text[i] <= '9') {
            if (value < 100000000) value = value * 10 + (text[i] - '0');  // (a number no version has: no overflow)
            ++i;
            digits = true;
        }
        if (!digits) return {};  // ("1.x" and "abc" are not versions: nothing to compare)
        parts.push_back(value);
        while (i < text.size() && text[i] != '.') ++i;  // (a suffix such as "-beta" belongs to the number before it)
        if (i < text.size()) ++i;
    }
    return parts;
}

int compareVersions(std::string_view a, std::string_view b) {
    const std::vector<int> left = versionParts(a);
    const std::vector<int> right = versionParts(b);
    const std::size_t count = std::max(left.size(), right.size());
    for (std::size_t i = 0; i < count; ++i) {
        const int l = i < left.size() ? left[i] : 0;
        const int r = i < right.size() ? right[i] : 0;
        if (l != r) return l < r ? -1 : 1;
    }
    return 0;
}

bool releaseIsNewer(std::string_view releaseTag, std::string_view currentVersion) { return compareVersions(releaseTag, currentVersion) > 0; }

bool launcherIsDevelopmentBuild() {
    const std::string version = FALCON_LAUNCHER_VERSION;
    return version.empty() || version == "0.0.0";
}

// ---------------------------------------------------------------------------------------------------------------------------
// The latest release
// ---------------------------------------------------------------------------------------------------------------------------

Result<LatestRelease> parseLatestRelease(std::string_view jsonText, const std::string& assetName) {
    const std::string wanted = lowerCase(assetName);
    using R = Result<LatestRelease>;
    const nlohmann::json answer = nlohmann::json::parse(jsonText.begin(), jsonText.end(), nullptr, false);
    if (answer.is_discarded() || !answer.is_object()) return R::fail("bad_answer", "GitHub's answer to the update check could not be read.");
    LatestRelease release;
    if (answer.contains("tag_name") && answer["tag_name"].is_string()) release.tag = answer["tag_name"].get<std::string>();
    if (release.tag.empty()) return R::fail("bad_answer", "The latest release has no tag.");
    if (answer.contains("assets") && answer["assets"].is_array()) {
        for (const auto& asset : answer["assets"]) {
            if (!asset.is_object() || !asset.contains("name") || !asset["name"].is_string()) continue;
            const std::string name = lowerCase(asset["name"].get<std::string>());
            if (name != wanted && name != wanted + ".sha256") continue;
            std::string url;
            if (asset.contains("browser_download_url") && asset["browser_download_url"].is_string()) url = asset["browser_download_url"].get<std::string>();
            if (name != wanted) {
                if (!url.empty()) release.launcher.sha256Url = url;
                continue;
            }
            release.launcher.name = asset["name"].get<std::string>();
            release.launcher.url = url;
            // ("sha256:55adf4...", which GitHub gives every asset it stores the checksum of)
            if (asset.contains("digest") && asset["digest"].is_string()) {
                const std::string digest = lowerCase(asset["digest"].get<std::string>());
                if (digest.rfind("sha256:", 0) == 0 && digest.size() == 7 + 64) release.launcher.sha256 = digest.substr(7);
            }
        }
    }
    return R::success(release);
}

Result<LatestRelease> fetchLatestRelease(HttpClient& http) {
    using R = Result<LatestRelease>;
    const HttpResponse answer = http.get(kLatestReleaseUrl, {{"Accept", "application/vnd.github+json"}});
    if (!answer.ok()) {
        return R::fail("network", "Could not ask GitHub for the latest release: " + (answer.error.empty() ? "status " + std::to_string(answer.status) : answer.error));
    }
    return parseLatestRelease(answer.body, kLauncherAssetName);
}

Result<std::string> assetSha256(HttpClient& http, const ReleaseAsset& asset) {
    using R = Result<std::string>;
    if (!asset.sha256.empty()) return R::success(asset.sha256);
    if (asset.sha256Url.empty()) return R::fail("unverified", "The release publishes no SHA-256 for " + asset.name + ", so this launcher is not updated from it.");
    const HttpResponse answer = http.get(asset.sha256Url);
    if (!answer.ok()) {
        return R::fail("network", "Could not read " + asset.sha256Url + ": " + (answer.error.empty() ? "status " + std::to_string(answer.status) : answer.error));
    }
    // ("<hash>  <name>", as sha256sum writes it: the first run of 64 hexadecimal characters in the file)
    std::string run;
    for (const char c : answer.body) {
        if (std::isxdigit(static_cast<unsigned char>(c)) != 0) {
            run.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
            if (run.size() == 64) return R::success(run);
        } else {
            run.clear();
        }
    }
    return R::fail("bad_answer", asset.sha256Url + " holds no SHA-256.");
}

Result<fs::path> downloadVerifiedLauncher(HttpClient& http, const ReleaseAsset& asset, std::string_view sha256, const fs::path& folder) {
    using R = Result<fs::path>;
    if (asset.url.empty()) return R::fail("unverified", "The release has no download address for " + asset.name + ".");
    if (sha256.size() != 64) return R::fail("unverified", "No SHA-256 to check " + asset.name + " against.");
    std::error_code ec;
    fs::create_directories(folder, ec);
    if (ec) return R::fail("disk", "Cannot create " + narrow(folder.wstring()) + ": " + ec.message());
    // A name of its own: nothing already in the folder is ever written over.
#ifdef _WIN32
    const fs::path file = folder / fs::path(widen("launcher-" + randomHex(6) + ".exe"));
#else
    const fs::path file = folder / (".falcon-" + randomHex(6));
#endif
    const HttpResponse answer = http.download(asset.url, file, nullptr, nullptr);
    if (!answer.ok()) {
        fs::remove(file, ec);
        return R::fail("network", "Could not download " + asset.name + ": " + (answer.error.empty() ? "status " + std::to_string(answer.status) : answer.error));
    }
    std::error_code sizeError;
    const auto size = fs::file_size(file, sizeError);
    if (sizeError || size == 0) {
        fs::remove(file, ec);
        return R::fail("download", asset.name + " was downloaded but is empty.");
    }
    const std::string actual = sha256FileHex(file);
    if (lowerCase(actual) != lowerCase(std::string(sha256))) {
        fs::remove(file, ec);
        return R::fail("corrupt", "The downloaded " + asset.name + " does not match the SHA-256 the release publishes (" + actual + "). Nothing was changed.");
    }
    return R::success(file);
}

// ---------------------------------------------------------------------------------------------------------------------------
// The swap
// ---------------------------------------------------------------------------------------------------------------------------

namespace {

// The file the swap moves aside: the running image during an update, an orphan after a crash.
fs::path oldLauncherFile(const fs::path& target) {
    fs::path old = target;
    old += ".old";
    return old;
}

}  // namespace

Result<bool> replaceLauncherFile(const fs::path& download, const fs::path& target) {
    using R = Result<bool>;
    std::error_code ec;
    if (!fs::is_regular_file(download, ec)) return R::fail("missing", "The downloaded launcher is gone (" + narrow(download.wstring()) + ").");
    const fs::path old = oldLauncherFile(target);
    fs::remove(old, ec);  // (what an earlier update left: this process is not running from it, or this would not get here)
    ec.clear();
    fs::rename(target, old, ec);
    if (ec) return R::fail("swap", "Cannot move " + narrow(target.wstring()) + " aside: " + ec.message() + ".");
    fs::rename(download, target, ec);
    if (ec) {
        std::error_code refused = ec;
        std::error_code restore;
        fs::rename(old, target, restore);
        return R::fail("swap", "Cannot put the new launcher in place: " + refused.message() + (restore ? " (the old one was put back)" : " (and the old one could not be put back)") + ".");
    }
    return R::success(true);
}

fs::path canonicalLauncherPath() {
#ifdef _WIN32
    return dataRoot() / "FalconLauncher.exe";
#else
    return {};  // (a Linux or Mac program is installed by its package, not by itself)
#endif
}

bool sameLauncherPath(const fs::path& a, const fs::path& b) {
    if (a.empty() || b.empty()) return false;
#ifdef _WIN32
    // (NTFS compares paths without case; folding what is not ASCII is unnecessary for the names this launcher writes)
    return lowerCase(narrow(a.lexically_normal().wstring())) == lowerCase(narrow(b.lexically_normal().wstring()));
#else
    return a.lexically_normal() == b.lexically_normal();
#endif
}

std::vector<fs::path> staleLauncherShortcuts(const std::vector<LauncherShortcut>& shortcuts, const fs::path& canonical) {
    std::vector<fs::path> stale;
    for (const LauncherShortcut& shortcut : shortcuts) {
        if (lowerCase(narrow(shortcut.link.filename().wstring())) != "falcon launcher.lnk") continue;  // (another program's)
        if (sameLauncherPath(shortcut.target, canonical)) continue;                                    // (the one entry)
        stale.push_back(shortcut.link);
    }
    return stale;
}

// ---------------------------------------------------------------------------------------------------------------------------
// Before the window opens (Windows)
// ---------------------------------------------------------------------------------------------------------------------------

#ifdef _WIN32

namespace {

fs::path runningExecutable() {
    wchar_t self[MAX_PATH * 2];
    const DWORD length = GetModuleFileNameW(nullptr, self, static_cast<DWORD>(std::size(self)));
    return length > 0 ? fs::path(std::wstring(self, length)) : fs::path();
}

// The version a launcher file carries (the VERSIONINFO the build gives it), so a copy newer than the one that was just
// started is never written over by it. Empty when it cannot be read.
std::string fileVersion(const fs::path& file) {
    DWORD ignored = 0;
    const DWORD size = GetFileVersionInfoSizeW(file.c_str(), &ignored);
    if (size == 0) return {};
    std::vector<char> data(size);
    if (!GetFileVersionInfoW(file.c_str(), 0, size, data.data())) return {};
    VS_FIXEDFILEINFO* info = nullptr;
    UINT length = 0;
    if (!VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &length) || info == nullptr || length < sizeof(VS_FIXEDFILEINFO)) return {};
    char text[64] = {};
    std::snprintf(text, sizeof(text), "%u.%u.%u.%u", HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS), HIWORD(info->dwFileVersionLS), LOWORD(info->dwFileVersionLS));
    return text;
}

// Starts a copy of the launcher the way this one was started (the options a script or a developer gave it are kept).
bool startLauncher(const fs::path& exe, const fs::path& workingFolder) {
    // (PathGetArgsW: the command line after the program's own name, quotes and all)
    const wchar_t* arguments = PathGetArgsW(GetCommandLineW());
    std::wstring command = L"\"" + exe.wstring() + L"\"";
    if (arguments != nullptr && *arguments != L'\0') command += std::wstring(L" ") + arguments;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, workingFolder.c_str(), &startup, &process)) return false;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}

fs::path updateFolder() { return dataRoot() / "update"; }

// The copies of the launcher that were renamed out of the way (a launcher cannot delete the file it is running from): what an
// earlier start handed over, and what this one is about to. Only the two names this program gives them can be in the list, so
// nothing else -- a corrupted or edited list included -- can delete a file.
fs::path pendingRemovalsFile() { return updateFolder() / "copies-to-remove.txt"; }

bool isLauncherLeftover(const std::string& lowerName) { return lowerName == "falconlauncher.exe.old" || lowerName == "falconlauncher.exe.moved"; }

std::vector<fs::path> readPendingRemovals() {
    std::vector<fs::path> list;
    std::string text;
    if (!readFile(pendingRemovalsFile(), text)) return list;
    std::size_t start = 0;
    while (start < text.size()) {
        const std::size_t end = text.find('\n', start);
        std::string line = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const fs::path path = fs::path(widen(line));
        if (isLauncherLeftover(lowerCase(narrow(path.filename().wstring())))) list.push_back(path);
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return list;
}

void writePendingRemovals(const std::vector<fs::path>& list) {
    if (list.empty()) {
        std::error_code ec;
        fs::remove(pendingRemovalsFile(), ec);
        return;
    }
    std::string text;
    for (const fs::path& path : list) text += narrow(path.wstring()) + "\n";
    if (!writeFileAtomic(pendingRemovalsFile(), text)) logLine("could not write " + narrow(pendingRemovalsFile().wstring()));
}

void addPendingRemoval(const fs::path& path) {
    std::vector<fs::path> list = readPendingRemovals();
    list.push_back(path);
    writePendingRemovals(list);
}

// A file another process was running a moment ago is still locked for a few milliseconds after it exits: the deletion is
// tried for a short while, and what is still locked stays in the list for the next start.
void processPendingRemovals() {
    std::vector<fs::path> left;
    for (const fs::path& path : readPendingRemovals()) {
        bool removed = true;
        bool existed = false;
        for (int attempt = 0; attempt < 20; ++attempt) {
            std::error_code ec;
            existed = fs::exists(path, ec);
            if (!existed) break;  // (already gone)
            if (fs::remove(path, ec)) break;
            if (ec) {  // (no permission, say: waiting will not help)
                removed = false;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));  // (a file that was running until a moment ago)
        }
        if (removed) {
            if (existed) logLine("removed the copy this was started from: " + narrow(path.wstring()));
        } else {
            left.push_back(path);  // (still locked or not removable: the next start tries again)
        }
    }
    writePendingRemovals(left);
}

// The release this copy was updated from. It is not compared again: a build whose version lags its own tag (a hotfix
// published as v1.4.4.1 from a tree that still says 1.4.4) would otherwise download itself at every start.
fs::path appliedReleaseFile() { return updateFolder() / "applied.txt"; }

std::string appliedRelease() {
    std::string text;
    if (!readFile(appliedReleaseFile(), text)) return {};
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    return text;
}

void recordAppliedRelease(const std::string& tag) { writeFileAtomic(appliedReleaseFile(), tag); }

// The staging folder of an update: whatever an interrupted one left is of no use to this one.
void clearUpdateFolder() {
    std::error_code ec;
    for (fs::directory_iterator it(updateFolder(), ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = lowerCase(narrow(it->path().filename().wstring()));
        if (name == "copies-to-remove.txt" || name == "applied.txt") continue;  // (what the next starts need)
        std::error_code removeError;
        fs::remove(it->path(), removeError);
    }
}

// The installed launcher and what an update or a move left next to it. Only these three names, never a folder.
void removeLauncherLeftovers(const fs::path& canonical) {
    for (const wchar_t* suffix : {L".old", L".new", L".moved"}) {
        fs::path path = canonical;
        path += suffix;
        std::error_code ec;
        if (fs::remove(path, ec)) logLine("removed a leftover of an earlier update: " + narrow(path.wstring()));
    }
}

}  // namespace
#endif

#if defined(_WIN32) || (defined(__linux__) && defined(__x86_64__))
namespace {

// The update check on its own thread with its own HTTP client: a network that does not answer must not hold up the window.
// After `milliseconds` the launcher carries on without the answer (the thread owns everything it touches and is detached).
std::optional<Result<LatestRelease>> checkForRelease(int milliseconds) {
    struct Box {
        std::mutex mutex;
        std::condition_variable done;
        bool answered = false;
        Result<LatestRelease> result;
    };
    const auto box = std::make_shared<Box>();
    std::thread worker([box] {
        Result<LatestRelease> result = Result<LatestRelease>::fail("exception", "the update check failed");
        try {
            const std::unique_ptr<HttpClient> http = makeSystemHttpClient(std::string("FalconLauncher/") + FALCON_LAUNCHER_VERSION);
            result = fetchLatestRelease(*http);
        } catch (const std::exception& e) {
            result = Result<LatestRelease>::fail("exception", std::string("the update check failed: ") + e.what());
        } catch (...) {
            result = Result<LatestRelease>::fail("exception", "the update check failed");
        }
        {
            std::lock_guard<std::mutex> lock(box->mutex);
            box->result = std::move(result);
            box->answered = true;
        }
        box->done.notify_all();
    });
    std::unique_lock<std::mutex> lock(box->mutex);
    if (!box->done.wait_for(lock, std::chrono::milliseconds(milliseconds), [&box] { return box->answered; })) {
        worker.detach();
        return std::nullopt;
    }
    lock.unlock();
    worker.join();
    return box->result;
}

}  // namespace

SelfAction maintainSelf(HttpClient& http, bool autoUpdate, const std::function<void()>& beforeHandOver) {
#ifdef _WIN32
    const fs::path self = runningExecutable();
    if (self.empty()) {
        logLine("the path of this program could not be read: not looking after the launcher's own copy");
        return SelfAction::Continue;
    }
    const fs::path canonical = canonicalLauncherPath();
    if (canonical.empty()) return SelfAction::Continue;
    removeLauncherLeftovers(canonical);
    clearUpdateFolder();
    processPendingRemovals();

    // One installation: when started from somewhere else (dist-launcher, Downloads), compare this copy with the installed
    // one. If the installed launcher is newer, start it without touching anything. Otherwise put this copy at the
    // installed place (so the next Start menu launch uses it) and carry on from this copy -- never move or delete the file
    // being run, and never hand over just to open the same version again.
    if (!sameLauncherPath(self, canonical)) {
        std::error_code ec;
        bool installedExists = fs::is_regular_file(canonical, ec);
        bool installedNewer = false;
        bool currentNewer = !installedExists;
        std::string installedVersion;
        if (installedExists) {
            installedVersion = fileVersion(canonical);
            const int byVersion = compareVersions(installedVersion, FALCON_LAUNCHER_VERSION);
            if (byVersion > 0) {
                installedNewer = true;
            } else if (byVersion < 0) {
                currentNewer = true;
            } else {
                // Same version: the newer build wins (a rebuilt dist/ launcher keeps the version number until a release).
                std::error_code timeError;
                const auto selfTime = fs::last_write_time(self, timeError);
                const bool selfTimeOk = !timeError;
                ec.clear();
                const auto installedTime = fs::last_write_time(canonical, ec);
                const bool installedTimeOk = !ec;
                std::error_code sizeError;
                const auto selfSize = fs::file_size(self, sizeError);
                const bool selfSizeOk = !sizeError;
                ec.clear();
                const auto installedSize = fs::file_size(canonical, ec);
                const bool installedSizeOk = !ec;
                if (selfTimeOk && installedTimeOk && selfTime > installedTime) {
                    currentNewer = true;
                } else if (selfTimeOk && installedTimeOk && selfTime < installedTime) {
                    installedNewer = true;
                } else if (selfSizeOk && installedSizeOk && selfSize != installedSize) {
                    currentNewer = true;
                }
            }
        }
        if (installedNewer) {
            logLine("the installed launcher is " + installedVersion + ", newer than this copy (" + FALCON_LAUNCHER_VERSION + "): starting it");
            beforeHandOver();
            if (startLauncher(canonical, canonical.parent_path())) return SelfAction::HandedOver;
            logLine("the installed launcher could not be started: carrying on from this copy");
            return SelfAction::Continue;
        }
        if (currentNewer) {
            fs::create_directories(canonical.parent_path(), ec);
            fs::path staged = canonical;
            staged += ".new";
            fs::remove(staged, ec);
            ec.clear();
            // (a copy, not a rename: the two are on different volumes when this was started from another drive)
            fs::copy_file(self, staged, fs::copy_options::overwrite_existing, ec);
            if (!ec) {
                ec.clear();
                fs::rename(staged, canonical, ec);
            }
            if (ec) {
                std::error_code removeError;
                fs::remove(staged, removeError);
                logLine("this launcher could not be installed at " + narrow(canonical.wstring()) + " (" + ec.message() + "): carrying on from " + narrow(self.wstring()));
            } else {
                logLine("installed this launcher at " + narrow(canonical.wstring()));
            }
        } else {
            logLine("the installed launcher is already up to date: carrying on from this copy");
        }
        ensureStartMenuShortcut(canonical);
        return SelfAction::Continue;
    }

    // One Start menu entry, pointing here.
    ensureStartMenuShortcut(canonical);
    if (!autoUpdate) return SelfAction::Continue;
    const fs::path folder = updateFolder();
#else
    // Only the standalone release, never a package, a development build or a privileged process.
    (void)beforeHandOver;
    if (!autoUpdate || geteuid() == 0 || geteuid() != getuid()) return SelfAction::Continue;
    std::error_code ec;
    const fs::path canonical = fs::read_symlink("/proc/self/exe", ec);
    if (ec || canonical.filename() != kLauncherAssetName) return SelfAction::Continue;
    const fs::path folder = canonical.parent_path();
    struct stat file{}, dir{};
    if (stat(canonical.c_str(), &file) || stat(folder.c_str(), &dir) || file.st_uid != getuid() || dir.st_uid != getuid() ||
        (dir.st_mode & (S_IWGRP | S_IWOTH)) != 0 || access(folder.c_str(), W_OK) != 0) return SelfAction::Continue;
#endif

    // A newer release: download it, check it, swap, and start it.
    // Keep startup responsive when GitHub or the network is slow. A later launch can check again, and a successful
    // response still updates and hands off exactly as before.
    const auto checked = checkForRelease(1500);
    if (!checked) {
        logLine("the update check did not answer in 1.5 seconds: carrying on with " + std::string(FALCON_LAUNCHER_VERSION));
        return SelfAction::Continue;
    }
    if (!checked->ok()) {
        logLine("the update check failed (" + checked->error.message + "): carrying on with " + std::string(FALCON_LAUNCHER_VERSION));
        return SelfAction::Continue;
    }
    const LatestRelease& release = **checked;
    if (release.launcher.url.empty()) {
        logLine("release " + release.tag + " carries no " + kLauncherAssetName + ": nothing to update");
        return SelfAction::Continue;
    }
    if (!releaseIsNewer(release.tag, FALCON_LAUNCHER_VERSION)) {
        logLine("release " + release.tag + " is not newer than " + FALCON_LAUNCHER_VERSION + ": nothing to update");
        return SelfAction::Continue;
    }
#ifdef _WIN32
    if (appliedRelease() == release.tag) {
        logLine("already updated from release " + release.tag + ": not downloading it again");
        return SelfAction::Continue;
    }
#endif
    logLine("release " + release.tag + " is newer than " + FALCON_LAUNCHER_VERSION + ": updating");
    const auto sha256 = assetSha256(http, release.launcher);
    if (!sha256) {
        logLine("the update was refused: " + sha256.error.message);
        return SelfAction::Continue;
    }
#ifndef _WIN32
    if (sha256FileHex(canonical) == *sha256) return SelfAction::Continue;  // a hotfix tag with the same compiled version
#endif
    const auto download = downloadVerifiedLauncher(http, release.launcher, *sha256, folder);
    if (!download) {
        logLine("the update was refused: " + download.error.message);
        return SelfAction::Continue;
    }
    logLine("downloaded " + release.launcher.name + " " + release.tag + ", sha256 " + *sha256 + " verified");
#ifdef _WIN32
    const auto swapped = replaceLauncherFile(*download, canonical);
    if (!swapped) {
        logLine("the update could not be put in place: " + swapped.error.message);
        return SelfAction::Continue;
    }
    // What is running now is <canonical>.old: the copy that starts next removes it, after this process has gone.
    addPendingRemoval(oldLauncherFile(canonical));
    recordAppliedRelease(release.tag);
    beforeHandOver();
    if (!startLauncher(canonical, canonical.parent_path())) {
        logLine("the updated launcher could not be started (its next start will use it)");
        return SelfAction::Continue;
    }
    logLine("updated to release " + release.tag + " and started it");
    return SelfAction::HandedOver;
#else
    // POSIX rename replaces the path atomically. The running image stays mapped until the player exits.
    fs::permissions(*download, static_cast<fs::perms>(file.st_mode & 0777), ec);
    if (!ec && fs::equivalent(canonical, "/proc/self/exe", ec)) {
        fs::rename(*download, canonical, ec);
        if (!ec) {
            logLine("updated to " + release.tag + " for the next launch");
            return SelfAction::Continue;
        }
    }
    logLine("could not replace the portable launcher: " + (ec ? ec.message() : "the file changed"));
    fs::remove(*download, ec);
    return SelfAction::Continue;
#endif
}

#else
SelfAction maintainSelf(HttpClient&, bool, const std::function<void()>&) { return SelfAction::Continue; }
#endif

}  // namespace launcher
