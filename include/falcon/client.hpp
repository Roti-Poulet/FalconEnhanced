#pragma once

#include "falcon/gfx/graphics_api.hpp"

#include <array>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace falcon {

// A left click injected at a window position (pixels) once the client has run for `seconds`.
struct ScriptedClick {
    double x = 0.0;
    double y = 0.0;
    double seconds = 0.0;
};

// Scripted mouse-wheel turn / typed text / key press, injected once the client has run for `seconds`.
struct ScriptedScroll {
    double x = 0.0;
    double y = 0.0;
    double dy = 0.0;  // > 0 scrolls up
    double seconds = 0.0;
};
// A mouse button pressed or released, or the pointer moved, at a window position once the client has run for `seconds`.
struct ScriptedMouse {
    double x = 0.0;
    double y = 0.0;
    int button = 0;       // GLFW button (0 left, 1 right, 2 middle); -1: only move the pointer
    bool press = true;
    double seconds = 0.0;
};
struct ScriptedText {
    std::string text;
    double seconds = 0.0;
};
struct ScriptedKey {
    int key = 0;  // GLFW key code
    double seconds = 0.0;
    // --key CODE@SECONDS taps the key (press, then release); CODE@SECONDS+ only presses it and CODE@SECONDS- only lets it go,
    // so a chord like F3 + F4 can be scripted: 292@1+ 293@1.5 292@2-.
    bool press = true;
    bool release = true;
};
// --hurt SPECIES:AMOUNT@SECONDS: damage every mob of that type once the client has run for that long (repeatable). The dragon's
// health is otherwise out of reach of a scripted run, and the crystals, the exit portal and the egg all follow from it.
struct ScriptedHurt {
    std::string species;
    float amount = 0.0f;
    double seconds = 0.0;
};
// Selects resource packs (ids, lowest priority first) once the client has run for `seconds`,
// exactly as closing the Resource Packs screen with that selection would.
struct ScriptedPacks {
    std::vector<std::string> ids;
    double seconds = 0.0;
};
// --title TITLE[|SUBTITLE][@FADEIN,STAY,FADEOUT]: the big text a mod or a server would set, for a screenshot of it. The times are ticks (the game's own
// 10, 70 and 20 unless they are given).
struct ScriptedTitle {
    std::string title;
    std::string subtitle;
    int fadeIn = 10;
    int stay = 70;
    int fadeOut = 20;
};
// --bossbar ID:PROGRESS[:COLOR[:STYLE]]: one bar at the top of the screen, as a mod's add would make it (the id is the name shown over it too).
struct ScriptedBossBar {
    std::string id;
    float progress = 0.0f;
    int color = 0;  // BossBarColor's number: 0 pink, 1 blue, 2 red, 3 green, 4 yellow, 5 purple, 6 white
    int style = 0;  // BossBarStyle's number: 0 the bar, 1 six notches, 2 ten, 3 twelve, 4 twenty
};

struct ClientOptions {
    std::optional<std::filesystem::path> assetsDir;  // --assets <dir>
    std::optional<std::filesystem::path> dataDir;    // --data <dir>: the game's exported data (registries.json, ...); default: next to the assets folder
    bool borderless = false;                         // --borderless: no title bar or frame (the top edge of the window moves it)
    std::optional<std::string> language;             // --language <code>: start in this language (e.g. de_de)
    std::optional<std::string> username;             // --username <name>: the player's name (the launcher passes the account's)
    std::optional<std::string> uuid;                 // --uuid <id>: the player's account id
    std::string accessToken;                         // FALCON_MC_TOKEN: the account's Minecraft access token (the launcher hands it over; kept for servers in online mode, never printed)
    std::optional<std::filesystem::path> gameDir;    // --game-dir <dir>: the ".minecraft" folder (resourcepacks/ lives in it)
    std::optional<std::filesystem::path> modsDir;    // --mods-dir <dir>: the folder the Mods screen lists (Falcon's own mods folder by default, the game folder's mods/ with --game-dir)
    std::vector<ScriptedPacks> packs;                // --packs ID,ID@S, for tests
    int width = 854;                                  // --size WxH (the game's default window)
    int height = 480;
    std::optional<std::filesystem::path> capturePath;  // --capture <png>: save a frame and exit
    double captureAfterSeconds = 4.0;                  // --capture-after <s>
    // --record <dir>: every frame of the world as a PNG, on a fixed clock (1/--record-fps a frame, the world stepped
    // exactly, scripted times counted from the first frame), so a run can be turned into a video and a second run
    // makes the same video. Hidden, unpaced, and it exits when the last frame is written.
    std::optional<std::filesystem::path> recordPath;
    double recordSeconds = 10.0;                      // --record-length <s>: how many seconds of the world to record
    int recordFps = 60;                               // --record-fps <n>
    double recordAfterSeconds = 3.0;                  // --record-after <s>: real seconds the world gets to finish loading first
    std::optional<std::filesystem::path> cameraPath;  // --cam-path <file>: keyframes the pinned camera follows (seconds x y z yaw pitch a line)
    std::optional<unsigned> seed;                      // --seed <n>: fixes the splash text
    std::optional<std::pair<double, double>> mouse;    // --mouse X,Y: fake cursor (window pixels)
    std::vector<ScriptedClick> clicks;                 // --click X,Y@S (repeatable), for tests
    std::vector<ScriptedMouse> mouseEvents;            // --press/--release X,Y,BUTTON@S and --move X,Y@S
    bool holdShift = false;                            // --shift: shift counts as held (for a shift-click)
    std::vector<std::string> give;                     // --give ITEM[:COUNT] (repeatable): put items in the inventory
    std::vector<std::pair<std::string, double>> commands;  // --command TEXT@S (repeatable): run a chat command once the world is open
    std::vector<ScriptedHurt> hurts;                   // --hurt SPECIES:AMOUNT@S (repeatable): damage every mob of that type
    bool cheats = false;                               // --cheats: commands allowed whatever the world says
    std::optional<int> gameType;                       // --gamemode survival|creative: overrides the world's game mode
    std::optional<double> dropFrom;                    // --drop-from BLOCKS: once the world is ready the player is lifted that far and falls (to test fall damage)
    std::optional<long long> dayTime;                  // --time TICKS: the time of day (0 sunrise, 6000 noon, 18000 midnight), and the clock stops there (for screenshots)
    std::optional<std::string> weather;                // --weather clear|rain|thunder[:TICKS]: the weather the world is put in once it is ready (for screenshots)
    std::optional<std::array<float, 4>> vitals;        // --vitals HEALTH,FOOD,LEVEL,PROGRESS: what the survival bars show (health in half hearts: 20 is full)
    std::optional<ScriptedTitle> title;                // --title TITLE[|SUBTITLE][@FADEIN,STAY,FADEOUT]: the big text over the HUD once the world is open (for screenshots)
    std::optional<std::string> actionBar;              // --actionbar TEXT: the line above the hotbar once the world is open (for screenshots)
    std::vector<ScriptedBossBar> bossBars;             // --bossbar ID:PROGRESS[:COLOR[:STYLE]] (repeatable): the boss bars at the top of the screen
    std::vector<std::string> effects;                  // --effect ID[,SECONDS[,AMPLIFIER]] (repeatable): a status effect put on the player at start-up (for screenshots)
    std::optional<std::string> particles;              // --particles NAME:COUNT:SECONDS: burst that many named particles in front of the player, for that long
    std::vector<ScriptedScroll> scrolls;               // --scroll X,Y,DY@S
    std::vector<ScriptedText> typed;                   // --type TEXT@S
    std::vector<ScriptedKey> keys;                     // --key CODE@S (256 = Escape)
    std::vector<std::pair<int, double>> renderDistances;  // --render-distance N@S: set the Render Distance option to N after S seconds (for tests)
    bool keepJavaEdition = false;                      // --java-edition: keep the original badge
    bool audioTest = false;                            // --audio-test: play a click + music, report, exit
    bool auditLighting = false;                        // --audit-lighting: mesh every block, report which are not smooth-lit, exit
    std::optional<std::filesystem::path> compareVanilla;  // --compare-vanilla <world folder>: diff the terrain against the game's own, exit
    bool audioDevices = false;                         // --audio-devices: list outputs, try each silently, exit
    std::optional<std::string> connect;                // --connect HOST[:PORT]: join this server at start-up (it must not check accounts)
    std::optional<std::string> play;                   // --play <folder>: open this world of saves/ at start-up
    bool newWorld = false;                             // --new-world: make the world of --play first if it is not there (a scripted run needs one, and the menus are not there to make it)
    std::optional<std::array<double, 5>> camera;       // --cam X,Y,Z,YAW,PITCH: put the player there (and make them fly)
    std::optional<double> benchmark;                   // --bench <s>: fly a fixed path for s seconds, print frame times, exit
    std::optional<double> fpsTest;                     // --fps-test <s>: run the Highest FPS Test for s seconds, print the rate, exit
    std::optional<int> lodBench;                       // --lod-bench <chunks>: time making every LOD tile of that radius, print, exit
    std::optional<double> holdLoading;                 // --hold-loading <s>: keep the "Loading terrain..." screen up at least this long
    bool captureLoading = false;                       // --capture-loading: capture without waiting for the world (the loading screen)
    std::vector<std::string> edits;                    // --edit X,Y,Z,BLOCK (repeatable): change a block once the world is ready
    bool background = false;                           // --background: hidden, unfocused window
    std::optional<GraphicsApi> graphicsApi;            // --graphics-api opengl|vulkan: for this run, instead of the Graphics API setting
    bool memReport = false;                            // --mem-report: print RAM use after each loading step
    bool musicToast = false;                           // --music-toast: show the "now playing" toast
    bool mute = false;                                 // --mute: no sound output
    bool forceAudio = false;                           // --audio: sound output even when capturing
    bool showHelp = false;                             // --help
};

// Parses command line arguments. Throws std::invalid_argument on bad input.
[[nodiscard]] ClientOptions parseOptions(int argc, const char* const* argv);
[[nodiscard]] std::string usageText();

class Client {
public:
    explicit Client(ClientOptions options);

    [[nodiscard]] std::string_view name() const noexcept;
    [[nodiscard]] std::string_view version() const noexcept;

    // Opens the window, loads the game assets and runs the main menu until it is closed.
    // Returns a process exit code.
    int run();

private:
    ClientOptions options_;
};

}  // namespace falcon
