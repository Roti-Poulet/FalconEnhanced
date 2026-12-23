# Multiplayer

Multiplayer shows the game's "Caution: Third-Party Online Play" notice (until you tick "Do not show this
screen again"), then **Play Multiplayer**: the servers in `<game dir>/servers.dat` (plain NBT, the game's
format, saved safely with a `servers.dat_old` backup), each with its name, two-line message of the day in
the server's own colours, favicon, player count (hover for who is online), ping bars (hover for the
milliseconds), or the red "Can't connect to server" / incompatible-version states. Add Server, Edit,
Delete (with the game's confirmation), Refresh / F5, Direct Connection (remembers the last address),
reordering with the icon's arrows or Shift+Up/Down, and double-click / Enter on a server.

**It uses the network.** When a server's row is first drawn, the client opens one TCP connection to that
address (after an SRV lookup when the port is the default one) and sends only the status handshake,
status request and ping, like the game's own server list, on up to five background threads. The list
never logs in; only joining a server does. Opening Multiplayer with your real `.minecraft` contacts the servers saved there (use `--game-dir`
to point it at another folder); reordering, editing, deleting and a changed favicon rewrite your real
`servers.dat`, as the game does.

**Joining.** Join Server, Direct Connection and `--connect HOST[:PORT]` play on a server of Minecraft 26.3 (protocol 777): the chunks it sends, other
players with their name tags and the player list (Tab), chat and commands, breaking and placing blocks, the inventory, items on the ground, sounds, damage and respawn. A
server in **online mode** asks for encryption and for proof of the account, and Falcon answers the way the game does: the shared secret locked with the server's key,
Mojang's session server told that this account joins, the chat signed with the account's key. It uses the account that the Falcon Launcher signed in with (the launcher
hands over the access token and the player's id; without it only servers with `online-mode=false` can be joined). A connection that fails or drops shows the game's
"Failed to connect to the server" / "Connection Lost" screen with the reason. Other players are drawn as the game draws them: their own skin and the layers they chose, the body turning with the walk and the head on it, easing between the server's positions, the held item in the right hand (left for a left-handed player) and the armor, the swing of an arm, a bow drawn, a shield up, sneaking, swimming, gliding with elytra (wings included), sitting on a boat, a minecart or a mount, the red flash of a hit, the fall of a death, a crossbow held loaded or drawn, a cape (from the account's profile; it swings with the walk and lies flat in a glide, and is not drawn over elytra) and lying in a bed. About fifty kinds of mob are drawn (a few dozen models with walking legs; babies, equipment and most animations are not), and a chest, barrel,
shulker box, dispenser, hopper, furnace, blast furnace, smoker, crafting table, anvil, enchanting table or a villager's trades opens in a window of the game's own picture. Boats, minecarts, armor stands, item frames (with what is in them), arrows, thrown pearls and snowballs, and paintings (with their pictures) are drawn too. A click on a player or mob hits it, a right click uses it (boards a boat or minecart, trades with a villager, puts an item in a frame ...), and a boat that the player sits first in is steered with the game's own boat physics. `/msg`, `/say`, `/me` and the like are signed
for a server that enforces secure profiles. Limits: a server's lectern and crafter are closed again at once (Falcon has no window for them), the clue of an enchanting table is shown by its number and not in the enchanting alphabet, the local player cannot steer a mount other than a boat, eating shows only the hand (no crumbs, no effects), the item in a loaded crossbow is not drawn, bubble columns do not move a boat, and so far this has been run only against a Paper test server in offline mode: online mode, blocks, the
inventory, containers, entities, attacks, riding, trading and the chat and command signing are written from the packet layouts the game uses but not yet tried against a server.

**Not built:** LAN world discovery (there is no "Scanning for games" row), the game's blocked-server list, the old pre-1.7 ping, and international (non-ASCII) host names
are not converted to punycode. A ping that fails shows "Can't connect to server" with the unreachable icon; the game itself leaves some failures on its animated "pinging" bars.
