#pragma once

// What a renderer draws over a finished picture: rectangles and glyphs in its pixels, back to front. Data only, so that
// whoever draws needs nothing else of `ui`.

#include <cstdint>
#include <memory>
#include <vector>

namespace aether::ui {

// Colors are sRGB with alpha, red in the lowest byte, as they are blended: on display-encoded values, as a browser does.
struct Quad {
    float x = 0, y = 0, width = 0, height = 0;          // pixels from the top left
    float clip_left = 0, clip_top = 0, clip_right = 0, clip_bottom = 0;
    float atlas_x = 0, atlas_y = 0;                     // of a glyph: where it lies in the atlas, one texel to a pixel
    std::uint32_t color = 0, edge = 0;                  // edge: of the border
    float radius = 0, border = 0;                       // pixels
    std::uint32_t glyph = 0, unused = 0;
};
static_assert(sizeof(Quad) == 64);  // shaders/overlay.slang reads it as it is

// Coverage of glyphs, one byte each, rows of `side`. Another object whenever it has changed.
struct Atlas {
    std::uint32_t side = 0;
    std::vector<std::uint8_t> coverage;
};

// A picture's texels, rgba8 with straight alpha. Immutable.
struct Pixels {
    std::uint32_t width = 0, height = 0;
    std::vector<std::uint8_t> rgba;
};

struct Overlay {
    std::uint32_t width = 0, height = 0;  // of the picture it was made for
    std::vector<Quad> quads;
    std::shared_ptr<const Atlas> atlas;   // null if no quad is a glyph
    // Of the quads that show a picture (glyph == 2): `unused` is the index here, atlas_x and atlas_y the texel at the
    // quad's top left, `border` and `radius` the texels that one pixel steps right and down.
    std::vector<std::shared_ptr<const Pixels>> images{};
};

}  // namespace aether::ui
