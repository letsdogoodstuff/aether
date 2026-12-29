#include "aether/radiance/realtime.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <format>
#include <map>
#include <string>
#include <utility>

#include "gpu_types.h"
#include "moves.h"
#include "unrest.h"

namespace aether::radiance {
namespace {

using rhi::Use;
using Buffer = rhi::Owned<rhi::BufferHandle>;
using Texture = rhi::Owned<rhi::TextureHandle>;
using Pipeline = rhi::Owned<rhi::PipelineHandle>;

constexpr Use kShared = Use::compute_read | Use::compute_write | Use::indirect_args;

constexpr std::uint32_t kRelitFrames = 24;  // how long after a switch the image's history may be cut short. See unrest.h: under a sun that turns
                                            // or a lamp that flickers, short averages make the image three times as restless
constexpr std::uint32_t kRelitRun = 16;     // so many frames of one light's changes share an entry of Gi::relits
constexpr std::uint32_t kRelitMemory = 32;  // so many frames an entry stays. Cells the image needs are lit more often than that
constexpr std::uint32_t kMaxGlows = 0xFFFE;   // as in gi.slang: materials whose emission before a switch is remembered
constexpr float kEverywhere = 1e30f;
constexpr std::uint64_t kSun = ~std::uint64_t{0};  // all distant lights share an entry

struct Kernel {
    const char* file;
    const char* entry;
    bool traces = false;
    bool wet = false;  // what it does depends on water: there is a second program, `file` + "_wet", for scenes that have some
};
enum KernelId : std::size_t {
    place_begin, place, refine_8, refine_4, place_finish, guide, trace, trace_switched, resolve, resolve_switched, filter, aim, project, tabulate, change_remember, change_agree, manage_begin, manage_scan, manage_divide,
    manage_choose, manage_finish, light_direct, light_bounce, integrate, integrate_switched, temporal, view, kernel_count,
};
constexpr std::array<Kernel, kernel_count> kKernels{{
    {"gi_probes_place", "begin"}, {"gi_probes_place", "place", false, true}, {"gi_probes_place", "refine_8", false, true}, {"gi_probes_place", "refine_4", false, true},
    {"gi_probes_place", "finish"}, {"gi_probes_guide", "guide"}, {"gi_probes_trace", "trace", true, true}, {"gi_probes_trace", "trace_switched", true, true},
    {"gi_probes_resolve", "resolve"}, {"gi_probes_resolve", "resolve_switched"},
    {"gi_probes_filter", "filter", false, true}, {"gi_probes_aim", "aim", true, true}, {"gi_probes_filter", "project", false, true}, {"gi_probes_filter", "tabulate"}, {"gi_probes_change", "remember"}, {"gi_probes_change", "agree"}, {"gi_cache_manage", "begin"}, {"gi_cache_manage", "scan"},
    {"gi_cache_manage", "divide"}, {"gi_cache_manage", "choose"}, {"gi_cache_manage", "finish"}, {"gi_cache_light", "direct", true, true},
    {"gi_cache_light", "bounce", true, true}, {"gi_integrate", "integrate", true, true}, {"gi_integrate", "integrate_switched", true, true}, {"gi_temporal", "accumulate"}, {"gi_view", "show"},
}};

}  // namespace

std::string_view to_string(GiImage image) {
    constexpr std::array<std::string_view, static_cast<std::size_t>(GiImage::count)> names{
        "none", "result", "gathered", "history_length", "depth", "normal", "albedo", "probe_radiance", "probe_filtered", "probe_distance", "probe_rays",
        "probe_places", "cache_light", "cache_cells", "cache_updates", "cache_levels", "change"};
    return names[static_cast<std::size_t>(image)];
}

struct RealtimeGi::State {
    rhi::Device* device = nullptr;
    GiDesc desc;
    struct Program {
        Pipeline pipeline;
        rhi::Descriptor table{};
    };
    // Both are made at once, so that water which appears while the game runs stalls nothing.
    std::array<Program, kernel_count> dry, wet;
    std::map<std::string, Buffer> buffers;
    std::map<std::string, std::uint64_t> sizes;
    std::map<std::string, Texture> textures;
    std::uint32_t frame = 0;
    std::uint64_t scene_frame = 0;  // of the latest RtFrame
    bool cleared = false;
    gpu::Gi block{};
    const RtScene* scene = nullptr;

    rhi::Descriptor buffer(const std::string& name) const { return *device->buffer_descriptor(buffers.at(name)); }
    rhi::Descriptor read(const std::string& name) const { return *device->texture_descriptor(textures.at(name)); }
    rhi::Descriptor write(const std::string& name) const { return *device->storage_descriptor(textures.at(name)); }

    void bind(rhi::CommandList& c, KernelId kernel) {
        const Program& p = (kKernels[kernel].wet && (block.scene.flags & kRtHasWater) != 0 ? wet : dry)[kernel];
        c.bind_pipeline(p.pipeline);
        block.scene.table = p.table;
        c.bind_block(0, block);
    }
    void bind(rhi::CommandList& c, KernelId kernel, const gpu::Manage& manage) {
        c.bind_pipeline(dry[kernel].pipeline);
        c.bind_block(0, manage);
    }
    // Lights and glowing materials that changed lately, for the cells they reach.
    struct Relit {
        std::uint64_t id;
        bool glows;
        gpu::Relit gpu;
    };
    std::vector<Relit> relits;
    Unrest unrest;
    Moves moves;
    std::uint32_t switched = 0;  // the last frame with a switch
    bool noted = false;          // the last frame wrote how far the light has changed
    bool remembers = false;      // `glows` holds the sky and all emission as they are
    void note(const RtFrame& changed, bool unknown);
    void sweep(const RtFrame& changed, bool unknown);
    static void sync(rhi::CommandList& c) { c.barrier(Use::compute_write, kShared); }
};

void RealtimeGi::State::sweep(const RtFrame& changed, bool unknown) {
    static_assert(Moves::kMost == gpu::kMaxSwept);
    moves.begin(frame);
    if (unknown) moves.lose(frame);
    else
        for (const RtChange& e : changed.changes)
            if (const Moves::Box box{{e.min.x, e.min.y, e.min.z}, {e.max.x, e.max.y, e.max.z}}; e.kind == RtChangeKind::material) moves.fade(e.slot, box, frame, e.opacity_before, e.opacity_after);
            else if (e.kind != RtChangeKind::light) moves.stir(e.slot, box, frame, e.kind == RtChangeKind::moved);
    block.unswept = moves.forgotten();
    block.swept_count = static_cast<std::uint32_t>(moves.sweeps().size());
    std::ranges::transform(moves.sweeps(), block.swept.begin(), [](const Moves::Sweep& s) { return gpu::Swept{s.box.low, s.reach, s.box.high, s.last}; });
}

void RealtimeGi::State::note(const RtFrame& changed, bool unknown) {
    std::erase_if(relits, [&](const Relit& r) {
        if (frame - r.gpu.last < kRelitMemory) return false;
        block.relit = std::max(block.relit, r.gpu.last);
        return true;
    });
    const auto within = [](const gpu::float4& a, const gpu::float4& b) {  // around b, and covering a as well
        return gpu::float4{b[0], b[1], b[2], std::min(std::max(b[3], a[3] + std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2])), kEverywhere)};
    };
    const auto add = [&](std::uint64_t id, bool glows, const gpu::float4& place, float strength, float moved) {
        if (strength <= 0 && moved <= 0) return;
        strength = std::min(strength, 1.0f);
        // What glows and is only carried has not been switched.
        if ((!glows || strength > 0) && unrest.stir(glows ? Unrest::Kind::glow : id == kSun ? Unrest::Kind::sun : Unrest::Kind::light, id, strength, frame)) switched = frame;
        for (Relit& r : relits)
            if (r.id == id && r.glows == glows && frame - r.gpu.first < kRelitRun) {
                r.gpu = {within(r.gpu.place, place), std::max(r.gpu.strength, strength), std::max(r.gpu.moved, moved), r.gpu.first, frame};
                return;
            }
        relits.push_back({id, glows, {place, strength, moved, frame, frame}});
    };
    if (unrest.settle(frame)) switched = frame;
    if (unknown) {
        relits.clear();
        unrest.clear();
        block.relit = block.sky_changed = switched = frame;
    } else {
        if (changed.sky_strength > 0) {
            if (unrest.stir(Unrest::Kind::sky, 0, std::min(changed.sky_strength, 1.0f), frame)) switched = frame;
            block.sky_changed = frame;
        }
        // Turning moves the edges of shadows and cones: by a hundredth of a radian, some percent of a cell's light change.
        if (changed.distant_light_changed) add(kSun, false, {0, 0, 0, kEverywhere}, changed.sun_strength + 10 * changed.sun_turned, 0);
        const auto place = [](const RtChange& e) {
            const float reach = (e.max.x - e.min.x) / 2;
            return gpu::float4{(e.min.x + e.max.x) / 2, (e.min.y + e.max.y) / 2, (e.min.z + e.max.z) / 2, reach > 0 ? reach : kEverywhere};
        };
        for (std::size_t i = 0; i < changed.changes.size(); ++i) {
            const RtChange& e = changed.changes[i];
            if (e.kind != RtChangeKind::light) {  // of what glows: one entry for all that change their light, and one for each that is carried
                add(0, true, {0, 0, 0, kEverywhere}, e.strength, 0);
                if (e.glow_moved > 0) add(e.id, true, {(e.min.x + e.max.x) / 2, (e.min.y + e.max.y) / 2, (e.min.z + e.max.z) / 2, kEverywhere}, 0, e.glow_moved);
                continue;
            }
            gpu::float4 at = place(e);
            float moved = 0;
            if (i + 1 < changed.changes.size() && changed.changes[i + 1].kind == RtChangeKind::light && changed.changes[i + 1].id == e.id) {
                const gpu::float4 next = place(changed.changes[++i]);
                moved = std::hypot(at[0] - next[0], at[1] - next[1], at[2] - next[2]);
                at = within(at, next);
            }
            add(e.id, false, at, e.strength + 4 * e.turned, moved);
        }
    }
    // Too many: the two oldest of a kind become one that covers both.
    while (relits.size() > gpu::kMaxRelit) {
        const bool glows = std::ranges::count_if(relits, &Relit::glows) > static_cast<std::ptrdiff_t>(gpu::kMaxRelit / 2);
        const auto one = std::ranges::find(relits, glows, &Relit::glows), other = std::ranges::find(one + 1, relits.end(), glows, &Relit::glows);
        const gpu::Relit a = one->gpu, b = other->gpu;
        other->gpu = {within(a.place, b.place), std::max(a.strength, b.strength), std::max(a.moved, b.moved), std::min(a.first, b.first), std::max(a.last, b.last)};
        other->id = other->id == one->id ? one->id : ~std::uint64_t{1};
        relits.erase(one);
    }
    std::ranges::stable_partition(relits, [](const Relit& r) { return !r.glows; });
    block.relit_emitters = static_cast<std::uint32_t>(std::ranges::count_if(relits, &Relit::glows));
    block.relit_lights = static_cast<std::uint32_t>(relits.size()) - block.relit_emitters;
    for (std::size_t i = 0; i < relits.size(); ++i) block.relits[i] = relits[i].gpu;
}

RealtimeGi::RealtimeGi(std::unique_ptr<State> state) : state_(std::move(state)) {}
RealtimeGi::RealtimeGi(RealtimeGi&&) noexcept = default;
RealtimeGi& RealtimeGi::operator=(RealtimeGi&&) noexcept = default;
RealtimeGi::~RealtimeGi() = default;

const GiSettings& RealtimeGi::settings() const { return state_->desc.settings; }
GiSettings& RealtimeGi::settings() { return state_->desc.settings; }
rhi::TextureHandle RealtimeGi::result() const { return state_->textures.at(state_->frame % 2 == 0 ? "history_a" : "history_b"); }
rhi::TextureHandle RealtimeGi::light_change() const {
    if (!state_->noted) return {};
    return state_->textures.at(state_->frame % 2 == 0 ? "change_a" : "change_b");
}

Result<RealtimeGi> RealtimeGi::create(rhi::Device& device, const RtScene& scene, const GiDesc& desc) {
    const auto bad = [](std::string message, std::string path) { return fail(ErrorCode::invalid_value, std::move(message), std::move(path)); };
    if (desc.width == 0 || desc.height == 0) return bad("the image has no size", "gi.width");
    const auto spacing = desc.settings.probe_spacing;
    if (spacing != gpu::kSpacing && spacing != gpu::kWideSpacing) return bad("must be 16 or 24 pixels", "gi.settings.probe_spacing");
    if (!desc.load) return bad("no source of shader programs", "gi.load");
    if (!std::has_single_bit(desc.settings.cache_cells) || desc.settings.cache_cells < 1024 || desc.settings.cache_cells > 1u << 20)
        return bad("must be a power of two from 1024 to 1048576", "gi.settings.cache_cells");
    auto s = std::make_unique<State>();
    s->device = &device;
    s->desc = desc;
    s->scene = &scene;

    std::map<std::string, rhi::ShaderProgram, std::less<>> programs;
    for (const bool wet : {false, true})
        for (std::size_t i = 0; i < kernel_count; ++i) {
            const Kernel& k = kKernels[i];
            if (wet && !k.wet) continue;
            const std::string file = std::string(k.file) + (wet ? "_wet" : "");
            if (!programs.contains(file)) {
                auto program = desc.load(file);
                if (!program) return std::unexpected(program.error());
                if (auto checked = gpu::check_layout(*program); !checked) return std::unexpected(checked.error());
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

    const auto [across, down] = gpu::probe_grid(desc.width, desc.height, spacing);
    const std::uint64_t cells = desc.settings.cache_cells, tiles = std::uint64_t{across} * down, probes = tiles + desc.settings.max_adaptive_probes;
    s->block.grid = {across, down};
    s->block.spacing = spacing;
    s->block.inverse_spacing = 1.0f / static_cast<float>(spacing);
    const std::initializer_list<std::pair<const char*, std::uint64_t>> buffers{
        {"tags", cells * 4}, {"keys", cells * 8}, {"touched", cells * 4}, {"updated", cells * 4}, {"points", cells * 32}, {"light", cells * 8}, {"cells", cells * 64}, {"links", cells * 256}, {"lots", cells * 8},
        {"counters", gpu::kCacheCounters * 4}, {"waiting", cells * 8}, {"chosen", std::uint64_t{desc.settings.lit_cells} * 4},
        {"probes_a", probes * 32}, {"probes_b", probes * 32}, {"tiles", tiles * gpu::kTileWords * 4}, {"probe_counters", gpu::kProbeCounters * 4},
        {"rays", probes * gpu::kRays * 4}, {"hits", probes * gpu::kRays * 16}, {"radiance", probes * gpu::kRays * 8},
        {"filtered_a", probes * gpu::kRays * 8}, {"filtered_b", probes * gpu::kRays * 8}, {"harmonics", probes * 64}, {"aimed", probes * gpu::kAimed * 16}, {"aiming", probes * 4}, {"texel_basis", gpu::kRays * 36},
        {"held", cells * 8}, {"glows", (kMaxGlows + 2 * gpu::kRays) * 4}, {"gaps", probes * 4}, {"agreed", probes * 4}};
    for (const auto& [name, size] : buffers) {
        auto b = device.create_buffer({.size = size, .category = rhi::MemoryCategory::radiance, .label = std::string("gi ") + name});
        if (!b) return std::unexpected(b.error());
        s->buffers.emplace(name, std::move(*b));
        s->sizes.emplace(name, size);
    }
    auto stats = device.create_buffer({.size = (gpu::kCacheCounters + gpu::kProbeCounters) * 4, .memory = rhi::MemoryType::readback, .category = rhi::MemoryCategory::radiance, .label = "gi stats"});
    if (!stats) return std::unexpected(stats.error());
    s->buffers.emplace("stats", std::move(*stats));

    using rhi::Format;
    const std::initializer_list<std::pair<const char*, Format>> textures{{"gathered", Format::rgba16_float}, {"change_a", Format::r16_float}, {"change_b", Format::r16_float}, {"history_a", Format::rgba16_float}, {"history_b", Format::rgba16_float},
        {"trend_a", Format::rg16_float}, {"trend_b", Format::rg16_float}, {"surface_a", Format::rg32_uint}, {"surface_b", Format::rg32_uint}};
    for (const auto& [name, format] : textures) {
        auto t = device.create_texture({.format = format, .width = desc.width, .height = desc.height, .usage = rhi::TextureUsage::sampled | rhi::TextureUsage::storage,
            .category = rhi::MemoryCategory::radiance, .label = std::string("gi ") + name});
        if (!t) return std::unexpected(t.error());
        s->textures.emplace(name, std::move(*t));
    }
    return RealtimeGi(std::move(s));
}

Result<void> RealtimeGi::record(rhi::CommandList& c, const RtFrame& changed, const GiInputs& in) {
    State& s = *state_;
    const GiSettings& set = s.desc.settings;
    if (set.probe_spacing != s.block.spacing) return fail(ErrorCode::invalid_value, "changing spacing requires a new probe grid", "gi.settings.probe_spacing");
    const auto scene = s.scene->view();
    if (!scene) return std::unexpected(scene.error());
    if (changed.number == 0) return fail(ErrorCode::invalid_value, "not the result of RtScene::update", "gi.frame");
    const bool reset = changed.all_changed || !s.cleared;
    const bool gap = changed.number > s.scene_frame + 1;  // changes were missed
    s.scene_frame = changed.number;
    if (reset) {  // with the same random numbers each time, so that a capture can be repeated
        s.frame = set.first_frame, s.switched = 0;
        s.block.relit = s.block.sky_changed = 0;
        s.relits.clear();
        s.unrest.clear();
        s.moves.clear();
    }
    ++s.frame;
    const bool even = s.frame % 2 == 0;
    const auto now = [&](const char* name) { return std::string(name) + (even ? "_a" : "_b"); };
    const auto before = [&](const char* name) { return std::string(name) + (even ? "_b" : "_a"); };

    gpu::Gi& g = s.block;
    g.scene = *scene;
    g.cache = {s.buffer("tags"), s.buffer("keys"), s.buffer("touched"), s.buffer("updated"), s.buffer("points"), s.buffer("light"), s.buffer("counters"), s.buffer("cells"), s.buffer("links"), s.buffer("lots"),
               {in.view.eye.x, in.view.eye.y, in.view.eye.z, set.cell_size}, set.level_distance, set.cache_cells / gpu::kSlots - 1, s.frame, 0};
    const auto four = [](Vec3 v, float w) { return gpu::float4{v.x, v.y, v.z, w}; };
    g.view = {in.view.clip_from_world, in.view.previous_clip_from_world, four(in.view.eye, 0), four(in.view.forward, in.view.near_plane),
              four(in.view.right, in.view.far_plane), four(in.view.up, 0), {s.desc.width, s.desc.height}, in.view.jitter};
    for (const auto& [out, texture] : {std::pair{&g.depth, in.surfaces.depth}, {&g.normal, in.surfaces.normal}, {&g.albedo, in.surfaces.albedo},
                                       {&g.surface, in.surfaces.surface}, {&g.motion, in.surfaces.motion}}) {
        const auto d = s.device->texture_descriptor(texture);
        if (!d) return std::unexpected(d.error());
        *out = *d;
    }
    g.waiting = s.buffer("waiting"), g.chosen = s.buffer("chosen");
    g.probes = s.buffer(now("probes")), g.previous_probes = s.buffer(before("probes"));
    g.tiles = s.buffer("tiles"), g.probe_counters = s.buffer("probe_counters"), g.rays = s.buffer("rays"), g.hits = s.buffer("hits");
    g.radiance = s.buffer("radiance"), g.filtered = s.buffer(now("filtered")), g.previous_radiance = s.buffer(before("filtered")), g.harmonics = s.buffer("harmonics"), g.aimed = s.buffer("aimed"), g.aiming = s.buffer("aiming"), g.texel_basis = s.buffer("texel_basis");
    g.held = s.buffer("held"), g.glows = s.buffer("glows"), g.gaps = s.buffer("gaps"), g.agreed = s.buffer("agreed"), g.change = s.read(now("change")), g.change_out = s.write(now("change")), g.old_change = s.read(before("change"));
    g.gathered = s.read("gathered"), g.gathered_out = s.write("gathered");
    g.history = s.read(before("history")), g.history_out = s.write(now("history"));
    g.trend = s.read(before("trend")), g.trend_out = s.write(now("trend"));
    g.old_surface = s.read(before("surface")), g.surface_out = s.write(now("surface"));
    g.view_out = g.gathered_out;  // replaced by show()
    g.frame = s.frame;
    g.reset = reset || in.cut || gap ? 1 : 0;
    s.note(changed, reset || gap);
    s.sweep(changed, reset || gap);
    g.switched = s.switched;
    const bool recent = s.switched != 0 && s.frame - s.switched < kRelitFrames;
    const std::uint32_t materials = std::min(std::max(g.glow_count, changed.stats.materials), kMaxGlows);  // slots of materials that went are used again
    if (recent || materials != g.glow_count || !changed.changes.empty() || changed.distant_light_changed) s.remembers = false;
    g.glow_count = materials;
    g.previous_offset = gpu::probe_offset(s.frame - 1, g.spacing), g.offset = gpu::probe_offset(s.frame, g.spacing);
    const bool aims = set.aim_at_emitters && g.scene.emissive_count > 0;
    const bool noted = std::exchange(s.noted, recent) && g.reset == 0;
    g.max_adaptive = set.max_adaptive_probes, g.bounce_rays = set.bounce_rays, g.max_history = set.max_history;
    g.flags = (set.guide_by_light ? 1u : 0u) | (set.filter ? 2u : 0u) | (set.jitter ? 4u : 0u) | (set.temporal ? 16u : 0u) | (recent ? 32u : 0u) | (aims ? 64u : 0u) | (noted ? 128u : 0u);

    const auto texture = [&](const std::string& name) { return s.textures.at(name).get(); };
    const auto probe_args = s.buffers.at("probe_counters").get(), cache_args = s.buffers.at("counters").get();
    const std::uint32_t groups_x = (s.desc.width + 7) / 8, groups_y = (s.desc.height + 7) / 8;

    if (reset) {
        const auto pass = c.pass("gi.clear");
        c.barrier(kShared, Use::copy_write);
        for (const char* name : {"tags", "touched", "updated", "light", "lots", "counters", "probe_counters", "probes_a", "probes_b"})
            c.fill_buffer(s.buffers.at(name), 0, s.sizes.at(name), 0);
        c.barrier(Use::copy_write, kShared);
        s.bind(c, tabulate);
        c.dispatch(1);
        State::sync(c);
        if (!s.cleared)
            for (const char* name : {"history_a", "history_b", "trend_a", "trend_b", "surface_a", "surface_b", "gathered", "change_a", "change_b"}) c.barrier(texture(name), Use::none, Use::compute_read);
        s.cleared = true;
    }
    // The sky as it is; and while no light has changed lately, that and what glows as it will have been before the next switch.
    if (g.reset != 0 || !s.remembers) {
        s.remembers = !recent;
        const auto pass = c.pass("gi.remember");
        s.bind(c, change_remember);
        c.dispatch(recent && g.reset == 0 ? 1 : 1 + (g.glow_count + 63) / 64);
        State::sync(c);
    }
    {
        const auto pass = c.pass("gi.place");
        s.bind(c, place_begin);
        c.dispatch(1);
        State::sync(c);  // `place` counts the probes that aim: a reset that comes late would give their places in the list away twice
        s.bind(c, place);
        c.dispatch((g.grid[0] + 7) / 8, (g.grid[1] + 7) / 8);
        State::sync(c);
        s.bind(c, refine_8);
        c.dispatch((s.desc.width + 63) / 64, (s.desc.height + 63) / 64);  // include a last, partial sample step
        State::sync(c);
        s.bind(c, refine_4);
        c.dispatch((s.desc.width + 31) / 32, (s.desc.height + 31) / 32);
        State::sync(c);
        s.bind(c, place_finish);
        c.dispatch(1);
        State::sync(c);
    }
    const auto per_probe = [&](const char* name, KernelId kernel) {
        const auto pass = c.pass(name);
        s.bind(c, kernel);
        c.dispatch_indirect(probe_args, gpu::kProbeArgs);
        State::sync(c);
    };
    per_probe("gi.guide", guide);
    per_probe("gi.trace", recent ? trace_switched : trace);
    {
        const auto pass = c.pass("gi.cache.manage");
        const gpu::Manage m{g.cache, g.waiting, g.chosen, set.lit_cells, set.keep_frames, set.active_frames, 0};
        s.bind(c, manage_begin, m);
        c.dispatch(1);
        State::sync(c);
        s.bind(c, manage_scan, m);
        c.dispatch(set.cache_cells / 64);
        State::sync(c);
        s.bind(c, manage_divide, m);
        c.dispatch(1);
        State::sync(c);
        s.bind(c, manage_choose, m);
        c.dispatch_indirect(cache_args, gpu::kListArgs);
        State::sync(c);
        s.bind(c, manage_finish, m);
        c.dispatch(1);
        State::sync(c);
    }
    for (const auto& [name, kernel] : {std::pair{"gi.cache.direct", light_direct}, {"gi.cache.bounce", light_bounce}}) {
        const auto pass = c.pass(name);
        s.bind(c, kernel);
        c.dispatch_indirect(cache_args, gpu::kLightArgs);
        State::sync(c);
    }
    per_probe("gi.resolve", recent ? resolve_switched : resolve);
    per_probe("gi.filter", filter);
    if (aims) {
        const auto pass = c.pass("gi.aim");
        s.bind(c, aim);
        c.dispatch_indirect(probe_args, gpu::kProbeAimArgs);
        State::sync(c);
    }
    {
        const auto pass = c.pass("gi.project");
        s.bind(c, project);
        c.dispatch((g.grid[0] * g.grid[1] + set.max_adaptive_probes + 63) / 64);
        State::sync(c);
    }
    if (recent) {
        const auto pass = c.pass("gi.change");
        s.bind(c, change_agree);
        c.dispatch((g.grid[0] * g.grid[1] + set.max_adaptive_probes + 63) / 64);
        State::sync(c);
    }
    const auto full = [&](const char* name, KernelId kernel, std::initializer_list<std::string> outputs) {
        const auto pass = c.pass(name);
        for (const std::string& t : outputs) c.barrier(texture(t), Use::compute_read, Use::compute_write);
        s.bind(c, kernel);
        c.dispatch(groups_x, groups_y);
        for (const std::string& t : outputs) c.barrier(texture(t), Use::compute_write, Use::compute_read);
    };
    if (recent) full("gi.integrate", integrate_switched, {"gathered", now("change")});
    else full("gi.integrate", integrate, {"gathered"});
    State::sync(c);  // it requests cells, which lookups and the next frame read
    full("gi.temporal", temporal, {now("history"), now("trend"), now("surface")});
    g.history = s.read(now("history"));
    return {};
}

std::uint32_t RealtimeGi::probe_count() const { return state_->block.grid[0] * state_->block.grid[1] + state_->desc.settings.max_adaptive_probes; }

GiLookupView RealtimeGi::lookup() const {
    struct Lookup {  // GiLookup in gi_lookup.slang
        gpu::Cache cache;
        rhi::Descriptor probes, tiles, filtered;
        std::uint32_t spacing;
        float inverse_spacing;
        gpu::uint2 grid{}, offset{};
    };
    const gpu::Gi& g = state_->block;
    static_assert(sizeof(Lookup) == sizeof(GiLookupView));
    return std::bit_cast<GiLookupView>(Lookup{g.cache, g.probes, g.tiles, g.filtered, g.spacing, g.inverse_spacing, g.grid, g.offset});
}

Result<void> RealtimeGi::show(rhi::CommandList& c, GiImage image, float scale, rhi::TextureHandle target) {
    State& s = *state_;
    const auto out = s.device->storage_descriptor(target);
    if (!out) return std::unexpected(out.error());
    s.block.view_out = *out;
    s.block.shown = static_cast<std::uint32_t>(image);
    s.block.scale = scale;
    const auto pass = c.pass("gi.view");
    s.bind(c, view);
    c.dispatch((s.desc.width + 7) / 8, (s.desc.height + 7) / 8);
    return {};
}

void RealtimeGi::copy_stats(rhi::CommandList& c) {
    State& s = *state_;
    c.barrier(Use::compute_write, Use::copy_read);
    c.copy_buffer(s.buffers.at("counters"), 0, s.buffers.at("stats"), 0, gpu::kCacheCounters * 4);
    c.copy_buffer(s.buffers.at("probe_counters"), 0, s.buffers.at("stats"), gpu::kCacheCounters * 4, gpu::kProbeCounters * 4);
}
Result<GiStats> RealtimeGi::read_stats() const {
    const auto bytes = state_->device->map(state_->buffers.at("stats"));
    if (!bytes) return std::unexpected(bytes.error());
    std::array<std::uint32_t, gpu::kCacheCounters + gpu::kProbeCounters> v{};
    std::memcpy(v.data(), bytes->data(), sizeof v);
    const auto* p = v.data() + gpu::kCacheCounters;
    return GiStats{.probes = p[8], .adaptive_wanted = p[1] + p[2], .probes_aiming = p[11], .cells = v[1], .cells_waiting = v[2], .cells_lit = v[3], .cells_split = v[5], .cells_evicted = v[4], .cells_refused = v[0], .rays_unlit = p[12]};
}

}  // namespace aether::radiance
