# Contributing to Falcon

Thanks for wanting to help. Falcon is a from-scratch C++20/OpenGL reimplementation of the
Minecraft: Java Edition 26.3 client: the menus aim to be pixel-for-pixel the real client's, and the
world is a port of the game's own generator. That shapes what a good change looks like here.

Two documents are worth reading before a first change: [`README.md`](README.md) (what the project
is, how to build it, what matches the game so far) and the design notes under [`docs/`](docs) for
whichever area you are touching (`RENDERING.md`, `GAMEPLAY.md`, `UI.md`, `mods/`).

## Start with an issue

Open an issue (or comment on an existing one) before a large change: a menu that is wrong, a
behaviour that differs from the real client, a crash. A report is much easier to act on with the
evidence attached:

- what you did, what you saw, what the real client does instead;
- the game's own class and method if you can find it (see **Match the game** below);
- for the world generator, a chunk coordinate and a seed;
- for rendering, a screenshot of the game and one of Falcon showing the same thing.

## Building and testing

Windows and Linux are both supported, and both have to build for a change to be merged:

```sh
cmake --preset release
cmake --build --preset release -j 3   # ends by replacing dist/ with the fresh binary
cmake --build --preset check -j 2     # builds and runs every test suite
```

- **`check` must be green.** It is the guard for most of the codebase.
- **The build keeps warnings at zero.** `-Wall -Wextra -Wpedantic -Wshadow` is on; a pull request
  that adds a warning will be sent back for it, not merged with it.
- **Linux is checked by CI** on every push to the default branch (GCC 12 under Xvfb, plus a world
  generated for real). If your change touches shared code, it has to build there too.
- When you test by hand, prefer the hidden and scripted aids over opening a window: `--capture`
  writes a screenshot and exits, `--play`/`--key`/`--press` drive a world without a keyboard, and
  `--assets`, `--data`, `--game-dir` keep the run in a scratch folder. Use a scratch `--game-dir`
  rather than your own `.minecraft`: a test must never write into it.

## Match the game

When a behaviour is the real client's, the change should make Falcon do what the client does, not
what looks right:

- Port it from 26.3, and name the class and method in a comment, so the next reader can check it.
  A decompiler is enough; the game data under `data/minecraft/` (`worldgen/`, `tags/`, ...) is the
  other source, and it is the authority for anything the game generates or lists.
- A guess that happens to look plausible is a bug waiting to be reported. If the real behaviour
  cannot be read out of the game, say so in the comment and in the pull request.
- For the world generator there is a harness that compares Falcon's chunks against chunks the real
  server wrote, block for block: [`tools/terrain/`](tools/terrain/README.md). Use it for any change
  to generation and quote its numbers. Two rules come with it: the reference chunks are never
  edited, and a change that moves blocks from one wrong answer to another is not an improvement.

## What not to add

- **No Minecraft assets, no game code, no extracted game files.** Falcon reads the files of a copy
  of the game the player owns, at run time. Committing an asset, a texture, a sound, a data table
  exported from the game, or a decompiled source file is not an option, whatever its licence
  claims. The same goes for anything that circumvents owning the game: the launcher's sign-in and
  the owned-copy check are the point of it.
- **No personal paths, tokens or screenshots of somebody's data folder.** Never capture the whole
  desktop; capture the game's own window (or use `--capture`).
- **No new shader without its Vulkan twin.** Every GLSL 330 shader in `src/` has a GLSL 450 twin in
  `src/vulkan/shaders/` and they are baked into `src/vulkan/spirv_data.cpp`; `docs/RENDERING.md`
  has the recipe. A pull request that changes one without the other is incomplete.
- **No dependencies that are not pinned.** CMake fetches and pins what the build uses; adding one
  is a separate conversation.

## Commits and pull requests

- **Atomic commits**: one coherent change per commit, with a message that says what changed and
  why. Several small commits are preferred to one large one.
- **Commits carry no tool attribution.** No `Co-Authored-By:` trailers for assistants or editors and
  no "generated with" lines, please: the history reads as if its authors wrote it.
- Keep the pull request about one thing. A fix, a refactor and a feature bundled together cannot be
  reviewed, and will usually be split before it is merged.
- For anything visible, say how you checked it: the commands, and a screenshot where a picture
  answers better than words.
- The launcher's UI is deliberately flat and dark (no gradients, glows, slogans or marketing
  copy) and matches the game's own screens everywhere else. If you are changing it, read
  `launcher/README.md` first and keep it that way.

## Licence

Contributions are accepted under the repository's licence (see [`LICENSE`](LICENSE)). By opening a
pull request you agree that your contribution may be distributed under it. If you are contributing
on behalf of an employer, or the change includes something you did not write, say so in the pull
request before it is merged.
