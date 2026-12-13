# Running Java mods: the JVM side-car

*A design note, not a promise. Nothing here is built yet.*

Falcon reimplements Minecraft's **behaviour** in C++. Java mods are compiled against Minecraft's **classes** —
`net.minecraft.client.Minecraft`, `ClientLevel`, `ItemStack`, plus a mod loader's API — and most of them ship Mixin
classes that transform those classes at load time.

This note is about running them for real, in a JVM inside the launcher, against **our own fake game classes**: Mixin
patches a class we wrote, the patched code runs against our API, and every call lands in Falcon's C++ through JNI.

## Why this works at all

Mixin does not need the game's bytecode. It needs a class with the right name, the right methods and the right fields,
and it rewrites that class' bytes. If the target is ours:

- `@Inject(at = HEAD / RETURN)` always finds its site, because our method body is the site.
- `@Overwrite` replaces our body — the mod's body then runs against our API, which is exactly what we want.
- `@Shadow` resolves if we declare the field or method with the same name, type and descriptor.
- `@Redirect` / `@At("INVOKE")` resolve **only if our method actually makes that call**. This is the real fidelity
  requirement, and it is per-member, not per-class: our `Minecraft.tick` must call `level.tickEntities()` for a mod that
  redirects it.

So the work is bounded by **API coverage**, not by "reimplementing Minecraft": implement the members mods touch, in the
order they touch them.

## The shape

```
FalconLauncher.exe
├── Falcon (C++)                        the game: world, rendering, input
└── JVM (in-process, JNI Invocation API)
    ├── Falcon game classes (ours)      net.minecraft.* — thin forwarders, no state
    ├── Fabric Loader + Mixin           booted against our classpath, not a game jar
    ├── Fabric API subset               itself heavily mixin'd; a separate, later problem
    └── the player's mods               <game>/mods/*.jar
```

**One source of truth.** A fake `ItemStack` holds a handle into C++. It does not cache fields, mirror inventories, or
keep its own world. Every getter asks Falcon; every setter sends. Two bookkeeping layers is how this kind of bridge rots,
and the debugging cost lands on whoever comes next.

**Mappings.** Fabric mods are compiled against *intermediary* (`net.minecraft.class_310`). Our classes are named that way
and remapped to Mojang names on load using the public mapping data — the same data the real toolchain uses. Mechanical,
and it means we can write readable source while still matching what mods reference.

## Capture, and what it is actually good for

Two different things get called "capture", and only one is worth building:

1. **Reapplying the transformed bytecode.** Mixin already caches nothing and re-applies on every launch; that is cheap
   enough that caching it buys little. *Not a reason to build anything.*
2. **Recording what a mod expects.** Every `@Shadow`, `@Redirect`, `@At(value = "INVOKE", target = …)`, every access
   widener entry, names a member of the API the mod believes in. Record all of them across the mods a player installs and
   you get a **demand-ordered list of what to implement next**, with a count: "`ClientLevel.getEntities` is wanted by 7 of
   the 12 mods you have". That is the thing that makes this project tractable instead of a guess about which of
   Minecraft's classes matter.

So: capture the *requirements*, not the bytecode. Show them in the Mods screen per mod ("this mod needs 4 game members we
do not provide: …"), and refuse to load a mod whose required target is missing rather than half-running it.

## The refusal is the feature

A mod whose mixin cannot apply must fail **at load, loudly, with the target named** — `@Redirect` into
`ItemEntity.tick` when we have no `ItemEntity`. Never a silently absent feature. This is the same rule as the WASM
sandbox and the shader packs: no silent wrong behaviour, ever.

Three outcomes per mod, all honest:

| outcome | when |
|---|---|
| **runs** | every target resolved, every required member present |
| **runs with warnings** | a mixin was optional and did not apply; the mod says which |
| **refused, with the list** | a required target is missing — the list is what would make it run |

## What this does not solve

- **Fabric API** is not a thin wrapper: it is a large library that mixins deep into the game. A subset is achievable; all
  of it is a project in itself.
- **Version pinning.** Mods state a Minecraft version and a loader version. We can answer with our own, and should be
  explicit that a 26.3 mod running on Falcon is not the same claim as running on 26.3.
- **Performance.** Mixin-transformed code calling JNI per field access is not free. Hot paths (per-tick, per-entity) need
  batched calls or a cached handle, measured rather than hoped.
- **The game's own jar is never loaded, shipped or required.** Only the classes we wrote. That line is what keeps Falcon
  what it is, and it is the reason this design is legitimate rather than a wrapper around the game.

## Milestones

| # | Deliverable | Proof |
|---|---|---|
| M0 | JVM boots in-process, classloader loads a jar, a class in it is instantiated and calls back into Falon through JNI | a jar that prints `Minecraft.getInstance() != null` and one HUD string |
| M1 | one real Fabric mod with a `@Mixin` into our `Minecraft.tick` loads and its injected behaviour is visible | the mod's effect in game + the captured requirement list in the log |
| M2 | item/block registration through Fabric API's event subset; settings persisted; hot reload | a real "adds an item" mod runs unmodified |
| M3 | the Mods screen reports per-mod requirements, refusals and missing members | screenshot + a mod deliberately refused with its list |
| M4 | the demand-ordered implementation list, generated from the installed mods | a report naming the top missing members across N mods |

Each milestone is a stop point that leaves the tree honest: what is not implemented is listed by name, and no mod
half-runs.

## Open questions to settle before M2

1. **Which loader.** Fabric is the smaller surface, has no bytecode patching beyond Mixin, and its API is open. Forge's
   surface is far larger and its transformers are not Mixin-shaped.
2. **Sandboxing.** Java in-process is not sandboxable the way WASM is: a mod can call `Runtime.exec`. The honest options
   are a security manager-free "trust the player's own mods" stance (what every real launcher does) or a separate,
   lower-privilege process for mod loading. Pick one deliberately, and write it down.
3. **Where the fake classes live.** A separate `falcon.jar` shipped beside the launcher, so a player can read what our API
   claims — and so the compatibility report has something to diff against.
