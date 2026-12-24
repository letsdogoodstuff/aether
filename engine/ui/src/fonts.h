#pragma once

// Shared by measuring and painting.

#include <functional>

#include "aether/ui/ui.h"

namespace aether::ui {

// The code point at `at`, which is moved past it; U+FFFD for what is not UTF-8.
char32_t decode_utf8(std::string_view text, std::size_t& at);
// The font of that name (or the standard one), then those to fall back on.
std::vector<const Font*> order_of(const Fonts& fonts, std::string_view name);
// The parts of a line, each with the first font that has its characters.
void runs(const std::vector<const Font*>& fonts, std::string_view text, const std::function<void(const Font&, std::string_view)>& each);

}  // namespace aether::ui
