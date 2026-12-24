#pragma once

// Renders on a thread of its own, one piece of work after the other. Development only, like image.h.

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

#include "aether/core/log.h"
#include "aether/render/renderer.h"

namespace aether::render {

class CaptureService {
public:
    struct Options {
        std::filesystem::path shaders;
        Logger* logger = nullptr;  // must outlive the service
        std::size_t max_waiting = 32;
    };
    // Called once, on the service's thread, with the GPU's name.
    using Done = std::function<void(Result<RenderResult>, const std::string& gpu)>;

    explicit CaptureService(Options options) : options_(std::move(options)) {}
    // Ends the running work at its next frame and answers what waits with an error.
    ~CaptureService();
    CaptureService(const CaptureService&) = delete;
    CaptureService& operator=(const CaptureService&) = delete;

    Result<void> submit(RenderRequest request, Done done);

    // Any other work with the renderer. It should end soon with an error once `stopping` is set. `end` is called once
    // after it, or instead of it if there is no renderer, on the service's thread.
    using Work = std::function<Result<void>(Renderer&, const std::atomic<bool>& stopping)>;
    using End = std::function<void(Result<void>, const std::string& gpu)>;
    Result<void> submit(Work work, End end);

    // Work whose device is lost ends with ErrorCode::device_lost, and what comes after it gets a new device.
    DeviceLosses losses() const;

private:
    double setup_s_ = 0;  // of the job at hand; the service's thread only
    struct Job { Work work; End end; };
    void run();

    Options options_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Job> jobs_;  // guarded by mutex_, as losses_
    DeviceLosses losses_;
    std::atomic<bool> stopping_ = false;
    std::thread thread_;  // started by the first job
};

}  // namespace aether::render
