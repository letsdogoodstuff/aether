#include "watch.h"

#include "aether/platform/process.h"

namespace aether::assets {
namespace {

thread_local Watch* watch = nullptr;
thread_local std::chrono::nanoseconds last{};

}  // namespace

Watched::Watched(Watch* w) : before_(watch) {
    carry_on();  // what ran until now counts for the watch before
    watch = w;
    last = platform::thread_processor_time();
}

Watched::~Watched() {
    carry_on();
    watch = before_;
    last = platform::thread_processor_time();
}

Watch* Watched::current() { return watch; }

bool carry_on() {
    if (!watch) return true;
    const auto now = platform::thread_processor_time();
    watch->used += (now - last).count();
    last = now;
    return !watch->cancelled() && !watch->late();
}

bool unpack(std::size_t bytes) {
    if (!watch) return true;
    watch->unpacked += bytes;
    return !watch->over();
}

}  // namespace aether::assets
