// What typing does to the text of a field, and how that text is shown.
#include <algorithm>

#include "aether/ui/ui.h"

namespace aether::ui {
namespace {

bool inside(char c) { return (static_cast<unsigned char>(c) & 0xc0) == 0x80; }  // a byte that does not begin a character
std::size_t before(std::string_view t, std::size_t at) {
    if (at == 0) return 0;
    do --at;
    while (at > 0 && inside(t[at]));
    return at;
}
std::size_t after(std::string_view t, std::size_t at) {
    if (at >= t.size()) return t.size();
    do ++at;
    while (at < t.size() && inside(t[at]));
    return at;
}
bool blank(char c) { return c == ' ' || c == '\n' || c == '\t'; }
std::size_t word_before(std::string_view t, std::size_t at) {
    while (at > 0 && blank(t[at - 1])) --at;
    while (at > 0 && !blank(t[at - 1])) --at;
    return at;
}
std::size_t word_after(std::string_view t, std::size_t at) {
    while (at < t.size() && blank(t[at])) ++at;
    while (at < t.size() && !blank(t[at])) ++at;
    return at;
}
std::size_t line_from(std::string_view t, std::size_t at) {
    const std::size_t found = at == 0 ? std::string_view::npos : t.rfind('\n', at - 1);
    return found == std::string_view::npos ? 0 : found + 1;
}
std::size_t line_to(std::string_view t, std::size_t at) { return std::min(t.find('\n', at), t.size()); }
// The place `count` characters into the line from `from`, or its end.
std::size_t along(std::string_view t, std::size_t from, std::size_t count) {
    const std::size_t end = line_to(t, from);
    while (from < end && count > 0) from = after(t, from), --count;
    return from;
}

bool put(const Node& field, std::string& text, Caret& caret, std::string_view typed) {
    const auto [from, to] = std::minmax(caret.cursor, caret.anchor);
    std::size_t room = field.max_length;
    const std::size_t kept = length_of(std::string_view(text).substr(0, from)) + length_of(std::string_view(text).substr(to));
    room = kept < room ? room - kept : 0;
    std::string add;
    for (std::size_t at = 0; at < typed.size() && room > 0;) {
        const std::size_t next = after(typed, at);
        const auto c = static_cast<unsigned char>(typed[at]);
        // Control characters are not text; a new line only where there are lines.
        const bool line = c == '\n' && field.multiline;
        if (((c >= 0x20 && c != 0x7f) || line) && !inside(typed[at]) && text.size() - (to - from) + add.size() + (next - at) <= kMostText)
            add += typed.substr(at, next - at), --room;
        else if ((c == '\n' || c == '\t') && !field.multiline)
            add += ' ', --room;
        at = next;
    }
    if (add.empty() && from == to) return false;
    text.replace(from, to - from, add);
    caret.cursor = caret.anchor = from + add.size();
    return true;
}

}  // namespace

std::size_t length_of(std::string_view text) {
    return static_cast<std::size_t>(std::ranges::count_if(text, [](char c) { return !inside(c); }));
}

Edited edit(const Node& field, std::string& text, Caret& caret, const Edit& e, std::string& clipboard) {
    caret.cursor = std::min(caret.cursor, text.size()), caret.anchor = std::min(caret.anchor, text.size());
    if (e.typed) return put(field, text, caret, e.what) ? Edited::text : Edited::no;
    std::string_view key = e.what;
    bool shift = false, word = false, far = false;
    for (bool more = true; more;) {
        more = false;
        for (const auto& [prefix, flag] : {std::pair<std::string_view, bool*>{"shift+", &shift}, {"alt+", &word}, {"cmd+", &far}, {"ctrl+", &far}})
            if (key.starts_with(prefix)) key.remove_prefix(prefix.size()), *flag = true, more = true;
    }
    const auto [from, to] = std::minmax(caret.cursor, caret.anchor);
    const bool selected = from != to;
    const auto go = [&](std::size_t at) {
        caret.cursor = at;
        if (!shift) caret.anchor = at;
        return Edited::no;
    };
    const std::size_t at = caret.cursor;
    if (key == "left") return go(selected && !shift && !word && !far ? from : far ? line_from(text, at) : word ? word_before(text, at) : before(text, at));
    if (key == "right") return go(selected && !shift && !word && !far ? to : far ? line_to(text, at) : word ? word_after(text, at) : after(text, at));
    if (key == "home") return go(far ? 0 : line_from(text, at));
    if (key == "end") return go(far ? text.size() : line_to(text, at));
    if (key == "up" || key == "down") {
        const std::size_t start = line_from(text, at), column = length_of(std::string_view(text).substr(start, at - start));
        if (key == "up") return go(start == 0 ? 0 : along(text, line_from(text, start - 1), column));
        const std::size_t end = line_to(text, at);
        return go(end == text.size() ? end : along(text, end + 1, column));
    }
    if (key == "all" || (key == "a" && far)) {
        caret = {text.size(), 0};
        return Edited::no;
    }
    if (key == "copy" || key == "cut") {
        if (!selected || field.secret) return Edited::no;  // a secret does not go to the clipboard
        clipboard = text.substr(from, to - from);
        return key == "cut" && put(field, text, caret, {}) ? Edited::text : Edited::no;
    }
    if (key == "paste") return put(field, text, caret, clipboard) ? Edited::text : Edited::no;
    if (key == "backspace" || key == "delete") {
        if (!selected) {
            const bool back = key == "backspace";
            caret.anchor = back ? (far ? line_from(text, at) : word ? word_before(text, at) : before(text, at))
                                : (far ? line_to(text, at) : word ? word_after(text, at) : after(text, at));
        }
        return put(field, text, caret, {}) ? Edited::text : Edited::no;
    }
    if (key == "enter") {
        if (field.multiline && shift) return put(field, text, caret, "\n") ? Edited::text : Edited::no;
        return Edited::submit;
    }
    if (key == "escape") return Edited::leave;
    if (key == "tab") return shift ? Edited::previous : Edited::next;
    return Edited::no;
}

float width_of(const Fonts& fonts, std::string_view text, std::string_view font, float size) {
    // wrap() measures without the spaces at the end of a line: a mark after them takes them in.
    if (text.empty()) return 0;
    std::string marked(text);
    marked += '.';
    return wrap(fonts, marked, font, size, 1e9f).width - wrap(fonts, ".", font, size, 1e9f).width;
}

Field shown_field(const Node& field, const Fonts& fonts, std::string_view font, float size, float width, float height, Caret caret, std::string_view composing) {
    Field out;
    std::string text = field.text;
    caret.cursor = std::min(caret.cursor, text.size()), caret.anchor = std::min(caret.anchor, text.size());
    if (!composing.empty()) {
        const auto [from, to] = std::minmax(caret.cursor, caret.anchor);
        text.replace(from, to - from, composing);
        out.under_from = from, out.under_to = from + composing.size();
        caret = {out.under_to, out.under_to};
    }
    if (field.secret) {
        const auto place = [&](std::size_t at) { return length_of(std::string_view(text).substr(0, at)) * std::string_view("\u2022").size(); };
        out.cursor = place(caret.cursor), out.anchor = place(caret.anchor);
        out.under_from = place(out.under_from), out.under_to = place(out.under_to);
        for (std::size_t i = length_of(text); i > 0; --i) out.shown += "\u2022";
    } else {
        out.cursor = caret.cursor, out.anchor = caret.anchor;
        out.shown = std::move(text);
    }
    out.line_height = wrap(fonts, "x", font, size, 1e9f).height;
    const std::string_view shown = out.shown;
    // Lines: at each "\n", and before what no longer fits, after a space where there is one.
    for (std::size_t from = 0;;) {
        const std::size_t end = field.multiline ? line_to(shown, from) : shown.size();
        std::size_t to = end;
        if (field.multiline && width_of(fonts, shown.substr(from, end - from), font, size) > width) {
            std::size_t fits = after(shown, from), space = 0;
            float used = width_of(fonts, shown.substr(from, fits - from), font, size);
            while (fits < end) {
                const std::size_t next = after(shown, fits);
                used += width_of(fonts, shown.substr(fits, next - fits), font, size);
                if (used > width) break;
                fits = next;
                if (shown[fits - 1] == ' ') space = fits;
            }
            to = space > from ? space : fits;
        }
        out.lines.push_back({from, to});
        if (to >= shown.size()) {
            if (field.multiline && !shown.empty() && to == shown.size() && shown.back() == '\n' && from < to) out.lines.push_back({to, to});
            break;
        }
        from = shown[to] == '\n' && field.multiline ? to + 1 : to;
    }
    std::size_t line = 0;
    while (line + 1 < out.lines.size() && out.cursor >= out.lines[line + 1].from) ++line;
    out.top = std::max(out.line_height * static_cast<float>(line + 1) - std::max(height, out.line_height), 0.0f);
    if (!field.multiline) out.left = std::max(width_of(fonts, shown.substr(0, out.cursor), font, size) - std::max(width - 2, 0.0f), 0.0f);
    return out;
}

std::size_t place_at(const Node& field, const Fonts& fonts, std::string_view font, float size, float width, float height, Caret caret, float x, float y) {
    const Field f = shown_field(field, fonts, font, size, width, height, caret);
    const float at_line = std::clamp((y + f.top) / std::max(f.line_height, 1.0f), 0.0f, static_cast<float>(f.lines.size() - 1));
    const Span line = f.lines[field.multiline ? static_cast<std::size_t>(at_line) : 0];
    std::size_t at = line.from;
    float left = 0;
    while (at < line.to) {
        const std::size_t next = after(f.shown, at);
        const float right = width_of(fonts, std::string_view(f.shown).substr(line.from, next - line.from), font, size);
        if (x + f.left < (left + right) / 2) break;
        at = next, left = right;
    }
    if (!field.secret) return at;
    std::size_t out = 0;  // the same count of characters into the text itself
    for (std::size_t n = length_of(std::string_view(f.shown).substr(0, at)); n > 0; --n) out = after(field.text, out);
    return out;
}

}  // namespace aether::ui
