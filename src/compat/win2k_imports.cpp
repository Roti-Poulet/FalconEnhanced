// Windows 2000 (NT 5.0) support for 32-bit MinGW builds.
//
// Some functions that Falcon, GLFW or the MinGW runtime call do not exist in the DLLs of Windows 2000, and a
// program that imports one of them is refused by the loader. This file defines, for each of them, both the symbol
// (_Name@N) and the import pointer (__imp__Name@N) that the import library would otherwise provide, so the exe
// has no static import of it. At run time each one forwards to the system DLL when the DLL exports the function
// (Windows XP and later), and otherwise runs the replacement written here.
//
// The object file has to be linked into the exe itself (not through a static library), ahead of the import
// libraries: see FALCON_WIN2000 in CMakeLists.txt.
//
// Setting the environment variable FALCON_W2K_FALLBACK forces the replacements on a newer system (test aid).

#if !defined(_WIN32) || defined(_WIN64) || !defined(__GNUC__)
#error "win2k_imports.cpp is for 32-bit MinGW builds only (there is no 64-bit Windows 2000)"
#endif

#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0501  // only so that the headers declare the functions replaced here
#undef WINVER
#define WINVER 0x0501
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <windns.h>
#include <wincrypt.h>

#include <cerrno>
#include <cstdint>
#include <cstring>

#pragma GCC diagnostic ignored "-Wcast-function-type"
#pragma GCC diagnostic ignored "-Warray-bounds"  // (a false positive inside MinGW's NtCurrentTeb)

// Defines _name (a jump to the replacement) and __imp__name (a pointer to it). `symbol` is the decorated name
// without its leading underscore.
#define FALCON_IMPORT(symbol, target)          \
    asm(".text\n"                              \
        ".globl _" symbol "\n"                 \
        "_" symbol ":\n"                       \
        "    jmp _" target "\n"                \
        ".section .data$falcon_w2k,\"w\"\n"    \
        ".balign 4\n"                          \
        ".globl __imp__" symbol "\n"           \
        "__imp__" symbol ":\n"                 \
        "    .long _" target "\n"              \
        ".text\n")

namespace {

// The function `name` of the system's `dll`, or null when this Windows does not have it. Looked up once per slot.
// (No function-local static with a guard: these can be called before the C++ runtime is ready.)
// (An address no function has; a constant, so that the slots are set up without running any code.)
#define kNotLookedUp reinterpret_cast<void*>(1)

void* lookUp(void* volatile& slot, const char* dll, const char* name) {
    void* found = slot;
    if (found != kNotLookedUp) return found;
    const DWORD error = GetLastError();
    found = nullptr;
    char forced[2];
    if (GetEnvironmentVariableA("FALCON_W2K_FALLBACK", forced, sizeof(forced)) == 0) {
        HMODULE module = GetModuleHandleA(dll);
        if (module == nullptr) module = LoadLibraryA(dll);
        if (module != nullptr) found = reinterpret_cast<void*>(GetProcAddress(module, name));
    }
    SetLastError(error);
    InterlockedExchangePointer(const_cast<PVOID volatile*>(&slot), found);  // (two threads at once find the same answer)
    return found;
}

}  // namespace

// Declares `system`: the system's own function, or null.
#define FALCON_SYSTEM(dll, name)                          \
    static void* volatile slot = kNotLookedUp;         \
    const auto system = reinterpret_cast<decltype(&::name)>(lookUp(slot, dll, #name))

// ---------------------------------------------------------------------------
// kernel32
// ---------------------------------------------------------------------------

// Vectored exception handling does not exist on Windows 2000. The only user in this program is the MinGW thread
// library, whose handler swallows the "set thread name" exception meant for debuggers; the replacement hands out a
// handle and never calls the handler.
extern "C" __attribute__((used)) PVOID WINAPI w2k_AddVectoredExceptionHandler(ULONG first, PVECTORED_EXCEPTION_HANDLER handler) {
    FALCON_SYSTEM("kernel32.dll", AddVectoredExceptionHandler);
    if (system != nullptr) return system(first, handler);
    return reinterpret_cast<PVOID>(handler);
}
FALCON_IMPORT("AddVectoredExceptionHandler@8", "w2k_AddVectoredExceptionHandler@8");

extern "C" __attribute__((used)) ULONG WINAPI w2k_RemoveVectoredExceptionHandler(PVOID handle) {
    FALCON_SYSTEM("kernel32.dll", RemoveVectoredExceptionHandler);
    if (system != nullptr) return system(handle);
    return handle != nullptr ? 1 : 0;
}
FALCON_IMPORT("RemoveVectoredExceptionHandler@4", "w2k_RemoveVectoredExceptionHandler@4");

// No way to join the parent's console on Windows 2000: the game then behaves as when started by double-click.
extern "C" __attribute__((used)) BOOL WINAPI w2k_AttachConsole(DWORD process) {
    FALCON_SYSTEM("kernel32.dll", AttachConsole);
    if (system != nullptr) return system(process);
    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE;
}
FALCON_IMPORT("AttachConsole@4", "w2k_AttachConsole@4");

namespace {

// The module that contains `address`, or null.
HMODULE moduleAt(const void* address) {
    MEMORY_BASIC_INFORMATION info;
    if (VirtualQuery(address, &info, sizeof(info)) == 0 || info.AllocationBase == nullptr) return nullptr;
    const HMODULE module = static_cast<HMODULE>(info.AllocationBase);
    char path[MAX_PATH];
    return GetModuleFileNameA(module, path, MAX_PATH) != 0 ? module : nullptr;  // (a heap or a stack has no file name)
}

// What GetModuleHandleEx does with a module once it is found: takes a reference unless told not to.
BOOL returnModule(DWORD flags, HMODULE found, HMODULE* out) {
    if (found != nullptr && (flags & GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT) == 0) {
        // (PIN is approximated by one extra reference.) The exe itself is never unloaded.
        if (found != GetModuleHandleW(nullptr)) {
            wchar_t path[MAX_PATH];
            const DWORD length = GetModuleFileNameW(found, path, MAX_PATH);
            found = length != 0 && length < MAX_PATH ? LoadLibraryW(path) : nullptr;
        }
    }
    *out = found;
    if (found != nullptr) return TRUE;
    SetLastError(ERROR_MOD_NOT_FOUND);
    return FALSE;
}

}  // namespace

extern "C" __attribute__((used)) BOOL WINAPI w2k_GetModuleHandleExA(DWORD flags, LPCSTR name, HMODULE* module) {
    FALCON_SYSTEM("kernel32.dll", GetModuleHandleExA);
    if (system != nullptr) return system(flags, name, module);
    if (module == nullptr) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    const bool fromAddress = (flags & GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS) != 0;
    return returnModule(flags, fromAddress ? moduleAt(name) : GetModuleHandleA(name), module);
}
FALCON_IMPORT("GetModuleHandleExA@12", "w2k_GetModuleHandleExA@12");

extern "C" __attribute__((used)) BOOL WINAPI w2k_GetModuleHandleExW(DWORD flags, LPCWSTR name, HMODULE* module) {
    FALCON_SYSTEM("kernel32.dll", GetModuleHandleExW);
    if (system != nullptr) return system(flags, name, module);
    if (module == nullptr) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    const bool fromAddress = (flags & GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS) != 0;
    return returnModule(flags, fromAddress ? moduleAt(name) : GetModuleHandleW(name), module);
}
FALCON_IMPORT("GetModuleHandleExW@12", "w2k_GetModuleHandleExW@12");

// Follows the chain of saved frame pointers, within this thread's stack. Code built without frame pointers
// shortens the trace; it is only used for the crash report.
extern "C" __attribute__((used, noinline, optimize("no-omit-frame-pointer"))) USHORT WINAPI w2k_RtlCaptureStackBackTrace(ULONG skip, ULONG capture, PVOID* frames, PULONG hash) {
    using Function = USHORT(WINAPI*)(ULONG, ULONG, PVOID*, PULONG);
    static void* volatile slot = kNotLookedUp;
    const auto system = reinterpret_cast<Function>(lookUp(slot, "kernel32.dll", "RtlCaptureStackBackTrace"));
    if (system != nullptr) return system(skip + 1, capture, frames, hash);  // (+1: this function's own frame)

    const NT_TIB* tib = reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
    const std::uintptr_t low = reinterpret_cast<std::uintptr_t>(tib->StackLimit);
    const std::uintptr_t high = reinterpret_cast<std::uintptr_t>(tib->StackBase);
    std::uintptr_t frame = reinterpret_cast<std::uintptr_t>(__builtin_frame_address(0));
    USHORT count = 0;
    ULONG sum = 0;
    while (count < capture && frame >= low && frame + 2 * sizeof(void*) <= high && (frame & 3) == 0) {
        void* const* const saved = reinterpret_cast<void* const*>(frame);  // {caller's frame, return address}
        if (saved[1] == nullptr) break;
        if (skip > 0) {
            --skip;
        } else {
            frames[count++] = saved[1];
            sum += static_cast<ULONG>(reinterpret_cast<std::uintptr_t>(saved[1]));
        }
        const std::uintptr_t next = reinterpret_cast<std::uintptr_t>(saved[0]);
        if (next <= frame) break;  // (the stack grows down: callers are higher)
        frame = next;
    }
    if (hash != nullptr) *hash = sum;
    return count;
}
FALCON_IMPORT("RtlCaptureStackBackTrace@16", "w2k_RtlCaptureStackBackTrace@16");

// ---------------------------------------------------------------------------
// msvcrt
// ---------------------------------------------------------------------------

namespace {

int digitValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'z') return c - 'a' + 10;
    if (c >= 'A' && c <= 'Z') return c - 'A' + 10;
    return 36;
}

// The common part of strtoi64 / strtoui64: the magnitude, the sign, and whether it overflowed 64 bits.
unsigned long long parseInteger(const char* text, char** end, int base, bool& negative, bool& overflow) {
    negative = overflow = false;
    if (end != nullptr) *end = const_cast<char*>(text);
    if (text == nullptr || base < 0 || base == 1 || base > 36) {
        errno = EINVAL;
        return 0;
    }
    const char* p = text;
    while (*p == ' ' || (*p >= '\t' && *p <= '\r')) ++p;
    if (*p == '+' || *p == '-') negative = *p++ == '-';
    if ((base == 0 || base == 16) && p[0] == '0' && (p[1] == 'x' || p[1] == 'X') && digitValue(p[2]) < 16) {
        p += 2;
        base = 16;
    } else if (base == 0) {
        base = p[0] == '0' ? 8 : 10;
    }
    unsigned long long value = 0;
    const unsigned long long radix = static_cast<unsigned long long>(base);
    const char* const first = p;
    for (; digitValue(*p) < base; ++p) {
        const unsigned long long digit = static_cast<unsigned long long>(digitValue(*p));
        if (value > (~0ULL - digit) / radix) overflow = true;
        else value = value * radix + digit;
    }
    if (p != first && end != nullptr) *end = const_cast<char*>(p);
    return value;
}

}  // namespace

extern "C" __attribute__((used)) long long w2k_strtoi64(const char* text, char** end, int base) {
    using Function = long long (*)(const char*, char**, int);
    static void* volatile slot = kNotLookedUp;
    if (const auto system = reinterpret_cast<Function>(lookUp(slot, "msvcrt.dll", "_strtoi64"))) return system(text, end, base);
    bool negative, overflow;
    const unsigned long long value = parseInteger(text, end, base, negative, overflow);
    const unsigned long long limit = negative ? 0x8000000000000000ULL : 0x7FFFFFFFFFFFFFFFULL;
    if (overflow || value > limit) {
        errno = ERANGE;
        return static_cast<long long>(limit);
    }
    return static_cast<long long>(negative ? 0ULL - value : value);
}
// (strtoll is a second name of the same msvcrt function in MinGW's import library.)
FALCON_IMPORT("_strtoi64", "w2k_strtoi64");
FALCON_IMPORT("strtoll", "w2k_strtoi64");

extern "C" __attribute__((used)) unsigned long long w2k_strtoui64(const char* text, char** end, int base) {
    using Function = unsigned long long (*)(const char*, char**, int);
    static void* volatile slot = kNotLookedUp;
    if (const auto system = reinterpret_cast<Function>(lookUp(slot, "msvcrt.dll", "_strtoui64"))) return system(text, end, base);
    bool negative, overflow;
    const unsigned long long value = parseInteger(text, end, base, negative, overflow);
    if (overflow) {
        errno = ERANGE;
        return ~0ULL;
    }
    return negative ? 0ULL - value : value;
}
FALCON_IMPORT("_strtoui64", "w2k_strtoui64");
FALCON_IMPORT("strtoull", "w2k_strtoui64");

// rand_s is what std::random_device uses. Both msvcrt's and MinGW's stand-in need advapi32's RtlGenRandom (exported as
// SystemFunction036), which Windows 2000 does not have: there the bytes come from CryptoAPI.
extern "C" __attribute__((used)) int w2k_rand_s(unsigned int* value) {
    if (value == nullptr) {
        errno = EINVAL;
        return EINVAL;
    }
    using RandomFunction = BOOLEAN(WINAPI*)(PVOID, ULONG);
    static void* volatile slot = kNotLookedUp;
    if (const auto random = reinterpret_cast<RandomFunction>(lookUp(slot, "advapi32.dll", "SystemFunction036"))) {
        if (random(value, sizeof(*value))) return 0;
    }
    HCRYPTPROV provider = 0;
    if (CryptAcquireContextW(&provider, nullptr, nullptr, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT | CRYPT_SILENT)) {
        const BOOL generated = CryptGenRandom(provider, sizeof(*value), reinterpret_cast<BYTE*>(value));
        CryptReleaseContext(provider, 0);
        if (generated) return 0;
    }
    *value = 0;
    errno = ENOMEM;
    return ENOMEM;
}
FALCON_IMPORT("rand_s", "w2k_rand_s");

// ---------------------------------------------------------------------------
// user32: Windows 2000 has no Raw Input (window.cpp then leaves GLFW's raw mouse motion off) and cannot read back
// a layered window's attributes.
// ---------------------------------------------------------------------------

extern "C" __attribute__((used)) BOOL WINAPI w2k_GetLayeredWindowAttributes(HWND window, COLORREF* key, BYTE* alpha, DWORD* flags) {
    FALCON_SYSTEM("user32.dll", GetLayeredWindowAttributes);
    if (system != nullptr) return system(window, key, alpha, flags);
    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE;
}
FALCON_IMPORT("GetLayeredWindowAttributes@16", "w2k_GetLayeredWindowAttributes@16");

extern "C" __attribute__((used)) UINT WINAPI w2k_GetRawInputData(HRAWINPUT input, UINT command, LPVOID data, PUINT size, UINT headerSize) {
    FALCON_SYSTEM("user32.dll", GetRawInputData);
    if (system != nullptr) return system(input, command, data, size, headerSize);
    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return static_cast<UINT>(-1);
}
FALCON_IMPORT("GetRawInputData@20", "w2k_GetRawInputData@20");

extern "C" __attribute__((used)) UINT WINAPI w2k_GetRawInputDeviceInfoA(HANDLE device, UINT command, LPVOID data, PUINT size) {
    FALCON_SYSTEM("user32.dll", GetRawInputDeviceInfoA);
    if (system != nullptr) return system(device, command, data, size);
    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return static_cast<UINT>(-1);
}
FALCON_IMPORT("GetRawInputDeviceInfoA@16", "w2k_GetRawInputDeviceInfoA@16");

// An empty device list (GLFW asks while looking for joysticks).
extern "C" __attribute__((used)) UINT WINAPI w2k_GetRawInputDeviceList(PRAWINPUTDEVICELIST list, PUINT count, UINT size) {
    FALCON_SYSTEM("user32.dll", GetRawInputDeviceList);
    if (system != nullptr) return system(list, count, size);
    if (count != nullptr) *count = 0;
    return 0;
}
FALCON_IMPORT("GetRawInputDeviceList@12", "w2k_GetRawInputDeviceList@12");

extern "C" __attribute__((used)) BOOL WINAPI w2k_RegisterRawInputDevices(PCRAWINPUTDEVICE devices, UINT count, UINT size) {
    FALCON_SYSTEM("user32.dll", RegisterRawInputDevices);
    if (system != nullptr) return system(devices, count, size);
    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE;
}
FALCON_IMPORT("RegisterRawInputDevices@12", "w2k_RegisterRawInputDevices@12");

// ---------------------------------------------------------------------------
// dnsapi
// ---------------------------------------------------------------------------

// Windows 2000 frees the records of a query with DnsRecordListFree, which DnsFree replaced in Windows XP.
extern "C" __attribute__((used)) VOID WINAPI w2k_DnsFree(PVOID data, DNS_FREE_TYPE type) {
    using DnsFreeFunction = VOID(WINAPI*)(PVOID, DNS_FREE_TYPE);
    static void* volatile slot = kNotLookedUp;
    if (const auto system = reinterpret_cast<DnsFreeFunction>(lookUp(slot, "dnsapi.dll", "DnsFree"))) {
        system(data, type);
        return;
    }
    if (data == nullptr || type != DnsFreeRecordList) return;  // (the only kind Falcon frees)
    const HMODULE dnsapi = GetModuleHandleA("dnsapi.dll");
    const auto release = dnsapi != nullptr ? reinterpret_cast<DnsFreeFunction>(GetProcAddress(dnsapi, "DnsRecordListFree")) : nullptr;
    if (release != nullptr) release(data, type);
}
FALCON_IMPORT("DnsFree@8", "w2k_DnsFree@8");

// ---------------------------------------------------------------------------
// ws2_32: getaddrinfo on top of gethostbyname (IPv4 only, numeric ports). Both functions come from the system or
// both from here, so a list is always freed by whoever made it.
// ---------------------------------------------------------------------------

extern "C" __attribute__((used)) void WSAAPI w2k_freeaddrinfo(struct addrinfo* list) {
    FALCON_SYSTEM("ws2_32.dll", freeaddrinfo);
    if (system != nullptr) {
        system(list);
        return;
    }
    while (list != nullptr) {
        struct addrinfo* const next = list->ai_next;
        HeapFree(GetProcessHeap(), 0, list);  // (the address and the name are in the same block)
        list = next;
    }
}
FALCON_IMPORT("freeaddrinfo@4", "w2k_freeaddrinfo@4");

namespace {

struct AddressBlock {
    struct addrinfo info;  // first: freeaddrinfo gets a pointer to it
    struct sockaddr_in address;
};

// Appends one address to the list; false when there is no memory.
bool appendAddress(struct addrinfo**& tail, const in_addr& ip, u_short port, int socketType, int protocol, const char* canonicalName) {
    const std::size_t nameSize = canonicalName != nullptr ? std::strlen(canonicalName) + 1 : 0;
    void* const memory = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(AddressBlock) + nameSize);
    if (memory == nullptr) return false;
    AddressBlock* const block = static_cast<AddressBlock*>(memory);
    block->address.sin_family = AF_INET;
    block->address.sin_port = port;
    block->address.sin_addr = ip;
    block->info.ai_family = AF_INET;
    block->info.ai_socktype = socketType;
    block->info.ai_protocol = protocol;
    block->info.ai_addrlen = sizeof(block->address);
    block->info.ai_addr = reinterpret_cast<struct sockaddr*>(&block->address);
    if (nameSize != 0) {
        block->info.ai_canonname = reinterpret_cast<char*>(block + 1);
        std::memcpy(block->info.ai_canonname, canonicalName, nameSize);
    }
    *tail = &block->info;
    tail = &block->info.ai_next;
    return true;
}

}  // namespace

extern "C" __attribute__((used)) int WSAAPI w2k_getaddrinfo(const char* node, const char* service, const struct addrinfo* hints, struct addrinfo** result) {
    FALCON_SYSTEM("ws2_32.dll", getaddrinfo);
    if (system != nullptr) return system(node, service, hints, result);

    if (result == nullptr) return WSAEINVAL;
    *result = nullptr;
    const int flags = hints != nullptr ? hints->ai_flags : 0;
    const int family = hints != nullptr ? hints->ai_family : AF_UNSPEC;
    const int socketType = hints != nullptr ? hints->ai_socktype : 0;
    const int protocol = hints != nullptr ? hints->ai_protocol : 0;
    if (family != AF_UNSPEC && family != AF_INET) return EAI_FAMILY;
    if (node == nullptr && service == nullptr) return EAI_NONAME;

    unsigned long port = 0;
    if (service != nullptr) {
        if (*service == '\0') return EAI_SERVICE;
        for (const char* p = service; *p != '\0'; ++p) {
            if (*p < '0' || *p > '9') return EAI_SERVICE;
            port = port * 10 + static_cast<unsigned long>(*p - '0');
            if (port > 65535) return EAI_SERVICE;
        }
    }
    const u_short networkPort = htons(static_cast<u_short>(port));

    struct addrinfo** tail = result;
    in_addr ip{};
    if (node == nullptr) {
        ip.s_addr = htonl((flags & AI_PASSIVE) != 0 ? INADDR_ANY : INADDR_LOOPBACK);
        return appendAddress(tail, ip, networkPort, socketType, protocol, nullptr) ? 0 : EAI_MEMORY;
    }
    ip.s_addr = inet_addr(node);
    if (ip.s_addr != INADDR_NONE || std::strcmp(node, "255.255.255.255") == 0) {
        return appendAddress(tail, ip, networkPort, socketType, protocol, (flags & AI_CANONNAME) != 0 ? node : nullptr) ? 0 : EAI_MEMORY;
    }
    if ((flags & AI_NUMERICHOST) != 0) return EAI_NONAME;

    const hostent* const host = gethostbyname(node);
    if (host == nullptr) {
        const int error = WSAGetLastError();
        return error != 0 ? error : EAI_NONAME;  // (the EAI_ codes of Windows are the Winsock ones)
    }
    if (host->h_addrtype != AF_INET || host->h_length != sizeof(ip)) return EAI_NONAME;
    for (char** entry = host->h_addr_list; *entry != nullptr; ++entry) {
        std::memcpy(&ip, *entry, sizeof(ip));
        const char* const name = (flags & AI_CANONNAME) != 0 && entry == host->h_addr_list ? host->h_name : nullptr;
        if (!appendAddress(tail, ip, networkPort, socketType, protocol, name)) {
            w2k_freeaddrinfo(*result);
            *result = nullptr;
            return EAI_MEMORY;
        }
    }
    return *result != nullptr ? 0 : EAI_NONAME;
}
FALCON_IMPORT("getaddrinfo@16", "w2k_getaddrinfo@16");
