# The world in singleplayer: the day, the mobs, the dimensions

What a singleplayer world does beyond its terrain, how it is built, and what was and was not checked. Falcon's own simplification of the game's rules in every case, with the game's numbers
(health, speed, damage, ranges, cooldowns, drops, the sky's colours) where they are known.

## The day and the night

- `world/day_cycle.*`: the time of day (0 sunrise, 6000 noon, 12000 sunset, 18000 midnight), saved with the world. `/time set|add|query|pause|resume|rate` as the 26.3 command tree has them
  (`day`, `noon`, `night`, `midnight` and `minecraft:` markers; `advance_time` game rule; F3 shows the time and the moon phase).
- The sky is **data**: the game keeps it as keyframed tracks in `data/minecraft/timeline/day.json` (sun and star angle with a cubic Bezier ease, sky, fog, sky-light colours and factors,
  the star brightness, the sunrise and sunset colour) and the base colours in `dimension_type/overworld.json`. `daycycle::Timeline` reads them at run time and evaluates them the way the game
  does. Without the files a closed-form approximation is used (it agrees to within a tick or two).
- `sky.frag` (and its Vulkan twin) draws the glow, the stars, the sun and the moon with its eight phases; the light map takes the game's `SkyFactor`, `SkyLightColor` and `AmbientColor`
  (so the night is blue and dim and not black), and so does the CPU copy of the light map that items, mobs and the hand use (`setEntitySkyLight`).
- Checked: logic tests (`falcon_logic_tests`) for the maths and the timeline reader, hidden screenshots at dawn, dusk, night and with the moon. Not checked: against the real game side by side.

## Mobs

- `world/mob.*`, `mob_path.cpp`, `mob_spawn.cpp`: pigs, cows, sheep, chickens; zombies, husks, skeletons, creepers, spiders; endermen; zombified piglins, blazes, ghasts; the Ender Dragon and the
  end crystals. They are drawn from the game's own models by `MobRenderer`.
- Body: the game's `LivingEntity` physics (gravity 0.08, drag, ground friction, the speed attribute turned into acceleration, step height 0.6, jumping, swimming up, fall damage, lava, drowning
  not), knockback, hurt flash, the fall on the side when dead, burning in daylight for zombies and skeletons, endermen hurt by water.
- Brain (not the game's goal selectors): passive mobs stroll (one try in 120 ticks, ten blocks), look at the player, and run when hit; hostile ones notice the player within their follow range,
  walk a path found with A* over the blocks (`findMobPath`: steps up one block, drops three, avoids lava, fire and deep water, goes round walls), strike when close (damage scaled by the
  difficulty as the game does), a creeper swells for 30 ticks within three blocks and blows up (power 3), skeletons keep their distance and shoot arrows (speed 1.6, spread by difficulty), spiders
  leap and climb, endermen turn on a player who looks at their head and teleport, zombified piglins come in a crowd once one is hit, blazes hover and shoot three small fireballs, ghasts a
  large one.
- The player hits mobs with the attack cooldown, critical hits and sprint knockback (`GameSession::attackMob`); mobs hurt the player through `GameSession::hurt` (armor counts), knock them back
  and tilt the view. Killing gives the loot table of the species and the experience points (no orbs yet: the points go straight to the bar).
- **What a mob wears and holds** (`Mob.equipment`, rolled by `rollMobKit` at spawn from the species' `Mob.populateDefaultEquipmentSlots` kit and the difficulty's
  `DifficultyInstance.getSpecialMultiplier`: nothing on Peaceful, 0.75 on Easy, 1.0 on Normal, 1.5 on Hard). A zombie, husk, drowned or zombie villager has a
  `0.15 * multiplier` chance of an armour set (leather to diamond, the whole set one material, with the game's three 9.5 % tier upgrades and its side chance to stop at each piece) and a
  one-in-twenty iron sword; a skeleton, stray or bogged the same armour and a bow; a wither skeleton a stone sword; a piglin a golden sword or a crossbow; a piglin brute a golden axe; a
  pillager a crossbow; a vindicator an iron axe. The armour points count in `Mobs::hurt` with the player's own arithmetic (`CombatRules.getDamageAfterAbsorb`, toughness and all), so a
  blow of eight does 6.72 to a mob wearing eight points of armour — and a weapon adds its attack damage to its blow. Every slot drops on death with the game's 8.5 % a piece, except the
  zombie's iron sword, which the game sets to always drop. `FALCON_TEST_MOB_KIT=hard` forces the roll's difficulty.
- **Picking things up** (`Mobs::pickUpItems`, Mob.canPickUpLoot and Mob.canReplaceCurrentItem): a zombie, a skeleton or a piglin can take loot (by the same `0.55 * multiplier` roll the
  game gives the zombie, and always for a piglin); every tick each of them looks at the items within a block of its box, and takes the first one whose own slot (a helmet on the head, a
  sword in the hand) is empty or holds something worse — armour by its armour and toughness, a weapon by its damage. What it takes is dropped again when it dies. A mob takes no blocks or
  food.
- **Evoker fangs** (`kMobFangs`, `Projectile::Kind::Fangs`): an evoker with its target between three and sixteen blocks in sight raises sixteen fangs out of the ground in a line towards
  them, 1.25 blocks apart and a tick later each; each one bites for six damage eight ticks after it comes up, and the evoker casts again three seconds later. It still swings at anything that
  comes close.
- What is **not** done: a mob's weapon is not drawn (the armour is: the model's own `#helmet`/`#chestplate`/`#leggings`/`#boots` layers in the body's pose with the game's armour
  pictures, but `MobRenderer` has no item-model path for the sword); a server's mobs wear nothing (their equipment is not read from its packets yet).
- Coming and going: animals appear with a chunk (one in ten chunks has a herd of four on its grass, once, remembered in the save), monsters appear in the dark (24 to 100 blocks from the player,
  light by the game's rule, the sky light less what the night takes away, a cap of 70, packs of the game's size), and fade away beyond 128 blocks or, slowly, beyond 32. `/summon` makes any of them;
  `/kill` removes them. They are saved with the world.
- Not done: the game's real spawn tables by biome and the caves' special cases, most other mobs (the wither, the shulker, the ravager, the vex, the elder guardian, the sniffer ...),
  mobs picking up blocks, doors, boats and minecarts for mobs, pathfinding to open doors or swim, fire on a burning mob, the real dragon phases (landing, perching,
  breath clouds). A shulker's bullets, a ravager's bite and the wither's skulls are not here either: Falcon has none of those three mobs, and the evoker is the only spell caster it does have
  (see its fangs above). Raids and patrols are not started: they hang on a bad omen effect, a village's bed and bell memory and pillager waves, and `world/trading.cpp` has none of that.
  Villagers and their trades are in the section below.

## Animals: breeding, taming, wool

`world/breeding.*` is the game's own rules on their own (tested without a world); `world/mob.cpp` carries them out and `game/game_session_animals.cpp` is the right click.

- **Food** is the game's item tags, read at run time from `data/minecraft/tags/item/<species>_food.json` (nested tags such as `#minecraft:meat` resolved), not written into the code: wheat for a
  cow, a sheep, a mooshroom or a goat; carrot, potato and beetroot for a pig; the six seeds for a chicken and a parrot; cod and salmon for a cat and an ocelot; the meat tag and the fishes for a
  wolf; a horse's eight foods for a horse, a donkey and a mule; wheat and hay for a llama; carrot, golden carrot and dandelion for a rabbit; sweet berries for a fox; bamboo, seagrass, crimson and
  warped fungus for a panda, a turtle, a hoglin and a strider. (The built-in copy of 26.3's tags is used when the data folder has none, so the tests run without it; a data pack that changes a
  tag is honoured.)
- **Breeding** (Animal.setInLove / getBreedingPartner / spawnChildFromBreeding, BreedGoal): feeding a grown animal that is not in its cooldown puts it in love for 600 ticks, and two of a kind in
  love within eight blocks walk to each other; within a block and a half they have a baby between them, pay the player 1 to 7 experience, and both take a 6000-tick cooldown (five minutes).
  A baby's speed and health are the mean of its parents' moved by up to a twentieth (Animal's attribute inheritance), so a line of cows drifts. The hearts the game shows are **not drawn**
  (the particle engine has no breeding burst): the state is in `FALCON_MOB_LOG` and in the `animal:` lines of `logs/client.log`.
- **Babies** (AgeableMob): age -24000, so twenty minutes to grow up; half the size, drawn at 0.5 from the game's own baby model and picture (`<model>_baby#main`, `<name>_baby.png`, which every
  animal has), with a baby's half-size box. They follow the nearest grown one of their kind (FollowParentGoal), cannot breed, and drop neither loot nor experience. Feeding one takes a tenth of
  the time it has left off (a tenth of 20 minutes is 2 minutes a feeding; the last ten seconds are the age counting down a tick at a time).
- **Taming** (TamableAnimal.tame): a wolf with a bone (one in three), a cat or an ocelot with cod or salmon (one in three), a parrot with seeds (one in ten); the item is used up whether or not
  the animal gives in. A tamed one keeps near the player (comes past ten blocks, is put beside them past twelve), sits down where it is when right-clicked with an empty hand, and a wolf wears the
  game's tame picture (`entity/wolf/wolf_tame`). A horse, a donkey, a mule or a llama is tamed by an empty hand, one attempt in three: the game's bucking ride is **not** modelled, since the
  player cannot sit on an animal here, so the hand is the whole attempt. **Not done**: riding a tamed horse or llama, a llama's chest and its caravan, the wolf attacking what its owner hits,
  and the collar: a cat's or a wolf's collar is dyed and saved but **not drawn** (its layer needs a cutout the mob shader does not have).
- **Wool**: shears on a sheep give one to three wool of its colour and leave it shorn (a lamb has none); a dye colours it (`Color`), or the collar of a tamed wolf or cat. A shorn sheep grows its
  wool back after a while (Falcon's own 10 to 30 second timer) if it stands on grass, which it eats and turns to dirt (EatBlockGoal). The fleece is drawn with the dye's own colour.
- An empty bucket still milks a cow (and a mooshroom) through the bucket's own code. Villagers breed by their beds in the game, which is not done here: only the food-based animals above.
- Saved with the mobs (`Age`, `InLove`, `Tame`, `Sitting`, `CollarColor`, `Color`, `Sheared`, and the inherited speed and health).
- Test aids: `FALCON_MOB_LOG=1` prints every mob once a second, with what it holds and wears; `FALCON_TEST_MOBS=ender_dragon,ghast` draws a row of models in front of the player;
  `FALCON_TEST_MOB_PACK=zombie,husk,evoker` puts real mobs there instead (their kits are rolled, so a capture shows them), with `FALCON_TEST_MOB_KIT=hard` fixing the roll's difficulty;
  `FALCON_TEST_ANIMALS="cow,cow:baby,sheep:love,wolf:tame"` puts real animals three blocks in front of the player (`:baby`, `:love`, `:sheared`, `:tame`),
  and `/summon cow` puts one down to feed.

## The Nether and the End

- A dimension is an `OverworldGenerator` built from `noise_settings/nether.json` or `end.json` (the generator now takes any min_y and height inside the world, a lava or air default fluid, and
  the Nether's and the End's biome sources: five points on two noises, and `TheEndBiomeSource`). The End needed three new density functions, `distance_to_point`, `slice` and
  `end_outer_islands` (the outer islands' simplex noise is the game's, from a legacy random source with 17292 values skipped).
  The settings of both say `legacy_random_source: true`, and the random state follows the same rule: the positional factory is `LegacyRandomSource(seed).forkPositional()`,
  named noises and the surface rules' random factories come from it by the name's hash, the old blended noise draws from `LegacyRandomSource(seed)`, and the Nether's temperature and
  vegetation noises are made the old way (`LegacyFbmInitializer`: one Perlin per octave from the same source, 262 values skipped for an unused octave) from `LegacyRandomSource(seed)` and
  `(seed + 1)`. So the terrain, the surface and the biomes of both are meant to be the game's own for a seed. **That is not checked against the real game**: the Overworld's is (the chunk
  tests), the Nether's and End's has no reference data yet. The Nether's decoration is the game's own placed features now (`world/features.cpp` and `world/feature_nether.cpp`): the
  biome's lists, all eleven steps, `FeatureSorter`'s order and the game's seeds, as the Overworld's are. The Nether's caves are ported (`worldgen/nether_carver.*`: the 26.3 cave carver with
  `nether_cave.json`: one chance in five per chunk of up to nine tunnels, five times as high as wide, lava below y 32), with the game's random numbers but not yet checked against its blocks.
- `WorldRenderer::enterDimension` empties the loaded chunks and starts making another dimension's; the light engine has a no-sky mode for the Nether. Each dimension keeps its own edits, items,
  containers and mobs, in `falcon_save.dat` (Overworld) and `falcon_save_nether.dat` / `falcon_save_end.dat`; the player's dimension and position are saved.
- Nether decoration (`world/nether_decoration.*`): the game's own placed features and nothing else. The biome's lists name `spring_open`, `spring_closed`, `spring_lava`, `spring_delta`,
  `spring_closed_double`, `patch_fire`, `patch_soul_fire`, `glowstone_extra`, `glowstone`, the mushrooms, `patch_crimson_roots`, `weeping_vines`, `twisting_vines`, `nether_sprouts`,
  `crimson_fungi` / `warped_fungi`, `crimson_forest_vegetation` / `warped_forest_vegetation`, `delta`, `small_basalt_columns`, `large_basalt_columns`, `basalt_pillar`, `basalt_blobs`,
  `blackstone_blobs` and the ores; the feature classes behind them (`random_neighbor_spread`, `overlay`, `single_block_pillar`, `projected_random_patchy_square`,
  `stepped_column_cluster`, `huge_fungus`, `delta_feature`, `netherrack_replace_blobs`, plus the shared `spring_feature`, `simple_block` and `block_column`) are ported in
  `src/world/feature_nether.cpp` and named by their 26.3 class. The hand-written pass this file used to run is gone, so a block the data places is placed once. Not done: bastions,
  nether fossils, and `end_podium` / `bonus_chest` / `void_start_platform` (the other feature types no Nether or End list names).
- The dimensions' structures (`world/structure_nether_end.cpp`, placed by the game's own `structure_set` grids, `world/structures.cpp`):
  - **The nether fortress** on `nether_complexes` (spacing 27, separation 4, salt 30084232; the fortress takes the 2/5 of a place that its weight in the set gives it and bastions, which are not
    drawn, none) at y 64: two bridges of nether bricks crossing over the lava sea on arches down to the ground, railings of nether brick fence, rooms at the ends of the bridges, a blaze spawner
    on a fenced platform in one of them, and chests. **This is this client's own approximation, not the game's layout**: the fortress has no templates (NetherFortressPieces is code) and its
    bytecode was not at hand when it was written. The spawner is the block alone: the mob it spawns lives in a block entity, which is not written, so nothing spawns from it.
  - **Bastions and nether fossils** are read from the game's data (`structure/bastion/*.nbt` jigsaw, `nether_fossil` templates) on their own grids, and `ruined_portal_nether` on
    `ruined_portals` at material `nether`.
  - **The end city and its ship** on `end_cities` (spacing 20, separation 11, triangular spread, salt 10387313) on the outer islands (`end_highlands`/`end_midlands`). The pieces are the game's
    own templates (`structure/end_city/*.nbt`: base_floor, tower_base/piece/floor/top, second_floor_1/2, fat_tower_*, bridge_*, ship, the roofs) applied with the jigsaw port's own rotation
    rules, so the blocks are the game's; the ASSEMBLY (which tower, how many floors, the bridges out of it and the one ship at the end of a bridge) is this client's reading of EndCityPieces.
    A city has one ship, as the game's do; its chests are empty because the loot tables are not read.
- Portals: fire in a frame of obsidian (4x5 up to 21x21) lights a Nether portal (`PortalShape`), a broken frame puts it out; four seconds inside (none in creative) travel with coordinates times
  or over eight, the portal that is near is used or one is made (a frame, a platform). An eye of ender in an end portal frame opens the End portal when the ring of twelve is filled.
- **Strongholds** (`world/structure_stronghold.cpp`): 128 per world, on the game's own rings (`ConcentricRingsStructurePlacement`, read from `structure_set/strongholds.json`: count 128,
  distance 32, spread 3, preferred biomes `#minecraft:stronghold_biased_to`) — three to a ring, the first ring about 1408 to 2688 blocks out and every ring after it about 3072 blocks further.
  Each one is a spiral staircase up to the surface, a crossing room, corridors north with a long hall, a library or a hall to the east, a prison hall or a fountain to the west, and the
  **end portal room** at the far end with the game's twelve `end_portal_frame[eye=false,facing=...]` blocks in the ring of twelve round a 3 by 3 hole, each facing into it, so filling them
  with eyes of ender opens the portal. The rooms are the game's set of rooms in the game's materials, but **the layout is this client's own approximation**, not a port: the stronghold has no
  templates (StrongholdPieces is code) and its bytecode was not at hand when it was written. The dice are the hash the grids use, not the game's RandomSource, so a seed does not give vanilla's
  coordinates. `FALCON_STRUCTURE_DENSE` shrinks the rings as well as the grids, so a screenshot run finds one near the spawn.
- The End: the obsidian platform at 100, 48, 0, the ten pillars (two caged) and the chorus plants are the game's placed features now (`end_platform`, `end_spike`, `end_gateway_return`,
  `chorus_plant` over the End's own island terrain, through `world/features.cpp`); the dragon and a crystal on each pillar the first time the player arrives, the boss bar, the crystals healing the
  dragon, the exit portal with the egg once it is dead. A crystal that is hit blows up (power 6). The fight follows `EnderDragon`'s phases (holding, strafing, landing on the portal, sitting,
  taking off, charging, dying), the healing, the death flight and rise, the 12000 XP split and the first-kill egg; the exit podium (`EndPodiumFeature`) and the portal ring are built when the
  dragon dies, a new gateway is opened in the ring at radius 96 (y 75), the gateway block entity's destination (hub at 1024 blocks out, creating its `END_ISLAND` if needed, or the matching
  return gateway) is written, and `end_island` is placed for the hub island. The dragon body still takes full damage rather than vanilla's body/neck reduction.
- Test aids: `FALCON_START_DIMENSION=1` (Nether) or `=2` (End) starts there; `falcon_dim_probe --dim nether|end [--chunk X Z] [--slice Z] [--map N]` prints what a generator makes without the game
  (`cmake --build build --target falcon_dim_probe`).
- Checked: hidden screenshots of the Nether (soul sand valley, wastes with fungi), the portal (made by commands, entered by `/tp`), the End (pillars, boss bar, models), the logic tests, and
  all test suites. Not checked by eye: the active exit portal and egg, the crystal beams, the dragon's death particles and rise, saving and loading in the Nether and the End, the End portal by
  eyes, returning from the End.

## World generation: what is the game's and what is not

The features a chunk grows are the game's placed features (`world/features.cpp`): the data of `worldgen/feature` and `worldgen/placed_feature` read at run time, the game's decoration
random per chunk and per feature, the game's `FeatureSorter` order, and the placement modifiers. `tools/feature_probe.cpp` is how one proves a block landed where the game puts it
(`falcon_feature_probe --seed 12345 --chunk 0 0 --find dripstone --find sculk --find moss`, `--steps`, `--map N`, `--ores`).

**The game's now (this pass):**

* **Dripstone** (`minecraft:speleothem_cluster`, `minecraft:speleothem`, `SpeleothemUtils` + `Column` + the pointed block's states): the discs of `dripstone_cluster`, each column with its
  own chance of a stalactite/stalagmite, the wet pool at the floor, the meeting tip (`tip_merge`), the base/tip thickness ladder, `waterlogged`, and the single `pointed_dripstone` with its
  base patch and spread. `large_dripstone` (the huge pointed stalactites) is **not** ported. The normal-number draws the cluster uses are the game's (`LegacyRandomSource.nextGaussian`), and
  `clamped_normal` int/float providers were added for them.
* **`vegetation_patch` / `waterlogged_vegetation_patch`**: the disc, the surface scan, the `depth` ground pass, the edge-column chance, the bottom-block chance and the vegetation pass over
  the positions in the order a Java `HashSet<BlockPos>` would visit them. Used by moss patches, pale moss and the clay pools of lush caves.
* **`monster_room`** as the *feature* (ten tries a chunk as the data's `count` says): the room's wall, floor and ceiling cut into the rock it fits, the opening count (one to five) that keeps
  it, the cobblestone/mossy mix, one or two chests against a single wall facing away from it, the spawner. It is no longer the client's own grid structure; the room is only the blocks
  (a chest has no loot and the spawner does not spawn — no block entities are written).
* **`lake`** (lava lakes: the surface and underground placed features): the ellipsoid mask, the fluid below the middle and air above, the barrier wall, the cold-biome ice (for a water lake).
* **`geode`** (`amethyst_geode`): the density field of the distribution points plus the parity noise made from the world seed, the layer thresholds and crack, the buds.
* **`iceberg`** (`iceberg_blue`, `iceberg_packed`): `IcebergFeature`'s shape — a pile of horizontal sections whose radius shrinks with height (a round kind and an ellipse kind), the smoothing pass
  that clears the rims, the cut-out bay carved into one side, and the snow the packed kind sprinkles over its top. Every draw is the game's, in its order, including the ones in the loop
  conditions. The one difference is `Math.sin`/`cos`: the platform's may differ from the game's by a unit in the last place, which can only matter for a block exactly on an edge.
* **`sculk_patch`** (`sculk_patch_deep_dark`, `sculk_patch_ancient_city`): `SculkPatchFeature` with the whole `SculkSpreader` — the charge cursors, their walk over the 18 neighbours, the
  `SculkBlock` growths (sensors and shriekers) and the decay by distance, `SculkVeinBlock`'s vein spreading (`MultifaceSpreader` with the vein's config, the three spread types, the same
  position one and `regrow`), and `canSpreadFrom` / `canPlaceGrowth`. **A patch is cut at the chunk border**: the port answers air for blocks of a neighbouring chunk (it re-runs a
  neighbour's features against this chunk's world), so a cursor that walks out of the chunk comes to rest there, and a neighbour's patch does not reach in. Within a chunk the spread is
  the game's. The sculk particles and sounds the game plays while it spreads are not played (they write no block).
* **The End**: `end_platform`, `end_spike` (the ten pillars with the game's own seed-derived places and the two cages), `end_gateway_return`, `chorus_plant` and `end_island` (the small
  islands of the `small_end_islands` biome: a ball of end stone of radius 4..6, one block lower and smaller per layer) are placed through `Features` over the End's own island terrain.
  That terrain is the game's: the End's noise router's `final_density` reaches `end/sloped_cheese` = `end/islands` (the main island's `distance_to_point`/`slice` term maxed with
  `end_outer_islands`) + `end/base_3d_noise`, so the outer islands are the game's blocks for a seed, not an approximation. The pillars' places come from
  `EndSpikeFeature.SpikeCacheLoader` (a 48-bit LCG on the seed masked to 16 bits) instead of the client's own shuffle, so their positions for a seed are the game's.

**Still not the game's:**

* **`large_dripstone`**: not written (its columns, bluntness and wind are their own feature class).
* **`sculk_vein`** as a *placed* feature (`sculk_vein` on its own) is still one block from `multiface_growth` without its spread; the spread inside a `sculk_patch` is the game's now.
  The same spread is missing from glow lichen and the other `multiface_growth` blocks.
* **The End's exit portal** (`end_podium`, `dragon_egg`): not placed by `Features`.
* **The other features** of the data this port does not read: `fallen_tree`, `fossil`, `vines`, `spike`, `underwater_magma`, `blue_ice`, `end_podium`, `bonus_chest`, `void_start_platform`.
  A placed feature whose configured feature has one of those types is not placed (the probe prints it under "not drawn yet").

## Buckets, lava and /tp

- Buckets (`game_session_buckets.cpp`, `BucketItem.use`): an empty bucket scoops up a source of water or lava (or the water of a waterlogged block) it is aimed at, within five blocks; a full
  one puts a source down where it is aimed (inside a plant or a replaceable block, else beside the face that was hit; into a waterloggable block it waterlogs it); in the Nether water boils away
  and only the empty bucket is left; an empty bucket on a cow gives milk. In creative nothing is used up.
- Lava now flows (the same `FluidSimulator` as water, with lava's numbers: every 30 ticks, two blocks of spread, two levels lost a block; in the Nether every 10, four blocks and one level),
  makes no sources of its own, and meets water as the game has it: lava beside or under water becomes obsidian if it is a source and cobblestone if it flows, lava running down onto water makes
  stone, with the fizz. Water in the Nether turns to steam. Cauldrons, powder snow and fish buckets are in their own section below; still not done: lava burning mobs that fall in (a dropped item
  burns, see below), and the four-points-a-tick lava damage on a mob. (Dispensers and droppers that go off on redstone are below.)
- `/tp` to coordinates puts the loading screen up when the destination's chunks are not made yet (it used to let the player fall through the unloaded air while they came); near by it is
  instant as before. `tp <location>` has no rotation, as in the game: `tp @s x y z yaw pitch`.
- The Nether's fog follows the biome with a delay: the colour is the average of the biomes within 16 blocks of the camera and moves towards it over a couple of seconds, so crossing from one
  biome to the next does not jump.

## Snow, cauldrons, powder snow, fish and what a death leaves

The world details the game has and this port did not: the snow the sky piles up, the four cauldrons, powder snow as something a body can be inside, the
buckets that carry a fish, the experience a death drops, and a dropped item that burns. `world/weather.hpp` (the snow rules), `world/cauldron.hpp` and
`world/powder_snow.hpp` hold the rules on their own — each is tested without a world in `tests/test_logic_world_details.cpp` — and `world/block_physics.cpp`,
`world/random_ticks.cpp` (the precipitation pass and the light melt), `game/game_session_buckets.cpp` (the buckets, the cauldrons and the fish) and
`game/game_session_player.cpp` (`die`, `tickFreezing`, `tickBurning`) are where they reach the world.

* **Snow.** A snow layer (`snow`, the `layers` property of 1 to 8: an eighth of a block each) grows a layer while snow falls on a column whose sky is
  open, up to the game rule **`max_snow_accumulation_height`** (default **1**: a single layer, which is what a snowfall makes; a rule of 0 lets no snow
  fall at all, and the tallest it can ask for is 8, a whole block of snow). Where the biome's precipitation is rain instead, a layer melts. Bare ground
  takes the first layer of a snowfall where something solid stands under an open sky. The pass is `Level.handlePrecipitation` through
  `SnowLayerBlock.handlePrecipitation`: `BlockPhysics::precipitationTicks` looks at one random column of each of the 25 chunks within two of the player
  every tick, as the game looks at a random column of every chunk. Separately, `SnowLayerBlock.randomTick` melts a layer where the **block light is 12 or
  more** (`world/random_ticks.cpp`), a layer at a time. Not done: the `frozen`-looking texture a snowy grass block has (the generator's own snow is
  drawn as it was), snow being blown about, and the ice and snow a `frost_walker` enchantment or a snow golem leaves.
* **Cauldrons** (`cauldron`, `water_cauldron`, `lava_cauldron`, `powder_snow_cauldron`; the water and the powder snow cauldron have a `level` of
  1 to 3, the other two none; `AbstractCauldronBlock` / `LayeredCauldronBlock` and the `CauldronInteraction` table, `world/cauldron.hpp`). A bucket of water, of lava or of powder
  snow **fills** an empty cauldron (to level 3 for the two that have levels) and is left empty in the hand; an empty bucket takes **one level** of water
  (the cauldron empties when the last goes), or **all** of the lava or the powder snow, into the matching bucket; a **glass bottle takes one level** of
  water into a bottle of water. The rain fills a water cauldron a level at a time and a snowfall fills a powder snow one (and turns an empty cauldron
  the snow lands on into a powder snow cauldron), through the same precipitation pass, which is what the data's own `precipitationType` says (`RAIN` for
  the water cauldron, `SNOW` for the powder one). A **lava cauldron sets whatever stands in it alight** for fifteen seconds (`LavaCauldronBlock
  .entityInside` calls `Entity.lavaHurt`), without the four points a tick of actual lava. In creative nothing is used up. **Not done**: a potion or a
  water bottle poured into a cauldron (they were taken out of the game's cauldrons long ago and are not in the interaction table here either), dyeing
  water, washing the dye off a leather tunic, a cauldron being emptied by a dispenser, and a mob being hurt by a lava cauldron.
* **Powder snow** (`powder_snow`, `world/powder_snow.hpp`) is not a solid cube — its collision shape is the game's own empty one, so a body that walks
  into it **sinks** — and inside it a player **freezes**: `Entity.freezeTime` climbs a tick at a time, and at **140 ticks (seven seconds)** the body is
  frozen and takes **1 point of damage every 40 ticks (two seconds)** from then on, while the game rule **`freeze_damage`** is on (a hit's armor
  counts). Out of the snow the cold runs off two a tick. The **leather boots** of `#minecraft:freeze_immune_wearables` keep the cold off *and* hold the
  player **on top of** the block instead of letting them sink (`PowderSnowBlock.getCollisionShape` for an entity that can walk on it). Powder snow also
  **puts a burning player out**. An empty bucket **picks the block up** into a `powder_snow_bucket`. **Not done**: the frosty screen overlay the game
  draws over a freezing player, powder snow melting near a light or leaving a bucket of it behind as a block of the same, mobs freezing (Falcon's mobs
  have no `freezeTime`), and a mob in the freeze-immune boots walking on top.
* **Fish buckets** (`cod_bucket`, `salmon_bucket`, `pufferfish_bucket`, `tropical_fish_bucket`; `MobBucketItem` and `Bucketable`). Using one puts the
  fish back in the **water it is aimed at** (a source of water, within five blocks), at the middle of that block, facing the player, and leaves the empty
  bucket in the hand; a fish taken that way never despawns. An **empty bucket of water on a fish** takes it — the mob leaves the world with no loot and
  no experience — and the bucket of that fish is left in the hand. The four fish are in the mob table (`world/mob.cpp`: 3 health, 1 point of experience,
  their own item as a drop, no attack) and drawn from the game's own `cod`, `salmon`, `pufferfish_small` and `tropical_fish_small` models. **Not done**:
  `axolotl_bucket` and `tadpole_bucket` (there is no axolotl or tadpole species), a fish swimming or flopping out of the water (they get the ordinary
  mob physics), the tropical fish's pattern layer, and the size variants of a salmon or a pufferfish.
* **A death drops experience** (`Player.dropExperience`): seven points for every level the player had, **a hundred at most**, put on the ground where
  they died as the orbs of `ExperienceOrb.award` (`deathXpPoints` in `world/xp_orb.hpp`), and the bar goes back to nothing with them. The game rule
  `keep_inventory` keeps the levels, as it keeps what the player carried. A server's death is the server's.
* **A dropped item burns** (`ItemEntity`): one that lies in **lava** is gone at once, and one in a **flame** burns away after a second of it
  (`ItemEntity::kFireTicks`, 20 ticks), so an item thrown through a fire on its way past survives and one left in it does not. The fire immune
  items of the game (netherite) are **not** exempt here, and the item is not drawn alight while it burns.
* Checked: the rules themselves in `falcon_logic_tests` (`test_logic_world_details.cpp`) — the snow's growth and melt and the light threshold, the snow
  appearing on the ground and melting off it **through `BlockPhysics` in a level of one chunk**, the light melt through the world's own random ticks, every
  cauldron interaction and the rain and the snow that fill one, the freeze timer (140 ticks, a point every 40, the thaw, the leather boots) and the death
  experience with the orbs it splits into. **Not checked**: nothing of this has been built, run or captured yet — it was written in a session where
  another change owned the build directory — so no bucket, bottle, cauldron or snowfall has been seen in a frame, the sounds (`item.bucket.fill_fish`,
  `item.bucket.empty_powder_snow`, `item.bottle.fill`, the snow's own) are wired but not heard, and the game's exact melting behaviour (whether a snow
  layer loses one eighth or the whole block, and the light number) is from its documented behaviour, not from its bytecode: the 26.3 classes are not on
  this PC. One property of the exported data was read to be sure of the sinking: powder snow's `cached_shapes` entry in `cached-collision.nbt` is **-1**,
  the "shape depends on the world" mark the collision loader turns into no collision, so a body really does fall into it.
* Test aid: **`FALCON_SNOW_LOG=1`** prints every change the sky makes, with the numbers — `snow at X Y Z: 1 layer(s) (the first of the snowfall)`,
  `snow at X Y Z: 2 layer(s) (fallen)`, `snow at X Y Z: 1 layer(s) (melted)`, `cauldron at X Y Z: 2 level(s) of water (the sky fell on it)`. It is the only
  way a scripted, muted run can see any of this without reading a picture.

## Growth and rot (random ticks)
`world/random_ticks.cpp`: grass spreads to dirt and dies under a roof, leaves rot away when no log is within six blocks, wheat, carrots, potatoes, beetroots and nether wart ripen (the game's
speed rule for farmland and neighbours), sugar cane and cactus grow, farmland drinks and dries, saplings become a plain tree. Not done: stems and fruit, vines, bamboo, kelp, mushrooms, moss.

## Paintings and item frames

`game_session_hanging.cpp`: a picture or a frame put on a wall of a world of this computer (the server's were the only ones drawn before), saved with the dimension.

* Placing: the `painting`, `item_frame` and `glow_item_frame` items used on a wall face. The block behind must be solid (not air, not a plant) and the face a side one (no floor or ceiling frames yet). A painting takes the game's own variants
  (`data/minecraft/painting_variant/*.json`: the picture's `asset_id` and its `width`/`height`), **shuffled, and the first that fits** (`selectMotive`): the block clicked is the picture's **bottom left corner** as seen from the front and it grows up
  and to the player's right. The entity is drawn where the game puts it: in the middle of the covered blocks, a 32nd of a block out of the wall. Each covered block must be free (air or something a block put down would replace) and no other
  picture or frame may already cover it. In survival the item is used up; a click that finds no room uses nothing.
* A frame holds one item: a right click with something in the hand puts one in (the creative player keeps the stack), a right click with an empty hand turns it an eighth of a turn. A left click takes the item out (an item dropped in front
  of the frame) and an empty frame breaks; a painting breaks and drops itself. In creative one hit takes both. A picture or a frame whose wall is broken, or that a block is put into, falls down and drops (`HangingEntity.tick`).
* Drawing: the game's own `MobRenderer` (the pictures from `textures/painting`, the frame models and the item's picture as the held-item icon). A glow item frame draws its item at full brightness (sky and block light 15), as
  `ItemFrameRenderer` does, and the frame itself in the light of the block it hangs in. An item hung in a frame that is a block shows the block's item picture, as the game's item models do.
* Saved with the world like boats, per dimension (`WorldSave::hangings`, save version 3); a version 2 save simply has none. The sound is quiet in tests: `--mute` plays nothing, so `entity.painting.place`, `entity.item_frame.add_item`
  and the rest are **not heard, only wired**.
* Checked: the placement geometry in `falcon_logic_tests`, the save round trip in `falcon_tests`, and hidden captures of a painting and a frame put on a stone wall (placed, saved, reopened pixel-identical, item popped, frame and
  painting broken). Not checked: the real game side by side (the pictures' placement and the corner the painting grows from are from the game's rules, not compared with a decompiled `Painting`), frames on floors and ceilings, a picture
  in the Nether or the End, and how they light up in a dark room.

## Minecarts and rails

`src/game/game_session_minecarts.cpp` and `world/minecart.hpp` (the cart on its own, tested): the game's `MinecartItem.use` and `AbstractMinecart`.

* Placing: the `minecart` item (and the five cargo carts, which are carts and nothing more for now: a chest, hopper, furnace, TNT or command block cart carries and does nothing yet, and all of them are drawn as the
  plain cart) used on a rail block. The cart goes at the middle of that block, a sixteenth of a block up (the top of the rail), the way `MinecartItem.use` puts it; a click on anything that is not a rail does nothing, as
  in the game. In survival one cart of the stack is used up.
* Riding: a right click on a cart sits in it (a cart is ridden like a boat, minus the steering), Sneak puts the player down beside it, and a left click breaks it (a blow counts ten times its damage; past 40 the cart breaks and drops
  itself, and a creative player's blow breaks it at once with no drop).
* Rails: the four rail blocks (`rail`, `powered_rail`, `detector_rail`, `activator_rail`) with the game's `shape` property. A rail put down beside another joins it (`RailBlock.updateDir`), so a line laid along x or z runs that way. **The
  curved and the ascending shapes are not placed yet**: a rail is put down straight, and the game's `RailState` walk (a corner, a rail that climbs onto the rail above it) is the next step. A rail put down by the world generator (a mineshaft)
  keeps whatever shape it was made with.
* A cart follows its rail (`AbstractMinecart`): it is held on the middle of the rail's line, keeps only the motion along it, is slowed by its own friction (0.96 of its speed a tick, 0.997 with a player in it), gathers speed down a slope and
  loses it up one (gravity along the 45 degree rail), and its speed is held to `max_minecart_speed`'s 8 blocks a second (0.4 a tick). A `powered_rail` that redstone lights pushes it along (+0.06 a tick, or 0.02 from a standstill, the way it
  points); one that has no power holds a cart still on a slope and does nothing on the flat. A rider steers nothing, and the cart turns nobody: the player's own look stays free.
* `detector_rail`: a cart standing on one presses it (`DetectorRailBlock.checkPressed` sets the rail's own `powered` property, which `Redstone` reads as 15 to every neighbour), and lets go when it leaves or breaks. A `powered_rail` the cart rides is
  drawn lit or dark as its redstone power says (the cart keeps that property up to date as it passes; nothing updates a powered rail that has no cart on it yet). `activator_rail` is placed, ridden and powered like a powered rail but sets
  nothing off (no TNT cart, no hopper, no command block cart).
* Drawing: `MobRenderer`'s minecart model (`AbstractMinecartRenderer`): the cart up by 0.375, turned along its rail and tilted with a slope (45 degrees, the rail's own climb; the game's exact pitch for a cart on a slope is not readable from the
  data files here). Saved with the world like boats, per dimension (`WorldSave::minecarts`, save version 4).
* Test aids: `FALCON_TEST_RAILS=<n>` lays a line of powered rails (each with a block of redstone beside it) in front of the player and `FALCON_TEST_MINECART=minecart[,ride]` puts a cart on the first rail there (and sits in it);
  `FALCON_MINECART_LOG=1` prints every cart's place, speed and rail each tick. Checked: the rail shapes, the placement join, the friction, the powered and slope pushes and the save round trip in `falcon_world_tests`/`falcon_tests`. Not
  checked: how a cart looks and sounds in motion against the real game, corners, a cart that is pushed by another, and the cargo carts' own behaviour.

## The fishing rod

`game/game_session_fishing.cpp` and `world/fishing.hpp` (the bobber on its own, tested): the game's `FishingRodItem.use` and `FishingHook`.

* A right click with a `fishing_rod` throws a bobber out from the eye at 0.6 blocks a tick (a little off true each way); it flies, falls 0.03 a tick, and the first water it
  reaches (any block that holds water) stops it and it floats there, riding the surface with the game's own damped bob. A block that answers to the click (a chest, a lever)
  still takes it first, as the game's `useItemOn` does. A second right click reels it in.
* The bite is `FishingHook`'s own clock: 100 to 600 ticks for a fish to be lured, 20 to 80 for it to come in, then a dip and the splash sound, and a window of 20 to 40
  ticks in which the next right click catches. The game's two weather steps of that clock are ported too (`weather::fishingStep`): a quarter of the ticks move the wait two
  instead of one when the rain reaches the bobber, and half of them move it not at all under a roof.
* What it gives is the game's own table: `data/minecraft/loot_table/gameplay/fishing.json`, which rolls `fishing/fish`, `fishing/junk` and `fishing/treasure` by weight. The
  treasure entries only exist over **open water**, which is the game's rule: every block of the 5x5 area at four levels around the bobber (one below it to two above) must be a
  source of water with no shape of its own (`FishingHook.calculateOpenWater`). Fish are 85 of the 100 weight points, junk 10, treasure the remaining 5 (a luck effect weighs
  the table as the game's `LootQuality` does). Each catch is thrown from the bobber at the player and picked up, pays 1 to 6 experience points, and wears the rod a point
  (two for a bobber lifted off the ground); a rod that wears out breaks.
* Drawn with the entities: the bobber a quarter of a block across, white above its middle and red below it, and the line from the rod's tip a thin white strand that sags
  between them. It ends when the rod leaves the hand, the player dies, the bobber is left more than 32 blocks behind or another dimension is entered, and a bobber left on the
  ground for a minute is gone (`FishingHook.shouldStopFishing` / `life`).
* Not done: other entities hooked and pulled (a mob or an item on the line), and `entity.fishing_bobber.break`, which does not exist in 26.3's `sounds.json`.
* Checked: the clock, the float and the open-water rule in `falcon_logic_tests`, the loot categories (1000 bites with and without open water) in `falcon_world_tests` on the
  game's own tables, and a hidden capture of the bobber floating on a pool with the line to it, plus a logged cast, splash and a caught salmon that then showed in the hotbar.
  Not heard (the runs are muted): the throw, splash and retrieve sounds, which the log shows were played.

## The weather

`world/weather.hpp` (the cycle, the chase levels, where rain reaches, the bolt's target: tested on its own) and `game/game_session_weather.cpp` (the world's side of it).

* The cycle is `ServerLevel.advanceWeatherCycle`'s: `rainTime` and `thunderTime` count down, and the state turns over when one runs out with a fresh spell drawn for it
  (ten to twenty minutes of rain, three to ten of thunder, ten minutes to two and a half hours of clear sky between them). `/weather clear|rain|thunder [duration]`
  (`WeatherCommand.setWeather`) sets the counts directly, and `/weather clear` also holds the cycle still for its duration (`clearWeatherTime`). The game rule
  `advance_weather` (the 26.3 name of `doWeatherCycle`) stops the cycle entirely.
* What a frame draws is chased rather than switched: `rainLevel` and `thunderLevel` move a hundredth a tick towards 0 or 1 (`ClientLevel`), which drives the number and
  the opacity of the drops, the 5/16 darkening of the sky light of each of rain and thunder (`ClientLevel.getSkyDarken`) and the grey of the sky and the fog.
* Where it rains is `Level.isRainingAt`: the biome at the block must have `has_precipitation`, its temperature decides between rain and snow (the line is 0.15: a desert
  never rains, a snowy taiga only snows), the sky must be open over the block (Falcon's stand-in for `canSeeSky` is full sky light there), and it is the Overworld. The
  rain then waters farmland (`FarmBlock.randomTick`) and puts fire out (`FireBlock`), shortens the wait for a fish, and has the `weather.rain` / `weather.rain.above`
  sound (the game loops it; this plays it again every two seconds at the rain's own level).
* A storm brings bolts down: `ServerLevel.tickThunder`'s roll of one tick in a hundred thousand picks a random column within 48 blocks of the player, and the bolt
  (`LightningBolt`) lights the sky, plays `entity.lightning_bolt.impact` and `.thunder`, sets fire to the ground it hits, does five points of damage and eight seconds
  of burning to what is within three blocks, and turns a pig into a zombified piglin, a villager into a witch and a mooshroom into a cow.
* The weather is saved with the world (`falcon_save.dat`'s `weather` compound: the two states and the three counts). A world from before there was weather loads clear.
* Test aids: `--weather clear|rain|thunder[:ticks]` puts the world in that weather once it is ready, `FALCON_WEATHER_LOG=1` prints the state once a second, and
  `FALCON_TEST_LIGHTNING=<seconds>` strikes a bolt near the player that often (`FALCON_SOUND_LOG=1` shows its sounds).
* Not done: a server's weather (a multiplayer world takes no rain from the server), thunder making the sky flicker frame by frame as the game's bolt does beyond the
  eight ticks drawn, lightning rods, the humidity (`downfall`) of a biome shortening a fire's life, and the charged creeper a bolt leaves behind. The snowline is the base
  temperature: the `frozen` temperature modifier of a few biomes is not applied (it only lowers it further, so it never changes rain into snow).

## Advancements, Statistics and World Options (the Game Menu)

All three are in the Game Menu (Escape) and work.

* **Advancements** (`game/progress_screens.cpp`, `game/advancements.cpp`): the tree is read from the game's own `data/minecraft/advancement/{story,nether,end,adventure,husbandry}`. The layout is a simple
  tidy tree, not the game's own (`TreeNodePosition`), so the positions differ. Only the criteria Falcon can check are met: an inventory change (items and item tags), changing dimension, and the tick
  trigger; kills, trades, structures, potions and the rest stay locked. Progress is saved in the world (`falcon_save.dat`), checked every second, and the chat says "<player> has made the advancement [Title]".
* **Statistics**: counters for time, distances (walking, sprinting, crouching, swimming, falling, flying), jumps, deaths, blocks mined, items picked up, mobs killed, damage dealt and taken; tabs General,
  Items and Mobs; saved in the world. Not counted: crafted, used, broken and dropped items, mobs killed by arrows or TNT, climbing.
* **World Options**: difficulty, game mode (needs cheats), the cheats switch, and Edit Game Rules (every rule Falcon knows, as switches and sliders, applied at once like `/gamerule`).
* **The spyglass**: the zoom (field of view x 0.1) makes the chunks it looks at (see RENDERING.md, "Zoom").

## Status effects

`game/game_session_effects.cpp` (the tick and the attributes), `game/effect_rules.hpp` (the numbers, tested on their own) and the places they reach. A potion or a golden apple gives them through the
item's `on_consume_effects`, `--effect <id>[,<seconds>[,<level>]]` gives one at start-up, and the HUD draws the icons (`Hud.extractEffects`).

* Movement: speed (+20% a level), slowness (-15%), jump boost (+0.1 a level) on the player's attributes; **dolphin's grace** sets `WATER_MOVEMENT_EFFICIENCY` to 1 (`MobEffects.DOLPHINS_GRACE`); **slow falling**
  makes the fall 0.01 a tick and takes fall damage away, **levitation** pulls the vertical speed toward 0.05 * (level + 1) a tick (`LivingEntity.getEffectiveGravity`, `LivingEntity.travel`, in
  `world/player_movement.cpp`), and neither takes fall damage (`Player.causeFallDamage`).
* Fighting and digging: **strength** adds 3 to the attack damage a level (`MobEffects.DAMAGE_BOOST`, `Player.attack`), **haste** 1 + 0.2 a level to the dig speed and **mining fatigue** the game's table
  (0.3, 0.09, 0.0027, 8.1E-4) (`Player.getDigSpeed`, passed into `MiningRules`).
* Hearts: **health boost** is `MAX_HEALTH` + 4 a level, so the hearts row grows to twelve or fourteen and what is above the new maximum is taken off when it ends. Absorption keeps its yellow hearts.
* Light: **night vision** lifts the Brightness option to its maximum and every level of the light map toward full, so caves and the night are lit (`NightVisionMobEffect`); **blindness** takes the light
  and the Brightness away and pulls the fog in to 5 blocks, **darkness** to 8 and half the light. It is a simplification that looks right: the game's own screen passes and the pulsing of the Warden's
  darkness are not modelled, and the CPU light of entities only takes the Brightness part.
* **Invisibility** draws no body in the third person view (F5); the item in the hand still shows, as in the game. Other players' and mobs' invisibility is not done.
* **Luck** is 1 a level and is the luck the block loot tables roll with (`LootPoolEntryContainer.getWeight`: luck * an entry's `quality` on its weight).
* Checked: the arithmetic (damage, dig speed, hearts, gravity, levitation, luck) in `falcon_logic_tests`, and hidden captures of night vision and of blindness against the same frame without them.
  Not checked: against the real game side by side, and hunger/nausea/glowing and the other effects still only show an icon.

## Brewing stands and potions

`world/potions.hpp` + `world/potions.cpp` (the potion types and the brewing recipes on their own, tested), `world/block_containers.cpp` (the stand's own clock), `world/recipes.cpp` (the recipes read from the
game's data), and `game/game_session_potions.cpp` (`BrewingStandBlockEntity`'s window, `PotionItem`, `SplashPotionItem`, `BottleItem`).

* **The window** (`BrewingStandMenu`): three bottle slots in an arc, the ingredient above the middle one, the blaze powder on the left, drawn from `gui/container/brewing_stand.png` with the game's fuel bar
  (18 x 4, filled from the left) and its column of bubbles. A shift-click from the inventory sends powder, an ingredient or a bottle to the slot that takes it (`BrewingStandMenu.quickMoveStack`). The stand has
  no open or close sound of its own in the game, so there is none here either.
* **The brew** is `BrewingStandBlockEntity`'s: a piece of blaze powder in the fuel slot is 20 brews (the count is only taken when it reaches 0), a brew is 400 ticks (20 seconds), the three bottles are made at
  once and the ingredient is used up one at a time; taking the bottles or the ingredient away stops the brew where it is. The block's `has_bottle_0..2` follow what is in the three slots. The finished brew plays
  `block.brewing_stand.brew`; the finished stand is saved with the world (its slots, its brew time and its fuel).
* **The recipes are the game's own**: the 279 files in `data/minecraft/recipe/brewing` (`input` potion + `reagent` item → `output` potion), read at start-up into the recipe cache beside the crafting ones — none
  of the table is in the code. A bottle keeps whether it is a plain, a splash (`gunpowder`) or a lingering (`dragon_breath`) potion, as the files say.
* **A bottle's potion** is the stack's own (`ItemStack::potion`: the potion's name, its effects and the colour of its liquid), not the item's data, so a brewed potion of strength in a chest is still a potion of
  strength after a save and a reload (`falcon_save.dat` keeps the name; the effects and the colour are worked out from it again). Drinking applies its effects at full length and names it in the tooltip ("Potion of
  Strength"), and the liquid is coloured in the inventory and in the hand. **Where the effects come from**: the game's export has no potion *definition* data (no `data/minecraft/potion` folder, and
  `registries.json` carries the 46 names and their numbers only), so the effects, their lengths and each effect's colour are written out in `world/potions.cpp` from `Potions.bootstrap` / `MobEffects`, with a
  comment saying so. A potion in the creative inventory or from a server keeps its potion only in its components text; that is read for the name, the tint and the effects.
* **Getting a bottle to start from**: `BottleItem` — a glass bottle dipped in a water source (5 blocks along the look, and only a source, not a flowing block) becomes a bottle of water, with the
  `item.bottle.fill` sound. In creative the glass bottle stays and the bottle of water is put in the inventory.
* **Splash potions** are thrown (`SplashPotionItem.use`): from the eye, twenty degrees up, half a block a tick, and they break on the first block or mob they run into (`ThrownPotion`), playing
  `entity.splash_potion.break`. `ThrownPotion.splash` gives each body within four blocks its effects times how close it stood (1 at the middle, nothing at four blocks, and no effect shorter than 20 ticks after
  that share), including the instant ones at that share. A potion in the air is not saved with the world (neither is the fishing bobber).
* **Approximate or missing**:
  * Falcon's mobs have no status effects at all (`world/mob.hpp`), so a splash potion only reaches the player, not the mobs it lands among.
  * Lingering potions can be brewed and thrown but leave no cloud: they break like a splash potion (no `AreaEffectCloud`, so no lasting area and no re-application).
  * A thrown potion does not turn as it flies and is drawn as the flat item, not as the game's own sprite; water is not what it breaks on (it falls through and breaks on the floor).
  * A splash potion thrown in creative is not used up (the game takes it); a glass bottle in creative is kept and the bottle of water is added, as the game does.
  * Brewing recipes that name a potion *tag* or a list of potions (a data pack's) are read as the first name only. The game's own 279 files each name one potion.
  * Tipped arrows (a potion and eight arrows) are not made: the crafting recipe exists in the data, but an arrow's potion has no effect here.
  * Potion effects that Falcon keeps but does not act on (weakness, nausea, glowing ...) still do nothing, as the section above says.
* Checked: the potion table, the colours, the recipe matching, the stand's arithmetic (400 ticks, 20 brews a powder, three bottles at once, a brew that loses its bottles), the splash's falloff, and the stand's save
  round trip in `falcon_logic_tests`; the 279 real brewing recipes read from the game's files in `falcon_item_tests`. Hidden captures: a stand placed in a world and opened with a right click (the window and its
  five slots), three bottles of awkward potion and blaze powder clicked in, the fuel bar and the column of bubbles drawn (brighter than an empty stand), and the brew finished — `brewed at 0 100 0` in the log and
  the liquid in the bottles turned from the awkward blue to strength's red. A potion of night vision drunk in survival brightened the same night frame three times over against a run without it (59.1 against
  19.5), and a splash potion of night vision thrown at the floor 1.0 blocks away did the same (66.9 against 23.1), which is the throw, the break, the distance share and the effects. Not checked: the window
  against the real game side by side (its slot positions are `BrewingStandMenu`'s, the bar geometry and the two overlapping bubble sprites are a best reading of `BrewingStandScreen`), the effect icon itself on
  the HUD (the frames were compared by brightness, not looked at), and the sounds, which the runs were muted for.

## The enchanting table

`world/enchantments.hpp` + `world/enchantments.cpp` (the data files, the tags and EnchantmentHelper's rolls on their own, tested), `game/game_session_enchanting.cpp` (the window, the shelves, the
player's seed and the click), `world/item_stack.hpp` (what an item carries) and the places the effects act.

* **The table is the game's data, not a list in the code.** The 43 files of `data/minecraft/enchantment` are read the first time a table is opened (or an enchanted weapon is swung): `max_level`,
  `weight`, `min_cost`/`max_cost` (a base and so much a level, which is the power each level of an offer wants), `supported_items`/`primary_items` (resolved through the item tags), `exclusive_set`,
  and an `effects` object. The tags of `data/minecraft/tags/enchantment` decide the rest: `in_enchanting_table` (= `#non_treasure`, so mending, frost walker, soul speed, swift sneak and the curses
  never come out of a table), `exclusive_set/*` (sharpness/smite/bane, silk touch/fortune, the four protections), `tooltip_order` and `curse`. A data pack that changes any of them changes the
  table. The enchantment's number in the menu's data is its index in this game's own alphabetical registry.
* **The window** (`EnchantmentMenu`): the item slot (one at a time) and the lapis slot, drawn from `gui/container/enchanting_table.png` with the game's three offer buttons, their level sprites
  and the cost written on each. A shift-click from the inventory sends lapis to its slot and anything else to the item slot (`EnchantmentMenu.quickMoveStack`). The two slots belong to the
  window, not to the block (an enchanting table has no block entity in the game), so closing it puts what is in them back in the player's inventory (the game's `ItemCombinerMenu.removed`
  does the same for the anvil and the grindstone; Falcon cannot check `EnchantmentMenu` against 26.3's bytecode here, the classes are not on this PC). Opening plays `block.enchantment_table.use`.
* **The power** is `EnchantingTableBlock`'s count: a bookshelf in the ring two blocks out (`x` and `z` of -2..2 on the outside of the square) at the table's own level or one above, with a cell
  above the shelf that lets the power through (`#minecraft:enchantment_power_transmitter`), up to 15. Both tags are read from the game's block tags.
* **The three offers** are `EnchantmentHelper.getEnchantmentCost` and `EnchantmentMenu.slotsChanged`: the player's enchantment seed (a per-world random, saved in `falcon_save.dat` as
  `player.enchantmentSeed` and moved on by every offer that is used), the item's enchantability (the `enchantable` component, `10` for a diamond sword) and the shelves give each button its
  power (a third, two thirds and all of the roll, the third being at least twice the shelves), and each offer also shows one enchantment of its roll, picked at random, as its clue. The offers are
  the same every time a window is opened on the same item and seed; the same seed also rolls the same set. A button costs 1, 2 or 3 levels and as much lapis, needs the levels its cost says and
  needs the item, and creative pays nothing (`EnchantmentMenu.clickMenuButton`).
* **The roll** is `EnchantmentHelper`: the power gains up to twice a quarter of the item's enchantability and a wobble of 15 %, every level of every eligible enchantment it can buy is a
  candidate (`getAvailableEnchantmentResults`), one is picked by weight, and more are added while a roll of 50 stays under the power, each compatible with what is already picked (same
  `exclusive_set` is not), the power halved each time (`selectEnchantment`). A book becomes an enchanted book with that set.
* **On the item**: `ItemStack::enchantments` (a list of id and level, like the potion of a bottle, and not part of what makes two stacks alike), drawn after the name in the tooltip in the
  game's `tooltip_order`, the curses in red, with the numeral of every level but the first of a one-level enchantment (`Enchantment.getFullname`), and saved with the world as the game's own
  `enchantments` compound of id → level.
* **What the enchantments do** (read from each enchantment's `effects`, so the numbers are the data's). The data's shape is
  `{effect: {type: ..., value: ...}, requirements: ...}` throughout; the code reads the effect components by name (a `minecraft:attribute`,
  a `minecraft:post_attack` side, the `add` effects) rather than by enchantment, so a data pack that changes the numbers changes what they do.
  * **efficiency**: the dig speed. `minecraft:attributes` `mining_efficiency` with `levels_squared` is level² + 1, added to a tool that is faster than bare hands before haste multiplies it
    (`Player.getDigSpeed`, `MiningRules::destroySpeed`).
  * **sharpness**, **smite**, **bane of arthropods** and **impaling**: `minecraft:damage`, added to a blow after the cooldown and a critical hit have scaled it. Smite, bane
    and impaling only bite the entity type tags their requirements name (`#sensitive_to_smite`, `#sensitive_to_bane_of_arthropods`, `#sensitive_to_impaling` — the aquatic: guardians,
    squid, fish), read from `data/minecraft/tags/entity_type`. Impaling bites on any trident blow of the melee kind (there is no thrown trident).
  * **protection**, **fire protection**, **blast protection**, **projectile protection** and **feather falling**: `minecraft:damage_protection` in `GameSession::hurt` after the armor took its
    share, a point taking 4 % off and at most 20 points counted (`CombatRules.getDamageAfterMagicAbsorb`). Which kind of damage a blow is comes from where it comes from: fire and lava, an
    explosion of `block_physics`, a fall, a mob's arrow or small fireball (found in the air where the blow came from: projectile, or fire for the blaze's shot), and the plain kind for a
    mob's melee blow. Nothing answers the void (`DamageKind::OutOfWorld`: the game's `#bypasses_invulnerability`), which is 4 points a tick through any enchantment.
  * **unbreaking**: `minecraft:item_damage` `remove_binomial` skips a point of wear with the chance the data gives (armor and everything else have their own fraction), rolled where a tool wears.
  * **fortune**: `world/loot.cpp` reads the tool's own level where the tables ask for it: `table_bonus` picks the chance of its level (`chances[min(level, last)]`, leaves' saplings and
    gravel's flint), and `apply_bonus` runs the data's three formulas — `uniform_bonus_count` (a melon, glowstone), `binomial_with_bonus_count` (crops) and `ore_drops` (an ore's count
    multiplies by up to 1 + level).
  * **silk touch**: the block tables' own `minecraft:tool/can_silk_touch` predicate (a `match_tool` over the item's `minecraft:enchantments` component) is now answered, so a block broken
    with it gives itself instead of its loot table wherever the table says so (`alternatives` with that predicate first: stone, grass block, glass, leaves ...).
  * **mending**: `minecraft:repair_with_xp` takes the experience first, two points of durability a point, the most worn item first (`Player.giveExperiencePoints`).
  * **looting**: a mob the player's own blow killed gives up to a level more of each thing its own drop table yields (the game's `uniform_bonus_count`, applied where `Mobs::die` hands each
    drop to the session). The mob's rare-drop *chances* are rolled inside `world/mob.cpp` before that hook sees them, so a level cannot raise them here.
  * **luck of the sea** and **lure**: a level of `minecraft:fishing_luck_bonus` is added to the loot's luck (the fishing table's junk/fish/treasure entries have quality -2, -1 and 2, so it
    moves the draw toward treasure), and a level of `minecraft:fishing_time_reduction` takes that many seconds (×20 ticks) off the wait the bobber rolls, down to none.
  * **knockback**, **fire aspect** and **sweeping edge**: the `minecraft:knockback` add pushes the victim half a block further a level, the `post_attack` ignite sets it alight for 4 seconds a
    level, and sweeping edge's `sweeping_damage_ratio` (a `fraction`: 0.5, 2/3, 0.75) adds a sweep to a charged sword blow — every mob in the victim's box grown by a block each way takes
    1 + ratio × the weapon's damage and a push.
  * **thorns**: a melee blow taken while wearing it answers the attacker for the data's chance (0.15 + 0.15 a level), 1 to 5 damage, at two points of the piece's own wear.
  * **respiration**: the `oxygen_bonus` attribute (1 a level) keeps a tick of air with the chance f / (f + 1) — a half, two thirds, three quarters (`LivingEntity.decreaseAirSupply`).
  * **aqua affinity**: the `submerged_mining_speed` attribute, 0.2 cut to `0.2 × (1 + 4)` = 1: no slower under water at all.
  * **depth strider**: `water_movement_efficiency` +1/3 a level (on top of dolphin's grace), which is what the swim speed's `efficiency` reads.
  * **swift sneak**: `sneaking_speed` +0.15 a level on the crouch's 0.3 (0.75 at level III: two and a half times as fast).
  * **soul speed**: on soul sand and soul soil, `movement_speed` +0.0405 (+0.0105 a level) and `movement_efficiency` 1 — the block's own speed factor no longer slows the walk — at a
    0.04 × level chance a tick of a point of the boots' wear (and no particles or sound).
  * **frost walker**: the `replace_disk` of the data (a disc of 3 blocks, one more a level, where the water has air above it) turns the surface water under the moving player into
    `frosted_ice`. The ice does not melt: `frosted_ice`'s own ageing (which turns it back to water) is not modelled here.
  * **density**: `smash_damage_per_fallen_block` adds 0.5 a level to the mace's 4 points a block fallen (the three-block cap is unchanged).
  * **the curses**: Curse of Binding (`prevent_armor_change`) keeps a worn piece on — the right-click that would swap it does nothing (creative still takes it off) — and Curse of
    Vanishing (`prevent_equipment_drop`) destroys the item at death instead of dropping it.
* **Inert** (kept on the item and shown, and nothing else), because the thing they act on is not modelled: **power**, **punch**, **flame**, **infinity**, **multishot**, **quick charge**
  and **piercing** (Falcon has no player's bow or crossbow in flight: `Mobs::shoot` says it is not used yet), **loyalty**, **riptide** and **channeling** (no thrown trident; the trident
  is a melee weapon here), **lunge** (a spear's `post_piercing_attack`), **wind burst** (a mace smash's explosion) and **breach** (the mace's armour effectiveness, which would have to be
  carried from the blow into `hurt`), the two curses' second half (a bound piece can still be taken off from the inventory screen, and what the inventory menu refuses to take is
  `menu.cpp`'s business, not this pass), and every enchantment a data pack adds.
* **Approximate**: the seed is a `std::mt19937` and the game's is a Xoroshiro128++, so the *same* seed does not give the same three offers as the real game (the shape, the ranges and the rules
  are the game's; the numbers are not comparable). Knockback's push is the game's 0.5 a level in a model that has no vertical part. Sweeping edge's damage is the weapon's own attack damage,
  not the scaled blow. Thorns answers only a melee blow at a mob within four blocks of where it came from, and answers arrows not at all. The Standard Galactic Alphabet is not drawn: Falcon's
  font system has no `minecraft:alt` font, so each button shows its cost and the clue is read by hovering it (as the tooltip), where the game draws it in runes on the button. An offer's clue
  is one random member of the roll, so it names an enchantment that the click will give, but not always all of them. Enchanting is not modelled for a server's table (the server sends the
  offers, and the window was already drawn from them).
* Checked: the shelf count (the ring, the block above a shelf, the cap of 15), the cost of the three offers for a known seed and that a new seed moves them, what a power buys, the exclusive
  sets over 200 rolls, the damage bonus against the undead, the protection points per damage kind (the void answered by nothing), unbreaking's fraction and the save round trip in
  `falcon_logic_tests`; and the data's own numbers in `falcon_world_tests` — the attribute each of respiration, aqua affinity, depth strider, swift sneak, soul speed and sweeping edge moves,
  thorns' chance and damage, fire aspect's seconds, knockback, luck of the sea and lure, density, frost walker's ice and reach, the two curse flags, impaling against a guardian, and the
  loot tables with a tool in hand (silk touch on stone, grass block, leaves and glass; fortune's melon count, gravel's flint and an ore's count). Hidden captures with the
  window open against the same frame without it (101964 pixels of a 427x240 frame differ between the same scene with and without the window, 29216 of them inside the window's rectangle, drawn in the GUI's own #c6c6c6 and #51493a); the three
  offers drawn with their parchment and their green cost numbers after a sword was clicked into the slot (the three button strips keep 1700, 1050 and 1525 parchment pixels and 12, 27 and 31
  green glyph pixels against the window without an item); and a click on the first offer in survival, which the log gives as `enchanting: diamond_sword -> Sharpness I (offer 1, 1 levels and 1
  lapis; level 29, lapis left 63)` from a player at level 30 with 64 lapis. The save of that run holds `enchantmentSeed` and the sword's `enchantments` compound (`minecraft:sharpness` →
  1). Not checked: the window or the tooltip against the real game side by side, the sounds (the runs were muted; the log has `block.enchantment_table.use`), and the effects in a fight,
  in a dig or in the loot in a running game — the rules are tested as arithmetic, and nothing of this pass has been run in a world or against a mob yet.

## The anvil

`world/anvil.hpp` + `world/anvil.cpp` (the rules on their own, tested), `game/game_session_anvil.cpp` (the window, the name box and the click that takes the
result), `game/remote_menu.cpp` (AnvilMenu's three slots and `ItemCombinerMenu.quickMoveStack`), `world/item_stack.hpp` (the `repair_cost` of an item) and
`world/item_registry.hpp` (the `repairable` component).

* **The window** (`AnvilMenu`): drawn from `gui/container/anvil.png` with the game's own name field and its crossed-out arrow when nothing can be made of
  the two slots, the three slots where the game puts them (27, 47 / 76, 47 / 134, 47), the cost in green over the inventory ("Cost: %d") and in red when it
  cannot be paid, "Too Expensive!" in red at 40 levels. `chipped_anvil` and `damaged_anvil` open the same window: how worn the block is only changes its
  picture. The two input slots belong to the window (an anvil has no block entity here), so closing it puts them back in the inventory
  (`ItemCombinerMenu.removed`); the result is thrown away with the window, as the game's `ResultContainer` is.
* **The name box** is the game's editable field (`ui/widgets.hpp`, not the chat's): it is filled with the first item's own name, focuses itself, and a name
  typed that differs from the item's name is a rename. An emptied box takes a name away. `E` types, it does not close the window.
* **What it makes** (`AnvilMenu.createResult`, and `world/anvil.cpp` for every branch): **the same item twice** — the durability both have left, plus 12 %
  of the maximum, for 2 levels; **a material** — one unit a quarter of the maximum durability (the last unit only what is left), 1 level a unit, and
  nothing at all when the item is not worn; **the name** — 1 level; **the enchantments of the second** — each level of a merged enchantment costs its
  `anvil_cost` from `data/minecraft/enchantment`, the same level again makes one more (up to `max_level`), one that shares an `exclusive_set` with what the
  item already has, or that the item cannot take (`supported_items`), is dropped and the try still costs a level; a plain book and an enchanted book make an
  enchanted book. **The prior work penalty** of both stacks (`repair_cost`, 0, 1, 3, 7, 15 ...) is added to the cost, and the result carries 2 × the
  larger of the two + 1.
* **What a material repairs** is the data's: the `minecraft:repairable` component of each item in `items.json` (a `#minecraft:repairs_*` or `*_tool_materials`
  tag, or one item, or a list), read through `data/minecraft/tags/item` the first time an anvil is opened. Nothing about it is in the code.
* **Taking the result** (`AnvilMenu.onTake`): the levels leave, the first slot is used up and so many of the second, the item keeps its new prior work
  penalty, `block.anvil.use` plays, and in survival one use in eight (0.12) chips the block — anvil, chipped anvil, damaged anvil, gone, the last with
  `block.anvil.destroy` and the window closed. Creative pays nothing and does not wear the anvil. An operation of 40 levels or more cannot be taken
  however many levels the player has; creative is not held to it.
* **Approximate or missing**, and the honest part of this section: **the branch arithmetic is the game's as documented, not as decompiled** — the 26.3 classes
  are not on this PC (the game folder here holds the assets and the data files only, no jar), so `AnvilMenu.createResult` was written from the rules it is
  known for: the numbers above, and these readings that a real decompile should check: (a) the prior work penalty of *both* stacks is added (the game may
  add only the larger); (b) an enchantment is priced at `anvil_cost × level` with no halving for a book (the pre-1.20.5 rarity-weight / 2 is gone in the
  data-driven era, but the merge may still halve it); (c) an incompatible enchantment adds exactly one level; (d) the same-item repair adds 12 % of the
  maximum with integer division. Also missing: the anvil's break particles when it is used, the `entity.player.levelup` sound (the game's anvil plays
  `block.anvil.use`, `block.anvil.destroy` and — on the falling block — `block.anvil.land`, which is `world/block_physics.cpp`'s), the "rename" of a stack
  the player holds in creative with a full result slot, and a server's anvil beyond showing its cost (the server works the result out). A repair material
  that is also a shift-clicked stack moves by the game's own rule (slot 0 first, then slot 1), but nothing here warns a player that a stack of 64 diamonds
  was clicked into the second slot — the game shows the result of it, so this does too.
* Not checked: **anything at run time yet** — this section was written with the code and no build was run for it (see the pass that added it). What to look
  at is listed with the tests: the repair arithmetic, the material repair, the rename cost, the merge and its penalty, the 40-level limit in
  `falcon_item_tests`, and a hidden capture of the window with the two slots filled (the cost in green, the result drawn) against the same frame with the
  window closed.

## The work stations

`world/stations.hpp` + `world/stations.cpp` (the recipes, the patterns and the arithmetic on their own, tested), `game/game_session_stations.cpp` (each
window, what it shows as its slots change, and what taking the result spends), `game/remote_menu.cpp` (the slots and where the game puts them),
`game/remote_container_screen.cpp` (the pictures, the recipe and pattern lists, the beacon's powers) and `world/block_containers.cpp` (a beacon's own
state, saved with the world). Every recipe and pattern is the game's own file; nothing of the tables is written into the code.

* **The stonecutter** (`StonecutterMenu`): one input slot on the left (20, 33), what it can be cut into on the right (143, 33), and the list of
  stonecutting recipes the input makes, as a page of 4 x 4 buttons from (52, 14) with the scroller at (119, 15). The recipes are the game's
  `data/minecraft/recipe/*_stonecutting.json` (`minecraft:stonecutting`: one `ingredient` and one `result`), read by type from the flat recipe folder
  26.3 keeps them in — `andesite_slab_from_andesite_stonecutting.json` is `minecraft:andesite` → 2 `andesite_slab`, and a click on one of the 16 buttons
  on the page makes it. No level is charged and no experience paid; taking the result uses up one of the input (`StonecutterMenu`'s result slot
  `onTake`) and the same recipe is offered again for what is left. `ui.stonecutter.select_recipe` and `ui.stonecutter.take_result` play.
* **The loom** (`LoomMenu`): the banner (13, 26), the dye (33, 26) and the pattern item (23, 45) on the left, the patterns to pick from as a page of
  4 x 4 pictures from (60, 13) with the scroller at (118, 14), and the patterned banner on the right (143, 57). The patterns are the game's
  `data/minecraft/banner_pattern/*.json` (the picture, `textures/entity/banner/<asset>.png`, and the name) and its
  `data/minecraft/tags/banner_pattern`: `no_item_required` lists the 32 any player may pick, and `pattern_item/<item>` lists the ones the item
  `<item>_banner_pattern` unlocks (10 patterns have such an item). The window offers the patterns of the tag plus the ones whose item the player
  carries, as the game's list does. The result is the game's `LoomMenu.getResult`: the dye's colour (`minecraft:red_dye` → red) and the pattern are
  added to the banner's `minecraft:banner_patterns` component as the game writes it (`{banner_patterns:[{pattern:"minecraft:bricks",color:"red"}]}`,
  20 layers at most), and the stack is named after them ("Red Field Masoned", the game's `block.minecraft.banner.bricks.red`). Taking it uses one
  banner, one dye and, for a pattern that needs its item, one of that item; `ui.loom.select_pattern` and `ui.loom.take_result` play. **Nothing draws
  the layers on a banner's picture or on cloth** — a patterned banner is a stack whose components differ, which is real for storing and trading but
  not for looking at; and whether a shield accepts a pattern (`LoomMenu` does it for shields) is not done.
* **The grindstone** (`GrindstoneMenu`): two inputs at (49, 19) and (49, 40), the result at (129, 34), and the game's crossed-out arrow when nothing can
  be made. The arithmetic is `GrindstoneMenu.createResult`'s as it is documented (the classes are not on this PC to decompile — see the note on the
  anvil, which has the same caveat): **one item** is repaired by a twentieth of its maximum durability and loses every enchantment that is not a curse;
  **two of the same item** are put together — what both have left plus a twentieth of the maximum — and again keep only the curses; an enchanted book
  makes nothing (it is not damageable, which is also why a book cannot be ground), and two different items make nothing. Taking the result uses up both
  inputs and pays the experience `GrindstoneMenu.getExperience` pays: the sum of each removed non-curse enchantment's own `min_cost` at its level
  (`data/minecraft/enchantment`'s `min_cost`, read through `world/enchantments.cpp`). `block.grindstone.use` plays.
* **The smithing table** (`SmithingMenu`): the template (8, 48), the base (26, 48) and the addition (44, 48) in a row, the result at (98, 48), titled
  "Upgrade Gear". The recipes are the game's `minecraft:smithing_transform` (a netherite upgrade) and `minecraft:smithing_trim` files: a transform's
  result takes over what the base had (its name, its wear, its prior work penalty and its enchantments), and a trim's result is the base with
  `{trim:{material:"minecraft:iron",pattern:"minecraft:bolt"}}` added in the component text, the material being what the addition item provides
  (`provides_trim_material` in `items.json`: an iron ingot is the iron trim). Taking the result uses up one of each of the three inputs and plays
  `block.smithing_table.use`. **Nothing draws a trim** on armour yet, and a trim that is already there is not replaced (the game keeps the first).
* **The beacon** (`BeaconMenu`, `BeaconBlockEntity`): the window is the game's 230 x 219 picture with the payment slot at (136, 110), the six powers as
  two rows of 22 x 22 buttons with their effect icons, and the confirm and cancel buttons at (164, 107) and (190, 107). The pyramid is
  `BeaconBlockEntity.updateBase`: up to four layers under the block, each a square 2n+1 wide of blocks in `#minecraft:beacon_base_blocks`, its inside
  being the layer above, checked as each layer's ring. The powers, their colours (the game's `MobEffect` colours, which decide the beam), the level each
  needs and what they reach and last are `world/stations.cpp`: speed and haste at level 1, resistance and jump boost at 2, strength at 3 and
  regeneration at 4; the effect lasts (9 + 2 x level) seconds and reaches level x 10 + 10 blocks across; a level 4 beacon that is given the same power
  in both rows gives it at level II. Any power can be the one the beacon gives; regeneration is the one the game only ever gives as a second power, so
  on a level 4 beacon a click on it fills the second row instead. Choosing costs one payment item (an ingot, a gem or a netherite ingot,
  `#minecraft:beacon_payment_items`) on Confirm, and the powers then go on the player every 80 ticks while they stand in reach
  (`BeaconBlockEntity.applyEffects`, ambient, so the HUD draws them with the blue edge). The block's level and its two powers are saved with the world
  (`BeaconState` in `falcon_save.dat`). **The beam** is drawn from the game's `textures/entity/beacon/beacon_beam.png`: two crossed faces per sixteen
  blocks from the top of every beacon with a whole pyramid up to the sky, coloured by its primary power (white with none), added to the world. The
  **cancel** button shuts the window and leaves the payment where it is. The game's own button geometry is not on this PC, so the row of button frames
  baked into the picture (38..103, 108..125) is used for the second row and the first is drawn directly above it, and the two labels the game writes
  over its rows ("Primary Power", "Secondary Power") are left out — a real 26.3 screen may put the buttons elsewhere (the payment slot and the two
  other buttons are the picture's own). **Not done**: a beacon's effects for anyone but this player (a world of this computer has one), the
  `block.beacon.ambient` hum and the beam's scroll animation.
* **The cartography table** (`CartographyTableMenu`, `CartographyTableScreen`): the map (15, 15), what is put with it (15, 52) and what it becomes
  (145, 39), with the map's own picture drawn in the 66 x 66 box at (67, 13). Falcon keeps a map's data now: `world/maps.hpp` + `world/maps.cpp` is
  `MapItemSavedData` — 128 x 128 pixels, an id, a dimension, a scale (0..4), a centre, a locked flag, and a palette of the shaded colours the pixels
  index (a pixel is one byte, 0 for "never seen", as the game's is). The pixels are kept **per dimension, in that dimension's save** (`maps` in
  `falcon_save_<dimension>.dat`, save format 7; at most 256 maps a dimension, so a world's save cannot grow without end), and an item carries only the
  map's number, `ItemStack::mapId` (the game's `minecraft:map_id`). The picture fills in as the player explores it, by `MapItem.update`'s rule:
  `GameSession::tickMaps`, once a second for every map the player carries or has open, takes the 128 x 128 area round the map's centre at its scale,
  one pixel a block, the colour of the surface block there (`BlockState.getMapColor`, the `map_color` of the game's exported state table: water is
  already its own dark blue 0x4040FF) and shades it by how high the column stands against its neighbours (the game's 180 / 220 / 255 / 135 percent
  table), and a column in a chunk that is not made leaves its pixel alone. The three rules are `CartographyTableMenu`'s: a map and an **empty map**
  clone it (the result is the same map id: both copies show, and grow, one picture); a map and **paper** zoom it one scale out (a **new** map whose
  picture is the old one in the middle 64 x 64 of the new one at half the resolution (the north-west pixel of each 2 x 2: a palette index cannot
  be averaged), the ring around it left to explore; a locked map cannot be zoomed, and nothing is made at scale 4); a
  map and a **glass pane** lock it (the map's own data is locked when the result is taken). Taking the result spends one of what was put with the map
  and plays `ui.cartography_table.take_result`. A zoomed map nobody takes is dropped again when the window shuts rather than left in the save.
  `world/maps.cpp` is tried on its own in `falcon_logic_tests` (the fill rule, the shades, the zoom, the clone and the lock, the save round trip).
  **Not drawn**: the map's decorations (banners, the item-frame markers), the player cursor on the picture and the map's own little arrow are not
  there — the picture is the terrain and nothing on it; and the **held** map is the flat parchment the game's item data gives (`filled_map` is a
  generated flat model in 26.3, not a `special` one), so the pixels are drawn in an item frame and in this window, which is where the game draws them.
* **The lectern** (`LecternMenu`, `LecternBlockEntity`, `LecternScreen`): a book is put on an empty lectern with a right click
  (`LecternBlock.tryPlaceBook`; the slot takes `#minecraft:lectern_books`, a written or a writable book) and a right click on a lectern that has one
  opens it on the page it was left at. The window is the game's `textures/gui/book.png` (192 x 192), the page's own text wrapped into it with the
  colours its parts were written in, the page number under it (`book.pageIndicator`), the two arrows (`widget/page_backward`, `page_forward`; the left
  and right arrow keys and the wheel turn it too), and "Take Book" and "Done". The page belongs to the block (`LecternState::page`, saved with the
  world), and `LecternBlockEntity.getRedstoneSignal` is what a **comparator** behind the lectern reads: 1 on the first page up to 15 on the last (0 with
  no book). Only the comparator reads it — a wire or a repeater beside a lectern is not powered, as in the game — through `Redstone::Host::analogSignal`;
  the lectern's own `powered` property does not exist in 26.3's block states, so it is not set. A book lying on a lectern is **drawn in the world**
  (`renderLecternBooks`: the open spread of `textures/entity/enchantment/enchanting_table_book.png` on the lectern's top plate, turned with its facing;
  the page turned to is not drawn on the paper, only in the window). The page-turn sound is `item.book.page_turn`.
* **Books** (`world/books.hpp` + `world/books.cpp`): a stack's `ItemStack::book` is the `written_book_content` component — pages as styled text (the
  colours and styles the game's JSON components carry), the title, the author and which copy it is (`book.generation.0`..`3`) — and it is saved in the
  item's own compound. A book from a server is read out of the item's `components` text (its pages' text and colours come through
  `parseChatComponentJson`), and a book signed here writes the same component shape back. A **writable book** opens on the same window with an editable
  page (one line in a box, wrapped when it is drawn — the game's editor wraps as it types) and a **Sign** button that asks for a title
  (`book.editTitle`, `book.finalizeWarning`) and turns it into a written book by the player, first generation. A written book opens read-only with its
  pages and a Done button. Page limits are the game's: 100 pages, 1024 characters a page, a 32 character title.
* **The crafter** (`CrafterMenu`, `CrafterBlock`, `CrafterBlockEntity`): the 3 x 3 grid (26, 17), a switch on each slot (a **right click** on an empty
  slot flips it — the game's own screen answers a click on the little switch it draws in the slot's corner, which this draws too but accepts the
  whole empty slot for; a left click still puts an item in. A switched-off slot takes no part in the recipe and is not spent), the arrow, and the preview of what
  the grid makes. The redstone side is `CrafterBlock`'s: a rising edge on any side sets the block's `triggered` and schedules its four-tick tick
  (`world/redstone.cpp`, kind `kCrafter`, the same edge rule a dispenser has), and that tick crafts — `CrafterBlockEntity.tryCraft`'s rule, one of each
  ingredient spent, the result thrown out of the block's **front** face (the first half of its `orientation` property), into a container that is in front
  of it or onto the ground; `block.crafter.craft` and, when nothing can be made, `block.crafter.fail` play, and the block shows `crafting` for six
  ticks. A crafter put down faces the player as a dispenser does (`orientation` = `<the player's own facing>_up`); the game's twelve front/up pairs
  from the face that was clicked are not reproduced. The switches are saved with the block (`CrafterState`).
* **Not opened at all yet, and why**: nothing of the eight work stations is declined any more. A server's cartography table, loom, stonecutter,
  grindstone, smithing table, beacon, lectern and crafter do open (`remoteMenuKindOf`), with the slots where the game puts them and the server working
  the results out; a server's beacon shows its payment slot alone, since the powers are the server's, and a server's lectern and book show what the
  server sends for them.

## Villager trading


`world/trading.*` (the offers, the professions' table, the levels and the price), `world/mob.*` (the villager's job, its offers and its restock), `game/game_session_trading.cpp` (the window and the
trade itself), `game/remote_menu.cpp` (MerchantMenu's slots).

* **The offers are the game's data.** `data/minecraft/villager_trade/<profession>/<level>/<name>.json` is one offer: `wants` (an item and a count), `additional_wants` (the second cost),
  `gives`, `max_uses`, `xp` and `reputation_discount` (the price multiplier the demand works through). `trade_set/<profession>/level_<n>.json` says how many of the offers of its tag a villager of
  that level draws (two, for every profession), and the tags of `data/minecraft/tags/villager_trade` list which they are. A level draws its two at random and never the same offer twice.
  Nothing of that is written into the code: Falcon reads the game's own 391 offer files (291 of them — the wandering trader's 100 lie outside a level folder and are not read) and its 65 trade sets.
* **A profession is a workstation.** `VillagerProfession`'s table is code in the game and code here: a composter for a farmer, a blast furnace for an armorer, a smoker, a cartography table, a
  brewing stand, a barrel, a fletching table, a cauldron of any fill, a lectern, a stonecutter, a loom, a smithing table, a grindstone. Once a second a villager with no job looks for the
  nearest free one of those within sixteen blocks (Villager's "acquire job" behaviour, PoiManager's search) and takes the profession it gives, becoming a novice with the two offers of that level.
  No two villagers claim the same block. When the block is gone the villager loses the job and its offers (`Villager` loses its job site; the game keeps the profession there, Falcon drops it —
  a difference, and the trades it had are lost). `/summon villager` and a workstation is enough to get a trader.
* **The levels** are `VillagerData`'s: 0, 10, 70, 150 and 250 experience for novice, apprentice, journeyman, expert and master. A trade pays the villager the offer's `xp`; past a threshold it goes
  up a level, which adds that level's two offers (`Villager.updateTrades`) and plays `entity.player.levelup` where it stands. The player is paid the three to six points of experience a trade
  gives (`Villager.rewardTradeXp`).
* **Restock**: an offer counts its uses; at `max_uses` it is out of stock (the window's greyed arrow and the "out of stock" sign). Twice a day, and 2400 ticks apart at the least, a villager
  resets the uses of every offer it has (`Villager.restock`, its restock timer and its two a day). The price moves with how far through its uses an offer is (`MerchantOffer.getCostA`: the base, a
  share of it by the demand and the player's special price) — Falcon computes the demand from the uses, so a restocked offer starts again at its base price instead of carrying the whole history
  of the world.
* **The window** is `MerchantMenu`: the picture `gui/container/villager.png`, the seven-row list of offers on the left (scrolling, with the game's arrow sprites, the used-up arrow and the
  scroller), the villager's name with its level over the slots, "Trades" over the list, the level bar from 0/10/70/150/250 to the next threshold, and the two cost slots and the result on the
  right. A click on an offer fills the two cost slots with what it costs (`updateSellingItem`); the result can be taken only when the player holds those costs and the offer has a use left. Taking
  it is the trade: the costs leave the inventory, the offer is one use further, the villager is paid, and `entity.villager.trade` is heard. The two cost slots are the window's own (they are not
  the player's to take or fill), and shift-clicking the result sends it to the inventory (`MerchantMenu.quickMoveStack`). A villager with no job, or nothing to sell, says `entity.villager.no` and
  opens nothing.
* **Approximate / not done**:
  * The offers whose given item the game would change with an item modifier other than an enchantment are not made: a treasure map (`exploration_map`), the leatherworker's dyed tunics
    (`set_random_dyes`), the fletcher's tipped arrows (`set_random_potion`), the farmer's suspicious stew (`set_stew_effect`) and every librarian's enchanted book (`enchant_randomly`, whose whole
    price is the enchantment's extra cost, which the data does not spell out — a free book would be worse than none). Their level's other offers still appear. An armorer's, toolsmith's,
    weaponsmith's, fletcher's or fisherman's offer of enchanted gear (`enchant_with_levels`) is made, with the enchantments the game's own roll gives it; the extra emeralds the game charges for an
    enchantment are not added to the price.
  * The offer's `merchant_predicate` (the villager's biome variant) is not applied: Falcon's villagers have no biome. The `double_trade_price_enchantments` tag is not applied either.
  * Reputation (gossip) is not modelled: no discount, no price rise from other villagers' opinions.
  * The villager's clothes do not follow its profession: `MobRenderer` draws the plain villager texture.
  * Checked with a hidden capture (854x480, no window ever shown, and the picture itself was not looked at: the numbers are pixel counts). The merchant picture is 276x166 at 75,37 in a
    427x240 gui (window pixels 150,74 to 702,406): with it open, 183,046 of the 183,264 pixels of that rectangle differ from the same frame without it, and 62,304 of them are the gui's own
    #c6c6c6; the run-to-run noise of the same scene is 3,220. A click on the result slot after a click on offer 0 traded: `trade: villager #1 offer 0 (1 of 16 uses), villager xp 2 level 1;
    paid beetroot x15, 497 left` (497 = 512 - 15, so the cost came out of the inventory once), with `entity.villager.trade` in the sound log. The fifth trade (carrot, 22 each) gave
    `villager xp 10 level 2` and `entity.player.levelup`, the title became `Farmer - Apprentice`, the level bar filled (192 of 2,856 pixels) and two more offers appeared: list rows 2 and 3 went
    from 0 % to 100 % different while rows 0 and 1 moved 5 % (their raised prices). Sixteen trades of one offer raised its price 15 -> 25 / 22 -> 37 / 26 -> 44 (the demand) and left it out of
    stock: two more clicks on the result did nothing (no trade line, and the greyed arrow and the out-of-stock sign differ by 612 of 2,352 pixels). 2400 ticks later the log has
    `villager #1 restocked (1 of 2 today)` and the next click trades again, at the base price again (the demand was reset with the uses). Closing the window with E logged
    `trade window closed; slots wheat x36 none none` and the rectangle went back to 0 gui-grey pixels: the cost and result slots are the window's own and are cleared. A master
    (`FALCON_TEST_VILLAGER=farmer:5`, 9 offers) draws the scroller: two wheel notches down moved the knob (2,014 of 4,788 pixels of its column) and changed the rows on show (19,088 of 49,280).
  * Fixed by that run: a restock while the window was open left the result slot empty (nothing could be bought again until the offer was re-chosen). The window now brings its slots up to date
    every tick (`GameSession::tickContainers`).
  * Not checked: the window against the real game side by side, the trade sounds by ear (only the sound log), and a whole day of restocks in a played world (the two-a-day counter is in the
    logic tests).
* Test aids: `FALCON_TEST_VILLAGER=farmer` puts a villager of that profession two and a half blocks in front of the player once the world is ready (`FALCON_TEST_VILLAGER=` for one with no job,
  `farmer:4` for a villager of that level, with the offers of every level up to it); the log then has `villager #N took the job of farmer at X Y Z`, `villager #N restocked (1 of 2 today)`,
  `trade: villager #N offer 0 (1 of 16 uses), villager xp 4 level 1; paid wheat x20, 492 left` and `trade window closed; slots wheat x36 none none`.

## Dispensers and droppers

`world/dispenser.*` (the decision: the edge, the slot, the behaviour table, the plan), `world/redstone.cpp` (the edge and the four-tick tick), `game/game_session_dispensers.cpp` (the world half: the
item entity, the arrow, the bottle, the block, the bucket, the bone meal, the fire). A dispenser or a dropper opens as a nine-slot window (`StorageKind::Dispenser`); this is what makes it fire.

* **The edge** is `DispenserBlock.neighborChanged`: a signal that has just arrived (from any side, or from the block above, as the game counts it) sets the block's `triggered` property and
  schedules a tick four ticks out; a signal that stays on changes nothing more (`dispenseEdge`), and the falling edge clears `triggered`. So a lever left on, or a block of redstone against it,
  fires it **once**, and the item comes out four ticks (0.2 s) after the signal. The scheduled tick (`DispenserBlock.tick`) does not look at the power again, so a pulse one tick long still fires.
  Dust runs to a dispenser the way it does to a solid block (`RedStoneWireBlock.shouldConnectTo`).
* **The slot** is `DispenserBlockEntity.getRandomSlot`: every non-empty slot of the nine with the same chance, in the game's one pass (`dispenseRandomSlot`); with nothing in it the firing fails and
  only `block.dispenser.fail` and a log line come of it. One item leaves a firing (the stack loses one), except a bucket, which turns into the other bucket in the slot.
* **The facing** sends it: the item or the shot leaves the middle of the block, 0.7 of a block along `facing` (`DispenserBlock.getDispensePosition`). A shot goes at 1.1 blocks a tick, a tenth of a
  block up before normalising, with up to six degrees of scatter (`AbstractProjectileDispenseBehavior`: `Projectile.shoot` with power 1.1 and inaccuracy 6). A dropped item gets the small toss an
  `ItemEntity`'s constructor gives it, not a throw along the facing -- that is the game's `DefaultDispenseItemBehavior` too.
* **What fires** (`DispenserBlock.registerBehavior`, the table in `dispenseKindOf`):
  * `arrow`, `spectral_arrow`, `tipped_arrow`: a real arrow (`Mobs::shoot`), which lands, sticks, and (unlike a thrown item) can hit the player. A tipped arrow's effect is not carried into the
    shot: the projectile has no potion of its own here. `block.dispenser.launch`.
  * `splash_potion`, `lingering_potion`: a thrown bottle (the same `LocalPotion` a player's throw makes), which breaks where it lands and gives its effects within four blocks. A lingering potion
    leaves no cloud of its own. `block.dispenser.launch`.
  * `water_bucket`, `lava_bucket`: a source of that fluid in the cell in front, the empty bucket left in the slot, with `item.bucket.empty` (water in the Nether boils away, as a bucket emptied
    by hand there does). Against a solid block, or a source of the same fluid, the bucket is thrown out instead.
  * `bucket`: the source of water or lava in front goes into it (`item.bucket.fill`), the full bucket left in the slot; with no source in front it is thrown out.
  * `bone_meal`: the crop in front grows (`BlockPhysics::boneMeal`: a crop takes 2 to 5 of its stages -- `CropBlock.getBonemealAgeIncrease` -- nether wart one, a sapling becomes its tree),
    `item.bone_meal.use`. With nothing it can grow there (grass, stems, moss, vines, a crop already ripe) it is thrown out, which is the game's own fallback.
  * `flint_and_steel`: fire in the cell in front where a fire can stand, a point of wear on the tool (and the slot is empty at zero), `item.flintandsteel.use`; no fire possible, thrown out.
  * `tnt`: a primed TNT with its 80-tick fuse in the middle of the cell in front (`BlockPhysics::primeTnt`, `entity.tnt.primed`), whatever block is there -- unlike the
    shulker box, the game's TNT behaviour tests no replaceability and leaves the block in front alone (the TNT is an entity).
  * a shulker box: put down in the cell in front (its default facing, as `ShulkerBoxDispenseBehavior` uses `Blocks.SHULKER_BOX.defaultBlockState()`); against a solid block, thrown out.
  * **everything else** -- and every item in a **dropper**, which has only this one behaviour (`DropperBlock.getDispenseBehavior`) -- is thrown out as an item entity. That includes what the game
    shoots or launches and this client cannot yet: snowballs, eggs, ender pearls (which would need a throwable projectile with its own effects), fire charges, firework rockets, experience bottles,
    boats and minecarts, and the saddle/armour-onto-a-horse and cauldron behaviours. It is an honest drop, not a pretend shot. Adding one later is one line in `dispenseKindOf`, a `DispenseKind`
    and a case in `GameSession::dispenseFrom`.
* **Sounds**: `block.dispenser.dispense` (level event 1000), `block.dispenser.fail` (1001) and `block.dispenser.launch` (1002, for a shot), at the block.
* **A log line a firing**: `<dispenser|dropper> at X Y Z: <what it did> from slot N`, and `<...> at X Y Z: no item to dispense` for a fail.
* Test aid: `FALCON_TEST_DISPENSER=dispenser:arrow[:<count>]` puts that block three blocks in front of the player, at head height, facing away, with the item in slot 4 and a stone
  button against its back, which it presses (the rising edge; a block of redstone stands in when the button cannot be put there), so a scripted run fires it four ticks later
  (`FALCON_TEST_DISPENSER=dropper:stone` for a dropper). The log has `FALCON_TEST_DISPENSER: dispenser at X Y Z facing north, arrow in slot 4, a pressed stone button at ...` and then the
  firing line; with `FALCON_SOUND_LOG=1` the `block.dispenser.*` sounds follow it.
* Checked: the new tests are written (`falcon_logic_tests` for the edge rule, the random slot with the game's pass, the behaviour table, the six faces and the cell and place an item
  leaves from, and the plans for an arrow, a potion, a dropper, a bucket against air and against stone, bone meal, flint and steel and TNT; `falcon_world_tests` for the edge through the real
  `Redstone`: one firing four ticks after a signal arrives, not again while it is held, and again on the next rising edge, for a dispenser and a dropper). **Not checked**: nothing has been built or
  run yet -- other changes were being made in the tree while this was written -- so no capture, no suite run, and the sounds are wired but not heard (tests are muted). Also not ported: the
  `snowball`/`egg`/`ender_pearl` shots, the experience bottle, the cauldron, boats and minecarts, equipment onto mobs, and a dispenser's animation (the game's `triggered` state is kept, so the
  model could use it, but the dispenser model does not change). A dispenser that was never opened has no storage of its own yet, so it has nothing to fire and says so.

## Titles, subtitles, the action bar and boss bars

`game/overlays.hpp`, `game/overlays.cpp` (the state, the tick maths, the places and the sprite names), `GameSession::drawTitles` / `drawActionBar` /
`drawBossBars` (the drawing). These are the pieces of HUD that are not the player's own: text and bars something else puts on the screen, a mod through
`GameSession::overlays()` or a server (the title, subtitle, animation, clear, boss bar and action bar packets all reach it). The state is plain data: the fade
windows, the expiry, the order of the boss bars and where each is drawn are checked by `falcon_logic_tests` (`test_logic_overlays.cpp`) with no world and
no graphics card.

* **The big text** (`Gui.setTitle`, `setSubtitle`, `setTimes`, `clearTitles`, `tick`, `renderTitle`): a title and a subtitle, each a styled component, drawn
  centred at four times and twice the font's size, its middle sixty GUI units above the middle of the screen (the subtitle forty units lower). The
  animation counts down from fade-in plus stay plus fade-out: **10, 70 and 20 ticks** (0.5 s, 3.5 s, 1 s) are the game's own, and `setTimes` changes them
  for every title after it (`setTitle` does not put them back). The alpha is `1 - (left - stay - fadeOut) / fadeIn` while the title is coming up, 1 through
  the stay, and `left / fadeOut` on the way out, taken from the ticks left less the part of the tick that has passed, so the fade is smooth between ticks.
  The title and the subtitle fade together: the game works out one alpha for both. A subtitle alone does not restart anything. `clearTitles(true)` takes
  both away at once; `clearTitles(false)` keeps the text and starts the fade out that was coming anyway.
* **The action bar** (`Gui.setOverlayMessage`, `renderOverlayMessage`): one line, centred, 68 units above the bottom of the screen (just over the hotbar),
  shown for **60 ticks**; the last 20 of them fade it out (`alpha = left / 20`, cut at 1). A second line replaces the first, text and clock. A server's
  overlay message (`ClientboundSystemChatPacket` with the overlay flag) becomes one; it is no longer also put in the chat, which is what the game does.
* **The boss bars** (`BossBar`, `BossHealthOverlay.render`): a name, a progress 0..1, one of seven colours (pink, blue, red, green, yellow, purple,
  white) and one of five overlay styles (the plain bar, or 6, 10, 12 or 20 notches). Each is a 182 x 5 strip centred twelve units from the top, its name
  centred nine above it, and the next bar nineteen lower (the line height plus ten); no bar is drawn below a third of the screen, so a hundred of them
  cannot cover the world. A bar added under an id that is already there replaces it where it stands, so the order is the order they were added in. The
  fill is `182 * progress` pixels of the colour's progress picture, **cut** at that edge rather than squashed into it.
* **The Ender Dragon's bar is one of these**, not a copy: `drawBossBars` puts the fight's own bar (pink, `entity.minecraft.ender_dragon`, its health as
  the progress) at the top of the same list, first, because the fight started before anything a mod added. The old single-purpose drawing in
  `game_session_dragon.cpp` is gone.
* **A mod sets them** through `GameSession::overlays()`: `showTitle(title, subtitle, fadeIn, stay, fadeOut)`, `setTitleTimes`, `clearTitles`,
  `showActionBar`, `clearActionBar`, `addBossBar(id, name, progress, colour, style)`, `setBossBarProgress`, `setBossBarName`, `setBossBarStyle`,
  `removeBossBar`, `clearBossBars`. Ids are strings (a mod has no Uuid); every overload also takes a bare `std::string` for a line with no styling of its
  own, so the mod ABI does not have to build a `StyledText`. The clock is the client's own 20 ticks a second and runs while a menu is open too
  (`Gui.tick` is in the client tick), unlike the world.
* Test aids: `--title TITLE[|SUBTITLE][@FADEIN,STAY,FADEOUT]`, `--actionbar TEXT` (kept up for the whole run: shown again once its three seconds are
  gone, so a capture at any moment has it at full strength) and `--bossbar ID:PROGRESS[:COLOUR[:STYLE]]` (repeatable, `--bossbar "Ender Dragon:0.6:pink"`
  `--bossbar "Wither:0.3:purple:notched_10"`). `FALCON_TEST_TITLE=1` still shows a made-up title with no server and no mod.
* Approximate, and said so: the notched styles. In this build's assets `boss_bar/notched_<n>_background` and `..._progress` are the **same file** (a dark
  strip with the notches cut out), so using the notched picture as the fill would draw a bar that never shows its progress. The notched strip is drawn as
  the bar and the colour's own `_progress` fills it, which is the half of the game's drawing that can be seen; the exact composition could not be checked
  against 26.3's own code, because its jar is not unpacked on this PC (the assets and the exported data tables are).
* **A server's boss bars and its action bar line** (`ClientboundBossEventPacket`, `ClientboundSetActionBarTextPacket`), read in `multiplayer_client.cpp`
  (play phase, ids **9** and **89**; the ids, the six operations and the field order were taken from a Paper **26.3** jar, protocol 777:
  `ClientboundBossEventPacket.OperationType` is 0 add, 1 remove, 2 update progress, 3 update name, 4 update style, 5 update properties, and an add carries its
  name, progress, colour, style and flags in that order, the colour and the style being the ordinals of `BossEvent.BossBarColor` (0..6) and
  `BossBarOverlay` (0..4)). A bar the server names by a UUID is kept under `server:<the UUID as the game writes it>`, so a bar a mod adds can never be the
  same bar, and every bar a connection put up goes together when it drops (a disconnect, a closed socket) or when the server moves the player to another
  world, without touching anything else on screen. An update of a bar that is not there changes nothing, as the game's map has no entry for it. The action
  bar packet is `Gui.setOverlayMessage`, so it writes the same line `showActionBar` and an overlay chat message write. The decoding is covered by
  `falcon_net_tests` (`test_net_protocol.cpp`, `test_boss_bars()`: the bytes of an add, each update, a removal, a packet cut short, an unknown operation,
  and the action bar line) -- written, not compiled yet.
* Not ported: the boss bar's flags (darken the sky, the dragon's music, fog) are read off the wire and then dropped, because nothing here draws them, and a
  bar's fill does not ease over the game's 100 ms (`LerpingBossEvent`): an update is drawn at once.
* Checked, so far, only that the rules above are written down as numbers a test can hold them to. **Not checked**: nothing has been built, run or captured
  yet - this was written while other changes were being made in the same tree - so the title's place on the screen, its fade, the action bar's line and the
  stacking of the bars are unverified by eye, and no frame has been read.

## Display entities (block, item, text) and the entity a mod spawns

`world/display.hpp`, `src/world/display.cpp` (the data, the transformation's maths and the list) and `src/game/game_session_displays.cpp` (the tick and
the drawing). The game's `Display` is an entity that draws nothing of itself: it carries a transformation (a translation, a left rotation, a scale and a
right rotation) and one of three payloads — a block state (`BlockDisplay`), an item (`ItemDisplay`) or a component of text (`TextDisplay`). They are the
cheapest thing a server, a datapack or a mod can put in the world by the hundred, so Falcon has them, and a mod can spawn them by the thousand.

* **The transformation** (`Display.Transformation`): applied `translate * leftRotation * scale * rightRotation` about the display's position, the
  rotations as quaternions (the game's own `Quaternionf`, so the data's `left_rotation`/`right_rotation` go in as they are). An update can ask for the
  change to be eased over some ticks (`transformation_interpolation_duration`): `Display.interpolateDisplay` between where the display is drawn and
  where it is going, translation and scale lerped, both rotations slerped the shorter way round. A display with a duration of 0 jumps, which is what a
  hologram does. Positions are interpolated between ticks the way every entity's are here (`xo..x`), not with the game's position-interpolation
  handler: the two are separate fields in the game and there is only the per-tick easing here.
* **A block display** draws the block state's own model — the state's model, not the block's item, so stairs, slabs and a turned log are right — each
  face lit by the way it looks (the mesher's own `faceShade`) and tinted by the biome where it stands (`BlockModels::tintColor`, so grass and leaves
  are green and not white). Air and the two fluids draw nothing. Model variants that a blockstate chooses between by position (a fence's post) use the
  first alternative, since a display has no chunk position to weigh.
* **An item display** draws the item's model the way the item model's own display context says: `fixed` (the default of the game's `ItemDisplay`,
  stood up as if in a frame), `ground` (flat), `head`, `gui`, and the four hand contexts. It is the same model the hand and the inventory use
  (`HandRenderer::displayModel`), resolved *for that context* so a spear or a compass gives what the game would give there. A context the model file
  says nothing about is drawn with no transform at all (`ItemDisplayContext.NONE`).
* **A text display** draws the font's own glyphs (the GUI's font and atlas, `Font::glyph`) as quads on a plane, through the world's sprite pass: no
  second text renderer, just a matrix. The text's own space is pixels, scaled by 1/40 and flipped upright as `TextDisplayRenderer` does; lines break at
  `\n` and wrap at the display's line width (between words, not between characters as the game does when one word is wider), and the block of lines is
  centred on the display. The background is a rectangle one pixel around the text, drawn a pixel behind it, its alpha multiplied by the text's opacity;
  the drop shadow is the same glyphs a pixel right and down in a quarter-dark colour. `see through` draws the text with the depth test off.
* **Billboard**: `fixed` keeps the display's own rotation; `vertical` turns about the world's vertical axis only; `horizontal` tips about the horizontal
  one; `center` faces the camera both ways. It is built from where the camera is rather than from the game's yaw and pitch conventions, and is applied
  after the display's own transformation (the game multiplies it onto the pose that transformation has already built).
* **Light**: a block or item display takes the sky and block light where it stands (or the `brightness` it was given). A text display's glyphs go
  through the sprite pass, which has one light for the whole frame, so the text is drawn at full sky light and stays readable in a dark room where
  the game would dim it.
* **The entity a mod spawns** (`DisplayKind::Mod`) is Falcon's own, not the game's: a model (an item, a block, or nothing), a scale of its own, a yaw
  of its own, and a per-tick callback the mod owns. `spawnDisplay`, `updateDisplay`, `moveDisplay`, `removeDisplay`, `clearDisplays` and `findDisplay`
  on `GameSession` are what a mod reaches it by. **Nothing of this is saved**: `world_save.dat` keeps the player, the items and the block edits, so a
  display is gone when the world is closed, and a mod that wants its displays back is the one that spawns them again. They are stashed per dimension
  while the game runs (a display belongs to the level it was summoned in, as the game's entities do).
* Not drawn: the display's own shadow (`shadow_radius`/`shadow_strength`), its `width`/`height` box, its `glow_color_override` and the vanilla
  custom name above it. `billboard` applies to text displays only, as in the game.
* Test aid: `FALCON_TEST_DISPLAYS=1` puts one of each kind three blocks in front of the player once the world is ready — a turned oak log, a diamond
  sword in `fixed`, a text display that faces the camera, and a mod entity (a half-size diamond) that spins through its own per-tick callback — and
  logs where each went. A comma list of `block`, `item`, `text` and `mod` puts only those down, which is what a capture compares against the same
  frame without it.
* Checked: `falcon_logic_tests` (`test_logic_displays.cpp`) checks the quaternion's rotation, the order the four parts compose in, the interpolation at
  both ends and the middle, the shorter-way slerp, the billboard's three axes, and the list (ids, update with and without a duration, move, remove,
  setDisplays). **Not checked**: nothing has been built, run or captured yet — this was written while other changes were being made in the same tree.
  Whether the drawings land where the game puts them, the text's size and centring, the background's 1/40 scale, and the look of a billboard is not
  verified by eye. The game's own 26.3 code could not be compared with: its jar is not unpacked on this PC (the assets and the exported data tables
  are), so the composition order, the interpolation and the billboard's nesting are from the game's documented behaviour, not from its bytecode.

## The particles and the emitters

`include/falcon/render/particle_system.hpp` + `src/render/particle_system.cpp` (the particles: the pool, the tick, the batch of quads a frame draws) and
`include/falcon/render/particle_emitters.hpp` + `src/render/particle_emitters.cpp` (the places that keep putting them out). The pictures are the game's own
(`particles/<name>.json`, `textures/particle/*.png`), packed into one atlas as their names are first used; a name this game's assets do not have draws
nothing at all, and nothing is logged per tick about it.

* **A particle** is a camera-facing (or flat) quad with a rectangle of a picture on it, a position and a velocity in blocks a tick, a lifetime in ticks, a size,
  a tint, an opacity, an animated frame, and the light of the block it is in. It is ticked with the world, twenty times a second (`ParticleEngine.tick`), and
  drawn as one buffer sorted back to front, one pass per blend mode, tested against the world's depth.
* **How it moves** is a field of its own, so a caller (the game, a mod, an emitter) can say: `gravity` (the game's 0.04 a tick squared), `drag` (0.98 of the
  speed a tick, which the game calls the particle's friction), `groundDrag` (0.7 of the sideways speed while it lies on the ground), `collide` (it lands on the
  blocks below instead of falling through them), `bounce` (what is left of the fall when it lands: 0 stops it there, which is what every particle the game
  itself throws does, and 0.4 hops and comes down again), and `pull` towards a point (blocks a tick squared, the one thing that turns a straight flight into an
  orbit). The defaults are the game's own numbers, so nothing that existed before any of this moved differently.
* **How it looks over its life** is a curve each for the size and the opacity: `Constant` (the game's own, and the default: it keeps both to the last tick),
  `Linear` (down steadily), `Ease` (holds, then gives up at the end) and `FadeInOut` (blooms over the first fifth of its life, then goes out over the rest).
* **A burst** (`ParticleSystem::spawn(ParticleBurst)`) is the whole of that in one call: a named particle, a place, a velocity, a spread, how many, how long,
  how big, a tint, and the physics above. The old positional `spawn(...)` is the same burst with the defaults.
* **A batch** (`ParticleSystem::spawnBatch`) puts a burst at many places in one call, each place with its own tint: the loop and the sprite lookup happen once,
  so a mod with hundreds of displays costs one host call, not one per particle.
* **An emitter** is a small record of numbers with an id, owned by the session: a name, a place (in the world, or an offset from the player's eyes it
  follows), a `rate` in particles a tick (a fraction carries over: 2.5 is 2, 3, 2, 3), a `duration` in seconds (0: until it is removed), a shape, a motion, a
  speed range, a lifetime range, a size range, a colour that ramps from what it started with to what it ends with over the emitter's own life, the physics
  above, and how its particles are blended and faced. `add`, `update`, `move`, `remove` and `find` on `GameSession::emitters()` are what a mod reaches it by.
  The shapes are `Point`, `Sphere` (the surface), `Box` (the six faces), `Line`, `Ring` and `Cone` (its apex at the emitter, its mouth `radius` wide at
  `length` away); the motions are `Outward`, `Inward`, `Upward`, `Orbit` (across the radius, round the axis) and `Fixed` (one velocity for all of them). With
  `pull` a ring becomes a vortex and an `Orbit` becomes a real orbit rather than a star of straight lines.
* **The cap** stays: the pool holds `ParticleSystem::kMaxParticles` (sixteen thousand) and drops the oldest past it. An emitter that had particles thrown away
  says so in its own `dropped`, so a mod can turn itself down instead of quietly stealing every other particle in the world; a rate above
  `ParticleEmitters::kMaxEmitPerTick` (4096) in one tick is cut to it and counted there without the work of putting them in.
* **What is not there**: nothing of this is saved (an emitter is the session's own, so it survives a portal but not the world closing); a server's particle
  packet, the game's own particle types (a broken block's bits are Falcon's own approximation), the game's `ParticleGroup`s, and the individual per-particle
  velocity functions the game builds per type (Falcon has the five motions above and the pull instead); a particle still costs one push into the pool, so a
  batch of ten thousand is ten thousand pushes (one host call, not ten thousand); and the seams (`particles/<name>.json`'s own frametime and animation) use
  the game's own data when it is there.
* Test aid: `FALCON_EMITTER=<shape>:<name>:<rate>:<seconds>[:<radius>[:<speed>[:<motion>[:<pull>[:<gravity>]]]]]` puts one emitter three blocks in front of where the
  player was looking when the world opened (and a little above the eye), anchored to the player, `fullBright`, and logs what it made and where
  (`FALCON_EMITTER: emitter #1, a ring of flame, 20.0 a tick for 10.0 s at ...`). A scripted capture cannot make a vortex, a ring or a column any other way,
  since a burst is one frame of them. `--particles <name>:<n>:<s>` is still the one-off burst, and `FALCON_PARTICLE_LOG=1` still prints the pool's count.
* Checked: `falcon_logic_tests` (`test_logic_particles.cpp`) — the old tick maths (gravity, drag, the landing, the animation, the cap) unchanged, and then
  the hover, the stop, the bounce, the fall-through, the four curves at both ends and the middle, the pull (a particle that goes round instead of away), every
  emitter shape by where its particles land, every motion by the velocity it gives them, the rate over four ticks, the duration, the anchor, the colour ramp,
  the list (ids, update, move, remove), the cap and the drop counter, and the batch (fifty places, two each, each within the spread and tint of its own place).
  **Not checked**: nothing of this has been built, run or captured yet — it was written while another change was being made in the same tree. The look of a
  curve, of a ring on screen and of a vortex (the pull with a drag that does not decay) is not verified by eye, and no picture-diff of a hovering particle
  against a falling one has been taken.

## The small things a click does (a sweep against 26.3)

Every player action was compared with the client it is copied from: the packet or effect the game
sends, and what Falcon did. The ones that differed are fixed; the ones that still do are listed at the
end with where the change would go.

* **Picking a block or an entity (middle click)** — `Minecraft.pickBlockOrEntity` →
  `MultiPlayerGameMode.handlePickItemFromBlock` / `handlePickItemFromEntity`:
  `ServerboundPickItemFromBlockPacket` (36: the packed position and `includeData`) and
  `ServerboundPickItemFromEntityPacket` (37: the entity number and `includeData`). The *server* brings
  the item to the hand and answers with `ClientboundSetHeldSlotPacket`, so the client sends and changes
  nothing. Falcon used to do the pick locally and send nothing, which on a server was undone by the
  next slot update: a server's middle click did nothing. It now sends the packet, picks the entity
  first when one is nearer than the block behind it (with the entity reach of what is in the hand: four
  blocks for a spear), and passes Ctrl through as `includeData`. A world of this computer still does the
  pick here, by the server's own rule (`pickActionFor` = `ServerGamePacketListenerImpl.tryPickItem`: a
  hotbar stack is held, one from the rest of the inventory is swapped into the hotbar, and only a
  creative player gets one they do not carry). A mob is picked as its spawn egg
  (`Entity.getPickResult`).
* **Throwing the held item (Q, Ctrl+Q)** — `LocalPlayer.drop`: `Inventory.removeFromSelected`, then
  `ServerboundPlayerActionPacket` DROP_ITEM (3) or DROP_ALL_ITEMS (4) at position 0, direction down, and
  a main-hand swing if anything left the hand. The packet goes out whether the hand was empty or not.
  Falcon used to send the packet only when the hand held something and kept the stack until the
  server's answer came back; the stack now leaves the hand at once (`syncHeldSlot` and the local
  prediction are the same as the game's).
* **The hotbar slot the server thinks is in the hand** —
  `MultiPlayerGameMode.ensureHasSentCarriedItem` sends `ServerboundSetCarriedItemPacket` just before an
  action. Falcon sent it at the end of the tick, so a scroll and a click in the same frame could reach
  the server in the wrong order (an action with the item from before). It is now sent the moment the
  slot changes (`GameSession::syncHeldSlot`, called by the hotbar keys, the wheel, the pick and a mod's
  `setSelectedSlot`).
* **The attack cooldown on a server** — `Player.baseTick` ticks `attackStrengthTicker` every tick.
  Falcon counted it in `tickMobs`, which a server's world never runs, so on a server the crosshair's
  attack indicator never filled and the swing always looked uncharged. It is counted in the tick now.
* **The chat draft** — `ChatComponent.saveAsDraft` / `discardDraft` / `createScreen` with
  `ChatMethod.isDraftRestorable`: a line typed and not sent is kept when the chat closes and comes back
  when it is opened again; the Command key brings back only a draft that was a command, the Chat key
  any; a sent line, or one of nothing but spaces, leaves none. (`saveChatDrafts` is not an option here:
  it is always on, as the game's default is.)
* **Checked**: `falcon_items_tests` (`test_items_menus.cpp`: `pickActionFor` — a hotbar stack, one from
  the rest of the inventory, nothing without infinite materials, a creative add, air never picked) and
  `falcon_tests` (`test_client_chat.cpp`: the draft of a message and of a command, blank text, discard).
  **Not checked**: none of this has been built or run (another change was being made in the same tree),
  and everything that goes to a server needs one to be seen: see the list below.
* **What still differs, and where the change goes** (not done in this pass):
  * A use repeats every 5 ticks; the game's `rightClickDelay` is 4 (`kPlaceDelay` is in
    `game_session_internal.hpp`, and every `placeCooldown_ = kRepeatDelay` in
    `GameSession::interact` — `game_session_blocks.cpp` — should be `kPlaceDelay`).
  * A swing at nothing locks attacking for 5 ticks; the game's `missTime` is 10, and it also stops a dig
    from starting (`Minecraft.startAttack` / `continueAttack`).
  * A shield is drawn raised on other players but does nothing in the player's own hand: no use state,
    no block, no axe disable (`LivingEntity.getUseItem` / `Player.isDamageSourceBlocked`).
  * A bow, a crossbow and a trident do nothing in a world of this computer (no arrow: the server does
    them). A sweep attack with a sword is not there (`Player.attack`'s sweep).
  * Adventure mode cannot break a block whose item carries `can_break`, which is what adventure maps
    use (`Player.blockActionRestricted`).
  * A spectator's attack sends nothing (`ServerboundSpectatorActionPacket`), and `key.quickActions` (G)
    and `key.socialInteractions` (P) have no screen.
  * A creative picker tab throws the carried stack out on an outside click like the survival inventory;
    in the game the same, but it also tells the server (`handleCreativeModeItemDrop`).
