#pragma once

#include <cstddef>
#include <span>
#include <vector>

namespace aether::window {

// How evenly pictures followed one another.
struct Pace {
    std::size_t intervals = 0;
    double seconds = 0;     // from the first picture to the last
    double fps = 0;         // intervals over seconds
    double low_1_fps = 0;   // 1% low: the rate during the slowest hundredth of all intervals, one at least
    double median_ms = 0, p95_ms = 0, p99_ms = 0, max_ms = 0;
};
// `times` in seconds, ascending.
Pace pace_of(std::span<const double> times);

// Of an unsorted list; `share` from 0 to 1. 0 if it is empty.
double percentile(std::vector<double> values, double share);

}  // namespace aether::window
