#pragma once

// CNG (bcrypt.dll) loaded at run time. Windows Vista and later carry it; Windows XP does not, and an executable that
// imports a BCrypt function from bcrypt.lib cannot load there. Every caller asks `available()` (true when bcrypt.dll
// and every function it uses resolved), and falls back to CryptoAPI (advapi32, Windows 2000/XP and later) when it is not.
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>

#ifndef NT_SUCCESS
#define NT_SUCCESS(status) (((NTSTATUS)(status)) >= 0)
#endif

#include <cstdlib>

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcast-function-type"
#endif

namespace falcon::crypto_backend {

struct BcryptApi {
    decltype(&::BCryptGenRandom) genRandom = nullptr;
    decltype(&::BCryptOpenAlgorithmProvider) openAlgorithmProvider = nullptr;
    decltype(&::BCryptCloseAlgorithmProvider) closeAlgorithmProvider = nullptr;
    decltype(&::BCryptGetProperty) getProperty = nullptr;
    decltype(&::BCryptCreateHash) createHash = nullptr;
    decltype(&::BCryptHashData) hashData = nullptr;
    decltype(&::BCryptFinishHash) finishHash = nullptr;
    decltype(&::BCryptDestroyHash) destroyHash = nullptr;
    decltype(&::BCryptImportKeyPair) importKeyPair = nullptr;
    decltype(&::BCryptEncrypt) encrypt = nullptr;
    decltype(&::BCryptDecrypt) decrypt = nullptr;
    decltype(&::BCryptDestroyKey) destroyKey = nullptr;
    decltype(&::BCryptSignHash) signHash = nullptr;
    decltype(&::BCryptSetProperty) setProperty = nullptr;
    decltype(&::BCryptGenerateSymmetricKey) generateSymmetricKey = nullptr;

    [[nodiscard]] bool available() const {
        return genRandom != nullptr && openAlgorithmProvider != nullptr && closeAlgorithmProvider != nullptr && getProperty != nullptr && createHash != nullptr &&
               hashData != nullptr && finishHash != nullptr && destroyHash != nullptr && importKeyPair != nullptr && encrypt != nullptr && decrypt != nullptr &&
               destroyKey != nullptr && signHash != nullptr && setProperty != nullptr && generateSymmetricKey != nullptr;
    }
};

inline const BcryptApi& bcryptApi() {
    static const BcryptApi api = [] {
        BcryptApi a;
        if (std::getenv("FALCON_NO_BCRYPT") != nullptr) return a;  // (test aid: exercise the CryptoAPI fallback on a system that has bcrypt.dll)
        const HMODULE module = LoadLibraryW(L"bcrypt.dll");
        if (module == nullptr) return a;
        const auto load = [module](const char* name) { return GetProcAddress(module, name); };
        a.genRandom = reinterpret_cast<decltype(a.genRandom)>(load("BCryptGenRandom"));
        a.openAlgorithmProvider = reinterpret_cast<decltype(a.openAlgorithmProvider)>(load("BCryptOpenAlgorithmProvider"));
        a.closeAlgorithmProvider = reinterpret_cast<decltype(a.closeAlgorithmProvider)>(load("BCryptCloseAlgorithmProvider"));
        a.getProperty = reinterpret_cast<decltype(a.getProperty)>(load("BCryptGetProperty"));
        a.createHash = reinterpret_cast<decltype(a.createHash)>(load("BCryptCreateHash"));
        a.hashData = reinterpret_cast<decltype(a.hashData)>(load("BCryptHashData"));
        a.finishHash = reinterpret_cast<decltype(a.finishHash)>(load("BCryptFinishHash"));
        a.destroyHash = reinterpret_cast<decltype(a.destroyHash)>(load("BCryptDestroyHash"));
        a.importKeyPair = reinterpret_cast<decltype(a.importKeyPair)>(load("BCryptImportKeyPair"));
        a.encrypt = reinterpret_cast<decltype(a.encrypt)>(load("BCryptEncrypt"));
        a.decrypt = reinterpret_cast<decltype(a.decrypt)>(load("BCryptDecrypt"));
        a.destroyKey = reinterpret_cast<decltype(a.destroyKey)>(load("BCryptDestroyKey"));
        a.signHash = reinterpret_cast<decltype(a.signHash)>(load("BCryptSignHash"));
        a.setProperty = reinterpret_cast<decltype(a.setProperty)>(load("BCryptSetProperty"));
        a.generateSymmetricKey = reinterpret_cast<decltype(a.generateSymmetricKey)>(load("BCryptGenerateSymmetricKey"));
        return a;
    }();
    return api;
}

}  // namespace falcon::crypto_backend

#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#endif
