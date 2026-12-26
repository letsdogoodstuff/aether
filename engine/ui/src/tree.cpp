#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <system_error>

#include "aether/ui/ui.h"

namespace aether::ui {
namespace {

// What a style may hold. `length`: a number or "N%"; `edge`: also below zero.
enum class Takes : std::uint8_t { length, edge, amount, choice, color, word };
struct Property {
    std::string_view name;
    Takes takes;
    std::string_view choices = {};  // of `choice`, between bars
};
constexpr Property kProperties[]{
    {"flexDirection", Takes::choice, "row|column|row-reverse|column-reverse"},
    {"flexWrap", Takes::choice, "nowrap|wrap|wrap-reverse"},
    {"justifyContent", Takes::choice, "flex-start|center|flex-end|space-between|space-around|space-evenly"},
    {"alignItems", Takes::choice, "stretch|flex-start|center|flex-end|baseline"},
    {"alignSelf", Takes::choice, "auto|stretch|flex-start|center|flex-end|baseline"},
    {"alignContent", Takes::choice, "stretch|flex-start|center|flex-end|space-between|space-around|space-evenly"},
    {"position", Takes::choice, "relative|absolute"},
    {"display", Takes::choice, "flex|none"},
    {"overflow", Takes::choice, "visible|hidden|scroll"},
    {"textAlign", Takes::choice, "left|center|right"},
    {"pointerEvents", Takes::choice, "auto|none"},
    {"flex", Takes::amount}, {"flexGrow", Takes::amount}, {"flexShrink", Takes::amount}, {"flexBasis", Takes::length},
    {"width", Takes::length}, {"height", Takes::length}, {"minWidth", Takes::length}, {"minHeight", Takes::length},
    {"maxWidth", Takes::length}, {"maxHeight", Takes::length},
    {"margin", Takes::edge}, {"marginTop", Takes::edge}, {"marginRight", Takes::edge}, {"marginBottom", Takes::edge}, {"marginLeft", Takes::edge},
    {"padding", Takes::length}, {"paddingTop", Takes::length}, {"paddingRight", Takes::length}, {"paddingBottom", Takes::length},
    {"paddingLeft", Takes::length},
    {"top", Takes::edge}, {"right", Takes::edge}, {"bottom", Takes::edge}, {"left", Takes::edge},
    {"gap", Takes::length}, {"rowGap", Takes::length}, {"columnGap", Takes::length},
    {"borderWidth", Takes::amount}, {"borderRadius", Takes::amount}, {"opacity", Takes::amount}, {"fontSize", Takes::amount},
    {"color", Takes::color}, {"backgroundColor", Takes::color}, {"borderColor", Takes::color},
    {"font", Takes::word},
};

constexpr double kMostLength = 100'000;

bool within(double v, double least) { return v >= least && v <= kMostLength; }

// The arguments of rgb() and rgba(): between commas, or blanks with "/" before the alpha.
std::optional<std::uint32_t> functional(std::string_view text) {
    if (!text.ends_with(')')) return std::nullopt;
    text.remove_suffix(1);
    if (text.starts_with("rgba(")) text.remove_prefix(5);
    else if (text.starts_with("rgb(")) text.remove_prefix(4);
    else return std::nullopt;
    std::uint32_t out = 0;
    std::size_t at = 0, n = 0;
    const auto skip = [&] {
        while (at < text.size() && (text[at] == ' ' || text[at] == ',' || text[at] == '/')) ++at;
    };
    for (skip(); at < text.size(); skip(), ++n) {
        double v = 0;
        const auto [end, error] = std::from_chars(text.data() + at, text.data() + text.size(), v);
        if (error != std::errc() || n > 3 || !std::isfinite(v)) return std::nullopt;
        at = static_cast<std::size_t>(end - text.data());
        const bool percent = at < text.size() && text[at] == '%';
        if (percent) ++at;
        // A channel is 0 to 255 or a percentage, the alpha 0 to 1 or a percentage; beyond is held to the range, as CSS does.
        const double share = percent ? v / 100 : n == 3 ? v : v / 255;
        out |= static_cast<std::uint32_t>(std::lround(std::clamp(share, 0.0, 1.0) * 255)) << (8 * n);
    }
    if (n == 3) out |= 0xff000000u;
    else if (n != 4) return std::nullopt;
    return out;
}

std::string_view wrong_with(const Property& p, const Json& value) {
    const std::string* text = value.as_string();
    switch (p.takes) {
        case Takes::length:
        case Takes::edge: {
            const double least = p.takes == Takes::edge ? -kMostLength : 0;
            if (const auto n = value.as_number()) return within(*n, least) ? "" : "out of range";
            double out = 0;
            if (text && text->ends_with('%') &&
                std::from_chars(text->data(), text->data() + text->size() - 1, out).ptr == text->data() + text->size() - 1 && within(out, least))
                return "";
            return "expected a number or \"N%\"";
        }
        case Takes::amount: {
            const auto n = value.as_number();
            return n && within(*n, 0) ? "" : "expected a number, not below 0";
        }
        case Takes::choice: {
            if (!text || text->empty() || text->find('|') != std::string::npos) return "not one of its values";
            const std::string bars = "|" + std::string(p.choices) + "|";
            return bars.find("|" + *text + "|") != std::string::npos ? "" : "not one of its values";
        }
        case Takes::color:
            return text && color_from(*text) ? "" : "expected \"#rrggbb\", \"#rrggbbaa\", \"rgb(r, g, b)\" or \"rgba(r, g, b, a)\"";
        case Takes::word: return text && !text->empty() && text->size() <= 256 ? "" : "expected a path";
    }
    return "not known";
}

}  // namespace

std::optional<std::uint32_t> color_from(std::string_view text) {
    if (!text.starts_with('#')) return functional(text);
    if (text.size() != 7 && text.size() != 9) return std::nullopt;
    std::uint32_t out = 0xff000000u;
    for (std::size_t i = 0; 1 + 2 * i < text.size(); ++i) {
        unsigned byte = 0;
        const char* from = text.data() + 1 + 2 * i;
        const auto [end, error] = std::from_chars(from, from + 2, byte, 16);
        if (error != std::errc() || end != from + 2) return std::nullopt;
        out = (out & ~(0xffu << (8 * i))) | byte << (8 * i);
    }
    return out;
}

namespace {

constexpr std::string_view kStateProperties[]{"color", "backgroundColor", "borderColor", "borderWidth", "borderRadius", "opacity"};

// What a button or a menu looks like where the script says nothing: whoever writes only ui.button("Continue") gets a
// menu that can be used.
void set_unless(Node& n, std::string_view like, std::string_view key, Json value) {
    if (!n.style.as_object()) n.style = Json::make_object();
    for (const auto& [name, v] : *n.style.as_object())
        if (std::string_view(name).starts_with(like)) return;
    n.style.set(std::string(key), std::move(value));
}

struct Parser {
    std::size_t nodes = 0, text = 0;

    Result<Node> node(const Json& json, const std::string& at, std::size_t depth) {
        const auto wrong = [&](std::string why) { return fail(ErrorCode::invalid_value, at + ": " + std::move(why), "ui"); };
        if (depth > kMostDepth) return wrong(std::format("nested more than {} deep", kMostDepth));
        if (++nodes > kMostNodes) return wrong(std::format("more than {} elements", kMostNodes));
        const Json::Object* object = json.as_object();
        if (!object) return wrong("expected an element, as ui.box() makes it");
        Node out;
        bool named_kind = false;
        const Json* children = nullptr;
        const std::string* typed = nullptr;  // `value` as a string
        const char* of_fields = nullptr;     // a property that only a field has
        for (const auto& [key, value] : *object) {
            const std::string* string = value.as_string();
            const auto flag = [&](bool& into) {
                into = value.as_bool().value_or(false);
                return value.as_bool().has_value();
            };
            const auto number = [&](double& into) {
                into = value.as_number().value_or(0);
                return value.as_number() && std::abs(into) <= 1e9;
            };
            bool good = true;
            if (key == "kind") {
                good = false;
                for (int k = 0; k <= static_cast<int>(Kind::field); ++k)
                    if (string && *string == to_string(static_cast<Kind>(k))) out.kind = static_cast<Kind>(k), good = named_kind = true;
            } else if (key == "name") {
                good = string && string->size() <= 128;
                if (good) out.name = *string;
            } else if (key == "text" || key == "src") {
                good = string && string->size() <= kMostText && (text += string->size()) <= kMostTreeText;
                if (good) (key == "text" ? out.text : out.src) = *string;
            } else if (key == "style") {
                if (value.is_null()) continue;
                if (!value.as_object()) return wrong("style: expected an object");
                for (const auto& [name, v] : *value.as_object()) {
                    const auto* found = std::ranges::find(kProperties, std::string_view(name), &Property::name);
                    if (found == std::end(kProperties)) return wrong("style." + name.substr(0, 64) + ": there is no such property here");
                    if (const std::string_view why = wrong_with(*found, v); !why.empty()) return wrong("style." + name + ": " + std::string(why));
                }
                out.style = value;
            } else if (key == "children") {
                good = value.as_array();
                children = &value;
            } else if (key == "placeholder") {
                of_fields = "placeholder";
                good = string && string->size() <= kMostText && (text += string->size()) <= kMostTreeText;
                if (good) out.placeholder = *string;
            } else if (key == "max_length") {
                of_fields = "max_length";
                const double most = value.as_number().value_or(0);
                good = value.as_number() && most >= 1 && most <= static_cast<double>(kMostText) && most == std::floor(most);
                if (good) out.max_length = static_cast<std::size_t>(most);
            } else if (key == "multiline") {
                of_fields = "multiline";
                good = flag(out.multiline);
            } else if (key == "drag") {
                good = flag(out.drag);
            } else if (key == "drop") {
                good = flag(out.drop);
            } else if (key == "hovers") {
                good = flag(out.hovers);
            } else if (key == "stick") {
                good = string && *string == "end";
                out.stick_end = good;
            } else if (key == "secret") {
                of_fields = "secret";
                good = flag(out.secret);
            } else if (key == "value") {
                if (string) typed = string;
                else if (value.as_bool()) out.value = *value.as_bool() ? 1 : 0;
                else good = number(out.value);
            } else if (key == "min") {
                good = number(out.min);
            } else if (key == "max") {
                good = number(out.max);
            } else if (key == "disabled") {
                good = flag(out.disabled);
            } else if (key == "autofocus") {
                good = flag(out.autofocus);
            } else if (key == "modal") {
                good = flag(out.modal);
                out.keeps_game = good && !out.modal;
            } else if (key == "fit") {
                good = string && (*string == "contain" || *string == "cover" || *string == "stretch");
                if (good) out.fit = *string;
            } else if (key == "hover" || key == "active" || key == "focus") {
                if (value.is_null()) continue;
                if (!value.as_object()) return wrong(key + ": expected an object");
                for (const auto& [name, v] : *value.as_object()) {
                    const auto* found = std::ranges::find(kProperties, std::string_view(name), &Property::name);
                    if (found == std::end(kProperties) || std::ranges::find(kStateProperties, std::string_view(name)) == std::end(kStateProperties))
                        return wrong(key + "." + name.substr(0, 64) + ": a state changes only colours, borderWidth, borderRadius and opacity");
                    if (const std::string_view why = wrong_with(*found, v); !why.empty()) return wrong(key + "." + name + ": " + std::string(why));
                }
                (key == "hover" ? out.hover : key == "active" ? out.active : out.focus) = value;
            } else {
                return wrong(key.substr(0, 64) + ": an element has no such property");
            }
            if (!good) return wrong(key + ": not a value it takes");
        }
        if (!named_kind) return wrong("expected an element, as ui.box() makes it");
        if (out.kind == Kind::field) {
            if (!typed) return wrong("value: a field takes a string");
            if (typed->size() > kMostText || (text += typed->size()) > kMostTreeText) return wrong("value: not a value it takes");
            if (out.name.empty()) return wrong("a field needs a name");
            if (children && !children->as_array()->empty()) return wrong("a field holds no elements");
            out.text = *typed;
            set_unless(out, "padding", "padding", Json(8.0));
            if (!out.style.find("width")) set_unless(out, "minWidth", "minWidth", Json(320.0));
        } else {
            if (typed) return wrong("value: not a value it takes");
            if (of_fields) return wrong(std::string(of_fields) + ": only a field has that");
        }
        if (children) {
            if (out.kind == Kind::text && !children->as_array()->empty()) return wrong("a text holds no elements");
            std::size_t i = 0;
            for (const Json& child : *children->as_array()) {
                auto made = node(child, at + "." + std::to_string(i++), depth + 1);
                if (!made) return made;
                out.children.push_back(std::move(*made));
            }
        }
        if ((out.drag || out.drop || out.hovers) && out.name.empty()) return wrong("drag, drop and hovers need a name");
        if (scrolls(out) && out.name.empty()) return wrong("an element that scrolls needs a name");
        if (out.stick_end && !scrolls(out)) return wrong("stick: only an element with overflow \"scroll\" has that");
        if (out.kind == Kind::button) {
            set_unless(out, "padding", "padding", Json(16.0));
            if (!out.style.find("width")) set_unless(out, "minWidth", "minWidth", Json(240.0));
        }
        if (out.modal) {
            set_unless(out, "flexDirection", "flexDirection", Json(std::string("column")));
            set_unless(out, "justifyContent", "justifyContent", Json(std::string("center")));
            set_unless(out, "alignItems", "alignItems", Json(std::string("center")));
            set_unless(out, "gap", "gap", Json(16.0));
            set_unless(out, "backgroundColor", "backgroundColor", Json(std::string("#00000099")));
        }
        return out;
    }
};

}  // namespace

bool scrolls(const Node& node) {
    const Json* v = node.style.find("overflow");
    return v && v->as_string() && *v->as_string() == "scroll";
}

std::string_view to_string(Kind kind) {
    constexpr std::string_view names[]{"box", "text", "button", "image", "slider", "toggle", "list", "field"};
    return names[static_cast<std::size_t>(kind)];
}

Json marked(std::string_view name, bool has_keys) {
    const auto word = [](std::string_view text, const char* color, const char* ground, bool shrinks) {
        return Json(Json::Object{{"kind", "text"}, {"text", text},
                                 {"style", Json(Json::Object{{"fontSize", 16}, {"padding", 4}, {"flexShrink", shrinks ? 1 : 0}, {"color", color}, {"backgroundColor", ground}})}});
    };
    return Json(Json::Object{{"kind", "box"}, {"style", Json(Json::Object{{"flexDirection", "row"}, {"flexShrink", 0}, {"backgroundColor", "#101418e0"}})},
                             {"children", Json(Json::Array{word(has_keys ? "KEYS GO TO THE SCRIPT BY" : "SCRIPT BY", "#101418", has_keys ? "#ff6b4a" : "#f2b84b", false),
                                                           word(name, "#ffffff", "#101418e0", true)})}});
}

Result<Node> parse(const Json& tree) {
    auto root = Parser{}.node(tree, "ui", 1);
    if (!root || (root->kind != Kind::button && root->kind != Kind::slider && root->kind != Kind::toggle)) return root;
    // The root fills the picture, which one button is not meant to do: it goes in the middle.
    Node screen{};
    screen.style = Json(Json::Object{{"flexDirection", std::string("column")}, {"justifyContent", std::string("center")}, {"alignItems", std::string("center")}});
    screen.children.push_back(std::move(*root));
    return screen;
}

}  // namespace aether::ui
