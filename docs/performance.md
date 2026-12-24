# World rendering performance

What changed in the world renderer, how it was measured, and what did and did not help. Measured on a Ryzen 5 5600G with an AMD RX 580 2048SP, at the game's
default 854x480 window; the same GPU time at 1920x1061 showed that the world pass here is bound by geometry, not by pixels.

## Result

The same fixed flight (`--bench 30`: 24 blocks a second over the terrain, 25 blocks above the ground), the old renderer against the new one, two runs each (they
agree to within 1%). "GPU" is the world pass as measured by an OpenGL timer query; "CPU" is the game's work per frame (average).

| Render distance | | GPU world pass | CPU per frame | Quads drawn | Sections drawn | Draw calls |
| --- | --- | --- | --- | --- | --- | --- |
| 16 | old | 3.40 ms | 1.60 ms | 485,000 | 1,539 | ~4,400 |
| 16 | new | **2.65 ms** (-22%) | **1.22 ms** (-24%) | 388,500 (-20%) | 872 | **3** |
| 32 | old | 9.60 ms | 3.68 ms | 1,683,000 | 5,823 | ~17,000 |
| 32 | new | **6.40 ms** (-33%) | **2.36 ms** (-36%) | 1,225,000 (-27%) | 2,790 | **3** |

If nothing else limited it, that is about 104 fps -> 156 fps at render distance 32 (1000 / the slower of CPU and GPU).

The picture is unchanged: with occlusion culling and multi-draw on, the frames captured at 12 camera poses (open air, near the ground, inside rock) are
**pixel-identical** to the old renderer's (0 differing pixels). The light map change below differs by at most 1/255 in a channel.

## What was done

* **Occlusion culling.** The mesher records, for every section, which of its six faces can see each other through it (a flood fill through the cells that do not
  block sight: `SectionMesh::visibility`). The renderer keeps those masks in a dense grid and each frame walks from the camera's own section outwards through the
  faces that connect (Sodium-style: it never turns back on a direction, and only walks sections in view). A cave under the ground or a valley behind a hill is never
  drawn. Sections that are not meshed yet count as open, so nothing is hidden by something unknown. With the camera inside solid rock the walk is skipped and
  everything in view is drawn, as the game does. The walk also replaced the per-frame scan and sort of every section, which is why CPU time fell too.
* **Multi-draw.** On an OpenGL 4.3+ context (the window asks for 4.5 and falls back to 3.3) a whole pass is one `glMultiDrawElementsIndirect`: one command per run of
  quads, and the section's place comes from an instanced attribute chosen by each command's base instance. Up to ~17,000 calls a frame became 3. The one-call-per-run
  path is still there for 3.3 contexts.
* **Light map as a 16x16 picture.** The shader's per-pixel light arithmetic (divisions, a 4th power) became one filtered texture read; the picture is made again when
  the Brightness option changes. It is also what the game itself does.
* **Face direction from the mesh.** The carried-light lookup (holding a torch) took the face normal from screen derivatives; the mesher's own direction is now stored
  in a spare vertex byte and used instead.

## What did not help (and was not kept)

* **Merging draw commands, a smaller or differently fetched vertex.** GPU time follows the number of quads drawn (about 5 ns each), not the number of commands
  (about 0.035 us each) or the vertex format: drawing more quads with fewer commands was 45% slower, and fetching the 20-byte vertex as two plain integers instead of
  four typed attributes changed nothing. So a 16-byte vertex would save memory, not time, and it cannot be reached without losing precision.
* **SIMD for terrain generation** was not attempted: terrain is bit-exact with the game and compiled with `-ffp-contract=off` for that reason, it only runs on worker
  threads (never in the frame), and it would mean restructuring the density-function graph. Worth a profile first.

## Reproducing it

`tools\benchmark.ps1` runs the benchmark with a hidden window (never a visible one) and `-Compare` compares frames of two builds pixel by pixel. Each part can be
switched off with an environment variable (listed at the top of that script), which is how the numbers above were compared in a single build.

## Uncapped (no vsync) feels choppy

With vsync off the game can run at hundreds of frames a second and still look uneven. What was changed, from reading how the frame loop behaves rather than from a
number measured on a window you can see (the measuring here uses hidden windows, which the display does not pace like a real one, so this one needs your eyes):

* **A short queue to the graphics card** (`gfx/frame_queue.hpp`). Without vsync the swap does not wait, so the CPU can queue many frames ahead; the driver's queue then
  fills and drains in bursts, and the frames come out unevenly spaced. Now, with vsync off and no frame cap, a fence after each frame and a wait for the one two back keeps
  it at two. It costs nothing when the card is the faster one. (`FALCON_FRAME_AHEAD=<n>` forces a limit, 0 turns it off, for comparing.)
* **New meshes are copied into the mesh arena by the GPU** from a staging buffer instead of being written into it from the CPU. Writing into a buffer that queued draws still
  read from can make the driver wait for all of them; with a deep queue that was one stall per uploaded section while chunks stream in. (`FALCON_DIRECT_UPLOAD=1` is the old way.)
* **The GPU timer queries only run while F3 or the benchmark shows the number**; they cost the driver something on every frame.
* `FALCON_NO_PACING=1` skips the 16 ms sleep of a hidden window, to measure it running flat out. **Measure with it.** A hidden window paced at 40 or 60 fps leaves the card idle most of the time,
  it drops its clocks, and the "GPU time of the world pass" of one and the same scene then comes out anywhere between 3 and 8 ms from run to run (measured 2026-11-18, RX 580, render distance 8 with LODs: 8.4, 6.1,
  8.0, 7.5, 4.8 ms; with no pacing 2.2 to 2.4 ms every time).
* Measured the same way (1280x720, render distance 16, LODs on, the log's `[render]` line): 5.2 to 6.6 ms a frame; with LODs off 4.5 ms, so the LOD pass costs about 2 ms (some 870 000 triangles). Drawing the LOD
  tiles nearest first, and turning their back faces off, were tried (A/B, interleaved runs) and changed nothing that the run-to-run spread of about 10% could show: not kept.

## Making chunks (measured 2026-11-15, 12 logical processors, `--bench 20` at render distance 16)

Where a chunk's worker time goes (`--bench` prints it as "worker time"; `FALCON_PROFILE_WORLDGEN=1` splits the terrain further), before any change:
terrain 18.7 ms, light 4.6, mesh 5.4 (about ten sections of 0.54), decorate 3.0. Terrain itself: biomes 2.6, density 4.0, aquifer fill 2.4, surface rules 4.5, caves and
ores 4.2, repacking into sections 0.25.

What was changed, each checked with `falcon_bench_chunks` (a hash of every block, biome and light value of 144 chunks, the same before and after, and the same on 1 and 6
threads) and the whole-chunk comparison against the real game in `falcon_worldgen_chunk_tests`:

* **The carvers' walks are made once per starting chunk** and shared (`Underground::SourcePlan`). Every chunk replays the carvers of the 17 x 17 chunks round it, and each
  walk depends on its starting chunk alone; only "does this step reach me" depends on the chunk being made. Caves took about 1.9 ms of the 3.5 ms for caves and ores (worked out from the totals, not timed on their own), and 0.25 ms afterwards (timed).
* **Ore veins that cannot reach the chunk are dropped after their first two random draws**, and the blob's sine is a table (`std::sin(float)` goes through the long double
  sine on this runtime, 2.8% of everything).
* **One thread, a chunk: 15.2 ms to 13.0-13.4 ms.** On 6 threads 3.37 ms to 3.0 ms a chunk (297 to 333 chunks a second).
* **All but two logical processors make chunks while the world loads**, at below-normal priority, and half of them afterwards (`PriorityPool::setActive`). The spawn area
  loads in 0.63 s instead of 0.85 s (OpenGL; Vulkan 0.91 s to 0.61 s).

What a profile of the terrain says is left (single thread, share of the time): Perlin noise sampling 28%, density function evaluation 22%, aquifer 12%, the biome
R-tree 8.5%, surface rules 9%, ore blobs 8%. All of those are the bit-exact port of the game's own arithmetic, so each needs care (and the ground truth test) rather than a
quick change; a cell test and a division per cell in the ore blobs, which looked like the cost, was not (rewriting it changed nothing, and was not kept).

Finding such things needs a profiler, and this PC has none: `FALCON_SAMPLE=<file>` (src/platform/sampling_profiler.cpp) samples the instruction pointer of the frame
thread and the workers during `--bench`, and `node tools/resolve_samples.mjs <file> <exe>` names the functions (it needs an exe that was not stripped: configure a second
build directory with `-DFALCON_STRIP=OFF`, and `-DFALCON_DIST_DIR=<elsewhere>` so that it does not replace dist/). `falcon_bench_chunks --sample gen|light <file>` does the same
for the generator alone, on one thread or many, with no window.

## Vulkan, compared with OpenGL

The frame thread does about 2 ms of work a frame on both; the Vulkan layer costs about 0.3 ms a frame more than the OpenGL driver. Pipelines are not the cost (six were made in
a world run, 0.14 to 0.7 ms each: the driver keeps its own cache). What was: the upload arena gave back every chunk bigger than a normal one after each frame, so when meshes
streamed in each big upload was a `vkAllocateMemory` and a map a few frames later, again and again; p99 CPU per frame was 16 to 39 ms against OpenGL's 4 to 6. Chunks are
now kept until they have been unused for about ten seconds: p99 5.2 ms. A thread for submitting and presenting was not added: with 2 ms of CPU against 4 ms of GPU per frame there
is little to overlap, and presenting cannot be measured with a window that is never shown.
## The LODs: making the distant world

`--lod-bench <chunks>` times making every tile the quadtree wants for a radius, with no frame, no queue and no GPU (the columns read are the noise and the biome,
and the quads are the greedy mesh of them), once on every core and once on one:

| | before | after |
|---|---|---|
| 8000 chunks, 12 threads | 4.55 s | 2.74 s |
| 8000 chunks, 1 thread | 18.16 s | 10.10 s |
| the whole world (1 874 999 chunks), 12 threads | - | 4.88 s |

Both cases make the same 1.63 M columns and 12.4 M vertices at 8000 chunks (1327 tiles); the whole world is 2375 tiles and 2.9 M columns, because past a few
thousand blocks the cells are so wide that a level is a few dozen tiles.

What was measured and changed (single thread, a column):

* **The biome lookup was per column.** The game samples its biome noise every four blocks, so four by four columns share one answer; the LODs asked once a column
  (the key used the sampling stride, which is 1 at the finest levels). Quantised to that four-block cell: 7.4 us a column to 4.8 in the corrected zone, and the
  exact zone pays it once for sixteen columns. That alone took 18.16 s to 14.07 s.
* **An exact height is 14 to 20 us a column** (a gallop through the density), the corrected one 4.8 and the interpolated one 2.8. The exact surface is now only
  spent where a cell is two blocks across or less (the first ring of tiles, where a block of error would show against the chunks); further out the corrected surface
  is the same picture for a quarter of the cost: 14.07 s to 10.10 s, and 920 k fewer exact columns.
* **The corrected surface samples every eighth column instead of every fourth**: four times fewer exact probes for a correction that is interpolated anyway.
* **All 24 levels are now allowed** (`kLodMaxLevels`), so a radius of the whole world (the top of the LOD Distance slider, past 8192 chunks) is a few thousand tiles
  rather than an impossible number of 32 768-block ones.

What the columns cannot get past: each one is the game's own terrain noise (a preliminary surface evaluation and a biome evaluation at the very least), which is
about 2.8 us of arithmetic. 1.63 M columns is therefore about 4.6 s of one core whatever the book-keeping does; the rest is parallelism (4.1 of 6 cores at 8000
chunks, the bands of a tile being handed out one at a time) and the tiles the camera has already got. A build is not hundreds of times faster; it is twice as fast,
and the whole world is now a five-second job instead of one out of reach.

## The decoration, one pass a chunk (measured 2026-12-14)

The Overworld's chunks are finished the way the game finishes them (`src/world/proto_window.cpp`): a chunk's features run **once**, seeded with its own decoration seed
and its own biomes, into the nine chunks around it, and a chunk is finished when its own pass and the eight of its neighbours have run -- so a chunk is finished inside a
5 x 5 window of terrain. What it replaced ran the nine passes of the 3 x 3 around a chunk for every chunk (9 passes a chunk instead of 1).

| `falcon_bench_chunks --size 8 --seed 12345` | 1 thread | 12 threads |
| --- | --- | --- |
| the nine-passes-a-chunk model (`--old-decoration`) | 116.7 ms | - |
| the game's model (the window) | **35.6 ms** | **7.0 ms** |

The block hash is the same at every thread count (the passes write into a list, not into the shared chunks, so no worker sees another's writes).

The Nether, the End and the LOD fill still went through the old path when the window was introduced, and that path had become **1.6x slower than before** (116.7 ms
against the 73 ms it had been, `--old-decoration` with 8 threads' worth of chunks). The cause was not the feature pass (its trace is byte-identical) and not the terrain
(identical hash): it was `Context::kBorderMargin` (src/world/features_internal.hpp), raised from 8 to 16 in the same change because a size-64 ore vein reaches 13 blocks
past its origin and the granite it left 9 to 13 blocks into the south neighbour had been lost. A border pass runs every feature whose *origin* is within that margin, so
doubling it more than doubled the work of the eight neighbour passes: with the border passes off, a chunk costs 35.4 ms, and the passes alone 81.2 ms against 37.5. It
is also where the old path's slightly different output came from: the features whose origin sits 9 to 16 blocks outside the chunk now run, and the ones that reach in
(ore veins, lakes) put their blocks there.

The fix is not to shrink the margin again: the dimensions that need it now go through the window, where the margin does not exist (a pass writes into its whole window).

| `falcon_terrain_compare --rect -22,16,-14,24 --seed 12345` | nine passes a chunk | the window |
| --- | --- | --- |
| Nether, blocks the same as the game | 95.02 % | **95.40 %** |
| End (rect 0,0,4,4), blocks the same | 100.00 % | 100.00 % |
| Overworld (unchanged by this) | - | 99.24 % |

The Nether's decoration per job in the client fell from 158 ms to 4.6 ms (`[chunks] per job: ... decoration ...`), and the parity run over the 81-chunk rectangle from
8 s to 1.9 s. The End's and the Nether's structures (the fortress, the end city) are a step of their own now (`NetherDecorator::build`), as the Overworld's already were.

**The LOD fill** (the real columns beyond the loaded chunks, up to 48 chunks out) asked for its chunks one at a time, 48 a frame, each one a full nine-pass decoration:
in a hidden 20 s run that was 8,003 jobs waiting and 2,989 in flight, and the client made 9 frames a second. It now asks for a tile of 8 x 8 chunks as one job, made by a
window of the job's own (12 x 12 chunks of terrain, some 15 MB, thrown away with the job) and three tiles at a time: a chunk costs 2.25 terrains and 1.56 passes
instead of 25 terrains out of a cold window, the pool holds three jobs instead of thousands, and the frame rate is unaffected (193 fps in the same capture). A window
shared by the whole fill is not possible: at 48 chunks out it would be 7,200 proto-chunks.

**A capture log's fps line is not a frame time.** A hidden window (`--capture`, `--background`) is paced at 10 frames a second by a `sleep_for(100 ms)` in
`src/client.cpp`, so a capture of a world that is doing nothing reads "9 fps (110 ms)": 5 to 9 ms of work and 100 ms of sleep. `FALCON_NO_PACING=1` measures the frame
itself (the same capture, 200 fps / 5.0 ms).

## Culling off the frame thread and CPU-side work (2026-12-19)

* **Entity and particle culling on a worker.** A `CullWorker` (render/async_cull.hpp/.cpp) runs the frustum tests while the frame thread prepares and
  submits the terrain. Entities (singleplayer mobs and projectiles, and the server's entities in map order) get a conservative bounding sphere centred on
  the pose the frame draws them at; a sphere wholly outside the view frustum is skipped before its pose, light lookup and model draw. Particles are culled
  as the game does (`ParticleEngine.extract`): a particle whose quad is outside the view frustum pulled back three blocks gets no vertex, and the whole list
  is still sorted back to front on the worker so the visible order is the one the frame thread used to build. Pending results leave everything visible, a
  list changed before it was drawn falls back to culling inline, and `FALCON_NO_ASYNC_CULL`, `FALCON_NO_ENTITY_CULL` and `FALCON_NO_PARTICLE_CULL` switch
  the worker or the culling off for comparisons.
* **Mobs tick in simulation distance, not render distance.** `Mobs::tick` now stops a mob's AI and physics at the Simulation Distance option (vanilla's
  entity-ticking range), so a passive mob far outside it no longer walks and thinks while it is loaded and drawn.
* **Chunk lookups.** `Level` keeps an eight-slot direct-mapped cache from chunk position to chunk (cleared when the map changes), which block, light and
  entity lookups hit over and over; and `WorldRenderer::isChunkVisible` now builds a dense bitmap over the chunks in the frame's visible sections instead of
  an `unordered_set` every frame.
* **Translucent sprite batch.** All beacon beams of a frame share one SpriteRenderer batch (one buffer upload and one additive draw call instead of one per
  beam). Terrain translucency was already a single arena and one multi-draw pass per frame on OpenGL 4.3+, Vulkan and Direct3D 11 (the fallback backends
  still draw one section per call, as they have no indirect multi-draw).

## More CPU work (2026-12-19/20)

Profiled with `FALCON_SAMPLE=<file>` on the hidden `--bench 8` flight at render distance 12 (unstripped build). What changed:

* **Cloud cells**: each cell is frustum-tested before its faces are built (the cells outside the view used to be built and clipped on the GPU),
  and the 256 x 256 cloud grid wraps with one subtract/add from a base index instead of an integer modulo for every neighbour lookup. This
  was the largest CPU item in the frame (the cell lambda was 20% of frame-thread samples before, and building a whole cell only to be
  clipped is wasted work).
* **LOD draw lists**: the temporary `unordered_set` of drawn keys is gone (a drawn tile is recognised by its `drawnFrame`), the recursive
  finer-tile search is a plain generic lambda instead of a `std::function`, and the tile hash mixes its three fields with a 64-bit avalanche
  (the old XOR of products collided often enough that the table walk showed up as ~14% of frame-thread samples while tiles streamed in).
* **Structure jigsaws**: `Assembler::jigsawsOf` now caches each template's jigsaw blocks (parsed orientation, name, target, pool and
  priorities) once per placement instead of scanning all of a template's blocks for every connector, template and rotation tried. The
  jigsaw walk was 30% of worker samples.

Benchmark (same 8 s flight, VSync off, hidden window): CPU per frame p50 3.2 ms before these changes, 1.4-1.5 ms after; the run made
4,500 frames instead of 2,100. The `FALCON_SAMPLE` sampler itself slows the measured run (it suspends threads every quarter millisecond),
so compare unprofiled runs.

## Slow PCs (2026-12-21)

* **Worker priority on Linux.** `lowerCurrentThreadPriority` did nothing outside Windows; the chunk and LOD workers now run at a niceness of 5. Measured with a
  synthetic load (not the game): a thread needing 6 ms of CPU every 16.7 ms beside busy workers, on 1 CPU (1 worker) and 2 CPUs (3 workers), took 11.9 ms at the
  median and 15.4 ms at the 95th percentile with equal priority, 7.8 ms and 11.3-11.4 ms with the niceness.
* **First start.** With 4 hardware threads or fewer, or under 7 GiB of RAM, and no saved render distance, the game starts with the Fast preset (no LODs, render
  distance 8). Saved settings are never changed. Not measured in the game.

## Merging faces whose light changes one way (2026-12-21)

A cube face whose four corners are not alike used to be drawn alone. When its light changes across one direction only (the occlusion along the foot of a wall), it
now merges along the other, and the shade and light at every cell corner are the same as before. Opaque quads over 40 synthetic sections of each kind (not game
terrain): rolling hills 14 227 to 13 089 (-8 %), walls and overhangs 6 760 to 2 800 (-59 %), random noise 213 934 to 212 015 (-1 %). Blocks drawn as models
(among them those with several random variants) do not take part.

**Merge Block Variants** (Video Settings, off by default and set by no preset; `mergeVariants:true` in `falcon_options.txt`): experimental. The sides of a block with
random variants that are one full picture, the same in every variant but for its turn, are drawn unturned and merged. The sides of a grass block are merged too: the
green edge lying on them is a second quad with the very corners of the dirt side under it (split further only where the biome colour changes). Not yet measured in the game.

## Mesher CPU (2026-12-21)

The greedy mask is no longer cleared before every slice (the merge leaves it empty), vertex rounding is inline, and the face loop walks the section by strides.
`meshSection` over 24 synthetic sections (grass, dirt, stone, water, noisy sky light; not game terrain): 119.6 M to 100.0 M instructions (callgrind, -16 %), about
430 to 355 us a section in alternated timed runs. The meshes are byte for byte the same. This is worker-thread time: chunks appear sooner, the frame itself is
not shorter.

## Visible section order (2026-12-23)

With occlusion culling on, the visible sections are sorted nearest first every frame. From 2048 sections up (a render distance of about 20 or more) this is now a
radix sort on the distance (`util/distance_sort.hpp`). In a synthetic timing of the sort alone, 5532 sections (render distance 32) took 150-250 µs with `std::sort` and
40-50 µs with the radix sort; at 8 and 16 the sort is 3-15 µs and is left as it was. Not measured in the game.

## Mesh copy, plant distance and autosave (2026-12-23)

* The renderer no longer keeps a copy of every section's mesh in memory. It was used to put the quads that face the camera first; now a section gives one draw
  command for each run of them (1 to 3 where it gave one, with small hidden gaps drawn through). The memory saved is about the F3 "meshes" figure. Not measured in the game.
* **Limit Plant Distance** / **Plant Distance** (Video Settings, off by default): grass, ferns, flowers and ground foliage sit at the end of each section's cutout
  quads and are left out beyond that many chunks, with no remeshing. Not measured in the game.
* The five-minute autosave copies what it needs on the frame thread and writes the files on a thread of its own. Leaving the world and `/save-all` still write at once.
