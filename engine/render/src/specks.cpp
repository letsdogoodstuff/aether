#include "specks.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>
#include <utility>

#include "aether/shader/package.h"
#include "blocks.h"
#include "vec.h"
#include "view.h"

namespace aether::render {

using namespace rhi;

namespace {

constexpr float kGravity = 9.81f;  // m/s2, as in physics
constexpr float kLongest = 1.3f;  // life, in lifetimes: see Emitter::speck
constexpr std::uint32_t kNumberBits = 15;           // of an instance: see specks_draw.slang
constexpr std::uint32_t kGroup = 64;
constexpr float kAround = 3;  // pixels: see specks_draw.slang
static_assert(kMaxSpecks * kLongest + 3 < (1u << kNumberBits));

std::uint32_t seed_of(EntityId entity) {
    std::uint64_t v = entity.value + 0x9E3779B97F4A7C15u;
    v = (v ^ (v >> 30)) * 0xBF58476D1CE4E5B9u;
    v = (v ^ (v >> 27)) * 0x94D049BB133111EBu;
    return static_cast<std::uint32_t>(v ^ (v >> 31));
}

// Between where something can be that starts at 0 with a speed from `low` to `high` and gains `gain` every second, while it lives.
std::pair<float, float> between_on_way(float low, float high, float gain, float longest) {
    const auto at = [&](float speed, float t) { return speed * t + 0.5f * gain * t * t; };
    const auto turns = [&](float speed) { return gain != 0 ? std::clamp(-speed / gain, 0.0f, longest) : 0.0f; };
    return {std::min({0.0f, at(low, longest), at(low, turns(low))}), std::max({0.0f, at(high, longest), at(high, turns(high))})};
}

}  // namespace

Emitter emitter_of(const RenderSpecks& s, double seconds) {
    const scene::Particles& p = s.look;
    const double births = seconds * static_cast<double>(p.rate), newest = std::floor(births);
    const bool matt = p.emissive_nits <= 0;
    return {.place = {row(s.transform, 0), row(s.transform, 1), row(s.transform, 2)},
            .area = four(p.area, p.turbulence), .velocity = four(p.velocity, std::cos(p.spread)), .falls = {0, -kGravity * p.gravity, 0, p.stretch}, .color = four(matt ? p.color : p.color * p.emissive_nits),
            .newest = static_cast<std::uint32_t>(static_cast<std::int64_t>(newest)), .seed = seed_of(s.entity), .matt = matt ? 1u : 0u,
            .since = static_cast<float>(births - newest), .interval = 1 / p.rate, .lifetime = p.lifetime, .size = p.size};
}

Bounds reach_of(const RenderSpecks& s) {
    const scene::Particles& p = s.look;
    const float longest = p.lifetime * kLongest;
    const Vec3 half = p.area * 0.5f, away = column(s.transform, 0) * p.velocity.x + column(s.transform, 1) * p.velocity.y + column(s.transform, 2) * p.velocity.z;
    Bounds out = transform_bounds(s.transform, {.min = half * -1.0f, .max = half});
    // Along each axis a wave of the turbulence goes 2 * sin(turns * age / 2) / turns at most, over sqrt(3): farthest with the fewest
    // turns, which are 2 for the slow one and 6 for the quick one, until it has turned around.
    const auto wave = [&](float turns) { return 2 * std::sin(std::min(turns * longest, std::numbers::pi_v<float>) / 2) / turns; };
    const float speed = length(away), more = p.turbulence / std::numbers::sqrt3_v<float> * (wave(2) + wave(6)) + 0.5f * p.size;
    const auto widen = [&](float Vec3::*axis, float gain) {
        // They start in a cone around `away`: the angles to this axis lie between these two.
        const float angle = speed > 0 ? std::acos(std::clamp(away.*axis / speed, -1.0f, 1.0f)) : 0;
        const auto [low, high] = between_on_way(speed * std::cos(std::min(angle + p.spread, std::numbers::pi_v<float>)), speed * std::cos(std::max(angle - p.spread, 0.0f)), gain, longest);
        out.min.*axis += low - more;
        out.max.*axis += high + more;
    };
    widen(&Vec3::x, 0);
    widen(&Vec3::y, -kGravity * p.gravity);
    widen(&Vec3::z, 0);
    return out;
}

bool Specks::any_matt(const RenderScene& scene) {
    return std::ranges::any_of(scene.specks, [](const RenderSpecks& s) { return s.look.emissive_nits <= 0; });
}

Result<void> Specks::need(bool matt) {
    if (!fly_) {
        auto program = shader::load_package(shaders_ / "specks_draw.shader");
        if (!program) return fail(std::move(program.error()));
        if (auto same = blocks::check<blocks::SpecksDraw>(*program); !same) return same;
        auto flies = device_->create_graphics_pipeline(*program, {.vertex = "place", .fragment = "fly", .colors = {{Format::rgba16_float, BlendMode::premultiplied}}, .cull = CullMode::none, .label = "specks"});
        if (!flies) return fail(std::move(flies.error()));
        auto live = device_->create_graphics_pipeline(*program, {.vertex = "place", .fragment = "fly_live", .colors = {{Format::rgba16_float, BlendMode::premultiplied}, {Format::r8_unorm, BlendMode::premultiplied}}, .cull = CullMode::none, .label = "live specks"});
        if (!live) return fail(std::move(live.error()));
        fly_ = std::move(*flies);
        fly_live_ = std::move(*live);
    }
    if (matt && !light_) {
        auto program = shader::load_package(shaders_ / "specks_light.shader");
        if (!program) return fail(std::move(program.error()));
        if (auto same = blocks::check<blocks::SpecksLight>(*program); !same) return same;
        auto made = device_->create_compute_pipeline(*program, {.entry = "light_specks", .label = "light on specks"});
        if (!made) return fail(std::move(made.error()));
        light_ = std::move(*made);
    }
    return {};
}

Result<void> Specks::prepare(const RenderScene& scene, const Frustum& frustum, Vec3 eye) {
    draws_.clear();
    matts_.clear();
    matt_bounds_.clear();
    matt_ = 0;
    std::vector<const RenderSpecks*> seen;
    for (const RenderSpecks& s : scene.specks)
        if (frustum.touches(reach_of(s))) seen.push_back(&s);
    if (seen.empty()) return {};
    // Those of one emitter have no order, but emitters do.
    std::ranges::stable_sort(seen, std::greater{}, [&](const RenderSpecks* s) { return length(column(s->transform, 3) - eye); });

    std::vector<Emitter> all;
    for (const RenderSpecks* s : seen) {
        const scene::Particles& p = s->look;
        Emitter e = emitter_of(*s, scene.seconds);
        e.first = matt_;
        const bool matt = e.matt != 0;
        // A number may be born up to one interval after its turn began, so the oldest that can live is this one.
        const std::uint32_t count = static_cast<std::uint32_t>(std::ceil(p.lifetime * kLongest * p.rate)) + 2, number = static_cast<std::uint32_t>(all.size());
        draws_.push_back({.first_instance = number << kNumberBits, .count = count});
        if (matt) {
            matts_.push_back({.first_instance = number, .count = count});
            matt_ += count;
            matt_bounds_.push_back(reach_of(*s));
        }
        all.push_back(e);
    }
    if (auto ok = need(matt_ != 0); !ok) return ok;

    const std::uint64_t size = all.size() * sizeof(Emitter);
    auto buffer = device_->create_buffer({.size = std::max<std::uint64_t>(size, 256), .memory = MemoryType::upload, .label = "emitters"});
    if (!buffer) return fail(std::move(buffer.error()));
    auto mapped = device_->map(*buffer);
    if (!mapped) return fail(std::move(mapped.error()));
    std::memcpy(mapped->data(), all.data(), size);
    auto read = device_->buffer_descriptor(*buffer);
    if (!read) return fail(std::move(read.error()));
    emitters_ = std::move(*buffer);
    emitters_read_ = *read;
    if (const std::uint64_t needed = std::uint64_t{matt_} * sizeof(gpu::float4); needed > lit_size_ || !lit_) {
        const std::uint64_t made = std::max<std::uint64_t>(needed + needed / 2, 256);
        auto lit = device_->create_buffer({.size = made, .label = "light on specks"});
        if (!lit) return fail(std::move(lit.error()));
        auto lit_read = device_->buffer_descriptor(*lit);
        if (!lit_read) return fail(std::move(lit_read.error()));
        lit_ = std::move(*lit);
        lit_read_ = *lit_read;
        lit_size_ = made;
    }
    return {};
}

Result<void> Specks::light(CommandList& list, const gpu::Frame& frame, const Surroundings& from) {
    if (matts_.empty()) return {};
    const auto pass = list.pass("light on specks");
    blocks::SpecksLight b{.frame = frame, .sky = from.sky, .emitters = emitters_read_, .lights = from.lights, .state = from.state, .around = from.around, .clamped = from.clamped, .lit = lit_read_, .flags = from.flags, .range = from.range};
    if (from.rays != nullptr) {
        auto view = from.rays->view();
        if (!view) return fail(std::move(view.error()));
        b.scene = *view;
    }
    list.barrier(Use::vertex_read, Use::compute_write);
    list.bind_pipeline(light_);
    for (const Draw& d : matts_) {
        b.emitter = d.first_instance;
        b.count = d.count;
        list.bind_block(0, b);
        list.dispatch((d.count + kGroup - 1) / kGroup, 1);
    }
    list.barrier(Use::compute_write, Use::vertex_read);
    return {};
}

Result<void> Specks::draw(CommandList& list, PipelineHandle pipeline, const gpu::Frame& frame, const View& view) {
    list.bind_pipeline(pipeline);
    list.bind_block(0, blocks::SpecksDraw{.frame = frame, .air = view.air, .emitters = emitters_read_, .lit = lit_read_, .depth = view.depth, .clamped = view.clamped, .air_light = view.air_light, .depth_scale = view.depth_scale, .depth_shift = view.depth_shift, .around = pipeline == fly_live_.get() ? kAround : 0.5f});
    for (const Draw& d : draws_) list.draw({.vertex_count = 6, .instance_count = d.count, .first_instance = d.first_instance});
    return {};
}
Result<void> Specks::fly(CommandList& list, const gpu::Frame& frame, const View& view) { return draw(list, fly_, frame, view); }
Result<void> Specks::fly_live(CommandList& list, const gpu::Frame& frame, const View& view) { return draw(list, fly_live_, frame, view); }

}  // namespace aether::render
