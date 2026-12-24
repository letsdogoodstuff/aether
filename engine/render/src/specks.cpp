#include "specks.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>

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

struct Emitter {  // specks.slang
    std::array<gpu::float4, 3> place{};
    gpu::float4 area{}, velocity{}, falls{}, color{};
    std::uint32_t newest = 0, seed = 0, first = 0, matt = 0;
    float since = 0, interval = 0, lifetime = 0, size = 0;
};
static_assert(sizeof(Emitter) == 144);

std::uint32_t seed_of(EntityId entity) {
    std::uint64_t v = entity.value + 0x9E3779B97F4A7C15u;
    v = (v ^ (v >> 30)) * 0xBF58476D1CE4E5B9u;
    v = (v ^ (v >> 27)) * 0x94D049BB133111EBu;
    return static_cast<std::uint32_t>(v ^ (v >> 31));
}

// All that a speck of it can reach while it lives.
Bounds reach_of(const RenderSpecks& s) {
    const scene::Particles& p = s.look;
    const float longest = p.lifetime * kLongest;
    // The two waves of the turbulence go at most 2 * (1 / 2 + 1 / 6) of it along each axis over sqrt(3), so 4 / 3 of it in all.
    const float out = 0.5f * length(p.area) + length(p.velocity) * longest + 4.0f / 3 * p.turbulence + p.size;
    const float falls = -0.5f * kGravity * p.gravity * longest * longest;
    const Vec3 at = column(s.transform, 3);
    return {.min = {at.x - out, at.y - out + std::min(falls, 0.0f), at.z - out}, .max = {at.x + out, at.y + out + std::max(falls, 0.0f), at.z + out}};
}

}  // namespace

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
        const double births = scene.seconds * static_cast<double>(p.rate), newest = std::floor(births);
        const bool matt = p.emissive_nits <= 0;
        const Vec3 color = matt ? p.color : p.color * p.emissive_nits;
        Emitter e{.place = {row(s->transform, 0), row(s->transform, 1), row(s->transform, 2)},
                  .area = four(p.area, p.turbulence), .velocity = four(p.velocity, std::cos(p.spread)), .falls = {0, -kGravity * p.gravity, 0, p.stretch}, .color = four(color),
                  .newest = static_cast<std::uint32_t>(static_cast<std::int64_t>(newest)), .seed = seed_of(s->entity), .first = matt_, .matt = matt ? 1u : 0u,
                  .since = static_cast<float>(births - newest), .interval = 1 / p.rate, .lifetime = p.lifetime, .size = p.size};
        // A number may be born up to one interval after its turn began, so the oldest that can live is this one.
        const std::uint32_t count = static_cast<std::uint32_t>(std::ceil(p.lifetime * kLongest * p.rate)) + 2, number = static_cast<std::uint32_t>(all.size());
        draws_.push_back({.first_instance = number << kNumberBits, .count = count});
        if (matt) {
            matts_.push_back({.first_instance = number, .count = count});
            matt_ += count;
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
    blocks::SpecksLight b{.frame = frame, .sky = from.sky, .emitters = emitters_read_, .lights = from.lights, .state = from.state, .around = from.around, .clamped = from.clamped, .lit = lit_read_, .flags = from.flags};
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
