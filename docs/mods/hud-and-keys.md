# The HUD and key binds

## Drawing

`hud_text`, `hud_rect`, `hud_gradient`, `hud_sprite` and `hud_item` ([api-reference.md](api-reference.md)) add to a list that belongs to **one frame**. The list is cleared at the
start of every `kEventFrame`, and drawn by the client right after the mods' frame events, with the client's own HUD graphics - so a mod's drawing is in the same layer,
at the same GUI scale, clipped by the same window, with the same font and the same pictures as the game's own.

`hud_item` is an inventory slot's own icon, drawn by the game's item renderer in the game's 16 x 16 box, with its wear bar and its count: the pieces of an
armour HUD, or a hotbar, made of the same pictures the game's own HUD and inventory use. (No enchantment glint: Falcon's GUI does not draw one on any item yet,
so a mod's icon looks exactly like the player's own slot and not better than it.)

The rule that follows from that: **draw from `kEventFrame`**. Anything added during `kEventTick` or another event is cleared again at the next frame before it is drawn
(or drawn once, in the frame after - either way it stutters). `hud_clear` empties what the mod has added so far this frame, for a mod that draws a variable part of
its HUD.

Up to 256 commands per frame per mod; the rest are dropped.

## Coordinates

GUI units, the same ones every screen uses: at GUI scale 2 on an 854x480 window the screen is 427x240. The origin is the top-left corner, `x` grows to the right and `y`
down. Text is one line, 9 units high; `align` says whether `x` is the left edge, the middle or the right edge of the line.

## Colours

ARGB, `0xAARRGGBB`, as the game's own drawing takes them. `0xFFFFFFFF` is white, `0x80000000` is half-transparent black, `0x00000000` draws nothing. There is no
clamping: an alpha of 0 is not drawn, but it still costs a draw command.

## Pictures

`hud_sprite` takes a **resource location**: `"<namespace>:<path>".png`, the same names the game's own code uses:

| Name | What it is |
|---|---|
| `minecraft:textures/gui/sprites/hud/heart/full.png` | one of the game's own HUD pictures (a sprite, so the path has `gui/sprites/`) |
| `minecraft:textures/gui/icons.png` | an ordinary GUI texture |
| `examplemod:textures/gui/icon.png` | a picture of the mod's own, from its resource pack (`<mods>/examplemod/assets/examplemod/textures/gui/icon.png`), with that pack turned on |

The whole picture is drawn into the rectangle given. A name that is not there is logged once, then silently skipped (`TextureManager` raises, and the client catches
it rather than let a mod's typo take the frame down).

## Key binds

```
register_key(name ptr, name len, category ptr, category len, defaultKey, mouse) -> index
```

Registers a key the player can bind, listed in **Options > Controls > Key Binds** under its category, after the game's own keys. It behaves like a vanilla key: saved in
`falcon_options.txt` with the others, resettable with **Reset Keys**, and shown with its translated name.

- `name` is a translation key, `key.examplemod.scan` (ship a language line for it, or the key itself is shown, as with the game's untranslated ones).
- `category` is a translation key of a heading, `key.categories.misc` for an existing one. Three values are enough for most mods: the game's own categories are
  `key.categories.movement`, `key.categories.misc` and so on.
- `defaultKey` is a GLFW key code (`71` is `G`), or 0 for "unbound: the player picks one".
- `mouse` asks for a mouse button instead (0 left, 1 right, 2 middle, ...).
- The returned index is what `a0` carries in `kEventKeyPressed`, `kEventKeyReleased` and `kEventKeyHeld`, so a mod with one key can ignore it.

Up to 32 keys per mod. A key registered after the client has started (that is: one registered by a mod that was switched on during this run rather than at start-up) is
not in the key table until the next start of the client: the table is made once, before the options file is read. Register keys in `kEventInit` of a mod that is
switched on at start-up and they are there. [hot-reload.md](hot-reload.md) repeats this, because it is the one thing that does not take effect at once.

## What a key event does

- `kEventKeyPressed` when the key goes down (once: holding it does not repeat the event).
- `kEventKeyReleased` when it comes up.
- `kEventKeyHeld` once a tick while it stays down.

The mod gets them only while the client is playing a world and no screen is open in front of the game, exactly like the game's own keys.

## The big text, the action bar and the boss bars

Beyond what a mod draws itself there are the three things the game's own `Gui` puts over the HUD, and a mod may use them too (permission `overlays`,
[api-reference.md](api-reference.md)):

- **a title and a subtitle** in the middle of the screen (`title_show`), with the fade in, stay and fade out in ticks - the game's own are 10, 70 and 20. A title
  stays on screen while a menu is open (the client ticks them there too), and `title_clear(0)` lets it fade out rather than blinking away;
- **one line just above the hotbar** (`action_bar_set`), shown for three seconds and fading over the last one - what a server's action bar and the game's own
  "you cannot sleep now" line are;
- **boss bars** (`bossbar_add`), the coloured strips at the top of the screen, with a name, a progress and the game's seven colours and five styles. A mod's bars
  are its own (`<modid>:<id>`), up to 16 of them, and they go away when the mod is switched off.

Unlike the HUD commands, which are redrawn every frame, these are **state**: set them once (from `kEventWorldLoad`, or when something happens) and the client keeps
drawing them, counting the title's own clock down. A mod that wants a bar to move sets `bossbar_progress` every tick - that is what a fight's health bar is.

## A worked example

```c
static int g_scanKey = -1;

if (event == 0) {  /* kEventInit */
    g_scanKey = register_key("key.examplemod.scan", 20, "key.categories.misc", 19, 71 /* G */, 0);
}
if (event == 2) {  /* kEventFrame: a small panel in the corner */
    hud_rect(2, 2, 120, 20, 0x80000000);
    hud_text(0, 5, 6, 0xFFFFFFFF, 1, "examplemod: ready", 17);
}
if (event == 13 && a0 == g_scanKey) {  /* kEventKeyPressed */
    chat_send("/say scanned", 12);
}
```

The other worked example is the one this API was widened for: [blackhole.md](blackhole.md) - a boss bar, a particle vortex and thousands of block displays being
pulled into a point, in about eighty lines of C.

## An armour strip beside the hotbar

The case the API was widened for a second time: the four worn armour pieces, drawn where the player can see them, with their wear. It needs three of the calls above -
`player_slot_damage`, `hud_item` and `hud_size` - and it is the reason each of them exists.

```c
/* kEventFrame. The hotbar is 182 GUI units wide and centred, so its right edge is
   width / 2 + 91: the armour goes just beyond that, one 16-wide slot per piece,
   bottom-up (boots lowest, helmet highest), as the inventory lays them out. */
static void armour_strip(void) {
    int size[2];
    if (hud_size((uint32_t)size, 8) < 0) return;          /* the two i32s: width, height */
    const int x = size[0] / 2 + 91 + 3;
    for (int piece = 0; piece < 4; ++piece) {
        const int slot = 39 - piece;                      /* 36 leggings, 37 chest, 38 head... see below */
        const int y = size[1] - 22 - piece * 18;
        hud_sprite(x - 1, y - 1, 18, 18,                             /* the game's own slot frame */
                   "minecraft:textures/gui/sprites/container/slot.png", 52);
        hud_item(slot, 0, x, y, 1);                       /* the piece, with its wear bar */
        const int wear = player_slot_damage(slot, 0);
        const int most = player_slot_damage(slot, 1);
        if (wear > 0 && most > 0) {                       /* and the bar again, bigger */
            hud_rect(x, y + 17, x + 16, y + 18, 0xFF202020);
            hud_rect(x, y + 17, x + 16 - (16 * wear) / most, y + 18, 0xFF00D000);
        }
    }
}
```

The slots are the inventory's own numbers: **36–39 are the worn pieces** (boots, leggings, chestplate, helmet in that order), 40 the off hand and 0–8 the hotbar, so the
same loop draws a hotbar mirror or a tool-wear panel. An empty slot answers 0 from `player_slot_damage` and draws nothing from `hud_item`, so no `player_slot` call is
needed first, and a mod cannot draw an item the player does not have.
