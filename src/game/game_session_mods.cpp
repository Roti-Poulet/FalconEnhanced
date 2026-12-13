#include "game_session_internal.hpp"

#include "falcon/game/item_render.hpp"
#include "falcon/util/log.hpp"

#include <cmath>
#include <cstdlib>
#include <set>

// The mods of the mods folder, running in the VM (jvm/mod_runtime.hpp). The client starts them before anything else (so that their blocks, items and keys are in the game's tables when the
// world opens); here every game tick the handlers they registered for the client tick are run again, every frame their HUDs are run and what they drew is drawn, and a key a mod asked for
// is passed on. What a handler says to the player goes into the chat. What a mod's Java methods would do to the world is not run.

namespace falcon {
namespace {

bool modsDisabled() {
    static const bool disabled = std::getenv("FALCON_NO_MODS") != nullptr;  // (to play without them)
    return disabled;
}

// The ABI's answer for a write the world's façade ran (ModWorldResult): how many blocks it changed, or the status a mod acts on.
int worldStatus(const ModWorldResult& result) {
    if (result.ok()) return result.changed > 0 ? result.changed : wasm::kOk;
    switch (result.status) {
        case ModWorldStatus::TooBig: return wasm::kErrFull;
        case ModWorldStatus::UnknownBlock:
        case ModWorldStatus::UnknownItem:
        case ModWorldStatus::UnknownMob: return wasm::kErrInvalid;
        default: return wasm::kErrUnavailable;  // (no world, a chunk that is not there, above or below the build height)
    }
}

// What a mod's entity spec asks it to show. False when it names an item or a block this game has not, which the host answers kErrInvalid for.
bool entityModelFromSpec(const wasm::ModEntitySpec& spec, ModEntity& entity) {
    switch (spec.modelKind) {
        case wasm::kEntityModelItem: {
            const auto item = itemRegistry().find(spec.name);
            if (!item) return false;
            entity.modelKind = ModEntityModelKind::Item;
            entity.stack = ItemStack(*item, 1);
            break;
        }
        case wasm::kEntityModelBlock: {
            const auto block = blockRegistry().find(spec.name);
            if (!block) return false;
            entity.modelKind = ModEntityModelKind::Block;
            entity.block = *block;
            break;
        }
        case wasm::kEntityModelCustom: {
            entity.modelKind = ModEntityModelKind::Custom;
            entity.model.texture = spec.texture;
            entity.model.parts.clear();
            entity.model.parts.reserve(spec.parts.size());
            for (const wasm::ModEntityPart& part : spec.parts) {
                ModModelPart out;
                out.name = part.name;
                out.pivot = part.pivot;
                out.rotation = part.rotation;
                out.origin = part.origin;
                out.size = part.size;
                out.tint = part.tint;
                out.uv = part.uv;
                out.textureSize = part.textureSize;
                entity.model.parts.push_back(std::move(out));
            }
            break;
        }
        default: entity.modelKind = ModEntityModelKind::None; break;
    }
    return true;
}

// A whole entity, from what a mod asked for when it summoned it. The fields the spec carries are the ones a mod may set again afterwards; the rest is a
// plain living thing's (the game's own defaults, which the physics then works from).
void fillModEntity(const wasm::ModEntitySpec& spec, ModEntity& entity) {
    entity.type = spec.type;
    entity.tag = spec.tag;
    entity.x = entity.xo = spec.x;
    entity.y = entity.yo = spec.y;
    entity.z = entity.zo = spec.z;
    entity.yaw = entity.yawo = spec.yaw;
    entity.pitch = spec.pitch;
    entity.width = spec.width;
    entity.height = spec.height;
    entity.scale = spec.scale;
    entity.maxHealth = std::max(1.0f, spec.maxHealth);
    entity.health = spec.health > 0.0f ? std::min(spec.health, entity.maxHealth) : entity.maxHealth;
    entity.lifetime = spec.lifetime;
    entity.gravity = spec.gravity;
    entity.drag = spec.drag;
    entity.glowing = spec.glowing;
    entity.noGravity = spec.noGravity;
    entity.noCollision = spec.noCollision;
    entity.persistent = spec.persistent;
}

EmitterSpec emitterSpecOf(const wasm::ModEmitterSpec& spec) {
    EmitterSpec out;
    out.name = spec.name;
    out.layer = spec.layer;
    out.shape = static_cast<EmitterShape>(std::clamp(spec.shape, 0, 5));
    out.motion = static_cast<EmitterMotion>(std::clamp(spec.motion, 0, 4));
    out.anchor = static_cast<EmitterAnchor>(std::clamp(spec.anchor, 0, 1));
    out.x = spec.x;
    out.y = spec.y;
    out.z = spec.z;
    out.axis = spec.axis;
    out.radius = spec.radius;
    out.length = spec.length;
    out.halfExtents = spec.halfExtents;
    out.velocity = spec.velocity;
    out.rate = spec.rate;
    out.speedMin = spec.speedMin;
    out.speedMax = spec.speedMax;
    out.spread = spec.spread;
    out.lifetimeMin = spec.lifetimeMin;
    out.lifetimeMax = spec.lifetimeMax;
    out.sizeMin = spec.sizeMin;
    out.sizeMax = spec.sizeMax;
    out.colour = spec.colour;
    out.colourEnd = spec.colourEnd;
    out.alpha = spec.alpha;
    out.fullBright = spec.fullBright;
    out.gravity = spec.gravity;
    out.drag = spec.drag;
    out.groundDrag = spec.groundDrag;
    out.bounce = spec.bounce;
    out.pull = spec.pull;
    out.collide = spec.collide;
    out.sizeCurve = static_cast<Particle::Curve>(std::clamp(spec.sizeCurve, 0, 3));
    out.alphaCurve = static_cast<Particle::Curve>(std::clamp(spec.alphaCurve, 0, 3));
    out.blend = static_cast<Particle::Blend>(std::clamp(spec.blend, 0, 1));
    out.facing = static_cast<Particle::Facing>(std::clamp(spec.facing, 0, 1));
    out.duration = spec.duration;
    return out;
}

// The client's own display (world/display.hpp) for one a mod asked for: the numbers and strings the bridge carried, and nothing else. False when the
// block or item id it names is not one the game has, which is what the host function answers kErrInvalid for.
bool displayFromModSpec(const wasm::ModDisplay& spec, Display& out) {
    out = Display{};
    out.x = out.xo = spec.x;  // (nowhere to slide from: it is summoned where it is asked for)
    out.y = out.yo = spec.y;
    out.z = out.zo = spec.z;
    out.transform.translation = spec.translation;
    out.transform.leftRotation = Quat{spec.rotation[0], spec.rotation[1], spec.rotation[2], spec.rotation[3]};
    out.transform.scale = spec.scale;
    out.transform.rightRotation = Quat{spec.rightRotation[0], spec.rightRotation[1], spec.rightRotation[2], spec.rightRotation[3]};
    out.interpolationTicks = std::max(0, spec.interpolationTicks);
    out.billboard = static_cast<Billboard>(std::clamp(spec.billboard, 0, 3));
    out.background = spec.background;
    out.opacity = std::clamp(spec.opacity, 0, 255);
    out.lineWidth = std::clamp(spec.lineWidth, 0, 2000);
    out.shadow = spec.shadow;
    out.seeThrough = spec.seeThrough;
    out.brightness = spec.brightness;
    out.modelScale = spec.modelScale;
    out.modelYaw = spec.modelYaw;
    switch (spec.kind) {
        case wasm::kDisplayBlock: {
            const auto block = blockRegistry().find(spec.name);
            if (!block) return false;
            out.kind = DisplayKind::Block;
            out.block = *block;
            break;
        }
        case wasm::kDisplayItem: {
            const auto item = itemRegistry().find(spec.name);
            if (!item) return false;
            out.kind = DisplayKind::Item;
            out.stack = ItemStack(*item, 1);
            break;
        }
        case wasm::kDisplayText:
            out.kind = DisplayKind::Text;
            out.text = spec.name;
            break;
        default:  // wasm::kDisplayMod: Falcon's own generic entity
            out.kind = DisplayKind::Mod;
            out.model = spec.model == wasm::kModelItem ? DisplayModelKind::Item : spec.model == wasm::kModelBlock ? DisplayModelKind::Block : DisplayModelKind::None;
            if (out.model == DisplayModelKind::Item) {
                const auto item = itemRegistry().find(spec.name);
                if (!item) return false;
                out.stack = ItemStack(*item, 1);
            } else if (out.model == DisplayModelKind::Block) {
                const auto block = blockRegistry().find(spec.name);
                if (!block) return false;
                out.block = *block;
            }
            break;
    }
    return true;
}

}  // namespace

void GameSession::tickMods() {
    tickWasmMods();  // (Falcon's own mods run beside the VM's, and whether any of those are there is their own business)
    jvm::ModHost* host = services_.mods.get();
    if (modsDisabled() || remote_ || host == nullptr || host->mods().empty()) return;
    host->setHost(modHostState(modGuiWidth_, modGuiHeight_));
    for (const jvm::ModHost::Said& said : host->tick()) addChatMessage("§7[" + said.mod + "]§r " + said.text);
}

// What the mods may ask the client: where the player and the camera are, how big the window is, which world this is, what block is where, the language and the font.
jvm::HostState GameSession::modHostState(int guiWidth, int guiHeight) const {
    jvm::HostState state;
    state.x = player_.x;
    state.y = player_.y;
    state.z = player_.z;
    state.yaw = player_.yaw;
    state.pitch = player_.pitch;
    state.health = static_cast<int>(std::ceil(vitals_.health));
    state.food = player_.foodLevel;
    const Camera cam = camera();
    state.camX = cam.x;
    state.camY = cam.y;
    state.camZ = cam.z;
    state.camYaw = cam.look.yaw;
    state.camPitch = cam.look.pitch;
    state.camFov = cam.fov;
    state.eyeHeight = cam.y - player_.y;
    state.playerFlags = (player_.sneaking ? 1 : 0) | (player_.onGround ? 2 : 0) | (player_.inWater ? 4 : 0) | (info_.gameType == 1 ? 8 : 0) | (info_.gameType == 3 ? 16 : 0) | (dead_ ? 0 : 32);
    state.guiWidth = guiWidth;
    state.guiHeight = guiHeight;
    state.framebufferWidth = modFramebufferWidth_;
    state.framebufferHeight = modFramebufferHeight_;
    state.guiScale = guiWidth > 0 ? std::max(1, modFramebufferWidth_ / guiWidth) : 2;
    double cx = 0.0, cy = 0.0;
    int ww = 1, wh = 1;
    window_.cursorPosition(cx, cy);
    window_.windowSize(ww, wh);
    state.mouseX = cx * static_cast<double>(guiWidth) / static_cast<double>(std::max(ww, 1));
    state.mouseY = cy * static_cast<double>(guiHeight) / static_cast<double>(std::max(wh, 1));
    state.gameTime = static_cast<double>(playerAgeTicks_);
    state.dimension = dimension_ == 1 ? "minecraft:the_nether" : dimension_ == 2 ? "minecraft:the_end" : "minecraft:overworld";
    state.worldName = info_.name.empty() ? info_.folder : info_.name;
    state.worldKind = remote_ ? 1 : 0;
    state.playerName = services_.playerName;
    state.playerUuid = services_.playerUuid;
    state.keyDown = [this](int k) { return window_.keyDown(k); };
    state.textWidth = [this](const std::string& text) { return services_.font.width(text); };
    state.translate = [this](const std::string& key) { return services_.language.get(key); };
    state.blockAt = [this](int x, int y, int z) {
        const Block b = renderer_.level().block(x, y, z);
        const std::string& name = blockRegistry().type(b).name;
        return name.find(':') == std::string::npos ? "minecraft:" + name : name;
    };
    state.blockFlags = [this](int x, int y, int z) {
        const StateInfo& info = blockRegistry().state(renderer_.level().block(x, y, z));
        return 1 | (info.has(kStateOpaqueCube) ? 2 : 0) | (info.has(kStateFullCollision) ? 4 : 0);
    };
    return state;
}

// What the mods drew in the level, after the entities: their pipelines' vertices, drawn by the world renderer.
void GameSession::renderModLevel(const Camera& camera, int framebufferWidth, int framebufferHeight) {
    jvm::ModHost* host = services_.mods.get();
    if (modsDisabled() || host == nullptr || host->mods().empty()) return;
    modFramebufferWidth_ = framebufferWidth;
    modFramebufferHeight_ = framebufferHeight;
    host->setHost(modHostState(modGuiWidth_, modGuiHeight_));
    renderer_.drawModGeometry(camera, framebufferWidth, framebufferHeight, host->renderLevel(static_cast<float>(partialTick_)));
}

// Fabric's client commands: a line a mod has a command for is answered by the mod, before the server or the game's own commands hear of it.
bool GameSession::runModCommand(const std::string& line) {
    if (wasm::ModHost* wasmHost = wasmMods(); wasmHost != nullptr && wasmHost->runCommand(line)) return true;
    jvm::ModHost* host = services_.mods.get();
    if (modsDisabled() || host == nullptr || host->mods().empty()) return false;
    host->setHost(modHostState(modGuiWidth_, modGuiHeight_));
    if (!host->runCommand(line)) return false;
    for (const jvm::ModHost::Said& said : host->takeSaid()) addChatMessage(said.text);
    return true;
}

void GameSession::modKeyEvent(const KeyId& key, bool pressed) {
    wasmModKeyEvent(key, pressed);
    jvm::ModHost* host = services_.mods.get();
    if (modsDisabled() || host == nullptr || host->mods().empty()) return;
    for (std::size_t i = kKeyMappingCount; i < totalKeyMappingCount(); ++i) {
        if (services_.options.keyBindings.key(i) == key) {
            falcon::log::line("[mod] key event: '%s' pressed=%d\n", keyMappingAt(i).name, pressed ? 1 : 0);
            host->keyEvent(keyMappingAt(i).name, pressed);
        }
    }
}

// What the mods' HUDs drew this frame, drawn with the client's own graphics: rectangles, text, pictures and items, in the places the mods gave them.
void GameSession::renderModHud(GuiGraphics& g, int guiWidth, int guiHeight) {
    renderWasmModHud(g, guiWidth, guiHeight);
    jvm::ModHost* host = services_.mods.get();
    if (modsDisabled() || host == nullptr || host->mods().empty()) return;
    modGuiWidth_ = guiWidth;
    modGuiHeight_ = guiHeight;
    host->setHost(modHostState(guiWidth, guiHeight));

    const auto round = [](float v) { return static_cast<int>(std::lround(v)); };
    static std::set<std::string> missing;  // (a picture a mod names that is not there is looked for once)
    int scissors = 0;
    for (const jvm::DrawCmd& c : host->renderHud()) {
        switch (c.kind) {
            case jvm::DrawCmd::Kind::Fill:
                g.fill(round(c.x0), round(c.y0), round(c.x1), round(c.y1), c.color);
                break;
            case jvm::DrawCmd::Kind::Gradient: {  // top to bottom, a row at a time
                const int y0 = round(c.y0), y1 = round(c.y1);
                for (int y = y0; y < y1 && y - y0 < 600; ++y) {
                    const float t = y1 > y0 ? static_cast<float>(y - y0) / static_cast<float>(y1 - y0) : 0.0f;
                    std::uint32_t argb = 0;
                    for (int shift = 24; shift >= 0; shift -= 8) {
                        const float a = static_cast<float>((c.color >> shift) & 0xFFu), b = static_cast<float>((c.color2 >> shift) & 0xFFu);
                        argb |= static_cast<std::uint32_t>(a + (b - a) * t) << shift;
                    }
                    g.fill(round(c.x0), y, round(c.x1), y + 1, argb);
                }
                break;
            }
            case jvm::DrawCmd::Kind::Text: {
                float x = c.x0;
                if (c.centered) x -= static_cast<float>(g.textWidth(c.text)) / 2.0f;
                g.text(c.text, x, c.y0, c.color, c.shadow);
                break;
            }
            case jvm::DrawCmd::Kind::Blit: {
                if (missing.count(c.text) != 0) break;
                try {
                    if (c.text.rfind("sprite:", 0) == 0) {
                        std::string id = c.text.substr(7);
                        if (id.rfind("minecraft:", 0) == 0) id.erase(0, 10);
                        g.blitSprite(id, round(c.x0), round(c.y0), round(c.x1 - c.x0), round(c.y1 - c.y0));
                    } else {  // "examplemod:textures/gui/icon.png": the texture manager's key leaves out "textures/"
                        std::string key = c.text;
                        const std::size_t colon = key.find(':');
                        std::string ns = colon == std::string::npos ? "minecraft" : key.substr(0, colon);
                        std::string path = colon == std::string::npos ? key : key.substr(colon + 1);
                        if (path.rfind("textures/", 0) == 0) path.erase(0, 9);
                        key = ns == "minecraft" ? path : ns + ":" + path;
                        const Texture2D& texture = g.textures().get(key);
                        g.blit(texture, round(c.x0), round(c.y0), c.u, c.v, round(c.x1 - c.x0), round(c.y1 - c.y0), static_cast<int>(c.regionW), static_cast<int>(c.regionH), c.texW, c.texH, 0xFFFFFFFFu);
                    }
                } catch (const std::exception&) {
                    missing.insert(c.text);
                }
                break;
            }
            case jvm::DrawCmd::Kind::Item: {
                if (const auto item = itemRegistry().find(c.text)) drawItemStack(g, itemIcons_, ItemStack(*item, 1), round(c.x0), round(c.y0));
                break;
            }
            case jvm::DrawCmd::Kind::ScissorOn:
                g.enableScissor(round(c.x0), round(c.y0), round(c.x1), round(c.y1));
                ++scissors;
                break;
            case jvm::DrawCmd::Kind::ScissorOff:
                if (scissors > 0) {
                    g.disableScissor();
                    --scissors;
                }
                break;
        }
    }
    while (scissors-- > 0) g.disableScissor();
}

// ---- Falcon's own mods (WebAssembly, mods/wasm/) ------------------------------------------------------------------------------------
// The same hooks as the VM's mods, beside them: a tick, the HUD, the keys. The difference is where the code runs - inside an interpreter with no way out of its own
// memory (docs/mods/sandbox.md) - and that what a mod may touch of the world is exactly what is set in the bridge below.

wasm::ModHost* GameSession::wasmMods() {
    std::shared_ptr<wasm::ModHost>& host = services_.wasmMods;
    if (!host || !host->runtimeAvailable() || host->busy()) return nullptr;
    return host.get();
}

// What a mod may reach of the game: block read and write, an item dropped, the player's numbers, the world's name, chat and sound. Every call arrives on the game
// thread, inside a host function, and none of them is a pointer into Falcon: a mod passes numbers and strings, and gets numbers and strings back.
wasm::ModBridge GameSession::wasmBridge() {
    wasm::ModBridge bridge;
    bridge.worldOpen = [this] { return ready_; };
    // hud_size: the GUI units this frame is drawn in (renderWasmModHud records them before the frame event fires).
    bridge.hudSize = [this](int& width, int& height) {
        width = wasmGuiWidth_;
        height = wasmGuiHeight_;
    };
    bridge.blockAt = [this](int x, int y, int z, std::string& name) {
        const Block block = renderer_.level().block(x, y, z);
        const std::string& id = blockRegistry().type(block).name;
        name = id.find(':') == std::string::npos ? "minecraft:" + id : id;
        return true;
    };
    bridge.setBlock = [this](int x, int y, int z, const std::string& id) {
        const auto block = blockRegistry().find(id);
        if (!block) return false;
        return setBlock(x, y, z, *block);
    };
    bridge.spawnItem = [this](const std::string& id, int count, double x, double y, double z) {
        const auto item = itemRegistry().find(id);
        if (!item) return false;
        itemEntities_.spawn(ItemStack(*item, std::clamp(count, 1, 64)), x, y, z, 0.0, 0.0, 0.0, 10, 0.0f);
        return true;
    };
    bridge.chat = [this](const std::string& text) { addChatMessage(text); };
    bridge.playSound = [this](const std::string& event, float volume, float pitch) { services_.sounds.play(event, SoundSource::Players, volume, pitch); };
    bridge.keyDown = [this](int key) { return window_.keyDown(key); };
    bridge.playerNumber = [this](int which) -> float {
        const ModPlayer player = modPlayer();
        switch (which) {
            case wasm::kPlayerX: return static_cast<float>(player.x());
            case wasm::kPlayerY: return static_cast<float>(player.y());
            case wasm::kPlayerZ: return static_cast<float>(player.z());
            case wasm::kPlayerBodyY: return static_cast<float>(player.y());
            case wasm::kPlayerYaw: return player.yaw();
            case wasm::kPlayerPitch: return player.pitch();
            case wasm::kPlayerHealth: return player.health();
            case wasm::kPlayerFood: return static_cast<float>(player.food());
            case wasm::kPlayerMaxHealth: return player.maxHealth();
            case wasm::kPlayerAbsorption: return player.absorption();
            case wasm::kPlayerSaturation: return player.saturation();
            case wasm::kPlayerExperienceLevel: return static_cast<float>(player.experienceLevel());
            case wasm::kPlayerExperienceProgress: return player.experienceProgress();
            case wasm::kPlayerGameType: return static_cast<float>(player.gameType());
            case wasm::kPlayerVelocityX: return static_cast<float>(player.velocityX());
            case wasm::kPlayerVelocityY: return static_cast<float>(player.velocityY());
            case wasm::kPlayerVelocityZ: return static_cast<float>(player.velocityZ());
            case wasm::kPlayerDimension: return static_cast<float>(player.dimension());
            case wasm::kPlayerSelectedSlot: return static_cast<float>(player.selectedSlot());
            case wasm::kPlayerFlags:
                return static_cast<float>((player.onGround() ? 1 : 0) | (player.inWater() ? 2 : 0) | (player.flying() ? 4 : 0) | (player.sneaking() ? 8 : 0) |
                                          (player.sprinting() ? 16 : 0) | (player.dead() ? 32 : 0));
            default: return 0.0f;
        }
    };
    bridge.worldText = [this](int which) -> std::string {
        switch (which) {
            case wasm::kWorldDimension: return dimension_ == 1 ? "minecraft:the_nether" : dimension_ == 2 ? "minecraft:the_end" : "minecraft:overworld";
            case wasm::kWorldName: return info_.name.empty() ? info_.folder : info_.name;
            case wasm::kWorldPlayerName: return services_.playerName;
            case wasm::kWorldPlayerUuid: return services_.playerUuid;
            default: return {};
        }
    };
    bridge.worldTime = [this]() -> std::int64_t { return static_cast<std::int64_t>(gameTime_); };

    // ---- the world, version 2: the rest of the vetted façade (world/mod_world.hpp), with its own answers turned into the ABI's statuses ----
    // Every write lands on the game's own path (ModWorld), so the neighbours, the water, the redstone, the mesh and the loot hear of it exactly as they do
    // for the player; nothing here is a second implementation of the world.
    bridge.blockState = [this](int x, int y, int z, std::string& name) {
        ModBlockState state;
        if (!modWorld().blockAt(x, y, z, state)) return false;
        name = state.name;
        if (!state.properties.empty()) {  // "minecraft:oak_stairs[facing=east,half=top]": the state's own properties, in the game's order
            name += '[';
            for (std::size_t i = 0; i < state.properties.size(); ++i) {
                name += (i == 0 ? "" : ",") + state.properties[i].first + "=" + state.properties[i].second;
            }
            name += ']';
        }
        return true;
    };
    bridge.fill = [this](int x0, int y0, int z0, int x1, int y1, int z1, const std::string& state, int mode, const std::string& filter) -> int {
        const ModWorldResult result = modWorld().fill(x0, y0, z0, x1, y1, z1, state, static_cast<FillMode>(std::clamp(mode, 0, 4)), filter);
        return worldStatus(result);
    };
    bridge.breakBlock = [this](int x, int y, int z) { return modWorld().breakBlock(x, y, z).ok(); };
    bridge.explode = [this](double x, double y, double z, float power, bool fire) -> int {
        const ModWorldResult result = modWorld().explode(x, y, z, power, fire);
        return result.ok() ? result.changed : -1;  // (the status is the host function's business)
    };
    bridge.spawnMob = [this](const std::string& type, double x, double y, double z) -> int {
        const ModWorldResult result = modWorld().spawnMob(type, x, y, z);
        return result.ok() ? result.entityId : 0;
    };
    bridge.light = [this](int x, int y, int z, int& sky, int& block) { return modWorld().lightAt(x, y, z, sky, block); };
    bridge.biome = [this](int x, int y, int z, std::string& name) { return modWorld().biomeAt(x, y, z, name); };
    bridge.topAt = [this](int x, int z) { return modWorld().topAt(x, z); };
    bridge.raycast = [this](const std::array<double, 3>& origin, const std::array<double, 3>& direction, double reach, wasm::ModWorldHit& hit) {
        ModRayHit result;
        if (!modWorld().raycast(origin, direction, reach, result)) return false;
        hit.x = result.x;
        hit.y = result.y;
        hit.z = result.z;
        hit.face = result.face;
        hit.distance = result.distance;
        hit.place = result.placePosition;
        hit.block = result.block.name;
        return true;
    };
    bridge.dimensionLoaded = [this](int which) { return modWorld().dimensionLoaded(which); };

    // ---- the player, version 2 (game/mod_player.hpp): every write goes through the game's own rules ----
    bridge.setPlayerNumber = [this](int which, float value) {
        ModPlayer player = modPlayer();
        switch (which) {
            case wasm::kPlayerHealth: return player.setHealth(value);
            case wasm::kPlayerFood: return player.setFood(static_cast<int>(value));
            case wasm::kPlayerSaturation: return player.setSaturation(value);
            case wasm::kPlayerGameType: return player.setGameType(static_cast<int>(value));
            case wasm::kPlayerSelectedSlot: return player.setSelectedSlot(static_cast<int>(value));
            default: return false;
        }
    };
    bridge.addExperience = [this](int points) { return modPlayer().addExperience(points); };
    bridge.teleport = [this](double x, double y, double z, bool turn, float yaw, float pitch) {
        ModPlayer player = modPlayer();
        return turn ? player.teleport(x, y, z, yaw, pitch) : player.teleport(x, y, z);
    };
    bridge.setVelocity = [this](double vx, double vy, double vz) { return modPlayer().setVelocity(vx, vy, vz); };
    bridge.playerSlot = [this](int slot, std::string& item, int& count) -> int {
        if (slot < 0 || slot > 40) return -1;  // (the inventory's own slots: 0-8 the hotbar, 9-35 the rest, 36-39 worn, 40 the off hand)
        const ItemStack stack = modPlayer().itemInSlot(slot);
        if (stack.isEmpty()) return 0;
        count = stack.count;
        const std::string& id = stack.type().name;
        item = id.find(':') == std::string::npos ? "minecraft:" + id : id;
        return 1;
    };
    bridge.playerSlotDamage = [this](int slot, int& damage, int& maxDamage) -> int {
        if (slot < 0 || slot > 40) return -1;
        const ItemStack stack = modPlayer().itemInSlot(slot);
        if (stack.isEmpty()) return 0;
        damage = stack.damage;
        maxDamage = stack.maxDamage();
        return 1;
    };
    bridge.countItem = [this](const std::string& id) -> int {
        const auto item = itemRegistry().find(id);
        return item ? modPlayer().countOf(*item) : 0;
    };
    bridge.giveItem = [this](const std::string& id, int count) -> int {
        const auto item = itemRegistry().find(id);
        if (!item) return 0;
        const ItemStack left = modPlayer().addItem(ItemStack(*item, count));
        return count - left.count;
    };
    bridge.takeItem = [this](const std::string& id, int count) -> int {
        const auto item = itemRegistry().find(id);
        if (!item) return 0;
        return modPlayer().removeItem(*item, count).count;
    };
    bridge.setSlot = [this](int slot, const std::string& id, int count) -> bool {
        if (slot < 0 || slot > 40) return false;
        if (id.empty()) return modPlayer().replaceSlot(slot, ItemStack()).has_value();
        const auto item = itemRegistry().find(id);
        if (!item) return false;
        return modPlayer().replaceSlot(slot, ItemStack(*item, std::max(1, count))).has_value();
    };

    // ---- the data a mod keeps in this world (world/world_save.hpp's ModWorldStore: saved with the world, one per dimension) ----
    bridge.dataGet = [this](const std::string& mod, const std::string& key, std::string& value) {
        const std::string* stored = modData().get(mod, key);
        if (stored == nullptr) return false;
        value = *stored;
        return true;
    };
    bridge.dataSet = [this](const std::string& mod, const std::string& key, const std::string& value) -> int {
        switch (modData().set(mod, key, value)) {
            case ModWorldStore::Result::Ok: return wasm::kOk;
            case ModWorldStore::Result::Full: return wasm::kErrFull;
            default: return wasm::kErrInvalid;
        }
    };
    bridge.dataRemove = [this](const std::string& mod, const std::string& key) { return modData().remove(mod, key); };
    bridge.dataKeys = [this](const std::string& mod) { return modData().keys(mod); };

    // ---- the mod's own entities (world/mod_entity.hpp): a real thing with a hitbox, health and physics, not a display ----
    bridge.spawnEntity = [this](const std::string& mod, const wasm::ModEntitySpec& spec) -> std::int32_t {
        ModEntity entity;
        if (!entityModelFromSpec(spec, entity)) return wasm::kErrInvalid;  // (an item or block id the game does not know)
        fillModEntity(spec, entity);
        entity.modId = mod;
        return spawnModEntity(std::move(entity));
    };
    bridge.updateEntity = [this](int id, const wasm::ModEntitySpec& spec) {
        ModEntity* entity = findModEntity(id);
        if (entity == nullptr) return false;
        // What it shows, how big it is, what it is called: not where it stands or how hurt it is (those have calls of their own).
        ModEntity changed = *entity;
        if (!entityModelFromSpec(spec, changed)) return false;
        changed.type = spec.type;
        changed.tag = spec.tag;
        changed.width = spec.width;
        changed.height = spec.height;
        changed.scale = spec.scale;
        changed.maxHealth = std::max(1.0f, spec.maxHealth);
        changed.health = std::min(changed.health, changed.maxHealth);
        changed.lifetime = spec.lifetime;
        changed.gravity = spec.gravity;
        changed.drag = spec.drag;
        changed.glowing = spec.glowing;
        changed.noGravity = spec.noGravity;
        changed.noCollision = spec.noCollision;
        changed.persistent = spec.persistent;
        *entity = std::move(changed);
        return true;
    };
    bridge.moveEntity = [this](int id, double x, double y, double z) {
        ModEntity* entity = findModEntity(id);
        if (entity == nullptr) return false;
        entity->x = entity->xo = x;  // (a move is a teleport, not a slide: it is drawn where it is put)
        entity->y = entity->yo = y;
        entity->z = entity->zo = z;
        entity->fallDistance = 0.0;
        return true;
    };
    bridge.removeEntity = [this](int id) { return removeModEntity(id); };
    bridge.entityNumber = [this](int id, int which) -> float {
        const ModEntity* entity = findModEntity(id);
        if (entity == nullptr) return 0.0f;
        switch (which) {
            case wasm::kEntityX: return static_cast<float>(entity->x);
            case wasm::kEntityY: return static_cast<float>(entity->y);
            case wasm::kEntityZ: return static_cast<float>(entity->z);
            case wasm::kEntityYaw: return entity->yaw;
            case wasm::kEntityPitch: return entity->pitch;
            case wasm::kEntityVelocityX: return static_cast<float>(entity->vx);
            case wasm::kEntityVelocityY: return static_cast<float>(entity->vy);
            case wasm::kEntityVelocityZ: return static_cast<float>(entity->vz);
            case wasm::kEntityHealth: return entity->health;
            case wasm::kEntityMaxHealth: return entity->maxHealth;
            case wasm::kEntityWidth: return entity->width;
            case wasm::kEntityHeight: return entity->height;
            case wasm::kEntityScale: return entity->scale;
            case wasm::kEntityAge: return static_cast<float>(entity->age);
            case wasm::kEntityLifetime: return static_cast<float>(entity->lifetime);
            case wasm::kEntityGravity: return entity->gravity;
            case wasm::kEntityDrag: return entity->drag;
            case wasm::kEntityFlags: return static_cast<float>((entity->onGround ? 1 : 0) | (entity->inWater ? 2 : 0) | (entity->inLava ? 4 : 0) | (entity->dead() ? 8 : 0));
            default: return 0.0f;
        }
    };
    bridge.setEntityNumber = [this](int id, int which, float value) {
        ModEntity* entity = findModEntity(id);
        if (entity == nullptr) return false;
        switch (which) {
            case wasm::kEntityYaw: entity->yaw = value; return true;    // (the body only: a mod that wants it to slide reads kEventEntityTick)
            case wasm::kEntityPitch: entity->pitch = std::clamp(value, -90.0f, 90.0f); return true;
            case wasm::kEntityVelocityX: entity->vx = static_cast<double>(value); return true;
            case wasm::kEntityVelocityY: entity->vy = static_cast<double>(value); return true;
            case wasm::kEntityVelocityZ: entity->vz = static_cast<double>(value); return true;
            case wasm::kEntityHealth:  // (a mod heals or wounds it: nothing at all is what entity_hurt is for, so that the world's own death runs)
                entity->health = std::clamp(value, 0.0001f, entity->maxHealth);
                return true;
            case wasm::kEntityMaxHealth:
                entity->maxHealth = std::clamp(value, 1.0f, 100000.0f);
                entity->health = std::min(entity->health, entity->maxHealth);
                return true;
            case wasm::kEntityWidth: entity->width = std::clamp(value, 0.05f, 32.0f); return true;
            case wasm::kEntityHeight: entity->height = std::clamp(value, 0.05f, 32.0f); return true;
            case wasm::kEntityScale: entity->scale = std::clamp(value, 0.01f, 16.0f); return true;
            case wasm::kEntityLifetime: entity->lifetime = static_cast<int>(value); return true;
            case wasm::kEntityGravity: entity->gravity = std::clamp(value, -10.0f, 10.0f); return true;
            case wasm::kEntityDrag: entity->drag = std::clamp(value, 0.0f, 1.0f); return true;
            default: return false;  // (the position is move, the age is the world's, the flags are read)
        }
    };
    bridge.setEntityFlag = [this](int id, int flag, bool on) {
        ModEntity* entity = findModEntity(id);
        if (entity == nullptr) return false;
        switch (flag) {
            case wasm::kEntityFlagGlowing: entity->glowing = on; return true;
            case wasm::kEntityFlagNoGravity: entity->noGravity = on; return true;
            case wasm::kEntityFlagNoCollision: entity->noCollision = on; return true;
            case wasm::kEntityFlagPersistent: entity->persistent = on; return true;
            default: return false;
        }
    };
    bridge.hurtEntity = [this](int id, float amount, int source) {
        return modEntityList().hurt(id, amount, static_cast<ModDamage>(std::clamp(source, 0, 4)), 0.0, 0.0);
    };
    bridge.validEntity = [this](int id) { return findModEntity(id) != nullptr; };

    // ---- the emitters (render/particle_emitters.hpp): a place that keeps putting particles out, owned by the session's world ----
    bridge.addEmitter = [this](const wasm::ModEmitterSpec& spec) { return emitters().add(emitterSpecOf(spec)); };
    bridge.updateEmitter = [this](std::uint32_t id, const wasm::ModEmitterSpec& spec) { return emitters().update(id, emitterSpecOf(spec)); };
    bridge.moveEmitter = [this](std::uint32_t id, double x, double y, double z) { return emitters().move(id, x, y, z); };
    bridge.removeEmitter = [this](std::uint32_t id) { return emitters().remove(id); };

    // ---- the particles (particle_system.hpp): the game's own ParticleEngine.add, by name ----
    bridge.spawnParticles = [this](const wasm::ModParticleBurst& burst) -> std::size_t {
        return particles_.spawn(burst.name, burst.x, burst.y, burst.z, burst.vx, burst.vy, burst.vz, burst.count, burst.spread, burst.speed, burst.lifetime,
                                burst.size, burst.colour, burst.fullBright);
    };

    // ---- the displays (world/display.hpp): what a mod summons is a Display of this world's own list ----
    bridge.spawnDisplay = [this](const wasm::ModDisplay& spec) -> std::int32_t {
        Display display;
        if (!displayFromModSpec(spec, display)) return wasm::kErrInvalid;
        // A mod entity has no callback of the mod's in it: the display's own tick only says that this one is due, and the host fires kEventModEntityTick
        // for it once the display list has finished being walked (tickWasmMods), so that the mod may move, summon or remove displays from the event.
        if (display.kind == DisplayKind::Mod) display.onTick = [this](Display& self) { pendingModEntityTicks_.push_back(self.id); };
        return spawnDisplay(std::move(display));
    };
    bridge.updateDisplay = [this](int id, const wasm::ModDisplay& spec) -> std::int32_t {
        if (findDisplay(id) == nullptr) return wasm::kErrUnavailable;  // (the world was closed under it: the mod's list forgets it)
        Display display;
        if (!displayFromModSpec(spec, display)) return wasm::kErrInvalid;
        return updateDisplay(id, std::move(display)) ? wasm::kOk : wasm::kErrUnavailable;
    };
    bridge.moveDisplay = [this](int id, double x, double y, double z) { return moveDisplay(id, x, y, z); };
    bridge.removeDisplay = [this](int id) { return removeDisplay(id); };
    bridge.displayNumber = [this](int id, int which) -> float {
        const Display* display = findDisplay(id);
        if (display == nullptr) return 0.0f;
        switch (which) {
            case wasm::kDisplayX: return static_cast<float>(display->x);
            case wasm::kDisplayY: return static_cast<float>(display->y);
            case wasm::kDisplayZ: return static_cast<float>(display->z);
            case wasm::kDisplayYaw: return display->modelYaw;
            case wasm::kDisplayScale: return display->modelScale;
            default: return 0.0f;
        }
    };

    // ---- what is drawn over the HUD (game/overlays.hpp) ----
    // The title and the action bar line are one each, as in the game: the mod that put one up is its owner, and only that mod may retime or clear it.
    bridge.showTitle = [this](const std::string& owner, const std::string& title, const std::string& subtitle, int fadeIn, int stay, int fadeOut) {
        overlays_.showTitle(title, subtitle, fadeIn, stay, fadeOut);
        modTitleOwner_ = owner;
    };
    bridge.setTitleTimes = [this](const std::string& owner, int fadeIn, int stay, int fadeOut) {
        if (!modTitleOwner_.empty() && modTitleOwner_ != owner) return false;
        overlays_.setTitleTimes(fadeIn, stay, fadeOut);
        return true;
    };
    bridge.clearTitles = [this](const std::string& owner, bool reset) {
        if (modTitleOwner_ != owner) return;
        overlays_.clearTitles(reset);
        modTitleOwner_.clear();
    };
    bridge.showActionBar = [this](const std::string& owner, const std::string& text) {
        overlays_.showActionBar(text);
        modActionBarOwner_ = owner;
    };
    bridge.clearActionBar = [this](const std::string& owner) {
        if (modActionBarOwner_ != owner) return;
        overlays_.clearActionBar();
        modActionBarOwner_.clear();
    };
    // The boss bars are keyed by the id the mod asked for, already prefixed with its own namespace: two mods' bars of the same name are two bars.
    bridge.addBossBar = [this](const std::string& id, const std::string& name, float progress, int colour, int style) {
        overlays_.addBossBar(id, name, progress, bossBarColorFromNumber(colour), bossBarStyleFromNumber(style));
    };
    bridge.setBossBarProgress = [this](const std::string& id, float progress) { return overlays_.setBossBarProgress(id, progress); };
    bridge.setBossBarName = [this](const std::string& id, const std::string& name) { return overlays_.setBossBarName(id, name); };
    bridge.setBossBarStyle = [this](const std::string& id, int colour, int style) {
        return overlays_.setBossBarStyle(id, bossBarColorFromNumber(colour), bossBarStyleFromNumber(style));
    };
    bridge.removeBossBar = [this](const std::string& id) { return overlays_.removeBossBar(id); };
    return bridge;
}

void GameSession::tickWasmMods() {
    wasm::ModHost* host = wasmMods();
    if (host == nullptr) {
        pendingModEntityTicks_.clear();  // (no mods at all, or one is inside an event: the entities' ticks are dropped, not saved for later)
        return;
    }
    host->tick();
    // The mod entities the display list ticked this game tick (tickDisplays runs first): the host delivers kEventModEntityTick to the mod that summoned
    // each, now that the list is no longer being walked - the mod moves its entity from the event, and may summon or remove displays there.
    if (!pendingModEntityTicks_.empty()) {
        host->modEntityTicks(pendingModEntityTicks_);
        pendingModEntityTicks_.clear();
    }
    // A key a mod bound that is being held down: the mod hears of it once a tick while it stays down (kEventKeyHeld).
    for (std::size_t i = kKeyMappingCount; i < totalKeyMappingCount(); ++i) {
        const KeyId key = services_.options.keyBindings.key(i);
        if (key.isUnbound() || key.type != KeyId::Type::Keyboard) continue;
        if (window_.keyDown(key.code)) host->keyHeld(keyMappingAt(i).name);
    }
}

void GameSession::wasmModKeyEvent(const KeyId& key, bool pressed) {
    wasm::ModHost* host = wasmMods();
    if (host == nullptr) return;
    for (std::size_t i = kKeyMappingCount; i < totalKeyMappingCount(); ++i) {
        if (!(services_.options.keyBindings.key(i) == key)) continue;
        host->keyEvent(keyMappingAt(i).name, pressed);
    }
}

// What the mods drew this frame, with the client's own graphics: the same shapes the VM mods draw (game/mod_content_apply.cpp), so a mod's HUD is drawn in the same
// layer, at the same GUI scale, and clipped by the same screen.
void GameSession::renderWasmModHud(GuiGraphics& g, int guiWidth, int guiHeight) {
    // (a mod's HUD commands are already in GUI units: the client draws them as they come. The size is passed on so a mod can ask for it: hud_size.)
    wasm::ModHost* host = wasmMods();
    if (host == nullptr) return;
    wasmGuiWidth_ = guiWidth;
    wasmGuiHeight_ = guiHeight;
    host->setGuiSize(guiWidth, guiHeight);  // (the space a mod places things in: hud_size answers it)
    host->frame(partialTick_);
    const auto round = [](float v) { return static_cast<int>(std::lround(v)); };
    static std::set<std::string> missing;  // (a picture a mod names that is not there is looked for once)
    for (const wasm::HudCommand& command : host->hud()) {
        switch (command.kind) {
            case wasm::HudCommand::Kind::Rect:
                g.fill(round(command.x0), round(command.y0), round(command.x1), round(command.y1), command.color);
                break;
            case wasm::HudCommand::Kind::Gradient: {  // top to bottom, a row at a time
                const int y0 = round(command.y0), y1 = round(command.y1);
                for (int y = y0; y < y1 && y - y0 < 600; ++y) {
                    const float t = y1 > y0 ? static_cast<float>(y - y0) / static_cast<float>(y1 - y0) : 0.0f;
                    std::uint32_t argb = 0;
                    for (int shift = 24; shift >= 0; shift -= 8) {
                        const float a = static_cast<float>((command.color >> shift) & 0xFFu), b = static_cast<float>((command.color2 >> shift) & 0xFFu);
                        argb |= static_cast<std::uint32_t>(a + (b - a) * t) << shift;
                    }
                    g.fill(round(command.x0), y, round(command.x1), y + 1, argb);
                }
                break;
            }
            case wasm::HudCommand::Kind::Text: {
                float x = command.x0;
                if (command.align == wasm::kAlignCentre) x -= static_cast<float>(g.textWidth(command.text)) / 2.0f;
                else if (command.align == wasm::kAlignRight) x -= static_cast<float>(g.textWidth(command.text));
                g.text(command.text, x, command.y0, command.color, command.shadow);
                break;
            }
            case wasm::HudCommand::Kind::Sprite: {
                if (missing.count(command.text) != 0) break;
                try {  // "examplemod:textures/gui/icon.png": the texture manager's key leaves out "textures/"
                    std::string key = command.text;
                    const std::size_t colon = key.find(':');
                    std::string ns = colon == std::string::npos ? "minecraft" : key.substr(0, colon);
                    std::string path = colon == std::string::npos ? key : key.substr(colon + 1);
                    if (path.rfind("textures/", 0) == 0) path.erase(0, 9);
                    key = ns == "minecraft" ? path : ns + ":" + path;
                    const Texture2D& texture = g.textures().get(key);
                    g.blit(texture, round(command.x0), round(command.y0), 0.0f, 0.0f, round(command.x1 - command.x0), round(command.y1 - command.y0),
                           texture.width(), texture.height(), 0xFFFFFFFFu);
                } catch (const std::exception&) {
                    missing.insert(command.text);
                }
                break;
            }
            case wasm::HudCommand::Kind::Item: {
                if (command.slot < 0) break;
                // The stack is read here rather than carried by the command: what is drawn is the very ItemStack the player's inventory holds this frame -
                // its own picture, its wear bar and its count - so a mod never has to say what its icon became and cannot draw an item the player does not have.
                const ItemStack stack = modPlayer().itemInSlot(command.slot);
                if (stack.isEmpty()) break;
                float x = command.x0;
                if (command.align == wasm::kAlignCentre) x -= 8.0f;  // (the game's own 16 x 16 box)
                else if (command.align == wasm::kAlignRight) x -= 16.0f;
                drawItemStack(g, itemIcons_, stack, round(x), round(command.y0), nullptr, 0xFFFFFFFFu, command.shadow);
                break;
            }
        }
    }
}

}  // namespace falcon
