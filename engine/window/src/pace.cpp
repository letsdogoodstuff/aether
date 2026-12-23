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
constexpr std::uint32_t kBudget = 2;      // refreshes from the start of a picture until it must be done, at a latency of 1
constexpr double kNear = 0.1;             // of a refresh: pictures this near to such a time count as on its other side too
constexpr double kClear = 0.2;            // and so much is left on both sides before the added frame is given back
constexpr std::size_t kEnough = 20;       // pictures, so that one long one is not a twentieth of them
constexpr double kRest = 2;               // seconds at least before it goes back
constexpr double kLongestRest = 30;       // the most that the added frame is held for after it has had to return again and again
constexpr double kCalm = 30;              // seconds without the frame after which its return is no longer "again"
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

std::uint32_t EvenPace::took(double now, double to_done_ms, double refresh_ms, std::uint32_t stay) {
    if (refresh_ms <= 0) return latency_;
    done_.emplace_back(now, to_done_ms);
    while (done_.size() > kEnough && done_.front().first < now - kWindow) done_.pop_front();
    if (done_.size() < kEnough) return latency_;
    std::vector<double> ms;
    for (const auto& [when, value] : done_) ms.push_back(value);
    const double least = percentile(ms, 0.05);
    took_ms_ = percentile(std::move(ms), 0.95);
    // Whether more than one picture in twenty is on either side of a time at which pictures are due, of those that a frame
    // more would reach.
    const auto apart = [&](double margin) {
        // The first is two refreshes after the start, or as many as a picture stays where that is more.
        const std::uint32_t first = std::max(kBudget, stay);
        for (std::uint32_t due = first; due < first + stay; ++due) {
            const double at = due * refresh_ms;
            if (took_ms_ > at - margin * refresh_ms && least < at + margin * refresh_ms) return true;
        }
        return false;
    };
    // One change a second at most, and longer before the frame is given back. Each change is a step in the delay that can be
    // felt: a frame that has to return soon after it was given back is held twice as long as the time before.
    if (latency_ == 1 && apart(kNear) && now - latency_changed_ >= kWindow) {
        held_for_ = given_back_ && now - latency_changed_ < kCalm ? std::min(held_for_ * 2, kLongestRest) : kRest;
        latency_ = 2, latency_changed_ = now;
    } else if (latency_ == 2 && !apart(kClear) && now - latency_changed_ >= held_for_) {
        latency_ = 1, latency_changed_ = now, given_back_ = true;
    }
    return latency_;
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
