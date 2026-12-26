#include "lens.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <string>
#include <utility>

#include "aether/radiance/rt_scene.h"
#include "aether/shader/package.h"
#include "blocks.h"

namespace aether::render {

using namespace rhi;

namespace {
constexpr float kWidest = 8;    // height in pixels of the last level, about: glare reaches across the whole picture
constexpr float kOctaves = 7;   // of a picture 1080 pixels high, which gets the bloom that was asked for
constexpr float kCells = 90;    // along the shorter side, at most about: 12 pixels at 1080p
constexpr float kWindow = 17;   // of these make the radius of what counts as surroundings: 6 % of the side
constexpr float kWidestBlur = 0.25f;  // of the width: the standard deviation that `look_around` takes at most
}  // namespace

Result<void> Lens::load(bool for_holes) {
    const std::string suffix = for_holes ? "_with_holes" : "";
    const auto make = [&](const char* file, Result<void> (*check)(const ShaderBinding&), std::initializer_list<std::pair<const char*, std::array<Owned<PipelineHandle>, 2>*>> entries) -> Result<void> {
        auto program = shader::load_package(shaders_ / file);
        if (!program) return fail(std::move(program.error()));
        for (const ShaderBinding& binding : program->bindings)
            if (auto same = check(binding); !same) return same;
        for (const auto& [name, pipelines] : entries) {
            auto made = device_->create_compute_pipeline(*program, {.entry = name + suffix, .label = name + suffix});
            if (!made) return fail(std::move(made.error()));
            (*pipelines)[for_holes] = std::move(*made);
        }
        return {};
    };
    if (auto ok = make("bloom.shader", blocks::Bloom::check, {{"halve", &halve_}, {"widen", &widen_}}); !ok) return ok;
    return make("local_exposure.shader", blocks::LocalExposure::check, {{"reduce", &reduce_}, {"blur", &blur_}, {"soften", &soften_}});
}

Result<void> Lens::need_holes() { return soften_[1] ? Result<void>{} : load(true); }

Result<Lens> Lens::create(Device& device, const std::filesystem::path& shaders) {
    Lens out(device, shaders);
    if (auto ok = out.load(false); !ok) return fail(std::move(ok.error()));
    auto sampler = device.create_sampler({.mip = Filter::nearest, .address = AddressMode::clamp, .label = "lens"});
    if (!sampler) return fail(std::move(sampler.error()));
    out.clamped_ = std::move(*sampler);
    auto descriptor = device.sampler_descriptor(out.clamped_);
    if (!descriptor) return fail(std::move(descriptor.error()));
    out.clamped_descriptor_ = *descriptor;
    return out;
}

Result<Lens::Layer> Lens::make(std::string label, Format format, std::uint32_t width, std::uint32_t height) {
    Layer out{.size = {width, height}};
    auto texture = device_->create_texture({.format = format, .width = width, .height = height, .usage = TextureUsage::sampled | TextureUsage::storage,
                                            .category = MemoryCategory::render_target, .label = std::move(label)});
    if (!texture) return fail(std::move(texture.error()));
    auto read = device_->texture_descriptor(*texture);
    if (!read) return fail(std::move(read.error()));
    auto write = device_->storage_descriptor(*texture);
    if (!write) return fail(std::move(write.error()));
    out.texture = std::move(*texture);
    out.read = *read;
    out.write = *write;
    return out;
}

Result<void> Lens::resize(std::uint32_t width, std::uint32_t height) {
    if (size_ == gpu::uint2{width, height}) return {};
    std::vector<Layer> levels;
    const auto count = std::max(1L, std::lround(std::log2(static_cast<float>(std::min(width, height)) / kWidest)));
    for (std::uint32_t w = width, h = height; std::ssize(levels) < count;) {
        w = (w + 1) / 2;
        h = (h + 1) / 2;
        auto level = make("bloom", Format::rgba16_float, w, h);
        if (!level) return fail(std::move(level.error()));
        levels.push_back(std::move(*level));
    }
    const gpu::uint2 half = levels[0].size;
    const auto cell = std::max(1u, static_cast<std::uint32_t>(std::lround(static_cast<float>(std::min(half[0], half[1])) / kCells)));
    std::array<Layer, 2> cells, wide;
    for (Layer* layer : {&cells[0], &cells[1], &wide[0], &wide[1]}) {
        auto made = make("surroundings", Format::rg16_float, (half[0] + cell - 1) / cell, (half[1] + cell - 1) / cell);
        if (!made) return fail(std::move(made.error()));
        *layer = std::move(*made);
    }
    levels_ = std::move(levels);
    cells_ = std::move(cells);
    wide_ = std::move(wide);
    cell_ = 2 * cell;
    size_ = {width, height};
    return {};
}

float Lens::bloom_share(float amount) const { return std::clamp(amount * static_cast<float>(levels_.size()) / kOctaves, 0.0f, 1.0f); }

void Lens::to(CommandList& list, Layer& layer, Use next) {
    list.barrier(layer.texture, layer.use, next);
    layer.use = next;
}

void Lens::step(CommandList& list, PipelineHandle pipeline, Layer& target, Descriptor source, gpu::uint2 from, float own, std::uint32_t holes, std::optional<Descriptor> unlit, std::optional<Descriptor> hidden) {
    to(list, target, Use::compute_write);
    list.bind_pipeline(pipeline);
    list.bind_block(0, blocks::Bloom{.size = target.size, .texel = {1 / static_cast<float>(from[0]), 1 / static_cast<float>(from[1])}, .own = own, .holes = holes, .has_hidden = hidden ? 1u : 0u, .source = source,
                                     .clamped = clamped_descriptor_, .target = target.write, .unlit = unlit.value_or(source), .hidden = hidden.value_or(source)});
    list.dispatch((target.size[0] + 7) / 8, (target.size[1] + 7) / 8);
    to(list, target, Use::compute_read);
}

void Lens::begin(CommandList& list, Descriptor picture, std::optional<Descriptor> unlit, bool missing, std::optional<Descriptor> hidden) {
    holes_ = unlit.has_value();
    step(list, halve_[holes_], levels_[0], picture, size_, 0, !holes_ ? 0 : missing ? 1 : 2, unlit, hidden);
}

void Lens::spread(CommandList& list) {
    for (std::size_t i = 1; i < levels_.size(); ++i) step(list, halve_[holes_], levels_[i], levels_[i - 1].read, levels_[i - 1].size, 0, holes_ ? 3 : 0);
    // From the widest inwards, so that each ends as the mean of its own light and that of all wider ones.
    for (std::size_t i = levels_.size() - 1; i-- > 0;) step(list, widen_[holes_], levels_[i], levels_[i + 1].read, levels_[i + 1].size, 1 / static_cast<float>(levels_.size() - i), holes_ ? 3 : 0);
}

gpu::float2 Lens::cells_per_pixel() const {
    return {1 / static_cast<float>(cell_ * cells_[0].size[0]), 1 / static_cast<float>(cell_ * cells_[0].size[1])};
}

void Lens::look_around(CommandList& list, float blurred, float width) {
    const gpu::uint2 size = cells_[0].size;
    const int radius = std::max(1, static_cast<int>(std::lround(static_cast<float>(std::min(size[0], size[1])) / kWindow)));
    const float spread = std::clamp(width, 0.0f, kWidestBlur) * static_cast<float>(size[0]);  // in cells
    const float share = spread > 0 ? std::clamp(blurred, 0.0f, 1.0f) : 0;
    const auto run = [&](const PipelineHandle pipeline, Descriptor source, Layer& target, std::uint32_t down, std::uint32_t fit, float of_wide = 0, bool last = false) {
        to(list, target, Use::compute_write);
        list.bind_pipeline(pipeline);
        list.bind_block(0, blocks::LocalExposure{.size = size, .from = levels_[0].size, .cell = cell_ / 2, .radius = pipeline == soften_[holes_].get() ? static_cast<int>(std::ceil(2.5f * spread)) : radius, .down = down, .fit = fit,
                                                 .share = of_wide, .spread = spread, .last = last ? 1u : 0u, .source = source, .wide = share > 0 ? wide_[0].read : source, .target = target.write, .clamped = clamped_descriptor_});
        list.dispatch((size[0] + 7) / 8, (size[1] + 7) / 8);
        to(list, target, Use::compute_read);
    };
    run(reduce_[holes_], levels_[0].read, cells_[0], 0, 0);
    if (share > 0) {
        run(soften_[holes_], cells_[0].read, wide_[1], 0, 0);
        run(soften_[holes_], wide_[1].read, wide_[0], 1, 0);
    }
    run(blur_[holes_], cells_[0].read, cells_[1], 0, 0);
    run(blur_[holes_], cells_[1].read, cells_[0], 1, 1);
    // The lines of all windows that a cell is in, averaged.
    run(blur_[holes_], cells_[0].read, cells_[1], 0, 0);
    run(blur_[holes_], cells_[1].read, cells_[0], 1, 0, share, true);
}

}  // namespace aether::render
