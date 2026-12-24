#pragma once
// On which displays tests open windows: one rule for all of them. The fastest one, but not the main one, which somebody may be looking at,
// unless it is the only one or AETHER_TEST_MAIN_DISPLAY=1 asks for it.

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <functional>
#include <numeric>
#include <string_view>
#include <vector>

namespace test {

// `hz` has the refresh rates of all displays, that of the main one first. The places in it of those that may be used, the fastest first.
inline std::vector<std::size_t> displays_for_windows(const std::vector<double>& hz) {
    const char* const asked = std::getenv("AETHER_TEST_MAIN_DISPLAY");
    std::vector<std::size_t> out(hz.size());
    std::iota(out.begin(), out.end(), std::size_t{0});
    if (out.size() > 1 && (asked == nullptr || std::string_view(asked) != "1")) out.erase(out.begin());
    std::ranges::stable_sort(out, std::greater{}, [&](std::size_t i) { return hz[i]; });
    return out;
}

// The same for the displays there are, by the numbers that `--display` and WindowDesc::display take. Needs aether_test_display.
std::vector<std::size_t> displays_for_windows();

}  // namespace test
