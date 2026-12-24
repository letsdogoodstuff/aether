#include "metalfx.h"

#include <algorithm>
#include <chrono>
#include <utility>

namespace aether::render {
using namespace rhi;

namespace {

// Uses it once, on textures of its own. MetalFX has failed under API validation (docs/architecture/rhi.md), and whatever the
// reason, that must not cost a picture.
Result<Submission> try_once(Device& device, UpscalerHandle scaler, Extent drawn, Extent shown) {
    const auto texture = [&](Format format, Extent size, TextureUsage usage) {
        return device.create_texture({.format = format, .width = size.width, .height = size.height, .usage = TextureUsage::sampled | usage, .category = MemoryCategory::render_target, .label = "try MetalFX"});
    };
    const auto color = texture(Format::rgba16_float, drawn, TextureUsage::storage);
    const auto depth = texture(Format::d32_float, drawn, TextureUsage::attachment);
    const auto motion = texture(Format::rg16_float, drawn, TextureUsage::storage);
    const auto output = texture(Format::rgba16_float, shown, TextureUsage::storage | TextureUsage::attachment);
    for (const auto* t : {&color, &depth, &motion, &output})
        if (!*t) return fail(t->error());
    auto list = device.begin_commands(QueueType::graphics, "try MetalFX");
    if (!list) return fail(std::move(list.error()));
    for (const auto* t : {&color, &depth, &motion}) list->barrier(**t, Use::none, Use::compute_read);
    list->barrier(*output, Use::none, Use::compute_write);
    list->upscale(scaler, {.color = *color, .depth = *depth, .motion = *motion, .output = *output, .reset = true});
    return device.submit(std::move(*list));
}

std::string text(const Errors& errors) { return errors.empty() ? "unknown error" : errors.front().message; }

}  // namespace

MetalFx::~MetalFx() {
    if (making_.valid()) making_.wait();
}

MetalFx::Made MetalFx::make(Device& device, const Sizes& s, bool try_it) {
    Made out{.sizes = s, .scaler = {}, .problem = {}};
    auto scaler = device.create_upscaler({.color = Format::rgba16_float, .input_width = s.drawn.width, .input_height = s.drawn.height, .output_width = s.shown.width, .output_height = s.shown.height, .label = "picture"});
    if (!scaler) {  // it refuses some sizes, such as very small ones
        out.problem = text(scaler.error());
        return out;
    }
    if (try_it)
        if (const auto tried = try_once(device, *scaler, s.drawn, s.shown); !tried) {
            out.problem = text(tried.error());
            out.works = false;
            return out;
        }
    out.scaler = std::move(*scaler);
    return out;
}

void MetalFx::take(Made made) {
    tried_ = tried_ || made.scaler;
    if (!made.works) give_up(made.problem);
    made_.insert(made_.begin(), std::move(made));
    std::size_t kept = 0;
    for (std::uint64_t pixels = 0; kept < std::min(made_.size(), kKept); ++kept) {
        pixels += std::uint64_t{made_[kept].sizes.shown.width} * made_[kept].sizes.shown.height;
        if (kept > 0 && pixels > kKeptPixels) break;
    }
    made_.erase(made_.begin() + static_cast<std::ptrdiff_t>(kept), made_.end());
}

UpscalerHandle MetalFx::scaler(Extent drawn, Extent shown, Need need) {
    if (!usable_) return {};
    const Sizes sizes{drawn, shown};
    if (making_.valid() && (need == Need::now || making_.wait_for(std::chrono::seconds(0)) != std::future_status::timeout)) take(making_.get());
    const auto find = [&] { return std::ranges::find_if(made_, [&](const Made& m) { return m.sizes == sizes; }); };
    if (usable_ && find() == made_.end() && !making_.valid()) {
        if (need == Need::now) take(make(device_, sizes, !tried_));
        // Without a policy, it is made here if there cannot be another thread.
        if (need == Need::soon) making_ = std::async(&MetalFx::make, std::ref(device_), sizes, !tried_);
    }
    if (!usable_) return {};
    problem_.clear();
    const auto found = find();
    if (found == made_.end()) return {};
    std::rotate(made_.begin(), found, found + 1);
    problem_ = made_.front().problem;
    return made_.front().scaler.get();
}

void MetalFx::give_up(std::string why) {
    usable_ = false;
    problem_ = std::move(why);
}

}  // namespace aether::render
