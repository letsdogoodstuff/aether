#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "aether/rhi/types.h"

namespace aether::rhi::detail {

double now();  // in seconds, by a clock that stands still while the computer sleeps, as the GPU does. The backend has it.

// Timestamps 2n and 2n+1 of a list belong to pass n. They are only taken after work, never before it: a timestamp waits for
// the work before it but does not hold back the work after it, so on a busy GPU one at the start of a pass may be taken when
// the pass is nearly over (measured with Metal: 11 of 135 passes of 3.6 ms, the worst read as 0.2 ms). So a pass starts at the
// last timestamp before it, or with its list.
inline constexpr int kListStart = -1, kNoTimestamp = -2;
struct PassRecord {
    std::string name;
    std::uint32_t depth = 0;
    int start = kNoTimestamp, end = kNoTimestamp;  // indices; a pass without commands has none
};

// What a submission was, for the message when the GPU fails.
struct Note {
    std::string label;
    std::shared_ptr<const std::vector<PassRecord>> passes;
    double begun = 0;               // when it was submitted, by now()
    std::vector<Submission> waits;  // of the other queue
    bool outside = false;           // it also waits for an event of somebody else: Device::wait_for_native
};

// Set for the rest of the process when the GPU fails within kScalerSuspect seconds of making a MetalFX scaler, which has happened
// (docs/architecture/rhi.md): devices then have no Capability::temporal_upscaler, and no more scalers are made.
extern std::atomic<bool> no_more_scalers;
constexpr double kScalerSuspect = 10;
std::string why_no_more_scalers();
constexpr double kSecondLook = 0.05;  // of the stall limit, before the device counts as lost

// Outcome of submissions, filled from a thread of its own: Metal's callbacks, or ours that waits for the fences of D3D12.
struct Feedback {
    // The GPU is through with a submission; `error` is empty if all went well. Times are 0 if they come with the timestamps.
    void report(std::size_t queue, std::uint64_t value, double start, double end, std::string error);
    void lose(std::string reason);  // needs the mutex; only the first reason counts
    void lose(std::string reason, std::size_t queue, std::uint64_t value, double start, double end);  // the same, with what is known of a submission
    // Both need the mutex. One submission: its label, age, passes and what it waits for. And everything that is not over, but for one.
    std::string describe(std::size_t queue, std::uint64_t value, const std::vector<PassRecord>** passes) const;
    std::string unfinished(std::size_t queue = 0, std::uint64_t value = 0) const;
    // Until `done`, or the device is lost, or so many seconds have passed, or the GPU has stood still for stall_limit. Returns
    // whether it is done.
    bool wait(std::unique_lock<std::mutex>& lock, double seconds, const std::function<bool()>& done);

    std::mutex mutex;
    std::condition_variable changed;
    std::array<std::uint64_t, 2> reported{};          // per queue: these and all before them are over
    std::array<std::set<std::uint64_t>, 2> early{};  // reported out of turn
    std::optional<std::string> lost;                  // why
    double stall_limit = 10;  // seconds in which nothing of what was submitted is finished, after which the device counts as lost
    std::array<std::map<std::uint64_t, Note>, 2> notes;  // of what is not over
    double scaler_made = 0;  // when the last one of MetalFX was, or was begun, by now()
    double progress = 0;     // when the last report came, or work was given to an idle GPU, by now()
    struct Span { double start = 0, end = 0; };  // seconds on the clock of the timestamps
    std::array<std::map<std::uint64_t, Span>, 2> spans;  // of submissions whose timings were not read out yet
    std::array<std::map<std::uint64_t, double>, 2> ends;  // of the last few, for present timings, which come later; when we heard of it if the report had no times
};

}  // namespace aether::rhi::detail
