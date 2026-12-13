// Falcon's own mods (mods/wasm/): the manifest in a module's custom section, the sandbox checks read from the bytes, and - with a WebAssembly runtime in the build - a whole
// mod that the test builds from bytes: it registers a block and a key, draws a line of HUD text, and is switched off and on again.
//
// The module is written here by hand (no C or Rust toolchain, nothing to download): a section writer a dozen lines long, and a body that is a straight line of calls.
#include "falcon/mods/wasm/api.hpp"
#include "falcon/mods/wasm/manifest.hpp"
#include "falcon/mods/wasm/mod_host.hpp"
#include "falcon/mods/wasm/module_file.hpp"
#include "falcon/mods/wasm/runtime.hpp"

#include <cstdio>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace fs = std::filesystem;

namespace {

namespace wasm = falcon::wasm;

int g_failures = 0;
#define CHECK(expr)                                                                       \
    do {                                                                                  \
        if (!(expr)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
            ++g_failures;                                                                 \
        }                                                                                 \
    } while (false)

// ---- a .wasm written by hand ---------------------------------------------------------------------------------------------------------

using Bytes = std::vector<std::uint8_t>;

void uleb(Bytes& out, std::uint32_t value) {
    do {
        std::uint8_t byte = static_cast<std::uint8_t>(value & 0x7Fu);
        value >>= 7;
        if (value != 0) byte |= 0x80u;
        out.push_back(byte);
    } while (value != 0);
}

void sleb(Bytes& out, std::int32_t value) {  // (only small values are needed here)
    bool more = true;
    while (more) {
        std::uint8_t byte = static_cast<std::uint8_t>(value & 0x7F);
        value >>= 7;
        more = !((value == 0 && (byte & 0x40) == 0) || (value == -1 && (byte & 0x40) != 0));
        if (more) byte |= 0x80u;
        out.push_back(byte);
    }
}

void f32(Bytes& out, float value) {
    std::uint32_t bits = 0;
    static_assert(sizeof(bits) == sizeof(value));
    std::memcpy(&bits, &value, sizeof(bits));
    out.push_back(static_cast<std::uint8_t>(bits & 0xFF));
    out.push_back(static_cast<std::uint8_t>((bits >> 8) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((bits >> 16) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((bits >> 24) & 0xFF));
}

void string(Bytes& out, const std::string& text) {
    uleb(out, static_cast<std::uint32_t>(text.size()));
    out.insert(out.end(), text.begin(), text.end());
}

// One section: its id, its length, its contents.
void section(Bytes& out, std::uint8_t id, const Bytes& contents) {
    out.push_back(id);
    uleb(out, static_cast<std::uint32_t>(contents.size()));
    out.insert(out.end(), contents.begin(), contents.end());
}

constexpr std::uint8_t kI32 = 0x7F, kF32 = 0x7D;

// The import type of every host function the test module uses, with the argument types it declares and the type it answers (an i32, but for the few that
// hand a number back as an f32: display_number, player_number, entity_number, config_get_number).
Bytes funcType(const Bytes& params, std::uint8_t result = kI32) {
    Bytes type;
    type.push_back(0x60);  // func
    uleb(type, static_cast<std::uint32_t>(params.size()));
    for (const std::uint8_t param : params) type.push_back(param);
    uleb(type, 1);        // one result
    type.push_back(result);
    return type;
}

struct Import {
    const char* module;
    const char* name;
    Bytes params;                    // what it declares, in order
    std::uint8_t result = kI32;      // i32 unless the host function answers an f32 (player_number, entity_number)
};

// A string the module's data segments hold, at a fixed address (the body points at it with an i32.const).
struct Segment {
    std::uint32_t at;
    std::string text;
};

// The module the tests use. `body` decides what it does; `manifest` (JSON) goes in its falcon.mod custom section when it is not empty.
const char* const kBlockName = "test_block";        // data segment at 0
const char* const kHudText = "Hello from a mod";    // at 16
const char* const kKeyName = "key.test.one";         // at 40
const char* const kKeyCategory = "key.categories.misc";  // at 64

// The four strings the module's data segments hold, named once so that their lengths are never hand-counted.
Bytes buildModule(const std::string& manifest, const Bytes& body, const std::vector<Import>& imports, bool declareMemory = true, bool withStart = false,
                  const std::vector<Segment>& extraData = {}, std::uint32_t i32Locals = 0) {
    Bytes out{0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00};  // "\0asm", version 1

    // types: 0 is the export, then one for each distinct signature the imports declare
    std::vector<Bytes> signatures{funcType({kI32, kI32, kI32})};
    std::vector<std::uint32_t> importTypes;
    for (const Import& entry : imports) {
        const Bytes type = funcType(entry.params, entry.result);
        std::size_t index = 0;
        while (index < signatures.size() && signatures[index] != type) ++index;
        if (index == signatures.size()) signatures.push_back(type);
        importTypes.push_back(static_cast<std::uint32_t>(index));
    }
    Bytes types;
    uleb(types, static_cast<std::uint32_t>(signatures.size()));
    for (const Bytes& signature : signatures) types.insert(types.end(), signature.begin(), signature.end());
    section(out, 1, types);

    Bytes importSection;
    uleb(importSection, static_cast<std::uint32_t>(imports.size()));
    for (std::size_t i = 0; i < imports.size(); ++i) {
        string(importSection, imports[i].module);
        string(importSection, imports[i].name);
        importSection.push_back(0x00);  // a function
        uleb(importSection, importTypes[i]);
    }
    section(out, 2, importSection);

    Bytes functions;
    uleb(functions, 1);
    uleb(functions, 0);  // the export's type
    section(out, 3, functions);

    if (declareMemory) {
        Bytes memory;
        uleb(memory, 1);
        memory.push_back(0x01);  // (it has a maximum)
        uleb(memory, 1);         // 1 page now
        uleb(memory, 1);         // 1 page at most
        section(out, 5, memory);
    }

    Bytes exports;
    uleb(exports, 1);
    string(exports, "falcon_on_event");
    exports.push_back(0x00);                            // a function
    uleb(exports, static_cast<std::uint32_t>(imports.size()));  // (the imports come first in the function index space)
    section(out, 7, exports);

    if (withStart) {
        Bytes start;
        uleb(start, 0);  // the first function runs at load
        section(out, 8, start);
    }

    // The body: the locals it declares (i32s, after the three parameters), the instructions, then end.
    Bytes code;
    uleb(code, 1);  // one body
    Bytes entry;
    if (i32Locals == 0) {
        entry.push_back(0x00);  // no locals
    } else {
        entry.push_back(0x01);  // one group of them
        uleb(entry, i32Locals);
        entry.push_back(kI32);
    }
    entry.insert(entry.end(), body.begin(), body.end());
    uleb(code, static_cast<std::uint32_t>(entry.size()));
    code.insert(code.end(), entry.begin(), entry.end());
    section(out, 10, code);

    // The data segments: the four strings above, then whatever the module is given.
    Bytes data;
    uleb(data, static_cast<std::uint32_t>(4 + extraData.size()));
    const auto segment = [&data](std::uint32_t at, const std::string& text) {
        data.push_back(0x00);  // the memory at index 0
        data.push_back(0x41);  // i32.const
        sleb(data, static_cast<std::int32_t>(at));
        data.push_back(0x0B);  // end of the offset expression
        uleb(data, static_cast<std::uint32_t>(text.size()));
        data.insert(data.end(), text.begin(), text.end());
    };
    segment(0, kBlockName);
    segment(16, kHudText);
    segment(40, kKeyName);
    segment(64, kKeyCategory);
    for (const Segment& extra : extraData) segment(extra.at, extra.text);
    section(out, 11, data);

    if (!manifest.empty()) {
        Bytes custom;
        string(custom, falcon::wasm::kManifestSection);
        custom.insert(custom.end(), manifest.begin(), manifest.end());
        section(out, 0, custom);
    }
    return out;
}

// i32.const / call / drop, the three instructions the test body needs.
void pushI32(Bytes& body, std::int32_t value) {
    body.push_back(0x41);
    sleb(body, value);
}
void pushF32(Bytes& body, float value) {
    body.push_back(0x43);
    f32(body, value);
}
void call(Bytes& body, std::uint32_t index) {
    body.push_back(0x10);
    uleb(body, index);
}
void drop(Bytes& body) { body.push_back(0x1A); }

const char* kManifest = R"({"id":"testmod","name":"Test Mod","version":"1.0.0","author":"Falcon","description":"A mod built from bytes.",
                             "api_version":1,"permissions":["registry","hud","keys"]})";

// The body every event runs: register a block and a key, and draw a line. Straight-line code, so it needs no control flow at all.
Bytes goodBody() {
    Bytes body;
    pushI32(body, 0);   // kBlockName
    pushI32(body, static_cast<std::int32_t>(std::strlen(kBlockName)));
    pushF32(body, 2.0f);  // hardness
    pushF32(body, 3.0f);  // resistance
    pushI32(body, 0);    // light
    pushI32(body, 0);    // flags
    call(body, 0);       // falcon.register_block
    drop(body);
    pushI32(body, 40);  // kKeyName
    pushI32(body, static_cast<std::int32_t>(std::strlen(kKeyName)));
    pushI32(body, 64);  // kKeyCategory
    pushI32(body, static_cast<std::int32_t>(std::strlen(kKeyCategory)));
    pushI32(body, 71);   // GLFW_KEY_G
    pushI32(body, 0);    // not a mouse button
    call(body, 1);       // falcon.register_key
    drop(body);
    pushI32(body, 1);    // centred
    pushI32(body, 10);   // x
    pushI32(body, 10);   // y
    pushI32(body, -1);   // white
    pushI32(body, 1);    // with a shadow
    pushI32(body, 16);  // kHudText
    pushI32(body, static_cast<std::int32_t>(std::strlen(kHudText)));
    call(body, 2);       // falcon.hud_text
    drop(body);
    pushI32(body, 0);    // the event's answer
    body.push_back(0x0B);  // end
    return body;
}

// A body that traps: `unreachable`, which is what a broken mod does (a panic, a bad index, a division by zero).
Bytes trapBody() {
    Bytes body;
    body.push_back(0x00);  // unreachable
    pushI32(body, 0);
    body.push_back(0x0B);
    return body;
}

// ---- the calls the API grew (particles, displays and the overlays) ------------------------------------------------------------------

void localGet(Bytes& body, std::uint32_t index) {
    body.push_back(0x20);
    uleb(body, index);
}
void localSet(Bytes& body, std::uint32_t index) {
    body.push_back(0x21);
    uleb(body, index);
}
void callDrop(Bytes& body, std::uint32_t index) {
    call(body, index);
    drop(body);
}
// if (i32 on the stack is not zero) ... end
void ifVoid(Bytes& body) {
    body.push_back(0x04);  // if
    body.push_back(0x40);  // no result
}
void endBlock(Bytes& body) { body.push_back(0x0B); }

// Where the strings of a module that calls the new functions are (`extraData` below).
constexpr std::uint32_t kParticleAt = 128;  // "flame"
constexpr std::uint32_t kStoneAt = 144;     // "minecraft:stone"
constexpr std::uint32_t kDiamondAt = 160;   // "minecraft:diamond"
constexpr std::uint32_t kBarAt = 176;       // "drain"
constexpr std::uint32_t kBarNameAt = 192;   // "Blackhole"
constexpr std::uint32_t kTitleAt = 208;     // "The End"
constexpr std::uint32_t kSubtitleAt = 224;  // "of everything"
constexpr std::uint32_t kActionAt = 240;    // "sucked in"
constexpr std::uint32_t kBadKeyAt = 256;    // "p_bad"
constexpr std::uint32_t kFullKeyAt = 272;   // "p_full"
constexpr std::uint32_t kChangedAt = 288;   // "changed"

const std::vector<Segment> kNewData{{kParticleAt, "flame"},      {kStoneAt, "minecraft:stone"}, {kDiamondAt, "minecraft:diamond"},
                                    {kBarAt, "drain"},           {kBarNameAt, "Blackhole"},     {kTitleAt, "The End"},
                                    {kSubtitleAt, "of everything"}, {kActionAt, "sucked in"},   {kBadKeyAt, "p_bad"},
                                    {kFullKeyAt, "p_full"},      {kChangedAt, "changed"}};

// The import index of every call the module makes: the imports come first in the function index space, in this order.
namespace allCalls {
constexpr std::uint32_t kParticles = 0;
constexpr std::uint32_t kSpawnBlock = 1;
constexpr std::uint32_t kTransform = 2;
constexpr std::uint32_t kText = 3;
constexpr std::uint32_t kTextStyle = 4;
constexpr std::uint32_t kBillboard = 5;
constexpr std::uint32_t kBrightness = 6;
constexpr std::uint32_t kModel = 7;
constexpr std::uint32_t kMove = 8;
constexpr std::uint32_t kRemove = 9;
constexpr std::uint32_t kTitle = 10;
constexpr std::uint32_t kActionBar = 11;
constexpr std::uint32_t kBossAdd = 12;
constexpr std::uint32_t kBossProgress = 13;
constexpr std::uint32_t kBossRemove = 14;
constexpr std::uint32_t kTitleClear = 15;
constexpr std::uint32_t kConfig = 16;
constexpr std::uint32_t kSpawnMod = 17;
}  // namespace allCalls

std::vector<Import> allImports() {
    return {
        {"falcon", "particles_spawn", {kI32, kI32, kF32, kF32, kF32, kF32, kF32, kF32, kI32, kF32, kF32, kF32, kF32, kI32, kI32}},
        {"falcon", "display_spawn_block", {kI32, kI32, kF32, kF32, kF32}},
        {"falcon", "display_set_transform", {kI32, kF32, kF32, kF32, kF32, kF32, kF32, kF32, kF32, kF32, kF32, kI32}},
        {"falcon", "display_set_text", {kI32, kI32, kI32}},
        {"falcon", "display_set_text_style", {kI32, kI32, kI32, kI32, kI32}},
        {"falcon", "display_set_billboard", {kI32, kI32}},
        {"falcon", "display_set_brightness", {kI32, kI32}},
        {"falcon", "display_set_model", {kI32, kI32, kI32, kI32, kF32, kF32}},
        {"falcon", "display_move", {kI32, kF32, kF32, kF32}},
        {"falcon", "display_remove", {kI32}},
        {"falcon", "title_show", {kI32, kI32, kI32, kI32, kI32, kI32, kI32}},
        {"falcon", "action_bar_set", {kI32, kI32}},
        {"falcon", "bossbar_add", {kI32, kI32, kI32, kI32, kF32, kI32, kI32}},
        {"falcon", "bossbar_progress", {kI32, kI32, kF32}},
        {"falcon", "bossbar_remove", {kI32, kI32}},
        {"falcon", "title_clear", {kI32}},
        {"falcon", "config_set_number", {kI32, kI32, kF32}},
        {"falcon", "display_spawn_mod", {kI32, kF32, kF32, kF32}},
    };
}

// "config_set_number(<key>, <status>)": the answer the last call gave, where the test can read it back from the mod's own settings file.
void probeStatus(Bytes& body, std::uint32_t keyAt, std::uint32_t keyLength) {
    pushI32(body, static_cast<std::int32_t>(keyAt));
    pushI32(body, static_cast<std::int32_t>(keyLength));
    localGet(body, 3);
    body.push_back(0xB2);  // f32.convert_i32_s
    callDrop(body, allCalls::kConfig);
}

// A particle burst's arguments, in the order the ABI takes them.
void burst(Bytes& body, std::int32_t nameAt, std::int32_t nameLength, float x, float y, float z, std::int32_t count, float spread, float speed,
           float lifetime, float size, std::int32_t colour, std::int32_t flags) {
    pushI32(body, nameAt);
    pushI32(body, nameLength);
    pushF32(body, x);
    pushF32(body, y);
    pushF32(body, z);
    pushF32(body, 0.0f);  // vx
    pushF32(body, 0.1f);  // vy
    pushF32(body, 0.0f);  // vz
    pushI32(body, count);
    pushF32(body, spread);
    pushF32(body, speed);
    pushF32(body, lifetime);
    pushF32(body, size);
    pushI32(body, colour);
    pushI32(body, flags);
}

// The body of the module that calls the new functions: only on kEventWorldLoad (a mod is loaded before there is a world, so that is the one event that has
// one), and only from kEventModEntityTick when the entity id and the tag the mod gave it are both right.
Bytes newSystemsBody() {
    Bytes body;
    localGet(body, 0);      // the event
    pushI32(body, 3);       // kEventWorldLoad
    body.push_back(0x46);   // i32.eq
    ifVoid(body);
    // a valid burst
    burst(body, static_cast<std::int32_t>(kParticleAt), 5, 8.5f, 70.0f, 8.5f, 64, 1.0f, 0.5f, 2.0f, 0.2f, 0x00FF8800, 1);
    callDrop(body, allCalls::kParticles);
    // a burst whose name is not in the module's memory: the answer is kErrRange, and it is written to the mod's settings
    burst(body, 0x7FFFFFF0, 64, 0.0f, 0.0f, 0.0f, 1, 0.0f, 0.0f, 1.0f, 0.2f, 0x00FFFFFF, 0);
    call(body, allCalls::kParticles);
    localSet(body, 3);
    probeStatus(body, kBadKeyAt, 5);
    // a burst over the per-call cap: refused as a whole, kErrFull
    burst(body, static_cast<std::int32_t>(kParticleAt), 5, 0.0f, 0.0f, 0.0f, 100000, 0.0f, 0.0f, 1.0f, 0.2f, 0x00FFFFFF, 0);
    call(body, allCalls::kParticles);
    localSet(body, 3);
    probeStatus(body, kFullKeyAt, 6);
    // a block display, then every part of it changed, then moved, then removed (the id the host hands out is 41)
    pushI32(body, static_cast<std::int32_t>(kStoneAt));
    pushI32(body, 15);  // "minecraft:stone"
    pushF32(body, 10.0f);
    pushF32(body, 64.0f);
    pushF32(body, 10.0f);
    callDrop(body, allCalls::kSpawnBlock);
    pushI32(body, 41);
    pushF32(body, 0.0f);
    pushF32(body, 0.0f);
    pushF32(body, 0.0f);
    pushF32(body, 0.0f);
    pushF32(body, 0.3827f);  // a quarter turn about y, as a quaternion (x, y, z, w)
    pushF32(body, 0.0f);
    pushF32(body, 0.9239f);
    pushF32(body, 2.0f);
    pushF32(body, 2.0f);
    pushF32(body, 2.0f);
    pushI32(body, 5);  // eased over five ticks
    callDrop(body, allCalls::kTransform);
    pushI32(body, 41);
    pushI32(body, static_cast<std::int32_t>(kChangedAt));
    pushI32(body, 7);  // "changed"
    callDrop(body, allCalls::kText);
    pushI32(body, 41);
    pushI32(body, 0x40000000);  // a quarter-opaque black background
    pushI32(body, 200);         // opacity
    pushI32(body, 150);         // line width
    pushI32(body, 3);           // a shadow, and drawn through blocks
    callDrop(body, allCalls::kTextStyle);
    pushI32(body, 41);
    pushI32(body, 3);  // kBillboardCenter
    callDrop(body, allCalls::kBillboard);
    pushI32(body, 41);
    pushI32(body, 240);  // (block << 4) | sky
    callDrop(body, allCalls::kBrightness);
    pushI32(body, 41);
    pushI32(body, 2);  // kModelBlock
    pushI32(body, static_cast<std::int32_t>(kStoneAt));
    pushI32(body, 15);
    pushF32(body, 2.0f);   // scale
    pushF32(body, 45.0f);  // yaw
    callDrop(body, allCalls::kModel);
    pushI32(body, 41);
    pushF32(body, 12.5f);
    pushF32(body, 65.0f);
    pushF32(body, 12.5f);
    callDrop(body, allCalls::kMove);
    pushI32(body, 41);
    callDrop(body, allCalls::kRemove);
    // a mod entity of its own, which the host ticks with kEventModEntityTick (the id it is given is 42)
    pushI32(body, 7);  // its tag
    pushF32(body, 0.0f);
    pushF32(body, 65.0f);
    pushF32(body, 0.0f);
    callDrop(body, allCalls::kSpawnMod);  // display_spawn_mod
    pushI32(body, 42);
    pushI32(body, 1);  // kModelItem
    pushI32(body, static_cast<std::int32_t>(kDiamondAt));
    pushI32(body, 17);
    pushF32(body, 1.5f);
    pushF32(body, 0.0f);
    callDrop(body, allCalls::kModel);
    // the overlays: a title with its subtitle and times, the action bar line, and a boss bar by id
    pushI32(body, static_cast<std::int32_t>(kTitleAt));
    pushI32(body, 7);  // "The End"
    pushI32(body, static_cast<std::int32_t>(kSubtitleAt));
    pushI32(body, 13);  // "of everything"
    pushI32(body, 10);  // fade in
    pushI32(body, 40);  // stay
    pushI32(body, 20);  // fade out
    callDrop(body, allCalls::kTitle);
    pushI32(body, static_cast<std::int32_t>(kActionAt));
    pushI32(body, 9);  // "sucked in"
    callDrop(body, allCalls::kActionBar);
    pushI32(body, static_cast<std::int32_t>(kBarAt));
    pushI32(body, 5);  // "drain"
    pushI32(body, static_cast<std::int32_t>(kBarNameAt));
    pushI32(body, 9);  // "Blackhole"
    pushF32(body, 0.5f);
    pushI32(body, 2);  // red
    pushI32(body, 3);  // notched_12
    callDrop(body, allCalls::kBossAdd);
    pushI32(body, static_cast<std::int32_t>(kBarAt));
    pushI32(body, 5);
    pushF32(body, 0.75f);
    callDrop(body, allCalls::kBossProgress);
    pushI32(body, static_cast<std::int32_t>(kBarAt));
    pushI32(body, 5);
    callDrop(body, allCalls::kBossRemove);
    pushI32(body, 1);  // reset: take it away now
    callDrop(body, allCalls::kTitleClear);
    endBlock(body);
    // kEventModEntityTick: its own entity, by id and tag
    localGet(body, 0);
    pushI32(body, 17);    // kEventModEntityTick
    body.push_back(0x46);  // i32.eq
    ifVoid(body);
    localGet(body, 1);    // a0: the entity's id
    pushI32(body, 42);
    body.push_back(0x46);  // i32.eq
    localGet(body, 2);     // a1: the tag the mod gave it when it summoned it
    pushI32(body, 7);
    body.push_back(0x46);  // i32.eq
    body.push_back(0x71);  // i32.and: both must hold, or the entity is not this mod's own
    ifVoid(body);
    pushI32(body, 42);
    pushF32(body, 30.0f);
    pushF32(body, 65.0f);
    pushF32(body, 30.0f);
    callDrop(body, allCalls::kMove);
    endBlock(body);
    endBlock(body);
    pushI32(body, 0);
    body.push_back(0x0B);  // end of the function
    return body;
}

// The signatures of the first module's three imports (register_block, register_key, hud_text).
const Bytes kBlockParams{kI32, kI32, kF32, kF32, kI32, kI32};
const Bytes kKeyParams(6, kI32);
const Bytes kHudParams(7, kI32);
const Bytes kThreeParams(3, kI32);

std::vector<Import> goodImports() {
    return {{"falcon", "register_block", kBlockParams}, {"falcon", "register_key", kKeyParams}, {"falcon", "hud_text", kHudParams}};
}

void writeFile(const fs::path& file, const Bytes& bytes) {
    std::error_code ignored;
    fs::create_directories(file.parent_path(), ignored);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

// ---- the second half of the API: definitions, recipes, the world, the player, the storage, entities and emitters ---------------------------
// The same hand-written module, calling every group of version 2. The records a definition is made of (api.hpp's BlockDefRecord, ItemDefRecord, the model
// part's and the emitter's) are written into the module's data segments as little-endian words, exactly as a C or Rust mod would put them in its memory.
// Each answer the test cares about is written into the mod's own settings with config_set_number, which is how a value crosses back to the test.

namespace half2 {

using Text = Segment;
// Every string the module uses, and where it sits.
constexpr std::uint32_t kBlockName = 288;     // "ruby_block"
constexpr std::uint32_t kItemName = 352;      // "ruby"
constexpr std::uint32_t kSound = 416;         // "amethyst_block"
constexpr std::uint32_t kDropItem = 480;      // "minecraft:diamond"
constexpr std::uint32_t kRow = 544;           // "RR"
constexpr std::uint32_t kRedstone = 576;      // "minecraft:redstone"
constexpr std::uint32_t kTorch = 640;         // "minecraft:torch"
constexpr std::uint32_t kPlanks = 704;        // "minecraft:planks"
constexpr std::uint32_t kRawIron = 768;       // "minecraft:raw_iron"
constexpr std::uint32_t kIronIngot = 832;     // "minecraft:iron_ingot"
constexpr std::uint32_t kWater = 896;         // "water"
constexpr std::uint32_t kStrength = 960;      // "strength"
constexpr std::uint32_t kType = 1024;         // "blob"
constexpr std::uint32_t kTexture = 1088;      // "minecraft:textures/block/quartz_block_side.png"
constexpr std::uint32_t kFlame = 1440;        // "flame"
constexpr std::uint32_t kDataKey = 1504;      // "k"
constexpr std::uint32_t kDataValue = 1536;    // "v"
constexpr std::uint32_t kGold = 2688;         // "minecraft:gold_block"
constexpr std::uint32_t kBowl = 2752;         // "minecraft:bowl"
// Records and buffers.
constexpr std::uint32_t kBlockRecord = 128;   // 52 bytes
constexpr std::uint32_t kItemRecord = 192;    // 80 bytes
constexpr std::uint32_t kPartRecord = 1152;   // 80 bytes
constexpr std::uint32_t kEmitterRecord = 1248;  // 164 bytes
constexpr std::uint32_t kRayNumbers = 2176;   // 32 bytes out
constexpr std::uint32_t kBuffer = 2304;       // 64 bytes out: a biome, a block state, a ray's block, a data value
constexpr std::uint32_t kItemId = 2400;       // 64 bytes out: the item in a slot
// The keys each answer is written to (read back from the mod's config file).
constexpr std::uint32_t kProbeRecipe = 1600, kProbeBadPointer = 1632, kProbeWorld = 1664, kProbeFill = 1696, kProbeLight = 1728, kProbeEntity = 1760,
                          kProbePlayer = 1792, kProbeData = 1824, kProbeGet = 1856, kProbeRemove = 1888, kProbeEmitter = 1920, kProbeHurt = 1952,
                          kProbeHealth = 1984, kProbeEntityHealth = 2016;
constexpr std::int32_t kBlockRecordSize = 48;  // (api.hpp's BlockDefRecord: eleven words and the size)

// The words of a record: the size word first, then the little-endian words the caller gives.
std::string record(const std::vector<std::uint32_t>& words) {
    Bytes out;
    const auto push = [&out](std::uint32_t value) {
        for (int byte = 0; byte < 4; ++byte) out.push_back(static_cast<std::uint8_t>((value >> (byte * 8)) & 0xFFu));
    };
    push(static_cast<std::uint32_t>((words.size() + 1) * 4));
    for (const std::uint32_t word : words) push(word);
    return std::string(out.begin(), out.end());
}

std::uint32_t bitsOf(float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

constexpr std::uint32_t kBlockFlags = falcon::wasm::kBlockFlagRequiresTool | falcon::wasm::kBlockFlagFlammable | falcon::wasm::kBlockFlagTicksEveryTick |
                                       falcon::wasm::kBlockFlagCollision;
constexpr std::uint32_t kItemFlags = falcon::wasm::kItemFlagIsTool | falcon::wasm::kItemFlagConsumable | falcon::wasm::kItemFlagFireResistant;

std::vector<Segment> data() {
    std::vector<Segment> out{{kBlockName, "ruby_block"}, {kItemName, "ruby"},  {kSound, "amethyst_block"}, {kDropItem, "minecraft:diamond"},
                             {kRow, "RR"},              {kRedstone, "minecraft:redstone"}, {kTorch, "minecraft:torch"}, {kPlanks, "minecraft:planks"},
                             {kRawIron, "minecraft:raw_iron"}, {kIronIngot, "minecraft:iron_ingot"}, {kWater, "water"}, {kStrength, "strength"},
                             {kType, "blob"},           {kTexture, "minecraft:textures/block/quartz_block_side.png"}, {kFlame, "flame"},
                             {kDataKey, "k"},           {kDataValue, "v"}, {kGold, "minecraft:gold_block"}, {kBowl, "minecraft:bowl"},
                             {kProbeRecipe, "s_recipe"}, {kProbeBadPointer, "s_badptr"}, {kProbeWorld, "s_world"}, {kProbeFill, "s_fill"},
                             {kProbeLight, "s_light"},  {kProbeEntity, "s_entity"}, {kProbePlayer, "s_player"}, {kProbeData, "s_data"},
                             {kProbeGet, "s_getlen"},   {kProbeRemove, "s_remove"}, {kProbeEmitter, "s_emit"}, {kProbeHurt, "s_ehurt"},
                             {kProbeHealth, "s_health"}, {kProbeEntityHealth, "s_ehp"}};
    // A block that needs a pickaxe of iron to drop anything, that burns, and that ticks every game tick.
    out.push_back({kBlockRecord, record({bitsOf(2.0f), bitsOf(3.0f), 7, kBlockFlags, 1, 5, 2, 5, 20, 0, 27})});
    // A tool that is also a food: 16 a stack, 250 uses, uncommon, six attack damage, armour on the legs and in the off hand, a fuel, an effect.
    out.push_back({kItemRecord, record({16, 250, 1, kItemFlags, bitsOf(6.0f), bitsOf(-2.4f), bitsOf(3.0f), bitsOf(1.0f), 3, 6, 22, 1600,
                                        bitsOf(1.2f), 1, 6, bitsOf(9.6f), 0, 2, 0xFFFFFFFFu /* -1: not a block item */})});
    // One box of a mod's own model: the game's model space, a post an eighth of a turn round, tinted orange.
    out.push_back({kPartRecord, record({0, 0, 0, 0, bitsOf(0.7853982f), 0, bitsOf(-4.0f), bitsOf(-24.0f), bitsOf(-4.0f), bitsOf(8.0f), bitsOf(24.0f),
                                        bitsOf(8.0f), 1, bitsOf(0.7f), bitsOf(0.4f), 0, 0, 16, 16})});
    // An emitter: a ring of flame that spins, ten a tick, for half a minute.
    out.push_back({kEmitterRecord, record({4 /*ring*/, 3 /*orbit*/, 0 /*world*/, bitsOf(1.0f), bitsOf(70.0f), bitsOf(2.0f), 0, 1, 0, bitsOf(1.5f),
                                           bitsOf(1.0f), bitsOf(0.5f), bitsOf(0.5f), bitsOf(0.5f), 0, 0, 0, bitsOf(10.0f),
                                           bitsOf(0.05f), bitsOf(0.5f), 0, bitsOf(0.5f), bitsOf(1.0f), bitsOf(0.1f), bitsOf(0.3f), 0x00FF8000u,
                                           0x00000000u, bitsOf(1.0f), 0, bitsOf(0.02f), bitsOf(0.98f), bitsOf(0.7f), 0, 0, 0, 0, 0, 0,
                                           bitsOf(30.0f), 0xFFFFFFFFu /* -1: the name's own sprites */})});
    return out;
}

// The import indices, in the order allImports lists them.
namespace call2 {
constexpr std::uint32_t kBlockDefine = 0, kBlockSetText = 1, kBlockAddDrop = 2, kItemDefine = 3, kItemSetText = 4, kRecipeShaped = 5,
                       kRecipeShapedRow = 6, kRecipeShapedKey = 7, kRecipeShapeless = 8, kRecipeShapelessAdd = 9, kRecipeCooking = 10,
                       kRecipeBrewing = 11, kWorldSetBlock = 12, kWorldFill = 13, kWorldLight = 14, kWorldBiome = 15, kWorldBlockState = 16,
                       kWorldRaycast = 17, kPlayerNumber = 18, kPlayerSetNumber = 19, kPlayerSlot = 20, kPlayerGive = 21, kDataSet = 22,
                       kDataGet = 23, kDataRemove = 24, kEntitySpawn = 25, kEntitySetModel = 26, kEntitySetText = 27, kEntityModelPart = 28,
                       kEntityMove = 29, kEntityNumber = 30, kEntityHurt = 31, kEntityRemove = 32, kEmitterAdd = 33, kEmitterMove = 34,
                       kEmitterRemove = 35, kConfig = 36;
}  // namespace call2

std::vector<Import> imports() {
    return {
        {"falcon", "block_define", {kI32, kI32, kI32, kI32}},
        {"falcon", "block_set_text", {kI32, kI32, kI32, kI32}},
        {"falcon", "block_add_drop", {kI32, kI32, kI32, kI32, kI32, kF32}},
        {"falcon", "item_define", {kI32, kI32, kI32, kI32}},
        {"falcon", "item_set_text", {kI32, kI32, kI32, kI32}},
        {"falcon", "recipe_shaped", {kI32, kI32, kI32, kI32, kI32}},
        {"falcon", "recipe_shaped_row", {kI32, kI32, kI32}},
        {"falcon", "recipe_shaped_key", {kI32, kI32, kI32, kI32}},
        {"falcon", "recipe_shapeless", {kI32, kI32, kI32, kI32, kI32}},
        {"falcon", "recipe_shapeless_add", {kI32, kI32, kI32}},
        {"falcon", "recipe_cooking", {kI32, kI32, kI32, kI32, kI32, kI32, kI32, kF32}},
        {"falcon", "recipe_brewing", {kI32, kI32, kI32, kI32, kI32, kI32}},
        {"falcon", "world_set_block", {kI32, kI32, kI32, kI32, kI32}},
        {"falcon", "world_fill", {kI32, kI32, kI32, kI32, kI32, kI32, kI32, kI32, kI32, kI32, kI32}},
        {"falcon", "world_light", {kI32, kI32, kI32}},
        {"falcon", "world_biome", {kI32, kI32, kI32, kI32, kI32}},
        {"falcon", "world_block_state", {kI32, kI32, kI32, kI32, kI32}},
        {"falcon", "world_raycast", {kF32, kF32, kF32, kF32, kF32, kF32, kF32, kI32, kI32, kI32}},
        {"falcon", "player_number", {kI32}, kF32},
        {"falcon", "player_set_number", {kI32, kF32}},
        {"falcon", "player_slot", {kI32, kI32, kI32, kI32}},
        {"falcon", "player_give", {kI32, kI32, kI32}},
        {"falcon", "data_set", {kI32, kI32, kI32, kI32}},
        {"falcon", "data_get", {kI32, kI32, kI32, kI32}},
        {"falcon", "data_remove", {kI32, kI32}},
        {"falcon", "entity_spawn", {kI32, kI32, kF32, kF32, kF32, kI32}},
        {"falcon", "entity_set_model", {kI32, kI32, kI32, kI32}},
        {"falcon", "entity_set_text", {kI32, kI32, kI32, kI32}},
        {"falcon", "entity_model_part", {kI32, kI32, kI32, kI32}},
        {"falcon", "entity_move", {kI32, kF32, kF32, kF32}},
        {"falcon", "entity_number", {kI32, kI32}, kF32},
        {"falcon", "entity_hurt", {kI32, kF32, kI32}},
        {"falcon", "entity_remove", {kI32}},
        {"falcon", "emitter_add", {kI32, kI32, kI32, kI32}},
        {"falcon", "emitter_move", {kI32, kF32, kF32, kF32}},
        {"falcon", "emitter_remove", {kI32}},
        {"falcon", "config_set_number", {kI32, kI32, kF32}},
    };
}

void text(Bytes& body, std::uint32_t at, const char* value) {
    pushI32(body, static_cast<std::int32_t>(at));
    pushI32(body, static_cast<std::int32_t>(std::strlen(value)));
}

// The answer of the call just made (left in local 3) into one of the mod's settings.
void probe(Bytes& body, std::uint32_t keyAt, const char* key) {
    pushI32(body, static_cast<std::int32_t>(keyAt));
    pushI32(body, static_cast<std::int32_t>(std::strlen(key)));
    localGet(body, 3);
    body.push_back(0xB2);  // f32.convert_i32_s
    callDrop(body, call2::kConfig);
}

// The same for an answer that is in another local (an id the module keeps, rather than the last call's status).
void probeLocal(Bytes& body, std::uint32_t keyAt, const char* key, std::uint32_t local) {
    pushI32(body, static_cast<std::int32_t>(keyAt));
    pushI32(body, static_cast<std::int32_t>(std::strlen(key)));
    localGet(body, local);
    body.push_back(0xB2);
    callDrop(body, call2::kConfig);
}

// A straight line of calls through the whole of version 2, on kEventWorldLoad only. Local 3 and 4 hold the handles it works with.
Bytes body() {
    Bytes out;
    localGet(out, 0);
    pushI32(out, 3);  // kEventWorldLoad
    out.push_back(0x46);
    ifVoid(out);

    // ---- the definitions ----
    pushI32(out, static_cast<std::int32_t>(kBlockRecord));
    pushI32(out, kBlockRecordSize);
    text(out, kBlockName, "ruby_block");
    call(out, call2::kBlockDefine);
    localSet(out, 3);  // the block's handle
    localGet(out, 3);
    pushI32(out, 0);  // kBlockTextSound
    text(out, kSound, "amethyst_block");
    callDrop(out, call2::kBlockSetText);
    localGet(out, 3);
    text(out, kDropItem, "minecraft:diamond");
    pushI32(out, 1);
    pushI32(out, 3);
    pushF32(out, 0.5f);
    callDrop(out, call2::kBlockAddDrop);
    pushI32(out, static_cast<std::int32_t>(kItemRecord));
    pushI32(out, 80);
    text(out, kItemName, "ruby");
    call(out, call2::kItemDefine);
    localSet(out, 4);  // the item's handle
    localGet(out, 4);
    pushI32(out, 0);  // kItemTextUseRemainder
    text(out, kBowl, "minecraft:bowl");
    callDrop(out, call2::kItemSetText);

    // ---- the recipes: a shaped one, a shapeless one, a cooking one, a brewing one, and a bad one ----
    text(out, kTorch, "minecraft:torch");
    pushI32(out, 3);  // a craft gives three
    pushI32(out, 0);  // (no group)
    pushI32(out, 0);
    call(out, call2::kRecipeShaped);
    localSet(out, 3);
    localGet(out, 3);
    text(out, kRow, "RR");
    callDrop(out, call2::kRecipeShapedRow);
    localGet(out, 3);
    pushI32(out, 'R');
    text(out, kRedstone, "minecraft:redstone");
    callDrop(out, call2::kRecipeShapedKey);
    text(out, kPlanks, "minecraft:planks");
    pushI32(out, 1);
    pushI32(out, 0);
    pushI32(out, 0);
    call(out, call2::kRecipeShapeless);
    localSet(out, 3);
    localGet(out, 3);
    text(out, kRedstone, "minecraft:redstone");
    callDrop(out, call2::kRecipeShapelessAdd);
    pushI32(out, 0);  // smelting
    text(out, kRawIron, "minecraft:raw_iron");
    text(out, kIronIngot, "minecraft:iron_ingot");
    pushI32(out, 1);
    pushI32(out, 200);
    pushF32(out, 0.7f);
    callDrop(out, call2::kRecipeCooking);
    text(out, kWater, "water");
    text(out, kRedstone, "minecraft:redstone");
    text(out, kStrength, "strength");
    callDrop(out, call2::kRecipeBrewing);
    // A recipe with no name at all: the host refuses it (kErrInvalid), and nothing is added.
    pushI32(out, 0);  // (a name of no bytes)
    pushI32(out, 0);
    pushI32(out, 1);
    pushI32(out, 0);
    pushI32(out, 0);
    call(out, call2::kRecipeShaped);
    localSet(out, 3);
    probe(out, kProbeRecipe, "s_recipe");

    // ---- the world ----
    pushI32(out, 3);
    pushI32(out, 70);
    pushI32(out, 5);
    text(out, kGold, "minecraft:gold_block");
    call(out, call2::kWorldSetBlock);
    localSet(out, 3);
    probe(out, kProbeWorld, "s_world");
    pushI32(out, 0);
    pushI32(out, 64);
    pushI32(out, 0);
    pushI32(out, 1);
    pushI32(out, 64);
    pushI32(out, 1);
    text(out, kGold, "minecraft:gold_block");
    pushI32(out, 0);  // replace
    pushI32(out, 0);
    pushI32(out, 0);
    call(out, call2::kWorldFill);
    localSet(out, 3);
    probe(out, kProbeFill, "s_fill");
    pushI32(out, 1);
    pushI32(out, 2);
    pushI32(out, 3);
    call(out, call2::kWorldLight);
    localSet(out, 3);
    probe(out, kProbeLight, "s_light");
    pushI32(out, 1);
    pushI32(out, 2);
    pushI32(out, 3);
    pushI32(out, static_cast<std::int32_t>(kBuffer));
    pushI32(out, 64);
    callDrop(out, call2::kWorldBiome);
    pushF32(out, 0.0f);  // a ray down +z, five blocks
    pushF32(out, 0.0f);
    pushF32(out, 0.0f);
    pushF32(out, 0.0f);
    pushF32(out, 0.0f);
    pushF32(out, 1.0f);
    pushF32(out, 5.0f);
    pushI32(out, static_cast<std::int32_t>(kRayNumbers));
    pushI32(out, static_cast<std::int32_t>(kBuffer));
    pushI32(out, 64);
    callDrop(out, call2::kWorldRaycast);
    // A buffer outside the module's memory: the answer is kErrRange, and nothing is written anywhere.
    pushI32(out, 0);
    pushI32(out, 0);
    pushI32(out, 0);
    pushI32(out, 0x7FFFFFF0);
    pushI32(out, 64);
    call(out, call2::kWorldBlockState);
    localSet(out, 3);
    probe(out, kProbeBadPointer, "s_badptr");

    // ---- the player ----
    // A read whose answer is an f32: it is left on the stack for config_set_number to take as its value (the host function answers in the value's own
    // type, so an f32 result is what the module has to declare for it).
    pushI32(out, static_cast<std::int32_t>(kProbeHealth));
    pushI32(out, 8);  // "s_health"
    pushI32(out, falcon::wasm::kPlayerHealth);
    call(out, call2::kPlayerNumber);
    callDrop(out, call2::kConfig);
    pushI32(out, falcon::wasm::kPlayerHealth);
    pushF32(out, 15.0f);
    call(out, call2::kPlayerSetNumber);
    localSet(out, 3);
    probe(out, kProbePlayer, "s_player");
    pushI32(out, 0);  // the first hotbar slot
    pushI32(out, static_cast<std::int32_t>(kRayNumbers));  // the count goes here
    pushI32(out, static_cast<std::int32_t>(kItemId));      // and the item's id here
    pushI32(out, 64);
    callDrop(out, call2::kPlayerSlot);
    text(out, kTorch, "minecraft:torch");
    pushI32(out, 5);
    callDrop(out, call2::kPlayerGive);

    // ---- what the mod keeps in the world ----
    text(out, kDataKey, "k");
    text(out, kDataValue, "v");
    call(out, call2::kDataSet);
    localSet(out, 3);
    probe(out, kProbeData, "s_data");
    text(out, kDataKey, "k");
    pushI32(out, static_cast<std::int32_t>(kBuffer));
    pushI32(out, 64);
    call(out, call2::kDataGet);
    localSet(out, 3);
    probe(out, kProbeGet, "s_getlen");
    text(out, kDataKey, "k");
    call(out, call2::kDataRemove);
    localSet(out, 3);
    probe(out, kProbeRemove, "s_remove");

    // ---- a real entity of its own: spawned, given a model of its own boxes, moved, hurt, taken away ----
    text(out, kType, "blob");
    pushF32(out, 1.0f);
    pushF32(out, 70.0f);
    pushF32(out, 2.0f);
    pushI32(out, 7);  // its tag
    call(out, call2::kEntitySpawn);
    localSet(out, 4);
    probeLocal(out, kProbeEntity, "s_entity", 4);
    localGet(out, 4);
    pushI32(out, falcon::wasm::kEntityModelCustom);
    pushI32(out, 0);
    pushI32(out, 0);
    callDrop(out, call2::kEntitySetModel);
    localGet(out, 4);
    pushI32(out, 1);  // the picture of its model
    text(out, kTexture, "minecraft:textures/block/quartz_block_side.png");
    callDrop(out, call2::kEntitySetText);
    localGet(out, 4);
    pushI32(out, 0);
    pushI32(out, static_cast<std::int32_t>(kPartRecord));
    pushI32(out, 80);
    callDrop(out, call2::kEntityModelPart);
    localGet(out, 4);
    pushF32(out, 3.0f);
    pushF32(out, 70.0f);
    pushF32(out, 4.0f);
    callDrop(out, call2::kEntityMove);
    pushI32(out, static_cast<std::int32_t>(kProbeEntityHealth));
    pushI32(out, 5);  // "s_ehp"
    localGet(out, 4);
    pushI32(out, falcon::wasm::kEntityHealth);
    call(out, call2::kEntityNumber);
    callDrop(out, call2::kConfig);
    localGet(out, 4);
    pushF32(out, 2.0f);
    pushI32(out, falcon::wasm::kDamagePlayer);
    call(out, call2::kEntityHurt);
    localSet(out, 3);
    probe(out, kProbeHurt, "s_ehurt");
    localGet(out, 4);
    call(out, call2::kEntityRemove);
    localSet(out, 3);

    // ---- an emitter: made, moved, taken away ----
    text(out, kFlame, "flame");
    pushI32(out, static_cast<std::int32_t>(kEmitterRecord));
    pushI32(out, 164);
    call(out, call2::kEmitterAdd);
    localSet(out, 4);
    probeLocal(out, kProbeEmitter, "s_emit", 4);
    localGet(out, 4);
    pushF32(out, 1.0f);
    pushF32(out, 70.0f);
    pushF32(out, 2.0f);
    callDrop(out, call2::kEmitterMove);
    localGet(out, 4);
    callDrop(out, call2::kEmitterRemove);

    endBlock(out);
    pushI32(out, 0);
    out.push_back(0x0B);
    return out;
}

}  // namespace half2

// What a recording bridge saw of the second half, and what it answers: the test's stand-in for a GameSession.
struct BridgeLog2 {
    int blockWrites = 0, fills = 0, breaks = 0, explosions = 0, mobSpawns = 0;
    std::string lastState;
    int lastLight = 0;
    int playerWrites = 0, gives = 0, slots = 0;
    int damageReads = 0;  // (how often a slot's wear was asked for)
    std::map<std::string, std::string> data;
    std::vector<wasm::ModEntitySpec> spawned, updated;
    std::vector<std::string> movedTypes;
    int entityHurt = 0, entityRemoves = 0, nextEntityId = 300;
    std::vector<wasm::ModEmitterSpec> emitters;
    int emitterRemoves = 0, nextEmitterId = 500;
};

wasm::ModBridge recordingBridge2(BridgeLog2& log) {
    wasm::ModBridge bridge;
    bridge.worldOpen = [] { return true; };
    bridge.blockAt = [](int, int, int, std::string& name) {
        name = "minecraft:stone";
        return true;
    };
    bridge.blockState = [&log](int, int, int, std::string& name) {
        log.lastState = "minecraft:oak_stairs[facing=east]";
        name = log.lastState;
        return true;
    };
    bridge.setBlock = [&log](int, int, int, const std::string&) {
        ++log.blockWrites;
        return true;
    };
    bridge.spawnItem = [](const std::string&, int, double, double, double) { return true; };
    bridge.chat = [](const std::string&) {};
    bridge.playSound = [](const std::string&, float, float) {};
    bridge.keyDown = [](int) { return false; };
    bridge.playerNumber = [](int which) { return which == falcon::wasm::kPlayerHealth ? 20.0f : 7.0f; };
    bridge.worldText = [](int) { return std::string("minecraft:overworld"); };
    bridge.worldTime = [] { return std::int64_t(1200); };
    bridge.fill = [&log](int, int, int, int, int, int, const std::string&, int, const std::string&) {
        ++log.fills;
        return 4;
    };
    bridge.breakBlock = [&log](int, int, int) {
        ++log.breaks;
        return true;
    };
    bridge.explode = [&log](double, double, double, float, bool) {
        ++log.explosions;
        return 3;
    };
    bridge.spawnMob = [&log](const std::string&, double, double, double) {
        ++log.mobSpawns;
        return 91;
    };
    bridge.light = [&log](int, int, int, int& sky, int& block) {
        sky = 12;
        block = 5;
        log.lastLight = (sky << 8) | block;
        return true;
    };
    bridge.biome = [](int, int, int, std::string& name) {
        name = "minecraft:plains";
        return true;
    };
    bridge.topAt = [](int, int) { return 71; };
    bridge.raycast = [](const std::array<double, 3>&, const std::array<double, 3>&, double, wasm::ModWorldHit& hit) {
        hit.x = 1;
        hit.y = 2;
        hit.z = 3;
        hit.face = 4;
        hit.distance = 1.5;
        hit.place = {1, 3, 3};
        hit.block = "minecraft:gold_block";
        return true;
    };
    bridge.dimensionLoaded = [](int which) { return which == 0; };
    bridge.setPlayerNumber = [&log](int, float) {
        ++log.playerWrites;
        return true;
    };
    bridge.addExperience = [](int) { return true; };
    bridge.teleport = [](double, double, double, bool, float, float) { return true; };
    bridge.setVelocity = [](double, double, double) { return true; };
    bridge.playerSlot = [&log](int slot, std::string& item, int& count) {
        ++log.slots;
        if (slot < 0 || slot > 40) return -1;  // (the inventory's own slots, as the client answers: a slot past 40 is not there)
        if (slot != 0) return 0;
        item = "minecraft:stone";
        count = 3;
        return 1;
    };
    // Slot 36 is the boots and they are a quarter worn; a slot the inventory does not have is -1; the rest are empty.
    bridge.playerSlotDamage = [&log](int slot, int& damage, int& maxDamage) {
        ++log.damageReads;
        damage = 0;
        maxDamage = 0;
        if (slot < 0 || slot > 40) return -1;
        if (slot != 36) return 0;
        damage = 100;
        maxDamage = 400;
        return 1;
    };
    bridge.countItem = [](const std::string&) { return 5; };
    bridge.giveItem = [&log](const std::string&, int count) {
        ++log.gives;
        return count;
    };
    bridge.takeItem = [](const std::string&, int count) { return count; };
    bridge.setSlot = [](int, const std::string&, int) { return true; };
    bridge.dataGet = [&log](const std::string& mod, const std::string& key, std::string& value) {
        const auto it = log.data.find(mod + "/" + key);
        if (it == log.data.end()) return false;
        value = it->second;
        return true;
    };
    bridge.dataSet = [&log](const std::string& mod, const std::string& key, const std::string& value) {
        log.data[mod + "/" + key] = value;
        return wasm::kOk;
    };
    bridge.dataRemove = [&log](const std::string& mod, const std::string& key) { return log.data.erase(mod + "/" + key) != 0; };
    bridge.dataKeys = [&log](const std::string& mod) {
        std::vector<std::string> keys;
        for (const auto& entry : log.data) {
            if (entry.first.rfind(mod + "/", 0) == 0) keys.push_back(entry.first.substr(mod.size() + 1));
        }
        return keys;
    };
    bridge.spawnEntity = [&log](const std::string&, const wasm::ModEntitySpec& spec) {
        log.spawned.push_back(spec);
        return log.nextEntityId++;
    };
    bridge.updateEntity = [&log](int, const wasm::ModEntitySpec& spec) {
        log.updated.push_back(spec);
        return true;
    };
    bridge.moveEntity = [&log](int, double, double, double) {
        log.movedTypes.push_back("moved");
        return true;
    };
    bridge.removeEntity = [&log](int) {
        ++log.entityRemoves;
        return true;
    };
    bridge.entityNumber = [](int, int which) { return which == falcon::wasm::kEntityHealth ? 17.0f : 0.0f; };
    bridge.setEntityNumber = [](int, int, float) { return true; };
    bridge.setEntityFlag = [](int, int, bool) { return true; };
    bridge.hurtEntity = [&log](int, float amount, int source) {
        ++log.entityHurt;
        return amount > 0.0f && source >= 0;
    };
    bridge.validEntity = [](int) { return true; };
    bridge.addEmitter = [&log](const wasm::ModEmitterSpec& spec) {
        log.emitters.push_back(spec);
        return static_cast<std::uint32_t>(log.nextEmitterId++);
    };
    bridge.updateEmitter = [](std::uint32_t, const wasm::ModEmitterSpec&) { return true; };
    bridge.moveEmitter = [](std::uint32_t, double, double, double) { return true; };
    bridge.removeEmitter = [&log](std::uint32_t) {
        ++log.emitterRemoves;
        return true;
    };
    return bridge;
}

const char* const kSecondHalfManifest = R"({"id":"halves","name":"The Second Half","version":"2.0.0","api_version":2,
    "permissions":["events","registry","world","player","storage","entities","particles"]})";
// The same module, allowed to keep settings and to hear events and nothing else: every group of version 2 refuses it, and it is not trapped for asking.
const char* const kRefusedManifest = R"({"id":"halfrefused","name":"Refused","version":"2.0.0","api_version":2,"permissions":["events","storage"]})";

// The value one of the module's settings ended at (it writes them with config_set_number).
double settingOf(const nlohmann::json& settings, const char* key) {
    const auto all = settings.find("settings");
    if (all == settings.end() || !all->is_object()) return 0.0;
    const auto it = all->find(key);
    return it == all->end() || !it->is_object() ? 0.0 : it->value("number", 0.0);
}

void testSecondHalf() {
    using namespace falcon::wasm;
    if (!Runtime::compiledIn()) {
        std::printf("mods wasm: no WebAssembly runtime in this build, the version 2 tests are skipped\n");
        return;
    }
    const fs::path root = fs::temp_directory_path() / "falcon-wasm-tests-half";
    std::error_code ignored;
    fs::remove_all(root, ignored);
    fs::create_directories(root / "all" / "mods", ignored);
    fs::create_directories(root / "none" / "mods", ignored);
    writeFile(root / "all" / "mods" / "halves.wasm", buildModule(kSecondHalfManifest, half2::body(), half2::imports(), true, false, half2::data(), 2));
    writeFile(root / "none" / "mods" / "halfrefused.wasm", buildModule(kRefusedManifest, half2::body(), half2::imports(), true, false, half2::data(), 2));

    // ---- a mod that asked for everything the second half needs ----
    BridgeLog2 log;
    ModHost host({root / "all" / "mods"}, root / "all" / "config");
    host.scan();
    CHECK(host.find("halves") != nullptr && host.find("halves")->state == ModState::Loaded);
    host.setBridge(recordingBridge2(log));
    host.tick();  // (the bridge says a world is open: kEventWorldLoad runs the module)

    // The block and the item it defined, with the fields the records carry.
    const std::vector<ModBlockDef> blocks = host.blocks();
    CHECK(blocks.size() == 1);
    if (!blocks.empty()) {
        const ModBlockDef& block = blocks[0];
        CHECK(block.id == "halves:ruby_block" && block.hardness == 2.0f && block.resistance == 3.0f && block.light == 7);
        CHECK(block.requiresTool && block.flammable && block.ticksEveryTick && block.collision);
        CHECK(block.toolClass == 1 && block.toolTier == 5 && block.dropKind == 2 && block.igniteOdds == 5 && block.burnOdds == 20 && block.containerSlots == 27);
        CHECK(block.sound == "amethyst_block");
        CHECK(block.drops.size() == 1 && block.drops[0].item == "minecraft:diamond" && block.drops[0].min == 1 && block.drops[0].max == 3 && block.drops[0].chance == 0.5f);
    }
    const std::vector<ModItemDef> items = host.items();
    CHECK(items.size() == 1);
    if (!items.empty()) {
        const ModItemDef& item = items[0];
        CHECK(item.id == "halves:ruby" && item.maxStack == 16 && item.maxDamage == 250 && item.rarity == 1);
        CHECK(item.isTool && item.consumable && item.fireResistant && item.glint == false);
        CHECK(item.attackDamageBonus == 6.0f && item.attackSpeedBonus == -2.4f && item.armor == 3.0f && item.armorSlot == 3 && item.equipSlot == 6);
        CHECK(item.fuelBurnTicks == 1600 && item.foodNutrition == 6 && item.foodSaturation == 9.6f && item.useRemainder == "minecraft:bowl");
        CHECK(item.blockId.empty());  // (the record said -1: it is not a block item)
    }

    // The four recipes, and a fifth that was refused.
    const ModRecipes recipes = host.recipes();
    CHECK(recipes.shaped.size() == 1 && recipes.shapeless.size() == 1 && recipes.cooking.size() == 1 && recipes.brewing.size() == 1);
    if (recipes.shaped.size() == 1) {
        const ModShapedRecipeDef& shaped = recipes.shaped[0];
        CHECK(shaped.result == "minecraft:torch" && shaped.count == 3);
        CHECK(shaped.pattern == std::vector<std::string>{"RR"});
        CHECK(shaped.key.size() == 1 && shaped.key[0].first == 'R' && shaped.key[0].second == std::vector<std::string>{"minecraft:redstone"});
        CHECK(shaped.name.rfind("halves:", 0) == 0);
    }
    if (recipes.cooking.size() == 1) {
        CHECK(recipes.cooking[0].kind == 0 && recipes.cooking[0].cookingTime == 200 && recipes.cooking[0].experience > 0.69f && recipes.cooking[0].result == "minecraft:iron_ingot");
    }
    if (recipes.brewing.size() == 1) {
        CHECK(recipes.brewing[0].inputPotion == "water" && recipes.brewing[0].outputPotion == "strength" && recipes.brewing[0].reagent == std::vector<std::string>{"minecraft:redstone"});
    }

    // The world: the write reached it, the fill did, and the queries answered.
    CHECK(log.blockWrites == 1 && log.fills == 1);
    CHECK(log.lastLight == ((12 << 8) | 5));  // (world_light answers the two lights as one number)

    // The player: one write, one give, and the inventory read.
    CHECK(log.playerWrites == 1 && log.gives == 1 && log.slots == 1);

    // The storage: the value went in, was read back and was taken out again.
    CHECK(log.data.size() == 1 || log.data.empty());  // (the module removed the key again)

    // The entity: spawned, then given a model of its own boxes, moved, hurt and taken away. What it shows arrives as an edit (the whole spec is sent again
    // each time), so the model is what the last edit carries - the spawn only says what it is called and where it stands.
    CHECK(log.spawned.size() == 1 && log.updated.size() == 3);  // (its model, its picture, its one box)
    if (!log.spawned.empty()) {
        CHECK(log.spawned[0].type == "blob" && log.spawned[0].tag == 7 && log.spawned[0].x == 1.0 && log.spawned[0].y == 70.0);
    }
    if (!log.updated.empty()) {
        const wasm::ModEntitySpec& spec = log.updated.back();
        CHECK(spec.modelKind == kEntityModelCustom && spec.texture == "minecraft:textures/block/quartz_block_side.png");
        CHECK(spec.parts.size() == 1 && spec.parts[0].size[1] == 24.0f && spec.parts[0].tint[1] == 0.7f);
    }
    CHECK(log.entityHurt == 1 && log.entityRemoves == 1);

    // The emitter: one made (a ring of flame that spins) and one taken away.
    CHECK(log.emitters.size() == 1);
    if (!log.emitters.empty()) {
        CHECK(log.emitters[0].name == "flame" && log.emitters[0].shape == kEmitterRing && log.emitters[0].motion == kMotionOrbit);
        CHECK(log.emitters[0].rate == 10.0f && log.emitters[0].radius == 1.5 && log.emitters[0].duration == 30.0 && log.emitters[0].layer == -1);
    }
    CHECK(log.emitterRemoves == 1);

    // The answers the module wrote into its own settings: the bad recipe name and the bad pointer were refused with a status, the rest went through.
    {
        std::ifstream settingsFile(root / "all" / "config" / "halves.json");
        const nlohmann::json settings = nlohmann::json::parse(settingsFile, nullptr, false);
        CHECK(settings.is_object());
        CHECK(settingOf(settings, "s_recipe") == static_cast<double>(kErrInvalid));
        CHECK(settingOf(settings, "s_badptr") == static_cast<double>(kErrRange));
        CHECK(settingOf(settings, "s_world") == static_cast<double>(kOk));
        CHECK(settingOf(settings, "s_fill") == 4.0);       // (four blocks: what the bridge said it changed)
        CHECK(settingOf(settings, "s_light") == 3077.0);   // (12 << 8) | 5
        CHECK(settingOf(settings, "s_entity") == 300.0);   // (the id the bridge handed out)
        CHECK(settingOf(settings, "s_player") == static_cast<double>(kOk));
        CHECK(settingOf(settings, "s_data") == static_cast<double>(kOk));
        CHECK(settingOf(settings, "s_getlen") == 1.0);     // ("v": one byte came back)
        CHECK(settingOf(settings, "s_remove") == 1.0);     // (there was one to remove)
        CHECK(settingOf(settings, "s_emit") == 500.0);     // (the emitter's id)
        CHECK(settingOf(settings, "s_ehurt") == 1.0);      // (the blow counted)
        CHECK(settingOf(settings, "s_health") == 20.0);    // (a player read: what the bridge answers for the health)
        CHECK(settingOf(settings, "s_ehp") == 17.0);       // (an entity read: the health the bridge answers with)
    }

    // ---- a mod that asked for none of the groups: every one of them is refused with kErrPermission, and it is not trapped for asking ----
    BridgeLog2 refused;
    ModHost denied({root / "none" / "mods"}, root / "none" / "config");
    denied.scan();
    CHECK(denied.find("halfrefused") != nullptr && denied.find("halfrefused")->state == ModState::Loaded);
    denied.setBridge(recordingBridge2(refused));
    denied.tick();
    CHECK(denied.find("halfrefused")->state == ModState::Loaded);  // (a refusal is a status, not a trap)
    CHECK(denied.blocks().empty() && denied.items().empty() && denied.recipes().empty());  // (the registry group)
    CHECK(refused.blockWrites == 0 && refused.fills == 0 && refused.breaks == 0 && refused.mobSpawns == 0);  // (the world group)
    CHECK(refused.playerWrites == 0 && refused.gives == 0 && refused.slots == 0);                            // (the player group)
    CHECK(refused.spawned.empty() && refused.updated.empty() && refused.entityHurt == 0);                     // (the entities group)
    CHECK(refused.emitters.empty());                                                                         // (the particles group)
    {
        std::ifstream settingsFile(root / "none" / "config" / "halfrefused.json");
        const nlohmann::json settings = nlohmann::json::parse(settingsFile, nullptr, false);
        CHECK(settings.is_object());
        CHECK(settingOf(settings, "s_world") == static_cast<double>(kErrPermission));
        CHECK(settingOf(settings, "s_player") == static_cast<double>(kErrPermission));
        CHECK(settingOf(settings, "s_entity") == static_cast<double>(kErrPermission));
        CHECK(settingOf(settings, "s_emit") == static_cast<double>(kErrPermission));
        CHECK(settingOf(settings, "s_recipe") == static_cast<double>(kErrPermission));
    }

    fs::remove_all(root, ignored);
}

// ---- the armour HUD: hud_item and player_slot_damage --------------------------------------------------------------------------------
// The calls a mod builds an armour HUD out of: how worn each piece is (player_slot_damage), and the piece's own icon with its wear bar (hud_item).
// The module is the same hand-written straight line of calls the rest of this file builds.

namespace armour {

constexpr std::uint32_t kWorn = 128, kMax = 160, kEmpty = 192, kBad = 224, kWhich = 256, kItem = 288, kBadItem = 320, kEmptyItem = 352;

std::vector<Segment> data() {
    return {{kWorn, "s_worn"},   {kMax, "s_max"},      {kEmpty, "s_empty"},     {kBad, "s_bad"},
            {kWhich, "s_which"}, {kItem, "s_item"},    {kBadItem, "s_baditem"}, {kEmptyItem, "s_emptyitem"}};
}

std::vector<Import> imports() {
    return {{"falcon", "player_slot_damage", {kI32, kI32}},
            {"falcon", "hud_item", {kI32, kI32, kI32, kI32, kI32}},
            {"falcon", "config_set_number", {kI32, kI32, kF32}}};
}

// The answer of the call just made (left in local 3) into one of the mod's own settings: a status is a negative number, so it crosses as one.
void probe(Bytes& body, std::uint32_t keyAt, const char* key) {
    pushI32(body, static_cast<std::int32_t>(keyAt));
    pushI32(body, static_cast<std::int32_t>(std::strlen(key)));
    localGet(body, 3);
    body.push_back(0xB2);  // f32.convert_i32_s
    callDrop(body, 2);     // falcon.config_set_number
}

// One icon, in the arguments hud_item takes.
void icon(Bytes& body, std::int32_t slot, std::int32_t align, std::int32_t x, std::int32_t y, std::int32_t shadow) {
    pushI32(body, slot);
    pushI32(body, align);
    pushI32(body, x);
    pushI32(body, y);
    pushI32(body, shadow);
    call(body, 1);  // falcon.hud_item
}

Bytes body() {
    Bytes out;
    // kEventWorldLoad: the questions and their answers. It runs with the 50 ms budget (SandboxLimits::initBudgetMillis) rather than the 2 ms one of a frame,
    // which matters here: every answer is written with config_set_number, and that writes the mod's file to disk each time - eight of those do not fit in a
    // frame's budget, and the calls after the deadline would answer kErrBudget without writing anything at all.
    localGet(out, 0);
    pushI32(out, 3);       // kEventWorldLoad
    out.push_back(0x46);   // i32.eq
    ifVoid(out);
    // How worn the slots are: the boots (36) twice, an empty one, a slot that is not there, and a question that is neither wear nor maximum.
    pushI32(out, 36);
    pushI32(out, 0);
    call(out, 0);
    localSet(out, 3);
    probe(out, kWorn, "s_worn");
    pushI32(out, 36);
    pushI32(out, 1);
    call(out, 0);
    localSet(out, 3);
    probe(out, kMax, "s_max");
    pushI32(out, 37);
    pushI32(out, 0);
    call(out, 0);
    localSet(out, 3);
    probe(out, kEmpty, "s_empty");
    pushI32(out, 41);
    pushI32(out, 0);
    call(out, 0);
    localSet(out, 3);
    probe(out, kBad, "s_bad");
    pushI32(out, 36);
    pushI32(out, 7);
    call(out, 0);
    localSet(out, 3);
    probe(out, kWhich, "s_which");
    // The three slots the icons are asked for: the boots, a slot the inventory does not have (refused, so nothing is drawn for it) and an empty slot.
    icon(out, 36, 0, 10, 20, 1);
    localSet(out, 3);
    probe(out, kItem, "s_item");
    icon(out, 41, 0, 10, 40, 1);
    localSet(out, 3);
    probe(out, kBadItem, "s_baditem");
    icon(out, 37, 2, 100, 20, 0);
    localSet(out, 3);
    probe(out, kEmptyItem, "s_emptyitem");
    endBlock(out);
    // kEventFrame: what is drawn for this frame, and only this. Two of them are drawn; the third is a slot that is not there and answers a status instead.
    // (Every answer is dropped here: a WebAssembly function must leave exactly its one result on the stack, and a body that does not is not compiled at all -
    // wasm3 then reports the module as having no falcon_on_event.)
    localGet(out, 0);
    pushI32(out, 2);       // kEventFrame
    out.push_back(0x46);
    ifVoid(out);
    icon(out, 36, 0, 10, 20, 1);   // the boots at (10, 20), left aligned, the count with its shadow
    drop(out);
    icon(out, 41, 0, 10, 40, 1);   // (not a slot: refused, nothing in the list)
    drop(out);
    icon(out, 37, 2, 100, 20, 0);  // an empty slot at the right edge, no count shadow
    drop(out);
    endBlock(out);
    pushI32(out, 0);
    out.push_back(0x0B);
    return out;
}

}  // namespace armour

// `events` is there because kEventWorldLoad (where the module asks its questions) is one of the events a mod must ask for; kEventFrame needs no permission.
const char* const kArmourManifest = R"({"id":"armourhud","name":"Armour HUD","version":"1.0.0","api_version":2,
    "permissions":["events","hud","player","storage"]})";
// The same module with neither of the two groups it needs: both calls must be refused, and nothing drawn.
const char* const kArmourNoPermManifest =
    R"({"id":"armournone","name":"No Armour","version":"1.0.0","api_version":2,"permissions":["events","storage"]})";

void testArmourHud() {
    using namespace falcon::wasm;
    if (!Runtime::compiledIn()) {
        std::printf("mods wasm: no WebAssembly runtime in this build, the armour HUD tests are skipped\n");
        return;
    }
    const fs::path root = fs::temp_directory_path() / "falcon-wasm-tests-armour";
    std::error_code ignored;
    fs::remove_all(root, ignored);
    fs::create_directories(root / "all" / "mods", ignored);
    fs::create_directories(root / "none" / "mods", ignored);
    writeFile(root / "all" / "mods" / "armourhud.wasm", buildModule(kArmourManifest, armour::body(), armour::imports(), true, false, armour::data(), 1));
    writeFile(root / "none" / "mods" / "armournone.wasm",
              buildModule(kArmourNoPermManifest, armour::body(), armour::imports(), true, false, armour::data(), 1));

    // ---- a mod that asked for `hud` and `player` ----
    BridgeLog2 log;
    ModHost host({root / "all" / "mods"}, root / "all" / "config");
    host.scan();
    CHECK(host.find("armourhud") != nullptr && host.find("armourhud")->state == ModState::Loaded);
    host.setBridge(recordingBridge2(log));
    // tick() is where kEventWorldLoad is delivered (the bridge says a world is open), and frame() where kEventFrame is: the mod asks its questions on the first
    // and draws on the second. What it drew in the frame is all that is in hud() - the frame clears what world load left behind.
    host.tick();
    host.frame(0.0);

    CHECK(log.damageReads == 4);  // (the boots twice, the empty slot and the bad one: a bad `which` never reaches the bridge)
    // The icons reached the HUD list, carrying the slot and the place the mod asked for. The refused slot's icon is not there; the empty slot's is, and the
    // client draws nothing for it (that is the draw path's job, not the host's).
    CHECK(host.hud().size() == 2);
    const std::vector<HudCommand>& commands = host.hud();
    if (commands.size() == 2) {
        CHECK(commands[0].kind == HudCommand::Kind::Item && commands[0].slot == 36);
        CHECK(commands[0].align == kAlignLeft && commands[0].x0 == 10.0f && commands[0].y0 == 20.0f && commands[0].shadow);
        CHECK(commands[1].kind == HudCommand::Kind::Item && commands[1].slot == 37);
        CHECK(commands[1].align == kAlignRight && commands[1].x0 == 100.0f && commands[1].y0 == 20.0f && !commands[1].shadow);
    }
    {
        std::ifstream settingsFile(root / "all" / "config" / "armourhud.json");
        const nlohmann::json settings = nlohmann::json::parse(settingsFile, nullptr, false);
        CHECK(settings.is_object());
        CHECK(settingOf(settings, "s_worn") == 100.0);  // (a quarter worn of 400)
        CHECK(settingOf(settings, "s_max") == 400.0);
        CHECK(settingOf(settings, "s_empty") == 0.0);  // (nothing there is not worn)
        CHECK(settingOf(settings, "s_bad") == static_cast<double>(kErrInvalid));
        CHECK(settingOf(settings, "s_which") == static_cast<double>(kErrInvalid));
        CHECK(settingOf(settings, "s_item") == static_cast<double>(kOk));
        CHECK(settingOf(settings, "s_baditem") == static_cast<double>(kErrInvalid));
        CHECK(settingOf(settings, "s_emptyitem") == static_cast<double>(kOk));  // (a slot that exists but holds nothing: not an error, draws nothing)
    }

    // ---- the same module without `player` or `hud`: both calls are refused, and no icon is drawn ----
    BridgeLog2 refused;
    ModHost denied({root / "none" / "mods"}, root / "none" / "config");
    denied.scan();
    const ModEntry* deniedEntry = denied.find("armournone");
    CHECK(deniedEntry != nullptr && deniedEntry->state == ModState::Loaded);
    denied.setBridge(recordingBridge2(refused));
    denied.tick();      // (kEventWorldLoad: both calls are asked for and both are refused)
    denied.frame(0.0);  // (kEventFrame: the icons are asked for and refused too)
    CHECK(deniedEntry != nullptr && deniedEntry->state == ModState::Loaded);  // (a refusal is a status, not a trap)
    CHECK(denied.hud().empty() && refused.damageReads == 0);                   // (the bridge was never reached)
    {
        std::ifstream settingsFile(root / "none" / "config" / "armournone.json");
        const nlohmann::json settings = nlohmann::json::parse(settingsFile, nullptr, false);
        CHECK(settings.is_object());
        CHECK(settingOf(settings, "s_worn") == static_cast<double>(kErrPermission));
        CHECK(settingOf(settings, "s_max") == static_cast<double>(kErrPermission));
        CHECK(settingOf(settings, "s_empty") == static_cast<double>(kErrPermission));
        CHECK(settingOf(settings, "s_item") == static_cast<double>(kErrPermission));
        CHECK(settingOf(settings, "s_emptyitem") == static_cast<double>(kErrPermission));
    }

    fs::remove_all(root, ignored);
}

// ---- the manifest -------------------------------------------------------------------------------------------------------------------

void testManifest() {
    using namespace falcon::wasm;
    std::string error;
    const auto manifest = parseManifest(std::string(kManifest), error);
    CHECK(manifest.has_value() && error.empty());
    if (manifest) {
        CHECK(manifest->id == "testmod" && manifest->name == "Test Mod" && manifest->version == "1.0.0" && manifest->author == "Falcon");
        CHECK(manifest->apiVersion == 1 && (manifest->permissionBits & kPermRegistry) != 0 && (manifest->permissionBits & kPermHud) != 0);
        CHECK((manifest->permissionBits & kPermWorld) == 0);  // (it did not ask for the world)
        CHECK(manifest->unknownPermissions.empty());
    }
    // A permission this client does not know is kept aside, not granted.
    const auto newer = parseManifest(R"({"id":"x","api_version":1,"permissions":["world","telepathy"]})", error);
    CHECK(newer.has_value() && newer->unknownPermissions == std::vector<std::string>{"telepathy"});
    CHECK(newer && (newer->permissionBits & kPermWorld) != 0 && (newer->permissionBits & ~kPermWorld) == 0);

    // Refused: no id, a bad id, no api_version, not JSON.
    CHECK(!parseManifest("not json", error).has_value());
    CHECK(!parseManifest(R"({"api_version":1})", error).has_value());
    CHECK(!parseManifest(R"({"id":"Has Spaces","api_version":1})", error).has_value());
    CHECK(!parseManifest(R"({"id":"ok"})", error).has_value());
    CHECK(parseManifest(R"({"id":"ok","api_version":99})", error).has_value());  // (parsed here: a newer version is refused when it is loaded)

    CHECK(isValidModId("examplemod") && isValidModId("a_b.c-d1") && !isValidModId("") && !isValidModId("Upper") && !isValidModId("with space"));
    CHECK(permissionBit("world") == kPermWorld && permissionBit("telepathy") == 0);
    CHECK(permissionNames(kPermHud | kPermKeys) == (std::vector<std::string>{"hud", "keys"}));
    // The three groups the new systems are behind, by the names a manifest asks for.
    const auto wide = parseManifest(R"({"id":"x","api_version":1,"permissions":["particles","displays","overlays"]})", error);
    CHECK(wide.has_value() && wide->unknownPermissions.empty());
    CHECK(wide && (wide->permissionBits & kPermParticles) != 0 && (wide->permissionBits & kPermDisplays) != 0 && (wide->permissionBits & kPermOverlays) != 0);
    CHECK(wide && (wide->permissionBits & ~(kPermParticles | kPermDisplays | kPermOverlays)) == 0);
    CHECK(permissionNames(kPermParticles | kPermDisplays | kPermOverlays) == (std::vector<std::string>{"particles", "displays", "overlays"}));
    CHECK((kPermAll & (kPermParticles | kPermDisplays | kPermOverlays)) == (kPermParticles | kPermDisplays | kPermOverlays));
}

// ---- the sandbox, from the bytes ----------------------------------------------------------------------------------------------------

void testSandbox() {
    using namespace falcon::wasm;
    const SandboxLimits limits;
    const std::vector<std::string> host = {"register_block", "register_key", "hud_text"};

    // A module that only imports falcon's functions: it may run.
    const Bytes good = buildModule(kManifest, goodBody(), goodImports());
    const ModuleFile info = inspectModule(good);
    CHECK(info.error.empty());
    CHECK(info.imports.size() == 3 && info.imports[0].module == "falcon" && info.imports[0].name == "register_block");
    CHECK(info.hasMemory && info.memoryPagesMin == 1 && info.memoryPagesMax == 1);
    CHECK(!info.hasStart);
    CHECK(info.exports == std::vector<std::string>{"falcon_on_event"});
    CHECK(!info.manifestJson.empty() && info.manifestJson.find("\"testmod\"") != std::string::npos);
    CHECK(checkSandbox(info, limits, host).empty());
    std::string error;
    const auto manifest = parseManifest(info.manifestJson, error);
    CHECK(manifest.has_value() && manifest->id == "testmod");

    // WASI: refused, and the reason names it.
    const Bytes wasi = buildModule(kManifest, goodBody(), {{"wasi_snapshot_preview1", "fd_write", kThreeParams}});
    const std::string wasiRefusal = checkSandbox(inspectModule(wasi), limits, host);
    CHECK(!wasiRefusal.empty() && wasiRefusal.find("wasi_snapshot_preview1") != std::string::npos);

    // A host function this client does not have: refused too.
    const Bytes unknown = buildModule(kManifest, goodBody(), {{"falcon", "give_me_the_filesystem", kThreeParams}});
    CHECK(!checkSandbox(inspectModule(unknown), limits, host).empty());

    // A start function: refused (it would run before anything could check the budget).
    CHECK(!checkSandbox(inspectModule(buildModule(kManifest, goodBody(), {}, true, /*withStart=*/true)), limits, host).empty());

    // No manifest section at all: the caller's check, and here an empty string.
    const Bytes bare = buildModule("", goodBody(), {});
    CHECK(inspectModule(bare).manifestJson.empty());

    // A file that is not a module, and one cut short.
    const Bytes junk{0x00, 0x01, 0x02};
    CHECK(!inspectModule(junk).error.empty());
    const Bytes cut(good.begin(), good.begin() + 20);
    CHECK(!inspectModule(cut).error.empty());

    // A memory limit over the sandbox's.
    SandboxLimits tiny = limits;
    tiny.maxMemoryPages = 0;
    CHECK(!checkSandbox(inspectModule(good), tiny, host).empty());
}

// ---- a whole mod, through the host --------------------------------------------------------------------------------------------------

void testModHost() {
    using namespace falcon::wasm;
    if (!Runtime::compiledIn()) {
        std::printf("mods wasm: no WebAssembly runtime in this build, the host tests are skipped\n");
        return;
    }
    const fs::path root = fs::temp_directory_path() / "falcon-wasm-tests";
    std::error_code ignored;
    fs::remove_all(root, ignored);
    const fs::path mods = root / "mods";
    fs::create_directories(mods, ignored);

    writeFile(mods / "testmod.wasm", buildModule(kManifest, goodBody(), goodImports()));
    // A mod that asked for nothing: it may not register anything, and says so by getting an error back (it does not crash).
    writeFile(mods / "noperm.wasm",
              buildModule(R"({"id":"noperm","name":"No Permission","api_version":1,"permissions":[]})", goodBody(),
                          goodImports()));
    // A mod that traps the first time it runs.
    writeFile(mods / "broken.wasm", buildModule(R"({"id":"broken","name":"Broken","api_version":1,"permissions":["registry"]})", trapBody(), {}));
    // A jar-shaped thing: not a mod at all (refused for its imports), and a .wasm with no manifest.
    writeFile(mods / "wasimod.wasm", buildModule(kManifest, goodBody(), {{"wasi_snapshot_preview1", "fd_write", kThreeParams}}));
    writeFile(mods / "nameless.wasm", buildModule("", goodBody(), {}));
    // Something that is not a .wasm at all is left alone.
    writeFile(mods / "notes.txt", Bytes{0x68, 0x69});

    ModHost host({mods}, root / "config");
    host.scan();
    CHECK(host.mods().size() == 5);  // (the .txt is not a mod)
    const ModEntry* test = host.find("testmod");
    CHECK(test != nullptr && test->state == ModState::Loaded && test->enabled);
    if (test != nullptr) {
        CHECK(test->blocks == 1 && test->items == 0 && test->keys == 1);
        CHECK(test->imports.size() == 3);
        CHECK(test->manifest.name == "Test Mod");
    }
    // The registrations are namespaced by the mod's own id, whatever it passed.
    const std::vector<ModBlockDef> blocks = host.blocks();
    CHECK(blocks.size() == 1 && blocks[0].id == "testmod:test_block" && blocks[0].hardness == 2.0f && blocks[0].resistance == 3.0f);
    const std::vector<ModKeyDef> keys = host.keys();
    CHECK(keys.size() == 1 && keys[0].name == "key.test.one" && keys[0].defaultKey == 71);

    // The HUD: what the mod drew during its frame event is collected for the client to draw, and only for that frame.
    host.frame(0.0);
    CHECK(host.hud().size() == 1 && host.hud()[0].kind == HudCommand::Kind::Text && host.hud()[0].text == "Hello from a mod");
    CHECK(host.hud()[0].align == kAlignCentre);

    // Permission gating: it registered nothing (the host functions answered kErrPermission).
    const ModEntry* noperm = host.find("noperm");
    CHECK(noperm != nullptr && noperm->state == ModState::Loaded && noperm->blocks == 0 && noperm->keys == 0);
    CHECK(host.blocks().size() == 1);  // (only the one testmod made)

    // A trap unloads that one mod: it is Trapped, with the reason, and the others are untouched.
    const ModEntry* broken = host.find("broken");
    CHECK(broken != nullptr && broken->state == ModState::Trapped && !broken->reason.empty());
    CHECK(host.find("testmod") != nullptr && host.find("testmod")->state == ModState::Loaded);

    // Refused, with a reason that says why.
    const ModEntry* wasi = host.find("testmod");
    (void)wasi;
    std::size_t refused = 0;
    for (const ModEntry& entry : host.mods()) {
        if (entry.state == ModState::Refused) {
            ++refused;
            CHECK(!entry.reason.empty());
        }
    }
    CHECK(refused == 2);  // (the WASI one and the one with no manifest)

    // Switched off: its block and key are gone from what the game would add, and it is not called any more.
    CHECK(host.setEnabled("testmod", false));
    CHECK(host.find("testmod") != nullptr && host.find("testmod")->state == ModState::Disabled);
    CHECK(host.blocks().empty() && host.keys().empty());
    host.frame(0.0);
    CHECK(host.hud().empty());
    // ... and on again: everything is back (the mod's own run of falcon_init happens again).
    CHECK(host.setEnabled("testmod", true));
    CHECK(host.find("testmod") != nullptr && host.find("testmod")->state == ModState::Loaded);
    CHECK(host.blocks().size() == 1 && host.keys().size() == 1);

    // The flag is remembered in the mod's own config file, so the next start-up keeps it off.
    CHECK(host.setEnabled("testmod", false));
    CHECK(fs::exists(root / "config" / "testmod.json"));
    ModHost again({mods}, root / "config");
    again.scan();
    CHECK(again.find("testmod") != nullptr && again.find("testmod")->state == ModState::Disabled);

    // Reload loads a mod again from its file.
    writeFile(mods / "testmod.wasm", buildModule(kManifest, goodBody(), goodImports()));
    CHECK(again.reloadMod("testmod"));
    CHECK(again.find("testmod") != nullptr && again.find("testmod")->state == ModState::Loaded && again.blocks().size() == 1);

    // A mod with a newer api_version than this client speaks is refused rather than half-run.
    writeFile(mods / "fromthefuture.wasm", buildModule(R"({"id":"fromthefuture","api_version":99})", goodBody(), {}));
    again.scan();
    CHECK(again.find("fromthefuture") != nullptr && again.find("fromthefuture")->state == ModState::Refused);

    fs::remove_all(root, ignored);
}

// ---- the systems the API grew, through a whole mod and a bridge that records what it asked for ------------------------------------------

// What the recording bridge saw: the test's stand-in for a GameSession (the real one is GameSession::wasmBridge, game/game_session_mods.cpp).
struct BridgeLog {
    int particleCalls = 0, spawned = 0, updated = 0, moved = 0, removed = 0, titleClears = 0, actionBarClears = 0;
    wasm::ModParticleBurst lastBurst;
    wasm::ModDisplay lastSpawn, lastUpdate;
    std::string title, subtitle, actionBar;
    std::vector<std::string> bossAdded, bossRemoved;
    float bossProgress = -1.0f;
    int bossColour = -1, bossStyle = -1;
};

wasm::ModBridge recordingBridge(BridgeLog& log) {
    wasm::ModBridge bridge;
    bridge.worldOpen = [] { return true; };
    bridge.spawnParticles = [&log](const wasm::ModParticleBurst& burst) -> std::size_t {
        ++log.particleCalls;
        log.lastBurst = burst;
        return static_cast<std::size_t>(burst.count);
    };
    bridge.spawnDisplay = [&log](const wasm::ModDisplay& display) -> std::int32_t {
        log.lastSpawn = display;
        return 40 + ++log.spawned;  // (41, 42, ...: the ids the test module is written against)
    };
    bridge.updateDisplay = [&log](int, const wasm::ModDisplay& display) -> std::int32_t {
        ++log.updated;
        log.lastUpdate = display;
        return wasm::kOk;
    };
    bridge.moveDisplay = [&log](int id, double, double, double) {
        ++log.moved;
        return id > 0;
    };
    bridge.removeDisplay = [&log](int) {
        ++log.removed;
        return true;
    };
    bridge.displayNumber = [](int, int) { return 0.0f; };
    bridge.showTitle = [&log](const std::string&, const std::string& title, const std::string& subtitle, int, int, int) {
        log.title = title;
        log.subtitle = subtitle;
    };
    bridge.setTitleTimes = [](const std::string&, int, int, int) { return true; };
    bridge.clearTitles = [&log](const std::string&, bool) { ++log.titleClears; };
    bridge.showActionBar = [&log](const std::string&, const std::string& text) { log.actionBar = text; };
    bridge.clearActionBar = [&log](const std::string&) { ++log.actionBarClears; };
    bridge.addBossBar = [&log](const std::string& id, const std::string&, float progress, int colour, int style) {
        log.bossAdded.push_back(id);
        log.bossProgress = progress;
        log.bossColour = colour;
        log.bossStyle = style;
    };
    bridge.setBossBarProgress = [&log](const std::string&, float progress) {
        log.bossProgress = progress;
        return true;
    };
    bridge.setBossBarName = [](const std::string&, const std::string&) { return true; };
    bridge.setBossBarStyle = [](const std::string&, int, int) { return true; };
    bridge.removeBossBar = [&log](const std::string& id) {
        log.bossRemoved.push_back(id);
        return true;
    };
    return bridge;
}

const char* const kAllManifest = R"({"id":"allofit","name":"All Of It","version":"1.0.0","api_version":1,
                                    "permissions":["events","particles","displays","overlays","storage"]})";
// (`events` is what kEventWorldLoad itself needs; the three new groups are the ones this mod did not ask for.)
const char* const kNoNewPermManifest = R"({"id":"nonewperm","name":"No New Permission","version":"1.0.0","api_version":1,"permissions":["events"]})";

void testNewSystems() {
    using namespace falcon::wasm;
    if (!Runtime::compiledIn()) {
        std::printf("mods wasm: no WebAssembly runtime in this build, the new-system tests are skipped\n");
        return;
    }
    const fs::path root = fs::temp_directory_path() / "falcon-wasm-tests-new";
    std::error_code ignored;
    fs::remove_all(root, ignored);
    fs::create_directories(root / "all" / "mods", ignored);
    fs::create_directories(root / "none" / "mods", ignored);
    writeFile(root / "all" / "mods" / "allofit.wasm", buildModule(kAllManifest, newSystemsBody(), allImports(), true, false, kNewData, 1));
    writeFile(root / "none" / "mods" / "nonewperm.wasm", buildModule(kNoNewPermManifest, newSystemsBody(), allImports(), true, false, kNewData, 1));

    // ---- a mod that asked for the three new permissions, and got a world ----
    BridgeLog log;
    ModHost host({root / "all" / "mods"}, root / "all" / "config");
    host.scan();
    CHECK(host.find("allofit") != nullptr && host.find("allofit")->state == ModState::Loaded);
    host.setBridge(recordingBridge(log));
    host.tick();  // the fake bridge says a world is open: kEventWorldLoad runs the module

    // The particles: the good burst reached the world, the one at a pointer outside the module's memory did not (and answered kErrRange), and the one over
    // the per-call cap did not either (kErrFull). The two statuses are in the mod's own settings file, written by the module with config_set_number.
    CHECK(log.particleCalls == 1);
    CHECK(log.lastBurst.name == "flame" && log.lastBurst.count == 64 && log.lastBurst.x == 8.5 && log.lastBurst.fullBright);
    std::ifstream settingsFile(root / "all" / "config" / "allofit.json");
    const nlohmann::json settings = nlohmann::json::parse(settingsFile, nullptr, false);
    CHECK(settings.is_object());
    const auto number = [&settings](const char* key) {
        const auto all = settings.find("settings");
        if (all == settings.end() || !all->is_object()) return 0.0;
        const auto it = all->find(key);
        return it == all->end() || !it->is_object() ? 0.0 : it->value("number", 0.0);
    };
    CHECK(number("p_bad") == static_cast<double>(kErrRange));
    CHECK(number("p_full") == static_cast<double>(kErrFull));

    // The displays: one block display made, five parts of it changed, moved once, taken away again; and a mod entity that is still there.
    CHECK(log.spawned == 2);
    CHECK(log.lastSpawn.kind == kDisplayMod && log.lastSpawn.tag == 7);
    CHECK(log.updated == 7);  // the block display's transform, text, text style, billboard, brightness and model, and the mod entity's model
    CHECK(log.lastUpdate.model == kModelItem && log.lastUpdate.name == "minecraft:diamond" && log.lastUpdate.modelScale == 1.5f);
    CHECK(log.moved == 1);
    CHECK(log.removed == 1);
    CHECK(host.find("allofit") != nullptr && host.find("allofit")->displays == 1);  // (the mod entity: the block display was removed)

    // The overlays: the title with its subtitle, the action bar line, the boss bar under the mod's own namespace, and the title cleared again.
    CHECK(log.title == "The End" && log.subtitle == "of everything");
    CHECK(log.titleClears == 1);
    CHECK(log.actionBar == "sucked in");
    CHECK(log.bossAdded == std::vector<std::string>{"allofit:drain"});
    CHECK(log.bossRemoved == std::vector<std::string>{"allofit:drain"});
    CHECK(log.bossProgress == 0.75f);  // (the progress set after the bar was added, not the 0.5 it was born with)
    CHECK(log.bossColour == 2 && log.bossStyle == 3);

    // kEventModEntityTick: the mod's own entity is ticked once a game tick, by id and with the tag it gave it, and nothing else is.
    const int movedSoFar = log.moved;
    host.modEntityTicks({42});
    CHECK(log.moved == movedSoFar + 1);
    host.modEntityTicks({41, 99});  // (41 was removed, 99 was never the mod's)
    CHECK(log.moved == movedSoFar + 1);

    // ---- a mod that asked for none of the three: every call is refused with kErrPermission, and it is not trapped for trying ----
    BridgeLog none;
    ModHost refused({root / "none" / "mods"}, root / "none" / "config");
    refused.scan();
    CHECK(refused.find("nonewperm") != nullptr && refused.find("nonewperm")->state == ModState::Loaded);
    refused.setBridge(recordingBridge(none));
    refused.tick();
    CHECK(none.particleCalls == 0 && none.spawned == 0 && none.updated == 0 && none.moved == 0 && none.removed == 0);
    CHECK(none.title.empty() && none.actionBar.empty() && none.bossAdded.empty() && none.bossRemoved.empty());
    CHECK(refused.find("nonewperm")->state == ModState::Loaded);  // (a refused call is a status, not a trap)
    CHECK(refused.find("nonewperm")->displays == 0);

    fs::remove_all(root, ignored);
}

// ---- the module the version 2 capture used (FALCON_WASM_DEMO2) -------------------------------------------------------------------------
// A mod that registers a block with a recipe from kEventInit, and with a world open reads the light, stores a value in the world's own store and reads it
// back, writes four gold blocks in the sky and spawns a mod entity with a model of its own boxes. What a hidden capture run then proves: the block and the
// recipe in the log, the mod entity and the blocks in the pixels. The strings and the records are laid out the way a C or Rust mod would put them in its
// linear memory.
namespace demo2 {

constexpr std::uint32_t kBlockRecord = 128;   // 48 bytes
constexpr std::uint32_t kPartRecord = 192;    // 80 bytes
constexpr std::uint32_t kBlockName = 288;     // "ruby_block"
constexpr std::uint32_t kSound = 320;         // "amethyst_block"
constexpr std::uint32_t kRedstone = 352;      // "minecraft:redstone"
constexpr std::uint32_t kTorch = 384;         // "minecraft:torch"
constexpr std::uint32_t kBlob = 416;          // "blob"
constexpr std::uint32_t kTexture = 448;       // "minecraft:textures/block/quartz_block_side.png"
constexpr std::uint32_t kGold = 512;          // "minecraft:gold_block"
constexpr std::uint32_t kDataKey = 544;       // "light"
constexpr std::uint32_t kDataValue = 576;     // "1"
constexpr std::uint32_t kInitLine = 592;      // "content registered"
constexpr std::uint32_t kWorldLine = 624;     // "world ready"
constexpr std::uint32_t kDataLine = 640;      // "data round trip ok"
constexpr std::uint32_t kRow = 800;           // "RR"
constexpr std::uint32_t kBuffer = 832;        // 64 bytes: the value read back

std::string record(const std::vector<std::uint32_t>& words) {
    Bytes out;
    const auto push = [&out](std::uint32_t value) {
        for (int byte = 0; byte < 4; ++byte) out.push_back(static_cast<std::uint8_t>((value >> (byte * 8)) & 0xFFu));
    };
    push(static_cast<std::uint32_t>((words.size() + 1) * 4));
    for (const std::uint32_t word : words) push(word);
    return std::string(out.begin(), out.end());
}

std::uint32_t bitsOf(float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

std::vector<Segment> data() {
    std::vector<Segment> out{{kBlockName, "ruby_block"}, {kSound, "amethyst_block"}, {kRedstone, "minecraft:redstone"}, {kTorch, "minecraft:torch"},
                             {kBlob, "blob"},           {kTexture, "minecraft:textures/block/quartz_block_side.png"}, {kGold, "minecraft:gold_block"},
                             {kDataKey, "light"},       {kDataValue, "1"}, {kInitLine, "content registered"}, {kWorldLine, "world ready"},
                             {kDataLine, "data round trip ok"}, {kRow, "RR"}};
    // A block that needs a pickaxe of iron to drop anything, that burns, and that ticks every game tick.
    out.push_back({kBlockRecord, record({bitsOf(3.0f), bitsOf(6.0f), 12, falcon::wasm::kBlockFlagRequiresTool | falcon::wasm::kBlockFlagFlammable,
                                         1, 5, 0, 5, 20, 0, 0})});
    // One box of the entity's own model: a post an eighth of a turn round, tinted orange.
    out.push_back({kPartRecord, record({0, 0, 0, 0, bitsOf(0.7853982f), 0, bitsOf(-4.0f), bitsOf(-24.0f), bitsOf(-4.0f), bitsOf(8.0f), bitsOf(24.0f),
                                        bitsOf(8.0f), bitsOf(1.0f), bitsOf(0.7f), bitsOf(0.4f), 0, 0, 16, 16})});
    return out;
}

namespace idx {
constexpr std::uint32_t kLog = 0, kBlockDefine = 1, kBlockSetText = 2, kRecipeShaped = 3, kRecipeShapedRow = 4, kRecipeShapedKey = 5, kWorldLight = 6,
                       kWorldSetBlock = 7, kDataSet = 8, kDataGet = 9, kEntitySpawn = 10, kEntitySetModel = 11, kEntitySetText = 12,
                       kEntityModelPart = 13, kEntitySetFlag = 14;
}  // namespace idx

std::vector<Import> imports() {
    return {
        {"falcon", "log", {kI32, kI32, kI32}},
        {"falcon", "block_define", {kI32, kI32, kI32, kI32}},
        {"falcon", "block_set_text", {kI32, kI32, kI32, kI32}},
        {"falcon", "recipe_shaped", {kI32, kI32, kI32, kI32, kI32}},
        {"falcon", "recipe_shaped_row", {kI32, kI32, kI32}},
        {"falcon", "recipe_shaped_key", {kI32, kI32, kI32, kI32}},
        {"falcon", "world_light", {kI32, kI32, kI32}},
        {"falcon", "world_set_block", {kI32, kI32, kI32, kI32, kI32}},
        {"falcon", "data_set", {kI32, kI32, kI32, kI32}},
        {"falcon", "data_get", {kI32, kI32, kI32, kI32}},
        {"falcon", "entity_spawn", {kI32, kI32, kF32, kF32, kF32, kI32}},
        {"falcon", "entity_set_model", {kI32, kI32, kI32, kI32}},
        {"falcon", "entity_set_text", {kI32, kI32, kI32, kI32}},
        {"falcon", "entity_model_part", {kI32, kI32, kI32, kI32}},
        {"falcon", "entity_set_flag", {kI32, kI32, kI32}},
    };
}

void text(Bytes& body, std::uint32_t at, const char* value) {
    pushI32(body, static_cast<std::int32_t>(at));
    pushI32(body, static_cast<std::int32_t>(std::strlen(value)));
}

Bytes body() {
    Bytes out;
    // kEventInit: the block and its recipe (they land in the tables when a world is opened).
    localGet(out, 0);
    pushI32(out, 0);
    out.push_back(0x46);  // i32.eq
    ifVoid(out);
    pushI32(out, 0);  // info
    text(out, kInitLine, "content registered");
    callDrop(out, idx::kLog);
    pushI32(out, static_cast<std::int32_t>(kBlockRecord));
    pushI32(out, 48);
    text(out, kBlockName, "ruby_block");
    call(out, idx::kBlockDefine);
    localSet(out, 3);
    localGet(out, 3);
    pushI32(out, 0);  // the sound set
    text(out, kSound, "amethyst_block");
    callDrop(out, idx::kBlockSetText);
    text(out, kTorch, "minecraft:torch");
    pushI32(out, 4);  // four from one craft
    pushI32(out, 0);
    pushI32(out, 0);
    call(out, idx::kRecipeShaped);
    localSet(out, 4);
    localGet(out, 4);
    text(out, kRow, "RR");
    callDrop(out, idx::kRecipeShapedRow);
    localGet(out, 4);
    pushI32(out, 'R');
    text(out, kRedstone, "minecraft:redstone");
    callDrop(out, idx::kRecipeShapedKey);
    endBlock(out);

    // kEventWorldLoad: the light, the world's store, four blocks in the sky and an entity with a model of its own.
    localGet(out, 0);
    pushI32(out, 3);
    out.push_back(0x46);
    ifVoid(out);
    pushI32(out, 0);
    pushI32(out, 100);
    pushI32(out, 0);
    call(out, idx::kWorldLight);
    localSet(out, 3);
    text(out, kDataKey, "light");
    text(out, kDataValue, "1");
    callDrop(out, idx::kDataSet);  // (a value kept in the world's own save)
    text(out, kDataKey, "light");
    pushI32(out, static_cast<std::int32_t>(kBuffer));
    pushI32(out, 64);
    call(out, idx::kDataGet);
    localSet(out, 4);
    localGet(out, 4);
    pushI32(out, 1);
    out.push_back(0x46);  // i32.eq: one byte came back
    ifVoid(out);
    pushI32(out, 0);
    text(out, kDataLine, "data round trip ok");
    callDrop(out, idx::kLog);
    endBlock(out);
    for (int i = 0; i < 4; ++i) {  // a 2 x 2 of gold at the camera's own height, six blocks ahead of it
        pushI32(out, i % 2);
        pushI32(out, 100 + i / 2);
        pushI32(out, 0);
        text(out, kGold, "minecraft:gold_block");
        callDrop(out, idx::kWorldSetBlock);
    }
    text(out, kBlob, "blob");
    pushF32(out, 1.2f);
    pushF32(out, 100.0f);
    pushF32(out, -2.0f);
    pushI32(out, 3);  // its tag
    call(out, idx::kEntitySpawn);
    localSet(out, 3);
    localGet(out, 3);
    pushI32(out, 3);  // a model of its own boxes
    pushI32(out, 0);
    pushI32(out, 0);
    callDrop(out, idx::kEntitySetModel);
    localGet(out, 3);
    pushI32(out, 1);  // its picture
    text(out, kTexture, "minecraft:textures/block/quartz_block_side.png");
    callDrop(out, idx::kEntitySetText);
    localGet(out, 3);
    pushI32(out, 0);
    pushI32(out, static_cast<std::int32_t>(kPartRecord));
    pushI32(out, 80);
    callDrop(out, idx::kEntityModelPart);
    localGet(out, 3);
    pushI32(out, falcon::wasm::kEntityFlagNoGravity);
    pushI32(out, 1);
    callDrop(out, idx::kEntitySetFlag);
    pushI32(out, 0);
    text(out, kWorldLine, "world ready");
    callDrop(out, idx::kLog);
    endBlock(out);

    pushI32(out, 0);
    out.push_back(0x0B);
    return out;
}

}  // namespace demo2

// FALCON_WASM_DEMO2=<dir> writes that module into <dir> as artifact.wasm: the version 2 capture's mod, built from the same bytes as everything else here.
void writeSecondHalfDemo() {
    const char* into = std::getenv("FALCON_WASM_DEMO2");
    if (into == nullptr || into[0] == '\0') return;
    const fs::path folder = fs::path(into);
    const char* const manifest = R"({"id":"artifact","name":"Artifact","version":"2.0.0","author":"Falcon","api_version":2,
        "description":"A block with a recipe, four blocks in the sky, an entity of its own and a value kept in the world.","permissions":["events","registry","world","storage","entities"]})";
    writeFile(folder / "artifact.wasm", buildModule(manifest, demo2::body(), demo2::imports(), true, false, demo2::data(), 2));
    std::printf("mods wasm: wrote %s\n", (folder / "artifact.wasm").string().c_str());
}

// The module the end-to-end capture uses is loaded here as well, through a recording bridge: the capture is worth nothing if the .wasm it drops in a mods
// folder is not the one the API's own tests check.
void testCaptureModule() {
    using namespace falcon::wasm;
    if (!Runtime::compiledIn()) return;
    const fs::path root = fs::temp_directory_path() / "falcon-wasm-tests-capture";
    std::error_code ignored;
    fs::remove_all(root, ignored);
    writeFile(root / "mods" / "artifact.wasm",
              buildModule(R"({"id":"artifact","api_version":2,"permissions":["events","registry","world","storage","entities"]})", demo2::body(),
                          demo2::imports(), true, false, demo2::data(), 2));
    BridgeLog2 log;
    ModHost host({root / "mods"}, root / "config");
    host.scan();
    const ModEntry* found = host.find("artifact");
    std::printf("capture module: %s\n", found == nullptr ? "not found" : found->state == ModState::Loaded ? "loaded" : found->reason.c_str());
    CHECK(found != nullptr && found->state == ModState::Loaded);
    host.setBridge(recordingBridge2(log));
    host.tick();
    CHECK(host.blocks().size() == 1 && host.blocks()[0].id == "artifact:ruby_block");
    CHECK(host.recipes().shaped.size() == 1 && host.recipes().shaped[0].result == "minecraft:torch");
    CHECK(log.blockWrites == 4);  // (the four gold blocks)
    CHECK(log.spawned.size() == 1);
    CHECK(log.emitters.empty());  // (the capture module makes none)
    fs::remove_all(root, ignored);
}

// ---- the module the end-to-end capture used (FALCON_WASM_DEMO) --------------------------------------------------------------------------
const char* const kDemoManifest = R"({"id":"blackhole","name":"Blackhole","version":"1.0.0","author":"Falcon",
    "description":"A boss bar, a title, a particle vortex and forty blocks being pulled in.","api_version":1,
    "permissions":["events","displays","particles","overlays"]})";
// The same scene without the blocks (and its own id: two mods cannot share one).
const char* const kDemoParticlesManifest = R"({"id":"blackhole-particles","name":"Blackhole, particles only","version":"1.0.0","author":"Falcon",
    "description":"The vortex and the overlays of the blackhole, without the blocks.","api_version":1,
    "permissions":["events","displays","particles","overlays"]})";

constexpr std::uint32_t kDemoRingAt = 128;      // "minecraft:glowstone"
constexpr std::uint32_t kDemoFlameAt = 160;     // "flame"
constexpr std::uint32_t kDemoBarAt = 176;       // "drain"
constexpr std::uint32_t kDemoBarNameAt = 192;   // "Blackhole"
constexpr std::uint32_t kDemoTitleAt = 208;     // "BLACKHOLE"
constexpr std::uint32_t kDemoSubtitleAt = 224;  // "the end of everything"
const std::vector<Segment> kDemoData{{kDemoRingAt, "minecraft:glowstone"}, {kDemoFlameAt, "flame"},  {kDemoBarAt, "drain"},
                                     {kDemoBarNameAt, "Blackhole"},        {kDemoTitleAt, "BLACKHOLE"}, {kDemoSubtitleAt, "the end of everything"}};

std::vector<Import> demoImports() {
    return {
        {"falcon", "display_spawn_block", {kI32, kI32, kF32, kF32, kF32}},
        {"falcon", "particles_spawn", {kI32, kI32, kF32, kF32, kF32, kF32, kF32, kF32, kI32, kF32, kF32, kF32, kF32, kI32, kI32}},
        {"falcon", "bossbar_add", {kI32, kI32, kI32, kI32, kF32, kI32, kI32}},
        {"falcon", "title_show", {kI32, kI32, kI32, kI32, kI32, kI32, kI32}},
    };
}

// On kEventWorldLoad: a title and a boss bar over the HUD, a vortex of flame at a fixed point in the sky, and forty blocks of glowstone on two rings round it -
// so that a frame captured with this mod in the folder differs from the same frame without it. `withBlocks` false leaves the blocks out: the same module, one
// part of the scene at a time, so a capture can say which of them a region of the frame is.
Bytes demoBody(bool withBlocks) {
    Bytes body;
    localGet(body, 0);
    pushI32(body, 3);  // kEventWorldLoad
    body.push_back(0x46);
    ifVoid(body);
    pushI32(body, static_cast<std::int32_t>(kDemoTitleAt));
    pushI32(body, 9);  // "BLACKHOLE"
    pushI32(body, static_cast<std::int32_t>(kDemoSubtitleAt));
    pushI32(body, 20);  // "the end of everything"
    pushI32(body, 10);
    pushI32(body, 200);
    pushI32(body, 20);
    callDrop(body, 3);
    pushI32(body, static_cast<std::int32_t>(kDemoBarAt));
    pushI32(body, 5);  // "drain"
    pushI32(body, static_cast<std::int32_t>(kDemoBarNameAt));
    pushI32(body, 9);  // "Blackhole"
    pushF32(body, 0.65f);
    pushI32(body, 2);  // red
    pushI32(body, 0);  // the plain bar
    callDrop(body, 2);
    // The vortex: four hundred particles that stay where they were spawned (speed 0), a minute of them (a capture is taken twenty seconds in).
    burst(body, static_cast<std::int32_t>(kDemoFlameAt), 5, 8.5f, 100.0f, 18.5f, 400, 1.8f, 0.0f, 60.0f, 0.35f, 0x00FFB050, 1);
    callDrop(body, 1);
    for (int ring = 0; withBlocks && ring < 2; ++ring) {
        const float radius = ring == 0 ? 1.6f : 3.2f;
        for (int i = 0; i < 20; ++i) {
            const double angle = 6.283185307179586 * static_cast<double>(i) / 20.0;
            const float x = 8.5f + radius * static_cast<float>(std::cos(angle));
            const float y = 100.0f + radius * static_cast<float>(std::sin(angle));
            const float z = 18.5f - static_cast<float>(ring) * 1.2f;
            pushI32(body, static_cast<std::int32_t>(kDemoRingAt));
            pushI32(body, 19);  // "minecraft:glowstone"
            pushF32(body, x);
            pushF32(body, y);
            pushF32(body, z);
            callDrop(body, 0);
        }
    }
    endBlock(body);
    // ... and a small burst every other tick, the way a vortex is kept up: every particle has the engine's own gravity, so a cloud spawned once falls out of
    // the sky. (The counter lives in the module's own memory, at 512: nothing Falcon keeps between events.)
    localGet(body, 0);
    pushI32(body, 1);  // kEventTick
    body.push_back(0x46);
    ifVoid(body);
    pushI32(body, 512);    // i32.const 512
    body.push_back(0x2D);  // i32.load8_u
    body.push_back(0x00);  // (alignment)
    body.push_back(0x00);  // (offset)
    localSet(body, 3);
    pushI32(body, 512);
    localGet(body, 3);
    pushI32(body, 1);
    body.push_back(0x6A);  // i32.add
    body.push_back(0x3A);  // i32.store8
    body.push_back(0x00);
    body.push_back(0x00);
    localGet(body, 3);
    pushI32(body, 1);
    body.push_back(0x71);  // i32.and
    pushI32(body, 0);
    body.push_back(0x46);  // i32.eq
    ifVoid(body);
    burst(body, static_cast<std::int32_t>(kDemoFlameAt), 5, 8.5f, 100.0f, 18.5f, 24, 1.4f, 0.05f, 1.5f, 0.3f, 0x00FFB050, 1);
    callDrop(body, 1);
    endBlock(body);
    endBlock(body);
    pushI32(body, 0);
    body.push_back(0x0B);
    return body;
}

// FALCON_WASM_DEMO=<dir> writes those modules into <dir>: blackhole.wasm (the whole scene) and blackhole-particles.wasm (the same without the blocks, so a
// capture can tell the vortex from the blocks). The end-to-end run a screenshot came from can be made again, and nothing is written without it. They are built
// from the same bytes as everything else here, so no C or Rust toolchain is needed to try the new API.
// FALCON_WASM_ARMOUR=<dir> writes armourhud.wasm into <dir>: a mod that frames six inventory slots and draws what each one holds - the four worn pieces, the off
// hand and the first hotbar slot - so a hidden capture can check that a mod's icon lands in the box it asked for, without a C or Rust toolchain to build a mod.
namespace armourdemo {

std::vector<Import> imports() {
    return {{"falcon", "hud_rect", {kI32, kI32, kI32, kI32, kI32}}, {"falcon", "hud_item", {kI32, kI32, kI32, kI32, kI32}}};
}

// One slot: the frame the icon must fill, then the icon.
void box(Bytes& body, std::int32_t slot, std::int32_t y) {
    pushI32(body, 10);
    pushI32(body, y);
    pushI32(body, 26);
    pushI32(body, y + 16);
    pushI32(body, 0x40FFFFFF);  // (a quarter-opaque white frame, so the capture shows where the icon belongs)
    callDrop(body, 0);
    pushI32(body, slot);
    pushI32(body, 0);  // kAlignLeft
    pushI32(body, 10);
    pushI32(body, y);
    pushI32(body, 1);
    callDrop(body, 1);
}

Bytes body() {
    Bytes out;
    localGet(out, 0);
    pushI32(out, 2);  // kEventFrame
    out.push_back(0x46);
    ifVoid(out);
    box(out, 36, 10);   // the boots
    box(out, 37, 30);   // the legs
    box(out, 38, 50);   // the chest
    box(out, 39, 70);   // the helmet
    box(out, 40, 90);   // the off hand
    box(out, 0, 110);   // the first hotbar slot
    endBlock(out);
    pushI32(out, 0);
    out.push_back(0x0B);
    return out;
}

}  // namespace armourdemo

const char* const kArmourDemoManifest =
    R"({"id":"armourhud","name":"Armour HUD","version":"1.0.0","api_version":2,"permissions":["hud"]})";

void writeArmourHudDemo() {
    const char* into = std::getenv("FALCON_WASM_ARMOUR");
    if (into == nullptr || into[0] == '\0') return;
    const fs::path file = fs::path(into) / "armourhud.wasm";
    writeFile(file, buildModule(kArmourDemoManifest, armourdemo::body(), armourdemo::imports()));
    std::printf("mods wasm: wrote %s\n", file.string().c_str());
}

void writeDemoMod() {
    const char* into = std::getenv("FALCON_WASM_DEMO");
    if (into == nullptr || into[0] == '\0') return;
    const fs::path folder = fs::path(into);
    writeFile(folder / "blackhole.wasm", buildModule(kDemoManifest, demoBody(true), demoImports(), true, false, kDemoData, 1));
    writeFile(folder / "blackhole-particles.wasm", buildModule(kDemoParticlesManifest, demoBody(false), demoImports(), true, false, kDemoData, 1));
    std::printf("mods wasm: wrote %s\n", folder.string().c_str());
}

}  // namespace

int main() {
    testManifest();
    testSandbox();
    testModHost();
    testNewSystems();
    testSecondHalf();
    testArmourHud();
    testCaptureModule();
    writeSecondHalfDemo();
    writeDemoMod();
    writeArmourHudDemo();
    if (g_failures == 0) std::printf("mods (wasm) tests passed\n");
    return g_failures == 0 ? 0 : 1;
}
