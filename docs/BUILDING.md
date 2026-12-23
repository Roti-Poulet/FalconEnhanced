# Building Falcon

```sh
cmake --preset release          # once (fetches the pinned dependencies)
cmake --build --preset release  # every build ends by replacing dist/ with the fresh Falcon.exe
cmake --build --preset check    # builds and runs the unit tests (not part of the normal build)
```

**Play and test from `dist/`**: wherever the intermediates are, each build deletes `dist/` and puts
the new `Falcon.exe` there (if the old exe is still running the build says so; close it and
build again). Everything else lives in `build/`, which you can delete at any time. `dist/` and
`build/` are git-ignored.

The default build is **Release** (optimised, stripped, about 2.4 MB). The `debug` preset gives a
big exe with symbols for a debugger; it shares `build/`, so switching presets rebuilds.

Dependencies (GLFW 3.4, nlohmann/json, stb, miniaudio) are fetched by CMake at configure time and
pinned, and never re-fetched once present. Build speed: `ccache` is used automatically when
installed (objects are cached outside the project, so a deleted `build/` rebuilds in seconds);
compiling stays light with `cmake --build --preset release -j 3`.

## Linux

Falcon builds and runs on Linux (x86-64; the build is checked on every push on Ubuntu 22.04 with GCC 12, and the programs it makes run on any distribution with glibc 2.35 or newer).
It needs GCC 12 or newer (or another C++20 compiler), CMake 3.20, Ninja and the development packages below (Debian and Ubuntu names):

```sh
sudo apt install g++ cmake ninja-build pkg-config libssl-dev libgl1-mesa-dev \
    libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev \
    libxkbcommon-dev libwayland-dev wayland-protocols extra-cmake-modules

cmake --preset release -DFALCON_STATIC_OPENSSL=ON
cmake --build --preset release     # -> dist/Falcon
```

`-DFALCON_STATIC_OPENSSL=ON` puts OpenSSL (the cryptography of a server in online mode and the HTTPS to Mojang) inside the program, so it needs nothing but the C library; without it the
system's `libssl` is used. The window is GLFW's, on X11 or Wayland as the session is (the X11 and Wayland libraries are loaded when the program starts, not linked), the graphics are the driver's
OpenGL (4.5 when the driver has it, else 3.3: Mesa, NVIDIA and AMD all do) and the sound goes through PulseAudio, PipeWire or ALSA, whichever is there.

Folders: the game folder (options, worlds) is `~/.minecraft`, like the real game's; what Falcon keeps for itself (the launcher's downloads, extra resource packs, the chat keys) is in
`$XDG_DATA_HOME/Falcon`, which is `~/.local/share/Falcon` unless that variable says otherwise. The `FALCON_*` variables and the options below are the same as on Windows. What differs:

- no icon resource and no dark title bar: the window class and app id are `falcon`, and the desktop gets the icon from the application menu entry the launcher adds;
- error messages that Windows shows in a message box go to the terminal, and to a `zenity`, `kdialog` or `xmessage` dialog when one is installed and a display is there;
- `--borderless` has no way to move the window (it needs the title strip that only the Windows build adds).

The launcher needs GTK 3, WebKitGTK 4.1 and Node.js besides: `cmake --preset release -DFALCON_BUILD_LAUNCHER=ON`, then `cmake --build --preset launcher` (see [launcher/README.md](../launcher/README.md)).

## Code layout

The code is three libraries, each depending only on the one before it (the build enforces this):

```
Falcon/
â”œâ”€â”€ CMakeLists.txt, CMakePresets.json
â”œâ”€â”€ docs/UI.md          how to use the UI library: add a button, a screen, a settings screen
â”œâ”€â”€ docs/mods/        the mod API Falcon runs (WebAssembly, sandboxed): docs/mods/README.md
â”œâ”€â”€ include/falcon/ + src/
â”‚   â”œâ”€â”€ util/ assets/ text/ gfx/ platform/
â”‚   â”‚                   falcon_base  - asset reading + layered resource packs, fonts, OpenGL, the window,
â”‚   â”‚                                NBT read/write, styled (coloured) text
â”‚   â”œâ”€â”€ ui/             falcon_ui    - the Minecraft-style UI library: widgets, Screen, ListScreen,
â”‚   â”‚                                ConfirmScreen, ScrollList, tooltips, layout helpers, UiContext
â”‚   â””â”€â”€ game/ audio/ packs/ world/ net/ render/ resource_reloader  client.cpp
â”‚                       falcon_core  - the game: every concrete screen, sound, packs, worlds,
â”‚                                    servers.dat, server status pings, the loop
â””â”€â”€ tests/              unit tests for everything that needs no GL context (CTest)
```

## Contributing

Issues and pull requests are welcome; [`CONTRIBUTING.md`](../CONTRIBUTING.md) says what a change has to
clear (the check suite green, warnings at zero, both the Windows and the Linux build), how to check
world-generation changes against the real game with [`tools/terrain/`](../tools/terrain/README.md), and
what is never committed here (game assets, extracted data tables, personal paths).
