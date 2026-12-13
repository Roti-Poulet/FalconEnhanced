# The host functions

Everything a mod can do. All of them are imported from the `falcon` module; a module that imports anything else is refused (see [sandbox.md](sandbox.md)). The list is
`hostFunctions()` in `src/mods/wasm/host_functions.cpp` - if it is not there, a mod cannot call it.

## Conventions

- **Every function returns `i32`**, except `player_number`, `entity_number`, `display_number` and `config_get_number`, which return `f32`. A negative value is a status
  ([below](#status-codes)); the rest are values (handles, lengths, counts, flags).
- **A string from the mod** is a pointer and a length into the mod's own linear memory (`ptr`, `len`), not NUL-terminated. The pointer is checked against the module's
  memory before a byte is read; outside it is `-2` and nothing is read.
- **A string to the mod** is written into a buffer the mod passes (`ptr`, `cap`), and the number of bytes written is returned. If it does not fit, the answer is `-4` and
  nothing is written; ask again with a bigger buffer. A 512-byte buffer is enough for every string this API returns today.
- **The signature in brackets** is what the module must declare: `i(i)` is `i32 f(i32)`, `i(iiff)` is `i32 f(i32, i32, f32, f32)`, `f(i)` is `f32 f(i32)`. A module that
  declares one of these with a different type is refused when it is loaded ("function signature mismatch"), never called with the wrong stack.
- **A record** is a small struct the mod writes into its own memory and passes by (`ptr`, `len`): **the first word is how many bytes of it the mod wrote**, and the host
  reads that many, field by field, taking a field it does not get for its default. Fields are therefore only ever appended at the end, and an older, shorter record is
  read for what it carries. A record whose size word is missing, outside the module, or not a size at all is `-2`. The records are `BlockDefRecord`, `ItemDefRecord`,
  the model part's and the emitter's; `include/falcon/mods/wasm/api.hpp` lays every one of them out, offset by offset.

## API versions

This client speaks **version 2**. A manifest's `api_version` may be 1 or 2 (a higher one is refused with a log line, before the module runs). Everything version 1 could
call still works exactly as it did - the same names, the same arguments, the same event numbers - and the version 2 additions are new functions, new numbers after the old
ones (`kEventEntityTick` is 18, after version 1's last event) and the records above. A version 2 mod is refused by a version 1 client, because a definition registered
through a record would silently lose the fields a version 1 client's `register_block` never carried.

**What version 2 added**, group by group (each behind a permission, listed in [sandbox.md](sandbox.md)):

- **Definitions**: a mod's items and blocks carry a real definition now - durability, tool rules (what it mines and how fast), attack and armour values, food and the
  effects it applies, the block it places, what repairs it, what it burns into; and for a block what mines it (tool class and tier), what it drops, whether it is
  flammable, replaceable, able to hold something up, whether it conducts redstone, which random tick it takes, whether it ticks every tick, and whether it holds items.
- **Recipes**: shaped and shapeless crafting, cooking (smelting, blasting, smoking, campfire) and brewing, against the mod's own items and the game's.
- **The world**: a block write, a box fill (five modes, capped), a break, an explosion, spawning a mob or an item, a sound; and the queries - a block state with its
  properties, light, biome, whether a chunk is loaded, the highest solid block, a raycast with its face, a block's facts, the player's eye and look, the dimension.
- **The player**: health, absorption, food, experience, gametype, position, velocity and flags; a `/tp`-style teleport; and the inventory, which answers with what
  could not be placed - and `player_slot_damage`, the wear of what a slot holds.
- **The HUD**: `hud_item`, the icon of an inventory slot drawn by the game's own item renderer, with its wear bar - what an armour HUD is made of.
- **Data**: a small key/value store per mod that is saved inside the world's own save file, per dimension, and cut down to its caps when it is read.
- **Entities**: a mod entity with a hitbox, health, gravity, collision, an optional save, and a model that is none, an item, a block, or a list of boxes with their own
  pictures and tints.
- **Particles**: emitters with a shape, a motion, a rate, speed and lifetime ranges, a colour ramp and an anchor, plus a batched spawn.
- **Events**: entity tick, hurt, attacked and death, and explosions - and a hurt handler can change the blow it is told about.

## Status codes

| Value | Name | What happened |
|---|---|---|
| `0` | `FALCON_OK` | it worked |
| `-1` | `FALCON_E_PERMISSION` | the manifest did not ask for this group of functions |
| `-2` | `FALCON_E_RANGE` | a pointer or length outside the mod's memory, or a string over 1024 bytes |
| `-3` | `FALCON_E_INVALID` | a bad id, name or argument |
| `-4` | `FALCON_E_FULL` | a cap was hit (too many blocks, items, keys, or the buffer is too small) |
| `-5` | `FALCON_E_UNAVAILABLE` | no world is open, or this build has no WebAssembly runtime |
| `-6` | `FALCON_E_BUDGET` | the event's time budget is spent: the call was refused |
| `-7` | `FALCON_E_INTERNAL` | Falcon could not do it |

## The module itself - no permission

| Function | Signature | Returns |
|---|---|---|
| `api_version` | `i()` | the API version of this client (2). Read it in `kEventInit`, whose `a0` is the same number. |
| `has_permission` | `i(i)` | 1 if the manifest granted that permission bit, 0 if not. The bits are in `include/falcon/mods/wasm/api.hpp`: `registry` 1, `hud` 2, `keys` 4, `world` 8, `chat` 16, `events` 32, `storage` 64, `commands` 128, `sound` 256, `particles` 512, `displays` 1024, `overlays` 2048, `player` 4096, `entities` 8192. |
| `log` | `i(iii)` | `level` (0 info, 1 warn, 2 error), `ptr`, `len`. Writes one line to the client's log, prefixed `[mod:<id>]`, with control characters replaced and the text cut at 512 bytes. Returns 0. |

## Registering items and blocks - permission `registry`

| Function | Signature | Returns |
|---|---|---|
| `register_block` | `i(iiffii)` | `id ptr`, `id len`, `hardness` (f32), `resistance` (f32), `light` (0..15), `flags` (bit 0 requires a tool, bit 1 no full cube). Returns a handle (0, 1, ...) or a status. |
| `register_item` | `i(iiiiii)` | `id ptr`, `id len`, `maxStack` (1..64), `maxDamage` (0..100000), `rarity` (0 common, 1 uncommon, 2 rare, 3 epic), `blockHandle` (a handle from `register_block`, or -1). Returns a handle or a status. |

The name a mod passes is **always put in the mod's own namespace**: `"ruby_block"` becomes `examplemod:ruby_block`, and so does `"minecraft:stone"` - a mod cannot take
another namespace's name, and two mods cannot collide. Registering the same name twice is `-3`. Caps: 64 blocks and 64 items per mod.

They land in the same tables the game's own blocks and items are in (the same ones the VM mods' content goes into), so a mod block is a real block: it can be placed,
broken, drops itself as an item and shows up in the creative search tab. Registering happens while the event runs (usually `kEventInit`); what a mod registered is applied
to the game's registries **when a world is opened** - see [hot-reload.md](hot-reload.md). Their models come from the mod's own resource pack: [registry.md](registry.md).

### A whole definition (version 2)

`register_block` and `register_item` carry the handful of numbers a first version needed. A block or an item that does more than that is defined through a **record**
(the convention above) and then filled in by the calls that follow it - the strings and the lists, each with its own pointer and length, so nothing is read as one big
blob of a mod's memory.

| Function | Signature | What it does |
|---|---|---|
| `block_define` | `i(iiii)` | the `BlockDefRecord` (`ptr`, `len`), then the block's name (`ptr`, `len`). Returns its handle, or a status |
| `block_set_text` | `i(iiii)` | `handle`, `which` (0 the sound set `"stone"`, 1 the block a `Spread` random tick turns into, 2 a `Tree` tick's species, 3 the container's title key), `ptr`, `len` |
| `block_add_drop` | `i(iiiiif)` | `handle`, the item's id (`ptr`, `len`), min, max, chance (0..1): one line of the block's drop table (up to 16) |
| `item_define` | `i(iiii)` | the `ItemDefRecord` (`ptr`, `len`), then the item's name (`ptr`, `len`). Returns its handle, or a status |
| `item_set_text` | `i(iiii)` | `handle`, `which` (0 what is left after using it, 1 what repairs it at an anvil, 2 a spawn egg's entity, 3 the eating animation, 4 its sound), `ptr`, `len` |
| `item_add_tool_rule` | `i(iiifi)` | `handle`, the block tag it is about (`ptr`, `len`), speed (`-1`: the rule says nothing about the speed), and 1/0/-1 for "gets drops from them" |
| `item_add_effect` | `i(iiiiiif)` | `handle`, the effect's id (`ptr`, `len`), duration in ticks, amplifier (0 is level I), flags (bit 0 shows its icon), chance (0..1) |

`BlockDefRecord` (48 bytes) and `ItemDefRecord` (80 bytes) are laid out field by field in `include/falcon/mods/wasm/api.hpp`; what they carry is what the game's own
definitions of those things are: hardness and resistance, light, whether a tool is needed, the tool class and the tier that gets drops, the block's drop table, whether it
burns and how easily, whether anything may take its place, whether a torch may stand on it, whether power runs through it, what a random tick does to it (grow, spread,
become a tree, lose its leaves), whether it ticks every game tick, and how many slots it holds; and for an item, its stack size and durability, rarity, whether it burns
in lava, whether it glints, its tool rules, its attack and armour values and where it is worn, what the enchanting table gives it, how long it burns as a fuel, what
eating it does (how long, its food points and saturation, the effects that land with it, what is left after), and what repairs it.

The caps are per mod and are refused as a whole: 64 blocks, 64 items, 16 drops per block, 8 tool rules and 8 effects per item (`SandboxLimits`).

## Recipes - permission `registry`

The four kinds the game has, in the same table the game's own recipes are in (`RecipeManager::extended`): a mod's recipe is a recipe, shown by the recipe book and
crafted by the crafting table or the furnace that reads it. A recipe is made by one call and then filled in, so that every string is checked on its own.

| Function | Signature | What it does |
|---|---|---|
| `recipe_shaped` | `i(iiiii)` | the result's item id (`ptr`, `len`), how many one craft gives, the recipe book's group (`ptr`, `len`, may be empty). Returns its handle |
| `recipe_shaped_row` | `i(iii)` | `handle`, one row of the pattern (`"RR"`, `" R"`, `"RRR"`; a space is an empty cell, at most three rows of three) |
| `recipe_shaped_key` | `i(iiii)` | `handle`, the character (its code), the item id it stands for (`ptr`, `len`) - an item id, or a tag `"#minecraft:planks"` |
| `recipe_shapeless` | `i(iiiii)` | the result's item id, the count, the group. Returns its handle |
| `recipe_shapeless_add` | `i(iii)` | `handle`, one ingredient's item id (at most nine) |
| `recipe_cooking` | `i(iiiiiiif)` | kind (0 smelting, 1 blasting, 2 smoking, 3 campfire), the ingredient (`ptr`, `len`, an item id or a tag), the result (`ptr`, `len`), count, ticks it takes, experience. Returns its handle |
| `recipe_brewing` | `i(iiiiii)` | the input potion ("water", "strength": no namespace), the reagent's item id, the output potion. Returns its handle |

- **A bad name is a status, not a recipe**: an empty result, an empty ingredient, an empty row or a pattern character of a space is `-3`, and nothing is added. Past 256
  recipes per mod it is `-4`.
- A name this game does not have (an item, a tag) is not an error at registration: the recipe is dropped where the table is built, and the client logs how many were.

## The HUD - permission `hud`

The HUD is drawn from `kEventFrame`; what a mod adds is collected for that frame and then forgotten, so draw everything every frame (or call `hud_clear` and draw a part
of it).

| Function | Signature | What it draws |
|---|---|---|
| `hud_clear` | `i()` | removes everything this mod added this frame |
| `hud_text` | `i(iiiiiii)` | `align` (0 left, 1 centred on x, 2 right), `x`, `y`, ARGB colour, `shadow` (0/1), `ptr`, `len` |
| `hud_rect` | `i(iiiii)` | `x0`, `y0`, `x1`, `y1`, ARGB colour |
| `hud_gradient` | `i(iiiiii)` | `x0`, `y0`, `x1`, `y1`, ARGB colour at the top, ARGB colour at the bottom |
| `hud_sprite` | `i(iiiiii)` | `x`, `y`, width, height, `ptr`, `len`: a resource location such as `"minecraft:textures/gui/sprites/hud/heart/full.png"` or `"examplemod:textures/gui/icon.png"` |
| `hud_size` | `i(ii)` | `ptr`, `cap`: writes the width and the height of the screen, as two `i32`, **in GUI units** — the same space `hud_rect`, `hud_item` and the rest take. Answers `8`. A mod needs it to place something against the edge or beside the hotbar, which is centred, so where it sits depends on the width. |
| `hud_item` | `i(iiiii)` | `slot`, `align` (as `hud_text`), `x`, `y`, `shadow` (the count's, 0/1): what that inventory slot holds, drawn the way the game's own slot draws it - the icon, the wear bar of a worn item and the count of more than one, in the game's 16 x 16 box. `-3` for a slot the inventory does not have, nothing drawn for an empty one |

`hud_item` is the one that makes an armour HUD possible: `player_slot_damage` answers how worn each piece is (below), and `hud_item(36, 0, 10, 10, 1)` draws the
boots' icon at the top left of the screen, from the same `ItemIcons` pictures the hotbar and the inventory draw, so the mod's armour HUD is pixel-for-pixel the
game's own slots. It needs only `hud`: it draws what the HUD already shows and answers no item id - a mod that wants to know what it is drawing reads
`player_slot` (`player`).

Coordinates are GUI units (the same as every screen: 427x240 at GUI scale 2 on an 854x480 window). A picture that is not there is asked for once and then skipped.
[hud-and-keys.md](hud-and-keys.md) has the details and the pitfalls.

## Particles - permission `particles`

The game's own particle engine, by name: the same bursts the game itself throws (`flame`, `smoke`, `end_rod`, `crit`, `portal`, ... - every name of the game's
`particles/*.json`).

| Function | Signature | What it does |
|---|---|---|
| `particles_spawn` | `i(iiffffffiffffii)` | `name ptr`, `name len`, `x`, `y`, `z` (blocks), `vx`, `vy`, `vz` (blocks a tick), `count`, `spread` (+/- blocks round the point), `speed` (+/- blocks a tick on top of the velocity), `lifetime` (seconds), `size` (blocks across), `colour` (ARGB; the alpha is not used), `flags` (bit 0: drawn at full brightness). Returns how many were given a place, or a status. |

- **A burst is refused as a whole, not cut down**: more than 512 particles in one call (`SandboxLimits::maxParticlesPerCall`) or more than 2048 in one tick
  (`maxParticlesPerTick`) is `FALCON_E_FULL`. A mod that wants a vortex asks for a few hundred every tick.
- A name the game's assets have no sprites for places nothing and answers `0` (not an error: the assets a player has are their own).
- The engine's own pool is 16384 particles; past it the oldest are dropped, so a mod cannot fill the client's memory with them.
- The light comes from the world: a particle is lit by the block it is in unless `flags` asks for full brightness. A burst needs an open world (`FALCON_E_UNAVAILABLE`).

## Displays - permission `displays`

A **display** is an entity that draws nothing of itself: a block state, an item, or a component of text at a matrix - or Falcon's own generic entity, which the mod
moves itself. They are cheap (a mod may hold two thousand of them) and need no ticking. Every display a mod summons is that mod's: only it can change, move or
remove it, by the id it was given, and switching the mod off (or reloading it) takes all of them away. **Nothing is saved with the world**: a mod that wants its
displays back summons them again from `kEventWorldLoad`.

| Function | Signature | What it does |
|---|---|---|
| `display_spawn_block` | `i(iifff)` | `block id ptr`, `len`, `x`, `y`, `z` -> the display's id (always > 0) or a status (`FALCON_E_INVALID` for a block the game does not have) |
| `display_spawn_item` | `i(iifff)` | the same, for an item id (held the way the game holds an item in a frame) |
| `display_spawn_text` | `i(iifff)` | the same, and the name **is** the text (`\n` starts a new line) |
| `display_spawn_mod` | `i(ifff)` | `tag` (a number of the mod's own, given back to it in `kEventModEntityTick`), `x`, `y`, `z` |
| `display_set_transform` | `i(iffffffffffi)` | `id`, translation `x y z`, the **left rotation as a quaternion `x y z w`**, scale `x y z`, and the ticks the change is eased over (0: at once) |
| `display_set_right_rotation` | `i(iffff)` | `id`, the right rotation as a quaternion `x y z w` |
| `display_set_model` | `i(iiiiff)` | `id`, model (0 nothing, 1 an item, 2 a block), `name ptr`, `len` (an item or block id), scale, yaw in degrees - what a **mod entity** shows and how |
| `display_set_billboard` | `i(ii)` | `id`, 0 fixed, 1 vertical, 2 horizontal, 3 centred on the camera (the hologram look) - a text display's own turn |
| `display_set_text` | `i(iii)` | `id`, `text ptr`, `len` |
| `display_set_text_style` | `i(iiiii)` | `id`, background (ARGB), opacity (0..255), line width in pixels, flags (bit 0 a drop shadow, bit 1 drawn through blocks) |
| `display_set_brightness` | `i(ii)` | `id`, -1 for the light where it stands, or the packed light `(block << 4) + sky` (0..15 each) |
| `display_move` | `i(ifff)` | `id`, `x`, `y`, `z`: where it stands (the next tick is drawn sliding to it) |
| `display_remove` | `i(i)` | `id` (only a display this mod made) |
| `display_clear` | `i()` | removes every display this mod made; returns how many |
| `display_number` | `f(ii)` | `id`, `which`: 0 x, 1 y, 2 z, 3 a mod entity's yaw, 4 its scale (0 for an id that is not this mod's) |

- **The transformation** is the game's own: `translate * leftRotation * scale * rightRotation` (Display.Transformation). A rotation is a **quaternion**
  `(x, y, z, w)`, as the game's data authors it - `(0, 0, 0, 1)` is no rotation, and a quarter turn about y is `(0, 0.3827, 0, 0.9239)`. The left rotation and the
  scale share one call because that is the pair a mod animates; the right rotation is the rare one and has a call of its own.
- **A mod entity** (`display_spawn_mod`) is Falcon's own generic entity: a model (an item or a block, or nothing), a scale, a yaw, and its own tick. The mod hears
  that tick as `kEventModEntityTick` (`a0` the id, `a1` the tag it gave it) and moves the entity from there - the event, not a callback: see
  [events.md](events.md).
- Caps: 2048 displays per mod. An id is the world's own: after the world is closed and opened again the list is empty and `display_number` answers 0.

## The world - permission `world`

| Function | Signature | What it does |
|---|---|---|
| `world_open` | `i()` | 1 while a world is open (always 0 in the menus) |
| `world_block` | `i(iiiii)` | `x`, `y`, `z`, `ptr`, `cap`: writes the block's id ("minecraft:stone") into the buffer, returns its length, or `-5` if there is no world |
| `world_block_state` | `i(iiiii)` | the same, with the state's properties: `"minecraft:oak_stairs[facing=east,half=top]"` |
| `world_set_block` | `i(iiiii)` | `x`, `y`, `z`, `ptr`, `len`: places that block (as if it had been set with a command: the neighbours react, sand falls). `-3` for a block id the game does not know |
| `world_fill` | `i(iiiiiiiiiii)` | the two corners, the block (`ptr`, `len`), the mode (0 replace, 1 keep, 2 outline, 3 hollow, 4 destroy), the filter (`ptr`, `len`, empty for any). Returns how many blocks it changed |
| `world_break_block` | `i(iii)` | `x`, `y`, `z`: broken the way the player breaks one - it sounds, it throws its particles, and it drops what a bare hand gets of it |
| `world_explode` | `i(ffffi)` | `x`, `y`, `z`, power (a TNT is 4), fire (0/1). Returns how many blocks it destroyed |
| `world_spawn_mob` | `i(iifff)` | the mob's type (`"zombie"`, `"minecraft:pig"`), `x`, `y`, `z`: as `/summon` makes one. Returns its id, or `-3` for a species this world has not |
| `world_spawn_item` | `i(iiifff)` | `ptr`, `len` (an item id), `count` (1..64), `x`, `y`, `z`: drops an item there |
| `world_time` | `i()` | the world's clock in ticks (the day is 24000) |
| `world_text` | `i(iii)` | `which` (0 the dimension, 1 the world's name, 2 the player's name, 3 the player's uuid), `ptr`, `cap` |
| `world_light` | `i(iii)` | `x`, `y`, `z` -> the two lights of the cell as one number: the sky's in bits 8-11, the blocks' in bits 0-3 |
| `world_biome` | `i(iiiii)` | `x`, `y`, `z`, `ptr`, `cap`: writes the biome's id, returns its length |
| `world_chunk_loaded` | `i(ii)` | `x`, `z` (blocks) -> 1 if that column is in memory |
| `world_top` | `i(ii)` | `x`, `z` -> the highest block of the column that is not air (below the world for a column of nothing) |
| `world_raycast` | `i(fffffffiii)` | the origin (x, y, z), the direction, how far to look, then a buffer for eight numbers (`x`, `y`, `z`, the face that was hit, the distance, and the cell a block would be placed in) and a buffer for the block's id. Returns 1 when it met something, 0 when it did not |
| `world_dimension_loaded` | `i(i)` | 0 the Overworld, 1 the Nether, 2 the End -> 1 if that dimension is the one in memory |

- Every write goes through the system the game itself uses (`ModWorld`, the world façade): the neighbours, the water, the redstone, the falling blocks, the loot and the
  mesh all hear of it. On a server's world every write is `-5` and every query answers what the client has.
- A mod's own writes are **silent**: `kEventBlockPlaced` and `kEventBlockBroken` are delivered to the mods for what the player (or the game) did, never for what a mod
  did - the same rule as version 1, and the reason a fill of 32768 blocks is one call and not 32768 events. A bang is the exception, because it is one event:
  `kEventExplosion` goes to every mod that asked for `events`, whatever set it off.
- **Nothing is written for a cell that cannot be** (a chunk that is not loaded, above or below the build height): the answer is `-5` and the world is untouched.
- **The caps are refused whole**: a fill over 32768 blocks, an explosion over a power of 16 (four TNT), a ray over 64 blocks. A mod also has one allowance of block
  writes per game tick (`SandboxLimits::maxWorldWritesPerTick`, 32768): a call that would go past it is `-4`.

## The player - permission `player`

| Function | Signature | What it does |
|---|---|---|
| `player_number` | `f(i)` | `which`: 0 x, 1 y, 2 z, 3 the body's y (the feet), 4 yaw, 5 pitch, 6 health, 7 food; then 8 max health, 9 absorption, 10 saturation, 11 experience level, 12 the progress to the next level, 13 the game type, 14-16 the velocity, 17 the dimension, 18 the selected slot, 19 the flags (bit 0 on the ground, 1 in water, 2 flying, 3 sneaking, 4 sprinting, 5 dead) |
| `player_set_number` | `i(iif)` | `which` (6 health, 7 food, 10 saturation, 13 the game type, 18 the selected slot), the value |
| `player_add_experience` | `i(i)` | points: the bar, the level and what is worn with mending (only ever adds) |
| `player_teleport` | `i(fffffi)` | `x`, `y`, `z`, yaw, pitch, and whether to turn the view (0 keeps it). The loading screen holds until the chunks are there |
| `player_set_velocity` | `i(fff)` | blocks a tick |
| `player_slot` | `i(iiii)` | a slot (0-8 the hotbar, 9-35 the rest, 36-39 the four worn, 40 the off hand), a buffer for the count, a buffer for the item's id. Returns 1 for a slot with something in it, 0 for an empty one, `-3` for a slot that is not there |
| `player_slot_damage` | `i(ii)` | a slot, and `which`: 0 its wear, 1 the item's maximum wear (0 for an item that cannot be damaged). Answers the number, `-3` for a slot that is not there. An empty slot answers 0 for both, so the armour slots can be walked without asking `player_slot` first |
| `player_count` | `i(ii)` | `ptr`, `len` (an item id) -> how many the inventory holds |
| `player_give` | `i(iii)` | `ptr`, `len`, count -> how many went in (past the space in the inventory, the rest is not given) |
| `player_take` | `i(iii)` | `ptr`, `len`, count -> how many were taken |
| `player_set_slot` | `i(iiii)` | the slot, the item's id (`ptr`, `len`; empty empties the slot), the count |

Every write goes through the game's own rules (`ModPlayer`): `hurt` and the heal for health (the absorption hearts and a resistance effect first, the death screen at
nothing), `addExperience`, the inventory, the loading screen of a teleport. A creative or spectator player is not hurt, a dead one is not healed. **A world a server owns
is never written**: there the player is the server's, and every write answers `-5`.

## What a mod keeps in the world - permission `storage`

Not its settings (those are `config_*`, kept in a file); this is the data that goes **with the world**: saved in it, one store per dimension, and gone when the player
starts a new world. A mod may keep 64 keys of up to 64 bytes each, each value up to 4096 bytes.

| Function | Signature | What it does |
|---|---|---|
| `data_set` | `i(iiii)` | key (`ptr`, `len`), value (`ptr`, `len`) -> 0, `-3` for an empty key or a value too big, `-4` past 64 keys |
| `data_get` | `i(iiii)` | key (`ptr`, `len`), a buffer (`ptr`, `cap`) -> the length written, or `-3` when this mod has no such key |
| `data_remove` | `i(ii)` | key -> 1 if there was one, 0 if not |
| `data_keys` | `i(iii)` | `index`, `ptr`, `cap` -> the length of the key at that index, or `-3` past the last one (that is how a mod walks them) |
| `data_count` | `i()` | how many keys this mod has in this world |

## The mod's own entities - permission `entities`

A **mod entity** is a real entity: a hitbox, health, gravity, the blocks in its way, the player's blow and its own death - unlike a display, which is a model the mod
moves. It is saved with the world when it asks to be, and it shows nothing, an item, a block state, or a model of the mod's own boxes.

| Function | Signature | What it does |
|---|---|---|
| `entity_spawn` | `i(iiifffi)` | what it is called (`ptr`, `len`), `x`, `y`, `z`, and a tag of the mod's own -> its id (always > 0) or a status |
| `entity_set_model` | `i(iiii)` | `id`, 0 nothing, 1 an item, 2 a block, 3 the mod's own boxes; for 1 and 2 the item or block id (`ptr`, `len`) |
| `entity_set_text` | `i(iiii)` | `id`, 0 to rename what it is called, 1 for the picture of its own model (`"examplemod:textures/entity/blob.png"`), `ptr`, `len` |
| `entity_model_part` | `i(iiii)` | `id`, the part's index, and a record of its box (`ptr`, `len`): the pivot, the rotation in radians, the origin and the size in 1/16 of a block, the tint, where its net starts on the picture, and the picture's size |
| `entity_model_clear` | `i(i)` | `id`: every box of its model |
| `entity_number` | `f(ii)` | `id`, `which`: 0-2 x, y, z, 3 yaw, 4 pitch, 5-7 velocity, 8 health, 9 max health, 10 width, 11 height, 12 scale, 13 age, 14 lifetime, 15 gravity, 16 drag, 17 flags (bit 0 on the ground, 1 in water, 2 in lava, 3 dead) |
| `entity_set_number` | `i(iif)` | `id`, `which`, the value (the position is `entity_move`, the age is the world's) |
| `entity_set_flag` | `i(iii)` | `id`, 0 glowing, 1 no gravity, 2 no collision, 3 saved with the world; 0/1 |
| `entity_move` | `i(ifff)` | `id`, `x`, `y`, `z`: where it is put (a teleport, not a slide) |
| `entity_hurt` | `i(ifi)` | `id`, damage, the source (0 generic, 1 the player, 2 a fall, 3 lava, 4 the void) -> 1 if the blow counted |
| `entity_remove` | `i(i)` | `id` |
| `entity_clear` | `i()` | every entity this mod spawned; returns how many |
| `entity_incoming_damage` | `i(f)` | how much of the blow now landing gets through, called from `kEventEntityHurt` or `kEventEntityAttacked` |

- An entity a mod spawned is **that mod's**: its id belongs to it, and another mod's id is `-3`. Switching the mod off takes its entities with it (one it asked to be
  saved comes back with the world, as the save kept it).
- Caps: 256 entities alive at once and 16 spawns in one game tick per mod.
- The entity's own events are `kEventEntityTick` (its step, before the physics), `kEventEntityHurt`, `kEventEntityAttacked` (the player's blow) and
  `kEventEntityDeath`: [events.md](events.md) has what each of them carries. A mod moves its entity from the tick, exactly as it moves a display.

## Emitters - permission `particles`

An emitter is a place that keeps putting particles out, one tick after another - a vortex, a beam, a column of smoke - instead of one burst. It costs one record and one
pass of arithmetic a tick, and the mod never sees a particle.

| Function | Signature | What it does |
|---|---|---|
| `emitter_add` | `i(iiii)` | the particle's name (`ptr`, `len`), the spec's record (`ptr`, `len`) -> its id (never 0) |
| `emitter_update` | `i(iiiii)` | `id`, the name, the record: what it does from now on |
| `emitter_move` | `i(ifff)` | `id`, `x`, `y`, `z` |
| `emitter_remove` | `i(i)` | `id` (the particles it already made live on) |
| `emitter_clear` | `i()` | every emitter this mod made; returns how many |

The spec's record carries the shape (0 point, 1 sphere, 2 box, 3 line, 4 ring, 5 cone), the motion (0 outward, 1 inward, 2 upward, 3 orbit, 4 fixed), the anchor
(0 the world, 1 the player's eyes), where it is, the axis, the size of the shape, the rate in particles a tick, their speed, spread, lifetime and size, the tint at the
start and at the end, the physics each of them gets (gravity, drag, bounce, the pull towards the emitter), the curves of its size and its opacity, the blend, the facing,
and how long it runs for. `include/falcon/mods/wasm/api.hpp` lays it out word by word.

- Up to 64 emitters per mod, and 2048 particles a tick of all of them together.
- A name the client's assets have no sprites for puts nothing out (the emitter still runs, and the pool has room for the next one).


## Chat, commands and sounds

| Function | Signature | Permission | What it does |
|---|---|---|---|
| `chat_send` | `i(ii)` | `chat` | puts a line in the player's own chat (cut at 256 bytes). On a server the line is local: it is not sent to the server. |
| `command_register` | `i(iiii)` | `commands` | `name ptr`, `name len`, `usage ptr`, `usage len`: a client command, run as `/<modid>:<name> <args>`. Its event carries the arguments. Up to 32 per mod. |
| `sound_play` | `i(iiff)` | `sound` | `ptr`, `len` (a sound event from `sounds.json`, e.g. `"ui.button.click"`), volume (0..4), pitch (0.5..2). It is a UI sound: not placed in the world. |

## Titles, the action bar and the boss bars - permission `overlays`

What the game's own `Gui` draws over the HUD, which a mod (and a server) may put there too: the big title and subtitle, the one line above the hotbar, and the
boss bars at the top ([hud-and-keys.md](hud-and-keys.md) has what they look like).

| Function | Signature | What it does |
|---|---|---|
| `title_show` | `i(iiiiiii)` | `title ptr`, `title len`, `subtitle ptr`, `subtitle len`, fade in, stay, fade out (ticks; the game's own are 10, 70 and 20) |
| `title_times` | `i(iii)` | the fade in, stay and fade out of the title **this mod** put up, without showing it again (`FALCON_E_INVALID` when the title on screen is another mod's) |
| `title_clear` | `i(i)` | 1: take it away at once; 0: let it fade out (what a server's `ClearTitlesPacket(false)` does) |
| `action_bar_set` | `i(ii)` | `text ptr`, `len`: one line just above the hotbar, shown for three seconds |
| `action_bar_clear` | `i()` | |
| `bossbar_add` | `i(iiiifii)` | `id ptr`, `id len`, `name ptr`, `name len` (what the bar says), progress (0..1), colour (0..6), style (0..4) |
| `bossbar_progress` | `i(iif)` | `id ptr`, `id len`, progress (0..1) |
| `bossbar_name` | `i(iiii)` | `id ptr`, `id len`, `name ptr`, `name len` |
| `bossbar_style` | `i(iiii)` | `id ptr`, `id len`, colour (0..6), style (0..4) |
| `bossbar_remove` | `i(ii)` | `id ptr`, `id len` |
| `bossbar_clear` | `i()` | every bar this mod put up; returns how many |
| `bossbar_color_from_name` | `i(ii)` | `name ptr`, `len` -> 0 pink, 1 blue, 2 red, 3 green, 4 yellow, 5 purple, 6 white, or `FALCON_E_INVALID` |
| `bossbar_style_from_name` | `i(ii)` | `name ptr`, `len` -> 0 `progress`, 1 `notched_6`, 2 `notched_10`, 3 `notched_12`, 4 `notched_20`, or `FALCON_E_INVALID` |

- **Namespaced by the mod, everywhere.** A boss bar's id is `<modid>:<the id the mod asked for>`, so two mods' bars called `"health"` are two bars and neither can
  remove the other's. Up to 16 bars per mod. The colours and styles are the game's own (`BossBarColor` / `BossBarStyle`): a mod may pass the number, or the name
  converted once with the two `_from_name` functions.
- **The title and the action bar are one each**, as in the game: the mod that showed one is its owner, `title_times` and `title_clear` apply only to the owner's,
  and another mod showing one takes it over.
- A title and an action bar line that a mod showed are taken away when the mod is switched off; its boss bars go with it too.

## Settings - permission `storage`

A mod's settings live in `<game dir>/config/<modid>.json`, written by Falcon and never by the mod. Values are numbers, flags and short strings; there are no files,
no paths and no reading of anything else. A mod's on/off flag is in the same file.

| Function | Signature | What it does |
|---|---|---|
| `config_set_number` | `i(iif)` | `key ptr`, `key len`, value (f32) |
| `config_set_flag` | `i(iii)` | `key ptr`, `key len`, 0/1 |
| `config_set_text` | `i(iiii)` | `key ptr`, `key len`, `text ptr`, `text len` (at most 4096 bytes) |
| `config_get_number` | `f(ii)` | `key ptr`, `key len` -> the value, 0 when it is not set |
| `config_get_flag` | `i(ii)` | `key ptr`, `key len` -> 0/1 |
| `config_get_text` | `i(iiii)` | `key ptr`, `key len`, `ptr`, `cap` -> the length written |

Keys are at most 64 bytes. A setting is written to the file as soon as it is set.

## The event being delivered - no permission

While a mod's `falcon_on_event` runs, the details of that event can be read:

| Function | Signature | What it does |
|---|---|---|
| `event_number` | `i(i)` | 0 x, 1 y, 2 z, 3 amount (damage in hundredths of a heart, or a count), 4 age, 5 an explosion's power (hundredths), 6 what hurt or killed an entity (0 generic, 1 the player, 2 a fall, 3 lava, 4 the void), 7 an entity's tag. 0 when the event has no such number. |
| `event_string` | `i(iii)` | 0 the text (a chat line, or a command's arguments), 1 who said it, 2 a block id, 3 an item id, 4 a detail (a dimension's or a screen's name), 5 what a mod calls its own entity; then `ptr`, `cap`. Returns the length written. |

[events.md](events.md) says which of them each event sets.
