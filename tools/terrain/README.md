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

**Only fully generated chunks are counted.** The game (and Paper) also writes chunks that only hold a structure start (`Status = minecraft:structure_starts`, all air) and chunks
caught at `biomes`/`terrain`/`initialize_light` while they were being made. `region_status.mjs` reads each chunk's `Status`; the generator waits until every chunk of a square is
`minecraft:full`, and the comparison skips any chunk that is not (and prints how many it skipped). Comparing a structure-start chunk is how a whole chunk can read as air.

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

Before any percentage, the comparison checks its own reading of the game's chunks and refuses to compare a chunk that fails: every chunk must be `minecraft:full`, the blocks it
decodes must agree with the heightmap the game stored in the same chunk (`WORLD_SURFACE`, an independent copy of every column's top block), and a chunk with no heightmap must be
mostly solid (an all-air chunk whose own palettes are all air - the End's void - is valid and compares as air). It prints one `decode check` line per dimension (the bottom of the
world, the top of a column, the share that is not air, and how many of the 256 columns agree with the game's heightmap) so the reading can be checked by eye, and a loud `WARNING`
for every chunk it skips. A chunk that reads as air is a decode failure or a chunk that was never finished - never a 65 % match. A chunk whose heightmap differs in a handful of
columns is compared: lava and water move after the heightmap is made, and the final line counts those chunks.

The compared volume is the **dimension's own** (`dimension_type/*.json`): the Overworld -64..319, the Nether and the End 0..255. That is not the noise settings' range (the Nether
and the End generate rock only in y 0..127 but their chunks are 256 tall, the Nether's roof at 255 included, and their heightmaps are stored at the chunk's height with a logical
cap - the Nether's is 128, so the roof is not part of its heightmap).

## Where it stands (seed 12345, 2026-12-13)

| dimension | chunks compared | the same block | the biggest gap left |
| --- | --- | --- | --- |
| Overworld | 2439 | **96.07 %** | caves the game has and Falcon does not (0.27 %), then gravel/dirt/coal blobs offset by a block or two (0.2 % each) |
| Nether | 999 | **96.61 %** | basalt and blackstone (the deltas' own rock, 1.5 % together) |
| End | 1236 | **99.99 %** | the end-city's obsidian and the chorus stands |

The Overworld was 88.34 % before the decoration's random was corrected (`LegacyRandomSource.nextLong` is two `next(32)` draws, not one 64-bit one: every feature seed of every
chunk was different). The veins, blobs and plants that were "in the wrong place" were all that one line.

## Useful switches

```
falcon_terrain_compare --world <seed-1>\world --seed 1 --data <game data>            # all three dimensions
falcon_terrain_compare ... --dimension overworld --rect -32,-32,31,31 --limit 200    # one dimension, one square, a quick run
falcon_terrain_compare ... --top 10 --csv %TEMP%\terrain.csv                          # more causes per chunk, and the CSV
falcon_terrain_compare ... --rect -145,33,-145,33 --probe granite,-145,33             # one block, per y: the game's against Falcon's
falcon_terrain_compare ... --rect -149,29,-141,37 --probe granite,-145,'*'            # one line per chunk, to find a chunk that agrees
```

`--probe <block>,<cx>,<cz>` answers the question a per-stage count cannot: is *this* block in the same place in both worlds? It prints, per y, how many of the block the game
has, how many Falcon has and how many they share, plus both bounding boxes and centres; `<cz>` as `*` prints one summary line per compared chunk instead. It compares by block
name, not by state, so leaves and logs (which carry a distance and an axis) are not counted as nothing.

`--at <x>,<y>,<z>` prints one column (y +-2) as the game has it next to what each of Falcon's stages left there, then the ring of eight blocks
around the position on both sides. It is the first look at one contested block: which stage wrote Falcon's block, and what stands over and under it.

`--caves <cx>,<cz>` is the same question for the caves the game has and Falcon fills with rock. It splits the missing blocks into water/lava and stone (our aquifer against our
cave), prints what each of Falcon's stages leaves as air under the ground (the fill is the noise caves, the carved stage adds the carvers'), groups the missing blocks into
connected pieces with their boxes, and draws a slice through the biggest: a carver's tunnel is long and thin, a noise cave is a rounded room. Measured with it on seed 12345: in a
plains chunk most of the deficit is water where the game has air (aquifers) while under a mountain it is stone, one piece spanning the whole chunk at y -51..-14; setting the
data's `cave_cheese` noise to a constant in a scratch copy of the data drops that chunk's Falcon cave count from 2604 to 519, and doing the same to `cave_layer` raises it to 6487,
so both cave terms are alive and the difference is in their values, not their presence.

That "water where the game has air" was not the aquifer after all: a block a carver cuts is what the aquifer says for it at a **density of 0**, and "stone" there means the carver
leaves the block alone (`NoiseBasedChunkGenerator.lambda$applyCarvingMask$0`). `falcon_aquifer_probe --data <data> --chunk cx,cz --cells` prints the aquifer's cells — grid
position, centre, level, type and the floodedness read at that centre — and `--column x,z` prints, per block of one column, the four cells that block is decided from, so a fluid
difference can be read as cells rather than blocks.

Two switches on the *client's* side help the same way while a feature is being tracked down, both read from the environment:

* `FALCON_FEATURE_INDEX=<part of a placed feature's id>=<n>` places that feature as if its position in its step's sorted list were `n`. That position is what
  `WorldgenRandom.setFeatureSeed` mixes into the feature's seed, and it is the one thing about `FeatureSorter` that cannot be read out of the data: sweep `n` and the game's own
  chunk says which one it used. (`--probe` and this together are how the ore veins were shown to be misplaced rather than wrongly sized.)
* `FALCON_ORE_TRACE=1` prints every ore vein's origin and angle as it is placed; `FALCON_FEATURE_BIOME_TRACE=1` prints the biomes each chunk decorates with.
* `FALCON_BLOCK_TRACE=x,y,z` prints every write to one position with the decoration pass that made it and the block it replaced; `FALCON_LITTER_TRACE=x,y,z` prints every
  `place_on_ground` (leaf litter) try over one column with the three checks the game makes. Together they answer "who wrote this block, in which pass" — the question a
  difference caused by two passes writing the same cell starts from.

`gen_reference.ps1 -Seed 1,2,3 -OutDir <dir> -Radius 5 -Target overworld:minecraft:swamp,nether:minecraft:basalt_deltas ...` generates a smaller set of places.
`node tools\terrain\region_status.mjs <region folder> [x1 z1 x2 z2] --list` says how many chunks of a square are fully generated and lists the ones that are not (a structure
start, a chunk caught mid-generation), without starting the game. `FALCON_COMPARE_DEBUG=1` makes the comparison print every section it reads (its `Y`, palette size, packed data
length and first entry) and each chunk's non-air count and heightmap agreement; reach for it when a chunk decodes as air.
The old `Falcon --compare-vanilla <world>` still works on the same world as a quick look, but it is **not** the 1:1 check: it looks only at the 16x16 chunks at chunk 0,0 and its
generator never gets the carver stage (`vanilla_compare.cpp` sets no chunk stage), so caves, the game's features and the current decoration are not measured the way the world
session runs them. Use `falcon_terrain_compare` for numbers. (A dedicated server does not write `data/minecraft/world_gen_settings.dat`; `gen_reference.ps1` writes the one field
`--compare-vanilla` reads — `seed_settings.mjs` — so the old tool still finds the right seed.)

## Rules this harness follows

* **The reference chunks are never edited.** The comparison is the guard: a change that makes the percentage worse is not an improvement, and a change that only moves blocks from
  one wrong answer to another is not either.
* The reference files are game data: they stay in the scratch folder (`%TEMP%` by default, or a folder under `tools/` that is gitignored), never in the repository.
* The comparison never generates a chunk the game did not save, and never compares a block Falcon's registry cannot name as if it were air.
