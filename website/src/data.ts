// Everything the page states as a number lives here, with where it comes from. The measurements are those of
// docs/vs-vanilla.md (docs/benchmarks/vs-vanilla.json) and docs/performance.md; change them together with those files.

export const VERSION = '1.4.5';
export const REPO = 'https://github.com/itarqos5/Falcon';
export const RELEASE = 'https://github.com/itarqos5/Falcon/releases/latest';
export const LICENSE = 'Apache 2.0';

// The files of the latest GitHub release, by the names the release workflow gives them.
export type Download = {
  id: string;
  platform: string;
  systems: string;
  file: string;
  format: string;
  size: string;
  note: string;
  checksum: boolean;
};

export const downloads: Download[] = [
  {
    id: 'windows',
    platform: 'Windows',
    systems: 'Windows 10 & 11, x86-64',
    file: 'FalconLauncher.exe',
    format: '.exe',
    size: '12.4 MB',
    note: 'The launcher and the client in one program.',
    checksum: false,
  },
  {
    id: 'linux',
    platform: 'Linux',
    systems: 'x86-64, glibc 2.35 or newer',
    file: 'FalconLauncher-linux-x86_64',
    format: 'binary',
    size: '20.0 MB',
    note: 'Its window needs GTK 3 and WebKitGTK 4.1.',
    checksum: true,
  },
  {
    id: 'macos',
    platform: 'macOS',
    systems: 'Intel; Apple Silicon through Rosetta',
    file: 'out-FalconLauncher-macos-x86_64.zip',
    format: '.zip',
    size: '3.4 MB',
    note: 'Unsigned: right-click and choose Open the first time.',
    checksum: true,
  },
];

export const downloadUrl = (file: string) => `${RELEASE}/download/${file}`;

export const platforms = ['Windows', 'Linux', 'macOS'];

// Seconds from starting the program to being in a new world (render distance 8, same seed).
export const startup = {
  vanilla: { seconds: 15.4, runs: '15.2 s and 15.6 s' },
  falconFirst: { seconds: 9.1, runs: '9.2 s, 9.2 s and 9.1 s: its caches of blocks, shapes and recipes are built' },
  falconLater: { seconds: 5.3, runs: '5.3 s and 5.3 s' },
  scale: 16,
};

// Megabytes of working set, 30 seconds after the world is ready (render distance 8).
export const memory = {
  vanilla: { mb: 1484, privateMb: 2296 },
  falcon: { mb: 245, privateMb: 370 },
  falcon16: { mb: 392, privateMb: 521 },
  scale: 1500,
};

export const startupRatio = Math.round((startup.vanilla.seconds / startup.falconLater.seconds) * 10) / 10; // 2.9
export const memoryRatio = Math.round((memory.vanilla.mb / memory.falcon.mb) * 10) / 10; // 6.1

export const caveats = [
  {
    title: 'Vanilla does more.',
    text: 'It generates structures and every feature of the world, runs mobs (animals were in view), particles and the server tick. Falcon’s singleplayer has none of those yet, so part of the difference is work Falcon does not do.',
  },
  {
    title: 'No frame rate comparison.',
    text: 'Vanilla’s frames per second were not measured, so there is no claim about them. Falcon’s frame times are only compared with Falcon’s own earlier renderer.',
  },
  {
    title: 'How “in the world” was timed.',
    text: 'Vanilla: until its log says the player has logged in, a moment before the first picture, which favours vanilla slightly. Falcon: until it says the spawn area is loaded.',
  },
  {
    title: 'Different windows.',
    text: 'Vanilla ran in a visible 854×480 window, Falcon in a hidden window of that size (start-up and memory depend little on that; a frame rate would). Falcon’s player stood where vanilla’s spawned.',
  },
  {
    title: 'Few runs, one PC.',
    text: 'Two vanilla runs for the start, one for memory. Ryzen 5 5600G, Radeon RX 580 2048SP, 16 GB, Windows 10, Java 25, vanilla with the official launcher’s default ‑Xmx2G. These show the size of the difference, not exact figures.',
  },
  {
    title: 'Windows only.',
    text: 'Everything measured on this page was measured on Windows. The Linux and macOS builds have not been benchmarked.',
  },
  {
    title: 'Same options.',
    text: 'Vsync off, frame cap off, clouds off, minimal particles, no entity shadows, same seed. The scripts and the full method are in the repository.',
  },
];

export type FeatureIconName = 'menus' | 'terrain' | 'caves' | 'dimensions' | 'survival' | 'multiplayer' | 'shaders' | 'lod' | 'saving' | 'graphics' | 'native' | 'account';

export type Feature = {
  icon: FeatureIconName;
  title: string;
  text: string;
  flag?: string;
};

export const features: Feature[] = [
  {
    icon: 'menus',
    title: 'The game’s own menus',
    text: 'Title, world list, options, resource packs, pause, inventory — laid out from the game’s own pictures and rules, not a lookalike.',
  },
  {
    icon: 'terrain',
    title: 'The same terrain, from the seed',
    text: 'A port of the game’s world generator, checked against the real game until the blocks match. The same seed gives the same land.',
  },
  {
    icon: 'caves',
    title: 'Caves, ores and aquifers',
    text: 'Noise terrain, carvers, ore veins, aquifers and surface rules, all following the game’s generation.',
  },
  {
    icon: 'dimensions',
    title: 'The Nether and the End',
    text: 'Portals, the dragon, the outer islands and their chorus plants. Each dimension has its own sky and light.',
  },
  {
    icon: 'survival',
    title: 'Survival, block by block',
    text: 'Mining with the game’s loot, crafting and its recipe book, chests, furnaces, beds, food, effects, boats.',
  },
  {
    icon: 'multiplayer',
    title: 'Multiplayer, protocol 26.3',
    text: 'Joins servers in online or offline mode; other players arrive as the game draws them — skins, capes, armour, elytra, chat.',
  },
  {
    icon: 'shaders',
    title: 'Shader packs',
    text: 'Iris and BSL packs load: gbuffers, deferred and shadow passes, water, sky, depth, block ids. Still a preview.',
    flag: 'Preview',
  },
  {
    icon: 'lod',
    title: 'A whole world of distance',
    text: 'Columns of distant terrain beyond the loaded chunks, built from the seed — no chunks generated for them. Up to the whole world.',
  },
  {
    icon: 'saving',
    title: 'Worlds saved while you play',
    text: 'Region files and an autosave; block edits are kept as a difference from the generator rather than a file that grows forever.',
  },
  {
    icon: 'graphics',
    title: 'OpenGL and Vulkan',
    text: 'OpenGL 3.3, or 4.5 when the driver has it, and an optional Vulkan renderer behind the same calls. The renderers do not change.',
  },
  {
    icon: 'native',
    title: 'No JVM. No garbage collector.',
    text: 'C++20 straight to the machine: a few MB at the title screen, and a launcher of about 12 MB. Frame pacing and its own mesh format.',
  },
  {
    icon: 'account',
    title: 'Your account, your files',
    text: 'Signs in with Microsoft, checks that the account owns Java Edition, and downloads the game’s files from Mojang. Nothing is bundled.',
  },
];

export const shots = [
  { src: '/world.jpg', alt: 'A snowy hill above a lake in a Falcon singleplayer world', caption: 'A singleplayer world at render distance 14' },
  { src: '/valley.jpg', alt: 'A birch valley with a river, in Falcon', caption: 'A valley from the world generator' },
  { src: '/chasm.jpg', alt: 'A chasm and a lake, rendered by Falcon', caption: 'Caves and a chasm, seen from above' },
  { src: '/title.jpg', alt: 'Falcon’s title screen', caption: 'The title screen, from your own game files' },
];

export const changelog = [
  {
    version: '1.4.5',
    date: '12 December 2026',
    summary: 'The world is the game’s own — ores, caves, trees, structures — and multiplayer finally receives a world instead of a single chunk of one.',
    items: [
      'Multiplayer used to get one chunk and then silence. Three causes: 26.3 writes a chunk’s light as a bitset (not the old masks), so every chunk arrived without it and was relit locally; the loading gate then waited for a light it would never see, holding the screen — and the keys — for its full timeout; and a dead player finished it never. Now 128–139 chunks arrive per join, with the server’s own light, and the loading screen is about 1.5 s instead of 30.',
      'A creative player is no longer kicked for flying (the abilities packet was never sent), teleports use the game’s own maths, and the sprint bit comes from the real sprint state.',
      'Ores are the game’s: coal, iron, copper, gold, redstone, lapis, diamond and the deepslate variants, in the Overworld and the Nether, placed by the game’s own features with the game’s seeds. The old vein generator is gone.',
      'Caves are decorated as the game does: dripstone, large dripstone, sculk and the patches it spreads from, moss, glow lichen, cave vines and spore blossoms.',
      'Trees are the game’s own placers. Dark oak is a 2×2 trunk that leans over its top third under a flat three-row crown (it was a 1×1 trunk with a round blob); acacia forks, cherry has its crown and hanging leaves, big oaks have limbs, mangroves branch upwards, and every trunk leaves dirt behind.',
      'Lakes, geodes, monster rooms, beehives and cocoa; and the End’s platform, spikes, gateways and chorus.',
      'The world generates much faster: decoration went from 165 ms a chunk to 25, so a full chunk is about 35 ms instead of 120 — the same blocks, checked against the reference chunks and by hashing nine decorated chunks in both visit orders.',
      'Bows, crossbows, tridents and shields work for the player: charge curves, critical arrows, riptide, loyalty, channeling, the shield’s front arc and an axe taking it out. Eleven enchantments that had nothing to fire now do.',
      'Maps keep their pixels per world and fill in as you explore, which makes the cartography table real; lectern books turn their pages and give their signal; the crafter crafts its grid on a redstone pulse.',
      'Held items show their state everywhere — a pulled bow, a loaded crossbow, a raised shield — the first-person map draws its picture, and the third-person body uses the game’s arm poses.',
      'Shader packs can draw the entities, the hand, weather, lightning and blocks, not just the terrain, and do it with fewer uniform lookups and cheaper clears.',
    ],
  },
  {
    version: '1.4.4.1',
    date: '12 December 2026',
    summary: 'A hotfix: the launcher looks after its own copy, servers behind an SRV record are reachable, and two clicks that did nothing now work.',
    items: [
      'The launcher updates itself on start: it asks GitHub, checks the download’s SHA-256, swaps and restarts — or carries on quietly when the network is away.',
      'It installs once. It used to write a Start menu entry pointing at wherever it was run from, so a copy in Downloads and one in AppData both showed up; now there is one copy at %LOCALAPPDATA%\\Falcon, old copies and stale shortcuts are removed, and game data is never touched.',
      'Servers behind an SRV record work — a network whose plain name is only a web front, like stray.gg, could be pinged but never joined.',
      'Right-clicking tells the server about whatever is in the hand, so a server’s own item (a lobby selector book, a menu item) works; a left click at nothing sends its swing.',
      'The game’s own placed features: the trees, flowers, grass, cactus, sugar cane, kelp, mushrooms, boulders and bamboo of each biome, at the game’s positions for the seed.',
      'Strongholds, with their end portal rooms and twelve frames; Nether fortresses; End cities — placed with the game’s terrain adaptation, so they sit in the ground rather than floating.',
      'Enchantments that were stored but did nothing now work: silk touch, looting, thorns, knockback, fire aspect, sweeping edge, respiration, aqua affinity, depth strider, swift sneak, soul speed, frost walker, impaling, density and both curses.',
      'Mobs wear what the game gives them — difficulty-scaled armour and weapons, armour that counts when they are hit — and pick up better gear from the ground.',
    ],
  },
  {
    version: '1.4.4',
    date: '12 December 2026',
    summary: 'Mods, for real — a sandboxed WebAssembly mod API — and the rest of the game’s effects, stations, villagers and weather.',
    items: [
      'Mods are .wasm files in the game’s mods folder. They import nothing but Falcon’s own host functions: no WASI, no filesystem, no network, capped memory, a per-call time budget and permissions they must ask for. A mod that traps is unloaded with a chat line and the client carries on, and mods can be switched on and off while playing.',
      'A mod can register items and blocks, add recipes, read and write the world, touch the player and the inventory, keep data saved with the world, spawn entities with their own models, drive particle emitters, draw HUD elements, bind keys, raise titles and boss bars, and answer events. docs/mods/ documents all of it, with a blackhole example.',
      'Every status effect does its work: strength, haste, levitation, slow falling, health boost, night vision, blindness, invisibility, dolphin’s grace and luck were an icon and nothing else before.',
      'Villagers trade — professions from workstations, the game’s own 291 offers, uses and demand pricing, restocking twice a day and a merchant window.',
      'Animals breed and tame: love, babies with inherited speed and health, growth, wolves, cats, parrots and horses, shearing and dyeing.',
      'Brewing stands (279 recipes), the enchanting table, the anvil, and the stonecutter, loom, grindstone, smithing table and beacon — with the beacon’s beam.',
      'Fishing casts, bites and catches from the game’s loot tables; paintings and item frames can be hung; experience orbs drop, merge and are pulled in.',
      'Weather is a real cycle with rain, thunder, snow that accumulates and lightning; minecarts run on rails; dispensers and droppers fire.',
      'A server’s resource packs are downloaded, checked and applied without leaving the world; boss bars and the action bar are read.',
    ],
  },
  {
    version: '1.4.3',
    date: '7 December 2026',
    summary: 'Status effects, the game’s own clouds, structures, and a new mark in red on black.',
    items: [
      'Status effects exist: what a food or a potion carries is applied from the game’s own item data (a golden apple’s regeneration and absorption), and resistance, water breathing, fire resistance, regeneration, poison, wither, speed, slowness and jump boost do their work. They are saved with the world, drawn as the HUD’s icons, and --effect puts one on the player.',
      'The extra hearts absorption gives are drawn as the game draws them: yellow, after the health ones.',
      'The clouds are the game’s own cells, each with the face and the sides the camera can see and the game’s shading, tested against the terrain and writing depth — no longer one flat layer that the fog cut off in a straight line.',
      'The first structures: desert pyramids, where the seed puts them, and chorus plants on the End’s outer islands.',
      'Multiplayer: signed chat is read as the game writes it, and a text display moves over the duration the server gave it instead of jumping between positions.',
      'The End: the portal is a surface with its own picture, the dragon’s wings beat, and clouds are no longer drawn in the Nether or the End.',
      'Boats you put down, ride and hit; the compass and the lodestone compass; iron bars that join what is put beside them.',
      'World saving keeps the block edits in region files written as they change, instead of one file that grows with every block ever placed.',
      'The video settings page shows the mark beside the name, and a copy of the game that any launcher installed is found on its own.',
      'A new icon and a new look: the Falcon mark in red on pure black, in the launcher and on this page.',
    ],
  },
  {
    version: '1.4.2',
    date: '4 December 2026',
    summary: 'LODs about twice as fast, the whole world as an LOD distance, and held items put right.',
    items: [
      'The distant world is built about twice as fast: 8000 chunks take 2.74 s instead of 4.55 s on twelve threads (10.1 s instead of 18.2 s on one core).',
      'Exact heights are spent only in the first ring of tiles; further out the corrected surface, sampled every eighth column, is the same picture for a quarter of the cost.',
      'LOD Distance now goes to Maximum: the whole world (1 874 999 chunks, 24 levels of detail) is about 4.9 s, and the radius past 8192 chunks is saved instead of clamped.',
      '--lod-bench <chunks> measures a build with no frame, queue or GPU, per zone and per phase.',
      '/tp accepts any height up to the game’s twenty million blocks, not just the height of the terrain.',
      'Held swords, tools and spears draw their sprite again; the trident is in the hand and in its icon again.',
      'Mobs, paintings, item frames, dropped items and the third-person body fade into the camera’s fog colour instead of black.',
    ],
  },
  {
    version: '1.4.1',
    date: '2 December 2026',
    summary: 'Shader packs, a smaller vertex, and a long list of first-person and gameplay fixes.',
    items: [
      'Iris/BSL shader packs render much further: gbuffers, deferred and shadow passes, water, sky, depth, block.properties mc_Entity ids. Still in progress.',
      'The mesh vertex is 20 bytes instead of 22, cutting mesh memory by about 9%.',
      'Chunk and LOD workers now scale with the CPU; faster biome lookup and aquifer; block edits relight only what they can change.',
      'Third-person held items follow the Main Hand option and are no longer flipped; first-person offhand fixed; entities, arms and held items fog with the world.',
      'Clouds sit at the world cloud height and follow you; break particles and mob shadows fixed.',
      'Beds, note blocks, jukeboxes, spawn eggs, comparators and pistons; menu-click and mob-hit click bugs fixed; the window takes focus on launch.',
    ],
  },
];

export const missing = [
  'Villages, villagers and trading (desert pyramids are in: they are the first structure)',
  'The anvil, enchanting table, brewing stand and most other windows',
  'Food and potion effects exist now, but brewing and the crumbs when eating do not',
  'Redstone beyond levers, doors, buttons, comparators and pistons',
  'Steering mounts other than boats',
  'Multiplayer has so far been tried mostly against a test server in offline mode',
];

export const steps = [
  {
    n: '01',
    title: 'Sign in',
    text: 'The launcher opens Microsoft’s own sign-in page. Your password never goes through Falcon. It then checks with Mojang that the account owns Java Edition.',
  },
  {
    n: '02',
    title: 'Download',
    text: 'On the first Play it downloads the game’s pictures, sounds and languages from Mojang for your account, and Falcon’s data tables (2.4 MB) from this project’s release.',
  },
  {
    n: '03',
    title: 'Play',
    text: 'It starts the client, which checks with Mojang again that the account owns the game before it opens. The world is made by Falcon’s own generator.',
  },
];

export const faq = [
  { q: 'Is Falcon made by Mojang or Microsoft?', a: 'No. It is an independent project, not approved by or connected to Mojang or Microsoft. “Minecraft” is a trademark of Mojang Synergies AB.' },
  {
    q: 'Which systems does it run on?',
    a: 'Windows 10 and 11, 64-bit Linux with glibc 2.35 or newer (Ubuntu 22.04, Debian 12, Fedora 36 and later, current Arch), and macOS on Intel, or Apple Silicon through Rosetta. The Linux launcher shows its window with WebKitGTK 4.1 (on Debian and Ubuntu: sudo apt install libwebkit2gtk-4.1-0). The macOS launcher is unsigned, so the first time you open it, right-click it and choose Open.',
  },
  { q: 'Do I need to buy Minecraft?', a: 'Yes. The launcher only works for a Microsoft account that owns Minecraft: Java Edition, and the client checks it again before it opens.' },
  { q: 'Do I need Java installed?', a: 'No. Falcon is a native C++ program with no JVM. It does read the files of a copy of the game you own — the launcher downloads the assets for you — but it never starts Java.' },
  {
    q: 'What does the launcher download?',
    a: 'The game’s pictures, sounds and languages from Mojang’s own servers, for your account, and Falcon’s data tables (about 2.4 MB, a zip on this project’s GitHub release) which it checks against a hash it carries. The tables are derived from the game’s data: block and item numbers, shapes, facts. No textures, sounds or code.',
  },
  {
    q: 'Do shader packs work?',
    a: 'Mostly, and better every release — but not 100% yet. 1.4.1 gets Iris and BSL packs much further (programs, uniforms, shadows, water, sky, depth and block ids). Expect a few missing features; it is a preview, not a finished shader engine.',
  },
  { q: 'Why does the sign-in page say “Minecraft”?', a: 'Falcon uses the Minecraft launcher’s public sign-in identity, as other third-party launchers do, so no registration is needed. Falcon is not an approved application of Mojang’s, and Mojang could change what that identity accepts.' },
  { q: 'Can I use it on a server?', a: 'It joins servers of version 26.3. Some servers kick unknown clients and anti-cheat plugins may object to it; use it at your own risk.' },
  { q: 'Where is the code?', a: 'On GitHub, under the Apache 2.0 licence.' },
];
