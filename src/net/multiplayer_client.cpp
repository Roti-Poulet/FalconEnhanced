#include "falcon/net/multiplayer_client.hpp"
#include "falcon/world/boat.hpp"
#include "falcon/util/log.hpp"

#include "falcon/assets/zip_archive.hpp"
#include "falcon/net/crypto.hpp"
#include "falcon/packs/pack_repository.hpp"
#include "falcon/packs/server_packs.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <set>

namespace falcon::net {

namespace {

// FALCON_NET_LOG=1: one line per chunk, per chunk batch and per teleport, for the lab (the server's side of a mismatch is in its
// own log; this is the client's). Off unless the environment asks for it.
bool netLogging() {
    static const bool on = std::getenv("FALCON_NET_LOG") != nullptr;
    return on;
}

constexpr int kProtocolVersion = 777;  // Minecraft 26.3

// What the connection ends with when the server required a pack that could not be put on (the game says multiplayer.requiredTexturePrompt.disconnect
// there, and the words below are what is said when the language has no line for it).
constexpr const char* kMissingPackWords = "This server requires a custom resource pack";

// Falcon's Face order (east, west, up, down, south, north) to the protocol's Direction order (down, up, north, south, west, east).
constexpr int kProtocolDirection[6] = {5, 4, 1, 0, 3, 2};

std::int64_t packBlockPos(int x, int y, int z) {
    return (static_cast<std::int64_t>(x & 0x3FFFFFF) << 38) | (static_cast<std::int64_t>(z & 0x3FFFFFF) << 12) | static_cast<std::int64_t>(y & 0xFFF);
}

void unpackBlockPos(std::int64_t v, int& x, int& y, int& z) {
    x = static_cast<int>(v >> 38);
    y = static_cast<int>(v << 52 >> 52);
    z = static_cast<int>(v << 26 >> 38);
}

float angleOf(int byteValue) { return static_cast<float>(byteValue) * 360.0f / 256.0f; }

std::uint32_t formattingColor(int index) {
    static constexpr std::uint32_t kColors[16] = {0x000000, 0x0000AA, 0x00AA00, 0x00AAAA, 0xAA0000, 0xAA00AA, 0xFFAA00, 0xAAAAAA,
                                                  0x555555, 0x5555FF, 0x55FF55, 0x55FFFF, 0xFF5555, 0xFF55FF, 0xFFFF55, 0xFFFFFF};
    return kColors[index & 15];
}

struct PositionMoveRotation {
    double x = 0, y = 0, z = 0, dx = 0, dy = 0, dz = 0;
    float yaw = 0, pitch = 0;
};

PositionMoveRotation readPositionMoveRotation(Reader& r) {
    PositionMoveRotation p;
    p.x = r.f64();
    p.y = r.f64();
    p.z = r.f64();
    p.dx = r.f64();
    p.dy = r.f64();
    p.dz = r.f64();
    p.yaw = r.f32();
    p.pitch = r.f32();
    return p;
}

// The slots of the player's own menu (InventoryMenu) as the server numbers them: 0 the crafting result, 1-4 the crafting grid, 5-8 helmet to boots, 9-35 the inventory,
// 36-44 the hotbar, 45 the offhand. The number of the same slot in Inventory (0-8 hotbar, 9-35, 36 boots to 39 helmet, 40 offhand); -1 for the crafting slots.
int inventorySlotOfMenu(int menu) {
    if (menu >= 5 && menu <= 8) return 44 - menu;  // 5 helmet (39), 6 chestplate (38), 7 leggings (37), 8 boots (36)
    if (menu >= 9 && menu <= 35) return menu;
    if (menu >= 36 && menu <= 44) return menu - 36;
    if (menu == 45) return 40;
    return -1;
}

// The block entity list of a chunk packet, stepped over to reach the light after it. ClientboundLevelChunkPacketData$BlockEntityInfo is BYTE (the x and z, four bits each),
// SHORT (y), the block entity type (a number of the block entity registry) and OPTIONAL_COMPOUND_TAG, and a tag on the network is NbtIo.writeAnyTag: the type byte and then
// the payload, with no name for the root and no length in front of it. Nothing is done with the block entities themselves yet.
bool skipBlockEntities(Reader& r) {
    const int count = r.varint();
    if (count < 0 || !r.ok) return false;
    for (int i = 0; i < count && r.ok; ++i) {
        r.u8();      // the x and z of the block, four bits each
        r.i16();     // y
        r.varint();  // the type of the block entity
        if (r.boolean()) (void)readNetworkNbt(r);
    }
    return r.ok;
}

}  // namespace

#include "mount_seats.inc"

// A UUID as the game writes it (UUID.toString, which is what its log shows too): eight, four, four, four and twelve lower-case hex digits. The overlay's boss
// bars are named by a string, so a bar the server names by a UUID is kept under this.
std::string uuidString(const Uuid& id) {
    static constexpr int kBytesPerGroup[5] = {4, 2, 2, 2, 6};
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(36);
    std::size_t at = 0;
    for (int group = 0; group < 5; ++group) {
        if (group != 0) out.push_back('-');
        for (int i = 0; i < kBytesPerGroup[group]; ++i, ++at) {
            out.push_back(kHex[id[at] >> 4]);
            out.push_back(kHex[id[at] & 0x0F]);
        }
    }
    return out;
}

// Steps over a value of entity data by the number of its kind (EntityDataSerializers, in the order they are registered); false for a kind whose layout is not known here.
bool skipEntityDataValue(int serializer, Reader& r) {
    switch (serializer) {
        case 0: r.u8(); return r.ok;                                            // byte
        case 1: r.varint(); return r.ok;                                        // int
        case 2: r.varlong(); return r.ok;                                       // long
        case 3: r.f32(); return r.ok;                                           // float
        case 4: (void)r.string(); return r.ok;                                  // string
        case 5: (void)readNetworkNbt(r); return r.ok;                           // component
        case 6: if (r.boolean()) (void)readNetworkNbt(r); return r.ok;         // optional component
        case 8: r.u8(); return r.ok;                                            // boolean
        case 9: r.f32(); r.f32(); r.f32(); return r.ok;                         // rotations
        case 10: r.i64(); return r.ok;                                          // block position
        case 11: if (r.boolean()) r.i64(); return r.ok;                         // optional block position
        case 12: r.varint(); return r.ok;                                       // direction
        case 13: if (r.boolean()) r.skip(16); return r.ok;                      // optional living entity reference (a UUID)
        case 14: r.varint(); return r.ok;                                       // block state
        case 15: r.varint(); return r.ok;                                       // optional block state
        case 19: r.varint(); return r.ok;                                       // optional unsigned int
        case 18: r.varint(); r.varint(); r.varint(); return r.ok;               // villager data: type, profession, level
        case 20: r.varint(); return r.ok;                                       // pose
        case 21: case 22: case 23: case 24: case 25: case 26: case 27: case 28:
        case 29: case 30: case 31: case 32: r.varint(); return r.ok;            // the variants of animals (a holder of a registry each)
        case 33: if (r.boolean()) { (void)r.string(); r.i64(); } return r.ok;   // optional global position
        case 34: r.varint(); return r.ok;                                       // painting variant
        case 35: case 36: case 37: case 38: r.varint(); return r.ok;            // states of a sniffer, an armadillo, a copper golem, a copper block
        case 39: r.f32(); r.f32(); r.f32(); return r.ok;                        // a vector
        case 40: r.f32(); r.f32(); r.f32(); r.f32(); return r.ok;               // a quaternion
        case 42: case 43: r.varint(); return r.ok;                              // the arm that is the main one, a dye colour
        default: return false;
    }
}

int defaultSkinOf(const Uuid& id) {
    std::uint64_t msb = 0, lsb = 0;
    for (int i = 0; i < 8; ++i) {
        msb = (msb << 8) | id[static_cast<std::size_t>(i)];
        lsb = (lsb << 8) | id[static_cast<std::size_t>(8 + i)];
    }
    // UUID.hashCode: the two halves xored, then the two halves of that xored again (as signed 32-bit numbers).
    const std::int64_t hilo = static_cast<std::int64_t>(msb ^ lsb);
    const std::int32_t hash = static_cast<std::int32_t>(hilo >> 32) ^ static_cast<std::int32_t>(hilo);
    return ((hash % 18) + 18) % 18;  // Math.floorMod
}

// The kinds of value that need what this connection knows (the particle types, the item components).
bool MultiplayerClient::skipDataValue(int serializer, Reader& r) {
    switch (serializer) {
        case 16: return skipParticle(r, particleKinds_, componentIds_);
        case 17: {  // a list of particles (the particles of a potion's effects)
            const int n = r.varint();
            if (!r.ok || n < 0 || n > 4096) return false;
            for (int i = 0; i < n; ++i) {
                if (!skipParticle(r, particleKinds_, componentIds_)) return false;
            }
            return r.ok;
        }
        case 41: return skipResolvableProfile(r);
        default: return skipEntityDataValue(serializer, r);
    }
}

MultiplayerClient::MultiplayerClient(const BlockRegistry& registry) : registry_(registry) {}
MultiplayerClient::~MultiplayerClient() { close(); }

void MultiplayerClient::close() {
    connection_.close();
    phase_ = Phase::Closed;
    pendingServerPacks_.clear();
    serverPackHashes_.clear();
    cookies_.clear();
    joinStage_ = JoinStage{};  // (nothing is being waited for any more)
    // The packs of the server that is gone are off the stack (they may stay in <game dir>/server-resource-packs, as the game leaves them). The
    // store counts that as a change, so the resource reloader takes them off the pack stack by itself.
    falcon::ServerPackStore::instance().clear();
}

bool MultiplayerClient::start(const std::string& host, int port, const std::string& requestedName, std::string& error) {
    const std::string username = account_.name.empty() ? requestedName : account_.name;  // (a server in online mode knows the player by the account's name)
    username_ = username;
    pendingServerPacks_.clear();
    serverPackHashes_.clear();
    falcon::ServerPackStore::instance().clear();  // (nothing of a connection before this one is left on the pack stack)
    if (!connection_.connect(host, port, error)) {
        phase_ = Phase::Closed;
        closeReason_ = error;
        return false;
    }
    // The id the server will call this player in a server that does not check accounts is made from the name; what is sent here is not looked at.
    if (account_.profileId.empty() || !parseUuid(account_.profileId, selfId_)) {
        for (std::size_t i = 0; i < selfId_.size(); ++i) selfId_[i] = static_cast<std::uint8_t>(0x46 + i * 7 + (i < username.size() ? username[i] : 0));
    }
    Writer hello;
    hello.varint(kProtocolVersion);
    hello.string(host);
    hello.u8(port >> 8);
    hello.u8(port);
    hello.varint(2);  // the intention: log in
    connection_.send(0, hello.data);
    Writer login;
    login.string(username);
    login.uuid(selfId_);
    connection_.send(0, login.data);
    phase_ = Phase::Login;
    encryptionStarted_ = false;
    lastPacket_ = std::chrono::steady_clock::now();
    loginFinished_ = false;
    // A new connection measures its own chunk batches (the rate of the one before says nothing about this one).
    chunkBatchOpen_ = false;
    batchRate_ = BatchRate{};
    serverChunkRadius_ = 0;
    joinStarted_ = std::chrono::steady_clock::now();
    cookies_.clear();  // (a cookie belongs to the connection it was stored on)
    falcon::log::line("join: the handshake and the login are sent to %s:%d as %s\n", host.c_str(), port, username.c_str());
    startJoinStage("waiting for the server to answer the handshake", 45, "the server did not answer the handshake");
    return true;
}

const char* MultiplayerClient::connectStatusKey() const {
    switch (phase_) {
        case Phase::Play: return "";
        case Phase::Configuration: return "connect.joining";
        case Phase::Closed: return "connect.connecting";
        case Phase::Connecting: return "connect.connecting";
        case Phase::Login: break;
    }
    if (loginFinished_) return "connect.joining";
    return encryptionStarted_ ? "connect.encrypting" : "connect.connecting";
}

void MultiplayerClient::fail(const std::string& why, RemoteHandler* h) {
    if (phase_ == Phase::Closed) return;
    closeReason_ = why;
    phase_ = Phase::Closed;
    joinStage_ = JoinStage{};
    cookies_.clear();
    connection_.close();
    pendingServerPacks_.clear();
    serverPackHashes_.clear();
    falcon::ServerPackStore::instance().clear();  // (a pack of this server is not put on a stack of another one)
    if (h != nullptr && h->disconnect) h->disconnect(why);
}

void MultiplayerClient::sendClientInformation(int target) {
    const ClientInformation& info = clientInformation_;
    Writer w;
    w.string(info.language.empty() ? "en_us" : info.language);
    w.u8(static_cast<std::uint8_t>(std::clamp(info.viewDistance, 2, 32)));  // (the option's range; the server sends its own limit at most)
    w.varint(std::clamp(info.chatVisibility, 0, 2));
    w.boolean(info.chatColors);
    w.u8(static_cast<std::uint8_t>(info.skinParts & 0x7F));     // the parts of the skin that are shown
    w.varint(info.mainHand == 0 ? 0 : 1);
    w.boolean(false);  // text filtering
    w.boolean(info.allowListing);
    w.varint(std::clamp(info.particles, 0, 2));
    connection_.send(target, w.data);
}

// The player's screen shows the stage of the join ("Connecting to the server...", "Encrypting...", "Joining world...", ...) and, when a stage
// stops, that stage is what the log must name: what the client is waiting for, since when, and how long it may take. A server that holds the
// connection open while it waits for something from the client (a cookie, an acknowledgement) keeps the read timeout quiet, so a stage needs a
// limit of its own or the screen sits there with nothing in the log to say why.
void MultiplayerClient::startJoinStage(const char* waiting, int limitSeconds, std::string refusedWords) {
    joinStage_.waiting = waiting;
    joinStage_.since = std::chrono::steady_clock::now();
    joinStage_.limitSeconds = limitSeconds;
    joinStage_.refusedWords = std::move(refusedWords);
    joinStage_.saidSeconds = 0;
}

void MultiplayerClient::checkJoinStage(RemoteHandler& h) {
    if (joinStage_.waiting.empty()) return;  // (in the world: the level's own loading screen takes over)
    const auto now = std::chrono::steady_clock::now();
    // A resource pack that is still coming is the server's configuration task waiting not for us but for the download, which has limits of its
    // own: the stage's clock starts again for as long as one is in flight, so a slow line is never reported as a stuck server.
    if (!pendingServerPacks_.empty()) joinStage_.since = now;
    const int waited = static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(now - joinStage_.since).count());
    if (waited >= joinStage_.limitSeconds) {
        fail(joinStage_.refusedWords + " (Falcon waited " + std::to_string(waited) + " seconds)", &h);
        return;
    }
    if (waited >= joinStage_.saidSeconds + 10) {  // (one line every ten seconds, so a player's log says where a long join stopped)
        joinStage_.saidSeconds = waited;
        falcon::log::line("join: still %s after %d s\n", joinStage_.waiting.c_str(), waited);
    }
}

// ClientboundCookieRequestPacket (login 5, configuration 0, play 21): the server, or the proxy in front of it, asks for a cookie it left with the
// client earlier. The game answers every request from its own small store, with nothing when it has nothing (CookieManager), and a server that is
// waiting for the answer does not go on with the login without it. The response is the same shape in all three phases: the name, then whether
// there is a payload, then the payload.
void MultiplayerClient::answerCookieRequest(Reader& r, int responseId) {
    const std::string key = r.string();
    if (!r.ok || key.empty() || key.size() > 256) return;
    const auto kept = cookies_.find(key);
    Writer w;
    w.string(key);
    w.boolean(kept != cookies_.end());
    if (kept != cookies_.end()) {
        w.varint(static_cast<std::int32_t>(kept->second.size()));
        w.raw(kept->second);
        falcon::log::line("join: the server asked for the cookie %s (%zu bytes): answered with what it left\n", key.c_str(), kept->second.size());
    } else {
        falcon::log::line("join: the server asked for the cookie %s (none was left): answered with nothing\n", key.c_str());
    }
    connection_.send(responseId, w.data);
}

// ClientboundStoreCookiePacket (configuration 11, play 122): the server leaves a cookie under a name, to be asked for again later (a transfer to
// another server of the same network does it). Kept for the length of the connection, as the game keeps it; one bigger than the game allows (5120
// bytes) is dropped rather than held.
void MultiplayerClient::storeCookie(Reader& r) {
    const std::string key = r.string();
    const int size = r.varint();
    if (!r.ok || key.empty() || key.size() > 256 || size < 0 || static_cast<std::size_t>(size) > r.left() || size > 5120) return;
    Bytes payload(r.here(), r.here() + size);
    r.skip(static_cast<std::size_t>(size));
    if (cookies_.size() >= 8 && cookies_.count(key) == 0) return;  // (a server that keeps leaving cookies must not grow this without end)
    cookies_[key] = std::move(payload);
    falcon::log::line("join: the server left the cookie %s (%d bytes) for a later request\n", key.c_str(), size);
}

void MultiplayerClient::pump(RemoteHandler& h) {
    if (phase_ != Phase::Closed && joinResult_.valid() && joinResult_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) finishEncryption(h);
    // Each stage of the join has its own limit and its own words, and says every ten seconds that it is still going: a join that stopped used
    // to be one catch-all line ninety seconds later, which named nothing (and blamed the session server whatever it was waiting for).
    if (phase_ != Phase::Closed) checkJoinStage(h);
    if (phase_ == Phase::Closed) return;
    if (keysResult_.valid() && keysResult_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        KeysResult keys = keysResult_.get();
        if (keys.ok) {
            chatKeys_ = std::move(keys.keys);
            haveChatKeys_ = true;
        } else {
            falcon::log::line("chat is not signed: %s\n", keys.error.c_str());
        }
    }
    if (haveChatKeys_ && !chatSessionSent_ && phase_ == Phase::Play) sendChatSession();
    checkChunkBatch();  // (a batch whose chunk_batch_finished never came must not stop the stream for good)
    Packet p;
    int budget = 4000;
    while (phase_ != Phase::Closed && budget-- > 0 && connection_.poll(p)) {
        lastPacket_ = std::chrono::steady_clock::now();
        const Phase before = phase_;
        try {
            switch (phase_) {
                case Phase::Login: handleLogin(p, h); break;
                case Phase::Configuration: handleConfiguration(p, h); break;
                case Phase::Play: handlePlay(p, h); break;
                default: break;
            }
        } catch (const std::exception& e) {  // a packet that cannot be dealt with ends the connection with the reason, not the game
            const char* where = before == Phase::Login ? "login" : before == Phase::Configuration ? "configuration" : "play";
            std::fprintf(stderr, "[falcon] packet %d of the %s phase threw: %s\n", p.id, where, e.what());
            fail(std::string("Falcon could not deal with a packet from the server (number ") + std::to_string(p.id) + " in the " + where + " phase: " + e.what() + ")", &h);
        }
    }
    // A resource pack that finished downloading is put on the stack here, and the server is told what became of it (a required one that could
    // not be had ends the connection, as it does in the game).
    if (phase_ != Phase::Closed) collectServerPacks(h);
    // The game s own read timeout: a server that stops answering is a closed connection, not a frozen screen.
    if (phase_ != Phase::Closed && lastPacket_ != std::chrono::steady_clock::time_point{} && std::chrono::steady_clock::now() - lastPacket_ > std::chrono::seconds(30)) {
        fail("the server stopped answering (nothing for 30 seconds)", &h);
        return;
    }
    if (phase_ != Phase::Closed && !connection_.open()) {
        Packet rest;
        if (!connection_.poll(rest)) fail(connection_.closedReason().empty() ? "the connection was closed" : connection_.closedReason(), &h);
    }
}

// ClientboundHelloPacket: the server wants the connection encrypted (online mode). Its public key, a challenge, and whether it will ask Mojang who we are. The shared secret
// is made up here, Mojang's session server is told that this account joins the server with this secret (which is what the server later asks it), and only then is the
// answer sent, with the secret and the challenge locked with the server's key; everything after it is encrypted. The talk to Mojang is on another thread.
void MultiplayerClient::startEncryption(Reader& r, RemoteHandler& h) {
    encryptionStarted_ = true;  // (ConnectScreen: "Encrypting..." from the server's hello on)
    const std::string serverId = r.string();
    const auto bytesOf = [&r]() {
        const int n = r.varint();
        Bytes out;
        if (n < 0 || static_cast<std::size_t>(n) > r.left()) {
            r.ok = false;
            return out;
        }
        out.assign(r.here(), r.here() + n);
        r.skip(static_cast<std::size_t>(n));
        return out;
    };
    exchange_.publicKey = bytesOf();
    exchange_.challenge = bytesOf();
    const bool authenticate = r.boolean();
    if (!r.ok || exchange_.publicKey.empty()) {
        fail("the server's request for encryption cannot be read", &h);
        return;
    }
    if (authenticate && account_.accessToken.empty()) {
        fail("this server checks accounts (online mode): start Falcon from the Falcon Launcher, which signs in with your Minecraft account", &h);
        return;
    }
    if (!randomBytes(exchange_.secret, sizeof exchange_.secret)) {
        fail("the system cannot make a secret for the encryption", &h);
        return;
    }
    const std::string hash = sessionHash(serverId, Bytes(exchange_.secret, exchange_.secret + sizeof exchange_.secret), exchange_.publicKey);
    const std::string token = account_.accessToken, profile = account_.profileId;
    falcon::log::line("join: the server asked for the connection to be encrypted (public key %zu bytes, challenge %zu bytes, %s)\n", exchange_.publicKey.size(), exchange_.challenge.size(),
                      authenticate ? "it checks accounts with Minecraft's session server" : "it does not check accounts");
    // (a test of the exchange against a server of a test rig, where there is no session to join: the server will then say that the name could not be verified)
    const bool skipJoin = std::getenv("FALCON_TEST_SKIP_SESSION_JOIN") != nullptr;
    joinResult_ = std::async(std::launch::async, [authenticate, skipJoin, token, profile, hash]() -> std::string {
        if (!authenticate || skipJoin) return {};
        std::string error;
        if (joinSession(token, profile, hash, error)) return {};
        return error.empty() ? "Minecraft's session server refused the sign-in" : error;
    });
    if (authenticate && !token.empty()) {  // the key that signs chat is fetched meanwhile
        keysResult_ = std::async(std::launch::async, [token, profile]() {
            KeysResult result;
            result.ok = fetchChatKeys(token, profile, result.keys, result.error);
            return result;
        });
    }
    // (the session server is told on another thread: a join that stops here is the case the stage names, since no packet comes to end the wait)
    if (authenticate && !skipJoin) startJoinStage("signing in to Minecraft's session server", 25, "Minecraft's session server did not answer the sign-in");
    else startJoinStage("waiting for the login to finish", 30, "the server asked for encryption but never finished the login");
}

void MultiplayerClient::finishEncryption(RemoteHandler& h) {
    const std::string refused = joinResult_.get();
    if (!refused.empty()) {
        fail(refused, &h);
        return;
    }
    Bytes secret(exchange_.secret, exchange_.secret + sizeof exchange_.secret), lockedSecret, lockedChallenge;
    std::string error;
    if (!rsaEncrypt(exchange_.publicKey, secret, lockedSecret, error) || !rsaEncrypt(exchange_.publicKey, exchange_.challenge, lockedChallenge, error)) {
        fail(error, &h);
        return;
    }
    Writer w;
    w.varint(static_cast<std::int32_t>(lockedSecret.size()));
    w.raw(lockedSecret);
    w.varint(static_cast<std::int32_t>(lockedChallenge.size()));
    w.raw(lockedChallenge);
    if (!connection_.sendAndEncrypt(1, w.data, exchange_.secret)) {
        fail("the connection cannot be encrypted", &h);
        return;
    }
    falcon::log::line("join: the encryption answer was sent (secret %zu bytes, challenge %zu bytes locked with the server's key); waiting for the login to finish\n", lockedSecret.size(),
                      lockedChallenge.size());
    startJoinStage("waiting for the server to finish the login", 30, "the server took the encryption answer but never finished the login");
}

// ServerboundChatSessionUpdatePacket: a new chat session (a random id) with the key that its messages are signed with, and Mojang's signature that the key is the account's.
void MultiplayerClient::sendChatSession() {
    chatSessionSent_ = true;
    if (!randomBytes(chatSessionId_.data(), chatSessionId_.size())) return;
    chatSessionId_[6] = static_cast<std::uint8_t>((chatSessionId_[6] & 0x0F) | 0x40);  // (a random UUID: version 4)
    chatSessionId_[8] = static_cast<std::uint8_t>((chatSessionId_[8] & 0x3F) | 0x80);
    chatIndex_ = 0;
    Writer w;
    w.uuid(chatSessionId_);
    w.i64(chatKeys_.expiresAtMillis);
    w.varint(static_cast<std::int32_t>(chatKeys_.publicKey.size()));
    w.raw(chatKeys_.publicKey);
    w.varint(static_cast<std::int32_t>(chatKeys_.signature.size()));
    w.raw(chatKeys_.signature);
    connection_.send(10, w.data);
}

void MultiplayerClient::handleLogin(const Packet& p, RemoteHandler& h) {
    Reader r(p.body);
    switch (p.id) {
        case 0: fail(componentJsonToPlain(r.string()), &h); break;  // (login_disconnect has its text as JSON)
        case 1: startEncryption(r, h); break;
        case 2: {  // login_finished: the profile (id, name, properties); then the configuration begins
            selfId_ = r.uuid();
            username_ = r.string();
            loginFinished_ = true;  // (ConnectScreen: "Joining world...")
            connection_.send(3, {});  // login_acknowledged
            phase_ = Phase::Configuration;
            sendClientInformation(0);
            Writer brand;
            brand.string("minecraft:brand");
            brand.string("falcon");
            connection_.send(2, brand.data);
            falcon::log::line("join: the login finished as %s (%s) %.2f s after the handshake; the configuration phase begins\n", username_.c_str(), uuidString(selfId_).c_str(),
                              std::chrono::duration<double>(std::chrono::steady_clock::now() - joinStarted_).count());
            startJoinStage("in the server's configuration phase", 60, "the server kept the game in its configuration phase and never sent the world");
            break;
        }
        case 4: {  // custom_query (a login plugin request): answer "not understood", as the game does, so that a proxy or a
            // plugin waiting on it is not left hanging
            const int query = r.varint();
            if (!r.ok) break;
            Writer w;
            w.varint(query);
            w.u8(0);  // no answer payload
            connection_.send(2, w.data);
            break;
        }
        case 5: answerCookieRequest(r, 4); break;  // cookie_request (the login protocol's 5; the answer is the login protocol's cookie_response)
        default: {
            // 3 (compression) is dealt with by the reader. Anything else is written once, as in the configuration phase: the login phase had no
            // such line, so a server that asked for something the client does not answer (a cookie, a plugin's query) left nothing in the log.
            static std::set<int> noted;
            if (p.id != 3 && noted.insert(p.id).second) falcon::log::line("the login phase sent a packet Falcon does not handle (number %d)\n", p.id);
            break;
        }
    }
}

void MultiplayerClient::handleConfiguration(const Packet& p, RemoteHandler& h) {
    Reader r(p.body);
    switch (p.id) {
        case 0: answerCookieRequest(r, 1); break;  // cookie_request (the configuration protocol's 0): answered, or the server waits for it
        case 2: {
            fail("disconnected: " + plainText(readComponent(r)), &h);
            break;
        }
        case 3:  // finish_configuration
            connection_.send(3, {});
            phase_ = Phase::Play;
            falcon::log::line("join: the configuration phase is done %.2f s after the handshake; the world should follow\n",
                              std::chrono::duration<double>(std::chrono::steady_clock::now() - joinStarted_).count());
            startJoinStage("waiting for the world (the server's login packet)", 60, "the server finished its configuration phase but never sent the world");
            break;
        case 4: {  // keep_alive
            Writer w;
            w.i64(r.i64());
            connection_.send(4, w.data);
            break;
        }
        case 5: {  // ping
            Writer w;
            w.i32(r.i32());
            connection_.send(5, w.data);
            break;
        }
        case 11: storeCookie(r); break;  // store_cookie (the configuration protocol's 11): kept for a later cookie_request
        case 7: {  // registry_data: of the registries, the painting variants (name and size of each, in the order of their numbers) are kept
            const std::string registry = r.string();
            const int n = r.varint();
            // (said in the join log with what each registry came to: it is the biggest thing a server sends before a world, and the line is
            // how a join that stalls in the configuration phase shows how far the server got)
            falcon::log::line("join: the server sent the registry %s (%d entries, %zu bytes)\n", registry.c_str(), n, p.body.size());
            joinStage_.since = std::chrono::steady_clock::now();  // (the server is still making progress: the stage's clock starts again)
            const bool paintings = registry == "minecraft:painting_variant", enchantments = registry == "minecraft:enchantment";
            const bool biomes = registry == "minecraft:worldgen/biome";
            const bool clocks = registry == "minecraft:world_clock";
            if (paintings) paintingVariants_.clear();
            if (enchantments) enchantments_.clear();
            if (biomes) biomeIds_.clear();
            if (clocks) {
                worldClockNames_.clear();
                overworldClock_ = -1;
            }
            for (int i = 0; i < n && r.ok; ++i) {
                const std::string entryName = r.string();
                if (enchantments) enchantments_.push_back(entryName);
                // A biome's number is where it stands in this list: the chunk palettes name biomes by it.
                if (biomes) biomeIds_.push_back(biomeResolver_ ? biomeResolver_(entryName) : 0);
                // 26.3's set_time gives every world clock the server has; the day this world draws is the overworld clock's, found here by its name.
                if (clocks) {
                    if (entryName == "minecraft:overworld") overworldClock_ = i;
                    worldClockNames_.push_back(entryName);
                    if (netLogging()) falcon::log::line("net: the server's world clock %d is %s\n", i, entryName.c_str());
                }
                NbtTag data;
                const bool hasData = r.boolean();
                if (hasData) data = readNetworkNbt(r);
                if (paintings && r.ok) {
                    PaintingVariantInfo info;
                    info.asset = data.getString("asset_id");
                    info.width = static_cast<int>(data.getInt("width", 1));
                    info.height = static_cast<int>(data.getInt("height", 1));
                    paintingVariants_.push_back(info);
                }
            }
            break;
        }
        // remove_resource_pack (8, ClientboundResourcePackPopPacket): the server takes back the packs it sent — the one it names, or (naming none)
        // every one of them. They go off the stack; the files stay where they are.
        case 8: {
            ServerResourcePackPop pop;
            if (!readServerResourcePackPop(r, pop)) break;
            if (pop.all) {
                falcon::log::line("the server took back every resource pack it had sent\n");
                falcon::ServerPackStore::instance().clear();
                serverPackHashes_.clear();
                break;
            }
            const auto known = serverPackHashes_.find(pop.id);
            if (known != serverPackHashes_.end()) {
                falcon::log::line("the server took back the resource pack %s\n", known->second.c_str());
                falcon::ServerPackStore::instance().remove(known->second);
                serverPackHashes_.erase(known);
            }
            break;
        }
        // add_resource_pack (9, ClientboundResourcePackPushPacket): a pack the server wants the player to use. (The ids of the configuration
        // phase are the addPacket calls of ConfigurationProtocols, read from paper-26.3.jar; 10 is post_effects, not a pack.)
        case 9: addServerResourcePack(r, h); break;
        // select_known_packs (15, ClientboundSelectKnownPacks): the packs the server knows (its core pack and its data packs, as a namespace, an
        // id and a version each). The client answers with those it already has, and the server then leaves their registries out of
        // registry_data. Falcon's registries come from the game's data tables, not from a pack, so it has none of them: it answers with an
        // empty list, and the registries come in full, as before.
        case 15: {
            std::vector<KnownPack> offered;
            if (readKnownPacks(r, offered)) {
                knownPacks_ = std::move(offered);
                std::string names;
                for (const KnownPack& pack : knownPacks_) names += (names.empty() ? "" : ", ") + pack.nameSpace + ":" + pack.id + " " + pack.version;
                falcon::log::line("the server knows %zu pack(s): %s\n", knownPacks_.size(), names.c_str());
            } else {
                falcon::log::line("the packs the server knows could not be read\n");
            }
            Writer w;
            writeKnownPacks(w, {});
            connection_.send(7, w.data);
            break;
        }
        // code_of_conduct (20, ClientboundCodeOfConductPacket): the server wants consent before the player joins. There is no screen for it here.
        case 20: fail("the server asks for the code of conduct to be accepted: Falcon cannot show it yet", &h); break;
        default: {  // the rest of the phase (custom payloads, cookies, tags, features, links, dialogs, post effects ...) is not needed to stand in a world
            // Each kind of packet that comes and is not dealt with is written to the log once: it is how a handler that is missing is noticed, and
            // which numbers this phase really carries is then known from a player's own log rather than guessed at.
            static std::set<int> noted;
            if (noted.insert(p.id).second) falcon::log::line("the configuration phase sent a packet Falcon does not handle (number %d)\n", p.id);
            break;
        }
    }
}

// ClientboundResourcePackPushPacket (configuration 9, the add_resource_pack of older versions): a pack the server wants the player to use. The game answers ACCEPTED straight away, fetches the pack in the
// background and answers again when it is done (FAILED_DOWNLOAD, else DOWNLOADED and SUCCESSFULLY_LOADED); a required pack that cannot be had
// ends the connection with multiplayer.disconnect.missing_required_resource_pack.
void MultiplayerClient::addServerResourcePack(Reader& r, RemoteHandler& h) {
    ServerResourcePackPush push;
    if (!readServerResourcePackPush(r, push)) return;  // (not a resource pack: another packet of the configuration phase, or one that cannot be used)
    const std::string prompt = plainText(push.prompt);
    falcon::log::line("the server sends the resource pack %s (%s): %s\n", push.hash.c_str(), push.required ? "required" : "optional", push.url.c_str());
    if (!prompt.empty()) falcon::log::line("  and asks it to be shown with: %s\n", prompt.c_str());
    // The game asks the player on a screen of its own (Downloading resource pack: Enable/Disable). Falcon has no such screen: an optional pack is a
    // recommendation and a required one cannot be refused anyway, so both are taken, and the chat says which it is and what it is called.
    if (h.chat) {
        const std::string words = translatedKey(push.required ? "multiplayer.requiredTexturePrompt.line1" : "multiplayer.texturePrompt.line1",
                                                push.required ? "This server requires you to use the following resource pack. Downloading it now."
                                                              : "This server recommends that you use the following resource pack. Downloading it now.");
        StyledText line{TextSpan{words, 0xFFAAAAAAu, true}, TextSpan{" "}};
        StyledText shown = push.prompt;
        if (shown.empty()) shown.push_back(TextSpan{push.hash});
        line.insert(line.end(), shown.begin(), shown.end());
        h.chat(line, false);
    }
    sendResourcePackStatus(push.id, ResourcePackStatus::Accepted);

    falcon::ServerPackStore& store = falcon::ServerPackStore::instance();
    const std::filesystem::path directory = store.directory();
    if (directory.empty()) {  // (the pack repository tells the store where the game's folder is; it always has by the time a server is joined)
        falcon::log::line("there is no folder for the server's resource packs: the pack is not fetched\n");
        sendResourcePackStatus(push.id, ResourcePackStatus::FailedDownload);
        if (push.required) fail(translatedKey("multiplayer.requiredTexturePrompt.disconnect", kMissingPackWords), &h);
        return;
    }
    PendingServerPack pending;
    pending.id = push.id;
    pending.hash = push.hash;
    pending.required = push.required;
    pending.prompt = prompt;
    const std::uint64_t tag = ++nextServerPackTag_;
    pendingServerPacks_[tag] = std::move(pending);
    // The downloader looks at a file that is already there first: a pack whose SHA-1 is the one it has is not fetched again.
    serverPackDownloads_.request(tag, push.url, push.hash, directory / (push.hash + ".zip"));
}

// The packs that finished downloading since the last pump: the game puts them on the pack stack (through ServerPackStore, which the resource
// reloader watches) and the server is told what became of them.
void MultiplayerClient::collectServerPacks(RemoteHandler& h) {
    for (const ServerPackDownloader::Done& done : serverPackDownloads_.takeFinished()) {
        const auto found = pendingServerPacks_.find(done.tag);
        if (found == pendingServerPacks_.end()) continue;
        const PendingServerPack pending = found->second;
        pendingServerPacks_.erase(found);
        if (!done.ok) {
            falcon::log::line("the server's resource pack %s could not be downloaded: %s\n", pending.hash.c_str(), done.error.c_str());
            // The player is told in the chat (the game has a toast for this; there is none here).
            if (h.chat) {
                StyledText line{TextSpan{translatedKey("multiplayer.texturePrompt.failure.line1", "Server resource pack couldn't be applied"), 0xFFFF5555u, true}, TextSpan{" "}};
                line.push_back(TextSpan{pending.prompt.empty() ? pending.hash : pending.prompt});
                h.chat(line, false);
            }
            sendResourcePackStatus(pending.id, ResourcePackStatus::FailedDownload);
            if (pending.required) {
                fail(translatedKey("multiplayer.requiredTexturePrompt.disconnect", kMissingPackWords), &h);
                return;
            }
            continue;
        }
        // A resource pack is a zip with a pack.mcmeta in it; anything else cannot be put on (the game's answer to that is FAILED_RELOAD too).
        std::error_code ec;
        std::optional<std::string> mcmeta;
        if (const auto zip = ZipArchive::open(done.file)) mcmeta = zip->readText("pack.mcmeta");
        if (!mcmeta) {
            falcon::log::line("the server's resource pack %s is not a resource pack (no pack.mcmeta in the zip)\n", pending.hash.c_str());
            std::filesystem::remove(done.file, ec);
            sendResourcePackStatus(pending.id, ResourcePackStatus::FailedReload);
            if (pending.required) {
                fail(translatedKey("multiplayer.requiredTexturePrompt.disconnect", kMissingPackWords), &h);
                return;
            }
            continue;
        }
        // A pack written for another version is used anyway, as the game does (it is shown as incompatible and, when the server requires it,
        // there is no refusing it): only said in the log.
        if (PackRepository::checkFormat(*mcmeta) != PackCompatibility::Compatible) {
            falcon::log::line("the server's resource pack %s was made for another version of the game; it is used as it is\n", pending.hash.c_str());
        }
        ServerPack pack;
        pack.hash = pending.hash;
        pack.file = done.file;
        pack.required = pending.required;
        pack.prompt = pending.prompt;
        falcon::ServerPackStore::instance().add(std::move(pack));
        serverPackHashes_[pending.id] = pending.hash;
        falcon::log::line("the server's resource pack %s is %s (%ld bytes) and is loaded above the player's own\n", pending.hash.c_str(), done.reused ? "already here" : "downloaded", done.size);
        sendResourcePackStatus(pending.id, ResourcePackStatus::Downloaded);
        // The pack is on the stack now: the client's resource reloader loads it on its next frames, which is what this status means. A reload
        // that goes wrong is written to the log rather than reported (Falcon's reloader keeps the old resources and carries on).
        sendResourcePackStatus(pending.id, ResourcePackStatus::SuccessfullyLoaded);
    }
}

// ServerboundResourcePackPacket: the pack's id and what became of it. It exists in the configuration phase (6) and in the play phase (50), where 26.3 lets
// a server push a pack at any time.
void MultiplayerClient::sendResourcePackStatus(const Uuid& id, ResourcePackStatus status) {
    if (phase_ != Phase::Configuration && phase_ != Phase::Play) {
        falcon::log::line("the server is no longer waiting for an answer about a resource pack (status %d was not sent)\n", static_cast<int>(status));
        return;
    }
    Writer w;
    writeResourcePackStatus(w, id, status);
    connection_.send(phase_ == Phase::Play ? 50 : 6, w.data);
}

const TeamInfo* MultiplayerClient::teamOfPlayer(const std::string& name) const {
    if (memberIndexDirty_) {
        memberIndex_.clear();
        for (const auto& [teamName, team] : teams_) {
            for (const std::string& member : team.members) memberIndex_[member] = &team;
        }
        memberIndexDirty_ = false;
    }
    const auto it = memberIndex_.find(name);
    return it == memberIndex_.end() ? nullptr : it->second;
}

// PlayerTabOverlay.getPlayerInfos: the list order (higher first), spectators last, then by team name, then by name ignoring case; the first `limit`.
std::vector<TabEntry> MultiplayerClient::tabList(std::size_t limit) const {
    struct Key {
        const TabEntry* entry;
        int order;
        int spectator;
        std::string team;
        std::string name;
    };
    std::vector<Key> keys;
    keys.reserve(tab_.size());
    for (const auto& [id, entry] : tab_) {
        if (!entry.listed) continue;
        const TeamInfo* team = teamOfPlayer(entry.name);
        std::string lowered = entry.name;
        for (char& c : lowered) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        keys.push_back({&entry, entry.order, entry.gameMode == 3 ? 1 : 0, team != nullptr ? team->name : std::string(), std::move(lowered)});
    }
    const auto before = [](const Key& a, const Key& b) {
        if (a.order != b.order) return a.order > b.order;
        if (a.spectator != b.spectator) return a.spectator < b.spectator;
        if (a.team != b.team) return a.team < b.team;
        return a.name < b.name;
    };
    const std::size_t shown = std::min(limit, keys.size());
    std::partial_sort(keys.begin(), keys.begin() + static_cast<std::ptrdiff_t>(shown), keys.end(), before);
    std::vector<TabEntry> out;
    out.reserve(shown);
    for (std::size_t i = 0; i < shown; ++i) out.push_back(*keys[i].entry);
    return out;
}

const TabEntry* MultiplayerClient::tabEntry(const Uuid& id) const {
    const auto it = tab_.find(id);
    return it == tab_.end() ? nullptr : &it->second;
}

StyledText MultiplayerClient::decoratedName(const Uuid& id) const {
    const TabEntry* e = tabEntry(id);
    if (e == nullptr) return {};
    const TeamInfo* team = teamOfPlayer(e->name);
    StyledText base = e->display.empty() ? StyledText{TextSpan{e->name}} : e->display;
    if (team == nullptr) return base;
    StyledText out = team->prefix;
    for (TextSpan span : base) {
        if (!span.hasColor && team->color >= 0 && team->color < 16) {
            span.rgb = formattingColor(team->color);
            span.hasColor = true;
        }
        out.push_back(std::move(span));
    }
    out.insert(out.end(), team->suffix.begin(), team->suffix.end());
    return out;
}

StyledText MultiplayerClient::decoratedName(const std::string& name) const {
    const TeamInfo* team = teamOfPlayer(name);
    StyledText out;
    if (team == nullptr) {
        out.push_back(TextSpan{name});
        return out;
    }
    out = team->prefix;
    TextSpan span{name};
    if (team->color >= 0 && team->color < 16) {
        span.rgb = formattingColor(team->color);
        span.hasColor = true;
    }
    out.push_back(std::move(span));
    out.insert(out.end(), team->suffix.begin(), team->suffix.end());
    return out;
}

bool MultiplayerClient::nameTagVisible(const Uuid& id) const {
    const TabEntry* e = tabEntry(id);
    if (e == nullptr) return true;
    const TabEntry* self = tabEntry(selfId_);
    const TeamInfo* team = teamOfPlayer(e->name);
    const TeamInfo* own = self != nullptr ? teamOfPlayer(self->name) : nullptr;
    if (team == nullptr) return true;
    if (team->nameTagVisibility == "never") return false;
    if (team->nameTagVisibility == "hideForOwnTeam") return own != team;
    if (team->nameTagVisibility == "hideForOtherTeams") return own == team;
    return true;
}

void MultiplayerClient::clearWorld(RemoteHandler& h) {
    players_.clear();
    items_.clear();
    passengers_.clear();
    vehicle_ = -1;
    controlledEntity_ = -1;
    chunkBatchOpen_ = false;  // (a batch of the world that is gone is not answered again)
    serverChunkRadius_ = 0;
    if (h.newWorld) h.newWorld();
}

void MultiplayerClient::injectPlayPacket(int id, const Bytes& body, RemoteHandler& h) {
    phase_ = Phase::Play;
    Packet p;
    p.id = id;
    p.body = body;
    handlePlay(p, h);
}

void MultiplayerClient::tickPlayers() {
    for (auto& [id, item] : items_) {
        item.xo = item.x;
        item.yo = item.y;
        item.zo = item.z;
        ++item.age;
    }
    for (auto& [id, p] : players_) {
        if (id == controlledEntity_) continue;  // (its last place is kept by the one who moves it)
        p.yawO = p.yaw;
        p.pitchO = p.pitch;
        p.headYawO = p.headYaw;
        p.bodyYawO = p.bodyYaw;
        p.xo = p.x;
        p.yo = p.y;
        p.zo = p.z;
        const auto wrap = [](float degrees) {
            float d = std::fmod(degrees, 360.0f);
            if (d >= 180.0f) d -= 360.0f;
            if (d < -180.0f) d += 360.0f;
            return d;
        };
        if (p.lerpSteps > 0 && projectilePhysics_.count(p.type) == 0) {  // InterpolationHandler.interpolate: a step of what is left of the way to where the server has it
            const double part = 1.0 / static_cast<double>(p.lerpSteps);
            p.x += (p.sx - p.x) * part;
            p.y += (p.sy - p.y) * part;
            p.z += (p.sz - p.z) * part;
            p.yaw += wrap(p.syaw - p.yaw) * static_cast<float>(part);
            p.pitch += (p.spitch - p.pitch) * static_cast<float>(part);
            --p.lerpSteps;
        }
        if (p.headSteps > 0) {
            p.headYaw += wrap(p.sheadYaw - p.headYaw) / static_cast<float>(p.headSteps);
            --p.headSteps;
        }
        const double dx = p.x - p.xo, dy = p.y - p.yo, dz = p.z - p.zo;
        p.deltaXO = p.deltaX;
        p.deltaYO = p.deltaY;
        p.deltaZO = p.deltaZ;
        p.deltaX = dx;
        p.deltaY = dy;
        p.deltaZ = dz;
        const bool player = isPlayerEntity(p);
        p.usingTicks = (p.livingFlags & 1) != 0 ? p.usingTicks + 1 : 0;
        if (player) p.cloak.tick(p.x, p.y, p.z, dx, dz, p.onGround && (p.entityFlags & 0x80) == 0 && p.pose != 3);  // ClientAvatarState.tick: the cape
        // A swing takes six ticks
        p.swingO = p.swing;
        if (p.swinging) {
            if (++p.swingTicks >= 6) {
                p.swingTicks = 0;
                p.swinging = false;
            }
        } else {
            p.swingTicks = 0;
        }
        p.swing = static_cast<float>(p.swingTicks) / 6.0f;
        if (player) {  // The body turns toward the way it walks (backwards when the walk is more against the look than with it),
                       // at three tenths of the way a tick, and never more than 50 degrees from where they look; an arm swing turns it to the look
            float target = p.bodyYaw;
            if (static_cast<float>(dx * dx + dz * dz) > 0.0025000002f) {
                const float walk = static_cast<float>(std::atan2(dz, dx)) * 57.295776f - 90.0f;
                const float apart = std::abs(wrap(p.yaw) - walk);
                target = 95.0f < apart && apart < 265.0f ? walk - 180.0f : walk;
            }
            if (p.swing > 0.0f) target = p.yaw;
            p.bodyYaw += wrap(target - p.bodyYaw) * 0.3f;
            const float off = wrap(p.yaw - p.bodyYaw);
            if (std::abs(off) > 50.0f) p.bodyYaw += off - (off > 0.0f ? 1.0f : off < 0.0f ? -1.0f : 0.0f) * 50.0f;
            // Into the swimming pose and out of it at 0.09 a tick
            p.swimAmountO = p.swimAmount;
            p.swimAmount = p.pose == 3 ? std::min(1.0f, p.swimAmount + 0.09f) : std::max(0.0f, p.swimAmount - 0.09f);
            const bool gliding = (p.entityFlags & 0x80) != 0;
            p.fallFlyingTicks = gliding ? p.fallFlyingTicks + 1 : 0;
            // The wings go toward where they are held (folded, spread by the dive, or tucked in when crouching) by three tenths a tick
            p.elytraXO = p.elytraX;
            p.elytraYO = p.elytraY;
            p.elytraZO = p.elytraZ;
            float targetX = 0.2617994f, targetZ = -0.2617994f, targetY = 0.0f;
            if (gliding) {
                float spread = 1.0f;
                const double length = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (dy < 0.0 && length > 0.0) spread = 1.0f - static_cast<float>(std::pow(-dy / length, 1.5));
                targetX = spread * 0.34906584f + (1.0f - spread) * targetX;
                targetZ = spread * -1.5707964f + (1.0f - spread) * targetZ;
            } else if (p.sneaking) {
                targetX = 0.6981317f;
                targetZ = -0.7853982f;
                targetY = 0.08726646f;
            }
            p.elytraX += (targetX - p.elytraX) * 0.3f;
            p.elytraY += (targetY - p.elytraY) * 0.3f;
            p.elytraZ += (targetZ - p.elytraZ) * 0.3f;
        }
        if (p.hurtTime > 0) --p.hurtTime;
        if (p.dying) ++p.deathTime;
        // Creeper.tick: an ignited creeper's fuse runs up to thirty ticks; the swell is what CreeperRenderer draws and scales by
        p.oldSwell = p.swell;
        if (p.ignited) p.swellDir = 1;
        p.swell += p.swellDir;
        if (p.swell < 0) p.swell = 0;
        if (p.swell >= p.maxSwell) p.swell = p.maxSwell;
        // How far it walked this tick sets how hard the legs swing
        p.walkSpeedO = p.walkSpeed;
        p.walkSpeed += (std::min(static_cast<float>(std::sqrt(dx * dx + dz * dz)) * 4.0f, 1.0f) - p.walkSpeed) * 0.4f;
        p.walkPosition += p.walkSpeed;
    }
    // Entity.positionRider for what rides something (the server does not say where a passenger is; it follows its mount): a place on a boat, a minecart or a mount, from the table of
    // the game's passenger attachment points, less the rider's own 0.6, turned with the mount.
    for (auto& [id, p] : players_) p.vehicle = -1;
    for (const auto& [vehicleId, riders] : passengers_) {
        const auto mount = players_.find(vehicleId);
        if (mount == players_.end()) continue;
        const RemotePlayer& v = mount->second;
        const std::string* typeName = mobName(v.type);
        const std::string name = typeName != nullptr ? *typeName : std::string();
        const auto ends = [&name](const char* tail) {
            const std::string t = tail;
            return name.size() >= t.size() && name.compare(name.size() - t.size(), t.size(), t) == 0;
        };
        const bool boat = ends("_boat") || ends("_raft"), raft = ends("_raft");
        const MountSeat* table = nullptr;
        for (const MountSeat& s : kMountSeats) {
            if (name == s.type) table = &s;
        }
        for (std::size_t i = 0; i < riders.size(); ++i) {
            const auto found = players_.find(riders[i]);
            if (found == players_.end() || riders[i] == controlledEntity_) continue;
            RemotePlayer& rider = found->second;
            double sx = v.x, sy = v.y, sz = v.z;
            if (boat) {
                BoatBody body;
                body.x = v.x;
                body.y = v.y;
                body.z = v.z;
                body.yaw = v.yaw;
                const std::array<double, 3> at = body.seat(raft, static_cast<int>(i), static_cast<int>(riders.size()));
                sx = at[0];
                sy = at[1];
                sz = at[2];
            } else {
                float ax = 0.0f, ay = 0.5f, az = 0.0f;  // (a mount that is not in the table: about at its middle)
                if (table != nullptr) {
                    const int slot = std::min(static_cast<int>(i), std::max(0, table->riders - 1));
                    ax = table->seat[slot][0];
                    ay = table->seat[slot][1];
                    az = table->seat[slot][2];
                }
                const double angle = static_cast<double>(-v.yaw * 0.017453292f);  // Vec3.yRot
                sx = v.x + ax * std::cos(angle) + az * std::sin(angle);
                sy = v.y + ay - 0.6;
                sz = v.z + az * std::cos(angle) - ax * std::sin(angle);
            }
            rider.x = rider.sx = sx;
            rider.y = rider.sy = sy;
            rider.z = rider.sz = sz;
            rider.lerpSteps = 0;
            rider.vehicle = vehicleId;
            rider.seatIndex = static_cast<int>(i);
        }
    }
    for (auto& [id, e] : players_) {  // what flies goes by its velocity (Projectile.tick without the world: no collisions, the server corrects the place)
        const auto physics = projectilePhysics_.find(e.type);
        if (physics == projectilePhysics_.end()) continue;
        if (e.vx == 0.0 && e.vy == 0.0 && e.vz == 0.0) continue;
        e.x += e.vx;
        e.y += e.vy;
        e.z += e.vz;
        e.vx *= static_cast<double>(physics->second.second);
        e.vy = e.vy * static_cast<double>(physics->second.second) - static_cast<double>(physics->second.first);
        e.vz *= static_cast<double>(physics->second.second);
        const double horizontal = std::sqrt(e.vx * e.vx + e.vz * e.vz);  // it points the way it goes
        e.yaw = static_cast<float>(std::atan2(e.vx, e.vz) * 57.29577951308232);
        e.pitch = static_cast<float>(std::atan2(e.vy, horizontal) * 57.29577951308232);
    }
}

void MultiplayerClient::handlePlay(const Packet& p, RemoteHandler& h) {
    static const bool logPackets = std::getenv("FALCON_PACKET_LOG") != nullptr;  // (a test aid: which packets a server sends, and how big)
    if (logPackets) falcon::log::line("packet %d, %zu bytes\n", p.id, p.body.size());
    Reader r(p.body);
    switch (p.id) {
        case 50: {  // login: our entity and the world we are in. A login after the first (a proxy that moves the player to another server) is a new world.
            selfEntity_ = r.i32();
            r.boolean();  // hardcore
            const int levels = r.varint();
            for (int i = 0; i < levels && r.ok && i < 1024; ++i) (void)r.string();
            r.varint();   // the most players
            r.varint();   // the chunk radius
            r.varint();   // the simulation distance
            r.boolean();
            r.boolean();
            r.boolean();
            r.varint();   // the dimension type
            const std::string dimension = r.string();
            if (r.ok) dimension_ = dimension;
            if (!joinStage_.waiting.empty()) {  // (the first login of this connection: the join is over, and the level's own loading screen takes it from here)
                falcon::log::line("join: in the world %s as entity %d, %.2f s after the handshake\n", dimension.c_str(), selfEntity_,
                                  std::chrono::duration<double>(std::chrono::steady_clock::now() - joinStarted_).count());
                joinStage_ = JoinStage{};
            }
            clearWorld(h);
            // ServerboundClientInformationPacket again, now that the player is in the world: the configuration phase's copy is what
            // a server keeps for the player it is about to create, and this one is what tells it the client's view distance for the
            // world it is in (it is what the client's own option is; the server sizes the chunks it streams from it).
            sendClientInformation(14);  // (the play phase's number of ServerboundClientInformationPacket; the configuration phase's is 0)
            break;
        }
        case 84: {  // respawn: into another dimension is another world (the game then makes a new level); in the same one (after a death) it is not
            r.varint();
            const std::string dimension = r.string();
            if (r.ok && dimension != dimension_) {
                dimension_ = dimension;
                clearWorld(h);
            }
            break;
        }
        case 32: fail("disconnected: " + plainText(readComponent(r)), &h); break;
        case 120: {  // start_configuration: back to the configuration phase
            connection_.send(16, {});  // configuration_acknowledged
            phase_ = Phase::Configuration;
            clearWorld(h);
            break;
        }
        case 45: {  // keep_alive
            Writer w;
            w.i64(r.i64());
            connection_.send(28, w.data);
            break;
        }
        case 62: {  // ping
            Writer w;
            w.i32(r.i32());
            connection_.send(45, w.data);
            break;
        }
        case 73: {  // player_position: the server puts the player somewhere
            const int id = r.varint();
            PositionMoveRotation m = readPositionMoveRotation(r);
            const int relative = r.i32();
            if (!r.ok) break;
            if (h.teleport) h.teleport(m.x, m.y, m.z, m.dx, m.dy, m.dz, m.yaw, m.pitch, relative);
            // accept_teleportation: since 26.x it says where the player is now (the server compares it with what it asked for).
            const MoveState now = h.self ? h.self() : MoveState{m.x, m.y, m.z, m.yaw, m.pitch, false, false};
            Writer ack;
            ack.varint(id);
            ack.f64(now.x);
            ack.f64(now.y);
            ack.f64(now.z);
            ack.f32(now.yaw);
            ack.f32(now.pitch);
            connection_.send(0, ack.data);
            last_ = now;
            haveLast_ = true;
            positionReminder_ = 0;
            break;
        }
        case 74: {  // player_rotation: the server turns the player (a teleport that only changes the angles, a forced look)
            const float yaw = r.f32();
            const bool relativeY = r.boolean();
            const float pitch = r.f32();
            const bool relativeX = r.boolean();
            if (!r.ok) break;
            // PositionMoveRotation.calculateAbsolute adds an angle to the player's own; the pitch is then clamped.
            const MoveState now = h.self ? h.self() : MoveState{};
            const float y = relativeY ? now.yaw + yaw : yaw;
            const float x = std::clamp(relativeX ? now.pitch + pitch : pitch, -90.0f, 90.0f);
            if (h.rotate) h.rotate(y, x);
            sendRotation(y, x, false, false);  // (the handler sends the same move packet back, as the game does)
            break;
        }
        // chunk_batch_start and chunk_batch_finished bracket a batch of level_chunk_with_light packets, and a server that sends them sends no
        // batch after a finished one until the client answers it (serverbound chunk_batch_received): a client that never answers gets one
        // batch and then silence, which is one chunk (or none) and a loading screen that never ends. (Paper 26.3 does not batch: its chunk
        // sender writes chunks straight out, so on that server this handshake is never seen - it is the vanilla one it is for.) The answer
        // says how many chunks a tick are welcome; the game works that out from the batch it has just taken (ChunkBatchSizeCalculator).
        case 12: {
            batchStarted_ = batchWatchdog_ = std::chrono::steady_clock::now();
            chunkBatchOpen_ = true;
            break;
        }
        case 21: answerCookieRequest(r, 21); break;  // cookie_request (the play protocol's 21): answered, or the server waits for it before it goes on
        case 122: storeCookie(r); break;             // store_cookie (the play protocol's 122): kept for a later cookie_request
        case 11: {  // chunk_batch_finished: the batch is over, so say how many chunks a tick are welcome
            const int count = r.varint();
            if (!r.ok) break;
            answerChunkBatch(count, true);
            break;
        }
        case 97: {  // set_chunk_cache_radius: how far round the player the chunks this server sends reach (it sizes its own view distance,
                    // not the client's option), so the loading screen must not wait for the chunks beyond it
            const int radius = r.varint();
            if (r.ok && radius >= 0) serverChunkRadius_ = std::min(radius, 128);
            if (netLogging()) falcon::log::line("net: the server keeps %d chunks round the player\n", serverChunkRadius_);
            break;
        }
        case 46: {  // level_chunk_with_light
            const int cx = r.i32(), cz = r.i32();
            std::string error;
            if (auto chunk = decodeChunk(r, static_cast<int>(registry_.stateCount()), &biomeIds_, error)) {
                // What is left is the block entities (not followed yet) and then the light. The light is the server's own - the light of every block it has changed, of
                // torches and lava and of what the other players have built - so it is not worked out again here.
                const std::size_t afterSections = r.left();
                const bool noBlockEntities = skipBlockEntities(r);
                const std::size_t afterBlockEntities = r.left();
                ChunkLightPatch patch;
                const bool haveLight = noBlockEntities && readLight(r, patch);
                if (haveLight) {
                    auto light = std::make_shared<ChunkLight>();
                    patch.applyTo(*light);
                    chunk->light = std::move(light);
                }
                const bool lit = chunk->light != nullptr;
                if (h.chunk) h.chunk({cx, cz}, std::move(chunk));
                if (!lit) {  // (a packet whose light does not read: the chunk is lit here instead, so the world still shows, and the log says where it went wrong)
                    falcon::log::line("chunk %d, %d came without the light the server sent, so it is lit here instead (%zu bytes after the sections, %zu after the block entities, "
                                      "readable %d)\n", cx, cz, afterSections, afterBlockEntities, r.ok ? 1 : 0);
                }
                if (netLogging()) falcon::log::line("net: chunk %d, %d arrived\n", cx, cz);
            } else {
                falcon::log::line("chunk %d, %d: %s\n", cx, cz, error.c_str());
            }
            break;
        }
        case 49: {  // light_update: the light of the sections a block was placed in or broken out of, so it is the server's light and not one worked out again
            const ChunkPos pos{r.varint(), r.varint()};
            ChunkLightPatch patch;
            if (readLight(r, patch) && !patch.empty() && h.light) h.light(pos, patch);
            break;
        }
        case 38: {  // forget_level_chunk
            const std::int64_t v = r.i64();
            if (h.forget) h.forget({static_cast<int>(static_cast<std::int32_t>(v & 0xFFFFFFFF)), static_cast<int>(static_cast<std::int32_t>(v >> 32))});
            break;
        }
        case 8: {  // block_update
            int x, y, z;
            unpackBlockPos(r.i64(), x, y, z);
            const int state = r.varint();
            if (r.ok && h.block) h.block(x, y, z, static_cast<Block>(state));
            break;
        }
        case 86: {  // section_blocks_update
            const std::int64_t section = r.i64();
            const int sx = static_cast<int>(section >> 42), sy = static_cast<int>(section << 44 >> 44), sz = static_cast<int>(section << 22 >> 42);
            const int n = r.varint();
            for (int i = 0; i < n && r.ok; ++i) {
                const std::int64_t entry = r.varlong();
                const int state = static_cast<int>(entry >> 12);
                const int lx = static_cast<int>((entry >> 8) & 15), lz = static_cast<int>((entry >> 4) & 15), ly = static_cast<int>(entry & 15);
                if (h.block) h.block(sx * 16 + lx, sy * 16 + ly, sz * 16 + lz, static_cast<Block>(state));
            }
            break;
        }
        case 4: break;  // block_changed_ack
        case 16: {      // commands: the command tree (only to know which arguments are messages)
            if (!commands_.read(r)) falcon::log::line("the server's command tree could not be read: commands with messages go unsigned\n");
            break;
        }
        case 18: {      // container_set_content: only the player's own inventory (container 0) is followed
            const int container = r.varint();
            containerStates_[container] = r.varint();
            const int n = r.varint();
            bool known = true;
            std::vector<ItemStack> items;
            for (int i = 0; i < n && r.ok && known; ++i) {
                const ItemStack stack = readItemStack(r, componentIds_, known);
                if (container == 0) {
                    const int slot = inventorySlotOfMenu(i);
                    if (slot >= 0 && h.inventorySlot) h.inventorySlot(slot, stack, false);
                } else {
                    items.push_back(stack);
                }
            }
            if (container != 0 && r.ok && h.containerContent) {
                ItemStack carried;
                if (known) carried = readItemStack(r, componentIds_, known);
                h.containerContent(container, items, carried);
            }
            break;
        }
        case 20: {  // container_set_slot
            const int container = r.varint();
            containerStates_[container] = r.varint();
            const int menuSlot = r.i16();
            bool known = true;
            const ItemStack stack = readItemStack(r, componentIds_, known);
            const int slot = inventorySlotOfMenu(menuSlot);
            if (r.ok && container == 0 && slot >= 0 && h.inventorySlot) h.inventorySlot(slot, stack, true);
            if (r.ok && container > 0 && h.containerSlot) h.containerSlot(container, menuSlot, stack);
            break;
        }
        case 110: {  // set_player_inventory
            const int slot = r.varint();
            bool known = true;
            const ItemStack stack = readItemStack(r, componentIds_, known);
            if (r.ok && slot >= 0 && slot <= 40 && h.inventorySlot) h.inventorySlot(slot, stack, false);
            break;
        }
        case 107: {  // set_held_slot
            const int slot = r.varint();
            if (r.ok && slot >= 0 && slot < 9 && h.heldSlot) h.heldSlot(slot);
            break;
        }
        case 119: {  // sound: an event at a place (the position is in eighths of a block)
            const int holder = r.varint();
            std::string name;
            if (holder == 0) {  // a sound that is not in the registry: written out
                name = r.string();
                if (r.boolean()) r.f32();
                if (name.compare(0, 10, "minecraft:") == 0) name.erase(0, 10);
            } else if (static_cast<std::size_t>(holder - 1) < soundNames_.size()) {
                name = soundNames_[static_cast<std::size_t>(holder - 1)];
            }
            const int source = r.varint();
            const double x = r.i32() / 8.0, y = r.i32() / 8.0, z = r.i32() / 8.0;
            const float volume = r.f32(), pitch = r.f32();
            r.i64();  // the seed
            if (r.ok && !name.empty() && h.sound) h.sound(name, source, x, y, z, volume, pitch);
            break;
        }
        case 47: {  // level_event
            const int type = r.i32();
            int x, y, z;
            unpackBlockPos(r.i64(), x, y, z);
            const int data = r.i32();
            if (r.ok && h.levelEvent) h.levelEvent(type, x, y, z, data);
            break;
        }
        case 60: {  // open_screen: a chest, a furnace ...: the id of the container, the number of its menu type, its title
            const int container = r.varint();
            const int type = r.varint();
            const StyledText title = readComponent(r);
            if (!r.ok) break;
            if (h.openContainer) h.openContainer(container, type, title);
            else sendContainerClose(container);
            break;
        }
        case 53: {  // merchant_offers: what a villager trades (the offers, its level and experience)
            TradeOffers offers;
            offers.containerId = r.varint();
            const int n = r.varint();
            bool whole = r.ok && n >= 0 && n < 4096;
            for (int i = 0; i < n && whole && r.ok; ++i) {
                TradeOffer offer;
                if (readTradeOffer(r, componentIds_, offer)) offers.offers.push_back(offer);
                else whole = false;  // one that cannot be read: the rest cannot be told apart, the ones before it are shown
            }
            if (whole && r.ok) {
                offers.level = r.varint();
                offers.xp = r.varint();
                offers.showProgress = r.boolean();
                offers.canRestock = r.boolean();
            }
            if (h.merchantOffers) h.merchantOffers(offers);
            break;
        }
        case 17: {  // container_close: the server closes what it opened
            const int container = r.varint();
            if (r.ok && container > 0 && h.containerClose) h.containerClose(container);
            break;
        }
        case 19: {  // container_set_data: a number a menu shows (a furnace's fire and progress)
            const int container = r.varint();
            const int index = r.i16();
            const int value = r.i16();
            if (r.ok && container > 0 && h.containerData) h.containerData(container, index, value);
            break;
        }
        case 98: {  // set_cursor_item: what the server says the cursor holds
            bool known = true;
            const ItemStack stack = readItemStack(r, componentIds_, known);
            if (r.ok && h.cursor) h.cursor(stack);
            break;
        }
        case 101: {  // set_entity_data: entries of (index, kind of value, value) up to 0xFF. What is kept: the flags and the pose of an entity (a player sneaks, glides, swims), what a living
                     // one is doing (using an item), a player's skin parts and main arm, an armor stand's flags and poses, an item frame's rotation, the stack of an item or a frame
            const int entity = r.varint();
            const auto found = players_.find(entity);
            RemotePlayer* who = found != players_.end() ? &found->second : nullptr;
            const std::string* mobType = who != nullptr ? mobName(who->type) : nullptr;
            const bool creeper = mobType != nullptr && *mobType == "creeper";
            while (r.ok) {
                const int index = r.u8();
                if (index == 0xFF || !r.ok) break;
                const int serializer = r.varint();
                if (who != nullptr && who->textDisplay) {  // Display and TextDisplay: the transform, the text and how it is drawn
                    if (serializer == 1 && index == 8) {  // Display.posRotInterpolationDuration: the ticks a move of it is spread over
                        const int value = r.varint();
                        if (r.ok) who->displayPosRotDuration = value;
                        continue;
                    }
                    if (serializer == 1 && index == 10) {  // Display transformation interpolation duration (the ease is not replayed here)
                        r.varint();
                        continue;
                    }
                    if (serializer == 5 && index == 23) {
                        who->displayText = readComponent(r);
                        continue;
                    }
                    if (serializer == 1 && (index == 24 || index == 25)) {
                        const int value = r.varint();
                        if (r.ok) (index == 24 ? who->displayLineWidth : who->displayBackground) = value;
                        continue;
                    }
                    if (serializer == 0 && (index == 26 || index == 27)) {
                        const int value = r.u8();
                        if (r.ok) (index == 26 ? who->displayOpacity : who->displayFlags) = value;
                        continue;
                    }
                    if (serializer == 39 && (index == 11 || index == 12)) {
                        const float x = r.f32(), y = r.f32(), z = r.f32();
                        if (r.ok) (index == 11 ? who->dispTranslation : who->dispScale) = {x, y, z};
                        continue;
                    }
                    if (serializer == 40 && (index == 13 || index == 14)) {  // Display right_rotation (13) and left_rotation (14)
                        const float x = r.f32(), y = r.f32(), z = r.f32(), w = r.f32();
                        if (r.ok) (index == 13 ? who->dispRightRotation : who->dispLeftRotation) = {x, y, z, w};
                        continue;
                    }
                    if (serializer == 0 && index == 15) {  // Display billboard constraints
                        const int value = r.u8();
                        if (r.ok) who->dispBillboard = std::clamp(value, 0, 3);
                        continue;
                    }
                    if (serializer == 1 && index == 16) {  // Display brightness override
                        const int value = r.varint();
                        if (r.ok) who->dispBrightness = value;
                        continue;
                    }
                    if (serializer == 3 && index == 17) {  // Display view_range
                        const float value = r.f32();
                        if (r.ok) who->dispViewRange = value;
                        continue;
                    }
                }
                if (serializer == 0) {  // a byte
                    const int value = r.u8();
                    if (!r.ok) break;
                    if (index == 0) {
                        if (who != nullptr) {
                            who->entityFlags = value;
                            who->sneaking = (value & 2) != 0 || who->pose == 5;
                        }
                        if (entity == selfEntity_ && h.selfFlags) h.selfFlags(value);
                    } else if (index == 8 && who != nullptr) {
                        who->livingFlags = value;
                    } else if (index == 15 && who != nullptr) {  // the flags of a mob, or an armor stand's: small, has arms, no base plate, marker
                        who->mobFlags = value;
                        if (mobType != nullptr && *mobType == "armor_stand") who->standFlags = value;
                    } else if (index == 16 && who != nullptr && isPlayerEntity(*who)) {
                        who->skinParts = value;
                    } else if (index == 18 && who != nullptr) {  // a sheep's dye, or a tamed animal's flags (4: tame, 8: sitting)
                        if (mobType != nullptr && *mobType == "sheep") who->sheepWool = value & 15;
                        else who->tamableFlags = value;
                    }
                } else if (serializer == 8) {  // a boolean (the baby flag of an animal or zombie, a creeper's powered and ignited flags)
                    const bool value = r.boolean();
                    if (!r.ok) break;
                    if (who != nullptr) {
                        if (index == 16) who->baby = value;  // (AgeableMob.DATA_BABY_ID; Zombie and Piglin keep theirs at the same index)
                        else if (index == 17 && creeper) who->powered = value;
                        else if (index == 18 && creeper) who->ignited = value;
                    }
                } else if (serializer == 1 && index == 16 && creeper && who != nullptr) {  // Creeper.DATA_SWELL_DIR
                    const int dir = r.varint();
                    if (r.ok) who->swellDir = dir;
                } else if (serializer == 20) {  // the pose
                    const int pose = r.varint();
                    if (who != nullptr && r.ok && index == 6) {
                        who->pose = pose;
                        who->sneaking = (who->entityFlags & 2) != 0 || pose == 5;
                    }
                } else if (serializer == 11 && index == 14) {  // the position of the bed a living thing sleeps in (optional)
                    const bool present = r.boolean();
                    int bx = 0, by = 0, bz = 0;
                    if (present) unpackBlockPos(r.i64(), bx, by, bz);
                    if (who != nullptr && r.ok) {
                        who->hasSleepPos = present;
                        who->sleepX = bx;
                        who->sleepY = by;
                        who->sleepZ = bz;
                    }
                } else if (serializer == 42) {  // the main arm: 0 is the left
                    const int arm = r.varint();
                    if (who != nullptr && r.ok && index == 15) who->mainArmLeft = arm == 0;
                } else if (serializer == 1 && index == 9) {  // an item frame's rotation
                    const int rotation = r.varint();
                    if (who != nullptr && r.ok) who->frameRotation = rotation;
                } else if (serializer == 9 && index >= 16 && index <= 21) {  // the pose of a part of an armor stand: three angles in degrees
                    const float x = r.f32(), y = r.f32(), z = r.f32();
                    if (who != nullptr && r.ok) who->standPose[static_cast<std::size_t>(index - 16)] = {x, y, z};
                } else if (serializer == 34) {  // a painting's variant: a holder of the registry (its number plus one; 0 would be the data written out, which is not read)
                    const int holder = r.varint();
                    if (who != nullptr && r.ok && holder > 0) who->variant = holder - 1;
                } else if (serializer == 7) {  // an item stack (the item of an item entity is entry 8)
                    bool known = true;
                    const ItemStack stack = readItemStack(r, componentIds_, known);
                    if (const auto item = items_.find(entity); item != items_.end() && index == 8 && r.ok) item->second.stack = stack;
                    if (who != nullptr && index == 8 && r.ok) who->stack = stack;  // (an item frame's)
                    if (!known) break;
                } else if (!skipDataValue(serializer, r)) {
                    break;  // a kind of value whose layout is not known here: the rest of the entries cannot be told apart
                }
            }
            break;
        }
        case 124: {     // system_chat
            const StyledText text = readComponent(r);
            const bool overlay = r.boolean();
            if (h.chat) h.chat(text, overlay);
            break;
        }
        case 33: {  // disguised_chat: the message and who it is from
            const StyledText text = readComponent(r);
            if (h.chat) h.chat(text, false);
            break;
        }
        // player_chat: who said what. ClientboundPlayerChatPacket in 26.3 is (globalIndex, sender, index, signature, body, unsignedContent, filterMask,
        // chatType); the last two are past what is read here. The signature parts are skipped: a plugin's rewritten text, when there is one, is what is shown.
        case 66: {
            r.varint();  // globalIndex: the count of chat messages since joining, which the game checks in order
            const Uuid sender = r.uuid();
            r.varint();  // index: where this message sits in its sender's chain (the signature covers that position)
            if (r.boolean()) {  // a signed message: it counts as seen, and the server hears of it in the next message or, after sixty-four, on its own (ServerboundChatAckPacket)
                MessageSignature signature{};
                for (std::uint8_t& b : signature) b = static_cast<std::uint8_t>(r.u8());
                if (r.ok && lastSeen_.addPending(signature) && lastSeen_.offset() > LastSeenTracker::kReportAfter) {
                    Writer ack;
                    ack.varint(lastSeen_.takeOffset());
                    connection_.send(6, ack.data);
                }
            }
            // SignedMessageBody.Packed: the text, when it was said, the salt, and one packed signature for each message seen since
            const std::string content = r.string();
            r.i64();  // the time it was sent (epoch milliseconds)
            r.i64();  // the salt
            const int seen = r.varint();
            for (int i = 0; i < seen && r.ok; ++i) {
                if (r.varint() == -1) r.skip(256);  // (id -1: the whole signature follows instead of a number in the cache)
            }
            StyledText line;
            if (r.boolean() && r.ok) {  // unsignedContent: the server rewrote the message (a plugin's chat format); that is the line
                line = readComponent(r);
            } else {
                const TabEntry* who = tabEntry(sender);
                line.push_back(TextSpan{"<"});
                for (TextSpan& span : decoratedName(sender)) line.push_back(std::move(span));
                if (who == nullptr) {  // (the server has not listed them: our own name is the one we know)
                    const bool self = sender == selfId_;
                    line.push_back(TextSpan{self ? username_ : std::string("?")});
                }
                line.push_back(TextSpan{"> " + content});
            }
            if (r.ok && h.chat) h.chat(line, false);
            break;
        }
        case 106: {  // set_health
            const float health = r.f32();
            const int food = r.varint();
            const float saturation = r.f32();
            if (r.ok && h.health) h.health(health, food, saturation);
            break;
        }
        case 105: {  // set_experience
            const float progress = r.f32();
            const int level = r.varint();
            if (r.ok && h.experience) h.experience(progress, level);
            break;
        }
        case 39: {  // game_event: 3 changes the game mode, 1 and 2 start and stop the rain, 7 and 8 give how hard it rains and thunders
            const int event = r.u8();
            const float value = r.f32();
            if (event == 3 && h.gameMode) h.gameMode(static_cast<int>(value));
            // (a client keeps the rain levels itself and eases them; the values of 7 and 8 are the server's own, so they go straight in)
            if ((event == 1 || event == 2 || event == 7 || event == 8) && h.weatherEvent && r.ok) h.weatherEvent(event, value);
            break;
        }
        // ClientboundSetTimePacket: 26.3's world clocks. The packet carries the game time and, for every clock the server has, its own count: the map of
        // ClockNetworkState (a long, how far the clock has run, the part of a tick since, and the rate it runs at). The day this world draws is the
        // overworld clock's; a clock is named by its plain number in the registry (WorldClock.STREAM_CODEC is ByteBufCodecs.holderRegistry, which writes
        // the id as it stands -- no inline form and no +1, unlike the sound events). A packet with no clocks at all is the server saying nothing about the
        // time: the day is then where the last one put it, advanced by the rate that packet gave.
        case 115: {
            const long long gameTime = r.i64();
            const int clocks = r.varint();
            bool delivered = false;
            for (int i = 0; i < clocks && r.ok; ++i) {
                const int clock = r.varint();
                const long long ticks = r.varlong();
                r.f32();  // the part of a tick the clock is into
                const float rate = r.f32();
                const bool wanted = overworldClock_ >= 0 ? clock == overworldClock_ : clock == 0;
                if (netLogging()) falcon::log::line("net: set_time: clock %d of %d, day time %lld, rate %.2f%s\n", clock, clocks, ticks, static_cast<double>(rate),
                                                   wanted ? " (the overworld's)" : "");
                if (wanted && !delivered) {
                    if (h.time) h.time(gameTime, ticks, rate);
                    delivered = true;
                }
            }
            break;
        }
        // ClientboundUpdateMobEffectPacket: one effect of an entity (the number of the effect in the registry, its amplifier, how long it lasts, and the
        // flags byte: 1 ambient, 2 shows particles, 4 shows its icon). On a server the effects are the server's, so they come in here rather than from a
        // bottle or a beacon. (MobEffect.STREAM_CODEC is ByteBufCodecs.holderRegistry: the effect's plain id, unlike the sound events.)
        case 135: {
            const int entity = r.varint();
            const int effect = r.varint();
            if (entity != selfEntity_ && entity != -1) break;  // (only the player's own are shown)
            const int amplifier = r.varint();
            const int duration = r.varint();
            const int flags = r.u8();
            if (!r.ok) break;
            const std::size_t index = static_cast<std::size_t>(effect);
            if (netLogging()) falcon::log::line("net: update_mob_effect of entity %d (the player is %d): effect %d, amplifier %d, %d ticks, flags %d\n", entity, selfEntity_,
                                               effect, amplifier, duration, flags);
            if (index >= effectNames_.size() || h.effect == nullptr) break;
            h.effect(effectNames_[index], duration, amplifier, (flags & 1) != 0, (flags & 4) != 0);
            break;
        }
        case 79: {  // remove_mob_effect: the effect of an entity runs out or is taken away
            const int entity = r.varint();
            const int effect = r.varint();
            if (!r.ok || entity != selfEntity_) break;
            const std::size_t index = static_cast<std::size_t>(effect);
            if (index < effectNames_.size() && h.removeEffect) h.removeEffect(effectNames_[index]);
            break;
        }
        // ClientboundLevelParticlesPacket: a burst at a place. The type (its number in the registry, and whatever data the type carries), two flags of the
        // game's particle limiter and its "always show", the place, the box it is spread over, how fast each particle may go per axis, how many, and the
        // way the game scatters them (DEFAULT, ALTERNATIVE, ALTERNATIVE_WITH_SPEED).
        case 48: {
            const int type = r.varint();
            const auto kind = particleKinds_.find(type);
            const bool readable = skipParticleData(kind == particleKinds_.end() ? ParticleData::None : kind->second, r, componentIds_);
            const bool overrideLimiter = r.boolean();
            const bool alwaysShow = r.boolean();
            const double x = r.f64(), y = r.f64(), z = r.f64();
            const double sx = r.f32(), sy = r.f32(), sz = r.f32();
            const double vx = r.f32(), vy = r.f32(), vz = r.f32();
            const int count = r.varint();
            const int randomization = r.varint();  // 0 DEFAULT, 1 ALTERNATIVE, 2 ALTERNATIVE_WITH_SPEED
            const auto name = particleNames_.find(type);
            if (readable && r.ok && name != particleNames_.end() && h.particles) {
                h.particles(name->second, x, y, z, sx, sy, sz, vx, vy, vz, count, randomization, overrideLimiter, alwaysShow);
            }
            break;
        }
        // ClientboundCommandSuggestionsPacket: the number of the question, the range of the command text being replaced (in the text after the slash), and
        // the suggestions: a text each, with an optional tooltip (a component) that the game shows beside it.
        case 15: {
            const int id = r.varint();
            const int start = r.varint();
            const int length = r.varint();
            const int count = r.varint();
            if (count < 0 || count > 4096) break;
            std::vector<std::string> suggestions;
            suggestions.reserve(static_cast<std::size_t>(count));
            for (int i = 0; i < count && r.ok; ++i) {
                suggestions.push_back(r.string());
                if (r.boolean()) (void)readNetworkNbt(r);  // the tooltip
            }
            if (r.ok && h.commandSuggestions) h.commandSuggestions(id, start, length, suggestions);
            break;
        }
        // ClientboundSoundEntityPacket: a sound at wherever an entity is (its feet, as the game takes the position before the packet is read).
        case 118: {
            const int holder = r.varint();
            std::string name;
            if (holder == 0) {
                name = r.string();
                if (r.boolean()) r.f32();
                if (name.compare(0, 10, "minecraft:") == 0) name.erase(0, 10);
            } else if (static_cast<std::size_t>(holder - 1) < soundNames_.size()) {
                name = soundNames_[static_cast<std::size_t>(holder - 1)];
            }
            const int source = r.varint();
            const int entity = r.varint();
            const float volume = r.f32(), pitch = r.f32();
            r.i64();  // the seed
            double x = 0.0, y = 0.0, z = 0.0;
            bool known = false;
            if (const auto it = players_.find(entity); it != players_.end()) {
                x = it->second.x;
                y = it->second.y;
                z = it->second.z;
                known = true;
            } else if (const auto item = items_.find(entity); item != items_.end()) {
                x = item->second.x;
                y = item->second.y;
                z = item->second.z;
                known = true;
            }
            if (r.ok && known && !name.empty() && h.sound) h.sound(name, source, x, y, z, volume, pitch);
            break;
        }
        // A server's resource packs, in the play phase (26.3 lets a server push and take back a pack at any time, not only while a client is joining).
        case 82: addServerResourcePack(r, h); break;  // resource_pack_push (ClientboundResourcePackPushPacket, the play phase's number)
        case 81: {  // resource_pack_pop (ClientboundResourcePackPopPacket): the one it names, or with none every pack the server sent
            ServerResourcePackPop pop;
            if (!readServerResourcePackPop(r, pop)) break;
            if (pop.all) {
                falcon::log::line("the server took back every resource pack it had sent\n");
                falcon::ServerPackStore::instance().clear();
                serverPackHashes_.clear();
                break;
            }
            const auto known = serverPackHashes_.find(pop.id);
            if (known != serverPackHashes_.end()) {
                falcon::log::line("the server took back the resource pack %s\n", known->second.c_str());
                falcon::ServerPackStore::instance().remove(known->second);
                serverPackHashes_.erase(known);
            }
            break;
        }
        case 65: {  // player_abilities
            const int flags = r.u8();
            if (h.abilities) h.abilities((flags & 2) != 0, (flags & 4) != 0, (flags & 8) != 0, (flags & 1) != 0);
            break;
        }
        case 71: {  // player_info_update
            const int actions = r.u8();
            const int n = r.varint();
            for (int i = 0; i < n && r.ok; ++i) {
                const Uuid id = r.uuid();
                TabEntry& e = tab_[id];
                e.id = id;
                if (actions & 1) {  // add player: name and properties
                    e.name = r.string();
                    const int props = r.varint();
                    for (int k = 0; k < props && r.ok; ++k) {
                        const std::string property = r.string();
                        const std::string value = r.string();
                        if (r.boolean()) (void)r.string();  // (the signature)
                        if (property == "textures" && r.ok) {  // the skin: where it is, and which model it is for
                            if (const auto skin = parseTexturesProperty(value)) {
                                skinInfos_[id] = *skin;
                                skins_.request(*skin);
                            }
                        }
                    }
                }
                if (actions & 2) {  // chat session
                    if (r.boolean()) {
                        r.skip(16);
                        r.i64();
                        r.skip(static_cast<std::size_t>(std::max(0, r.varint())));
                        r.skip(static_cast<std::size_t>(std::max(0, r.varint())));
                    }
                }
                if (actions & 4) e.gameMode = r.varint();
                if (actions & 8) e.listed = r.boolean();
                if (actions & 16) e.latency = r.varint();
                if (actions & 32) {
                    e.display = r.boolean() ? readComponent(r) : StyledText{};
                }
                if (actions & 64) e.order = r.varint();
                if (actions & 128) e.hat = r.boolean();  // the hat
            }
            break;
        }
        case 70: {  // player_info_remove
            const int n = r.varint();
            for (int i = 0; i < n && r.ok; ++i) tab_.erase(r.uuid());
            break;
        }
        case 125: {  // tab_list: the header and the footer
            tabHeader_ = readComponent(r);
            tabFooter_ = readComponent(r);
            break;
        }
        // The scoreboard: what a server's sidebar, its hearts and numbers
        // and its per-player scores are made of. Everything after the part that is shown (the criteria, the render type, a number format) is left unread.
        case 108: {  // set_objective: the name, then the method (0 add, 2 change, 1 remove)
            const std::string name = r.string();
            const int method = r.u8();
            if (method == 1) {
                objectives_.erase(name);
                if (sidebar_ == name) sidebar_.clear();
                break;
            }
            ObjectiveInfo& objective = objectives_[name];
            objective.display = readComponent(r);
            break;
        }
        case 112: {  // set_score: the owner, the objective, the value
            const std::string owner = r.string();
            const std::string objective = r.string();
            const long value = r.varint();
            if (!r.ok) break;
            ScoreEntry& score = objectives_[objective].scores[owner];
            score.owner = owner;
            score.value = value;
            break;
        }
        case 80: {  // reset_score: the owner, then one objective or (no objective) all of them
            const std::string owner = r.string();
            const bool one = r.boolean();
            const std::string objective = one ? r.string() : std::string();
            for (auto& [name, info] : objectives_) {
                if (!one || name == objective) info.scores.erase(owner);
            }
            break;
        }
        case 100: {  // set_display_objective: the slot (1 is the sidebar), then the objective in it
            const int slot = r.varint();
            const std::string name = r.string();
            if (slot == 1) sidebar_ = name;  // (the list, below-name and above-name slots are not drawn)
            break;
        }
        case 116: if (h.title) h.title(readComponent(r), false); break;  // set_title_text
        case 114: if (h.title) h.title(readComponent(r), true); break;   // set_subtitle_text
        case 117: {  // set_titles_animation: the fade in, the stay and the fade out, in ticks
            const int fadeIn = r.i32(), stay = r.i32(), fadeOut = r.i32();
            if (r.ok && h.titleTimes) h.titleTimes(fadeIn, stay, fadeOut);
            break;
        }
        case 14: {  // clear_titles: reset says whether they go at once or fade out
            const bool reset = r.boolean();
            if (r.ok && h.clearTitles) h.clearTitles(reset);
            break;
        }
        // ClientboundBossEventPacket: the bar of a UUID, and one thing about it. The operation picks what follows -- for add, the name, how far along it is, the
        // colour and the notches (each by its number) and the flags, in that order (ClientboundBossEventPacket.AddOperation.write); for the updates, only the
        // one field they carry, and nothing at all for a removal.
        case 9: {
            BossBarUpdate update;
            update.id = r.uuid();
            const int operation = r.varint();
            switch (operation) {
                case 0:  // add
                    update.name = readComponent(r);
                    update.progress = r.f32();
                    update.color = r.varint();
                    update.style = r.varint();
                    update.flags = r.u8();
                    break;
                case 1: break;  // remove: the UUID is the whole packet
                case 2: update.progress = r.f32(); break;                              // update progress
                case 3: update.name = readComponent(r); break;                         // update name
                case 4: update.color = r.varint(); update.style = r.varint(); break;   // update style: the colour and the notches
                case 5: update.flags = r.u8(); break;                                  // update properties: the flags alone
                default:
                    // An operation this build does not know: what follows it cannot be told apart, so nothing is read of it. Nothing after it suffers either,
                    // because each packet is its own buffer here; it is said in the log rather than dropped in silence.
                    falcon::log::line("boss bar: operation %d is not one this build knows, the packet is left alone\n", operation);
                    break;
            }
            if (r.ok && operation >= 0 && operation <= 5 && h.bossBar) {
                update.operation = static_cast<BossBarUpdate::Operation>(operation);
                h.bossBar(update);
            }
            break;
        }
        case 89: {  // set_action_bar_text (ClientboundSetActionBarTextPacket): one component, where Gui.setOverlayMessage puts it
            const StyledText line = readComponent(r);
            if (r.ok && h.actionBar) h.actionBar(line);
            break;
        }
        case 111: {  // set_player_team
            memberIndexDirty_ = true;
            const std::string name = r.string();
            const int method = r.u8();
            TeamInfo& t = teams_[name];
            t.name = name;
            if (method == 1) {
                teams_.erase(name);
                break;
            }
            if (method == 0 || method == 2) {
                // The parameters, in the order of the 26.3 codec: the display name, the prefix and the suffix, how the name tags show and how bodies collide (both by
                // number), the colour (there or not), and the flags.
                (void)readComponent(r);
                t.prefix = readComponent(r);
                t.suffix = readComponent(r);
                static const char* const kVisibility[4] = {"always", "never", "hideForOtherTeams", "hideForOwnTeam"};
                const int visibility = r.varint();
                t.nameTagVisibility = visibility >= 0 && visibility < 4 ? kVisibility[visibility] : "always";
                r.varint();  // collision rule
                const bool hasColor = r.boolean();
                const int color = hasColor ? r.varint() : -1;
                t.color = color >= 0 && color < 16 ? color : -1;
                r.u8();  // friendly fire flags
            }
            if (method == 0 || method == 3 || method == 4) {
                const int n = r.varint();
                for (int i = 0; i < n && r.ok; ++i) {
                    const std::string member = r.string();
                    if (method == 4) t.members.erase(member);
                    else t.members.insert(member);
                }
            }
            break;
        }
        case 1: {  // add_entity: only players are followed
            const int id = r.varint();
            const Uuid uuid = r.uuid();
            const int type = r.varint();
            RemotePlayer pl;
            pl.entityId = id;
            pl.id = uuid;
            pl.x = pl.xo = r.f64();
            pl.y = pl.yo = r.f64();
            pl.z = pl.zo = r.f64();
            readLpVec3(r, pl.vx, pl.vy, pl.vz);
            pl.pitch = pl.pitchO = angleOf(r.i8());
            pl.yaw = pl.yawO = angleOf(r.i8());
            pl.headYaw = pl.headYawO = angleOf(r.i8());
            pl.data = r.varint();
            pl.type = type;
            pl.sx = pl.x;
            pl.sy = pl.y;
            pl.sz = pl.z;
            pl.syaw = pl.yaw;
            pl.spitch = pl.pitch;
            pl.sheadYaw = pl.headYaw;
            pl.bodyYaw = pl.bodyYawO = pl.headYaw;  // (handleAddEntity: the body starts facing the way the head does)
            if (const auto kind = mobTypes_.find(type); kind != mobTypes_.end()) pl.textDisplay = kind->second == "text_display";
            if (r.ok && type == playerType_ && id != selfEntity_) players_[id] = pl;
            else if (r.ok && mobTypes_.count(type) != 0) players_[id] = pl;  // a mob that can be drawn: followed the same way
            if (r.ok && type == itemType_) {
                RemoteItem item;
                item.entityId = id;
                item.x = item.xo = pl.x;
                item.y = item.yo = pl.y;
                item.z = item.zo = pl.z;
                items_[id] = item;
            }
            break;
        }
        case 109: {  // set_passengers: who rides a vehicle (the game ejects all of them and has the listed ones start riding it again)
            const int vehicle = r.varint();
            const int n = r.varint();
            std::vector<int> riders;
            for (int i = 0; i < n && r.ok && i < 64; ++i) riders.push_back(r.varint());
            if (!r.ok) break;
            const bool mine = std::find(riders.begin(), riders.end(), selfEntity_) != riders.end();
            for (auto it = passengers_.begin(); it != passengers_.end();) {  // (Entity.startRiding: whoever boards this vehicle is off the one it sat on before)
                if (it->first != vehicle) {
                    auto& list = it->second;
                    list.erase(std::remove_if(list.begin(), list.end(), [&riders](int e) { return std::find(riders.begin(), riders.end(), e) != riders.end(); }), list.end());
                    if (list.empty()) {
                        it = passengers_.erase(it);
                        continue;
                    }
                }
                ++it;
            }
            if (riders.empty()) passengers_.erase(vehicle);
            else passengers_[vehicle] = riders;
            if (mine) vehicle_ = vehicle;
            else if (vehicle_ == vehicle) vehicle_ = -1;
            break;
        }
        case 58: {  // move_vehicle: the server sets the vehicle the player drives
            const double x = r.f64(), y = r.f64(), z = r.f64();
            const float yaw = r.f32(), pitch = r.f32();
            if (r.ok && h.moveVehicle) h.moveVehicle(x, y, z, yaw, pitch);
            break;
        }
        case 78: {  // remove_entities
            const int n = r.varint();
            for (int i = 0; i < n && r.ok; ++i) {
                const int gone = r.varint();
                players_.erase(gone);
                items_.erase(gone);
                passengers_.erase(gone);
                if (vehicle_ == gone) vehicle_ = -1;
            }
            break;
        }
        case 103: {  // set_entity_motion: the velocity of an entity
            const int id = r.varint();
            double vx, vy, vz;
            readLpVec3(r, vx, vy, vz);
            if (const auto it = players_.find(id); it != players_.end() && r.ok) {
                it->second.vx = vx;
                it->second.vy = vy;
                it->second.vz = vz;
            }
            if (id == selfEntity_ && r.ok && h.velocity) h.velocity(vx, vy, vz);  // (the player's own body: the server moved it)
            break;
        }
        case 127: {  // take_item_entity: render the original stack, then remove only what was taken
            const int id = r.varint();
            const int target = r.varint();
            const int amount = r.varint();
            const auto item = items_.find(id);
            if (!r.ok || amount <= 0 || item == items_.end() || item->second.stack.isEmpty()) break;
            if (h.pickup) h.pickup(item->second, target);
            if (amount >= item->second.stack.count) items_.erase(item);
            else item->second.stack.count -= amount;
            break;
        }
        case 54:
        case 55:
        case 57: {  // move_entity_pos, move_entity_pos_rot, move_entity_rot
            const int id = r.varint();
            const int properties = r.varint();  // the ticks this move is spread over, and bit 0 for whether it is standing on the ground
            const int steps = properties >> 1;
            const auto it = id == controlledEntity_ ? players_.end() : players_.find(id);  // (the one this machine drives is not moved by the server)
            const auto item = items_.find(id);
            const bool flying = it != players_.end() && projectilePhysics_.count(it->second.type) != 0;  // (what flies is moved by its own velocity: the server's word is taken at once)
            if (p.id != 57) {
                // Either one move of a tick (three shorts) or a step for each tick of a longer one: a step is a tick and three shorts, and the last step is where it is now.
                double dx = 0.0, dy = 0.0, dz = 0.0;
                for (int i = 0; i < (steps == 0 ? 1 : steps) && r.ok; ++i) {
                    if (steps != 0) r.varint();  // the tick this step lands on
                    dx = r.i16() / 4096.0;
                    dy = r.i16() / 4096.0;
                    dz = r.i16() / 4096.0;
                }
                if (it != players_.end() && r.ok) {
                    it->second.sx += dx;  // (relative to where the server had it, not to where it is drawn)
                    it->second.sy += dy;
                    it->second.sz += dz;
                    it->second.lerpSteps = 3;
                    if (flying) {
                        it->second.x = it->second.sx;
                        it->second.y = it->second.sy;
                        it->second.z = it->second.sz;
                    }
                }
                if (item != items_.end() && r.ok) {
                    item->second.x += dx;
                    item->second.y += dy;
                    item->second.z += dz;
                }
            }
            if (p.id != 54) {
                const float yaw = angleOf(r.i8()), pitch = angleOf(r.i8());
                if (it != players_.end() && r.ok) {
                    it->second.syaw = yaw;
                    it->second.spitch = pitch;
                    it->second.lerpSteps = 3;
                    if (flying) {
                        it->second.yaw = yaw;
                        it->second.pitch = pitch;
                    }
                }
            }
            if (it != players_.end()) it->second.onGround = (properties & 1) != 0;
            if (item != items_.end()) item->second.onGround = (properties & 1) != 0;
            break;
        }
        case 128: {  // teleport_entity (entity_position_sync has its own kind of position: not followed)
            const int id = r.varint();
            const PositionMoveRotation m = readPositionMoveRotation(r);
            const auto it = id == controlledEntity_ ? players_.end() : players_.find(id);
            if (it != players_.end() && r.ok) {
                it->second.sx = m.x;
                it->second.sy = m.y;
                it->second.sz = m.z;
                it->second.syaw = m.yaw;
                it->second.spitch = m.pitch;
                if (it->second.textDisplay) {  // a display entity moves over the duration the server gave it, or is there at once
                    it->second.lerpSteps = it->second.displayPosRotDuration;
                    if (it->second.lerpSteps <= 0) {
                        it->second.x = it->second.xo = m.x;
                        it->second.y = it->second.yo = m.y;
                        it->second.z = it->second.zo = m.z;
                        it->second.yaw = it->second.yawO = m.yaw;
                        it->second.pitch = it->second.pitchO = m.pitch;
                    }
                } else {
                    it->second.lerpSteps = 3;
                }
                if (projectilePhysics_.count(it->second.type) != 0) {
                    it->second.x = m.x;
                    it->second.y = m.y;
                    it->second.z = m.z;
                    it->second.yaw = m.yaw;
                    it->second.pitch = m.pitch;
                }
            }
            if (const auto item = items_.find(id); item != items_.end() && r.ok) {
                item->second.x = m.x;
                item->second.y = m.y;
                item->second.z = m.z;
            }
            break;
        }
        case 35: {  // entity_position_sync: where the server really has an entity (sent now and then, so that the small moves in between never drift)
            const int id = r.varint();
            // The position is one point or a path of them a tick apart (the last is where it is now); the angles are floats here, not bytes.
            PositionMoveRotation m{};
            const int kind = r.varint();
            if (kind == 0) {
                m.x = r.f64();
                m.y = r.f64();
                m.z = r.f64();
            } else {
                const int points = r.varint();
                for (int i = 0; i < points && r.ok; ++i) {
                    m.x = r.f64();
                    m.y = r.f64();
                    m.z = r.f64();
                    r.varint();  // the tick this point is for
                }
            }
            m.yaw = r.f32();
            m.pitch = r.f32();
            const bool onGround = r.boolean();
            if (!r.ok) break;
            if (const auto it = id == controlledEntity_ ? players_.end() : players_.find(id); it != players_.end()) {
                RemotePlayer& e = it->second;
                e.sx = m.x;
                e.sy = m.y;
                e.sz = m.z;
                e.syaw = m.yaw;
                e.spitch = m.pitch;
                if (e.textDisplay) {  // (a display entity: over its own duration, or there at once when that is zero)
                    e.lerpSteps = e.displayPosRotDuration;
                    if (e.lerpSteps <= 0) {
                        e.x = e.xo = m.x;
                        e.y = e.yo = m.y;
                        e.z = e.zo = m.z;
                        e.yaw = e.yawO = m.yaw;
                        e.pitch = e.pitchO = m.pitch;
                    }
                } else {
                    e.lerpSteps = 3;
                }
                e.onGround = onGround;
                if (projectilePhysics_.count(e.type) != 0) {
                    e.x = m.x;
                    e.y = m.y;
                    e.z = m.z;
                    e.yaw = m.yaw;
                    e.pitch = m.pitch;
                }
            }
            if (const auto item = items_.find(id); item != items_.end()) {
                item->second.x = m.x;
                item->second.y = m.y;
                item->second.z = m.z;
                item->second.onGround = onGround;
            }
            break;
        }
        case 34: {  // entity_event: 2 and its kin are a hit (the red flash), 3 is a death; 24..28 on our own entity is our permission level (0..4)
            const int id = r.i32();
            const int status = static_cast<std::int8_t>(r.u8());
            if (id == selfEntity_ && status >= 24 && status <= 28 && r.ok) {
                if (h.permissionLevel) h.permissionLevel(status - 24);
                break;
            }
            if (const auto it = players_.find(id); it != players_.end() && r.ok) {
                if (status == 2 || status == 33 || status == 36 || status == 37 || status == 44) it->second.hurtTime = 10;
                if (status == 3) {
                    it->second.dying = true;
                    it->second.hurtTime = 10;
                }
            }
            break;
        }
        case 36: {  // explode (ClientboundExplodePacket): blasts nothing here, it carries the knockback a wind charge, TNT or a creeper gives the player
            const ExplodeKnockback push = readExplodeKnockback(p.body);
            if (push.present && h.velocity) h.velocity(push.vx, push.vy, push.vz);
            break;
        }
        case 43: {  // hurt_animation
            const int id = r.varint();
            if (const auto it = players_.find(id); it != players_.end() && r.ok) it->second.hurtTime = 10;
            break;
        }
        case 25: {  // damage_event
            const int id = r.varint();
            if (const auto it = players_.find(id); it != players_.end() && r.ok) it->second.hurtTime = 10;
            break;
        }
        case 85: {  // rotate_head
            const int id = r.varint();
            const auto it = players_.find(id);
            const float yaw = angleOf(r.i8());
            if (it != players_.end() && r.ok) {
                it->second.sheadYaw = yaw;
                it->second.headSteps = 3;
            }
            break;
        }
        case 104: {  // set_equipment: what an entity holds and wears (slots in the game's order; the top bit says another follows)
            const int id = r.varint();
            const auto it = players_.find(id);
            for (int more = 1; more != 0 && r.ok;) {
                const int slotByte = r.u8();
                more = slotByte & 0x80;
                const int slot = slotByte & 0x7F;
                bool known = true;
                const ItemStack stack = readItemStack(r, componentIds_, known);
                if (!known) break;  // (a component that cannot be read: nothing more of the packet can be told apart)
                if (it != players_.end() && r.ok && slot >= 0 && slot < 6) it->second.equipment[static_cast<std::size_t>(slot)] = stack;
            }
            break;
        }
        case 2: {  // animate: 0 and 3 are an arm swing; 1 and 2 are a critical / enchanted hit (the particles the game shows round the target: crit / enchanted_hit)
            const int id = r.varint();
            const int action = r.u8();
            const auto it = players_.find(id);
            if (it != players_.end() && (action == 0 || action == 3)) {  // A swing that is past its middle (or none) starts over
                RemotePlayer& e = it->second;
                if (!e.swinging || e.swingTicks >= 3 || e.swingTicks < 0) {
                    e.swingTicks = -1;
                    e.swinging = true;
                    e.swingOffHand = action == 3;
                }
            }
            if (r.ok && (action == 1 || action == 2) && h.attackParticles) {
                bool at = false;
                if (const auto item = items_.find(id); it == players_.end() && item != items_.end()) at = true;  // (a painted item is still a target)
                if (it != players_.end() || at) h.attackParticles(id, action == 2);
            } else if (r.ok && (action == 1 || action == 2) && h.particles) {
                double px = 0.0, py = 0.0, pz = 0.0;
                bool at = false;
                if (it != players_.end()) {
                    px = it->second.x;
                    py = it->second.y;
                    pz = it->second.z;
                    at = true;
                } else if (const auto item = items_.find(id); item != items_.end()) {
                    px = item->second.x;
                    py = item->second.y + 0.1;
                    pz = item->second.z;
                    at = true;
                }
                if (at)  // (LivingEntity shows them about the target's middle: eight stars, each drifting a little)
                    h.particles(action == 1 ? "crit" : "enchanted_hit", px, py + 0.5, pz, 0.4, 0.4, 0.4, 0.15, 0.15, 0.15, 8, 0, false, false);
            }
            break;
        }
        default: {  // a packet this build does nothing with: said once per number, so that a handler that is missing shows in the log
            static std::set<int> said;
            if (said.insert(p.id).second) falcon::log::line("net: packet %d of the play phase is not handled by this build (%zu bytes)\n", p.id, p.body.size());
            break;
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Outgoing

void MultiplayerClient::sendMovement(const MoveState& s) {
    if (phase_ != Phase::Play) return;
    if (!haveLast_) {
        last_ = s;
        haveLast_ = true;
    }
    ++positionReminder_;
    const double dx = s.x - last_.x, dy = s.y - last_.y, dz = s.z - last_.z;
    const bool moved = dx * dx + dy * dy + dz * dz > 4.0E-8 || positionReminder_ >= 20;
    const bool rotated = s.yaw != last_.yaw || s.pitch != last_.pitch;
    const int flags = (s.onGround ? 1 : 0) | (s.horizontalCollision ? 2 : 0);
    Writer w;
    if (moved && rotated) {
        w.f64(s.x); w.f64(s.y); w.f64(s.z); w.f32(s.yaw); w.f32(s.pitch); w.u8(flags);
        connection_.send(31, w.data);
    } else if (moved) {
        w.f64(s.x); w.f64(s.y); w.f64(s.z); w.u8(flags);
        connection_.send(30, w.data);
    } else if (rotated) {
        w.f32(s.yaw); w.f32(s.pitch); w.u8(flags);
        connection_.send(32, w.data);
    } else if (s.onGround != lastOnGround_ || s.horizontalCollision != lastHorizontal_) {
        w.u8(flags);
        connection_.send(33, w.data);
    }
    if (moved) {
        last_.x = s.x;
        last_.y = s.y;
        last_.z = s.z;
        positionReminder_ = 0;
    }
    if (rotated) {
        last_.yaw = s.yaw;
        last_.pitch = s.pitch;
    }
    lastOnGround_ = s.onGround;
    lastHorizontal_ = s.horizontalCollision;
}

void MultiplayerClient::sendRotation(float yaw, float pitch, bool onGround, bool horizontalCollision) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.f32(yaw);
    w.f32(pitch);
    w.u8((onGround ? 1 : 0) | (horizontalCollision ? 2 : 0));
    connection_.send(32, w.data);
    last_.yaw = yaw;  // (what a later movement packet compares with)
    last_.pitch = pitch;
}

void MultiplayerClient::sendMoveVehicle(double x, double y, double z, float yaw, float pitch, bool onGround) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.f64(x);
    w.f64(y);
    w.f64(z);
    w.f32(yaw);
    w.f32(pitch);
    w.boolean(onGround);
    connection_.send(34, w.data);
}

void MultiplayerClient::sendPaddleBoat(bool left, bool right) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.boolean(left);
    w.boolean(right);
    connection_.send(35, w.data);
}

void MultiplayerClient::sendInput(int flags) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.u8(flags);
    connection_.send(43, w.data);
}

void MultiplayerClient::sendSprint(bool on) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(selfEntity_);
    w.varint(on ? 1 : 2);
    w.varint(0);
    connection_.send(42, w.data);
}

void MultiplayerClient::sendFallFlying() {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(selfEntity_);
    w.varint(6);  // START_FALL_FLYING (after STOP_SLEEPING, START/STOP_SPRINTING, START/STOP_RIDING_JUMP, OPEN_INVENTORY)
    w.varint(0);
    connection_.send(42, w.data);
}

// ServerboundPlayerAbilitiesPacket: one byte, bit 2 is "flying" (FLAG_FLYING in the class), the rest of the bits are always 0. Without
// it the server never learns that the player started or stopped flying: it keeps applying gravity to a creative player who is up in
// the air, corrects them down every tick, and, on a survival player, kicks them ("Flying is not enabled").
void MultiplayerClient::sendAbilities(bool flying) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.u8(flying ? 2 : 0);
    connection_.send(40, w.data);
}

void MultiplayerClient::sendTickEnd() {
    if (phase_ == Phase::Play) connection_.send(13, {});
}

void MultiplayerClient::sendPlayerLoaded() {
    if (phase_ == Phase::Play) connection_.send(44, {});
}

void MultiplayerClient::sendChat(const std::string& text) {
    if (phase_ != Phase::Play) return;
    const std::int64_t millis = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    std::int64_t salt = 0;
    Bytes signature;
    const LastSeenTracker::Update seen = lastSeen_.generateAndApplyUpdate();  // (the messages of others that were seen: said now, and the signature covers them)
    if (chatSessionSent_ && haveChatKeys_) {  // SignedMessageLink and SignedMessageBody: what the signature covers, in the order the game feeds it
        std::uint8_t random[8];
        if (randomBytes(random, sizeof random)) {
            for (const std::uint8_t b : random) salt = (salt << 8) | b;
            const Bytes payload = chatSignaturePayload(selfId_, chatSessionId_, chatIndex_, salt, millis / 1000, text, seen.seen);
            std::string error;
            if (rsaSign(chatKeys_.privateKey, payload, signature, error)) ++chatIndex_;
            else falcon::log::line("a chat message could not be signed: %s\n", error.c_str());
        }
    }
    Writer w;
    w.string(text);
    w.i64(millis);
    w.i64(signature.empty() ? 0 : salt);
    w.boolean(!signature.empty());
    if (!signature.empty()) w.raw(signature);  // 256 bytes
    w.varint(seen.offset);  // LastSeenMessages.Update: how many came since the last one,
    w.u8(static_cast<int>(seen.acknowledged & 0xFF));  // which of the twenty are seen (a bit each, the oldest first),
    w.u8(static_cast<int>((seen.acknowledged >> 8) & 0xFF));
    w.u8(static_cast<int>((seen.acknowledged >> 16) & 0xFF));
    w.u8(seen.checksum);  // and the checksum of those
    connection_.send(9, w.data);
}

// A command: when it has message arguments (/msg, /say, /me ...), and there is a chat session, they are signed the way a chat message is (ServerboundChatCommandSignedPacket: the
// command, the time, the salt, a signature for each message argument and which messages of others were seen); otherwise the command goes as it is.
void MultiplayerClient::sendCommand(const std::string& text) {
    if (phase_ != Phase::Play) return;
    const std::vector<SignableArgument> arguments = commands_.signableArguments(text);
    if (!arguments.empty() && chatSessionSent_ && haveChatKeys_) {
        const std::int64_t millis = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        std::uint8_t random[8];
        if (randomBytes(random, sizeof random)) {
            std::int64_t salt = 0;
            for (const std::uint8_t b : random) salt = (salt << 8) | b;
            const LastSeenTracker::Update seen = lastSeen_.generateAndApplyUpdate();
            std::vector<std::pair<std::string, Bytes>> signatures;
            int index = chatIndex_;
            bool signedAll = true;
            for (const SignableArgument& argument : arguments) {  // each message argument is a message of the chain
                Bytes signature;
                std::string error;
                const Bytes payload = chatSignaturePayload(selfId_, chatSessionId_, index, salt, millis / 1000, argument.value, seen.seen);
                if (!rsaSign(chatKeys_.privateKey, payload, signature, error)) {
                    falcon::log::line("a command could not be signed: %s\n", error.c_str());
                    signedAll = false;
                    break;
                }
                signatures.emplace_back(argument.name, std::move(signature));
                ++index;
            }
            if (signedAll) {
                chatIndex_ = index;
                Writer w;
                w.string(text);
                w.i64(millis);
                w.i64(salt);
                w.varint(static_cast<std::int32_t>(signatures.size()));
                for (const auto& [name, signature] : signatures) {
                    w.string(name);
                    w.raw(signature);
                }
                w.varint(seen.offset);
                w.u8(static_cast<int>(seen.acknowledged & 0xFF));
                w.u8(static_cast<int>((seen.acknowledged >> 8) & 0xFF));
                w.u8(static_cast<int>((seen.acknowledged >> 16) & 0xFF));
                w.u8(seen.checksum);
                connection_.send(8, w.data);
                return;
            }
        }
    }
    Writer w;
    w.string(text);
    connection_.send(7, w.data);
}

// ServerboundCommandSuggestionPacket (15): the number the answer will carry, and the command text being typed (with no slash in front of it). The server
// answers with clientbound command_suggestions (15), which is what a real server knows and this client cannot: the names of the players online, the
// entities a selector may pick, the values a plugin's argument accepts.
void MultiplayerClient::sendCommandSuggestion(int id, const std::string& text) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(id);
    w.string(text);
    connection_.send(15, w.data);
}

void MultiplayerClient::sendRespawn() {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(0);  // perform respawn
    connection_.send(12, w.data);
}

// ServerboundChunkBatchReceivedPacket: the answer a server waits for after every chunk_batch_finished, with the chunks a tick this client wants.
// The game measures the batch it has just taken (ChunkBatchSizeCalculator): chunks over seconds, kept as a running average, turned into chunks a
// tick at the game's twenty ticks a second, and kept inside the bounds the server itself clamps to (ServerGamePacketListenerImpl
// .handleChunkBatchReceived: 0.01 to 64). Without a measurement of its own (a batch of nothing, or one that came in too fast to time) it asks
// for what the server starts with, nine.
void MultiplayerClient::answerChunkBatch(int chunkCount, bool measured) {
    if (measured && chunkBatchOpen_ && chunkCount > 0) batchRate_.add(chunkCount, std::chrono::duration<double>(std::chrono::steady_clock::now() - batchStarted_).count());
    chunkBatchOpen_ = false;
    const float answer = desiredChunksPerTick();
    Writer w;
    w.f32(answer);
    if (phase_ == Phase::Play) connection_.send(11, w.data);  // (11 in the play protocol: ServerboundChunkBatchReceivedPacket)
    if (netLogging()) {
        falcon::log::line("net: a batch of %d chunk(s) arrived (%.1f chunks a second measured); asked for %.2f a tick\n", chunkCount, batchRate_.chunksPerSecond,
                          static_cast<double>(answer));
    }
}

// A server that sent chunk_batch_start and then lost (or never made) the chunk_batch_finished that ends the batch would wait for its answer for
// ever, and with it the whole chunk stream: after five seconds the batch is answered anyway. The answer is harmless while a batch really is in
// flight (the server only takes back one unacknowledged batch and reads the new rate), and it is what makes the stream un-stuckable here rather
// than a state a missed packet leaves the client in.
void MultiplayerClient::checkChunkBatch() {
    if (!chunkBatchOpen_ || phase_ != Phase::Play) return;
    if (std::chrono::steady_clock::now() - batchWatchdog_ < std::chrono::seconds(5)) return;
    falcon::log::line("net: a chunk batch started but never finished; answering it so the server goes on\n");
    answerChunkBatch(0, false);
}

void MultiplayerClient::sendHeldSlot(int slot) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.i16(slot);
    connection_.send(54, w.data);
}

void MultiplayerClient::sendDig(int action, int x, int y, int z, int face) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(action);
    w.i64(packBlockPos(x, y, z));
    w.u8(kProtocolDirection[face % 6]);
    w.varint(++sequence_);
    connection_.send(41, w.data);
}

void MultiplayerClient::sendUseItemOn(int x, int y, int z, int face, double cx, double cy, double cz, bool offHand) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(offHand ? 1 : 0);  // 0 the main hand, 1 the offhand
    w.i64(packBlockPos(x, y, z));
    w.varint(kProtocolDirection[face % 6]);
    w.f32(static_cast<float>(cx));
    w.f32(static_cast<float>(cy));
    w.f32(static_cast<float>(cz));
    w.boolean(false);
    w.boolean(false);
    w.varint(++sequence_);
    connection_.send(66, w.data);
}

void MultiplayerClient::sendAttack(int entityId) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(entityId);
    connection_.send(1, w.data);
}

void MultiplayerClient::sendInteract(int entityId, double dx, double dy, double dz, bool secondary) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(entityId);
    w.varint(0);  // the main hand
    writeLpVec3(w, dx, dy, dz);
    w.boolean(secondary);
    connection_.send(26, w.data);
}

void MultiplayerClient::sendSwing() {
    if (phase_ != Phase::Play) return;
    connection_.send(46, {});  // ServerboundPunchPacket has no fields
}

void MultiplayerClient::sendCreativeSlot(int inventorySlot, const ItemStack& stack) {
    if (phase_ != Phase::Play) return;
    const int menuSlot = inventorySlot >= 0 && inventorySlot < 9 ? 36 + inventorySlot : inventorySlot < 36 ? inventorySlot : inventorySlot == 36 ? 8 : inventorySlot == 37 ? 7 : inventorySlot == 38 ? 6 : inventorySlot == 39 ? 5 : 45;
    Writer w;
    w.i16(menuSlot);
    writeItemStack(w, stack);
    connection_.send(57, w.data);
}

void MultiplayerClient::sendUseItem(float yaw, float pitch, bool offHand) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(offHand ? 1 : 0);  // 0 the main hand, 1 the offhand
    w.varint(++sequence_);
    w.f32(yaw);
    w.f32(pitch);
    connection_.send(67, w.data);
}

// ServerboundPlayerActionPacket for what has no block (drop, release use, swap hands): the position 0, the direction down, the sequence 0.
void MultiplayerClient::sendAction(int action) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(action);
    w.i64(packBlockPos(0, 0, 0));
    w.u8(0);
    w.varint(0);
    connection_.send(41, w.data);
}

// ServerboundPickItemFromBlockPacket: the block's place and whether its data comes with the item (the Ctrl click).
void MultiplayerClient::sendPickItemFromBlock(int x, int y, int z, bool includeData) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.i64(packBlockPos(x, y, z));
    w.boolean(includeData);
    connection_.send(36, w.data);
}

// ServerboundPickItemFromEntityPacket: the entity's number and whether its data comes with the item.
void MultiplayerClient::sendPickItemFromEntity(int entityId, bool includeData) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(entityId);
    w.boolean(includeData);
    connection_.send(37, w.data);
}

// HashedStack: whether there is one, then its item, its count and the hashes of the components that differ from the item's own. The hashes are not worked out here (a
// stack with components is told without them and the server answers with what it really holds).
static void writeHashedStack(Writer& w, const ItemStack& stack) {
    if (stack.isEmpty()) {
        w.boolean(false);
        return;
    }
    w.boolean(true);
    w.varint(static_cast<int>(stack.item));
    w.varint(stack.count);
    w.varint(0);  // components added
    w.varint(0);  // components removed
}

void MultiplayerClient::sendContainerClick(int containerId, int slot, int button, int mode, const std::vector<std::pair<int, ItemStack>>& changed, const ItemStack& carried) {
    if (phase_ != Phase::Play) return;
    if (std::getenv("FALCON_USE_LOG") != nullptr) {  // (a test aid: what a menu click carries, for the lab's container row)
        falcon::log::line("--click: container %d state %d slot %d button %d mode %d, %zu changed\n", containerId, containerStates_[containerId], slot, button, mode, changed.size());
    }
    Writer w;
    w.varint(containerId);
    w.varint(containerStates_[containerId]);
    w.i16(slot);
    w.u8(button);
    w.varint(mode);
    w.varint(static_cast<int>(changed.size()));
    for (const auto& [index, stack] : changed) {
        w.i16(index);
        writeHashedStack(w, stack);
    }
    writeHashedStack(w, carried);
    connection_.send(18, w.data);
}

void MultiplayerClient::sendContainerButton(int containerId, int button) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(containerId);
    w.varint(button);
    connection_.send(17, w.data);
}

void MultiplayerClient::sendSelectTrade(int index) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(index);
    connection_.send(52, w.data);
}

void MultiplayerClient::sendRenameItem(const std::string& name) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.string(name);
    connection_.send(49, w.data);
}

void MultiplayerClient::sendContainerClose(int containerId) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(containerId);
    connection_.send(19, w.data);
}

// PositionMoveRotation.calculateAbsolute(packet, current, relatives), which is how the 26.3 server itself reads a teleport it sends
// (ServerPlayer.teleport): every part of the packet is either the player's new value or something added to it, the pitch is clamped
// to [-90, 90] either way, and Relative.ROTATE_DELTA (bit 256) turns the motion the player had by the difference between where it was
// looking and where it looks now, pitch first then yaw (Vec3.xRot, Vec3.yRot).
// ChunkBatchSizeCalculator.onBatchFinished: how fast a batch came, folded into the average. The first batch is the average; after that a batch
// pulls it a third of the way (a half for the first ten, so a slow start does not stick). A batch timed as no time at all (a memory connection,
// a batch of nothing) says nothing and is dropped, which is what the game does too: dividing by it would ask for a million chunks a tick.
void BatchRate::add(int chunkCount, double seconds) {
    if (chunkCount <= 0 || seconds <= 1e-6) return;
    const double rate = static_cast<double>(chunkCount) / seconds;
    const double weight = samples == 0 ? 1.0 : (samples < 10 ? 0.5 : 0.3);
    chunksPerSecond = samples == 0 ? rate : chunksPerSecond * (1.0 - weight) + rate * weight;
    if (samples < 1000) ++samples;
}

// Twenty ticks a second is the game's tick rate, so chunks a second over twenty is chunks a tick. Nine before any measurement is what the
// server itself assumes (PlayerChunkSender starts with desiredChunksPerTick = 9), so a first batch is not answered with a guess of ours.
// The bounds are the server's own clamp; asking outside them would only be clamped there anyway.
float BatchRate::perTick() const {
    const double perTickValue = chunksPerSecond > 0.0 ? chunksPerSecond / 20.0 : 9.0;
    return static_cast<float>(std::clamp(perTickValue, 0.01, 64.0));
}

PlayerAfterTeleport resolveTeleport(const Teleport& packet, const PlayerAfterTeleport& current) {
    PlayerAfterTeleport out;
    out.x = (packet.relative & 1) ? current.x + packet.x : packet.x;
    out.y = (packet.relative & 2) ? current.y + packet.y : packet.y;
    out.z = (packet.relative & 4) ? current.z + packet.z : packet.z;
    out.yaw = (packet.relative & 8) ? current.yaw + packet.yaw : packet.yaw;
    out.pitch = std::clamp((packet.relative & 16) ? current.pitch + packet.pitch : packet.pitch, -90.0f, 90.0f);
    double mx = current.vx, my = current.vy, mz = current.vz;  // (the packet's motion is a delta only where a bit says so)
    if ((packet.relative & 256) != 0) {
        constexpr double kDegreesToRadians = 0.017453292519943295;
        const double deltaPitch = static_cast<double>(current.pitch - out.pitch) * kDegreesToRadians;
        const double deltaYaw = static_cast<double>(current.yaw - out.yaw) * kDegreesToRadians;
        const double cosPitch = std::cos(deltaPitch), sinPitch = std::sin(deltaPitch);
        const double px = mx, py = my * cosPitch + mz * sinPitch, pz = mz * cosPitch - my * sinPitch;
        const double cosYaw = std::cos(deltaYaw), sinYaw = std::sin(deltaYaw);
        mx = px * cosYaw + pz * sinYaw;
        my = py;
        mz = pz * cosYaw - px * sinYaw;
    }
    out.vx = (packet.relative & 32) ? mx + packet.dx : packet.dx;
    out.vy = (packet.relative & 64) ? my + packet.dy : packet.dy;
    out.vz = (packet.relative & 128) ? mz + packet.dz : packet.dz;
    return out;
}

ExplodeKnockback readExplodeKnockback(const Bytes& body) {
    ExplodeKnockback out;
    Reader r(body);
    (void)r.f64();  // the centre of the blast
    (void)r.f64();
    (void)r.f64();
    (void)r.f32();   // its radius
    (void)r.varint();  // how many blocks it broke (the game's own count, for a statistic)
    if (r.boolean() && r.ok) {  // the optional: absent when the blast did not reach this player
        out.vx = r.f64();
        out.vy = r.f64();
        out.vz = r.f64();
        out.present = r.ok;
    }
    return out;
}

}  // namespace falcon::net
