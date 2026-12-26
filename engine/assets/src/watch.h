#pragma once

// What ends an import early: a cancel, its processor time, or a picture that unpacks without end. The work is in one
// call after another on several threads; each thread joins the import's watch and asks it between steps.

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>

#include "aether/assets/settings.h"

namespace aether::assets {

struct Watch {
    explicit Watch(const ImportLimits& limits) : cancel(limits.cancel), playing(limits.one_level_at_a_time), seconds(limits.max_processor_seconds), most_unpacked(limits.max_unpacked_bytes) {}
    const std::atomic<bool>* cancel;
    const std::atomic<bool>* playing;  // ImportLimits::one_level_at_a_time
    const double seconds;
    const std::size_t most_unpacked;
    std::atomic<std::int64_t> used{0};  // nanoseconds of processor time
    std::atomic<std::uint64_t> unpacked{0};
    std::atomic<int> levels_now{0}, levels_at_once{0};  // being made, and the most there were; for tests
    bool one_level() const { return playing && playing->load(std::memory_order_relaxed); }
    bool cancelled() const { return cancel && cancel->load(std::memory_order_relaxed); }
    bool late() const { return seconds > 0 && static_cast<double>(used.load(std::memory_order_relaxed)) > seconds * 1e9; }
    bool over() const { return most_unpacked != 0 && unpacked.load(std::memory_order_relaxed) > most_unpacked; }
};

// Puts this thread under `watch` for as long as it lives.
class Watched {
public:
    explicit Watched(Watch* watch);
    Watched(const Watched&) = delete;
    Watched& operator=(const Watched&) = delete;
    ~Watched();

    static Watch* current();

private:
    Watch* before_;
};

// False once this thread's import should end. True where nothing watches.
bool carry_on();
// Counts bytes against the watch's unpacking; false if that was too much.
bool unpack(std::size_t bytes);

}  // namespace aether::assets
