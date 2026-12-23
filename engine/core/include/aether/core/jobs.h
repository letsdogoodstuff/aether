#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "aether/core/error.h"

namespace aether {

// A fixed pool of workers over one queue. Jobs may submit and wait for other jobs: wait() runs
// the awaited job on the calling thread if nobody has started it, and otherwise blocks. It never
// runs unrelated work, so an acyclic dependency graph cannot deadlock. A chain of jobs each
// waiting for the next uses one stack frame set per link, so keep chains short (hundreds).
// Jobs must not block on one another by other means.
//
// An exception escaping a job becomes an `internal` error, except std::bad_alloc, which
// terminates the process like any other allocation failure.
class JobSystem {
public:
    class Job;
    using Handle = std::shared_ptr<Job>;

    explicit JobSystem(unsigned workers = 0);  // 0: hardware threads minus one, at least one
    ~JobSystem();                              // runs everything still queued, then joins
    JobSystem(const JobSystem&) = delete;
    JobSystem& operator=(const JobSystem&) = delete;

    Handle submit(std::function<void()> work);
    // `job` must come from this JobSystem.
    Result<void> wait(const Handle& job);

    // Calls fn(begin, end) over [0, count) in chunks of `grain`, on the workers and the caller.
    // Returns when every chunk is done. After a chunk throws, later chunks may be skipped.
    Result<void> parallel_for(std::size_t count, std::size_t grain,
                              const std::function<void(std::size_t, std::size_t)>& fn);

    unsigned worker_count() const { return static_cast<unsigned>(workers_.size()); }

private:
    void work_loop();
    void execute(Handle job, std::unique_lock<std::mutex>& lock);

    std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<Handle> queue_;
    bool stopping_ = false;
    std::vector<std::thread> workers_;
};

}  // namespace aether
