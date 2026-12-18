// The server's resource packs: the two configuration packets that carry them, the SHA-1 a downloaded pack is checked by, and the pack
// repository and selection model that put a server's pack on top of the player's own. No network and no graphics card: the download itself is
// checked by its parts (the hash, the zip), not by fetching anything.
#include "falcon/assets/resource_location.hpp"
#include "falcon/assets/resource_manager.hpp"
#include "falcon/net/bytes.hpp"
#include "falcon/net/crypto.hpp"
#include "falcon/net/protocol_data.hpp"
#include "falcon/net/resource_pack.hpp"
#include "falcon/packs/pack_repository.hpp"
#include "falcon/packs/pack_selection_model.hpp"
#include "falcon/packs/server_packs.hpp"
#include "falcon/text/language.hpp"
#include "falcon/text/styled_text.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {
int g_failures = 0;
}

#define CHECK(expr)                                                                        \
    do {                                                                                   \
        if (!(expr)) {                                                                     \
            std::cerr << __FILE__ << ':' << __LINE__ << ": CHECK failed: " << #expr << '\n'; \
            ++g_failures;                                                                  \
        }                                                                                  \
    } while (false)

using namespace falcon;
using namespace falcon::net;

namespace {

namespace fs = std::filesystem;

// The SHA-1 of "abc": what a pack's file has to be named after.
constexpr const char* kAbcHash = "a9993e364706816aba3e25717850c26c9cd0d89d";

// ---- helpers to build a zip in memory (as the client tests' one does) ---------------------------------
void put16(std::vector<unsigned char>& b, unsigned v) {
    b.push_back(static_cast<unsigned char>(v & 0xFF));
    b.push_back(static_cast<unsigned char>((v >> 8) & 0xFF));
}
void put32(std::vector<unsigned char>& b, unsigned v) {
    put16(b, v & 0xFFFF);
    put16(b, v >> 16);
}

std::vector<unsigned char> makeZip(const std::vector<std::pair<std::string, std::string>>& files) {
    std::vector<unsigned char> out;
    std::vector<unsigned> offsets;
    for (const auto& [name, data] : files) {
        offsets.push_back(static_cast<unsigned>(out.size()));
        put32(out, 0x04034b50);
        put16(out, 20); put16(out, 0); put16(out, 0);  // stored
        put16(out, 0); put16(out, 0); put32(out, 0);
        put32(out, static_cast<unsigned>(data.size())); put32(out, static_cast<unsigned>(data.size()));
        put16(out, static_cast<unsigned>(name.size())); put16(out, 0);
        out.insert(out.end(), name.begin(), name.end());
        out.insert(out.end(), data.begin(), data.end());
    }
    const auto centralStart = static_cast<unsigned>(out.size());
    for (std::size_t i = 0; i < files.size(); ++i) {
        put32(out, 0x02014b50);
        put16(out, 20); put16(out, 20); put16(out, 0); put16(out, 0);
        put16(out, 0); put16(out, 0); put32(out, 0);
        put32(out, static_cast<unsigned>(files[i].second.size())); put32(out, static_cast<unsigned>(files[i].second.size()));
        put16(out, static_cast<unsigned>(files[i].first.size())); put16(out, 0); put16(out, 0);
        put16(out, 0); put16(out, 0); put32(out, 0); put32(out, offsets[i]);
        out.insert(out.end(), files[i].first.begin(), files[i].first.end());
    }
    const auto centralSize = static_cast<unsigned>(out.size()) - centralStart;
    put32(out, 0x06054b50);
    put16(out, 0); put16(out, 0); put16(out, static_cast<unsigned>(files.size()));
    put16(out, static_cast<unsigned>(files.size())); put32(out, centralSize); put32(out, centralStart);
    put16(out, 0);
    return out;
}

void writeBytes(const fs::path& file, const std::vector<unsigned char>& bytes) {
    fs::create_directories(file.parent_path());
    std::ofstream out(file, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

void writeText(const fs::path& file, const std::string& text) { writeBytes(file, std::vector<unsigned char>(text.begin(), text.end())); }

Uuid testUuid() {
    Uuid id{};
    for (std::size_t i = 0; i < id.size(); ++i) id[i] = static_cast<std::uint8_t>(i * 3 + 1);
    return id;
}

// A text component as the network writes it: the tag type and then its payload (Tag.TAG_STRING: a short length and the bytes).
void writePlainComponent(Writer& w, const std::string& text) {
    w.u8(8);
    w.i16(static_cast<int>(text.size()));
    w.data.insert(w.data.end(), text.begin(), text.end());
}

// ---- ClientboundSelectKnownPacks / ServerboundSelectKnownPacks (configuration 15 and 7) --------------
// KnownPack on the wire is three strings — namespace, id, version — and no hash (paper-26.3.jar, KnownPack.STREAM_CODEC); the list's count is a
// VarInt in front of them (ByteBufCodecs.list()).
void test_known_packs() {
    // A body written the way the game writes it, byte for byte.
    Writer raw;
    raw.varint(2);
    raw.string("minecraft");
    raw.string("core");
    raw.string("26.3");
    raw.string("file");
    raw.string("My Pack.zip");
    raw.string("1");
    Reader rawReader(raw.data);
    std::vector<KnownPack> packs;
    CHECK(readKnownPacks(rawReader, packs));
    CHECK(packs.size() == 2);
    CHECK(packs[0].nameSpace == "minecraft" && packs[0].id == "core" && packs[0].version == "26.3");
    CHECK(packs[1].nameSpace == "file" && packs[1].id == "My Pack.zip" && packs[1].version == "1");
    CHECK(rawReader.left() == 0);  // (exactly three strings for each: a hash left over would be read as the next pack)

    // The writer and the reader agree (one pack, byte for byte).
    Writer one;
    one.varint(1);
    one.string("minecraft");
    one.string("core");
    one.string("26.3");
    Writer written;
    writeKnownPacks(written, {{"minecraft", "core", "26.3"}});
    CHECK(written.data == one.data);
    Reader back(written.data);
    CHECK(readKnownPacks(back, packs) && packs.size() == 1 && packs[0].nameSpace == "minecraft");
    CHECK(back.left() == 0);

    // The list the client answers with: none, when it has none of them.
    Writer answer;
    writeKnownPacks(answer, {});
    Reader empty(answer.data);
    std::vector<KnownPack> none;
    CHECK(readKnownPacks(empty, none));
    CHECK(none.empty());

    // A count no server would send, a body that stops in the middle of a pack, and a pack with no id.
    Writer silly;
    silly.varint(100000);
    Reader tooMany(silly.data);
    CHECK(!readKnownPacks(tooMany, none));
    Writer cut;
    cut.varint(1);
    cut.string("minecraft");
    Reader truncated(cut.data);
    CHECK(!readKnownPacks(truncated, none));
    Writer nameless;
    nameless.varint(1);
    nameless.string("minecraft");
    nameless.string("");
    nameless.string("26.3");
    Reader namelessReader(nameless.data);
    CHECK(!readKnownPacks(namelessReader, none));
}

// ---- ClientboundResourcePackPushPacket (configuration 9) -------------------------------------------
// UUID, url (a string), hash (a string of at most 40 characters), required (a boolean), then the optional prompt: a boolean and, when there is
// one, a network NBT tag (paper-26.3.jar, ClientboundResourcePackPushPacket.STREAM_CODEC with ComponentSerialization).
void test_add_resource_pack() {
    const Uuid id = testUuid();
    Writer w;
    w.uuid(id);
    w.string("https://example.invalid/pack.zip");
    w.string(kAbcHash);
    w.boolean(true);   // required
    w.boolean(false);  // no prompt
    Reader r(w.data);
    ServerResourcePackPush push;
    CHECK(readServerResourcePackPush(r, push));
    CHECK(push.id == id);
    CHECK(push.url == "https://example.invalid/pack.zip");
    CHECK(push.hash == kAbcHash);
    CHECK(push.required);
    CHECK(push.prompt.empty());
    CHECK(r.left() == 0);

    // The same hash in capitals is the same pack; a prompt is read as text.
    Writer told;
    told.uuid(id);
    told.string("http://example.invalid/pack.zip");
    told.string("A9993E364706816ABA3E25717850C26C9CD0D89D");
    told.boolean(false);
    told.boolean(true);
    writePlainComponent(told, "Falcon test pack");
    Reader toldReader(told.data);
    ServerResourcePackPush offered;
    CHECK(readServerResourcePackPush(toldReader, offered));
    CHECK(offered.hash == kAbcHash);
    CHECK(!offered.required);
    CHECK(plainText(offered.prompt) == "Falcon test pack");

    // What is not a resource pack is turned away: another scheme, no scheme, a hash that is not a SHA-1, a body that stops short.
    for (const char* url : {"ftp://example.invalid/pack.zip", "example.invalid/pack.zip", "", "https://"}) {
        Writer bad;
        bad.uuid(id);
        bad.string(url);
        bad.string(kAbcHash);
        bad.boolean(true);
        bad.boolean(false);
        Reader badReader(bad.data);
        ServerResourcePackPush ignored;
        CHECK(!readServerResourcePackPush(badReader, ignored));
    }
    Writer badHash;
    badHash.uuid(id);
    badHash.string("https://example.invalid/pack.zip");
    badHash.string("not-a-hash");
    badHash.boolean(true);
    badHash.boolean(false);
    Reader badHashReader(badHash.data);
    ServerResourcePackPush ignored;
    CHECK(!readServerResourcePackPush(badHashReader, ignored));
    // The hash is at most 40 characters on the wire (stringUtf8(40)): a longer one is not a pack.
    Writer longHash;
    longHash.uuid(id);
    longHash.string("https://example.invalid/pack.zip");
    longHash.string(kAbcHash + std::string(1, 'a'));
    longHash.boolean(false);
    longHash.boolean(false);
    Reader longHashReader(longHash.data);
    ServerResourcePackPush tooLong;
    CHECK(!readServerResourcePackPush(longHashReader, tooLong));
    const Bytes nothing;
    Reader nothingReader(nothing);
    CHECK(!readServerResourcePackPush(nothingReader, ignored));
}

// ---- ClientboundResourcePackPopPacket (configuration 8) ---------------------------------------------
// An optional UUID on the wire: a boolean and, when it is set, the id of the pack to take back; not set means every pack the server sent goes.
void test_remove_resource_pack() {
    const Uuid id = testUuid();
    Writer named;
    named.boolean(true);
    named.uuid(id);
    Reader namedReader(named.data);
    ServerResourcePackPop pop;
    CHECK(readServerResourcePackPop(namedReader, pop));
    CHECK(!pop.all && pop.id == id);
    CHECK(namedReader.left() == 0);

    Writer every;
    every.boolean(false);
    Reader everyReader(every.data);
    CHECK(readServerResourcePackPop(everyReader, pop));
    CHECK(pop.all && everyReader.left() == 0);

    const Bytes nothing;
    Reader nothingReader(nothing);
    CHECK(!readServerResourcePackPop(nothingReader, pop));  // (not even the boolean is there)
}

// ---- ServerboundResourcePackPacket (configuration 6) -------------------------------------------------
// The body is the pack's UUID and the action, and the action is written with FriendlyByteBuf.writeEnum: its ordinal as a VarInt. The ordinals
// are the Action constants in the order the game declares them (paper-26.3.jar).
void test_status() {
    const Uuid id = testUuid();
    for (const ResourcePackStatus status : {ResourcePackStatus::Accepted, ResourcePackStatus::Downloaded, ResourcePackStatus::SuccessfullyLoaded}) {
        Writer w;
        writeResourcePackStatus(w, id, status);
        CHECK(w.data.size() == 17);  // (a uuid and a one-byte number)
        Reader r(w.data);
        CHECK(r.uuid() == id);
        CHECK(r.varint() == static_cast<int>(status));
    }
    CHECK(static_cast<int>(ResourcePackStatus::Accepted) == 3);  // Action: loaded 0, declined 1, failed download 2, accepted 3 ...
    CHECK(static_cast<int>(ResourcePackStatus::Downloaded) == 4);
    CHECK(static_cast<int>(ResourcePackStatus::SuccessfullyLoaded) == 0);
}

// ---- the file a pack is checked by -----------------------------------------------------------------
void test_pack_hash() {
    const fs::path base = fs::temp_directory_path() / "falcon_server_pack_hash_test";
    fs::remove_all(base);
    const fs::path file = base / (std::string(kAbcHash) + ".zip");
    writeText(file, "abc");
    CHECK(sha1HexOfFile(file) == kAbcHash);
    std::string error;
    CHECK(verifyPackFile(file, kAbcHash, error) && error.empty());
    CHECK(!verifyPackFile(file, std::string(40, 'b'), error) && !error.empty());  // another pack
    error.clear();
    CHECK(!verifyPackFile(base / "missing.zip", kAbcHash, error) && !error.empty());
    CHECK(sha1HexOfFile(base / "missing.zip").empty());
    // A hash is a file name here: anything but 40 hex characters is refused (nothing that could step out of the folder).
    CHECK(!verifyPackFile(file, "../../evil", error));
    CHECK(!isPackHash("../../evil") && !isPackHash(std::string(39, 'a')) && isPackHash(kAbcHash));
    CHECK(lowerPackHash("A9993E364706816ABA3E25717850C26C9CD0D89D") == kAbcHash);
    std::error_code ec;
    fs::remove_all(base, ec);
}

// ---- the packs of the server, and the repository that lists them above the player's own --------------
void test_store_and_repository() {
    const fs::path base = fs::temp_directory_path() / "falcon_server_pack_test";
    fs::remove_all(base);
    const fs::path assets = base / "game" / "assets";
    const fs::path gameDir = base / "dotminecraft";
    fs::create_directories(assets / "minecraft" / "lang");
    writeText(assets / "minecraft" / "lang" / "en_us.json",
              R"json({"pack.nameAndSource":"%s (%s)","pack.source.builtin":"built-in","pack.source.server":"server",
                       "resourcePack.server.name":"World Specific Resources",
                       "resourcePack.vanilla.name":"Default","resourcePack.vanilla.description":"Vanilla look"})json");

    ServerPackStore& store = ServerPackStore::instance();
    store.clear();
    const ResourceManager resources(assets);
    const Language language = Language::load(resources, "en_us");
    PackRepository repo = PackRepository::load(language, assets, gameDir);
    CHECK(repo.serverPackIds().empty());  // (nothing of a server before one is joined)
    CHECK(store.directory() == gameDir / "server-resource-packs");

    // A pack the server sent: the file it was saved as, and what the server asked of it.
    const fs::path file = gameDir / "server-resource-packs" / (std::string(kAbcHash) + ".zip");
    writeBytes(file, makeZip({{"pack.mcmeta", R"({"pack":{"description":"Server look","min_format":104,"max_format":105}})"},
                              {"assets/minecraft/textures/a.txt", "pack payload"}}));
    const std::uint64_t before = store.revision();
    ServerPack pack;
    pack.hash = kAbcHash;
    pack.file = file;
    pack.required = true;
    pack.prompt = "Server look";
    store.add(pack);
    CHECK(store.revision() != before);
    CHECK(store.contains(kAbcHash));
    CHECK(store.packs().size() == 1);

    repo.syncServerPacks();
    const std::string id = serverPackId(kAbcHash);
    CHECK(id == "server/" + std::string(kAbcHash) + ".zip");
    CHECK((repo.serverPackIds() == std::vector<std::string>{id}));
    const PackInfo* listed = repo.find(id);
    CHECK(listed != nullptr && listed->server && listed->required && !listed->builtIn);
    CHECK(listed->title == "World Specific Resources");  // (the game's name for a server's pack, resourcePack.server.name)
    CHECK(listed->description == "Server look (server)");
    CHECK(listed->compatibility == PackCompatibility::Compatible);
    // The pack's files are read through the repository as any pack's are.
    const auto source = repo.openSource(id);
    CHECK(source != nullptr);
    if (source) {
        const auto bytes = source->read(ResourceLocation("minecraft", "textures/a.txt"));
        CHECK(bytes && std::string(bytes->begin(), bytes->end()) == "pack payload");
    }

    // The screen lists it above everything and the player cannot turn it off; it is not written into the options.
    const PackSelectionModel model(repo, {"vanilla"});
    CHECK(!model.selected().empty() && model.selected().front() == id);
    CHECK(!model.canUnselect(id));
    const std::vector<std::string> committed = model.commitIds();
    CHECK(std::find(committed.begin(), committed.end(), id) == committed.end());
    CHECK(std::find(committed.begin(), committed.end(), "vanilla") != committed.end());

    // The server is left: the pack is off the stack again (the file stays on disk).
    store.clear();
    CHECK(store.revision() != before);
    repo.syncServerPacks();
    CHECK(repo.find(id) == nullptr);
    CHECK(repo.serverPackIds().empty());
    CHECK(fs::exists(file));
    store.clear();
    std::error_code ec;
    fs::remove_all(base, ec);
}

}  // namespace

int main() {
    test_known_packs();
    test_add_resource_pack();
    test_remove_resource_pack();
    test_status();
    test_pack_hash();
    test_store_and_repository();
    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "All tests passed\n";
    return 0;
}
