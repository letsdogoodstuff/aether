#include "aether/window/pace.h"

#include <algorithm>
#include <functional>
#include <numeric>

namespace aether::window {

double percentile(std::vector<double> v, double share) {
    if (v.empty()) return 0;
    const auto at = v.begin() + static_cast<std::ptrdiff_t>(share * static_cast<double>(v.size() - 1) + 0.5);
    std::ranges::nth_element(v, at);
    return *at;
}

Pace pace_of(std::span<const double> times) {
    Pace out;
    if (times.size() < 2) return out;
    std::vector<double> ms;
    for (std::size_t i = 1; i < times.size(); ++i) ms.push_back((times[i] - times[i - 1]) * 1000);
    out.intervals = ms.size();
    out.seconds = times.back() - times.front();
    out.fps = out.seconds > 0 ? static_cast<double>(ms.size()) / out.seconds : 0;
    std::ranges::sort(ms, std::greater{});
    const std::size_t slow = std::max<std::size_t>(1, ms.size() / 100);
    const double total = std::accumulate(ms.begin(), ms.begin() + static_cast<std::ptrdiff_t>(slow), 0.0);
    out.low_1_fps = total > 0 ? 1000 * static_cast<double>(slow) / total : 0;
    out.median_ms = percentile(ms, 0.5);
    out.p95_ms = percentile(ms, 0.95);
    out.p99_ms = percentile(ms, 0.99);
    out.max_ms = ms.front();
    return out;
}

}  // namespace aether::window
