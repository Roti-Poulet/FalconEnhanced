#pragma once

#include <chrono>
#include <utility>

#include "falcon/assets/resource_manager.hpp"
#include "falcon/game/advancements.hpp"
#include "falcon/game/chat.hpp"
#include "falcon/game/command_tree.hpp"
#include "falcon/game/effect_rules.hpp"
#include "falcon/game/frame_stats.hpp"
#include "falcon/gfx/iris_pipeline.hpp"
#include "falcon/game/screen_services.hpp"
#include "falcon/game/hotbar_hud.hpp"
#include "falcon/game/mining.hpp"
#include "falcon/game/mod_player.hpp"
#include "falcon/game/overlays.hpp"
#include "falcon/game/survival_hud.hpp"
#include "falcon/net/multiplayer_client.hpp"
#include "falcon/game/world_sounds.hpp"
#include "falcon/jvm/mod_runtime.hpp"
#include "falcon/mods/wasm/mod_host.hpp"
#include "falcon/platform/system_info.hpp"
#include "falcon/game/remote_menu.hpp"
#include "falcon/render/async_cull.hpp"
#include "falcon/render/mob_renderer.hpp"
#include "falcon/render/particle_system.hpp"
#include "falcon/render/particle_emitters.hpp"
#include "falcon/render/player_body.hpp"
#include "falcon/world/boat.hpp"
#include "falcon/world/minecart.hpp"
#include "falcon/world/block_containers.hpp"
#include "falcon/world/books.hpp"
#include "falcon/world/maps.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/world/anvil.hpp"
#include "falcon/world/stations.hpp"
#include "falcon/world/fishing.hpp"
#include "falcon/world/hanging.hpp"
#include "falcon/world/world_save.hpp"
#include "falcon/world/features.hpp"
#include "falcon/world/item_entity.hpp"
#include "falcon/world/xp_orb.hpp"
#include "falcon/world/display.hpp"
#include "falcon/world/mod_entity.hpp"
#include "falcon/world/mob.hpp"
#include "falcon/world/mod_world.hpp"
#include "falcon/platform/window.hpp"
#include "falcon/render/block_icons.hpp"
#include "falcon/render/block_models.hpp"
#include "falcon/render/hand_renderer.hpp"
#include "falcon/render/item_icons.hpp"
#include "falcon/render/mod_world_draw.hpp"
#include "falcon/render/player_preview.hpp"
#include "falcon/render/world_renderer.hpp"
#include "falcon/ui/gui_graphics.hpp"
#include "falcon/world/level_info.hpp"
#include "falcon/world/player.hpp"
#include "falcon/world/inventory.hpp"
#include "falcon/world/menu.hpp"
#include "falcon/world/fluids.hpp"
#include "falcon/world/raycast.hpp"
#include "falcon/world/water_fog.hpp"
#include "falcon/world/weather.hpp"
#include "falcon/world/block_behaviours.hpp"
#include "falcon/world/block_physics.hpp"
#include "falcon/world/redstone.hpp"
#include "falcon/world/block_support.hpp"
#include "falcon/world/block_tags.hpp"
#include "falcon/world/loot.hpp"
#include "falcon/world/trading.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <set>
#include <filesystem>
#include <memory>
#include <optional>
#include <unordered_set>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace falcon {

// A world being played: the level and its renderer, the player, what they are looking at, the inventory (the hotbar is its
// first nine slots), and the HUD. The main loop calls update() and renderWorld() every frame while a world is open, and the in-game screen
// draws the HUD and passes keys and clicks in.
//
// This is a first, small singleplayer: a generated world (Superflat, or this client's own simple hills; see
// TerrainGenerator) to walk, fly and swim in, with blocks to break and place, an inventory and the E screens. There are no
// mobs, light levels or day and night. The world is saved when it is left (see save()). The player is simulated in game ticks, 20 a
// second (see Player); between ticks the camera shows the interpolated position. A paused game does not tick.
struct DeferredLoads;

class GameSession {
    friend struct CommandRunner;
    friend class ModPlayer;

public:
    GameSession(ScreenServices& services, const ResourceManager& resources, Window& window, const LevelInfo& info);
    // Leaving the world (quitting to the title, closing the window) saves it.
    ~GameSession();

    [[nodiscard]] const LevelInfo& info() const { return info_; }
    // The spawn area is loaded and the player can move. Like the game's LevelLoadTracker this waits for the chunks around the
    // spawn AND for the section the player stands in to be on the GPU, and gives up waiting after 30 seconds (so the loading
    // screen can never stay for good).
    [[nodiscard]] bool ready() const { return ready_; }
    [[nodiscard]] float progress() const { return progress_; }
    // For screenshots of the loading screen: keeps it up for at least this many seconds.
    void setMinLoadSeconds(double seconds) { minLoadSeconds_ = seconds; }

    // Once a frame, before drawing. `active`: the player is steering (no menu is open). `keepTicking`: a menu is open that does not
    // stop the game (the inventory: in singleplayer the world goes on, the player only cannot steer).
    void update(double dt, bool active, int framebufferWidth, int framebufferHeight, bool keepTicking = false);
    void tickMods();  // the mods' tick handlers, run by the VM (src/game/game_session_mods.cpp)
    void renderWorld(int framebufferWidth, int framebufferHeight);
    // The shader pack that draws the chunks itself (nullptr: the game's own world shader).
    void setIrisPipeline(IrisPipeline* pipeline);
    // What a shader pack's uniforms are given for a frame: the camera it is drawn with, the far
    // plane of the world, and the time of day.
    [[nodiscard]] IrisFrame irisFrame(int framebufferWidth, int framebufferHeight, float seconds, int frameCounter) const;
    // The crosshair, hotbar, the survival bars (hearts, food, experience) and the (F3) debug screen.
    void renderHud(GuiGraphics& graphics, int guiWidth, int guiHeight, bool chatFocused = false);
    // The game's "Loading terrain..." screen (LevelLoadingScreen), drawn instead of the HUD until ready(): the blurred panorama,
    // the text, a progress bar and a map of the chunks around the spawn.
    void renderLoading(GuiGraphics& graphics, int guiWidth, int guiHeight, float deltaTicks);

    // The chat log and history. The chat screen draws it focused and adds to it; the HUD draws it faded.
    [[nodiscard]] ChatComponent& chat() { return chat_; }

    // ---- what is drawn over the HUD (game/overlays.hpp) ----
    // The big title and subtitle, the action bar line above the hotbar, and the boss bars at the top: a mod (and a server) sets them here and the HUD
    // draws them. They run on the client's own 20 ticks a second, while a menu is open too (Gui.tick), which is the tick a mod is given as well.
    [[nodiscard]] Overlays& overlays() { return overlays_; }
    [[nodiscard]] const Overlays& overlays() const { return overlays_; }
    // Handles a line the player typed into the chat: remembers it, then shows it (a "/..." is treated as a command).
    void chatInput(const std::string& text);
    // Plays on a server instead of in a world of this computer (the server must not check accounts: online-mode=false). False and `error` when it cannot be reached.
    bool connectRemote(const std::string& host, int port, const std::string& username, std::string& error);
    [[nodiscard]] bool isRemote() const { return remote_ != nullptr; }
    // What ConnectScreen says while a server is still letting the player in ("connect.connecting", "connect.encrypting", "connect.joining"),
    // empty once the play phase has begun and the level itself is loading.
    [[nodiscard]] const char* remoteConnectStatus() const;
    // The container a server opened (a chest, a furnace ...): the menu, its title, and whether it is open. The main loop opens the window when consumeContainerOpen() says so, and
    // closes it when the server does (consumeContainerClose()).
    [[nodiscard]] RemoteMenu* remoteMenu() { return remoteMenu_.get(); }
    [[nodiscard]] const std::string& remoteMenuTitle() const { return remoteMenuTitle_; }
    // "Sharpness III" for the enchantment with this number in the server's registry and this level (what an enchanting table's clue says).
    [[nodiscard]] std::string enchantmentName(int id, int level) const;
    // This world's enchantments once they have been read (a table opened, an enchanted weapon swung); null before that. The tooltips
    // take it for the order the game lists enchantments in; without it they are listed by id.
    [[nodiscard]] const EnchantmentRegistry* loadedEnchantments() const { return enchantments_.get(); }
    [[nodiscard]] bool consumeContainerOpen() { return std::exchange(containerOpenRequested_, false); }
    [[nodiscard]] bool consumeContainerClose() { return std::exchange(containerCloseRequested_, false); }
    // A window of this world asks to be shut (the beacon's cancel button): the main loop closes it as it does when a server closes one.
    void requestContainerClose() { containerCloseRequested_ = true; }
    [[nodiscard]] const std::string& remoteLost() const { return remoteLost_; }  // why the server connection ended, "" while it lasts
    // The game's commands (null when its command list is missing), and what the argument parsers and the suggestions need to know.
    [[nodiscard]] const CommandTree* commandTree() const { return commands_.get(); }
    [[nodiscard]] CommandContext commandContext() const;
    // ---- what a server knows that this client cannot (ClientboundCommandSuggestionsPacket) ----
    // The command text being typed (without its slash) is sent to the server, which answers with the names of the players online, the entities a
    // selector may pick and the values a plugin's argument accepts. The answer is kept until the chat takes it; a newer question replaces it.
    void requestCommandSuggestions(const std::string& textWithoutSlash);
    bool takeCommandSuggestions(int& start, int& length, std::vector<std::string>& list);
    [[nodiscard]] bool gameRuleOn(const std::string& rule) const;
    void addChatMessage(const std::string& text);

    // Input events the in-game screen passes on (a key was pressed, with the GLFW modifier bits; a mouse button; the wheel turned).
    void onKey(int glfwKey, int mods = 0);
    // A key was let go (the debug key F3 shows or hides the debug screen when it is let go without a chord, as in the game).
    void onKeyReleased(int glfwKey);
    void onMouseButton(int glfwButton);
    void onScroll(double dy);
    // Whether a key press is the one bound to a key mapping name ("key.inventory"). A mouse button is a key here too: the game lets any action be bound to one.
    [[nodiscard]] bool keyIs(const char* action, int glfwKey) const;
    [[nodiscard]] bool keyIs(const char* action, const KeyId& key) const;

    // For tests and the benchmark: put the player somewhere and make them fly (nothing falls).
    void teleport(double x, double y, double z, float yaw, float pitch);
    // Flies a fixed path for `seconds` and measures; benchmarkDone() turns true when it has finished.
    void startBenchmark(double seconds);
    // --lod-bench: times making every LOD tile of `radiusChunks` chunks (on every core, then on one), then lodBenchmarkDone() is true.
    void startLodBenchmark(int radiusChunks);
    [[nodiscard]] bool lodBenchmarkDone() const { return lodBench_.done; }
    [[nodiscard]] std::vector<std::string> lodBenchmarkReport() const { return lodBench_.lines; }
    [[nodiscard]] bool benchmarkDone() const { return benchmark_.done; }
    // Frame time numbers of the benchmark as lines of text (also what --bench prints).
    [[nodiscard]] std::vector<std::string> benchmarkReport() const;
    void setDebugVisible(bool visible) { showDebug_ = visible; }
    // F1 ("Toggle GUI"): hides the crosshair and hotbar.
    void toggleHud() { hudHidden_ = !hudHidden_; }
    [[nodiscard]] bool hudHidden() const { return hudHidden_; }
    void noteCpuMillis(double ms) {
        cpuMillis_ = cpuMillis_ == 0.0 ? ms : cpuMillis_ * 0.95 + ms * 0.05;
        if (benchmark_.running) benchmark_.cpu.push_back(static_cast<float>(ms));
    }
    // One frame, start to start: how long it took and how much of it went to each task (the Developer page of the video settings reads the last few hundred).
    void noteFrame(double frameMs, const FramePhaseTimes& phases) { frameStats_.record(frameMs, phases); }
    [[nodiscard]] const FrameStats& frameStats() const { return frameStats_; }
    void resetFrameStats() { frameStats_.reset(); }
    [[nodiscard]] double fps() const { return fps_; }
    [[nodiscard]] double frameMillis() const { return frameMillis_; }
    [[nodiscard]] double cpuMillis() const { return cpuMillis_; }

    [[nodiscard]] Player& player() { return player_; }
    [[nodiscard]] WorldRenderer& renderer() { return renderer_; }
    // The particles of this world: what a mod asks for a burst of them (ParticleSystem::spawn, the game's ParticleEngine.add).
    [[nodiscard]] ParticleSystem& particles() { return particles_; }
    // ClientboundLevelParticlesPacket's scatter (ClientPacketListener.handleParticleEvent, then ClientLevel.addParticle): the server's burst, as the network
    // handler and the /particle command both hand it on. `sx..sz` is the box, `vx..vz` the speed per axis, `count` how many (0: one, with speed times box),
    // `randomization` 0 DEFAULT (nextGaussian), 1 ALTERNATIVE (nextDouble times the box), 2 ALTERNATIVE_WITH_SPEED (also nextDouble times the speed),
    // `force` the override-limiter / always-show pair (past the 32-block reach and the Particles option).
    void addLevelParticles(const std::string& particle, double x, double y, double z, double sx, double sy, double sz, double vx, double vy, double vz, int count,
                           int randomization, bool force);
    // The emitters of this world: a place a mod makes that keeps putting particles out, one tick after another (render/particle_emitters.hpp). They are the
    // session's own and go where the world goes, so a mod's emitter survives a portal even though the particles themselves do not.
    [[nodiscard]] ParticleEmitters& emitters() { return emitters_; }
    // What a mod draws in the world itself, every frame (render/mod_world_draw.hpp): quads, boxes, lines and billboards in world space, drawn after the
    // world's own geometry and before the hand. Fabric's WorldRenderEvents, which particles and displays cannot stand in for. The list is emptied by the frame
    // that draws it, and a mod that is unloaded should clearOwner() what it left (see ModWorldDraw).
    [[nodiscard]] ModWorldDraw& worldDraw() { return modWorldDraw_; }
    [[nodiscard]] const std::optional<BlockHit>& target() const { return target_; }

    // ---- what a mod may see and change of the player, and what it keeps for a world (game/mod_player.cpp) ----
    // The player as a mod sees them (game/mod_player.hpp): the same health, inventory and position the game itself uses, and every write goes through the
    // game's own rules (hurt, addExperience, Inventory, the loading screen of a teleport). A world a server owns is never written.
    [[nodiscard]] ModPlayer modPlayer() { return ModPlayer(*this); }
    // The mods' own data for the world that is open (world/world_save.hpp): by mod id a small key/value store, saved with the world and kept per dimension
    // like the things lying about in it. What a mod keeps between runs is not this: that stays in config/<modid>.json.
    [[nodiscard]] ModWorldStore& modData() { return modData_; }

    // ---- items ----
    [[nodiscard]] Inventory& inventory() { return inventory_; }
    [[nodiscard]] InventoryMenu& inventoryMenu() { return *inventoryMenu_; }
    [[nodiscard]] ItemIcons& itemIcons() { return itemIcons_; }
    // The player in the inventory screens (the game's extractEntityInInventoryFollowsMouse): the player model in the box (x0, y0)-(x1, y1) of the
    // GUI, turned towards the mouse. `scale` is GUI units per block (30 in the survival inventory, 20 in the creative one).
    void drawPlayerPreview(GuiGraphics& graphics, int x0, int y0, int x1, int y1, float scale, float mouseX, float mouseY);
    [[nodiscard]] int selectedSlot() const { return inventory_.selected; }
    // Creative mode: infinite materials, flying, the creative inventory screen.
    [[nodiscard]] bool creative() const { return info_.gameType == 1; }
    // The game mode: 0 survival, 1 creative, 2 adventure, 3 spectator; and the one before it (-1 until it has changed).
    [[nodiscard]] int gameType() const { return info_.gameType; }
    [[nodiscard]] int previousGameType() const { return previousGameType_; }
    // One line on what the game is doing (the world, the dimension, where the player is, how it draws): for the log and the crash report. Reads only; safe from a crash handler.
    [[nodiscard]] std::string describe() const;
    // Survival and adventure show hearts, food and the experience bar (Hud: gameMode.canHurtPlayer / hasExperience); creative and spectator do not.
    [[nodiscard]] bool survivalBars() const { return info_.gameType == 0 || info_.gameType == 2; }
    // What the bars show (nothing changes health, food or experience yet, see Vitals); `--vitals` sets it for screenshots. The maximum stays what the effects make
    // it (health boost), so that a screenshot aid does not quietly take the extra hearts away.
    void setVitals(const Vitals& vitals) {
        vitals_ = vitals;
        vitals_.maxHealth = effectMaxHealth(effectAmplifier("health_boost"));
        vitals_.health = std::min(vitals_.health, vitals_.maxHealth);
    }
    [[nodiscard]] const Vitals& vitals() const { return vitals_; }

    // ---- the player's effects (a food's or a potion's own: regeneration, speed, ...) ----
    // One effect on the player: the game's id without its namespace ("regeneration"), the ticks it has left, how strong it is (0 is level I, 1 level II),
    // whether the HUD shows an icon for it, and whether it is ambient (the blue edge a beacon's effect has).
    struct ActiveEffect {
        std::string id;
        int duration = 0;
        int amplifier = 0;
        bool showIcon = true;
        bool ambient = false;
    };
    // LivingEntity.addEffect: the effects of the same id do not stack, the longer (or, at the same length, the stronger) one wins. An effect with no
    // duration left is not kept: instant_health, instant_damage and saturation happen at once (healing, hurting, filling the player up).
    void addEffect(const std::string& id, int durationTicks, int amplifier, bool showIcon = true, bool ambient = false);
    void removeEffect(const std::string& id);
    [[nodiscard]] bool hasEffect(const std::string& id) const;
    [[nodiscard]] int effectAmplifier(const std::string& id) const;  // -1 when that effect is not running
    [[nodiscard]] const std::vector<ActiveEffect>& activeEffects() const { return effects_; }
    // The extra hearts an absorption effect gives: they are taken off first (LivingEntity.actuallyHurt) and drawn in yellow over the health.
    [[nodiscard]] float absorptionHealth() const { return absorption_; }
    // MobEffect.isBeneficial (MobEffectCategory.BENEFICIAL): the HUD puts these in its first column and every other effect in the second (game_session_effects.cpp).
    [[nodiscard]] static bool isBeneficialEffect(const std::string& id);
    // Whether the game mode may be changed from here (the world has cheats and the player has the /gamemode permission): the world has cheats
    // on (Create New World: Allow Cheats).
    [[nodiscard]] bool canSwitchGameMode() const { return ready_ && (info_.allowCommands || permissionLevel_ >= 2); }
    // The permission level the server gave us (ClientboundEntityEventPacket 24..28: 0 everybody .. 4 owner); 0 in singleplayer, where cheats are the world's.
    void setPermissionLevel(int level) { permissionLevel_ = level < 0 ? 0 : level > 4 ? 4 : level; }
    [[nodiscard]] int permissionLevel() const { return permissionLevel_; }

    // ---- the pause menu's World Options, Statistics and Advancements screens ----
    [[nodiscard]] int difficulty() const { return difficulty_; }  // 0 peaceful .. 3 hard
    void setDifficulty(int level) { difficulty_ = level < 0 ? 0 : level > 3 ? 3 : level; }
    [[nodiscard]] bool allowCommands() const { return info_.allowCommands; }
    void setAllowCommands(bool on) { info_.allowCommands = on; }
    [[nodiscard]] std::string gameRuleValue(const std::string& rule) const;     // what /gamerule says: the value set, or the default
    void setGameRule(const std::string& rule, const std::string& value);        // /gamerule without the chat line
    [[nodiscard]] static const std::map<std::string, std::string>& knownGameRules();  // every game rule with the value a new world has
    // Statistics, by the game's own names ("custom/jump", "mined/stone", "killed/zombie", ...): distances in centimetres, times in ticks, damage in tenths of a heart.
    void addStat(const std::string& key, std::int64_t amount = 1) { stats_[key] += amount; }
    [[nodiscard]] std::int64_t stat(const std::string& key) const {
        const auto it = stats_.find(key);
        return it == stats_.end() ? 0 : it->second;
    }
    [[nodiscard]] const std::map<std::string, std::int64_t>& stats() const { return stats_; }
    // Advancements: the ids ("story/mine_stone") of the ones that are done. A grant says whether it is new, and tells the chat.
    bool grantAdvancement(const std::string& id);
    [[nodiscard]] const AdvancementTree* advancementTree() const { return advancementTree_.get(); }
    [[nodiscard]] bool hasAdvancement(const std::string& id) const { return advancements_.count(id) != 0; }
    [[nodiscard]] const std::set<std::string>& advancements() const { return advancements_; }
    // The game mode switcher and F3 + N ask for a mode: it changes if the world allows it. setGameType() changes it unconditionally.
    void requestGameType(int gameType);
    void setGameType(int gameType);
    // True once after F3 + F4 asked for the game mode switcher: the in-game screen opens it.
    [[nodiscard]] bool consumeGameModeSwitcherRequest() {
        const bool asked = switcherRequested_;
        switcherRequested_ = false;
        return asked;
    }
    [[nodiscard]] bool advancedTooltips() const { return advancedTooltips_; }
    // Puts "diamond_pickaxe" or "apple:5" (an item and a count) into the inventory (--give). False if the item does not exist.
    bool giveItem(const std::string& spec);
    // FALCON_TEST_BOATS: puts one of that boat ("oak_boat") down two and a half blocks in front of the player once the world is open (a
    // test aid, as FALCON_TEST_MOBS is). False for a name that is not a boat.
    bool spawnTestBoat(const std::string& type);
    // FALCON_TEST_RAILS=<length>: a straight line of rails laid in front of the player (a test aid for the capture, as FALCON_TEST_BOATS is).
    int layTestRails(int length);
    // FALCON_TEST_MINECART=minecart[,ride]: a cart put down on a rail in front of the player (and boarded, with `ride`). False for a name
    // that is not a minecart.
    bool spawnTestMinecart(const std::string& type, bool ride);
    // FALCON_EMITTER=<shape>:<name>:<rate>:<seconds>[:<radius>[:<speed>[:<motion>[:<pull>[:<gravity>]]]]]: an emitter of that particle hung in front of the
    // player once the world is ready, so a scripted capture can look at the shapes only an emitter makes (a ring, a cone, a column of smoke); a gravity of 0
    // is the hovering cloud.
    void startEmitterAid();
    // Everything thrown out of a menu or with Q (or lost at death) becomes an item in the world; this counts them.
    [[nodiscard]] int droppedCount() const { return droppedCount_; }
    // The items lying in the world.
    [[nodiscard]] ItemEntities& itemEntities() { return itemEntities_; }
    // The experience orbs lying in the world (world/xp_orb.hpp).
    [[nodiscard]] XpOrbs& xpOrbs() { return xpOrbs_; }

    // ---- displays (world/display.hpp): block, item and text displays, and the generic entity a mod spawns ----
    // Puts a display in the world and gives it an id (the one on the display passed in is replaced). Nothing here is saved: a display lives
    // while the game runs, and a mod that wants its displays back is the one that has to spawn them again.
    int spawnDisplay(Display display) { return displays_.spawn(std::move(display)).id; }
    // Display.updateData by id: the new payload and transformation, eased from what is drawn now over the ticks it asks for. The position stays
    // (move() is the display's other half). False for an id that is not there.
    bool updateDisplay(int id, Display display) { return displays_.update(id, std::move(display)); }
    bool moveDisplay(int id, double x, double y, double z) { return displays_.move(id, x, y, z); }
    bool removeDisplay(int id) { return displays_.remove(id); }
    void clearDisplays() { displays_.clear(); }
    [[nodiscard]] const std::vector<Display>& displays() const { return displays_.all(); }
    [[nodiscard]] Display* findDisplay(int id) { return displays_.find(id); }

    // ---- mod entities (world/mod_entity.hpp): a real entity a mod summons, with a hitbox, health and physics of its own ----
    // Unlike a display, one of these falls, is stopped by a block, is hit and may be saved with the world. Nothing of it is the game's: what a mod
    // hears of its own entity (its step, the blows it takes, its death) comes through the list's host (ModEntities::setHost), which the mod API fills
    // in. The list is the world's, per dimension, like the displays.
    int spawnModEntity(ModEntity entity) { return modEntities_.spawn(std::move(entity)).id; }
    [[nodiscard]] ModEntity* findModEntity(int id) { return modEntities_.find(id); }
    bool removeModEntity(int id) { return modEntities_.remove(id); }
    void clearModEntities() { modEntities_.clear(); }
    [[nodiscard]] const std::vector<ModEntity>& modEntities() const { return modEntities_.all(); }
    [[nodiscard]] ModEntities& modEntityList() { return modEntities_; }
    // Player.attack on one of them: the blow the held item and the attack cooldown give (the same one a mob takes), the mod hearing of it first and
    // being free to take it down or refuse it. Nothing happens for an id that is gone, or that is already dead.
    bool attackModEntity(int id);

    // The mobs of this world (null on a server: its mobs are the server's).
    [[nodiscard]] Mobs* mobSim() { return mobSim_.get(); }
    // Punches every mob of one type for `amount` (--hurt): the covered-up frames are cleared first, so a script can land one blow after
    // another. How many were hit.
    int hurtMobsOfType(const std::string& species, float amount);
    // The dimension the player is in: 0 the Overworld, 1 the Nether, 2 the End.
    [[nodiscard]] int dimension() const { return dimension_; }
    // Goes to another dimension: its chunks are made behind the loading screen and the player is put at (x, y, z) -- or, with `portal`, at the portal that is near there (one is made if
    // there is none).
    void travelTo(int dimension, double x, double y, double z, bool portal);
    // How purple the screen is from standing in a portal, 0 to 1 (between two ticks: the tick before, then this one).
    [[nodiscard]] float portalOverlay(float partial) const { return portalOverlayO_ + (portalOverlay_ - portalOverlayO_) * partial; }
    // The time of day in ticks (0 sunrise, 6000 noon, 12000 sunset, 18000 midnight) and how many ticks the world has run; /time changes the first. `freeze` stops the clock (--time).
    [[nodiscard]] long long dayTime() const { return dayTime_; }
    [[nodiscard]] long long gameTime() const { return gameTime_; }
    void setDayTime(long long ticks, bool freeze = false) {
        dayTime_ = ticks;
        if (freeze) timeFrozen_ = true;
    }
    // Puts a stack in the world at the player's hands, thrown the way they look (or, for what is lost at death, scattered at random).
    void dropFromPlayer(const ItemStack& stack, bool scatter = false);

    // ---- the weather (world/weather.hpp) ----
    // (the member is named weatherState, not weather: a member of that name would hide the weather:: namespace inside this class)
    [[nodiscard]] const weather::Weather& weatherState() const { return weather_; }
    // /weather clear|rain|thunder [duration] (WeatherCommand.setWeather) and --weather: the world is put in that state, and the game rule
    // advance_weather stops the cycle from changing it behind the command's back. `durationTicks` 0 picks a fresh spell.
    void applyWeatherCommand(const std::string& kind, int durationTicks);
    // Level.isRainingAt: the weather is raining and it reaches this block (the biome there has precipitation, it is warm enough for rain or
    // cold enough for snow, the sky is open over it, and it is the Overworld). What the fire, the farmland and the bobber ask.
    [[nodiscard]] bool rainsAt(int x, int y, int z) const;
    // Biome.getPrecipitationAt at a block: rain, snow, or nothing (Biome.hasPrecipitation and Biome.temperature).
    [[nodiscard]] weather::Precipitation precipitationAt(int x, int y, int z) const;
    // A bolt of lightning comes down on the block (x, y, z): the flash, the two sounds, the fire it starts, and what it does to the living
    // things within three blocks (five points of damage, eight seconds of fire, and a pig that becomes a zombified piglin).
    void strikeLightning(int x, int y, int z);

    // ---- health ----
    // LivingEntity.hurt for the player: false if it counted for nothing (creative, spectator, dead, or a hit weaker than the one just taken).
    // Within the half second after a hit only a stronger one counts, and only for the difference; `bypassCooldown` is for the void.
    // `bypassArmor`: fall damage and the like ignore what is worn (the damage types that bypass armor); the rest is cut by CombatRules.getDamageAfterAbsorb.
    bool hurt(float amount, bool bypassCooldown = false, bool bypassArmor = false, DamageKind kind = DamageKind::Generic);
    // What the armor in the four armor slots adds up to (the armor bar) and its toughness.
    [[nodiscard]] float armorPoints();
    [[nodiscard]] float armorToughness();
    [[nodiscard]] bool dead() const { return dead_; }
    // True once after the player died: the game shows the death screen.
    [[nodiscard]] bool consumeDeathRequest() {
        const bool asked = deathRequested_;
        deathRequested_ = false;
        return asked;
    }
    // True once when the player goes through the End exit portal: the game shows the end credits.
    [[nodiscard]] bool consumeWinRequest() {
        const bool asked = winRequested_;
        winRequested_ = false;
        return asked;
    }
    // Back at the spawn with full health (the death screen's Respawn).
    void respawn();

    // ---- saving ----
    // Writes the player, the items lying about and every changed block to <world>/falcon_save.dat. Only worlds Falcon made are saved (a world made by
    // Minecraft is not ours to write into), and not from test runs (a pinned camera, --capture, --bench) unless FALCON_SAVE=1. Also done every five minutes.
    void save(bool inBackground = false);
    void setSavingEnabled(bool enabled) {
        savingEnabled_ = enabled;
        renderer_.setLodStoreWritable(enabled || std::getenv("FALCON_SAVE") != nullptr);  // (the LOD folder follows the save switch)
    }
    [[nodiscard]] const WorldEdits& edits() const { return *edits_; }

    // ---- F5: the camera ----
    // 0 first person, 1 from behind (the player's back), 2 from the front (looking back at the player's face).
    [[nodiscard]] int perspective() const { return perspective_; }
    void setPerspective(int perspective) { perspective_ = ((perspective % 3) + 3) % 3; }
    // The game's pick block for a block state: the held slot or a free hotbar slot takes its item (creative) or the stack
    // that holds it is brought to the hotbar (survival).
    void pickBlock(Block block);
    // Minecraft.pickBlockOrEntity: what a middle click picks. A mob under the crosshair and nearer than the block behind it is
    // picked (its spawn egg), else the block. `includeData` is the Ctrl click: the server copies a block entity's contents into
    // the item (creative). On a server the pick itself is the server's (MultiPlayerGameMode.handlePickItemFromBlock).
    void pickBlockOrEntity(bool includeData);
    // MultiPlayerGameMode.ensureHasSentCarriedItem: the server is told which hotbar slot is in the hand. Sent the moment the slot
    // changes, so that an action from the same frame (a scroll and a click) cannot reach it with the slot from before.
    void syncHeldSlot();
    // Changes a block the way the player does: it is redrawn at once, and the water round it starts to flow, or to dry up, as it should.
    bool setBlock(int x, int y, int z, Block block);

    static constexpr int kMinRenderDistance = 2;
    static constexpr int kMaxRenderDistance = 32;

    // An option changed while a server runs the world: it is told again, if what the packet carries is not what it was told (its chunk streaming is sized by it).
    void refreshClientInformation();

private:
    [[nodiscard]] bool isDown(const char* action) const;
    [[nodiscard]] int renderDistance() const;
    [[nodiscard]] net::MultiplayerClient::ClientInformation clientInformationFromOptions() const;
    void applyLook(bool active);
    // The keys held right now, as the game's KeyboardInput reads them once per tick.
    [[nodiscard]] PlayerInput sampleInput() const;
    // Runs the game ticks (20 a second) that `seconds` of real time are worth, at most 10 a frame like the game. `steering`:
    // the keys move the player; otherwise (a menu is open) the player only carries on with what they were doing.
    void tickPlayer(double seconds, bool steering);
    void tickFovModifier();
    void pumpSkins();
    void openTestContainer();  // FALCON_TEST_CONTAINER=generic_9x3 (a test aid): a container with a few things in it, opened here  // skins that finished downloading become textures
    void drawFireOverlay(GuiGraphics& g, int guiWidth, int guiHeight);
    // The 20 ticks a second of the HUD (the fading name of the held item).
    void tickHud(double seconds);
    // The 20 ticks a second of what is drawn over the HUD (the title's and the action bar's countdowns); these run while a menu is open too, as Gui.tick does.
    void tickOverlays(double seconds);
    // ---- world sounds ----
    // Plays a sound of the world; `at` (a place in the world) makes it fade with the distance from the player's head (linear, over 16 blocks).
    void playWorldSound(const std::string& event, SoundSource source, float volume, float pitch, const std::array<double, 3>* at = nullptr);
    // A sound of a block ("break", "place", "step", "fall") with the volume and pitch already worked out.
    void playBlockSound(Block block, const char* kind, SoundMix mix, SoundSource source, const std::array<double, 3>* at = nullptr);
    void footsteps(bool sneakKey);
    void fallDamage(int damage);
    void splash(double vx, double vy, double vz);
    [[nodiscard]] float randomFloat() { return std::uniform_real_distribution<float>(0.0f, 1.0f)(rng_); }
    // ---- the player's body ----
    void tickBody();
    void loadSave();
    void tickHealth();
    void tickAir();  // Drowning: the air under water, and the damage when it is gone
    // ---- the player's effects (game_session_effects.cpp) ----
    void tickEffects();           // the effects' own ticks: their duration, and what each one does while it runs
    void applyEffectAttributes();  // speed, slowness, jump boost, dolphin's grace, health boost, levitation and slow falling, as the modifiers the game puts on the player
    // What the effects do away from the attributes: the dig speed (haste, mining fatigue), the light (night vision, blindness, darkness) and the loot (luck).
    [[nodiscard]] float digSpeedMultiplier() const;
    [[nodiscard]] float effectiveGamma() const;   // the Brightness option with night vision and blindness applied
    [[nodiscard]] float effectLightScale() const;  // how much of its light the world keeps under blindness and darkness (1: all of it)
    [[nodiscard]] float lootLuck() const;
    void consumeEffectsOf(const ItemType& type);  // what eating or drinking an item applies (its consumable component's on_consume_effects)
    void causeExhaustion(float amount);  // The food bar goes down as the player does things
    void pickUpItems();
    void startPickup(const ItemEntity& item, int target);
    [[nodiscard]] std::optional<std::array<double, 3>> pickupTarget(int id) const;
    // ---- the experience orbs (world/xp_orb.hpp) ----
    // A tick of every orb: the pull towards the player, the fall, and the taking of what touches them (ExperienceOrb.tick), a taken orb's
    // points going through addExperience, the one place experience reaches the bar.
    void tickXpOrbs();
    // ExperienceOrb.award: experience that is dropped in the world instead of paid into the bar, as the orbs of its value ladder at
    // (x, y, z). A kill pays this way (Mobs::die) and so does a birth (Mobs::finishBirths). What the game pays straight into the bar keeps
    // calling addExperience: a villager trade (MerchantResultSlot.onTake), a furnace's stored experience, a fishing catch, the enchanting
    // table and /experience (Player.giveExperiencePoints).
    void awardExperienceOrbs(int points, double x, double y, double z);
    void tickStatistics(bool jumped);     // the time, the distances and, every second, the advancements (game_session_player.cpp)
    void checkAdvancements();
    // ---- the blocks of a world played here that hold items or open a window (game_session_containers.cpp) ----
    bool useBlockContainer(int x, int y, int z);  // the right click on a crafting table, chest, furnace ...: opens its window (true if the block was one)
    void openLocalMenu(RemoteMenuKind kind, int rows, Container* storage, bool local, const std::string& title, StorageKind storageKind, const std::array<int, 3>* at);
    void tickContainers();
    void tickSpawners();  // BaseSpawner.serverTick for every spawner whose chunk is loaded
    [[nodiscard]] std::string defaultSpawnerMob(int x, int y, int z) const;
    // ---- dispensers and droppers (game_session_dispensers.cpp) ----
    // DispenserBlock.tick -> DispenserBlockEntity.dispenseFrom: the firing that a rising redstone edge scheduled four ticks
    // ago. The slot is the game's random one and what it holds is world/dispenser.hpp's plan; carrying it out (an item entity,
    // a shot, a bottle, a block, a bucket, bone meal, fire) is this file's. The block may have been broken in the meantime.
    void dispenseFrom(int x, int y, int z);
    // FALCON_TEST_DISPENSER=<dispenser|dropper>:<item>[:<count>]: that block three blocks in front of the player at head height,
    // facing away, with the item in a slot and a stone button against its back (its rising edge fires it). A test aid, as
    // FALCON_TEST_VILLAGER is: a scripted run cannot open a dispenser and fill it.
    void testDispenser();
    // FALCON_TEST_STATIONS=lectern,cartography_table,crafter: a row of them in front of the player, filled (a test aid, as
    // FALCON_TEST_DISPENSER is: a scripted run cannot open a window and put things in it).
    void testWorkStations();
    // ---- villager trading (game_session_trading.cpp) ----
    // Mob.interact on a villager (Villager.mobInteract): opens its trades, or says "no" when it has none to make. False when the mob is not a villager.
    bool interactVillager(int mobId);
    // ---- the animals (game_session_animals.cpp) ----
    // Mob.interact on an animal: its food (Animal.mobInteract), a sheep's shears or dye, the bone, cod or seeds that tame one (TamableAnimal.tame), and
    // the empty hand that sits a tamed one down. False when the animal has nothing to do with the item, so that the click carries on to the block.
    bool interactAnimal(int mobId, bool offhand);
    // FALCON_TEST_ANIMALS (a test aid: a scripted capture cannot type /summon): a row of animals in front of the player, each name possibly with ":baby",
    // ":love", ":sheared" or ":tame" after it.
    void openTestAnimals();
    // The window of a villager of this world (MerchantMenu): its offers, its level, and the two cost slots that a click in the list fills.
    bool openVillagerTrades(int mobId);
    // MerchantMenu.setSelectionHint / updateSellingItem: an offer is chosen; the cost slots show what it costs and the result what it gives.
    void selectVillagerTrade(int index);
    void refreshTradeSlots();
    // MerchantResultSlot: whether the player can pay for the chosen offer (and the offer has a use left).
    [[nodiscard]] bool canTakeVillagerTrade();
    // MerchantResultSlot.onTake: the costs leave the inventory, the offer is one use further, the villager is paid its experience (and may level
    // up), the player is paid the few points of experience a trade gives, and the trade is heard.
    void takeVillagerTrade();
    // The villager the open window belongs to, or null (it was closed, or it died).
    [[nodiscard]] Mob* tradeVillager();
    void openTestVillager();  // FALCON_TEST_VILLAGER (a test aid: a villager in front of the player, for a scripted capture)
    void storageBlockReplaced(Block old, Block now, int x, int y, int z);
    void connectChest(int x, int y, int z);
    void addExperience(int points);
    void awardFurnaceExperience(BlockStorage& storage);
    // ---- the enchanting table (game_session_enchanting.cpp) ----
    // The world's enchantments, read the first time something asks (null: the game files have none, and a table offers nothing).
    [[nodiscard]] const EnchantmentRegistry* enchantments();
    // EnchantingTableBlock.useWithoutItem / EnchantmentMenu: the window of a table at (x, y, z), with the three offers of what is
    // in its first slot worked out at once. False (and nothing opened) when the game's enchantment files are missing.
    bool openEnchantingTable(int x, int y, int z);
    // How many bookshelves the table can draw on (EnchantingTableBlock's own count, 0..15): two blocks out in a ring, one block above
    // the table's level, with a clear cell above each shelf.
    [[nodiscard]] int bookshelfPowerAt(int x, int y, int z);
    // EnchantmentMenu.slotsChanged: the three offers the item in the table's first slot buys — a cost in levels (0: none), and the one
    // enchantment of the roll that the offer's clue names (a number in this game's own registry, and its level).
    void updateEnchantingOffers();
    // EnchantmentMenu.clickMenuButton: paying for one offer (levels and lapis, or nothing in creative) and putting what it rolls on the item.
    bool enchantItem(int button);
    // Player.giveExperiencePoints' repair_with_xp (mending): experience repairs what is worn and enchanted with it, two points of
    // durability a point. `points` is what is left for the player afterwards.
    void repairWithMending(int& points);
    // ---- the anvil (game_session_anvil.cpp) ----
    // What repairs what (the items' repairable component), read the first time an anvil is opened (null: the game files have none, and
    // only the same-item repair and the name work).
    [[nodiscard]] const RepairMaterials* repairMaterials();
    // AnvilBlock.use / AnvilMenu: the window of an anvil at (x, y, z), with the result of what is in it worked out as it changes; false
    // when it could not be opened.
    bool openAnvil(int x, int y, int z);
    // AnvilMenu.createResult, for the open window: what its two slots and its name box make (world/anvil.hpp), for how many levels.
    void updateAnvilResult();
    // AnvilMenu.onTake: the levels are paid, the first slot is used up and so many of the second, the result keeps the prior work
    // penalty it was worked out with, and in survival the anvil itself may chip (12 % of the uses).
    void takeAnvilResult();
    // What the enchantments of an item do where they act: what efficiency adds to a dig (Player.getDigSpeed), whether unbreaking
    // saves a point of wear, the tool's fortune (the loot tables' weights), and the four armor slots as something to protect.
    [[nodiscard]] float toolEfficiencyBonus(const ItemStack& tool);
    [[nodiscard]] bool wearSkipped(const ItemStack& stack);
    [[nodiscard]] int toolFortune(const ItemStack& tool);
    [[nodiscard]] std::vector<ItemStack> wornArmor() const;
    // ---- the work stations (game_session_stations.cpp): the stonecutter, the loom, the grindstone, the smithing table and the beacon ----
    // The stonecutting and smithing recipes, the banner patterns and the item tags those windows ask about. They are read on the loading thread at
    // start-up and installed there (null: they are not there yet, or the files have none, and the windows that need them say so and do not open).
    [[nodiscard]] const StationData* stationData();
    bool openStonecutter(int x, int y, int z);   // StonecutterBlock.useWithoutItem: the item, the list of what it cuts into, and the chosen one
    bool openLoom(int x, int y, int z);          // LoomBlock.useWithoutItem: a banner, a dye, a pattern item, and the banner they make
    bool openGrindstone(int x, int y, int z);    // GrindstoneBlock.useWithoutItem: two things ground into one, and its experience
    bool openSmithingTable(int x, int y, int z); // SmithingTableBlock.useWithoutItem: a template, a base and an addition
    bool openBeacon(int x, int y, int z);        // BeaconBlock.useWithoutItem: the payment, the powers and the pyramid under it
    // StonecutterMenu.slotsChanged / setSelectedRecipeIndex: the list the item in the first slot can be cut by, which one is chosen, and the result.
    void updateStonecutterResult();
    void chooseStonecutterRecipe(int index);
    void takeStonecutterResult();  // the result was taken: one of the input is used up
    // LoomMenu.slotsChanged / selectedBannerPatternIndex: the patterns this player may pick, which one is chosen, and what the three slots make.
    void updateLoomResult();
    void chooseLoomPattern(int index);
    void takeLoomResult();  // the result was taken: a banner, a dye and, when it needs one, the pattern's item
    // GrindstoneMenu.createResult / onTake.
    void updateGrindstoneResult();
    void takeGrindstoneResult();
    // SmithingMenu.createResult / onTake.
    void updateSmithingResult();
    void takeSmithingResult();
    // BeaconBlockEntity: how many layers of the pyramid under the block are whole (0..4, #minecraft:beacon_base_blocks), the powers chosen, and what
    // the window shows (the level in the first number, the chosen powers in the second and third).
    [[nodiscard]] int beaconLevelAt(int x, int y, int z) const;
    void updateBeaconWindow();  // the numbers of the open window, from the block it belongs to
    void chooseBeaconPower(int index);  // a click on one of the six power buttons (its number in beaconPowers())
    void confirmBeaconPower();          // the confirm button: the payment is spent, the powers set, the window shut
    // BeaconBlockEntity.serverTick: every 80 ticks, the powers of every beacon whose chunk is loaded go on the player when they stand in reach.
    void tickBeacons();
    // The beams of the beacons of this world, drawn with the world: a column of light from the top of each powered beacon to the sky.
    void renderBeaconBeams(const std::array<double, 3>& camPos);

public:
    // ---- the maps (world/maps.hpp): the cartography table, and the picture filling in as the player explores ----
    // The maps of the dimension the player is in (a map belongs to its dimension, as MapItemSavedData does on a server). The save keeps them
    // per dimension, and a map's own `dimension` says which level its picture is of.
    [[nodiscard]] MapStore& maps() { return maps_; }
    [[nodiscard]] const MapStore& maps() const { return maps_; }
    // MapItem.update, once a second for every map the player carries (or has open in a window): the picture of what they have explored.
    void tickMaps();
    // EmptyMapItem.use: an empty map becomes a filled one (a new map, centred where the player stands, at scale 0). False when the world
    // already holds as many maps as it may.
    bool useEmptyMap(ItemStack& stack);
    // The yellow cursor on a map's picture: where this player is on it, in 128ths of the picture; false when they are off the map or in
    // another dimension (a marker the game does not draw then).
    [[nodiscard]] bool mapMarker(const MapData& map, int& px, int& pz) const;
    // The map's own picture as a texture (world/maps.hpp: mapImage), made the first time it is drawn and made again when the map has
    // filled in further. Null for a map this world does not have. Needs the graphics card: called from the drawing code only.
    [[nodiscard]] const Texture2D* mapTexture(int id);
    // Whether a map is locked (a lock is the map's own data: every copy of it shows it).
    [[nodiscard]] bool mapLocked(int id) const {
        const MapData* map = maps_.find(id);
        return map != nullptr && map->locked;
    }

private:
    // CartographyTableBlock.useWithoutItem: the map, what is put with it (an empty map, paper or a glass pane), and what it becomes.
    bool openCartographyTable(int x, int y, int z);
    void updateCartography();  // CartographyTableMenu.updateResult
    void takeCartographyResult();  // the empty map, the paper or the pane is spent
    // LecternBlock.useWithoutItem: the window of a lectern that has a book (a book is put on it by a right click, LecternBlock.tryPlaceBook).
    bool openLectern(int x, int y, int z);
    void showLecternPage();  // the page of the open lectern, worked out again after it turns
    void turnLecternPage(int delta);  // LecternBlockEntity.pageBack / pageForward, and the block's `powered` and signal follow
    void takeLecternBook();           // "Take Book": the book goes into the player's inventory
    // A book in the hand (BookViewScreen for a written one, BookEditScreen for a writable one). `slot` is the inventory slot it is in.
    bool openBook(int slot);
    void showBookPage();
    void turnBookPage(int delta);
    void editBookPage(const std::string& text);  // the page's text as typed
    void signBook(const std::string& title);     // BookSignScreen: a written book from a writable one
    // CrafterBlock.useWithoutItem: its 3 x 3 grid, the switch on each slot, and the preview of what a pulse would make.
    bool openCrafter(int x, int y, int z);
    void updateCrafterPreview();  // CrafterMenu's preview: the recipe the grid makes (with the switched-off slots empty)
    void toggleCrafterSlot(int slot);  // CrafterScreen.slotClicked on an empty slot: its switch flips
    // CrafterBlock.tick (the four-tick tick of a rising redstone edge): what the grid makes is thrown out in front of the block (into a
    // container that is there, or as an item entity), one of each ingredient spent (world/block_containers.hpp: craftFromGrid).
    void craftFrom(int x, int y, int z);
    // The book lying open on each lectern of this world, drawn with the world (LecternRenderer: the game's own book model, from
    // textures/entity/enchantment/enchanting_table_book.png, lying on the lectern's top plate).
    void renderLecternBooks(const std::array<double, 3>& camPos);
    void tickCrafters();  // the animation the block shows while it crafts (`crafting` for six ticks)
    // The y of the highest block of a column, for a map's surface (kMinY - 1 for a column of nothing).
    [[nodiscard]] int mapSurfaceY(int x, int z) const;

    void die();
    void drawHotbar(GuiGraphics& graphics, int guiWidth, int guiHeight);
    // Hud.extractPlayerHealth and the experience bar: the hearts above the left of the hotbar, the food above the right, the experience strip between.
    void drawSurvivalBars(GuiGraphics& graphics, int guiWidth, int guiHeight);
    // Hud.extractEffects: the effect icons in the top right corner (one column for the beneficial ones, one 26 lower for the rest).
    void drawEffectIcons(GuiGraphics& graphics, int guiWidth);
    // The debug screen's two columns: the left one is the game (position, world, drawing), the right one the PC and what is looked at.
    void drawDebugScreen(GuiGraphics& graphics, int guiWidth);
    [[nodiscard]] std::vector<std::string> debugLinesRight() const;
    void refreshSystemLines();
    void collectDrop(Block broken, int x, int y, int z, const ItemStack& tool, bool correctTool);
    // A block taken out of the world by the player: the block goes, it sounds, and in survival it drops what its loot table says (and wears the tool).
    void breakBlockAt(int x, int y, int z, bool survival);
    // ClientLevel.addDestroyBlockEffect: the bits a broken block throws, out of its own particle picture, through the cells of its shape (TerrainParticle).
    void spawnBlockBreakParticles(Block broken, int x, int y, int z);
    void digSurvival(double dt, bool fresh);   // MultiPlayerGameMode.startDestroyBlock / continueDestroyBlock; `fresh`: the button went down this frame
    void stopDigging(bool abort = true);  // (on a server an abort is told to it)
    void swingArm(bool offhand = false);  // that hand swings (and on a server the arm swing is told to it)
    bool useItemRemote();                 // right click on a server: the block clicked or the item in the hand
    // CompassItem.useOn: a compass used on a lodestone is bound to it (the lodestone_tracker component), keeping one item if
    // the stack holds more (or the whole stack in creative), and is named for the lodestone from then on.
    void useCompassOnLodestone(ItemStack& stack, int x, int y, int z);
    void syncCreativeSlots();             // creative on a server: what the player took or put in the inventory is told to it
    void damageHeldTool(int amount);
    // Where a command runs from (game_commands.cpp): the player's feet, or the place and facing /execute put it. Relative ~ coordinates
    // and the distance selector are measured from here.
    struct CommandOrigin {
        double x = 0.0, y = 0.0, z = 0.0;
        float yaw = 0.0f, pitch = 0.0f;
    };
    void runCommand(const std::string& text);  // a command typed in the chat, without its "/"
    // The same, run as somebody in particular and from somewhere in particular: what /execute leaves for the command after "run".
    // `selfIsPlayer` false means the executor is the mob `selfMob` of this world (its @s, its rotation). `depth` stops a runaway chain.
    void runCommandAs(const std::string& text, bool selfIsPlayer, int selfMob, const CommandOrigin& origin, int depth);
    void applyGameRule(const std::string& rule, const std::string& value);
    void tickBurning();
    // Powder snow (world/powder_snow.hpp): the cold a body takes inside it (Entity.freezeTime), the boots that keep it off, and the flames it puts
    // out. Runs with the other health ticks.
    void tickFreezing();
    void tickMobs();
    // ---- buckets and what the fluids do to each other (game_session_buckets.cpp)
    bool useBucket(const std::array<double, 3>& eye, const std::array<double, 3>& look, bool offhand = false);
    // AbstractCauldronBlock.useItemOn through CauldronInteraction: the cauldron the look meets takes the click with what the hand holds (a
    // bucket of water, lava or powder snow fills it, an empty bucket empties it, a glass bottle takes a level of water). False when there is no
    // cauldron there, or it has nothing to say to that item.
    bool useCauldron(const std::array<double, 3>& eye, const std::array<double, 3>& look, bool offhand);
    // MobBucketItem.use: a bucket with a fish in it puts the fish back into the water that is looked at, and the empty bucket is left in the
    // hand. False when there is no source of water within reach.
    bool placeFish(const std::array<double, 3>& eye, const std::array<double, 3>& look, bool offhand);
    // Bucketable.bucketPlayer (AbstractFish.mobInteract): a water bucket on a fish takes it, and the bucket of that fish is left in the hand.
    // False when the mob is not a fish or the hand holds something else.
    bool bucketFish(int mobId, bool offhand);
    void fluidReact(int x, int y, int z);
    void fizzAt(int x, int y, int z);
    void tickFluids();
    void holdForLoading();  // the loading screen until the chunks round the player are there (a teleport far away)
    // ---- boats put down in a world of this computer (game_session_boats.cpp) ----
    struct LocalBoat {
        BoatBody body;
        std::string type;  // "oak_boat", "bamboo_raft": its item and the entity model to draw
        int id = 0;
        double xo = 0.0, yo = 0.0, zo = 0.0;  // where it was a tick ago, for the frames between ticks
        float yawo = 0.0f;
        int paddleSoundTicks = 0;
    };
    bool placeBoat(ItemStack& stack);  // BoatItem.use: one on the water, ice or ground the player looks at
    // The boat under the crosshair (its id, or -1): the one a right click boards, or a left click hits. `distance` is where the line met it.
    [[nodiscard]] int localBoatUnderCrosshair(const std::array<double, 3>& eye, const std::array<double, 3>& look, double maxDistance, double* distance = nullptr) const;
    [[nodiscard]] LocalBoat* localBoat(int id);
    void boardLocalBoat(int id);
    void dismountLocalBoat();
    // Player.attack on a boat (VehicleEntity.hurtServer): the blow lands; at more than 40 damage the boat breaks and puts itself down.
    void attackLocalBoat(int id);
    void destroyLocalBoat(int id, bool dropItem);
    [[nodiscard]] bool ridingLocalBoat() const { return ridingBoatId_ >= 0; }
    // One game tick of every boat that is in a loaded chunk; the boat being ridden takes the rider's keys.
    void tickLocalBoats(const BoatInput& ridden, bool steering);
    void renderLocalBoats(const std::array<double, 3>& camPos);
    [[nodiscard]] std::vector<SavedBoat> savedBoats() const;
    void loadBoats(const std::vector<SavedBoat>& boats);

    // ---- displays (game_session_displays.cpp) ----
    // One game tick of the displays: Display.interpolateDisplay's clock runs down, and a mod entity's own tick is called.
    void tickDisplays();
    // The displays of this frame, for the pass that runs after the terrain and before the see-through blocks: a block state's model or an
    // item's, placed by the display's transformation, and a text display's glyphs on a billboard of the font's own atlas.
    void renderDisplays(const std::array<double, 3>& camPos);
    // FALCON_TEST_DISPLAYS (a test aid): one of each kind three blocks in front of the player, once the world is ready.
    void spawnTestDisplays();

    // ---- mod entities (world/mod_entity.hpp) in a world of this computer (game_session_mod_entities.cpp) ----
    // One game tick of every mod entity: its own step (the mod's, through the list's host), the lifetime, the fall and the blocks in the way.
    void tickModEntities();
    // What a mod hears of its own entities (its step, the blows, the player's blow, their death): the list's host, filled in once by the constructor, so
    // that the events are delivered from the client and never by a callback the mod stored (docs/mods/sandbox.md).
    void wireModEntityHost();
    // The mod entities of this frame, in the pass that draws the other entities: a block's or an item's model placed by the entity's yaw and scale,
    // or the boxes of the mod's own model posed by entity_draw as a mob's are.
    void renderModEntities(const std::array<double, 3>& camPos);
    // The nearest mod entity the line meets within `maxDistance` (its id, or -1): what the player's click hits.
    [[nodiscard]] int modEntityUnderCrosshair(const std::array<double, 3>& eye, const std::array<double, 3>& look, double maxDistance, double* distance = nullptr) const;
    // The dimension's saved mod entities, and putting them back.
    [[nodiscard]] std::vector<SavedModEntity> savedModEntities() const { return modEntities_.saved(); }
    void loadModEntities(const std::vector<SavedModEntity>& entities) { modEntities_.loadSaved(entities); }
    // FALCON_TEST_MOD_ENTITIES (a test aid): a row of mod entities in front of the player, one of each model kind, once the world is ready.
    void spawnTestModEntities();
    // A picture a mod names ("examplemod:textures/entity/blob.png"), from the resource packs (a mod's own folder is one: <mods>/<modid>/assets/...) and
    // then, for a mod whose pack the player has not turned on, straight out of that folder. Null when it is not there (looked for once).
    [[nodiscard]] const Texture2D* modEntityTexture(const std::string& location);
    // A mod's own model made ready to draw: every box as entity_draw wants it, with the picture and the tint it is drawn with. Built once per model
    // (modEntityModelKey), so a model is not cut into faces again every frame.
    struct ModEntityPartDraw {
        EntityPart part;
        const Texture2D* texture = nullptr;
        std::array<float, 3> tint{1.0f, 1.0f, 1.0f};
    };
    [[nodiscard]] const std::vector<ModEntityPartDraw>& modEntityModel(const ModEntityModel& model);

    // ---- minecarts put down in a world of this computer (game_session_minecarts.cpp) ----
    struct LocalMinecart {
        MinecartBody body;
        std::string type;  // "minecart", "chest_minecart": its item and the entity model to draw
        int id = 0;
        double xo = 0.0, yo = 0.0, zo = 0.0;  // where it was a tick ago, for the frames between ticks
        float yawo = 0.0f, tilto = 0.0f;
        // The detector rail this cart is standing on (DetectorRailBlock.checkPressed: it gives a signal while a cart is on it), or -1s.
        std::array<int, 3> detector = {-1, -1, -1};
    };
    bool placeMinecart(ItemStack& stack);  // MinecartItem.use: a cart on the rail the player looks at
    [[nodiscard]] int localMinecartUnderCrosshair(const std::array<double, 3>& eye, const std::array<double, 3>& look, double maxDistance, double* distance = nullptr) const;
    [[nodiscard]] LocalMinecart* localMinecart(int id);
    void boardLocalMinecart(int id);
    void dismountLocalMinecart();
    // Player.attack on a cart (VehicleEntity.hurtServer): the blow lands; at more than 40 damage the cart breaks into its item.
    void attackLocalMinecart(int id);
    void destroyLocalMinecart(int id, bool dropItem);
    [[nodiscard]] bool ridingLocalMinecart() const { return ridingMinecartId_ >= 0; }
    // One game tick of every cart that is in a loaded chunk (it takes no keys: a cart follows its rails, a rider steers nothing).
    void tickLocalMinecarts();
    void renderLocalMinecarts(const std::array<double, 3>& camPos);
    [[nodiscard]] std::vector<SavedMinecart> savedMinecarts() const;
    void loadMinecarts(const std::vector<SavedMinecart>& minecarts);
    // PoweredRailBlock.isRailPowered's question, asked of this world's redstone: the strongest signal reaching the block there.
    [[nodiscard]] int railSignal(int x, int y, int z) const;
    // DetectorRailBlock.checkPressed: the rail's "powered" property follows whether a cart stands on it (the redstone system reads it).
    void pressDetectorRail(int x, int y, int z, bool on);

    // ---- the fishing rod cast into a world of this computer (game_session_fishing.cpp) ----
    // The bobber that is out: the game's FishingHook, with its own clock (world/fishing.hpp). It is not saved with the world: a
    // bobber is cast for the moment, and the game keeps none in a save.
    struct LocalFishing {
        FishingBobber bobber;
        bool announced = false;  // (a test aid: the log has said where the cast came down)
    };
    // FishingRodItem.use: a rod with a bobber out reels that one in; a rod without one casts a new bobber out from the eye. False
    // when nothing happened (a server owns the world, the player is a spectator, or the rod could not be found).
    bool useFishingRod(ItemStack& stack);
    // The bobber reeled in: a fish that was biting is rolled from the game's fishing table (the roll is in the session's own random
    // numbers) and thrown at the player, with its experience; the rod (`stack`, in whichever hand cast it) wears a point. Either way
    // the bobber is gone.
    void reelInFishingRod(ItemStack& stack);
    // One game tick of the bobber: its flight, its float, and the bite.
    void tickFishing();
    void renderFishingRod(const Camera& cam);
    // The water the bobber asks about, and the game's open-water rule over the block it floats on.
    [[nodiscard]] FishingLevel fishingLevel();
    std::optional<LocalFishing> fishing_;  // the bobber that is out, if one is

    // ---- potions: what a bottle does, and the splash ones thrown in a world of this computer (game_session_potions.cpp) ----
    // The effects a bottle gives (its potion_contents): each one, scaled by how far the body stood from the splash (`distance`, 0 for a sip
    // of the bottle). The instant ones are worked out here (InstantHealthMobEffect heals four points a level times that share, and the harm
    // and saturation the same way); the rest are given for what is left of their length, if that is over twenty ticks.
    void applyPotionEffects(const PotionContents& contents, double distance = 0.0);
    // SplashPotionItem.use: a splash (or lingering) potion is thrown from the eye (ThrownPotion.shootFromRotation), not drunk.
    bool throwPotion(ItemStack& stack, bool offhand);
    // BottleItem.use: a glass bottle dipped in a water source becomes a bottle of water, which is where every potion starts (the stand
    // takes one and a nether wart). False when the look meets no water.
    bool fillBottle(ItemStack& stack, bool offhand);
    struct LocalPotion {
        PotionContents contents;  // what the bottle holds
        Item item = Item::Air;    // "splash_potion" or "lingering_potion": what it is drawn as
        // What was thrown, for a throwable that is not a bottle (ThrowableItemProjectile): "snowball", "egg", "ender_pearl" or
        // "wind_charge". A bottle leaves this empty and carries its effects in `contents` instead.
        std::string throwable;
        double x = 0.0, y = 0.0, z = 0.0;
        double vx = 0.0, vy = 0.0, vz = 0.0;
        double xo = 0.0, yo = 0.0, zo = 0.0;  // where it was a tick ago, for the frames between ticks
        double targetX = 0.0, targetY = 0.0, targetZ = 0.0;
        bool hasTarget = false;
        bool surviveAfterDeath = true;
        int age = 0;
        int dimension = 0;
    };
    std::vector<LocalPotion> potions_;  // (not saved with the world: a bottle in the air is the moment's, like the bobber)
    void tickPotions();  // one game tick of every bottle in the air: its flight, and what it breaks on
    void splashPotion(const LocalPotion& potion);  // ThrownPotion.splash: what it gives whoever stood within four blocks
    // ThrowableItemProjectile.onHit for the four things that are not bottles: the snowball and the egg (three points against a blaze or
    // the ender dragon and nothing else), the ender pearl (it takes the thrower after it) and the wind charge (a burst that pushes
    // whatever stands near it away).
    void breakThrowable(const LocalPotion& throwable);
    void renderPotions(const std::array<double, 3>& camPos);

    // ---- the player's own ranged weapons and the shield (game_session_projectiles.cpp) ----
    // BowItem.releaseUsing: the arrow leaves from the eye at the power the draw had reached (its speed, spread, damage and the
    // enchantments of the bow). False when nothing was shot — no arrow to shoot, or a draw under a tenth — and the bow is then not worn.
    bool fireBow(ItemStack& bow, bool offhand);
    // CrossbowItem: a charged crossbow fires the arrow it holds (multishot sends two more) and is empty again; an uncharged one has just
    // finished winding up and takes an arrow out of the inventory (CrossbowItem.onUseTick).
    bool fireCrossbow(ItemStack& crossbow, bool offhand);
    bool loadCrossbow(ItemStack& crossbow);
    // TridentItem.releaseUsing: the trident leaves the hand as a ThrownTrident (`useTicks` of wind-up), or, with riptide and the
    // thrower in water or rain, it launches them instead. False when the use was too short to count.
    bool releaseTrident(ItemStack& trident, bool offhand, int useTicks);
    // ThrowableItemProjectile.use: a snowball, an egg, an ender pearl or a wind charge is thrown from the eye, and what it does when it
    // breaks is in game_session_potions.cpp with the rest of what flies.
    bool throwThrowable(ItemStack& stack, bool offhand);
    // What the enchantments of a drawn bow or a wound crossbow give its shot: power, punch, flame, infinity, multishot, piercing and
    // quick charge. One place for the enchantment side to be filled in; an enchantment the data does not carry adds nothing.
    struct ArrowHooks {
        float damageBonus = 0.0f;  // power: added to the arrow's own base damage (minecraft:damage on the arrow)
        float knockback = 0.0f;    // punch: how far the arrow pushes what it hits (0.5 a block a level)
        int pierce = 0;            // piercing: how many more bodies the arrow goes through
        int multishot = 0;         // multishot: extra arrows, two above the first level
        bool flame = false;        // flame: sets what the arrow hits alight
        bool infinity = false;     // infinity: the bow shoots without using an arrow up
        int quickCharge = 0;       // quick charge: ticks off the crossbow's wind-up
    };
    [[nodiscard]] ArrowHooks arrowHooks(const ItemStack& weapon);
    // Player.getProjectile: one arrow out of the inventory, used up unless `freeShot` (creative, or an infinity bow). False when the
    // inventory holds none.
    bool takeArrow(bool freeShot);
    // The shot itself: an arrow from the eye along the look (turned `yawOffsetDegrees` aside for a multishot) at `speed` blocks a tick,
    // scattered the way Projectile.shoot scatters, owned by the player. It goes into the world's own shots (Mobs::shoot).
    void shootArrowFromPlayer(double speed, float baseDamage, float inaccuracy, const ArrowHooks& hooks, bool crit, float yawOffsetDegrees = 0.0f);
    // A thrown trident's flight, its return (loyalty) or where it lies when it has none, and the trident itself drawn in the air.
    void tickPlayerTridents();
    // ThrownEnderpearl: the pearl takes the player where it broke, at the price of Player's five points of damage.
    void teleportToPearl(const LocalPotion& pearl);
    // LivingEntity.isBlocking: a shield is up (the use state), and no axe has just taken it out. False on a server, whose shield is its own.
    [[nodiscard]] bool blockingWithShield() const;
    // Player.disableShield: an axe blow takes the shield out for five seconds: it drops and cannot be raised meanwhile.
    void disableShield();

    // A trident in the air (ThrownTrident). It is the client's own, like the bobber: a server flies its own tridents.
    struct LocalTrident {
        ItemStack stack;  // the trident itself, with what it is enchanted with (loyalty brings it back)
        double x = 0.0, y = 0.0, z = 0.0;
        double vx = 0.0, vy = 0.0, vz = 0.0;
        double xo = 0.0, yo = 0.0, zo = 0.0;  // where it was a tick ago, for the frames between ticks
        int age = 0;
        int stuck = 0;  // ticks since it stopped in a block (0: in flight)
        int dimension = 0;
    };
    std::vector<LocalTrident> tridents_;
    void renderPlayerTridents(const std::array<double, 3>& camPos);

    // ---- paintings and item frames hung on blocks of a world of this computer (game_session_hanging.cpp) ----
    struct LocalHanging {
        bool frame = false;  // an item frame (or a glow one) rather than a painting
        bool glow = false;   // a glow item frame: what it holds is drawn at full brightness
        std::string variant; // a painting: the asset name of its picture ("kebab")
        int width = 1, height = 1;  // a painting's size in blocks
        int x = 0, y = 0, z = 0;    // the block it was put down in: a painting's bottom left corner, or the cell in front of a frame's wall
        int facing = 0;             // 0 south, 1 west, 2 north, 3 east: the way it looks
        ItemStack item;             // what a frame holds
        int rotation = 0;           // that item's turn, in eighths of a turn
        int id = 0;
    };
    // PaintingItem.useOn / ItemFrameItem.useOn: a picture or a frame on the wall that is looked at. False (and nothing used up) when
    // there is no wall face to hang it on, no room for it, or another hanging already covers the place.
    bool placeHanging(ItemStack& stack);
    [[nodiscard]] int localHangingUnderCrosshair(const std::array<double, 3>& eye, const std::array<double, 3>& look, double maxDistance, double* distance = nullptr) const;
    [[nodiscard]] LocalHanging* localHanging(int id);
    // Whether a picture may hang over this block (it is air, or something a block put down would replace), and whether another painting
    // or frame already covers it.
    [[nodiscard]] bool canHangOver(int x, int y, int z) const;
    [[nodiscard]] bool hangingCovers(int x, int y, int z) const;
    // The box a painting or a frame fills: as wide and as high as what it covers, a sixteenth of a block thick against the wall.
    [[nodiscard]] Aabb localHangingBox(const LocalHanging& hanging) const;
    // A left click: a painting and an empty frame break (ItemFrame.hurt); a frame that holds something gives the item up first.
    void hitLocalHanging(int id);
    void breakLocalHanging(int id, bool drop);
    // A right click on a frame: put the held item in when it is empty, else turn what is in it an eighth of a turn.
    void interactLocalHanging(int id, bool offhand);
    // A picture that loses its wall, or a block that is put into what it covers, falls down (HangingEntity.tick: !survives()).
    void tickLocalHangings();
    void renderLocalHangings(const std::array<double, 3>& camPos);
    [[nodiscard]] std::vector<SavedHanging> savedHangings() const;
    void loadHangings(const std::vector<SavedHanging>& hangings);
    // The game's painting variants (data/minecraft/painting_variant), read once; empty when the game's files are missing.
    [[nodiscard]] const std::vector<PaintingVariant>& paintingVariants();

    // ---- the dimensions (game_session_dimensions.cpp) and the portals (game_session_portals.cpp)
    struct DimensionState {
        std::shared_ptr<const worldgen::OverworldGenerator> generator;
        std::shared_ptr<const Decorator> decorator;
        const Structures* structures = nullptr;  // this dimension's buildings (for the LOD structure overlay)
        std::function<void(Chunk&, int, int, const worldgen::ChunkExtras&)> decorate;
        // The window's decoration of this dimension (world/proto_window.hpp): the feature table it runs and the buildings that
        // go on a finished chunk. Both null when the dimension decorates the old one-chunk way through `decorate`.
        std::shared_ptr<const Features> features;
        std::function<void(Chunk&, int, int)> build;
        std::function<void()> activateBeard;  // this dimension's buildings as the generator's beardifier hook (its decorator's)
        std::shared_ptr<WorldEdits> edits;
        NbtTag mobs, containers;
        std::vector<ItemEntity> items;
        std::vector<XpOrb> orbs;
        std::vector<Display> displays;  // the displays belong to the level they were summoned in, as the game's entities do
        std::vector<SavedBoat> boats;
        std::vector<SavedMinecart> minecarts;
        std::vector<SavedHanging> hangings;
        std::vector<SavedModEntity> modEntities;  // the mod entities of this dimension: the ones that asked to be saved come back with it
        ModWorldData modData;  // what the mods keep in this dimension (the live store while the player is here, stashed when they travel)
        NbtTag maps;           // the maps of this dimension (MapStore::toNbt): a map belongs to the level it pictures, as MapItemSavedData does
        bool visited = false;
    };
    struct PortalFrame {
        int x = 0, y = 0, z = 0;  // the lowest cell of the opening at the left end (looking along the axis)
        int axis = 0;             // 0: the opening is in the plane of x, 1: of z
        int width = 0, height = 0;
    };
    struct Arrival {
        bool pending = false;
        int dimension = 0;
        bool portal = false;
        double x = 0.0, y = 0.0, z = 0.0;
    };
    bool prepareDimension(int dimension);
    void stashDimension();
    void completeArrival();
    [[nodiscard]] const worldgen::OverworldGenerator* activeGenerator() const;
    [[nodiscard]] std::filesystem::path dimensionSavePath(int dimension) const;
    [[nodiscard]] daycycle::Sky dimensionSky(const Camera& cam) const;
    mutable std::array<float, 3> fogSmooth_{};  // the Nether's fog as it is now: it moves towards the fog of the biomes round the camera, it does not jump
    mutable bool fogSmoothSet_ = false;
    mutable std::chrono::steady_clock::time_point fogSmoothAt_;
    [[nodiscard]] bool isBlockNamed(Block b, const char* name) const;
    [[nodiscard]] bool portalEmpty(Block b) const;
    [[nodiscard]] bool findPortalFrame(int x, int y, int z, int axis, PortalFrame& out) const;
    [[nodiscard]] bool findClosestPortal(double x, double z, int radius, PortalFrame& out) const;
    [[nodiscard]] bool playerInsideBlock(const char* name) const;
    bool tryLightPortal(int x, int y, int z);
    void checkPortalsAround(int x, int y, int z);
    void tryActivateEndPortal(int x, int y, int z);
    void createPortalAt(double x, double yHint, double z, int dimension, PortalFrame& out);
    void arriveByPortal(double x, double y, double z);
    void placeEndPlatform();
    void liftOutOfBlocks();
    void returnFromEnd();
    void startDragonFight();
    void makeExitPortal(bool active);
    void placeDragonEgg();
    void spawnNewGateway();
    void placeEndGatewayAt(int x, int y, int z);
    void placeEndIslandAt(int x, int y, int z);
    bool writeEndBlock(int x, int y, int z, Block block);
    bool endGatewayDestination(int x, int y, int z, std::array<double, 3>& out);
    void teleportInEnd(double x, double y, double z);
    void drawPortalOverlay(GuiGraphics& g, int guiWidth, int guiHeight);
    void drawSpyglassOverlay(GuiGraphics& g, int guiWidth, int guiHeight);
    // Every boss bar at the top of the screen, the Ender Dragon's own fight among them (BossHealthOverlay.render).
    void drawBossBars(GuiGraphics& g, int guiWidth, int guiHeight);
    void tickPortal();
    void tickDragonFight();
    void attackMob(int id);  // the player hits a mob: the damage the held item and the attack cooldown give, the knockback, the sounds
    // Player.attack's damage now, for any thing that is hit: the item's attack damage scaled by the charge of the cooldown (0.2 to 1),
    // half as much again for a critical hit, and a mace's falling smash.
    struct Blow {
        float damage = 0.0f;
        float strength = 0.0f;  // how far the attack had charged, 0..1 (the sound and a sprint's second push use it)
        bool crit = false;
    };
    [[nodiscard]] Blow blowDamage();
    // How far the attack has charged (the attack indicator draws this, and a hit's damage is scaled by it).
    [[nodiscard]] float attackStrengthScale();
    void mobHitsPlayer(float amount, double fromX, double fromZ, float knockback);
    void renderLocalMobs(const std::array<double, 3>& camPos);
    void renderDragonBeams(const std::array<double, 3>& camPos);  // the beam from the crystal that heals the dragon to the dragon (EnderDragonRenderer.submitCrystalBeams)
    // The entity visibility cull of this frame (started at the top of renderWorld, taken back before the entities are drawn): the
    // conservative bounding spheres of the local mobs and projectiles (or the server's entities) are tested against the view
    // frustum on a worker thread. Indices are those of the lists rendered, in order: the mobs first, then projectiles, or the
    // server's entities in map order.
    void beginEntityCull(const Matrix4f& viewProj, const std::array<double, 3>& camPos);
    void finishEntityCull();
    [[nodiscard]] bool entityCullAllows(std::size_t index) const;
    void runEntityCull(const Frustum& frustum);
    // F3 + B and F3 + G: the lines the game's EntityHitboxDebugRenderer and ChunkBorderRenderer draw (game_session_debug.cpp).
    [[nodiscard]] std::vector<WorldRenderer::DebugLine> debugGizmos();
    bool debugChord(int key);  // the rest of the F3 chords (D, C, A, B, G, Q), with the chat feedback the game gives; true if the key was one (it is then not a key of the game as well)
    void debugMessage(const std::string& text);
    void renderModHud(GuiGraphics& graphics, int guiWidth, int guiHeight);  // what the mods' HUDs draw
    void renderModLevel(const Camera& camera, int framebufferWidth, int framebufferHeight);  // what they draw in the level
    [[nodiscard]] bool runModCommand(const std::string& line);  // a client command of a mod (true when one answered it)
    [[nodiscard]] jvm::HostState modHostState(int guiWidth, int guiHeight) const;
    void modKeyEvent(const KeyId& key, bool pressed);                       // a key a mod asked for was pressed or let go
    // Falcon's own mods (mods/wasm/): the same tick, HUD and key hooks as the VM's, beside them. The bridge is what a mod may reach of the world.
    void tickWasmMods();
    void renderWasmModHud(GuiGraphics& graphics, int guiWidth, int guiHeight);
    // The GUI units the mod HUD was last drawn in: what hud_size answers (a mod places things beside the centred hotbar with it).
    int wasmGuiWidth_ = 0, wasmGuiHeight_ = 0;
    void wasmModKeyEvent(const KeyId& key, bool pressed);
    [[nodiscard]] wasm::ModBridge wasmBridge();
    // The mods, unless one is already running: a host call that comes back to the world (a mod placing a block, say) must not deliver an event into it again.
    [[nodiscard]] wasm::ModHost* wasmMods();
    // What a mod may change and ask of the world (world/mod_world.hpp), made the first time it is asked for and then kept: every write of it goes
    // through the systems that own the world, under the caps a mod cannot lift (game_session_mod_world.cpp).
    [[nodiscard]] ModWorld& modWorld();
    void tickTime();  // the clock: a tick of the day, unless the game rule advance_time is off
    void tickRemoteTime();  // the day of a server: advanced locally at the rate the server's own clock runs at, and set outright by every set_time
    void tickWeather();  // the weather: a tick of the cycle (unless advance_weather is off), the eased levels, the bolts and the rain's sound (game_session_weather.cpp)
    // The y of the highest block of a column that is not air (kMinY - 1 for a column of nothing, or one that is not loaded): where a bolt comes
    // down, and the ground a strike sets fire to.
    [[nodiscard]] int weatherTopAt(int x, int z) const;
    // The rain's own sound (the game loops weather.rain; this plays it again every couple of seconds, and weather.rain.above under cover).
    void tickWeatherSound();
    void pumpRemote();
    // What is sent to the server each tick. A rider (`riding`) sends how it looks round and nothing of its position; one who steers a boat also sends the boat's place.
    void sendRemoteTick(const PlayerInput& input, bool riding = false, const BoatBody* steered = nullptr);
    // A tick of a player who sits in something the server tells of (ClientboundSetPassengersPacket): a boat this player is first to sit in is driven here with the game's own motion
    // (the server checks what is sent of it); anything else is where the server puts it. The rider is put on its seat either way.
    void tickRiding(const PlayerInput& input);
    [[nodiscard]] bool riding() const;
    void leaveVehicle();
    // Boat.clampRotation: a rider of a boat looks at most 105 degrees to either side of the way it points.
    void clampRiderYaw(float boatYaw);
    void renderRemotePlayers(const std::array<double, 3>& camPos);
    // The tables the world does not need the moment it appears (the advancements, the villagers' offers) are read on threads while it
    // opens; this takes each in on the frame it is done. The player's model for F5 is made the first time it is looked at.
    void pollDeferredLoads();
    void ensurePlayerBody();
    // LevelReader.getRawBrightness(pos, 0): block light, or sky light less the night's darkening (the crops and mushrooms read it).
    [[nodiscard]] int rawBrightnessAt(int x, int y, int z) const;
    // A new world starts at the generator's spawn height; if decoration (a tree, a building) put a block where the player
    // stands, this looks for the nearest free standing place in the loaded chunks and puts them there.
    void settleSpawn();
    void renderTestMobs(const std::array<double, 3>& camPos);
    // The player or mob (or boat) that the line from the eye along the look meets first within `maxDistance`, or -1 (its entity id): what a click hits.
    // The entity under the crosshair (its number or -1), and how far along the look the ray reaches it.
    [[nodiscard]] int entityUnderCrosshair(const std::array<double, 3>& eye, const std::array<double, 3>& look, double maxDistance, double* distance = nullptr) const;
    void drawNameTags(GuiGraphics& g, int guiWidth, int guiHeight, const Camera& cam);
    void drawPlayerList(GuiGraphics& g, int guiWidth);
    // The server's sidebar (Gui.renderScoreboardSidebar), its big text (Gui.renderTitle) and the action bar line (Gui.renderOverlayMessage).
    void drawScoreboard(GuiGraphics& g, int guiWidth, int guiHeight);
    void drawTitles(GuiGraphics& g, int guiWidth, int guiHeight);
    void drawActionBar(GuiGraphics& g, int guiWidth, int guiHeight);
    // A flint and steel or a fire charge used on a block (TNT goes off, a campfire or candle lights, else a fire starts next to it). True if it did something.
    bool useFireStarter(const std::string& item, const BlockHit& hit);
    void interact(double dt, bool active);
    // What a bound key or mouse button starts when it goes down (everything the game's KeyboardHandler.handleKeybinds does but the debug chords).
    void actionPress(const KeyId& id, int mods);
    [[nodiscard]] Camera camera() const;
    [[nodiscard]] std::vector<std::string> debugLines() const;

    struct Benchmark {
        bool running = false;
        bool done = false;
        double seconds = 0.0;
        double elapsed = 0.0;
        std::vector<float> cpu;  // ms per frame
        std::vector<float> gpu;
        std::vector<float> frame;  // wall-clock ms between frames
        std::size_t startRss = 0;
        std::size_t peakRss = 0;
        std::size_t endRss = 0;
        std::string finalStats;
        std::string workerStats;  // where the worker threads spent their time (terrain, decoration, light, mesh)
    };

    ScreenServices& services_;
    const ResourceManager& resources_;
    Window& window_;
    LevelInfo info_;
    // The game's data as this world reads it: its own folder, with the world's data packs laid over it (declared here so it
    // is built before everything that reads it: the world generator is made along with the other members).
    std::filesystem::path dataRoot_;
    std::shared_ptr<const BlockRegistry> registry_;
    std::shared_ptr<const BlockSupport> support_;  // what plants and double blocks need to stay (null: the game files are missing)
    std::unique_ptr<PlayerPreview> playerPreview_;  // the player model drawn in the inventory screens (null if the game files lack it)
    double playerAgeTicks_ = 0.0;                    // game ticks since the world opened (the arms of the player in the inventory sway with it)
    BlockModels models_;
    ItemIcons itemIcons_;
    HandRenderer hand_;
    std::shared_ptr<const worldgen::OverworldGenerator> overworld_;  // the game-exact terrain (null: Superflat or the simple fallback)
    // A server makes the world, so there is no generator, but its chunks still name the game's biomes and their grass, leaves and water take their colours: the biome files are read
    // on their own for that.
    std::shared_ptr<const worldgen::BiomeRegistry> remoteBiomes_;
    WorldRenderer renderer_;
    ParticleSystem particles_;  // the particles of this world (render/particle_system.hpp), ticked with it and drawn over it
    struct EntityCullSphere { float x, y, z, r; };
    CullWorker entityCullWorker_;
    std::vector<EntityCullSphere> entityCullSpheres_;
    std::vector<std::uint8_t> entityCullFlags_;
    std::size_t entityCullProjectileBegin_ = 0;
    std::size_t entityCullRemoteBegin_ = 0;
    bool entityCullPending_ = false;
    ParticleEmitters emitters_;  // the places that keep putting particles out (render/particle_emitters.hpp), ticked just before the particles
    ModWorldDraw modWorldDraw_;  // what the mods draw in the world itself (render/mod_world_draw.hpp), added by them each frame and gone with it
    bool emitterAidStarted_ = false;  // FALCON_EMITTER has been read once this session (a test aid, as FALCON_TEST_ANIMALS is)
    ModWorldStore modData_;          // what the mods keep in the dimension that is open (world/world_save.hpp); the other two keep theirs in dims_
    // The maps of the dimension that is open (world/maps.hpp), and the book a window has open: the lectern's block, or the slot of the
    // player's inventory the book was opened from (-1 for none).
    MapStore maps_;
    int mapTickTimer_ = 0;           // ticks to the next time the maps the player carries are brought up to date
    std::optional<std::array<int, 3>> lecternPos_;  // the lectern whose window is open (its page is the block's)
    int bookSlot_ = -1;              // the inventory slot of the book the window shows, or -1 when the window is a lectern's
    int cartographyZoomId_ = -1;     // the map the open cartography table made by zooming (dropped again if nobody takes it)
    // The pictures of the maps that have been drawn, by map id, with how many pixels each had when its texture was made.
    struct MapPicture {
        std::unique_ptr<Texture2D> texture;
        int explored = -1;
    };
    std::map<int, MapPicture> mapTextures_;
    std::unordered_set<ChunkPos, ChunkPosHash> spawnerScanned_;  // loaded chunks already searched for spawner blocks
    Player player_;

    Inventory inventory_;
    std::unique_ptr<InventoryMenu> inventoryMenu_;
    SelectedItemHighlight highlight_;
    Vitals vitals_;
    // The player's effects, the extra hearts absorption gives them, and the attributes they had before any effect changed them (the modifiers are worked out from those).
    std::vector<ActiveEffect> effects_;
    float absorption_ = 0.0f;
    long long effectTicks_ = 0;
    double baseMovementSpeed_ = 0.10000000149011612;
    double baseJumpStrength_ = 0.41999998688697815;
    std::shared_ptr<WorldEdits> edits_ = std::make_shared<WorldEdits>();
    std::filesystem::path savePath_;
    bool savingEnabled_ = true;
    double lastSaveTicks_ = 0.0;
    std::thread saveThread_;  // writes the autosave's files; joined before anything else reads or writes them
    void finishSaving() {
        if (saveThread_.joinable()) saveThread_.join();
    }
    std::mt19937 rng_{std::random_device{}()};
    ItemEntities itemEntities_;
    std::vector<ItemPickup> pickups_;
    XpOrbs xpOrbs_;
    Displays displays_;
    // A 1x1 white picture, made the first time a text display needs a background: the sprite pass draws quads with a picture, and a plain
    // colour is a quad of this.
    Texture2D displayQuadTexture_;
    // The entities mods summoned into this world (world/mod_entity.hpp), and what it takes to draw them: the pictures their models name, the ones that
    // were not there (looked for once), and each model cut into faces once (game_session_mod_entities.cpp).
    ModEntities modEntities_;
    std::map<std::string, std::unique_ptr<Texture2D>> modEntityTextures_;
    std::set<std::string> modEntityTexturesMissing_;
    std::map<std::string, std::vector<ModEntityPartDraw>> modEntityModels_;
    std::array<DimensionState, 3> dims_;
    int dimension_ = 0;
    Arrival arrival_;
    int portalTicks_ = 0;
    float portalOverlay_ = 0.0f, portalOverlayO_ = 0.0f;
    bool portalLocked_ = false;  // arrived through a portal: it does not work again until the player has stepped out
    bool portalEdit_ = false;    // the portal code is changing blocks itself (their changes are not looked at again)
    bool dragonDead_ = false;
    bool dragonStarted_ = false;
    int exitPortalY_ = -1;                          // the y of the exit portal's podium (the block the bedrock dish sits on)
    bool exitPortalBuilt_ = false;                  // the podium of this visit is in the world (made once, then the edits hold it)
    bool dragonEggPlaced_ = false;                  // the egg of the first kill was put on the podium
    std::vector<int> dragonGatewayOrder_;           // the gateway ring indices not used yet (EnderDragonFight.gateways, shuffled)
    std::vector<std::array<int, 3>> endGatewayPositions_;  // the gateways placed in this visit (for their particles)
    int gatewayCooldown_ = 0;                       // the ticks a gateway is dark after carrying the player (TheEndGatewayBlockEntity.teleportCooldown)
    std::unique_ptr<Mobs> mobSim_;  // the mobs that live in this world (singleplayer)
    int sinceAttack_ = 100;         // ticks since the player last swung at a mob (the attack cooldown)
    StepClock stepClock_;
    bool wasInWater_ = false;
    int invulnerableTime_ = 0;   // ticks left of the protection after a hit (20 at a hit, only a stronger hit counts above 10)
    double scrollAccumulator_ = 0.0;  // ScrollWheelHandler: the wheel turned so far, in whole notches
    bool attackRawO_ = false, useRawO_ = false, attackLatched_ = false, useLatched_ = false;  // "Attack/Destroy" and "Use Item" as toggles
    float fovModifier_ = 1.0f, fovModifierO_ = 1.0f;  // Camera.fovModifier: the field of view widens when sprinting or flying, eased every tick
    int hurtTime_ = 0;           // ticks of the camera's tilt after a hit
    float lastHurt_ = 0.0f;      // the damage of the last hit
    float hurtDirection_ = 0.0f; // which way the view tilts, degrees (0 or 180)
    int airSupply_ = 300;      // 15 seconds of breath (the bubbles above the food bar), refilled four times as fast as it runs out
    int regenTimer_ = 0;       // The slow and the fast healing and the starving count in it
    float exhaustion_ = 0.0f;  // At more than 4 the saturation (then the food) goes down by one
    bool dead_ = false;
    bool deathRequested_ = false;
    bool winRequested_ = false;  // (the end credits: set by the exit portal, once)
    // The hearts blink after a hit (Hud.extractPlayerHealth's own bookkeeping).
    long long healthBlinkTime_ = 0;
    int lastHealthShown_ = 20;
    int displayHealth_ = 20;
    double lastHealthMillis_ = 0.0;
    // F5 and the body seen from outside.
    int perspective_ = 0;
    std::unique_ptr<PlayerBodyRenderer> body_;
    std::map<int, std::unique_ptr<Texture2D>> frameIcons_;  // the pictures of what is in item frames, by item
    std::map<int, Item> thrownItems_;  // the entity types that are drawn as an item (an ender pearl, a snowball ...), by their number in the server's registry
    std::unique_ptr<MobRenderer> mobs_;  // the mobs of a server (and, with FALCON_TEST_MOBS, a row of them for a look)
    float walkPosition_ = 0.0f, walkSpeed_ = 0.0f, walkSpeedOld_ = 0.0f;  // WalkAnimationState
    // ElytraAnimationState: where the wings of the player's own elytra are held (X, Y, Z angles) and where they were a tick ago.
    float elytraX_ = 0.2617994f, elytraY_ = 0.0f, elytraZ_ = -0.2617994f, elytraXO_ = 0.2617994f, elytraYO_ = 0.0f, elytraZO_ = -0.2617994f;
    void wearTestItem();                       // FALCON_TEST_WEAR=item: puts it on once the world is ready (a test aid, for looking at armor and elytra)
    // ---- eating and drinking (game_session_use.cpp): LivingEntity.startUsingItem / updatingUsingItem / completeUsingItem and Consumable ----
    bool usingItem_ = false;
    bool usingSpyglass_ = false;
    // The zoom key (Options > Falcon Extras): held, the view narrows to zoomFactor_ and the wheel moves zoomFactor_ between
    // 0.1 (10x, as narrow as a spyglass) and 0.5 (2x). It is read every frame, not every tick, so a pinned camera sees it too.
    bool zoomKeyHeld_ = false;
    float zoomFactor_ = 0.25f;  // 4x until the wheel changes it
    float lastAspect_ = 16.0f / 9.0f;  // the window's width over its height, as of the last frame drawn (the zoom's cone is as wide as the view)
    [[nodiscard]] bool usingSpyglass() const { return usingSpyglass_; }
    void startUsingSpyglass();
    void stopUsingSpyglass();
    int useTicksLeft_ = 0;       // ticks of the use that are left
    int useDuration_ = 0;        // the whole use
    // What the item in a hand is doing, as an item model's own properties read it (the game's minecraft:using_item,
    // use_duration, crossbow/pull and charge_type): whether that hand's stack is the one being used, how far its use (a bow's
    // draw, a crossbow's wind-up) has run, and what it is worn down to. The arm pose of the body seen from outside, the model
    // of the item drawn in that hand, and the hotbar's icons are all decided by the same numbers.
    [[nodiscard]] ItemModelProperties heldItemProperties(bool offhand) const;
    // The same for the whole GUI: the stack being used and how far its use has run (ItemIcons::setUseState). The game's GUI
    // resolves every item it draws against the local player, and Falcon has one player.
    [[nodiscard]] ItemUseState itemUseState() const;
    int shieldDisabled_ = 0;     // ticks until a shield an axe took out (Player.disableShield) can be raised again: five seconds
    int usedSlot_ = -1;          // the hotbar slot of the item that is used (Inventory::kOffhand for the off hand)
    bool usedOffhand_ = false;   // the item being eaten or drunk is in the off hand
    bool useHeld_ = false;       // the use key is down (set every frame)
    [[nodiscard]] bool canConsume(const ItemStack& stack) const;  // Food only when hungry (or always eatable, or in creative); anything else always
    void startUsingItem(bool offhand = false);
    // LivingEntity.releaseUsingItem (and Item.releaseUsing): the use was let go or cut short — the bow shoots, the trident is thrown,
    // the riptide launches — and then the use state ends. A meal does its eating in completeUsingItem and does nothing here.
    void releaseUsingItem();
    void stopUsingItem();
    void tickUsingItem();
    void completeUsingItem();
    // A chorus fruit's jump: somewhere up to eight blocks away where the player's two blocks of body fit. True if it found one.
    bool teleportLikeChorusFruit();
    void emitUseEffects(const ItemType& type);                    // The sound of a bite or a sip
    CloakState cloak_;                          // where the cape of the player's own body hangs from (ClientAvatarState)
    std::string localCapeHash_;                 // the cape of the signed-in account, once its picture has come
    std::unique_ptr<Texture2D> testCape_;       // FALCON_TEST_CAPE=<png>: a cape for every body that has none (a test aid)
    [[nodiscard]] const Texture2D* capeFor(const std::string& hash);  // the picture of a cape (by its hash) or the test cape; null for none
    void tickGlide();                          // what the glide of the player asks of the game (wear on the elytra, a crash, a server told)
    [[nodiscard]] bool gliderUsable();   // Elytra are worn and can take one more point of wear
    float swimAmount_ = 0.0f, swimAmountOld_ = 0.0f;                        // How far into the swimming pose (0 to 1)
    float bodyYaw_ = 0.0f, bodyYawOld_ = 0.0f;
    double hudTickAccumulator_ = 0.0;
    int framebufferWidth_ = 0, framebufferHeight_ = 0;
    // The right-hand side of the debug screen: the card's lines never change (read once), the memory of the PC is read once a second.
    // The "Display:" line is not cached: the window can be resized or go fullscreen at any time (only the vendor in it is kept).
    std::vector<std::string> gpuLines_;
    std::string gpuVendor_;
    SystemMemory systemMemory_;
    double systemMemoryAge_ = 1.0e9;
    bool advancedTooltips_ = false;
    int modGuiWidth_ = 427, modGuiHeight_ = 240, modFramebufferWidth_ = 854, modFramebufferHeight_ = 480;  // the window, as the mods are told of it
    // The mod entities the displays ticked in this game tick, and the mods that own the title and the action bar line: one line each, as in the game.
    std::vector<int> pendingModEntityTicks_;
    std::string modTitleOwner_, modActionBarOwner_;
    bool showHitboxes_ = false;      // F3 + B
    bool showChunkBorders_ = false;  // F3 + G
    int droppedCount_ = 0;
    std::optional<BlockHit> target_;
    bool ready_ = false;
    bool spawnFixupPending_ = false;  // the spawn position has not been checked against the decorated world yet (a new world)
    int spawnFixupTries_ = 0;
    bool loadingScreenShown_ = false;  // a loading screen the game asked for itself (a portal, a teleport, a server): shown at once, not after the wait has been noticed
    float progress_ = 0.0f;          // 0..1: the chunks around the spawn and the player's section
    float smoothedProgress_ = 0.0f;  // what the bar shows: eases towards progress_ like the game's (0.2 of the gap per tick)
    double loadElapsed_ = 0.0;       // seconds spent on the loading screen
    double minLoadSeconds_ = 0.0;    // test hook: hold the loading screen at least this long
    bool showDebug_ = false;
    bool debugHeld_ = false;            // F3 is down
    bool debugCombo_ = false;           // a chord (F3 + something) was used while it was down: letting go must not toggle the screen
    bool switcherRequested_ = false;
    int permissionLevel_ = 0;           // on a server: what the server said our permission level is (opped players get 4, gamemasters 2)
    int previousGameType_ = -1;
    bool hudHidden_ = false;
    ChatComponent chat_;
    // What is drawn over the HUD: the big text, the action bar line and the boss bars (game/overlays.hpp). They tick while a menu is open too, as the
    // game's Gui does, so a title a mod puts up does not freeze behind the pause menu.
    Overlays overlays_;
    double overlayTickAccumulator_ = 0.0;
    const Font* chatFont_ = nullptr;  // grabbed from the HUD's graphics, so a message can be wrapped when sent
    bool sneakLatched_ = false;   // "toggle" mode for Sneak and Sprint
    bool sprintLatched_ = false;
    double tickAccumulator_ = 0.0;  // seconds not yet turned into game ticks
    FluidSimulator lavaFluids_{FluidKind::Lava};  // the lava that flows (slower, and not as far, as water)
    std::vector<std::array<int, 3>> fluidTouched_;  // the cells the two simulators changed this tick, for what water and lava do to each other
    FluidSimulator fluids_;         // the water that flows: wakes when a block next to it changes, runs once a game tick
    int waterVisionTicks_ = 0;      // ticks the eyes have been under water (0..600): the underwater fog clears as it grows
    WaterFogTable waterFogs_;       // each biome's water fog colour and reach
    double partialTick_ = 0.0;      // how far the frame is into the next tick (0..1), for the interpolated camera
    std::array<double, 3> spawn_{};
    // A bed: the player lies still, the screen fades black, the clock skips to morning and then the
    // player stands up (ServerPlayer.startSleepInBed, without the multiplayer wake rules).
    bool sleeping_ = false;
    int sleepTicks_ = 0;
    bool sleepSpawnSet_ = false;
    std::array<double, 3> sleepBed_{};
    void beginSleep(int x, int y, int z);
    double breakCooldown_ = 0.0;
    // Digging in survival (the game's MultiPlayerGameMode): the block being dug, how much of it is gone, the game ticks spent on it, the pause after one broke.
    std::optional<std::array<int, 3>> digPos_;
    int digFace_ = 0;  // the face of the block that is being dug (the server wants it)
    float digProgress_ = 0.0f;
    int digTicks_ = 0;
    int digDelay_ = 0;
    bool digHeld_ = false;  // the attack button was down last frame
    // A mouse button that was down when a screen opened (the click on "Resume to Game", say) is not an
    // attack or a use when the game resumes: it is ignored until it is let go.
    bool attackHoldOff_ = false, useHoldOff_ = false;
    bool interactionWasActive_ = true;  // false while a screen was open, so the first frame back can swallow its click
    Item digItem_ = Item::Air;
    double digClock_ = 0.0;
    std::shared_ptr<const BlockBehaviours> behaviours_;  // which blocks fall, burn or explode (null: the game files are missing)
    std::unique_ptr<BlockPhysics> physics_;              // falling blocks, fire, TNT
    std::unique_ptr<ModWorld> modWorld_;                 // what a mod may change and ask of the world (made when it is first asked for)
    std::unique_ptr<Redstone> redstone_;                 // power, dust, repeaters, lamps, doors ...
    std::shared_ptr<const CommandTree> commands_;
    mutable std::map<std::string, std::vector<std::string>> registryNames_;  // the ids of a registry, for the argument checks and the suggestions
    std::map<std::string, std::string> gameRules_;                           // game rules set by /gamerule (the others have their defaults)
    std::map<std::string, std::int64_t> stats_;                              // the statistics (see addStat), saved with the world
    std::set<std::string> advancements_;                                     // the advancements that are done ("story/mine_stone") and the criteria that are met ("story/mine_stone#cobblestone"), saved
    std::shared_ptr<const AdvancementTree> advancementTree_;                 // what the game's advancements are (read once)
    std::unique_ptr<DeferredLoads> deferred_;                                 // the reads still running on their threads while the world opens
    std::array<double, 3> statPosition_{0.0, 0.0, 0.0};                      // where the player was a tick ago: the distances are the steps from it
    bool statPositionKnown_ = false;
    int difficulty_ = 2;
    long long dayTime_ = 0;   // a new world starts at sunrise, as the game's do
    long long gameTime_ = 0;
    bool timeFrozen_ = false;  // --time
    // The weather (world/weather.hpp): the cycle the world keeps, the rain and thunder it is easing towards, and the flash of the last bolt. Saved with the world.
    weather::Weather weather_;
    int weatherSoundTicks_ = 0;   // ticks to the next rain sound (the game loops one; this plays it again every couple of seconds)
    int lightningTestTicks_ = 0;  // FALCON_TEST_LIGHTNING: counts to the next bolt a test run strikes near the player
    // ---- what the commands keep (game_commands.cpp) ----
    std::set<std::string> tags_;                 // /tag: the tags on the player (the game's scoreboard tags; not saved yet)
    std::set<std::string> recipesUnlocked_;      // /recipe give|take: the recipes the book was told about (see the comment on /recipe)
    int spectateId_ = -1;                        // /spectate: the mob the camera follows, -1 for nobody
    bool tickFrozen_ = false;                    // /tick freeze: the world's ticks stand still (the world is drawn, nothing moves)
    int tickSteps_ = 0;                          // /tick step: how many ticks to run while it is frozen
    double tickRate_ = 20.0;                     // /tick rate: how many game ticks a second the world runs (20 without the command)
    bool timePaused_ = false;  // /time pause
    double timeRate_ = 1.0;    // /time rate: how fast the day goes (1: normal)
    double timeFraction_ = 0.0;  // the part of a tick a rate other than 1 has gathered
    std::shared_ptr<const daycycle::Timeline> timeline_;  // the game's own day (null: the closed-form approximation)
    int burnTicks_ = 0;  // how long the player is still on fire
    std::unique_ptr<BlockTags> blockTags_;
    std::unique_ptr<net::MultiplayerClient> remote_;  // the server this session plays on (null: a world of this computer)
    net::RemoteHandler remoteHandler_;
    std::string remoteLost_;
    // The last answer a server gave the chat's tab completion (command_suggestion), kept until the chat screen takes it: the number it answers with, the
    // range of the command text and the suggestions themselves.
    struct CommandSuggestionAnswer {
        bool ready = false;
        int id = -1;
        int start = 0;
        int length = 0;
        std::vector<std::string> list;
    } commandSuggestions_;
    int commandSuggestionId_ = 0;  // the number of the last question (the server's answer carries it back)
    int lastInputFlags_ = 0;
    std::unique_ptr<net::SkinFetcher> localSkins_;                                   // the signed-in account's own skin, looked up at Mojang
    std::map<std::string, std::unique_ptr<Texture2D>> skinTextures_;                  // downloaded skins by their hash
    std::map<std::string, bool> skinSlim_;
    std::map<std::string, Image> skinImages_;  // the same skins as pictures: the inventory's player is drawn on the CPU and needs the pixels
    std::string localSkinHash_;                                                        // the skin of this player (empty: the plain Steve)
    std::unique_ptr<RemoteMenu> remoteMenu_;  // the container a server opened (kept after it is closed, so that nothing points at a menu that is gone)
    std::string remoteMenuTitle_;
    BlockStorages storages_;                                // what the chests, furnaces ... of this world hold
    SimpleContainer enderChest_{27};                        // the player's own ender chest (the same behind every ender chest block)
    std::unique_ptr<CompoundContainer> openCompound_;       // the two halves of the double chest that is open
    std::optional<std::array<int, 3>> openStoragePos_;      // the block whose window is open (a furnace's numbers follow it)
    // The enchanting table that is open (its bookshelves are counted where it stands) and the world's enchanting: the enchantments
    // of the data files, and the player's seed, which the save keeps and every offer that is used changes.
    std::optional<std::array<int, 3>> enchantingTablePos_;
    std::shared_ptr<const EnchantmentRegistry> enchantments_;
    bool enchantmentsTried_ = false;
    int enchantmentSeed_ = 0;
    // The anvil that is open (it may chip as it is used), what repairs what, and the name box: the text typed into it, whether it was
    // typed into at all (until then the first item's own name is what it says), and which item it last showed.
    std::optional<std::array<int, 3>> anvilPos_;
    std::shared_ptr<const RepairMaterials> repairMaterials_;
    bool repairMaterialsTried_ = false;
    std::string anvilName_;
    bool anvilNameTouched_ = false;
    int anvilItemShown_ = -2;
    // The work stations (game_session_stations.cpp): the game's recipes and patterns for them, the block the open window belongs to, and what has
    // been chosen in it.
    std::shared_ptr<const StationData> stationData_;
    std::optional<std::array<int, 3>> stationPos_;  // the block of the open station (a beacon's pyramid and powers are the block's own)
    std::string stonecuttingRecipe_;                // the stonecutter's chosen recipe (its id: its list is worked out again whenever the input changes)
    std::string loomPattern_;                       // the loom's chosen pattern ("minecraft:bricks")
    int beaconPendingPrimary_ = -1, beaconPendingSecondary_ = -1;  // the open beacon's choice before Confirm (indices into beaconPowers(), -1 none)
    int beaconTickTimer_ = 0;                       // ticks to the next time every beacon hands its powers out (80, as the game's)
    Texture2D beaconBeamTexture_;                   // textures/entity/beacon/beacon_beam.png, tiled to 16 blocks' length
    bool beaconBeamTried_ = false;
    Texture2D crystalBeamTexture_;                  // textures/entity/end_crystal/end_crystal_beam.png: the healing beam of the end crystals
    bool crystalBeamTried_ = false;
    Texture2D lecternBookTexture_;                  // textures/entity/enchantment/enchanting_table_book.png: the book lying on a lectern
    bool lecternBookTried_ = false;
    std::vector<std::string> menuTypeNames_;  // the names of the menu types by their number in the server's registry
    bool remoteMenuOpen_ = false, containerOpenRequested_ = false, containerCloseRequested_ = false;
    bool selfOnFire_ = false;                  // the server says the player burns
    int lastHeldSent_ = -1;                    // the hotbar slot the server knows is in the hand
    bool usingRemote_ = false;                 // an item is being used (eaten, drawn) on a server: the release must be told
    std::array<ItemStack, 41> remoteSlots_{};  // what the server thinks the inventory holds (to tell it only what differs)
    bool lastSprintSent_ = false;
    bool lastFlyingSent_ = false;  // what the server was last told about the player's flight (ServerboundPlayerAbilitiesPacket)
    bool loadedSent_ = false;
    bool remoteTeleported_ = false;  // the server has put the player somewhere
    std::optional<BoatBody> boat_;   // the boat the player steers, worked out here
    int boatEntity_ = -1;            // its entity number
    int ridingEntity_ = -1;          // what the player sat in last tick (to see the moment of boarding)
    std::vector<LocalBoat> localBoats_;  // the boats put down in a world of this computer
    int nextBoatId_ = 1;
    int ridingBoatId_ = -1;          // the local boat the player sits in, or -1
    std::vector<LocalMinecart> localMinecarts_;  // the carts put down in a world of this computer
    int nextMinecartId_ = 1;
    int ridingMinecartId_ = -1;      // the local cart the player sits in, or -1
    std::vector<LocalHanging> localHangings_;  // the paintings and item frames hung in a world of this computer
    std::vector<PaintingVariant> paintingVariants_;  // the game's pictures, read the first time one is placed
    bool paintingVariantsTried_ = false;
    int nextHangingId_ = 1;
    // The look for this frame: the player's yaw eased from the tick before to this one (Entity.getViewYRot), so that a boat turning its
    // rider does not snap the view round a degree or ten at each tick. The mouse advances the old yaw with the new one (Player.turn), so it
    // still moves the view at once between ticks.
    [[nodiscard]] float viewYaw() const;
    std::unique_ptr<MiningRules> mining_;
    std::unique_ptr<BlockLoot> loot_;
    std::shared_ptr<const TradeData> tradeData_;  // the game's villager offers (world/trading.hpp); null when its files are missing
    std::unique_ptr<AnimalFoods> animalFoods_;    // what each animal eats, from the game's item tags (world/breeding.hpp); null when there are none
    int tradeMobId_ = 0;                          // the villager the open window belongs to
    int tradeSelection_ = -1;                     // the offer chosen in that window (MerchantMenu.selectionHint)
    SimpleContainer tradeSlots_{3};               // MerchantMenu's tradeContainer: the two costs and the result the window shows
    std::mt19937 tradeRandom_{std::random_device{}()};  // the offers a villager draws when it levels up
    double placeCooldown_ = 0.0;
    double fps_ = 0.0;
    double renderLogAge_ = 0.0;  // seconds since the log last said how the world draws (every ten while a world is open)
    double frameMillis_ = 0.0;
    double cpuMillis_ = 0.0;
    double fpsAccumulated_ = 0.0;
    int fpsFrames_ = 0;
    FrameStats frameStats_;
    bool pinnedPose_ = false;  // teleported: the camera stays where it was put
    bool trimPending_ = false;  // a burst of loading happened: give the memory it used back once things are quiet
    double quietSeconds_ = 0.0;
    Benchmark benchmark_;
    struct LodBench {
        bool running = false, done = false;
        int radius = 0;
        std::vector<std::string> lines;
    };
    LodBench lodBench_;
};

}  // namespace falcon
