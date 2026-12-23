#include "falcon/platform/system_info.hpp"
#include "falcon/game/options_video_screens.hpp"
#include "falcon/client.hpp"
#include "falcon/util/log.hpp"
#include "client_internal.hpp"

#include "falcon/audio/audio_engine.hpp"
#include "falcon/audio/music_manager.hpp"
#include "falcon/audio/sound_system.hpp"
#include "falcon/assets/asset_locator.hpp"
#include "falcon/assets/image.hpp"
#include "falcon/assets/resource_manager.hpp"
#include "falcon/gfx/gl.hpp"
#include "falcon/gfx/gfx_backend.hpp"
#include "falcon/gfx/gui_renderer.hpp"
#include "falcon/gfx/panorama_renderer.hpp"
#include "falcon/gfx/shader_pipeline.hpp"
#include "falcon/packs/mod_packs.hpp"
#include "falcon/shaderpacks/iris_blocks.hpp"
#include "falcon/shaderpacks/iris_programs.hpp"
#include "falcon/shaderpacks/iris_uniforms.hpp"
#include "falcon/gfx/texture_manager.hpp"
#include "falcon/shaderpacks/shader_packs.hpp"
#include "falcon/platform/dialog.hpp"
#include "falcon/platform/dirs.hpp"
#include "falcon/platform/memory.hpp"
#include "falcon/platform/window.hpp"
#include "falcon/resource_reloader.hpp"
#include "falcon/text/font.hpp"
#include "falcon/text/language.hpp"
#include "falcon/ui/gui_graphics.hpp"
#include "falcon/game/game_options.hpp"
#include "falcon/ui/gui_scale.hpp"
#include "falcon/game/now_playing_toast.hpp"
#include "falcon/game/fps_test.hpp"
#include "falcon/game/game_session.hpp"
#include "falcon/game/game_ui.hpp"
#include "falcon/game/death_screen.hpp"
#include "falcon/game/win_screen.hpp"
#include "falcon/game/disconnected_screen.hpp"
#include "falcon/game/join_multiplayer_screen.hpp"
#include "falcon/game/remote_container_screen.hpp"
#include "falcon/gfx/frame_queue.hpp"
#include "falcon/game/in_game_screen.hpp"
#include "falcon/game/mod_screen.hpp"
#include "falcon/game/mod_screens.hpp"
#include "falcon/game/lighting_audit.hpp"
#include "falcon/game/vanilla_compare.hpp"
#include "falcon/game/screen_services.hpp"
#include "falcon/util/options_file.hpp"
#include "falcon/util/task_pool.hpp"
#include "falcon/util/text_util.hpp"
#include "falcon/world/new_world.hpp"
#include "falcon/game/edition_badge.hpp"
#include "falcon/game/panorama.hpp"
#include "falcon/game/splash_manager.hpp"
#include "falcon/ui/sprite_manager.hpp"
#include "falcon/game/title_screen.hpp"
#include "falcon/ui/confirm_screen.hpp"
#include "falcon/world/level_info.hpp"
#include "falcon/version.hpp"
#include "falcon/game/mod_content_apply.hpp"
#include "falcon/jvm/mod_runtime.hpp"
#include "falcon/mods/wasm/mod_host.hpp"

#include <algorithm>
#include <array>
#include <future>
#include <typeinfo>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <functional>
#include <memory>
#include <random>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <vector>

namespace falcon {
namespace {

// The game's class of a screen, from the C++ class (Itanium names: "N6falcon11TitleScreenE" is falcon::TitleScreen): Falcon's screens carry the game's names, which is what a mod tests the
// screen against (screen instanceof TitleScreen).
std::string minecraftScreenClass(const char* mangled) {
    std::string name;
    const char* p = mangled;
    if (*p == 'N') ++p;
    while (*p >= '0' && *p <= '9') {
        int length = 0;
        while (*p >= '0' && *p <= '9') length = length * 10 + (*p++ - '0');
        name.assign(p, static_cast<std::size_t>(length));
        p += length;
    }
    if (name.empty()) return "net/minecraft/client/gui/screens/Screen";
    static const char* const kOptions[] = {"OptionsScreen", "VideoSettingsScreen", "SoundOptionsScreen", "ControlsScreen", "KeyBindsScreen", "LanguageSelectScreen", "SkinCustomizationScreen", "AccessibilityOptionsScreen", "OnlineOptionsScreen", "ChatOptionsScreen", "MouseSettingsScreen"};
    for (const char* option : kOptions) {
        if (name == option) return "net/minecraft/client/gui/screens/options/" + name;
    }
    if (name == "SelectWorldScreen" || name == "CreateWorldScreen" || name == "EditWorldScreen") return "net/minecraft/client/gui/screens/worldselection/" + name;
    if (name == "JoinMultiplayerScreen" || name == "ConnectScreen") return "net/minecraft/client/gui/screens/multiplayer/" + name;
    if (name == "InventoryScreen" || name == "CreativeModeInventoryScreen" || name == "CraftingScreen" || name == "FurnaceScreen") return "net/minecraft/client/gui/screens/inventory/" + name;
    return "net/minecraft/client/gui/screens/" + name;
}

}  // namespace

namespace {

constexpr const char* kGameVersion = "26.4";

bool saveFrame(const std::filesystem::path& file, int width, int height) {
    std::vector<unsigned char> pixels(static_cast<std::size_t>(width) *
                                      static_cast<std::size_t>(height) * 4);
    gl::PixelStorei(gl::PACK_ALIGNMENT, 1);
    gl::ReadPixels(0, 0, width, height, gl::RGBA, gl::UNSIGNED_BYTE, pixels.data());

    // OpenGL rows run bottom to top.
    const std::size_t stride = static_cast<std::size_t>(width) * 4;
    for (int y = 0; y < height / 2; ++y) {
        auto* top = pixels.data() + static_cast<std::size_t>(y) * stride;
        auto* bottom = pixels.data() + static_cast<std::size_t>(height - 1 - y) * stride;
        std::swap_ranges(top, top + stride, bottom);
    }
    // The framebuffer has no meaningful alpha.
    for (std::size_t i = 3; i < pixels.size(); i += 4) pixels[i] = 255;
    return writePng(file, width, height, pixels.data());
}

// --cam-path: the keyframes a pinned camera follows, so a recorded run is one continuous move instead of one shot per launch.
// A line is "seconds x y z yaw pitch" ("#" starts a comment, blank lines are skipped). The pose is sampled along a Catmull-Rom
// curve, which keeps the speed continuous across a key: straight lines between keys stop and start at every one of them, which
// reads as a stutter. The times are when the move should be at each key, so a hold is two keys with the same pose, and slowing
// down into a key is two keys close together in space with more time between them.
struct CameraKey {
    double seconds = 0.0;
    std::array<double, 6> pose{};  // x, y, z, yaw (unwrapped, so a turn through the wrap goes the short way), pitch, and the yaw as written
};

class CameraPath {
public:
    [[nodiscard]] bool empty() const { return keys_.empty(); }
    [[nodiscard]] std::size_t size() const { return keys_.size(); }

    bool load(const std::filesystem::path& file, std::string& error) {
        std::ifstream in(file);
        if (!in) {
            error = "cannot read " + file.generic_string();
            return false;
        }
        std::string line;
        int lineNumber = 0;
        while (std::getline(in, line)) {
            ++lineNumber;
            if (const auto hash = line.find('#'); hash != std::string::npos) line.erase(hash);
            std::istringstream fields(line);
            CameraKey key;
            if (!(fields >> key.seconds >> key.pose[0] >> key.pose[1] >> key.pose[2] >> key.pose[5] >> key.pose[4])) {
                if (fields >> std::ws && !fields.eof()) {  // (some text, but not a keyframe)
                    error = file.generic_string() + ":" + std::to_string(lineNumber) + ": expected \"seconds x y z yaw pitch\"";
                    return false;
                }
                continue;  // (a blank line)
            }
            key.pose[3] = key.pose[5];
            if (!keys_.empty()) {  // (take the short way round from the key before, so 350 to 10 is a 20 degree turn and not 340)
                while (key.pose[3] - keys_.back().pose[3] > 180.0) key.pose[3] -= 360.0;
                while (key.pose[3] - keys_.back().pose[3] < -180.0) key.pose[3] += 360.0;
                if (key.seconds < keys_.back().seconds) {
                    error = file.generic_string() + ":" + std::to_string(lineNumber) + ": the keys are out of order (times must not go backwards)";
                    return false;
                }
            }
            keys_.push_back(key);
        }
        if (keys_.empty()) {
            error = file.generic_string() + ": no keyframes";
            return false;
        }
        return true;
    }

    // The pose at `seconds`, clamped to the ends (before the first key and after the last one the camera holds still).
    [[nodiscard]] std::array<double, 5> sample(double seconds) const {
        const std::size_t n = keys_.size();
        std::array<double, 5> out{};
        auto take = [&](const CameraKey& key, double weight) {
            const std::array<double, 6>& p = key.pose;
            for (std::size_t k = 0; k < out.size(); ++k) out[k] += p[k] * weight;
        };
        if (n == 1 || seconds <= keys_.front().seconds) {
            take(keys_.front(), 1.0);
        } else if (seconds >= keys_.back().seconds) {
            take(keys_.back(), 1.0);
        } else {
            std::size_t i = 0;
            while (i + 2 < n && keys_[i + 1].seconds <= seconds) ++i;
            const CameraKey& p1 = keys_[i];
            const CameraKey& p2 = keys_[i + 1];
            const CameraKey& p0 = keys_[i > 0 ? i - 1 : 0];
            const CameraKey& p3 = keys_[i + 2 < n ? i + 2 : n - 1];
            const double span = p2.seconds - p1.seconds;
            const double u = span > 0.0 ? std::clamp((seconds - p1.seconds) / span, 0.0, 1.0) : 0.0;
            const double u2 = u * u, u3 = u2 * u;
            // Catmull-Rom (the game's own camera-curve shape: a cubic through p1 and p2 whose speed comes from their neighbours).
            const double w0 = 0.5 * (-u + 2.0 * u2 - u3);
            const double w1 = 0.5 * (2.0 - 5.0 * u2 + 3.0 * u3);
            const double w2 = 0.5 * (u + 4.0 * u2 - 3.0 * u3);
            const double w3 = 0.5 * (-u2 + u3);
            take(p0, w0);
            take(p1, w1);
            take(p2, w2);
            take(p3, w3);
        }
        out[4] = std::clamp(out[4], -90.0, 90.0);  // (pitch)
        // (the yaw was unwrapped for the curve: take it back to the game's -180..180, which is the same heading)
        out[3] = std::fmod(out[3], 360.0);
        if (out[3] > 180.0) out[3] -= 360.0;
        if (out[3] < -180.0) out[3] += 360.0;
        return out;
    }

private:
    std::vector<CameraKey> keys_;
};

// Screen changes requested by buttons are applied between frames.
class ClientNavigator final : public ScreenNavigator {
public:
    ClientNavigator(Window& window, std::function<void()> buttonClick)
        : window_(window), buttonClick_(std::move(buttonClick)) {}

    void push(std::unique_ptr<Screen> screen) override { pendingPush_ = std::move(screen); }
    void pop() override { pendingPop_ = true; }
    void quit() override { window_.requestClose(); }
    void playButtonClick() override {
        if (buttonClick_) buttonClick_();
    }
    [[nodiscard]] bool isShiftDown() const override { return holdShift_ || window_.shiftDown(); }
    [[nodiscard]] bool isControlDown() const override { return window_.keyDown(341) || window_.keyDown(345); }  // GLFW left / right control
    void setHoldShift(bool hold) { holdShift_ = hold; }  // --shift
    [[nodiscard]] UiContext& ui() override { return *ui_; }
    void setUi(UiContext& context) { ui_ = &context; }  // set before the first screen is built
    void setButtonClick(std::function<void()> callback) { buttonClick_ = std::move(callback); }

    // Applies pending changes to `stack` (root screen at index 0). Returns true if the top
    // screen changed and therefore needs its widgets rebuilt.
    bool apply(std::vector<std::unique_ptr<Screen>>& stack) {
        bool changed = false;
        if (pendingPop_ && stack.size() > 1) {
            stack.pop_back();
            changed = true;
        }
        pendingPop_ = false;
        if (pendingPush_) {
            stack.push_back(std::move(pendingPush_));
            changed = true;
        }
        return changed;
    }

private:
    Window& window_;
    std::function<void()> buttonClick_;
    UiContext* ui_ = nullptr;
    std::unique_ptr<Screen> pendingPush_;
    bool pendingPop_ = false;
    bool holdShift_ = false;
};

}  // namespace

Client::Client(ClientOptions options) : options_(std::move(options)) {}

std::string_view Client::name() const noexcept { return "Falcon"; }
std::string_view Client::version() const noexcept { return FALCON_VERSION_STRING; }

int Client::run() {
    std::printf("%s v%s (targeting Minecraft Java %s)\n", name().data(), version().data(),
                kGameVersion);

    // ---- find the game assets -------------------------------------------------------------
    const AssetSearchResult search = locateAssets(options_.assetsDir);
    if (!search.location) {
        std::string message = std::string("Could not find the Minecraft ") + kGameVersion +
                              " assets.\n\n";
        for (const std::string& note : search.notes) message += "- " + note + "\n";
        message +=
            "\nPass --assets <dir> (or set FALCON_ASSETS_DIR) pointing at an unpacked 'assets' "
            "folder.";
        if (options_.capturePath || options_.recordPath || options_.background) {  // scripted runs never open a dialog
            std::fprintf(stderr, "[falcon] fatal: %s\n", message.c_str());
        } else {
            showErrorDialog("Falcon - assets not found", message);
        }
        return 2;
    }
    falcon::log::line("assets: %s (%s)\n", search.location->root.generic_string().c_str(),
                search.location->source.c_str());
    if (options_.audioDevices) return runAudioDevices();
    if (options_.audioTest) return runAudioTest(ResourceManager(search.location->root));
    if (options_.auditLighting) {
        const std::filesystem::path auditGameDir = options_.gameDir ? *options_.gameDir : minecraftDir().value_or(".minecraft");
        return runLightingAudit(ResourceManager(search.location->root), search.location->root.parent_path(), auditGameDir / "falcon_cache");
    }

    if (options_.compareVanilla) {
        const std::filesystem::path compareGameDir = options_.gameDir ? *options_.gameDir : minecraftDir().value_or(".minecraft");
        return runVanillaCompare(ResourceManager(search.location->root), search.location->root.parent_path(), compareGameDir / "falcon_cache", *options_.compareVanilla);
    }
    // --mem-report: RAM after each loading step, to see what costs what.
    std::size_t lastMem = processWorkingSetBytes();
    const auto processStart = std::chrono::steady_clock::now() - std::chrono::duration_cast<std::chrono::steady_clock::duration>(
        std::chrono::duration<double, std::milli>(millisSinceProcessStart()));  // the OS-side start, not main()
    auto lastStageTime = processStart;
    const auto memStage = [&](const char* what) {
        if (!options_.memReport) return;
        const std::size_t now = processWorkingSetBytes();
        const auto stageNow = std::chrono::steady_clock::now();
        std::printf("[mem] %-26s %7.1f MB  (%+.1f)   t=%5.0f ms  (+%.0f)\n", what, static_cast<double>(now) / 1048576.0,
                    (static_cast<double>(now) - static_cast<double>(lastMem)) / 1048576.0,
                    std::chrono::duration<double, std::milli>(stageNow - processStart).count(),
                    std::chrono::duration<double, std::milli>(stageNow - lastStageTime).count());
        lastStageTime = stageNow;
        lastMem = now;
    };
    memStage("process start");

    // ---- settings and resources ------------------------------------------------------------
    // The game folder and the settings saved in it (read first: they include the language).
    // Settings go to falcon_options.txt (never the real options.txt) whenever a screen is left and
    // when the game closes; automated captures only save when given their own --game-dir, so
    // they never touch the real folder.
    const std::filesystem::path gameDir = options_.gameDir ? *options_.gameDir : minecraftDir().value_or(".minecraft");
    // The mods start first, beside everything else: what they add (blocks, items, keys, assets) has to be in the game's tables before the world opens.
    const std::filesystem::path modsDir = options_.modsDir ? *options_.modsDir : options_.gameDir ? gameDir / "mods" : falconDataDir().value_or(std::filesystem::path(".")) / "mods";
    // Falcon's own mods: the .wasm files beside the resource packs (Falcon's own folder too, the way the packs are looked for in both). They are read from their
    // bytes and started in an interpreter that can reach nothing but the host functions (mods/wasm/mod_host.hpp, docs/mods/sandbox.md); a mod's own settings and
    // its on/off flag are kept in config/ next to saves/.
    std::vector<std::filesystem::path> wasmModFolders{modsDir};
    {
        std::error_code ignored;
        std::filesystem::create_directories(modsDir, ignored);
        if (const auto falconDir = falconDataDir(); falconDir && !options_.gameDir) {
            const std::filesystem::path own = *falconDir / "mods";
            std::filesystem::create_directories(own, ignored);
            if (own != modsDir) wasmModFolders.push_back(own);
        }
    }
    std::shared_ptr<wasm::ModHost> wasmMods = std::make_shared<wasm::ModHost>(wasmModFolders, gameDir / "config");
    wasmMods->scan();  // (before the key binds are made, so that the mods' own keys are in them)
    // A mod may ship its own pictures, models and words in <mods>/<modid>/ beside its module (a resource pack: pack.mcmeta and assets/). The store reads those folders once
    // here and again whenever a mod is switched on or off; what it vouches for is listed in Resource Packs and laid over the player's packs (ModPackStore).
    ModPackStore::instance().setFolders(wasmModFolders, gameDir / "config");
    ModPackStore::instance().scan();
    std::future<std::shared_ptr<jvm::ModHost>> modHostStart = std::async(std::launch::async, [modsDir, gameDir] {
        if (std::getenv("FALCON_NO_MODS") != nullptr) return std::shared_ptr<jvm::ModHost>();
        return std::make_shared<jvm::ModHost>(modsDir, gameDir);
    });
    const std::filesystem::path optionsPath = gameDir / "falcon_options.txt";
    const bool persistOptions = (!options_.capturePath && !options_.recordPath) || options_.gameDir.has_value();
    OptionsFile optionsFile = OptionsFile::load(optionsPath);
    GameOptions gameOptions;
    gameOptions.load(optionsFile);
    // The first start on a modest PC begins with the Fast preset. Settings that were saved are never touched, and neither are automated runs.
    if (persistOptions && !options_.capturePath && !optionsFile.contains("renderDistance") &&
        isModestPc(systemInfo().logicalProcessors, systemInfo().totalMemory)) {
        VideoSettingsScreen::applyPreset(gameOptions, GraphicsPreset::Fast);
        falcon::log::line("first start on a modest PC: using the Fast graphics preset (change it in Video Settings)\n");
    }
    if (options_.language) gameOptions.language = *options_.language;
    std::string savedOptionsText = optionsFile.toString();
    const auto saveOptions = [&] {
        if (!persistOptions) return;
        gameOptions.save(optionsFile);
        const std::string text = optionsFile.toString();
        if (text == savedOptionsText) return;  // nothing changed since the last save
        if (optionsFile.save(optionsPath)) {
            savedOptionsText = text;
        } else {
            falcon::log::line("could not save %s\n", optionsPath.string().c_str());
        }
    };

    // Resource packs change what the loaded resources hold while the game runs (see
    // ResourceReloader), so none of them is const; everything else only ever reads them through
    // const references.
    ResourceManager resources(search.location->root);
    if (options_.dataDir) resources.setDataRoot(*options_.dataDir);

    // ---- start-up loading that needs no OpenGL, on other threads ---------------------------
    // Creating the window and the GL context is the slowest single step (mostly the graphics
    // driver starting up), so everything that only reads and decodes files runs beside it.
    struct LoadedLanguage {
        Language language;
        std::string code;
        std::string warning;  // set when the chosen language could not be loaded and English was used
    };
    // As many decoders as the PC can run beside the main thread (the panorama, language, font, sounds and badge load at once).
    TaskPool loader(std::clamp(std::thread::hardware_concurrency() > 1 ? std::thread::hardware_concurrency() - 1 : 1u, 2u, 8u));
    // The six panorama pictures are the longest jobs, so they go first.
    std::array<std::future<std::optional<Image>>, 6> faceLoad;
    for (unsigned face = 0; face < faceLoad.size(); ++face) {
        faceLoad[face] = loader.submit([&resources, face] { return PanoramaRenderer::decodeFace(resources, face); });
    }
    auto languageLoad = loader.submit([&]() -> LoadedLanguage {
        try {
            return {Language::load(resources, gameOptions.language), gameOptions.language, {}};
        } catch (const std::exception& e) {  // a missing translation falls back to English
            return {Language::load(resources, "en_us"), "en_us", e.what()};
        }
    });
    auto fontLoad = loader.submit([&] { return Font::prepare(resources, "default"); });
    auto soundsLoad = loader.submit([&] { return SoundRegistry::load(resources); });
    auto splashLoad = loader.submit([&] { return SplashManager(resources); });
    // This is the C++ edition: the "JAVA EDITION" badge under the logo is regenerated from the
    // game's own lettering (the original texture is never modified on disk).
    auto badgeLoad = loader.submit([&]() -> std::optional<Image> {
        return options_.keepJavaEdition ? std::nullopt : buildCppEditionBadge(resources);
    });

    // ---- --record: a video of the world ------------------------------------------------------
    // A recorded run is on a clock of its own (see --record): every frame lives exactly 1/--record-fps, so the frames put
    // together at that rate are the world at real speed, and the same command makes the same frames again.
    CameraPath cameraPath;
    if (options_.cameraPath) {
        std::string why;
        if (!cameraPath.load(*options_.cameraPath, why)) {
            std::fprintf(stderr, "[falcon] fatal: --cam-path: %s\n", why.c_str());
            return 2;
        }
        falcon::log::line("camera path: %zu keyframes from %s\n", cameraPath.size(), options_.cameraPath->generic_string().c_str());
    }
    if (options_.recordPath) {
        std::error_code makeError;
        std::filesystem::create_directories(*options_.recordPath, makeError);
        if (makeError) {
            std::fprintf(stderr, "[falcon] fatal: --record: cannot make %s: %s\n", options_.recordPath->generic_string().c_str(), makeError.message().c_str());
            return 2;
        }
    }

    // ---- window and GL (declared first, so it is destroyed last) --------------------------
    // Captures are automated runs: keep their window hidden and unfocused so they never appear over
    // whatever the person is doing. --background does the same for any other run. A normal run starts
    // hidden too and is shown with its first finished frame, so nothing blank is ever on screen.
    const bool background = options_.background || options_.capturePath.has_value() || options_.recordPath.has_value();
    Window window(options_.width, options_.height, "Falcon", background, /*startHidden=*/true, options_.borderless, options_.graphicsApi.value_or(gameOptions.graphicsApi));
    memStage("window + GL context");
    window.setIconFromExecutable();  // the Falcon icon linked into the exe
    memStage("window icon");
    // The Graphics API setting: what was chosen, and what the game really draws with (the backend registry says which APIs this build has).
    {
        const std::string& apiNote = window.graphicsApiNote();
        falcon::log::line("graphics API: %s%s%s\n", std::string(graphicsApiId(window.graphicsApi())).c_str(), apiNote.empty() ? "" : " - ", apiNote.c_str());
    }
    {
        // (the prefix names the OpenGL path only: Vulkan and Direct3D draw through their own backends)
        const GraphicsApi api = window.graphicsApi();
        const bool glPath = api == GraphicsApi::OpenGL || api == GraphicsApi::OpenGL31;
        falcon::log::line("%s%s on %s\n", glPath ? "OpenGL " : "", reinterpret_cast<const char*>(gl::GetString(gl::VERSION)),
                    reinterpret_cast<const char*>(gl::GetString(gl::RENDERER)));
    }

    // ---- the picture --record draws into ------------------------------------------------------
    // A window cannot be larger than the screen, and the OS clamps it: a 9:16 video at 1080x1920 (twice the height of a 1080p
    // display) came out 1080x1061 that way. The frames are therefore drawn into a framebuffer of the size asked for and read
    // from that, so the window's size stops mattering. OpenGL only: the Vulkan emulation's framebuffers carry no depth buffer.
    unsigned recordFbo = 0;
    unsigned recordColor = 0;
    unsigned recordDepth = 0;
    int recordWidth = 0;
    int recordHeight = 0;
    if (options_.recordPath) {
        constexpr gl::GLenum kDepthStencilAttachment = 0x821A;  // GL_DEPTH_STENCIL_ATTACHMENT
        constexpr gl::GLenum kDepthStencil = 0x84F9;            // GL_DEPTH_STENCIL
        constexpr gl::GLenum kDepth24Stencil8 = 0x88F0;         // GL_DEPTH24_STENCIL8
        constexpr gl::GLenum kUnsignedInt248 = 0x84FA;          // GL_UNSIGNED_INT_24_8
        if (!gfxCaps().offscreenTargets) {
            falcon::log::warn("record", "--record draws its frames off screen, and this graphics API has no offscreen target with a depth buffer: this run writes the window's %dx%d instead (--graphics-api opengl makes a full-size video)", options_.width, options_.height);
        } else {
            recordWidth = std::clamp(options_.width, 16, 4096);  // (every card this runs on has at least a 4096 texture)
            recordHeight = std::clamp(options_.height, 16, 4096);
            gl::GenTextures(1, &recordColor);
            gl::BindTexture(gl::TEXTURE_2D, recordColor);
            gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<gl::GLint>(gl::RGBA8), recordWidth, recordHeight, 0, gl::RGBA, gl::UNSIGNED_BYTE, nullptr);
            gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<gl::GLint>(gl::NEAREST));
            gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<gl::GLint>(gl::NEAREST));
            gl::GenTextures(1, &recordDepth);
            gl::BindTexture(gl::TEXTURE_2D, recordDepth);
            gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<gl::GLint>(kDepth24Stencil8), recordWidth, recordHeight, 0, kDepthStencil, kUnsignedInt248, nullptr);
            gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<gl::GLint>(gl::NEAREST));
            gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<gl::GLint>(gl::NEAREST));
            gl::BindTexture(gl::TEXTURE_2D, 0);
            gl::GenFramebuffers(1, &recordFbo);
            gl::BindFramebuffer(gl::FRAMEBUFFER, recordFbo);
            gl::FramebufferTexture2D(gl::FRAMEBUFFER, gl::COLOR_ATTACHMENT0, gl::TEXTURE_2D, recordColor, 0);
            gl::FramebufferTexture2D(gl::FRAMEBUFFER, kDepthStencilAttachment, gl::TEXTURE_2D, recordDepth, 0);
            const unsigned status = gl::CheckFramebufferStatus(gl::FRAMEBUFFER);
            gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
            if (status != gl::FRAMEBUFFER_COMPLETE) {
                falcon::log::warn("record", "a %dx%d framebuffer to record into is not complete here (%#x): the frames are the window's size", recordWidth, recordHeight, status);
                recordFbo = 0;
            } else {
                falcon::log::line("recording into a %dx%d framebuffer of its own (the window is %dx%d)\n", recordWidth, recordHeight, options_.width, options_.height);
            }
        }
    }

    {
        int ww = 0;
        int wh = 0;
        int fw = 0;
        int fh = 0;
        window.windowSize(ww, wh);
        window.framebufferSize(fw, fh);
        falcon::log::line("window %dx%d, framebuffer %dx%d\n", ww, wh, fw, fh);
        const auto glText = [](gl::GLenum name) {
            const auto* text = reinterpret_cast<const char*>(gl::GetString(name));
            return text != nullptr ? std::string(text) : std::string("unknown");
        };
        falcon::log::info("gpu", "vendor %s; renderer %s; version %s; shading language %s", glText(gl::VENDOR).c_str(), glText(gl::RENDERER).c_str(), glText(gl::VERSION).c_str(),
                          glText(0x8B8C).c_str());  // (GL_SHADING_LANGUAGE_VERSION)
        falcon::log::info("options", "render distance %d, simulation %d, LODs %s (%d chunks, detail %d), vsync %s, max framerate %d, GUI scale %d, language %s", gameOptions.renderDistance,
                          gameOptions.simulationDistance, gameOptions.lodsEnabled ? "on" : "off", gameOptions.lodChunkRadius, gameOptions.lodDetail, gameOptions.enableVsync ? "on" : "off",
                          gameOptions.framerateLimit, gameOptions.guiScale, gameOptions.language.c_str());
    }

    // ---- turn the loaded data into GL objects and screens ---------------------------------
    LoadedLanguage loadedLanguage = languageLoad.get();
    if (!loadedLanguage.warning.empty()) {
        falcon::log::line("language %s: %s; using English\n", gameOptions.language.c_str(), loadedLanguage.warning.c_str());
        gameOptions.language = loadedLanguage.code;
    }
    Language language = std::move(loadedLanguage.language);
    std::shared_ptr<jvm::ModHost> modHost;
    ResourceManager::PackList modPacks;
    try {
        modHost = modHostStart.get();
    } catch (const std::exception& e) {
        falcon::log::line("mods: %s\n", e.what());
    }
    if (modHost && !modHost->mods().empty()) {
        for (const auto& mod : modHost->mods()) {
            const jvm::ModReport& r = mod->report();
            falcon::log::line("mods: %s: %.1f ms, %zu item(s), %zu block(s), %zu key(s), %zu handler(s)%s%s\n", r.modId.c_str(), r.milliseconds, mod->content().items.size(), mod->content().blocks.size(), mod->content().keys.size(),
                              r.events.size(), r.error.empty() ? "" : ", stopped: ", r.error.c_str());
        }
        modPacks = modHost->resourcePacks();
        resources.setPacks(modPacks);  // (their assets, under the packs the player selects)
    }
    // The namespaces the mods translate in, both kinds: what the VM mods bring from their jars, and the mods that ship a pack of their own (assets/<modid>/lang/...). Their
    // files are merged into every language from here on (Language::setModNamespaces), and into the one loaded already.
    {
        std::vector<std::string> modNamespaces = modHost ? modHost->namespaces() : std::vector<std::string>{};
        for (const std::string& ns : ModPackStore::instance().namespaces()) {
            if (std::find(modNamespaces.begin(), modNamespaces.end(), ns) == modNamespaces.end()) modNamespaces.push_back(ns);
        }
        Language::setModNamespaces(modNamespaces);
        if (!modNamespaces.empty()) language.mergeMods(resources, gameOptions.language);
    }
    // The mods' keys (both kinds) go into the game's key table in one go, before the player's own bindings are read over them.
    {
        std::vector<ModKeyMapping> modKeys = modHost ? modKeyMappings(modHost.get()) : std::vector<ModKeyMapping>{};
        for (const ModKeyMapping& key : modKeyMappings(wasmMods.get())) modKeys.push_back(key);
        if (!modKeys.empty()) registerModKeyMappings(modKeys);
    }
    gameOptions.keyBindings.load(optionsFile);              // (the keys they asked for, on what the player saved for them)
    if (wasmMods->scanError().empty()) {
        for (const wasm::ModEntry& mod : wasmMods->mods()) {
            falcon::log::line("mods (wasm): %s %s: %s%s%s\n", mod.manifest.id.c_str(), mod.manifest.version.c_str(),
                              mod.state == wasm::ModState::Loaded ? "loaded" : mod.state == wasm::ModState::Disabled ? "switched off" : "not run",
                              mod.reason.empty() ? "" : ", ", mod.reason.c_str());
        }
    } else {
        falcon::log::line("mods (wasm): %s\n", wasmMods->scanError().c_str());
    }
    memStage("language");
    Font font = Font::fromData(fontLoad.get());
    memStage("font");
    for (const std::string& w : font.warnings()) falcon::log::line("font: %s\n", w.c_str());
    falcon::log::line("loaded %zu language strings\n", language.size());

    TextureManager textures(resources);
    if (!options_.keepJavaEdition) {
        const std::optional<Image> badge = badgeLoad.get();
        if (badge) textures.add(kEditionTexturePath, *badge);
        falcon::log::line("title badge: %s\n",
                    badge ? "C++ EDITION" : "kept the original (unexpected edition.png layout)");
    }
    memStage("textures + badge");
    // The vignette (Video Settings > Other) is the game's own picture: a grey that darkens what lies under it. It is turned into black with that much alpha
    // once, so that the GUI's ordinary alpha blending darkens the edges by exactly what the picture asks for (black over a colour leaves it times 1 - alpha).
    int vignetteWidth = 0, vignetteHeight = 0;
    const bool hasVignette = [&] {
        const auto bytes = resources.readBytes(ResourceLocation("minecraft", "textures/misc/vignette.png"));
        if (!bytes) return false;
        std::optional<Image> picture = decodePng(*bytes);
        if (!picture || picture->empty()) return false;
        for (std::size_t i = 0; i + 3 < picture->rgba.size(); i += 4) {
            const unsigned char darken = picture->rgba[i];  // (the picture is grey, and its grey is how much the edges are darkened: GameRenderer blends dst * (1 - src))
            picture->rgba[i] = picture->rgba[i + 1] = picture->rgba[i + 2] = 0;
            picture->rgba[i + 3] = darken;
        }
        vignetteWidth = picture->width;
        vignetteHeight = picture->height;
        textures.add("falcon:vignette", *picture);
        return true;
    }();
    SpriteManager sprites(resources);
    memStage("sprites");
    GuiRenderer guiRenderer;
    memStage("gui renderer");
    PanoramaRenderer panoramaRenderer([&faceLoad](unsigned face) -> Image {
        auto image = faceLoad[face].get();
        if (!image) throw std::runtime_error("missing or broken panorama face " + PanoramaRenderer::faceLocation(face).toString());
        return std::move(*image);
    });
    memStage("panorama renderer");
    GuiGraphics graphics(guiRenderer, sprites, textures, font);
    // The Highest FPS Test's label: the rate in the corner. It stands in for the F3 screen, which costs the frames it reports.
    const auto drawHighestFpsLabel = [](GuiGraphics& g) {
        const double fps = falcon::fps_test::fps();
        // The whole number, in thousands groups: this test's rate is hundreds of millions and "241.38 M" is the one number it
        // exists to show. (It is built by hand because the game draws text with its own font.)
        std::string digits = std::to_string(static_cast<unsigned long long>(fps));
        for (std::ptrdiff_t at = static_cast<std::ptrdiff_t>(digits.size()) - 3; at > 0; at -= 3) digits.insert(static_cast<std::size_t>(at), ",");
        char rate[96];
        std::snprintf(rate, sizeof(rate), "Highest FPS Test  %s fps", digits.c_str());
        char timing[48];
        const double millis = falcon::fps_test::millis();
        if (millis < 0.01) std::snprintf(timing, sizeof(timing), "%.4f ms a frame", millis);
        else std::snprintf(timing, sizeof(timing), "%.2f ms a frame", millis);
        const int width = std::max(g.textWidth(rate), g.textWidth("frames made; the world is not drawn")) + 10;
        g.fill(2, 2, static_cast<float>(width), 46, 0xB4000000u);
        g.text(rate, 6.0f, 6.0f, 0xFFFFFFFFu);
        g.text(timing, 6.0f, 19.0f, 0xFFA8A8A8u);
        g.text("frames made; the world is not drawn", 6.0f, 32.0f, 0xFFA8A8A8u);
    };
    Panorama panorama(panoramaRenderer);
    SplashManager splashes = splashLoad.get();
    memStage("splashes");

    // ---- title screen ---------------------------------------------------------------------
    std::mt19937 rng(options_.seed ? *options_.seed : std::random_device{}());
    const std::time_t nowTime = std::time(nullptr);
    const std::tm* today = std::localtime(&nowTime);

    TitleScreenOptions titleOptions;
    titleOptions.splash = splashes.pick(today->tm_mon + 1, today->tm_mday, rng);
    titleOptions.fadeIn = true;
    titleOptions.easterEggLogo = std::uniform_real_distribution<float>(0.0f, 1.0f)(rng) < 1.0e-4f;
    titleOptions.versionText = std::string("Minecraft ") + kGameVersion;

    // ---- sound -----------------------------------------------------------------------------
    // Captures are silent by default so automated runs never play through your speakers. The output
    // device is opened on a background thread (the saved device, else the system default), so
    // start-up never waits for the OS audio stack; sounds are no-ops until it is ready.
    const bool silent = options_.mute || ((options_.capturePath || options_.recordPath) && !options_.forceAudio);
    AudioEngine audio(silent ? AudioEngine::Mode::Offline : AudioEngine::Mode::Deferred);
    if (silent) {
        falcon::log::line("audio: muted\n");
    } else {
        audio.selectDevice(gameOptions.audioDevice);
        audio.refreshDevices();  // so the Device button already knows the outputs when it is opened
    }
    memStage("audio (opening)");
    const unsigned soundSeed = options_.seed ? *options_.seed : std::random_device{}();
    SoundSystem sounds(resources, audio, gameOptions, soundSeed, soundsLoad.get());
    MusicManager music(sounds, gameOptions, soundSeed + 1);
    falcon::log::line("sounds.json: %zu events\n", sounds.registry().size());
    memStage("sounds.json");

    ClientNavigator navigator(window, [&sounds] { sounds.playButtonClick(); });

    // "Now playing" toast: shown when a menu track starts, if the Music Toast option allows it.
    if (options_.musicToast) gameOptions.musicToast = MusicToast::PauseAndToast;
    NowPlayingToast nowPlayingToast;
    double nowMillis = 0.0;  // the loop's clock, for callbacks that fire inside music.update()
    double fpsTestStartedMillis = 0.0;  // --fps-test: when the test started, so it can end by itself
    std::uint64_t fpsTestFramesTotal = 0;  // every frame the Highest FPS Test made, for the report at the end
    music.onTrackStarted = [&](const std::string& track) {
        if (gameOptions.musicToast != MusicToast::PauseAndToast) return;
        std::string key = track;
        std::replace(key.begin(), key.end(), '/', '.');  // music/game/ebb -> music.game.ebb
        nowPlayingToast.show(language.get(key), nowMillis);
    };
    // The resource packs the Resource Packs screen can list: the built-ins plus whatever is in
    // <.minecraft>/resourcepacks.
    // (and in Falcon's own folder, %LOCALAPPDATA%\\Falcon\\resourcepacks, which is made here like the game makes its own at startup so that there is a place to put them)
    std::vector<std::filesystem::path> extraPackFolders;
    // The packs a mod ships in <mods>/<modid>/ are not a folder of the player's: they are found, checked and listed by ModPackStore (read above), because they go with the
    // mod, sit over the player's packs and cannot be reordered - a pack folder here would be one the player could move, take off, or copy in without the mod.
    if (const auto falconDir = falconDataDir(); falconDir && !options_.gameDir) {
        extraPackFolders.push_back(*falconDir / "resourcepacks");
        std::error_code ignored;
        std::filesystem::create_directories(extraPackFolders.back(), ignored);
    }
    if (!options_.gameDir) {
        std::error_code ignored;
        std::filesystem::create_directories(gameDir / "resourcepacks", ignored);
    }
    PackRepository packs = PackRepository::load(language, search.location->root, gameDir, std::move(extraPackFolders));
    falcon::log::line("resource packs: %zu available\n", packs.packs().size());
    // The shader packs the Shaders page installs and turns on (their own folder, as with Iris).
    ShaderPacks shaderPacks(gameDir / "shaderpacks");
    falcon::log::line("shader packs: %zu available\n", shaderPacks.packs().size());
    // The world's picture through the chosen pack: compiled once, then one pass per frame.
    ShaderPipeline shaderPipeline;
    const auto applyShaderPack = [&] {
        const std::string& id = gameOptions.shaderPack;
        // (until a pack that names its own block ids is loaded: every block is 0)
        installIrisBlockIds(nullptr);
        if (id.empty()) {
            shaderPipeline.clear();
            return;
        }
        // The Vulkan renderer takes only its own ahead-of-time shaders (see src/vulkan/shader_registry.hpp):
        // a pack's GLSL cannot be compiled for it, so none is applied there (the Shaders page says so).
        if (!gfxCaps().shaderPacks) {
            shaderPipeline.clear();
            falcon::log::line("shaders: '%s' needs the OpenGL 3.3 renderer; this graphics API cannot run it\n", id.c_str());
            return;
        }
        const ShaderPackInfo* pack = shaderPacks.find(id);
        if (pack == nullptr) {
            shaderPipeline.clear();
            falcon::log::line("shaders: no pack called '%s'\n", id.c_str());
            return;
        }
        // An Iris/OptiFine pack: its own programs, preprocessed and compiled, over its colortex buffers.
        if (pack->iris) {
            std::string error;
            if (shaderPipeline.setIrisPrograms(readIrisPrograms(shaderPacks, *pack), pack->name, error)) {
                // (after load(): the pack's switches, const values and buffer sizes belong to that pack)
                shaderPipeline.setIrisProperties(readIrisProperties(shaderPacks, *pack));
                shaderPipeline.setIrisTextures(readIrisTextures(shaderPacks, *pack));
                shaderPipeline.setIrisComputedValues(readIrisComputedValues(shaderPacks, *pack));
                installIrisBlockIds(readIrisBlockIds(shaderPacks, *pack));
                if (!error.empty()) falcon::log::line("shaders: '%s': %s\n", pack->name.c_str(), error.c_str());
                return;
            }
            falcon::log::line("shaders: '%s': %s\n", pack->name.c_str(), error.c_str());
        }
        // Fall back to Falcon native
        if (!pack->native) {
            shaderPipeline.clear();
            falcon::log::line("shaders: no usable pack called '%s'\n", id.c_str());
            return;
        }
        shaderPipeline.setShader(shaderPacks.shaderSource(*pack), pack->name);
    };
    memStage("resource pack list");

    // Applies a new pack selection in the background; update() below swaps it in between frames. The language namespaces are asked for again with every request, so that a
    // mod's translations are there when its pack comes or goes while the game runs.
    ResourceReloader reloader(ReloadTargets{resources, packs, language, font, textures, sprites,
                                            panoramaRenderer, splashes, sounds, !options_.keepJavaEdition,
                                            gameOptions.language, modPacks,
                                            [modHost] {
                                                std::vector<std::string> namespaces = modHost ? modHost->namespaces() : std::vector<std::string>{};
                                                for (const std::string& ns : ModPackStore::instance().namespaces()) {
                                                    if (std::find(namespaces.begin(), namespaces.end(), ns) == namespaces.end()) namespaces.push_back(ns);
                                                }
                                                return namespaces;
                                            }});
    int framebufferNowW = options_.width;  // the window's current size, for the GUI Scale button's range
    int framebufferNowH = options_.height;
    ScreenServices services{language, font, panorama, gameOptions, sounds, music, packs, {}, gameDir, {}, {},
                            loadLanguageList(resources), nullptr, {}, {}, "Player", {}, {}, {}, {}, {}, nullptr, {}, {}, {}, {}, {}};
    services.modsDir = modsDir;
    services.mods = modHost;
    services.wasmMods = wasmMods;
    services.shaders = &shaderPacks;
    services.graphicsApi = window.graphicsApi();
    services.shadersChanged = applyShaderPack;
    services.shaderError = [&shaderPipeline] { return shaderPipeline.error(); };
    services.shaderActive = [&shaderPipeline] { return shaderPipeline.active(); };
    if (modHost && !modHost->mods().empty()) {
        jvm::HostState hostState;  // (what the mods may ask the client before a world is open: the language and the font)
        hostState.textWidth = [&font](const std::string& text) { return font.width(text); };
        hostState.translate = [&language](const std::string& key) { return language.get(key); };
        modHost->setHost(hostState);
        modHost->clientStarted();  // (ClientLifecycleEvents.CLIENT_STARTED)
    }
    // Every screen, once it has built its own widgets: Falcon's own mods hear that it opened (kEventScreenOpened), and the VM mods' buttons are added (ScreenEvents.AFTER_INIT).
    Screen::setPostInitHook([modHost, wasmMods](Screen& screen) {
        const std::string name = minecraftScreenClass(typeid(screen).name());
        if (wasmMods && !wasmMods->busy()) wasmMods->screenOpened(name);
        if (!modHost) return;
        for (const jvm::ModHost::HostWidget& w : modHost->screenOpened(name, screen.width(), screen.height())) {
            jvm::ModInstance* mod = w.mod;
            const int id = w.widget.id;
            screen.addExternalButton(w.widget.label, Rect{w.widget.x, w.widget.y, w.widget.width, w.widget.height}, [mod, id] { mod->pressWidget(id); });
        }
    });
    if (options_.username && !options_.username->empty()) services.playerName = *options_.username;
    if (options_.uuid) services.playerUuid = *options_.uuid;
    services.accessToken = options_.accessToken;
    services.assetText = [&resources](const std::string& id) {
        const ResourceLocation loc = ResourceLocation::parse(id);
        return resources.readText(loc).value_or(std::string());
    };
    services.maxGuiScale = [&] { return calculateGuiScale(framebufferNowW, framebufferNowH, /*requested=*/0, false); };
    services.videoModes = [&window] { return window.videoModes(); };
    GameUiContext gameUi(services);  // what the UI library needs from the game
    navigator.setUi(gameUi);
    services.packsChanged = [&] { reloader.request(gameOptions.resourcePacks, gameOptions.language); };
    // The saved selection, with the packs the mods ship and a server's over it. Asked for even when the player has selected nothing: without that a mod's pack would only
    // load the first time the Resource Packs screen is closed. request() sees that the stack is already the one on (the mods' assets, and the game's) and does nothing then.
    reloader.request(gameOptions.resourcePacks, gameOptions.language);
    applyShaderPack();  // the saved shader pack (compiled now, before the first world)

    // The world being played (null in the menus). Declared before the screens: they hold a pointer to it, so they
    // must be destroyed first. The renderer inside owns GL objects, so it also has to go before the window.
    std::unique_ptr<GameSession> session;
    std::optional<std::string> worldToStart = options_.play;
    std::optional<std::string> serverToJoin = options_.connect;
    bool quitWorldRequested = false;
    std::vector<std::string> pendingEdits = options_.edits;
    std::vector<std::string> pendingGives = options_.give;
    bool testBoatsSpawned = false;
    bool testRailsLaid = false;
    bool testMinecartSpawned = false;
    bool testWinShown = false;
    std::optional<std::array<float, 4>> pendingVitals = options_.vitals;
    // What a mod would put over the HUD, for screenshots of it: the big text, the action bar line and the boss bars (--title, --actionbar, --bossbar).
    std::optional<ScriptedTitle> pendingTitle = options_.title;
    std::optional<std::string> pendingActionBar = options_.actionBar;
    std::vector<ScriptedBossBar> pendingBossBars = options_.bossBars;
    std::vector<std::string> pendingEffects = options_.effects;  // --effect (applied once the world is ready)
    std::optional<long long> pendingTime = options_.dayTime;
    std::optional<std::string> pendingWeather = options_.weather;
    std::optional<double> pendingDropFrom = options_.dropFrom;
    std::optional<std::string> pendingParticles = options_.particles;  // --particles NAME:COUNT:SECONDS
    std::string particleName;                                          // the burst the aid is putting in front of the player just now
    int particleCount = 0;
    double particlesLeft = 0.0;                                        // seconds of the burst still to come
    double particleLogAge = 0.0;                                       // (its line in the log, once a second)
    bool particlesUsed = false;
    navigator.setHoldShift(options_.holdShift);
    bool leftWorld = false;  // a world was played and then quit (a --capture run then no longer waits for one)
    // Leaving a world puts the title screen under the cursor the player just used to press "Save and Quit to Title", and the
    // next press (or a held button that fires again) landed on whatever the title screen has there -- Quit Game among them.
    // Input is ignored for a moment after a world goes, which is the same thing the game does while a screen is changing.
    double ignoreInputUntilMillis = 0.0;
    services.startWorld = [&worldToStart](const std::string& folder) { worldToStart = folder; };
    services.quitWorld = [&quitWorldRequested] { quitWorldRequested = true; };
    services.joinServer = [&serverToJoin](const std::string& address) { serverToJoin = address; };
    std::optional<std::pair<std::string, std::string>> disconnected;  // a server session that ended: the title (a language key) and the reason, shown once the world is gone
    std::vector<std::unique_ptr<Screen>> screens;  // [0] is the main menu; others open on top
    screens.push_back(std::make_unique<TitleScreen>(navigator, services, titleOptions));
    // The screens a mod opens for itself (game/mod_screens.hpp): one window per mod, opened through the navigator like every
    // other screen, and closed the moment the mod or the world behind it is gone.
    ModScreens modScreens(navigator);
    // What a crash report says the client was doing (asked when the program crashes, so they only read): the screen, the window and the world. The guard takes them out again before what
    // they look at is gone.
    struct ContextGuard {
        ~ContextGuard() {
            for (const char* name : {"screen", "window", "options", "world"}) falcon::log::removeContext(name);
        }
    } contextGuard;
    falcon::log::addContext("screen", [&screens] { return screens.empty() ? std::string("(none)") : falcon::log::typeName(typeid(*screens.back())); });
    falcon::log::addContext("window", [&window] {
        int w = 0, h = 0;
        window.framebufferSize(w, h);
        return std::to_string(w) + "x" + std::to_string(h) + " framebuffer, " + std::string(graphicsApiId(window.graphicsApi())) + (window.focused() ? ", focused" : ", not focused");
    });
    falcon::log::addContext("options", [&gameOptions] {
        return "render distance " + std::to_string(gameOptions.renderDistance) + ", LODs " + (gameOptions.lodsEnabled ? std::to_string(gameOptions.lodChunkRadius) + " chunks" : std::string("off")) +
               ", language " + gameOptions.language;
    });
    falcon::log::addContext("world", [&session] { return session ? session->describe() : std::string("no world is open"); });

    // ---- input ----------------------------------------------------------------------------
    int guiScale = 1;
    int guiWidth = 0;
    int guiHeight = 0;
    std::optional<std::pair<double, double>> fakeMouse = options_.mouse;  // debug override
    const auto guiMouse = [&](double& x, double& y) {
        double cx = 0.0;
        double cy = 0.0;
        int ww = 1;
        int wh = 1;
        window.cursorPosition(cx, cy);
        if (fakeMouse) {
            cx = fakeMouse->first;
            cy = fakeMouse->second;
        }
        window.windowSize(ww, wh);
        x = cx * static_cast<double>(guiWidth) / static_cast<double>(std::max(ww, 1));
        y = cy * static_cast<double>(guiHeight) / static_cast<double>(std::max(wh, 1));
    };
    bool leftDown = false;  // drives slider dragging
    window.onMouseButton = [&](int button, int action) {
        constexpr int kRelease = 0;  // GLFW_RELEASE
        constexpr int kPress = 1;    // GLFW_PRESS
        if (nowMillis < ignoreInputUntilMillis) return;  // (see ignoreInputUntilMillis)
        double x = 0.0;
        double y = 0.0;
        guiMouse(x, y);
        // The Highest FPS Test's label is the corner of the screen it draws itself in: a click there stops the test and puts every option back (nothing in the world is pressed).
        if (action == kPress && button == 0 && falcon::fps_test::running() && x >= 2.0 && x < 192.0 && y >= 2.0 && y < 34.0) {
            falcon::fps_test::stop(gameOptions);
            return;
        }
        if (action == kPress) {
            if (button == 0) leftDown = true;
            screens.back()->mouseClicked(x, y, button);
        } else if (action == kRelease) {
            if (button == 0) leftDown = false;
            screens.back()->mouseReleased(x, y, button);
        }
    };
    // F2: a screenshot is taken at the end of the frame; a line at the bottom left says where it went (there is no chat yet).
    bool screenshotRequested = false;
    std::string overlayMessage;
    double overlayUntilMillis = 0.0;
    window.onKey = [&](int key, int action, int mods) {
        constexpr int kEscape = 256;  // GLFW_KEY_ESCAPE
        constexpr int kPress = 1;     // GLFW_PRESS
        constexpr int kRepeat = 2;    // GLFW_REPEAT
        if (nowMillis < ignoreInputUntilMillis) return;  // (see ignoreInputUntilMillis)
        if (action == 0) {            // GLFW_RELEASE: the top screen hears it (the game mode switcher acts when F3 is let go), and so does the world
            screens.back()->keyReleased(key, mods);
            if (session != nullptr) session->onKeyReleased(key);
            return;
        }
        if (action != kPress && action != kRepeat) return;
        // Keys that work on every screen, through whatever key they are bound to (a screen that is waiting for a key to
        // bind gets the key itself, so F11 can be rebound; the chat box gets every key but these two).
        if (action == kPress && !screens.back()->bindingKey()) {
            const auto bound = [&](const char* name) {
                const std::size_t index = keyMappingIndex(name);
                return index < kKeyMappingCount && gameOptions.keyBindings.key(index) == KeyId::keyboard(key);
            };
            if (bound("key.fullscreen")) {
                gameOptions.fullscreen = !window.isFullscreen();  // the main loop applies it
                saveOptions();
                return;
            }
            if (bound("key.screenshot")) {
                screenshotRequested = true;  // taken once the frame is drawn
                return;
            }
            if (bound("key.toggleGui") && !screens.back()->wantsAllKeys()) {
                if (session != nullptr) session->toggleHud();
                return;
            }
        }
        if (key == kEscape) {
            // Escape leaves the screen (Done does the same); the main menu ignores it. A screen that does
            // not close on Escape gets the key itself (Key Binds uses it to unbind the waiting action).
            if (action == kPress) {
                if (screens.back()->shouldCloseOnEsc()) {
                    screens.back()->onClose();
                } else {
                    screens.back()->keyPressed(key, mods);
                }
            }
            return;
        }
        screens.back()->keyPressed(key, mods);
    };
    window.onChar = [&](unsigned int codePoint) { screens.back()->charTyped(codePoint); };
    window.onScroll = [&](double, double yOffset) {
        double x = 0.0;
        double y = 0.0;
        guiMouse(x, y);
        screens.back()->mouseScrolled(x, y, yOffset);
    };
    // A file dropped on the window (a shader pack from the file manager, say) goes to the top screen.
    window.onFilesDropped = [&](const std::vector<std::string>& paths) {
        std::vector<std::filesystem::path> dropped;
        dropped.reserve(paths.size());
        for (const std::string& path : paths) dropped.push_back(pathFromUtf8(path));
        if (!screens.empty()) screens.back()->filesDropped(dropped);
    };

    // ---- main loop ------------------------------------------------------------------------
    std::vector<ScriptedClick> scriptedClicks = options_.clicks;
    std::vector<ScriptedMouse> scriptedMouse = options_.mouseEvents;
    std::vector<ScriptedScroll> scriptedScrolls = options_.scrolls;
    std::vector<ScriptedText> scriptedText = options_.typed;
    std::vector<ScriptedKey> scriptedKeys = options_.keys;
    std::vector<ScriptedPacks> scriptedPacks = options_.packs;
    std::vector<ScriptedHurt> scriptedHurts = options_.hurts;
    std::vector<std::pair<std::string, double>> scriptedCommands = options_.commands;  // --command TEXT@S: a chat command, run once the world is open
    std::vector<std::pair<int, double>> scriptedDistances = options_.renderDistances;
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    auto last = start;
    bool lastVsync = true;
    int lastGuiScaleOption = gameOptions.guiScale;
    int lastFbW = -1;
    int lastFbH = -1;
    bool memFirstFrame = false;
    bool windowShown = false;       // the window opens with the first finished frame
    bool trimAfterShow = false;     // hand back start-up memory once the window is up
    bool audioReported = false;     // the output device opens in the background: say when it is ready
    bool memSteady = false;
    FrameQueue frameQueue;          // keeps an uncapped window from queueing frames far ahead of the graphics card

    bool lastFocused = window.focused();
    // The scripted keys: a tap (--key CODE@SECONDS) is let go of one frame after it is pressed, so that the tick of the frame it lands in
    // sees it down - the gameplay keys are polled once a tick, and a press and a release inside one frame would be gone before that.
    std::vector<std::pair<int, long long>> tapReleases;  // (the key, the frame its release is due)
    long long frameCount = 0;
    // --record: the frame clock the run is written on (see --record). The first frame written is time zero of the video, and
    // everything a script times - --key 87@2 is two seconds in - counts from there.
    const double recordFrameMillis = 1000.0 / static_cast<double>(std::max(1, options_.recordFps));
    const long long recordTotal = options_.recordPath ? std::max(1LL, static_cast<long long>(std::llround(options_.recordSeconds * options_.recordFps))) : 0;
    bool recording = false;
    long long recordWritten = 0;
    double recordSettledAt = -1.0;  // (real milliseconds when the world was first ready: --record-after waits from there)
    while (!window.shouldClose()) {
        ++frameCount;
        // The Highest FPS Test counts the frames the game makes, not the frames the display takes, so it stands above everything
        // a frame would otherwise cost: no world, no HUD, no input poll per frame, no clock per frame. What is left of a frame is a
        // counter and a branch. The world is still stepped (twenty times a second), the picture is still put up (ten times a
        // second, with the rate on it), and the events are still polled there, so the window closes and the label still stops the
        // test. (Only with --fps-test: the label the menus show measures the ordinary frame, which draws the world.)
        if (falcon::fps_test::running()) {
            static double lastCheck = 0.0, lastTick = 0.0, lastPresent = -1.0, lastRate = 0.0;
            static std::uint64_t framesInWindow = 0;
            ++fpsTestFramesTotal;
            ++framesInWindow;
            if ((fpsTestFramesTotal & 255u) == 0) {  // (the clock is read once every 256 frames, not every frame)
                const auto at = Clock::now();
                const double millis = std::chrono::duration<double, std::milli>(at - start).count();
                const bool tickDue = session != nullptr && session->ready() && millis - lastTick >= 50.0;
                const bool presentDue = millis - lastPresent >= 100.0;
                if (tickDue || presentDue) window.pollEvents();
                // A key that changes the window (F11) is handled inside the poll, above; the loop is what applies it, and this
                // path is the loop while the test runs. Without this the test's key bindings looked dead: F11 turned fullscreen
                // "on" in the options and nothing happened.
                if (gameOptions.enableVsync != lastVsync) {
                    lastVsync = gameOptions.enableVsync;
                    window.setVsync(lastVsync);
                }
                if (gameOptions.fullscreen != window.isFullscreen()) window.setFullscreen(gameOptions.fullscreen);
                if (tickDue) {
                    int width = 0, height = 0;
                    window.framebufferSize(width, height);
                    session->update((millis - lastTick) / 1000.0, false, width, height, true);
                    lastTick = millis;
                }
                if (presentDue) {
                    const double elapsed = (millis - lastRate) / 1000.0;
                    if (lastRate > 0.0 && elapsed > 0.0) falcon::fps_test::setFrame(static_cast<double>(framesInWindow) / elapsed, elapsed * 1000.0 / static_cast<double>(framesInWindow));
                    lastRate = millis;
                    framesInWindow = 0;
                    lastPresent = millis;
                    int width = 0, height = 0;
                    window.framebufferSize(width, height);
                    if (width > 0 && height > 0) {
                        gl::ClearColor(0.0f, 0.0f, 0.0f, 1.0f);
                        gl::Clear(gl::COLOR_BUFFER_BIT | gl::DEPTH_BUFFER_BIT);
                        guiRenderer.begin(width, height, guiScale);
                        graphics.beginFrame(guiWidth, guiHeight, width, height);
                        drawHighestFpsLabel(graphics);
                        guiRenderer.end();
                        // --capture works here too, so the label itself can be checked without a window on screen.
                        if (options_.capturePath && millis >= options_.captureAfterSeconds * 1000.0) {
                            const bool ok = saveFrame(*options_.capturePath, width, height);
                            falcon::log::line("%s %dx%d frame of the Highest FPS Test %s %s\n", ok ? "saved" : "FAILED to save", width, height, ok ? "to" : "at",
                                              options_.capturePath->generic_string().c_str());
                            falcon::fps_test::stop(gameOptions);
                            saveOptions();
                            return ok ? 0 : 3;
                        }
                        window.swapBuffers();
                    }
                }
                if (options_.fpsTest && millis >= fpsTestStartedMillis + *options_.fpsTest * 1000.0) {
                    const double rate = static_cast<double>(fpsTestFramesTotal) / (*options_.fpsTest);
                    falcon::log::line("fps test: %.0f frames a second, %.5f ms a frame, %llu frames over %.0f s (%s)\n", rate, rate > 0.0 ? 1000.0 / rate : 0.0,
                                       static_cast<unsigned long long>(fpsTestFramesTotal), *options_.fpsTest, window.background() ? "hidden window" : "on screen");
                    falcon::fps_test::stop(gameOptions);
                    saveOptions();
                    return 0;
                }
                lastCheck = millis;
                (void)lastCheck;
            }
            continue;
        }
        window.pollEvents();

        // Coming back from another window: the time the game spent in the background is not time the world lived through. The clock starts afresh, so the
        // first frame back is a frame and not a several-second step, and the swap interval is told again (drivers forget it while a window is away, and the
        // frame rate then follows something other than the display).
        const bool focusedNow = window.focused();
        if (focusedNow != lastFocused) {
            lastFocused = focusedNow;
            last = Clock::now();
            if (!window.background()) window.setVsync(gameOptions.enableVsync);
        }

        const auto now = Clock::now();
        const double realMillis = std::chrono::duration<double, std::milli>(now - start).count();
        // --record starts once the world has settled: ready, and --record-after seconds of real time gone by so the chunks around
        // the camera and their meshes are there (a frame taken on the first ready one shows the terrain still arriving).
        if (options_.recordPath && !recording && session != nullptr && session->ready() &&
            dynamic_cast<InGameScreen*>(screens.back().get()) != nullptr) {
            if (recordSettledAt < 0.0) recordSettledAt = realMillis;
            if (realMillis - recordSettledAt >= options_.recordAfterSeconds * 1000.0) {
                recording = true;
                falcon::log::line("recording %lld frames at %d a second (%.2f s)\n", recordTotal, options_.recordFps,
                                  static_cast<double>(recordTotal) * recordFrameMillis / 1000.0);
                if (shaderPipeline.active()) {
                    falcon::log::warn("record", "a shader pack is on: its last passes draw on the window, so the recorded frames hold the world before the pack (no pack for a video)");
                }
            }
        }
        // --record puts the run on a fixed clock: every frame it writes lives exactly 1/--record-fps of a second, the world is
        // stepped by that much, and time is zero on the first frame written. Everything below that is timed from `millis` - the
        // scripted keys, the camera path, the HUD's animations, the world's own step - is then on the video's clock, not the wall's.
        const double millis = recording ? static_cast<double>(recordWritten) * recordFrameMillis : realMillis;
        const double frameMillis = recording ? recordFrameMillis : std::chrono::duration<double, std::milli>(now - last).count();
        // The world is stepped by at most four ticks a frame: a stall (a window dragged about, a machine that stopped the process for a moment) is not
        // replayed as one huge step of movement and physics.
        const auto deltaTicks = recording ? static_cast<float>(frameMillis / 50.0)
                                          : std::clamp(static_cast<float>(frameMillis / 50.0), 0.0f, 4.0f);
        last = now;
        // A frame that took more than a quarter of a second while a world is open (not one that waited for the window to come back): the log says what the game was doing.
        if (session != nullptr && session->ready() && frameMillis > 250.0 && frameMillis < 5000.0 &&
            (!window.background() || std::getenv("FALCON_LOG_HITCHES") != nullptr)) {  // (a hidden capture window never shows a hitch otherwise, and tests need to see one)
            static double lastHitch = -1.0e9;
            if (millis - lastHitch > 2000.0) {
                lastHitch = millis;
                falcon::log::warn("perf", "a frame took %.0f ms: the world was stepped by %.1f ticks of the %.1f it covered (%s)", frameMillis, static_cast<double>(deltaTicks),
                                   frameMillis / 50.0, session->describe().c_str());
            }
        }

        nowMillis = millis;
        // (A test aid for the crash report: FALCON_TEST_CRASH=null|abort|throw|thread makes the client fail four seconds after it starts, the way the kind says.)
        if (static const char* const crashKind = std::getenv("FALCON_TEST_CRASH"); crashKind != nullptr && millis > 4000.0) {
            falcon::log::warn("test", "FALCON_TEST_CRASH=%s: failing now", crashKind);
            const std::string kind = crashKind;
            if (kind == "null") *static_cast<volatile int*>(nullptr) = 1;
            if (kind == "abort") std::abort();
            if (kind == "throw") throw std::runtime_error("a test error (FALCON_TEST_CRASH=throw)");
            if (kind == "thread") std::thread([] { throw std::logic_error("a test exception on a worker thread"); }).join();
        }
        music.update(deltaTicks);
        if (!silent && !audioReported && (audio.available() || !audio.error().empty())) {
            audioReported = true;
            if (audio.available()) {
                falcon::log::line("audio: '%s' at %d Hz (ready %.0f ms after launch)\n", audio.deviceName().c_str(),
                            audio.sampleRate(), millisSinceProcessStart());
            } else {
                falcon::log::line("audio: unavailable (%s); continuing without sound\n", audio.error().c_str());
            }
        }

        int fbW = 0;
        int fbH = 0;
        window.framebufferSize(fbW, fbH);
        if (fbW <= 0 || fbH <= 0) {  // minimised
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
        }
        const int windowFbW = fbW;  // (the window's own picture: --record draws into one of its own, which may be larger)
        const int windowFbH = fbH;
        if (recordFbo != 0) {  // (the size the game is laid out for, the HUD's scale included: the window's is clamped by the screen)
            fbW = recordWidth;
            fbH = recordHeight;
        }
        framebufferNowW = fbW;
        framebufferNowH = fbH;
        // Display options act on the window as soon as they change.
        if (gameOptions.enableVsync != lastVsync) {
            lastVsync = gameOptions.enableVsync;
            window.setVsync(lastVsync);
        }
        if (gameOptions.fullscreen != window.isFullscreen()) window.setFullscreen(gameOptions.fullscreen);
        const bool guiScaleChanged = gameOptions.guiScale != lastGuiScaleOption;
        lastGuiScaleOption = gameOptions.guiScale;
        const bool windowResized = fbW != lastFbW || fbH != lastFbH || guiScaleChanged;
        if (windowResized) {
            guiScale = calculateGuiScale(fbW, fbH, gameOptions.guiScale, /*forceUnicode=*/false);
            guiWidth = scaledSize(fbW, guiScale);
            guiHeight = scaledSize(fbH, guiScale);
            lastFbW = fbW;
            lastFbH = fbH;
        }
        // Resource packs that finished loading in the background go live here, between frames.
        // Screens are rebuilt so they pick up new text, and memory the old resources used is returned.
        const bool resourcesReloaded = reloader.update();
        if (resourcesReloaded) trimWorkingSet();

        // Leaving a world: close every screen above the title, then let the world go (its GL objects with it).
        if (quitWorldRequested) {
            quitWorldRequested = false;
            leftWorld = true;
            modScreens.closeAll();  // a mod's screen belongs to the world it was opened in
            while (screens.size() > 1) screens.pop_back();
            services.session = nullptr;
            session.reset();
            music.setSituation(MusicManager::Situation::Menu);
            window.setCursorCaptured(false);
            trimWorkingSet();
            if (disconnected) {  // back to the server list, with the reason on top
                screens.push_back(std::make_unique<JoinMultiplayerScreen>(navigator, services));
                screens.back()->resize(guiWidth, guiHeight);
                screens.push_back(std::make_unique<DisconnectedScreen>(navigator, services, disconnected->first, disconnected->second));
                disconnected.reset();
            }
            screens.back()->resize(guiWidth, guiHeight);
            ignoreInputUntilMillis = nowMillis + 250.0;  // (the press that quit must not also press the title screen)
            falcon::log::line("left the world (%s)\n", disconnected ? "the server ended" : "save and quit");
        }
        // Joining a server (--connect, or Join Server in the list): a session that plays on a server.
        if (serverToJoin && session == nullptr) {
            std::string address = *serverToJoin;
            serverToJoin.reset();
            int port = 25565;
            if (const auto colon = address.rfind(':'); colon != std::string::npos) {
                port = std::atoi(address.c_str() + colon + 1);
                address.erase(colon);
            }
            LevelInfo info;
            info.name = address;
            info.style = TerrainStyle::Flat;
            info.remote = true;
            try {
                session = std::make_unique<GameSession>(services, resources, window, info);
                std::string error;
                if (!session->connectRemote(address, port, options_.username.value_or(services.playerName), error)) {
                    falcon::log::line("cannot join %s:%d: %s\n", address.c_str(), port, error.c_str());
                    session.reset();
                    leftWorld = true;  // (a --capture run does not wait for a world that is not coming)
                    screens.push_back(std::make_unique<DisconnectedScreen>(navigator, services, "connect.failed", error));
                    screens.back()->resize(guiWidth, guiHeight);
                } else {
                    services.session = session.get();
                    session->setSavingEnabled(false);
                    screens.push_back(std::make_unique<InGameScreen>(navigator, services));
                    screens.back()->resize(guiWidth, guiHeight);
                }
            } catch (const std::exception& e) {
                falcon::log::line("could not start the session: %s\n", e.what());
                session.reset();
            }
        }
        // Opening a world (Play, or --play): the session starts loading and the in-game screen goes on top.
        // A screen that asked to be closed and to start a world at once (Create New World) has a pop waiting: it is done before the world's screen goes on, or it would take that one off.
        bool appliedEarly = false;
        if (worldToStart) {
            const std::string folder = *worldToStart;
            worldToStart.reset();
            appliedEarly = navigator.apply(screens);
            if (options_.newWorld && !std::filesystem::exists(gameDir / "saves" / pathFromUtf8(folder) / "level.dat")) {
                // A scripted run (--capture) has no menu to make a world in, so it makes one here, the same way Create New World does.
                NewWorldSettings settings;
                settings.name = folder;
                std::string error;
                const std::int64_t madeAtMillis = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
                if (!createWorldFolder(gameDir / "saves", folder, settings, 0, madeAtMillis, error)) {
                    falcon::log::line("could not create the world '%s': %s\n", folder.c_str(), error.c_str());
                } else {
                    falcon::log::line("made the world '%s' for this run\n", folder.c_str());
                }
            }
            auto levelInfo = readLevelInfo(gameDir / "saves" / pathFromUtf8(folder));
            if (levelInfo && options_.gameType) levelInfo->gameType = *options_.gameType;  // --gamemode
            if (levelInfo && options_.cheats) levelInfo->allowCommands = true;               // --cheats
            if (!levelInfo) {
                falcon::log::line("cannot open world '%s': no readable level.dat\n", folder.c_str());
            } else if (session == nullptr) {
                try {
                    session = std::make_unique<GameSession>(services, resources, window, *levelInfo);
                    services.session = session.get();
                    session->setSavingEnabled(!options_.capturePath && !options_.recordPath && !options_.benchmark && !options_.fpsTest);  // (a test run leaves the world as it found it)
                    music.setSituation(levelInfo->gameType == 1 ? MusicManager::Situation::Creative : MusicManager::Situation::Survival);
                    if (options_.camera) {
                        const auto& c = *options_.camera;
                        session->teleport(c[0], c[1], c[2], static_cast<float>(c[3]), static_cast<float>(c[4]));
                    }
                    if (options_.benchmark) session->startBenchmark(*options_.benchmark);
                    if (options_.lodBench) session->startLodBenchmark(*options_.lodBench);
                    if (options_.fpsTest) {  // --fps-test: the Highest FPS Test, from the command line, over a world
                        falcon::fps_test::start(gameOptions, gameOptions);
                        fpsTestStartedMillis = nowMillis;
                    }
                    if (options_.holdLoading) session->setMinLoadSeconds(*options_.holdLoading);
                    screens.push_back(std::make_unique<InGameScreen>(navigator, services));
                    screens.back()->resize(guiWidth, guiHeight);
                    falcon::log::line("playing world '%s' (%s, seed %lld)\n", levelInfo->name.c_str(),
                                levelInfo->style == TerrainStyle::Flat ? "flat" : "hills", static_cast<long long>(levelInfo->seed));
                } catch (const std::exception& e) {
                    falcon::log::line("could not start the world: %s\n", e.what());
                    services.session = nullptr;
                    session.reset();
                    // (Not only on the console: someone who started Falcon from the launcher has none.)
                    std::string why = e.what();
                    if (!why.empty() && why[0] >= 'a' && why[0] <= 'z') why[0] = static_cast<char>(why[0] - 'a' + 'A');
                    navigator.push(std::make_unique<ConfirmScreen>(navigator, "Could not open the world", why, language.get("gui.done"),
                                                                    language.get("gui.cancel"), [](bool) {}));
                }
            }
        }
        // The mouse belongs to the game while a world is open and no menu is: it steers. Losing the keyboard focus
        // opens the pause menu, so a game running next to this one is never fought over.
        const bool steering = session != nullptr && dynamic_cast<InGameScreen*>(screens.back().get()) != nullptr;
        if (steering && !window.background() && !window.focused()) screens.back()->keyPressed(256, 0);

        // Screen changes requested by buttons / Escape; a new top screen is laid out first.
        const bool screenChanged = navigator.apply(screens) || appliedEarly;
        if (screenChanged) {
            saveOptions();  // leaving a settings screen saves the settings
            if (session) session->refreshClientInformation();  // (a server sizes its chunk streaming by the view distance it was told, so a change goes to it)
            falcon::log::debug("ui", "screen: %s (%d open)", falcon::log::typeName(typeid(*screens.back())).c_str(), static_cast<int>(screens.size()));
        }
        panorama.setSpeed(static_cast<float>(gameOptions.panoramaSpeed));
        if (windowResized || screenChanged || resourcesReloaded) screens.back()->resize(guiWidth, guiHeight);

        for (auto& d : scriptedDistances) {  // --render-distance
            if (d.second >= 0.0 && millis >= d.second * 1000.0) {
                d.second = -1.0;
                gameOptions.renderDistance = d.first;
            }
        }
        for (ScriptedPacks& selection : scriptedPacks) {  // --packs: like closing the packs screen
            if (selection.seconds >= 0.0 && millis >= selection.seconds * 1000.0) {
                selection.seconds = -1.0;
                gameOptions.resourcePacks = selection.ids;
                reloader.request(gameOptions.resourcePacks, gameOptions.language);
            }
        }

        // Scripted times count on the recorded clock when there is one (--record): --key 87@2 is two seconds into the video, and
        // nothing fires while the world is still loading for it. The value is negative then, so no scripted time has come yet.
        const double scriptedMillis = !options_.recordPath || recording ? millis : -1.0;
        // Scripted clicks go through the same handler a real GLFW mouse press does.
        for (ScriptedClick& click : scriptedClicks) {
            if (click.seconds >= 0.0 && scriptedMillis >= click.seconds * 1000.0) {
                click.seconds = -1.0;  // fired
                fakeMouse = std::make_pair(click.x, click.y);
                window.onMouseButton(0, 1);
            }
        }
        for (ScriptedMouse& e : scriptedMouse) {  // --press / --release / --move
            if (e.seconds >= 0.0 && scriptedMillis >= e.seconds * 1000.0) {
                e.seconds = -1.0;
                fakeMouse = std::make_pair(e.x, e.y);
                if (e.button >= 0) {
                    window.setSimulatedButton(e.button, e.press);
                    window.onMouseButton(e.button, e.press ? 1 : 0);
                }
            }
        }
        for (ScriptedScroll& s : scriptedScrolls) {
            if (s.seconds >= 0.0 && scriptedMillis >= s.seconds * 1000.0) {
                s.seconds = -1.0;
                fakeMouse = std::make_pair(s.x, s.y);
                window.onScroll(0.0, s.dy);
            }
        }
        for (ScriptedText& t : scriptedText) {
            if (t.seconds >= 0.0 && scriptedMillis >= t.seconds * 1000.0) {
                t.seconds = -1.0;
                for (const char32_t cp : decodeUtf8(t.text)) window.onChar(static_cast<unsigned int>(cp));
            }
        }
        for (ScriptedHurt& h : scriptedHurts) {  // --hurt: damage a kind of mob, the dragon's health being out of a script's reach otherwise
            if (h.seconds >= 0.0 && scriptedMillis >= h.seconds * 1000.0) {
                h.seconds = -1.0;
                if (session != nullptr && session->ready() && session->hurtMobsOfType(h.species, h.amount) == 0) {
                    falcon::log::line("--hurt: no %s in the world\n", h.species.c_str());
                }
            }
        }
        for (auto& c : scriptedCommands) {  // --command: what a player would type into the chat, run when its time comes (and the world is open: a world that is still loading waits)
            if (c.second >= 0.0 && scriptedMillis >= c.second * 1000.0 && session != nullptr && session->ready()) {
                c.second = -1.0;
                falcon::log::line("--command: /%s\n", c.first.c_str());
                session->chatInput("/" + c.first);
            }
        }
        // A tap (--key CODE@SECONDS) is a press and a release in the same frame, which the game never sees: a key of the gameplay is not
        // read from the events, it is polled once a tick (isDown), and the press is already gone by then. The release is therefore held
        // back to the next frame, so the tick that runs after this one finds the key down, as it would for a finger on it. A key a script
        // presses for several frames (CODE@SECONDS+ ... CODE@SECONDS-) is untouched: it stays down until its own release.
        for (auto it = tapReleases.begin(); it != tapReleases.end();) {
            if (it->second <= frameCount) {
                window.setSimulatedKey(it->first, false);
                window.onKey(it->first, 0, 0);
                it = tapReleases.erase(it);
            } else {
                ++it;
            }
        }
        for (ScriptedKey& k : scriptedKeys) {
            if (k.seconds >= 0.0 && scriptedMillis >= k.seconds * 1000.0) {
                k.seconds = -1.0;
                if (k.press) {
                    window.setSimulatedKey(k.key, true);  // (down from here: a held key until its own release, a tap until the next frame)
                    window.onKey(k.key, 1, 0);
                }
                if (k.release) {
                    if (k.press) {  // this is a tap: let go of it next frame, so the tick sees it
                        bool queued = false;
                        for (auto& pending : tapReleases) {
                            if (pending.first == k.key) {
                                pending.second = frameCount + 1;
                                queued = true;
                            }
                        }
                        if (!queued) tapReleases.emplace_back(k.key, frameCount + 1);
                    } else {
                        window.setSimulatedKey(k.key, false);
                        window.onKey(k.key, 0, 0);
                    }
                }
            }
        }

        double mouseX = 0.0;
        double mouseY = 0.0;
        guiMouse(mouseX, mouseY);
        if (leftDown) screens.back()->mouseDragged(mouseX, mouseY);

        // The world first (3D, with depth), then everything else on top of it as 2D.
        if (services.mods && services.mods->hasActiveScreen() && dynamic_cast<ModScreen*>(screens.back().get()) == nullptr) {
            navigator.push(std::make_unique<ModScreen>(navigator, services));
        }
        // A mod's own screen: the test aid (FALCON_TEST_MOD_SCREEN) asks for the showcase of every widget first, then the
        // manager closes what another screen was opened over or what belongs to a mod that is gone.
        modScreens.testScreenIfRequested(guiWidth, guiHeight, session != nullptr && session->ready());
        modScreens.frame(screens.back().get());
        const bool activeSteering = session != nullptr && dynamic_cast<InGameScreen*>(screens.back().get()) != nullptr;
        window.setCursorCaptured(activeSteering);
        // How the frame is spent, for the Developer page of the video settings: the world's update, its drawing, the HUD and the menus; whatever is left of the frame
        // is the display (vsync) or the frame rate cap.
        FramePhaseTimes framePhases{};
        auto phaseMark = Clock::now();
        const auto markPhase = [&framePhases, &phaseMark](FramePhase phase) {
            const auto at = Clock::now();
            framePhases[static_cast<std::size_t>(phase)] += std::chrono::duration<double, std::milli>(at - phaseMark).count();
            phaseMark = at;
        };
        if (session != nullptr && !cameraPath.empty()) {
            // --cam-path: the pinned camera is put on the path every frame, so the picture is the path's and not a player's. Before
            // the recording starts it holds the first key (--cam's pose until then is the shot's first frame either way).
            const std::array<double, 5> pose = cameraPath.sample(recording ? millis / 1000.0 : 0.0);
            session->teleport(pose[0], pose[1], pose[2], static_cast<float>(pose[3]), static_cast<float>(pose[4]));
            if (recording && recordWritten % options_.recordFps == 0) {
                const Player& p = session->player();
                falcon::log::line("camera path: t %.2f -> %.2f %.2f %.2f %.1f %.1f (player %.2f %.2f %.2f %.1f %.1f)\n", millis / 1000.0, pose[0], pose[1], pose[2],
                                  pose[3], pose[4], p.x, p.y, p.z, static_cast<double>(p.yaw), static_cast<double>(p.pitch));
            }
        }
        if (session != nullptr) {
            // The inventory leaves the world running behind it (singleplayer does not pause for it): only the player cannot steer.
            // A server's world never pauses: the game only pauses a singleplayer world, so the
            // pause menu, the options and every other screen leave the level running (the player can still be hit, the server still
            // expects a tick). Only singleplayer stops for the screens that do not ask to keep going.
            const bool keepTicking = !activeSteering && (screens.back()->keepsWorldTicking() || session->isRemote());
            session->update(static_cast<double>(deltaTicks) * 0.05, activeSteering, fbW, fbH, keepTicking);
            if (session->consumeDeathRequest()) navigator.push(std::make_unique<DeathScreen>(navigator, services));  // "You Died!"
            if (session->consumeWinRequest()) navigator.push(std::make_unique<WinScreen>(navigator, services));  // the end credits
            if (session->ready() && !testWinShown && std::getenv("FALCON_TEST_WIN") != nullptr) {  // (a test aid: open the end credits at once)
                testWinShown = true;
                navigator.push(std::make_unique<WinScreen>(navigator, services));
            }
            if (session->consumeContainerOpen() && session->remoteMenu() != nullptr) {  // a chest, a furnace ... that the server opened
                auto containerScreen = std::make_unique<RemoteContainerScreen>(navigator, services, *session->remoteMenu(), session->remoteMenuTitle());
                containerScreen->enchantmentName = [&session](int id, int level) { return session ? session->enchantmentName(id, level) : std::string(); };
                screens.push_back(std::move(containerScreen));
                screens.back()->resize(guiWidth, guiHeight);
            }
            if (session->consumeContainerClose() && dynamic_cast<RemoteContainerScreen*>(screens.back().get()) != nullptr) navigator.pop();  // the server closed it
            if (session->isRemote() && !session->remoteLost().empty() && !quitWorldRequested) {  // the server is gone (or never let the player in)
                disconnected = std::make_pair(std::string(session->ready() ? "disconnect.lost" : "connect.failed"), session->remoteLost());
                quitWorldRequested = true;
            }
        }
        markPhase(kFrameUpdate);
        if (session != nullptr && session->ready() && !pendingGives.empty()) {  // --give
            for (const std::string& spec : pendingGives) {
                if (!session->giveItem(spec)) falcon::log::line("--give: no item called '%s'\n", spec.c_str());
            }
            pendingGives.clear();
        }
        if (session != nullptr && session->ready() && !testBoatsSpawned) {  // FALCON_TEST_BOATS=oak_boat[,bamboo_raft]: a boat of each put down in front of the player
            testBoatsSpawned = true;
            if (const char* list = std::getenv("FALCON_TEST_BOATS"); list != nullptr) {
                const std::string names = list;
                for (std::size_t at = 0; at < names.size();) {
                    const std::size_t comma = names.find(',', at);
                    const std::string name = names.substr(at, comma == std::string::npos ? std::string::npos : comma - at);
                    if (!name.empty() && !session->spawnTestBoat(name)) falcon::log::line("FALCON_TEST_BOATS: no boat called '%s'\n", name.c_str());
                    if (comma == std::string::npos) break;
                    at = comma + 1;
                }
            }
        }
        if (session != nullptr && session->ready() && !testRailsLaid) {  // FALCON_TEST_RAILS=<length>: a line of powered rails in front of the player
            testRailsLaid = true;
            if (const char* length = std::getenv("FALCON_TEST_RAILS"); length != nullptr) session->layTestRails(std::atoi(length));
        }
        if (session != nullptr && session->ready() && !testMinecartSpawned) {  // FALCON_TEST_MINECART=minecart[,ride]: a cart on a rail in front of the player
            testMinecartSpawned = true;
            if (const char* spec = std::getenv("FALCON_TEST_MINECART"); spec != nullptr) {
                const std::string text = spec;
                const std::size_t comma = text.find(',');
                const std::string name = text.substr(0, comma);
                const bool ride = comma != std::string::npos && text.find("ride", comma + 1) != std::string::npos;
                if (!name.empty() && !session->spawnTestMinecart(name, ride)) falcon::log::line("FALCON_TEST_MINECART: no minecart called '%s'\n", name.c_str());
            }
        }
        if (session != nullptr && session->ready() && pendingDropFrom) {  // --drop-from
            Player& p = session->player();
            p.setPosition(p.x, p.y + *pendingDropFrom, p.z);
            p.fallDistance = 0.0;
            pendingDropFrom.reset();
        }
        if (session != nullptr && session->ready() && pendingVitals) {  // --vitals
            Vitals vitals;
            vitals.health = (*pendingVitals)[0];
            vitals.food = static_cast<int>((*pendingVitals)[1]);
            vitals.level = static_cast<int>((*pendingVitals)[2]);
            vitals.progress = (*pendingVitals)[3];
            session->setVitals(vitals);
            pendingVitals.reset();
        }
        if (session != nullptr && session->ready() && !pendingBossBars.empty()) {  // --bossbar ID:PROGRESS[:COLOUR[:STYLE]]
            for (const ScriptedBossBar& bar : pendingBossBars) {
                session->overlays().addBossBar(bar.id, bar.id, bar.progress, bossBarColorFromNumber(bar.color), bossBarStyleFromNumber(bar.style));
            }
            pendingBossBars.clear();
        }
        if (session != nullptr && session->ready() && pendingActionBar) {  // --actionbar TEXT: shown again once its three seconds are up, so a capture at any moment has it (the title is not: its fade is what a capture is for)
            if (!session->overlays().actionBar().visible()) session->overlays().showActionBar(*pendingActionBar);
        }
        if (session != nullptr && session->ready() && pendingTitle) {  // --title TITLE[|SUBTITLE][@FADEIN,STAY,FADEOUT]
            session->overlays().showTitle(pendingTitle->title, pendingTitle->subtitle, pendingTitle->fadeIn, pendingTitle->stay, pendingTitle->fadeOut);
            pendingTitle.reset();
        }
        if (session != nullptr && session->ready() && !pendingEffects.empty()) {  // --effect ID[,SECONDS[,AMPLIFIER]]
            for (const std::string& spec : pendingEffects) {
                std::string id = spec;
                double seconds = 30.0;
                int amplifier = 0;
                if (const auto comma = id.find(','); comma != std::string::npos) {
                    seconds = std::stod(id.substr(comma + 1));
                    id = id.substr(0, comma);
                    if (const auto second = spec.find(',', comma + 1); second != std::string::npos) amplifier = std::stoi(spec.substr(second + 1));
                }
                // ("regeneration" or "minecraft:regeneration": the namespace is the player's own)
                if (const auto colon = id.find(':'); colon != std::string::npos) id = id.substr(colon + 1);
                session->addEffect(id, static_cast<int>(seconds * 20.0), amplifier);
            }
            pendingEffects.clear();
        }
        if (session != nullptr && session->ready() && pendingTime) {  // --time
            session->setDayTime(*pendingTime, true);
            pendingTime.reset();
        }
        if (session != nullptr && session->ready() && pendingParticles) {  // --particles NAME:COUNT:SECONDS
            const std::string spec = *pendingParticles;
            const auto first = spec.find(':');
            const auto second = first == std::string::npos ? std::string::npos : spec.find(':', first + 1);
            if (first == std::string::npos || second == std::string::npos || first == 0) {
                falcon::log::line("--particles: expected NAME:COUNT:SECONDS, got '%s'\n", spec.c_str());
            } else {
                particleName = spec.substr(0, first);
                particleCount = std::max(1, std::atoi(spec.substr(first + 1, second - first - 1).c_str()));
                particlesLeft = std::atof(spec.substr(second + 1).c_str());
                particlesUsed = true;
                // (Read once here: a name this game's assets do not have would otherwise be a burst of nothing and a silent screenshot.)
                if (!session->particles().hasSprites(particleName)) falcon::log::line("--particles: no particles/%s.json in these assets\n", particleName.c_str());
            }
            pendingParticles.reset();
        }
        if (session != nullptr && session->ready() && particlesLeft > 0.0) {
            // The burst goes where the camera looks, three blocks out, a little spread, and lives the second the engine gives it: what a screenshot and a
            // numeric picture diff of the particle engine need (a plume that is there for the frame and gone a second later).
            const Player& player = session->player();
            const std::array<double, 3> eye = player.eye();
            const double yaw = static_cast<double>(player.yaw) * 0.017453292519943295, pitch = static_cast<double>(player.pitch) * 0.017453292519943295;
            const std::array<double, 3> forward = {-std::sin(yaw) * std::cos(pitch), -std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
            session->particles().spawn(particleName, eye[0] + forward[0] * 2.5, eye[1] + forward[1] * 2.5 + 0.5, eye[2] + forward[2] * 2.5, forward[0] * 0.02,
                                       forward[1] * 0.02 + 0.05, forward[2] * 0.02, particleCount, 0.35f, 0.03f, 0.0f, 0.0f, {1.0f, 1.0f, 1.0f}, true);
            particlesLeft -= frameMillis / 1000.0;
        }
        if (session != nullptr && (particlesUsed || std::getenv("FALCON_PARTICLE_LOG") != nullptr)) {  // (the log a capture is checked against: the count rises and falls)
            particleLogAge += frameMillis / 1000.0;
            if (particleLogAge >= 1.0 || (particlesUsed && particlesLeft <= 0.0 && session->particles().count() == 0)) {
                particleLogAge = 0.0;
                if (particlesUsed && particlesLeft <= 0.0 && session->particles().count() == 0) {
                    particlesUsed = false;  // (the last line said they are all gone)
                    falcon::log::line("particles: 0 alive, the burst is over\n");
                } else {
                    falcon::log::line("particles: %zu alive (%.1f s of the burst left)\n", session->particles().count(), particlesLeft);
                }
            }
        }
        if (session != nullptr && session->ready() && pendingWeather) {  // --weather clear|rain|thunder[:ticks]
            std::string kind = *pendingWeather;
            int ticks = 0;
            if (const auto colon = kind.find(':'); colon != std::string::npos) {
                ticks = std::atoi(kind.c_str() + colon + 1);
                kind.erase(colon);
            }
            session->applyWeatherCommand(kind, ticks);
            pendingWeather.reset();
        }
        if (session != nullptr && session->ready() && !pendingEdits.empty()) {  // --edit
            for (const std::string& edit : pendingEdits) {
                int x = 0, y = 0, z = 0;
                char name[64] = {};
                if (std::sscanf(edit.c_str(), "%d,%d,%d,%63s", &x, &y, &z, name) == 4) {
                    if (const auto block = blockRegistry().parse(name)) session->setBlock(x, y, z, *block);
                }
            }
            pendingEdits.clear();
        }
        // A shader pack draws the world into an off-screen picture (colour and depth) and puts that
        // picture on the window through its one full-screen pass; the HUD, the menus and every other
        // screen are drawn afterwards and are not touched by it (as with Iris).
        const bool shaderFrame = session != nullptr && shaderPipeline.active();
        if (shaderFrame) {
            // What the pack's uniforms are given: the camera it is drawn with, and the time of the world.
            if (session != nullptr) session->setIrisPipeline(shaderPipeline.active() && shaderPipeline.isIris() ? shaderPipeline.iris() : nullptr);
            if (shaderPipeline.isIris()) {
                shaderPipeline.setIrisFrame(session->irisFrame(fbW, fbH, static_cast<float>(millis / 1000.0), static_cast<int>(millis / 16.0)));
            }
            shaderPipeline.beginScene(fbW, fbH);
        }
        gl::ClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        if (recordFbo != 0) {
            // --record: the frame is drawn into its own picture, not the window. The viewport is set here and not only
            // after the GUI: the last frame put the window's viewport back for its swap, and the world would then be
            // drawn into that window-sized box of the larger picture (a 1080x1920 frame came out with its top 45% black).
            gl::BindFramebuffer(gl::FRAMEBUFFER, recordFbo);
            gl::Viewport(0, 0, fbW, fbH);
        }
        gl::Clear(gl::COLOR_BUFFER_BIT | gl::DEPTH_BUFFER_BIT);
        if (session != nullptr) session->renderWorld(fbW, fbH);
        if (shaderFrame) shaderPipeline.finishScene(fbW, fbH, static_cast<float>(millis / 1000.0));
        if (recordFbo != 0) {  // (a pack's finishScene puts its picture on the window: the HUD of the frame has to land in the same picture as the world)
            gl::BindFramebuffer(gl::FRAMEBUFFER, recordFbo);
            gl::Viewport(0, 0, fbW, fbH);
        }
        markPhase(kFrameDraw);
        guiRenderer.begin(fbW, fbH, guiScale);
        graphics.beginFrame(guiWidth, guiHeight, fbW, fbH);
        if (gameOptions.vignette && hasVignette && session != nullptr) {  // (the game draws it in Gui.render: over the world, under the HUD and any menu)
            graphics.blit(textures.get("falcon:vignette"), 0, 0, 0.0f, 0.0f, guiWidth, guiHeight, vignetteWidth, vignetteHeight, vignetteWidth, vignetteHeight);
        }
        screens.back()->render(graphics, static_cast<int>(std::floor(mouseX)),
                               static_cast<int>(std::floor(mouseY)),
                               FrameTime{millis, deltaTicks});
        nowPlayingToast.render(graphics, millis);  // toasts draw above every screen
        // (the Highest FPS Test draws its own frame and label above, in its own path: this one never runs while it is on)
        if (!overlayMessage.empty() && millis < overlayUntilMillis) {  // the screenshot message (a stand-in for the chat line)
            const int w = graphics.textWidth(overlayMessage);
            const double left = overlayUntilMillis - millis;
            const std::uint32_t fade = left < 1000.0 ? static_cast<std::uint32_t>(left / 1000.0 * 255.0) : 255u;
            graphics.fill(1, guiHeight - 49, 2 + w + 1, guiHeight - 38, (fade * 128u / 255u) << 24);
            graphics.text(overlayMessage, 2.0f, static_cast<float>(guiHeight - 47), (fade << 24) | 0xFFFFFFu);
        }
        guiRenderer.end();
        markPhase(kFrameGui);
        if (recording) {  // --record: the frame is complete (world, HUD, menu) and not yet swapped, which is what ReadPixels reads
            char name[32] = {};
            std::snprintf(name, sizeof(name), "frame_%06lld.png", recordWritten);
            const bool saved = saveFrame(*options_.recordPath / name, fbW, fbH);
            if (recordFbo != 0) {  // (the window gets its own picture back for the swap and the next frame's start)
                gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
                gl::Viewport(0, 0, windowFbW, windowFbH);
            }
            if (!saved) {
                falcon::log::line("FAILED to save %s\n", name);
                saveOptions();
                return 3;
            }
            ++recordWritten;
            if (recordWritten % options_.recordFps == 0 || recordWritten == recordTotal) {
                falcon::log::line("recording: frame %lld of %lld\n", recordWritten, recordTotal);
            }
            if (recordWritten >= recordTotal) {
                falcon::log::line("recorded %lld frames at %d a second (%dx%d) into %s\n", recordWritten, options_.recordFps, fbW, fbH,
                                  options_.recordPath->generic_string().c_str());
                saveOptions();
                return 0;
            }
        }
        if (screenshotRequested) {
            screenshotRequested = false;
            const std::filesystem::path folder = gameDir / "screenshots";
            std::error_code ignoredError;
            std::filesystem::create_directories(folder, ignoredError);
            const std::time_t stamp = std::time(nullptr);
            char name[48] = {};
            std::strftime(name, sizeof(name), "%Y-%m-%d_%H.%M.%S", std::localtime(&stamp));  // the game's own file names
            std::filesystem::path file = folder / (std::string(name) + ".png");
            for (int n = 1; std::filesystem::exists(file, ignoredError); ++n) file = folder / (std::string(name) + "_" + std::to_string(n) + ".png");
            const bool saved = saveFrame(file, fbW, fbH);
            std::string pattern = language.get(saved ? "screenshot.success" : "screenshot.failure");
            if (pattern.empty() || pattern == "screenshot.success" || pattern == "screenshot.failure") pattern = saved ? "Saved screenshot as %s" : "Couldn't save screenshot: %s";
            const std::string shown = saved ? file.filename().string() : std::string("could not write the file");
            if (const std::size_t at = pattern.find("%s"); at != std::string::npos) pattern.replace(at, 2, shown);
            overlayMessage = pattern;
            overlayUntilMillis = millis + 5000.0;
            falcon::log::line("%s\n", pattern.c_str());
        }
        window.setCursor(graphics.requestedCursor());

        if (!memFirstFrame) {
            // Loading is over: return everything it used up and no longer needs.
            memFirstFrame = true;
            memStage("first frame");
            trimAfterShow = true;
        } else if (!memSteady && millis > 3000.0) {
            memSteady = true;
            memStage("after 3 s");
        }

        const bool worldReadyForCapture = (!options_.play && !options_.connect) || leftWorld || options_.captureLoading ||
                                          (session != nullptr && session->ready() && !options_.benchmark);
        if (options_.capturePath && millis >= options_.captureAfterSeconds * 1000.0 && worldReadyForCapture) {
            if (!silent && audio.available()) {
                falcon::log::line("audio summary: %llu sounds started, music playing: %s, peak %.3f\n",
                            static_cast<unsigned long long>(audio.stats().soundsStarted),
                            audio.musicPlaying() ? "yes" : "no", static_cast<double>(audio.takePeak()));
            }
            const bool ok = saveFrame(*options_.capturePath, fbW, fbH);
            falcon::log::line("%s %dx%d frame %s %s\n", ok ? "saved" : "FAILED to save", fbW, fbH,
                        ok ? "to" : "at", options_.capturePath->generic_string().c_str());
            saveOptions();
            return ok ? 0 : 3;
        }
        if (session != nullptr) {  // what this frame cost the CPU (before the swap, which may wait for vsync)
            session->noteCpuMillis(std::chrono::duration<double, std::milli>(Clock::now() - now).count());
        }
#if defined(__linux__)
        // A Wayland surface that was never shown has no buffer of its own to present into, and a compositor will not configure it until it
        // is mapped: waiting for the first swap to show the window (as Windows does, so no blank frame flashes) can leave the process
        // running with no window at all. Map it just before the first frame is presented instead.
        if (!windowShown) {
            windowShown = true;
            window.show();
        }
#endif
        window.swapBuffers();
        markPhase(kFramePresent);
        if (session != nullptr) {
            session->noteFrame(frameMillis, framePhases);
            falcon::fps_test::setFrame(session->fps(), session->frameMillis());
        }
        {   // Without vsync and without a frame cap the CPU would queue frames far ahead of the graphics card: allow two (see FrameQueue).
            static const char* forcedAhead = std::getenv("FALCON_FRAME_AHEAD");  // (for tests: a number of frames, 0 = no limit, even in a hidden window)
            const bool uncapped = !window.background() && window.focused() && !gameOptions.enableVsync && gameOptions.framerateLimit >= 260;
            frameQueue.limit(forcedAhead != nullptr ? std::atoi(forcedAhead) : (uncapped ? 2 : 0));
        }
        if (!windowShown) {  // the first frame is on screen: now the window can appear
            windowShown = true;
            window.show();
        }
        if (trimAfterShow) {
            trimAfterShow = false;
            trimWorkingSet();
            memStage("after trimming");
        }
        // --lod-bench: report what making the LODs of a radius cost, and leave.
        if (session != nullptr && session->lodBenchmarkDone()) {
            for (const std::string& line : session->lodBenchmarkReport()) falcon::log::line("%s\n", line.c_str());
            std::fflush(stdout);
            return 0;
        }
        // The benchmark: report and leave once the flight is over.
        if (session != nullptr && session->benchmarkDone()) {
            for (const std::string& line : session->benchmarkReport()) falcon::log::line("%s\n", line.c_str());
            std::fflush(stdout);
            return 0;
        }
        // A hidden window (--capture, --background, the launcher's window while the player is elsewhere) is paced here rather
        // than by the swap: 10 frames a second, so that a run nobody is looking at does not take the machine. That is also
        // why a capture log's "[render] 9 fps" says nothing about the frame's cost: 100 ms of it is this sleep (a capture of a
        // world that is doing nothing reads 9 fps). FALCON_NO_PACING=1 measures the frame itself. A window that is shown but
        // not the one being used (another program has the focus) is held to 20 fps, so a game running next to it keeps the machine.
        static const bool noPacing = std::getenv("FALCON_NO_PACING") != nullptr;  // (to measure a hidden window running flat out, as an uncapped one does)
        static bool saidPacing = false;
        // Inactivity FPS Limit: a window nobody is looking at is not drawn at full speed. Minimized means only a minimized window is held back (to 10 frames a second);
        // AFK also holds one that is merely not focused (to 20), the way the game does when nothing has been touched for a while.
        if (window.background()) {
            if (!noPacing && !recording) {
                if (!saidPacing) {
                    saidPacing = true;
                    falcon::log::info("render", "the window is hidden: a frame is paced to 10 a second here (the fps line of this log is that, not the frame's cost; FALCON_NO_PACING=1 measures the frame)");
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        } else if (!window.focused() && gameOptions.inactivityFpsLimit == InactivityFpsLimit::Afk) {
            const auto spent = Clock::now() - now;
            const auto budget = std::chrono::milliseconds(50);
            if (spent < budget) std::this_thread::sleep_for(budget - spent);
        } else if (gameOptions.framerateLimit < 260) {  // Max Framerate (260 means unlimited)
            const auto frameBudget = std::chrono::duration<double, std::milli>(1000.0 / gameOptions.framerateLimit);
            const auto spent = Clock::now() - now;
            if (spent < frameBudget) std::this_thread::sleep_for(frameBudget - spent);
        }
    }
    saveOptions();  // the window was closed: keep whatever was changed
    return 0;
}

}  // namespace falcon
