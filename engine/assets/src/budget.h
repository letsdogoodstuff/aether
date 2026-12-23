#pragma once

// Bounds what is being decoded at one time across all imports, by estimated bytes: the worker count
// alone would let every core hold a large image at once.

#include <condition_variable>
#include <cstddef>
#include <mutex>

namespace aether::assets {

class DecodeBudget {
public:
    // Holds `bytes` of the budget until destroyed. Waits while others hold too much; one holder is
    // always let through, whatever its size. A holder must not wait for other jobs.
    class Hold {
    public:
        Hold(std::size_t bytes, std::size_t limit) : bytes_(bytes) {
            Shared& s = shared();
            std::unique_lock lock(s.mutex);
            s.freed.wait(lock, [&] { return s.held == 0 || (bytes <= limit && s.held <= limit - bytes); });
            s.held += bytes;
        }
        Hold(const Hold&) = delete;
        Hold& operator=(const Hold&) = delete;
        ~Hold() {
            Shared& s = shared();
            {
                const std::lock_guard lock(s.mutex);
                s.held -= bytes_;
            }
            s.freed.notify_all();
        }

    private:
        struct Shared {
            std::mutex mutex;
            std::condition_variable freed;
            std::size_t held = 0;
        };
        static Shared& shared() {
            static Shared s;
            return s;
        }
        std::size_t bytes_;
    };
};

}  // namespace aether::assets
