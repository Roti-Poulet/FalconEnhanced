#include "falcon/net/crypto.hpp"

#include <algorithm>
#include <climits>
#include <cstdio>
#include <vector>

// The crypto on Windows: CNG (bcrypt.dll) when the system has it (Windows Vista and later), CryptoAPI (advapi32, Windows
// 2000/XP and later) when it does not. Both are compiled in and bcrypt.dll is loaded at run time (platform/bcrypt_runtime.hpp),
// so an executable that must start on Windows XP never imports from bcrypt.dll. Everywhere else: OpenSSL.
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "falcon/platform/bcrypt_runtime.hpp"
#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>

#include <cstring>
#include <new>
#else
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>

#include <memory>
#endif

namespace falcon::net {

namespace {

#ifdef _WIN32

std::string statusText(long status) {
    char text[32];
    std::snprintf(text, sizeof text, "0x%08lX", static_cast<unsigned long>(status));
    return text;
}

// ---- DER ----------------------------------------------------------------------------------------------------------------------------------------------------

struct Tlv {
    int tag = 0;
    const std::uint8_t* data = nullptr;
    std::size_t len = 0;
};

// The next element (tag, length, contents) between `p` and `end`; `p` moves past it.
bool nextTlv(const std::uint8_t*& p, const std::uint8_t* end, Tlv& out) {
    if (end - p < 2) return false;
    out.tag = *p++;
    std::size_t len = *p++;
    if ((len & 0x80) != 0) {
        const std::size_t count = len & 0x7F;
        if (count == 0 || count > 4 || static_cast<std::size_t>(end - p) < count) return false;
        len = 0;
        for (std::size_t i = 0; i < count; ++i) len = (len << 8) | *p++;
    }
    if (static_cast<std::size_t>(end - p) < len) return false;
    out.data = p;
    out.len = len;
    p += len;
    return true;
}

// An INTEGER's bytes without the zero that keeps it positive.
Bytes integerBytes(const Tlv& t) {
    const std::uint8_t* p = t.data;
    std::size_t n = t.len;
    while (n > 1 && *p == 0) {
        ++p;
        --n;
    }
    return Bytes(p, p + n);
}

Bytes leftPad(Bytes b, std::size_t size) {
    if (b.size() >= size) return b;
    b.insert(b.begin(), size - b.size(), 0);
    return b;
}

// RSAPublicKey { n, e } out of an X.509 SubjectPublicKeyInfo.
bool parsePublicKey(const Bytes& der, Bytes& n, Bytes& e) {
    const std::uint8_t* p = der.data();
    const std::uint8_t* end = p + der.size();
    Tlv spki, algorithm, bits;
    if (!nextTlv(p, end, spki) || spki.tag != 0x30) return false;
    const std::uint8_t* q = spki.data;
    const std::uint8_t* qEnd = q + spki.len;
    if (!nextTlv(q, qEnd, algorithm) || algorithm.tag != 0x30) return false;
    if (!nextTlv(q, qEnd, bits) || bits.tag != 0x03 || bits.len < 2) return false;
    const std::uint8_t* k = bits.data + 1;  // (the first byte counts the unused bits)
    const std::uint8_t* kEnd = bits.data + bits.len;
    Tlv key, modulus, exponent;
    if (!nextTlv(k, kEnd, key) || key.tag != 0x30) return false;
    const std::uint8_t* m = key.data;
    const std::uint8_t* mEnd = m + key.len;
    if (!nextTlv(m, mEnd, modulus) || modulus.tag != 0x02 || !nextTlv(m, mEnd, exponent) || exponent.tag != 0x02) return false;
    n = integerBytes(modulus);
    e = integerBytes(exponent);
    return !n.empty() && !e.empty();
}

// All the numbers of an RSA private key (PKCS#8, or PKCS#1 itself): n, e, d, p, q, d mod (p-1), d mod (q-1), and q^-1 mod p.
bool parsePrivateKeyFull(const Bytes& der, Bytes& n, Bytes& e, Bytes& d, Bytes& p, Bytes& q, Bytes& dp, Bytes& dq, Bytes& iq) {
    const std::uint8_t* cursor = der.data();
    const std::uint8_t* end = cursor + der.size();
    Tlv outer;
    if (!nextTlv(cursor, end, outer) || outer.tag != 0x30) return false;
    const std::uint8_t* c = outer.data;
    const std::uint8_t* cEnd = c + outer.len;
    Tlv version, next;
    if (!nextTlv(c, cEnd, version) || version.tag != 0x02) return false;
    const std::uint8_t* save = c;
    if (!nextTlv(c, cEnd, next)) return false;
    if (next.tag == 0x30) {  // PKCS#8: the algorithm, then an octet string that holds the PKCS#1 key
        Tlv octets;
        if (!nextTlv(c, cEnd, octets) || octets.tag != 0x04) return false;
        const std::uint8_t* k = octets.data;
        const std::uint8_t* kEnd = k + octets.len;
        Tlv key;
        if (!nextTlv(k, kEnd, key) || key.tag != 0x30) return false;
        c = key.data;
        cEnd = c + key.len;
        if (!nextTlv(c, cEnd, version) || version.tag != 0x02) return false;
    } else {
        c = save;  // PKCS#1: the modulus is next
    }
    Tlv fields[8];  // n, e, d, p, q, dp, dq, iq
    for (Tlv& f : fields) {
        if (!nextTlv(c, cEnd, f) || f.tag != 0x02) return false;
    }
    n = integerBytes(fields[0]);
    e = integerBytes(fields[1]);
    d = integerBytes(fields[2]);
    p = integerBytes(fields[3]);
    q = integerBytes(fields[4]);
    dp = integerBytes(fields[5]);
    dq = integerBytes(fields[6]);
    iq = integerBytes(fields[7]);
    return !n.empty() && !e.empty() && !d.empty() && !p.empty() && !q.empty() && !dp.empty() && !dq.empty() && !iq.empty();
}

// The modulus, the public exponent and the two primes of an RSA private key.
bool parsePrivateKey(const Bytes& der, Bytes& n, Bytes& e, Bytes& p, Bytes& q) {
    Bytes d, dp, dq, iq;
    return parsePrivateKeyFull(der, n, e, d, p, q, dp, dq, iq);
}

// ---- CNG ----------------------------------------------------------------------------------------------------------------------------------------------------

Bytes cngHashWith(const crypto_backend::BcryptApi& cng, const wchar_t* algorithm, const Bytes& data) {
    Bytes digest;
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (!NT_SUCCESS(cng.openAlgorithmProvider(&alg, algorithm, nullptr, 0))) return digest;
    ULONG size = 0, got = 0;
    cng.getProperty(alg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&size), sizeof size, &got, 0);
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (size != 0 && NT_SUCCESS(cng.createHash(alg, &hash, nullptr, 0, nullptr, 0, 0))) {
        digest.resize(size);
        const bool ok = NT_SUCCESS(cng.hashData(hash, const_cast<PUCHAR>(data.data()), static_cast<ULONG>(data.size()), 0)) && NT_SUCCESS(cng.finishHash(hash, digest.data(), size, 0));
        if (!ok) digest.clear();
        cng.destroyHash(hash);
    }
    cng.closeAlgorithmProvider(alg, 0);
    return digest;
}

// A key blob of the system's own kind: the header, then the numbers as big-endian bytes.
Bytes rsaBlob(bool isPrivate, const Bytes& n, const Bytes& e, const Bytes& p, const Bytes& q) {
    const std::size_t half = n.size() / 2;
    BCRYPT_RSAKEY_BLOB header{};
    header.Magic = isPrivate ? BCRYPT_RSAPRIVATE_MAGIC : BCRYPT_RSAPUBLIC_MAGIC;
    header.BitLength = static_cast<ULONG>(n.size() * 8);
    header.cbPublicExp = static_cast<ULONG>(e.size());
    header.cbModulus = static_cast<ULONG>(n.size());
    header.cbPrime1 = isPrivate ? static_cast<ULONG>(half) : 0;
    header.cbPrime2 = isPrivate ? static_cast<ULONG>(half) : 0;
    Bytes blob(reinterpret_cast<const std::uint8_t*>(&header), reinterpret_cast<const std::uint8_t*>(&header) + sizeof header);
    blob.insert(blob.end(), e.begin(), e.end());
    blob.insert(blob.end(), n.begin(), n.end());
    if (isPrivate) {
        const Bytes p1 = leftPad(p, half), q1 = leftPad(q, half);
        blob.insert(blob.end(), p1.begin(), p1.end());
        blob.insert(blob.end(), q1.begin(), q1.end());
    }
    return blob;
}

// ---- CryptoAPI ----------------------------------------------------------------------------------------------------------------------------------------------
// advapi32 has had this since Windows 2000/XP. It hashes, signs and does RSA; the AES stream cipher is SoftAes below (see there why).
// CryptoAPI writes every number little-endian, where DER and the network have them big-endian: hence the reversals.

#define FALCON_CALG_SHA_256 0x0000800c  // (older headers do not have CALG_SHA_256)

#ifndef MS_ENH_RSA_AES_PROV_XP_A
#define MS_ENH_RSA_AES_PROV_XP_A "Microsoft Enhanced RSA and AES Cryptographic Provider (Prototype)"  // (the name of that provider on XP before SP3 and on XP x64)
#endif

// A provider with no key container of its own. SHA-256 and the RSA padding need the AES one (PROV_RSA_AES: XP SP3 and later, or its "Prototype" before);
// SHA-1 and random bytes are fine on the old one too.
class Provider {
public:
    explicit Provider(bool needAes) {
        if (CryptAcquireContextA(&handle_, nullptr, nullptr, PROV_RSA_AES, CRYPT_VERIFYCONTEXT)) return;
        handle_ = 0;
        if (CryptAcquireContextA(&handle_, nullptr, MS_ENH_RSA_AES_PROV_XP_A, PROV_RSA_AES, CRYPT_VERIFYCONTEXT)) return;
        handle_ = 0;
        if (!needAes && !CryptAcquireContextA(&handle_, nullptr, nullptr, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT)) handle_ = 0;
    }
    ~Provider() {
        if (handle_ != 0) CryptReleaseContext(handle_, 0);
    }
    Provider(const Provider&) = delete;
    Provider& operator=(const Provider&) = delete;
    bool ok() const { return handle_ != 0; }
    HCRYPTPROV get() const { return handle_; }

private:
    HCRYPTPROV handle_ = 0;
};

Bytes capiHashWith(ALG_ID algorithm, const Bytes& data, bool needAes) {
    Bytes digest;
    const Provider provider(needAes);
    if (!provider.ok()) return digest;
    HCRYPTHASH hash = 0;
    if (!CryptCreateHash(provider.get(), algorithm, 0, 0, &hash)) return digest;
    DWORD size = 0, sizeLength = sizeof size;
    if (CryptHashData(hash, data.data(), static_cast<DWORD>(data.size()), 0) && CryptGetHashParam(hash, HP_HASHSIZE, reinterpret_cast<BYTE*>(&size), &sizeLength, 0) && size != 0) {
        digest.resize(size);
        if (!CryptGetHashParam(hash, HP_HASHVAL, digest.data(), &size, 0)) digest.clear();
    }
    CryptDestroyHash(hash);
    return digest;
}

Bytes littleEndian(Bytes b, std::size_t size) {
    b = leftPad(std::move(b), size);
    std::reverse(b.begin(), b.end());
    return b;
}

void appendBytes(Bytes& to, const void* data, std::size_t n) {
    const auto* p = static_cast<const std::uint8_t*>(data);
    to.insert(to.end(), p, p + n);
}

// A PUBLICKEYBLOB: the header, the key's size and exponent, then the modulus. Empty when the exponent does not fit in 32 bits (the system's limit).
Bytes capiPublicBlob(const Bytes& n, const Bytes& e) {
    if (e.size() > 4) return {};
    DWORD exponent = 0;
    for (const std::uint8_t b : e) exponent = (exponent << 8) | b;
    BLOBHEADER header{};
    header.bType = PUBLICKEYBLOB;
    header.bVersion = CUR_BLOB_VERSION;
    header.aiKeyAlg = CALG_RSA_KEYX;
    RSAPUBKEY key{};
    key.magic = 0x31415352;  // "RSA1"
    key.bitlen = static_cast<DWORD>(n.size() * 8);
    key.pubexp = exponent;
    Bytes blob;
    appendBytes(blob, &header, sizeof header);
    appendBytes(blob, &key, sizeof key);
    const Bytes modulus = littleEndian(n, n.size());
    blob.insert(blob.end(), modulus.begin(), modulus.end());
    return blob;
}

// A PRIVATEKEYBLOB: as above, then n, p, q, d mod (p-1), d mod (q-1), q^-1 mod p and d (the halves are half the modulus' size).
Bytes capiPrivateBlob(const Bytes& n, const Bytes& e, const Bytes& d, const Bytes& p, const Bytes& q, const Bytes& dp, const Bytes& dq, const Bytes& iq) {
    if (e.size() > 4) return {};
    const std::size_t size = n.size(), half = size / 2;
    DWORD exponent = 0;
    for (const std::uint8_t b : e) exponent = (exponent << 8) | b;
    BLOBHEADER header{};
    header.bType = PRIVATEKEYBLOB;
    header.bVersion = CUR_BLOB_VERSION;
    header.aiKeyAlg = CALG_RSA_KEYX;
    RSAPUBKEY key{};
    key.magic = 0x32415352;  // "RSA2"
    key.bitlen = static_cast<DWORD>(size * 8);
    key.pubexp = exponent;
    Bytes blob;
    appendBytes(blob, &header, sizeof header);
    appendBytes(blob, &key, sizeof key);
    for (const Bytes& part : {littleEndian(n, size), littleEndian(p, half), littleEndian(q, half), littleEndian(dp, half), littleEndian(dq, half), littleEndian(iq, half), littleEndian(d, size)}) {
        blob.insert(blob.end(), part.begin(), part.end());
    }
    return blob;
}

// AES-128, the forward direction only, which is all that CFB-8 needs. It is not CryptoAPI's: the system's CFB-8 is only in the newer providers, and keeps its
// state between calls in a way that differs between them, where this is a few lines that give the same bytes on every Windows (and that are tested against OpenSSL).
class SoftAes {
public:
    explicit SoftAes(const std::uint8_t* key) {
        std::uint8_t p = 1, q = 1;  // (the S-box from its definition: the inverse in GF(2^8), then the affine map)
        do {
            p = static_cast<std::uint8_t>(p ^ (p << 1) ^ ((p & 0x80) != 0 ? 0x1B : 0));
            q = static_cast<std::uint8_t>(q ^ (q << 1));
            q = static_cast<std::uint8_t>(q ^ (q << 2));
            q = static_cast<std::uint8_t>(q ^ (q << 4));
            if ((q & 0x80) != 0) q ^= 0x09;
            sbox_[p] = static_cast<std::uint8_t>(q ^ rotl(q, 1) ^ rotl(q, 2) ^ rotl(q, 3) ^ rotl(q, 4) ^ 0x63);
        } while (p != 1);
        sbox_[0] = 0x63;
        std::memcpy(round_, key, 16);
        std::uint8_t rcon = 1;
        for (int i = 16; i < 176; i += 4) {
            std::uint8_t t[4] = {round_[i - 4], round_[i - 3], round_[i - 2], round_[i - 1]};
            if (i % 16 == 0) {
                const std::uint8_t first = t[0];
                t[0] = static_cast<std::uint8_t>(sbox_[t[1]] ^ rcon);
                t[1] = sbox_[t[2]];
                t[2] = sbox_[t[3]];
                t[3] = sbox_[first];
                rcon = xtime(rcon);
            }
            for (int j = 0; j < 4; ++j) round_[i + j] = static_cast<std::uint8_t>(round_[i - 16 + j] ^ t[j]);
        }
    }

    void encryptBlock(const std::uint8_t* in, std::uint8_t* out) const {
        std::uint8_t s[16];
        for (int i = 0; i < 16; ++i) s[i] = static_cast<std::uint8_t>(in[i] ^ round_[i]);
        for (int round = 1; round <= 10; ++round) {
            std::uint8_t t[16];
            for (int c = 0; c < 4; ++c) {  // SubBytes and ShiftRows
                for (int r = 0; r < 4; ++r) t[4 * c + r] = sbox_[s[4 * ((c + r) & 3) + r]];
            }
            if (round != 10) {
                for (int c = 0; c < 4; ++c) {  // MixColumns
                    const std::uint8_t a0 = t[4 * c], a1 = t[4 * c + 1], a2 = t[4 * c + 2], a3 = t[4 * c + 3];
                    s[4 * c] = static_cast<std::uint8_t>(xtime(a0) ^ xtime(a1) ^ a1 ^ a2 ^ a3);
                    s[4 * c + 1] = static_cast<std::uint8_t>(a0 ^ xtime(a1) ^ xtime(a2) ^ a2 ^ a3);
                    s[4 * c + 2] = static_cast<std::uint8_t>(a0 ^ a1 ^ xtime(a2) ^ xtime(a3) ^ a3);
                    s[4 * c + 3] = static_cast<std::uint8_t>(xtime(a0) ^ a0 ^ a1 ^ a2 ^ xtime(a3));
                }
            } else {
                std::memcpy(s, t, 16);
            }
            for (int i = 0; i < 16; ++i) s[i] = static_cast<std::uint8_t>(s[i] ^ round_[16 * round + i]);
        }
        std::memcpy(out, s, 16);
    }

private:
    static std::uint8_t xtime(std::uint8_t x) { return static_cast<std::uint8_t>((x << 1) ^ ((x & 0x80) != 0 ? 0x1B : 0)); }
    static std::uint8_t rotl(std::uint8_t x, int k) { return static_cast<std::uint8_t>((x << k) | (x >> (8 - k))); }
    std::uint8_t sbox_[256] = {};
    std::uint8_t round_[176] = {};
};

#else

// ---- OpenSSL ------------------------------------------------------------------------------------------------------------------------------------------------

// OpenSSL reads the DER keys itself and does the arithmetic of RSA; only what it answers with has to be turned into text.
std::string sslError() {
    const unsigned long code = ERR_get_error();
    if (code == 0) return "no details";
    char text[256];
    ERR_error_string_n(code, text, sizeof text);
    return text;
}

struct KeyFree {
    void operator()(EVP_PKEY* key) const { EVP_PKEY_free(key); }
};
struct ContextFree {
    void operator()(EVP_PKEY_CTX* context) const { EVP_PKEY_CTX_free(context); }
};
struct DigestFree {
    void operator()(EVP_MD_CTX* context) const { EVP_MD_CTX_free(context); }
};

Bytes hashWith(const EVP_MD* algorithm, const Bytes& data) {
    Bytes digest(EVP_MAX_MD_SIZE);
    unsigned int size = 0;
    if (EVP_Digest(data.data(), data.size(), digest.data(), &size, algorithm, nullptr) != 1) return {};
    digest.resize(size);
    return digest;
}

#endif

}  // namespace

// ---- the public functions -----------------------------------------------------------------------------------------------------------------------------------

bool randomBytes(std::uint8_t* out, std::size_t n) {
#ifdef _WIN32
    const auto& cng = crypto_backend::bcryptApi();
    if (cng.available()) return NT_SUCCESS(cng.genRandom(nullptr, out, static_cast<ULONG>(n), BCRYPT_USE_SYSTEM_PREFERRED_RNG));
    if (n == 0) return true;
    const Provider provider(false);
    return provider.ok() && CryptGenRandom(provider.get(), static_cast<DWORD>(n), out) != FALSE;
#else
    return n <= static_cast<std::size_t>(INT_MAX) && RAND_bytes(out, static_cast<int>(n)) == 1;
#endif
}

Bytes sha1(const Bytes& data) {
#ifdef _WIN32
    const auto& cng = crypto_backend::bcryptApi();
    if (cng.available()) return cngHashWith(cng, BCRYPT_SHA1_ALGORITHM, data);
    return capiHashWith(CALG_SHA1, data, false);
#else
    return hashWith(EVP_sha1(), data);
#endif
}

Bytes sha256(const Bytes& data) {
#ifdef _WIN32
    const auto& cng = crypto_backend::bcryptApi();
    if (cng.available()) return cngHashWith(cng, BCRYPT_SHA256_ALGORITHM, data);
    return capiHashWith(FALCON_CALG_SHA_256, data, true);
#else
    return hashWith(EVP_sha256(), data);
#endif
}

std::string minecraftDigestHex(const Bytes& sha1Digest) {
    Bytes d = sha1Digest;
    if (d.empty()) return {};
    const bool negative = (d[0] & 0x80) != 0;
    if (negative) {  // two's complement: invert and add one
        for (std::uint8_t& b : d) b = static_cast<std::uint8_t>(~b);
        for (std::size_t i = d.size(); i-- > 0;) {
            if (++d[i] != 0) break;
        }
    }
    static const char* const kHex = "0123456789abcdef";
    std::string hex;
    for (const std::uint8_t b : d) {
        hex += kHex[b >> 4];
        hex += kHex[b & 15];
    }
    const std::size_t first = hex.find_first_not_of('0');
    hex = first == std::string::npos ? "0" : hex.substr(first);
    return negative ? "-" + hex : hex;
}

std::string sessionHash(const std::string& serverId, const Bytes& sharedSecret, const Bytes& serverPublicKey) {
    Bytes input(serverId.begin(), serverId.end());
    input.insert(input.end(), sharedSecret.begin(), sharedSecret.end());
    input.insert(input.end(), serverPublicKey.begin(), serverPublicKey.end());
    return minecraftDigestHex(sha1(input));
}

bool rsaEncrypt(const Bytes& publicKey, const Bytes& plain, Bytes& out, std::string& error) {
#ifdef _WIN32
    const auto& cng = crypto_backend::bcryptApi();
    if (!cng.available()) {
        // CryptoAPI (Windows XP and later): little-endian key blobs.
        Bytes n, e;
        if (!parsePublicKey(publicKey, n, e)) {
            error = "the server's public key cannot be read";
            return false;
        }
        if (plain.size() + 11 > n.size()) {
            error = "the key exchange failed (the data is too long for the key)";
            return false;
        }
        const Bytes blob = capiPublicBlob(n, e);
        const Provider provider(true);
        if (blob.empty() || !provider.ok()) {
            error = blob.empty() ? "the server's public key cannot be used" : "the system's RSA is not available (" + statusText(static_cast<long>(GetLastError())) + ")";
            return false;
        }
        HCRYPTKEY key = 0;
        if (!CryptImportKey(provider.get(), blob.data(), static_cast<DWORD>(blob.size()), 0, 0, &key)) {
            error = "the key exchange failed (" + statusText(static_cast<long>(GetLastError())) + ")";
            return false;
        }
        out.assign(n.size(), 0);
        std::copy(plain.begin(), plain.end(), out.begin());
        DWORD length = static_cast<DWORD>(plain.size());
        const bool ok = CryptEncrypt(key, 0, TRUE, 0, out.data(), &length, static_cast<DWORD>(out.size())) != FALSE;  // (PKCS#1 v1.5 by default)
        if (!ok) error = "the key exchange failed (" + statusText(static_cast<long>(GetLastError())) + ")";
        CryptDestroyKey(key);
        if (!ok) return false;
        out.resize(length);
        std::reverse(out.begin(), out.end());  // (CryptoAPI writes numbers little-endian)
        return true;
    }
    // CNG (Windows Vista and later).
    Bytes n, e;
    if (!parsePublicKey(publicKey, n, e)) {
        error = "the server's public key cannot be read";
        return false;
    }
    const Bytes blob = rsaBlob(false, n, e, {}, {});
    BCRYPT_ALG_HANDLE alg = nullptr;
    NTSTATUS status = cng.openAlgorithmProvider(&alg, BCRYPT_RSA_ALGORITHM, nullptr, 0);
    if (!NT_SUCCESS(status)) {
        error = "the system's RSA is not available (" + statusText(status) + ")";
        return false;
    }
    BCRYPT_KEY_HANDLE key = nullptr;
    status = cng.importKeyPair(alg, nullptr, BCRYPT_RSAPUBLIC_BLOB, &key, const_cast<PUCHAR>(blob.data()), static_cast<ULONG>(blob.size()), 0);
    bool ok = false;
    if (NT_SUCCESS(status)) {
        out.assign(n.size() + 16, 0);
        ULONG written = 0;
        status = cng.encrypt(key, const_cast<PUCHAR>(plain.data()), static_cast<ULONG>(plain.size()), nullptr, nullptr, 0, out.data(), static_cast<ULONG>(out.size()), &written, BCRYPT_PAD_PKCS1);
        if (NT_SUCCESS(status)) {
            out.resize(written);
            ok = true;
        }
        cng.destroyKey(key);
    }
    if (!ok) error = "the key exchange failed (" + statusText(status) + ")";
    cng.closeAlgorithmProvider(alg, 0);
    return ok;
#else
    const unsigned char* cursor = publicKey.data();
    const std::unique_ptr<EVP_PKEY, KeyFree> key(d2i_PUBKEY(nullptr, &cursor, static_cast<long>(publicKey.size())));
    if (!key) {
        error = "the server's public key cannot be read";
        return false;
    }
    const std::unique_ptr<EVP_PKEY_CTX, ContextFree> context(EVP_PKEY_CTX_new(key.get(), nullptr));
    if (!context || EVP_PKEY_encrypt_init(context.get()) != 1 || EVP_PKEY_CTX_set_rsa_padding(context.get(), RSA_PKCS1_PADDING) <= 0) {
        error = "the key exchange failed (" + sslError() + ")";
        return false;
    }
    std::size_t size = 0;
    if (EVP_PKEY_encrypt(context.get(), nullptr, &size, plain.data(), plain.size()) != 1) {
        error = "the key exchange failed (" + sslError() + ")";
        return false;
    }
    out.assign(size, 0);
    if (EVP_PKEY_encrypt(context.get(), out.data(), &size, plain.data(), plain.size()) != 1) {
        error = "the key exchange failed (" + sslError() + ")";
        return false;
    }
    out.resize(size);
    return true;
#endif
}

bool rsaSign(const Bytes& privateKey, const Bytes& message, Bytes& signature, std::string& error) {
#ifdef _WIN32
    const auto& cng = crypto_backend::bcryptApi();
    if (!cng.available()) {
        // CryptoAPI: all the numbers of the key, in a PRIVATEKEYBLOB.
        Bytes n, e, d, p, q, dp, dq, iq;
        if (!parsePrivateKeyFull(privateKey, n, e, d, p, q, dp, dq, iq)) {
            error = "the private key cannot be read";
            return false;
        }
        const Bytes blob = capiPrivateBlob(n, e, d, p, q, dp, dq, iq);
        const Provider provider(true);
        if (blob.empty() || !provider.ok()) {
            error = blob.empty() ? "the private key cannot be used" : "the system's RSA is not available (" + statusText(static_cast<long>(GetLastError())) + ")";
            return false;
        }
        HCRYPTKEY key = 0;
        if (!CryptImportKey(provider.get(), blob.data(), static_cast<DWORD>(blob.size()), 0, 0, &key)) {
            error = "signing failed (" + statusText(static_cast<long>(GetLastError())) + ")";
            return false;
        }
        bool ok = false;
        HCRYPTHASH hash = 0;
        if (CryptCreateHash(provider.get(), FALCON_CALG_SHA_256, 0, 0, &hash)) {
            DWORD length = 0;
            if (CryptHashData(hash, message.data(), static_cast<DWORD>(message.size()), 0) &&
                CryptSignHashA(hash, AT_KEYEXCHANGE, nullptr, 0, nullptr, &length) && length != 0) {  // (the key imported above is the one it signs with)
                signature.assign(length, 0);
                if (CryptSignHashA(hash, AT_KEYEXCHANGE, nullptr, 0, signature.data(), &length)) {
                    signature.resize(length);
                    std::reverse(signature.begin(), signature.end());  // (little-endian, like every number of CryptoAPI)
                    ok = true;
                }
            }
            if (!ok) error = "signing failed (" + statusText(static_cast<long>(GetLastError())) + ")";
            CryptDestroyHash(hash);
        } else {
            error = "the system's SHA-256 is not available (" + statusText(static_cast<long>(GetLastError())) + ")";
        }
        CryptDestroyKey(key);
        return ok;
    }
    // CNG.
    Bytes n, e, p, q;
    if (!parsePrivateKey(privateKey, n, e, p, q)) {
        error = "the private key cannot be read";
        return false;
    }
    const Bytes blob = rsaBlob(true, n, e, p, q);
    const Bytes digest = cngHashWith(cng, BCRYPT_SHA256_ALGORITHM, message);
    if (digest.empty()) {
        error = "the system's SHA-256 is not available";
        return false;
    }
    BCRYPT_ALG_HANDLE alg = nullptr;
    NTSTATUS status = cng.openAlgorithmProvider(&alg, BCRYPT_RSA_ALGORITHM, nullptr, 0);
    if (!NT_SUCCESS(status)) {
        error = "the system's RSA is not available (" + statusText(status) + ")";
        return false;
    }
    BCRYPT_KEY_HANDLE key = nullptr;
    status = cng.importKeyPair(alg, nullptr, BCRYPT_RSAPRIVATE_BLOB, &key, const_cast<PUCHAR>(blob.data()), static_cast<ULONG>(blob.size()), 0);
    bool ok = false;
    if (NT_SUCCESS(status)) {
        BCRYPT_PKCS1_PADDING_INFO padding{};
        padding.pszAlgId = BCRYPT_SHA256_ALGORITHM;
        signature.assign(n.size() + 16, 0);
        ULONG written = 0;
        status = cng.signHash(key, &padding, const_cast<PUCHAR>(digest.data()), static_cast<ULONG>(digest.size()), signature.data(), static_cast<ULONG>(signature.size()), &written, BCRYPT_PAD_PKCS1);
        if (NT_SUCCESS(status)) {
            signature.resize(written);
            ok = true;
        }
        cng.destroyKey(key);
    }
    if (!ok) error = "signing failed (" + statusText(status) + ")";
    cng.closeAlgorithmProvider(alg, 0);
    return ok;
#else
    const unsigned char* cursor = privateKey.data();
    const std::unique_ptr<EVP_PKEY, KeyFree> key(d2i_AutoPrivateKey(nullptr, &cursor, static_cast<long>(privateKey.size())));  // (PKCS#8 or PKCS#1)
    if (!key) {
        error = "the private key cannot be read";
        return false;
    }
    const std::unique_ptr<EVP_MD_CTX, DigestFree> context(EVP_MD_CTX_new());
    std::size_t size = 0;
    if (!context || EVP_DigestSignInit(context.get(), nullptr, EVP_sha256(), nullptr, key.get()) != 1 ||
        EVP_DigestSign(context.get(), nullptr, &size, message.data(), message.size()) != 1) {
        error = "signing failed (" + sslError() + ")";
        return false;
    }
    signature.assign(size, 0);
    if (EVP_DigestSign(context.get(), signature.data(), &size, message.data(), message.size()) != 1) {
        error = "signing failed (" + sslError() + ")";
        return false;
    }
    signature.resize(size);  // (PKCS#1 v1.5 padding, the default for an RSA key)
    return true;
#endif
}

// ---- Cfb8 ---------------------------------------------------------------------------------------------------------------------------------------------------

Cfb8::~Cfb8() {
#ifdef _WIN32
    if (alg_ != nullptr) {  // CNG (key_ is a BCRYPT_KEY_HANDLE, alg_ the algorithm provider)
        const auto& cng = crypto_backend::bcryptApi();
        if (key_ != nullptr) cng.destroyKey(static_cast<BCRYPT_KEY_HANDLE>(key_));
        cng.closeAlgorithmProvider(static_cast<BCRYPT_ALG_HANDLE>(alg_), 0);
    } else {
        delete static_cast<SoftAes*>(key_);  // (without bcrypt.dll the AES is the built-in one: see SoftAes)
    }
#else
    // (alg_ is the context that encrypts and key_ the one that decrypts: a stream in CFB mode goes one way, and each of the two directions has its own Cfb8)
    if (alg_ != nullptr) EVP_CIPHER_CTX_free(static_cast<EVP_CIPHER_CTX*>(alg_));
    if (key_ != nullptr) EVP_CIPHER_CTX_free(static_cast<EVP_CIPHER_CTX*>(key_));
#endif
}

bool Cfb8::init(const std::uint8_t* key, const std::uint8_t* iv) {
#ifdef _WIN32
    const auto& cng = crypto_backend::bcryptApi();
    if (cng.available()) {
        BCRYPT_ALG_HANDLE alg = nullptr;
        if (NT_SUCCESS(cng.openAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, nullptr, 0))) {
            ULONG feedback = 1;  // one byte of feedback: CFB-8
            bool ok = NT_SUCCESS(cng.setProperty(alg, BCRYPT_CHAINING_MODE, reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_CFB)), sizeof(BCRYPT_CHAIN_MODE_CFB), 0)) &&
                      NT_SUCCESS(cng.setProperty(alg, BCRYPT_MESSAGE_BLOCK_LENGTH, reinterpret_cast<PUCHAR>(&feedback), sizeof feedback, 0));
            BCRYPT_KEY_HANDLE handle = nullptr;
            if (ok) ok = NT_SUCCESS(cng.generateSymmetricKey(alg, &handle, nullptr, 0, const_cast<PUCHAR>(key), 16, 0));
            if (ok) {
                alg_ = alg;
                key_ = handle;
                std::copy(iv, iv + 16, iv_);
                return true;
            }
            cng.closeAlgorithmProvider(alg, 0);
        }
    }
    // No bcrypt.dll (Windows XP) or CNG refused: the built-in AES-128.
    SoftAes* cipher = new (std::nothrow) SoftAes(key);
    if (cipher == nullptr) return false;
    delete static_cast<SoftAes*>(key_);
    alg_ = nullptr;
    key_ = cipher;
    std::copy(iv, iv + 16, iv_);
    return true;
#else
    EVP_CIPHER_CTX* encrypting = EVP_CIPHER_CTX_new();
    EVP_CIPHER_CTX* decrypting = EVP_CIPHER_CTX_new();
    const bool ok = encrypting != nullptr && decrypting != nullptr &&
                    EVP_EncryptInit_ex(encrypting, EVP_aes_128_cfb8(), nullptr, key, iv) == 1 &&
                    EVP_DecryptInit_ex(decrypting, EVP_aes_128_cfb8(), nullptr, key, iv) == 1;
    if (!ok) {
        EVP_CIPHER_CTX_free(encrypting);
        EVP_CIPHER_CTX_free(decrypting);
        return false;
    }
    alg_ = encrypting;
    key_ = decrypting;
    return true;
#endif
}

void Cfb8::process(std::uint8_t* data, std::size_t n, bool encrypt) {
#ifdef _WIN32
    if (alg_ != nullptr) {  // CNG
        if (key_ == nullptr || n == 0) return;
        const auto& cng = crypto_backend::bcryptApi();
        const std::vector<std::uint8_t> input(data, data + n);  // (the system wants its own input and output apart to be safe)
        ULONG written = 0;
        const auto handle = static_cast<BCRYPT_KEY_HANDLE>(key_);
        if (encrypt) cng.encrypt(handle, const_cast<PUCHAR>(input.data()), static_cast<ULONG>(n), nullptr, iv_, 16, data, static_cast<ULONG>(n), &written, 0);
        else cng.decrypt(handle, const_cast<PUCHAR>(input.data()), static_cast<ULONG>(n), nullptr, iv_, 16, data, static_cast<ULONG>(n), &written, 0);
        return;
    }
    if (key_ == nullptr || n == 0) return;
    const SoftAes& cipher = *static_cast<const SoftAes*>(key_);
    for (std::size_t i = 0; i < n; ++i) {
        std::uint8_t block[16];
        cipher.encryptBlock(iv_, block);  // (CFB-8 only ever runs the block cipher forward, to encrypt as well as to decrypt)
        const std::uint8_t in = data[i];
        const std::uint8_t out = static_cast<std::uint8_t>(in ^ block[0]);
        const std::uint8_t feedback = encrypt ? out : in;  // (the ciphertext byte goes into the register)
        std::memmove(iv_, iv_ + 1, 15);
        iv_[15] = feedback;
        data[i] = out;
    }
#else
    if (key_ == nullptr || n == 0) return;
    EVP_CIPHER_CTX* context = static_cast<EVP_CIPHER_CTX*>(encrypt ? alg_ : key_);
    int written = 0;
    // (in place is allowed for a stream mode; a chunk is far below the 2 GB an int holds)
    if (encrypt) EVP_EncryptUpdate(context, data, &written, data, static_cast<int>(n));
    else EVP_DecryptUpdate(context, data, &written, data, static_cast<int>(n));
#endif
}

}  // namespace falcon::net
