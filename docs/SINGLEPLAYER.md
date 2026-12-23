# Singleplayer: worlds, play, items and inventory

The screens and systems of a singleplayer world. The world itself (terrain, mobs, the Nether and the End) is in [GAMEPLAY.md](GAMEPLAY.md).

## Singleplayer

Singleplayer opens the game's "Select World" screen. It lists the worlds in `<game dir>/saves`
(any folder with a `level.dat` and a `session.lock`, like the game), newest first, each with its
`icon.png` (or the default picture), name, "folder (date)" and the info line built exactly as the
game does it (game mode, commands, experimental, version; red for locked, incompatible or newer-
version worlds; red "Failed to load world summary" for a damaged `level.dat`). The folder is read
on a background thread ("Loading World List" until it is done). `level.dat` is parsed with a small
gzip + NBT reader. Search filters by name or folder, the buttons enable and disable by world like
the game's, and Up/Down/Enter, double-click and the icon's join arrow all work.

- **Delete** really deletes the folder after the game's confirmation dialog; only a real folder
  directly inside `saves/` can be removed.
- **Create New World** opens the 26.3 screen with its Game, World and More tabs (below). With no worlds
  at all, Singleplayer goes straight to it, and Cancel there leaves for the title screen, like the game.
- **Play Selected World** opens the world (see "Playing a world" below). **Edit and Re-Create** are not built yet: pressing them
  logs a line.

## Create New World

Layout, strings, tooltips and the rules of the buttons follow the 26.3 screen (read from the game's
classes): a tab bar with the open-frame selected tab; **Game** (World Name, Game Mode Survival /
Hardcore / Creative, Difficulty, Allow Cheats; Hardcore forces Hard, no cheats and no bonus chest, and
Creative turns cheats on until you touch the button); **World** (World Type, Customize, Seed, Generate
Structures, Bonus Chest); **More** (Game Rules, Experiments and Data Packs, shown locked). Ctrl+Tab and
Ctrl+1..3 switch tabs, Enter creates. The world's folder is the game's own rule: the trimmed name made
safe for the file system, `New World (1)`, `New World (2)`, ... when taken, and the Seed box means what
it does in the game (blank = random, a number, or the Java hash of the text).

**What "Create New World" does:** it writes `<game dir>/saves/<folder>/level.dat` (gzip NBT: name, game
mode, difficulty, cheats, seed, structures, bonus chest, version 26.4 / 5136) and `session.lock`, so the
world shows up in the list with the right info line; playing it then generates its terrain and saves the world
(see "Playing a world"). Customize (the Superflat and Single Biome editors) and the Alt-key "Debug Mode" world
type are not built yet.

## Playing a world

Play Selected World (button, double-click or Enter) opens the world in a window of its own 3D view: you spawn on the
surface, and the mouse looks around. Movement uses **your key bindings** (Key Binds): walk, jump, sneak (it never
walks you off an edge), sprint, swim, and in a creative world double-tap Jump to fly (Jump rises, Sneak descends, touching the
ground ends it). Attack breaks the block you look at (an outline shows which), Use places the block of the held item (and uses it
up outside creative), Pick Block copies the one you look at, the number keys or the wheel pick a hotbar slot, the Inventory key (E)
opens the inventory (see "Items and inventory"), and F3 shows the debug screen: on the left the game (fps, CPU and GPU time, position,
chunks, drawing and memory use), on the right, as in the game, the PC (processor and its thread count, Windows version, the RAM in the PC and
how much of it is free), the screen and the graphics card (its name, its video memory, the OpenGL version) and the block you look at with its
properties. In survival and adventure the hotbar has the hearts above its left half, the food above its right half and the experience strip
between them, laid out as the game's `Hud` does (the numbers are in `tests/test_client.cpp`, `test_survival_hud`); in creative and spectator
they are not drawn. Escape opens the Game Menu (Back to Game, Options, Save and Quit to
Title; Advancements, Statistics and World Options are there too, see docs/GAMEPLAY.md). FOV, Render Distance, Mouse Sensitivity, Invert Mouse, VSync
and Max Framerate act live. Losing the keyboard focus opens the Game Menu, and an unfocused Falcon is held to 20 fps, so a game
running next to it keeps the machine.

**It is a first, small singleplayer, and what it is not matters:**

- **The terrain is the game's own generator, but only its first half.** Default, Amplified, Large Biomes and Single Biome worlds are
  made by a port of the Overworld generator that reads the game's worldgen data at runtime (noise, density functions, aquifers, ore
  veins, bedrock and deepslate, the surface rules, the 67 biomes). It was checked against the real game's own output for seed 12345:
  every block of 39 reference chunks (3.8 million blocks each) matches, so **the seed gives the same land, sea, rivers, mountains,
  badlands and deserts as Minecraft**, except in 18 columns where two biomes tie exactly. **Not built yet:** the game's own placed
  features (the exact trees, flowers, dripstone and the rest) and structures. The classic caves and canyons are there (following the game's carver behaviour with its own random numbers, but not yet checked against what the real game cuts for a seed, and what fills them is simplified) and so are the ores and the blobs of other rock (the game's veins, counts, sizes and heights, but NOT its random numbers: a seed does not give its exact ore positions); see `worldgen/underground.hpp`. On top of the exact
  terrain Falcon adds **its own approximation** of the plants: the trees each biome grows (oak, birch, spruce, acacia, jungle, cherry,
  dark oak), grass, ferns, flowers, cacti, dead bushes, seagrass and kelp, and snow and ice in the cold biomes. These follow the
  game's biomes but are NOT the game's trees: a seed does not give the game's exact forests. They are laid down the way the game's
  own features are, though: in patches scattered around one spot, with flowers and tall grass behind a chance per chunk (the game's
  rarity filter: its plains flowers are 1 chunk in 32), so most chunks have none and the ones that do have a clump.
  Superflat worlds are exact (bedrock, 2
  dirt, grass). Chunks take about 5 ms each on the 3 worker threads. A world made by Minecraft keeps its blocks in region files that
  Falcon cannot read: Play asks first, and then opens a generated world with the same seed (its terrain matches; its caves, trees
  and anything you built are missing; nothing in its folder is changed).
- **Light is the game's own**: sky light (full straight down, a level less per block sideways) and block light (torches, lava,
  glowstone ...), flood-filled per chunk on the worker threads and redone when you break or place a block; the light map is the
  game's own shader (`shaders/core/lightmap.fsh`, read out of the assets) with the values the overworld has by day: white sky light,
  block light tinted `#FFD88C` at factor 1.4, and the game's "notGamma" curve mixed in by the Brightness option. **Smooth Lighting**
  (Video Settings) turns the per-corner light and ambient occlusion on and off, re-meshing the world; off gives flat per-face light.
  It applies to every model, not only plain cubes (grass blocks, stairs, slabs and fences are models), following the game's
  `BlockModelLighter`: a quad on the block's boundary is lit from the cell in front of it, a quad inside the block (a slab's top) from
  the block's own cell, and models that say `"ambientocclusion": false` (plants, crops, doors, ladders, levers, lily pads ... 151 of
  them) are lit flat, as the game does.
  The corner shading is the game's own rule too: any neighbour whose collision shape is a full block (leaves, glass and ice as well
  as stone) darkens a corner by a fifth, and the diagonal cell only counts when the corner is open to it (the cell one step further
  out beside either side is light-permeable). `Falcon --audit-lighting` meshes every block beside stone pillars with Smooth Lighting
  on and off and lists any block that should vary but does not (none: 473 blocks are smooth, 282 are flat because their model says
  `"ambientocclusion": false`).
  The sky follows the day and the night (the game's own timelines, read from its data: sun, moon and its phases, stars, sunrise and sunset glow, the fog and the light of the sky); not built: the exact transparency rules for stairs and slabs (their light uses
  full blocks' rules).
- **What you aim at is the block's outline, not its cell**: the cursor, the breaking and placing and the black outline all use the
  game's per-state outline shapes (read from `gameplay-facts.json`, kept in `falcon_cache/outlines.cache`), so a torch is a thin post
  you can aim past, a slab half a block, a fence its posts and rails, and flowers are aimed where they are drawn (shifted). Walking
  through a torch was already right (collision shapes are separate).
- **Light you carry**: holding a block that gives light (a torch 14, a lantern 15, glowstone 15, a redstone torch 7 ...) lights the
  blocks round you while you hold it. It is flooded out of the block you stand in like block light (a level less a block, stopped by
  walls, dimmed by water and leaves) into a 32 x 32 x 32 volume that the world shader reads, so no chunk is re-lit as you walk; the
  hand and the held item are lit by it too. The world shader now works out the light colour per pixel from interpolated light levels,
  as the game's light map does.
- **Leaves, plants and distant textures follow the game's mip maps**: each block texture's `.png.mcmeta` says how its smaller levels
  are made (`dark_cutout` for leaves, `strict_cutout` for flowers, `mean` for glass; none: cutout if it has transparent texels, else
  mean) and `MipmapGenerator` is ported, so the average is taken in linear light, the holes of leaves are darkened and keep their size
  at a distance (the alpha of every level is scaled to the share of the picture that passes the alpha test), and transparent texels
  get the colour of their neighbours first. Cutout blocks are discarded below half alpha (the game's threshold for terrain). Fancy
  leaves draw every face, as the game's do; Fast (See-Through Leaves off) draws them solid and hides the faces between leaves.
- **Water flows** (`FluidSimulator`, a port of `FlowingFluid`): a source spreads one ring every 5 ticks, losing a level of height each
  (7 blocks), falls through air and plants, runs for the nearest drop, makes a new source where two meet over something solid, and dries
  up when its source goes; it washes away flowers and torches and stops at solid blocks. It wakes when a block next to it is placed
  or broken. A player in flowing water is carried by the current (`FlowingFluid.getFlow` and the 0.014 push). Under water the sky is
  gone and the world fades into the biome's water fog (-8 to 96 blocks, 24 at first: your eyes get used to it over 30 seconds, and the
  fog brightens from the dark `0x050533` to a vivid blue). Not built: lava (it does not flow or mix with water), waterlogging by
  flowing water, water buckets, bubbles, drowning, and the splash and swim sounds.
- **Plants stand on something** (`BlockSupport`, from the game's class and tag files): flowers, grass, ferns, saplings and berry bushes need a
  block of the tag `supports_vegetation` under them (dirt, grass, podzol, farmland ...), crops `supports_crops` (farmland), dead bushes
  `supports_dry_vegetation` (sand, terracotta, dirt). A block with a `half` of lower and upper (tall grass, large ferns, sunflowers, lilacs,
  roses, peonies, tall seagrass, doors) is two blocks: placing it puts both halves down (and needs room for the top), and when either
  half goes the other goes with it. Every block next to a change checks that it can still stand, so a plant whose ground you broke
  pops off, and that tells its neighbours in turn (a tall plant over a broken block loses both halves). Nothing drops from a plant
  that pops off, as in the game.
- **Plants are lit like the game's**: 26.3's plant models (short and tall grass, ferns, flowers, saplings, crops: 333 model elements)
  say `"shade_direction_override": "up"`, which replaced the old `"shade": false`: their quads get the brightness of an up face (full)
  from every side. They were being shaded by whichever way their diagonal planes happened to face, which made them darker and uneven.
- **F3 chords and the game mode switcher.** F3 shows or hides the debug screen when it is *let go*, unless a chord was used while it was
  down (as the game does). F3 + F4 opens the game's `GameModeSwitcherScreen` (read from its code and sprites): four slots, Creative,
  Survival, Adventure and Spectator, with the mode's name above and "F4 Next" below; F4 goes to the next one, the mouse picks a slot,
  and letting go of F3 switches and closes it (Escape closes without switching). It opens on the previous mode, or Survival from Creative.
  F3 + N toggles Spectator and the mode before it, F3 + H advanced tooltips. Like the game, changing the mode needs cheats on in the
  world (Create New World: Allow Cheats; a Creative world has them); without them the chat says "Unable to open game mode switcher; no
  permission". A mode change really changes the game: Creative gives infinite materials and flight, Survival and Adventure end flight,
  Adventure and Spectator cannot break or place blocks, Spectator flies through blocks.
- **The Mods screen** (`src/game/mods_screen.cpp`; a **Mods** button under Minecraft Realms on the main menu, and the buttons start 18 units higher at the default window because of the extra row): laid out as Mod Menu's own screen (its `ModsScreen.init` and list entries, read from its 26.3 build for the numbers: two panes, a title and a search box over the list on the left, the selected mod's icon, name, version and authors, the Website and Issues buttons and a description on the right, Open Mods Folder and Done along the bottom, "Client" / "Not compatible" badges after a name). It lists the jars in Falcon's mods folder (`%LOCALAPPDATA%\Falcon\mods`, the folder the launcher's Mods tab installs into; `--mods-dir` points it elsewhere); the search looks at name, id, description, authors and loader. What it shows is read from the jar, nothing is run (`src/mods/mod_info.cpp`: Fabric, Quilt, NeoForge, Forge and old Forge files; a jar without any is listed by its file name). **Icons:** the one the metadata names when it is in the jar (looked up as written, with the case ignored, and by file name anywhere in the jar), else where mods keep theirs (`assets/<id>/icon.png`, `icon.png`, `logo.png` ...): Xaero's maps name a `logoFile` they do not ship and keep `assets/xaeroworldmap/icon.png`. A file must be a PNG by its first bytes. The Website, Issues and Sources links open in the browser (`openWebAddress`: http and https only, no spaces, quotes or control characters). Mods are only listed: Falcon does not load them. An optimization mod found in the folder is marked "Not compatible" (see the launcher's README: Falcon does not support them and never will).
- **The mod VM** (`src/jvm/`, [JVM.md](JVM.md)): a small Java virtual machine that interprets the bytecode of a Fabric or Quilt mod's own classes (about 450 million bytecodes a second), with
  the game's, the loader's and the libraries' classes answered by recording stand-ins, so that what the mod registers (items, blocks, keys, event handlers) is read instead of loaded. Nothing of the
  mod runs outside the VM and no Mixin is applied (they are read and listed). The Mods screen shows *What it does* for the selected mod; in a world the mods' client-tick handlers run every tick and
  what they say to the player appears in the chat (`FALCON_NO_MODS=1` turns it off). The items, blocks and keys a mod registers are added to the game (with the textures, models and translations of its jar), its HUD
  handlers draw on the screen, its buttons appear on the screens it names, and `KeyMapping` keys work. `falcon_jvm_run` runs a mod from
  the command line; `falcon_jvm_tests` runs one compiled by the JDK.
- **Falcon mods** (`src/mods/wasm/`, [mods/README.md](mods/README.md)): the mod API Falcon really runs. A mod is a `.wasm` file in the mods folder with a
  `falcon.mod` manifest section, loaded by the embedded wasm3 interpreter and **sandboxed**: its only imports are the `falcon` host functions (no WASI, no libc, no files, no
  network, no OS call of any kind), its memory is capped and checked, and a trap unloads that one mod instead of taking the client down. It can register blocks and items
  (they land in the same registries the VM mods' content does), draw on the HUD, bind keys, read and write the world through a small vetted API, hear the game's events,
  keep settings and answer chat commands - and be switched off, on and reloaded from the Mods screen at any time. `falcon_mod_tests` checks the manifest and the sandbox,
  and runs a mod built from bytes.
- **More F3 chords** (`src/game/game_session_debug.cpp`, geometry and colours from the 26.3 classes `ChunkBorderRenderer` and `EntityHitboxDebugRenderer`): F3 + G chunk borders
  (the corners of the chunks round yours in faint red, your chunk's four edges with a line every two blocks in yellow and teal, blue rings every 16 blocks, and your section as a box
  that shows through the ground), F3 + B hitboxes (each entity's box in green, a red line at its eyes, a blue arrow where it looks, a yellow one where it is going; the player's own from
  outside, F5), F3 + A builds every chunk mesh again, F3 + D clears the chat, F3 + C copies a `/execute in ... run tp @s` command for the place you stand, F3 + Q lists them. The
  lines are drawn with the outline shader (now with a colour in every vertex, and its Vulkan twin); a width of 4 is a strip that keeps its width on the screen. Not done: F3 + P, T, S, V, L, I.
- **The player in the inventory** (`PlayerPreview`): the survival screen and the creative Survival Inventory tab draw the real player model
  (`entity-models.json`, the models as the game baked them) in the default Steve skin, in the box and at the scale of
  `InventoryScreen.extractEntityInInventoryFollowsMouse` (box 26,8 to 75,78 at scale 30; 20 in the creative one): the body turns 20 degrees
  of yaw and the head 40 towards the mouse and tilts 20 with it, the arms sway the way idle arms do, the game's inventory lighting
  shades it and the Skin Customization parts (jacket, sleeves, pants, hat) are honoured. It is drawn by the CPU at the exact pixel size,
  without smoothing, as the game draws it.
- **Chests have their picture**: the chest, trapped chest and ender chest icons (including the Survival Inventory tab's) are the real
  chest model closed, in its texture, turned by the item's display transform; they used to fall back to the planks texture the model names
  for its particles.
- **Faster and lighter at a high Render Distance.** (1) Back faces: a section's quads are stored by the way they face and the directions
  that turn away from the camera are not drawn (a face seen from behind was discarded after its vertices had been processed); the picture
  is pixel for pixel the same (`FALCON_NO_FACING_CULL=1` turns it off to check). (2) Leaf level of detail: the faces between two leaf blocks are
  only made within 6 chunks of the player (a forest has several times more of them than anything else; from further they cannot be
  told apart), sections that cross the line are built again with a 2-chunk margin. At render distance 32 over a forest these two took
  the quads drawn from 3.5 million to 1.6 million a frame and the average frame from 10.5 ms to 6.5 ms (95th percentile 26 to 15 ms) on this machine.
  (3) Memory: the mesh buffer now grows by a quarter, not double, and **shrinks when the world gets smaller**: lowering the Render
  Distance from 32 to 8 takes the process from about 940 MB to about 260 MB (it used to stay at its peak, as the driver keeps a copy of
  the buffer). (4) Chunks that go out of range are not thrown away but kept as compressed copies of their blocks and biomes (about
  2 KB a chunk; 3600 chunks were 7 MB), up to 128 MB; when the Render Distance goes up again, or the player comes back, they are
  restored from there instead of being generated again, and anything the player had built or broken in them is still there. Their light and meshes are made again. F3 shows the cache.
- **The loading screen** is the game's `LevelLoadingScreen`, read from its code: the title panorama blurred by Menu Background Blur,
  "Loading terrain...", a 200 x 2 progress bar that eases towards the real progress, and a map of the chunks around the spawn (2 px
  a chunk, 35 x 35, coloured by how far each is: grey being generated, green made, cream lit, white ready, black not asked for).
  It goes away when the chunks within 4 of the spawn (or the render distance, if smaller) are ready and the section the player stands
  in is on the GPU, or after 30 seconds whatever happens (the game's own client timeout). Chunks are generated out to the render
  distance + 3 (`streamRadius`): with + 2 the diagonal chunks a lit neighbour needs were never made, so at render distance 4 or less
  the loading area could never finish and the screen stayed up for good.
- **Chat** opens with the Chat key (empty) or the Command key (a `/`), like the game: a full-width input box with a blinking caret,
  the log at the bottom-left that fades each message out over 200 ticks, Up/Down for the sent-message history, PageUp/PageDown and
  the wheel to scroll, and Â§ colour codes. There is no server, so a message shows as `<Player> ...` and a `/command` gets the game's
  "Unknown or incomplete command" reply; nothing is actually executed.
- **Grass, leaves and water follow the biome** (the game's colour maps, overrides, the swamp and dark-forest modifiers, blended over a
  5 x 5 area like the default Biome Blend).
- **The hand**: your arm (the default Steve skin; the Main Hand option picks the side and the sleeve option the sleeve) or the held
  item at the bottom of the screen, placed by the game's chain of transforms, with equip, swing (breaking, placing, a swing at the
  air), attack-cooldown dip, turn sway and view bobbing; items use their own first-person display transforms (blocks as small cubes,
  tools and other flat items as the picture pushed out one pixel, drawn with back faces culled as the game does so a tool is one solid sprite, not two). Eating and drinking bring the item to the mouth (and bob it while it is chewed). Not built: the off hand, the use animations of bows and shields,
  the other default skins.
- **Worlds are saved.** Leaving a world (Save and Quit to Title, closing the window) and every five minutes of play write `falcon_save.dat` into the world's folder: where the player stands and looks, health, the whole inventory, the items lying about, and every block that was changed (as the difference from what the generator makes, so a world stays small, and a chunk that is made again gets its changes back whatever the cache did). Only worlds Falcon made are saved (a world made by Minecraft is not ours to write into), and a test run (`--capture`, `--bench`, `--cam`) leaves the world as it found it unless `FALCON_SAVE=1`. Water that was flowing when the world was left stops where it was.
- **Movement is the game's own physics**, 20 ticks a second with the game's float and double arithmetic: walking
  4.317, sprinting 5.612 and sneaking 1.295 blocks a second, diagonal input stretched to the unit square, ground friction (ice slides,
  soul sand slows), the 1.25 block jump and the sprint-jump boost, gravity and drag (78.4 blocks a second at most), step-up onto
  slabs, stairs and 0.6 high ledges, sneaking at edges, crouch, crawl and swim poses, ladders and vines, water and lava, creative
  flight (10.9 blocks a second, 21.8 sprinting), fall damage and the camera easing and view
  bobbing between ticks. Collision uses the game's shapes for every block state (`cached-collision.nbt`, kept as a small cache
  in `falcon_cache`). Elytra work: a jump in the air with them worn opens the wings (`LivingEntity.travelFallFlying`), and a firework rocket used while gliding pushes along. Not built: water currents, honey sliding, powder snow, scaffolding, bamboo, auto-jump.
- **Health** is real: a fall hurts by the game's rule (`LivingEntity.causeFallDamage`: the cry for the size of the fall, the block's fall sound, then the hurt, with
  the half second of protection after a hit, the hearts blinking and the view tipping to one side), the void kills a survival player, a fed player heals half a heart
  every four seconds, and at 0 the **You Died!** screen scatters everything the player carried where they died and offers Respawn or Title Screen. Food can be eaten (the time, the bites, the burp and the food and saturation of the game's data; a potion leaves its bottle), the experience bar fills when a furnace's output is taken, food is used up by what the player does (jumping, sprinting, swimming, mining, hitting, being hurt: `FoodData.tick`) and starving hurts, but the effects of a food or a potion (regeneration, hunger ...) are not applied, no crumbs fly. Under water the air runs out (300 ticks, bubbles above the food bar) and then drowning hurts (2 a second, through armor); the armor row is drawn. There are no weather or clouds. Mobs, the Nether, the End and the day are in `docs/GAMEPLAY.md`.
- **Sounds of the world**: breaking and placing a block play the block's own sound (`block.<set>.break` / `.place`, with its SoundType volume and pitch, in the Blocks
  slider), walking makes a step on the pace the game uses (a step every 1.67 blocks; a landing counts; none while sneaking on the ground or flying; muffled steps and a
  swim sound in water), a fall plays the cry and the block's fall sound, and a splash, a hurt, a death and picking an item up have theirs. The sounds fade with the distance.
  `FALCON_SOUND_LOG=1` prints each one (for tests, which run muted). Every block of the game draws from its own
  model (stairs, slabs, fences, plants, glass, water, lava ...); blocks are placed in their default state (facing and half are not chosen yet).
- The menus over the world dim it instead of blurring it.
- Changing resource packs does not reload the block textures while a world is open.

**How it is built for speed and low memory** (the point of this part of the project):

- Chunks are generated and meshed on a small pool of worker threads (a quarter of your logical cores, at most 3), nearest to
  you first; the main thread only uploads finished meshes within a 1.5 ms budget per frame, so loading never causes a hitch.
- A world column is 24 sections of 16x16x16 blocks. A section that is all one block (solid rock, air) stores one byte, not 4 KB, and
  is shared; edits copy a section instead of changing it, so a worker meshing it never races the main thread.
- Meshes are **greedy**: neighbouring faces with the same texture merge into one quad (a whole Superflat chunk top is a single
  quad), faces hidden by a neighbour are never made, a face between two of the same see-through block (leaves, glass, ice) is
  dropped so a blob of leaves is only its outer shell, and solid sections buried in rock are skipped altogether. A vertex is 20
  bytes, quads share one index list, and the block pictures are a mip-mapped texture array so a merged quad just repeats its layer.
- Every section's mesh lives in one big shared vertex buffer (a bump-allocated arena, compacted when enough is freed), so the whole
  world draws from one bound vertex array with no per-section buffer switches. Each visible section is one draw with a base-vertex
  offset, opaque sections front to back (hidden pixels are rejected early), then cutout, then the water; everything is drawn relative
  to the camera so far-away coordinates stay precise.

Measured here (an RX 580, a game sharing the GPU, hills world, `--bench 8` flying over fresh terrain, 854x480):

| render distance | CPU per frame | GPU per frame (world pass) |
| --- | --- | --- |
| 12 (default) | ~0.4 ms | ~0.2 ms |
| 32 (maximum) | ~1.3 ms | ~2 ms |

Standing on the ground is heavier than flying: a dense forest at render distance 32 draws a few million quads and runs around
35-40 fps on this card (the GPU is the limit there, not the CPU). Those frame costs leave room for a high frame rate at the default
distance; what limits it is your display and the Max Framerate option. `--bench <seconds>` (with `--play`) reproduces the table's
columns and prints frame-time percentiles, `--cam X,Y,Z,YAW,PITCH` and `--edit X,Y,Z,BLOCK` set up screenshots.

## Items and inventory

Every one of the game's 1658 items is known: `items.json` and `registries.json` give each its protocol id, stack size, durability,
name key, model, rarity, food, tool rules, attack damage and speed, armor, the slot it is worn in, how long it burns, and the block it
places (`ItemRegistry`, kept in `falcon_cache/items.cache`, 3 ms instead of 60). The player has the game's inventory (`Inventory`):
the hotbar and 27 slots, four armor slots and the offhand, with the game's stacking rules (a worn tool never stacks, the held slot and
then the offhand are tried first when picking something up).

- **Hotbar**: nine stacks drawn with their picture, count (right-bottom, shadowed) and durability bar, the selected slot ringed, the
  offhand stack in its own frame to the left, and the name of the held item above the bar that fades after two seconds (the game's
  40-tick timer, opaque until the last 10). F1 hides all of it. The number keys, the wheel, **Q** (drop one; Ctrl+Q the stack) and
  **F** (swap with the offhand) work like the game's.
- **Items in the world**: Q throws the held item out in front of the player, a click outside a menu throws what the cursor holds, and a block broken in survival drops
  its item. They are the game's `ItemEntity`: gravity 0.04 and drag 0.98, the friction of the block under them, floating in water, burning up in lava, joining a
  neighbouring stack of the same item, gone after five minutes. They bob and turn, a bigger stack is drawn as a small heap, and the player takes them when they come within a
  block (after 10 ticks for a dropped block, 40 for a thrown item).
- **F5** cycles first person, from behind and from the front (the camera is four blocks away along the view, closer where a block is in the way). The player is the real
  model, in the default skin, with the walk swing, the head following the view, the crouching pose and the swing of an arm.
- **Break, place, pick**: in survival a broken block drops its item (the block's own item: loot tables are not
  there), aiming at something that can be replaced (grass, ferns, snow, water ...) puts the new block in its place and anything else gets it beside the face you hit
  (`BlockPlaceContext`), placing uses up one item, and creative has infinite materials. Pick Block selects the slot that has the item, or swaps
  it into the hotbar, or (creative) puts it in a free hotbar slot, as the game does. The state a placed block gets is chosen in one
  function, `blockStateForPlacement()` (`game/block_placement.hpp`), which for now returns the block's default state.
- **E in survival**: the 176 x 166 inventory screen laid out from `gui/container/inventory.png` and the game's menu constants:
  four armor slots (only the right piece fits), the offhand, the 2 x 2 crafting grid with its result, 27 + 9 slots, the "Crafting"
  label, slot highlights, item tooltips (name in the rarity colour, attack and armor lines), the stack on the cursor under the
  mouse. Clicks follow `AbstractContainerMenu.doClick`: left and right pick up, put down, swap and split; shift-click moves between
  hotbar, inventory, armor and offhand by `InventoryMenu.quickMoveStack`; a number key over a slot swaps it with that hotbar slot, F
  with the offhand, Q throws; dragging the cursor stack over slots spreads it (left: evenly, right: one each, with the drag shown live);
  a double click gathers the matching stacks; closing puts the cursor stack and the crafting grid back. The player's picture is a
  grey **placeholder** figure until the player is drawn. The world keeps running behind the screen (singleplayer does not pause for
  the inventory); you just cannot steer.
- **Crafting**: shaped (with mirroring) and shapeless recipes plus the dye "transmute" ones are read from `data/minecraft/recipe` with
  their item tags, so the 2 x 2 grid makes planks, sticks, crafting tables, buttons, dyes and the rest; taking the result uses up
  the ingredients, shift-click crafts as many as there are. About 2000 small files take seconds to read, so a world start reads them
  once on a background thread into `falcon_cache/recipes.cache` (2 ms afterwards); until it is there the grid shows no result.
  Not done: the recipe book, remainders (buckets), special recipes (banners, fireworks, repairs).
- **Containers work in a world of this computer** with the windows made for servers: a crafting table (3 x 3, its own result, the grid goes back when it is closed), chests (a chest put down beside a
  single chest of the same facing makes a double one; a solid block on top keeps it shut), trapped chests, barrels, shulker boxes (not into each other), hoppers, dispensers and droppers (they only hold
  things: nothing is dispensed or moved), and the ender chest (the player's own, the same behind every ender chest). Furnaces, blast furnaces and smokers burn fuel and cook in every loaded chunk
  (`AbstractFurnaceBlockEntity.serverTick`; the recipes of the game's data, a blast furnace and a smoker twice as fast, the flame of the block, the experience paid when the output is taken). What they hold is saved
  with the world, and a block that goes spills it. The anvil (renames, repairs, enchantment merges and their cost), the enchanting table (the three
  offers of the shelves around it), the brewing stand (the game's 279 brewing recipes), the stonecutter (the stonecutting recipes of the item in it), the
  loom (a banner, a dye and a pattern), the grindstone (two items ground into one, with the experience of what was taken off), the smithing table (the
  upgrade and trim recipes) and the beacon (the pyramid, the powers chosen in its window, the effect they give and the beam) have their own windows.
  Not done: the cartography table (it needs a map's own pixels), the lectern (a book's pages) and the crafter (a tick of the block for redstone), which
  say what is missing instead of opening.
- **E in creative**: the 195 x 136 creative screen: the tab bar above and below with the 14 tabs' icons from
  `creative-inventory.json` (Building Blocks ... Spawn Eggs, the search tab and the Survival Inventory on the right; the operator tab
  is hidden), 9 x 5 items that scroll with the wheel or the scroller, a search tab (the words must appear in the item's tooltip text
  or id; `#logs` looks in the item tags), the survival tab (armor, offhand, inventory, hotbar and the destroy slot; shift-click on
  it empties everything) and the hotbar row. Click an item for one, shift (or the middle button) for a full stack, click a grid slot
  with an item on the cursor to put it away, a number key over an item puts a full stack in that hotbar slot, a click beside the
  window throws it. Hovering shows the tab names in blue like the game. Not done: the Saved Hotbars tab (it is empty).
- **Pictures** (`ItemIcons`): flat items are their layer textures put on top of each other and tinted (leather, potions, fireworks);
  block models are drawn by the model's own "gui" display transform from the same baked models the world uses, so stairs, fences
  and anything else have a picture; condition, select and range-dispatch definitions use their default branch and a composite
  is all its parts. The 62 items the game draws with code get a stand-in: banners (a cloth in the dye colour), the shield (a wooden
  board), and chests, shulker boxes, skulls, the conduit, the decorated pot and copper golem statues (a cube of the model's particle
  texture, which for shulker boxes has the colour). Nothing is missing (the magenta cube is what a model that cannot be found would show). Pictures are made the first
  time they are needed, a creative tab's in the background, and kept in one 1536 x 768 atlas. The "gui" transform, and the first-person,
  third-person, ground, fixed, head and shelf ones, are kept merged child-over-parent in `BlockModels::itemModelInfo()` for the hand
  stage to come. No enchantment glint yet.
- **Tests** (`falcon_item_tests`, part of `check`): the registry against facts from the game's files, stacking, the click rules as
  tables of click sequences, recipe matching, creative tab contents against `creative-inventory.json`, item model resolution and a
  picture of every item.
