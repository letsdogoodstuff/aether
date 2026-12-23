#include "aether/core/jobs.h"

#include <algorithm>
#include <atomic>
#include <exception>
#include <new>

namespace aether {

// `done` and `failure` are guarded by JobSystem::mutex_.
class JobSystem::Job {
public:
    const JobSystem* owner = nullptr;
    std::function<void()> work;
    bool started = false;
    bool done = false;
    std::string failure;
};

JobSystem::JobSystem(unsigned workers) {
    if (workers == 0) workers = std::max(2u, std::thread::hardware_concurrency()) - 1;
    workers_.reserve(workers);
    for (unsigned i = 0; i < workers; ++i) workers_.emplace_back([this] { work_loop(); });
}

JobSystem::~JobSystem() {
    {
        const std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    changed_.notify_all();
    for (std::thread& worker : workers_) worker.join();
}

JobSystem::Handle JobSystem::submit(std::function<void()> work) {
    auto job = std::make_shared<Job>();
    job->owner = this;
    job->work = std::move(work);
    {
        const std::lock_guard lock(mutex_);
        queue_.push_back(job);
    }
    changed_.notify_all();
    return job;
}

// Takes its own reference: the job may drop the caller's last handle to itself.
void JobSystem::execute(Handle job, std::unique_lock<std::mutex>& lock) {
    job->started = true;
    lock.unlock();
    std::string failure;
    try {
        job->work();
    } catch (const std::bad_alloc&) {
        std::terminate();
    } catch (const std::exception& e) {
        failure = std::string("job failed: ") + e.what();
    } catch (...) {
        failure = "job failed with an unknown exception";
    }
    job->work = nullptr;  // release captures outside the lock
    lock.lock();
    job->failure = std::move(failure);
    job->done = true;
    changed_.notify_all();
}

void JobSystem::work_loop() {
    std::unique_lock lock(mutex_);
    for (;;) {
        changed_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
        if (queue_.empty()) return;
        Handle job = std::move(queue_.front());
        queue_.pop_front();
        if (!job->started) execute(std::move(job), lock);  // else a waiter took it
    }
}

Result<void> JobSystem::wait(const Handle& handle) {
    const Handle job = handle;  // running it may destroy the caller's handle
    if (!job || job->owner != this) return fail(ErrorCode::invalid_value, "not a job of this JobSystem");
    std::unique_lock lock(mutex_);
    if (!job->started) execute(job, lock);
    changed_.wait(lock, [&] { return job->done; });
    if (!job->failure.empty()) return fail(ErrorCode::internal, job->failure);
    return {};
}

Result<void> JobSystem::parallel_for(std::size_t count, std::size_t grain,
                                     const std::function<void(std::size_t, std::size_t)>& fn) {
    if (count == 0) return {};
    grain = std::max<std::size_t>(grain, 1);
    struct State {
        std::atomic<std::size_t> next{0};
        std::atomic<std::size_t> finished{0};
        std::atomic<bool> failed{false};
        std::size_t chunks = 0;
        std::mutex mutex;
        std::condition_variable done;
        std::string failure;
    };
    auto state = std::make_shared<State>();
    state->chunks = (count - 1) / grain + 1;
    // `fn` is only touched while a chunk is claimed, and all claimed chunks end before we return.
    const auto drain = [state, count, grain, &fn] {
        for (std::size_t chunk = state->next++; chunk < state->chunks; chunk = state->next++) {
            if (!state->failed) {
                const std::size_t begin = chunk * grain;
                try {
                    fn(begin, begin + std::min(grain, count - begin));
                } catch (const std::bad_alloc&) {
                    std::terminate();
                } catch (const std::exception& e) {
                    const std::lock_guard lock(state->mutex);
                    state->failure = std::string("job failed: ") + e.what();
                    state->failed = true;
                } catch (...) {
                    const std::lock_guard lock(state->mutex);
                    state->failure = "job failed with an unknown exception";
                    state->failed = true;
                }
            }
            if (++state->finished == state->chunks) {
                const std::lock_guard lock(state->mutex);
                state->done.notify_all();
            }
        }
    };
    const std::size_t helpers = std::min<std::size_t>(workers_.size(), state->chunks - 1);
    for (std::size_t i = 0; i < helpers; ++i) submit(drain);
    drain();
    std::unique_lock lock(state->mutex);
    state->done.wait(lock, [&] { return state->finished == state->chunks; });
    if (state->failed) return fail(ErrorCode::internal, state->failure);
    return {};
}

}  // namespace aether
