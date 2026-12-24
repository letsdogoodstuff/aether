#pragma once

#include <future>
#include <optional>
#include <string>
#include <vector>

#include "aether/render/renderer.h"

namespace aether::render {

// MetalFX has a scaler for each pair of sizes, and making one takes 0.1 to 0.35 s of the CPU (measured on an M4). So the last
// few are kept, over cuts and captures, and while a view changes its size the next one is made on another thread. The GPU has
// also failed twice within seconds of making one (docs/architecture/rhi.md), so the fewer the better.
class MetalFx {
public:
    explicit MetalFx(rhi::Device& device) : device_(device) {}
    ~MetalFx();  // waits for the thread, which uses the device
    MetalFx(const MetalFx&) = delete;
    MetalFx& operator=(const MetalFx&) = delete;

    void allow(bool yes) {
        const auto missing = yes ? device_.why_not(rhi::Capability::temporal_upscaler) : std::nullopt;
        usable_ = yes && !missing;
        problem_ = missing.value_or("");
    }

    // if_made: only one that there is. soon: also has it made on another thread; one at a time, and when that is done, the one
    // for the sizes asked for by then. now: waits for it, so that the same pictures come out every time.
    enum class Need { if_made, soon, now };
    // The scaler for these sizes, or none. It stays until enough others were asked for since.
    rhi::UpscalerHandle scaler(Extent drawn, Extent shown, Need need);

    // Not to be used any more, after a failure that would come again.
    void give_up(std::string why);
    // Why there is none, though it is allowed. Empty otherwise.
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

    static constexpr std::size_t kKept = 2;
    static constexpr std::uint64_t kKeptPixels = 2 * 1920 * 1080;  // shown by all of them together, but for the last: they hold pictures

    rhi::Device& device_;
    bool usable_ = false, tried_ = false;
    std::future<Made> making_;
    std::vector<Made> made_;  // the one asked for last is the first
    std::string problem_;
};

}  // namespace aether::render
