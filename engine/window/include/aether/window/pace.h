#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <span>
#include <utility>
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

// Decides for how many refreshes of the display each picture stays. Pictures that need 13 ms on a display of 100 Hz would
// stay for one refresh and for two in turn, which looks worse than two for each. It goes by the median of the last second,
// so a long frame now and then changes nothing.
//
// A picture is begun some time before it is to be shown, and is shown then only if the CPU and the GPU are done with it,
// one after the other: two refreshes, as the display link offers its images, or as many as a picture stays where that is more;
// or else a whole number of refreshes later. Where
// some pictures are done before such a time and others after it, one stays short and the next long, however well each of the
// two alone fits the pace. Then the pictures are begun a frame earlier. Pictures that are all late by the same come evenly.
//
// A GPU that waits between pictures clocks down, and then needs longer for the same. So what is measured while pictures are
// held back is compared with what it was right after they had not fitted: if it is clearly less, and they might fit, it
// tries. It also tries now and then without that, each time after twice the wait.
class EvenPace {
public:
    // For each finished picture: seconds on any clock, and the milliseconds it needed on the CPU or the GPU, whichever took
    // longer. `refresh_ms` 0: unknown, and nothing is held back. Returns refreshes().
    std::uint32_t add(double now, double needed_ms, double refresh_ms);
    std::uint32_t refreshes() const { return refreshes_; }
    // For each finished picture too: the milliseconds from when it was begun until the GPU was done with it, and the refreshes
    // that a picture stays at the least, which a frame more of latency is worth. Returns latency().
    std::uint32_t took(double now, double to_done_ms, double refresh_ms, std::uint32_t stay);
    std::uint32_t latency() const { return latency_; }  // 1 or 2, for rhi::SwapchainDesc::frame_latency
    double took_ms() const { return took_ms_; }          // the 95th percentile of the last second; 0: not known yet
    // Something else is drawn now, so what earlier pictures needed says nothing about the next.
    void reset() { *this = {}; }

private:
    void set(std::uint32_t refreshes, double now);

    std::deque<std::pair<double, double>> recent_;  // since the last change: when, and what it needed
    std::uint32_t refreshes_ = 1;
    std::deque<std::pair<double, double>> done_;  // when, and what took() was told, in the last second
    std::uint32_t latency_ = 1;
    double latency_changed_ = 0, took_ms_ = 0;
    double held_for_ = 0;       // seconds the added frame is kept at least
    bool given_back_ = false;   // it was added and given back before
    double refresh_ms_ = 0;
    double changed_ = -1;   // when refreshes_ did; -1: no picture yet
    double too_long_ = 0;   // what pictures needed just after it had slowed down; 0: not known yet
    double wait_ = 0;       // seconds before a try without a reason
    bool trying_ = false;   // it went back to fewer, and has not stayed there for long yet
};

}  // namespace aether::window
