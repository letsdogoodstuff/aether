#pragma once
#include <cstdint>
#include <optional>
#include <string_view>

// Text and menus: a tree of boxes with a part of CSS flexbox, laid out and its text measured. Nothing here knows of
// scenes, scripts or a GPU. Lengths are units of 1/1080 of the height of the picture.
//
// Trees and font files come with a project, which players hand on: both are taken as hostile, within limits.

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "aether/core/error.h"
#include "aether/core/json.h"
#include "aether/ui/overlay.h"

namespace aether {
class Logger;
}

namespace aether::ui {

inline constexpr std::size_t kMostNodes = 2000;
inline constexpr std::size_t kMostDepth = 32;
inline constexpr std::size_t kMostText = 4096;         // bytes of one node
inline constexpr std::size_t kMostTreeText = 65536;    // bytes of all of them
inline constexpr std::size_t kMostFontBytes = std::size_t{32} << 20;
inline constexpr long kMostGlyphs = 65535;

enum class Kind : std::uint8_t { box, text, button, image, slider, toggle, list };
std::string_view to_string(Kind kind);

struct Node {
    Kind kind = Kind::box;
    std::string name, text, src;  // src: of an image
    Json style;                   // an object whose every key and value parse() has checked; null if there is none
    double value = 0, min = 0, max = 1;  // of a slider; value of a toggle: 0 or 1
    bool disabled = false, autofocus = false, modal = false;
    std::vector<Node> children;
};

// {"kind": "box", "name", "style": {...}, "children": [...], ...}. Refuses what is not known, naming it and where it is.
Result<Node> parse(const Json& tree);
// A colour of a style: "#rrggbb", "#rrggbbaa", or rgb() and rgba() as CSS has them. Red in the lowest byte.
std::optional<std::uint32_t> color_from(std::string_view text);

// A font file, read and checked. TrueType or OpenType; the first face.
class Font {
public:
    static Result<std::shared_ptr<const Font>> load(std::string bytes);
    static std::shared_ptr<const Font> standard();  // Noto Sans, which is part of the engine
    ~Font();
    Font(const Font&) = delete;
    Font& operator=(const Font&) = delete;

    struct Shaped {
        std::uint32_t glyph = 0;
        float x = 0, y = 0;  // from the start of the line, y up
    };
    // Appends the glyphs of one line and returns how far it goes.
    float shape(std::string_view utf8, float size, std::vector<Shaped>& into) const;
    float ascent(float size) const;  // from the top of a line to its baseline
    std::string_view bytes() const;  // the file

    bool has(char32_t codepoint) const;
    float width(std::string_view utf8, float size) const;  // shaped, on one line
    float line_height(float size) const;                   // CSS `line-height: normal`

private:
    struct Impl;
    explicit Font(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

// The fonts of a project: by the path a style names, and those to look into for what the chosen one does not have.
struct Fonts {
    std::map<std::string, std::shared_ptr<const Font>, std::less<>> named;
    std::vector<std::shared_ptr<const Font>> fallbacks;  // the standard font comes after them
};

struct Line {
    std::string text;
    float width = 0;
};
struct Text {
    std::vector<Line> lines;
    float width = 0, height = 0;
};
// Broken at spaces, after hyphens, between Chinese, Japanese and Korean characters and at "\n", to lines no wider than
// `most` where a word allows it. `font`: a path of `fonts.named`, or empty for the standard font.
Text wrap(const Fonts& fonts, std::string_view text, std::string_view font, float size, float most);

struct Placed {
    const Node* node = nullptr;
    float x = 0, y = 0, width = 0, height = 0;  // in the picture
    float inner_x = 0, inner_y = 0, inner_width = 0, inner_height = 0;  // inside border and padding
    std::size_t parent = 0;                     // index of it; of the root: 0
    Text text;                                  // of a text node
    float font_size = 0;
};
// Every node shown, parents before their children; `display: "none"` leaves a node and what is in it out. The tree's root
// fills the picture unless its style says otherwise.
std::vector<Placed> layout(const Node& root, const Fonts& fonts, float width, float height);

// What there is to draw at one moment: every screen, the first at the back. Not changed once handed on.
struct Picture {
    std::vector<std::shared_ptr<const Node>> screens;
    std::shared_ptr<const Fonts> fonts;  // null: the engine's own
};

inline constexpr std::size_t kMostQuads = 20'000;

// Lays a picture out for a size and makes what a renderer draws, with its own glyph cache and atlas. For one thread. The
// same picture at the same size gives the same object again. Glyphs that find no room in the largest atlas are left out;
// `log` is told so, once for each picture.
class Painter {
public:
    explicit Painter(Logger* log = nullptr);
    ~Painter();
    Painter(const Painter&) = delete;
    Painter& operator=(const Painter&) = delete;
    // Null if there is nothing to draw.
    std::shared_ptr<const Overlay> paint(const std::shared_ptr<const Picture>& picture, std::uint32_t width, std::uint32_t height);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace aether::ui
