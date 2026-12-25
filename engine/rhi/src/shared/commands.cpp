#include <algorithm>
#include <bit>
#include <cstring>
#include <format>
#include <tuple>

#include "internal.h"

namespace aether::rhi {
namespace detail {

CommandState::~CommandState() {
    if (submitted) return;
    device->drop_serial(serial);
    if (!recorder) return;
    abandon();
    const std::lock_guard lock(device->lifetime_mutex);
    device->return_recorder(std::move(recorder), serial);
}

bool CommandState::finish() {
    if (finished) return errors.empty();
    if (rendering) error(ErrorCode::conflict, "submit", "a rendering was not ended");
    if (!open_passes.empty()) error(ErrorCode::conflict, "submit", std::format("pass '{}' was not ended", passes[open_passes.back()].name));
    rendering = false;
    close();
    finished = true;
    return errors.empty();
}

void CommandShared::error(ErrorCode code, std::string_view command, std::string message) {
    std::string path = label;
    for (const std::uint32_t pass : open_passes) path += "/" + passes[pass].name;
    add_error(errors, {.code = code, .message = std::format("{}: {}", command, message), .path = std::move(path)});
}

bool CommandShared::outside(std::string_view command) {
    if (!rendering) return true;
    error(ErrorCode::conflict, command, "not allowed inside a rendering");
    return false;
}

std::shared_ptr<Buffer> CommandShared::buffer(BufferHandle handle, std::string_view command, Access access, std::uint64_t offset, std::uint64_t size) {
    auto found = device->buffers.get(handle);
    if (!found) {
        error(ErrorCode::not_found, command, std::format("stale or invalid buffer handle (index {}, generation {})", handle.index, handle.generation));
    } else if (!found->allocation->resident()) {
        error(ErrorCode::conflict, command, std::format("buffer '{}' was evicted", found->desc.label));
    } else if (found->desc.memory == MemoryType::readback && access != Access::copy_to) {
        error(ErrorCode::invalid_value, command, std::format("readback buffer '{}' can only be the target of a copy", found->desc.label));
    } else if (found->desc.memory == MemoryType::upload && access != Access::read) {
        error(ErrorCode::invalid_value, command, std::format("the GPU cannot write upload buffer '{}'", found->desc.label));
    } else if (offset % 4 != 0 || size % 4 != 0) {
        error(ErrorCode::invalid_value, command, std::format("offset {} and size {} must be multiples of 4", offset, size));
    } else if (offset > found->desc.size || size > found->desc.size - offset) {
        error(ErrorCode::invalid_value, command, std::format("range {}+{} is outside buffer '{}' of {} bytes", offset, size, found->desc.label, found->desc.size));
    } else {
        return found;
    }
    return nullptr;
}

bool CommandShared::allowed(Use uses, std::string_view command) {
    constexpr Use graphics_only = Use::vertex_input | Use::vertex_read | Use::fragment_read | Use::fragment_write | Use::color_target | Use::depth_target | Use::depth_read;
    if (queue == QueueType::graphics || !any(uses & graphics_only)) return true;
    error(ErrorCode::invalid_value, command, std::format("the compute queue does not know {}; put this barrier on the graphics queue", to_string(uses & graphics_only)));
    return false;
}

bool CommandShared::allowed(Use uses, const Texture& t, std::string_view command) {
    if (!allowed(uses, command)) return false;
    constexpr Use shader_writes = Use::compute_write | Use::fragment_write, reads = Use::vertex_read | Use::fragment_read | Use::compute_read;
    constexpr Use never = Use::indirect_args | Use::vertex_input | Use::accel_input | Use::accel_read | Use::accel_write;
    const bool writes = static_cast<std::uint32_t>(uses) >= static_cast<std::uint32_t>(Use::compute_write);
    const bool stored = has(t.desc.usage, TextureUsage::storage | TextureUsage::storage_atomic);
    std::string problem;
    if (any(uses & never)) problem = "is not a use of a texture";
    // One layout has to serve all of them.
    else if (writes && (uses & shader_writes) != uses && !std::has_single_bit(static_cast<std::uint32_t>(uses))) problem = "cannot be combined";
    else if (any(uses & (Use::color_target | Use::depth_target | Use::depth_read)) && !has(t.desc.usage, TextureUsage::attachment)) problem = "needs the usage attachment";
    else if (any(uses & (Use::depth_target | Use::depth_read)) && !is_depth(t.desc.format)) problem = "needs a depth format";
    else if (any(uses & Use::color_target) && is_depth(t.desc.format)) problem = "needs a color format";
    else if (any(uses & shader_writes) && !stored) problem = "needs the usage storage";
    else if (any(uses & reads) && !has(t.desc.usage, TextureUsage::sampled) && !stored) problem = "needs the usage sampled or storage";
    if (problem.empty()) return true;
    error(ErrorCode::invalid_value, command, std::format("texture '{}': {} {}", t.desc.label, to_string(uses), problem));
    return false;
}

std::shared_ptr<Texture> CommandShared::texture(TextureHandle handle, std::string_view command) {
    auto found = device->textures.get(handle);
    if (!found) {
        error(ErrorCode::not_found, command, std::format("stale or invalid texture handle (index {}, generation {})", handle.index, handle.generation));
    } else if (found->allocation && !found->allocation->resident()) {
        error(ErrorCode::conflict, command, std::format("texture '{}' was evicted", found->desc.label));
        found = nullptr;
    }
    return found;
}

std::shared_ptr<Accel> CommandShared::accel(AccelHandle handle, std::string_view command, bool top_level) {
    auto found = device->accels.get(handle);
    if (!found) {
        error(ErrorCode::not_found, command, std::format("stale or invalid acceleration structure handle (index {}, generation {})", handle.index, handle.generation));
    } else if (found->top_level != top_level) {
        error(ErrorCode::invalid_value, command, top_level ? "needs a top-level structure" : "needs a bottom-level structure");
        found = nullptr;
    }
    return found;
}

bool CommandShared::use(const std::shared_ptr<Texture>& texture, std::string_view command, Use wanted, std::uint32_t mip, std::uint32_t count) {
    const std::uint32_t mips = texture->desc.mips;
    if (count == kAllMips && mip < mips) count = mips - mip;
    if (mip >= mips || count == 0 || count > mips - mip) {
        error(ErrorCode::invalid_value, command, std::format("mips {}+{} are outside texture '{}' with {}", mip, count, texture->desc.label, mips));
        return false;
    }
    if (const auto problem = texture_uses.try_emplace(texture, mips).first->second.require(mip, count, wanted)) {
        error(ErrorCode::conflict, command, std::format("texture '{}': {}", texture->desc.label, *problem));
        return false;
    }
    return true;
}

std::optional<Region> CommandShared::region(const Texture& t, std::uint32_t mip, std::uint32_t slice, std::string_view command) {
    if (mip >= t.desc.mips || slice >= (t.desc.kind == TextureKind::d3 ? mip_size(t.desc.depth_or_layers, mip) : t.desc.depth_or_layers)) {
        error(ErrorCode::invalid_value, command, std::format("mip {} slice {} is outside texture '{}'", mip, slice, t.desc.label));
        return std::nullopt;
    }
    const std::uint32_t width = mip_size(t.desc.width, mip), height = mip_size(t.desc.height, mip);
    return Region{mip, slice, width, height, row_bytes(t.desc.format, width), row_count(t.desc.format, height)};
}

void CommandShared::start_passes() {
    for (const std::uint32_t index : unstarted) passes[index].start = last_timestamp;
    unstarted.clear();
    untimed = true;
}

BumpAllocator::Slice CommandState::upload(std::uint64_t size, std::string_view command, std::uint64_t alignment) {
    auto slice = recorder->upload.allocate(*device, size, alignment);
    if (slice) return std::move(*slice);
    error(slice.error().front().code, command, slice.error().front().message);
    return {};
}

BumpAllocator::Slice CommandState::scratch(std::uint64_t size, std::string_view command) {
    auto slice = recorder->scratch.allocate(*device, std::max<std::uint64_t>(size, 256), 256);
    if (slice) return std::move(*slice);
    error(slice.error().front().code, command, slice.error().front().message);
    return {};
}

bool CommandShared::check_slots(std::string_view command) {
    for (std::size_t i = 0; i < pipeline->bindings.size(); ++i) {
        if ((bound_slots & (1u << i)) != 0) continue;
        error(ErrorCode::invalid_value, command, std::format("slot {} ('{}') of pipeline '{}' is not bound", i, pipeline->bindings[i].name, pipeline->label));
        return false;
    }
    return true;
}

bool CommandShared::prepare_dispatch(std::string_view command) {
    if (!pipeline || !pipeline->is_compute) {
        error(ErrorCode::conflict, command, "no compute pipeline is bound");
        return false;
    }
    if (const auto& arguments = pipeline->table_arguments; arguments && !arguments->allocation->resident()) {
        error(ErrorCode::conflict, command, std::format("the intersection arguments '{}' were evicted", arguments->desc.label));
        return false;
    }
    return check_slots(command);
}

bool CommandShared::prepare_draw(std::string_view command, bool mesh) {
    if (!rendering) {
        error(ErrorCode::conflict, command, "not inside a rendering");
        return false;
    }
    if (!pipeline || pipeline->is_compute || pipeline->graphics.mesh.empty() == mesh) {
        error(ErrorCode::conflict, command, mesh ? "no mesh pipeline is bound" : "no vertex pipeline is bound");
        return false;
    }
    const GraphicsPipelineDesc& d = pipeline->graphics;
    if (!std::ranges::equal(d.colors, target_colors, {}, &ColorTarget::format) || d.depth != target_depth) {
        error(ErrorCode::conflict, command, std::format("pipeline '{}' was made for other attachment formats", pipeline->label));
        return false;
    }
    if (target_depth_read_only && d.depth_write) {
        error(ErrorCode::conflict, command, std::format("pipeline '{}' writes depth, but the depth attachment is in depth_read", pipeline->label));
        return false;
    }
    if (!d.vertex_attributes.empty() && vertex_bytes == 0) {
        error(ErrorCode::invalid_value, command, "no vertex buffer is set");
        return false;
    }
    return check_slots(command);
}

bool CommandShared::has_indices(std::string_view command) {
    if (index_buffer) return true;
    error(ErrorCode::invalid_value, command, "no index buffer is set");
    return false;
}

void CommandShared::expect_built(const std::shared_ptr<Accel>& accel) {
    if (!accel->built && !built_here.contains(accel)) built_before.insert(accel);
}

bool CommandShared::inputs_resident(const Accel& blas, std::string_view command) {
    for (const auto& input : blas.inputs) {
        if (input->allocation->resident()) continue;
        error(ErrorCode::conflict, command, std::format("geometry buffer '{}' was evicted", input->desc.label));
        return false;
    }
    return true;
}

const ShaderBinding* CommandShared::slot(std::uint32_t slot, std::string_view command) {
    if (!pipeline) {
        error(ErrorCode::conflict, command, "no pipeline is bound");
    } else if (slot >= pipeline->bindings.size()) {
        error(ErrorCode::invalid_value, command, std::format("pipeline '{}' has {} slots, not a slot {}", pipeline->label, pipeline->bindings.size(), slot));
    } else {
        return &pipeline->bindings[slot];
    }
    return nullptr;
}

void CommandShared::wrong_kind(const ShaderBinding& b, std::string_view command) {
    error(ErrorCode::invalid_value, command, std::format("'{}' of pipeline '{}' is a {}", b.name, pipeline->label, to_string(b.kind)));
}

void CommandState::build_or_refit_tlas(AccelHandle handle, std::span<const TlasInstance> instances, bool refit) {
    const std::string_view command = refit ? "refit_tlas" : "build_tlas";
    const auto tlas = accel(handle, command, true);
    if (!tlas) return;
    if (instances.empty() || instances.size() > tlas->tlas.max_instances)
        return error(ErrorCode::invalid_value, command, std::format("{} instances, allowed is 1 to {}", instances.size(), tlas->tlas.max_instances));
    const auto count = static_cast<std::uint32_t>(instances.size());

    std::map<AccelHandle, std::shared_ptr<Accel>> blases;
    const BumpAllocator::Slice slice = upload(instances.size() * sizeof(NativeInstance), command);
    if (!slice.buffer) return;
    auto* out = reinterpret_cast<NativeInstance*>(slice.data());
    const Accel* blas = nullptr;
    AccelHandle last{};
    for (std::size_t i = 0; i < instances.size(); ++i) {
        const TlasInstance& in = instances[i];
        if (blas == nullptr || in.blas != last) {
            auto& entry = blases[in.blas];
            if (!entry) entry = accel(in.blas, command, false);
            if (!entry) return;
            expect_built(entry);
            blas = entry.get();
            last = in.blas;
        }
        if (in.id >= (1u << 24)) return error(ErrorCode::limit_exceeded, command, std::format("instance {} has id {}, which needs more than 24 bits", i, in.id));
        out[i] = native_instance(in, *blas);
    }
    std::vector<std::shared_ptr<Accel>> references;
    for (auto& [unused, object] : blases) references.push_back(std::move(object));

    if (refit) {
        // The most recent build is in this list or was submitted earlier.
        const auto recent = std::ranges::find(tlas_builds.rbegin(), tlas_builds.rend(), tlas, &TlasBuild::tlas);
        const bool here = recent != tlas_builds.rend();
        const std::unique_lock lock(device->submit_mutex);
        const auto& before = here ? recent->references : tlas->references;
        const std::uint32_t before_count = here ? recent->count : tlas->instance_count;
        if (!tlas->tlas.allow_refit || before_count != count || !std::ranges::is_permutation(before, references))
            return error(ErrorCode::invalid_value, command, "a refit needs allow_refit, and the count and BLASes of the last build");
    }
    const BumpAllocator::Slice space = scratch(refit ? tlas->refit_scratch : tlas->build_scratch, command);
    if (!space.buffer || !outside(command)) return;
    build(*tlas, count, slice, space, refit);
    tlas_builds.push_back({tlas, std::move(references), count});
    built_here.insert(tlas);
}

}  // namespace detail

using namespace detail;

CommandList::CommandList(std::unique_ptr<CommandState> state) : state_(std::move(state)) {}
CommandList::CommandList(CommandList&&) noexcept = default;
CommandList& CommandList::operator=(CommandList&&) noexcept = default;
CommandList::~CommandList() = default;

const Errors& CommandList::errors() const { return state_->errors; }

Result<CommandList> Device::begin_commands(QueueType queue, std::string_view label) {
    if (auto ok = state_->alive("begin commands"); !ok) return std::unexpected(std::move(ok.error()));
    if (queue == QueueType::compute)
        if (auto ok = state_->need(Capability::compute_queue, "a compute command list"); !ok)
            return state_->failure("begin commands", std::move(ok.error()));
    state_->collect();
    auto commands = std::make_unique<CommandState>();
    commands->device = state_;
    commands->queue = queue;
    commands->label = label;
    commands->serial = state_->begin_serial();
    commands->recorder = state_->pooled_recorder(queue);
    if (!commands->recorder) commands->recorder = state_->make_recorder(queue);
    if (!commands->recorder || !commands->open()) {
        commands->recorder.reset();
        return state_->failure("begin commands", Error{.message = "the driver could not create command objects"});
    }
    return CommandList(std::move(commands));
}

void CommandList::begin_pass(std::string_view name) {
    CommandState& s = *state_;
    if (!s.outside("begin_pass")) return;
    if (s.passes.size() >= kMaxPasses) return s.error(ErrorCode::limit_exceeded, "begin_pass", std::format("more than {} passes", kMaxPasses));
    const auto index = static_cast<std::uint32_t>(s.passes.size());
    s.passes.push_back({.name = std::string(name), .depth = static_cast<std::uint32_t>(s.open_passes.size())});
    s.expect_pass(index);
    if (s.untimed) s.take_timestamp(index * 2);  // what ran since the last pass is not part of this one
    s.open_passes.push_back(index);
    s.unstarted.push_back(index);
    s.pass_edge();
}

void CommandList::end_pass() {
    CommandState& s = *state_;
    if (!s.outside("end_pass")) return;
    if (s.open_passes.empty()) return s.error(ErrorCode::conflict, "end_pass", "no pass is open");
    const std::uint32_t index = s.open_passes.back();
    s.open_passes.pop_back();
    s.pass_edge();
    if (std::erase(s.unstarted, index) != 0) return;  // empty
    if (s.untimed) s.take_timestamp(index * 2 + 1);   // otherwise it ends with a pass inside it
    s.passes[index].end = s.last_timestamp;
    s.pass_edge();
}

void CommandList::barrier(Use before, Use after) {
    if (!state_->outside("barrier") || !state_->allowed(before | after, "barrier")) return;
    state_->order(before, after);
}

void CommandList::barrier(TextureHandle handle, Use before, Use after, std::uint32_t first_mip, std::uint32_t mip_count) {
    CommandState& s = *state_;
    if (!s.outside("barrier")) return;
    const auto texture = s.texture(handle, "barrier");
    if (!texture) return;
    const std::uint32_t mips = texture->desc.mips;
    if (mip_count == kAllMips && first_mip < mips) mip_count = mips - first_mip;
    if (first_mip >= mips || mip_count == 0 || mip_count > mips - first_mip)
        return s.error(ErrorCode::invalid_value, "barrier", std::format("mips {}+{} are outside texture '{}'", first_mip, mip_count, texture->desc.label));
    if (!s.allowed(before, *texture, "barrier") || !s.allowed(after, *texture, "barrier")) return;
    if (const auto problem = s.texture_uses.try_emplace(texture, mips).first->second.transition(first_mip, mip_count, before, after))
        return s.error(ErrorCode::conflict, "barrier", std::format("texture '{}': {}", texture->desc.label, *problem));
    s.transition(*texture, before, after, first_mip, mip_count);
}

void CommandList::activate(TextureHandle handle, Use previous, Use after) {
    CommandState& s = *state_;
    if (!s.outside("activate")) return;
    const auto texture = s.texture(handle, "activate");
    if (!texture || !s.allowed(previous, "activate") || !s.allowed(after, *texture, "activate")) return;
    // D3D12 writes the depth out only in a barrier of the depth texture itself, which is not named here.
    if (any(previous & Use::depth_target)) return s.error(ErrorCode::invalid_value, "activate", std::format("texture '{}' cannot take over the memory of a depth target", texture->desc.label));
    s.texture_uses.try_emplace(texture, texture->desc.mips).first->second.transition(0, texture->desc.mips, Use::none, after);
    s.take_over(*texture, previous, after);
}

// ---- binding

void CommandList::bind_pipeline(PipelineHandle handle) {
    CommandState& s = *state_;
    s.bound_slots = 0;
    s.pipeline = s.device->pipelines.get(handle);
    if (!s.pipeline)
        return s.error(ErrorCode::not_found, "bind_pipeline", std::format("stale or invalid pipeline handle (index {}, generation {})", handle.index, handle.generation));
    if (!s.pipeline->is_compute && !s.rendering) return s.error(ErrorCode::conflict, "bind_pipeline", "a graphics pipeline needs a rendering");
    s.set_pipeline(*s.pipeline);
}

void CommandList::bind_block(std::uint32_t slot, std::span<const std::byte> data) {
    CommandState& s = *state_;
    const ShaderBinding* b = s.slot(slot, "bind_block");
    if (b == nullptr) return;
    if (b->kind != BindingKind::block) return s.wrong_kind(*b, "bind_block");
    if (data.size() != b->size)
        return s.error(ErrorCode::invalid_value, "bind_block", std::format("'{}' of pipeline '{}' has {} bytes, got {}", b->name, s.pipeline->label, b->size, data.size()));
    if (s.set_block(slot, data)) s.bound_slots |= 1u << slot;
}

void CommandList::bind_buffer(std::uint32_t slot, BufferHandle handle, std::uint64_t offset) {
    CommandState& s = *state_;
    const ShaderBinding* b = s.slot(slot, "bind_buffer");
    if (b == nullptr) return;
    if (b->kind == BindingKind::acceleration_structure) return s.wrong_kind(*b, "bind_buffer");
    const bool block = b->kind == BindingKind::block;
    const auto buffer = s.buffer(handle, "bind_buffer", Access::read, offset, block ? (b->size + 3) / 4 * 4 : 4);
    if (!buffer) return;
    if (block && offset % kBlockAlignment != 0)
        return s.error(ErrorCode::invalid_value, "bind_buffer", std::format("a block needs an offset that is a multiple of {}", kBlockAlignment));
    if (s.set_buffer(slot, *buffer, offset)) s.bound_slots |= 1u << slot;
}

void CommandList::bind_acceleration_structure(std::uint32_t slot, AccelHandle handle) {
    CommandState& s = *state_;
    const ShaderBinding* b = s.slot(slot, "bind_acceleration_structure");
    if (b == nullptr) return;
    if (b->kind != BindingKind::acceleration_structure) return s.wrong_kind(*b, "bind_acceleration_structure");
    const auto tlas = s.accel(handle, "bind_acceleration_structure", true);
    if (!tlas) return;
    s.expect_built(tlas);
    s.set_accel(slot, *tlas);
    s.bound_slots |= 1u << slot;
}

// ---- compute

void CommandList::dispatch(std::uint32_t x, std::uint32_t y, std::uint32_t z) {
    CommandState& s = *state_;
    if (!s.prepare_dispatch("dispatch") || x == 0 || y == 0 || z == 0) return;
    if (std::max({x, y, z}) > kMaxGroups) return s.error(ErrorCode::limit_exceeded, "dispatch", std::format("{}x{}x{} groups, at most {} per dimension", x, y, z, kMaxGroups));
    if (s.outside("dispatch")) s.run_dispatch({x, y, z});
}

void CommandList::dispatch_indirect(BufferHandle args, std::uint64_t offset) {
    CommandState& s = *state_;
    auto buffer = s.buffer(args, "dispatch_indirect", Access::read, offset, sizeof(DispatchArgs));
    if (buffer && s.prepare_dispatch("dispatch_indirect") && s.outside("dispatch_indirect")) s.run_dispatch(Indirect{std::move(buffer), offset});
}

// ---- graphics

void CommandList::begin_rendering(const RenderingDesc& desc) {
    CommandState& s = *state_;
    constexpr std::string_view command = "begin_rendering";
    if (s.rendering) return s.error(ErrorCode::conflict, command, "a rendering is already open");
    if (s.queue != QueueType::graphics) return s.error(ErrorCode::invalid_value, command, "needs the graphics queue");
    if (desc.colors.size() > 8 || (desc.colors.empty() && !desc.depth.texture)) return s.error(ErrorCode::invalid_value, command, "needs 1 to 8 color attachments, or depth");
    std::uint32_t width = 0, height = 0;
    std::vector<std::tuple<const Texture*, std::uint32_t, std::uint32_t>> attached;
    const auto attach = [&](TextureHandle handle, std::uint32_t mip, std::uint32_t layer, Use wanted, bool depth) -> Target {
        auto texture = s.texture(handle, command);
        if (!texture) return {};
        const TextureDesc& t = texture->desc;
        if (!s.use(texture, command, wanted, mip, 1)) return {};
        const std::uint32_t layers = t.kind == TextureKind::d3 ? mip_size(t.depth_or_layers, mip) : t.depth_or_layers;
        if (!has(t.usage, TextureUsage::attachment) || is_depth(t.format) != depth || layer >= layers) {
            s.error(ErrorCode::invalid_value, command, std::format("texture '{}' cannot be attached this way", t.label));
            return {};
        }
        if (std::ranges::contains(attached, std::tuple(texture.get(), mip, layer))) {
            s.error(ErrorCode::invalid_value, command, std::format("mip {} layer {} of texture '{}' is attached twice", mip, layer, t.label));
            return {};
        }
        attached.emplace_back(texture.get(), mip, layer);
        const std::uint32_t w = mip_size(t.width, mip), h = mip_size(t.height, mip);
        if (width != 0 && (w != width || h != height)) {
            s.error(ErrorCode::invalid_value, command, std::format("attachment '{}' is {}x{}, others are {}x{}", t.label, w, h, width, height));
            return {};
        }
        width = w;
        height = h;
        return {std::move(texture), mip, layer};
    };
    s.target_colors.clear();
    s.target_depth = Format::undefined;
    s.target_depth_read_only = false;
    std::vector<Target> colors;
    Target depth;
    for (const ColorAttachment& c : desc.colors) {
        Target target = attach(c.texture, c.mip, c.layer, Use::color_target, false);
        if (!target.texture) return;
        s.target_colors.push_back(target.texture->desc.format);
        colors.push_back(std::move(target));
    }
    if (const DepthAttachment& d = desc.depth; d.texture) {
        // Read-only depth may be sampled by the same pass.
        if (d.read_only && d.load != LoadOp::load) return s.error(ErrorCode::invalid_value, command, "read-only depth must be loaded");
        s.target_depth_read_only = d.read_only;
        if (const auto texture = s.device->textures.get(d.texture); texture && d.load == LoadOp::load) {
            const auto it = s.texture_uses.find(texture);
            s.target_depth_read_only |= it != s.texture_uses.end() && it->second.is(d.mip, Use::depth_read);
        }
        depth = attach(d.texture, d.mip, d.layer, s.target_depth_read_only ? Use::depth_read : Use::depth_target, true);
        if (!depth.texture) return;
        s.target_depth = depth.texture->desc.format;
    }
    if (!s.open_rendering(desc, colors, depth)) return;
    s.rendering = true;
    s.pipeline = nullptr;
    s.bound_slots = 0;
    s.vertex_bytes = 0;
    s.index_buffer = nullptr;
    s.target_width = width;
    s.target_height = height;
    set_viewport({0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1});
    set_scissor({0, 0, width, height});
}

void CommandList::end_rendering() {
    CommandState& s = *state_;
    if (!s.rendering) return s.error(ErrorCode::conflict, "end_rendering", "no rendering is open");
    s.rendering = false;
    s.pass_edge();
    s.pipeline = nullptr;
}

void CommandList::set_viewport(const Viewport& v) {
    CommandState& s = *state_;
    if (!s.rendering) return s.error(ErrorCode::conflict, "set_viewport", "not inside a rendering");
    s.set(v);
}

void CommandList::set_scissor(const Rect& r) {
    CommandState& s = *state_;
    if (!s.rendering) return s.error(ErrorCode::conflict, "set_scissor", "not inside a rendering");
    if (r.x > s.target_width || r.width > s.target_width - r.x || r.y > s.target_height || r.height > s.target_height - r.y)
        return s.error(ErrorCode::invalid_value, "set_scissor", "outside the attachments");
    s.set(r);
}

void CommandList::set_vertex_buffer(BufferHandle handle, std::uint64_t offset) {
    CommandState& s = *state_;
    if (!s.rendering) return s.error(ErrorCode::conflict, "set_vertex_buffer", "not inside a rendering");
    const auto buffer = s.buffer(handle, "set_vertex_buffer", Access::read, offset, 4);
    if (!buffer) return;
    s.vertex_bytes = buffer->desc.size - offset;
    s.set_vertices(*buffer, offset);
}

void CommandList::set_index_buffer(BufferHandle handle, std::uint64_t offset, IndexType type) {
    CommandState& s = *state_;
    if (!s.rendering) return s.error(ErrorCode::conflict, "set_index_buffer", "not inside a rendering");
    s.index_buffer = s.buffer(handle, "set_index_buffer", Access::read, offset, 4);
    s.index_offset = offset;
    s.index_type = type;
    if (s.index_buffer) s.set_indices();
}

void CommandList::draw(const DrawArgs& a) {
    CommandState& s = *state_;
    if (!s.prepare_draw("draw", false) || a.vertex_count == 0 || a.instance_count == 0) return;
    if (const auto& d = s.pipeline->graphics; !d.vertex_attributes.empty()) {
        std::uint64_t end = 0;  // of the last vertex
        for (const VertexAttribute& v : d.vertex_attributes) end = std::max<std::uint64_t>(end, v.offset + bytes_per_pixel(v.format));
        end += (std::uint64_t{a.first_vertex} + a.vertex_count - 1) * d.vertex_stride;
        if (end > s.vertex_bytes)
            return s.error(ErrorCode::invalid_value, "draw", std::format("vertices {}+{} need {} bytes, the vertex buffer has {}", a.first_vertex, a.vertex_count, end, s.vertex_bytes));
    }
    s.run(a);
}

void CommandList::draw_indexed(const DrawIndexedArgs& a) {
    CommandState& s = *state_;
    if (!s.prepare_draw("draw_indexed", false) || a.index_count == 0 || a.instance_count == 0) return;
    if (!s.has_indices("draw_indexed")) return;
    const std::uint64_t size = s.index_type == IndexType::u32 ? 4 : 2;
    if ((std::uint64_t{a.first_index} + a.index_count) * size > s.index_buffer->desc.size - s.index_offset)
        return s.error(ErrorCode::invalid_value, "draw_indexed", "indices outside the index buffer");
    s.run(a);
}

void CommandList::draw_mesh(std::uint32_t x, std::uint32_t y, std::uint32_t z) {
    CommandState& s = *state_;
    if (!s.prepare_draw("draw_mesh", true) || x == 0 || y == 0 || z == 0) return;
    if (std::max({x, y, z}) > kMaxGroups || std::uint64_t{x} * y * z > kMaxMeshGroups)
        return s.error(ErrorCode::limit_exceeded, "draw_mesh", std::format("{}x{}x{} groups, at most {} per dimension and {} in total", x, y, z, kMaxGroups, kMaxMeshGroups));
    s.run_mesh({x, y, z});
}

void CommandList::draw_indirect(BufferHandle args, std::uint64_t offset, std::uint32_t count) {
    CommandState& s = *state_;
    auto buffer = s.buffer(args, "draw_indirect", Access::read, offset, std::uint64_t{count} * sizeof(DrawArgs));
    if (buffer && s.prepare_draw("draw_indirect", false)) s.run(Indirect{std::move(buffer), offset, count});
}

void CommandList::draw_indexed_indirect(BufferHandle args, std::uint64_t offset, std::uint32_t count) {
    CommandState& s = *state_;
    auto buffer = s.buffer(args, "draw_indexed_indirect", Access::read, offset, std::uint64_t{count} * sizeof(DrawIndexedArgs));
    if (buffer && s.prepare_draw("draw_indexed_indirect", false) && s.has_indices("draw_indexed_indirect")) s.run_indexed(Indirect{std::move(buffer), offset, count});
}

void CommandList::draw_mesh_indirect(BufferHandle args, std::uint64_t offset) {
    CommandState& s = *state_;
    auto buffer = s.buffer(args, "draw_mesh_indirect", Access::read, offset, sizeof(DispatchArgs));
    if (buffer && s.prepare_draw("draw_mesh_indirect", true)) s.run_mesh(Indirect{std::move(buffer), offset});
}

// ---- copies

void CommandList::copy_buffer(BufferHandle from, std::uint64_t from_offset, BufferHandle to, std::uint64_t to_offset, std::uint64_t size) {
    CommandState& s = *state_;
    const auto source = s.buffer(from, "copy_buffer", Access::read, from_offset, size), target = s.buffer(to, "copy_buffer", Access::copy_to, to_offset, size);
    if (!source || !target || size == 0) return;
    if (source == target && from_offset < to_offset + size && to_offset < from_offset + size)
        return s.error(ErrorCode::invalid_value, "copy_buffer", std::format("the ranges {}+{} and {}+{} of buffer '{}' overlap", from_offset, size, to_offset, size, source->desc.label));
    if (s.outside("copy_buffer")) s.copy(*source, from_offset, *target, to_offset, size);
}

void CommandList::fill_buffer(BufferHandle handle, std::uint64_t offset, std::uint64_t size, std::uint8_t value) {
    CommandState& s = *state_;
    const auto buffer = s.buffer(handle, "fill_buffer", Access::fill, offset, size);
    if (buffer && size != 0 && s.outside("fill_buffer")) s.fill(*buffer, offset, size, value);
}

void CommandList::update_buffer(BufferHandle to, std::uint64_t offset, std::span<const std::byte> data) {
    CommandState& s = *state_;
    const auto buffer = s.buffer(to, "update_buffer", Access::copy_to, offset, data.size());
    if (!buffer || data.empty()) return;
    const BumpAllocator::Slice slice = s.upload(data.size(), "update_buffer");
    if (!slice.buffer) return;
    std::memcpy(slice.data(), data.data(), data.size());
    if (s.outside("update_buffer")) s.copy(*slice.buffer, slice.offset, *buffer, offset, data.size());
}

void CommandList::upload_texture(TextureHandle to, std::uint32_t mip, std::uint32_t slice, std::span<const std::byte> data) {
    CommandState& s = *state_;
    constexpr std::string_view command = "upload_texture";
    const auto texture = s.texture(to, command);
    if (!texture) return;
    const auto r = s.region(*texture, mip, slice, command);
    if (!r || !s.use(texture, command, Use::copy_write, mip, 1)) return;
    if (data.size() != r->row * r->rows)
        return s.error(ErrorCode::invalid_value, command, std::format("mip {} of '{}' has {} bytes, got {}", mip, texture->desc.label, r->row * r->rows, data.size()));
    const std::uint64_t pitch = (r->row + kUploadRowAlignment - 1) / kUploadRowAlignment * kUploadRowAlignment;
    const BumpAllocator::Slice staging = s.upload(pitch * r->rows, command, kCopyOffsetAlignment);
    if (!staging.buffer) return;
    if (pitch == r->row) std::memcpy(staging.data(), data.data(), data.size());
    else
        for (std::uint64_t y = 0; y < r->rows; ++y) std::memcpy(staging.data() + y * pitch, data.data() + y * r->row, r->row);
    if (s.outside(command)) s.copy(*staging.buffer, staging.offset, pitch, *texture, *r);
}

void CommandList::copy_texture(TextureHandle from, TextureHandle to) {
    CommandState& s = *state_;
    const auto source = s.texture(from, "copy_texture"), target = s.texture(to, "copy_texture");
    if (!source || !target) return;
    const TextureDesc &a = source->desc, &b = target->desc;
    if (a.kind != b.kind || a.format != b.format || a.width != b.width || a.height != b.height || a.depth_or_layers != b.depth_or_layers || a.mips != b.mips)
        return s.error(ErrorCode::invalid_value, "copy_texture", std::format("'{}' and '{}' differ in size or format", a.label, b.label));
    if (!s.use(source, "copy_texture", Use::copy_read) || !s.use(target, "copy_texture", Use::copy_write)) return;
    if (s.outside("copy_texture")) s.copy(*source, *target);
}

void CommandList::copy_texture_to_buffer(TextureHandle from, std::uint32_t mip, std::uint32_t slice, BufferHandle to, std::uint64_t offset) {
    CommandState& s = *state_;
    constexpr std::string_view command = "copy_texture_to_buffer";
    const auto texture = s.texture(from, command);
    if (!texture) return;
    const auto r = s.region(*texture, mip, slice, command);
    if (!r || !s.use(texture, command, Use::copy_read, mip, 1)) return;
    const std::uint32_t pitch = copy_row_pitch(texture->desc.format, r->width);
    const auto buffer = s.buffer(to, command, Access::copy_to, offset, pitch * r->rows);
    if (!buffer) return;
    if (offset % kCopyOffsetAlignment != 0) return s.error(ErrorCode::invalid_value, command, std::format("the buffer offset must be a multiple of {}", kCopyOffsetAlignment));
    if (s.outside(command)) s.copy(*texture, *r, *buffer, offset, pitch);
}

// ---- acceleration structures

void CommandList::build_blas(AccelHandle handle) {
    CommandState& s = *state_;
    const auto blas = s.accel(handle, "build_blas", false);
    if (!blas) return;
    if (blas->compact_capacity != 0) return s.error(ErrorCode::invalid_value, "build_blas", "a compaction target can only be filled by compact_blas");
    if (!s.inputs_resident(*blas, "build_blas")) return;
    if (!s.outside("build_blas")) return;
    BumpAllocator::Slice scratch;
    {
        const std::lock_guard lock(s.device->memory_mutex);
        scratch.buffer = std::move(blas->first_scratch);
    }
    if (scratch.buffer) s.held.push_back(scratch.buffer);
    else scratch = s.scratch(blas->build_scratch, "build_blas");
    if (!scratch.buffer) return;
    s.build(*blas, scratch, false);
    s.built_here.insert(blas);
    ++s.blas_builds[blas];
}

void CommandList::refit_blas(AccelHandle handle) {
    CommandState& s = *state_;
    const auto blas = s.accel(handle, "refit_blas", false);
    if (!blas) return;
    if (!blas->blas.allow_refit) return s.error(ErrorCode::conflict, "refit_blas", std::format("BLAS '{}' lacks allow_refit", blas->blas.label));
    if (!s.inputs_resident(*blas, "refit_blas")) return;
    s.expect_built(blas);
    const BumpAllocator::Slice scratch = s.scratch(blas->refit_scratch, "refit_blas");
    if (scratch.buffer && s.outside("refit_blas")) s.build(*blas, scratch, true);
}

void CommandList::build_tlas(AccelHandle tlas, std::span<const TlasInstance> instances) { state_->build_or_refit_tlas(tlas, instances, false); }
void CommandList::refit_tlas(AccelHandle tlas, std::span<const TlasInstance> instances) { state_->build_or_refit_tlas(tlas, instances, true); }

void CommandList::query_compacted_size(AccelHandle handle) {
    CommandState& s = *state_;
    const auto blas = s.accel(handle, "query_compacted_size", false);
    if (!blas) return;
    s.expect_built(blas);
    if (!s.outside("query_compacted_size")) return;
    auto buffer = s.device->make_buffer({.size = 16, .memory = MemoryType::readback, .category = MemoryCategory::staging, .label = "compacted size"});
    if (!buffer) return s.error(buffer.error().front().code, "query_compacted_size", buffer.error().front().message);
    std::memset((*buffer)->data(), 0, 16);
    s.measure(*blas, *buffer);
    const auto built = s.blas_builds.find(blas);
    s.size_queries.push_back({blas, std::move(*buffer), built == s.blas_builds.end() ? 0 : built->second});
}

void CommandList::compact_blas(AccelHandle from, AccelHandle to) {
    CommandState& s = *state_;
    const auto source = s.accel(from, "compact_blas", false), target = s.accel(to, "compact_blas", false);
    if (!source || !target) return;
    if (target->compact_capacity == 0 || target->origin != source->origin)
        return s.error(ErrorCode::invalid_value, "compact_blas", "the target does not come from create_compacted_blas of this source");
    if (s.blas_builds.contains(source))
        return s.error(ErrorCode::conflict, "compact_blas", std::format("BLAS '{}' was built again after the target was created for it", source->blas.label));
    s.compactions.emplace_back(source, target);  // whether other lists built it is known on submit
    s.expect_built(source);
    if (!s.outside("compact_blas")) return;
    s.compact(*source, *target);
    s.built_here.insert(target);
}

}  // namespace aether::rhi
