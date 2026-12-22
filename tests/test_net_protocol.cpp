// The multiplayer protocol's data: the byte reader and writer and the item stacks as the network writes them (no game data is needed).
#include "test_net_vectors.hpp"

#include "falcon/game/overlays.hpp"
#include "falcon/net/bytes.hpp"
#include "falcon/net/crypto.hpp"
#include "falcon/net/last_seen.hpp"
#include "falcon/net/multiplayer_client.hpp"
#include "falcon/net/server_commands.hpp"
#include "falcon/net/session_auth.hpp"
#include "falcon/net/skin_fetcher.hpp"
#include "falcon/render/mob_renderer.hpp"
#include "falcon/net/protocol_data.hpp"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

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

void test_varints() {
    for (const int v : {0, 1, 127, 128, 255, 300, 25565, 2097151, 2147483647, -1}) {
        Writer w;
        w.varint(v);
        Reader r(w.data);
        CHECK(r.varint() == v);
        CHECK(r.ok);
        CHECK(r.left() == 0);
    }
    Writer w;
    w.varint(300);
    CHECK(w.data.size() == 2);  // 300 takes two bytes
}

void test_reader_runs_out() {
    const Bytes none;
    Reader r(none);
    (void)r.i32();
    CHECK(!r.ok);  // reading past the end is an error, not a crash
}

ComponentIds ids() {
    ComponentIds c;
    c.damage = 3;
    c.enchantments = 9;
    c.customData = 20;
    c.unbreakable = 5;
    c.glintOverride = 11;
    return c;
}

void test_item_stacks() {
    {  // nothing: a count of zero is all there is
        Writer w;
        w.varint(0);
        Reader r(w.data);
        bool known = true;
        const ItemStack s = readItemStack(r, ids(), known);
        CHECK(s.isEmpty());
        CHECK(known);
        CHECK(r.left() == 0);
    }
    {  // a plain stack: five of item 123
        Writer w;
        w.varint(5);
        w.varint(123);
        w.varint(0);
        w.varint(0);
        Reader r(w.data);
        bool known = true;
        const ItemStack s = readItemStack(r, ids(), known);
        CHECK(static_cast<int>(s.item) == 123);
        CHECK(s.count == 5);
        CHECK(known);
        CHECK(r.left() == 0);
    }
    {  // components that can be read are stepped over, and the damage is kept; the removed ones are only a list of numbers
        Writer w;
        w.varint(1);
        w.varint(7);
        w.varint(4);  // four components
        w.varint(2);  // and two removed
        w.varint(3);  // damage
        w.varint(17);
        w.varint(9);  // enchantments: two of them
        w.varint(2);
        w.varint(11);
        w.varint(1);
        w.varint(12);
        w.varint(3);
        w.varint(5);  // unbreakable: a unit, which is nothing
        w.varint(20);  // custom data: an empty compound
        w.u8(10);
        w.u8(0);
        w.varint(40);  // removed
        w.varint(41);
        w.varint(99);  // after the stack: something else
        Reader r(w.data);
        bool known = true;
        const ItemStack s = readItemStack(r, ids(), known);
        CHECK(known);
        CHECK(s.damage == 17);
        CHECK(r.varint() == 99);  // the reader stands right after the stack
    }
    {  // a component that has no known layout stops the reading and says so
        Writer w;
        w.varint(2);
        w.varint(9);
        w.varint(1);
        w.varint(0);
        w.varint(77);  // not one of the components that can be read
        Reader r(w.data);
        bool known = true;
        const ItemStack s = readItemStack(r, ids(), known);
        CHECK(!known);
        CHECK(static_cast<int>(s.item) == 9);
        CHECK(s.count == 2);
    }
    {  // what is written (without components) reads back the same
        ItemStack s(static_cast<Item>(55), 32);
        Writer w;
        writeItemStack(w, s);
        Reader r(w.data);
        bool known = true;
        const ItemStack back = readItemStack(r, ids(), known);
        CHECK(known);
        CHECK(back.item == s.item);
        CHECK(back.count == 32);
        Writer none;
        writeItemStack(none, ItemStack());
        CHECK(none.data.size() == 1 && none.data[0] == 0);  // an empty stack is one zero
    }
}

// Which of the 18 default skins a UUID gets: Java's UUID.hashCode and Math.floorMod, worked out by hand.
void test_default_skins() {
    Uuid id{};
    CHECK(defaultSkinOf(id) == 0);  // the nil UUID hashes to 0
    id[7] = 1;                      // most significant half 1
    CHECK(defaultSkinOf(id) == 1);
    id = Uuid{};
    id[15] = 0x80;  // the least significant half 0x80 (the hash's low half is then 0x80 = 128; 128 mod 18 = 2)
    CHECK(defaultSkinOf(id) == 2);
    id = Uuid{};
    for (int i = 8; i < 16; ++i) id[static_cast<std::size_t>(i)] = 0xFF;
    id[15] = 0xFE;  // the least significant half is -2: the hash is (-1) ^ (-2) = 1
    CHECK(defaultSkinOf(id) == 1);
    id = Uuid{};
    id[12] = 0x80;  // the low half of the hash is 0x80000000, which is -2147483648 as a signed number; floorMod(-2147483648, 18) is 16
    CHECK(defaultSkinOf(id) == 16);
}

// Entity data values of the kinds whose layout is known are stepped over; one of another kind stops the reading.
void test_entity_data_skipping() {
    Writer w;
    w.u8(5);  // a byte (kind 0)
    w.varint(300);  // an int (kind 1)
    w.string("abc");  // a string (kind 4)
    w.boolean(false);  // an optional component that is absent (kind 6)
    w.boolean(true);  // an optional block position that is there (kind 11)
    w.i64(123456);
    w.varint(77);  // the marker after them all
    Reader r(w.data);
    CHECK(skipEntityDataValue(0, r));
    CHECK(skipEntityDataValue(1, r));
    CHECK(skipEntityDataValue(4, r));
    CHECK(skipEntityDataValue(6, r));
    CHECK(skipEntityDataValue(11, r));
    CHECK(r.varint() == 77);
    CHECK(!skipEntityDataValue(18, r));  // villager data: not known here
}

Bytes bytesOf(const std::string& s) { return Bytes(s.begin(), s.end()); }

std::string hexOf(const Bytes& b) {
    static const char* const kHex = "0123456789abcdef";
    std::string s;
    for (const std::uint8_t v : b) {
        s += kHex[v >> 4];
        s += kHex[v & 15];
    }
    return s;
}

Bytes fromHex(const std::string& s) {
    Bytes b;
    for (std::size_t i = 0; i + 1 < s.size(); i += 2) b.push_back(static_cast<std::uint8_t>(std::stoi(s.substr(i, 2), nullptr, 16)));
    return b;
}

// The hash a login tells the session server about: the SHA-1 as a signed hexadecimal number (the three names are the well-known examples).
void test_session_hash() {
    CHECK(hexOf(sha1(bytesOf("abc"))) == "a9993e364706816aba3e25717850c26c9cd0d89d");
    CHECK(hexOf(sha256(bytesOf("abc"))) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(minecraftDigestHex(sha1(bytesOf("Notch"))) == vectors::kNotchHash);
    CHECK(minecraftDigestHex(sha1(bytesOf("jeb_"))) == vectors::kJebHash);  // (the first bit is set: a minus sign)
    CHECK(minecraftDigestHex(sha1(bytesOf("simon"))) == vectors::kSimonHash);  // (it starts with a zero, which is left out)
    CHECK(sessionHash("Notch", {}, {}) == vectors::kNotchHash);
    // the server id, the secret and the key go in one after the other
    CHECK(sessionHash("No", bytesOf("tc"), bytesOf("h")) == vectors::kNotchHash);
}

// AES-128/CFB8 against another implementation, with the text in pieces (the stream goes on where it stopped) and back.
void test_cfb8() {
    const Bytes key = fromHex("2b7e151628aed2a6abf7158809cf4f3c"), iv = fromHex("000102030405060708090a0b0c0d0e0f");
    Bytes plain(70);
    for (std::size_t i = 0; i < plain.size(); ++i) plain[i] = static_cast<std::uint8_t>(i * 37 + 11);
    Cfb8 encrypt, decrypt;
    CHECK(encrypt.init(key.data(), iv.data()));
    CHECK(decrypt.init(key.data(), iv.data()));
    Bytes data = plain;
    encrypt.encrypt(data.data(), 1);
    encrypt.encrypt(data.data() + 1, 33);
    encrypt.encrypt(data.data() + 34, 36);
    CHECK(hexOf(data) == vectors::kCfb8Cipher);
    decrypt.decrypt(data.data(), 20);
    decrypt.decrypt(data.data() + 20, 50);
    CHECK(data == plain);
}

void test_rsa() {
    const Bytes privateKey = base64Decode(vectors::kPrivateKeyBase64), publicKey = base64Decode(vectors::kPublicKeyBase64);
    CHECK(!privateKey.empty() && !publicKey.empty());
    Bytes signature;
    std::string error;
    CHECK(rsaSign(privateKey, bytesOf("a test message that is signed"), signature, error));
    CHECK(hexOf(signature) == vectors::kSignatureHex);  // (PKCS#1 v1.5 signing gives the same bytes every time)
    CHECK(signature.size() == 256);
    {  // a chat message: the bytes the signature covers are put together the way the game does, and signed the same as by another implementation
        std::array<std::uint8_t, 16> sender{}, session{};
        for (std::size_t i = 0; i < 16; ++i) {
            sender[i] = static_cast<std::uint8_t>(i + 1);
            session[i] = static_cast<std::uint8_t>(0x80 + i);
        }
        const Bytes payload = chatSignaturePayload(sender, session, 3, 0x0123456789abcdefLL, 1700000000LL, "héllo ✓", {});
        CHECK(payload.size() == 4 + 16 + 16 + 4 + 8 + 8 + 4 + 10 + 4);  // (the text is 7 characters and 10 bytes)
        CHECK(payload[0] == 0 && payload[3] == 1);
        Bytes chatSignature;
        CHECK(rsaSign(privateKey, payload, chatSignature, error));
        CHECK(hexOf(chatSignature) == vectors::kChatSignatureHex);
        // with two messages of others seen, their signatures are in what is signed
        std::vector<std::array<std::uint8_t, 256>> seen(2);
        for (std::size_t i = 0; i < 256; ++i) {
            seen[0][i] = static_cast<std::uint8_t>(i);
            seen[1][i] = static_cast<std::uint8_t>(255 - i);
        }
        const Bytes withSeen = chatSignaturePayload(sender, session, 3, 0x0123456789abcdefLL, 1700000000LL, "héllo ✓", seen);
        CHECK(withSeen.size() == payload.size() + 2 * 256);
        Bytes seenSignature;
        CHECK(rsaSign(privateKey, withSeen, seenSignature, error));
        CHECK(hexOf(seenSignature) == vectors::kChatSignatureSeenHex);
    }
    Bytes locked;
    CHECK(rsaEncrypt(publicKey, bytesOf("0123456789abcdef"), locked, error));
    CHECK(locked.size() == 256);
    Bytes again;
    CHECK(rsaEncrypt(publicKey, bytesOf("0123456789abcdef"), again, error));
    CHECK(locked != again);  // (the padding is random)
    CHECK(!rsaEncrypt(Bytes{1, 2, 3}, bytesOf("x"), again, error));  // not a key
    if (const char* dump = std::getenv("FALCON_NET_TEST_RSA_DUMP")) {  // (for checking the lock with another implementation: the tests cannot open it)
        std::ofstream(dump) << hexOf(locked);
    }
}

void test_account_texts() {
    CHECK(base64Decode("AQID") == (Bytes{1, 2, 3}));
    CHECK(base64Decode("AQI=") == (Bytes{1, 2}));
    CHECK(base64Decode("AQ I\nD") == (Bytes{1, 2, 3}));  // (whitespace is skipped)
    CHECK(base64Decode("A*ID").empty());
    const std::string pem = "-----BEGIN RSA PRIVATE KEY-----\nAQID\nBAUG\n-----END RSA PRIVATE KEY-----\n";
    CHECK(pemBody(pem) == (Bytes{1, 2, 3, 4, 5, 6}));
    CHECK(parseIsoMillis("1970-01-01T00:00:00Z") == 0);
    CHECK(parseIsoMillis("2020-02-29T12:34:56.789012Z") == 1582979696789LL);
    CHECK(parseIsoMillis("2038-01-19T03:14:08Z") == 2147483648000LL);
    CHECK(parseIsoMillis("not a time") == -1);
    std::array<std::uint8_t, 16> id{};
    CHECK(parseUuid("069a79f4-44e9-4726-a5be-fca90e38aaf5", id));
    CHECK(id[0] == 0x06 && id[15] == 0xf5 && id[7] == 0x26);
    CHECK(uuidWithoutDashes(id) == "069a79f444e94726a5befca90e38aaf5");
    CHECK(!parseUuid("069a79f4-44e9", id));
    CHECK(!parseUuid("zz9a79f444e94726a5befca90e38aaf5", id));
    // the answer of the certificates request
    const std::string body = std::string("{\"keyPair\":{\"privateKey\":\"-----BEGIN RSA PRIVATE KEY-----\\nAQID\\n-----END RSA PRIVATE KEY-----\\n\",") +
                             "\"publicKey\":\"-----BEGIN RSA PUBLIC KEY-----\\nBAUG\\n-----END RSA PUBLIC KEY-----\\n\"}," + "\"publicKeySignature\":\"CQkJ\",\"publicKeySignatureV2\":\"BwgJ\"," +
                             "\"expiresAt\":\"2020-02-29T12:34:56.789012Z\",\"refreshedAfter\":\"2020-02-29T00:00:00Z\"}";
    ChatKeys keys;
    std::string error;
    CHECK(parseChatKeysResponse(body, keys, error));
    CHECK(keys.privateKey == (Bytes{1, 2, 3}) && keys.publicKey == (Bytes{4, 5, 6}));
    CHECK(keys.signature == (Bytes{7, 8, 9}));  // (the one that includes the player's id)
    CHECK(keys.expiresAtMillis == 1582979696789LL);
    CHECK(!parseChatKeysResponse("{}", keys, error));
}

#ifdef _WIN32
// A connection that goes encrypted in the middle: the packet that carries the key is plain, everything after it is AES-CFB8 in both directions. A thread on the other end of a
// socket on this machine plays the server with the same cipher (which is checked against another implementation above); no server is needed.
void test_encrypted_connection() {
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    SOCKET listener = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    CHECK(::bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof address) == 0);
    CHECK(::listen(listener, 1) == 0);
    int length = sizeof address;
    ::getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length);
    const int port = ntohs(address.sin_port);

    const std::uint8_t secret[16] = {9, 8, 7, 6, 5, 4, 3, 2, 1, 0, 11, 12, 13, 14, 15, 16};
    bool serverSawKey = false, serverSawReply = false;
    std::thread server([&] {
        SOCKET c = ::accept(listener, nullptr, nullptr);
        const DWORD timeout = 5000;
        ::setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof timeout);
        const auto readExact = [&](std::uint8_t* out, std::size_t n) {
            std::size_t got = 0;
            while (got < n) {
                const int r = ::recv(c, reinterpret_cast<char*>(out + got), static_cast<int>(n - got), 0);
                if (r <= 0) return false;
                got += static_cast<std::size_t>(r);
            }
            return true;
        };
        std::uint8_t frame[64] = {};
        // 1: the key packet, as it is: its length, the id 1, the body
        if (!readExact(frame, 1) || frame[0] != 4 || !readExact(frame + 1, 4)) return;
        serverSawKey = frame[1] == 1 && frame[2] == 0xAA && frame[3] == 0xBB && frame[4] == 0xCC;
        // 2: from here on both ways are encrypted: the server sends a packet (id 7, "hello") ...
        Cfb8 send, receive;
        if (!send.init(secret, secret) || !receive.init(secret, secret)) return;
        std::uint8_t out[7] = {6, 7, 'h', 'e', 'l', 'l', 'o'};
        send.encrypt(out, sizeof out);
        ::send(c, reinterpret_cast<const char*>(out), sizeof out, 0);
        // ... and reads the answer (id 9, "world")
        std::uint8_t reply[7] = {};
        if (!readExact(reply, sizeof reply)) return;
        receive.decrypt(reply, sizeof reply);
        serverSawReply = reply[0] == 6 && reply[1] == 9 && std::string(reinterpret_cast<char*>(reply + 2), 5) == "world";
        ::closesocket(c);
    });

    Connection connection;
    std::string error;
    CHECK(connection.connect("127.0.0.1", port, error));
    CHECK(connection.sendAndEncrypt(1, Bytes{0xAA, 0xBB, 0xCC}, secret));
    CHECK(connection.encrypted());
    Packet packet;
    bool got = false;
    for (int i = 0; i < 500 && !got; ++i) {
        got = connection.poll(packet);
        if (!got) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(got);
    CHECK(packet.id == 7 && std::string(packet.body.begin(), packet.body.end()) == "hello");
    connection.send(9, Bytes{'w', 'o', 'r', 'l', 'd'});
    server.join();
    connection.close();
    ::closesocket(listener);
    CHECK(serverSawKey);    // the key went out as it was, so that the server could read it
    CHECK(serverSawReply);  // and what the client sent after it was encrypted
}
#endif

// Which messages of others were seen (the game's LastSeenMessagesTracker): the ring of twenty, the bits, the checksum of the signatures, the count since the last report.
void test_last_seen() {
    LastSeenTracker tracker;
    LastSeenTracker::Update none = tracker.generateAndApplyUpdate();
    CHECK(none.offset == 0 && none.acknowledged == 0 && none.seen.empty() && none.checksum == 1);  // (the checksum of an empty list is 1)
    MessageSignature first{}, second{};
    first.fill(1);
    second.fill(2);
    CHECK(tracker.addPending(first));
    CHECK(!tracker.addPending(first));  // the same one twice counts once
    CHECK(tracker.offset() == 1);
    LastSeenTracker::Update one = tracker.generateAndApplyUpdate();
    CHECK(one.offset == 1 && one.seen.size() == 1 && one.seen[0] == first);
    CHECK(one.acknowledged == (1u << 19));  // the newest is the last of the twenty places
    CHECK(one.checksum == 32);              // worked out with another implementation (Arrays.hashCode of the bytes, then 31 * 1 + that, the low byte)
    CHECK(tracker.offset() == 0);
    CHECK(tracker.addPending(second));
    LastSeenTracker::Update two = tracker.generateAndApplyUpdate();
    CHECK(two.offset == 1 && two.seen.size() == 2 && two.seen[0] == first && two.seen[1] == second);  // the first stays acknowledged
    CHECK(two.acknowledged == ((1u << 19) | (1u << 18)));
    CHECK(two.checksum == 225);
    // twenty-one messages: the oldest falls out of the window
    LastSeenTracker many;
    for (int i = 0; i < 21; ++i) {
        MessageSignature s{};
        s.fill(static_cast<std::uint8_t>(10 + i));
        CHECK(many.addPending(s));
    }
    const LastSeenTracker::Update window = many.generateAndApplyUpdate();
    CHECK(window.offset == 21 && window.seen.size() == 20 && window.acknowledged == 0xFFFFFu);
    CHECK(window.seen[0][0] == 11 && window.seen[19][0] == 30);  // (the message 10 is gone)
}

// The skin a profile names (only a picture on the game's own texture server is followed), and an old 64x32 skin made into a 64x64 one the way the game does it.
void test_skins() {
    const auto slim = parseTexturesProperty("eyJ0aW1lc3RhbXAiOjEsInByb2ZpbGVJZCI6IngiLCJwcm9maWxlTmFtZSI6InkiLCJ0ZXh0dXJlcyI6eyJTS0lOIjp7InVybCI6Imh0dHA6Ly90ZXh0dXJlcy5taW5lY3JhZnQubmV0L3RleHR1cmUvYWJjMTIzZGVmNDU2IiwibWV0YWRhdGEiOnsibW9kZWwiOiJzbGltIn19fX0=");
    CHECK(slim && slim->hash == "abc123def456" && slim->slim);
    const auto wide = parseTexturesProperty("eyJ0ZXh0dXJlcyI6eyJTS0lOIjp7InVybCI6Imh0dHBzOi8vdGV4dHVyZXMubWluZWNyYWZ0Lm5ldC90ZXh0dXJlLzAxMjM0NTY3ODlhYmNkZWYifX19");
    CHECK(wide && wide->hash == "0123456789abcdef" && !wide->slim);  // (no metadata: the wide model)
    CHECK(!parseTexturesProperty("eyJ0ZXh0dXJlcyI6eyJTS0lOIjp7InVybCI6Imh0dHA6Ly9ldmlsLmV4YW1wbGUvdGV4dHVyZS9hYmMxMjMifX19"));  // another host
    CHECK(!parseTexturesProperty("eyJ0ZXh0dXJlcyI6eyJTS0lOIjp7InVybCI6Imh0dHA6Ly90ZXh0dXJlcy5taW5lY3JhZnQubmV0L3RleHR1cmUvLi4vLi4veCJ9fX0="));  // not a hash
    CHECK(!parseTexturesProperty("eyJ0ZXh0dXJlcyI6eyJDQVBFIjp7InVybCI6Imh0dHA6Ly90ZXh0dXJlcy5taW5lY3JhZnQubmV0L3RleHR1cmUvYWJjMTIzIn19fQ=="));  // a cape, not a skin
    CHECK(!parseTexturesProperty("not base64 at all"));
    {  // a cape next to the skin: its hash is kept (only from the game's own texture server)
        const auto caped = parseTexturesProperty("eyJ0ZXh0dXJlcyI6eyJTS0lOIjp7InVybCI6Imh0dHA6Ly90ZXh0dXJlcy5taW5lY3JhZnQubmV0L3RleHR1cmUvYWJjMTIzZGVmNDU2In0sIkNBUEUiOnsidXJsIjoiaHR0cHM6Ly90ZXh0dXJlcy5taW5lY3JhZnQubmV0L3RleHR1cmUvMDEyMzQ1Njc4OWFiY2RlZiJ9fX0=");
        CHECK(caped && caped->hash == "abc123def456" && caped->capeHash == "0123456789abcdef");
        const auto foreign = parseTexturesProperty("eyJ0ZXh0dXJlcyI6eyJTS0lOIjp7InVybCI6Imh0dHA6Ly90ZXh0dXJlcy5taW5lY3JhZnQubmV0L3RleHR1cmUvYWJjMTIzZGVmNDU2In0sIkNBUEUiOnsidXJsIjoiaHR0cDovL2V2aWwuZXhhbXBsZS90ZXh0dXJlL2FiYzEyMyJ9fX0=");
        CHECK(foreign && foreign->capeHash.empty());
        CHECK(slim && slim->capeHash.empty());
    }

    // 64x32: every pixel is (x, y, 7) and half transparent, so that what happens to the pixels shows
    Image old;
    old.width = 64;
    old.height = 32;
    old.rgba.resize(64u * 32u * 4u);
    for (int y = 0; y < 32; ++y) {
        for (int x = 0; x < 64; ++x) {
            unsigned char* p = &old.rgba[(static_cast<std::size_t>(y) * 64u + static_cast<std::size_t>(x)) * 4u];
            p[0] = static_cast<unsigned char>(x);
            p[1] = static_cast<unsigned char>(y);
            p[2] = 7;
            p[3] = 200;
        }
    }
    const auto at = [](const Image& image, int x, int y) { return &image.rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(image.width) + static_cast<std::size_t>(x)) * 4u]; };
    const Image made = prepareSkin(old);
    CHECK(made.width == 64 && made.height == 64);
    // the right leg's top (4,16) 4x4 goes to (20,48) mirrored: its left edge ends up on the right
    CHECK(at(made, 23, 48)[0] == 4 && at(made, 23, 48)[1] == 16);
    CHECK(at(made, 20, 51)[0] == 7 && at(made, 20, 51)[1] == 19);
    // the right arm's front (44,20) 4x12 goes to (36,52) (offset -8, 32) mirrored
    CHECK(at(made, 39, 52)[0] == 44 && at(made, 39, 52)[1] == 20);
    // the base layers are opaque, the copies too; the hat area (all of it was opaque enough: 200 is not under 128) is made see-through
    CHECK(at(made, 10, 5)[3] == 255 && at(made, 30, 20)[3] == 255 && at(made, 23, 48)[3] == 255 && at(made, 40, 5)[3] == 0);
    // a hat area with a transparent pixel is left alone
    Image hatted = old;
    hatted.rgba[(static_cast<std::size_t>(3) * 64u + 40u) * 4u + 3u] = 50;
    const Image kept = prepareSkin(hatted);
    CHECK(at(kept, 41, 5)[3] == 200 && at(kept, 40, 3)[3] == 50);
    // a modern skin keeps its size and gets only the opaque base layers
    Image modern;
    modern.width = 64;
    modern.height = 64;
    modern.rgba.assign(64u * 64u * 4u, 100);
    const Image same = prepareSkin(modern);
    CHECK(same.height == 64 && at(same, 10, 5)[3] == 255 && at(same, 40, 5)[3] == 100 && at(same, 5, 40)[3] == 100);  // (the second layers keep their alpha)
    Image odd;
    odd.width = 128;
    odd.height = 128;
    odd.rgba.assign(128u * 128u * 4u, 255);
    CHECK(prepareSkin(odd).empty());  // (only the two sizes are known)
}

// The mobs that can be drawn (the table is checked against the game's files by the run that made it; here only what it says).
void test_mob_table() {
    CHECK(MobRenderer::supports("zombie") && MobRenderer::supports("pig") && MobRenderer::supports("sheep") && MobRenderer::supports("spider"));
    CHECK(MobRenderer::supports("arrow") && MobRenderer::supports("oak_boat") && MobRenderer::supports("bamboo_chest_raft"));
    CHECK(!MobRenderer::supports("item") && !MobRenderer::supports("player") && !MobRenderer::supports("painting") && !MobRenderer::supports(""));
    float width = 0.0f, height = 0.0f;
    CHECK(MobRenderer::sizeOf("zombie", width, height) && width == 0.6f && height == 1.95f);
    CHECK(MobRenderer::sizeOf("oak_boat", width, height) && width == 1.375f && height == 0.5625f);
    CHECK(!MobRenderer::sizeOf("item", width, height));
    CHECK(MobRenderer::attackable("zombie") && MobRenderer::attackable("oak_boat") && !MobRenderer::attackable("arrow") && !MobRenderer::attackable("item"));
    const std::vector<std::string> types = MobRenderer::supportedTypes();
    CHECK(types.size() > 40);
    for (std::size_t i = 0; i < types.size(); ++i) {
        for (std::size_t j = i + 1; j < types.size(); ++j) CHECK(types[i] != types[j]);  // (each type once)
    }
}

// A command tree as a server sends it, and which arguments of what is typed are messages to sign.
void test_server_commands() {
    Writer w;
    w.varint(6);
    const auto node = [&](int flags, std::vector<int> children, int redirect, const char* name, int parser) {
        w.u8(flags);
        w.varint(static_cast<std::int32_t>(children.size()));
        for (const int c : children) w.varint(c);
        if (flags & 8) w.varint(redirect);
        if ((flags & 3) != 0) w.string(name);
        if ((flags & 3) == 2) {
            w.varint(parser);
            if (parser == 6) w.u8(0);  // an entity: one or many, players or all
            if (parser == 1) {         // a float with a least and a most
                w.u8(3);
                w.f32(0.0f);
                w.f32(1.0f);
            }
        }
    };
    node(0, {1, 2}, -1, "", -1);           // 0: the root
    node(1, {3}, -1, "msg", -1);            // 1: msg
    node(1, {5}, -1, "say", -1);            // 2: say
    node(2, {4}, -1, "targets", 6);         // 3: <targets> (an entity)
    node(2 | 4, {}, -1, "message", 20);     // 4: <message>, a message
    node(2 | 4, {}, -1, "message", 20);     // 5: <message>
    w.varint(0);                            // the root is node 0
    ServerCommands commands;
    Reader r(w.data);
    CHECK(commands.read(r) && !commands.empty());
    auto args = commands.signableArguments("msg Steve hello world");
    CHECK(args.size() == 1 && args[0].name == "message" && args[0].value == "hello world");
    args = commands.signableArguments("say hi");
    CHECK(args.size() == 1 && args[0].value == "hi");
    args = commands.signableArguments("msg @a[team=red, limit=2] yo");  // a selector with a space in its brackets is one word
    CHECK(args.size() == 1 && args[0].value == "yo");
    CHECK(commands.signableArguments("msg Steve").empty());       // no message yet
    CHECK(commands.signableArguments("gamemode creative").empty());  // not in the tree
    CHECK(commands.signableArguments("").empty());
    // a tree that cannot be read leaves nothing behind
    Writer bad;
    bad.varint(2);
    bad.u8(0);
    bad.varint(1);
    bad.varint(5);  // a child that is not there... and the data ends
    Reader badReader(bad.data);
    ServerCommands none;
    CHECK(!none.read(badReader) && none.empty());
}

// A villager's offer as the network writes it (what it costs, what it gives, how often it was used, what moves the price) and the packet of several.
void test_trade_offers() {
    ComponentIds ids;
    ids.damage = 3;
    Writer w;
    w.varint(5);   // costA: the item,
    w.varint(3);   // how many,
    w.varint(0);   // no condition on its components
    w.varint(2);   // the result: how many (a stack says this first), then the item, and no components added or removed
    w.varint(9);
    w.varint(0);
    w.varint(0);
    w.boolean(true);  // costB
    w.varint(7);
    w.varint(1);
    w.varint(0);
    w.boolean(false);  // not out of stock
    w.i32(1);          // used once
    w.i32(12);         // of twelve
    w.i32(5);          // experience
    w.i32(-2);         // the price of this player
    w.f32(0.05f);
    w.i32(3);          // demand
    w.varint(99);      // something after
    Reader r(w.data);
    TradeOffer offer;
    CHECK(readTradeOffer(r, ids, offer));
    CHECK(static_cast<int>(offer.costA.item) == 5 && offer.costA.count == 3);
    CHECK(static_cast<int>(offer.result.item) == 9 && offer.result.count == 2);
    CHECK(static_cast<int>(offer.costB.item) == 7 && offer.costB.count == 1);
    CHECK(!offer.outOfStock && offer.uses == 1 && offer.maxUses == 12 && offer.xp == 5 && offer.specialPriceDiff == -2 && offer.demand == 3);
    CHECK(offer.priceMultiplier > 0.049f && offer.priceMultiplier < 0.051f);
    CHECK(r.varint() == 99);  // the reader stands right after the offer
    // a trade of one thing, with a condition on a component that can be read (the damage)
    Writer one;
    one.varint(4);
    one.varint(1);
    one.varint(1);  // one condition: the damage is 17
    one.varint(3);
    one.varint(17);
    one.varint(1);  // the result: 1 of item 8
    one.varint(8);
    one.varint(0);
    one.varint(0);
    one.boolean(false);  // no second cost
    one.boolean(true);   // out of stock
    for (int i = 0; i < 4; ++i) one.i32(0);
    one.f32(0.0f);
    one.i32(0);
    Reader oneReader(one.data);
    TradeOffer second;
    CHECK(readTradeOffer(oneReader, ids, second));
    CHECK(second.costB.isEmpty() && second.outOfStock && static_cast<int>(second.result.item) == 8);
    // a cost with a condition that cannot be read is refused (nothing more can be told after it)
    Writer bad;
    bad.varint(4);
    bad.varint(1);
    bad.varint(1);
    bad.varint(77);
    Reader badReader(bad.data);
    TradeOffer none;
    CHECK(!readTradeOffer(badReader, ids, none));
}

// The point of a click on an entity (LpVec3): what is written is read back to within the precision of 15 bits of a scale, nothing at rest is one byte, and a big one has the
// scale's second part.
void test_lp_vec3() {
    const auto roundTrip = [](double x, double y, double z, double& rx, double& ry, double& rz) {
        Writer w;
        writeLpVec3(w, x, y, z);
        Reader r(w.data);
        readLpVec3(r, rx, ry, rz);
        return w.data.size();
    };
    double x = 9, y = 9, z = 9;
    CHECK(roundTrip(0, 0, 0, x, y, z) == 1 && x == 0 && y == 0 && z == 0);
    CHECK(roundTrip(0.25, -0.5, 0.125, x, y, z) == 6);
    CHECK(std::abs(x - 0.25) < 1e-4 && std::abs(y + 0.5) < 1e-4 && std::abs(z - 0.125) < 1e-4);
    CHECK(roundTrip(-0.3, 0.7, -0.9, x, y, z) == 6 && std::abs(x + 0.3) < 1e-4 && std::abs(y - 0.7) < 1e-4 && std::abs(z + 0.9) < 1e-4);
    CHECK(roundTrip(7.5, -3.0, 0.5, x, y, z) > 6);  // scale 8: more than three, so the scale goes on in a VarInt
    CHECK(std::abs(x - 7.5) < 8 * 1e-4 && std::abs(y + 3.0) < 8 * 1e-4 && std::abs(z - 0.5) < 8 * 1e-4);
    // the bytes of a known value: (1, 0, -1) is scale 1 and packs to 32766, 16383 and 0 at bits 3, 18 and 33
    Writer one;
    writeLpVec3(one, 1.0, 0.0, -1.0);
    const std::uint64_t expected = 1ull | (32766ull << 3) | (16383ull << 18) | (0ull << 33);
    CHECK(one.data.size() == 6 && one.data[0] == (expected & 0xFF) && one.data[1] == ((expected >> 8) & 0xFF));  // (then a big-endian int of the bits from the sixteenth up)
    CHECK(one.data[2] == ((expected >> 40) & 0xFF) && one.data[3] == ((expected >> 32) & 0xFF) && one.data[4] == ((expected >> 24) & 0xFF) && one.data[5] == ((expected >> 16) & 0xFF));
}

// The components that come with items from a server: each is read to its end (the reader stands right after the stack, so the next stack in a list is where it should be),
// and the colours that decide how an item looks are kept in the stack. The layouts are the game's codecs, read from its bytecode.
void test_item_components() {
    ComponentIds ids;
    ids.damage = 1;
    ids.kinds[10] = ComponentKind::DyedColor;
    ids.kinds[11] = ComponentKind::Lore;
    ids.kinds[12] = ComponentKind::PotionContents;
    ids.kinds[13] = ComponentKind::ItemTemplateList;
    ids.kinds[14] = ComponentKind::Profile;
    ids.kinds[15] = ComponentKind::AttributeModifiers;
    ids.kinds[16] = ComponentKind::CustomModelData;
    ids.kinds[17] = ComponentKind::Tool;
    ids.kinds[18] = ComponentKind::Equippable;
    ids.kinds[19] = ComponentKind::Consumable;
    ids.kinds[20] = ComponentKind::Identifier;
    const auto text = [](Writer& w, const std::string& s) { w.string(s); };
    const auto component = [&](Writer& w, const std::string& s) {  // a text component on the network: a string tag (type 8) with its text
        w.u8(8);
        w.u8(static_cast<std::uint8_t>(s.size() >> 8));
        w.u8(static_cast<std::uint8_t>(s.size() & 0xFF));
        for (const char c : s) w.u8(static_cast<std::uint8_t>(c));
    };
    {  // dyed leather: the colour is kept
        Writer w;
        w.varint(1); w.varint(7);  // one of item 7
        w.varint(1); w.varint(0);  // one component added
        w.varint(10); w.i32(0x00A06540);
        w.varint(99);              // what follows the stack
        Reader r(w.data);
        bool known = true;
        const ItemStack s = readItemStack(r, ids, known);
        CHECK(known && s.tintColor == 0xA06540 && r.varint() == 99);
    }
    {  // a potion with a colour of its own, with an effect, and a name; lore; then the next stack is where it should be
        Writer w;
        w.varint(1); w.varint(8);
        w.varint(3); w.varint(0);
        w.varint(12);
        w.boolean(true); w.varint(5);                 // the potion
        w.boolean(true); w.i32(0x112233);             // its own colour
        w.varint(1);                                  // one effect: number, amplifier, duration, three flags, nothing hidden
        w.varint(3); w.varint(0); w.varint(600); w.boolean(false); w.boolean(true); w.boolean(true); w.boolean(false);
        w.boolean(true); text(w, "custom");           // a name
        w.varint(11); w.varint(2); component(w, "line one"); component(w, "line two");  // the lore
        w.varint(20); text(w, "minecraft:thing");     // an item model
        w.varint(99);
        Reader r(w.data);
        bool known = true;
        const ItemStack s = readItemStack(r, ids, known);
        CHECK(known && s.tintColor == 0x112233 && r.varint() == 99);
    }
    {  // items inside an item (a bundle's), a head with a profile, attribute modifiers, custom model data, a tool and an equippable piece
        Writer w;
        w.varint(2); w.varint(9);
        w.varint(6); w.varint(0);  // six components
        w.varint(13); w.varint(1); w.varint(4); w.varint(3); w.varint(1); w.varint(0); w.varint(10); w.i32(0x00FF0000);  // one thing inside: dyed red
        w.varint(14); w.boolean(true); for (int i = 0; i < 16; ++i) w.u8(static_cast<std::uint8_t>(i)); text(w, "Notch"); w.varint(1); text(w, "textures"); text(w, "e30="); w.boolean(false);
        w.boolean(false); w.boolean(false); w.boolean(false); w.boolean(false);  // (no skin pictures of its own, no arm model)
        w.varint(15); w.varint(1); w.varint(3); text(w, "minecraft:base_attack_damage"); w.u8(0x40); for (int i = 0; i < 7; ++i) w.u8(0); w.varint(0); w.varint(1); w.varint(0);
        w.varint(16); w.varint(1); w.u8(0x3F); w.u8(0x80); w.u8(0); w.u8(0); w.varint(0); w.varint(1); text(w, "red"); w.varint(0);
        w.varint(17); w.varint(1); w.varint(2); w.varint(8); w.boolean(true); w.f32(5.0f); w.boolean(false); w.f32(1.0f); w.varint(1); w.boolean(true);
        w.varint(18); w.varint(5); w.varint(3); w.boolean(false); w.boolean(false); w.boolean(false); for (int i = 0; i < 5; ++i) w.boolean(i == 0); w.varint(2);
        w.varint(99);
        Reader r(w.data);
        bool known = true;
        const ItemStack s = readItemStack(r, ids, known);
        CHECK(known && s.count == 2 && r.varint() == 99);
        CHECK(r.ok);
    }
    {  // a type that is not known stops the reading, and says so
        Writer w;
        w.varint(1); w.varint(7);
        w.varint(1); w.varint(0);
        w.varint(77);  // no such type in the table
        Reader r(w.data);
        bool known = true;
        (void)readItemStack(r, ids, known);
        CHECK(!known);
    }
    CHECK(componentKindOf("minecraft:dyed_color") == ComponentKind::DyedColor && componentKindOf("lore") == ComponentKind::Lore && componentKindOf("minecraft:no_such") == ComponentKind::Unknown);
}

}  // namespace

// A chunk as a server sends it: the blocks and the biomes of each section are paletted containers, and the biome numbers are the server's own registry (the order of the names it
// sends in its registry_data packet). The biomes are what colours the grass, the leaves and the water, so they have to come out as Falcon's own biome numbers.
void test_chunk_biomes() {
    auto chunkBody = [](int grassState, int serverBiome, int sectionCount = kSectionCount) {
        Writer sections;
        for (int s = 0; s < sectionCount; ++s) {
            const bool solid = s == 0 && grassState != 0;
            sections.i16(solid ? 4096 : 0);  // the blocks that are not air
            sections.i16(0);                 // and the fluids
            sections.u8(0);                  // a single value, no palette and no packed data
            sections.varint(solid ? grassState : 0);
            sections.u8(0);                  // the biomes, the same way
            sections.varint(serverBiome);
        }
        Writer body;
        body.varint(0);  // no heightmaps
        body.varint(static_cast<std::int32_t>(sections.data.size()));
        body.raw(sections.data);
        return body.data;
    };

    std::vector<std::uint16_t> biomes(8, 0);
    biomes[7] = 42;  // the server's biome 7 is Falcon's 42 (a name both registries have)
    {
        const Bytes body = chunkBody(9, 7);
        Reader r(body);
        std::string error;
        const std::shared_ptr<Chunk> chunk = decodeChunk(r, 35723, &biomes, error);
        if (chunk == nullptr) std::cerr << "biome chunk: " << error << '\n';
        CHECK(chunk != nullptr);
        CHECK(error.empty());
        CHECK(chunk && chunk->sections[0] != nullptr);            // the grass
        CHECK(chunk && chunk->sections[0]->at(0, 0, 0) == static_cast<Block>(9));
        CHECK(chunk && chunk->sections[1] == nullptr);            // air
        CHECK(chunk && chunk->biomes != nullptr);
        CHECK(chunk && chunk->biomes->at(0, kMinY, 0) == 42);     // the first cell of the first section
        CHECK(chunk && chunk->biomes->at(15, kMinY + 63, 15) == 42);  // the last one of the section above
        CHECK(chunk && chunk->biomes->at(0, 200, 0) == 42);       // and the top of the world
    }
    {   // a biome the two registries do not share keeps the first of Falcon's (the file the colours come from is not empty)
        std::vector<std::uint16_t> partial(8, 0);
        const Bytes body = chunkBody(0, 3);
        Reader r(body);
        std::string error;
        const std::shared_ptr<Chunk> chunk = decodeChunk(r, 35723, &partial, error);
        CHECK(chunk != nullptr);
        CHECK(chunk && chunk->biomes != nullptr);
        CHECK(chunk && chunk->biomes->at(4, 4, 4) == 0);
    }
    {   // no table at all (a server that sent no biome registry): still a chunk, with no colour of its own
        const Bytes body = chunkBody(9, 7);
        Reader r(body);
        std::string error;
        const std::shared_ptr<Chunk> chunk = decodeChunk(r, 35723, nullptr, error);
        CHECK(chunk != nullptr);
        CHECK(chunk && chunk->biomes != nullptr);
    }
    {   // cut short: the sections cannot be read, and nothing is made up
        const Bytes body = chunkBody(9, 7, kSectionCount - 1);
        Reader r(body);
        std::string error;
        const std::shared_ptr<Chunk> chunk = decodeChunk(r, 35723, &biomes, error);
        CHECK(chunk == nullptr);
        CHECK(!error.empty());
    }
}

// A BitSet as 26.3 writes one (ByteBufCodecs.BIT_SET): the bytes of BitSet.toByteArray, the count first, bit 0 of the first byte being layer 0.
void write_bitset(Writer& w, std::initializer_list<int> layers) {
    int bytes = 0;
    for (const int layer : layers) bytes = std::max(bytes, layer / 8 + 1);
    std::vector<std::uint8_t> data(static_cast<std::size_t>(bytes), 0);
    for (const int layer : layers) data[static_cast<std::size_t>(layer / 8)] |= static_cast<std::uint8_t>(1u << (layer % 8));
    w.varint(bytes);
    for (const std::uint8_t value : data) w.u8(value);
}

// A layer of a section's light: its length and then 2048 bytes.
void write_light_layer(Writer& w, int value) {
    w.varint(2048);
    for (int i = 0; i < 2048; ++i) w.u8(value);
}

// The light a server sends with a chunk: four byte-array masks, then a list per side (a count, then that many layers of 2048 bytes each with their
// length in front), the sky's layers all before the block light's.
void test_chunk_light() {
    Writer w;
    // the sky: the layer below the world (index 0, skipped), the first two sections of the world and the last one. The block light: nothing sent, the first and the last
    // section called empty.
    write_bitset(w, {0, 1, 2, kSectionCount});  // sky sent
    write_bitset(w, {});                        // no block light sent
    write_bitset(w, {});                        // no empty sky layers
    write_bitset(w, {1, kSectionCount});        // block light called empty
    w.varint(4);                                // four sky layers follow, one for each bit that is set
    for (const int v : {0x00, 0xFF, 0x5A, 0x11}) write_light_layer(w, v);  // (in the order of the bits: below the world, section 0, section 1, the last)
    w.varint(0);                                                          // no block light layers
    Reader r(w.data);
    ChunkLightPatch patch;
    CHECK(readLight(r, patch));
    CHECK(r.left() == 0);
    CHECK(!patch.empty());
    CHECK(patch.skyState[0] == ChunkLightPatch::kSent && patch.sky[0] && patch.sky[0]->get(0) == 15);
    CHECK(patch.skyState[1] == ChunkLightPatch::kSent && patch.sky[1] && patch.sky[1]->get(0) == 10);  // (0x5A: the low nibble comes first)
    const auto last = static_cast<std::size_t>(kSectionCount - 1);
    CHECK(patch.skyState[last] == ChunkLightPatch::kSent && patch.sky[last] && patch.sky[last]->get(0) == 1);
    CHECK(patch.skyState[2] == ChunkLightPatch::kUnchanged);  // (a section the packet says nothing about keeps its light)
    CHECK(patch.blockState[0] == ChunkLightPatch::kDark && patch.blockState[last] == ChunkLightPatch::kDark);
    CHECK(patch.blockState[2] == ChunkLightPatch::kUnchanged);
    ChunkLight light;
    patch.applyTo(light);
    CHECK(light.sky[0] && light.sky[0]->get(0) == 15);
    CHECK(light.sky[2] == nullptr && light.skyFill[2] == 0);
    CHECK(light.blockFill[0] == 0);  // an empty layer is dark
    {   // a later update that names one section touches only that one: the sky the chunk had stays
        Writer u;
        write_bitset(u, {});        // no sky layers in it
        write_bitset(u, {1});       // the block light of the first section
        write_bitset(u, {});
        write_bitset(u, {});
        u.varint(0);                // no sky layers
        u.varint(1);                // one block light layer
        write_light_layer(u, 0x77);
        Reader ur(u.data);
        ChunkLightPatch update;
        CHECK(readLight(ur, update));
        CHECK(update.skyState[0] == ChunkLightPatch::kUnchanged);
        update.applyTo(light);
        CHECK(light.sky[0] && light.sky[0]->get(0) == 15);  // (the sky is what it was)
        CHECK(light.block[0] && light.block[0]->get(0) == 7);
    }
    {   // the header of a real 26.3 superflat chunk packet: the masks in seven bytes, two sky layers, no block light (the bytes were taken off the wire
        // from a Paper 26.3 server, and they are what the reader had to be rewritten for)
        const Bytes header = {0x01, 0x60, 0x00, 0x01, 0x1f, 0x01, 0x7f, 0x02};  // (the four masks, then the sky list's count: two layers)
        Writer h;
        for (const std::uint8_t b : header) h.u8(b);
        write_light_layer(h, 0xFF);
        write_light_layer(h, 0xFF);
        h.u8(0x00);
        Reader hr(h.data);
        ChunkLightPatch real;
        CHECK(readLight(hr, real));
        CHECK(hr.left() == 0);
        CHECK(real.skyState[4] == ChunkLightPatch::kSent && real.skyState[5] == ChunkLightPatch::kSent);  // (layers 5 and 6: the two bits of the sky mask)
        CHECK(real.skyState[0] == ChunkLightPatch::kDark && real.skyState[3] == ChunkLightPatch::kDark);    // (the empty mask says so)
        CHECK(real.blockState[0] == ChunkLightPatch::kDark);
    }
    {   // cut short: a layer that is not all there
        const Bytes body(w.data.begin(), w.data.end() - 100);
        Reader cut(body);
        ChunkLightPatch broken;
        CHECK(!readLight(cut, broken));
    }
}

// ---- a server's boss bars and its action bar line (ClientboundBossEventPacket, ClientboundSetActionBarTextPacket) ---------------------------------------------
// The play phase's ids for them (9 and 89, the ones multiplayer_client.cpp switches on) and the field order behind them: a bar is named by a UUID, and the
// operation says what follows. What is fed here is the bytes a server would send, without a connection; what is checked is the update the decoder makes of them,
// and the overlays it leaves behind (the switch of GameSession's h.bossBar, done again for a session there is none of here).

// A component as the network writes it: the NBT tag's type byte, then its payload with no name in front (a plain line of text is one TAG_String).
void write_component(Writer& w, const std::string& text) {
    w.u8(8);  // NBT String
    w.i16(static_cast<int>(text.size()));
    for (const char c : text) w.u8(static_cast<std::uint8_t>(c));
}

// One ClientboundBossEventPacket: the UUID, the operation, and what that operation carries (nothing for a removal).
Bytes boss_event(const Uuid& id, int operation, const std::string& name, float progress, int color, int style, int flags) {
    Writer w;
    w.uuid(id);
    w.varint(operation);
    switch (operation) {
        case 0:  // add: the name, how far along it is, the colour and the notches, the flags
            write_component(w, name);
            w.f32(progress);
            w.varint(color);
            w.varint(style);
            w.u8(flags);
            break;
        case 2: w.f32(progress); break;             // update progress
        case 3: write_component(w, name); break;    // update name
        case 4: w.varint(color); w.varint(style); break;  // update style
        case 5: w.u8(flags); break;                 // update properties
        default: break;
    }
    return w.data;
}

// What GameSession's h.bossBar does with an update (game_session_remote.cpp), on an Overlays of this test's own.
void apply_boss_event(Overlays& overlays, const BossBarUpdate& update) {
    const std::string id = "server:" + uuidString(update.id);
    switch (update.operation) {
        case BossBarUpdate::Operation::Add:
            overlays.addBossBar(id, update.name, update.progress, bossBarColorFromNumber(update.color), bossBarStyleFromNumber(update.style));
            break;
        case BossBarUpdate::Operation::Remove: (void)overlays.removeBossBar(id); break;
        case BossBarUpdate::Operation::Progress: (void)overlays.setBossBarProgress(id, update.progress); break;
        case BossBarUpdate::Operation::Name: (void)overlays.setBossBarName(id, update.name); break;
        case BossBarUpdate::Operation::Style: (void)overlays.setBossBarStyle(id, bossBarColorFromNumber(update.color), bossBarStyleFromNumber(update.style)); break;
        case BossBarUpdate::Operation::Properties: break;  // (the darken, music and fog flags are not drawn)
    }
}

void test_boss_bars() {
    const auto blocks = BlockRegistry::makeMinimal();
    MultiplayerClient client(*blocks);
    Overlays overlays;
    std::vector<BossBarUpdate> seen;
    RemoteHandler h;
    h.bossBar = [&](const BossBarUpdate& update) {
        seen.push_back(update);
        apply_boss_event(overlays, update);
    };
    h.actionBar = [&](const StyledText& text) { overlays.showActionBar(text); };
    const Uuid first = {0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc, 0xde, 0xf0, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
    const Uuid second = {};
    const Uuid missing = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 9};

    CHECK(uuidString(first) == "12345678-9abc-def0-1122-334455667788");
    CHECK(uuidString(second) == "00000000-0000-0000-0000-000000000000");

    // add: the name, how far along (0.75), the colour (2 is red) and the notches (2 is ten), and the flags
    client.injectPlayPacket(9, boss_event(first, 0, "Falcon", 0.75f, 2, 2, 5), h);
    CHECK(seen.size() == 1);
    CHECK(seen.back().id == first);
    CHECK(seen.back().operation == BossBarUpdate::Operation::Add);
    CHECK(seen.back().progress == 0.75f);
    CHECK(seen.back().color == 2);
    CHECK(seen.back().style == 2);
    CHECK(seen.back().flags == 5);
    CHECK(plainText(seen.back().name) == "Falcon");
    CHECK(overlays.bossBars().size() == 1);
    const BossBar* bar = overlays.bossBars().find("server:12345678-9abc-def0-1122-334455667788");
    CHECK(bar != nullptr);
    if (bar != nullptr) {
        CHECK(plainText(bar->name) == "Falcon");
        CHECK(bar->progress == 0.75f);
        CHECK(bar->color == BossBarColor::Red);
        CHECK(bar->style == BossBarStyle::Notched10);
    }
    // A second bar of another UUID goes under the first (BossHealthOverlay draws them in the order they were added).
    client.injectPlayPacket(9, boss_event(second, 0, "Second", 1.0f, 0, 0, 0), h);
    CHECK(overlays.bossBars().size() == 2);
    CHECK(overlays.bossBars().bars().front().id == "server:12345678-9abc-def0-1122-334455667788");

    // update progress: the progress alone changes, the name and the colour stay what they were
    client.injectPlayPacket(9, boss_event(first, 2, "", 0.25f, 0, 0, 0), h);
    CHECK(seen.size() == 3);
    CHECK(seen.back().operation == BossBarUpdate::Operation::Progress);
    CHECK(seen.back().progress == 0.25f);
    CHECK(seen.back().name.empty());
    bar = overlays.bossBars().find("server:12345678-9abc-def0-1122-334455667788");
    CHECK(bar != nullptr && bar->progress == 0.25f);
    CHECK(bar != nullptr && plainText(bar->name) == "Falcon");
    CHECK(bar != nullptr && bar->color == BossBarColor::Red);

    // update name
    client.injectPlayPacket(9, boss_event(first, 3, "Renamed", 0.0f, 0, 0, 0), h);
    CHECK(seen.back().operation == BossBarUpdate::Operation::Name);
    CHECK(seen.back().progress == 0.0f);  // (only the name was sent)
    bar = overlays.bossBars().find("server:12345678-9abc-def0-1122-334455667788");
    CHECK(bar != nullptr && plainText(bar->name) == "Renamed");
    CHECK(bar != nullptr && bar->progress == 0.25f);

    // update style: white, a plain bar
    client.injectPlayPacket(9, boss_event(first, 4, "", 0.0f, 6, 0, 0), h);
    CHECK(seen.back().operation == BossBarUpdate::Operation::Style);
    bar = overlays.bossBars().find("server:12345678-9abc-def0-1122-334455667788");
    CHECK(bar != nullptr && bar->color == BossBarColor::White);
    CHECK(bar != nullptr && bar->style == BossBarStyle::Progress);

    // update properties: only the flags come with it, and the bar stays as it is
    client.injectPlayPacket(9, boss_event(first, 5, "", 0.0f, 0, 0, 3), h);
    CHECK(seen.back().operation == BossBarUpdate::Operation::Properties);
    CHECK(seen.back().flags == 3);
    CHECK(overlays.bossBars().size() == 2);

    // remove: that bar goes and the other one stays
    client.injectPlayPacket(9, boss_event(first, 1, "", 0.0f, 0, 0, 0), h);
    CHECK(seen.back().operation == BossBarUpdate::Operation::Remove);
    CHECK(overlays.bossBars().size() == 1);
    CHECK(overlays.bossBars().find("server:12345678-9abc-def0-1122-334455667788") == nullptr);
    CHECK(overlays.bossBars().find("server:00000000-0000-0000-0000-000000000000") != nullptr);

    // an update of a bar that is not there changes nothing (the game's map has no entry for it either), and the packet is still a good one
    const std::size_t before = overlays.bossBars().size();
    client.injectPlayPacket(9, boss_event(missing, 2, "", 0.5f, 0, 0, 0), h);
    CHECK(seen.back().operation == BossBarUpdate::Operation::Progress);
    CHECK(overlays.bossBars().size() == before);

    // cut short: a UUID and nothing else, and half an add. Neither reaches the handler, and neither disturbs what is on screen.
    Writer cut;
    cut.uuid(first);
    const std::size_t calls = seen.size();
    client.injectPlayPacket(9, cut.data, h);
    CHECK(seen.size() == calls);
    Writer half;
    half.uuid(first);
    half.varint(0);
    write_component(half, "Never");
    client.injectPlayPacket(9, half.data, h);
    CHECK(seen.size() == calls);
    CHECK(overlays.bossBars().size() == before);

    // an operation this build does not know is left alone rather than guessed at
    Writer unknown;
    unknown.uuid(first);
    unknown.varint(9);
    client.injectPlayPacket(9, unknown.data, h);
    CHECK(seen.size() == calls);

    // set_action_bar_text: one component, sixty ticks above the hotbar (Gui.setOverlayMessage)
    Writer line;
    write_component(line, "The dragon is here");
    client.injectPlayPacket(89, line.data, h);
    CHECK(overlays.actionBar().visible());
    CHECK(overlays.actionBar().ticksLeft == ActionBar::kTicks);
    CHECK(plainText(overlays.actionBar().text) == "The dragon is here");
    // a packet with nothing in it shows nothing and leaves the line that is up
    client.injectPlayPacket(89, Bytes{}, h);
    CHECK(plainText(overlays.actionBar().text) == "The dragon is here");
}

// A server's teleport as 26.3 spells it out (PositionMoveRotation.calculateAbsolute): what is relative is added, what is not is the
// packet's, the pitch is clamped whatever the flags, and Relative.ROTATE_DELTA turns the motion the player had.
// ---- the chunk batch handshake (chunk_batch_start 12, chunk_batch_finished 11, serverbound chunk_batch_received 11) ------------------------------
// A server sends its chunks in batches and sends no batch after one until the client answers it with how many chunks a tick are welcome, so a
// client that never answers joins a world of one chunk. What is checked here: the measurement behind the answer (inside the bounds the server
// itself clamps to), and the state machine -- a batch closes on a finished packet whether or not its start was seen, and a cut-short packet
// does not leave it open.
void test_chunk_batch() {
    {  // the measurement: chunks a second, a twentieth of that a tick, the server's 0.01 to 64, and nine before anything has been measured
        BatchRate rate;
        CHECK(rate.samples == 0);
        CHECK(std::fabs(rate.perTick() - 9.0f) < 1.0e-4f);
        rate.add(10, 0.01);  // ten chunks in ten milliseconds: a thousand a second, fifty a tick
        CHECK(rate.samples == 1);
        CHECK(std::fabs(rate.perTick() - 50.0f) < 1.0e-3f);
        const double fast = rate.chunksPerSecond;
        rate.add(1, 1.0);  // one chunk in a second: the average comes down, it does not jump to it
        CHECK(rate.samples == 2);
        CHECK(rate.chunksPerSecond < fast && rate.chunksPerSecond > 1.0);
        rate.add(0, 1.0);  // a batch of nothing says nothing about the link
        rate.add(5, 0.0);  // and neither does one timed as no time at all (a memory connection)
        CHECK(rate.samples == 2);
        BatchRate slow;
        slow.add(1, 100.0);  // one chunk in a hundred seconds: under the bottom of the server's bounds
        CHECK(slow.perTick() >= 0.01f);
        BatchRate quick;
        quick.add(100000, 0.001);  // far over the top of them
        CHECK(quick.perTick() <= 64.0f);
    }
    {  // the state machine, through the packet handler the play phase uses
        MultiplayerClient client(blockRegistry());
        RemoteHandler h;
        CHECK(!client.chunkBatchOpen());
        const Bytes empty;
        client.injectPlayPacket(12, empty, h);  // chunk_batch_start carries nothing
        CHECK(client.chunkBatchOpen());
        Writer finished;
        finished.varint(7);
        client.injectPlayPacket(11, finished.data, h);  // chunk_batch_finished: a batch of seven chunks (the answer has no socket to go out on)
        CHECK(!client.chunkBatchOpen());
        const float asked = client.desiredChunksPerTick();
        CHECK(asked >= 0.01f && asked <= 64.0f);
        Writer late;  // a finished whose start was never seen (the batch began before the client was in this world) is still answered
        late.varint(3);
        client.injectPlayPacket(11, late.data, h);
        CHECK(!client.chunkBatchOpen());
        Writer cut;  // a count that never ends is not read as a batch of nothing
        cut.u8(0x80);
        client.injectPlayPacket(11, cut.data, h);
        CHECK(!client.chunkBatchOpen());
        Writer start;
        client.injectPlayPacket(12, start.data, h);
        CHECK(client.chunkBatchOpen());  // (a new batch: the next finished packet closes it)
        client.injectPlayPacket(11, finished.data, h);
        CHECK(!client.chunkBatchOpen());
    }
}

void test_item_pickup() {
    MultiplayerClient client(blockRegistry());
    client.setItemEntityType(7);
    RemoteHandler h;
    Writer spawn;
    spawn.varint(19);
    spawn.uuid({});
    spawn.varint(7);
    spawn.f64(1.5);
    spawn.f64(63.0);
    spawn.f64(2.5);
    for (int i = 0; i < 5; ++i) spawn.u8(0);  // zero velocity, three angles and data
    client.injectPlayPacket(1, spawn.data, h);
    Writer meta;
    meta.varint(19);
    meta.u8(8);
    meta.varint(7);
    writeItemStack(meta, ItemStack(static_cast<Item>(9), 5));
    meta.u8(0xFF);
    client.injectPlayPacket(101, meta.data, h);
    int shown = 0;
    h.pickup = [&](const RemoteItem& item, int target) {
        CHECK(target == 42 && item.entityId == 19 && item.x == 1.5);
        shown = item.stack.count;
    };
    client.injectPlayPacket(127, Bytes{19, 42}, h);  // missing amount
    CHECK(shown == 0 && client.items().count(19) == 1);
    client.injectPlayPacket(127, Bytes{19, 42, 2}, h);
    CHECK(shown == 5 && client.items().count(19) == 1 && client.items().at(19).stack.count == 3);
    client.injectPlayPacket(127, Bytes{19, 42, 3}, h);
    CHECK(shown == 3 && client.items().empty());
}

void test_teleport_resolution() {
    const auto close = [](double a, double b) { return std::abs(a - b) < 1.0E-4; };
    PlayerAfterTeleport current;
    current.x = 1.0;
    current.y = 2.0;
    current.z = 3.0;
    current.yaw = 10.0f;
    current.pitch = 20.0f;

    {   // nothing relative: everything the packet's own, and the motion it carries replaces what the player was doing
        Teleport t;
        t.x = 5.0;
        t.y = 6.0;
        t.z = 7.0;
        t.dx = 0.1;
        t.dy = 0.2;
        t.dz = 0.3;
        t.yaw = 30.0f;
        t.pitch = 40.0f;
        current.vx = 9.0;
        current.vy = 9.0;
        current.vz = 9.0;
        const PlayerAfterTeleport a = resolveTeleport(t, current);
        CHECK(close(a.x, 5.0) && close(a.y, 6.0) && close(a.z, 7.0));
        CHECK(close(a.vx, 0.1) && close(a.vy, 0.2) && close(a.vz, 0.3));
        CHECK(close(a.yaw, 30.0) && close(a.pitch, 40.0));
    }
    {   // a pitch past straight up is clamped even when it is absolute (calculateAbsolute clamps both ways)
        Teleport t;
        t.pitch = 120.0f;
        CHECK(close(resolveTeleport(t, current).pitch, 90.0));
        t.pitch = -120.0f;
        CHECK(close(resolveTeleport(t, current).pitch, -90.0));
        t.relative = 16;  // and added to the player's own first, then clamped
        current.pitch = 80.0f;
        t.pitch = 30.0f;
        CHECK(close(resolveTeleport(t, current).pitch, 90.0));
    }
    {   // the position bits add to where the player is
        Teleport t;
        t.x = 1.0;
        t.y = 1.0;
        t.z = 1.0;
        t.relative = 1 | 2 | 4;
        const PlayerAfterTeleport a = resolveTeleport(t, current);
        CHECK(close(a.x, 2.0) && close(a.y, 3.0) && close(a.z, 4.0));
    }
    {   // the motion bits add to the motion the player has
        Teleport t;
        t.dx = 0.0;
        t.dy = 0.5;
        t.dz = 0.0;
        t.relative = 32 | 64 | 128;
        current.vx = 1.0;
        current.vy = 2.0;
        current.vz = 3.0;
        const PlayerAfterTeleport a = resolveTeleport(t, current);
        CHECK(close(a.vx, 1.0) && close(a.vy, 2.5) && close(a.vz, 3.0));
    }
    {   // ROTATE_DELTA: a teleport that turns the player by 90 degrees takes the motion it had round with it. (The motion bits
        // go with it: without a delta bit the packet's own motion replaces the player's, and there is nothing to turn.)
        Teleport t;
        t.yaw = 90.0f;
        t.relative = 256 | 32 | 64 | 128;
        current.yaw = 0.0f;
        current.pitch = 0.0f;
        current.vx = 1.0;
        current.vy = 0.0;
        current.vz = 0.0;
        const PlayerAfterTeleport a = resolveTeleport(t, current);
        CHECK(close(a.yaw, 90.0));
        CHECK(close(a.vx, 0.0) && close(a.vy, 0.0) && close(a.vz, 1.0));
    }
    {   // ... and a pitch the clamp had to cut short turns it by the part that was cut (10 degrees of a straight-down look)
        Teleport t;
        t.pitch = 180.0f;
        t.relative = 256 | 32 | 64 | 128;
        current.yaw = 0.0f;
        current.pitch = 80.0f;
        current.vx = 0.0;
        current.vy = 0.0;
        current.vz = -1.0;
        const PlayerAfterTeleport a = resolveTeleport(t, current);
        CHECK(close(a.pitch, 90.0));
        CHECK(close(a.vy, 0.1736) && close(a.vz, -0.9848));
    }
}

// ClientboundExplodePacket's player knockback: the fields before it are the centre (three doubles), the radius (a float) and the count of broken
// blocks (a varint), so the optional is at byte 29. The two byte sequences below were taken from this lab's Paper 26.3 server: the first is a wind
// charge burst that did not reach the player (the optional absent), the second the same packet with a push in it.
void test_explode_knockback() {
    const auto close = [](double a, double b) { return std::abs(a - b) < 1.0E-4; };
    {   // a wind charge's burst at 0.48, 1.25, 0.95, radius 1.2, no blocks broken, and no knockback for this player
        const Bytes body = {0x3f, 0xde, 0x73, 0xf3, 0x06, 0xd2, 0x1b, 0x9b, 0x3f, 0xf4, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3f, 0xe3,
                            0x30, 0x4d, 0xf4, 0xb1, 0x1f, 0x3b, 0x3f, 0x99, 0x99, 0x9a, 0x00, 0x00, 0x00, 0x1e, 0x01, 0x3f, 0x93, 0x81,
                            0xb3, 0x30, 0x1a, 0xad, 0xc8, 0x3f, 0xf1, 0x46, 0x23, 0x22, 0xff, 0xed, 0xb0, 0xbf, 0xb4, 0x1a, 0x49, 0x1f,
                            0x14, 0x11, 0x2f, 0x22, 0xf1, 0x0d, 0x00, 0x01};
        const ExplodeKnockback kb = readExplodeKnockback(body);
        CHECK(!kb.present);  // (nothing to apply: the blast did not reach the player)
    }
    {   // the same packet with the optional present: the push is the three doubles after it
        Bytes body = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x80, 0x00, 0x00, 0x07, 0x01};
        const auto putDouble = [&body](double v) {  // (the protocol's doubles are big-endian, the machine's may not be)
            std::uint8_t raw[8];
            std::memcpy(raw, &v, sizeof raw);
            for (int i = 7; i >= 0; --i) body.push_back(raw[i]);
        };
        putDouble(-1.25);  // vx
        putDouble(0.5);    // vy
        putDouble(3.0);    // vz
        const ExplodeKnockback kb = readExplodeKnockback(body);
        CHECK(kb.present);
        CHECK(close(kb.vx, -1.25) && close(kb.vy, 0.5) && close(kb.vz, 3.0));
    }
    {   // a packet that stops before the optional (a server that sends nothing more): no knockback, and no reading past the end
        const Bytes body = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x80, 0x00, 0x00, 0x00};
        CHECK(!readExplodeKnockback(body).present);
    }
}

// The packets by which a server says what its world is doing: its clock, its weather, the status effects on the player and the particles it asks
// for. Each is written here the way 26.3 writes it (the layouts were read out of paper-26.3.jar) and read back through an injected packet.
void writeVarLong(Writer& w, std::int64_t value) {
    std::uint64_t v = static_cast<std::uint64_t>(value);
    while (v >= 0x80) {
        w.u8(static_cast<int>((v & 0x7F) | 0x80));
        v >>= 7;
    }
    w.u8(static_cast<int>(v));
}

// join_game (50): enough of it for the client to know which entity is the player and which world it is in (the fields after the name are not read).
Bytes join_game(int selfEntity, const std::string& dimension) {
    Writer w;
    w.i32(selfEntity);
    w.boolean(false);  // hardcore
    w.varint(0);       // the level names a proxy may list
    w.varint(20);      // the most players
    w.varint(8);       // the chunk radius
    w.varint(8);       // the simulation distance
    w.boolean(false);  // reduced debug
    w.boolean(true);   // the death screen
    w.boolean(false);  // limited crafting
    w.varint(0);       // the dimension type's number
    w.string(dimension);
    return w.data;
}

Bytes weather_event(int event, float value) {
    Writer w;
    w.u8(event);
    w.f32(value);
    return w.data;
}

void test_server_world_state() {
    const auto blocks = BlockRegistry::makeMinimal();
    MultiplayerClient client(*blocks);
    client.setEffectNames({"speed", "mining_fatigue", "nausea", "regeneration"});  // (the numbers 0 to 3 of minecraft:mob_effect)
    client.setParticleNames({{1, "block"}});
    client.setParticleKinds({{1, ParticleData::BlockState}});  // (minecraft:block carries the number of the block it is made of)
    std::string particle;
    int particleCount = 0;
    double px = 0, py = 0, pz = 0;

    struct TimeSeen {
        long long gameTime = -1, dayTime = -1;
        float rate = -1.0f;
        int calls = 0;
    } time;
    struct EffectSeen {
        std::string name;
        int duration = 0, amplifier = 0;
        bool ambient = false, showIcon = false;
    };
    std::vector<EffectSeen> effects;
    std::vector<std::string> removed;
    struct WeatherSeen {
        int event = -1;
        float value = -1.0f;
        int calls = 0;
    } weatherSeen;

    RemoteHandler h;
    h.time = [&](long long gameTime, long long dayTime, float rate) {
        time.gameTime = gameTime;
        time.dayTime = dayTime;
        time.rate = rate;
        ++time.calls;
    };
    h.weatherEvent = [&](int event, float value) {
        weatherSeen.event = event;
        weatherSeen.value = value;
        ++weatherSeen.calls;
    };
    h.effect = [&](const std::string& name, int duration, int amplifier, bool ambient, bool showIcon) {
        effects.push_back(EffectSeen{name, duration, amplifier, ambient, showIcon});
    };
    h.removeEffect = [&](const std::string& name) { removed.push_back(name); };
    h.particles = [&](const std::string& name, double x, double y, double z, double, double, double, double, double, double, int count, int, bool, bool) {
        particle = name;
        px = x;
        py = y;
        pz = z;
        particleCount = count;
    };
    client.injectPlayPacket(50, join_game(7, "minecraft:overworld"), h);  // (the player is entity 7 in the overworld)

    // set_time (115): the game time, then one clock: its number in the registry (MobEffect and the clocks write plain ids, unlike the sound events),
    // the ticks it has run, the part of a tick, and the rate.
    {
        Writer w;
        w.i64(123456);
        w.varint(1);            // one clock
        w.varint(0);            // the clock's number: 0, the first in the registry
        writeVarLong(w, 6000);  // the day time: noon
        w.f32(0.5f);            // half a tick into it
        w.f32(1.0f);            // the rate the server's clock runs at
        client.injectPlayPacket(115, w.data, h);
        CHECK(time.calls == 1);
        CHECK(time.gameTime == 123456);
        CHECK(time.dayTime == 6000);
        CHECK(time.rate == 1.0f);
    }
    {   // a clock that stands still (doDaylightCycle off): the rate is 0
        Writer w;
        w.i64(200000);
        w.varint(1);
        w.varint(0);
        writeVarLong(w, 18000);
        w.f32(0.0f);
        w.f32(0.0f);
        client.injectPlayPacket(115, w.data, h);
        CHECK(time.calls == 2);
        CHECK(time.dayTime == 18000);
        CHECK(time.rate == 0.0f);
    }
    {   // two clocks: the day is the first one's (nothing has said which of them the overworld's is yet), and the second is left alone
        Writer w;
        w.i64(210000);
        w.varint(2);
        w.varint(0);
        writeVarLong(w, 1000);
        w.f32(0.0f);
        w.f32(1.0f);
        w.varint(1);
        writeVarLong(w, 7000);
        w.f32(0.0f);
        w.f32(1.0f);
        client.injectPlayPacket(115, w.data, h);
        CHECK(time.calls == 3);
        CHECK(time.dayTime == 1000);
    }

    // game_event (39): the weather. 3 changes the game mode and is not a weather event; 1 and 2 begin and end the rain, 7 and 8 give its levels.
    client.injectPlayPacket(39, weather_event(3, 1.0f), h);
    CHECK(weatherSeen.calls == 0);
    client.injectPlayPacket(39, weather_event(1, 0.0f), h);
    CHECK(weatherSeen.calls == 1 && weatherSeen.event == 1);
    client.injectPlayPacket(39, weather_event(7, 0.75f), h);
    CHECK(weatherSeen.calls == 2 && weatherSeen.event == 7 && std::abs(weatherSeen.value - 0.75f) < 1.0E-6f);
    client.injectPlayPacket(39, weather_event(2, 0.0f), h);
    CHECK(weatherSeen.calls == 3 && weatherSeen.event == 2);
    client.injectPlayPacket(39, weather_event(8, 0.25f), h);
    CHECK(weatherSeen.calls == 4 && weatherSeen.event == 8);

    // update_mob_effect (135): the entity, the effect (its number in the registry: 3 is "regeneration"), the amplifier, the ticks it lasts and the
    // flags byte (1 ambient, 4 an icon in the HUD).
    {
        Writer w;
        w.varint(7);   // the player's own entity
        w.varint(3);   // the effect's id
        w.varint(1);   // amplifier: level II
        w.varint(200); // ticks
        w.u8(1 | 4);
        client.injectPlayPacket(135, w.data, h);
        CHECK(effects.size() == 1);
        CHECK(effects.back().name == "regeneration");
        CHECK(effects.back().duration == 200);
        CHECK(effects.back().amplifier == 1);
        CHECK(effects.back().ambient && effects.back().showIcon);
    }
    {   // an effect on somebody else is not the player's: nothing is added
        Writer w;
        w.varint(9);
        w.varint(3);
        w.varint(0);
        w.varint(20);
        w.u8(0);
        client.injectPlayPacket(135, w.data, h);
        CHECK(effects.size() == 1);
    }
    {   // remove_mob_effect (79): the entity and the effect
        Writer w;
        w.varint(7);
        w.varint(3);
        client.injectPlayPacket(79, w.data, h);
        CHECK(removed.size() == 1 && removed.back() == "regeneration");
    }

    // level_particles (44): the type (1, minecraft:block, which carries the block's number), the two limiter flags, the place, the box, the speeds,
    // the count and the way the game scatters them.
    {
        Writer w;
        w.varint(1);   // the particle type
        w.varint(9);   // the block it is made of (what ParticleData::BlockState carries)
        w.boolean(false);
        w.boolean(true);
        w.f64(10.5);
        w.f64(64.0);
        w.f64(-3.25);
        w.f32(0.5f);
        w.f32(0.5f);
        w.f32(0.5f);
        w.f32(0.1f);
        w.f32(0.2f);
        w.f32(0.3f);
        w.varint(12);
        w.varint(0);  // RandomizationType.DEFAULT
        client.injectPlayPacket(48, w.data, h);
        CHECK(particle == "block");
        CHECK(particleCount == 12);
        CHECK(px == 10.5 && py == 64.0 && pz == -3.25);
    }
    {   // a type this build has no name for: the packet is stepped over and nothing is spawned
        particle.clear();
        Writer w;
        w.varint(999);
        w.boolean(false);
        w.boolean(false);
        w.f64(0.0);
        w.f64(0.0);
        w.f64(0.0);
        for (int i = 0; i < 6; ++i) w.f32(0.0f);
        w.varint(4);
        w.varint(0);
        client.injectPlayPacket(48, w.data, h);
        CHECK(particle.empty());
    }

    // sound_entity (118): a sound at wherever an entity is. The sound's number (held or written out), the source, the entity, the volume, the pitch
    // and the seed. A sound of an entity this client does not follow has no place to be played at.
    struct SoundSeen {
        std::string name;
        double x = 0, y = 0, z = 0;
        float volume = 0, pitch = 0;
        int calls = 0;
    } sound;
    h.sound = [&](const std::string& name, int, double x, double y, double z, float volume, float pitch) {
        sound.name = name;
        sound.x = x;
        sound.y = y;
        sound.z = z;
        sound.volume = volume;
        sound.pitch = pitch;
        ++sound.calls;
    };
    client.setPlayerEntityType(120);
    {
        Writer w;  // the entity: add_entity (1), a player at 5, 70, -2
        w.varint(42);
        for (int i = 0; i < 16; ++i) w.u8(i);
        w.varint(120);  // the entity type: a player
        w.f64(5.0);
        w.f64(70.0);
        w.f64(-2.0);
        w.u8(0);        // no velocity (an LpVec3 of zero is one byte)
        w.u8(0);        // pitch
        w.u8(0);        // yaw
        w.u8(0);        // head yaw
        w.varint(0);    // the data of the entity
        client.injectPlayPacket(1, w.data, h);
    }
    {
        Writer w;
        w.varint(1);  // holder: index 0 of the sound events (this client knows none by that name)
        w.varint(1);  // source: blocks
        w.varint(42);
        w.f32(1.0f);
        w.f32(2.0f);
        w.i64(1234);
        client.injectPlayPacket(118, w.data, h);
        CHECK(sound.calls == 0);  // (the sound's name is one this client has no table for)
    }
    client.setSoundNames({"entity.player.hurt"});
    {
        Writer w;
        w.varint(1);
        w.varint(1);
        w.varint(42);
        w.f32(0.8f);
        w.f32(1.4f);
        w.i64(1234);
        client.injectPlayPacket(118, w.data, h);
        CHECK(sound.calls == 1);
        CHECK(sound.name == "entity.player.hurt");
        CHECK(sound.x == 5.0 && sound.y == 70.0 && sound.z == -2.0);
        CHECK(std::abs(sound.volume - 0.8f) < 1.0E-6f && std::abs(sound.pitch - 1.4f) < 1.0E-6f);
    }
    {   // the same sound for an entity that is not followed: nothing to play at, so nothing is played
        Writer w;
        w.varint(1);
        w.varint(1);
        w.varint(43);
        w.f32(1.0f);
        w.f32(1.0f);
        w.i64(0);
        client.injectPlayPacket(118, w.data, h);
        CHECK(sound.calls == 1);
    }

    // command_suggestions (15): the number of the question, the range in the command text, and the suggestions (each with an optional tooltip).
    {
        struct Seen {
            int id = -1, start = -1, length = -1;
            std::vector<std::string> list;
            int calls = 0;
        } seen;
        h.commandSuggestions = [&](int id, int start, int length, const std::vector<std::string>& list) {
            seen.id = id;
            seen.start = start;
            seen.length = length;
            seen.list = list;
            ++seen.calls;
        };
        Writer w;
        w.varint(3);      // the question's number
        w.varint(5);      // the range starts at 5 of the command text
        w.varint(2);      // two characters are replaced
        w.varint(2);      // two suggestions
        w.string("Steve");
        w.boolean(false);  // no tooltip
        w.string("Alex");
        w.boolean(true);   // a tooltip: a network NBT tag (an empty compound)
        w.u8(10);
        w.u8(0);
        w.u8(0);
        client.injectPlayPacket(15, w.data, h);
        CHECK(seen.calls == 1);
        CHECK(seen.id == 3 && seen.start == 5 && seen.length == 2);
        CHECK(seen.list.size() == 2 && seen.list[0] == "Steve" && seen.list[1] == "Alex");
    }
}

int main() {
    test_varints();
    test_reader_runs_out();
    test_item_stacks();
    test_default_skins();
    test_entity_data_skipping();
    test_session_hash();
    test_cfb8();
    test_rsa();
    test_account_texts();
    test_last_seen();
    test_skins();
    test_mob_table();
    test_server_commands();
    test_trade_offers();
    test_lp_vec3();
    test_item_components();
    test_chunk_biomes();
    test_chunk_light();
    test_chunk_batch();
    test_boss_bars();
    test_item_pickup();
    test_teleport_resolution();
    test_explode_knockback();
    test_server_world_state();
#ifdef _WIN32
    test_encrypted_connection();
#endif
    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "net protocol tests passed\n";
    return 0;
}
