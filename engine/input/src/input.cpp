#include "aether/input/input.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>

namespace aether::input {
namespace {

constexpr std::array<std::string_view, 4> kModifiers{"Ctrl", "Shift", "Alt", "GUI"};

const std::map<std::uint16_t, std::string>& key_table() {
    static const auto table = [] {
        std::map<std::uint16_t, std::string> out;
        for (int i = 0; i < 26; ++i) out[static_cast<std::uint16_t>(4 + i)] = std::string(1, static_cast<char>('A' + i));
        for (int i = 0; i < 10; ++i) out[static_cast<std::uint16_t>(30 + i)] = std::string(1, static_cast<char>('0' + (i + 1) % 10));
        std::uint16_t at = 40;
        for (const char* name : {"Return", "Escape", "Backspace", "Tab", "Space", "-", "=", "[", "]", "\\", "#", ";", "'", "`", ",", ".", "/"}) out[at++] = name;
        for (int i = 0; i < 12; ++i) out[static_cast<std::uint16_t>(58 + i)] = std::format("F{}", i + 1);
        at = 74;
        for (const char* name : {"Home", "PageUp", "Delete", "End", "PageDown", "Right", "Left", "Down", "Up"}) out[at++] = name;
        for (int i = 0; i < 8; ++i) out[static_cast<std::uint16_t>(224 + i)] = std::format("{} {}", i < 4 ? "Left" : "Right", kModifiers[static_cast<std::size_t>(i % 4)]);
        return out;
    }();
    return table;
}

bool known_key(std::string_view name) {
    return std::ranges::any_of(key_table(), [&](const auto& k) { return k.second == name; });
}

Result<std::vector<std::string>> names(const Json& value, const std::string& path, const std::vector<std::string_view>& allowed) {
    const Json::Array* array = value.as_array();
    if (!array) return fail(ErrorCode::invalid_value, "a list of names", path);
    std::vector<std::string> out;
    for (const Json& one : *array) {
        const std::string* name = one.as_string();
        const bool ok = name && (allowed.empty() ? known_key(*name) : std::ranges::find(allowed, std::string_view(*name)) != allowed.end());
        if (!ok) return fail(ErrorCode::invalid_value, name ? "there is no key or button named '" + *name + "'" : std::string("a name"), path);
        out.push_back(*name);
    }
    return out;
}

const std::vector<std::string_view> kMouse{"left", "right", "middle", "back", "forward"};
const std::vector<std::string_view> kPad{"a", "b", "x", "y", "back", "start", "left_stick", "right_stick", "left_shoulder", "right_shoulder",
                                         "up", "down", "left", "right", "left_trigger", "right_trigger"};

}  // namespace

std::string_view key_name(std::uint16_t usage) {
    const auto it = key_table().find(usage);
    return it == key_table().end() ? std::string_view{} : std::string_view(it->second);
}

Map Map::defaults() {
    Map map;
    map.actions["move"] = {.kind = Kind::direction, .up = {"W", "Up"}, .down = {"S", "Down"}, .left = {"A", "Left"}, .right = {"D", "Right"}, .stick = "left"};
    map.actions["look"] = {.kind = Kind::turn, .stick = "right", .mouse_scale = 0.1f, .stick_rate = 150};
    map.actions["jump"] = {.keys = {"Space"}, .pad = {"a"}};
    map.actions["attack"] = {.mouse = {"left"}, .pad = {"x"}};
    map.actions["interact"] = {.keys = {"E"}, .pad = {"y"}};
    map.actions["run"] = {.keys = {"Left Shift"}, .pad = {"left_stick"}};
    map.actions["menu"] = {.keys = {"Escape"}, .pad = {"start"}};
    return map;
}

Result<void> Map::merge(const Json& file) {
    if (!file.as_object()) return fail(ErrorCode::invalid_value, "input.json holds an object");
    if (const Json* zone = file.find("dead_zone")) {
        const auto v = zone->as_number();
        if (!v || !(*v >= 0 && *v < 0.9)) return fail(ErrorCode::invalid_value, "a number from 0 to 0.9", "dead_zone");
        dead_zone = static_cast<float>(*v);
    }
    const Json* list = file.find("actions");
    if (!list) return {};
    if (!list->as_object()) return fail(ErrorCode::invalid_value, "an object of actions", "actions");
    for (const auto& [name, given] : *list->as_object()) {
        const std::string path = "actions." + name;
        if (!given.as_object()) return fail(ErrorCode::invalid_value, "an object", path);
        Action a;
        bool axis = false;
        for (const auto& [key, value] : *given.as_object()) {
            const std::string at = path + "." + key;
            const auto number = value.as_number();
            if (key == "axis") {
                axis = value.as_bool().value_or(false);
            } else if (key == "keys" && value.as_object()) {
                axis = true;
                for (const auto& [way, keys] : *value.as_object()) {
                    std::vector<std::string>* into = way == "up" ? &a.up : way == "down" ? &a.down : way == "left" ? &a.left : way == "right" ? &a.right : nullptr;
                    if (!into) return fail(ErrorCode::invalid_value, "up, down, left or right", at);
                    auto read = names(keys, at + "." + way, {});
                    if (!read) return fail(std::move(read.error()));
                    *into = std::move(*read);
                }
            } else if (key == "keys" || key == "pad" || (key == "mouse" && value.as_array())) {
                auto read = names(value, at, key == "keys" ? std::vector<std::string_view>{} : key == "pad" ? kPad : kMouse);
                if (!read) return fail(std::move(read.error()));
                (key == "keys" ? a.keys : key == "pad" ? a.pad : a.mouse) = std::move(*read);
            } else if ((key == "mouse" || key == "stick_rate") && number && *number > 0 && *number <= 10000) {
                (key == "mouse" ? a.mouse_scale : a.stick_rate) = static_cast<float>(*number);
            } else if (key == "stick" && value.as_string() && (*value.as_string() == "left" || *value.as_string() == "right")) {
                a.stick = *value.as_string();
                axis = true;
            } else {
                return fail(ErrorCode::invalid_value, "not a setting of an action, or not this value", at);
            }
        }
        a.kind = a.mouse_scale > 0 || a.stick_rate > 0 ? Kind::turn : axis ? Kind::direction : Kind::button;
        actions[name] = std::move(a);
    }
    return {};
}

Result<Frame> frame_from_json(const Map& map, const Json& actions) {
    if (!actions.as_object()) return fail(ErrorCode::invalid_value, "an object: action to value", "actions");
    Frame out;
    for (const auto& [name, value] : *actions.as_object()) {
        const auto it = map.actions.find(name);
        if (it == map.actions.end()) {
            std::string all;
            for (const auto& [known, action] : map.actions) all += (all.empty() ? "" : ", ") + known;
            return fail(ErrorCode::not_found, "there is no action '" + name + "'; there are: " + all, "actions." + name);
        }
        Value v;
        if (it->second.kind == Kind::button) {
            const auto held = value.as_bool();
            if (!held) return fail(ErrorCode::invalid_value, "true or false", "actions." + name);
            v.held = *held;
        } else {
            const Json::Array* pair = value.as_array();
            const auto x = pair && pair->size() == 2 ? (*pair)[0].as_number() : std::nullopt;
            const auto y = pair && pair->size() == 2 ? (*pair)[1].as_number() : std::nullopt;
            const double most = it->second.kind == Kind::direction ? 1.0 : 3600.0;
            if (!x || !y || !(std::abs(*x) <= most && std::abs(*y) <= most))
                return fail(ErrorCode::invalid_value, std::format("[x, y], each at most {} either way", most), "actions." + name);
            v.x = static_cast<float>(*x);
            v.y = static_cast<float>(*y);
            v.held = v.x != 0 || v.y != 0;
        }
        out[name] = v;  // also at rest: it then overrides what the devices say
    }
    return out;
}

Json to_json(const Map& map, const Frame& frame) {
    Json out = Json::make_object();
    for (const auto& [name, v] : frame) {
        const auto it = map.actions.find(name);
        if (it == map.actions.end() || it->second.kind == Kind::button) out.set(name, Json(v.held));
        else out.set(name, Json(Json::Array{v.x, v.y}));
    }
    return out;
}

void Devices::press(std::string_view device, std::string_view name, bool down) {
    if (name.empty()) return;
    const std::string full = std::string(device) + std::string(name);
    const std::lock_guard lock(mutex_);
    if (down) {
        if (down_.insert(full).second) struck_.insert(full);
        tapped_.insert(full);
    } else {
        down_.erase(full);
    }
}

void Devices::mouse_move(float dx, float dy) {
    const std::lock_guard lock(mutex_);
    mouse_x_ += dx;
    mouse_y_ += dy;
}

void Devices::stick(bool right, float x, float y) {
    const std::lock_guard lock(mutex_);
    stick_[right ? 1 : 0][0] = x;
    stick_[right ? 1 : 0][1] = y;
}

void Devices::release_all() {
    const std::lock_guard lock(mutex_);
    down_.clear();
    tapped_.clear();
    struck_.clear();
    pointing_ = {};
    pointing_.lost = true;
    leaning_x_ = leaning_y_ = 0;
    mouse_x_ = mouse_y_ = wheel_ = 0;
    for (auto& s : stick_) s[0] = s[1] = 0;
}

void Devices::pointer(float x, float y, float width) {
    const std::lock_guard lock(mutex_);
    pointing_.moved = pointing_.moved || !pointing_.pointer || x != pointing_.px || y != pointing_.py;
    pointing_.pointer = true;
    pointing_.px = x;
    pointing_.py = y;
    pointing_.width = width;
}
void Devices::picture_height(float pixels) {
    const std::lock_guard lock(mutex_);
    picture_height_ = pixels;
}
void Devices::pointer_button(bool down) {
    const std::lock_guard lock(mutex_);
    (down ? pointing_.pressed : pointing_.released) = true;
}

Menu Devices::menu() {
    const std::lock_guard lock(mutex_);
    Menu out = pointing_;
    pointing_.moved = pointing_.pressed = pointing_.released = false;
    pointing_.typed.clear();
    pointing_.wheel = 0;
    pointing_.lost = false;
    const auto any = [&](const char* a, const char* b) { return struck_.contains(a) || struck_.contains(b); };
    out.x = (any("key:Right", "pad:right") ? 1 : 0) - (any("key:Left", "pad:left") ? 1 : 0);
    out.y = (any("key:Down", "pad:down") ? 1 : 0) - (any("key:Up", "pad:up") ? 1 : 0);
    out.accept = any("key:Return", "pad:a");
    out.back = any("key:Escape", "pad:b");
    if (struck_.contains("key:Tab")) out.tab = down_.contains("key:Left Shift") || down_.contains("key:Right Shift") ? -1 : 1;
    struck_.clear();
    const auto lean = [](float v) { return v > 0.5f ? 1 : v < -0.5f ? -1 : 0; };
    const int x = lean(stick_[0][0]), y = lean(stick_[0][1]);  // y down already
    if (x != 0 && x != leaning_x_) out.x = x;
    if (y != 0 && y != leaning_y_) out.y = y;
    leaning_x_ = x;
    leaning_y_ = y;
    return out;
}

void Devices::wheel(float notches) {
    const std::lock_guard lock(mutex_);
    wheel_ += notches;
    pointing_.wheel += notches;
}

std::optional<Pointer> Devices::pointing() {
    const std::lock_guard lock(mutex_);
    const float turned = std::exchange(wheel_, 0.0f);
    if (!(cursor_free_ || dragging_) || !pointing_.pointer || pointing_.width <= 0) return std::nullopt;
    Pointer out{.x = std::clamp(pointing_.px / pointing_.width, 0.0f, 1.0f), .y = std::clamp(pointing_.py / 1080.0f, 0.0f, 1.0f),
                .aspect = pointing_.width / 1080.0f, .wheel = turned, .height = picture_height_};
    constexpr std::pair<std::uint8_t, const char*> kButtons[]{{Pointer::kLeft, "mouse:left"}, {Pointer::kRight, "mouse:right"}, {Pointer::kMiddle, "mouse:middle"}};
    for (const auto& [bit, name] : kButtons)
        if (down_.contains(name) || tapped_.contains(name)) out.buttons |= bit;
    return out;
}

Frame Devices::sample(const Map& map, float dt) {
    const std::lock_guard lock(mutex_);
    const auto any = [&](std::string_view device, const std::vector<std::string>& list) {
        return std::ranges::any_of(list, [&](const std::string& name) {
            const std::string full = std::string(device) + name;
            return down_.contains(full) || tapped_.contains(full);
        });
    };
    Frame out;
    for (const auto& [name, a] : map.actions) {
        // The stick, without its dead zone; y is up from here on.
        float sx = 0, sy = 0;
        if (!a.stick.empty()) {
            const float* raw = stick_[a.stick == "right" ? 1 : 0];
            const float length = std::hypot(raw[0], raw[1]);
            if (length > map.dead_zone) {
                const float to = std::min((length - map.dead_zone) / (1 - map.dead_zone), 1.0f) / length;
                sx = raw[0] * to;
                sy = -raw[1] * to;
            }
        }
        Value v;
        if (a.kind == Kind::button) {
            v.held = any("key:", a.keys) || any("mouse:", a.mouse) || any("pad:", a.pad);
        } else if (a.kind == Kind::direction) {
            v.x = sx + (any("key:", a.right) ? 1.0f : 0.0f) - (any("key:", a.left) ? 1.0f : 0.0f);
            v.y = sy + (any("key:", a.up) ? 1.0f : 0.0f) - (any("key:", a.down) ? 1.0f : 0.0f);
            if (const float length = std::hypot(v.x, v.y); length > 1) v.x /= length, v.y /= length;
            v.held = v.x != 0 || v.y != 0;
        } else {
            v.x = mouse_x_ * a.mouse_scale + sx * a.stick_rate * dt;
            v.y = -mouse_y_ * a.mouse_scale + sy * a.stick_rate * dt;
            v.held = v.x != 0 || v.y != 0;
        }
        if (v.held) out.emplace(name, v);
    }
    tapped_.clear();
    mouse_x_ = mouse_y_ = 0;
    return out;
}

}  // namespace aether::input
