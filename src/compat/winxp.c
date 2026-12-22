/* Windows XP shim (MinGW only).
 *
 * This object defines the import symbols itself (function + __imp_ pointer), so the exe imports none of them, including
 * the references made by the static MinGW libraries (libstdc++, winpthreads). The real API is used when the OS has it.
 * The DWM answers on NT 5.x follow the behaviour of one-core-api's dwmapi (no desktop composition). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#include <uxtheme.h> /* MARGINS */

#pragma GCC diagnostic ignored "-Wpedantic" /* GetProcAddress casts */

#ifdef _WIN64
#define SYM(name, bytes) name
#define IMP(name, bytes) "__imp_" name
#else /* stdcall decoration */
#define SYM(name, bytes) "_" name "@" #bytes
#define IMP(name, bytes) "__imp__" name "@" #bytes
#endif

#define REPLACE_IMPORT(ret, name, bytes, params)                  \
    ret WINAPI xp_##name params __asm__(SYM(#name, bytes));       \
    const void* const xp_imp_##name __asm__(IMP(#name, bytes))    \
        __attribute__((used)) = (const void*)xp_##name;           \
    ret WINAPI xp_##name params

static FARPROC kernel32Proc(const char* name) {
    return GetProcAddress(GetModuleHandleW(L"kernel32.dll"), name);
}

/* Loads a DLL from system32 only. */
static HMODULE systemDll(const wchar_t* name) {
    wchar_t path[MAX_PATH];
    UINT n = GetSystemDirectoryW(path, MAX_PATH);
    if (n == 0 || n + lstrlenW(name) + 2 > MAX_PATH) return NULL;
    path[n] = L'\\';
    lstrcpyW(path + n + 1, name);
    return LoadLibraryW(path);
}

/* ---- GetTickCount64 (Vista, NT 6.0) ---- */

REPLACE_IMPORT(ULONGLONG, GetTickCount64, 0, (void)) {
    typedef ULONGLONG(WINAPI * Fn)(void);
    static Fn real;
    static volatile LONG lock;
    static DWORD last, wraps;
    static volatile LONG looked;
    ULONGLONG result;
    DWORD now;

    if (!looked) {
        real = (Fn)(void*)kernel32Proc("GetTickCount64");
        InterlockedExchange(&looked, 1);
    }
    if (real) return real();

    /* NT 5.x: extend GetTickCount, counting the 49.7-day wraps. */
    while (InterlockedExchange(&lock, 1)) Sleep(0);
    now = GetTickCount();
    if (now < last) ++wraps;
    last = now;
    result = ((ULONGLONG)wraps << 32) | now;
    InterlockedExchange(&lock, 0);
    return result;
}

/* ---- K32GetProcessMemoryInfo (Windows 7, NT 6.1); psapi.dll before that ---- */

REPLACE_IMPORT(BOOL, K32GetProcessMemoryInfo, 12, (HANDLE process, PPROCESS_MEMORY_COUNTERS counters, DWORD size)) {
    typedef BOOL(WINAPI * Fn)(HANDLE, PPROCESS_MEMORY_COUNTERS, DWORD);
    static Fn fn;
    if (!fn) {
        Fn found = (Fn)(void*)kernel32Proc("K32GetProcessMemoryInfo");
        if (!found) {
            HMODULE psapi = systemDll(L"psapi.dll");
            if (psapi) found = (Fn)(void*)GetProcAddress(psapi, "GetProcessMemoryInfo");
        }
        fn = found;
    }
    if (!fn) {
        SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
        return FALSE;
    }
    return fn(process, counters, size);
}

/* ---- DWM (Vista, NT 6.0) ---- */

#define XP_DWM_E_COMPOSITIONDISABLED ((HRESULT)0x80263001L)

/* The real dwmapi.dll function on NT 6.0+, NULL on NT 5.2 and lower. */
static FARPROC dwmProc(const char* name) {
    static HMODULE dll;
    OSVERSIONINFOW os;
    ZeroMemory(&os, sizeof(os));
    os.dwOSVersionInfoSize = sizeof(os);
    if (!GetVersionExW(&os) || os.dwMajorVersion < 6) return NULL;
    if (!dll) dll = systemDll(L"dwmapi.dll");
    return dll ? GetProcAddress(dll, name) : NULL;
}

REPLACE_IMPORT(HRESULT, DwmExtendFrameIntoClientArea, 8, (HWND hwnd, const MARGINS* margins)) {
    typedef HRESULT(WINAPI * Fn)(HWND, const MARGINS*);
    Fn fn = (Fn)(void*)dwmProc("DwmExtendFrameIntoClientArea");
    return fn ? fn(hwnd, margins) : XP_DWM_E_COMPOSITIONDISABLED;
}

REPLACE_IMPORT(HRESULT, DwmSetWindowAttribute, 16, (HWND hwnd, DWORD attribute, LPCVOID value, DWORD size)) {
    typedef HRESULT(WINAPI * Fn)(HWND, DWORD, LPCVOID, DWORD);
    Fn fn = (Fn)(void*)dwmProc("DwmSetWindowAttribute");
    return fn ? fn(hwnd, attribute, value, size) : S_OK;
}
