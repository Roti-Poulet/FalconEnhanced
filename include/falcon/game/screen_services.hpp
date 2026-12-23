#pragma once

#include "falcon/audio/music_manager.hpp"
#include "falcon/audio/sound_system.hpp"
#include "falcon/packs/pack_repository.hpp"
#include "falcon/text/font.hpp"
#include "falcon/text/language.hpp"
#include "falcon/game/game_options.hpp"
#include "falcon/game/panorama.hpp"
#include "falcon/ui/screen.hpp"

#include <filesystem>
#include <functional>
#include <string>

namespace falcon {

class GameSession;
class ShaderPacks;

// Everything the screens share. Screens hold a reference and pass it on to the screens they open.
namespace jvm {
class ModHost;
}
namespace wasm {
class ModHost;
}

struct ScreenServices {
    const Language& language;
    const Font& font;
    Panorama& panorama;
    GameOptions& options;
    SoundSystem& sounds;
    MusicManager& music;
    PackRepository& packs;
    // The selected resource packs (GameOptions::resourcePacks) changed: load them. Returns at once;
    // the loading happens in the background.
    std::function<void()> packsChanged;
    // The ".minecraft" folder: worlds are in saves/, packs in resourcepacks/.
    std::filesystem::path gameDir;
    // The largest GUI scale the current window can use (the GUI Scale button cycles 0 = Auto .. this).
    std::function<int()> maxGuiScale;
    // The monitor's video modes as "1920x1080@144 (24bit)" (empty when there is no monitor).
    std::function<std::vector<std::string>()> videoModes;
    // The languages the game ships (code, name, region), ordered by code.
    std::vector<LanguageInfo> languages;
    // The world being played, or null in the menus. Menus opened while it is set draw over the world.
    GameSession* session = nullptr;
    // Starts playing the world in this folder of saves/ (the main loop does it between frames).
    std::function<void(const std::string& folder)> startWorld;
    // Leaves the world and goes back to the title screen.
    std::function<void()> quitWorld;
    // Who is playing: the name the chat shows, and the account's uuid (the launcher passes both with --username / --uuid).
    std::string playerName = "Player";
    std::string playerUuid;
    std::string accessToken;  // the account's Minecraft access token, for servers in online mode (empty when Falcon was not started by the launcher)
    // Joins the server at this address ("host" or "host:port"): the main loop starts the session between frames.
    std::function<void(const std::string& address)> joinServer;
    // The folder the Mods screen lists (the launcher's Mods tab puts the mods it installs in Falcon's own folder, mods/).
    std::filesystem::path modsDir;
    // The mods of that folder, started in the VM (null when none could be): what they add to the game, their HUDs, buttons and keys.
    std::shared_ptr<jvm::ModHost> mods;
    // The shader packs of <game folder>/shaderpacks, and what to do when the chosen one changes: compile it and draw the world through it.
    ShaderPacks* shaders = nullptr;
    // The renderer really in use: shader packs compile GLSL at run time, so they need the OpenGL one.
    GraphicsApi graphicsApi = GraphicsApi::OpenGL;
    std::function<void()> shadersChanged;
    // Why the chosen pack could not be compiled (empty when it runs, or when none is chosen).
    std::function<std::string()> shaderError;
    // Whether the chosen pack is actually drawing the world now (false when none is chosen, when it failed,
    // or when the renderer cannot run packs at all, as on Vulkan).
    std::function<bool()> shaderActive;
    // Falcon's own mods: the .wasm files of <game dir>/mods, sandboxed (mods/wasm/mod_host.hpp). Their HUDs, keys and events run beside the VM mods', and what they
    // registered goes into the same registries.
    std::shared_ptr<wasm::ModHost> wasmMods;
    // A plain text file of the resources ("minecraft:texts/end.txt"), empty when it is not there: the end credits read it.
    std::function<std::string(const std::string&)> assetText;
};

// A button handler that opens screen T on top of the current one (T's constructor takes the
// navigator and the services): addButton(text("menu.options"), rect, openScreen<OptionsScreen>(navigator_, services_)).
template <class T>
[[nodiscard]] std::function<void()> openScreen(ScreenNavigator& navigator, ScreenServices& services) {
    return [&navigator, &services] { navigator.push(std::make_unique<T>(navigator, services)); };
}

}  // namespace falcon
