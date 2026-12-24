#include "local_air.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>

#include "aether/shader/package.h"
#include "blocks.h"
#include "vec.h"
#include "view.h"

namespace aether::render {

using namespace rhi;

namespace {

constexpr std::uint32_t kAcross = 160, kDown = 90, kSlices = 40, kMostVolumes = 32;  // as in the shaders
constexpr std::array<std::uint32_t, 3> kAround{32, 18, 16};  // glass_light.slang
constexpr float kContrast = 3.912f;        // -ln 0.02: what is left at the visual range is 2 %
constexpr float kNearest = 4, kFarthest = 1024;  // where the grid may end, in metres
constexpr std::uint32_t kFirstTurns = 8;   // when nothing is known yet
constexpr float kRemembers = 24, kRemembersAtRest = 256;  // pictures: a ray each, or every other one

struct Volume {  // local_air_grid.slang
    std::array<gpu::float4, 3> inside{};
    gpu::float4 color{}, drift{};
    float softness = 0, noise = 0;
    std::uint32_t ball = 0, pad = 0;
};
static_assert(sizeof(Volume) == 96);

// From the world into the volume, where it is a cube of side 1. Empty for one without a volume.
std::optional<std::array<gpu::float4, 3>> inside_of(const Mat4& t) {
    const Vec3 x = column(t, 0), y = column(t, 1), z = column(t, 2), o = column(t, 3);
    const float det = dot(cross(x, y), z);
    if (!(std::fabs(det) > 1e-18f)) return std::nullopt;
    const std::array rows{cross(y, z) * (1 / det), cross(z, x) * (1 / det), cross(x, y) * (1 / det)};
    std::array<gpu::float4, 3> out;
    for (std::size_t i = 0; i < 3; ++i) out[i] = four(rows[i], -dot(rows[i], o));
    return out;
}

}  // namespace

Result<LocalAir::Layers> LocalAir::make(std::string label, Format format, std::array<std::uint32_t, 3> size) {
    Layers out;
    auto texture = device_->create_texture({.kind = size[2] > 1 ? TextureKind::d2_array : TextureKind::d2, .format = format, .width = size[0], .height = size[1], .depth_or_layers = size[2], .usage = TextureUsage::sampled | TextureUsage::storage,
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

void LocalAir::to(CommandList& list, Layers& layers, Use next) {
    if (layers.use == next && next != Use::compute_write) return;
    list.barrier(layers.texture, layers.use, next);
    layers.use = next;
}

Result<void> LocalAir::need() {
    if (!gather_) {
        auto program = shader::load_package(shaders_ / "local_air_grid.shader");
        if (!program) return fail(std::move(program.error()));
        if (auto same = blocks::check<blocks::LocalAirGrid>(*program); !same) return same;
        for (const auto& [entry, pipeline] : {std::pair{"reach", &reach_pipeline_}, {"widen", &widen_}, {"shine", &shine_}, {"gather", &gather_}, {"sum", &sum_}}) {
            auto made = device_->create_compute_pipeline(*program, {.entry = entry, .label = std::string("local air, ") + entry});
            if (!made) return fail(std::move(made.error()));
            *pipeline = std::move(*made);
        }
    }
    if (seen_.texture) return {};
    known_ = false;
    for (Layers* l : {&own_, &reach_}) {
        auto reach = make("reach of the view", Format::r32_float, {kAcross, kDown, 1});
        if (!reach) return fail(std::move(reach.error()));
        *l = std::move(*reach);
    }
    for (Layers& l : light_) {
        auto light = make("light in local air", Format::rgba16_float, {kAcross, kDown, kSlices});
        if (!light) return fail(std::move(light.error()));
        l = std::move(*light);
    }
    auto glow = make("light around local air", Format::rgba16_float, kAround);
    if (!glow) return fail(std::move(glow.error()));
    auto seen = make("local air", Format::rgba16_float, {kAcross, kDown, kSlices});
    if (!seen) return fail(std::move(seen.error()));
    glow_ = std::move(*glow);
    seen_ = std::move(*seen);
    return {};
}

Result<void> LocalAir::prepare(const RenderScene& scene, const Frustum& frustum, Vec3 eye, float sees) {
    count_ = left_out_ = 0;
    bounds_.clear();
    if (scene.mists.empty()) {
        // No memory either.
        light_ = {};
        own_ = {};
        reach_ = {};
        glow_ = {};
        seen_ = {};
        volumes_ = {};
        known_ = false;
        return {};
    }
    struct Seen { const RenderMist* mist; Bounds bounds; float nearest, farthest; };
    std::vector<Seen> seen;
    for (const RenderMist& m : scene.mists) {
        const Bounds bounds = transform_bounds(m.transform, {.min = {-0.5f, -0.5f, -0.5f}, .max = {0.5f, 0.5f, 0.5f}});
        if (!frustum.touches(bounds)) continue;
        const float middle = length(column(m.transform, 3) - eye), radius = 0.5f * (length(column(m.transform, 0)) + length(column(m.transform, 1)) + length(column(m.transform, 2)));
        seen.push_back({&m, bounds, middle - radius, middle + radius});
    }
    if (seen.size() > kMostVolumes) {
        std::ranges::stable_sort(seen, {}, &Seen::nearest);
        left_out_ = static_cast<std::uint32_t>(seen.size()) - kMostVolumes;
        seen.resize(kMostVolumes);
    }
    std::vector<Volume> volumes;
    float farthest = kNearest;
    for (const Seen& s : seen) {
        const scene::FogVolume& v = s.mist->look;
        const auto inside = inside_of(s.mist->transform);
        if (!inside) continue;
        farthest = std::max(farthest, s.farthest);
        bounds_.push_back(s.bounds);
        const float finer = 1 / v.noise_size;
        // The noise repeats after 2^32 waves only, but floats would grow coarse: whole waves are left out on the CPU.
        const auto drift = [&](float speed) { return static_cast<float>(std::remainder(scene.seconds * static_cast<double>(speed * finer), 65536.0)); };
        volumes.push_back({.inside = *inside, .color = four(v.color, kContrast / v.visual_range), .drift = {drift(v.wind.x), drift(v.wind.y), drift(v.wind.z), finer},
                           .softness = v.softness, .noise = v.noise, .ball = v.shape == scene::FogShape::sphere ? 1u : 0u});
    }
    if (volumes.empty()) return {};
    // In steps, so that what is known of the picture before mostly fits as it is.
    farthest = std::min(farthest, sees);
    far_ = std::clamp(std::exp2(std::ceil(std::log2(farthest) * 2) / 2), kNearest, kFarthest);
    if (auto ok = need(); !ok) return ok;
    const std::uint64_t size = volumes.size() * sizeof(Volume);
    auto buffer = device_->create_buffer({.size = std::max<std::uint64_t>(size, 256), .memory = MemoryType::upload, .label = "fog volumes"});
    if (!buffer) return fail(std::move(buffer.error()));
    auto mapped = device_->map(*buffer);
    if (!mapped) return fail(std::move(mapped.error()));
    std::memcpy(mapped->data(), volumes.data(), size);
    auto read = device_->buffer_descriptor(*buffer);
    if (!read) return fail(std::move(read.error()));
    volumes_ = std::move(*buffer);
    volumes_read_ = *read;
    count_ = static_cast<std::uint32_t>(volumes.size());
    return {};
}

Result<void> LocalAir::record(CommandList& list, const gpu::Frame& frame, const Surroundings& from) {
    if (from.anew || from.live != of_live_ || from.flags != flags_) known_ = false;
    of_live_ = from.live;
    flags_ = from.flags;
    if (!known_) turn_ = 0;  // so that a capture can be repeated exactly
    const bool halves = known_ && from.live, glows = (from.flags & 1) != 0 || from.sky.kind != 0;
    blocks::LocalAirGrid b{.frame = frame, .sky = from.sky, .volumes = volumes_read_, .lights = from.lights, .state = from.state, .around = from.around, .clamped = from.clamped, .depth = from.depth,
                           .reaches = own_.read, .reach = own_.write, .seen = seen_.write, .glow = glow_.write, .glowing = glow_.read,
                           .count = count_, .flags = from.flags | (halves ? 8u : 0u) | (glows ? 16u : 0u), .far = far_, .far_before = known_ ? far_before_ : far_,
                           .limit = from.settled ? kRemembersAtRest : halves ? kRemembers / 2 : kRemembers, .range = from.range};
    if (from.rays != nullptr) {
        auto view = from.rays->view();
        if (!view) return fail(std::move(view.error()));
        b.scene = *view;
    }
    if ((from.flags & 3) == 0) b.range = {0.25f, 9};  // there is no grid, and the light is the same at any distance
    const auto run = [&](const Owned<PipelineHandle>& pipeline, std::uint32_t across, std::uint32_t down, std::uint32_t deep) {
        list.bind_pipeline(pipeline);
        list.bind_block(0, b);
        list.dispatch(across, down, deep);
    };
    b.before = light_[latest_].read;
    b.lit = light_[1 - latest_].read;
    b.light = light_[latest_].write;
    for (Layers& l : light_)
        if (l.use == Use::none) to(list, l, Use::compute_read);  // bound, though not read
    {
        const auto pass = list.pass("light in local air");
        to(list, own_, Use::compute_write);
        run(reach_pipeline_, (kAcross + 7) / 8, (kDown + 7) / 8, 1);
        to(list, own_, Use::compute_read);
        b.reach = reach_.write;
        to(list, reach_, Use::compute_write);
        run(widen_, (kAcross + 7) / 8, (kDown + 7) / 8, 1);
        to(list, reach_, Use::compute_read);
        b.reaches = reach_.read;
        if (glows) {
            to(list, glow_, Use::compute_write);
            run(shine_, kAround[0] / 4, (kAround[1] + 3) / 4, kAround[2] / 4);
        }
        to(list, glow_, Use::compute_read);
        for (std::uint32_t i = 0, turns = known_ ? 1 : kFirstTurns; i < turns; ++i) {
            Layers &before = light_[latest_], &next = light_[1 - latest_];
            to(list, next, Use::compute_write);
            b.before = before.read;
            b.light = next.write;
            b.lit = before.read;
            b.turn = ++turn_;
            b.known = !known_ ? 0 : from.same_view || i > 0 ? 3 : 1;
            run(gather_, halves ? kAcross / 8 : kAcross / 4, (kDown + 3) / 4, kSlices / 4);
            to(list, next, Use::compute_read);
            latest_ = 1 - latest_;
            known_ = true;
        }
    }
    const auto pass = list.pass("local air");
    to(list, seen_, Use::compute_write);
    b.before = b.lit = light_[latest_].read;
    run(sum_, (kAcross + 7) / 8, (kDown + 7) / 8, 1);
    to(list, seen_, Use::compute_read);
    far_before_ = far_;
    return {};
}

}  // namespace aether::render
