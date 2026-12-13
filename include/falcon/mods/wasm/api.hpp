#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// The ABI of Falcon's own mod API: the numbers a WebAssembly mod and the client have to agree on. It is a plain C-shaped interface on purpose, so that a mod can be
// compiled from C or Rust with nothing but a few `extern` declarations (docs/mods/getting-started.md) and so that nothing of C++ crosses the boundary.
//
// A mod imports functions from one module only: "falcon". Everything a mod can do is one of those functions; there is no WASI, no libc, no syscall and no other
// import, and a module that imports anything else is refused before it runs (see module_file.hpp and docs/mods/sandbox.md).
//
// Conventions:
//   * every host function returns an i32: a Status (< 0) or a value (>= 0: a handle, a length, a count, a flag);
//   * a string from the mod is passed as (pointer, length) into the mod's own linear memory, never NUL-terminated;
//   * a string to the mod is written into a buffer the mod passes (pointer, capacity) and the length written is returned;
//   * no host function panics: a bad pointer, a missing permission or a spent budget is a Status.

namespace falcon::wasm {

// The API version this client speaks. A manifest asks for one (api_version); a mod written for a newer one than this is refused with a log line.
//
// 2 (this one): the content records (block_define and item_define, and the calls that fill them in), the four recipe kinds, the player, the world's writes and
//   queries, the per-world data store, mod entities and particle emitters, and the two permission groups `player` and `entities`. Everything a version 1 mod
//   calls is unchanged and answers as it did: register_block and register_item still take their own arguments, every version 1 event keeps its number and its
//   fields. The differences a version 1 mod does not see are the numbers after the old ones here: the new events start at 18, the new fields after 4, and a
//   version 2 record is only ever read by the calls that take one.
//
// hud_item and player_slot_damage were added to version 2 after it shipped, and it stays 2: adding a *function* is additive (a mod that does not import it
// cannot tell, and a mod that does is refused when it loads, by a client this old, with "it imports falcon.hud_item, which this client does not have" - the
// same clear answer a newer api_version gets). Adding a *field* to a record would not be: an older client reads the record's size and silently defaults every
// field past it, so a record only ever grows inside one version number's calls, never across one.
inline constexpr int kApiVersion = 2;

// The only import module a mod may name, and the only export the client calls.
inline constexpr const char* kHostModule = "falcon";
inline constexpr const char* kEventExport = "falcon_on_event";

// The longest string a host function accepts from a mod (a block id, a chat line, a setting's key): a mod that passes more is answered kErrRange, not read.
inline constexpr std::uint32_t kMaxHostString = 1024;

// What the manifest may ask for. A permission gates a whole group of host functions: a mod that did not ask for `world` cannot read or write the world, whatever it
// calls, and gets kErrPermission back (see docs/mods/sandbox.md).
inline constexpr std::uint32_t kPermRegistry = 1u << 0;   // register items and blocks
inline constexpr std::uint32_t kPermHud = 1u << 1;        // draw HUD elements
inline constexpr std::uint32_t kPermKeys = 1u << 2;       // key binds and their callbacks
inline constexpr std::uint32_t kPermWorld = 1u << 3;      // read and write blocks, fill, break, explode, spawn items and mobs, read light, biomes, the raycast
inline constexpr std::uint32_t kPermChat = 1u << 4;       // send chat, read chat events
inline constexpr std::uint32_t kPermEvents = 1u << 5;     // the game events (block broken, player hurt, screen opened, an explosion, ...)
inline constexpr std::uint32_t kPermStorage = 1u << 6;    // settings kept per mod between runs, and the data it keeps in the world that is open
inline constexpr std::uint32_t kPermCommands = 1u << 7;   // client commands in the chat
inline constexpr std::uint32_t kPermSound = 1u << 8;      // play a sound event
inline constexpr std::uint32_t kPermParticles = 1u << 9;  // ask for a burst of the game's own particles, and for the emitters that keep putting them out
inline constexpr std::uint32_t kPermDisplays = 1u << 10;  // summon and move block, item and text displays, and the mod's own display entities
inline constexpr std::uint32_t kPermOverlays = 1u << 11;  // titles, the action bar line and the boss bars over the HUD
// 2: the player is read and written behind its own bit rather than `world`'s: health, food, experience, a teleport and the inventory are a heavier thing than
// looking at a block, and a mod that only draws a map has no business setting the player's health.
inline constexpr std::uint32_t kPermPlayer = 1u << 12;    // read and write the player and their inventory
// 2: a real mod entity (a hitbox, health and physics) is behind its own bit as well: the displays bit covers a model the mod moves itself, this one covers a
// thing the world ticks and the player can hit.
inline constexpr std::uint32_t kPermEntities = 1u << 13;
inline constexpr std::uint32_t kPermAll = (1u << 14) - 1;

enum Status : std::int32_t {
    kOk = 0,
    kErrPermission = -1,   // the manifest did not ask for this group
    kErrRange = -2,        // a pointer or length outside the mod's memory
    kErrInvalid = -3,      // a bad name, id or argument
    kErrFull = -4,         // a cap was hit (too many registrations, the buffer is too small)
    kErrUnavailable = -5,  // no world yet, or the feature is off in this build
    kErrBudget = -6,       // the event's time budget is spent: the call was refused
    kErrInternal = -7,
};

// The events a mod is called for, through its `falcon_on_event(event, a0, a1) -> i32` export. The details of the event being delivered are read with
// falcon_event_number() and falcon_event_string().
enum Event : std::int32_t {
    kEventInit = 0,             // once, when the mod is loaded: a0 is the API version of this client
    kEventTick = 1,             // 20 times a second, with a world open
    kEventFrame = 2,            // once a frame, with a world open (draw the HUD from here)
    kEventWorldLoad = 3,        // a world has been opened
    kEventWorldSave = 4,        // a world has been saved
    kEventChatReceived = 5,     // a chat line arrived (the text is kFieldText, who said it kFieldSender)
    kEventChatSent = 6,         // the player sent a chat line (kFieldText)
    kEventBlockBroken = 7,      // a block was broken (kFieldX/Y/Z, kFieldBlock)
    kEventBlockPlaced = 8,      // a block was placed (kFieldX/Y/Z, kFieldBlock)
    kEventItemUsed = 9,         // an item was used (kFieldItem)
    kEventPlayerHurt = 10,      // the player was hurt (kFieldAmount)
    kEventDimensionChange = 11, // the player changed dimension (kFieldDetail is its name)
    kEventScreenOpened = 12,    // a screen was opened (kFieldDetail is its name)
    kEventKeyPressed = 13,      // one of the mod's own key binds went down (a0 is its index)
    kEventKeyReleased = 14,     // ... and up (a0 is its index)
    kEventKeyHeld = 15,         // ... and is being held (a0 is its index), once a tick while it is down
    kEventCommand = 16,         // one of the mod's commands was run (a0 is its index, kTextText the arguments)
    // One game tick of one of the mod's own entities (a DisplayKind::Mod display it spawned): a0 is that display's id, a1 the tag the mod gave it when it
    // spawned it. The mod moves the entity from here. All of a mod's entity ticks share one budget per tick (SandboxLimits::entityTickBudgetMillis).
    kEventModEntityTick = 17,
    // The events of the second half of the API (version 2). A real mod entity (entity_spawn) is not a display: it has its own id space, so its events have their
    // own numbers rather than 17's. Each one carries the entity's id in a0 and the tag the mod gave it in a1, so a mod with a hundred of them can tell which is
    // which without asking.
    kEventEntityTick = 18,     // one game tick of one of the mod's real entities, before its physics: the mod walks it from here
    kEventEntityHurt = 19,     // it was hurt (kFieldAmount, hundredths of a heart; kFieldSource, a ModDamageNumber). entity_incoming_damage may change the blow.
    kEventEntityAttacked = 20, // the player hit it (kFieldAmount): the blow may be changed the same way before it lands
    kEventEntityDeath = 21,    // it died (kFieldSource: what did it, a ModDamageNumber)
    kEventExplosion = 22,      // something exploded (kFieldX/Y/Z, kFieldPower in hundredths of a heart's worth of power: a TNT is 4.00)
    kEventCount = 23,
};

// What the numbers of an event are. Which ones are set depends on the event (see Event above).
enum EventField : std::int32_t {
    kFieldX = 0,      // a block's x
    kFieldY = 1,
    kFieldZ = 2,
    kFieldAmount = 3, // damage, or a count
    kFieldAge = 4,    // ticks
    // 2
    kFieldPower = 5,  // an explosion's power, in hundredths (400 is a TNT's 4)
    kFieldSource = 6, // a ModDamageNumber: what hurt or killed the entity
    kFieldTag = 7,    // the mod's own number for an entity (the same one a1 carries)
    kFieldCount = 8,
};

// What the strings of an event are, for falcon_event_string(field, ptr, cap).
enum EventText : std::int32_t {
    kTextText = 0,    // a chat line
    kTextSender = 1,  // who said it
    kTextBlock = 2,   // "examplemod:ruby_block"
    kTextItem = 3,    // "examplemod:ruby"
    kTextDetail = 4,  // a dimension's or a screen's name
    // 2
    kTextEntity = 5,  // the mod's own name for what its entity is ("blob"), the one it spawned it with
    kTextCount = 6,
};

// What hurt or killed a mod entity (ModDamage, world/mod_entity.hpp). A blow from another mod's entity is reported as Generic.
enum ModDamageNumber : std::int32_t {
    kDamageGeneric = 0,
    kDamagePlayer = 1,
    kDamageFall = 2,
    kDamageLava = 3,
    kDamageVoid = 4,
};

// What a display is (DisplayKind, world/display.hpp), for display_spawn_*: a block shown at a matrix, an item held the way the game holds it, a component
// of text on a billboard, or the generic entity a mod spawns and moves itself.
enum DisplayKindNumber : std::int32_t {
    kDisplayBlock = 0,
    kDisplayItem = 1,
    kDisplayText = 2,
    kDisplayMod = 3,
};

// What a mod entity shows (DisplayModelKind): nothing, an item, or a block.
enum DisplayModelKindNumber : std::int32_t {
    kModelNone = 0,
    kModelItem = 1,
    kModelBlock = 2,
};

// How a text display turns to the viewer (Billboard), for display_set_billboard.
enum BillboardNumber : std::int32_t {
    kBillboardFixed = 0,
    kBillboardVertical = 1,
    kBillboardHorizontal = 2,
    kBillboardCenter = 3,
};

// What display_number returns, by `which`.
enum DisplayNumber : std::int32_t {
    kDisplayX = 0,
    kDisplayY = 1,
    kDisplayZ = 2,
    kDisplayYaw = 3,    // a mod entity's own yaw, in degrees
    kDisplayScale = 4,  // a mod entity's own scale
    kDisplayNumberCount = 5,
};

// The numbers the boss bar colours and styles go by (BossBarColor and BossBarStyle, game/overlays.hpp): the game's own, as its network writes them.
// bossbar_color_from_name and bossbar_style_from_name turn the names ("pink", "notched_10") into these.
enum BossBarColorNumber : std::int32_t {
    kBarPink = 0,
    kBarBlue = 1,
    kBarRed = 2,
    kBarGreen = 3,
    kBarYellow = 4,
    kBarPurple = 5,
    kBarWhite = 6,
};
enum BossBarStyleNumber : std::int32_t {
    kBarProgress = 0,
    kBarNotched6 = 1,
    kBarNotched10 = 2,
    kBarNotched12 = 3,
    kBarNotched20 = 4,
};

// The player's numbers, for falcon_player_number(which) (as the raw bits of a float: the host function returns f32). The ones from 8 on are behind the `player`
// permission: a version 1 mod reads the first eight behind `world` as it always did.
enum PlayerNumber : std::int32_t {
    kPlayerX = 0,
    kPlayerY = 1,
    kPlayerZ = 2,
    kPlayerBodyY = 3,  // the feet, when the camera is somewhere else (sneaking, a boat)
    kPlayerYaw = 4,
    kPlayerPitch = 5,
    kPlayerHealth = 6,
    kPlayerFood = 7,   // 0..20
    // 2
    kPlayerMaxHealth = 8,
    kPlayerAbsorption = 9,     // the yellow hearts an absorption effect has left
    kPlayerSaturation = 10,
    kPlayerExperienceLevel = 11,
    kPlayerExperienceProgress = 12,  // 0..1 of the way to the next level
    kPlayerGameType = 13,            // 0 survival, 1 creative, 2 adventure, 3 spectator
    kPlayerVelocityX = 14,           // blocks a tick
    kPlayerVelocityY = 15,
    kPlayerVelocityZ = 16,
    kPlayerDimension = 17,  // 0 the Overworld, 1 the Nether, 2 the End
    kPlayerSelectedSlot = 18,
    kPlayerFlags = 19,  // bit0 on the ground, bit1 in water, bit2 flying, bit3 sneaking, bit4 sprinting, bit5 dead
    kPlayerCount = 20,
};

// What falcon_world_string(which) says.
enum WorldText : std::int32_t {
    kWorldDimension = 0,  // "minecraft:overworld"
    kWorldName = 1,       // the world's name
    kWorldPlayerName = 2,
    kWorldPlayerUuid = 3,
};

// How a HUD text is placed: x is its left edge, its middle or its right edge.
enum HudAlign : std::int32_t {
    kAlignLeft = 0,
    kAlignCentre = 1,
    kAlignRight = 2,
};

// What a mod drew while its kEventFrame ran. The host keeps them for the frame, then hands them to the client's own HUD renderer, which is what makes a mod's drawing
// go through exactly the same path as the game's (and lets it be scaled with the GUI scale, clipped by the screen and drawn in the right layer).
struct HudCommand {
    enum class Kind { Text, Rect, Gradient, Sprite, Item };
    Kind kind = Kind::Text;
    float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
    std::uint32_t color = 0xFFFFFFFFu, color2 = 0xFFFFFFFFu;  // ARGB (the game's own format)
    int align = kAlignLeft;
    bool shadow = true;
    std::string text;  // the text, or the resource location of the picture ("minecraft:textures/gui/...", or "modid:textures/gui/...")
    // Item: the inventory slot whose stack is drawn (hud_item). The slot is kept rather than the stack, and the client reads the stack itself where it draws,
    // so the icon is a real ItemStack - its picture, its wear bar and its count are the ones the player's own inventory shows this frame - without an item
    // type crossing the boundary in a record. -1 is nothing to draw.
    int slot = -1;
};

// ---- the content records (version 2) ------------------------------------------------------------------------------------------------
// A definition a mod writes into its own linear memory and passes by (pointer, bytes). The first word of every record is how many bytes of it the mod wrote:
// the host reads that many, field by field, and takes a field it does not get for its default. The fields of a record are only ever appended, so a struct that
// was built against a newer API still reads correctly on an older client (which is also why a mod that declares api_version 2 is refused by a version 1 client
// before it runs: a definition would silently lose its new fields). A record is little-endian i32/f32 words at the offsets below; the host never reads past the
// size the mod gave, so a truncated or shorter record is legal, and one whose size is not there at all is kErrRange.
//
// The strings of a definition (a sound set, a drop's item id, an effect's name) do not go in the record: a record is numbers, and the calls that follow it
// (block_set_text, block_add_drop, item_add_tool_rule, ...) fill those in, each with its own (pointer, length). Everything about one definition stays capped:
// SandboxLimits::maxDropsPerBlock, maxToolRulesPerItem, maxConsumeEffectsPerItem.
//
// BlockDefRecord (ModBlockDef, the block's own facts and what it does with itself):
//    0  i32 size       (>= 4; 48 is the whole of version 2)
//    4  f32 hardness
//    8  f32 resistance
//   12  i32 light      0..15
//   16  i32 flags      bit0 requiresTool, bit1 noOcclusion, bit2 flammable, bit3 replaceable, bit4 supportsAttachments, bit5 conductsRedstone,
//                      bit6 ticksEveryTick, bit7 collision
//   20  i32 toolClass  0 none, 1 pickaxe, 2 axe, 3 shovel, 4 hoe, 5 shears, 6 sword (ModToolClass)
//   24  i32 toolTier   0 any, 1 wood, 2 gold, 3 stone, 4 copper, 5 iron, 6 diamond, 7 netherite (ModToolTier)
//   28  i32 dropKind   0 itself, 1 nothing, 2 the drop table (ModDropKind)
//   32  i32 igniteOdds (hundredths: planks are 5)
//   36  i32 burnOdds   (hundredths: planks are 20)
//   40  i32 randomTick 0 none, 1 cane, 2 spread, 3 tree, 4 leaves (ModGrowKind)
//   44  i32 containerSlots (0: it holds nothing)
//
// ItemDefRecord (ModItemDef):
//    0  i32 size       (80 is the whole of version 2)
//    4  i32 maxStack
//    8  i32 maxDamage  (0: cannot be damaged)
//   12  i32 rarity     0 common, 1 uncommon, 2 rare, 3 epic
//   16  i32 flags      bit0 fireResistant, bit1 glint, bit2 isTool, bit3 consumable, bit4 hasAttackModifiers
//   20  f32 attackDamageBonus
//   24  f32 attackSpeedBonus
//   28  f32 armor
//   32  f32 armorToughness
//   36  i32 armorSlot  (0 none, 1 head, 2 chest, 3 legs, 4 feet, 5 body, 6 off hand, 7 main hand, 8 saddle)
//   40  i32 equipSlot  (the same numbers)
//   44  i32 enchantability
//   48  i32 fuelBurnTicks
//   52  f32 consumeSeconds
//   56  i32 consumeFlags bit0 the consume particles (the food's own flag is in foodFlags)
//   60  i32 foodNutrition
//   64  f32 foodSaturation
//   68  i32 foodFlags  bit0 canAlwaysEat
//   72  i32 toolDamagePerBlock
//   76  i32 blockHandle (-1 when it is not a block item; the handle block_define answered). The language key of the item is worked out from it
//                      ("block.<ns>.<name>" for a block item, "item.<ns>.<name>" otherwise), so the record carries no name of its own.
inline constexpr std::int32_t kBlockDefRecordSize = 48;
inline constexpr std::int32_t kItemDefRecordSize = 80;

// The numbers a block's flags word goes by (the game's own component names, cut down to what a block here can do).
enum BlockDefFlag : std::int32_t {
    kBlockFlagRequiresTool = 1 << 0,
    kBlockFlagNoOcclusion = 1 << 1,
    kBlockFlagFlammable = 1 << 2,
    kBlockFlagReplaceable = 1 << 3,
    kBlockFlagSupportsAttachments = 1 << 4,
    kBlockFlagConductsRedstone = 1 << 5,
    kBlockFlagTicksEveryTick = 1 << 6,
    kBlockFlagCollision = 1 << 7,
};

// The numbers an item's flags word goes by.
enum ItemDefFlag : std::int32_t {
    kItemFlagFireResistant = 1 << 0,
    kItemFlagGlint = 1 << 1,
    kItemFlagIsTool = 1 << 2,
    kItemFlagConsumable = 1 << 3,
    kItemFlagHasAttackModifiers = 1 << 4,
};

// What block_set_text and item_set_text write, by `which`.
enum BlockText : std::int32_t {
    kBlockTextSound = 0,        // "stone", "amethyst_block": the sound set
    kBlockTextSpreadTo = 1,     // randomTick Spread: the block it reaches out to and turns into
    kBlockTextTreeSpecies = 2,  // randomTick Tree: whose log and leaves it grows ("oak")
    kBlockTextContainerTitle = 3,  // the language key of the window its slots open
};
enum ItemText : std::int32_t {
    kItemTextUseRemainder = 0,   // what is left after using it ("minecraft:bowl")
    kItemTextRepairItems = 1,    // what repairs it at an anvil ("minecraft:iron_ingot" or "#minecraft:repairs_iron_armor", comma-separated)
    kItemTextSpawnEntity = 2,    // a spawn egg's entity type ("zombie")
    kItemTextConsumeAnimation = 3,  // "eat" or "drink"
    kItemTextConsumeSound = 4,
};

// The numbers the cooking kinds go by (CookingKind, world/recipes.hpp).
enum CookingKindNumber : std::int32_t {
    kCookingSmelting = 0,
    kCookingBlasting = 1,
    kCookingSmoking = 2,
    kCookingCampfire = 3,
};

// How much of a recipe the four calls may carry (a crafting grid is 3 x 3: nine cells, three rows, nine symbols).
inline constexpr std::int32_t kMaxRecipeRows = 3;
inline constexpr std::int32_t kMaxRecipeKeysPreCall = 9;
inline constexpr std::int32_t kMaxRecipeIngredients = 9;

// ---- mod entities (version 2, the `entities` permission) ------------------------------------------------------------------------------
// The numbers entity_number and entity_set_number take, by `which`. A position is a double in the game and an f32 here: a mod is told where its entity is, it
// does not keep the world's own arithmetic.
enum EntityNumber : std::int32_t {
    kEntityX = 0,
    kEntityY = 1,
    kEntityZ = 2,
    kEntityYaw = 3,    // degrees (the body)
    kEntityPitch = 4,  // degrees, positive looks down
    kEntityVelocityX = 5,  // blocks a tick
    kEntityVelocityY = 6,
    kEntityVelocityZ = 7,
    kEntityHealth = 8,
    kEntityMaxHealth = 9,
    kEntityWidth = 10,   // the hitbox
    kEntityHeight = 11,
    kEntityScale = 12,   // how big the model is drawn
    kEntityAge = 13,     // ticks it has lived
    kEntityLifetime = 14,  // ticks it lives for, -1 for ever
    kEntityGravity = 15,
    kEntityDrag = 16,
    kEntityFlags = 17,  // bit0 on the ground, bit1 in water, bit2 in lava, bit3 dead
    kEntityCount = 18,
};

// What a mod entity shows, for entity_set_model (ModEntityModelKind: nothing, an item, a block state, or the mod's own boxes).
enum EntityModelKindNumber : std::int32_t {
    kEntityModelNone = 0,
    kEntityModelItem = 1,
    kEntityModelBlock = 2,
    kEntityModelCustom = 3,
};

// The flags entity_set_flag takes.
enum EntityFlag : std::int32_t {
    kEntityFlagGlowing = 0,    // the game's glowing outline (kept, nothing draws it yet)
    kEntityFlagNoGravity = 1,
    kEntityFlagNoCollision = 2,
    kEntityFlagPersistent = 3,  // saved with the world
};

// One box of a mod's own model, as entity_model_part takes it: a record in the mod's memory, size first, then these words. The fields are
// ModModelPart's (world/mod_entity.hpp): the game's own model space, 1/16 of a block to the unit, the feet at y = 24.
//    0  i32 size        (80 is the whole of version 2)
//    4  f32 pivotX, 8 pivotY, 12 pivotZ
//   16  f32 rotationX (radians), 20 Y, 24 Z
//   28  f32 originX, 32 Y, 36 Z
//   40  f32 sizeX, 44 Y, 48 Z
//   52  f32 tintR, 56 G, 60 B
//   64  f32 uvU, 68 uvV
//   72  f32 textureSizeU, 76 textureSizeV
inline constexpr std::int32_t kModelPartRecordSize = 80;

// ---- emitters (version 2, the `particles` permission) ---------------------------------------------------------------------------------
// An emitter's spec as emitter_add and emitter_update take it: a record in the mod's memory, size first. Its name (a particle from the game's assets) is the
// calls' own (pointer, length), because a string cannot sit in a fixed record.
//    0  i32 size       (168 is the whole of version 2)
//    4  i32 shape      (EmitterShapeNumber)
//    8  i32 motion     (EmitterMotionNumber)
//   12  i32 anchor     (EmitterAnchorNumber)
//   16  f32 x, 20 y, 24 z            where it is, or the offset from the player's eyes
//   28  f32 axisX, 32 axisY, 36 axisZ
//   40  f32 radius
//   44  f32 length
//   48  f32 halfExtentsX, 52 Y, 56 Z
//   60  f32 velocityX, 64 Y, 68 Z
//   72  f32 rate       (particles a tick)
//   76  f32 speedMin, 80 f32 speedMax
//   84  f32 spread
//   88  f32 lifetimeMin, 92 f32 lifetimeMax
//   96  f32 sizeMin, 100 f32 sizeMax
//  104  i32 colour     (ARGB, as particles_spawn's tint)
//  108  i32 colourEnd  (ARGB)
//  112  f32 alpha
//  116  i32 flags      bit0 fullBright, bit1 collide
//  120  f32 gravity
//  124  f32 drag
//  128  f32 groundDrag
//  132  f32 bounce
//  136  f32 pull
//  140  i32 sizeCurve  (Particle::Curve)
//  144  i32 alphaCurve
//  148  i32 blend      (Particle::Blend)
//  152  i32 facing     (Particle::Facing)
//  156  f32 duration   (seconds; 0 runs until it is removed)
//  160  i32 layer      (-1: the name's own sprites; else a block picture to cut them out of)
inline constexpr std::int32_t kEmitterRecordSize = 164;

// The numbers an emitter's shape, motion and anchor go by (EmitterShape, EmitterMotion and EmitterAnchor, render/particle_emitters.hpp).
enum EmitterShapeNumber : std::int32_t { kEmitterPoint = 0, kEmitterSphere = 1, kEmitterBox = 2, kEmitterLine = 3, kEmitterRing = 4, kEmitterCone = 5 };
enum EmitterMotionNumber : std::int32_t { kMotionOutward = 0, kMotionInward = 1, kMotionUpward = 2, kMotionOrbit = 3, kMotionFixed = 4 };
enum EmitterAnchorNumber : std::int32_t { kAnchorWorld = 0, kAnchorPlayer = 1 };

// The particle curves, blends and facings an emitter's spec names: the numbers of Particle::Curve, Particle::Blend and Particle::Facing
// (render/particle_system.hpp), written here so that a mod and the host agree without sharing a header.
enum ParticleCurveNumber : std::int32_t { kCurveConstant = 0, kCurveLinear = 1, kCurveEase = 2, kCurveFadeInOut = 3 };
enum ParticleBlendNumber : std::int32_t { kBlendAlpha = 0, kBlendAdditive = 1 };
enum ParticleFacingNumber : std::int32_t { kFacingBillboard = 0, kFacingFlat = 1 };

// One line of a mod block's drop table (ModBlockDrop, world/block_behaviours.hpp).
struct ModBlockDrop {
    std::string item;   // "minecraft:diamond" or "examplemod:ruby"
    int min = 1, max = 1;
    float chance = 1.0f;  // 0..1: the chance the entry is there at all; the count is picked evenly between min and max
};

// A block a mod registered, in the shape the block registry already takes for the mods the VM runs (ExtraBlock, world/block_registry.hpp, and what it does with
// itself: ModBlockBehaviour, world/block_behaviours.hpp). The numbers are the record of BlockDefRecord above; the strings and the drop table are the calls that
// follow block_define.
struct ModBlockDef {
    std::string id;  // "examplemod:ruby_block": always namespaced by the mod's own id
    float hardness = 1.0f;
    float resistance = 1.0f;
    int light = 0;
    bool requiresTool = false;
    bool noOcclusion = false;
    std::string sound = "stone";
    // 2
    int toolClass = 0;                 // ModToolClassNumber (0 none, 1 pickaxe, ...): what mines it fastest
    int toolTier = 0;                  // ModToolTierNumber (0 any): the weakest tool that gets drops from it
    int dropKind = 0;                  // ModDropKindNumber (0 itself, 1 nothing, 2 the table)
    int igniteOdds = 0, burnOdds = 0;  // in hundredths (planks are 5 and 20)
    bool flammable = false;
    bool replaceable = false;          // a block placed on it takes its place
    bool collision = true;             // solid to walk into
    bool supportsAttachments = true;   // a torch may stand on it
    bool conductsRedstone = true;      // power runs through it
    int randomTick = 0;                // ModGrowKindNumber (0 none, 1 cane, 2 spread, 3 tree, 4 leaves)
    std::string spreadTo, treeSpecies = "oak";
    bool ticksEveryTick = false;       // a machine: the client calls the mod for each of them every game tick
    int containerSlots = 0;            // 0: it holds nothing
    std::string containerTitle;
    std::vector<ModBlockDrop> drops;   // dropKind == 2
};

// One rule of a tool: what it mines fast and what it gets to drop (ToolRule, world/item_registry.hpp).
struct ModToolRule {
    std::string blocks;          // "#minecraft:mineable/pickaxe" or an item tag: the blocks the rule is about
    bool hasSpeed = false;
    float speed = 1.0f;
    int correctForDrops = -1;    // -1 not stated, 0 false, 1 true
};

// One effect using an item applies (MobEffectSpec, world/item_registry.hpp).
struct ModEffect {
    std::string id;              // "regeneration"
    int duration = 0;            // ticks
    int amplifier = 0;           // 0 is level I
    bool showIcon = true;
    float probability = 1.0f;
};

// An item a mod registered (ExtraItem, world/item_registry.hpp): its model comes from the mod's own assets folder, assets/<modid>/items/<name>.json.
struct ModItemDef {
    std::string id;            // "examplemod:ruby"
    std::string blockId;       // the block it places, when it is a block item (empty otherwise)
    int maxStack = 64;
    int maxDamage = 0;
    int rarity = 0;            // 0 common, 1 uncommon, 2 rare, 3 epic
    bool fireResistant = false;
    // 2
    bool glint = false;
    bool isTool = false;                // and its rules, below
    int toolDamagePerBlock = 1;
    std::vector<ModToolRule> toolRules;
    float attackDamageBonus = 0.0f;
    float attackSpeedBonus = 0.0f;
    bool hasAttackModifiers = false;
    float armor = 0.0f, armorToughness = 0.0f;
    int armorSlot = 0, equipSlot = 0;   // an EquipSlotNumber (0 none, 1 head, 2 chest, 3 legs, 4 feet, 5 body, 6 off hand, 7 main hand, 8 saddle)
    int enchantability = 0;
    int fuelBurnTicks = 0;              // 0: not a fuel
    bool consumable = false;
    float consumeSeconds = 1.6f;
    std::string consumeAnimation = "eat", consumeSound = "entity.generic.eat";
    bool consumeParticles = true;
    bool canAlwaysEat = false;          // the food's own flag
    int foodNutrition = 0;
    float foodSaturation = 0.0f;
    std::vector<ModEffect> consumeEffects;
    std::string useRemainder, repairItems, spawnEntity;
};

// A key bind a mod registered (ModKeyMapping, game/key_mappings.hpp).
struct ModKeyDef {
    std::string name;      // "key.examplemod.scan": the language key of its name, as the game's own keys use
    std::string category;  // "key.categories.misc"
    int defaultKey = 0;    // GLFW key code, 0 for none (the player chooses one)
    bool mouse = false;
};

// A client command a mod registered: "/<modid>:<name> args", answered by the mod's kEventCommand event.
struct ModCommandDef {
    std::string name;   // "scan" (the mod's id is put in front of it)
    std::string usage;  // what the chat suggests, e.g. "<radius>"
    std::string modId;
};

// What a mod's recipes are (ExtraShapedRecipe and the rest of world/recipes.hpp), named the way the mod named them: the id is "<modid>:<result>#<n>",
// which is what the recipe book lists them under. An ingredient is a list of item ids, any one of which the cell takes; an item may also be a tag
// ("#minecraft:planks"), which the table resolves where the recipes are built.
struct ModShapedRecipeDef {
    std::string name;
    std::vector<std::string> pattern;                    // rows of key characters, ' ' for an empty cell
    std::vector<std::pair<char, std::vector<std::string>>> key;
    std::string result;
    int count = 1;
    std::string group;
};

struct ModShapelessRecipeDef {
    std::string name;
    std::vector<std::vector<std::string>> ingredients;
    std::string result;
    int count = 1;
    std::string group;
};

struct ModCookingRecipeDef {
    std::string name;
    int kind = 0;                    // CookingKindNumber
    std::vector<std::string> ingredient;
    std::string result;
    int count = 1;
    int cookingTime = 200;           // ticks
    float experience = 0.0f;
};

struct ModBrewingRecipeDef {
    std::string name;
    std::string inputPotion;         // "water", "awkward", "strength": no namespace, as the potion ids are
    std::vector<std::string> reagent;
    std::string outputPotion;
};

// Everything the loaded mods added to the recipes, gathered per mod.
struct ModRecipes {
    std::vector<ModShapedRecipeDef> shaped;
    std::vector<ModShapelessRecipeDef> shapeless;
    std::vector<ModCookingRecipeDef> cooking;
    std::vector<ModBrewingRecipeDef> brewing;
    [[nodiscard]] bool empty() const { return shaped.empty() && shapeless.empty() && cooking.empty() && brewing.empty(); }
    [[nodiscard]] std::size_t size() const { return shaped.size() + shapeless.size() + cooking.size() + brewing.size(); }
};

// A setting a mod keeps between runs. The values live in <game dir>/config/<modid>.json, which only the host reads and writes.
struct ModConfigValue {
    enum class Kind { Number, Text, Flag };
    Kind kind = Kind::Number;
    double number = 0.0;
    bool flag = false;
    std::string text;
};

// The limits of the sandbox (docs/mods/sandbox.md). They are here, not in the runtime, so that the tests and the Mods screen can name them.
struct SandboxLimits {
    std::uint32_t maxFileBytes = 4u << 20;         // a .wasm bigger than this is refused (wasm3 parses the whole file)
    std::uint32_t maxMemoryPages = 256;            // linear memory: 16 MiB, the most a mod may declare or grow to
    std::uint32_t maxFunctions = 4096;             // functions the module defines (parsing is not free)
    std::uint32_t maxModules = 32;                 // mods loaded at once
    int initBudgetMillis = 50;                     // per call, for kEventInit and kEventWorldLoad
    int eventBudgetMillis = 2;                     // per call, for every other event
    std::size_t maxHudCommands = 256;              // per frame, per mod
    std::size_t maxBlocks = 64, maxItems = 64, maxKeys = 32;  // per mod
    std::size_t maxConfigValueBytes = 4096;        // one setting's text
    // What the new systems let a mod spend (see docs/mods/sandbox.md): one call may not ask for more particles than maxParticlesPerCall, a mod may not ask
    // for more than maxParticlesPerTick in one tick, and the particle engine's own pool (ParticleSystem::kMaxParticles) stays the last word.
    int maxParticlesPerCall = 512;
    int maxParticlesPerTick = 2048;
    std::size_t maxDisplays = 2048;                // displays and mod entities alive at once, per mod
    std::size_t maxBossBars = 16;                  // boss bars per mod
    // All of one mod's entity ticks in one game tick share this budget, so a mod with thousands of entities cannot spend 2 ms on each of them.
    int entityTickBudgetMillis = 4;
    // 2: the content a mod registers. A definition is refused as a whole when any of these is spent, so a mod is told what it could not have rather than
    // given half of it. The strings of one definition are held to kMaxHostString, a recipe's name to 64.
    std::size_t maxRecipes = 256;                  // per mod, of all four kinds together
    std::size_t maxDropsPerBlock = 16;
    std::size_t maxToolRulesPerItem = 8;
    std::size_t maxConsumeEffectsPerItem = 8;
    // 2: what the world, the player, the storage and the entities of one mod may cost in one game tick. A write past these is refused (kErrFull), never
    // half done, and the counters start again with the mod's kEventTick. (One fill is one call of ModWorld::fill: the whole of it counts.)
    int maxWorldWritesPerTick = 32768;             // blocks written (the game's own max_block_modifications, one fill's worth)
    int maxDataWritesPerTick = 64;                 // data_set and data_remove calls
    std::size_t maxDataKeys = 64;                  // keys one mod may keep for a world
    std::size_t maxDataKeyBytes = 64;
    std::size_t maxDataValueBytes = 4096;
    std::size_t maxEntities = 256;                 // real mod entities alive at once, per mod
    int maxEntitySpawnsPerTick = 16;
    std::size_t maxEmitters = 64;                  // emitters running at once, per mod
    int maxEmitterRatePerTick = 2048;              // particles a tick, of all of one mod's emitters together
    int maxPlayerWritesPerTick = 32;               // health, food, teleport, inventory and the rest
};

}  // namespace falcon::wasm
