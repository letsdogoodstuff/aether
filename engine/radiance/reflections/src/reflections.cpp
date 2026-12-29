#include "aether/radiance/reflections.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <map>
#include <string>

#include "gpu_types.h"

namespace aether::radiance {
namespace {

using rhi::Use;
using Buffer = rhi::Owned<rhi::BufferHandle>;
using Texture = rhi::Owned<rhi::TextureHandle>;
using Pipeline = rhi::Owned<rhi::PipelineHandle>;

constexpr Use kShared = Use::compute_read | Use::compute_write | Use::indirect_args;

struct Kernel {
    const char* file;
    const char* entry;
    bool traces = false;
    bool wet = false;  // as in realtime.cpp
};
enum KernelId : std::size_t { tabulate, weigh, begin, classify, finish, trace, go_on, blur, soft, rough, gather, filter, view, kernel_count };
constexpr std::array<Kernel, kernel_count> kKernels{{{"refl_classify", "tabulate"}, {"refl_blur", "weigh"}, {"refl_classify", "begin"}, {"refl_classify", "classify"}, {"refl_classify", "finish"}, {"refl_trace", "trace", true, true}, {"refl_trace", "go_on", true, true}, {"refl_blur", "blur"}, {"refl_soft", "soft", false, true}, {"refl_rough", "rough", false, true},
                                                     {"refl_gather", "gather", false, true}, {"refl_filter", "filter"}, {"refl_view", "show"}}};

}  // namespace

std::string_view to_string(ReflectionImage image) {
    constexpr std::array<std::string_view, static_cast<std::size_t>(ReflectionImage::count)> names{"none", "result", "traced", "history", "history_length", "distance", "noise", "surface"};
    return names[static_cast<std::size_t>(image)];
}

struct Reflections::State {
    rhi::Device* device = nullptr;
    const RtScene* scene = nullptr;
    const RealtimeGi* gi = nullptr;
    ReflectionDesc desc;
    struct Program {
        Pipeline pipeline;
        rhi::Descriptor table{};
    };
    std::array<Program, kernel_count> dry, wet;
    Buffer rays, counters, tiles, kinds_a, kinds_b, blurred, lobes, onward, stats;
    std::uint32_t probes = 0;  // of the realtime GI, at most
    std::map<std::string, Texture> textures;
    rhi::Owned<rhi::SamplerHandle> linear;
    std::uint32_t frame = 0;
    std::uint64_t scene_frame = 0;  // of the latest RtFrame
    bool started = false;
    int unsettled = 0;  // frames for which changes of the scene may still show
    int glow_rest = 0;  // frames since a glowing surface changed what it sends out
    gpu_refl::Refl block{};

    rhi::Descriptor read(const std::string& name) const { return *device->texture_descriptor(textures.at(name)); }
    rhi::Descriptor write(const std::string& name) const { return *device->storage_descriptor(textures.at(name)); }
    void bind(rhi::CommandList& c, KernelId kernel) {
        const Program& p = (kKernels[kernel].wet && (block.scene.flags & kRtHasWater) != 0 ? wet : dry)[kernel];
        c.bind_pipeline(p.pipeline);
        block.scene.table = p.table;
        c.bind_block(0, block);
    }
};

Reflections::Reflections(std::unique_ptr<State> state) : state_(std::move(state)) {}
Reflections::Reflections(Reflections&&) noexcept = default;
Reflections& Reflections::operator=(Reflections&&) noexcept = default;
Reflections::~Reflections() = default;

ReflectionSettings& Reflections::settings() { return state_->desc.settings; }
rhi::TextureHandle Reflections::result() const { return state_->textures.at("result"); }

Result<Reflections> Reflections::create(rhi::Device& device, const RtScene& scene, const RealtimeGi& gi, const ReflectionDesc& desc) {
    const auto bad = [](std::string message, std::string path) { return fail(ErrorCode::invalid_value, std::move(message), std::move(path)); };
    if (desc.width == 0 || desc.height == 0) return bad("the image has no size", "reflections.width");
    if (desc.width > 65535 || desc.height > 65535) return bad("the image is too large", "reflections.width");
    if (!desc.load) return bad("no source of shader programs", "reflections.load");
    if (!(desc.settings.rays_per_pixel > 0 && desc.settings.rays_per_pixel <= 1)) return bad("must be above 0 and at most 1", "reflections.settings.rays_per_pixel");
    auto s = std::make_unique<State>();
    s->device = &device, s->scene = &scene, s->gi = &gi, s->desc = desc;

    std::map<std::string, rhi::ShaderProgram, std::less<>> programs;
    for (const bool wet : {false, true})
        for (std::size_t i = 0; i < kernel_count; ++i) {
            const Kernel& k = kKernels[i];
            if (wet && !k.wet) continue;
            const std::string file = std::string(k.file) + (wet ? "_wet" : "");
            if (!programs.contains(file)) {
                auto program = desc.load(file);
                if (!program) return std::unexpected(program.error());
                if (auto checked = gpu_refl::check_layout(*program); !checked) return std::unexpected(checked.error());
                programs.emplace(file, std::move(*program));
            }
            auto pipeline = device.create_compute_pipeline(programs.find(file)->second,
                {.entry = k.entry, .intersection = k.traces ? scene.intersection() : rhi::IntersectionDesc{}, .label = std::format("{}.{}", file, k.entry)});
            if (!pipeline) return std::unexpected(pipeline.error());
            State::Program& out = (wet ? s->wet : s->dry)[i];
            out.pipeline = std::move(*pipeline);
            if (k.traces) {
                auto table = scene.table(out.pipeline);
                if (!table) return std::unexpected(table.error());
                out.table = *table;
            }
        }

    const std::uint64_t pixels = std::uint64_t{desc.width} * desc.height;
    s->block.max_rays = static_cast<std::uint32_t>(std::ceil(static_cast<double>(desc.settings.rays_per_pixel) * static_cast<double>(pixels)));
    s->block.max_onward = static_cast<std::uint32_t>(pixels / 8 + 64);  // more go on at once in the first pass, only slower
    s->probes = gi.probe_count();
    s->block.tile_count = ((desc.width + 7) / 8) * ((desc.height + 7) / 8);
    for (const auto& [out, size, memory, label] : {std::tuple{&s->rays, std::uint64_t{s->block.max_rays} * 4, rhi::MemoryType::gpu, "reflection rays"},
                                                   {&s->counters, std::uint64_t{gpu_refl::kCounters} * 4, rhi::MemoryType::gpu, "reflection counters"},
                                                   {&s->tiles, std::uint64_t{s->block.tile_count} * 12, rhi::MemoryType::gpu, "reflection tiles"},
                                                   {&s->kinds_a, std::uint64_t{s->block.tile_count} * 4, rhi::MemoryType::gpu, "reflection tile kinds a"},
                                                   {&s->kinds_b, std::uint64_t{s->block.tile_count} * 4, rhi::MemoryType::gpu, "reflection tile kinds b"},
                                                   {&s->blurred, std::uint64_t{s->probes} * gpu_refl::kMapTexels * 8, rhi::MemoryType::gpu, "reflection probes"},
                                                   {&s->lobes, std::uint64_t{gpu_refl::kMapTexels} * gpu_refl::kTaps * 4, rhi::MemoryType::gpu, "reflection lobes"},
                                                   {&s->onward, std::uint64_t{s->block.max_onward} * gpu_refl::kOnwardBytes, rhi::MemoryType::gpu, "reflection rays sent on"},
                                                   {&s->stats, std::uint64_t{gpu_refl::kCounters} * 4, rhi::MemoryType::readback, "reflection stats"}}) {
        auto b = device.create_buffer({.size = size, .memory = memory, .category = rhi::MemoryCategory::radiance, .label = label});
        if (!b) return std::unexpected(b.error());
        *out = std::move(*b);
    }
    using rhi::Format;
    for (const auto& [name, format] : {std::pair{"traced", Format::rgba16_float}, {"traced_ray", Format::rg32_uint}, {"traced_motion", Format::rg16_float}, {"history_a", Format::rgba16_float}, {"history_b", Format::rgba16_float}, {"trend_a", Format::rgba16_float},
                                       {"trend_b", Format::rgba16_float}, {"packed_a", Format::rg32_uint}, {"packed_b", Format::rg32_uint}, {"result", Format::rgba16_float},
                                       {"soft_a", Format::rgba16_float}, {"soft_b", Format::rgba16_float}}) {
        const std::uint32_t across = std::string_view(name).starts_with("soft") ? 2 : 1;  // pixels per texel
        auto t = device.create_texture({.format = format, .width = (desc.width + across - 1) / across, .height = (desc.height + across - 1) / across, .usage = rhi::TextureUsage::sampled | rhi::TextureUsage::storage,
                                        .category = rhi::MemoryCategory::radiance, .label = std::string("reflections ") + name});
        if (!t) return std::unexpected(t.error());
        s->textures.emplace(name, std::move(*t));
    }
    auto table_texture = device.create_texture({.format = Format::rg32_float, .width = 64, .height = 64, .usage = rhi::TextureUsage::sampled | rhi::TextureUsage::storage,
                                                .category = rhi::MemoryCategory::radiance, .label = "reflections table"});
    if (!table_texture) return std::unexpected(table_texture.error());
    s->textures.emplace("table", std::move(*table_texture));
    auto sampler = device.create_sampler({.mip = rhi::Filter::nearest, .address = rhi::AddressMode::clamp});
    if (!sampler) return std::unexpected(sampler.error());
    s->linear = std::move(*sampler);
    return Reflections(std::move(s));
}

Result<void> Reflections::record(rhi::CommandList& c, const RtFrame& changed, const ReflectionInputs& in) {
    State& s = *state_;
    const ReflectionSettings& set = s.desc.settings;
    const auto scene = s.scene->view();
    if (!scene) return std::unexpected(scene.error());
    if (changed.number == 0) return fail(ErrorCode::invalid_value, "not the result of RtScene::update", "reflections.frame");
    const bool gap = changed.number > s.scene_frame + 1;  // changes were missed
    s.scene_frame = changed.number;
    ++s.frame;
    const bool even = s.frame % 2 == 0;
    const auto now = [&](const char* name) { return std::string(name) + (even ? "_a" : "_b"); };
    const auto before = [&](const char* name) { return std::string(name) + (even ? "_b" : "_a"); };

    gpu_refl::Refl& g = s.block;
    g.scene = *scene;
    g.gi = s.gi->lookup();
    const auto change = s.gi->light_change();
    const auto four = [](Vec3 v, float w) { return gpu_refl::float4{v.x, v.y, v.z, w}; };
    const gpu_refl::View view{in.view.clip_from_world, four(in.view.eye, 0), four(in.view.forward, in.view.near_plane), four(in.view.right, in.view.far_plane), four(in.view.up, 0)};
    g.previous = s.started ? g.view : view;
    g.previous.clip_from_world = in.view.previous_clip_from_world;
    const auto same = [](const auto& a, const auto& b) { return std::memcmp(&a, &b, sizeof a) == 0; };
    const bool rests = same(in.view.previous_clip_from_world, in.view.clip_from_world) && (!s.started || (same(g.view.eye, view.eye) && same(g.view.clip_from_world, view.clip_from_world)));
    g.view = view;
    g.previous_jitter = g.jitter;
    g.jitter = in.view.jitter;
    for (const auto& [out, texture] : {std::pair{&g.depth, in.surfaces.depth}, {&g.normal, in.surfaces.normal}, {&g.albedo, in.surfaces.albedo},
                                       {&g.surface, in.surfaces.surface}, {&g.motion, in.surfaces.motion},
                                       {&g.light_change, change ? change : in.surfaces.depth}, {&g.irradiance, s.gi->result()}}) {
        const auto d = s.device->texture_descriptor(texture);
        if (!d) return std::unexpected(d.error());
        *out = *d;
    }
    g.rays = *s.device->buffer_descriptor(s.rays), g.counters = *s.device->buffer_descriptor(s.counters), g.tiles = *s.device->buffer_descriptor(s.tiles);
    g.kinds = *s.device->buffer_descriptor(even ? s.kinds_a : s.kinds_b), g.old_kinds = *s.device->buffer_descriptor(even ? s.kinds_b : s.kinds_a);
    g.blurred = *s.device->buffer_descriptor(s.blurred), g.kernel = *s.device->buffer_descriptor(s.lobes), g.onward = *s.device->buffer_descriptor(s.onward);
    g.linear = *s.device->sampler_descriptor(s.linear);
    g.traced = s.read("traced"), g.traced_out = s.write("traced"), g.traced_ray = s.read("traced_ray"), g.traced_ray_out = s.write("traced_ray");
    g.traced_motion = s.read("traced_motion"), g.traced_motion_out = s.write("traced_motion");
    g.history = s.read(before("history")), g.history_out = s.write(now("history"));
    g.trend = s.read(before("trend")), g.trend_out = s.write(now("trend"));
    g.soft = s.read(before("soft")), g.soft_out = s.write(now("soft"));
    g.packed = s.read(now("packed")), g.old_packed = s.read(before("packed")), g.packed_out = s.write(now("packed"));
    g.result = s.read("result"), g.result_out = s.write("result");
    g.view_out = g.result_out;  // replaced by show()
    g.table = s.read("table"), g.table_out = s.write("table");
    g.size = {s.desc.width, s.desc.height};
    g.frame = s.frame;
    g.reset = changed.all_changed || in.cut || gap || !s.started ? 1 : 0;
    // The cells follow a change of the light over some frames. Where it changes all the time, no single change is waited for as long.
    // Glowing surfaces are lights as well when they are switched: from rest, or by more than half. One that only flickers is left to the
    // averages, which would get noisy if they stayed short for it.
    bool glows = false, relit = changed.distant_light_changed;
    for (const RtChange& e : changed.changes) {
        if (e.kind == RtChangeKind::light) relit = true;
        else if (e.strength > 0) glows = true, relit |= e.strength > (s.glow_rest > 8 ? 0.02f : 0.5f);
    }
    s.glow_rest = glows ? 0 : std::min(s.glow_rest + 1, 9);
    g.relit = relit && g.relit == 0 ? 16 : relit ? std::max(g.relit - 1, gpu_refl::kStillRelit) : g.relit > 0 ? g.relit - 1 : 0;
    if (g.reset != 0 || changed.distant_light_changed || !changed.changes.empty()) s.unsettled = 40;
    else if (s.unsettled > 0) --s.unsettled;
    g.moving = std::ranges::any_of(changed.changes, [](const RtChange& e) { return e.kind == RtChangeKind::moved || e.kind == RtChangeKind::deformed; }) ? 1 : 0;
    // Even with history disabled each estimate includes the current frame.
    g.max_history = std::clamp(std::isfinite(set.max_history) ? set.max_history : 1.0f, 1.0f, 60000.0f);
    g.resolve_samples = set.fewer_rays ? std::min(set.resolve_samples, 4u) : set.resolve_samples, g.probe_samples = set.probe_samples, g.bounces = set.bounces;
    const bool irradiance = s.gi->settings().temporal && s.gi->settings().max_history > 0;
    g.flags = (set.shadow_rays ? 1u : 0u) | (set.fewer_rays ? 2u : 0u) | (set.resolve ? 4u : 0u) | (set.temporal ? 8u : 0u) | (set.filter ? 16u : 0u) | (set.probes ? 32u : 0u) |
              (set.virtual_motion ? 64u : 0u) | (set.cache_jitter ? 128u : 0u) | (set.emissive_rays ? 256u : 0u) |
              (rests ? 512u : 0u) | (s.unsettled > 0 ? 1024u : 0u) | (change ? 2048u : 0u) | (irradiance ? 4096u : 0u);
    // Quantise once on the CPU. An unchanged flags word is the full range.
    if (set.detail < 1)
        g.flags |= static_cast<std::uint32_t>((1 - std::clamp(set.detail, 0.0f, 1.0f)) * 255 + 0.5f) << 16;

    const auto texture = [&](const std::string& name) { return s.textures.at(name).get(); };
    if (!s.started) {
        for (const auto& [name, t] : s.textures) c.barrier(t, Use::none, name == "table" ? Use::compute_write : Use::compute_read);
        s.bind(c, tabulate);
        c.dispatch(8, 8);
        s.bind(c, weigh);
        c.dispatch(1);
        c.barrier(Use::compute_write, Use::compute_read);
        c.barrier(texture("table"), Use::compute_write, Use::compute_read);
        s.started = true;
    }
    const std::uint32_t groups_x = (s.desc.width + 7) / 8, groups_y = (s.desc.height + 7) / 8;
    {
        const auto pass = c.pass("refl.classify");
        c.barrier(texture(now("packed")), Use::compute_read, Use::compute_write);
        s.bind(c, begin);
        c.dispatch(1);
        c.barrier(Use::compute_write, kShared);
        s.bind(c, classify);
        c.dispatch(groups_x, groups_y);
        c.barrier(Use::compute_write, kShared);
        s.bind(c, finish);
        c.dispatch(1);
        c.barrier(Use::compute_write, kShared);
        c.barrier(texture(now("packed")), Use::compute_write, Use::compute_read);
    }
    if (set.stages > 1) {
        const auto pass = c.pass("refl.trace");
        for (const char* t : {"traced", "traced_ray", "traced_motion"}) c.barrier(texture(t), Use::compute_read, Use::compute_write);
        s.bind(c, trace);
        c.dispatch_indirect(s.counters, gpu_refl::kArgs);
        c.barrier(Use::compute_write, kShared);
        s.bind(c, go_on);  // writes other pixels of `traced` than the pass before
        c.dispatch_indirect(s.counters, gpu_refl::kOnwardArgs);
        for (const char* t : {"traced", "traced_ray", "traced_motion"}) c.barrier(texture(t), Use::compute_write, Use::compute_read);
        c.barrier(Use::compute_write, kShared);  // also for the cells that the rays touched
    }
    // Each pixel belongs to one of the two kinds of tiles' passes, so both may write the same images.
    const auto tiles = [&](const char* name, KernelId kernel, std::uint32_t arguments, std::initializer_list<std::string> outputs) {
        const auto pass = c.pass(name);
        for (const std::string& t : outputs) c.barrier(texture(t), Use::compute_read, Use::compute_write);
        s.bind(c, kernel);
        c.dispatch_indirect(s.counters, arguments);
        for (const std::string& t : outputs) c.barrier(texture(t), Use::compute_write, Use::compute_read);
    };
    const auto history = now("history"), trend = now("trend");
    if (set.stages > 2) {
        const auto pass = c.pass("refl.blur");
        s.bind(c, blur);
        c.dispatch(s.probes);
        c.barrier(Use::compute_write, kShared);
    }
    if (set.stages > 3) {
        tiles("refl.soft", soft, gpu_refl::kSoftTileArgs, {now("soft"), history, "result"});
        tiles("refl.rough", rough, gpu_refl::kRoughTileArgs, {history, trend, "result"});
    }
    if (set.stages > 4) tiles("refl.gather", gather, gpu_refl::kRayTileArgs, {history, trend});
    g.history = s.read(history), g.trend = s.read(trend), g.soft = s.read(now("soft"));
    if (set.stages > 5) tiles("refl.filter", filter, gpu_refl::kRayTileArgs, {"result"});
    return {};
}

Result<void> Reflections::show(rhi::CommandList& c, ReflectionImage image, float scale, rhi::TextureHandle target) {
    State& s = *state_;
    const auto out = s.device->storage_descriptor(target);
    if (!out) return std::unexpected(out.error());
    s.block.view_out = *out;
    s.block.shown = static_cast<std::uint32_t>(image);
    s.block.scale = scale;
    const auto pass = c.pass("refl.view");
    s.bind(c, view);
    c.dispatch((s.desc.width + 7) / 8, (s.desc.height + 7) / 8);
    return {};
}

void Reflections::copy_stats(rhi::CommandList& c) {
    c.barrier(Use::compute_write, Use::copy_read);
    c.copy_buffer(state_->counters, 0, state_->stats, 0, gpu_refl::kCounters * 4);
}
Result<ReflectionStats> Reflections::read_stats() const {
    const auto bytes = state_->device->map(state_->stats);
    if (!bytes) return std::unexpected(bytes.error());
    std::array<std::uint32_t, gpu_refl::kCounters> v{};
    std::memcpy(v.data(), bytes->data(), sizeof v);
    return ReflectionStats{.rays = v[0], .second_rays = v[8], .shadow_rays = v[9], .dark_hits = v[10]};
}

}  // namespace aether::radiance
