#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <optional>
#include <tuple>

#include <ft2build.h>
#include FT_FREETYPE_H

#include "aether/core/log.h"
#include "fonts.h"

namespace aether::ui {
namespace {

constexpr std::uint32_t kSide = 1024, kLargestSide = 2048;
constexpr unsigned kLargestGlyph = 512;  // pixels; a larger one is left out

// As parse() checked it, with red in the lowest byte.
std::uint32_t color_of(const Node& n, std::string_view key, std::uint32_t otherwise) {
    const Json* v = n.style.find(key);
    const std::string* text = v ? v->as_string() : nullptr;
    return text ? color_from(*text).value_or(otherwise) : otherwise;
}
std::uint32_t faded(std::uint32_t color, float opacity) {
    const auto alpha = static_cast<std::uint32_t>(std::lround(static_cast<float>(color >> 24) * std::clamp(opacity, 0.0f, 1.0f)));
    return (color & 0x00ffffffu) | alpha << 24;
}
float number_of(const Node& n, std::string_view key, float otherwise) {
    const Json* v = n.style.find(key);
    return v && v->as_number() ? static_cast<float>(*v->as_number()) : otherwise;
}
std::string_view word_of(const Node& n, std::string_view key) {
    const Json* v = n.style.find(key);
    return v && v->as_string() ? std::string_view(*v->as_string()) : std::string_view();
}

// Towards white (by a share) or towards black (a negative one); alpha stays, but what is nearly clear gets some.
std::uint32_t shaded(std::uint32_t color, float share) {
    std::uint32_t out = std::max(color >> 24, 0x40u) << 24;
    for (int i = 0; i < 3; ++i) {
        const auto c = static_cast<float>(color >> (8 * i) & 255);
        out |= static_cast<std::uint32_t>(std::lround(share > 0 ? c + (255 - c) * share : c * (1 + share))) << (8 * i);
    }
    return out;
}

// Half as wide and high, each texel the mean of four.
std::shared_ptr<const Pixels> halved(const Pixels& from) {
    auto out = std::make_shared<Pixels>();
    out->width = std::max(from.width / 2, 1u), out->height = std::max(from.height / 2, 1u);
    out->rgba.resize(std::size_t{out->width} * out->height * 4);
    for (std::uint32_t y = 0; y < out->height; ++y)
        for (std::uint32_t x = 0; x < out->width; ++x) {
            std::uint32_t sum[4]{};
            for (std::uint32_t k = 0; k < 4; ++k) {
                const std::size_t at = (std::size_t{std::min(2 * y + k / 2, from.height - 1)} * from.width + std::min(2 * x + k % 2, from.width - 1)) * 4;
                // Colours count as much as they cover.
                for (int c = 0; c < 3; ++c) sum[c] += std::uint32_t{from.rgba[at + static_cast<std::size_t>(c)]} * from.rgba[at + 3];
                sum[3] += from.rgba[at + 3];
            }
            std::uint8_t* to = &out->rgba[(std::size_t{y} * out->width + x) * 4];
            for (int c = 0; c < 3; ++c) to[c] = static_cast<std::uint8_t>(sum[3] ? (sum[c] + sum[3] / 2) / sum[3] : 0);
            to[3] = static_cast<std::uint8_t>((sum[3] + 2) / 4);
        }
    return out;
}

struct Glyph {
    std::uint32_t x = 0, y = 0, width = 0, height = 0;  // in the atlas
    int left = 0, top = 0;                              // from the pen, top upwards
};

}  // namespace

struct Painter::Impl {
    Logger* log = nullptr;
    std::optional<std::chrono::steady_clock::time_point> told;  // when it last warned: a HUD can change in every picture
    FT_Library library = nullptr;
    // A face of its own for each font: FreeType's faces are for one thread.
    std::map<std::shared_ptr<const Font>, FT_Face> faces;
    std::map<std::tuple<const Font*, std::uint32_t, std::uint32_t>, Glyph> glyphs;  // font, glyph, size in quarter pixels
    Atlas atlas{.side = kSide, .coverage = std::vector<std::uint8_t>(std::size_t{kSide} * kSide)};
    std::uint32_t shelf_x = 0, shelf_y = 0, shelf_height = 0;
    bool full = false, changed = true;
    std::shared_ptr<const Atlas> handed;
    // Halves of images that are drawn at under half their size, so that they do not flicker into jags.
    std::map<std::pair<std::shared_ptr<const Pixels>, int>, std::shared_ptr<const Pixels>> smaller;

    std::shared_ptr<const Pixels> reduced(const std::shared_ptr<const Pixels>& whole, int times) {
        if (times <= 0) return whole;
        auto& kept = smaller[{whole, times}];
        if (!kept) kept = halved(*reduced(whole, times - 1));
        return kept;
    }

    std::shared_ptr<const Picture> last;
    std::uint32_t width = 0, height = 0;
    std::shared_ptr<const Overlay> made;

    Impl() { (void)FT_Init_FreeType(&library); }
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;
    ~Impl() {
        if (library) (void)FT_Done_FreeType(library);  // and every face with it
    }

    void empty(std::uint32_t side) {
        atlas = {.side = side, .coverage = std::vector<std::uint8_t>(std::size_t{side} * side)};
        glyphs.clear();
        shelf_x = shelf_y = shelf_height = 0;
        full = false;
        changed = true;
    }

    FT_Face face_of(const std::shared_ptr<const Font>& font) {
        if (const auto it = faces.find(font); it != faces.end()) return it->second;
        FT_Face face = nullptr;
        const std::string_view bytes = font->bytes();
        if (!library || FT_New_Memory_Face(library, reinterpret_cast<const FT_Byte*>(bytes.data()), static_cast<FT_Long>(bytes.size()), 0, &face) != 0) face = nullptr;
        faces.emplace(font, face);
        return face;
    }

    // Null if it cannot be drawn or there is no room.
    const Glyph* glyph(const std::shared_ptr<const Font>& font, std::uint32_t number, float pixels) {
        const auto quarters = static_cast<std::uint32_t>(std::lround(std::clamp(pixels, 1.0f, 2000.0f) * 4));
        const auto key = std::tuple(font.get(), number, quarters);
        if (const auto it = glyphs.find(key); it != glyphs.end()) return &it->second;
        const FT_Face face = face_of(font);
        Glyph out;
        // No hinting: the font's own programs are not run, and the glyph has the shape that was measured.
        if (face && FT_Set_Char_Size(face, 0, static_cast<FT_F26Dot6>(quarters) * 16, 72, 72) == 0 &&
            FT_Load_Glyph(face, number, FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP) == 0) {
            const FT_Glyph_Metrics& m = face->glyph->metrics;
            if (m.width <= static_cast<FT_Pos>(kLargestGlyph) * 64 && m.height <= static_cast<FT_Pos>(kLargestGlyph) * 64 &&
                FT_Render_Glyph(face->glyph, FT_RENDER_MODE_NORMAL) == 0) {
                const FT_Bitmap& bitmap = face->glyph->bitmap;
                out.width = bitmap.width;
                out.height = bitmap.rows;
                out.left = face->glyph->bitmap_left;
                out.top = face->glyph->bitmap_top;
                if (out.width > kLargestGlyph || out.height > kLargestGlyph) out.width = out.height = 0;
                if (out.width > 0 && out.height > 0) {
                    if (shelf_x + out.width + 1 > atlas.side) shelf_x = 0, shelf_y += shelf_height + 1, shelf_height = 0;
                    if (shelf_y + out.height + 1 > atlas.side) {
                        full = true;
                        return nullptr;
                    }
                    out.x = shelf_x;
                    out.y = shelf_y;
                    for (std::uint32_t row = 0; row < out.height; ++row)
                        std::copy_n(bitmap.buffer + static_cast<std::ptrdiff_t>(row) * bitmap.pitch, out.width,
                                    atlas.coverage.begin() + static_cast<std::ptrdiff_t>(std::size_t{out.y + row} * atlas.side + out.x));
                    shelf_x += out.width + 1;
                    shelf_height = std::max(shelf_height, out.height);
                    changed = true;
                }
            }
        }
        return &glyphs.emplace(key, out).first->second;
    }

    struct Inherited {
        std::uint32_t color = 0xffffffffu;
        float opacity = 1;
        std::string_view align;
        float clip[4];
    };

    // `screen_at`: which of the picture's screens.
    void screen(const Picture& picture, std::size_t screen_at, const Fonts& fonts, Overlay& out) {
        const Node& root = *picture.screens[screen_at];
        const std::uint64_t key = screen_at < picture.keys.size() ? picture.keys[screen_at] : 0;
        const float scale = static_cast<float>(out.height) / 1080.0f;
        const std::vector<Placed> placed = layout(root, fonts, static_cast<float>(out.width) / scale, 1080, &picture.scrolls, key);
        std::vector<Inherited> down(placed.size());
        const auto edge = [&](float units) { return std::round(units * scale); };
        for (std::size_t i = 0; i < placed.size(); ++i) {
            const Placed& p = placed[i];
            const Node& n = *p.node;
            const bool button = n.kind == Kind::button, slider = n.kind == Kind::slider, toggle = n.kind == Kind::toggle, field = n.kind == Kind::field;
            // What has the focus, lies under the pointer or is pressed looks so: by its own words for that state, over
            // its style, and else by a lighter or darker ground.
            const bool pressable = (button || slider || toggle || field) && !n.disabled && !called(n).empty();
            const bool focused = pressable && key == picture.focus_key && called(n) == picture.focus_name;
            const bool hovered = pressable && key == picture.hover_key && called(n) == picture.hover_name;
            const bool pushed = hovered && picture.held;
            Node worn;  // the style alone, without the elements
            const Node* look = &n;
            if (focused || hovered) {
                worn.style = n.style.as_object() ? n.style : Json::make_object();
                const auto wear = [&](const Json& state) {
                    if (const Json::Object* o = state.as_object())
                        for (const auto& [name, v] : *o) worn.style.set(std::string(name), v);
                };
                if (focused) wear(n.focus);
                if (hovered) wear(n.hover);
                if (pushed) wear(n.active);
                look = &worn;
            }
            Inherited in = i == 0 ? Inherited{.align = {}, .clip = {0, 0, static_cast<float>(out.width), static_cast<float>(out.height)}} : down[p.parent];
            in.color = color_of(*look, "color", in.color);
            in.opacity *= number_of(*look, "opacity", 1);
            if (const std::string_view a = word_of(n, "textAlign"); !a.empty()) in.align = a;

            const auto rectangle = [&](float x0, float y0, float x1, float y1, std::uint32_t color, std::uint32_t border_color, float border, float radius) {
                const std::uint32_t fill = faded(color, in.opacity), line = faded(border_color, in.opacity);
                if (x1 <= x0 || y1 <= y0 || (fill >> 24 == 0 && (border <= 0 || line >> 24 == 0)) || out.quads.size() >= kMostQuads) return;
                out.quads.push_back({.x = x0, .y = y0, .width = x1 - x0, .height = y1 - y0, .clip_left = in.clip[0], .clip_top = in.clip[1],
                                     .clip_right = in.clip[2], .clip_bottom = in.clip[3], .color = fill, .edge = line, .radius = radius, .border = border});
            };
            const float x0 = edge(p.x), y0 = edge(p.y), x1 = edge(p.x + p.width), y1 = edge(p.y + p.height);
            // What lies wholly outside what is seen is not shaped or drawn: a long list costs what of it shows.
            const bool unseen = (y1 <= in.clip[1] || y0 >= in.clip[3]) && !focused && !p.scrolls;
            const float border = number_of(*look, "borderWidth", 0) > 0 ? std::max(edge(number_of(*look, "borderWidth", 0)), 1.0f) : 0.0f;
            const float radius = number_of(*look, "borderRadius", button || field ? 6.0f : 0.0f) * scale;
            std::uint32_t background = color_of(*look, "backgroundColor", button ? 0xcc333333u : field ? 0xcc111111u : slider || toggle ? 0x99000000u : 0u);
            if (pushed && !(n.active.as_object() && n.active.find("backgroundColor"))) background = shaded(background, -0.6f);
            else if (hovered && !pushed && !(n.hover.as_object() && n.hover.find("backgroundColor"))) background = shaded(background, 0.22f);
            rectangle(x0, y0, x1, y1, background, color_of(*look, "borderColor", in.color), border, radius);
            if (n.kind == Kind::image) image(picture, n, x0, y0, x1, y1, in.opacity, in.clip, out);
            if (slider && n.max > n.min) {
                const auto share = static_cast<float>(std::clamp((n.value - n.min) / (n.max - n.min), 0.0, 1.0));
                rectangle(x0, y0, x0 + std::round((x1 - x0) * share), y1, in.color, 0, 0, radius);
            }
            if (toggle && n.value != 0) {
                const float inset = std::round(std::min(x1 - x0, y1 - y0) * 0.2f);
                rectangle(x0 + inset, y0 + inset, x1 - inset, y1 - inset, in.color, 0, 0, std::max(radius - inset, 0.0f));
            }

            const auto write = [&](const std::vector<const Font*>& order, std::string_view text, float pen, float baseline, std::uint32_t color, const float (&clip)[4]) {
                runs(order, text, [&](const Font& font, std::string_view piece) {
                    std::vector<Font::Shaped> shaped;
                    const float advance = font.shape(piece, p.font_size, shaped);
                    const std::shared_ptr<const Font> held = holder(fonts, font);
                    for (const Font::Shaped& s : shaped) {
                        const Glyph* g = glyph(held, s.glyph, p.font_size * scale);
                        if (!g || g->width == 0 || out.quads.size() >= kMostQuads || color >> 24 == 0) continue;
                        out.quads.push_back({.x = std::round((pen + s.x) * scale) + static_cast<float>(g->left),
                                             .y = baseline - std::round(s.y * scale) - static_cast<float>(g->top),
                                             .width = static_cast<float>(g->width), .height = static_cast<float>(g->height),
                                             .clip_left = clip[0], .clip_top = clip[1], .clip_right = clip[2], .clip_bottom = clip[3],
                                             .atlas_x = static_cast<float>(g->x), .atlas_y = static_cast<float>(g->y), .color = color, .glyph = 1});
                    }
                    pen += advance;
                });
            };
            if (!p.text.lines.empty() && !unseen) {
                const std::string_view font_name = word_of(n, "font").empty() ? inherited_font(placed, i) : word_of(n, "font");
                const std::vector<const Font*> order = order_of(fonts, font_name);
                const std::string_view align = in.align.empty() && button ? std::string_view("center") : in.align;
                const float line_height = order.front()->line_height(p.font_size);
                float top = p.inner_y;
                // A button's words are in its middle.
                if (button) top += std::max(p.inner_height - p.text.height, 0.0f) / 2;
                const std::uint32_t color = faded(in.color, in.opacity);
                for (const Line& line : p.text.lines) {
                    const float pen = p.inner_x + (align == "center" ? (p.inner_width - line.width) / 2 : align == "right" ? p.inner_width - line.width : 0.0f);
                    write(order, line.text, pen, std::round((top + order.front()->ascent(p.font_size)) * scale), color, in.clip);
                    top += line_height;
                }
            }
            if (field) {
                const std::string_view font_name = word_of(n, "font").empty() ? inherited_font(placed, i) : word_of(n, "font");
                const std::vector<const Font*> order = order_of(fonts, font_name);
                const bool typing = focused && picture.typing;
                const Field f = shown_field(n, fonts, font_name, p.font_size, p.inner_width, p.inner_height,
                                            typing ? picture.caret : Caret{n.text.size(), n.text.size()}, typing ? std::string_view(picture.composing) : std::string_view());
                float within[4]{std::max(in.clip[0], edge(p.inner_x)), std::max(in.clip[1], edge(p.inner_y)), std::min(in.clip[2], edge(p.inner_x + p.inner_width)),
                                std::min(in.clip[3], edge(p.inner_y + p.inner_height))};
                const auto bar = [&](float x, float y, float w, float h, std::uint32_t color) {
                    const float left = std::max(edge(x), within[0]), top = std::max(edge(y), within[1]);
                    const float right = std::min(std::max(edge(x + w), edge(x) + 1), within[2]), bottom = std::min(edge(y + h), within[3]);
                    if (right > left && bottom > top && out.quads.size() < kMostQuads)
                        out.quads.push_back({.x = left, .y = top, .width = right - left, .height = bottom - top, .clip_left = within[0], .clip_top = within[1],
                                             .clip_right = within[2], .clip_bottom = within[3], .color = faded(color, in.opacity)});
                };
                const bool empty = f.shown.empty();
                const auto [from, to] = std::minmax(f.cursor, f.anchor);
                float top = p.inner_y - (typing ? f.top : 0.0f);
                for (std::size_t l = 0; l < f.lines.size(); ++l, top += f.line_height) {
                    const Span line = f.lines[l];
                    const float pen = p.inner_x - (typing ? f.left : 0.0f);
                    const auto x_of = [&](std::size_t at) { return pen + width_of(fonts, std::string_view(f.shown).substr(line.from, at - line.from), font_name, p.font_size); };
                    const auto under = [&](std::size_t a, std::size_t b, float y, float h, std::uint32_t color) {
                        const std::size_t x = std::clamp(a, line.from, line.to), until = std::clamp(b, line.from, line.to);
                        if (until > x) bar(x_of(x), y, x_of(until) - x_of(x), h, color);
                    };
                    if (typing) under(from, to, top, f.line_height, 0x66ffaa55u);
                    const float baseline = std::round((top + order.front()->ascent(p.font_size)) * scale);
                    write(order, std::string_view(f.shown).substr(line.from, line.to - line.from), pen, baseline, faded(in.color, in.opacity), within);
                    if (typing) under(f.under_from, f.under_to, top + f.line_height - 3, 2, in.color);
                    const bool here = f.cursor >= line.from && (l + 1 == f.lines.size() || f.cursor < f.lines[l + 1].from);
                    if (typing && here) bar(x_of(std::min(f.cursor, line.to)), top + 2, 2, f.line_height - 4, in.color);
                }
                if (empty && !n.placeholder.empty())
                    write(order, n.placeholder, p.inner_x, std::round((p.inner_y + order.front()->ascent(p.font_size)) * scale), faded(in.color, in.opacity * 0.45f), within);
            }
            if (const std::optional<Bar> bar = bar_of(p)) {
                rectangle(edge(bar->x + 3), edge(bar->thumb_y + 2), edge(bar->x + bar->width - 2), edge(bar->thumb_y + bar->thumb_height - 2), 0x80ffffffu, 0, 0,
                          2.5f * scale);
            }
            if (focused) {
                const float wide = std::max(edge(3), 2.0f);
                rectangle(x0 - wide, y0 - wide, x1 + wide, y1 + wide, 0, 0xffffffffu, wide, radius + wide);
            }
            down[i] = in;
            if (word_of(n, "overflow") == "hidden" || p.scrolls) {
                down[i].clip[0] = std::max(in.clip[0], x0);
                down[i].clip[1] = std::max(in.clip[1], y0);
                down[i].clip[2] = std::min(in.clip[2], x1);
                down[i].clip[3] = std::min(in.clip[3], y1);
            }
        }
    }

    void image(const Picture& picture, const Node& n, float x0, float y0, float x1, float y1, float opacity, const float (&clip)[4], Overlay& out) {
        const auto found = picture.images.find(n.src);
        if (found == picture.images.end() || x1 <= x0 || y1 <= y0 || out.quads.size() >= kMostQuads) return;
        std::shared_ptr<const Pixels> from = found->second;
        if (!from || from->width == 0 || from->height == 0) return;
        const auto wide = static_cast<float>(from->width), high = static_cast<float>(from->height);
        float across = (x1 - x0) / wide, down = (y1 - y0) / high;  // pixels to a texel
        if (n.fit != "stretch") across = down = n.fit == "cover" ? std::max(across, down) : std::min(across, down);
        int times = 0;
        while (times < 12 && std::max(across, down) * static_cast<float>(2 << times) <= 1) ++times;
        from = reduced(from, times);
        // Contain: inside the box and in its middle. Cover: the box is filled, and what is over is cut off both sides.
        const float w = std::min(x1 - x0, std::round(wide * across)), h = std::min(y1 - y0, std::round(high * down));
        if (w < 1 || h < 1) return;
        const float fx = static_cast<float>(from->width) / wide, fy = static_cast<float>(from->height) / high;
        std::uint32_t number = 0;
        while (number < out.images.size() && out.images[number] != from) ++number;
        if (number == out.images.size()) out.images.push_back(from);
        out.quads.push_back({.x = x0 + std::round((x1 - x0 - w) / 2), .y = y0 + std::round((y1 - y0 - h) / 2), .width = w, .height = h,
                             .clip_left = clip[0], .clip_top = clip[1], .clip_right = clip[2], .clip_bottom = clip[3],
                             .atlas_x = (wide - w / across) / 2 * fx, .atlas_y = (high - h / down) / 2 * fy,
                             .color = faded(0xffffffffu, opacity), .radius = fy / down, .border = fx / across, .glyph = 2, .unused = number});
    }

    // `font` is taken over from what holds an element, as layout() does.
    static std::string_view inherited_font(const std::vector<Placed>& placed, std::size_t at) {
        for (; at != 0; at = placed[at].parent)
            if (const std::string_view f = word_of(*placed[placed[at].parent].node, "font"); !f.empty()) return f;
        return {};
    }
    static std::shared_ptr<const Font> holder(const Fonts& fonts, const Font& font) {
        for (const auto& [name, f] : fonts.named)
            if (f.get() == &font) return f;
        for (const auto& f : fonts.fallbacks)
            if (f.get() == &font) return f;
        return Font::standard();
    }
};

namespace {

// Over everything else, at the field of a stranger that has the keyboard: whose it is.
std::optional<Picture> whose_keys(const Picture& picture, std::uint32_t width, std::uint32_t height) {
    const auto stranger = picture.typing ? picture.strangers.find(picture.focus_key) : picture.strangers.end();
    if (stranger == picture.strangers.end()) return std::nullopt;
    constexpr double kHigh = 30;
    const float wide = static_cast<float>(width) / static_cast<float>(height) * 1080;
    for (const Target& t : targets_of(picture, wide)) {
        if (t.key != picture.focus_key || called(*t.node) != picture.focus_name) continue;
        const double above = static_cast<double>(t.y) - kHigh - 4, x = std::clamp(static_cast<double>(t.x), 0.0, std::max(static_cast<double>(wide) - 400, 0.0));
        const double y = above >= 0 ? above : std::min(static_cast<double>(t.y + t.height) + 4, 1080 - kHigh);
        Json place(Json::Object{{"position", "absolute"}, {"left", x}, {"top", y}, {"height", kHigh}});
        auto node = parse(Json(Json::Object{{"kind", "box"}, {"children", Json(Json::Array{Json(Json::Object{{"kind", "box"}, {"style", std::move(place)},
                                                                                                          {"children", Json(Json::Array{marked(stranger->second, true)})}})})}}));
        if (!node) return std::nullopt;
        Picture out;
        out.screens.push_back(std::make_shared<const Node>(std::move(*node)));
        out.keys.push_back(0);
        return out;
    }
    return std::nullopt;
}

}  // namespace

Painter::Painter(Logger* log) : impl_(std::make_unique<Impl>()) { impl_->log = log; }
Painter::~Painter() = default;

std::shared_ptr<const Overlay> Painter::paint(const std::shared_ptr<const Picture>& picture, std::uint32_t width, std::uint32_t height) {
    Impl& s = *impl_;
    if (!picture || picture->screens.empty() || width == 0 || height == 0) return nullptr;
    if (picture == s.last && width == s.width && height == s.height) return s.made;
    static const Fonts kOwn;
    const Fonts& fonts = picture->fonts ? *picture->fonts : kOwn;
    if (s.faces.size() > 32) {  // fonts of projects and reloads long gone
        for (const auto& [font, face] : s.faces)
            if (face) (void)FT_Done_Face(face);
        s.faces.clear();
        s.empty(s.atlas.side);
    }
    if (s.smaller.size() > 64) s.smaller.clear();  // of pictures long gone
    auto out = std::make_shared<Overlay>();
    // Once more from an empty atlas if it filled up, and then with a larger one. The last attempt keeps its atlas: what
    // found room is drawn.
    for (int attempt = 0;; ++attempt) {
        s.full = false;
        *out = Overlay{.width = width, .height = height, .quads = {}, .atlas = {}};
        for (std::size_t i = 0; i < picture->screens.size(); ++i)
            if (picture->screens[i]) s.screen(*picture, i, fonts, *out);
        if (const auto whose = whose_keys(*picture, width, height)) s.screen(*whose, 0, fonts, *out);
        if (!s.full || attempt == 2) break;
        s.empty(attempt == 0 ? s.atlas.side : kLargestSide);
    }
    if (const auto now = std::chrono::steady_clock::now(); s.full && s.log && (!s.told || now - *s.told >= std::chrono::seconds(10))) {
        s.told = now;
        s.log->log(LogLevel::warn, "ui", "some text is not drawn: its glyphs found no room in the atlas. Use fewer or smaller large letters");
    }
    if (std::ranges::any_of(out->quads, [](const Quad& q) { return q.glyph != 0; })) {
        if (s.changed || !s.handed) s.handed = std::make_shared<const Atlas>(s.atlas), s.changed = false;
        out->atlas = s.handed;
    }
    s.last = picture;
    s.width = width;
    s.height = height;
    s.made = out->quads.empty() ? nullptr : std::shared_ptr<const Overlay>(std::move(out));
    return s.made;
}

}  // namespace aether::ui
