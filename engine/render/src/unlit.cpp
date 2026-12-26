#include "unlit.h"

#include <algorithm>

#include "aether/shader/package.h"
#include "glass_order.h"
#include "vec.h"
#include "view.h"

namespace aether::render {

using namespace rhi;

namespace {
// Kinds of draws. Opaque ones: both sides, front faces, front faces of a mirrored mesh. Backdrops: both sides, for who would put one there not
// to see it. Panes: back faces, then front faces, of a mesh and of a mirrored one.
constexpr std::uint32_t kBackdrop = 3, kPanes = 4;
constexpr std::uint32_t kPatience = 300;  // pictures without any, until the memory goes: about five seconds

bool mirrored(const Mat4& t) { return dot(cross(column(t, 0), column(t, 1)), column(t, 2)) < 0; }
std::uint32_t sides(const RenderScene& s, const RenderInstance& i) { return s.materials[i.material].double_sided ? 0 : mirrored(i.transform) ? 2 : 1; }
}  // namespace

void Unlit::find(const RenderScene& scene) {
    solid_.clear(), panes_.clear(), backdrops_.clear();
    for (std::uint32_t n = 0; n < scene.instances.size(); ++n) {
        const RenderInstance& i = scene.instances[n];
        if (!i.camera_visible || !draws(scene, i)) continue;
        const SurfaceMaterial& m = scene.materials[i.material];
        (i.backdrop ? backdrops_ : m.see_through() && m.alpha_cutoff < 0 ? panes_ : solid_).push_back(n);
    }
    const auto size = [&](std::uint32_t n) { return length(scene.instances[n].bounds.max - scene.instances[n].bounds.min); };
    std::ranges::stable_sort(backdrops_, std::greater{}, size);
}

Unlit::InView Unlit::in_view(const RenderScene& scene, const Frustum& frustum, Vec3 eye, std::vector<std::uint32_t>& numbers, const std::function<std::uint32_t(std::uint64_t mesh)>& first_index) const {
    InView out;
    const auto add = [&](std::vector<Draw>& to, std::uint32_t n, std::uint32_t kind) {
        const RenderInstance& i = scene.instances[n];
        const MeshPart& p = scene.meshes[i.mesh]->data().parts[i.part];
        const std::uint32_t first = first_index(scene.meshes[i.mesh]->id()) + p.first_index;
        // Neighbours in the list with the same part of a mesh are one draw. Those that have an order keep it.
        if (!to.empty() && to.back().first_index == first && to.back().kind == kind && kind < kPanes) ++to.back().count;
        else to.push_back({first, p.index_count, static_cast<std::uint32_t>(numbers.size()), 1, kind});
        numbers.push_back(n);
    };
    for (const std::uint32_t kind : {0u, 1u, 2u})
        for (const std::uint32_t n : solid_)
            if (sides(scene, scene.instances[n]) == kind && frustum.touches(scene.instances[n].bounds)) add(out.solid, n, kind);
    for (const std::uint32_t n : backdrops_) add(out.solid, n, kBackdrop);
    std::vector<std::uint32_t> seen;
    std::vector<Bounds> around;
    for (const std::uint32_t n : panes_)
        if (frustum.touches(scene.instances[n].bounds)) seen.push_back(n), around.push_back(scene.instances[n].bounds);
    for (const std::uint32_t at : far_to_near(around, eye)) {
        const RenderInstance& i = scene.instances[seen[at]];
        const std::uint32_t turned = mirrored(i.transform) ? 2 : 0;
        if (scene.materials[i.material].double_sided) add(out.panes, seen[at], kPanes + turned);
        add(out.panes, seen[at], kPanes + turned + 1);
    }
    return out;
}

Result<void> Unlit::need() {
    if (settle_) return {};
    auto program = shader::load_package(shaders_ / "unlit.shader");
    if (!program) return fail(std::move(program.error()));
    if (auto same = blocks::check<blocks::Unlit>(*program); !same) return same;
    for (std::uint32_t kind = 0; kind < pipelines_.size(); ++kind) {
        const bool pane = kind >= kPanes, far = kind == kBackdrop;
        GraphicsPipelineDesc desc{.vertex = far ? "transform_far" : "transform", .fragment = pane ? "pane" : "near", .depth = Format::d32_float, .depth_write = !pane && !far,
                                  .label = pane ? "unlit, lets light through" : far ? "backdrop" : "unlit"};
        if (pane) {
            desc.colors = {{Format::rgba16_float, BlendMode::premultiplied}};
            desc.cull = (kind - kPanes) % 2 == 0 ? CullMode::front : CullMode::back;
            desc.front_counter_clockwise = kind - kPanes < 2;
        } else {
            const BlendMode over = far ? BlendMode::premultiplied : BlendMode::opaque;
            desc.colors = {{Format::rgba16_float, over}, {Format::rgba16_float, over}, {Format::rg16_float}};
            desc.cull = kind == 0 || far ? CullMode::none : CullMode::back;
            desc.front_counter_clockwise = kind != 2;
            if (far) desc.depth_compare = CompareOp::greater_equal;  // their depth is that of nothing, so only there; and what comes later lies before
        }
        auto made = device_->create_graphics_pipeline(*program, desc);
        if (!made) return fail(std::move(made.error()));
        pipelines_[kind] = std::move(*made);
    }
    auto layer = shader::load_package(shaders_ / "unlit_layer.shader");
    if (!layer) return fail(std::move(layer.error()));
    if (auto same = blocks::check<blocks::UnlitLayer>(*layer); !same) return same;
    for (const auto& [entry, pipeline] : {std::pair{"in_front", &in_front_}, {"settle", &settle_}}) {
        auto made = device_->create_compute_pipeline(*layer, {.entry = entry, .label = std::string("unlit, ") + entry});
        if (!made) return fail(std::move(made.error()));
        *pipeline = std::move(*made);
    }
    return {};
}

Result<Unlit::Target> Unlit::make(std::string label, Format format, std::array<std::uint32_t, 2> size, bool drawn_to) {
    Target out;
    const TextureUsage usage = TextureUsage::sampled | TextureUsage::storage;
    auto texture = device_->create_texture({.format = format, .width = size[0], .height = size[1], .usage = drawn_to ? usage | TextureUsage::attachment : usage,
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

Result<void> Unlit::need(std::uint32_t width, std::uint32_t height, std::uint32_t shown_width, std::uint32_t shown_height) {
    rested_ = 0;
    if (auto made = need(); !made) return made;
    const std::array<std::uint32_t, 2> size{width, height}, shown{shown_width, shown_height};
    if (holds() && size_ == size && shown_ == shown) return {};
    release();
    auto layer = make("unlit", Format::rgba16_float, size, true);
    if (!layer) return fail(std::move(layer.error()));
    for (std::size_t i = 0; i < 2; ++i) {
        auto gathered = make("unlit over time", Format::rgba16_float, shown, false);
        if (!gathered) return fail(std::move(gathered.error()));
        auto counts = make("unlit, pictures gathered", Format::r16_float, shown, false);
        if (!counts) return fail(std::move(counts.error()));
        gathered_[i] = std::move(*gathered);
        counts_[i] = std::move(*counts);
    }
    auto behind = make("sky behind backdrops", Format::rgba16_float, {160, 90}, false);
    if (!behind) return fail(std::move(behind.error()));
    layer_ = std::move(*layer), behind_ = std::move(*behind);
    size_ = size;
    shown_ = shown;
    return {};
}

void Unlit::release() {
    layer_ = {}, behind_ = {};
    gathered_ = {}, counts_ = {};
    known_ = false;
}

void Unlit::rest() {
    known_ = false;
    if (holds() && ++rested_ > kPatience) release();
}

void Unlit::to(CommandList& list, Target& target, Use next) {
    const bool writes = static_cast<std::uint32_t>(next) >= static_cast<std::uint32_t>(Use::compute_write);
    if (target.use != next || writes) list.barrier(target.texture, target.use, next);
    target.use = next;
}

void Unlit::bind_and_draw(CommandList& list, const blocks::Unlit& block, BufferHandle indices, const std::vector<Draw>& draws) {
    std::uint32_t bound = ~0u;
    for (const Draw& d : draws) {
        if (d.kind != bound) {
            list.bind_pipeline(pipelines_[d.kind]);
            list.bind_block(0, block);
            list.set_index_buffer(indices);
            bound = d.kind;
        }
        list.draw_indexed({.index_count = d.index_count, .instance_count = d.count, .first_index = d.first_index, .first_instance = d.first_instance});
    }
}

void Unlit::draw(CommandList& list, const blocks::Geometry& geometry, BufferHandle indices, const std::vector<Draw>& draws, const Onto& onto) {
    backdrops_drawn_ = std::ranges::any_of(draws, [](const Draw& d) { return d.kind == kBackdrop; });
    to(list, layer_, Use::color_target);
    // Without opaque ones this clears the layer for the panes.
    list.begin_rendering({.colors = {{.texture = layer_.texture}, {.texture = onto.emissive, .load = LoadOp::load}, {.texture = onto.motion, .load = LoadOp::load}},
                          .depth = {.texture = onto.depth, .load = LoadOp::load}});
    bind_and_draw(list, {.geometry = geometry, .glass = onto.some, .nearest = onto.some_numbers}, indices, draws);
    list.end_rendering();
    to(list, layer_, Use::compute_read);
}

void Unlit::draw_panes(CommandList& list, const blocks::Geometry& geometry, BufferHandle indices, const std::vector<Draw>& draws, const Glass& glass) {
    to(list, layer_, Use::color_target);
    list.begin_rendering({.colors = {{.texture = layer_.texture, .load = LoadOp::load}}, .depth = {.texture = glass.depth, .load = LoadOp::load, .read_only = true}});
    bind_and_draw(list, {.geometry = geometry, .glass = glass.layer, .nearest = glass.nearest, .has_glass = glass.any ? 1u : 0u}, indices, draws);
    list.end_rendering();
    to(list, layer_, Use::compute_read);
}

void Unlit::in_front(CommandList& list, const Before& before) {
    to(list, layer_, Use::compute_write);
    if (counts_[1 - latest_].use == Use::none) to(list, counts_[1 - latest_], Use::compute_write);
    list.bind_pipeline(in_front_);
    list.bind_block(0, blocks::UnlitLayer{.drawn = size_, .has_layer = before.has_layer ? 1u : 0u, .fills = before.fills ? 1u : 0u,
                                          // Of the rest nothing is read.
                                          .current = before.emissive, .depth = before.emissive, .motion = before.emissive, .history = before.emissive, .counts = before.emissive, .clamped = before.clamped,
                                          .emissive = before.emissive, .layer = before.layer, .picture = before.picture, .target = layer_.write, .new_counts = counts_[1 - latest_].write});
    list.dispatch((size_[0] + 7) / 8, (size_[1] + 7) / 8);
    to(list, layer_, Use::compute_read);
}

void Unlit::settle(CommandList& list, const Settled& how) {
    Target &history = gathered_[latest_], &counts = counts_[latest_], &next = gathered_[1 - latest_], &next_counts = counts_[1 - latest_];
    for (Target* t : {&history, &counts}) {
        if (t->use == Use::none) to(list, *t, Use::compute_write);  // bound, though not read
        to(list, *t, Use::compute_read);
    }
    for (Target* t : {&next, &next_counts}) to(list, *t, Use::compute_write);
    list.bind_pipeline(settle_);
    list.bind_block(0, blocks::UnlitLayer{.drawn = size_, .shown = shown_, .jitter = how.jitter, .has_history = known_ && !how.anew ? 1u : 0u, .still = how.still ? 1u : 0u, .least = how.least,
                                           .current = layer_.read, .depth = how.depth, .motion = how.motion, .history = history.read, .counts = counts.read, .clamped = how.clamped,
                                           .emissive = layer_.read, .layer = layer_.read, .picture = next.write, .target = next.write, .new_counts = next_counts.write});
    list.dispatch((shown_[0] + 7) / 8, (shown_[1] + 7) / 8);
    for (Target* t : {&next, &next_counts}) to(list, *t, Use::compute_read);
    latest_ = 1 - latest_;
    known_ = true;
}

}  // namespace aether::render
