#include "aether/render/service.h"

#include <chrono>
#include <optional>

namespace aether::render {

CaptureService::~CaptureService() {
    {
        const std::lock_guard guard(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
}

Result<void> CaptureService::submit(RenderRequest request, Done done) {
    auto result = std::make_shared<Result<RenderResult>>(fail(ErrorCode::internal, "not rendered"));
    return submit(
        [result, request = std::move(request)](Renderer& renderer, const std::atomic<bool>& stopping) mutable -> Result<void> {
            request.checkpoint = [&stopping, asked = std::move(request.checkpoint)]() -> Result<void> {
                if (stopping) return fail(ErrorCode::cancelled, "the engine is shutting down");
                return asked ? asked() : Result<void>{};
            };
            if (auto go = request.checkpoint(); !go) return go;
            *result = renderer.render(request);
            if (!*result) return fail(result->error());
            return {};
        },
        [result, done = std::move(done)](Result<void> ended, const std::string& gpu) {
            done(ended ? std::move(*result) : fail(std::move(ended.error())), gpu);
        });
}

Result<void> CaptureService::submit(Work work, End end) {
    {
        const std::lock_guard guard(mutex_);
        if (jobs_.size() >= options_.max_waiting)
            return fail(Error{.code = ErrorCode::limit_exceeded, .message = "too many images are waiting to be rendered", .retryable = true});
        jobs_.push_back({std::move(work), std::move(end)});
        if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
    }
    wake_.notify_all();
    return {};
}

DeviceLosses CaptureService::losses() const {
    const std::lock_guard guard(mutex_);
    return losses_;
}

void CaptureService::run() {
    // Kept between images: creating them takes far longer than a frame.
    std::optional<rhi::Device> device;
    std::unique_ptr<Renderer> renderer;
    bool trimmed = true;
    const auto prepare = [&]() -> Result<void> {
        if (!device) {
            auto created = rhi::Device::create({.logger = options_.logger, .label = "render"});
            if (!created) return fail(std::move(created.error()));
            device.emplace(std::move(*created));
        }
        if (!renderer) {
            auto created = Renderer::create(*device, {.shaders = options_.shaders});
            if (!created) return fail(std::move(created.error()));
            renderer = std::move(*created);
            const std::lock_guard guard(mutex_);
            losses_.replaced = losses_.count > 0;
        }
        return {};
    };
    for (;;) {
        Job job;
        {
            std::unique_lock guard(mutex_);
            const auto needed = [&] { return stopping_ || !jobs_.empty(); };
            if (!trimmed && !wake_.wait_for(guard, std::chrono::seconds(30), needed)) {
                // Idle: give the image-sized memory back.
                guard.unlock();
                if (renderer) renderer->trim();
                trimmed = true;
                continue;
            }
            wake_.wait(guard, needed);
            if (jobs_.empty()) return;
            job = std::move(jobs_.front());
            jobs_.pop_front();
        }
        Result<void> result;
        // Out of memory, essentially. The renderer may hold half of something then.
        try {
            result = stopping_ ? fail(ErrorCode::cancelled, "the engine is shutting down") : prepare();
            if (result) result = job.work(*renderer, stopping_);
        } catch (const std::exception& e) {
            renderer.reset();
            result = fail(ErrorCode::internal, std::string("rendering failed: ") + e.what());
        }
        trimmed = false;
        job.work = nullptr;
        const std::optional<std::string> lost = device ? device->lost() : std::nullopt;
        if (lost) {
            {
                const std::lock_guard guard(mutex_);
                losses_ = {.count = losses_.count + 1, .last = *lost, .replaced = false};
            }
            if (!result)
                for (Error& e : result.error())
                    if (e.code == ErrorCode::device_lost) e.retryable = true, e.hint = "Ask again: the next picture is drawn with a new device";
        }
        job.end(std::move(result), device ? device->name() : std::string());
        if (lost) {
            renderer.reset();
            device.reset();
        }
    }
}

}  // namespace aether::render
