# The anticheat lab (Paper + Grim)

The multiplayer tick has to be the vanilla client's tick, packet for packet, or the servers that run Grim flag it. The lab for
that is a real server with a real anticheat, and the matrix of actions the two are compared over:
`tools/anticheat/`. This page is only the pointer to it; the reasoning lives with the files.

- **The server**: Paper 26.3 (build 273) with GrimAC 2.3.75, `online-mode=false`, a hidden 1 GB process on 127.0.0.1:25565 with
  RCON on 25575, a superflat world, four chunks of view, no mobs and no spawn chunks. `tools\anticheat\start-server.ps1`,
  `stop-server.ps1`, `reset-server.ps1`; the settings are the snapshot in `tools\anticheat\config`, applied on every start.
- **The evidence**: Grim's alerts in the server log (`alerts.print-to-console`), its violation history (`/grim history`, every
  flag including those under the alert threshold), and `/grim verbose` for a run that needs the numbers. Nothing of ours is
  loaded on the server; the lab is deletable by deleting `tools/anticheat/server` and the folder.
- **The matrix**: `tools/anticheat/TESTS.md`, one section per action (walk, sprint, sneak, jump, a step, a fall, the server
  teleport, ender pearl, wind charge, mace, elytra, riptide, boat, minecart, damage, inventory, containers, placing and
  breaking, chat, creative flight). Each says what the vanilla client sends, what Grim checks (its check names), what Falcon
  sends today (from `src/net/multiplayer_client.cpp` and `src/game/game_session_remote.cpp`, not remembered), and what passes.
  The last sections are what the phase changed in the client and why, and what it deliberately left alone (the hashed stacks
  without component hashes, the 30 s read timeout, the rotation packet's timing).
- **One command**: `tools\anticheat\run-matrix.ps1` starts from a clean server, runs the rows (the client hidden, scripted with
  `--key`/`--press`/`--type`, the server steered over RCON), and writes `tools\anticheat\runs\<time>\summary.md` plus one text
  file per row: the client's log, the server's lines, every server command the row sent with its answer, and Grim's history. It
  exits non-zero if any row failed, and it stops the server when it is done.
- **Reading the client's side**: `FALCON_NET_LOG=1` puts the client's own view in its log (each teleport with its relative mask,
  the body every ten ticks - position, motion, on the ground, flying, riding, and whether the wings are out (`glide`) - every
  chunk and chunk batch, the loader once a second); `FALCON_PACKET_LOG=1` logs every packet the server sends. A mismatch is a
  disagreement between two machines, and the server's log only has one half of it. Phase 3 added four: `FALCON_SENT_LOG=1`
  (every packet the client sends, id and size: the missing `use_item_on` was found that way), `FALCON_USE_LOG=1` (the
  right-click state, the item's use packet, and what a menu click carries), `FALCON_SLOT_LOG=1` (every inventory slot the
  server sets) and `FALCON_GLIDE_LOG=1` (why a jump in the air did not open the wings, and what the glide does to the motion).

## What the 1.4.5 matrix run found (2026-12-12)

Run against `build\Falcon.exe` at 1.4.5 with all twenty rows, each one starting from a clean world, the client alive and its keys
working: 0 Grim alerts and no growth of `/grim history` in any row but one, and that one (Grim's `Post`, "player digging") is a
real client difference, fixed. The rows that still fail are listed with their reason in `TESTS.md`; the short of it:

- **fixed: the clicks went out after the tick's movement packet.** `GameSession::update` ran `interact` (dig, use, attack, block
  placement) *after* `tickPlayer`, so every action packet of a tick followed that tick's position packet. The vanilla client's
  `Minecraft.tick` sends the keys and clicks first and ticks the world after, and Grim's `Post` check is exactly that rule: the
  `place_break` row was flagged 20 times in one click. `interact` now runs before the tick (`src/game/game_session.cpp`).
- **fixed: `--key CODE@SECONDS` (a tap) was invisible to the game.** It pressed and released the key inside one frame, and the
  gameplay keys are polled once a tick, so the jump row, the elytra's two taps and creative flight's double tap did nothing at
  all. A tap now holds the key until the next frame (`src/client.cpp`).
- **added: the `ClientboundExplodePacket` handler** (`readExplodeKnockback`, unit-tested in `falcon_net_tests`): the game knocks
  a player out of a blast with the velocity that packet carries and with nothing else. On this lab's Paper the optional is empty
  for a wind charge, TNT and a creeper alike, so the `wind_charge` row cannot be moved by any client here; the row says so.
- **the lab itself had four more ways of lying**, all fixed in `run-matrix.ps1`: mobs spawn on a superflat world's surface at
  night (a zombie one row summoned killed the next row's player); the world kept the blocks the rows put down (a stone from
  `place_break` is a wall for the next walk row); the probe read the server three seconds before the capture, which is a
  lifetime after a 0.7 s jump and long after fall damage (regeneration had already put 4.5 HP back); and a "pass" that only
  meant "Grim said nothing" — every row now has a `Check` the server's own answer has to satisfy, and distances are measured
  from where the row found the player rather than from the spawn.
- **left open**: `elytra` (the wings open, `glide 1` in the client's tick, but the body keeps free-falling and the server puts
  it back on every tick, so the player dies), `riptide` (a trident's use produces nothing at all where an ender pearl's does),
  the client's sneak speed (a third of vanilla's, which no server can flag), and `wind_charge` (above).

## What the phase-3 pass found (2026-12-13)

The last client-side rows of the matrix, with the same evidence standard (the server's own record and no Grim alert). The run
of 01:54 — pearl, wind_charge, place_break, inventory, mace, elytra, riptide, container, creative_fly — is **8 of 9**, no Grim
alert in any row and no growth of `/grim history`; the one that cannot move is `wind_charge` (above).

- **the `player_action` action numbers were the versions before 26.3's.** 26.3 put `CHANGE_DESTROY_DIRECTION` second in
  `ServerboundPlayerActionPacket.Action` and `STAB` last, so every action after `START_DESTROY_BLOCK` moved up one. Falcon still
  sent the old numbers: "finish the dig" was 2 (26.3's `ABORT_DESTROY_BLOCK`, so a broken block stayed broken only locally) and
  "let go of the item being used" was 5 (26.3's `DROP_ITEM`: a released use dropped the item). Rows **riptide** and
  **place_break**. Every action is now named after the 26.3 enum (`net::kAction*` in `include/falcon/net/multiplayer_client.hpp`).
- **the item's use went out before the block's click.** `GameSession::interact` sent `use_item` first, and the use cooldown it
  set swallowed the `use_item_on` of the same press: a chest never opened (**container**) and a riptide trident's use was
  started and then stopped by the block click that followed (**riptide**). The order is `Minecraft.startUseItem`'s now: the
  block takes the click, and the item's use follows when the block does not answer.
- **the elytra row's timing was wrong, not the glide.** A fall from 40 blocks is over in 0.7 s, so the two jump taps landed on
  the ground; the row teleports to 60 now and taps inside the fall, and the evidence is the server's own y two seconds later
  (a free fall is on the ground, the glide is still high). The client's glide and the server's agree tick for tick.
- **the container row's click coordinate was for the wrong GUI scale.** Auto GUI scale is 1 in a 640x360 window, so the chest's
  first slot is at 248,122, not 178,68.
- **left open**: `wind_charge` (this Paper build sends an empty knockback in `ClientboundExplodePacket` for every blast, so no
  client can be moved by it here), the client's sneak speed, the riptide *from rain alone* (the client's three packets are
  vanilla's and the server launches from water; this build does not count its own rain for a player's `isInWaterOrRain`, so
  the row stands the player in a pool), and the race on the first position after a join (below).

The first movement after a login can still be refused (`Tester moved too quickly!` on the accept-teleportation packet).
`handleAcceptTeleportPacket` runs the movement handler with the ack's own position, compared against `firstGood` (set from the
player at the start of every server tick): an ack that arrives before a tick has set that from the teleported body is measured
against (0,0,0), and a spawn a dozen blocks out trips the check. Vanilla answers the teleport from its own tick loop, Falcon
from the packet pump; deferring the ack to the tick would close it. **Not fixed** (not reproduced on demand); the harness
still fails a row that logs the line.
