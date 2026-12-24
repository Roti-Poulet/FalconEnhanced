#include "falcon/platform/window.hpp"

#include "falcon/gfx/gl.hpp"
#include "falcon/gfx/gfx_backend.hpp"
#include "falcon/platform/dialog.hpp"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dwmapi.h>
#include <timeapi.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#endif

#include <algorithm>
#include <exception>
#include <cstdio>
#include <cstdlib>
#include <utility>
#include <stdexcept>

namespace falcon {
namespace {

void onGlfwError(int code, const char* description) {
    std::fprintf(stderr, "[glfw] error %d: %s\n", code, description);
}

// Gives the window a dark title bar and dark caption buttons (Windows 10 version 1809 and later, and 11), to
// match the dark menus, whatever the system's own colour theme is. Older Windows ignores the request.
#ifdef _WIN32
// Borderless windows (--borderless): the window has no frame, so there is nothing to grab. The top edge answers Windows' "what is under the
// mouse" with "the title bar", which lets the person move the window by it. Not while the window is fullscreen.
WNDPROC g_originalProc = nullptr;
bool g_dragStrip = false;

LRESULT CALLBACK borderlessProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCHITTEST && g_dragStrip) {
        const LRESULT hit = CallWindowProcW(g_originalProc, hwnd, message, wParam, lParam);
        if (hit == HTCLIENT) {
            RECT rect{};
            GetWindowRect(hwnd, &rect);
            const int y = static_cast<short>((static_cast<unsigned long long>(lParam) >> 16) & 0xFFFF);
            if (y >= rect.top && y < rect.top + MulDiv(GetSystemMetrics(SM_CYCAPTION), 5, 4)) return HTCAPTION;  // (about 29 px at 100%, more on a scaled display)
        }
        return hit;
    }
    return CallWindowProcW(g_originalProc, hwnd, message, wParam, lParam);
}

void makeBorderless(HWND hwnd) {
    g_originalProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&borderlessProc)));
    g_dragStrip = true;
    const MARGINS margins{1, 1, 1, 1};  // (keeps the window's shadow, which a frameless window would otherwise lose)
    DwmExtendFrameIntoClientArea(hwnd, &margins);
    const DWORD rounded = 2;  // DWMWCP_ROUND: Windows 11 rounds the corners
    DwmSetWindowAttribute(hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &rounded, sizeof(rounded));
}
#endif

void useDarkTitleBar([[maybe_unused]] GLFWwindow* window) {
#ifdef _WIN32
    HWND hwnd = glfwGetWin32Window(window);
    if (hwnd == nullptr) return;
    const BOOL dark = TRUE;
    // The attribute number is 20 from Windows 10 build 18985 on; builds 17763-18362 used 19 for the same thing.
    constexpr DWORD kImmersiveDarkMode = 20;
    constexpr DWORD kImmersiveDarkModeBefore20H1 = 19;
    if (FAILED(DwmSetWindowAttribute(hwnd, kImmersiveDarkMode, &dark, sizeof(dark)))) {
        DwmSetWindowAttribute(hwnd, kImmersiveDarkModeBefore20H1, &dark, sizeof(dark));
    }
#endif
}

}  // namespace

Window::Window(int width, int height, const std::string& title, bool background, bool startHidden, bool borderless, GraphicsApi api)
    : background_(background), borderless_(borderless && !background) {
    glfwSetErrorCallback(onGlfwError);
    if (glfwInit() == GLFW_FALSE) throw std::runtime_error("failed to initialise GLFW");
#ifdef _WIN32
    // Windows wakes sleeping programs only every 15.6 ms unless asked for better, which would turn a 16 ms frame
    // pause into 31 ms and make the frame rate limit wrong. Ask for 1 ms for as long as the window exists.
    timeBeginPeriod(1);
#endif

#if defined(__linux__)
    // What a desktop matches the window to its launcher entry (and so its icon and its place in the task bar) by: the window class on X11, the app id on Wayland.
    glfwWindowHintString(GLFW_X11_CLASS_NAME, "Falcon");
    glfwWindowHintString(GLFW_X11_INSTANCE_NAME, "falcon");
    glfwWindowHintString(GLFW_WAYLAND_APP_ID, "falcon");
#endif
    if (startHidden && !background) glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    if (borderless_) glfwWindowHint(GLFW_DECORATED, GLFW_FALSE);
    if (background) {  // never appears, never takes focus from the person's game
        glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
        glfwWindowHint(GLFW_FOCUSED, GLFW_FALSE);
        glfwWindowHint(GLFW_FOCUS_ON_SHOW, GLFW_FALSE);
    }

    handle_ = nullptr;
    // A backend that takes a window of its own (Vulkan, and the D3D backends where they are built): a window without an OpenGL context, with the backend put in the place of
    // OpenGL. Anything that goes wrong makes an OpenGL window instead, and the reason is kept for the log. Which backends exist and what each can do is the table in
    // gfx/gfx_backend.hpp: this file knows none of them by name.
    const GfxBackend* requested = gfxBackendFor(api);
    if (requested == nullptr && api != GraphicsApi::OpenGL && api != GraphicsApi::OpenGL31) {
        // An API this build has no backend for at all: remember the choice, say why, and draw with OpenGL.
        std::string reason;
        gfxBackendUsable(api, &reason);
        apiNote_ = std::string(graphicsApiId(api)) + " cannot be used (" + reason + "): drawing with opengl";
    } else if (requested != nullptr && requested->start != nullptr) {
        std::string reason;
        if (!gfxBackendUsable(api, &reason)) {
            apiNote_ = std::string(graphicsApiId(api)) + " cannot be used (" + reason + "): drawing with opengl";
        } else {
            glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
            handle_ = glfwCreateWindow(width, height, title.c_str(), nullptr, nullptr);
            if (handle_ != nullptr && gfxStart(api, handle_, !background, !background, reason)) {
                api_ = api;
                backendOwned_ = true;
            } else {
                if (handle_ != nullptr) glfwDestroyWindow(handle_);
                handle_ = nullptr;
                apiNote_ = std::string(graphicsApiId(api)) + " could not be started (" + reason + "): drawing with opengl";
            }
        }
    }

    // (FALCON_NO_OPENGL: behaves as on a PC whose OpenGL does not work, to try the fallbacks)
    const bool noOpenGl = std::getenv("FALCON_NO_OPENGL") != nullptr;
    if (handle_ == nullptr && !noOpenGl) {
        glfwWindowHint(GLFW_CLIENT_API, GLFW_OPENGL_API);
        // OpenGL 4.5 first: its multi-draw-indirect lets the world be drawn in a few calls instead of thousands. Everything the game uses is
        // part of 3.3 core, so a graphics driver that cannot do 4.5 gets a 3.3 context and the game draws sections one by one (FALCON_GL33
        // asks for that on purpose, to compare the two). A driver that cannot do 3.3 gets 3.1: the game adapts its shaders and leaves out
        // the 3.2+ features (the adapter is gfx/backend_opengl.cpp and shader.cpp). OpenGL 3.1 (the Graphics API setting's own choice) asks
        // for exactly that context. (GLFW only accepts a core profile and a forward-compatible flag from 3.2 on: a 3.1 attempt leaves both out.)
        static const bool only33 = std::getenv("FALCON_GL33") != nullptr;
        const bool want31 = api == GraphicsApi::OpenGL31;
        // The passes: when 3.1 was asked for and the driver will not make one, every version is tried once more (the note says so); a plain
        // OpenGL request tries 4.5, then 3.3, then 3.1.
        for (int pass = 0; pass < 2 && handle_ == nullptr; ++pass) {
            for (const auto& [major, minor] : {std::pair<int, int>{4, 5}, std::pair<int, int>{3, 3}, std::pair<int, int>{3, 1}}) {
                if (only33 && (major != 3 || minor != 3)) continue;
                if (pass == 0 && want31 && (major != 3 || minor != 1)) continue;
                const bool core = !(major == 3 && minor == 1);
                glfwWindowHint(GLFW_OPENGL_PROFILE, core ? GLFW_OPENGL_CORE_PROFILE : GLFW_OPENGL_ANY_PROFILE);
                glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, core ? GLFW_TRUE : GLFW_FALSE);
                glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, major);
                glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, minor);
                handle_ = glfwCreateWindow(width, height, title.c_str(), nullptr, nullptr);
                if (handle_ != nullptr) {
                    api_ = (major == 3 && minor == 1) ? GraphicsApi::OpenGL31 : GraphicsApi::OpenGL;
                    break;
                }
            }
            if (handle_ == nullptr && pass == 0 && want31 && !only33) {
                apiNote_ = "opengl31 could not be created: drawing with opengl";
            }
            if (!want31) break;
        }
        // First launch asks for plain OpenGL: OpenGL 4.5 or 3.3 when the driver makes one, and OpenGL 3.1 (the same renderer in its older-shader mode)
        // when it does not. Say so in the log when that fallback was needed.
        if (api == GraphicsApi::OpenGL && api_ == GraphicsApi::OpenGL31 && apiNote_.empty()) {
            apiNote_ = "opengl 3.3 could not be created: drawing with opengl31";
        }
    }
    // The entry points are loaded here: a driver that makes a context but lacks functions counts as not working too.
    std::string openGlFailure = "no OpenGL 3.1 or newer context could be made";
    if (handle_ != nullptr && !backendOwned_) {
        try {
            glfwMakeContextCurrent(handle_);
            gl::requestOpenGl31(api_ == GraphicsApi::OpenGL31);
            gl::load();
        } catch (const std::exception& e) {
            openGlFailure = e.what();
            glfwMakeContextCurrent(nullptr);
            glfwDestroyWindow(handle_);
            handle_ = nullptr;
        }
    }
    // Neither the chosen API nor OpenGL works: Direct3D 9 (Windows), then the processor.
    if (handle_ == nullptr) {
        gl::requestOpenGl31(false);
        std::string tried;
        for (const GraphicsApi fallback : {GraphicsApi::Direct3D9, GraphicsApi::Software}) {
            if (fallback == api && fallback != GraphicsApi::Software) continue;  // (already tried)
            std::string reason;
            if (!gfxBackendUsable(fallback, &reason)) continue;
            glfwDefaultWindowHints();
            if (startHidden || background) glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
            if (borderless_) glfwWindowHint(GLFW_DECORATED, GLFW_FALSE);
            if (background) glfwWindowHint(GLFW_FOCUSED, GLFW_FALSE);
            glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
            handle_ = glfwCreateWindow(width, height, title.c_str(), nullptr, nullptr);
#if defined(__linux__)
            // The software renderer shows its picture through X11: on a Wayland desktop, start again on XWayland.
            if (handle_ != nullptr && fallback == GraphicsApi::Software && glfwGetPlatform() == GLFW_PLATFORM_WAYLAND) {
                glfwDestroyWindow(handle_);
                glfwTerminate();
                glfwInitHint(GLFW_PLATFORM, GLFW_PLATFORM_X11);
                handle_ = glfwInit() == GLFW_TRUE ? glfwCreateWindow(width, height, title.c_str(), nullptr, nullptr) : nullptr;
            }
#endif
            if (handle_ != nullptr && gfxStart(fallback, handle_, !background, !background, reason)) {
                api_ = fallback;
                backendOwned_ = true;
                apiNote_ = "opengl cannot be used (" + openGlFailure + "): drawing with " + std::string(graphicsApiId(fallback));
                break;
            }
            tried += " " + std::string(graphicsApiId(fallback)) + ": " + reason + ".";
            if (handle_ != nullptr) glfwDestroyWindow(handle_);
            handle_ = nullptr;
        }
        if (handle_ == nullptr) {
            glfwTerminate();
            throw std::runtime_error("no renderer could be started: " + openGlFailure + "." + tried);
        }
    }
    useDarkTitleBar(handle_);  // before the window is first shown, so the title bar never flashes light
#ifdef _WIN32
    if (borderless_) makeBorderless(glfwGetWin32Window(handle_));
#endif
    if (!backendOwned_) {
        glfwSwapInterval(background ? 0 : 1);
        refreshOpenGlCaps();  // (the backend rows: multi-draw, instancing and the timer, as this driver has them)
        gfxSetActiveApi(api_);
    }

    glfwSetWindowUserPointer(handle_, this);
    glfwSetMouseButtonCallback(handle_, [](GLFWwindow* w, int button, int action, int) {
        auto* self = static_cast<Window*>(glfwGetWindowUserPointer(w));
        if (self != nullptr && self->onMouseButton) self->onMouseButton(button, action);
    });

    glfwSetKeyCallback(handle_, [](GLFWwindow* w, int key, int, int action, int mods) {
        auto* self = static_cast<Window*>(glfwGetWindowUserPointer(w));
        if (self != nullptr && self->onKey) self->onKey(key, action, mods);
    });
    glfwSetCharCallback(handle_, [](GLFWwindow* w, unsigned int codePoint) {
        auto* self = static_cast<Window*>(glfwGetWindowUserPointer(w));
        if (self != nullptr && self->onChar) self->onChar(codePoint);
    });
    glfwSetScrollCallback(handle_, [](GLFWwindow* w, double xOffset, double yOffset) {
        auto* self = static_cast<Window*>(glfwGetWindowUserPointer(w));
        if (self != nullptr && self->onScroll) self->onScroll(xOffset, yOffset);
    });
    glfwSetDropCallback(handle_, [](GLFWwindow* w, int count, const char** paths) {
        auto* self = static_cast<Window*>(glfwGetWindowUserPointer(w));
        if (self == nullptr || !self->onFilesDropped) return;
        std::vector<std::string> dropped;
        for (int i = 0; i < count; ++i) {  // GLFW hands paths as UTF-8
            if (paths[i] != nullptr) dropped.emplace_back(paths[i]);
        }
        self->onFilesDropped(dropped);
    });

    cursors_[static_cast<std::size_t>(CursorType::Default)] =
        glfwCreateStandardCursor(GLFW_ARROW_CURSOR);
    cursors_[static_cast<std::size_t>(CursorType::PointingHand)] =
        glfwCreateStandardCursor(GLFW_POINTING_HAND_CURSOR);
    cursors_[static_cast<std::size_t>(CursorType::NotAllowed)] =
        glfwCreateStandardCursor(GLFW_NOT_ALLOWED_CURSOR);
    cursors_[static_cast<std::size_t>(CursorType::ResizeHorizontal)] =
        glfwCreateStandardCursor(GLFW_RESIZE_EW_CURSOR);
    cursors_[static_cast<std::size_t>(CursorType::ResizeVertical)] =
        glfwCreateStandardCursor(GLFW_RESIZE_NS_CURSOR);
    cursors_[static_cast<std::size_t>(CursorType::Text)] = glfwCreateStandardCursor(GLFW_IBEAM_CURSOR);
}

void Window::show() {
    if (!background_ && handle_ != nullptr) {
        glfwShowWindow(handle_);
        // A normal launch: the game is what the person asked for, so it takes the focus. Without this the
        // window comes up unfocused, and the Inactivity FPS Limit (the game's own "20 fps when the window
        // is not focused") then caps the first minutes at 20 fps. The launcher is the foreground process
        // when it starts us, so the system lets us take it.
        glfwFocusWindow(handle_);
    }
}

void Window::setFullscreen(bool fullscreen) {
    if (background_ || fullscreen == fullscreen_) return;
    if (fullscreen) {
        GLFWmonitor* monitor = glfwGetPrimaryMonitor();
        const GLFWvidmode* mode = monitor != nullptr ? glfwGetVideoMode(monitor) : nullptr;
        if (mode == nullptr) return;
        glfwGetWindowPos(handle_, &windowedX_, &windowedY_);
        glfwGetWindowSize(handle_, &windowedWidth_, &windowedHeight_);
        glfwSetWindowMonitor(handle_, monitor, 0, 0, mode->width, mode->height, mode->refreshRate);
    } else {
        glfwSetWindowMonitor(handle_, nullptr, windowedX_, windowedY_, std::max(windowedWidth_, 1),
                             std::max(windowedHeight_, 1), 0);
    }
    fullscreen_ = fullscreen;
#ifdef _WIN32
    if (borderless_) g_dragStrip = !fullscreen;  // (no title bar to grab while the window is fullscreen)
#endif
    if (backendOwned_) {
        gfxResized();  // (the swapchain is made again for the new window)
    } else {
        glfwSwapInterval(vsync_ ? 1 : 0);  // a new surface forgets the swap interval
    }
}

void Window::setVsync(bool vsync) {
    vsync_ = vsync;
    if (background_) return;
    if (backendOwned_) {  // (a backend's own swapchain)
        gfxSetVsync(vsync);
    } else {
        glfwSwapInterval(vsync ? 1 : 0);
    }
}

std::vector<std::string> Window::videoModes() const {
    std::vector<std::string> labels;
    GLFWmonitor* monitor = glfwGetPrimaryMonitor();
    if (monitor == nullptr) return labels;
    int count = 0;
    const GLFWvidmode* modes = glfwGetVideoModes(monitor, &count);
    for (int i = 0; i < count; ++i) {
        char label[64];
        std::snprintf(label, sizeof(label), "%dx%d@%d (%dbit)", modes[i].width, modes[i].height, modes[i].refreshRate,
                      modes[i].redBits + modes[i].greenBits + modes[i].blueBits);
        labels.emplace_back(label);
    }
    return labels;
}

Window::~Window() {
    for (GLFWcursor* cursor : cursors_) {
        if (cursor != nullptr) glfwDestroyCursor(cursor);
    }
    gfxStop();  // (a backend of its own, or the OpenGL row set by gfxSetActiveApi; before the window it shows frames in goes)
    if (handle_ != nullptr) glfwDestroyWindow(handle_);
    glfwTerminate();
#ifdef _WIN32
    timeEndPeriod(1);
#endif
}

bool Window::shouldClose() const { return glfwWindowShouldClose(handle_) != 0; }
void Window::requestClose() { glfwSetWindowShouldClose(handle_, GLFW_TRUE); }
void Window::pollEvents() { glfwPollEvents(); }
void Window::swapBuffers() {
    if (backendOwned_) {  // (an API that draws through a backend of its own presents its own frame)
        gfxPresent();
        return;
    }
    glfwSwapBuffers(handle_);
}

void Window::framebufferSize(int& width, int& height) const {
    glfwGetFramebufferSize(handle_, &width, &height);
}

void Window::windowSize(int& width, int& height) const { glfwGetWindowSize(handle_, &width, &height); }

void Window::cursorPosition(double& x, double& y) const { glfwGetCursorPos(handle_, &x, &y); }

void Window::openFolder(const std::string& path) { openFolderInFileManager(path); }

bool Window::shiftDown() const {
    return glfwGetKey(handle_, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS ||
           glfwGetKey(handle_, GLFW_KEY_RIGHT_SHIFT) == GLFW_PRESS;
}

bool Window::keyDown(int glfwKey) const {
    return glfwGetKey(handle_, glfwKey) == GLFW_PRESS || (glfwKey >= 0 && glfwKey < static_cast<int>(simKeys_.size()) && simKeys_[static_cast<std::size_t>(glfwKey)]);
}

bool Window::mouseDown(int glfwButton) const {
    return glfwGetMouseButton(handle_, glfwButton) == GLFW_PRESS || (glfwButton >= 0 && glfwButton < static_cast<int>(simButtons_.size()) && simButtons_[static_cast<std::size_t>(glfwButton)]);
}

void Window::setCursorCaptured(bool captured) {
    if (background_) captured = false;  // a hidden window must never take the cursor away from whatever you are doing
    if (captured == captured_) return;
    captured_ = captured;
    haveLastCursor_ = false;  // the next delta starts from here
    glfwSetInputMode(handle_, GLFW_CURSOR, captured ? GLFW_CURSOR_DISABLED : GLFW_CURSOR_NORMAL);
#ifdef _WIN32
    // GLFW reports raw motion as supported on every Windows, but Windows 2000 has no Raw Input, and turning it on there would leave the mouse dead.
    static const bool hasRawInput = GetProcAddress(GetModuleHandleW(L"user32.dll"), "RegisterRawInputDevices") != nullptr;
    if (!hasRawInput) return;
#endif
    if (glfwRawMouseMotionSupported() == GLFW_TRUE) glfwSetInputMode(handle_, GLFW_RAW_MOUSE_MOTION, captured ? GLFW_TRUE : GLFW_FALSE);
    // On Wayland, GLFW (3.4 to at least 3.5.1) runs a timer for animated cursors that puts the window's cursor image back every few ms
    // without looking at the cursor mode, and it starts that timer for any theme cursor with a frame delay, even a single frame. With a
    // theme like that the cursor stayed on screen while captured. With no cursor set, the timer has nothing to draw and stops; the shape
    // comes back when the cursor is let go.
    glfwSetCursor(handle_, captured ? nullptr : cursors_[static_cast<std::size_t>(currentCursor_)]);
}

void Window::takeCursorDelta(double& dx, double& dy) {
    double x = 0.0;
    double y = 0.0;
    glfwGetCursorPos(handle_, &x, &y);
    dx = haveLastCursor_ ? x - lastCursorX_ : 0.0;
    dy = haveLastCursor_ ? y - lastCursorY_ : 0.0;
    lastCursorX_ = x;
    lastCursorY_ = y;
    haveLastCursor_ = true;
}

bool Window::focused() const { return glfwGetWindowAttrib(handle_, GLFW_FOCUSED) == GLFW_TRUE; }

void Window::setIconFromExecutable() {
#ifdef _WIN32
    HWND hwnd = glfwGetWin32Window(handle_);
    if (hwnd == nullptr) return;
    HINSTANCE instance = GetModuleHandleW(nullptr);
    // The ICO holds 16 to 256 px; asking for the exact sizes Windows uses here (they depend on the screen's
    // DPI) gets the sharpest one instead of a scaled copy. LR_SHARED icons are owned by the system.
    const auto load = [&](int width, int height) {
        return static_cast<HICON>(LoadImageW(instance, L"GLFW_ICON", IMAGE_ICON, width, height, LR_SHARED));
    };
    if (HICON bigIcon = load(GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON))) {
        SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(bigIcon));
    }
    if (HICON smallIcon = load(GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON))) {
        SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(smallIcon));
    }
#endif
}

void Window::setIcon(const std::vector<Image>& images) {
    std::vector<GLFWimage> glfwImages;
    glfwImages.reserve(images.size());
    for (const Image& image : images) {
        if (image.empty()) continue;
        GLFWimage g{};
        g.width = image.width;
        g.height = image.height;
        g.pixels = const_cast<unsigned char*>(image.rgba.data());  // GLFW only reads it
        glfwImages.push_back(g);
    }
    if (!glfwImages.empty()) {
        glfwSetWindowIcon(handle_, static_cast<int>(glfwImages.size()), glfwImages.data());
    }
}

void Window::setCursor(CursorType type) {
    if (type == currentCursor_) return;
    currentCursor_ = type;
    if (captured_) return;  // no cursor while captured (see setCursorCaptured); this shape is put on when the cursor is let go
    // A null cursor (platform without that shape) restores the default arrow.
    glfwSetCursor(handle_, cursors_[static_cast<std::size_t>(type)]);
}

}  // namespace falcon
