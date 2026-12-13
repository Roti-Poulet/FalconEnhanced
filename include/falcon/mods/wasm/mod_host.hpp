#pragma once

#include "falcon/mods/wasm/api.hpp"
#include "falcon/mods/wasm/manifest.hpp"

#include <array>
#include <cstdint>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// Falcon's own mods: WebAssembly modules from <game dir>/mods/*.wasm (and Falcon's own folder, %LOCALAPPDATA%\Falcon\mods), sandboxed - no filesystem, no network, no
// process, no system call of any kind, no WASI; the only imports a module may have are the host functions this client provides (docs/mods/). They can be enabled,
// disabled, unloaded and loaded again at any time, and what they add is namespaced "<modid>:<name>" and recorded per mod, so unloading takes it all away again.
namespace falcon::wasm {

class Mod;

enum class ModState {
    Disabled,  // the player turned it off (or it has not been loaded yet)
    Loaded,    // running
    Trapped,   // it broke: a trap, or it overran its budget. It is unloaded and not called again until it is reloaded.
    Refused,   // it was never run: no manifest, an import the sandbox refuses, a newer api_version, a file that is not a module ...
};

// One .wasm file as the Mods screen shows it. Everything about it is known before it runs (the manifest and the section table are read from the bytes).
struct ModEntry {
    Manifest manifest;
    std::filesystem::path file;
    std::vector<std::string> imports;  // the host functions it imports, by name
    std::vector<std::string> exports;
    ModState state = ModState::Disabled;
    std::string reason;  // why it was refused or trapped (empty when it is fine)
    bool enabled = false;
    std::uint32_t memoryPages = 0;  // linear memory it declares
    std::size_t blocks = 0, items = 0, keys = 0;  // what it registered
    std::size_t displays = 0;                     // the displays and mod entities it has in the world now
    std::size_t entities = 0;                     // its real mod entities (the `entities` permission)
    std::size_t recipes = 0, emitters = 0;        // what it added to the recipe table, and the emitters it is running
    double initMillis = 0.0;
    double tickMillis = 0.0;  // a running average of the last second, so a slow mod can be seen
};

// A display a mod asked for, in numbers and strings: the fields of world/display.hpp's Display that a mod may set. Nothing of Falcon's own crosses the
// bridge - the client turns this into a Display itself (GameSession::wasmBridge) and a mod only ever sees the id it was given back.
struct ModDisplay {
    std::int32_t kind = kDisplayBlock;  // DisplayKindNumber
    std::int32_t model = kModelNone;    // DisplayModelKindNumber (what a mod entity shows)
    std::string name;                   // a block id (block display, block model), an item id (item display, item model) or the text (text display)
    double x = 0.0, y = 0.0, z = 0.0;
    // Display.Transformation: translate * leftRotation * scale * rightRotation. A rotation is a quaternion (x, y, z, w); the right one is rarely
    // anything but none, which is why the ABI has a call of its own for it.
    std::array<float, 3> translation{0.0f, 0.0f, 0.0f};
    std::array<float, 4> rotation{0.0f, 0.0f, 0.0f, 1.0f};
    std::array<float, 3> scale{1.0f, 1.0f, 1.0f};
    std::array<float, 4> rightRotation{0.0f, 0.0f, 0.0f, 1.0f};
    std::int32_t interpolationTicks = 0;  // ticks the change is eased over (0: at once)
    std::int32_t billboard = kBillboardFixed;
    std::uint32_t background = 0x40000000u;  // text display: ARGB
    std::int32_t opacity = 255;
    std::int32_t lineWidth = 200;
    bool shadow = false;
    bool seeThrough = false;
    std::int32_t brightness = -1;  // -1 the light where it stands, else (block << 4) | sky
    float modelScale = 1.0f;       // a mod entity's own scale and yaw
    float modelYaw = 0.0f;
    std::int32_t tag = 0;          // the mod's own number: it comes back in kEventModEntityTick
};

// A burst of particles a mod asked for (ParticleSystem::spawn), in the game's own terms: a named particle, a place, a velocity, a count, a spread, a
// lifetime, a size, a tint and whether it is lit by the world. The client does the rest.
struct ModParticleBurst {
    std::string name;  // a name from the game's assets: "flame", "smoke", "end_rod", ...
    double x = 0.0, y = 0.0, z = 0.0;
    double vx = 0.0, vy = 0.0, vz = 0.0;  // blocks a tick
    int count = 1;
    float spread = 0.0f;    // +/- blocks round (x, y, z)
    float speed = 0.0f;     // +/- blocks a tick on top of the velocity
    float lifetime = 1.0f;  // seconds
    float size = 0.2f;      // blocks across
    std::array<float, 3> colour{1.0f, 1.0f, 1.0f};
    bool fullBright = false;
};

// One box of a mod's own model, as the record entity_model_part takes it (ModModelPart, world/mod_entity.hpp): the game's own model space, 1/16 of a block
// to the unit, y downwards, the feet at y = 24. Kept here rather than shared with that header because a mod's side of the boundary is numbers in a struct.
struct ModEntityPart {
    std::string name;
    std::array<float, 3> pivot{0.0f, 0.0f, 0.0f};
    std::array<float, 3> rotation{0.0f, 0.0f, 0.0f};  // radians about x, then y, then z
    std::array<float, 3> origin{-2.0f, 0.0f, -2.0f};
    std::array<float, 3> size{4.0f, 24.0f, 4.0f};
    std::array<float, 3> tint{1.0f, 1.0f, 1.0f};
    std::array<float, 2> uv{0.0f, 0.0f};
    std::array<float, 2> textureSize{64.0f, 64.0f};
};

// A real mod entity (ModEntity, world/mod_entity.hpp) as a mod asks for one: what it is called, what it shows, where it stands and how it behaves. The
// client builds the entity from this and owns it from then on (set the numbers with the entity calls, not here).
struct ModEntitySpec {
    std::string type;  // the mod's own name for what it is ("blob"): it comes back in kTextEntity, and it is what the save keeps
    int tag = 0;       // the mod's own number, in every event of it
    double x = 0.0, y = 0.0, z = 0.0;
    float yaw = 0.0f, pitch = 0.0f;
    float width = 0.6f, height = 1.8f, scale = 1.0f;
    float health = 20.0f, maxHealth = 20.0f;
    int lifetime = -1;
    float gravity = 0.08f, drag = 0.91f;
    bool glowing = false, noGravity = false, noCollision = false, persistent = false;
    int modelKind = kEntityModelNone;  // EntityModelKindNumber
    std::string name;                  // the item or block id of an item or block model
    std::string texture;               // the picture of a model of the mod's own boxes
    std::vector<ModEntityPart> parts;
};

// The place an emitter is, what it makes and how (EmitterSpec, render/particle_emitters.hpp), in the numbers and strings the ABI carries.
struct ModEmitterSpec {
    std::string name = "flame";
    int layer = -1;
    int shape = kEmitterPoint, motion = kMotionOutward, anchor = kAnchorWorld;
    double x = 0.0, y = 0.0, z = 0.0;
    std::array<double, 3> axis{0.0, 1.0, 0.0};
    double radius = 0.5, length = 1.0;
    std::array<double, 3> halfExtents{0.5, 0.5, 0.5};
    std::array<double, 3> velocity{0.0, 0.0, 0.0};
    float rate = 10.0f;
    float speedMin = 0.05f, speedMax = 0.1f;
    float spread = 0.0f;
    float lifetimeMin = 0.5f, lifetimeMax = 1.0f;
    float sizeMin = 0.1f, sizeMax = 0.1f;
    std::array<float, 3> colour{1.0f, 1.0f, 1.0f}, colourEnd{1.0f, 1.0f, 1.0f};
    float alpha = 1.0f;
    bool fullBright = false, collide = false;
    float gravity = 0.04f, drag = 0.98f, groundDrag = 0.7f, bounce = 0.0f, pull = 0.0f;
    int sizeCurve = kCurveConstant, alphaCurve = kCurveConstant;
    int blend = kBlendAlpha, facing = kFacingBillboard;
    double duration = 10.0;
};

// What a ray through the world met (ModRayHit, world/mod_world.hpp), in numbers: the cell, the face it was hit on, how far along the line, and the cell a
// block put against that face would go in.
struct ModWorldHit {
    int x = 0, y = 0, z = 0;
    int face = 0;
    double distance = 0.0;
    std::array<int, 3> place{};
    std::string block;
};

// What a mod may reach of the game. The client fills this in while a world is open and clears it when the world closes; an entry that is not set answers
// kErrUnavailable. A mod only ever passes numbers and strings across: it never sees a Falcon object, and every call of these lands on the game thread.
struct ModBridge {
    std::function<bool(int x, int y, int z, std::string& block)> blockAt;
    std::function<bool(int x, int y, int z, const std::string& block)> setBlock;
    std::function<bool(const std::string& item, int count, double x, double y, double z)> spawnItem;
    std::function<void(const std::string& text)> chat;
    std::function<void(const std::string& event, float volume, float pitch)> playSound;
    // The screen this frame is drawn in, in GUI units (hud_size): a mod places things against it, and the hotbar it sits beside is centred.
    std::function<void(int&, int&)> hudSize;
    std::function<bool(int key)> keyDown;  // (only for a mod that asked for its key's own state; the keys it bound go through keyEvent)
    std::function<float(int which)> playerNumber;  // PlayerNumber (api.hpp)
    std::function<std::string(int which)> worldText;  // WorldText (api.hpp)
    std::function<std::int64_t()> worldTime;       // the day's tick count
    std::function<bool()> worldOpen;

    // ---- the world, version 2 (the `world` permission: these need it as much as the lines above) ----
    // The block and its properties, as the world describes it: "minecraft:oak_stairs[facing=east,half=top]" (ModWorld::describeBlock).
    std::function<bool(int x, int y, int z, std::string& block)> blockState;
    // ModWorld::fill: how many blocks it changed, or a negative Status (kErrFull for a box over the cap, kErrInvalid for a block the game does not have).
    std::function<int(int x0, int y0, int z0, int x1, int y1, int z1, const std::string& state, int mode, const std::string& filter)> fill;
    std::function<bool(int x, int y, int z)> breakBlock;
    std::function<int(double x, double y, double z, float power, bool fire)> explode;  // the blocks it destroyed, -1 when there is no physics
    std::function<int(const std::string& type, double x, double y, double z)> spawnMob;  // the mob's id, 0 for one this world has not
    std::function<bool(int x, int y, int z, int& sky, int& block)> light;
    std::function<bool(int x, int y, int z, std::string& name)> biome;
    std::function<int(int x, int z)> topAt;  // the highest block of a column that is not air
    std::function<bool(const std::array<double, 3>& origin, const std::array<double, 3>& direction, double reach, ModWorldHit& hit)> raycast;
    std::function<bool(int which)> dimensionLoaded;

    // ---- the player, version 2 (the `player` permission) ----
    // The numbers PlayerNumber from kPlayerMaxHealth on may be written with this one: health, food, saturation, the game type and the selected slot.
    std::function<bool(int which, float value)> setPlayerNumber;
    std::function<bool(int points)> addExperience;
    std::function<bool(double x, double y, double z, bool turn, float yaw, float pitch)> teleport;
    std::function<bool(double vx, double vy, double vz)> setVelocity;
    // What a slot of the inventory holds (0-8 the hotbar, 9-35 the rest, 36-39 the armour, 40 the off hand): 0 for an empty one, -1 for a slot that is not
    // there, 1 with `item` and `count` filled in.
    std::function<int(int slot, std::string& item, int& count)> playerSlot;
    // How worn what a slot holds is: -1 for a slot that is not there, 0 for an empty one (`damage` and `maxDamage` are then both 0 - an empty slot is not a
    // worn one, so a mod loops over the armour without special-casing it), 1 with the wear and the item's own maximum (0 for an item that cannot be damaged).
    std::function<int(int slot, int& damage, int& maxDamage)> playerSlotDamage;
    std::function<int(const std::string& item)> countItem;
    std::function<int(const std::string& item, int count)> giveItem;  // how much of it went in
    std::function<int(const std::string& item, int count)> takeItem;  // how much of it was taken
    std::function<bool(int slot, const std::string& item, int count)> setSlot;  // (an empty item empties the slot)

    // ---- the data a mod keeps in the world that is open (the `storage` permission), keyed by the mod's own id ----
    std::function<bool(const std::string& mod, const std::string& key, std::string& value)> dataGet;
    std::function<int(const std::string& mod, const std::string& key, const std::string& value)> dataSet;  // kOk, kErrInvalid or kErrFull
    std::function<bool(const std::string& mod, const std::string& key)> dataRemove;
    std::function<std::vector<std::string>(const std::string& mod)> dataKeys;

    // ---- real mod entities (the `entities` permission) ----
    // A new entity's id (always positive), or a Status (kErrInvalid for an item or block model the game does not have).
    std::function<std::int32_t(const std::string& mod, const ModEntitySpec& spec)> spawnEntity;
    // Everything but its place and its own numbers: what it shows, how big it is, what it is called. False for an id that is gone.
    std::function<bool(int id, const ModEntitySpec& spec)> updateEntity;
    std::function<bool(int id, double x, double y, double z)> moveEntity;
    std::function<bool(int id)> removeEntity;
    std::function<float(int id, int which)> entityNumber;  // EntityNumber (api.hpp)
    std::function<bool(int id, int which, float value)> setEntityNumber;
    std::function<bool(int id, int flag, bool on)> setEntityFlag;  // EntityFlag (api.hpp)
    std::function<bool(int id, float amount, int source)> hurtEntity;  // ModEntities::hurt: the entity's own mod hears of it first
    std::function<bool(int id)> validEntity;

    // ---- the emitters (the `particles` permission) ----
    std::function<std::uint32_t(const ModEmitterSpec& spec)> addEmitter;  // its id, never 0
    std::function<bool(std::uint32_t id, const ModEmitterSpec& spec)> updateEmitter;
    std::function<bool(std::uint32_t id, double x, double y, double z)> moveEmitter;
    std::function<bool(std::uint32_t id)> removeEmitter;

    // ---- particles (ParticleSystem::spawn): how many were given a place, 0 when the game's assets have no sprites for that name ----
    std::function<std::size_t(const ModParticleBurst& burst)> spawnParticles;

    // ---- displays (world/display.hpp) ----
    // A new display's id (always positive), or a status when it cannot be made (an unknown block or item id).
    std::function<std::int32_t(const ModDisplay& display)> spawnDisplay;
    // Replaces the display's payload and transformation, eased over the ticks the spec asks for (Display.update by id).
    std::function<std::int32_t(int id, const ModDisplay& display)> updateDisplay;  // kOk, kErrInvalid (a bad payload) or kErrUnavailable (an id that is gone)
    std::function<bool(int id, double x, double y, double z)> moveDisplay;
    std::function<bool(int id)> removeDisplay;
    std::function<float(int id, int which)> displayNumber;  // DisplayNumber (api.hpp), 0 for an id that is gone

    // ---- what is drawn over the HUD (game/overlays.hpp) ----
    // The title and the action bar are one line each, as in the game: `owner` is the mod's own id, so that a mod cannot clear another mod's title.
    std::function<void(const std::string& owner, const std::string& title, const std::string& subtitle, int fadeIn, int stay, int fadeOut)> showTitle;
    std::function<bool(const std::string& owner, int fadeIn, int stay, int fadeOut)> setTitleTimes;  // false: the title on screen is another mod's
    std::function<void(const std::string& owner, bool reset)> clearTitles;
    std::function<void(const std::string& owner, const std::string& text)> showActionBar;
    std::function<void(const std::string& owner)> clearActionBar;
    // A boss bar's id is already namespaced by the mod that asks for it (the host puts "<modid>:" in front), so two mods never touch one bar.
    std::function<void(const std::string& id, const std::string& name, float progress, int colour, int style)> addBossBar;
    std::function<bool(const std::string& id, float progress)> setBossBarProgress;
    std::function<bool(const std::string& id, const std::string& name)> setBossBarName;
    std::function<bool(const std::string& id, int colour, int style)> setBossBarStyle;
    std::function<bool(const std::string& id)> removeBossBar;

    [[nodiscard]] bool hasWorld() const { return worldOpen && worldOpen(); }
};

class ModHost {
public:
    // `folders`: where the .wasm files are, in the order they are taken (the game's own <game dir>/mods, then Falcon's %LOCALAPPDATA%\Falcon\mods; a mod id found in
    // both is taken from the first). `configDir`: where a mod's settings and its on/off flag are kept (<configDir>/<modid>.json).
    ModHost(std::vector<std::filesystem::path> folders, std::filesystem::path configDir);
    ~ModHost();
    ModHost(const ModHost&) = delete;
    ModHost& operator=(const ModHost&) = delete;

    // Reads the folder and loads every enabled mod, in dependency order. Called once at start-up (before the game's key binds are made, so that the mods' keys are in
    // them) and again by the Mods screen's Reload. Safe to call twice: it unloads what it had first.
    void scan();
    void reload();  // scan() again, keeping each mod's on/off state
    [[nodiscard]] bool setEnabled(const std::string& id, bool on);  // load or unload that one mod now
    [[nodiscard]] bool reloadMod(const std::string& id);            // unload and load that one mod again (a new build of it)

    [[nodiscard]] const std::vector<ModEntry>& mods() const;
    [[nodiscard]] const ModEntry* find(const std::string& id) const;
    [[nodiscard]] const SandboxLimits& limits() const;
    [[nodiscard]] bool runtimeAvailable() const;  // false in a build with -DFALCON_WASM_MODS=OFF
    [[nodiscard]] const std::string& scanError() const;  // why the folder could not be read (empty when it could)
    // True while a mod is running: the game must not deliver a new event into a mod that is already inside one (its own host call can come back to the world).
    [[nodiscard]] bool busy() const;

    // ---- the game's side --------------------------------------------------------------------------------------------------
    void setBridge(ModBridge bridge);
    void tick();                    // kEventTick on every loaded mod, then kEventKeyHeld for the keys held down
    void setGuiSize(int width, int height);  // the graphical size this frame is drawn in, in GUI units, before frame() (a mod reads it with hud_size)
    void frame(double partialTick);  // kEventFrame; what they drew is then in hud()
    // A game tick of the displays ran, and these of them were mod entities: each one's own mod hears kEventModEntityTick(a0 = id, a1 = its tag). The
    // host dispatches it, the entity's display carries no callback of the mod's: the mod moves its entity from the event, as it moves everything else.
    void modEntityTicks(const std::vector<int>& ids);
    void worldLoaded();
    void worldSaved();
    void chatReceived(const std::string& text, const std::string& sender);
    void chatSent(const std::string& text);
    void blockBroken(int x, int y, int z, const std::string& block);
    void blockPlaced(int x, int y, int z, const std::string& block);
    void itemUsed(const std::string& item);
    void playerHurt(float amount);
    void dimensionChanged(const std::string& dimension);
    void screenOpened(const std::string& screen);
    void keyEvent(const std::string& name, bool pressed);  // a key one of the mods bound was pressed or let go
    void keyHeld(const std::string& name);                 // ... and is being held down (once a tick)
    [[nodiscard]] bool runCommand(const std::string& line);  // true when a mod answered a client command
    // ---- the events of the second half of the API, delivered to the one mod they belong to ----
    // `owner` is the id of the mod that summoned the entity (ModEntity::modId): only that mod hears of it, so two mods' entity ids never collide.
    void entityTick(const std::string& owner, int id, int tag);
    // The damage that gets through: the mod's handler may change it from kEventEntityHurt / kEventEntityAttacked (falcon's entity_incoming_damage), and
    // what it answered is returned so that the client lands that instead of the blow it started with.
    [[nodiscard]] float entityHurt(const std::string& owner, int id, int tag, float amount, int source);
    [[nodiscard]] float entityAttacked(const std::string& owner, int id, int tag, float amount);
    void entityDeath(const std::string& owner, int id, int tag, int killer);
    void exploded(double x, double y, double z, float power, int blocks);

    // What the mods added to the game's tables (game/mod_content_apply.cpp applies it where the VM mods' content goes).
    [[nodiscard]] std::vector<ModBlockDef> blocks() const;
    [[nodiscard]] std::vector<ModItemDef> items() const;
    [[nodiscard]] std::vector<ModKeyDef> keys() const;
    // The recipes of every loaded mod, in the order they were registered (RecipeManager::extended).
    [[nodiscard]] ModRecipes recipes() const;
    // What the mods drew this frame, in the order they ran (cleared at the start of every frame()).
    [[nodiscard]] const std::vector<HudCommand>& hud() const;
    // The folders the mods came from: a mod may bring its own resource pack in <folder>/<modid>/ (pack.mcmeta + assets/), which the client lists as a pack folder.
    [[nodiscard]] const std::vector<std::filesystem::path>& folders() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace falcon::wasm
