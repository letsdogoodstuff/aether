#include "clouds.h"

#include <algorithm>
#include <cmath>
#include <tuple>
#include <utility>

#include "aether/radiance/rt_scene.h"
#include "aether/shader/package.h"
#include "blocks.h"

namespace aether::render {

using namespace rhi;

namespace {
constexpr double kWindEast = 0.010, kWindSouth = 0.004;  // km per second
constexpr double kRepeat = 48;                           // km after which all of them repeat: kMapRepeat of cloud_layer.slang
// What the picture before may be off in its light. It holds that of about 60 pictures.
constexpr float kFollows = 0.0006f;   // how far the sun goes in one: 0.034 degrees, 2 in a second. If more, the old light must not stay
constexpr float kJumps = 0.0175f;     // 1 degree: that is another time of day, and nothing of the picture before is right
constexpr std::uint32_t kBaseSide = 256, kBaseHeight = 64, kDetailSide = 64, kMapSide = 512;

blocks::CloudLayer layer_of(const Clouds::Light& light, Clouds::Place place, Descriptor base, Descriptor detail, Descriptor map, Descriptor clamped, Descriptor repeats) {
    const auto wrapped = [](double km) { return static_cast<float>(km - std::floor(km / kRepeat) * kRepeat); };
    return {.sky = light.sky, .over = {wrapped(place[0]), wrapped(place[1]), 0, 0}, .state = light.state, .panorama = light.panorama, .transmittance = light.transmittance,
            .base = base, .detail = detail, .map = map, .clamped = clamped, .repeats = repeats};
}
// How far the light of one sky is from that of another: nothing to speak of, a step after which the old one must go soon, or a jump.
enum class Off { hardly, somewhat, all };
Off between(const gpu::Sky& a, const gpu::Sky& b) {
    const float turned = std::hypot(a.sun[0] - b.sun[0], a.sun[1] - b.sun[1], a.sun[2] - b.sun[2]);
    float rest = std::max(std::fabs(a.haze - b.haze) / std::max({a.haze, b.haze, 1e-6f}), std::fabs(a.cover - b.cover));
    for (std::size_t i = 0; i < 3; ++i)
        for (const auto& [x, y] : {std::pair{a.light[i], b.light[i]}, std::pair{a.scale[i], b.scale[i]}}) rest = std::max(rest, std::fabs(x - y) / std::max({x, y, 1e-6f}));
    if (a.kind != b.kind || turned > kJumps || rest > 0.1f) return Off::all;
    return turned > kFollows || rest > 0.005f ? Off::somewhat : Off::hardly;
}
}  // namespace

Clouds::Place Clouds::place_of(const Vec3& eye, double seconds) {
    return {static_cast<double>(eye.x) / 1000 - seconds * kWindEast, static_cast<double>(eye.z) / 1000 - seconds * kWindSouth};
}

Result<Clouds> Clouds::create(Device& device, const std::filesystem::path& shaders) {
    Clouds out(device);
    const auto load = [&](const char* file, Result<void> (*check)(const ShaderBinding&), std::initializer_list<std::pair<const char*, Owned<PipelineHandle>*>> entries) -> Result<void> {
        auto program = shader::load_package(shaders / file);
        if (!program) return fail(std::move(program.error()));
        for (const ShaderBinding& binding : program->bindings)
            if (auto same = check(binding); !same) return same;
        for (const auto& [name, pipeline] : entries) {
            auto made = device.create_compute_pipeline(*program, {.entry = name, .label = name});
            if (!made) return fail(std::move(made.error()));
            *pipeline = std::move(*made);
        }
        return {};
    };
    if (auto ok = load("cloud_noise.shader", blocks::CloudNoise::check, {{"base_noise", &out.base_noise_}, {"detail_noise", &out.detail_noise_}, {"cover_map", &out.cover_map_}}); !ok) return fail(std::move(ok.error()));
    if (auto ok = load("cloud_sky.shader", blocks::CloudSky::check, {{"cloud_sky", &out.whole_sky_}}); !ok) return fail(std::move(ok.error()));
    if (auto ok = load("clouds.shader", blocks::Clouds::check, {{"trace", &out.trace_}, {"rebuild", &out.rebuild_}}); !ok) return fail(std::move(ok.error()));
    for (const auto& [mode, sampler, descriptor, label] : {std::tuple(AddressMode::clamp, &out.clamped_, &out.clamped_descriptor_, "cloud pictures"),
                                                           std::tuple(AddressMode::repeat, &out.repeats_, &out.repeats_descriptor_, "cloud noises")}) {
        auto made = device.create_sampler({.mip = Filter::nearest, .address = mode, .label = label});
        if (!made) return fail(std::move(made.error()));
        *sampler = std::move(*made);
        auto described = device.sampler_descriptor(*sampler);
        if (!described) return fail(std::move(described.error()));
        *descriptor = *described;
    }
    for (const auto& [picture, label, format, side, height, depth] : {std::tuple(&out.base_, "cloud base noise", Format::r8_unorm, kBaseSide, kBaseHeight, kBaseSide),
                                                              std::tuple(&out.detail_, "cloud detail noise", Format::r8_unorm, kDetailSide, kDetailSide, kDetailSide),
                                                              std::tuple(&out.map_, "cloud map", Format::rg8_unorm, kMapSide, kMapSide, 1u)}) {
        auto made = out.make(label, format, side, height, depth);
        if (!made) return fail(std::move(made.error()));
        *picture = std::move(*made);
    }
    return out;
}

Result<Clouds::Picture> Clouds::make(std::string label, Format format, std::uint32_t width, std::uint32_t height, std::uint32_t depth) {
    Picture out;
    auto texture = device_->create_texture({.kind = depth > 1 ? TextureKind::d3 : TextureKind::d2, .format = format, .width = width, .height = height, .depth_or_layers = depth,
                                            .usage = TextureUsage::sampled | TextureUsage::storage, .category = MemoryCategory::texture, .label = std::move(label)});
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

void Clouds::to(CommandList& list, Picture& picture, Use next) {
    list.barrier(picture.texture, picture.use, next);
    picture.use = next;
}

void Clouds::prepare(CommandList& list) {
    if (made_) return;
    const auto pass = list.pass("cloud noises");
    for (Picture* p : {&base_, &detail_, &map_}) to(list, *p, Use::compute_write);
    const auto run = [&](PipelineHandle pipeline, const Picture& volume, std::uint32_t size, std::uint32_t across, std::uint32_t high, std::uint32_t deep) {
        list.bind_pipeline(pipeline);
        list.bind_block(0, blocks::CloudNoise{.volume = volume.write, .map = map_.write, .size = size});
        list.dispatch(across, high, deep);
    };
    run(base_noise_, base_, kBaseSide, kBaseSide / 4, kBaseHeight / 4, kBaseSide / 4);
    run(detail_noise_, detail_, kDetailSide, kDetailSide / 4, kDetailSide / 4, kDetailSide / 4);
    run(cover_map_, detail_, kMapSide, kMapSide / 8, kMapSide / 8, 1);
    for (Picture* p : {&base_, &detail_, &map_}) to(list, *p, Use::compute_read);
    made_ = true;
}

void Clouds::draw_sky(CommandList& list, const Light& light, Place place, Descriptor target, std::uint32_t first_row, std::uint32_t end_row) {
    list.bind_pipeline(whole_sky_);
    list.bind_block(0, blocks::CloudSky{.layer = layer_of(light, place, base_.read, detail_.read, map_.read, clamped_descriptor_, repeats_descriptor_), .target = target,
                                        .size = {kSkyWidth, kSkyHeight}, .first_row = first_row * 8});
    list.dispatch(kSkyWidth / 8, end_row - first_row);
}

Result<void> Clouds::record(CommandList& list, const Light& light, Place place, const gpu::Frame& frame, Descriptor depth, After after) {
    const std::uint32_t half_width = (frame.size[0] + 1) / 2, half_height = (frame.size[1] + 1) / 2;
    const std::uint32_t quarter_width = (frame.size[0] + 3) / 4, quarter_height = (frame.size[1] + 3) / 4;
    if (width_ != frame.size[0] || height_ != frame.size[1]) {
        forget(true);
        auto rays = make("cloud rays", Format::rgba16_float, quarter_width, quarter_height);
        if (!rays) return fail(std::move(rays.error()));
        std::array<Picture, 2> pictures, ages;
        for (std::size_t i = 0; i < 2; ++i) {
            auto picture = make("clouds", Format::rgba16_float, half_width, half_height);
            if (!picture) return fail(std::move(picture.error()));
            pictures[i] = std::move(*picture);
            auto age = make("age of the clouds", Format::r8_uint, half_width, half_height);
            if (!age) return fail(std::move(age.error()));
            ages[i] = std::move(*age);
        }
        rays_ = std::move(*rays), pictures_ = std::move(pictures), ages_ = std::move(ages);
        width_ = frame.size[0], height_ = frame.size[1];
    }
    const Off off = known_ ? between(light.sky, sky_) : Off::hardly;
    if (after == After::nothing || off == Off::all) forget();
    const std::size_t next = 1 - latest_;
    Picture &before = pictures_[latest_], &ages = ages_[latest_];
    if (!known_)  // bound, though not read
        for (Picture* p : {&before, &ages}) to(list, *p, Use::compute_read);
    blocks::Clouds block{.frame = frame, .layer = layer_of(light, place, base_.read, detail_.read, map_.read, clamped_descriptor_, repeats_descriptor_),
                         .moved = {static_cast<float>(place[0] - place_[0]), static_cast<float>(place[1] - place_[1])}, .rescale = known_ ? frame.exposure / exposure_ : 1, .turn = turn_,
                         .flags = (known_ ? 1u : 0u) | (known_ && after == After::same ? 2u : 0u) | (known_ && off == Off::somewhat ? 4u : 0u), .depth = depth, .traced = before.read, .history = before.read, .ages = ages.read,
                         .clamped = clamped_descriptor_, .target = rays_.write, .ages_target = ages_[next].write};
    const auto pass = list.pass("clouds");
    to(list, ages_[next], Use::compute_write);
    to(list, rays_, Use::compute_write);
    list.bind_pipeline(trace_);
    list.bind_block(0, block);
    list.dispatch((quarter_width + 7) / 8, (quarter_height + 7) / 8);
    to(list, rays_, Use::compute_read);
    to(list, pictures_[next], Use::compute_write);
    block.traced = rays_.read;
    block.target = pictures_[next].write;
    list.bind_pipeline(rebuild_);
    list.bind_block(0, block);
    list.dispatch((half_width + 7) / 8, (half_height + 7) / 8);
    to(list, pictures_[next], Use::compute_read);
    to(list, ages_[next], Use::compute_read);
    latest_ = next;
    known_ = true;
    ++turn_;
    place_ = place;
    sky_ = light.sky;
    exposure_ = frame.exposure;
    return {};
}

void Clouds::forget(bool all) {
    known_ = false;
    turn_ = 0;
    if (!all) return;
    width_ = height_ = 0;
    rays_ = {};
    pictures_ = {};
    ages_ = {};
}

}  // namespace aether::render
