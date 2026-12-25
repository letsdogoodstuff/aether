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
#include <functional>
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

enum class Kind : std::uint8_t { box, text, button, image, slider, toggle, list, field };
std::string_view to_string(Kind kind);

struct Node {
    Kind kind = Kind::box;
    std::string name, text, src;  // src: of an image
    Json style;                   // an object whose every key and value parse() has checked; null if there is none
    double value = 0, min = 0, max = 1;  // of a slider; value of a toggle: 0 or 1
    bool disabled = false, autofocus = false, modal = false;
    bool keeps_game = false;  // `modal: false`: what can be pressed here does not make the screen a menu
    std::string fit;          // of an image: contain, cover or stretch; empty: contain
    Json hover{}, active{}, focus{};  // as style, for that state: colours, border and opacity only
    // Of a field, whose text is `text`: the script's, and changed only by what the player's typing sends back.
    std::string placeholder{};
    std::size_t max_length = 1000;  // in characters (code points)
    bool multiline = false, secret = false;
    // What the pointer can do with it, each needing a name: drag it, drop on it, be told that it rests there.
    bool drag = false, drop = false, hovers = false;
    bool stick_end = false;  // of one that scrolls: it stays at the end while it is there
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
    // Of one that scrolls (`overflow: "scroll"`): how far down it is, and how far it could be.
    bool scrolls = false;
    float offset = 0, most = 0;
    float font_size = 0;
};
// ---- typing into a field. Places in a text are in bytes, always between two characters.

// The text typed or pasted, or one key: "left", "right", "up", "down", "home", "end", "backspace", "delete", "enter",
// "escape", "tab", "all", "copy", "cut", "paste", with "shift+" (selects; a new line for enter; back for tab), "alt+" (a
// word) and "cmd+" or "ctrl+" (to the end of the line) in front.
struct Edit {
    bool typed = false;
    std::string what;
};
struct Caret {
    std::size_t cursor = 0, anchor = 0;  // equal: nothing is selected
};
enum class Edited : std::uint8_t { no, text, submit, leave, next, previous };
// One edit of a field. `clipboard` is what copy, cut and paste use.
Edited edit(const Node& field, std::string& text, Caret& caret, const Edit& edit, std::string& clipboard);
// The characters of a text.
std::size_t length_of(std::string_view text);

// The lines of a field as they are shown, every byte of the text in one of them or the "\n" that ends it.
struct Span {
    std::size_t from = 0, to = 0;
};
struct Field {
    std::string shown;          // the text, or dots for a secret one
    std::vector<Span> lines;    // of `shown`
    std::size_t cursor = 0, anchor = 0, under_from = 0, under_to = 0;  // in `shown`; under: what an input method is composing
    float line_height = 0, left = 0, top = 0;                          // left, top: how far it is scrolled to show the cursor
};
float width_of(const Fonts& fonts, std::string_view text, std::string_view font, float size);  // on one line, spaces at the end too
Field shown_field(const Node& field, const Fonts& fonts, std::string_view font, float size, float width, float height, Caret caret,
                  std::string_view composing = {});
// The place in the field's own text nearest to a point of its inside box.
std::size_t place_at(const Node& field, const Fonts& fonts, std::string_view font, float size, float width, float height, Caret caret, float x, float y);

// How far the elements that scroll are down: by screen and name. kAtEnd: at its end, wherever that comes to be; one that
// is not named here is at its start, or at its end if it sticks there.
using Scrolls = std::map<std::pair<std::uint64_t, std::string>, float>;
inline constexpr float kAtEnd = 1e9f;
bool scrolls(const Node& node);

// Every node shown, parents before their children; `display: "none"` leaves a node and what is in it out. The tree's root
// fills the picture unless its style says otherwise. What is in an element that scrolls lies moved up by its offset.
std::vector<Placed> layout(const Node& root, const Fonts& fonts, float width, float height, const Scrolls* scrolled = nullptr, std::uint64_t key = 0);

// What there is to draw at one moment: every screen, the first at the back. Not changed once handed on.
struct Picture {
    std::vector<std::shared_ptr<const Node>> screens{};
    std::shared_ptr<const Fonts> fonts{};  // null: the engine's own
    std::vector<std::uint64_t> keys{};   // whose each screen is (an entity)
    // Of the keys: screens by scripts of others, with the name of whoever made them. Only the pointer reaches them, and nothing
    // does while a menu is open. While one of their fields has the keyboard, the painter says so over everything else.
    std::map<std::uint64_t, std::string> strangers{};
    std::uint64_t focus_key = 0;         // the element that has the focus: it is drawn with a ring
    std::string focus_name{};            // empty: none
    std::uint64_t hover_key = 0;         // the element under the pointer
    std::string hover_name{};
    bool held = false;                   // the pointer is down on it
    bool menu = false;                   // is_menu(): the mouse is for the screen, and the game gets no input
    bool typing = false;                 // the focused element is a field that has the keyboard
    Caret caret{};                       // of that field
    std::string composing{};             // what an input method has not committed yet
    Scrolls scrolls{};
    std::uint64_t copies = 0;            // counts what was copied or cut; the window then gives `copied` to the system
    std::string copied{};
    // Those of the trees' images that could be read, by the path the tree gives.
    std::map<std::string, std::shared_ptr<const Pixels>, std::less<>> images{};
};

// The name of a stranger beside the engine's own mark, for ui::parse: names can look like others, the mark is always there.
Json marked(std::string_view name, bool has_keys);

// ---- focus and presses

// What an element is called in events: its name, or a button's words. Empty: it cannot be pressed.
std::string_view called(const Node& node);
// A menu is open: a screen has a `modal` element, or something to press and no `modal: false` at its root.
bool is_menu(const Picture& picture);

// What can be pressed now, in the order that Tab takes. Under a `modal` element, only what is in the last such one.
struct Target {
    std::uint64_t key = 0;  // of the screen
    const Node* node = nullptr;
    float x = 0, y = 0, width = 0, height = 0;
    bool clickable = true;  // not under pointerEvents "none"
    float inner_x = 0, inner_y = 0, inner_width = 0, inner_height = 0, font_size = 0;
    std::string font{};  // as layout() took it over
    // What of it can be seen: cut to the elements around it that hide or scroll.
    float seen_left = -1e9f, seen_top = -1e9f, seen_right = 1e9f, seen_bottom = 1e9f;
    const Node* scroller = nullptr;  // the nearest element around it that scrolls, and where that lies
    float view_top = 0, view_height = 0, scrolled = 0;
    bool holds(float px, float py) const {
        return px >= x && px < x + width && py >= y && py < y + height && px >= seen_left && px < seen_right && py >= seen_top && py < seen_bottom;
    }
};
std::vector<Target> targets_of(const Picture& picture, float width);

// What the player did with keys, pad and pointer since the last step.
struct Controls {
    int x = 0, y = 0;  // one step of arrows, pad or stick: right and down
    bool accept = false, back = false;
    bool pointer = false, moved = false, pressed = false, released = false;  // pointer: there is one, at px, py
    float px = 0, py = 0;  // in units of 1/1080 of the picture's height
    float width = 1920;    // of the picture, in the same units
    int tab = 0;           // the next (1) or the one before (-1)
    float wheel = 0;            // notches; positive away from the user
    bool lost = false;          // the window lost the input: what is held is given up
    bool quiet = false;         // nothing happened: only the focus is settled
    std::vector<Edit> edits{};  // for a field that has the keyboard; then x, y, accept, back and tab are not looked at
    std::string composing{};
};

struct Event {
    enum class Kind : std::uint8_t { click, change, back, submit, drag, hover };
    Kind kind{};
    std::uint64_t key = 0;  // of the screen
    std::string name;
    double value = 0;       // of change
    bool field = false;     // of change and submit: `text` is the value
    std::string text{};
    // Of drag and hover: "start", "move" or "end"; of a drag, where the pointer is, how far it went since the last one,
    // what with `drop` it is over, whether it is over anything of a screen, and whether it was given up.
    std::string phase{}, over{};
    float x = 0, y = 0, dx = 0, dy = 0;
    bool over_ui = false, cancelled = false;
};

// The focus that keyboard, pad and pointer share, and the cursor of a field. It is not part of the game: what comes of it are Events, and a run
// repeats from those. Only buttons, sliders and toggles that are shown, enabled and called something take it; where an
// element is `modal`, only what is in the last such one.
class Focus {
public:
    std::vector<Event> step(const Picture& picture, const Controls& controls);
    std::uint64_t key() const { return key_; }
    const std::string& name() const { return name_; }
    std::uint64_t hover_key() const { return hover_key_; }
    const std::string& hover_name() const { return hover_name_; }
    bool held() const { return held_; }
    void clear() { key_ = hover_key_ = 0, name_.clear(), hover_name_.clear(), held_ = false, leave(); }
    bool typing() const { return typing_; }
    const Scrolls& scrolls() const { return scrolls_; }
    // Puts an element that scrolls somewhere: kAtEnd, or how far down.
    void scroll_to(std::uint64_t key, const std::string& name, float offset) { scrolls_[{key, name}] = offset; }
    bool over_scroll() const { return over_scroll_; }  // the pointer is over an element that scrolls
    bool holding() const { return drag_.has_value() || hovering_.has_value(); }  // step() is to be called each tick
    bool dragging() const { return drag_.has_value(); }                          // down on something that can be dragged
    bool over_drag() const { return over_drag_; }                                // the pointer is over one
    bool waiting() const { return !pending_.empty(); }  // typed, and not yet done
    Caret caret() const { return caret_; }
    const std::string& composing() const { return composing_; }
    const std::string& copied() const { return clipboard_; }
    std::uint64_t copies() const { return copies_; }
    // Gives a field the keyboard, the cursor at its end.
    void type_into(std::uint64_t key, const Node& field);
    void leave() { typing_ = false, composing_.clear(), pending_.clear(); }

private:
    std::uint64_t key_ = 0;
    std::string name_;
    std::uint64_t hover_key_ = 0;
    std::string hover_name_;
    bool held_ = false;     // the pointer went down on it
    bool pointing_ = false;  // the last input was the pointer's, not a key's or a pad's: nothing takes the focus by itself
    bool typing_ = false;
    Caret caret_;
    std::string composing_, clipboard_;
    std::uint64_t copies_ = 0;
    std::vector<Edit> pending_;  // typed after a submit, for when the script has seen it
    Scrolls scrolls_;
    // The bar that is held: whose, and where on its thumb.
    std::optional<std::pair<std::uint64_t, std::string>> bar_;
    float bar_at_ = 0;
    bool over_scroll_ = false;
    struct Drag {
        std::uint64_t key = 0;
        std::string name;
        float from_x = 0, from_y = 0, x = 0, y = 0;
        bool moved = false;  // far enough to be a drag and no click
    };
    std::optional<Drag> drag_;
    std::optional<std::pair<std::uint64_t, std::string>> hovering_;
    bool over_drag_ = false;
    bool drag_step(const Picture& picture, const Fonts& fonts, const Controls& controls, std::vector<Event>& out);
};

// The bar of an element that scrolls, along its right edge; nothing if all of it is seen.
struct Bar {
    float x = 0, y = 0, width = 0, height = 0, thumb_y = 0, thumb_height = 0;
};
std::optional<Bar> bar_of(const Placed& placed);
inline constexpr float kWheelStep = 60;  // units of a notch

inline constexpr std::size_t kMostQuads = 20'000;

// Lays a picture out for a size and makes what a renderer draws, with its own glyph cache and atlas. For one thread. The
// same picture at the same size gives the same object again. Glyphs that find no room in the largest atlas are left out;
// `log` is told so: once,
// and while it goes on at most every ten seconds.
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
