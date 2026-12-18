// The resource packs mods ship in their own folder (packs/mod_packs.*): what is checked before one is loaded, where it goes in the pack stack, and that it comes and goes with
// the mod's on/off flag. No game files and no graphics card.
#include "test_support.hpp"

#include "falcon/mods/wasm/manifest.hpp"
#include "falcon/mods/wasm/module_file.hpp"  // (the name of the manifest section a .wasm carries)
#include "falcon/packs/mod_packs.hpp"
#include "falcon/packs/server_packs.hpp"

#include <nlohmann/json.hpp>
#include <system_error>

namespace modpack_test {
namespace fs = std::filesystem;

constexpr const char* kAbcHash = "a9993e364706816aba3e25717850c26c9cd0d89d";  // (any 40 hex characters: a file name)

// A .wasm that carries nothing but a manifest: enough for the store, which reads the manifest and runs no code (no interpreter is needed in this build).
std::vector<unsigned char> makeModFile(const std::string& id, const std::string& name) {
    const std::string manifest = nlohmann::json{{"id", id}, {"name", name}, {"version", "1.0.0"}, {"api_version", 1}}.dump();
    const std::string section = falcon::wasm::kManifestSection;
    std::vector<unsigned char> out{0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00};  // "\0asm", version 1
    std::vector<unsigned char> payload;
    const auto uleb = [&payload](std::size_t value) {  // (a section's size and a string's length are unsigned LEB128; both here are small)
        do {
            unsigned char byte = static_cast<unsigned char>(value & 0x7Fu);
            value >>= 7;
            if (value != 0) byte |= 0x80u;
            payload.push_back(byte);
        } while (value != 0);
    };
    uleb(1 + section.size() + manifest.size());  // the section: its name's length byte, the name, and the manifest (the size counts all three)
    uleb(section.size());
    payload.insert(payload.end(), section.begin(), section.end());
    payload.insert(payload.end(), manifest.begin(), manifest.end());
    out.push_back(0x00);  // a custom section
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

// One mod of a mods folder: <folder>/<id>.wasm and <folder>/<id>/ with a pack.mcmeta and one picture.
void writeMod(const fs::path& mods, const std::string& id, const std::string& name, const std::string& mcmeta,
              const std::string& picturePath = "assets/minecraft/textures/block/stone.png", const std::string& picture = "png") {
    writeBytes(mods / (id + ".wasm"), makeModFile(id, name));
    fs::create_directories((mods / id / picturePath).parent_path());
    writeText(mods / id / "pack.mcmeta", mcmeta);
    writeText(mods / id / picturePath, picture);
}

// The one pack.mcmeta a working mod ships.
const char* const kGoodMcmeta = R"({"pack":{"pack_format":104,"description":"Example textures"}})";

// A refusal that was not expected is printed with its reason: a scan that quietly takes nothing looks the same as a fixture that is not a pack, and the reason is the
// difference.
void printRefusals(const std::vector<falcon::ModPackRefusal>& refusals) {
    for (const falcon::ModPackRefusal& refusal : refusals) std::cerr << "  mod pack refused: " << refusal.modId << ": " << refusal.reason << '\n';
}

std::string reasonOf(const std::vector<falcon::ModPackRefusal>& refusals, const std::string& modId) {
    for (const falcon::ModPackRefusal& refusal : refusals) {
        if (refusal.modId == modId) return refusal.reason;
    }
    return {};
}

}  // namespace modpack_test

// ---- what is checked before a mod's folder becomes a pack ---------------------------------------------------------------------------------------------
void test_mod_pack_validation() {
    using namespace modpack_test;
    const fs::path base = fs::temp_directory_path() / "falcon_mod_pack_check";
    std::error_code ec;
    fs::remove_all(base, ec);

    // A good folder: the game's namespace and its own, the description off the pack.mcmeta, the files counted.
    {
        const fs::path folder = base / "examplemod";
        fs::create_directories(folder / "assets" / "minecraft" / "textures" / "block");
        fs::create_directories(folder / "assets" / "examplemod" / "lang");
        writeText(folder / "pack.mcmeta", kGoodMcmeta);
        writeText(folder / "assets" / "minecraft" / "textures" / "block" / "stone.png", "not really a png");
        writeText(folder / "assets" / "examplemod" / "lang" / "en_us.json", R"({"block.examplemod.thing":"Thing"})");
        const falcon::ModPackCheck check = falcon::checkModPackFolder(folder, "examplemod");
        CHECK(check.ok && check.error.empty());
        CHECK(check.description == "Example textures");
        CHECK(check.files == 3 && check.bytes > 0);
        CHECK(check.foreignNamespaces.empty());
    }

    // No pack.mcmeta, or one that is not a pack, or one for another version of the game: refused with what is wrong, never loaded.
    {
        const fs::path folder = base / "nometa";
        fs::create_directories(folder / "assets" / "minecraft");
        CHECK(!falcon::checkModPackFolder(folder, "nometa").ok);
        CHECK(falcon::checkModPackFolder(folder, "nometa").error.find("pack.mcmeta") != std::string::npos);
        writeText(folder / "pack.mcmeta", "not json at all");
        CHECK(!falcon::checkModPackFolder(folder, "nometa").ok);
        writeText(folder / "pack.mcmeta", R"({"pack":{}})");
        CHECK(!falcon::checkModPackFolder(folder, "nometa").ok);
        writeText(folder / "pack.mcmeta", R"({"pack":{"pack_format":5,"description":"Ancient"}})");
        const falcon::ModPackCheck old = falcon::checkModPackFolder(folder, "nometa");
        CHECK(!old.ok && old.error.find("older") != std::string::npos);
        writeText(folder / "pack.mcmeta", R"({"pack":{"min_format":200,"description":"From the future"}})");
        const falcon::ModPackCheck future = falcon::checkModPackFolder(folder, "nometa");
        CHECK(!future.ok && future.error.find("newer") != std::string::npos);
    }

    // A pack.mcmeta without any assets, an id that is not one, and a folder that is not there.
    {
        const fs::path folder = base / "empty";
        fs::create_directories(folder);
        writeText(folder / "pack.mcmeta", kGoodMcmeta);
        CHECK(!falcon::checkModPackFolder(folder, "empty").ok);  // (no assets/: it changes nothing)
        CHECK(!falcon::checkModPackFolder(base / "examplemod", "Not An Id").ok);
        CHECK(!falcon::checkModPackFolder(base / "examplemod", "").ok);
        CHECK(!falcon::checkModPackFolder(base / "missing", "missing").ok);
        CHECK(!falcon::checkModPackFolder(base / "examplemod" / "pack.mcmeta", "examplemod").ok);  // (a file, not a folder)
    }

    // The caps: a folder of too many files, of too many bytes, or with a pack.mcmeta that is too big for what it is, is refused rather than read.
    {
        const fs::path folder = base / "big";
        fs::create_directories(folder / "assets" / "minecraft" / "textures");
        writeText(folder / "pack.mcmeta", kGoodMcmeta);
        for (int i = 0; i < 6; ++i) writeText(folder / "assets" / "minecraft" / "textures" / ("p" + std::to_string(i) + ".png"), "x");
        falcon::ModPackLimits limits;
        limits.maxFiles = 4;
        const falcon::ModPackCheck many = falcon::checkModPackFolder(folder, "big", limits);
        CHECK(!many.ok && many.error.find("files") != std::string::npos);
        falcon::ModPackLimits small;
        small.maxBytes = 8;  // (the pack.mcmeta alone is bigger than that)
        CHECK(!falcon::checkModPackFolder(folder, "big", small).ok);
        falcon::ModPackLimits tinyMeta;
        tinyMeta.maxMcmetaBytes = 4;
        const falcon::ModPackCheck meta = falcon::checkModPackFolder(folder, "big", tinyMeta);
        CHECK(!meta.ok && meta.error.find("pack.mcmeta") != std::string::npos);
    }

    // A link in the folder is refused where the test can make one (Windows needs a privilege for it): a pack that reaches out of itself is how one mod would read another's
    // files or the player's own.
    {
        const fs::path folder = base / "linked";
        fs::create_directories(folder / "assets" / "minecraft");
        writeText(folder / "pack.mcmeta", kGoodMcmeta);
        std::error_code linkEc;
        fs::create_symlink(base / "examplemod" / "pack.mcmeta", folder / "assets" / "minecraft" / "linked.png", linkEc);
        if (!linkEc) {
            const falcon::ModPackCheck check = falcon::checkModPackFolder(folder, "linked");
            CHECK(!check.ok && check.error.find("link") != std::string::npos);
            // ... and a folder that is one itself.
            const falcon::ModPackCheck through = falcon::checkModPackFolder(folder / "assets" / "minecraft" / "linked.png", "linked");
            CHECK(!through.ok);
        }
    }

    // The namespaces a mod may not touch are reported (they are not served, see the store's openSource below).
    {
        const fs::path folder = base / "nosy";
        fs::create_directories(folder / "assets" / "minecraft");
        fs::create_directories(folder / "assets" / "othermod" / "textures");
        writeText(folder / "pack.mcmeta", kGoodMcmeta);
        writeText(folder / "assets" / "othermod" / "textures" / "x.png", "mine");
        const falcon::ModPackCheck check = falcon::checkModPackFolder(folder, "nosy");
        CHECK(check.ok);
        CHECK((check.foreignNamespaces == std::vector<std::string>{"othermod"}));
    }
    fs::remove_all(base, ec);
}

// ---- the store, the ordering, and a mod switched on and off ------------------------------------------------------------------------------------------
void test_mod_pack_store_and_order() {
    using namespace modpack_test;
    const fs::path base = fs::temp_directory_path() / "falcon_mod_pack_store";
    std::error_code ec;
    fs::remove_all(base, ec);
    const fs::path assets = base / "game" / "assets";
    const fs::path gameDir = base / "dotminecraft";
    const fs::path mods = gameDir / "mods";
    const fs::path config = gameDir / "config";
    fs::create_directories(assets / "minecraft" / "lang");
    writeText(assets / "minecraft" / "lang" / "en_us.json",
              R"json({"pack.nameAndSource":"%s (%s)","pack.source.builtin":"built-in","pack.source.server":"server",
                       "resourcePack.server.name":"World Specific Resources",
                       "resourcePack.vanilla.name":"Default","resourcePack.vanilla.description":"Vanilla look"})json");
    fs::create_directories(gameDir / "resourcepacks" / "Player Pack");
    writeText(gameDir / "resourcepacks" / "Player Pack" / "pack.mcmeta", R"({"pack":{"pack_format":104,"description":"The player's"}})");

    writeMod(mods, "examplemod", "Example Mod", kGoodMcmeta);

    // The fixture's module is written by hand, so it is checked before the store is asked about it: a section whose size is a byte short truncates the manifest and the
    // scan would find nothing, which is a bug in the fixture and not in the store.
    {
        std::string error;
        const std::optional<falcon::wasm::Manifest> manifest = falcon::wasm::readManifestFromFile(mods / "examplemod.wasm", error);
        if (!manifest) std::cerr << "  the fixture module cannot be read: " << error << '\n';
        CHECK(manifest.has_value() && manifest->id == "examplemod");
    }

    falcon::ModPackStore& store = falcon::ModPackStore::instance();
    store.clear();
    store.setFolders({mods}, config);
    const std::uint64_t before = store.revision();
    store.scan();
    if (!store.refusals().empty()) printRefusals(store.refusals());
    CHECK(store.refusals().empty());  // (the folder is a pack: a scan that takes nothing has to say why)
    CHECK(store.revision() != before);
    CHECK(store.packs().size() == 1);
    const std::optional<falcon::ModPack> found = store.find("examplemod");
    CHECK(found.has_value());
    CHECK(found && found->title == "Example Mod" && found->description == "Example textures" && found->folder == mods / "examplemod");
    CHECK((store.ids() == std::vector<std::string>{"mod/examplemod"}));
    CHECK((store.namespaces() == std::vector<std::string>{"examplemod"}));
    // Reading the same folder again changes nothing (a revision only goes up when the stack is not the one that should be on).
    const std::uint64_t afterFirst = store.revision();
    store.scan();
    CHECK(store.revision() == afterFirst);

    // What the pack serves: the game's files and its own, never another mod's.
    {
        const fs::path folder = mods / "examplemod";
        fs::create_directories(folder / "assets" / "examplemod");
        writeText(folder / "assets" / "examplemod" / "own.txt", "own");
        fs::create_directories(folder / "assets" / "othermod");
        writeText(folder / "assets" / "othermod" / "theirs.txt", "theirs");
        const auto source = falcon::ModPackStore::instance().openSource("mod/examplemod");
        CHECK(source != nullptr);
        if (source) {
            CHECK(source->contains(falcon::ResourceLocation("minecraft", "textures/block/stone.png")));
            CHECK(source->contains(falcon::ResourceLocation("examplemod", "own.txt")));
            CHECK(!source->contains(falcon::ResourceLocation("othermod", "theirs.txt")));
            CHECK(!source->contains(falcon::ResourceLocation("minecraft", "textures/block/dirt.png")));
        }
        CHECK(falcon::ModPackStore::instance().openSource("mod/nosuchmod") == nullptr);
        CHECK(falcon::ModPackStore::instance().openSource("file/examplemod") == nullptr);
    }

    // A mod's pack is listed by the repository, over the player's packs, and cannot be taken off.
    const falcon::ResourceManager resources(assets);
    const falcon::Language language = falcon::Language::load(resources, "en_us");
    falcon::ServerPackStore::instance().clear();
    falcon::PackRepository repo = falcon::PackRepository::load(language, assets, gameDir);
    CHECK((repo.modPackIds() == std::vector<std::string>{"mod/examplemod"}));
    const falcon::PackInfo* listed = repo.find("mod/examplemod");
    CHECK(listed != nullptr && listed->mod && listed->required && !listed->server && !listed->builtIn);
    CHECK(listed != nullptr && listed->title == "Example Mod" && listed->compatibility == falcon::PackCompatibility::Compatible);
    CHECK(repo.openSource("mod/examplemod") != nullptr);

    // A pack a server sends goes over it; the player's own are under it. Neither the server's pack nor the mod's is the player's to move, and neither is written into the options.
    std::string serverPack;
    {
        serverPack = falcon::serverPackId(kAbcHash);
        const fs::path file = gameDir / "server-resource-packs" / (std::string(kAbcHash) + ".zip");
        writeBytes(file, makeZip({{"pack.mcmeta", R"({"pack":{"description":"Server look","min_format":104,"max_format":105}})"},
                                  {"assets/minecraft/textures/a.txt", "server payload"}}));
        falcon::ServerPack pack;
        pack.hash = kAbcHash;
        pack.file = file;
        pack.required = true;
        falcon::ServerPackStore::instance().add(pack);
        repo.syncServerPacks();
    }
    {
        falcon::PackSelectionModel model(repo, {"vanilla"});
        CHECK((model.available() == std::vector<std::string>{"file/Player Pack"}));  // (these assets carry no built-in packs)
        CHECK((model.selected() == std::vector<std::string>{serverPack, "mod/examplemod", "vanilla"}));
        CHECK(!model.canUnselect("mod/examplemod") && !model.canUnselect(serverPack));
        CHECK(!model.canMoveUp("mod/examplemod") && !model.canMoveDown("mod/examplemod"));
        CHECK(!model.canMoveUp(serverPack) && !model.canMoveDown(serverPack));

        // A pack the player picks goes above their own but under the mod's and the server's.
        model.select("file/Player Pack");
        CHECK((model.selected() == std::vector<std::string>{serverPack, "mod/examplemod", "file/Player Pack", "vanilla"}));
        CHECK(!model.canMoveUp("file/Player Pack"));  // (the mod's pack is above it)
        // ... and the options keep only the player's own.
        CHECK((model.commitIds() == std::vector<std::string>{"vanilla", "file/Player Pack"}));
    }

    // The store reads the mods folder of Falcon's own as well, and the first one to hold a mod id wins.
    {
        const fs::path other = base / "falcon_mods";
        writeMod(other, "examplemod", "Shadowed", R"({"pack":{"pack_format":104,"description":"Not this one"}})");
        store.setFolders({mods, other}, config);
        store.scan();
        CHECK(store.packs().size() == 1 && store.find("examplemod") && store.find("examplemod")->title == "Example Mod");
        store.setFolders({mods}, config);
        store.scan();
    }

    // Refused at the store, each with its reason: a folder whose module calls itself something else, one with no module at all, and one under an id no module can match.
    {
        writeMod(mods, "liar", "Liar", kGoodMcmeta);
        writeBytes(mods / "liar.wasm", makeModFile("someonelsesmod", "Someone else's"));
        writeMod(mods, "orphan", "Orphan", kGoodMcmeta);
        fs::remove(mods / "orphan.wasm");
        fs::create_directories(mods / "Bad Id" / "assets" / "minecraft");
        writeText(mods / "Bad Id" / "pack.mcmeta", kGoodMcmeta);
        writeBytes(mods / "Bad Id.wasm", makeModFile("badid", "Not the folder's name"));
        store.scan();
        CHECK(store.packs().size() == 1);  // (only examplemod)
        CHECK(!store.find("liar") && !store.find("orphan") && !store.find("Bad Id"));
        CHECK((store.ids() == std::vector<std::string>{"mod/examplemod"}));
        // Every one of them says why, exactly as the log line does: a folder that is silently not there is the failure this test exists for.
        const std::vector<falcon::ModPackRefusal> refused = store.refusals();
        if (refused.size() != 3) printRefusals(refused);
        CHECK(refused.size() == 3);
        CHECK(reasonOf(refused, "liar").find("calls itself 'someonelsesmod'") != std::string::npos);
        CHECK(reasonOf(refused, "orphan").find("no usable orphan.wasm") != std::string::npos);
        CHECK(reasonOf(refused, "Bad Id").find("calls itself 'badid'") != std::string::npos);
        fs::remove_all(mods / "liar", ec);
        fs::remove(mods / "liar.wasm", ec);
        fs::remove_all(mods / "orphan", ec);
        fs::remove_all(mods / "Bad Id", ec);
        fs::remove(mods / "Bad Id.wasm", ec);
    }

    // Switched off and on again: the pack goes and comes back, and the revision moves both times - which is what the reloader watches to build the stack again between two
    // frames, with the world still open.
    {
        const std::uint64_t beforeOff = store.revision();
        writeText(config / "examplemod.json", R"({"id":"examplemod","enabled":false})");
        store.scan();
        CHECK(store.packs().empty() && store.revision() != beforeOff);
        CHECK(store.refusals().empty());  // (a mod the player switched off is not a folder that is wrong)
        repo.syncModPacks();
        CHECK(repo.modPackIds().empty() && repo.find("mod/examplemod") == nullptr);  // (the pack is off the list it was on)
        const falcon::PackSelectionModel off(repo, {"vanilla"});
        CHECK((off.selected() == std::vector<std::string>{serverPack, "vanilla"}));

        const std::uint64_t beforeOn = store.revision();
        writeText(config / "examplemod.json", R"({"id":"examplemod","enabled":true})");
        store.scan();
        CHECK(store.packs().size() == 1 && store.revision() != beforeOn);
        repo.syncModPacks();
        CHECK((repo.modPackIds() == std::vector<std::string>{"mod/examplemod"}));
        CHECK(repo.openSource("mod/examplemod") != nullptr);
    }

    // The pack's own files are read through the repository: a mod is how a picture replaces one of the game's.
    {
        const auto source = repo.openSource("mod/examplemod");
        CHECK(source != nullptr);
        if (source) CHECK(source->read(falcon::ResourceLocation("minecraft", "textures/block/stone.png")).has_value());
    }

    // Leaving it all as it was found, for the rest of the suite (the store and the server packs are one per process).
    store.clear();
    store.setFolders({}, {});
    falcon::ServerPackStore::instance().remove(kAbcHash);
    fs::remove_all(base, ec);
}
