# The anticheat test matrix

What this is: every action of the matrix, what the vanilla client sends for it, what Grim reads, what Falcon sends today (read
from the code, not remembered), and what makes the row pass. The rows themselves are in `run-matrix.ps1` (the `$allRows` table);
this file is the reasoning behind them. The harness, the server and the scripts are described in `README.md`.

The server-side facts here come from the 26.3 server that the Paper jar contains (`javap -c -p -constants -cp
server\versions\26.3\paper-26.3.jar ...` on `ServerGamePacketListenerImpl`, `PositionMoveRotation`, `Input`,
`ServerboundAcceptTeleportationPacket`). Grim's check names are from the Grim sources (`checks/impl/<group>/<name>.java`,
2.3.75-2168f82). Where the vanilla *client*'s own packet code was not read (no client jar on this PC), the row says so.

## How a row passes

1. The client ran and exited on its own (`--capture-after`), with exit code 0.
2. The server printed **no Grim alert for the player** in the lines the row produced
   (`<player> failed <check> (xN) ...`, the alert format in `plugins/GrimAC/config.yml` with `alerts.print-to-console: true`).
3. The server said nothing about the movement: no `moved wrongly!`, no `moved too quickly!`, no
   `multiplayer.disconnect.invalid_player_movement`, no `Flying is not enabled`, and the player was not kicked.
4. No chat validation failure, and the player's row in `/grim history` did not grow (a violation below the alert threshold is
   still written to Grim's data store, `database.enabled: true`; the default punishments only add the console `[alert]` at 100).
5. The row's own expectation (its `Expect` patterns and `Check`), for example "health is below 20" after the fall.

The client is Falcon at `build\Falcon.exe` (hidden: `--background`, `--mute`, `--capture`), the server is Paper 26.3 build 273
with GrimAC 2.3.75, `online-mode=false`, a superflat world whose grass is y=0.

## The rows

### join — join and stand still

- **Vanilla sends**: handshake and login, `login_acknowledged`, in configuration `client_information` and `minecraft:brand`,
  the known-packs answer, `finish_configuration` ack, then `chunk_batch_received` per batch, `player_loaded` once the world is
  on screen, and the keep-alive answers.
- **Grim reads**: the brand (`ClientBrand`, `misc`), the client information (view distance ≤ 32, 2–32), and the first tick:
  `BadPackets` for a packet before the login, `Timer` from the first movement.
- **Falcon sends**: the same, with brand `falcon` (`MultiplayerClient::handleLogin` case 2 sends `minecraft:brand` with
  "falcon"), the known-packs answer empty (`handleConfiguration` case 15), and movement only after `ServerboundPlayerLoadedPacket`
  (`GameSession::pumpRemote`: ready + the first teleport accepted). Its client information is `sendClientInformation`: view
  distance from the option (clamped 2–32), text filtering false, `allowListing`.
- **Passes when**: no alert of any kind, the client log says `join: in the world`, and the server log has no
  "packetevents ... invalid packet". This is the "Grim punishes nothing at login" check.

### walk — walk forward, then stop

- **Vanilla sends**: every tick while moving, one `ServerboundMovePlayerPacket.Pos` (one position packet per *client* tick is
  what the server enforces: `handleMovePlayer` kicks with `multiplayer.disconnect.invalid_player_movement` when
  `receivedPositionThisTick` is already set; the flag is reset by `client_tick_end`, not by the server's tick). A position is sent
  when the squared distance from the last sent one is `> 4.0E-8`, or when the 20-tick reminder came due. While only standing
  still, one position every 20 ticks.
- **Grim reads**: `Simulation` (`prediction`, the ported 1.8 movement engine), `OffsetHandler`, `Phase` (both also
  `prediction`), and `Timer` from the packet rate against wall time.
- **Falcon sends**: `MultiplayerClient::sendMovement` once per tick from `GameSession::sendRemoteTick`, after `Player::tick`:
  threshold `dx*dx+dy*dy+dz*dz > 4.0E-8 || positionReminder_ >= 20`, then `Pos` (30) or `PosRot` (31), `Rot` (32), `StatusOnly`
  (33) by what changed; flags byte bit 0 `onGround`, bit 1 `horizontalCollision` (the same two flags as
  `ServerboundMovePlayerPacket.packFlags`). `client_tick_end` (13) once per tick after the level's tick.
- **Passes when**: no alert; the client's x/z moved by more than ~4 blocks in the server's answer.

### sprint — sprint forward

- **Vanilla sends**: `player_command` (42) START_SPRINTING (action 1) when the sprint starts and STOP_SPRINTING (2) when it
  ends, the sprint bit in `player_input` (43), and the faster movement itself.
- **Grim reads**: `SprintA`–`SprintG` (the sprint state against the input and the movement), `NoSlow` (`movement`: the sprint
  speed against the ground and the input), `Simulation`.
- **Falcon sends**: `sendSprint` when `player_.sprinting` changes (`GameSession::sendRemoteTick`), `sendInput` when the 7-bit
  input byte changes, with bit 64 for sprint (`sampleInput` sets it from `key.sprint`, or the latched toggle-sprint).
- **Passes when**: no alert and the distance walked is larger than the walk row's.

### sneak — sneak forward

- **Vanilla sends**: the shift bit (32) in `player_input`; the pose itself is the server's (it sets the entity data). Sneaking
  movement is `NoSlow`'s 0.3 multiplier.
- **Grim reads**: `NoSlow`, `SprintA` (sneaking and sprinting at once is impossible), `Simulation`.
- **Falcon sends**: the shift bit from `sampleInput` (`key.sneak`, or the latched toggle-crouch) in the input packet; nothing
  else. The pose is local (`Player::updatePose`, `sneaking = pose == Crouching`) and the server makes its own from the input.
- **Passes when**: no alert and the player is slow: 7.5 blocks over the six seconds, which is vanilla's 1.295 a second, and
  nothing like the walk's 25.9. (One run measured 3.7 and another 5.5: the client loses ticks when the machine stalls — its
  per-frame limit is four ticks — so a distance measured while the server is also running is a floor, not a figure. The 7.5
  the row now reports came from a run where nothing else was loading the machine.)

### stop — walk, stop, stand for three seconds

- **Vanilla sends**: no movement packet at all until the 20-tick reminder, then one position; nothing else.
- **Grim reads**: `Timer`/`TimerLimit`/`NegativeTimer` (a client that keeps sending is fast, one that stops is idle),
  `BadPackets` for a position that repeats endlessly.
- **Falcon sends**: the reminder is `positionReminder_`, advanced in `sendMovement` and sent as a position when it reaches 20;
  after stopping, exactly one `Pos` every 20 ticks (and `client_tick_end` every tick). A stretch where the frame rate is under
  15 FPS drops ticks instead of catching up (`kMaxRemoteTicksPerFrame = 2` in `game_session_internal.hpp`), so Falcon is a
  *slow* client after a stall, never a fast one.
- **Passes when**: no alert.

### jump — jump while walking

- **Vanilla sends**: the jump bit (16) in `player_input`, and the position packets with `onGround` false in the air and true on
  landing (`ServerboundMovePlayerPacket` FLAG_ON_GROUND).
- **Grim reads**: `Simulation` (the 0.42 jump and the 0.08/0.098 gravity while the flag says in the air), `GroundSpoof`,
  `NoFall` (`groundspoof`: a client that claims the ground while falling).
- **Falcon sends**: the same flags from `player_.onGround` / `player_.horizontalCollision` after the ported tick. `onGround` is
  computed by the same collision walk as the game (`Player::move`), so the flags should be the game's, but nothing here has
  compared them tick for tick with a real client.
- **Passes when**: no alert. Watch `Simulation` in `/grim verbose` for an offset at the take-off and landing ticks.

### step — walk over a half-block step

- **Vanilla sends**: nothing special; the y of the position rises by up to 0.6 within one tick, and `horizontalCollision`
  stays false while a step is taken. A player's step height is 0.6 of a block, so a **whole** block is a wall that has to be
  jumped: the row puts slabs down for that reason (with stone there instead, both a vanilla client and Falcon stop at z 1.7,
  which phase 2 measured before changing the row).
- **Grim reads**: `Simulation` (the 0.6 step-up is part of the tick), `GroundSpoof` if the ground is claimed early.
- **Falcon sends**: `Player::move`'s step-up (the same 0.6 as the game, ported with floats); the slab at 0,1,2 and 0,1,3 is
  put there by the harness while the player walks.
- **Passes when**: no alert and the player is past the slabs and back at the ground's height afterwards (measured: 22.3 blocks
  on at y 1).

### fall — fall eight blocks and land

- **Vanilla sends**: position packets only; the fall distance is not in any packet. The server works it out from the y delta
  (`ServerGamePacketListenerImpl.handlePlayerPositionChange`) and Grim does the same.
- **Grim reads**: `Simulation` (gravity and the landing), `NoFall` (a client that claims `onGround` while still falling),
  `GroundSpoof`.
- **Falcon sends**: `Pos` per tick from its own integrated fall (`player_.tick` → `aiStep`), so if Falcon's gravity or its
  `onGround` is off by a tick the server/Grim sees it in the y values. The fall damage itself is the server's; the client only
  sees `set_health`.
- **Passes when**: no alert and `Health` in `/data get entity` is below 20 (five damage for eight blocks in a superflat world).

### teleport — the server teleports the player while walking

- **Vanilla sends**: on `player_position` (73: id, x, y, z, dx, dy, dz, yaw, pitch, relative bit set) the client applies the
  change (`PositionMoveRotation.calculateAbsolute`: the parts in the relative set are added to what the player has, and the
  pitch is **clamped to [-90, 90] whatever the flags**), then answers `accept_teleportation` (0) with the teleport's id **and
  its position after applying it** (26.3's packet has id, x, y, z, yRot, xRot). The server checks that answer in
  `handleAcceptTeleportPacket` and runs it through the movement check, so the ack's position is a movement packet in effect.
  It also compares the id with `awaitingTeleport`, and **kicks** (`invalid_player_movement`) if the id matches but the ack's
  position is NaN/inf or there was no pending position.
- **Grim reads**: `Simulation`/`OffsetHandler` around the teleport (`SetbackBlocker` in `movement` decides what is ignored
  after a setback), and `BadPackets` for an ack that is not the one asked for.
- **Falcon sends**: `MultiplayerClient::handlePlay` case 73 calls `h.teleport` (which adds the relative parts in
  `GameSession::connectRemote`), then reads `h.self()` and sends `ack` (0) with id and the position/yaw/pitch, then sets
  `last_` and `positionReminder_ = 0`. **Two differences from the game found by reading this**: an *absolute* pitch is not
  clamped (`player_.pitch = player_.pitchO = pitch`, while `calculateAbsolute` clamps), and the `ROTATE_DELTA` relative flag
  (bit 8 in `Relative`'s order, which also rotates the velocity delta) is not read at all.
  The rotation-only packet (74) is handled with the clamp, and answered with a `Rot` packet back, as the game does.
- **Passes when**: no alert and the player's `Pos` in the answer is near 60,60 (the teleport landed). The interesting failure
  is a `Simulation`/`OffsetHandler` alert at the teleport tick, or a correction (a second `player_position`) shortly after.

### pearl — throw an ender pearl

- **Vanilla sends**: `use_item` (67: hand, sequence, yaw, pitch) on the press and `player_action` RELEASE_USE_ITEM (41,
  action 5) on the release. The pearl is the server's entity; when it lands the server teleports the player with
  `player_position` and the client acks as above.
- **Grim reads**: `Post`/`TransactionOrder` (`misc`) and `PacketOrder*` for use and release, `Simulation` for the teleport
  that follows (it is a setback-like jump, not movement), `BadPackets` for the sequence numbers.
- **Falcon sends**: `GameSession::interact` → `remote_->sendUseItem(player_.yaw, player_.pitch, offHand)` once per press
  (`usingRemote_` latch) and `sendAction(5)` on release; the pearl's flight is drawn from the server's entity and its position
  corrections, the teleport is handled as the teleport row. The item is put in slot 0 by the harness (`/item replace entity`),
  not by `--give`, so nothing creative-ish happens.
- **Passes when**: no alert and the player moved (x or z more than 3).

### wind charge — a wind charge aimed down

- **Vanilla sends**: use_item + RELEASE_USE_ITEM like the pearl; then nothing: the burst is the server's, and the velocity it
  gives the player comes back as `set_entity_motion` (103).
- **Grim reads**: `KnockbackHandler` and `ExplosionHandler` (`velocity`: the client must follow the velocity it was given,
  within the tolerance), then `Simulation`/`NoFall` as the player falls.
- **Falcon sends**: the same use packets; `h.velocity` puts vx/vy/vz on the player from 103 and the client integrates them.
  Nothing is sent back for the velocity itself; the movement packets carry its consequences.
- **Passes when**: no alert and the player's y is above 1.5 (the wind jump happened). `KnockbackHandler` alerts are the ones
  to look for: they mean Falcon's y did not follow the server's velocity.
- **Phase 2: this row fails, and it is the lab, not the client.** The throw does reach the server (its sound
  `entity.wind_charge.throw` comes back and a `ClientboundExplodePacket` follows within 0.1 s), and the body does not move by
  one millimetre. The reason is in the packet: its `playerKnockback` optional is **empty**, which is what the game knocks a
  player back with (`ClientPacketListener.handleExplosion` sets that vector as the velocity). Read from the bytes: the wind
  charge's, a TNT's and a creeper's explosion all arrive with the optional empty on this Paper build, and TNT two blocks from
  the player neither moved nor hurt it. So no client can be pushed by an explosion here. The client's own path for a velocity
  the server does send is the **damage** row (a zombie's hit throws the body 0.6 of a block up and sideways), and what it does
  with this packet is unit-tested in `falcon_net_tests` (`readExplodeKnockback`: a real packet with the optional absent, and one
  built with it present). What is *not* verified is a real server that fills it in: on one, the client now sets the velocity
  the packet carries (`multiplayer_client.cpp` case 36).

### chat — type a chat line

- **Vanilla sends**: `chat` (9: message, timestamp, salt, signature, last-seen update) once the chat session is known, or the
  same without a signature when it is not; the server answers with player chat; `chat_ack` (6) every 64 signed messages.
- **Grim reads**: `ChatA`–`ChatD` (rate and content), and the server itself fails ("chat validation failed") when a signed
  message does not validate.
- **Falcon sends**: `sendChat` (9) with a signature when `chatSessionSent_ && haveChatKeys_` (session update 10 is sent once
  the play phase begins), otherwise the unsigned fields; `lastSeen_` is the game's tracker and `chat_ack` (6) goes out past
  the threshold. The harness opens the chat (T = 84), types, and presses Enter (257).
- **Passes when**: the server log shows `Tester: hello falcon` (or `<Tester>`) and no validation failure.

### place_break — place a block and break it

- **Vanilla sends**: `use_item_on` (66: hand, block pos, face, cursor x/y/z as floats, inside-block flag, world-border flag,
  sequence) and `player_action` (41) START_DESTROY_BLOCK (0) / STOP_DESTROY_BLOCK (2) with a sequence that goes up with every
  action, plus `punch` (46, a swing) around them. The server acknowledges block changes (`block_changed_ack`) and resends the
  blocks the client got wrong.
- **Grim reads**: `scaffolding` (`PositionPlace`, `RotationPlace`, `FarPlace`, `InvalidPlaceFace`), `breaking` (`FastBreak`,
  `InvalidBreak`, `PositionBreakA/B`, `NoSwingBreak`, `RotationBreak`), `MultiActions*` if two actions land in one tick.
- **Falcon sends**: `sendUseItemOn` (66) and `sendDig` (41, actions 0/1/2) from `GameSession::digSurvival`/`interact`, each with
  `++sequence_`, and `sendSwing` (46) on the swing. The click's cursor coordinates are the eye ray's hit point relative to the
  block (floats), as the game's `BlockHitResult`.
- **Passes when**: no alert (the harness aims down with `/rotate` before the clicks, so the block under the player is hit).

### inventory — open and close the inventory

- **Vanilla sends**: nothing at all for opening the player's own inventory; clicks are `container_click` (18: container id 0,
  state id, slot, button, click type, changed slots and the carried stack as `HashedStack`s) and closing sends
  `container_close` (19).
- **Grim reads**: `PacketOrderA`–`PacketOrderP` (a click before the menu is open, a state id from the future), `BadPackets` for
  the slot numbers. The server logs `Player {} interacted with invalid menu {}` at debug level when it disagrees and resends
  the menu; it does not kick.
- **Falcon sends**: nothing for opening/closing the player's menu except the click (`inventoryMenu_->onClicked` →
  `sendContainerClick(0, ...)`) and `sendContainerClose(0)` on close. Its `HashedStack` has **no component hashes**
  (`writeHashedStack` writes 0 added and 0 removed components), which is legal but lets a click on a stack with components be
  answered with a resync.
- **Passes when**: no alert and no "interacted with invalid menu" in the row's server lines.

### mace — fall onto a zombie with a mace (optional)

- **Vanilla sends**: `attack` (1) on the click, and the position while falling. The smash's damage is the server's.
- **Grim reads**: `combat` (`Reach`, `Hitboxes`), `Simulation` (the fall and the sudden stop), `MultiActions*` for a second
  action in the same tick.
- **Falcon sends**: `sendAttack` (1) once per click (`entityUnderCrosshair` decides the target from its own box test), `punch`
  (46) for the swing. The mace's smash sound/first-person effect is local (`game_session_blocks.cpp`), not a packet.
- **The row** (phase 2): a NoAI zombie is put at 0,1,2, the player is teleported to 0,5,2 looking straight down, and the click
  comes half a second later, when it has fallen two and a half blocks: the crosshair is on the zombie's head, the distance is
  two blocks (the reach is three) and the fall is more than the 1.5 a smash needs.
- **Passes when**: no alert and the server's zombie is gone or under half health (measured: the smash killed it).

### elytra — glide from 60 blocks up (optional)

- **Vanilla sends**: `player_command` START_FALL_FLYING (42, action 6) when the wings open in the air, then the gliding
  position each tick.
- **Grim reads**: `elytra` (`ElytraA`–`ElytraI`: the glide is a simulation of its own), `Simulation` for the first ticks,
  `NoSlow`.
- **Falcon sends**: `sendFallFlying` in the tick `player_.startedGliding` is set (`player_movement.cpp`: a second jump in the
  air with an elytra on), then the position from its own glide (`player.cpp`: the `fallFlying` branch of `aiStep`)
- **The row** (phase 3): the elytra goes on the chest slot at 5 s, the player is teleported to y 60 at 6, and the jump taps
  come at 6.3 and 6.6, while it is well inside the fall: a fall from 40 blocks is over in 0.7 s, so the phase 2 row's taps
  (6.4 at y 40, which is also only 0.7 s) landed after the landing and opened nothing.
- **Passes when**: `player_command` START_FALL_FLYING goes out (`sent 42`), the server's own `Pos` two seconds after the taps
  is still high in the air (a free fall from 60 is on the ground in 1.2 s; the glide is still at 20 blocks and more), the
  player is alive, and no alert. The server's glide is its own simulation of the wings (`LivingEntity.travelFallFlying`), so a
  high y is the server having accepted the wings, not a client claim.
- **Phase 3 result: the row passes** — see the table at the end. `FALCON_GLIDE_LOG=1` (`glide: jump not taken: ... glider 1`)
  and the net log's `glide 1` show the wings opening in the client's tick, and the server's y follows the same slow descent as
  the client's (the two simulations agree tick for tick, which is why no `player_position` correction follows). The phase 2
  "the body keeps free-falling" reading was the *fall from 40* before the wings could open.

### riptide — riptide a trident in the rain (optional)

- **Vanilla sends**: `use_item` (67) on the press and `player_action` RELEASE_USE_ITEM (41, **action 6 in 26.3**) when the
  button is let go; the launch (`startAutoSpinAttack`) is the server's, from `TridentItem.releaseUsing`, and it needs the
  player to be in water or rain at *both* ends.
- **Grim reads**: `KnockbackHandler`/`ExplosionHandler` (`velocity`), then `Simulation`/`Elytra` if the trident launches into a
  glide.
- **Falcon sends**: `use_item` and the release, then the velocity as in the wind charge row; the riptide's spin is local.
- **Passes when**: no alert and the player moved. Rain is set with `/weather rain 9999` because a superflat world has no water.
- **Phase 3 result: the row passes, and the client was the cause twice over**:
  - **the release was the wrong action number.** 26.3 inserted `CHANGE_DESTROY_DIRECTION` second in
    `ServerboundPlayerActionPacket.Action` (and `STAB` last), so every action after `START_DESTROY_BLOCK` moved up one:
    Falcon's `5` (the number the versions before it use for "release") is `DROP_ITEM` in 26.3, and its `2` (finish a dig) is
    `ABORT_DESTROY_BLOCK`. A riptide trident's use was therefore ended by *dropping the trident*, which the server then
    released (that is why the row once launched when the player stood in water: the drop released it). Falcon now names every
    action after the 26.3 enum (`net::kAction...` in `multiplayer_client.hpp`) and sends 6 for the release; the same fix is
    what makes a dug block finish (`kActionStopDestroy`, the `place_break` row).
  - **the item's use went out before the block's click** (see the container row): the click on the ground in front of the
    player was sent as `use_item` first, which started the trident's use, and the `use_item_on` that followed a quarter of a
    second later stopped it again (`ServerPlayerGameMode.useItemOn` → `stopUsingItem`). The use now goes out after the block
    click, as `Minecraft.startUseItem` sends it, and the trident's use survives to its release.
  - The evidence is the server's own launch: `data get entity Tester Pos` three seconds after the release reads a position
    several blocks away (the row's check), with no Grim alert and no growth of the history.

### boat — board a boat and paddle (optional)

- **Vanilla sends**: `paddle_boat` (35: two booleans) while a paddle is in the water and the rider's `Rot` (32) every tick —
  the rider's *position* is the vehicle's and is never sent. The boat's own movement is the **server's** (it sends
  `move_vehicle`, 58), and whether the client also sends `move_vehicle` (34) for a boat is the question this row answers.
- **Grim reads**: `vehicle` (`VehicleA`–`VehicleF`), `VehicleTimer`, `Simulation` with the player as a passenger
  (`ServerGamePacketListenerImpl.handlePlayerPositionChange` ignores a passenger's position and forces the player to its
  current one, so nothing the client says about a rider's position matters).
- **Falcon sends**: `GameSession::tickRiding` simulates the boat itself (`BoatBody::tick`, a port of `AbstractBoat`) and sends
  `sendMoveVehicle` (34) **every tick while steering**, plus `sendPaddleBoat` (35); `MultiplayerClient::handlePlay` case 58
  (`h.moveVehicle`, the server's own boat position) also answers with `sendMoveVehicle` of its own. That is more than the
  vanilla client is believed to send (vanilla: server-authoritative boat, client sends paddle + rot); if Grim's Vehicle checks
  see the client claiming a boat position the server disagrees with, they will flag. **This is the row most likely to fail.**
- **Passes when**: no alert and the boat's and the player's positions both moved in the answer.

### minecart — ride a minecart on a rail (optional)

- **Vanilla sends**: as a passenger: `Rot` every tick, no position, no move_vehicle (the cart has no controls).
- **Grim reads**: `VehicleTimer`, `Simulation` with a passenger; `BadPacketsQ`/`Y` for a passenger that sends movement.
- **Falcon sends**: the same `Rot`-only path (`sendRemoteTick(input, riding = true, nullptr)`).
- **The row** (phase 2): the rails are laid from z 2 to z 8, clear of where the player stands (a rail under the player's own feet
  pushes it about, which is not a ride), the cart is at 0,1,3 and the player boards it with a right click.
- **Passes when**: no alert and the passenger's place is the cart's: both positions the same place (measured: the player and
  the cart both at 0.5, 3.5).

### damage — a zombie hits the player (knockback) (optional)

- **Vanilla sends**: nothing for being hit; the knockback comes back as `set_entity_motion` (103) and the client's own
  movement shows its effect.
- **Grim reads**: `KnockbackHandler` (the client must take the velocity it was given), `Simulation`, `NoFall`.
- **Falcon sends**: `h.velocity` sets the player's velocity from 103; the movement packets then carry the result. The hurt
  animation and the view tilt are local (`h.health` compares the new health with the old).
- **The row** (phase 2): the health is read at 12 s, six seconds into the fight — a normal-difficulty zombie kills an unarmoured
  player in about twenty, and the row used to read a corpse (health 0) and call it a failure.
- **Passes when**: no alert, the health below 20 and above 0 (measured: 8.3), and the body has been thrown: the knockback of
  one hit takes it 0.6 of a block up and a third of a block sideways (seen in `FALCON_NET_LOG`).

### container — open a chest and move an item (optional)

- **Vanilla sends**: `container_click` (18) with the **open container's** id and state id, the changed slots and the carried
  stack as `HashedStack`s; `container_close` (19) when the window closes.
- **Grim reads**: `PacketOrderA`–`P` for a click outside an open window, a state id that is not the menu's, or a slot that does
  not exist; the server resends the menu and logs at debug.
- **Falcon sends**: `h.openContainer` makes a `RemoteMenu`, and its clicks go out through `sendContainerClick(id, ...)` with the
  last state id the server sent for that container (`containerStates_`); the hashed stacks have no component hashes, as in the
  inventory row. A window Falcon cannot show is closed at once (`sendContainerClose`).
- **The row** (phase 2): the click is at **178,68** — the chest window's first slot in a 640x360 window at GUI scale 2 (the
  window is 352x332 at 144,14 and a slot is 18 pixels from its top left). It used to click at 320,200, the middle of the
  window, which is the player's own inventory: the diamond never left the chest and the row never proved anything.
- **Passes when**: no alert, no "invalid menu", and the server's own chest no longer holds the slot the diamond was in (read
  with `data get block 0 1 2 Items` while the player stands there: a block's data can only be asked for while its chunk is
  loaded).
- **Phase 3 result: the row passes, and the cause was the order of the two use packets.** `GameSession::interact` sent
  `use_item` (67) for the right click *first* and set the use cooldown with it; the block's own click (`use_item_on`, 66) came
  after, behind that cooldown, and with a 0.3 s press it never went out at all (`FALCON_SENT_LOG=1` showed no 66 in the whole
  row). The chest therefore never opened on the server and the click at 178,68 hit the game, not a menu. It is now
  `Minecraft.startUseItem`'s order: a block under the crosshair takes the click first (`use_item_on`), and the item's use
  follows only when the block does not answer. The same reversal is what the riptide row needed.

### creative_fly — double-tap jump and fly (optional)

- **Vanilla sends**: `player_abilities` (the `ServerboundPlayerAbilitiesPacket`, flying bit) on the toggle, and then movement
  with the flying speed.
- **Grim reads**: `FlightA` (`flight`), `Simulation` against the server's abilities, and the server itself kicks a player that
  flies without the ability ("Flying is not enabled", `tickPlayer` / `getMaximumFlyingTicks`).
- **Falcon sends**: `sendAbilities` whenever the local flying state changes (id 40, one byte, bit 2), in the tick's order
  (keys, sprint, abilities, then movement).
- **Passes when**: the server's own copy of the player's abilities says `flying: 1b` and the y went up (measured: flying on the
  server at y 25.3, after the double tap at 10 s and a held jump). The check used to look for `flying:1b` without the space the
  NBT printer writes, so it read a flying player as "no player_abilities packet" — that was the row's own bug, not the client's.

## What phase 1 changed in the client, and which row shows it

Found by running the matrix, not by reading it (the lab's own two mistakes are in `README.md`):

1. **The body was not ticked until the terrain was on screen.** `GameSession::update` returned before `tickPlayer` while the
   loading screen was up, and `sendRemoteTick` sent nothing until `player_loaded`. A player the server put in the air (a logout
   in mid-air, a teleport up) was therefore a body hanging still for as long as the load took, and the server kicks that after 80
   ticks off the ground (`getMaximumFlyingTicks`; "Flying is not enabled"). The body is now ticked and its position sent from the
   login teleport on, as the game's own client does; the server ignores movement until the load ack, and the fall is done by then.
   Row: **join** with `allow-flight=false` (a fresh join lands at y = 1 with no kick; a join at y = 9 falls and lands).
2. **The chunk stream stalls after the one chunk the player stands in** (open). The server sends `level_chunk_with_light` for the
   player's own chunk and then nothing: no `chunk_batch_start`, no more chunks, for as long as the client is on and whatever the
   client does, so the client never holds more than one chunk, the loading screen waits out its 30 s
   (`LevelLoadTracker.CLIENT_WAIT_TIMEOUT_MS`) in every multiplayer row, and `player_loaded` is never sent. Tried and no help:
   sending the play phase's `ServerboundClientInformationPacket` (id 14, now sent right after the login packet);
   `view-distance=10` on the server; the same without GrimAC loaded. One scratch build also sent `player_loaded` from the first
   tick, which does make the server take the client's movement at once (it counts for `hasClientLoaded`) but still sends only one
   chunk. What that means for the rows: the server takes movement from its own 3-second load timeout, so the movement rows do
   move the player on the server, but the client's own world is one chunk wide, so its body walks out of it and falls.
3. **No `ServerboundPlayerAbilitiesPacket`.** Every change of the local flying state now sends one (id 40, one byte, bit 2), and the
   server's own abilities packet does not bounce back as an echo. Row: **creative_fly** ("the server does not have the player
   flying" was the failure it proved, `abilities {..., flying:1b, ...}` is the pass).
4. **The teleport was not `PositionMoveRotation.calculateAbsolute`.** The absolute pitch was not clamped, `Relative.ROTATE_DELTA`
   (bit 256) was not read, and the motion the packet carries is only a delta where its bit says so. All three now follow the
   server's own rule (`net::resolveTeleport`, unit-tested in `falcon_net_tests`). Row: **teleport** (the ack and the movement
   after it), and the maths by test.
5. **The sprint bit of `player_input` followed the toggle latch, not the sprint.** In toggle-sprint the key can be latched on
   while the player has stopped, and the two disagree for as long as that lasts (Grim compares the input with the sprint state).
   The bit is `player_.sprinting` now. Row: **sprint**.
6. **The server's `move_vehicle` was echoed back.** The client answered the server's own vehicle position with a `move_vehicle` of
   its own, a second one in the same tick as the one the tick sends. It answers with nothing now. Row: **boat**.
7. **A stall on a server dropped ticks.** `kMaxRemoteTicksPerFrame` was 2 where the game's own limit is 10, so after a slow frame
   the client ran slower than the server (a pearl or a knockback then lands wrong and is corrected). It catches up like the game
   now; every tick still ends with `client_tick_end`, which is what the server's one-position-a-tick count is reset by. Row:
   **stop** (an idle client is still idle; the catch-up is not a burst of position packets within one server tick).

What was **not** changed, and why:

- **`HashedStack` still carries no component hashes** (`writeHashedStack`): it sends the item, the count, and zero added and zero
  removed components. That is legal, but a click on a stack with components (damage, an enchantment, a custom name) cannot be
  validated by the server, which answers with a resync of the slot. Vanilla sends the real hashes, which are a 32-bit hash of each
  component's encoded form; writing those means carrying the component registry and its hash order. The cost of not doing it is a
  resync, not a flag. Rows: **inventory**, **container** (both pass without it).
- **The 30 s read timeout** (`MultiplayerClient::pump`) is the same 30 s the game's own connection uses, and a server's keep-alive
  is 15 s, so a healthy connection never reaches it. Left alone.
- **`sendRotation` for the rotation-only packet (74)** still goes out as the packet is read, not at the tick. It carries no
  position, so the server's one-position-a-tick kick cannot fire from it, and nothing in Grim reads it as a timer.
- **The rider's seat** is worked out from the vehicle's *server* position plus the passenger attachment point (the game's own
  `Entity.positionRider`), not from a local table of the server's seat.



These are from reading `src/net/multiplayer_client.cpp`, `src/game/game_session_remote.cpp`, `src/game/game_session_player.cpp`
and `src/world/player.cpp` in this phase; none of them has been run against the server yet (the client was owned by another
agent). Ordered by how likely each is to cost an alert on a real server.

1. **A creative-mode flight with no `player_abilities` packet** (`Player::toggleFlying`; no sender in `src/net`). The server
   does not know the player flies: "Flying is not enabled" kick, or `FlightA`. Definite difference, will be visible in the
   `creative_fly` row.
2. **Boat movement is sent by the client.** `GameSession::tickRiding` runs `BoatBody::tick` locally and sends
   `move_vehicle` (34) every tick while steering (and again from the server's own `move_vehicle` handler). If vanilla sends no
   `move_vehicle` for a boat (the boat is server-side), every tick is a claim Grim's `Vehicle*` checks compare with the server's
   motion. Also `MultiplayerClient::handlePlay` case 58 echoes the server's position back as a client `move_vehicle`, which can
   only add another packet per correction.
3. **The absolute pitch of a teleport is not clamped.** `handlePlay` case 73 → `h.teleport` sets `player_.pitch = pitch` for an
   absolute teleport; `PositionMoveRotation.calculateAbsolute` clamps to `[-90, 90]` whatever the flags (the rotation-only
   packet 74 *is* clamped). A `/tp` with a pitch beyond the range, or a plugin's teleport, leaves Falcon looking past straight
   up/down, and the ack reports that pitch back. Grim's `AimModulo360` and the server's own movement handling read it.
4. **The `ROTATE_DELTA` relative flag is not implemented.** `h.teleport` reads bits 1–128 (positions, angles, velocity) but
   `Relative` also has `ROTATE_DELTA`, which rotates the *velocity* by the angle the teleport changed (`calculateAbsolute`).
   A teleport that both moves and turns the player will give Falcon a velocity in the wrong direction.
5. **The teleport is applied at once, in the packet pump, not at the start of the next tick.** Vanilla queues the position
   (`ClientPacketListener`'s pending teleport) and applies it in the player's tick, so its ack and its first movement after it
   are in tick order. Falcon's ack goes out the moment the packet is read, before the tick; the server accepts that (the ack
   is not a tick packet), but the *next* movement packet of the same frame is computed from the new position without the tick
   having run the collision pass, so a teleport into a wall differs from the game by a tick of collision resolution.
6. **The tick rate falls below 20 after a slow frame.** `tickPlayer` uses `kMaxRemoteTicksPerFrame = 2` and throws the rest of
   the accumulator away, so under ~15 FPS the client runs slower than the server. Grim's Timer only flags *fast* clients, so
   this is not a ban, but a pearl, a knockback or a wind charge lands in the wrong place locally, and the correction that
   follows is an extra `player_position`. The vanilla client never drops ticks (it catches up, up to its 10-tick limit).
7. **The rider's position is a local table.** `MultiplayerClient::tickPlayers` puts a passenger on `kMountSeats` /
   `BoatBody::seat` and subtracts 0.6 itself, where the game takes the passenger's position from the server. While riding
   nothing but `Rot` is sent, so Grim cannot see it — but the camera and every local prediction of where the player will
   dismount are Falcon's own.
8. **`HashedStack` without component hashes** (`writeHashedStack`): legal on the wire, but a click on a stack with components
   (damage, enchantments, a custom name) cannot be validated by the server and is answered with a resync, which a server with a
   packet-order check may log. Vanilla sends the real hashes.
9. **`sendSprint` sends the command but the input byte is separate.** Vanilla couples them in the same tick; Falcon sends
   `sprint` when `player_.sprinting` changed and `input` when the input byte changed, and both before the movement, so the
   order is right — but in toggle-sprint mode `input.sprint` follows the latch while `player_.sprinting` can stay true with the
   latch off, which is the state Grim's `SprintB` looks at.
10. **`sendRotation` from the rotation-only packet (74) goes out immediately**, outside the tick and outside `client_tick_end`.
    It carries no position, so the server's `receivedPositionThisTick` kick cannot fire from it; but it is a movement packet
    the vanilla client may instead send at the end of its tick, and a very fast sequence of `/rotate` commands could produce
    more than one `Rot` between two tick ends. Nothing in Grim clearly flags this; keep it in mind for the `Aim`/`Timer` rows.
11. **The 30-second read timeout is Falcon's own** (`MultiplayerClient::pump`), shorter than the server's keep-alive of 30 s in
    paper-global defaults; a client frozen for 30 s leaves the server rather than being kicked. Fine for a test, a difference
    for a player (vanilla waits longer).
12. **The brand is `falcon`**, which is not in Grim's ignored list: `ClientBrand` tells operators, it does not punish. A server
    plugin that blacklists unknown brands would; note it, do not "fix" it to say vanilla.

What the reading did **not** find a difference in: the movement threshold (`> 4.0E-8`), the 20-tick reminder, the flags byte
(`onGround` 1, `horizontalCollision` 2), the input byte's bits (1/2/4/8/16/32/64, the game's `Input` flags), the ack's fields
(id, x, y, z, yRot, xRot), the use/release packet pair, the sprint command's action numbers, and the order of the packets
inside a tick (input, sprint, held slot, fall flying, movement, then `client_tick_end`).

## Phase 2: the rows as they stand (2026-12-12, client 1.4.5 + the fixes below)

Measured with `run-matrix.ps1 -IncludeOptional` against Paper 26.3 + Grim 2.3.75, every row from a clean world with a live
player whose keys work: **20 of 22 rows, 0 Grim alerts, and no growth of `/grim history`** (one alert in one row in the first
run of this phase, Grim's `Post`, which is the client bug fixed below). This table is the run of 18:25 and the re-runs that
followed it; every "proved" is what the server itself answered.

| row | result | what proved it |
|---|---|---|
| join | PASS | `join: in the world`, 128–139 chunks, no alert; the body is ticked from the login teleport (a join in mid-air falls and lands) |
| walk | PASS | the server's copy walked 24.9 blocks in six seconds (25.9 is the game's own walking speed) |
| sprint | PASS | 29.2 blocks in the last five seconds, where walking is 21.6 |
| sneak | PASS | 7.5 blocks in the six seconds, which is vanilla's 1.295 a second (earlier runs read 3.7 and 5.5: a stalled frame makes the client lose ticks, and a distance measured with the server also running is a floor) |
| stop | PASS | walked 17 blocks in four seconds and stood there for five more |
| jump | PASS | read at the peak: the server's y is 1.75 with the feet' 1.0 |
| step | PASS (a slab, not a whole block) | 25.9 blocks on, over the slab, back at y 1 |
| fall | PASS | health 15.83 half a second after landing — five damage for eight blocks; the old 19.5 was natural regeneration over the eleven seconds the probe waited |
| teleport | PASS | ended at 51.55, 60.5 after `tp Tester 60 1 60 90 0` (the ack landed; the walk after it goes wherever the client's yaw is) |
| pearl | PASS | thrown and the player teleported to 16.5, 6.2 |
| wind_charge | FAIL (the lab, not the client) | the throw reaches the server (its sound comes back and the explode packet follows), and the packet's player knockback is **empty** — for a wind charge, TNT and a creeper alike on this build — so no client can be moved. See the row's section |
| chat | PASS | the server's log line `[Not Secure] <Tester> hello falcon`, no validation failure |
| place_break | PASS (dirt, not stone) | the block is there at the probe and gone after the break (`execute if block 0 1 2 minecraft:dirt` / `...air`), with no `Post` alert. It also needed the `player_action` fix below: "the dig is done" was sent as 26.3's `ABORT_DESTROY_BLOCK`, so the server only ever reset the progress and the block stayed. Dirt, not stone: a bare hand needs 7.5 s for stone and the row only digs for three. One run in phase 2 had the server log `moved too quickly!` before the row began, which leaves the server's copy of the player at the spawn and the place is then refused as out of reach: see the open list |
| inventory | PASS | no alert and no "interacted with invalid menu" |
| mace | PASS | the smash killed the server's zombie |
| elytra | PASS (phase 3) | `sent 42` START_FALL_FLYING, and the server's own body is at y 38 two and a half seconds after a teleport to 60 (a free fall is on the ground in 1.3 s). The row was retimed: the fall from 40 is over in 0.7 s, so the old taps opened nothing |
| riptide | PASS (phase 3) | the client sends `use_item_on`, `use_item` and `player_action` 6 (release); the server's launch carries the player from 0.5, 0.5 to 0.5, 2.7. The row sets rain *and* stands the player in a pool: this Paper build does not count the rain for a player's `isInWaterOrRain` (a blaze does take its damage), see the row |
| boat | PASS | the boat and its rider both went to 0.5, 14.5 |
| minecart | PASS | riding: the player and the cart are both at 0.5, 3.5 |
| damage | PASS | health 5.3 six seconds into the fight, and the body is thrown by each hit (net log: 0.6 of a block up) |
| container | PASS (phase 3) | `container 1 state 1 slot 0 button 0 mode 0, 1 changed` and the server's own chest is empty afterwards. The click had to move: at this window's GUI scale (auto = 1 in a 640x360 window) the chest's first slot is at 248,122, not 178,68 |
| creative_fly | PASS | the server's abilities say `flying: 1b` and the player is at y 25.1 (the two taps have to be inside the seven-tick window: at 10.0 and 10.2 s) |

The phase-3 run (2026-12-13 01:54, the phase-3 build — HEAD plus the six files this pass touched, built in a separate
worktree because the main tree was mid-edit elsewhere): pearl, place_break, inventory, mace, elytra, riptide,
container and creative_fly all pass, 8 of 9 rows, no Grim alert and no growth of `/grim history`; `wind_charge` is the one that
cannot be moved here (the lab's server sends an empty knockback). The same tree ran `cmake --build --preset check`: 15 of 15.

What the phase changed in the client, each proven by a row:

1. **The clicks went out after the tick's movement packet.** `GameSession::update` ran `interact` after `tickPlayer`, so a dig,
   a use, an attack or a block placement of a tick followed that tick's position packet. `Minecraft.tick` sends the keys and
   clicks first and ticks the world after, and Grim's `Post` check is that rule exactly: `place_break` was flagged
   `Post (x20) player digging` in the first run of this phase. `interact` now runs before the tick. Row: **place_break**.
2. **A `--key CODE@SECONDS` tap was invisible to the game.** It pressed and released inside one frame, and the gameplay keys are
   polled once a tick, so the jump row, the elytra's taps and creative flight's double tap did nothing at all. A tap now holds
   the key until the next frame. Rows: **jump**, **elytra**, **creative_fly**.
3. **No `ClientboundExplodePacket` handler.** The game knocks a player out of a blast with the velocity that packet carries and
   with nothing else (`ClientPacketListener.handleExplosion`), so without it no explosion can move the body. The client now
   reads the knockback (`readExplodeKnockback`, unit-tested in `falcon_net_tests` with a real lab packet whose optional is
   empty and one built with it present) and sets the velocity. Row: **wind_charge** (which still fails: this server sends none).

What phase 3 changed in the client (2026-12-13), each proven by a row:

1. **The `player_action` actions were numbered as the versions before 26.3.** 26.3 inserted `CHANGE_DESTROY_DIRECTION` second
   in `ServerboundPlayerActionPacket.Action` and `STAB` last, so everything after `START_DESTROY_BLOCK` moved up one. Falcon
   sent 2 for "the dig is done" (26.3: `ABORT_DESTROY_BLOCK`) and 5 for "let go of the use" (26.3: `DROP_ITEM`). Rows:
   **place_break** (the block never finished breaking on the server) and **riptide** (the release dropped the trident instead
   of ending its use). The actions are named after the 26.3 enum now (`net::kAction*`).
2. **The item's use went out before the block's click.** A right click sent `use_item` first and set the use cooldown with it;
   the block's own `use_item_on` then came after the cooldown and a 0.3 s press was over before it was sent. A chest never
   opened (**container**) and a riptide trident's use was started and then stopped by the click that followed it
   (**riptide**). The order is `Minecraft.startUseItem`'s now: the block under the crosshair takes the click, and the item's
   use is what the press falls back to when the block does not answer.
3. **The elytra row's timing, not the glide.** A fall from 40 blocks is over in 0.7 s, so the phase-2 taps (at 6.4 and 6.9 s)
   landed on the ground and opened nothing; the "free-fall" motion in those logs was the fall itself. The row teleports to 60
   and taps inside the fall, and the proof is the server's own y. No client change was needed: the client's glide and the
   server's agree tick for tick.
4. **The container click's coordinate.** At this window's GUI scale (auto picks 1 for 640x360) the chest's first slot is at
   248,122, not 178,68 (which is right at scale 2). The client logs `container window ... in a NxM gui` at every open for
   exactly this reason.

The lab's own blindnesses, found in phase 2 and fixed in `run-matrix.ps1`:

- **the world kept what the rows did to it.** Mobs spawn on a superflat world's surface at night, and a zombie a `damage` row
  summoned went on to kill the `container` row's player (whose chest then read "That position is not loaded" and whose row
  "passed" with nothing in it); the stone a `place_break` row placed is a wall the walk rows behind it stop at. Every row now
  sends `time set day`, `kill @e[type=!player]` and `fill -8 1 -8 8 4 8 air` a second and a half in — *after* the client joins,
  because the spawn chunks are not loaded while nobody is in the world.
- **the probe read the server three seconds before the capture.** That is a lifetime after a 0.7 s jump, and after the fall's
  damage (regeneration had already put 4.5 HP back). Rows can set `ProbeAt`.
- **"Grim said nothing" was the whole pass condition.** Every row now has a `Check` the server's own answer has to satisfy, and
  a distance is measured from the position the row read from the server after its teleport, not from the spawn (a teleport can
  lose a race with the login, and the spawn is jittered).
- **the rows assumed the spawn is at the origin.** `place_break` did not teleport the player and read the block at 0,1,2.

What is still open, and why:

- **the first movement after the login can be rejected.** One `place_break` run had the server log `Tester moved too
  quickly! -7.5,1.0,10.5` a second after the join, before the row did anything: the client's first position packet after the
  server put it in the world disagreed with the server's own by a dozen blocks (the world spawn), the server refused the move
  and kept its copy of the player there, and the row's block placement was then "out of reach" and nothing happened. It does
  not happen in most runs (the join row never saw it), so it is a race between the login teleport and the first tick's
  position packet. **Phase 3 found where it can come from**: `ServerGamePacketListenerImpl.handleAcceptTeleportPacket` runs
  the *movement* handler with the ack's own position, compared against `firstGood` (set from the player at the start of every
  server tick) and `lastGood` (set to the teleport target). An ack that is the first thing the server's movement code sees
  after a login — before a tick has set `firstGood` from the teleported body — is measured against (0,0,0) instead, and a
  spawn a dozen blocks out is `moved too quickly!`. Vanilla's client answers the teleport from its own tick loop, Falcon's
  from the packet pump; making the ack wait for the tick is the change that would close it. It is **not fixed** (it was not
  reproduced on demand), and the harness still fails a row that logs the line.
- **wind_charge**: this Paper build sends no player knockback in the explosion packet (read from the bytes, three kinds of
  blast). Unverifiable here; the handler is unit-tested and the velocity path is proven by **damage**.
- **The riptide in rain.** The client now sends vanilla's three packets for it, and the server launches from water; from rain
  alone this Paper build does not, even though the rain is real for the server (a blaze at the same block loses health to it).
  The row therefore stands the player in a pool. If a future lab build starts counting the rain for players, the pool can go.
- **the exact distances** depend on the machine: a stalled frame makes the client lose ticks (its per-frame limit is 4 ticks),
  so a six-second walk measures 25.9 blocks on an idle PC, 24.9 on one that is also running the server, and 11.2 in the worst
  run of this phase. The rows that only need "it moved" use floors for that reason; the sprint and sneak rows keep a band,
  because there the *speed* is the point.
