#pragma once

#include "falcon/net/connection.hpp"
#include "falcon/net/last_seen.hpp"
#include "falcon/net/protocol_data.hpp"
#include "falcon/net/resource_pack.hpp"
#include "falcon/net/server_commands.hpp"
#include "falcon/net/server_pack_downloader.hpp"
#include "falcon/net/session_auth.hpp"
#include "falcon/net/skin_fetcher.hpp"
#include "falcon/text/styled_text.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/cloak.hpp"
#include "falcon/world/item_stack.hpp"

#include <unordered_map>
#include <array>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace falcon::net {

using Uuid = std::array<std::uint8_t, 16>;

// The default skin of a player (PlayerSkin.get(UUID): the hash of the UUID, modulo the 18 skins; 0-8 slim, 9-17 wide) as BodyPose::skin counts them.
[[nodiscard]] int defaultSkinOf(const Uuid& id);
// A UUID as the game writes it (UUID.toString): eight, four, four, four and twelve lower-case hex digits. The overlays' boss bars are named by a string, so a
// bar the server names by a UUID is kept under this.
[[nodiscard]] std::string uuidString(const Uuid& id);
// Steps over one value of entity data by the number of its kind; false when that kind's layout is not known (the rest of the entries cannot then be read).
[[nodiscard]] bool skipEntityDataValue(int serializer, Reader& r);

// The account that plays: what a server in online mode asks to see. Without a token only a server that does not check accounts can be joined.
struct Account {
    std::string accessToken;  // Minecraft's, for Mojang's servers (the launcher hands it over)
    std::string profileId;    // the account's id, with or without dashes
    std::string name;
};

// One line of the player list (Tab).
struct TabEntry {
    Uuid id{};
    std::string name;
    StyledText display;  // the name as the server wants it shown (empty: the plain name)
    int gameMode = 0;
    bool listed = true;
    int latency = 0;     // milliseconds
    int order = 0;       // the list order: higher is further up
    bool hat = true;     // the hat layer of the skin is shown
};

// Another player that the server tells us about.
struct RemotePlayer {
    int entityId = 0;
    int type = -1;  // the entity type: a player's (isPlayerEntity), or a mob's that was asked to be followed (setMobTypes)
    double vx = 0, vy = 0, vz = 0;  // its velocity, per tick (a projectile flies by it between the server's words)
    int data = 0;                   // the data of the add packet (a painting's direction)
    int variant = -1;               // a painting's variant: its number in the server's registry
    ItemStack stack;                // what is in an item frame
    int frameRotation = 0;          // and how far it is turned (eighths of a turn)
    int standFlags = 0;             // an armor stand: 1 small, 4 has arms, 8 no base plate
    // A display entity (Display, TextDisplay): the transform the server gives it and, for text, what it says. The index of each field below is
    // the one the game assigns: Entity's eight (0-7), then Display's fifteen (8-22), then TextDisplay's five (23-27).
    bool textDisplay = false;
    std::array<float, 3> dispTranslation{0.0f, 0.0f, 0.0f}, dispScale{1.0f, 1.0f, 1.0f};
    std::array<float, 4> dispLeftRotation{0.0f, 0.0f, 0.0f, 1.0f}, dispRightRotation{0.0f, 0.0f, 0.0f, 1.0f};  // x, y, z, w (Quaternionf)
    int dispBillboard = 0;          // Display.BillboardConstraints (0 fixed .. 3 center)
    int dispBrightness = -1;        // Display brightness override: -1 the light where it stands
    float dispViewRange = 1.0f;     // Display view_range
    int displayPosRotDuration = 0;  // the ticks a teleport of it is spread over (0: it is there at once, as a hologram is)
    StyledText displayText;
    int displayLineWidth = 200;
    int displayBackground = 0x40000000;
    int displayOpacity = -1;
    int displayFlags = 0;  // 1 shadow, 2 see-through, 4 the default background, 8 left, 16 right
    std::array<std::array<float, 3>, 6> standPose{{{0, 0, 0}, {0, 0, 0}, {-10, 0, -10}, {-10, 0, 10}, {-1, 0, -1}, {1, 0, 1}}};  // head, body, left arm, right arm, left leg, right leg (degrees)
    Uuid id{};
    double x = 0, y = 0, z = 0;
    double xo = 0, yo = 0, zo = 0;
    float yaw = 0, pitch = 0, headYaw = 0;
    float yawO = 0, pitchO = 0, headYawO = 0;
    // Where the server last put it (what its next relative move adds to) and how many ticks are left to ease there: what the game's InterpolationHandler does, three steps a move.
    double sx = 0, sy = 0, sz = 0;
    float syaw = 0, spitch = 0, sheadYaw = 0;
    int lerpSteps = 0, headSteps = 0;
    float bodyYaw = 0, bodyYawO = 0;  // Where a player's body faces: it follows the way they walk, the head turns on it
    // What is held and worn, by EquipmentSlot (the game's order): main hand, off hand, feet, legs, chest, head.
    std::array<ItemStack, 6> equipment;
    bool onGround = true;
    bool sneaking = false;
    // The swing of an arm (LivingEntity.swing / updateSwingTime): six ticks, started by the animate packet; `swing` is how far it is (0..1), `swingO` how far it was a tick ago.
    float swing = 0.0f, swingO = 0.0f;
    bool swinging = false, swingOffHand = false;
    int swingTicks = 0;
    // What the entity data says of a player (and of other living things): its pose (Entity.Pose by number: 1 gliding, 2 sleeping, 3 swimming, 5 crouching), the flags of entity data 0
    // (on fire 1, crouching 2, sprinting 8, swimming 16, invisible 32, glowing 64, gliding 128), of 8 (using an item 1, in the off hand 2), the parts of the skin that are shown (16)
    // and the arm that is the main one (15).
    int pose = 0;
    int entityFlags = 0;
    int livingFlags = 0;
    int skinParts = 0x7F;
    bool mainArmLeft = false;
    // Mobs: the baby flag (index 16 on the animals and the zombies), the creeper's fuse (index 16 is its swell direction, then
    // powered and ignited; Creeper.tick turns ignited into a swelling direction and the swelling runs 0..30), and the flags a
    // sheep's wool colour, a tamed wolf and a tamed cat carry.
    bool baby = false;
    int mobFlags = 0;
    int swellDir = 0, oldSwell = 0, swell = 0, maxSwell = 30;
    bool ignited = false, powered = false;
    int sheepWool = -1;
    int tamableFlags = 0, collarColor = -1;
    // Worked out each tick like the game does: how far into the swimming pose, how long it has glided, how the elytra's wings are held (ElytraAnimationState),
    // the red flash of a hit and how long it has been dying.
    float swimAmount = 0.0f, swimAmountO = 0.0f;
    int fallFlyingTicks = 0;
    float elytraX = 0.2617994f, elytraY = 0.0f, elytraZ = -0.2617994f;
    float elytraXO = 0.2617994f, elytraYO = 0.0f, elytraZO = -0.2617994f;
    double deltaX = 0.0, deltaY = 0.0, deltaZ = 0.0;  // how far it moved in the last tick (what the game uses as its motion for the wings and the body's lean)
    double deltaXO = 0.0, deltaYO = 0.0, deltaZO = 0.0;
    int hurtTime = 0;
    bool dying = false;
    int deathTime = 0;
    int vehicle = -1;       // the entity it sits on (from set_passengers), -1 for none
    int seatIndex = 0;      // and which place on it
    float walkPosition = 0.0f, walkSpeed = 0.0f, walkSpeedO = 0.0f;
    bool hasSleepPos = false;  // the bed it sleeps in (entity data 14): the block of the bed
    int sleepX = 0, sleepY = 0, sleepZ = 0;
    int usingTicks = 0;  // How long it has been using an item: the drawing of a crossbow goes by it
    CloakState cloak;  // where its cape hangs from and how it has walked (the cape sways by them)
};

// An item lying in the world (an item entity the server tells about).
struct RemoteItem {
    int entityId = 0;
    ItemStack stack;
    double x = 0, y = 0, z = 0;
    double xo = 0, yo = 0, zo = 0;
    int age = 0;  // ticks since it appeared (it bobs and spins by this)
    bool onGround = false;
};

// A kind of painting the server's registry has: the name of its picture ("minecraft:kebab") and its size in blocks.
struct PaintingVariantInfo {
    std::string asset;
    int width = 1;
    int height = 1;
};

// One score of an objective (PlayerScoreEntry): whose it is and what it is worth. A score that carries a display name or a number format of its own
// is shown by the name and the plain number anyway.
struct ScoreEntry {
    std::string owner;
    long value = 0;
};

// An objective of the server's scoreboard: what its name is shown as and the scores in it, by owner.
struct ObjectiveInfo {
    StyledText display;
    std::map<std::string, ScoreEntry> scores;
};

// A scoreboard team: its prefix, suffix and colour go round the names of its members (the name tags and the player list).
struct TeamInfo {
    std::string name;
    StyledText prefix, suffix;
    int color = -1;  // ChatFormatting index 0..15, or -1
    std::string nameTagVisibility = "always";
    std::set<std::string> members;
};

// What the client says each game tick about the body.
struct MoveState {
    double x = 0, y = 0, z = 0;
    float yaw = 0, pitch = 0;
    bool onGround = false;
    bool horizontalCollision = false;
};

// ServerboundPlayerActionPacket.Action, numbered as 26.3 numbers it. 26.3 put CHANGE_DESTROY_DIRECTION second and STAB last, so every
// action after START_DESTROY_BLOCK moved up one from the versions before it: plain numbers taken from those versions abort a dig instead
// of finishing it, and *drop the item that is being used* instead of letting go of it (a riptide trident never gets its release).
inline constexpr int kActionStartDestroy = 0;
inline constexpr int kActionChangeDirection = 1;
inline constexpr int kActionAbortDestroy = 2;
inline constexpr int kActionStopDestroy = 3;
inline constexpr int kActionDropAll = 4;
inline constexpr int kActionDropItem = 5;
inline constexpr int kActionReleaseUse = 6;
inline constexpr int kActionSwapOffhand = 7;
inline constexpr int kActionStab = 8;

// The measurement behind the chunk batch answer (the game's ChunkBatchSizeCalculator): how fast a batch of chunks came, as chunks a second,
// kept as an average that follows the newest batches (a link or a PC that gets slower lowers the ask instead of sending one bad ask for ever).
// The client asks the server for `perTick()` chunks a tick, which is the rate divided by the game's twenty ticks; the server itself keeps the
// ask inside 0.01 to 64 (ServerGamePacketListenerImpl.handleChunkBatchReceived), and so does this. It is a plain struct so the handshake can be
// tested without a socket and without waiting for real time to pass.
struct BatchRate {
    double chunksPerSecond = 0.0;  // 0 until a batch has been measured
    int samples = 0;
    void add(int chunkCount, double seconds);
    [[nodiscard]] float perTick() const;
};

// One teleport the server asks for (ClientboundPlayerPositionPacket: a position, a motion, two angles, and which parts of those are
// offsets), and what the player is after it. `relative` has a bit per part (Relative's mask): 1 x, 2 y, 4 z, 8 yaw, 16 pitch, 32 dx,
// 64 dy, 128 dz, 256 rotate the motion with the turn.
struct Teleport {
    double x = 0, y = 0, z = 0;
    double dx = 0, dy = 0, dz = 0;
    float yaw = 0, pitch = 0;
    int relative = 0;
};
struct PlayerAfterTeleport {
    double x = 0, y = 0, z = 0;
    double vx = 0, vy = 0, vz = 0;
    float yaw = 0, pitch = 0;
};
// PositionMoveRotation.calculateAbsolute from the 26.3 server jar: a part that is relative is added to what the player has, a part
// that is not is the packet's own value, the pitch is clamped to [-90, 90] whatever the flags, and with Relative.ROTATE_DELTA the
// motion the player had is turned by where it was looking less where it looks now (Vec3.xRot then Vec3.yRot).
[[nodiscard]] PlayerAfterTeleport resolveTeleport(const Teleport& packet, const PlayerAfterTeleport& current);

// The player's own push out of a blast, from ClientboundExplodePacket (36). The game delivers an explosion's knockback to a player through this packet
// and not through set_entity_motion (`ClientPacketListener.handleExplosion` sets the velocity the packet carries), so this is what makes a wind charge
// jump, a creeper throw the player about, or TNT do either. An absent optional means the blast never reached the player: nothing is applied then. The
// packet's fields, in the order the server writes them (ClientboundExplodePacket.STREAM_CODEC, read from the 26.3 server jar): the centre (three
// doubles), the radius (a float), the number of blocks it broke (a varint), then the optional the knockback is in. The particles and the sound after it
// are not read: nothing of them is shown yet.
struct ExplodeKnockback {
    double vx = 0.0, vy = 0.0, vz = 0.0;
    bool present = false;
};
[[nodiscard]] ExplodeKnockback readExplodeKnockback(const Bytes& body);

// One operation of a server's boss bar (ClientboundBossEventPacket), which is what feeds BossHealthOverlay: the packet names a bar by its UUID and then says
// one thing about it -- that it is new (with its name, how far along it is, its colour, its notches and its flags), that it is gone, or that one of those
// changed. Only the fields of the operation that was sent are set; the numbers are the game's own (BossEvent.BossBarColor and BossBarOverlay by ordinal, so
// 0..6 and 0..4, read by bossBarColorFromNumber / bossBarStyleFromNumber).
struct BossBarUpdate {
    enum class Operation { Add = 0, Remove = 1, Progress = 2, Name = 3, Style = 4, Properties = 5 };

    Uuid id{};
    Operation operation = Operation::Add;
    StyledText name;        // Add, Name
    float progress = 0.0f;  // Add, Progress
    int color = 0;          // Add, Style
    int style = 0;          // Add, Style
    int flags = 0;          // Add, Properties: 1 darkens the sky, 2 plays the boss music, 4 makes the world fog
};

// What the world has to do for the packets the server sends. Called from pump(), on the thread that calls it.
struct RemoteHandler {
    std::function<MoveState()> self;  // where the player is now (to confirm a teleport with)
    // The server turns the player (ClientboundPlayerRotationPacket): the angles are already absolute, a relative one having been added to the player's own.
    std::function<void(float yaw, float pitch)> rotate;
    // set_entity_motion for the player's own entity: knockback, an explosion, a piston, water pushing: the server's velocity
    // For the body, which the client then moves by. Without it the two drift apart and an
    // anti-cheat that predicts movement rubber-bands the player back.
    std::function<void(double vx, double vy, double vz)> velocity;
    std::function<void(ChunkPos, std::shared_ptr<Chunk>)> chunk;
    std::function<void(ChunkPos, const ChunkLightPatch&)> light;  // the sections of a chunk whose light the server sent again (a block was placed or broken there)
    std::function<void(ChunkPos)> forget;
    std::function<void(int, int, int, Block)> block;
    // The server moves the player: absolute values (the relative parts have been resolved). The player must be moved to these and left like this.
    // `relative` has a bit for every part that is added to what the player has (x 1, y 2, z 4, yaw 8, pitch 16, dx 32, dy 64, dz 128).
    std::function<void(double x, double y, double z, double dx, double dy, double dz, float yaw, float pitch, int relative)> teleport;
    std::function<void(const StyledText&, bool overlay)> chat;
    std::function<void(float health, int food, float saturation)> health;
    std::function<void(float progress, int level)> experience;
    std::function<void(int gameType)> gameMode;
    // ClientboundEntityEventPacket 24..28 on the player's own entity: the permission level (0 everybody, 1 moderators, 2 gamemasters, 3 admins,
    // 4 owners), sent when the player joins and again whenever they are opped or deopped (PlayerList.sendPlayerPermissionLevel).
    std::function<void(int level)> permissionLevel;
    std::function<void(bool flying, bool mayFly, bool instabuild, bool invulnerable)> abilities;
    std::function<void(const RemoteItem&, int target)> pickup;
    std::function<void(int slot, const ItemStack&, bool animate)> inventorySlot;  // a slot of the player's own inventory (numbered as Inventory is: 0-8 hotbar, 36-39 boots to helmet, 40 offhand)
    std::function<void(const std::string& event, int source, double x, double y, double z, float volume, float pitch)> sound;  // a sound event ("block.stone.place") at a place
    std::function<void(int type, int x, int y, int z, int data)> levelEvent;                                                      // a world event (2001: a block is broken, `data` its state)
    std::function<void(int flags)> selfFlags;  // the flags every entity has, of the player: bit 0 on fire, bit 1 sneaking, bit 3 sprinting, bit 7 gliding
    // A container that is not the player's own: the server opens one (its id, the number of its menu type in the registry, its title), says what its slots hold (the menu's own
    // numbering: the container's slots, then the player's 27 and the hotbar), the numbers it shows (a furnace's fire), and closes it. `cursor` is the stack on the cursor.
    std::function<void(int id, int menuType, const StyledText& title)> openContainer;
    std::function<void(int id, const std::vector<ItemStack>& items, const ItemStack& carried)> containerContent;
    std::function<void(int id, int slot, const ItemStack&)> containerSlot;
    std::function<void(int id, int index, int value)> containerData;
    std::function<void(int id)> containerClose;
    std::function<void(const ItemStack&)> cursor;
    std::function<void(double x, double y, double z, float yaw, float pitch)> moveVehicle;  // the server puts the vehicle the player drives somewhere (ClientboundMoveVehiclePacket)
    std::function<void()> newWorld;  // the server puts the player in another world (a login on a proxy, a respawn to another dimension): what was of the old one is gone
    std::function<void(const TradeOffers&)> merchantOffers;  // a villager's window: what it offers
    std::function<void(int slot)> heldSlot;                          // the server picks the hotbar slot in the hand
    // The big text in the middle of the screen (ClientboundSetTitleTextPacket, SetSubtitleTextPacket, SetTitlesAnimationPacket, ClearTitlesPacket).
    std::function<void(const StyledText& title, bool subtitle)> title;
    std::function<void(int fadeIn, int stay, int fadeOut)> titleTimes;  // in ticks
    std::function<void(bool reset)> clearTitles;                        // reset: gone at once, else it fades out (Gui.setTimes/setTitle/clearTitles)
    // A server's boss bars and the line just above the hotbar (ClientboundBossEventPacket, ClientboundSetActionBarTextPacket): BossHealthOverlay and
    // Gui.setOverlayMessage. The bars are named by the server's UUID, so the one who keeps them has to give them an id of its own.
    std::function<void(const BossBarUpdate&)> bossBar;
    std::function<void(const StyledText&)> actionBar;
    // ClientboundSetTimePacket: the game ticks, and the overworld clock's own count (the day) with the rate it runs at (0: the day stands still, as the
    // doDaylightCycle rule off makes it, and then the server sends the same count again every second).
    std::function<void(long long gameTime, long long dayTime, float rate)> time;
    // ClientboundGameEventPacket, the weather's part of it (ClientboundGameEventPacket.START_RAINING, STOP_RAINING, RAIN_LEVEL_CHANGE, THUNDER_LEVEL_CHANGE):
    // 1 the rain begins, 2 it ends, 7 how hard it rains (0..1), 8 how hard it thunders, as values a client eases its own levels towards.
    std::function<void(int event, float value)> weatherEvent;
    // ClientboundUpdateMobEffectPacket and ClientboundRemoveMobEffectPacket, of the player's own entity: the effect's name without its namespace
    // ("regeneration"), the ticks it has left, its amplifier (0 is level I), and whether it is ambient (the blue edge a beacon's has) and drawn in the HUD.
    std::function<void(const std::string& effect, int durationTicks, int amplifier, bool ambient, bool showIcon)> effect;
    std::function<void(const std::string& effect)> removeEffect;
    // ClientboundLevelParticlesPacket: a burst of a named particle at a place. `sx..sz` is the box it is spread over, `vx..vz` the speed given to each;
    // `randomization` is the packet's way of scattering them (0 DEFAULT: nextGaussian on the box and the speed; 1 ALTERNATIVE: nextDouble times the box;
    // 2 ALTERNATIVE_WITH_SPEED: as 1, and nextDouble times each speed too). `overrideLimiter` and `alwaysShow` are the packet's two flags.
    std::function<void(const std::string& particle, double x, double y, double z, double sx, double sy, double sz, double vx, double vy, double vz, int count,
                       int randomization, bool overrideLimiter, bool alwaysShow)>
        particles;
    // ClientboundAnimatePacket's critical / enchanted hit (1 and 2): the game starts a TrackingEmitter on the target entity for its
    // crit (or enchanted_hit) particles. `magic` is the enchanted hit (action 2).
    std::function<void(int entityId, bool magic)> attackParticles;
    // ClientboundCommandSuggestionsPacket: the server's answer to command_suggestion, with the number that packet carried. `start` and `length` are the
    // range of the command text (after the slash) the suggestions replace, and the texts are what may go there.
    std::function<void(int id, int start, int length, const std::vector<std::string>& suggestions)> commandSuggestions;
    std::function<void(const std::string&)> disconnect;
};

// The multiplayer protocol (26.3, protocol 777) as a client of a server that runs with online-mode=false: handshake, login, configuration, play. It keeps what the
// server tells about the other players, the player list and the teams, and hands the world's part to a RemoteHandler.
class MultiplayerClient {
public:
    enum class Phase { Connecting, Login, Configuration, Play, Closed };

    explicit MultiplayerClient(const BlockRegistry& registry);
    ~MultiplayerClient();

    // Connects and sends the handshake and the login. False and `error` when the server cannot be reached.
    bool start(const std::string& host, int port, const std::string& username, std::string& error);
    // Takes in the packets that have come, once a frame.
    void pump(RemoteHandler& handler);
    void close();

    void setPlayerEntityType(int type) { playerType_ = type; }  // the number of minecraft:player in the entity type registry
    void setItemEntityType(int type) { itemType_ = type; }      // and of minecraft:item
    // The entity types that are followed besides players and items, by their number in the registry, with their names ("zombie"): mobs that can be drawn.
    void setMobTypes(std::map<int, std::string> types) { mobTypes_ = std::move(types); }
    [[nodiscard]] bool isPlayerEntity(const RemotePlayer& e) const { return e.type == playerType_; }
    // The entity types that fly (arrows, thrown things) with their gravity and drag per tick: between the server's positions they go by their velocity, as on the real client.
    void setProjectileTypes(std::map<int, std::pair<float, float>> physics) { projectilePhysics_ = std::move(physics); }
    // The names of the registry's enchantments, by number ("minecraft:sharpness"): for the clue of an enchanting table.
    [[nodiscard]] const std::string* enchantmentName(int id) const { return id >= 0 && static_cast<std::size_t>(id) < enchantments_.size() ? &enchantments_[static_cast<std::size_t>(id)] : nullptr; }
    [[nodiscard]] const PaintingVariantInfo* paintingVariant(int id) const { return id >= 0 && static_cast<std::size_t>(id) < paintingVariants_.size() ? &paintingVariants_[static_cast<std::size_t>(id)] : nullptr; }
    [[nodiscard]] const std::string* mobName(int type) const {
        const auto it = mobTypes_.find(type);
        return it == mobTypes_.end() ? nullptr : &it->second;
    }
    void setComponentIds(const ComponentIds& ids) { componentIds_ = ids; }
    void setAccount(const Account& account) { account_ = account; }  // before start()
    // What ServerboundClientInformationPacket tells the server (the client's options): the view distance the server sends chunks for, the language,
    // the chat visibility (0 full, 1 system, 2 hidden), the skin parts (bit 0 cape, 1 jacket, 2/3 sleeves, 4/5 pants, 6 hat), the main hand
    // (0 left, 1 right) and the particles (0 all, 1 decreased, 2 minimal).
    struct ClientInformation {
        std::string language = "en_us";
        int viewDistance = 8;
        int chatVisibility = 0;
        bool chatColors = true;
        int skinParts = 0x7F;
        int mainHand = 1;
        bool allowListing = true;
        int particles = 0;
    };
    void setClientInformation(const ClientInformation& information) { clientInformation_ = information; }  // before start(), or while playing (see clientInformationChanged)
    [[nodiscard]] const ClientInformation& clientInformation() const { return clientInformation_; }
    // An option changed while a server runs the world: ServerboundClientInformationPacket again, which the play phase has as well (14 there, 0 in the configuration
    // phase). The server reads it: the view distance is what sizes the chunks it streams.
    void clientInformationChanged() {
        if (phase_ == Phase::Play) sendClientInformation(14);
    }
    [[nodiscard]] bool encrypted() const { return connection_.encrypted(); }
    // What ConnectScreen says while getting in: "connect.connecting" until the server's hello asks for encryption, "connect.encrypting"
    // while the account is signed in and the key sent, "connect.joining" once the login is finished. Empty in play, where the level's own
    // loading screen ("Loading terrain...") takes over.
    [[nodiscard]] const char* connectStatusKey() const;
    [[nodiscard]] bool chatSigned() const { return chatSessionSent_; }  // the chat is signed with the account's key (what a server that enforces secure profiles wants)
    // The server's biomes, by their number, as Falcon's own (0 where the two have no name in common): a chunk the server sends takes the colours of its biome. The numbers come
    // from the registry_data packet of the configuration phase, in the order the server lists the biomes; this turns each name into the number of Falcon's own registry.
    void setBiomeResolver(std::function<std::uint16_t(std::string_view)> resolve) { biomeResolver_ = std::move(resolve); }
    void setParticleKinds(std::unordered_map<int, ParticleData> kinds) { particleKinds_ = std::move(kinds); }  // what each particle type carries (see particleDataOf)
    // The names of the particle types by their number ("flame"), for a burst the server asks for: without them its packets could only be stepped over.
    void setParticleNames(std::map<int, std::string> names) { particleNames_ = std::move(names); }
    // The names of the status effects by their number ("regeneration"), from the game's mob_effect registry: what the effect packets carry is a number.
    void setEffectNames(std::vector<std::string> names) { effectNames_ = std::move(names); }
    void setSoundNames(std::vector<std::string> names) { soundNames_ = std::move(names); }  // by the number the game gives each sound event
    // The chunk radius the server said it keeps round the player (ClientboundSetChunkCacheRadiusPacket, 0 before it has said):
    // how far the chunks it sends will reach. The loading screen needs it, since the chunks beyond it are never coming.
    [[nodiscard]] int chunkRadius() const { return serverChunkRadius_; }
    // The chunks a tick the next chunk_batch_received would ask for: what the batches measured (nine until one has), inside the 0.01 to 64
    // the server clamps to. Kept here rather than inline in the answer so the handshake can be tested without a socket.
    [[nodiscard]] float desiredChunksPerTick() const { return batchRate_.perTick(); }
    [[nodiscard]] bool chunkBatchOpen() const { return chunkBatchOpen_; }
    [[nodiscard]] Phase phase() const { return phase_; }
    [[nodiscard]] bool inPlay() const { return phase_ == Phase::Play; }
    [[nodiscard]] bool closed() const { return phase_ == Phase::Closed; }
    [[nodiscard]] const std::string& closeReason() const { return closeReason_; }
    [[nodiscard]] int selfEntity() const { return selfEntity_; }
    [[nodiscard]] const Uuid& selfId() const { return selfId_; }
    [[nodiscard]] const std::map<int, RemotePlayer>& players() const { return players_; }
    [[nodiscard]] RemotePlayer* entity(int id) {
        const auto it = players_.find(id);
        return it == players_.end() ? nullptr : &it->second;
    }
    // What the player sits in: the entity's number, or -1 (ClientboundSetPassengersPacket says who rides what; the first rider of a vehicle is the one who steers it).
    [[nodiscard]] int vehicle() const { return vehicle_; }
    [[nodiscard]] const std::vector<int>* passengersOf(int vehicle) const {
        const auto it = passengers_.find(vehicle);
        return it == passengers_.end() ? nullptr : &it->second;
    }
    // An entity whose place this machine works out itself (the boat the player drives): what the server says of its movement is not followed, and tickPlayers leaves its last place alone.
    void setControlledEntity(int id) { controlledEntity_ = id; }
    [[nodiscard]] const std::map<int, RemoteItem>& items() const { return items_; }
    // The skin a player's profile names (null: none, so the default skin by their id), and the skins that finished downloading since the last call.
    [[nodiscard]] const SkinInfo* skinOf(const Uuid& id) const {
        const auto it = skinInfos_.find(id);
        return it == skinInfos_.end() ? nullptr : &it->second;
    }
    [[nodiscard]] std::vector<SkinFetcher::Done> takeSkins() { return skins_.takeFinished(); }
    // The listed entries in the order the game shows them (list order, spectators last, team, name), the first `limit` of them (the game shows 80).
    [[nodiscard]] std::vector<TabEntry> tabList(std::size_t limit = 80) const;
    // The team a player is in by their name, or null (looked up in an index that is rebuilt when the teams change, so thousands of players cost nothing).
    [[nodiscard]] const TeamInfo* teamOfPlayer(const std::string& name) const;
    [[nodiscard]] const StyledText& tabHeader() const { return tabHeader_; }
    [[nodiscard]] const StyledText& tabFooter() const { return tabFooter_; }
    // The name of a player as it hangs over the head or stands in the list: the team's prefix and suffix round it, in the team's colour.
    [[nodiscard]] StyledText decoratedName(const Uuid& id) const;
    // The same for a name that is not a listed player (the owner of a score): the team's prefix and suffix round it, in the team's colour.
    [[nodiscard]] StyledText decoratedName(const std::string& name) const;
    // The scoreboard's objectives by name, and the one the server puts on the sidebar (empty when there is none).
    [[nodiscard]] const std::map<std::string, ObjectiveInfo>& objectives() const { return objectives_; }
    [[nodiscard]] const std::string& sidebarObjective() const { return sidebar_; }
    [[nodiscard]] const TabEntry* tabEntry(const Uuid& id) const;
    [[nodiscard]] bool nameTagVisible(const Uuid& id) const;
    // One game tick of the other players: they glide to where they were told to be and their limbs swing.
    void tickPlayers();
    // For tests: deals with a packet of the play phase as if the server had sent it (without a connection).
    void injectPlayPacket(int id, const Bytes& body, RemoteHandler& h);

    // Outgoing, from the local player.
    void sendMovement(const MoveState& s);        // every tick: the packet the game would send (position, rotation, both or neither)
    void sendInput(int flags);                    // forward 1, backward 2, left 4, right 8, jump 16, shift 32, sprint 64: when it changes
    void sendSprint(bool on);
    // ServerboundPlayerAbilitiesPacket: the packet's only field in 26.3 is a byte with bit 2 set while the player flies (the game's
    // Abilities.flying), and the server flips its own copy of the ability only for a player that may fly. Nothing is said about the
    // flying speed: this version's packet does not carry it.
    void sendAbilities(bool flying);
    void sendFallFlying();                      // the player opens their elytra (ServerboundPlayerCommandPacket START_FALL_FLYING)
    void sendTickEnd();
    void sendPlayerLoaded();
    void sendChat(const std::string& text);
    void sendCommand(const std::string& textWithoutSlash);
    // ServerboundCommandSuggestionPacket (15): ask the server to complete the command text being typed (without its slash). The answer comes back under
    // the same number; a server that does not answer is not waited for (the client's own completion is shown until then).
    void sendCommandSuggestion(int id, const std::string& textWithoutSlash);
    void sendRespawn();
    void sendHeldSlot(int slot);
    void sendDig(int action, int x, int y, int z, int face);  // kActionStartDestroy, kActionAbortDestroy or kActionStopDestroy
    void sendUseItemOn(int x, int y, int z, int face, double cx, double cy, double cz, bool offHand = false);
    // The player uses something on an entity (ServerboundInteractPacket): the point that was hit, relative to the entity, and whether sneaking. A boat is boarded, a villager trades,
    // a frame takes the item, an armor stand is dressed ... all of it by the server's answer.
    void sendInteract(int entityId, double dx, double dy, double dz, bool secondary);
    void sendAttack(int entityId);  // the player hits this entity (ServerboundAttackPacket)
    void sendSwing();                                          // the arm swings (ServerboundPunchPacket: the main hand)
    void sendCreativeSlot(int inventorySlot, const ItemStack& stack);  // creative mode: this slot of the inventory now holds this
    void sendContainerClose(int containerId);
    void sendContainerButton(int containerId, int button);  // a button of a menu (an enchanting table's three offers)
    void sendRotation(float yaw, float pitch, bool onGround, bool horizontalCollision);  // a rider turns (ServerboundMovePlayerPacket.Rot): every tick, nothing else of the player
    void sendMoveVehicle(double x, double y, double z, float yaw, float pitch, bool onGround);  // where the vehicle the player drives is (ServerboundMoveVehiclePacket)
    void sendPaddleBoat(bool left, bool right);  // the paddles of the boat the player drives (ServerboundPaddleBoatPacket)
    void sendSelectTrade(int index);                        // the offer of a villager that is chosen
    void sendRenameItem(const std::string& name);           // what is typed into an anvil's name box
    // A click in a menu (container 0 is the player's own): the slot, the button, the kind (ClickType's number), the slots it changed with what they hold now, the stack on the cursor.
    void sendContainerClick(int containerId, int slot, int button, int mode, const std::vector<std::pair<int, ItemStack>>& changed, const ItemStack& carried);
    void sendUseItem(float yaw, float pitch, bool offHand = false);  // the item in the hand is used (eaten, drawn, thrown)
    void sendAction(int action);               // ServerboundPlayerActionPacket without a block: kActionDropItem, kActionDropAll, kActionReleaseUse or kActionSwapOffhand
    // A middle click on the block at (x, y, z), or on an entity: the server brings that item to the hand and answers with the slot
    // (MultiPlayerGameMode.handlePickItemFromBlock / handlePickItemFromEntity; `includeData` is the Ctrl click, which copies a
    // block entity's contents into the item - creative only).
    void sendPickItemFromBlock(int x, int y, int z, bool includeData);
    void sendPickItemFromEntity(int entityId, bool includeData);

private:
    void handleLogin(const Packet& p, RemoteHandler& h);
    void handleConfiguration(const Packet& p, RemoteHandler& h);
    void handlePlay(const Packet& p, RemoteHandler& h);
    void fail(const std::string& why, RemoteHandler* h);
    void sendClientInformation(int configurationOrPlay);
    void startEncryption(Reader& r, RemoteHandler& h);   // the server asks for encryption (online mode): tell Mojang, then answer
    void finishEncryption(RemoteHandler& h);              // Mojang has answered: send the key and turn the encryption on
    void sendChatSession();                               // the key that signs chat is told to the server
    // ---- the resource packs the server sends (configuration phase) ----
    void addServerResourcePack(Reader& r, RemoteHandler& h);  // ClientboundResourcePackPushPacket (9): accept it and start the download
    void collectServerPacks(RemoteHandler& h);                // the downloads that finished: put them on, answer the server, and stop the connection for a required one that could not be had
    void sendResourcePackStatus(const Uuid& id, ResourcePackStatus status);  // ServerboundResourcePackPacket (the configuration phase's packet 6)
    // ---- the cookies the server keeps for itself (CookieManager) ----
    void answerCookieRequest(Reader& r, int responseId);  // ClientboundCookieRequestPacket (login 5, configuration 0, play 21): answer with what is kept
    void storeCookie(Reader& r);                          // ClientboundStoreCookiePacket (configuration 11, play 122): keep it for a later request
    // ---- the stage of the join the client is in (so a stall names itself) ----
    void startJoinStage(const char* waiting, int limitSeconds, std::string refusedWords);
    void checkJoinStage(RemoteHandler& h);

    const BlockRegistry& registry_;
    Connection connection_;
    Phase phase_ = Phase::Connecting;
    std::string closeReason_;
    std::string username_;
    Uuid selfId_{};
    int selfEntity_ = -1;
    int playerType_ = -1;  // the entity type number of a player
    int itemType_ = -1;    // and of an item
    std::map<int, std::string> mobTypes_;
    std::map<int, std::pair<float, float>> projectilePhysics_;
    std::vector<PaintingVariantInfo> paintingVariants_;
    std::vector<std::string> enchantments_;
    std::map<int, std::vector<int>> passengers_;
    int vehicle_ = -1;
    int controlledEntity_ = -1;
    std::map<int, RemoteItem> items_;
    ComponentIds componentIds_;
    SkinFetcher skins_;
    std::map<Uuid, SkinInfo> skinInfos_;
    Account account_;
    struct KeyExchange {
        Bytes publicKey, challenge;
        std::uint8_t secret[16] = {};
    } exchange_;
    std::future<std::string> joinResult_;  // "" when the session server took the join, else why not
    std::chrono::steady_clock::time_point lastPacket_{};     // the read timeout: nothing from the server for thirty seconds ends it, as the game does
    // What a join is waiting for, from the handshake to the world. A join that stops used to be reported by one catch-all line ninety seconds
    // after it began, whatever it had been waiting for (and the line blamed Minecraft's session server every time); each stage now names itself,
    // has its own limit, and says so every ten seconds while it lasts. A server that keeps a connection alive while it waits for something from
    // the client sends nothing for the read timeout above to notice, which is how a join could sit on its screen with nothing in the log at all.
    struct JoinStage {
        std::string waiting;                           // what the client is waiting for, in plain words ("" once the player is in the world)
        std::chrono::steady_clock::time_point since{};  // when that stage began
        int limitSeconds = 45;                         // past this the join is stuck, and this stage's words end the connection
        std::string refusedWords;                      // what the player is told then (about this stage, never a catch-all)
        int saidSeconds = 0;                           // the "still waiting" line that was written last (one every ten seconds)
    };
    JoinStage joinStage_;
    std::chrono::steady_clock::time_point joinStarted_{};  // when this connection began (the elapsed times in the log are from here)
    std::map<std::string, Bytes> cookies_;                 // what the server stored for itself, and is given back when it asks (CookieManager)
    struct KeysResult {
        bool ok = false;
        ChatKeys keys;
        std::string error;
    };
    std::future<KeysResult> keysResult_;
    ChatKeys chatKeys_;
    bool encryptionStarted_ = false, loginFinished_ = false;  // (what connectStatusKey says)
    bool haveChatKeys_ = false, chatSessionSent_ = false;
    Uuid chatSessionId_{};
    int chatIndex_ = 0;  // the number of the next signed message in the chain
    ServerCommands commands_;  // the server's command tree: which arguments of a command are messages that must be signed
    LastSeenTracker lastSeen_;  // the signed messages of others that were seen (every message of ours says which)
    std::map<int, int> containerStates_;  // the state of each menu as the server last said it (a click must carry it)
    std::vector<std::string> soundNames_;
    int sequence_ = 0;
    int positionReminder_ = 0;
    ClientInformation clientInformation_;
    bool haveLast_ = false;
    MoveState last_;
    bool lastOnGround_ = false, lastHorizontal_ = false;
    std::map<int, RemotePlayer> players_;
    std::map<Uuid, TabEntry> tab_;
    std::map<std::string, TeamInfo> teams_;
    std::unordered_map<int, ParticleData> particleKinds_;
    std::map<int, std::string> particleNames_;  // the name of each particle type of the game's registry, by its number
    std::vector<std::string> effectNames_;      // the name of each status effect, by its number (minecraft:mob_effect)
    // 26.3 keeps the day in a world clock of its own (minecraft:overworld, and the End's), and set_time gives every clock the server has: the one the day
    // of this world comes from is found by its name in the registry the server sent, and -1 (a server that sent none) falls back to the first it lists.
    std::vector<std::string> worldClockNames_;
    int overworldClock_ = -1;
    std::vector<std::uint16_t> biomeIds_;  // the server's biome numbers, as Falcon's (see setBiomeResolver)
    std::function<std::uint16_t(std::string_view)> biomeResolver_;
    std::string dimension_;                      // the dimension the player is in (its name), to tell a respawn that changes the world from one that does not
    void clearWorld(RemoteHandler& h);           // everything of the old world that was followed
    bool skipDataValue(int serializer, Reader& r);  // skipEntityDataValue and the kinds that need the tables of this connection
    mutable std::unordered_map<std::string, const TeamInfo*> memberIndex_;
    mutable bool memberIndexDirty_ = true;
    StyledText tabHeader_, tabFooter_;
    std::map<std::string, ObjectiveInfo> objectives_;
    std::string sidebar_;  // the objective in the sidebar slot (DisplaySlot.SIDEBAR is 1)
    bool chunkBatchOpen_ = false;
    // The chunk batch handshake (ChunkBatchSizeCalculator): a batch of chunks is bracketed by chunk_batch_start and chunk_batch_finished, and the
    // server sends no batch after it until the client answers chunk_batch_finished with serverbound chunk_batch_received, saying how many chunks
    // a tick it wants. The answer is what the last batch measured: how fast this PC and this link took a batch, kept as a running average.
    std::chrono::steady_clock::time_point batchStarted_{};  // when the open batch's chunk_batch_start came
    std::chrono::steady_clock::time_point batchWatchdog_{};  // when the open batch was started, for the "no chunk_batch_finished" limit below
    BatchRate batchRate_;                                    // what the batches measured (nine a tick until one has)
    int serverChunkRadius_ = 0;                              // what set_chunk_cache_radius said (the chunks the server will send reach this far)
    void answerChunkBatch(int chunkCount, bool measured);    // chunk_batch_received, with the chunks a tick the batches measured
    void checkChunkBatch();                                  // the limit on a batch that never finishes (see pump)
    // ---- the resource packs of the configuration phase ----
    std::vector<KnownPack> knownPacks_;  // what the server said it knows (ClientboundSelectKnownPacks), kept to answer it
    // A pack the server pushed, whose download is still out: what the answer packets need to name it, and whether it is required.
    struct PendingServerPack {
        Uuid id{};
        std::string hash;
        bool required = false;
        std::string prompt;  // what the server asked to be shown with it (plain text)
    };
    std::map<std::uint64_t, PendingServerPack> pendingServerPacks_;
    std::map<Uuid, std::string> serverPackHashes_;  // the packs on the stack, by the id the server knows them by (what a removal names)
    std::uint64_t nextServerPackTag_ = 0;
    ServerPackDownloader serverPackDownloads_;  // (its own thread: the game goes on while a pack downloads)
};

}  // namespace falcon::net
