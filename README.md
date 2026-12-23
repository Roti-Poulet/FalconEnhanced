# Falcon

**A from-scratch C++20 reimplementation (OpenGL, Vulkan and Direct3D fallbacks) of the Minecraft: Java Edition client (26.4)** — the menus, the options screens, and a real singleplayer world with a port of the game's own terrain generator, lighting, physics, inventory, mobs and dimensions. It starts in **16 MB** and a **32-chunk world settles at about 1 GB** (more while it loads).

![A chasm and a lake, rendered by Falcon](docs/screenshots/03-cinematic-chasm.jpg)

More screenshots: `docs/screenshots/`. They show the game's own textures, read from your installation at run time.

## What it is

* **The client's screens**, laid out like the 26.3/26.4 ones: title screen with panorama, Singleplayer and Create New World, Multiplayer, all Options screens, key binds, languages and resource packs.
* **Singleplayer** on a ported world generator: the Overworld's noise terrain, aquifers, surface rules, features and structures; the Nether and the End with their features, structures, mobs, the End fight, portals and gateways; a chunk light engine, smooth lighting, biome tints, flowing water, the game's player physics at 20 ticks a second, survival health/food/XP, block breaking/placing, inventories, crafting, containers and furnaces, redstone, commands, villagers, enchanting, brewing and more. Details are in [docs/GAMEPLAY.md](docs/GAMEPLAY.md) and [docs/SINGLEPLAYER.md](docs/SINGLEPLAYER.md).
* **Multiplayer** with the 26.3 protocol (777): server list pings, joining, remote chunks, entities, blocks, inventory, chat/command signing and online-mode login. See [docs/MULTIPLAYER.md](docs/MULTIPLAYER.md).
* **Rendering and performance**: an OpenGL renderer with occlusion culling, multi-draw, greedy meshing, mip-mapped texture arrays, Distant-Horizons-style LODs in all three dimensions, a Vulkan backend and Direct3D backends. Numbers and methods are in [docs/RENDERING.md](docs/RENDERING.md) and [docs/performance.md](docs/performance.md).
* **Small and fast**: a few MB of RAM at the menu, shrinking mesh buffers, compressed copies of unloaded chunks, background chunk generation and LOD building. Startup, memory and the full command-line reference are in [docs/CLIENT.md](docs/CLIENT.md).

## Not affiliated, and nothing of Minecraft is in here

Falcon is an independent project, **not** made by or affiliated with Mojang or Microsoft; Minecraft is their trademark.
This repository contains **no Minecraft assets, code or data**: no textures, sounds, language files, models, jar files, worlds or generated game data. Falcon reads the files of a copy of the game **you** own, at run time. Without one it cannot run, and tests that need the game's data skip themselves.

The one published piece of the game's data is not in the repository but on the **GitHub release**: `falcon-data-26.3.zip` (about 2.4 MB of data tables the singleplayer world reads). The launcher downloads it and checks its SHA-256; it contains no textures, sounds or code.

## Downloading

The launcher is on the [GitHub release](https://github.com/itarqos5/Falcon/releases): take `FalconLauncher-Windows-x64.zip` (Windows) or `FalconLauncher-linux-x86_64` (Linux), and check them against `SHA256SUMS.txt` (or the `.sha256` file next to the Linux one). Builds, signing and verification are described in [docs/RELEASE.md](docs/RELEASE.md).

## Game assets

Falcon does **not** ship or modify any Minecraft files and never opens the client jar. It reads an *unpacked* `assets` folder (the one containing `minecraft/textures`, `minecraft/lang`, ...). The launcher downloads and unpacks the game for you (under `%LOCALAPPDATA%\Falcon\game\26.4\assets` on Windows), so running `Falcon.exe` directly works afterwards; `--assets <dir>` and `FALCON_ASSETS_DIR` point it elsewhere. The full search order and requirements are in [docs/CLIENT.md](docs/CLIENT.md).

## Build and run

```sh
cmake --preset release          # once (fetches the pinned dependencies)
cmake --build --preset release  # builds and replaces dist/Falcon.exe
cmake --build --preset check    # builds and runs the unit test suites
```

The default build is Release (optimised, stripped, about 2.4 MB); `debug` gives symbols and shares `build/`. `dist/` and `build/` are git-ignored: play from `dist/` (or `dist/Falcon` on Linux). For the launcher: `cmake --preset launcher`, then `cmake --build --preset launcher` (it embeds the client; see [launcher/README.md](launcher/README.md)).

Linux requirements, dependencies, build options, the code layout and contributing rules are in [docs/BUILDING.md](docs/BUILDING.md) and [CONTRIBUTING.md](CONTRIBUTING.md).

## Documentation

* [docs/CLIENT.md](docs/CLIENT.md) — screens, options, resource packs, sound and music, the command line, startup, memory and known gaps
* [docs/SINGLEPLAYER.md](docs/SINGLEPLAYER.md) — worlds, playing a world, items, inventories, containers and crafting
* [docs/GAMEPLAY.md](docs/GAMEPLAY.md) — world generation, features and structures, mobs, day/weather, the Nether and End, redstone, commands, effects
* [docs/MULTIPLAYER.md](docs/MULTIPLAYER.md) — the server list and joining a server
* [docs/RENDERING.md](docs/RENDERING.md) — OpenGL, Vulkan, shaders, LODs and rendering internals
* [docs/performance.md](docs/performance.md) — measured rendering, memory and startup work
* [docs/TERRAIN.md](docs/TERRAIN.md) — comparing Falcon's world with the real game and with vanilla
* [docs/LOGS.md](docs/LOGS.md) — client logs and crash reports
* [docs/UI.md](docs/UI.md) — the UI library; [docs/JVM.md](docs/JVM.md) — the mod VM; [docs/mods/README.md](docs/mods/README.md) — the mod API; [docs/anticheat.md](docs/anticheat.md) — the server anticheat test rig
* [tools/terrain/README.md](tools/terrain/README.md) — the terrain comparison rig

## License

Falcon is licensed under the [Apache License, Version 2.0](LICENSE). It contains no Minecraft assets or game code: it reads the files of a copy of the game that the player owns (and the data tables of the release, see above). Minecraft is a trademark of Mojang AB / Microsoft; Falcon is not affiliated with them.
