#include "aether/window/pace.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <numeric>

namespace aether::window {
namespace {
constexpr double kWindow = 1;             // seconds that are looked at, and that must have passed since a change
constexpr std::size_t kFewest = 8;        // pictures, if they are slow
constexpr double kOver = 1.05;            // up to this many refreshes count as one: a late picture in twenty
constexpr double kHeldBack = 1.3;         // at most this much longer does a picture take when it is held back
constexpr double kLess = 0.95;            // of what did not fit: worth a try
constexpr double kRest = 2;               // seconds at least before it goes back
constexpr double kFirstWait = 15, kLongestWait = 120;
constexpr double kProven = 10;            // seconds without trouble after which a try has worked
}  // namespace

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

void EvenPace::set(std::uint32_t refreshes, double now) {
    refreshes_ = refreshes;
    changed_ = now;
    too_long_ = 0;
    recent_.clear();
}

std::uint32_t EvenPace::add(double now, double needed_ms, double refresh_ms) {
    if (std::fabs(refresh_ms - refresh_ms_) > refresh_ms_ * 0.01) {  // another display
        reset();
        refresh_ms_ = refresh_ms;
    }
    if (refresh_ms_ <= 0) return refreshes_;
    if (changed_ < 0) {
        changed_ = now;
        wait_ = kFirstWait;
    }
    recent_.emplace_back(now, needed_ms);
    while (recent_.size() > kFewest && recent_.front().first < now - kWindow) recent_.pop_front();
    if (now - changed_ < kWindow || recent_.size() < kFewest) return refreshes_;

    std::vector<double> needed;
    for (const auto& [when, ms] : recent_) needed.push_back(ms);
    const double median = percentile(std::move(needed), 0.5);
    const auto fitting = [&](double longer) { return static_cast<std::uint32_t>(std::max(1.0, std::ceil(median / (refresh_ms_ * longer)))); };
    if (const std::uint32_t enough = fitting(kOver); enough > refreshes_) {
        if (std::exchange(trying_, false)) wait_ = std::min(wait_ * 2, kLongestWait);
        set(enough, now);
        return refreshes_;
    }
    if (trying_ && now - changed_ >= kProven) {
        trying_ = false;
        wait_ = kFirstWait;
    }
    if (too_long_ == 0) too_long_ = median;
    const std::uint32_t surely = fitting(1), hopefully = fitting(kHeldBack);
    const double held = now - changed_;
    if (surely < refreshes_ ? held >= kRest : hopefully < refreshes_ && held >= (median < too_long_ * kLess ? kRest : wait_)) {
        trying_ = true;
        set(std::min(surely, hopefully), now);
    }
    return refreshes_;
}

}  // namespace aether::window
