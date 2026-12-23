# Falcon client details

Screens, options, resource packs, sound, startup, the command line and the code layout — the details that used to live in the README.

## Game assets

Falcon does **not** ship or modify any Minecraft files and never opens the client jar. It reads
an *unpacked* `assets` folder (the one that contains `minecraft/textures`, `minecraft/lang`, ...).

On startup it looks for assets in this order:

1. `--assets <dir>`
2. the `FALCON_ASSETS_DIR` environment variable
3. the Falcon launcher's own install, `%LOCALAPPDATA%\Falcon\game\26.4\assets` (it downloads and
   unpacks the game there; the data tables sit next to it), so running `Falcon.exe` directly works
   after the launcher has installed the game
4. on Windows, the newest `26.4\assets` tree that another launcher has already unpacked under
   `%APPDATA%` (a fallback for development)

A plain `.minecraft` folder is not enough: the title screen needs the button sprites, logo, font
sheets and `en_us.json`, which the launcher keeps inside the client jar rather than in
`.minecraft/assets` (that tree is packed `indexes`/`objects`, not the unpacked files).

## What matches the 26.3 client

- Window defaults to 854x480; GUI scale is the game's "auto" scale (largest integer scale that
  keeps at least 320x240 GUI units), so the menu is laid out in the same units.
- Panorama: six faces on a cube map, 85 degree FOV, 10 degree pitch, spinning at 0.1 degrees per
  game tick of real time; the 1x1 overlay texture is drawn over it.
- Logo (256x44 from `minecraft.png`) + edition badge, rotating/pulsing yellow splash text with the
  game's special-day texts, `Minecraft 26.4`, and at the bottom right "not affiliated with Mojang"
  (this client's own line, plain text, in place of the game's copyright notice). Minecraft Realms
  is shown locked: Realms is not implemented (Falcon talks to Mojang only to check that the account owns the game and to join servers in online mode).
- Quit Game closes the window.
- Options... opens the Options screen: the panorama keeps spinning behind a 6-pass box blur
  (the game's default "Menu Background Blur" of 5) and a 25% black tint, a "FOV: Normal" slider
  (30-110, drag or click), Online..., nine of the game's ten settings buttons in the same 2x5 grid,
  and Done. Done and Escape return to the main menu. Telemetry & Data is not shown (this client
  sends none, so its cell is left empty); the last button, Credits & Attribution in the game, is
  **Falcon Extras**. Each button opens its screen.
- **Music & Sounds** (Options â†’ "Music & Sounds..."): a volume slider per sound category (Master
  full width, the rest two per row, "Master Volume: OFF" only at exactly 0%), Device, Closed
  Captions, Directional Audio, Music Frequency and Music Toast. The rows scroll at the default
  window size (mouse wheel 12px per notch, draggable scrollbar). Sliders apply live, click on
  release, and on the title screen play each category's preview sound; cycle buttons step on click
  and go backwards on shift+click.
- **Resource Packs** (Options â†’ "Resource Packs..."): Available and Selected lists with the game's
  three built-in packs (Default, High Contrast, Programmer Art) plus anything in
  `.minecraft/resourcepacks` (folders and zips, with icon, title and two-line description). Hover a
  row for the select / unselect / move arrows; the search box filters live; Done and Escape keep the
  selection for the session, and Done **loads the packs** (see below).
- **Falcon Extras** (Options â†’ "Falcon Extras"): Falcon's own settings, starting with **Zoom
  Keybind** (Not Bound until you pick one; Reset is the Escape key while it waits). Held in a
  world, it narrows the view to 4x; the wheel zooms further in or back out while it is held, from
  10x (as narrow as a spyglass) to 2x. The look slows with the zoom, and the far LODs in the view
  are drawn as real chunks, exactly like a spyglass's (the cone of chunks it makes follows the
  zoom).
- The badge under the logo reads **C++ EDITION**. It is generated at startup from the game's own
  `edition.png` (EDITION unchanged, C = the letter E without its middle arm, + drawn with the
  font's outline and extrusion rules), so the lettering matches; the file on disk is untouched,
  and if the texture isn't the expected 512x64 badge the original is kept.
- Buttons: nine-slice sprites driven by their `.mcmeta`, normal/highlighted/disabled states,
  centred labels with the 1px shadow, the Friends / Language / Accessibility icon row,
  pointing-hand / not-allowed cursors.
- First screen after launch fades in over 2 s (panorama immediately, logo and widgets from 1 s).

## UI library

Every screen is built from `falcon_ui` (see `docs/UI.md`): a screen's `init()` adds its widgets with
one-line helpers (`addButton`, `addIconButton`, `addLockedButton`, `addLabel`, `addEditBox`,
`addSlider`), positioned with `layout::` and `metrics::`; settings screens derive from `ListScreen`
and just list their rows. The library knows nothing about the game: it gets translations, the font
and the menu backdrop through the `UiContext` interface the game implements.

## Options screens

All of these follow the 26.3 layouts and strings (read from the game's classes), with tooltips
(a purple-framed box like the game's, wrapped at 170 px):

- **Music & Sounds**, **Resource Packs** (see above)
- **Skin Customization**, **Chat Settings**, **Accessibility Settings**, **Online Options** (the
  friends section is shown but inactive: it needs a signed-in account)
- **Video Settings** (Display, Quality & Performance with the Preset slider that rewrites its 17
  options, Preferences), **Controls**, **Mouse Settings**. The **Graphics API** button offers OpenGL and Vulkan (no "Default"; Metal
  is meant to follow). Both draw the game; when Vulkan cannot be used the window falls back to OpenGL and the start-up log says why. How the Vulkan
  renderer works, how it was checked and what is not done is in [docs/RENDERING.md](RENDERING.md). The Video Settings screen has tabs down the left (Display, Quality & Performance, Preferences, LODs).
- **Key Binds** (Controls â†’ "Key Binds..."): all 62 actions of the 26.3 client in the game's eight
  categories (Movement, Miscellaneous, Multiplayer, Gameplay, Inventory, Creative Mode, Spectator,
  Debug) plus Falcon's own (**Zoom**, under a "Falcon" heading after them; a mod's keys come after
  that), sorted by their names in the current language like the game does, each with its key button
  and a Reset button. Click a key button (it reads `> KEY <`, underlined), then press a key or click
  any mouse button to bind it; Escape unbinds and leaves the screen open (a second Escape closes it).
  A key used by another action is marked: a yellow bar, `[KEY ]` in yellow brackets and a tooltip
  "This key is also used for: ..." (two actions that both still sit on their default key, like the two
  F3 debug keys, never flag each other). Reset greys out on a default key; Reset Keys at the bottom
  restores everything and greys out when nothing differs. Labels wider than the button scroll
  back and forth. Key names are what the key prints on **your** keyboard layout, as in the game (on
  an AZERTY keyboard the default "Walk Forward" shows as Z). The bindings are saved to
  `falcon_options.txt` as `key_key.jump:key.keyboard.space` lines, the game's own format.
  In a world the movement, jump, sneak, sprint, attack, use, pick block, hotbar and debug-screen bindings are the ones in use; the
  rest (F11, F2, chat, inventory, ...) have nothing to act on yet.
- **Language**: all 143 languages the game ships, ordered by code with a search box, the accuracy
  warning, and Font Settings. Done (or double-click / Enter) loads the chosen language in the
  background and swaps it in live, with English underneath so any missing line stays English; the
  choice is saved. `--language de_de` starts in another language.
- On the title screen the three icons under Minecraft Realms open Online Options (friends),
  Language and Accessibility Settings.

Options with a visible effect here act on the running client: GUI Scale, Fullscreen, VSync, Max
Framerate, Menu Background Blur, Panorama Scroll Speed, Hide Splash Texts and High Contrast (which
selects the High Contrast pack). The rest are stored but only matter once there is a world.

**Settings are saved** to `falcon_options.txt` in the game folder (never your real `options.txt`)
whenever a screen is left and when the game closes, and loaded at start-up, including the
selected resource packs and audio device. Automated `--capture` runs only save when given their
own `--game-dir`.

## Resource packs

Selected packs are layered over the game's assets (folders and `.zip`s; a pack later in the list
overrides an earlier one, the Default assets are the bottom layer). They apply to everything the
client loads: GUI sprites and their `.mcmeta`, title textures, the panorama, fonts, language files
(merged key by key), `sounds.json` (merged; `"replace": true` replaces an event) and the sound
files, and `splashes.txt`. Loading is built not to be noticed:

- Zips are memory-mapped, so opening one reads only its table of contents and costs almost no RAM.
- A background thread works out which files the new pack stack actually changes (a file that comes
  from the same place as before is skipped) and decodes only those, on a few threads.
- The main thread only uploads, in slices of about 2 ms per frame (the panorama cube map is built
  on the side, a face per frame), then swaps everything in between two frames. Until then the old
  resources keep working; afterwards every texture and sprite already on screen shows the new
  picture. Choosing again while one is loading replaces it.
- Measured here: High Contrast (4 files) 4.5 ms in the background and 1 ms on the main thread; a
  pack that replaces the whole panorama plus the language file 43 ms and 11 ms (worst single frame
  3.2 ms). The `[falcon] resource packs applied` log line reports it for every load.

## Sound and music

Sound comes from the game's own files: `sounds.json` maps events to weighted `.ogg` files, decoded
with stb_vorbis and played through a small software mixer on a miniaudio output device.

- Buttons play `ui.button.click` on press (volume 0.25, UI category); sliders click on release.
- Menu music follows the game's `MusicManager`: the first track starts 5 s in, then a random
  1-30 s gap after each track; tracks are picked by the weights in `music.menu` (the five
  `music/game` tracks at volume 0.4, the four `music/menu` tracks at 1.0), never looped, and keep
  playing across screens.
- Volumes are the game's: `clamp(volume) * clamp(category slider * master slider)`.
- `--mute` silences everything; `--capture` runs are silent unless you add `--audio`.
  `--audio-test` plays a click and a music track through the real device and reports.
- **Output device**: the Device button in Music & Sounds cycles *System Default* and every output
  Windows reports (shift+click goes back). With only one output there is nothing to choose, so the
  button does nothing. The list is gathered and the switch is done on a background thread (about
  30-50 ms; the click returns in microseconds), playing sounds carry over even if the new device
  runs at another sample rate, and a device that cannot be opened leaves the current one playing.
  `--audio-devices` checks the whole thing without making a sound.

## Command line

| Option                  | Description                                                    |
| ----------------------- | -------------------------------------------------------------- |
| `--assets <dir>`        | Unpacked game assets (folder containing `minecraft/`)          |
| `--size <W>x<H>`        | Initial window size (default `854x480`, the game's default)    |
| `--capture <file.png>`  | Save one frame as a PNG and exit (used to check rendering)     |
| `--capture-after <s>`   | Seconds to run before capturing (default `4`; fade-in is 2 s)  |
| `--seed <n>`            | Fix the random splash text                                     |
| `--mouse <X>,<Y>`       | Fake cursor position in window pixels, e.g. to capture a hover |
| `--click <X>,<Y>@<s>`   | Inject a left click at that window position after `<s>` seconds (repeatable) |
| `--press` / `--release <X>,<Y>,<B>@<s>` | Press or release mouse button `B` (0 left, 1 right, 2 middle) there (repeatable: scripted drags and right clicks) |
| `--move <X>,<Y>@<s>`    | Move the pointer there (repeatable) |
| `--shift`               | Treat shift as held (a shift-click) |
| `--give <item>[:n[:wear]]` | With `--play`: put items in the inventory once the world is ready (repeatable), e.g. `--give diamond_pickaxe:1:700` |
| `--gamemode <mode>`     | `survival` or `creative`, instead of what the world says |
| `--drop-from <blocks>`  | Lift the player that far once the world is ready and let them fall (to test fall damage and the death screen) |
| `--vitals <h>,<f>,<l>,<p>` | What the survival bars show, for screenshots: health (20 = full), food (20), experience level, progress 0..1 (e.g. `13,7,12,0.45`) |
| `--java-edition`        | Keep the original "JAVA EDITION" title badge (default is "C++ EDITION") |
| `--scroll <X>,<Y>,<DY>@<s>` | Inject a mouse-wheel turn (`DY` > 0 is up) at that position   |
| `--type <text>@<s>`     | Inject typed characters (e.g. into the pack search box)        |
| `--key <code>@<s>`      | Tap a key by GLFW code (`256` = Escape); `@<s>+` only presses it and `@<s>-` only lets it go, so a chord like F3 + F4 is `292@1+ 293@1.5 292@2-`. A key held that way also counts as held for walking (`87@3+ 87@6-` walks forward for three seconds), and `--press` / `--release` do the same for a mouse button |
| `--mute` / `--audio`    | No sound / sound even while capturing (captures are silent)    |
| `--music-toast`         | Show the "now playing" toast when a track starts (game default: off) |
| `--audio-test`          | Play a click and a music track through the real device, report |
| `--audio-devices`       | List the output devices and switch to each one silently, report |
| `--game-dir <dir>`      | The `.minecraft` folder to use (its `resourcepacks/` lists the packs) |
| `--packs <ids>@<s>`     | Select resource packs after `<s>` seconds, like closing the packs screen (e.g. `high_contrast@2`, `file/My.zip@2`, or `@2` for none) |
| `--background`          | Hidden, unfocused window; implied by `--capture`, so automated runs never pop up over your game |
| `--mem-report`          | Print the process's RAM use after each loading step |
| `--play <folder>`       | Open this world of `<game dir>/saves` right away |
| `--cam X,Y,Z,YAW,PITCH` | Put the player there and let them fly (for screenshots) |
| `--edit X,Y,Z,BLOCK`    | Set a block once the world is ready, e.g. `16,-61,0,air` (repeatable) |
| `--bench <seconds>`     | With `--play`: fly a fixed path, print frame times and RAM, exit |
| `--fps-test <seconds>`  | With `--play`: run the Highest FPS Test that long, print the rate, exit (nothing is drawn but the label) |
| `--render-distance N@S` | Set the Render Distance option to N after S seconds (to watch the world shrink or grow) |
| `--hold-loading <s>`    | With `--play`: keep the "Loading terrain..." screen up for at least this long (for screenshots) |
| `--capture-loading`     | With `--play --capture`: capture without waiting for the world to be ready, i.e. the loading screen itself |
| `--compare-vanilla <dir>` | Compare the terrain with a world the real game made (see below), print the report and exit |
| `--audit-lighting`      | Mesh every block beside stone pillars with Smooth Lighting on and off, list the ones that are not smooth-lit, and exit |

## No terminal window, the Falcon icon

`Falcon.exe` is a GUI-subsystem program, so double-clicking it opens only the game window. If you
start it from a terminal the log output still appears there; startup failures (e.g. assets not found)
show in a message box. Configure with `-DFALCON_CONSOLE=ON` to keep a console window instead.

The icon is the Falcon logo (`resources/falcon_icon.png`, a transparent 512 px master). At build time
`tools/make_ico.cpp` scales it to 16, 24, 32, 48, 64, 128 and 256 px and packs them into an `.ico`, which
is linked into `Falcon.exe` (Explorer, the pinned taskbar shortcut) together with the file's version
information (the name Task Manager shows). The window picks its own title-bar and taskbar sizes from the
same resource at run time, so it is sharp at any display scaling. To change the icon, replace the PNG
(square, at least 256 px) and rebuild.

On Windows the window's title bar and caption buttons are dark (the DWM "immersive dark mode" attribute,
Windows 10 version 1809 and later), to match the menus, whatever the system theme is.

## Start-up speed

The first frame is on screen about **200 ms** after the process starts (it was about 430 ms;
`--mem-report` prints a timeline of every step with the time since process start). The reading and
decoding that needs no OpenGL (language, font, `sounds.json`, splash texts, the six panorama pictures,
the title badge, the window icon) runs on a small worker pool while the main thread creates the window
and the GL context, which is the slowest single step (mostly the graphics driver). The window is
created hidden and shown with its first finished frame, so no blank window flashes, and the audio device
opens in the background: sounds are silent no-ops for the first moment after launch. The saved audio
device is now applied at start-up. What is left is mostly driver start-up and the first shader compile.

## Memory

About 25-40 MB resident after start-up (it was 119 MB): the panorama and font are loaded face by
face, `sounds.json` is parsed as a stream instead of building a throw-away tree, and once the first
frame is drawn the pages start-up no longer needs are handed back to the OS. Committed address
space (about 130-145 MB, mostly graphics-driver reservations) is unchanged. `--mem-report` shows the
cost of each loading step.

## Known gaps

* Edit and Re-Create on a world; reading the region files of worlds made by Minecraft (Falcon opens such a world with a generated world of the same seed instead; nothing in its folder is written).
* The editors behind Create New World's Customize button (Superflat and Single Biome), and the Alt-key "Debug Mode" world type.
* LAN world discovery, the Realms screens (the button is locked), the Realms notification overlay, keyboard focus navigation (Tab) in the menus, the `<NAME> IS YOU` splash, italic text, and right-to-left text handling (Arabic and Hebrew show in logical order, unshaped).
* Some screens and systems are approximations or still have gaps listed in [GAMEPLAY.md](GAMEPLAY.md) (for example the fortress layout, the cartography table, lectern and crafter windows, and several mob animations).
* Incompatible resource packs show the red warning row, but selecting one skips the game's confirmation dialog; pack overlays and `pack.mcmeta` filters are not read; dropping files onto the window to add packs is not implemented.

Text outside the bitmap font sheets (CJK, Hindi, Thai, ...) uses the game's Unifont data, decoded the first time a character needs it (about 6 MB of RAM once used) and drawn from an on-demand atlas. Long button labels are cut with "..." instead of scrolling.
