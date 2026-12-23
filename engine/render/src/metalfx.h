#pragma once

#include <future>
#include <optional>
#include <string>

#include "aether/render/renderer.h"

namespace aether::render {

// MetalFX has a scaler for each pair of sizes, and making one takes 0.1 to 0.35 s of the CPU (measured on an M4). So the last
// one is kept, over cuts and captures, and while a view changes its size the next one is made on another thread.
class MetalFx {
public:
    explicit MetalFx(rhi::Device& device) : device_(device) {}
    ~MetalFx();  // waits for the thread, which uses the device
    MetalFx(const MetalFx&) = delete;
    MetalFx& operator=(const MetalFx&) = delete;

    void allow(bool yes) { usable_ = yes && device_.has(rhi::Capability::temporal_upscaler); }

    // if_made: only one that there is. soon: also has it made on another thread; one at a time, and when that is done, the one
    // for the sizes asked for by then. now: waits for it, so that the same pictures come out every time.
    enum class Need { if_made, soon, now };
    // The scaler for these sizes, or none. It stays until other sizes are asked for.
    rhi::UpscalerHandle scaler(Extent drawn, Extent shown, Need need);

    // Not to be used any more, after a failure that would come again.
    void give_up(std::string why);
    // Why there is none, though the system has MetalFX. Empty otherwise. The device has logged it.
    const std::string& problem() const { return problem_; }

private:
    struct Sizes {
        Extent drawn, shown;
        friend bool operator==(const Sizes&, const Sizes&) = default;
    };
    struct Made {
        Sizes sizes;
        rhi::Owned<rhi::UpscalerHandle> scaler;
        std::string problem;
        bool works = true;  // else no other size would either
    };
    static Made make(rhi::Device& device, const Sizes& sizes, bool try_it);
    void take(Made made);

    rhi::Device& device_;
    bool usable_ = false, tried_ = false;
    std::future<Made> making_;
    std::optional<Made> made_;
    std::string problem_;
};

}  // namespace aether::render
