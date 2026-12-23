#include "lens.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <utility>

#include "aether/radiance/rt_scene.h"
#include "aether/shader/package.h"
#include "blocks.h"

namespace aether::render {

using namespace rhi;

namespace {
constexpr float kWidest = 8;    // height in pixels of the last level, about: glare reaches across the whole picture
constexpr float kOctaves = 7;   // of a picture 1080 pixels high, which gets the bloom that was asked for
}  // namespace

Result<Lens> Lens::create(Device& device, const std::filesystem::path& shaders) {
    Lens out(device);
    auto program = shader::load_package(shaders / "bloom.shader");
    if (!program) return fail(std::move(program.error()));
    if (auto ok = blocks::check<blocks::Bloom>(*program); !ok) return fail(std::move(ok.error()));
    for (const auto& [name, pipeline] : {std::pair{"halve", &out.halve_}, std::pair{"widen", &out.widen_}}) {
        auto made = device.create_compute_pipeline(*program, {.entry = name, .label = name});
        if (!made) return fail(std::move(made.error()));
        *pipeline = std::move(*made);
    }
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
    levels_ = std::move(levels);
    size_ = {width, height};
    return {};
}

float Lens::bloom_share(float amount) const { return std::clamp(amount * static_cast<float>(levels_.size()) / kOctaves, 0.0f, 1.0f); }

void Lens::to(CommandList& list, Layer& layer, Use next) {
    list.barrier(layer.texture, layer.use, next);
    layer.use = next;
}

void Lens::spread(CommandList& list, Descriptor picture) {
    const auto pass = list.pass("bloom");
    const auto run = [&](const PipelineHandle pipeline, Layer& target, Descriptor source, gpu::uint2 from, float own) {
        list.bind_pipeline(pipeline);
        list.bind_block(0, blocks::Bloom{.size = target.size, .texel = {1 / static_cast<float>(from[0]), 1 / static_cast<float>(from[1])}, .own = own, .source = source,
                                         .clamped = clamped_descriptor_, .target = target.write});
        list.dispatch((target.size[0] + 7) / 8, (target.size[1] + 7) / 8);
        to(list, target, Use::compute_read);
    };
    for (std::size_t i = 0; i < levels_.size(); ++i) {
        to(list, levels_[i], Use::compute_write);
        run(halve_, levels_[i], i == 0 ? picture : levels_[i - 1].read, i == 0 ? size_ : levels_[i - 1].size, 0);
    }
    // From the widest inwards, so that each ends as the mean of its own light and that of all wider ones.
    for (std::size_t i = levels_.size() - 1; i-- > 0;) {
        to(list, levels_[i], Use::compute_write);
        run(widen_, levels_[i], levels_[i + 1].read, levels_[i + 1].size, 1 / static_cast<float>(levels_.size() - i));
    }
}

}  // namespace aether::render
