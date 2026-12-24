#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>

#include "layer.h"

namespace test {
namespace {

HWND make_window(DWORD style) {
    constexpr const wchar_t* kKind = L"aether rhi test";
    static const ATOM known = [] {
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        WNDCLASSW c{};
        c.lpfnWndProc = DefWindowProcW;
        c.hInstance = GetModuleHandleW(nullptr);
        c.lpszClassName = kKind;
        return RegisterClassW(&c);
    }();
    return known == 0 ? nullptr : CreateWindowExW(WS_EX_NOACTIVATE, kKind, L"Aether RHI test", style, 0, 0, 128, 64, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
}

struct Monitor {
    HMONITOR handle = nullptr;
    RECT work{};
    Screen screen;
    bool main = false;
};
std::vector<Monitor> monitors() {
    std::vector<Monitor> out;
    const auto add = [](HMONITOR handle, HDC, LPRECT, LPARAM to) -> BOOL {
        MONITORINFOEXW about{};
        about.cbSize = sizeof(about);
        DEVMODEW mode{};
        mode.dmSize = sizeof(mode);
        if (!GetMonitorInfoW(handle, &about) || !EnumDisplaySettingsW(about.szDevice, ENUM_CURRENT_SETTINGS, &mode)) return TRUE;
        std::string name;
        for (const wchar_t* c = about.szDevice; *c != 0; ++c) name += static_cast<char>(*c);  // \\.\DISPLAY1
        reinterpret_cast<std::vector<Monitor>*>(to)->push_back({handle, about.rcWork, {.name = name, .hz = static_cast<double>(mode.dmDisplayFrequency)}, (about.dwFlags & MONITORINFOF_PRIMARY) != 0});
        return TRUE;
    };
    EnumDisplayMonitors(nullptr, nullptr, add, reinterpret_cast<LPARAM>(&out));
    std::ranges::stable_partition(out, [](const Monitor& m) { return m.main; });  // first, as NSScreen has it
    return out;
}

}  // namespace

std::shared_ptr<void> make_layer() {
    return {make_window(WS_OVERLAPPEDWINDOW), [](void* p) { DestroyWindow(static_cast<HWND>(p)); }};  // never shown
}

std::vector<Screen> screens() {
    std::vector<Screen> out;
    for (const Monitor& m : monitors()) out.push_back(m.screen);
    return out;
}

struct Window::Native {
    HWND window = make_window(WS_OVERLAPPEDWINDOW);
};

Window::Window(std::size_t screen, int width, int height) : native_(std::make_unique<Native>()) {
    resize(width, height);
    move_to(screen);
    show();
}
Window::~Window() { DestroyWindow(native_->window); }

void* Window::layer() const { return native_->window; }
std::uint32_t Window::width() const {
    RECT inside{};
    GetClientRect(native_->window, &inside);
    return static_cast<std::uint32_t>(inside.right);
}
std::uint32_t Window::height() const {
    RECT inside{};
    GetClientRect(native_->window, &inside);
    return static_cast<std::uint32_t>(inside.bottom);
}
void Window::events() {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
}
std::string Window::layer_colors() const { return {}; }  // DXGI does not tell
bool Window::visible() const { return IsWindowVisible(native_->window) && !IsIconic(native_->window); }
std::size_t Window::screen() const {
    const HMONITOR on = MonitorFromWindow(native_->window, MONITOR_DEFAULTTONEAREST);
    std::size_t i = 0;
    for (const Monitor& m : monitors()) {
        if (m.handle == on) return i;
        ++i;
    }
    return i;
}

void Window::move_to(std::size_t screen) {
    const RECT to = monitors().at(screen).work;
    RECT size{};
    GetWindowRect(native_->window, &size);
    SetWindowPos(native_->window, HWND_TOPMOST, (to.left + to.right - size.right + size.left) / 2, (to.top + to.bottom - size.bottom + size.top) / 2, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
}
void Window::resize(int width, int height) {
    RECT all{0, 0, width, height};
    AdjustWindowRect(&all, WS_OVERLAPPEDWINDOW, FALSE);
    SetWindowPos(native_->window, nullptr, 0, 0, all.right - all.left, all.bottom - all.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}
void Window::minimise() { ShowWindow(native_->window, SW_SHOWMINNOACTIVE); }
void Window::restore() { ShowWindow(native_->window, SW_SHOWNOACTIVATE); }
void Window::hide() { ShowWindow(native_->window, SW_HIDE); }
void Window::show() { ShowWindow(native_->window, SW_SHOWNOACTIVATE); }

}  // namespace test
