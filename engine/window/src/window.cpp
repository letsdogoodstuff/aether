#include "aether/window/window.h"

#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <algorithm>
#include <memory>
#include <atomic>
#include <cmath>
#include <map>

#include "system.h"

namespace aether::window {
namespace {

std::unexpected<Errors> failed(const std::string& what) { return fail(ErrorCode::internal, what + ": " + SDL_GetError()); }

struct Close {
    void operator()(SDL_Window* w) const { SDL_DestroyWindow(w); }
    void operator()(SDL_Gamepad* g) const { SDL_CloseGamepad(g); }
};

SDL_DisplayID nth_display(std::uint32_t n) {
    int count = 0;
    SDL_DisplayID* all = SDL_GetDisplays(&count);
    const SDL_DisplayID out = all && n < static_cast<std::uint32_t>(count) ? all[n] : 0;
    SDL_free(all);
    return out;
}

float density_of(SDL_DisplayID display) {
    const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(display);
    return mode && mode->pixel_density > 0 ? mode->pixel_density : 1;
}

int points(std::uint32_t pixels, float density) { return std::max(1, static_cast<int>(std::lround(static_cast<float>(pixels) / density))); }

}  // namespace

struct Window::Impl {
    std::unique_ptr<SDL_Window, Close> window;
    void* surface = nullptr;
    std::map<SDL_JoystickID, std::unique_ptr<SDL_Gamepad, Close>> pads;
    Uint32 wake_event = 0;
    std::atomic<bool> waking = false;
    std::function<void()> live_resize;
    bool in_live_resize = false;

    static bool SDLCALL watch(void* self, SDL_Event* e) {
        auto& w = *static_cast<Impl*>(self);
        // Sent from within the system's own loop, while SDL_PollEvent waits for the end of the drag.
        if (e->type == SDL_EVENT_WINDOW_EXPOSED && e->window.data1 == 1 && w.live_resize && !w.in_live_resize && e->window.windowID == SDL_GetWindowID(w.window.get())) {
            w.in_live_resize = true;
            w.live_resize();
            w.in_live_resize = false;
        }
        return true;
    }
    ~Impl() {
        SDL_RemoveEventWatch(&watch, this);
        pads.clear();
        if (surface != nullptr) drop_surface(surface);
        window.reset();
        SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
    }

    void translate(const SDL_Event& e, std::vector<Event>& out) {
        Event o{.time = static_cast<double>(e.common.timestamp) * 1e-9};
        const auto add = [&](Event::Type type) {
            o.type = type;
            out.push_back(o);
        };
        using enum Event::Type;
        switch (e.type) {
            case SDL_EVENT_QUIT: case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                // SDL sends both when the last window is closed.
                if (std::ranges::none_of(out, [](const Event& x) { return x.type == close; })) add(close);
                break;
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: add(resized); break;
            case SDL_EVENT_WINDOW_SHOWN: case SDL_EVENT_WINDOW_EXPOSED: case SDL_EVENT_WINDOW_RESTORED: add(shown); break;
            case SDL_EVENT_WINDOW_HIDDEN: case SDL_EVENT_WINDOW_OCCLUDED: case SDL_EVENT_WINDOW_MINIMIZED: add(hidden); break;
            case SDL_EVENT_WINDOW_FOCUS_GAINED: add(focused); break;
            case SDL_EVENT_WINDOW_FOCUS_LOST: add(unfocused); break;
            case SDL_EVENT_WINDOW_DISPLAY_CHANGED: case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED: case SDL_EVENT_WINDOW_HDR_STATE_CHANGED: add(display_changed); break;
            case SDL_EVENT_WINDOW_ENTER_FULLSCREEN: case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN: add(fullscreen_changed); break;
            case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP:
                static_assert(SDL_SCANCODE_W == static_cast<int>(Key::w) && SDL_SCANCODE_LSHIFT == static_cast<int>(Key::left_shift) &&
                              SDL_SCANCODE_UP == static_cast<int>(Key::up) && SDL_SCANCODE_F12 == static_cast<int>(Key::f12) && SDL_SCANCODE_SPACE == static_cast<int>(Key::space));
                o.key = static_cast<Key>(e.key.scancode);
                o.down = e.key.down;
                o.repeat = e.key.repeat;
                add(key);
                break;
            case SDL_EVENT_TEXT_INPUT:
                o.text = e.text.text;
                add(text);
                break;
            case SDL_EVENT_TEXT_EDITING:
                o.text = e.edit.text;
                add(composing);
                break;
            case SDL_EVENT_MOUSE_MOTION:
                o.x = e.motion.x, o.y = e.motion.y, o.dx = e.motion.xrel, o.dy = e.motion.yrel;
                add(mouse_move);
                break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP:
                static_assert(SDL_BUTTON_RIGHT == static_cast<int>(MouseButton::right) && SDL_BUTTON_X2 == static_cast<int>(MouseButton::forward));
                o.button = static_cast<MouseButton>(e.button.button);
                o.down = e.button.down;
                o.x = e.button.x, o.y = e.button.y;
                add(mouse_button);
                break;
            case SDL_EVENT_MOUSE_WHEEL:
                o.dx = e.wheel.x, o.dy = e.wheel.y;
                if (e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED) o.dx = -o.dx, o.dy = -o.dy;
                add(wheel);
                break;
            case SDL_EVENT_GAMEPAD_ADDED:
                if (SDL_Gamepad* g = SDL_OpenGamepad(e.gdevice.which)) {
                    pads[e.gdevice.which].reset(g);
                    o.pad = e.gdevice.which;
                    add(pad_added);
                }
                break;
            case SDL_EVENT_GAMEPAD_REMOVED:
                pads.erase(e.gdevice.which);
                o.pad = e.gdevice.which;
                add(pad_removed);
                break;
            case SDL_EVENT_GAMEPAD_BUTTON_DOWN: case SDL_EVENT_GAMEPAD_BUTTON_UP:
                static_assert(SDL_GAMEPAD_BUTTON_DPAD_RIGHT == static_cast<int>(PadButton::right) && SDL_GAMEPAD_BUTTON_START == static_cast<int>(PadButton::start));
                if (e.gbutton.button > SDL_GAMEPAD_BUTTON_DPAD_RIGHT) break;
                o.pad = e.gbutton.which;
                o.pad_button = static_cast<PadButton>(e.gbutton.button);
                o.down = e.gbutton.down;
                add(pad_button);
                break;
            case SDL_EVENT_GAMEPAD_AXIS_MOTION:
                static_assert(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER == static_cast<int>(PadAxis::right_trigger));
                o.pad = e.gaxis.which;
                o.pad_axis = static_cast<PadAxis>(e.gaxis.axis);
                o.x = std::max(-1.0f, static_cast<float>(e.gaxis.value) / 32767);
                add(pad_axis);
                break;
            default:
                if (e.type == wake_event) {
                    waking = false;
                    add(woken);
                }
        }
    }
};

Window::Window(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Window::~Window() = default;

Result<std::unique_ptr<Window>> Window::create(const WindowDesc& desc) {
    SDL_SetMainReady();
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    // As a foreground program SDL would first activate the Dock and sleep for 0.3 seconds. This does what is needed itself.
    SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");
    SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0");
    SDL_SetHint(SDL_HINT_VIDEO_METAL_AUTO_RESIZE_DRAWABLE, "0");  // the swapchain sets the size
    SDL_SetHint(SDL_HINT_AUTO_UPDATE_JOYSTICKS, "0");  // or wait() would wake a thousand times a second while a gamepad is connected
    set_up_application(desc.focus);
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) return failed("cannot reach the window system");
    auto impl = std::make_unique<Impl>();
    const SDL_DisplayID display = desc.display ? nth_display(*desc.display) : SDL_GetPrimaryDisplay();
    if (display == 0) return fail(ErrorCode::not_found, desc.display ? "there is no display " + std::to_string(*desc.display) : std::string("no display is connected"), "display");
    const float density = density_of(display);
    const SDL_PropertiesID p = SDL_CreateProperties();
    SDL_SetStringProperty(p, SDL_PROP_WINDOW_CREATE_TITLE_STRING, desc.title.c_str());
    SDL_SetNumberProperty(p, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, points(desc.pixels.width, density));
    SDL_SetNumberProperty(p, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, points(desc.pixels.height, density));
    SDL_SetNumberProperty(p, SDL_PROP_WINDOW_CREATE_X_NUMBER,
                          desc.position ? desc.position->first : static_cast<Sint64>(SDL_WINDOWPOS_CENTERED_DISPLAY(display)));
    SDL_SetNumberProperty(p, SDL_PROP_WINDOW_CREATE_Y_NUMBER,
                          desc.position ? desc.position->second : static_cast<Sint64>(SDL_WINDOWPOS_CENTERED_DISPLAY(display)));
    SDL_SetNumberProperty(p, SDL_PROP_WINDOW_CREATE_FLAGS_NUMBER, static_cast<Sint64>(kSurfaceFlag | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_RESIZABLE));
    impl->window.reset(SDL_CreateWindowWithProperties(p));
    SDL_DestroyProperties(p);
    if (!impl->window) return failed("cannot open a window");
    impl->surface = make_surface(impl->window.get());
    if (impl->surface == nullptr || layer_of(impl->surface) == nullptr) return failed("nothing can be drawn to the window");
    impl->wake_event = SDL_RegisterEvents(1);
    SDL_AddEventWatch(&Impl::watch, impl.get());
    bring_to_front(impl->window.get(), desc.focus);
    return std::unique_ptr<Window>(new Window(std::move(impl)));
}

void* Window::native_layer() const { return layer_of(impl_->surface); }

Size Window::pixels() const {
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(impl_->window.get(), &w, &h);
    return {static_cast<std::uint32_t>(std::max(w, 1)), static_cast<std::uint32_t>(std::max(h, 1))};
}

Display Window::display() const {
    const SDL_DisplayID id = SDL_GetDisplayForWindow(impl_->window.get());
    const char* name = SDL_GetDisplayName(id);
    const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(id);
    return {.name = name ? name : "", .hz = mode ? static_cast<double>(mode->refresh_rate) : 0, .scale = SDL_GetWindowPixelDensity(impl_->window.get()),
            .hdr_headroom = SDL_GetFloatProperty(SDL_GetWindowProperties(impl_->window.get()), SDL_PROP_WINDOW_HDR_HEADROOM_FLOAT, 1)};
}

bool Window::visible() const { return (SDL_GetWindowFlags(impl_->window.get()) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED | SDL_WINDOW_OCCLUDED)) == 0; }
bool Window::fullscreen() const { return (SDL_GetWindowFlags(impl_->window.get()) & SDL_WINDOW_FULLSCREEN) != 0; }
std::pair<int, int> Window::position() const {
    int x = 0, y = 0;
    SDL_GetWindowPosition(impl_->window.get(), &x, &y);
    return {x, y};
}
bool Window::focused() const { return (SDL_GetWindowFlags(impl_->window.get()) & SDL_WINDOW_INPUT_FOCUS) != 0; }

void Window::set_title(const std::string& title) { SDL_SetWindowTitle(impl_->window.get(), title.c_str()); }

Result<void> Window::resize(Size size) {
    if (fullscreen())
        if (auto ok = set_fullscreen(false); !ok) return ok;
    const float density = SDL_GetWindowPixelDensity(impl_->window.get());
    if (!SDL_SetWindowSize(impl_->window.get(), points(size.width, density), points(size.height, density))) return failed("cannot resize the window");
    SDL_SyncWindow(impl_->window.get());
    return {};
}

Result<void> Window::set_fullscreen(bool on) {
    if (!SDL_SetWindowFullscreen(impl_->window.get(), on)) return failed("cannot change to or from full screen");
    SDL_SyncWindow(impl_->window.get());
    return {};
}

Result<void> Window::move_to_display(std::uint32_t n) {
    const SDL_DisplayID to = nth_display(n);
    if (to == 0) return fail(ErrorCode::not_found, "there is no display " + std::to_string(n), "display");
    const int centered = static_cast<int>(SDL_WINDOWPOS_CENTERED_DISPLAY(to));
    if (!SDL_SetWindowPosition(impl_->window.get(), centered, centered)) return failed("cannot move the window");
    SDL_SyncWindow(impl_->window.get());
    return {};
}

void Window::hide() {
    SDL_HideWindow(impl_->window.get());
    static_cast<void>(poll());  // the system acts on it
}
void Window::minimise() { SDL_MinimizeWindow(impl_->window.get()); }
void Window::restore() { SDL_RestoreWindow(impl_->window.get()); }
void Window::capture_mouse(bool on) { SDL_SetWindowRelativeMouseMode(impl_->window.get(), on); }
void Window::text_input(bool on) {
    if (on) SDL_StartTextInput(impl_->window.get());
    else SDL_StopTextInput(impl_->window.get());
}
std::string Window::clipboard() const {
    const std::unique_ptr<char, decltype(&SDL_free)> text(SDL_GetClipboardText(), &SDL_free);
    return text ? std::string(text.get()) : std::string();
}
void Window::set_clipboard(const std::string& text) { SDL_SetClipboardText(text.c_str()); }

namespace {
// What has to stay until the dialog has answered.
struct Asked {
    std::string kind, endings;
    SDL_DialogFileFilter filter{};
    std::function<void(Result<std::optional<std::filesystem::path>>)> done;
};
void SDLCALL answered(void* data, const char* const* files, int) {
    const std::unique_ptr<Asked> asked(static_cast<Asked*>(data));
    if (files == nullptr) {
        asked->done(fail(ErrorCode::capability_missing, std::string("no file dialog: ") + SDL_GetError()));
    } else if (*files == nullptr) {
        asked->done(std::optional<std::filesystem::path>{});
    } else {
        asked->done(std::optional<std::filesystem::path>(std::u8string(reinterpret_cast<const char8_t*>(*files))));
    }
}
}  // namespace

void Window::choose_file(const std::string& kind, const std::string& endings, std::function<void(Result<std::optional<std::filesystem::path>>)> done) {
    auto asked = std::make_unique<Asked>(Asked{.kind = kind, .endings = endings, .done = std::move(done)});
    asked->filter = {asked->kind.c_str(), asked->endings.c_str()};
    Asked* const held = asked.release();  // `answered` takes it back
    SDL_ShowOpenFileDialog(&answered, held, impl_->window.get(), &held->filter, 1, nullptr, false);
}

std::vector<Event> Window::poll() {
    std::vector<Event> out;
    if (impl_->in_live_resize) return out;
    SDL_UpdateGamepads();
    for (SDL_Event e; SDL_PollEvent(&e);) impl_->translate(e, out);
    return out;
}

std::vector<Event> Window::wait(std::optional<double> seconds) {
    // Without the automatic updates, gamepads have to be asked now and then: twenty times a second if there is one.
    const double poll_every = impl_->pads.empty() ? 1.0 : 0.05;
    const double end = seconds ? now() + *seconds : 0;
    for (;;) {
        std::vector<Event> out = poll();
        const double left = seconds ? end - now() : poll_every;
        if (!out.empty() || left <= 0) return out;
        SDL_WaitEventTimeout(nullptr, static_cast<Sint32>(std::ceil(std::min(left, poll_every) * 1000)));
    }
}

void Window::wake() {
    if (impl_->waking.exchange(true)) return;  // one is on its way
    SDL_Event e{};
    e.type = impl_->wake_event;
    SDL_PushEvent(&e);
}

double Window::now() { return static_cast<double>(SDL_GetTicksNS()) * 1e-9; }

void Window::on_live_resize(std::function<void()> draw) { impl_->live_resize = std::move(draw); }

void show_error(const std::string& title, const std::string& message) {
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, title.c_str(), message.c_str(), nullptr);
}

bool confirm(const std::string& title, const std::string& message, const std::string& yes, const std::string& no) {
    const SDL_MessageBoxButtonData buttons[] = {
        {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT | SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, no.c_str()}, {0, 1, yes.c_str()}};
    const SDL_MessageBoxData box{SDL_MESSAGEBOX_WARNING, nullptr, title.c_str(), message.c_str(), 2, buttons, nullptr};
    int pressed = 0;
    return SDL_ShowMessageBox(&box, &pressed) && pressed == 1;
}

}  // namespace aether::window
