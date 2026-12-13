#include "falcon/net/connection.hpp"
#include "falcon/util/log.hpp"
#include "falcon/util/server_address.hpp"

#include <cstdlib>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <stb_image.h>  // declarations only: zlib inflate for compressed packets

extern "C" unsigned char* stbi_zlib_compress(unsigned char* data, int data_len, int* out_len, int quality);

namespace falcon::net {

namespace {

#ifdef _WIN32
SOCKET asSocket(std::uintptr_t s) { return static_cast<SOCKET>(s); }

void startWinsock() {
    static const bool once = [] {
        WSADATA data;
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    (void)once;
}
#else
// The same calls under their POSIX names. (A closed connection must not kill the program with SIGPIPE: send() is given MSG_NOSIGNAL.)
using SOCKET = int;
constexpr SOCKET INVALID_SOCKET = -1;
constexpr int SD_BOTH = SHUT_RDWR;
SOCKET asSocket(std::uintptr_t s) { return static_cast<SOCKET>(s); }
int closesocket(SOCKET s) { return ::close(s); }
void startWinsock() {}
#endif

#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;  // (macOS: SO_NOSIGPIPE on the socket does the same job)
#endif

}  // namespace

bool Connection::connect(const std::string& host, int port, std::string& error) {
    startWinsock();
    // The game follows a server's SRV record when the player named it without a port (the server list does the same for the ping), which is how a
    // network whose plain address is only a web front is joined by name: the handshake still says `host`, the socket goes where the record points.
    std::string lookupHost = host;
    int lookupPort = port;
    if (port == kDefaultServerPort && !isIpLiteral(host)) {
        if (const auto srv = lookupSrv(host)) {
            lookupHost = srv->host;
            lookupPort = srv->port;
        }
    }
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* found = nullptr;
    if (getaddrinfo(lookupHost.c_str(), std::to_string(lookupPort).c_str(), &hints, &found) != 0 || found == nullptr) {
        error = "cannot find " + host;
        return false;
    }
    SOCKET s = INVALID_SOCKET;
    for (addrinfo* a = found; a != nullptr; a = a->ai_next) {
        s = ::socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (s == INVALID_SOCKET) continue;
        // A plain connect() can wait out the system's own timeout (half a minute or more per address, and there may be
        // several), which is the first way a join can look hung. The socket is set non-blocking for the connect, given ten
        // seconds to complete, and then put back to blocking for the reader thread.
        bool connected = false;
#ifdef _WIN32
        u_long nonBlocking = 1;
        ioctlsocket(s, FIONBIO, &nonBlocking);
        if (::connect(s, a->ai_addr, static_cast<int>(a->ai_addrlen)) == 0) {
            connected = true;
        } else if (WSAGetLastError() == WSAEWOULDBLOCK) {
            fd_set writable;
            FD_ZERO(&writable);
            FD_SET(s, &writable);
            timeval wait{10, 0};
            if (::select(0, nullptr, &writable, nullptr, &wait) > 0) {
                int soError = 0;
                int length = sizeof soError;
                getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soError), &length);
                connected = soError == 0;
            }
        }
        if (connected) {
            nonBlocking = 0;
            ioctlsocket(s, FIONBIO, &nonBlocking);
        }
#else
        const int flags = fcntl(s, F_GETFL, 0);
        fcntl(s, F_SETFL, flags | O_NONBLOCK);
        if (::connect(s, a->ai_addr, static_cast<socklen_t>(a->ai_addrlen)) == 0) {
            connected = true;
        } else if (errno == EINPROGRESS) {
            fd_set writable;
            FD_ZERO(&writable);
            FD_SET(s, &writable);
            timeval wait{10, 0};
            if (::select(s + 1, nullptr, &writable, nullptr, &wait) > 0) {
                int soError = 0;
                socklen_t length = sizeof soError;
                getsockopt(s, SOL_SOCKET, SO_ERROR, &soError, &length);
                connected = soError == 0;
            }
        }
        fcntl(s, F_SETFL, flags);
#endif
        if (connected) break;
        closesocket(s);
        s = INVALID_SOCKET;
    }
    freeaddrinfo(found);
    if (s == INVALID_SOCKET) {
        error = "cannot connect to " + host + ":" + std::to_string(port);
        return false;
    }
    const int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof one);
    // A write must not wait for ever on a peer that has stopped reading (the frame thread sends teleport answers and chat):
    // five seconds, after which the write fails and the connection closes with a reason.
#ifdef _WIN32
    const DWORD sendTimeoutMs = 5000;
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&sendTimeoutMs), sizeof sendTimeoutMs);
#else
    const timeval sendTimeout{5, 0};
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &sendTimeout, sizeof sendTimeout);
#endif
#ifndef _WIN32
#ifdef SO_NOSIGPIPE
    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);  // (a server that hung up must not raise SIGPIPE in a write)
#endif
    setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one);  // (a server that vanished without a word is noticed in the end)
#endif
    socket_ = static_cast<std::uintptr_t>(s);
    open_.store(true);
    login_.store(true);
    threshold_.store(-1);
    reader_ = std::thread([this] { readLoop(); });
    return true;
}

bool Connection::readExact(std::uint8_t* out, std::size_t n) {
    std::size_t got = 0;
    while (got < n) {
        const auto r = static_cast<int>(::recv(asSocket(socket_), reinterpret_cast<char*>(out + got), static_cast<std::size_t>(n - got), 0));
        if (r <= 0) return false;
        if (decrypting_.load(std::memory_order_acquire)) receiveCipher_.decrypt(out + got, static_cast<std::size_t>(r));
        got += static_cast<std::size_t>(r);
    }
    return true;
}

void Connection::setClosed(const std::string& why) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (reason_.empty()) reason_ = why;
    open_.store(false);
}

std::string Connection::closedReason() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return reason_;
}

void Connection::readLoop() {
    while (open_.load()) {
        // The length of the frame: a VarInt, a byte at a time.
        std::uint32_t length = 0;
        bool good = true;
        for (int shift = 0; shift < 35; shift += 7) {
            std::uint8_t b;
            if (!readExact(&b, 1)) { good = false; break; }
            length |= static_cast<std::uint32_t>(b & 0x7F) << shift;
            if ((b & 0x80) == 0) break;
        }
        if (!good || length == 0 || length > (1u << 24)) {
            setClosed(good ? "the server sent a bad packet length" : "the connection was closed");
            break;
        }
        Bytes frame(length);
        if (!readExact(frame.data(), frame.size())) {
            setClosed("the connection was closed");
            break;
        }
        Reader r(frame);
        Bytes plain;
        if (threshold_.load() >= 0) {
            const int dataLength = r.varint();
            if (dataLength > 0) {
                int outLength = 0;
                char* inflated = stbi_zlib_decode_malloc(reinterpret_cast<const char*>(r.here()), static_cast<int>(r.left()), &outLength);
                if (inflated == nullptr) {
                    setClosed("a compressed packet could not be unpacked");
                    break;
                }
                plain.assign(reinterpret_cast<std::uint8_t*>(inflated), reinterpret_cast<std::uint8_t*>(inflated) + outLength);
                free(inflated);
            } else {
                plain.assign(r.here(), r.here() + r.left());
            }
        } else {
            plain.assign(r.here(), r.here() + r.left());
        }
        Reader p(plain);
        Packet packet;
        packet.id = p.varint();
        packet.body.assign(p.here(), p.here() + p.left());
        if (login_.load()) {
            if (packet.id == 3) {  // login compression: from the next packet on
                Reader t(packet.body);
                threshold_.store(t.varint());
            } else if (packet.id == 2) {  // login finished: the configuration phase starts (compression stays as it is)
                login_.store(false);
            }
        }
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.push_back(std::move(packet));
    }
    open_.store(false);
}

bool Connection::poll(Packet& out) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (queue_.empty()) return false;
    out = std::move(queue_.front());
    queue_.pop_front();
    return true;
}

Bytes Connection::frameOf(int id, const Bytes& body, int threshold) {
    Writer inner;
    inner.varint(id);
    inner.raw(body);
    Writer frame;
    if (threshold >= 0) {
        if (static_cast<int>(inner.data.size()) >= threshold) {
            int outLength = 0;
            unsigned char* z = stbi_zlib_compress(inner.data.data(), static_cast<int>(inner.data.size()), &outLength, 4);
            frame.varint(static_cast<std::int32_t>(inner.data.size()));
            if (z != nullptr) frame.data.insert(frame.data.end(), z, z + outLength);
            free(z);
        } else {
            frame.varint(0);
            frame.raw(inner.data);
        }
    } else {
        frame.raw(inner.data);
    }
    Writer out;
    out.varint(static_cast<std::int32_t>(frame.data.size()));
    out.raw(frame.data);
    return std::move(out.data);
}

void Connection::transmit(Bytes& bytes) {
    if (encrypting_) sendCipher_.encrypt(bytes.data(), bytes.size());
    std::size_t sent = 0;
    while (sent < bytes.size()) {
        const auto r = static_cast<int>(::send(asSocket(socket_), reinterpret_cast<const char*>(bytes.data() + sent), static_cast<std::size_t>(bytes.size() - sent), kSendFlags));
        if (r <= 0) {
            setClosed("the connection was closed");
            return;
        }
        sent += static_cast<std::size_t>(r);
    }
}

void Connection::send(int id, const Bytes& body) {
    if (!open_.load()) return;
    static const bool logSent = std::getenv("FALCON_SENT_LOG") != nullptr;
    if (logSent) falcon::log::line("sent %d, %zu bytes\n", id, body.size());  // (a test aid: what the lab is told)
    Bytes bytes = frameOf(id, body, threshold_.load());
    std::lock_guard<std::mutex> lock(sendMutex_);  // (the cipher goes through the stream in order: the packets must too)
    transmit(bytes);
}

bool Connection::sendAndEncrypt(int id, const Bytes& body, const std::uint8_t* secret) {
    if (!open_.load()) return false;
    if (!sendCipher_.init(secret, secret) || !receiveCipher_.init(secret, secret)) return false;
    Bytes bytes = frameOf(id, body, threshold_.load());
    std::lock_guard<std::mutex> lock(sendMutex_);
    // The server will encrypt its next packet as soon as it has this one: the reader must be ready to decrypt before this goes out. Nothing of the server's is on its way
    // before that (it waits for this answer), so no byte that is decrypted was sent as it was.
    decrypting_.store(true, std::memory_order_release);
    transmit(bytes);
    encrypting_ = true;
    return true;
}

void Connection::close() {
    if (socket_ != ~static_cast<std::uintptr_t>(0)) {
        open_.store(false);
        shutdown(asSocket(socket_), SD_BOTH);  // wakes the reader if it waits in recv()
        if (reader_.joinable()) reader_.join();  // (before the descriptor goes: a number that is closed can be given to the next open file at once)
        closesocket(asSocket(socket_));
        socket_ = ~static_cast<std::uintptr_t>(0);
    }
    if (reader_.joinable()) reader_.join();
}

}  // namespace falcon::net
