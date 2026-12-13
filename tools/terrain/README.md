# The 1:1 terrain check

Does Falcon's world generator make the blocks the real game makes? This harness answers it with numbers instead of opinion: it has the **real server** (Paper 26.3, headless)
generate reference chunks for a seed, then compares Falcon's chunks against them block for block, and attributes every difference to the stage of the generator that made it.

Nothing here is committed game data: the reference chunks live in a scratch folder (`%TEMP%` by default), and the harness never touches the player's `.minecraft` or Falcon folders.

## What it does not need

No Minecraft client, no window, no display, no graphics card. The server runs with `--nogui`, its console is the script's stdin, and the chunks are written as ordinary region
files. The comparison runs Falcon's generator as a tool, with no OpenGL and no world screen.

## One command

```
powershell -File tools\terrain\run.ps1 -AcceptEula
```

That generates the reference chunks for seeds 1, 2 and 3 (the places listed below, in all three dimensions), then runs the comparison and writes
`%TEMP%\falcon-terrain\report-seed-<n>.txt` (and a `.csv` per seed). It needs the comparison tool, which the ordinary build does not make:

```
cmake --build build --target falcon_terrain_compare -j 3
```

The server needs `eula=true` in its scratch folder: `-AcceptEula` is **your** agreement to Mojang's EULA (https://aka.ms/MinecraftEULA) for that folder. Without it the script stops.

Default paths (override with parameters): the Paperclip jar `%TEMP%\paper-26.3-273.jar`, its installation `%TEMP%\paper26` (the `libraries\` and `versions\` it made), Java
`C:\Program Files\Java\jdk-25\bin\java.exe`, the game data `%LOCALAPPDATA%\Falcon\game\26.3` (the folder that holds `data/` and `assets/`).

## What is generated

`gen_reference.ps1` starts the server and asks **the server itself** where each place is (`/locate biome`), so a seed decides where the swamp and the jungle are:

| dimension | place |
| --- | --- |
| Overworld | the square at chunk 0,0 (`origin`), plains, windswept hills, desert, swamp, ocean, jungle, cold ocean (icebergs; a 15x15 square), deep dark, dripstone caves |
| Nether | the square at 0,0, nether wastes, crimson forest, soul sand valley, basalt deltas |
| End | the main island (0,0), end highlands, end midlands, small end islands, end barrens |

Each place is an 11x11 square of chunks (121 chunks; the cold ocean is 15x15) force-loaded with `/forceload add`, saved with `/save-all flush`, and released. The server writes
`world\dimensions\minecraft\{overworld,the_nether,the_end}\region\*.mca` plus `manifest.json` (what was found and how many chunks were written) and the whole console log.

## What the comparison prints

`compare.cpp` (the `falcon_terrain_compare` tool) walks **every chunk the region files hold** and prints, per chunk:

* the biome (the game's own, at the ground), the percentage of blocks whose **block name** agrees, and the percentage whose **state** agrees too (a stair's facing is a state);
* how many differences fall in each stage: `terrain`, `surface`, `carver`, `feature`, `structure` (and `decoration` for the Nether and the End), plus `state`, `missing`, `unexplained`;
* the biggest cause(s): the game's block, Falcon's block, the count, the height range, and an example coordinate.

The attribution is measured, not guessed: the chunk is made five times through the generator's own stages (the fill alone, with the surface rules, with the carvers, with the
features, with the buildings), and a difference goes on the stage whose block changes what the game has. A block the game has and no Falcon stage ever makes is reported as a
`feature` (a plant, ore, sculk ...) or a `structure` (a building material) the port does not make, or as `unexplained` when it is the rock itself (the terrain base differs).

Then it prints a table of causes by block count for the dimension, one line per biome, and one table over all dimensions. `--csv <file>` writes one row per chunk for a
spreadsheet (`seed,dimension,chunk_x,chunk_z,biome,compared,same_name,same_state,unknown,<9 stage counts>,top_cause,top_count,example`).

The `unknown` column is the number of blocks in states Falcon's registry cannot read: they are **not** counted as matches and **not** compared (they are named at the end of
the run). A 100 % match is only meaningful when that number is 0.

## Useful switches

```
falcon_terrain_compare --world <seed-1>\world --seed 1 --data <game data>            # all three dimensions
falcon_terrain_compare ... --dimension overworld --rect -32,-32,31,31 --limit 200    # one dimension, one square, a quick run
falcon_terrain_compare ... --top 10 --csv %TEMP%\terrain.csv                          # more causes per chunk, and the CSV
```

`gen_reference.ps1 -Seed 1,2,3 -OutDir <dir> -Radius 5 -Target overworld:minecraft:swamp,nether:minecraft:basalt_deltas ...` generates a smaller set of places.
The old `Falcon --compare-vanilla <world>` still works on the same world as a quick look, but it is **not** the 1:1 check: it looks only at the 16x16 chunks at chunk 0,0 and its
generator never gets the carver stage (`vanilla_compare.cpp` sets no chunk stage), so caves, the game's features and the current decoration are not measured the way the world
session runs them. Use `falcon_terrain_compare` for numbers. (A dedicated server does not write `data/minecraft/world_gen_settings.dat`; `gen_reference.ps1` writes the one field
`--compare-vanilla` reads — `seed_settings.mjs` — so the old tool still finds the right seed.)

## Rules this harness follows

* **The reference chunks are never edited.** The comparison is the guard: a change that makes the percentage worse is not an improvement, and a change that only moves blocks from
  one wrong answer to another is not either.
* The reference files are game data: they stay in the scratch folder (`%TEMP%` by default, or a folder under `tools/` that is gitignored), never in the repository.
* The comparison never generates a chunk the game did not save, and never compares a block Falcon's registry cannot name as if it were air.
