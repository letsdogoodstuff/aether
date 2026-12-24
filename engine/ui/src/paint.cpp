#include <algorithm>
#include <cmath>
#include <map>
#include <tuple>

#include <ft2build.h>
#include FT_FREETYPE_H

#include "aether/core/log.h"
#include "fonts.h"

namespace aether::ui {
namespace {

constexpr std::uint32_t kSide = 1024, kLargestSide = 2048;
constexpr unsigned kLargestGlyph = 512;  // pixels; a larger one is left out

// "#rrggbb" or "#rrggbbaa", as parse() checked it, with red in the lowest byte.
std::uint32_t color_of(const Node& n, std::string_view key, std::uint32_t otherwise) {
    const Json* v = n.style.find(key);
    const std::string* text = v ? v->as_string() : nullptr;
    if (!text || (text->size() != 7 && text->size() != 9)) return otherwise;
    const auto digit = [](char c) { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; };
    std::uint32_t out = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        const std::size_t at = 1 + 2 * i;
        const int byte = at + 1 < text->size() ? digit((*text)[at]) * 16 + digit((*text)[at + 1]) : 255;
        out |= static_cast<std::uint32_t>(byte) << (8 * i);
    }
    return out;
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

struct Glyph {
    std::uint32_t x = 0, y = 0, width = 0, height = 0;  // in the atlas
    int left = 0, top = 0;                              // from the pen, top upwards
};

}  // namespace

struct Painter::Impl {
    Logger* log = nullptr;
    FT_Library library = nullptr;
    // A face of its own for each font: FreeType's faces are for one thread.
    std::map<std::shared_ptr<const Font>, FT_Face> faces;
    std::map<std::tuple<const Font*, std::uint32_t, std::uint32_t>, Glyph> glyphs;  // font, glyph, size in quarter pixels
    Atlas atlas{.side = kSide, .coverage = std::vector<std::uint8_t>(std::size_t{kSide} * kSide)};
    std::uint32_t shelf_x = 0, shelf_y = 0, shelf_height = 0;
    bool full = false, changed = true;
    std::shared_ptr<const Atlas> handed;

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

    void screen(const Node& root, const Fonts& fonts, Overlay& out) {
        const float scale = static_cast<float>(out.height) / 1080.0f;
        const std::vector<Placed> placed = layout(root, fonts, static_cast<float>(out.width) / scale, 1080);
        std::vector<Inherited> down(placed.size());
        const auto edge = [&](float units) { return std::round(units * scale); };
        for (std::size_t i = 0; i < placed.size(); ++i) {
            const Placed& p = placed[i];
            const Node& n = *p.node;
            Inherited in = i == 0 ? Inherited{.align = {}, .clip = {0, 0, static_cast<float>(out.width), static_cast<float>(out.height)}} : down[p.parent];
            in.color = color_of(n, "color", in.color);
            in.opacity *= number_of(n, "opacity", 1);
            if (const std::string_view a = word_of(n, "textAlign"); !a.empty()) in.align = a;

            const bool button = n.kind == Kind::button, slider = n.kind == Kind::slider, toggle = n.kind == Kind::toggle;
            const auto rectangle = [&](float x0, float y0, float x1, float y1, std::uint32_t color, std::uint32_t border_color, float border, float radius) {
                const std::uint32_t fill = faded(color, in.opacity), line = faded(border_color, in.opacity);
                if (x1 <= x0 || y1 <= y0 || (fill >> 24 == 0 && (border <= 0 || line >> 24 == 0)) || out.quads.size() >= kMostQuads) return;
                out.quads.push_back({.x = x0, .y = y0, .width = x1 - x0, .height = y1 - y0, .clip_left = in.clip[0], .clip_top = in.clip[1],
                                     .clip_right = in.clip[2], .clip_bottom = in.clip[3], .color = fill, .edge = line, .radius = radius, .border = border});
            };
            const float x0 = edge(p.x), y0 = edge(p.y), x1 = edge(p.x + p.width), y1 = edge(p.y + p.height);
            const float border = number_of(n, "borderWidth", 0) > 0 ? std::max(edge(number_of(n, "borderWidth", 0)), 1.0f) : 0.0f;
            const float radius = number_of(n, "borderRadius", button ? 6.0f : 0.0f) * scale;
            const std::uint32_t background = color_of(n, "backgroundColor", button ? 0xcc333333u : slider || toggle ? 0x99000000u : 0u);
            rectangle(x0, y0, x1, y1, background, color_of(n, "borderColor", in.color), border, radius);
            if (slider && n.max > n.min) {
                const auto share = static_cast<float>(std::clamp((n.value - n.min) / (n.max - n.min), 0.0, 1.0));
                rectangle(x0, y0, x0 + std::round((x1 - x0) * share), y1, in.color, 0, 0, radius);
            }
            if (toggle && n.value != 0) {
                const float inset = std::round(std::min(x1 - x0, y1 - y0) * 0.2f);
                rectangle(x0 + inset, y0 + inset, x1 - inset, y1 - inset, in.color, 0, 0, std::max(radius - inset, 0.0f));
            }

            if (!p.text.lines.empty()) {
                const std::string_view font_name = word_of(n, "font").empty() ? inherited_font(placed, i) : word_of(n, "font");
                const std::vector<const Font*> order = order_of(fonts, font_name);
                const std::string_view align = in.align.empty() && button ? std::string_view("center") : in.align;
                const float line_height = order.front()->line_height(p.font_size);
                float top = p.inner_y;
                // A button's words are in its middle.
                if (button) top += std::max(p.inner_height - p.text.height, 0.0f) / 2;
                const std::uint32_t color = faded(in.color, in.opacity);
                for (const Line& line : p.text.lines) {
                    float pen = p.inner_x + (align == "center" ? (p.inner_width - line.width) / 2 : align == "right" ? p.inner_width - line.width : 0.0f);
                    const float baseline = std::round((top + order.front()->ascent(p.font_size)) * scale);
                    runs(order, line.text, [&](const Font& font, std::string_view piece) {
                        std::vector<Font::Shaped> shaped;
                        const float advance = font.shape(piece, p.font_size, shaped);
                        const std::shared_ptr<const Font> held = holder(fonts, font);
                        for (const Font::Shaped& s : shaped) {
                            const Glyph* g = glyph(held, s.glyph, p.font_size * scale);
                            if (!g || g->width == 0 || out.quads.size() >= kMostQuads || color >> 24 == 0) continue;
                            out.quads.push_back({.x = std::round((pen + s.x) * scale) + static_cast<float>(g->left),
                                                 .y = baseline - std::round(s.y * scale) - static_cast<float>(g->top),
                                                 .width = static_cast<float>(g->width), .height = static_cast<float>(g->height),
                                                 .clip_left = in.clip[0], .clip_top = in.clip[1], .clip_right = in.clip[2], .clip_bottom = in.clip[3],
                                                 .atlas_x = static_cast<float>(g->x), .atlas_y = static_cast<float>(g->y), .color = color, .glyph = 1});
                        }
                        pen += advance;
                    });
                    top += line_height;
                }
            }
            down[i] = in;
            if (word_of(n, "overflow") == "hidden") {
                down[i].clip[0] = std::max(in.clip[0], x0);
                down[i].clip[1] = std::max(in.clip[1], y0);
                down[i].clip[2] = std::min(in.clip[2], x1);
                down[i].clip[3] = std::min(in.clip[3], y1);
            }
        }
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
    auto out = std::make_shared<Overlay>();
    // Once more from an empty atlas if it filled up, and then with a larger one. The last attempt keeps its atlas: what
    // found room is drawn.
    for (int attempt = 0;; ++attempt) {
        s.full = false;
        *out = Overlay{.width = width, .height = height, .quads = {}, .atlas = {}};
        for (const auto& root : picture->screens)
            if (root) s.screen(*root, fonts, *out);
        if (!s.full || attempt == 2) break;
        s.empty(attempt == 0 ? s.atlas.side : kLargestSide);
    }
    if (s.full && s.log)
        s.log->log(LogLevel::warn, "ui", "some text is not drawn: its glyphs found no room in the atlas. Use fewer or smaller large letters");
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
