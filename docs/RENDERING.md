# Rendering and the Graphics API setting

Video Settings has a **Graphics API** button: the APIs are a table (src/gfx/graphics_api.cpp) and the button lists the rows this build has a
backend for: OpenGL (4.5; 3.3 and 3.1 are fallbacks), OpenGL 3.1, Vulkan, and on Windows Direct3D 11, Direct3D 9 and Direct3D 12 once those backends are
compiled in. The choice is kept in `falcon_options.txt` as `graphicsBackend:opengl` (or `opengl31`, `vulkan`, `d3d11`, `d3d9`, `d3d12`) — an old
`graphicsApi:<number>` is still read: 0 and 1 mean OpenGL, 2 Vulkan. It takes effect the next time the game starts.
`--graphics-api <id>` chooses for one run.

## Backends and the window

Every API is one row of a table (`GfxBackend` in include/falcon/gfx/gfx_backend.hpp, the registry in src/gfx/gfx_backend.cpp): what it can
do (multi-draw, instancing, offscreen targets, shader packs, GPU timers) and the few calls the window makes into it (start, stop, present,
vsync, resize). src/platform/window.cpp names no API: it asks `gfxBackendFor()` for the chosen row, makes a window without an OpenGL
context when the backend takes it over (`gfxStart`), and falls back to OpenGL — with the reason in the log — when the API has no backend in
this build or cannot start. The OpenGL rows (src/gfx/backend_opengl.cpp) are the driver's own context; the Vulkan backend (src/vulkan/)
implements the renderer's GL call table (include/falcon/gfx/gl.hpp) on Vulkan, so the renderers are unchanged.

The Direct3D 12 backend (`--graphics-api d3d12`) is the Direct3D 11 renderer (src/d3d11/) running on a native Direct3D 12 device and direct command
queue through D3D11On12: buffers, textures and the hand-written HLSL 5.0 shaders are the same as Direct3D 11, while presentation uses a flip-model
Direct3D 12 swapchain whose back buffers are wrapped into the D3D11 device each frame (`AcquireWrappedResources` / `ReleaseWrappedResources`).
Its device is created with `D3D12CreateDevice` (feature level 11_0), so it draws with the Direct3D 12 runtime and driver path; it is not a
from-scratch Direct3D 12 command-list renderer. The log and F3 call it "Direct3D 12 (D3D11On12, feature level 11_0)".

The entry points in `gl.hpp` are split into those OpenGL 3.1 has and optional ones that are 3.2+ (base-vertex draws, attribute divisors,
fences, 64-bit timer queries, compute). Where an optional one is null the renderers use their own fallback: the world and LOD draws move
the vertex-array pointers to the section's first vertex instead of calling `glDrawElementsBaseVertex`, the frame queue skips its fences, and
the GPU timer reads 0.

**OpenGL 3.1** (`--graphics-api opengl31`): the window asks for a 3.1 context (no core-profile hint: GLFW only allows one from 3.2 on; on
some drivers "any profile, 3.1" gives the highest compatibility context instead, and the mode still switches the 4.3 features off). The
shaders are written for GLSL 3.30; `ShaderProgram` (src/gfx/shader.cpp) rewrites them as 1.40 when the context is 3.1 — the version line
changes, `layout(location = N)` goes, and the attribute and fragment-output names are bound with `glBindAttribLocation` /
`glBindFragDataLocation` before linking. Shader packs need the OpenGL 3.3 driver compiler and are off on this row.
`FALCON_GLSL140=1` forces the rewrite on a newer context and `FALCON_NO_BASEVERTEX=1` removes the base-vertex entry point, both to test
the 3.1 path here; it was checked that way on an AMD compatibility context (frame-wise equal to OpenGL 4.5), not on a true 3.1-only driver.

When the chosen API cannot be used the window is made for OpenGL instead and the start-up log says why:

```
[falcon] graphics API: opengl - vulkan cannot be used (no Vulkan loader on this PC (vulkan-1.dll / libvulkan.so.1)): drawing with opengl
[falcon] graphics API: vulkan
[falcon] Vulkan 1.3.260 on AMD Radeon RX 580 2048SP
```

## How the Vulkan renderer works (src/vulkan/)

**The renderers are not changed.** They draw through the functions of `falcon/gfx/gl.hpp`, which are pointers (`gl::DrawArrays`, `gl::BufferData`, ...). With OpenGL the pointers
point into the driver. With Vulkan they point into `src/vulkan/gl_*.cpp`: an implementation, on Vulkan, of the part of OpenGL 3.3 (and the one 4.3 call, multi-draw-indirect) that
the game uses. The measured size of that part: about 85 functions, no geometry shaders, no compute, no instancing but one attribute divisor, no multisampling, 6 programs (9 with the
blur and the cube). That is small enough to be written out completely and exactly, which is why the plan below (an interface, and every renderer ported to it) was not taken first:
it would have meant rewriting working, tuned OpenGL code, with no way to tell the two apart afterwards; this way every frame the OpenGL path draws is also a test of the Vulkan one,
and the OpenGL path is untouched.

| file | what it holds |
|---|---|
| `vk_api.*` | the Vulkan entry points, loaded by hand through GLFW (nothing is linked against a Vulkan library; a PC without one still starts the game) |
| `vk_core.*` | instance, device selection, memory, the two frames in flight (command pool, fence, host-visible arena, descriptor pools, timer queries, deferred destruction) |
| `vk_swapchain.*` | the backbuffer (the window's picture and its depth), the swapchain, the copy onto it at the end of a frame |
| `vk_backend.cpp` | `start`, `stop`, `present`: what `Window` calls |
| `gl_buffers.cpp` | buffers (`STREAM_DRAW` in the frame's host memory, the rest on the device, written through staging) and vertex arrays |
| `gl_textures.cpp` | textures (2D, 2D array with mip levels, 3D, cube; RGBA8, R8, RGBA16F), samplers, framebuffers, mip generation |
| `gl_programs.cpp` | programs, uniforms (read out of the SPIR-V: a name becomes an offset in one uniform block), the pipeline cache |
| `gl_draw.cpp` | passes (dynamic rendering), clears, the draws, the fixed-function state |
| `gl_misc.cpp` | read-back, timer queries, fences, `GetString`, putting it all into `gl::` |
| `spirv_reflect.*`, `shader_registry.*`, `spirv_data.*` | reading names out of SPIR-V; which Vulkan shader is the twin of a GLSL one; the compiled SPIR-V |

Conventions that make the two draw the same picture:

- **Targets are stored the way OpenGL stores them**: the first row is the bottom. Every target (the window's picture, the blur's textures) is drawn with an ordinary viewport, so a texture
  that was drawn into is sampled exactly as in OpenGL, scissor rectangles need no flip, and `glReadPixels` is a copy. Only the copy onto the swapchain turns the picture over. The
  price: counter-clockwise (OpenGL's front face) is clockwise to Vulkan, which the pipelines are made with.
- **Depth**: OpenGL's clip depth runs -w..w, Vulkan's 0..w. Every vertex shader ends with `gl_Position.z = (gl_Position.z + gl_Position.w) * 0.5`, which gives the depth OpenGL gives.
- **Frames**: the first call of a frame begins its command buffer; swapping the buffers submits it. A pass is opened by the first draw to a target and closed when the target changes, a copy
  must be made, or the frame ends (copies cannot happen inside a pass). Layouts are tracked per image. Two frames are in flight; objects that are replaced or deleted are destroyed when
  the frame that may still use them is done. `glFenceSync` is the number of a submission.
- **Window with no swapchain**: captures and `--background` never show a frame, so they only draw into the backbuffer and read it back.

### Shaders

The game's shaders are GLSL 330 text given to `gl::ShaderSource`. Each has a **twin** for Vulkan in `src/vulkan/shaders/` (GLSL 450: explicit locations, one uniform block with the
names the 330 shader gives its uniforms, samplers at set 1), compiled to SPIR-V by `tools/compile_vk_shaders.mjs` (`glslangValidator`, from the Vulkan SDK or the package
`glslang-tools`) into `src/vulkan/spirv_data.cpp`, which is committed: building the game needs no shader compiler. A GLSL shader names its twin with a comment line, `// vk: gui.frag`;
the `#define LIGHT_LUT` and `#define FLAT_NORMAL` lines of the world shader choose the variants of its twin (specialization constants).
**When a shader changes, its twin has to change too**; the CI draws the same frames with both APIs and shows how far apart they are.

When a shader changes: `cmake -S . -B <scratch dir> -G Ninja -DFALCON_COMPILE_SHADERS=ON` and `cmake --build <scratch dir> --target falcon_vk_shaders`. That fetches glslang 16.6.0 (its
libraries only, built from source: no SPIRV-Tools, no Python; `tools/compile_spirv.cpp` is the small command-line front end) and rewrites `src/vulkan/spirv_data.cpp`. Use a scratch
build directory outside the repository (the build takes a few minutes the first time). Without glslang, `glslangValidator` from the Vulkan SDK works too: `node tools/compile_vk_shaders.mjs <path to it>`.

### Checking it

`falcon_vulkan_tests` reads the SPIR-V back (no graphics card) and checks that each program has the uniforms, samplers and vertex inputs of its GLSL 330 original.

Pictures: the same frame with `--graphics-api opengl` and `--graphics-api vulkan` (hidden window, `--capture`), then `falcon_image_diff a.png b.png <max-rms> <diff.png>`. Measured on an
RX 580 (Vulkan 1.3.260), 1280x720, 2026-11-15: title screen, a world (sea, cliff, held arm, hotbar), the pause menu, the inventory, third person (F5) and the Options screen over the
blurred panorama all agree with OpenGL to an RMS of 0.04..0.5 (of 255), except where something moves between two runs: the animated water and the panorama's rotation differ by
as much between two OpenGL runs as between OpenGL and Vulkan. `--bench` runs on Vulkan too; GPU time of the world pass and CPU time per frame are the same as OpenGL's within the
spread between runs (3.6..4.7 ms GPU at render distance 12), the process's working set is far smaller (about 165 MB against 1.1 GB peak; the cause was not investigated, probably the OpenGL driver's system-memory copies of the buffers).
Not measured: other GPUs and drivers, anything with the validation layer (it is not installed on that PC), resizing, fullscreen, and a visible window.

`FALCON_VK_VALIDATION=1` turns the validation layer on where it is installed (messages go to stderr, tagged `[vulkan] validation`); `FALCON_VK_DEVICE=<part of a name>` chooses among
several devices. The `Vulkan` workflow (`.github/workflows/vulkan.yml`) is meant to draw the title screen and a world on Mesa's software Vulkan (lavapipe) with the layer on; it has not
run yet.

### What it needs, what is not done

Vulkan 1.3 (dynamic rendering, synchronization2), the vertex formats the meshes use (16-bit integers read as numbers), and a queue that draws and shows frames. Not done: pipelines are
made when first needed (a short stall the first time a state is seen; there is no pipeline cache on disk), the driver's memory is allocated in blocks of one object each (a few hundred
objects), there is no transfer queue, and it is only measured on one GPU (see above).

## Levels of detail (LODs): src/render/lod_renderer.*, src/worldgen/lod_surface.*

Beyond the chunks that are loaded, the world is drawn as columns, the way Distant Horizons and Voxy draw it (both draw their distant blocks with the real block textures, lit with the game's
light map, which is what makes them look like the world and not like a map): every cell is a block-shaped column with a flat top, with a wall where the next cell is lower, and every
face carries the picture of its block. Only the surface is ever made: no caves, no underground, no chunk (see below). Video Settings > LODs: a checkbox (on or off), **LOD Distance** (a slider, 64 to 8192 chunks, every doubling the same width) and **LOD View Strength** (Low,
Medium or Full Detail). The three are saved as lodsEnabled, lodChunkRadius and lodDetail, and the presets set them (Fast: off; Fancy: 128 chunks, Medium; Fabulous!: 256, Full).

* **Where the heights come from: no chunk is generated for a LOD.** The **near circle** (a little past the loaded chunks) reads the exact height of every column (*Direct*,
  OverworldGenerator::surfaceHeightNear: the real search on every 4th column, the others from the interpolation corrected by the column just made): 15-16 microseconds a column at
  1-block cells, mean error 0.8 blocks, 98% within 4. The **middle** is *Residual*: the preliminary surface plus the real height difference on every 4th column, interpolated (6-7 microseconds a column, mean error 1.7-2.8 blocks, 89-92%
  within 4, land drowned 0.0-0.6%). The **far end** also reads real heights (*Residual* again, but a node every sixteenth cell instead of every eighth, about 3
  microseconds a column): the preliminary surface alone smoothed a mountain into a ridge of mush. (The old *Approximate* mode — the preliminary surface on a 4-column grid,
  interpolated — stays only as the coarse stand-in that covers the gap while a tile is made.) The colour's biome lookup is cached per coarse place (one cell near, two in the middle, four far) because a biome is 2.5
  microseconds and many columns share one. The old *Chunk* mode (whole chunks, 16 microseconds a column, mean error 0.4) stays in `falcon_bench_chunks` to compare, but the renderer
  no longer uses it. The colour is the biome's (grass tint from its climate, sand, snow where it is cold at that height, rock above the trees, the water's own colour and depth), with a few
  percent of lightness varying from cell to cell. **The trees of a forest are the chunks' own trees**, and not a lookalike made from the biome's tree count: the decoration of a chunk
  and the LODs both ask `worldgen/lod_trees.hpp` where a tree stands (a candidate at every column whose hash no tree within two blocks beats, a tree where the biome's density lets it
  through), what kind it is and how high its crown reaches, and the LODs draw that crown column for column (`lodTreeCrown`: the decoration's own blobs, the spruce's cone, the acacia's
  table), so the forest far away is the forest the player walks into. A crown's side is its leaves over the trunk's wood, so the trees of a forest's edge read as trees. A far cell
  (more than 8 blocks wide) is wider than a crown: it is leaves where its own place falls inside the share of ground the trees cover (`lodTreeCoverage`), so the canopy's edge, its
  clearings and its density stay at a distance without a walk over forty crown columns a cell. `falcon_worldgen_chunk_tests` holds the two together: every leaf column of 9 decorated
  chunks (1879) is under a crown the LODs draw, and 98% of the LODs' crown centres stand on the decoration's leaves.
* **The Nether and the End.** `LodSurface` reads the dimension's own noise router (`final_density`) instead of the Overworld's aquifers: the Nether's ground is netherrack, soul sand,
  basalt and the crimson/warped nylium with the lava sea at y 32, and the End's is end stone over the void (an empty column of the End draws nothing, and its wall only follows the edge
  down 8 blocks). A Nether or End column's height is a gallop from y 64 in the density (a handful of probes for open void or lava, instead of one per block from the top). The LOD
  renderer keeps its own LOD store per dimension (`lod`, `nether/lod`, `end/lod`), and the Residual correction is blended a row at a time with an AVX2 native assembly kernel
  (`lodBlendRowAvx2`, selected at run time, scalar fallback on machines without AVX2), the same two multiplies and add as the scalar path so heights are bit-identical. The coarse
  far cells use one seeded tree hash per cell (`cell > 2`) and the fine cells a per-tile tree hash cache; the exact-height nodes are spaced on the cell width (8/16 columns). On the
  12-thread dev machine, `--lod-bench 16` at Low detail (detail 0, 56 tiles, 68 600 columns) is about 0.12 s Overworld, 0.03 s Nether and 0.09 s End on 12 threads (0.36 / 0.08 /
  0.13 s on one thread).
* **Voxel tiles.** Each tile is meshed as a 3D voxel volume (LodRenderer::buildVoxels), not a sheet of columns: the surface, the cliff walls, the trunks and crowns of predicted trees and the stalks of a bamboo jungle are all greedy-meshed into quads over the tile grid (kCells+3 wide, so the ring around a tile is known for interior-face culling and ambient occlusion). Every vertex carries the face, its corner, the flat-picture bit, two bits of voxel ambient occlusion and the column's sky/block light levels, so a face next to a taller neighbour is darker and a wall is shaded like the chunks' own lighting. `face` packs the face in bits 0-2, corner in bits 3-4, flat bit 5 and AO in bits 6-7 (kAoShift = 6); the 16-byte vertex adds the two light bytes (level x 17, normalised to level/15) and their padding. The fragment shader samples the world light map with the interpolated sky/block levels, the same formula as the chunk shader, so day/night, Brightness, gamma and warm block light match the chunks.
* **Sea without stripes.** The sea is drawn as its average colour (the smallest mip, textureLod 16.0), and the top water voxel carries the real sea surface height as a signed correction (Voxel::pad), so water meets every detail level at the same height. Under the loaded chunks the sea stays dark; where the chunk circle ends it eases into the LOD sea over one and a half chunks instead of a hard stripe.
* **Structures and bamboo.** Distant tiles stamp the dimension's structures from the seed (Structures::lodChunks / decorateLod): villages, pyramids, fortresses and the other surface buildings, but not mineshafts, trial chambers or ancient cities. Bamboo jungles get their stalks as well as their leaf crowns (LodColumn::bamboo).
* **Tiles fade in.** A tile that has just finished building fades in over its coarser parent tile for 0.45 s (Tile::fadeStartSec, uTileFade): the parent is drawn as an opaque underlay while the child blends over it, so the horizon changes a tile at a time instead of popping or flashing. Options > LODs and FALCON_LOD_* test aids still apply.
* **No cracks.** Quads of different sizes meet along T-junctions, and the rounding of their edges left pinholes through which the sky showed. Every vertex says which corner of its quad it is (Vertex::face, from bit 3) and the vertex shader grows the quad by a sub-pixel margin (`min(0.04, 0.005 + 0.00002 * dist)`) in its own plane without distorting mountain silhouettes.
* **Ambient occlusion & cliff shading.** The vertex shader darkens the base of cliff walls (corners 0 and 3) by an ambient occlusion factor (0.82), producing smooth vertical shading and depth in mountain valleys like Distant Horizons. The tops take their shade from the ground round them (LodSurface::shadeOf, gentle: a cell in a pit or at the foot of a wall is a little darker than one on a ridge), because a light from one fixed direction
  neither follows the time of day nor the brightness option; a fixed-sun slope light painted the fine cells next to the chunks with dark speckles.
* **Haze only at the far end.** The near and middle distance are not hazed at all (where the cells are still sharp enough to be looked at), and the last ~40% of the range fades
  smoothly into the sky's own colour, so the horizon dissolves instead of the whole field wearing a milky veil. (It used to be `1.0 - exp(-fogNorm^2 * 3.5)` from the chunk border out,
  which washed out everything past the chunks.) Water keeps a subtle fresnel highlight near the horizon.
* **The grain of the ground.** A per-cell brightness variation of a few percent (a hash of the cell's place, in the shader) breaks up a field of wide flat cells: the mip maps of
  the block pictures have averaged their texture away at that distance, and without this a 16-block-cell hillside is one flat sheet of one colour.
* **Zoom: a spyglass makes the chunks it looks at.** What is far is a LOD, and a spyglass (field of view x 0.1) shows it ten times as big, where the LOD's flat columns and the
  haze are all there is to see. While the spyglass is up (GameSession::update, singleplayer only) WorldRenderer::setZoom is told where the camera looks and how wide the view is,
  and the chunks beyond the render distance whose middle lies in that cone (the view's half-angle plus 5 degrees, plus a chunk's own width) out to 10 x the render distance (at most
  60 chunks) are generated, lit, meshed and drawn as real chunks, exactly like the near ones (the LODs under them are drawn over by the chunks). A ring of two chunks round the cone
  is generated too, so that the light and the faces at the edge have their neighbours, but only the cone itself is drawn (WorldRenderer::drawable). The fog, the far plane and the
  reach of the section search follow the cone (WorldRenderer::drawRadius), the LODs' haze starts where the cone ends, and entities in the cone's chunks count as rendered
  (isChunkRendered). When the spyglass goes down the chunks go to the cache like any chunk out of range. Test aids: FALCON_TEST_ZOOM=1 holds a spyglass to a pinned camera
  (--cam), FALCON_NO_ZOOM_CHUNKS=1 leaves the cone out (to compare), FALCON_TEST_CONE="16,25" draws a cone of real chunks 16 degrees either side, turned 25 degrees from where the
  camera looks, with the normal view (real chunks beside LODs).
* **Where the chunks end and the LODs begin.** With LODs on, the chunks are a circle of chunks round the player's chunk (dx^2 + dz^2 <= render distance^2, WorldRenderer::drawable; the ring of chunks beyond it
  that exists for the light and the meshes is not drawn), and the LOD shader cuts that same circle out of the LODs cell by cell (LodRenderer::render's hole: the corner of the player's chunk, relative to
  the camera, and the radius), whatever the tiles that hold the cells look like. The sea is the exception: it is not cut but drawn as a dark backdrop (the sea floor's colour) under the chunks, because the chunks'
  water is see-through and at the edge of the circle the eye looks through it past the last chunk, where nothing else is behind it (a pale band). Quads of the sea carry bit 5 of Vertex::face (kFlatPictureBit):
  the shader reads their picture at its smallest size, so the sea is one colour near and far. The far plane of the chunks counts the height of the eyes (WorldRenderer::farPlaneFor): a camera at y 430 looks at
  chunks 360 blocks below it. The cut is only as wide as the chunks that are really there (WorldRenderer::chunkCircleReady: the nearest chunk of the circle that has not all its meshes in ends it, so
  a chunk the player has just flown up to shows the LOD, not a hole), and it ends a pixel and a half inside the edge of the circle (the LOD's cut and the chunks' edge are rasterized separately; a pixel
  that neither had was a dotted line that flickered as the camera moved). A coarser tile that stands in for a leaf whose tile is not there yet is not drawn together with the finer tiles under it (they
  fought over every pixel): the area changes from the coarse tile to the fine ones when all of them are there.
* **Textures, sharper.** The picture is sampled one mip level sharper than the hardware would choose (a bias of -1): a block of the far terrain is a pixel or three wide, and the plain
  choice melts every picture into its average colour, which looks like flat colour. This keeps the grain of grass, stone and leaves (with a little shimmer). Leaf cutout holes are preserved without darkening water.
* **The five types.** A cell is 1, 2, 4, 8 or 16 blocks wide (a block, two blocks, four blocks, half a chunk, a whole chunk), the finest next to the loaded chunks (Distant Horizons'
  own list). Past the fifth the cells keep doubling (32, 64, ...) only so that a radius of thousands of chunks can be reached; they look like the fifth. Low Detail starts at 8 blocks
  (types 4 and 5), Medium and Full at 1. Coarse stand-in tiles remain at true world elevation (`bias = 0.05f`) so distant sea level and mountains never drop into trenches.
* **What a face looks like.** Every quad is drawn with the picture (a layer of the chunks' own block texture array, BlockModels::layerFor) of the block it shows, laid on once a block
  (the shader makes the coordinates from the position in blocks and the array repeats, so a 16-block cell shows 16 x 16 tiles) and mip-mapped, so far away a block is its average colour;
  tinted by the biome (grass, leaves, water: the game's own colour maps), shaded by the way it looks (up 1, north and south 0.8, east and west 0.6) and multiplied by the sky light of the
  world's light map (so LODs follow the time of day and the brightness option like the chunks). Leaf holes are the dark inside of the tree. Vertex: x, y, z, picture, tint, face, light (16 bytes).
* **What a cliff shows.** The wall of a column is cut into bands by what the ground is made of (LodColumn::ground, from the biome and the height), each its own block's picture: the
  topmost block (a grass block's side), three blocks of earth (dirt; sand over sandstone; terracotta; snow over rock or over earth), then stone and, under y 4, deepslate; bare rock is stone
  all the way. **A real column's wall is its own runs instead** (LodBand, built by `LodSurface::realColumn` from the summary's LodRealBand list): the blocks the chunk really has, as their
  own pictures, air and plants skipped, read 40 blocks down from the surface. A run still going at that depth limit is marked with `kLodRealBandToTheBottom` and the mesher draws it all the way
  down (under 40 blocks of a cliff face the material is stone, whatever the run was) — a spike's packed ice, the trunk standing under a crown at its true depth, the true depth of the earth
  over the stone. Two endings are **not** marked: a walk that ran out of its 6 runs stopped in the middle of the profile, where the run it stopped on (an ore, a thin earth layer) says nothing
  about what is 30 blocks lower, and a walk that ended in a gap knows the gap's real height (a cave mouth); both keep the thickness the sample measured, and the mesher's own stone/deepslate
  rule fills below them. Marking them was the old behaviour and it is what put holes in cliffs: measured over the client's summaries at a mountain pose, 2136 blocks of wall were drawn from a
  stretched run and 1910 of them (89%) were a **gap** — a hole up to 58 blocks tall down the face of a cliff. With the ending respected, 12 such blocks are left at that pose and the
  `wallBands` stone fallback fills the wall below the sample; the change costs no bytes. A predicted column has no blocks to sample, so it keeps the family layering above. A forest column stands on its
  ground: its leaves are the first band (LodColumn::canopy, ::tree). A wall costs a quad a band (at most kMaxBands = 6), about a third more video memory than flat walls (95 MB for 900 tiles
  at Medium, 256 chunks). The runs are most of a summary's size: ~54 bytes a column, ~13.8 KB a chunk. Deepening the sample instead (8 runs, 56 blocks) would cost +12 bytes a column
  (LodRealBand 6 -> 8 bytes, LodRealColumn 54 -> 66, ~18.6 KB a chunk, ~+29 MB at the 6000-summary cap) and would not remove the cause: half of all columns run out of runs before 40 blocks,
  so the walk's ending, not its depth, is what the wall has to respect.
* **What the bands cost.** At the stage-1 test pose (193 tiles, 377 summaries) the band path draws **fewer** triangles than the family layering: 811406 against 813774 with
  `FALCON_LOD_NO_BANDS=1`, for 44.0 MB against 44.1 (a gap run draws no wall at all, which more than pays for the extra steps). Frame time was measured with `--bench 6` on this
  build (a 6 s flight from 0,140,0,0,25, RD 8, `FALCON_NO_PACING=1`), three runs each way: GPU time of the world pass averaged 3.97 ms both ways (p50 4.26 off, 4.08 on), p50 frame
  time 15.0 against 16.0 ms, CPU work per frame p50 3.20 against 3.33 ms. The long tails (600 ms stalls while new chunks stream in) move the averages by more than the bands do — the
  slowest run of all six was a bands-off one — so the honest reading is: no measurable steady-state cost, a small main-thread cost while tiles are built (`resolveLodLayers`), and
  no run merging was needed (the rule was to merge at >15%; nothing that is not stall noise came near it). The Vulkan backend draws the same 811406 triangles at the same pose.
* **How the light of a real column is used.** `LodRealColumn::sky`/`block` are the chunk's own light **one block above the column's top** — which is the right cell to read (light does not enter a solid block) but, on open
  ground, is sky light 15 for *every* column: over 98304 real columns of a run, 100% were 15, so this light alone is a constant and changes nothing. It is therefore combined with the neighbour relief the predicted
  field uses (`LodRenderer::lightOf`: the count of neighbours that stand higher, 255 - 22 each) and turned into brightness by the game's own light map formula (`assets/shaders/core/lightmap.fsh`:
  `sky/(4 - 3*sky) + (block/(4 - 3*block))*1.4`, block light warm, clamped to 1), not by the linear `level/15` it used at first (level 12 is 0.5 in the game, 0.8 linear; level 7 is 0.18 against 0.47). The light's hue
  (warm for block light) is folded into the column's and its runs' tints. What the LOD cannot have is a *per-face* light: the chunks light every face by the block in front of it, which needs the light volume, not one
  sample per column — so LOD cliffs and forests keep their neighbour relief instead. The fragment shader still multiplies by one fixed light-map texel (sky 15, block 0), which is what carries the time of day and the
  Brightness option; a run's own light would need a per-vertex light coordinate (one more byte a vertex).
* **Real Terrain Distance: columns from the real generator, kept on disk.** A summary exists only for chunks the client has loaded (a ring of ~176 blocks at RD 8), so everything the player sees
  further out used to be the *predicted* surface: biome colour, a height and a fake relief. That is the whole distance between Falcon's LODs and Distant Horizons', whose LODs are built from real
  chunk data and stored, so its near field shows real trees, real material and real strata. Falcon now does the same, as an option (`GameOptions::lodRealRadius`, "Real Terrain Distance", 0 or
  16/24/32/48/64/96 chunks, default 32): the chunk workers generate the chunks of that ring through the *same* generator and decorator (and apply the save's edits), the worker makes the chunk's
  compact summary exactly as it does for a loaded chunk, and the chunk itself is dropped — the LOD store keeps the summary for the tiles and `world::LodStore` writes it to the world's folder
  (`<world>/lod/r.<x>.<z>.lod`: 16 x 16 chunks a region, a header, a fixed index and the raw summary bytes, so a read is a memcpy). A column here is therefore identical to the column the chunk
  will have when the player walks up to it, so there is no seam where real chunks begin. The fill asks for at most 48 chunks a frame, behind every real chunk, so the player's own ring is never
  delayed, and a region is read or written whole (a chunk-at-a-time read costs an open and an index parse each).
  Measured at RD 8, 32 chunks, one pose: first visit **2832 chunks in 8.0 s (353 a second, 19 ms of terrain and 1.2 ms of decoration a chunk on ~10 workers)**, 42 MB of region files;
  second visit **3209 summaries in 0.3 s (11 600 a second), no chunk generated**, and the picture is the same one (same 193 tiles, 112 real, 862 232 against 862 210 triangles, frame diff RMS 3.4 =
  cloud drift only). The folder is a cache with a ceiling of 512 MB (the oldest regions go first; what is dropped is made again later); the summaries in RAM are capped by
  `kKeepRealSummaries` (14 000, ~190 MB — a 64-chunk ring fits), and anything the cap lets go comes back from the folder as a file read. `FALCON_LOD_FILL=<chunks>` overrides the option for tests
  (0 turns it off); the folder is written only when the world may be saved (`FALCON_SAVE=1` in a test run). `tests/test_lod.cpp` covers the format (write, read back byte for byte, the region
  merge, a newer summary winning).
* **A summary outlives its chunk.** A chunk that has been generated once leaves its LOD summary behind when it unloads (the LODs keep their own copy, so the field does not fall back to the
  predicted surface when the player flies away and back). The cap that kept real columns out of every tile but the two finest levels is now a cell width (kMaxRealCell = 16 blocks), so wherever
  the player's chunks have been generated the tiles drawn there are the real ones. The store is trimmed by distance when it grows past kKeepRealSummaries (6000, ~83 MB), a few hundred at a time every 32 frames. The light
  a real column carries is the chunk's own sky/block light **one block above its top** (`LodRealColumn::sky`, WorldRenderer::applyLight/refreshRealSummary): light does not enter a solid block,
  so a column read at its top block was at level 0 and every re-lit real column of a valley was drawn black (a whole river was a black gash in the field until this was fixed).
* **What a LOD column costs to make (the seedgen profile).** `FALCON_PROFILE_WORLDGEN=1` on `falcon_bench_chunks` splits a generated chunk (the fill's unit of work) as: **biomes 2.0 ms, density 2.8,
  aquifer fill 1.4, surface rules 2.7, caves+ores 1.3, chunk build 0.1** — 10.3 ms in the bench, 18-19 ms per chunk in the live game (contention). The LOD summary reads only the top 40
  blocks of each column and the trees, so a Distant-Horizons-style lean path would compute the density volume and the biome grid **only for a band around the surface** (the preliminary
  surface gives the band, with a margin), skip the underground stage, and leave everything it does not read as air: about 4-5 ms a chunk, i.e. 2-3 times the current rate. It must produce
  the same top 40 blocks and the same trees as the full chunk, so it needs its own test that compares the summaries of both paths chunk for chunk (and `test_worldgen_chunks` guards the
  full path's hashes) — that is the next piece of work, not a tweak.
* **Depth precision from high up.** The world pass's far plane grows with the camera's height (`farPlaneFor`, so the ground below is still in view), and with the 5 cm near plane
  the depth buffer's resolution at 300 blocks falls to `300^2 / (0.05 * 2^24)` ≈ 0.1 blocks — two surfaces a snow layer apart (0.125 blocks) then fight: that is the
  z-fighting reported from high up. It reproduces with the LODs switched off, so it is the chunk pass, not the LODs. The near plane now follows the far one **above y 256 only**
  (`clamp(far / 4096, 0.05, 0.25)`, 12 cm from 400 blocks up): at that height nothing can be within 12 cm of the eye, so nothing is clipped, and the ground pass is untouched
  (near stays 5 cm). The real cure would be a reversed-Z depth buffer or a logarithmic one; this is the cheap mitigation. Verified: the ground pose is unchanged (RMS 2.8 =
  cloud drift); the high pose could not be verified by capture — two runs of the *same* build differ there by RMS 47 (something in that pose is not deterministic yet),
  which is larger than the artefact being measured.
  * (For completeness, the depth maths: a 24-bit fixed depth over [near, far] resolves `d^2 / (near * 2^24)` at distance `d`. Radius 8 on the ground is far 288: 0.06 blocks at
    200 blocks. From 400 up, far is 483 and it is 0.19 blocks at 300 — past the 0.125 of a snow layer.)
* **Known issue: single-pixel dark dots on bright LOD ground.** At LOD distances a handful of pixels per frame (≈78 in one 854x480 capture of a snow-capped ridge) are
  single, very dark, olive pixels on the tops. Ruled out by measurement: the size of the sub-pixel quad growth (three times bigger changes nothing), the leaf-hole darkening
  (`t.a < 0.25`), and the LOD pass's own depth range (near = 0.4 * chunk distance, so its precision at 900 blocks is ~0.001 blocks). Switching the growth off makes it much
  worse (281 dots, nearly black) — so the growth seals most of them, and what is left is a seam artefact of some other kind. Next step: a debug mode that paints cells whose
  top quad is missing, or that writes the layer index as a colour, to find what the pixel behind is.
* **Which cells where.** Tiles are 32 x 32 cells. A quadtree splits a tile while its cell would be more than k times its distance wide: Low Detail k = 1/40 (cells from 8 blocks), Medium
  k = 1/100 (from 2), Full k = 1/200 (from 1: the cells next to the chunks are blocks). So the cells double in width each time the distance doubles, and a radius of 8192 chunks is
  nine levels of detail and a few hundred tiles (23 MB at Low).
* **Making them, nearest first.** The world's worker pool makes the tiles in two zones: the near one (exact heights) and the rest (*Residual*, corrected).
  Every wanted tile first gets a coarse stand-in three levels up (*Approximate*) so the horizon is covered at once; then the tile itself. The queue orders the near stand-in, the
  near tile, the middle stand-in, the middle tile, the far stand-in, the far tile; a finished tile is meshed there (a run of cells with the same top and colour is one quad: a calm
  sea is a few quads) and put on the GPU by the main thread within a budget, **nearest-first** (the results carry their priority), so the hot circle is what is on the GPU. Tiles
  are kept while they might be wanted again, within a budget of vertices. While tiles are missing, every core but one of them makes tiles (lodWorkerCount).
* **A tile is made by all the cores at once.** A near tile of 32 x 32 exact columns costs about 28 ms of CPU (18 ms of *Direct* heights and the rest the mesh): the player is looking at
  the horizon while it is made. So a tile is cut into up to eight bands of rows, each given to a different worker (LodSurface::gridRows writes one band into the tile's grid), and the last
  band to finish meshes it (LodRenderer::request). The bands share nothing but the grid they write their own rows into (no lock in the work), and no row's height depends on another row
  (a column's guess is the height nodes' interpolation plus the correction made by the column before it in the same row), so a tile is the same tile whichever way it is split, whichever
  worker makes which band, and however many bands there are: a tile remade after the settings change does not move. In game one band job takes about 4 ms (11 LOD workers); the three
  circles make the far end cheap enough that the horizon is there almost at once. (The near, middle and far modes are all banded; the old whole-chunk mode's one-job rule is gone.)
* **Drawing.** A pass of its own between the sky and the chunks, with its own near and far plane (so the depth buffer stays precise to 130 000 blocks); then the depth is cleared and the chunks
  are drawn over it. The haze (fog) is stretched to the far end of the LODs while they are on. 16 bytes a vertex, all the tiles in a few big buffers (a buffer a tile would be thousands of
  allocations), one draw a tile, tiles outside the view skipped. Shaders: the lod program (src/vulkan/shaders/lod.vert and lod.frag are its Vulkan twins). Only worlds this client generates
  itself have LODs (not a server's).

Measured (hidden, 10 threads, `falcon_bench_chunks --lod-bench --threads 10`, tiles of 32 x 32 cells, seedgen + mesh): the **near** *Direct* 512/1024/2048/4096 = 1.6 / 2.8 / 5.5 /
10.8 s; the **middle** *Residual* 0.73 / 1.44 / 2.85 / 5.69 s. In the game (`--bench 8`, LODs 256, render distance 8, 12
logical processors): 754 tiles loaded (4 building), 198 drawn, 5 levels, 66.6 MB, 4.0 ms a worker job, 0.4 ms of main-thread update. OpenGL and Vulkan draw the same picture (RMS 0.23
of 255). The tests: falcon_lod_tests (the mesher), falcon_worldgen_chunk_tests (the heights against real chunks); `falcon_bench_chunks --lod-bench --threads N` prints the cost and
the error of each way of getting a height, and the per-zone cost of 512 / 1024 / 2048 / 4096 tiles and their meshes.

Aids for looking at the LODs by hand, each an A/B that changes nothing in the world or the options: `FALCON_LOD_DEBUG_SOURCE=1` paints every column by where it came from (real red,
predicted blue); `FALCON_LOD_NO_BANDS=1` builds every wall from the biome family's layering, as before the columns carried their own runs; `FALCON_LOD_PREDICTED=1` leaves the real
summaries out altogether (the predicted-only LODs).

## Video Settings > Developer

The Developer page is a panel rather than a list of options (the fifth page of Video Settings). GameSession keeps the last 600 frames (falcon/game/frame_stats.hpp): how long each
one took, start to start, and how much of it the main loop (client.cpp) saw go to the world's update (chunks, LODs, ticks), the world's drawing, and the HUD and the menus — whatever is
left of the frame is the display (vsync) or the frame rate cap. The page shows the average frame rate and its time, the 1% and 0.1% lows (the slow frames that are felt as stutter, not the
average), which of those tasks takes the most of an average frame, the LOD numbers (tiles drawn, loaded and building, levels, triangles, video memory, the main thread's own cost in
update and draw, the time one tile job takes and how many threads make them), the chunks (loaded, sections drawn, draw calls, jobs waiting), and the memory (the process, block data,
meshes, pictures, LOD tiles). **Highest FPS Test** applies `applyHighestFps` — every option at its least: render distance 2 and simulation 5 chunks, no LODs (their tiles go back to the
driver, the most memory a world holds), no clouds, no particles, flat lighting, no mipmaps, solid leaves, no shadows, no vignette, no view bobbing, no vsync and no frame rate cap — and
restarts the counts, so the numbers shown next are the highest frame rate that world can make. **Restore** (and Undo) put the options back as they were before the test. **Reset counts**
clears the averages without touching a setting.

### What the Highest FPS Test's number counts

While the test runs, a frame is the least a frame can be, because the display is the ceiling: presenting one frame costs the driver hundreds of microseconds, which is a few
million of these frames. So the test measures the **frames the frame loop completes**, not the frames the screen takes: the world is not drawn, the HUD is not drawn (only the label),
nothing is presented but ten times a second, and the input is polled there too — but the world is still stepped, twenty times a second, exactly as it would be at any frame rate, so
what runs is a world and not an empty loop. A frame is then a counter and a branch and about **5 ns**: 190-200 million frames a second on a 12-thread desktop, and the label says
"frames made; the world is not drawn" rather than pretending the screen showed them. `--fps-test <seconds>` runs the same thing from the command line over `--play`, for a hidden
window and a number in the log.

## What an interface would have to cover (measured on the code, not guessed)

The renderer's whole dependence on OpenGL, counted in `src/` and `include/`:

| | |
|---|---|
| calls into OpenGL | 425, in 10 files: `world_renderer.cpp` 172, `panorama_renderer.cpp` 42, `texture.cpp` 35, `gui_renderer.cpp` 34, `shader.cpp` 29, `hand_renderer.cpp` 25, `texture_array.cpp` 20, `render_target.cpp` 20 |
| distinct functions | about 60 (no geometry shaders, no compute, no instancing, no tessellation, no multisampling) |
| shader programs | 6, all `#version 330 core`, embedded as strings (world, sky, selection lines, GUI, panorama + its blur, held item) |
| buffers | vertex, index (one shared quad index list), one big **arena** vertex buffer (`BufferSubData`, `CopyBufferSubData` to grow and compact it), dynamic and stream buffers |
| textures | 2D (GUI atlases, fonts), **2D array with mip levels** (block textures; mips are built on the CPU), **3D** (the carried-light volume, `R8`), **cube map** (panorama), render-target colour textures |
| render targets | two off-screen colour targets (the panorama blur), the window's back buffer, and a read-back of it (screenshots) |
| draws | `DrawArrays`, `DrawElements`, `DrawElementsBaseVertex` (one per visible section), `MultiDrawElementsIndirect` |
| state | blend with separate colour/alpha factors, depth test / mask / func, cull face / front face, scissor, viewport, clear |
| queries | GPU timer (`TIME_ELAPSED`), three in flight |

## What would still be worth doing

* **A real `RenderDevice` interface** (buffers, textures, samplers, render targets, pipelines, a command list; no GL enum above it), with the renderers ported to it one at a time. The
  Vulkan layer above makes this easier to judge than it was: its list of what the game really needs is the list of what the interface needs. It is the way to a Metal backend (macOS),
  and the way to a Vulkan path that is faster than "OpenGL's calls turned into Vulkan's": pipelines made ahead, one descriptor set per material, no tracking of OpenGL's state.
* **Metal** (macOS) with its own window code (`CAMetalLayer`).

## Shader packs (Iris / OptiFine)

A pack is read from `<game folder>/shaderpacks` (a .zip or a folder, `shaders/` at its root or one folder down) by `src/shaderpacks/` and drawn by `src/gfx/iris_pipeline.cpp`.
Falcon's own one-pass packs (`shaders/falcon.frag`) still go through `ShaderPipeline`; everything below is the Iris/OptiFine contract. Packs are OpenGL only: the Vulkan renderer
runs its own ahead-of-time shaders, so a pack selected there is logged and ignored.

### The frame, in the order the programs run

1. `beginScene` (client.cpp): the pack's colortex buffers that any of its programs write are cleared (one clear for eight, `colortexClear=false` keeps the old picture),
   then colortex0 and the scene depth are cleared, **`setup`** runs, then **`begin`**. (Iris runs setup before the shadow pass and begin after it; this renderer draws the sky before
   the shadow pass, so both run here, before anything is drawn over colortex0 — a begin that fills colortex0 must not wipe the sky. The difference: begin does not see this frame's
   shadow map.)
2. The sky: **`gbuffers_skybasic`** (a box round the camera through the pack's chunk vertex stream) and, when the pack has it, **`gbuffers_skytextured`** (the sun and the moon,
   two camera-facing squares 100 blocks off, renderStage `SUN`/`MOON`, the game's own pictures as the pack's `texture`).
3. The vanilla clouds (the game's cloud cells, unless the pack has `gbuffers_clouds`) and the LOD columns are drawn by the game's own shaders into colortex0, before the shadow pass.
4. **Shadow pass** (`shadow`, or an old pack's `shadow_solid`/`shadow_cutout`, then `shadow_water`): every visible section the shadow box holds (a culling test, see below) into
   shadowtex0 and shadowcolor0/1; afterwards the opaque depth is copied to shadowtex1, so a pack can tell water from stone.
5. `beginGeometry`: the chunks through **`gbuffers_terrain`** (or `gbuffers_terrain_solid`/`_cutout` for an old pack), then the clouds through **`gbuffers_clouds`** (the quads
   built above, camera-relative, renderStage `CLOUDS`).
6. **`deferred`**, `deferred1`… after the opaque layer and before the translucent one, with depthtex1 holding the opaque depth.
7. **`gbuffers_water`** for the translucent layer (blend per output).
8. Then, still inside those passes, the per-object programs over the geometry the game draws itself: **`gbuffers_entities`** (mobs, the player's body seen from
   outside, dropped items and the items a player seen from outside holds), **`gbuffers_hand`** / **`gbuffers_hand_water`** (the first-person arm and what it holds),
   **`gbuffers_weather`** (the rain and the snow) and **`gbuffers_lightning`** (a bolt). The selection outline and the debug lines go through **`gbuffers_line`**, the
   cracks of a block being broken through **`gbuffers_damagedblock`**, the blocks that fall and the TNT that burns through **`gbuffers_block`**. Each is the game's own
   geometry, handed over in Iris's standard vertex stream; a pack that does not have the program keeps the game's shader for that geometry (the load log lists those).
9. `finishScene`: **`composite`**, `composite1`…, then **`final`** onto the window.

Entities and the hand are drawn after the clouds and before `deferred` (as Iris draws them), the weather and the cracks after the world and before `finishScene`.
Particles are still drawn by the game's sprite shader into colortex0 after `endGeometry`, so a deferred pass sees their colour but not their own program.

### Supported

* Programs: `setup`, `begin`, `shadow`, `shadow_solid`, `shadow_cutout`, `shadow_water`, `gbuffers_terrain`, `gbuffers_terrain_solid`, `gbuffers_terrain_cutout`, `gbuffers_water`,
  `gbuffers_skybasic`, `gbuffers_skytextured`, `gbuffers_clouds`, `gbuffers_entities` (+`_glowing`), `gbuffers_hand`, `gbuffers_hand_water`, `gbuffers_weather`, `gbuffers_block`,
  `gbuffers_line`, `gbuffers_damagedblock`, `gbuffers_lightning`, `deferred`+`deferredN`, `composite`+`compositeN` (up to 127), `final`. Both layouts:
  `shaders/program/<name>.glsl` with `VERTEX_SHADER`/`FRAGMENT_SHADER` blocks, and the old `shaders/<name>.vsh`/`.fsh`.
* `shaders.properties`: `program.<name>.enabled` (literal true/false; `world0/` prefixes; a condition is left on), `blend.<name>[.colortexN]=on|off`, `alphaTest.<name>=off|0..1`,
  `texture.<stage>.<sampler>=<png>`, `const.int|float|bool.<name>=<value>` (given to the programs as uniforms of that type), `size.buffer.<buffer>=<scale>|WxH` (colortex1–15 and
  the shadow map), the geometry switches `sun`, `moon`, `clouds`, `rain`, `beacon` (a switch the pack turns off is not drawn: no sun or moon quad, no clouds, no rain, no
  beam), and `variable.`/`uniform.` values (with `#if`/`#define`) including the packs' little expression language (BSL's `timeAngle`, `brightness`).
* Buffers: colortex0–15 with `colortexNFormat` (`RGBA8`, `RGBA16F`, `RGBA32F`, `R11F_G11F_B10F`, `RGB10_A2`, the 8/16-bit normals, `R8`/`RG8`/`R16F`/`RG32F`, …) and
  `colortexNClear`; depthtex0/1/2; shadowtex0/1 (2048², hardware depth compare); shadowcolor0/1 with `shadowcolorNFormat`; noisetex (generated once); custom textures.
  Every full-screen pass writes into a second (ping-pong) texture of the buffer it names and the buffers swap after the pass, so a pass may read and write the same colortex.
  A program's `//sRGB` line makes the colortex it writes an sRGB buffer (GL encodes what it writes, decodes what is sampled from it); colortex0 is the exception (below).
* Geometry: the packed chunk vertex stream (`vaPosition`, `vaUV0`, `vaColor`, `vaUV2`, the face at location 5, the block id at 7) is mapped onto what a pack writes: `gl_Vertex`,
  `gl_Color`, `gl_Normal`, `gl_MultiTexCoord0/1`, `mc_Entity`, `mc_midTexCoord`, `at_tangent`, `ftransform`, `gl_ModelViewProjectionMatrix`, `gl_TextureMatrix`. The blocks'
  `mc_Entity` ids come from the pack's `shaders/block.properties` (read once and looked up in the game's registry). Everything else (clouds, sun, moon, entities, the hand, the
  weather, the cracks, the lines) uses the standard `at_pos`/`at_uv`/`at_color`/`at_normal`/`at_light` stream; an entity's `entityId` is the pack's
  `entity.<id>=minecraft:<type>` line of `shaders/block.properties`, -1 for one it does not name.
* Uniforms: the full Iris set (matrices and their inverses, camera and previous camera, sun/moon/up/shadowLight directions, fogColor/skyColor, times, day, rain/wetness, eye light,
  view size, near/far, alphaTestRef, renderStage, texelSize, the computed values, the pack's consts). `gbufferPreviousModelView/Projection` and `previousCameraPosition` are
  the frame before this one. `gbuffers_hand` reads the hand's own matrices (`gbufferProjection` is the hand's 70-degree lens, `gbufferModelView` its bob), as Iris gives them.

### What a pack cannot rely on

* `setup` and `begin` run before the sky and the shadow pass here (Iris runs `begin` after the shadow pass): a `begin` that samples shadowtex sees the frame before
  this one's shadow map.
* Still the game's own shaders: `gbuffers_basic`, `gbuffers_textured`, `gbuffers_textured_lit` (the particle engine and the sprite renderer draw through their own
  shader: their quads land in colortex0 but never in the pack's extra buffers), `gbuffers_armor_glint` and `gbuffers_spidereyes` (this renderer has no glint pass and draws
  a spider's eyes as part of its one model), `gbuffers_beaconbeam` (the beam goes through the sprite renderer too: `beacon=off` is honoured, the program is not run),
  `gbuffers_entities_glowing` (one entities pass draws them), `shadow_entities`/`shadow_block`/`shadow_lightning` (the shadow map still holds the terrain only, so
  colored shadows from entities and the hand are absent), `deferred_pre`, `shadowcomp`/`shadowcompN` (compute: OpenGL 4.3). Item frames, paintings, flames, fishing hooks and
  experience orbs are drawn into colortex0 with the game's entity shader (visible to a deferred pass, not to its own program). A remote player's and a test mob's
  `gbuffers_entities` light map is full sky light: their pose is built where the block's light levels are not read (local mobs and the player's own body carry them).
* `size.buffer.colortex0` and `size.buffer.depthtex*` are not applied: the scene's depth texture is the window's and a framebuffer needs attachments of one size. `size.buffer`
  on the shadow map is.
* Distant LOD columns and the mob shadow blobs are drawn by the game's shaders over colortex0. The Chunk Fade option is off while a pack draws the terrain: the fade is a
  per-vertex attribute of the game's own world shader, so a pack's `gbuffers_terrain` would need a uniform per section and a full re-upload at every step of every fade.
  `depthtex2` is the opaque depth like `depthtex1` (there is no separate pass to give it).
* The skybox is a box, not a dome; `gbuffers_skybasic` gets no stars of its own (the game's stars are not drawn when the pack draws the sky).
* A pack's `//sRGB` on colortex0 is read and reported but not applied: the sky, the clouds and the LODs are drawn into colortex0 by the game's own shaders, which write
  display-ready colour. `final` writes to the window, which is not an sRGB framebuffer, so a pack that tonemaps to gamma space (what Iris packs expect) is right.

### Fallbacks (a pack never leaves the window black or half-defined)

* No program of the pack could be built: `load` returns false (the game's renderer draws the frame, one log line).
* One pass fails: it is logged and left out; the rest of the chain still runs, and that geometry keeps the game's shader for the frame.
* No `final` (or its program failed): colortex0 is shown on the window through a built-in copy pass.
* A program is switched off in `shaders.properties`: it does not run, and the buffer it would have written is still cleared at the start of the frame.
* A pack with no terrain program: the game's world shader draws into colortex0 and the pack's screen passes run over it.
* A pack with no `gbuffers_entities`/`_hand`/`_weather` and so on: the game's own shader draws that geometry, into colortex0 and in the same frame order.

### Performance

The shader path is optimised against the same rules as the game's: uniform locations are looked up once per program (`buildPass`), the matrices' inverses once per frame, the
colortex clears are batched, the ping-pong textures are made only for buffers a full-screen pass writes, and the shadow pass skips sections the 160-block shadow box cannot hold
(`IrisPipeline::shadowCasterVisible`: a sphere test against the shadow projection). `FALCON_IRIS_PROFILE=1` puts a GPU timer round the shadow pass, the opaque layer, the water
layer and every screen pass, and logs `[iris] '<pack>' GPU: shadow X ms, gbuffers Y ms, …` every 240 frames; `tools/benchmark.ps1 -ShaderPack <id>` runs `--bench` hidden on a
selected pack and prints those lines (it writes `shaderPack:<id>` into the scratch game's `falcon_options.txt`). `tools/iris_check.cpp` compiles every program of a pack and prints
its outputs, blend flags and alpha test without opening a window.
