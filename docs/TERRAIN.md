# Against vanilla and terrain checks

On one PC, in the same world at render distance 8, Falcon is in the world after about 5 s (9 s on its first start) where vanilla 26.3 took about 15 s, and uses about 245 MB where vanilla used about 1.5 GB.
No frame rate comparison was run, and vanilla does more work (structures, mobs, particles). The method, the caveats and the scripts are in `docs/vs-vanilla.md` and `tools/vs_vanilla`; the
site in `website/` shows the same numbers.

`tools/vanilla-reference.ps1 -OutDir <folder> -Seed <seed>` runs the game's own dedicated server headless (from the 26.3 jar the launcher
installed, in a folder of its own; it needs `eula=true`, so the script only runs with `-AcceptEula`, your own agreement to Mojang's EULA) to
generate a 16 x 16 chunk area, and `Falcon --compare-vanilla <folder>\world` generates the same chunks from the same seed and compares
them block by block with the game's region files. Measured on the seed `-2979490181791285901` (256 chunks, 25 million blocks):

* **The terrain is the game's**: the spawn is the same block (0, 36, 0) and **98.8 %** of the 65,536 columns have the same natural
  surface height (the rest are caves that open to the sky and structures).
* **93.8 %** of all blocks are the same with the generator alone. What differs is what the game's *features* add and Falcon does not
  make yet: the underground blobs and ores (tuff, andesite, diorite, granite, gravel and dirt blobs, coal, iron, copper, redstone and
  diamond ore), dripstone caves, water pockets, the trees and leaf litter (Falcon's own trees are an approximation, not the game's
  placement), and structures (mineshafts). The carvers (caves and canyons) are a small part: 0.4 % of the blocks.
* `FALCON_DUMP_NBT=1` and `FALCON_DUMP_TOPS=1` print the structure of a chunk and the column heights of chunk 0,0 for debugging.
