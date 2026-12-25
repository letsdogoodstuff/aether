#include <algorithm>
#include <mutex>
#include <unordered_map>
#include <cmath>

#include <ft2build.h>
#include FT_FREETYPE_H
#include <hb-ot.h>
#include <hb.h>

#include "fonts.h"

namespace aether::ui {

char32_t decode_utf8(std::string_view text, std::size_t& at) {
    const auto byte = [&](std::size_t i) { return static_cast<unsigned char>(text[i]); };
    const unsigned char first = byte(at);
    const std::size_t n = first < 0x80 ? 1 : (first & 0xe0) == 0xc0 ? 2 : (first & 0xf0) == 0xe0 ? 3 : (first & 0xf8) == 0xf0 ? 4 : 0;
    if (n == 0 || at + n > text.size()) {
        ++at;
        return 0xfffd;
    }
    char32_t out = n == 1 ? first : first & (0x7fu >> n);
    for (std::size_t i = 1; i < n; ++i) {
        if ((byte(at + i) & 0xc0) != 0x80) {
            ++at;
            return 0xfffd;
        }
        out = out << 6 | (byte(at + i) & 0x3fu);
    }
    at += n;
    return out;
}

std::vector<const Font*> order_of(const Fonts& fonts, std::string_view name) {
    static const std::shared_ptr<const Font> standard = Font::standard();
    std::vector<const Font*> out;
    if (const auto it = fonts.named.find(name); it != fonts.named.end()) out.push_back(it->second.get());
    else out.push_back(standard.get());
    for (const auto& f : fonts.fallbacks) out.push_back(f.get());
    out.push_back(standard.get());
    return out;
}

void runs(const std::vector<const Font*>& fonts, std::string_view text, const std::function<void(const Font&, std::string_view)>& each) {
    std::size_t from = 0;
    const Font* run = nullptr;
    for (std::size_t at = 0; at < text.size();) {
        const std::size_t here = at;
        const char32_t c = decode_utf8(text, at);
        // A space or an accent stays with the font before it.
        const Font* font = run && (c == ' ' || (c >= 0x300 && c <= 0x36f)) && run->has(c) ? run : nullptr;
        for (std::size_t i = 0; !font && i < fonts.size(); ++i)
            if (fonts[i]->has(c)) font = fonts[i];
        if (!font) font = fonts.front();  // shows that it is missing
        if (run && font != run) each(*run, text.substr(from, here - from)), from = here;
        run = font;
    }
    if (run) each(*run, text.substr(from));
}

namespace {

const unsigned char kStandard[] = {
#include "default_font.inc"
};

}  // namespace

struct Font::Impl {
    std::mutex mutex;
    std::unordered_map<std::string, float> widths;  // of words, at a size of 1
    std::string bytes;  // both libraries read it where it lies
    hb_blob_t* blob = nullptr;
    hb_face_t* face = nullptr;
    hb_font_t* font = nullptr;
    float units = 1000, ascender = 800, descender = -200, gap = 0;
    Impl() = default;
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;
    ~Impl() {
        hb_font_destroy(font);
        hb_face_destroy(face);
        hb_blob_destroy(blob);
    }
};

Font::Font(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Font::~Font() = default;

Result<std::shared_ptr<const Font>> Font::load(std::string bytes) {
    const auto refused = [](const char* why) { return fail(ErrorCode::invalid_value, std::string("this font file is refused: ") + why, "font"); };
    if (bytes.size() > kMostFontBytes) return refused("it is over 32 MB");
    auto impl = std::make_unique<Impl>();
    impl->bytes = std::move(bytes);

    // FreeType says whether it is a font at all, of outlines, and how large; it keeps nothing.
    FT_Library library = nullptr;
    if (FT_Init_FreeType(&library) != 0) return refused("the font reader did not start");
    const std::unique_ptr<std::remove_pointer_t<FT_Library>, decltype(&FT_Done_FreeType)> held(library, &FT_Done_FreeType);
    FT_Face read = nullptr;
    if (FT_New_Memory_Face(library, reinterpret_cast<const FT_Byte*>(impl->bytes.data()), static_cast<FT_Long>(impl->bytes.size()), 0, &read) != 0)
        return refused("it is not a TrueType or OpenType font");
    if (!FT_IS_SCALABLE(read)) return refused("it has no outlines");
    if (read->num_glyphs <= 0 || read->num_glyphs > kMostGlyphs) return refused("it has more than 65535 glyphs, or none");
    if (read->units_per_EM < 16 || read->units_per_EM > 16384) return refused("its units are out of range");
    impl->units = static_cast<float>(read->units_per_EM);
    impl->ascender = static_cast<float>(read->ascender);
    impl->descender = static_cast<float>(read->descender);
    impl->gap = std::max(0.0f, static_cast<float>(read->height) - (impl->ascender - impl->descender));
    if (!(impl->ascender - impl->descender > 0 && impl->ascender - impl->descender <= 4 * impl->units && impl->gap <= 4 * impl->units))
        return refused("its line height is out of range");

    impl->blob = hb_blob_create(impl->bytes.data(), static_cast<unsigned>(impl->bytes.size()), HB_MEMORY_MODE_READONLY, nullptr, nullptr);
    impl->face = hb_face_create(impl->blob, 0);
    impl->font = hb_font_create(impl->face);  // in the font's own units; its tables are checked by HarfBuzz as they are read
    hb_ot_font_set_funcs(impl->font);
    hb_font_make_immutable(impl->font);
    return std::shared_ptr<const Font>(new Font(std::move(impl)));
}

std::shared_ptr<const Font> Font::standard() {
    static const std::shared_ptr<const Font> font = *load(std::string(reinterpret_cast<const char*>(kStandard), sizeof kStandard));
    return font;
}

bool Font::has(char32_t codepoint) const {
    hb_codepoint_t glyph = 0;
    return hb_font_get_nominal_glyph(impl_->font, codepoint, &glyph) != 0;
}

float Font::width(std::string_view utf8, float size) const {
    // Words come again and again, in a long list above all. A width is the same share of every size, so one is kept.
    const std::lock_guard lock(impl_->mutex);
    const std::string word(utf8);
    if (const auto found = impl_->widths.find(word); found != impl_->widths.end()) return found->second * size;
    std::vector<Shaped> unused;
    const float one = shape(utf8, impl_->units, unused) / impl_->units;
    if (impl_->widths.size() >= 50'000) impl_->widths.clear();
    impl_->widths.emplace(word, one);
    return one * size;
}

float Font::ascent(float size) const { return (impl_->ascender + impl_->gap / 2) / impl_->units * size; }
std::string_view Font::bytes() const { return impl_->bytes; }

float Font::shape(std::string_view utf8, float size, std::vector<Shaped>& into) const {
    if (utf8.empty()) return 0;
    const std::unique_ptr<hb_buffer_t, decltype(&hb_buffer_destroy)> buffer(hb_buffer_create(), &hb_buffer_destroy);
    hb_buffer_add_utf8(buffer.get(), utf8.data(), static_cast<int>(utf8.size()), 0, static_cast<int>(utf8.size()));
    hb_buffer_guess_segment_properties(buffer.get());
    hb_shape(impl_->font, buffer.get(), nullptr, 0);
    unsigned count = 0;
    const hb_glyph_position_t* positions = hb_buffer_get_glyph_positions(buffer.get(), &count);
    const hb_glyph_info_t* glyphs = hb_buffer_get_glyph_infos(buffer.get(), &count);
    const double scale = static_cast<double>(size) / static_cast<double>(impl_->units);
    double sum = 0;
    for (unsigned i = 0; i < count; ++i) {
        into.push_back({glyphs[i].codepoint, static_cast<float>((sum + positions[i].x_offset) * scale), static_cast<float>(positions[i].y_offset * scale)});
        sum += positions[i].x_advance;
    }
    return static_cast<float>(sum * scale);
}

float Font::line_height(float size) const { return (impl_->ascender - impl_->descender + impl_->gap) / impl_->units * size; }

namespace {

// Where a line may end: after a space or a hyphen, and on either side of a character of a script without spaces.
bool ideograph(char32_t c) {
    return (c >= 0x2e80 && c <= 0x9fff) || (c >= 0xac00 && c <= 0xd7a3) || (c >= 0xf900 && c <= 0xfaff) || (c >= 0xff00 && c <= 0xff60) ||
           (c >= 0x20000 && c <= 0x3ffff);
}
// Marks that close do not begin a line.
bool closing(char32_t c) {
    return c == 0x3001 || c == 0x3002 || c == 0x300d || c == 0x300f || c == 0xff01 || c == 0xff09 || c == 0xff0c || c == 0xff0e || c == 0xff1a ||
           c == 0xff1b || c == 0xff1f;
}

float measured(const std::vector<const Font*>& fonts, std::string_view text, float size) {
    float out = 0;
    runs(fonts, text, [&](const Font& font, std::string_view piece) { out += font.width(piece, size); });
    return out;
}

}  // namespace

Text wrap(const Fonts& fonts, std::string_view text, std::string_view font, float size, float most) {
    const std::vector<const Font*> order = order_of(fonts, font);

    Text out;
    const float line_height = order.front()->line_height(size);
    std::string line;
    float width = 0;  // of the line without the spaces at its end
    float spaces = 0;
    const auto end_line = [&] {
        while (!line.empty() && line.back() == ' ') line.pop_back();
        out.width = std::max(out.width, width);
        out.lines.push_back({std::move(line), width});
        line.clear();
        width = spaces = 0;
    };
    // Pieces that stay together, one after another: a word with what follows it.
    std::size_t at = 0;
    while (at < text.size()) {
        if (text[at] == '\n') {
            end_line();
            ++at;
            continue;
        }
        const std::size_t from = at;
        char32_t c = decode_utf8(text, at);
        if (!ideograph(c) && c != ' ') {
            while (at < text.size() && text[at] != ' ' && text[at] != '\n') {
                std::size_t next = at;
                const char32_t n = decode_utf8(text, next);
                if (ideograph(n)) break;
                at = next;
                if (n == '-') break;
            }
        }
        while (ideograph(c) && at < text.size()) {
            std::size_t next = at;
            if (!closing(decode_utf8(text, next))) break;
            at = next;
        }
        const std::string_view word = text.substr(from, at - from);
        if (word == " ") {
            line += ' ';
            spaces += measured(order, word, size);
            continue;
        }
        const float wide = measured(order, word, size);
        // A thousandth over is rounding: a box made for a text holds it.
        if (!line.empty() && line.find_first_not_of(' ') != std::string::npos && width + spaces + wide > most + 0.001f) end_line();
        line += word;
        width += spaces + wide;
        spaces = 0;
    }
    if (!line.empty() || !out.lines.empty() || !text.empty()) end_line();
    out.height = line_height * static_cast<float>(out.lines.size());
    return out;
}

}  // namespace aether::ui
