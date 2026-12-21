#include "sha1.hpp"

#include "util.hpp"

#ifdef _WIN32
#include "falcon/platform/bcrypt_runtime.hpp"
#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>
#else
#include <openssl/evp.h>
#endif

#include <fstream>
#include <vector>

namespace launcher {

namespace {

#ifndef _WIN32

// Incremental SHA-1 or SHA-256 on OpenSSL.
class Digest {
public:
    explicit Digest(bool sha256 = false) : size_(sha256 ? 32 : 20), context_(EVP_MD_CTX_new()) {
        if (context_ != nullptr && EVP_DigestInit_ex(context_, sha256 ? EVP_sha256() : EVP_sha1(), nullptr) != 1) {
            EVP_MD_CTX_free(context_);
            context_ = nullptr;
        }
    }
    ~Digest() {
        if (context_ != nullptr) EVP_MD_CTX_free(context_);
    }
    Digest(const Digest&) = delete;
    Digest& operator=(const Digest&) = delete;
    void add(const void* data, std::size_t size) {
        if (context_ != nullptr && size > 0) EVP_DigestUpdate(context_, data, size);
    }
    std::string finish() {
        unsigned char digest[EVP_MAX_MD_SIZE] = {};
        unsigned int length = 0;
        if (context_ == nullptr || EVP_DigestFinal_ex(context_, digest, &length) != 1 || length != size_) return {};
        return toHex(digest, size_);
    }

private:
    std::size_t size_;
    EVP_MD_CTX* context_ = nullptr;
};

#else

#ifndef MS_ENH_RSA_AES_PROV_XP_A
#define MS_ENH_RSA_AES_PROV_XP_A "Microsoft Enhanced RSA and AES Cryptographic Provider (Prototype)"  // (XP before SP3, XP x64)
#endif

// Incremental SHA-1 or SHA-256: CNG (bcrypt.dll) when the system has it (Vista and later), else CryptoAPI (advapi32, XP and later).
class Digest {
public:
    explicit Digest(bool sha256 = false) : size_(sha256 ? 32 : 20) {
        const auto& cng = falcon::crypto_backend::bcryptApi();
        if (cng.available() && cng.openAlgorithmProvider(&alg_, sha256 ? BCRYPT_SHA256_ALGORITHM : BCRYPT_SHA1_ALGORITHM, nullptr, 0) == 0) {
            if (cng.createHash(alg_, &hash_, nullptr, 0, nullptr, 0, 0) == 0) {
                cngMode_ = true;
                return;
            }
            cng.closeAlgorithmProvider(alg_, 0);
            alg_ = nullptr;
        }
        if (!CryptAcquireContextA(&provider_, nullptr, nullptr, PROV_RSA_AES, CRYPT_VERIFYCONTEXT)) {
            provider_ = 0;
            if (!CryptAcquireContextA(&provider_, nullptr, MS_ENH_RSA_AES_PROV_XP_A, PROV_RSA_AES, CRYPT_VERIFYCONTEXT)) {
                provider_ = 0;
                if (sha256 || !CryptAcquireContextA(&provider_, nullptr, nullptr, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT)) {
                    provider_ = 0;
                    return;
                }
            }
        }
        if (!CryptCreateHash(provider_, sha256 ? 0x0000800c : CALG_SHA1, 0, 0, &capiHash_)) capiHash_ = 0;  // (0x800c is CALG_SHA_256: older headers lack it)
    }
    ~Digest() {
        if (cngMode_) {
            const auto& cng = falcon::crypto_backend::bcryptApi();
            if (hash_ != nullptr) cng.destroyHash(hash_);
            if (alg_ != nullptr) cng.closeAlgorithmProvider(alg_, 0);
        } else {
            if (capiHash_ != 0) CryptDestroyHash(capiHash_);
            if (provider_ != 0) CryptReleaseContext(provider_, 0);
        }
    }
    Digest(const Digest&) = delete;
    Digest& operator=(const Digest&) = delete;
    void add(const void* data, std::size_t size) {
        if (cngMode_) {
            if (hash_ != nullptr && size > 0) falcon::crypto_backend::bcryptApi().hashData(hash_, static_cast<PUCHAR>(const_cast<void*>(data)), static_cast<ULONG>(size), 0);
        } else if (capiHash_ != 0 && size > 0) {
            CryptHashData(capiHash_, static_cast<const BYTE*>(data), static_cast<DWORD>(size), 0);
        }
    }
    std::string finish() {
        unsigned char digest[32] = {};
        if (cngMode_) {
            if (hash_ == nullptr || falcon::crypto_backend::bcryptApi().finishHash(hash_, digest, static_cast<ULONG>(size_), 0) != 0) return {};
        } else {
            DWORD length = static_cast<DWORD>(size_);
            if (capiHash_ == 0 || !CryptGetHashParam(capiHash_, HP_HASHVAL, digest, &length, 0) || length != size_) return {};
        }
        return toHex(digest, size_);
    }

private:
    std::size_t size_;
    bool cngMode_ = false;
    BCRYPT_ALG_HANDLE alg_ = nullptr;
    BCRYPT_HASH_HANDLE hash_ = nullptr;
    HCRYPTPROV provider_ = 0;
    HCRYPTHASH capiHash_ = 0;
};

#endif

std::string fileDigest(const std::filesystem::path& file, bool sha256) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return {};
    Digest h(sha256);
    std::vector<char> buffer(256 * 1024);
    while (in) {
        in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        h.add(buffer.data(), static_cast<std::size_t>(in.gcount()));
    }
    return h.finish();
}

}  // namespace

std::string sha1Hex(std::string_view data) {
    Digest h;
    h.add(data.data(), data.size());
    return h.finish();
}

std::string sha1FileHex(const std::filesystem::path& file) { return fileDigest(file, false); }

std::string sha256Hex(std::string_view data) {
    Digest h(true);
    h.add(data.data(), data.size());
    return h.finish();
}

std::string sha256FileHex(const std::filesystem::path& file) { return fileDigest(file, true); }

}  // namespace launcher
