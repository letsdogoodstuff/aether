#pragma once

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

// A font file, read and checked. TrueType or OpenType; the first face.
class Font {
public:
    static Result<std::shared_ptr<const Font>> load(std::string bytes);
    static std::shared_ptr<const Font> standard();  // Noto Sans, which is part of the engine
    ~Font();
    Font(const Font&) = delete;
    Font& operator=(const Font&) = delete;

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
    std::size_t parent = 0;                     // index of it; of the root: 0
    Text text;                                  // of a text node
    float font_size = 0;
};
// Every node shown, parents before their children; `display: "none"` leaves a node and what is in it out. The tree's root
// fills the picture unless its style says otherwise.
std::vector<Placed> layout(const Node& root, const Fonts& fonts, float width, float height);

}  // namespace aether::ui
