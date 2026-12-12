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
  disagreement between two machines, and the server's log only has one half of it.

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
