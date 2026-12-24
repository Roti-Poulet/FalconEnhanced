// Puts the finished picture in the window: GDI on Windows (StretchDIBits exists since long before Windows 2000), Xlib on Linux (loaded at run time, as GLFW
// loads it: nothing is linked), and the backend's row in the table.
#include "sw_state.hpp"

#include "falcon/gfx/gfx_backend.hpp"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#elif defined(__linux__)
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <dlfcn.h>
#define GLFW_EXPOSE_NATIVE_X11
#include <GLFW/glfw3native.h>
#endif

#include <algorithm>
#include <cstdlib>

namespace falcon::software {
namespace {
std::vector<std::uint32_t> g_out;

// The rows are converted by the workers too: chunks of kRows rows.
constexpr int kRows = 32;
struct PresentJob {
    const std::uint32_t* pixels;
    int width, height, windowWidth, windowHeight;
    const int* columns;  // window column -> picture column (Linux)
    std::uint32_t* out;
};
std::vector<int> g_columns;
int g_columnsFor[2] = {0, 0};

std::uint32_t swapRedBlue(std::uint32_t c) { return (c & 0xFF00FF00u) | ((c & 0xFFu) << 16) | ((c >> 16) & 0xFFu); }

#ifdef _WIN32
void convertRows(void* context, int chunk) {  // the picture itself, bottom-up like the DIB
    const PresentJob& j = *static_cast<const PresentJob*>(context);
    const std::size_t begin = static_cast<std::size_t>(chunk) * kRows * static_cast<std::size_t>(j.width);
    const std::size_t end = std::min(static_cast<std::size_t>(j.width) * static_cast<std::size_t>(j.height), begin + static_cast<std::size_t>(kRows) * static_cast<std::size_t>(j.width));
    for (std::size_t i = begin; i < end; ++i) j.out[i] = swapRedBlue(j.pixels[i]);
}
#elif defined(__linux__)
void convertRows(void* context, int chunk) {  // stretched to the window, rows top-down
    const PresentJob& j = *static_cast<const PresentJob*>(context);
    const int last = std::min(j.windowHeight, (chunk + 1) * kRows);
    for (int y = chunk * kRows; y < last; ++y) {
        const int sy = j.height - 1 - static_cast<int>(static_cast<long long>(y) * j.height / j.windowHeight);
        const std::uint32_t* from = j.pixels + static_cast<std::size_t>(sy) * static_cast<std::size_t>(j.width);
        std::uint32_t* to = j.out + static_cast<std::size_t>(y) * static_cast<std::size_t>(j.windowWidth);
        for (int x = 0; x < j.windowWidth; ++x) to[x] = swapRedBlue(from[j.columns[x]]);
    }
}
#endif

#ifdef _WIN32
HWND g_hwnd = nullptr;
#elif defined(__linux__)
struct X11 {
    void* library = nullptr;
    Display* display = nullptr;
    ::Window window = 0;
    GC gc = nullptr;
    Visual* visual = nullptr;
    int depth = 0;
    decltype(&XCreateGC) createGC;
    decltype(&XFreeGC) freeGC;
    decltype(&XGetWindowAttributes) attributes;
    decltype(&XCreateImage) createImage;
    decltype(&XPutImage) putImage;
    decltype(&XSync) sync;
} g_x;
#endif
}  // namespace

bool openPresenter([[maybe_unused]] void* window, std::string& reason) {
#ifdef _WIN32
    g_hwnd = glfwGetWin32Window(static_cast<GLFWwindow*>(window));
    if (g_hwnd != nullptr) return true;
    reason = "the window has no Win32 handle";
    return false;
#elif defined(__linux__)
    if (glfwGetPlatform() != GLFW_PLATFORM_X11) {
        reason = "the software renderer shows its picture through X11 (XWayland on a Wayland desktop)";
        return false;
    }
    g_x.library = dlopen("libX11.so.6", RTLD_NOW);
    if (g_x.library == nullptr) {
        reason = "libX11.so.6 could not be loaded";
        return false;
    }
    const auto load = [](auto& fn, const char* name) { fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(dlsym(g_x.library, name)); return fn != nullptr; };
    if (!(load(g_x.createGC, "XCreateGC") && load(g_x.freeGC, "XFreeGC") && load(g_x.attributes, "XGetWindowAttributes") && load(g_x.createImage, "XCreateImage") &&
          load(g_x.putImage, "XPutImage") && load(g_x.sync, "XSync"))) {
        reason = "libX11.so.6 lacks a function";
        return false;
    }
    g_x.display = glfwGetX11Display();
    g_x.window = glfwGetX11Window(static_cast<GLFWwindow*>(window));
    XWindowAttributes a{};
    if (g_x.display == nullptr || g_x.attributes(g_x.display, g_x.window, &a) == 0 || (a.depth != 24 && a.depth != 32)) {
        reason = "the X11 window is not 24 or 32 bits deep";
        return false;
    }
    g_x.visual = a.visual;
    g_x.depth = a.depth;
    g_x.gc = g_x.createGC(g_x.display, g_x.window, 0, nullptr);
    return true;
#else
    reason = "the software renderer can only show its picture on Windows and Linux";
    return false;
#endif
}

void presentImage(const std::uint32_t* pixels, int width, int height, int windowWidth, int windowHeight) {
    if (windowWidth <= 0 || windowHeight <= 0 || width <= 0 || height <= 0) return;
#ifdef _WIN32
    if (g_hwnd == nullptr) return;
    // A 32-bit DIB with a positive height is bottom-up, like the picture; only red and blue change places.
    g_out.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height));
    PresentJob job{pixels, width, height, windowWidth, windowHeight, nullptr, g_out.data()};
    parallelFor((height + kRows - 1) / kRows, &convertRows, &job);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    const HDC dc = GetDC(g_hwnd);
    if (dc == nullptr) return;
    SetStretchBltMode(dc, COLORONCOLOR);
    StretchDIBits(dc, 0, 0, windowWidth, windowHeight, 0, 0, width, height, g_out.data(), &info, DIB_RGB_COLORS, SRCCOPY);
    ReleaseDC(g_hwnd, dc);
#elif defined(__linux__)
    if (g_x.gc == nullptr) return;
    // Stretched here (X has no stretching put), rows top-down. The column map is only rebuilt when a size changes.
    g_out.resize(static_cast<std::size_t>(windowWidth) * static_cast<std::size_t>(windowHeight));
    if (g_columnsFor[0] != windowWidth || g_columnsFor[1] != width) {
        g_columns.resize(static_cast<std::size_t>(windowWidth));
        for (int x = 0; x < windowWidth; ++x) g_columns[static_cast<std::size_t>(x)] = static_cast<int>(static_cast<long long>(x) * width / windowWidth);
        g_columnsFor[0] = windowWidth, g_columnsFor[1] = width;
    }
    PresentJob job{pixels, width, height, windowWidth, windowHeight, g_columns.data(), g_out.data()};
    parallelFor((windowHeight + kRows - 1) / kRows, &convertRows, &job);
    XImage* image = g_x.createImage(g_x.display, g_x.visual, static_cast<unsigned>(g_x.depth), ZPixmap, 0, reinterpret_cast<char*>(g_out.data()),
                                    static_cast<unsigned>(windowWidth), static_cast<unsigned>(windowHeight), 32, 0);
    if (image == nullptr) return;
    image->byte_order = LSBFirst;
    g_x.putImage(g_x.display, g_x.window, g_x.gc, image, 0, 0, 0, 0, static_cast<unsigned>(windowWidth), static_cast<unsigned>(windowHeight));
    g_x.sync(g_x.display, False);
    image->data = nullptr;  // (the pixels are g_out's)
    XDestroyImage(image);
#else
    (void)pixels;
#endif
}

void closePresenter() {
#ifdef _WIN32
    g_hwnd = nullptr;
#elif defined(__linux__)
    if (g_x.gc != nullptr) g_x.freeGC(g_x.display, g_x.gc);
    g_x.gc = nullptr;
#endif
    std::vector<std::uint32_t>().swap(g_out);
}

}  // namespace falcon::software

namespace falcon {
namespace {

GLFWwindow* g_window = nullptr;
bool g_presentable = false;

bool swCompiled() { return true; }
bool swUsable(std::string* reason) {
    if (reason != nullptr) reason->clear();
    return true;
}
void swResized() {
    if (g_window == nullptr) return;
    int w = 0, h = 0;
    glfwGetFramebufferSize(g_window, &w, &h);
    software::resizeDefaultTarget(w, h);
}
bool swStart(GLFWwindow* window, bool presentable, bool, std::string& reason) {
    if (presentable && !software::openPresenter(window, reason)) return false;
    software::installGlFunctions();
    g_window = window;
    g_presentable = presentable;
    software::resizeDefaultTarget(1, 1);
    swResized();
    return true;
}
void swStop() {
    if (g_window == nullptr) return;
    software::clearGlFunctions();
    software::closePresenter();
    g_window = nullptr;
}
bool swActive() { return g_window != nullptr; }
void swPresent() {
    if (g_window == nullptr) return;
    int w = 0, h = 0;
    glfwGetFramebufferSize(g_window, &w, &h);
    if (g_presentable) software::presentDefaultTarget(w, h);
    swResized();  // (the next frame's picture follows the window)
}
std::string swDevice() { return "Falcon software renderer (CPU)"; }
std::string swVersion() { return "software"; }

const GfxBackend kBackend = [] {
    GfxBackend b;
    b.api = GraphicsApi::Software;
    b.id = "software";
    b.displayName = "Software";
    b.caps.offscreenTargets = true;
    b.caps.depthTexture = true;
    b.caps.gpuTimers = false;
    b.caps.maxTextureSize = 4096;
    b.caps.maxVertexAttributes = 8;
    b.compiled = &swCompiled;
    b.usable = &swUsable;
    b.start = &swStart;
    b.stop = &swStop;
    b.active = &swActive;
    b.present = &swPresent;
    b.resized = &swResized;
    b.deviceName = &swDevice;
    b.apiVersion = &swVersion;
    return b;
}();

}  // namespace

void registerSoftwareBackend() { registerGfxBackend(kBackend); }

}  // namespace falcon
