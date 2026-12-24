#include <algorithm>
#include <bit>
#include <cstring>
#include <format>
#include <tuple>

#include "internal.h"

namespace aether::rhi {
namespace detail {
namespace {

constexpr MTLStages kComputeStages = MTLStageDispatch | MTLStageBlit | MTLStageAccelerationStructure;
constexpr MTLStages kGeometryStages = MTLStageVertex | MTLStageObject | MTLStageMesh;
constexpr MTLStages kRenderStages = kGeometryStages | MTLStageFragment | MTLStageTile;
constexpr std::array<MTLStages, 5> kStageGroups{kGeometryStages, MTLStageFragment | MTLStageTile, MTLStageDispatch, MTLStageBlit, MTLStageAccelerationStructure};
constexpr std::uint32_t kMaxGroups = 65535;  // per dimension, a D3D12 limit
constexpr std::uint64_t kMaxMeshGroups = 1u << 22;  // in total, a D3D12 limit
constexpr std::uint64_t kBlockAlignment = 256;

std::uint32_t mip_size(std::uint32_t size, std::uint32_t mip) { return std::max(1u, size >> mip); }

MTLLoadAction load_action(LoadOp op) {
    return op == LoadOp::load ? MTLLoadActionLoad : op == LoadOp::clear ? MTLLoadActionClear : MTLLoadActionDontCare;
}
MTLStoreAction store_action(StoreOp op) { return op == StoreOp::store ? MTLStoreActionStore : MTLStoreActionDontCare; }

}  // namespace

MTLStages to_metal(Use use) {
    MTLStages stages = 0;
    const auto add = [&](Use bits, MTLStages s) { if (any(use & bits)) stages |= s; };
    add(Use::indirect_args, MTLStageDispatch | kGeometryStages);
    add(Use::vertex_input | Use::vertex_read, kGeometryStages);
    add(Use::fragment_read | Use::fragment_write | Use::color_target | Use::depth_target | Use::depth_read, MTLStageFragment);
    add(Use::compute_read | Use::compute_write, MTLStageDispatch);
    add(Use::copy_read | Use::copy_write, MTLStageBlit);
    add(Use::accel_input | Use::accel_write, MTLStageAccelerationStructure);
    add(Use::accel_read, MTLStageDispatch | MTLStageAccelerationStructure);
    return stages;
}

CommandState::CommandState(std::shared_ptr<DeviceState> d, QueueType q, std::string_view name)
    : device(std::move(d)), queue(q), label(name), serial(device->begin_serial()), recorder(device->take_recorder()) {
    if (!recorder) return;
    recorder->buffer.label = ns(label);
    [recorder->buffer beginCommandBufferWithAllocator:recorder->allocator];
}

CommandState::~CommandState() {
    if (submitted) return;
    device->drop_serial(serial);
    if (!recorder) return;
    @autoreleasepool {
        if (!finished) {
            close_encoder();
            [recorder->buffer endCommandBuffer];
        }
        const std::lock_guard lock(device->lifetime_mutex);
        device->return_chunks(chunks);
        device->return_recorder(std::move(recorder), serial);
    }
}

void CommandState::error(ErrorCode code, std::string_view command, std::string message) {
    std::string path = label;
    for (const std::uint32_t pass : open_passes) path += "/" + passes[pass].name;
    add_error(errors, {.code = code, .message = std::format("{}: {}", command, message), .path = std::move(path)});
}

std::shared_ptr<Buffer> CommandState::buffer(BufferHandle handle, std::string_view command, Access access, std::uint64_t offset, std::uint64_t size) {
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

bool CommandState::allowed(Use uses, std::string_view command) {
    constexpr Use graphics_only = Use::vertex_input | Use::vertex_read | Use::fragment_read | Use::fragment_write | Use::color_target | Use::depth_target | Use::depth_read;
    if (queue == QueueType::graphics || !any(uses & graphics_only)) return true;
    error(ErrorCode::invalid_value, command, std::format("the compute queue does not know {}; put this barrier on the graphics queue", to_string(uses & graphics_only)));
    return false;
}

bool CommandState::allowed(Use uses, const Texture& t, std::string_view command) {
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

std::shared_ptr<Texture> CommandState::texture(TextureHandle handle, std::string_view command) {
    auto found = device->textures.get(handle);
    if (!found) {
        error(ErrorCode::not_found, command, std::format("stale or invalid texture handle (index {}, generation {})", handle.index, handle.generation));
    } else if (found->allocation && !found->allocation->resident()) {
        error(ErrorCode::conflict, command, std::format("texture '{}' was evicted", found->desc.label));
        found = nullptr;
    }
    return found;
}

std::shared_ptr<Accel> CommandState::accel(AccelHandle handle, std::string_view command, bool top_level) {
    auto found = device->accels.get(handle);
    if (!found) {
        error(ErrorCode::not_found, command, std::format("stale or invalid acceleration structure handle (index {}, generation {})", handle.index, handle.generation));
    } else if (found->top_level != top_level) {
        error(ErrorCode::invalid_value, command, top_level ? "needs a top-level structure" : "needs a bottom-level structure");
        found = nullptr;
    }
    return found;
}

bool CommandState::use(const std::shared_ptr<Texture>& texture, std::string_view command, Use wanted, std::uint32_t mip, std::uint32_t count) {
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

// ---- encoders, barriers, timers

void CommandState::add_barrier(MTLStages from, MTLStages to, bool alias) {
    if (from == 0 || to == 0) return;
    barrier_from |= from;
    barrier_to |= to;
    barrier_alias |= alias;
}

// Orders everything before against everything after. An encoder is one of: earlier, this one, later. Metal needs a
// separate barrier for each pair that crosses this point.
void CommandState::flush_barrier(id<MTL4CommandEncoder> encoder, MTLStages own) {
    if (barrier_from == 0) return;
    const MTLStages direct = barrier_from;
    for (std::size_t i = 0; i < owed.size(); ++i)
        if ((direct & kStageGroups[i]) != 0) barrier_from |= owed[i];
    for (std::size_t i = 0; i < owed.size(); ++i)
        if ((barrier_to & kStageGroups[i]) != 0) owed[i] |= barrier_from;
    const MTL4VisibilityOptions visibility = MTL4VisibilityOptionDevice | (barrier_alias ? MTL4VisibilityOptionResourceAlias : MTL4VisibilityOptionNone);
    if (encoder_used && (barrier_from & own) != 0 && (barrier_to & own) != 0)
        [encoder barrierAfterEncoderStages:barrier_from & own beforeEncoderStages:barrier_to & own visibilityOptions:visibility];
    if ((barrier_to & own) != 0) [encoder barrierAfterQueueStages:barrier_from beforeStages:barrier_to & own visibilityOptions:visibility];
    [encoder barrierAfterStages:barrier_from beforeQueueStages:barrier_to visibilityOptions:visibility];
    barrier_from = barrier_to = 0;
    barrier_alias = false;
}

void CommandState::worked(MTLStages stages) {
    if ((stages & kRenderStages) != 0) drawn = true;
    if ((stages & MTLStageBlit) != 0) blit_work = true;
    for (std::size_t i = 0; i < owed.size(); ++i)
        if ((stages & kStageGroups[i]) != 0) owed[i] = 0;
}

void CommandState::close_encoder() {
    if (compute_encoder != nil) [compute_encoder endEncoding];
    if (render_encoder != nil) [render_encoder endEncoding];
    compute_encoder = nil;
    render_encoder = nil;
    encoder_done = encoder_used = false;
}

id<MTL4ComputeCommandEncoder> CommandState::accel_encoder(std::string_view command) {
    accel_work = true;
    return compute(command, MTLStageAccelerationStructure);
}

id<MTL4ComputeCommandEncoder> CommandState::compute(std::string_view command, MTLStages stage) {
    if (rendering) {
        error(ErrorCode::conflict, command, "not allowed inside a rendering");
        return nil;
    }
    if (compute_encoder == nil || encoder_done) {
        close_encoder();
        compute_encoder = [recorder->buffer computeCommandEncoder];
        compute_encoder.label = ns(open_passes.empty() ? label : passes[open_passes.back()].name);
        [compute_encoder setArgumentTable:recorder->table];
    }
    flush_barrier(compute_encoder, kComputeStages);
    worked(stage);
    start_passes();
    encoder_used = true;
    return compute_encoder;
}

void CommandState::start_passes() {
    for (const std::uint32_t index : unstarted) passes[index].start = last_timestamp;
    unstarted.clear();
    untimed = true;
}

void CommandState::take_timestamp(std::uint32_t index) {
    if (device->counters == nil) return;
    if (accel_work || blit_work || (render_encoder != nil && !drawn)) {
        // It waits for dispatches, but not for the stages of copies and of acceleration structures; for the latter not even
        // behind a barrier in its encoder. And in a render encoder without a draw Metal writes none.
        close_encoder();
        add_barrier(MTLStageAll, kComputeStages);
        if (compute("end_pass", 0) == nil || !wait_here()) return;
        accel_work = blit_work = false;
    } else if (compute_encoder == nil && render_encoder == nil) {
        compute("end_pass", 0);
    }
    last_timestamp = timestamp(index) ? static_cast<int>(index) : kNoTimestamp;
    untimed = false;
}

// In-encoder timestamps: in the Metal 4 probe, command-buffer ones misplaced pass boundaries by over 10%. Each pass has
// encoders of its own, so the relaxed granularity is as accurate here as the precise one, which costs about 17 us per pass.
bool CommandState::timestamp(std::uint32_t index) {
    const std::uint32_t chunk = chunks[index / (kPassesPerChunk * 2)];
    if (chunk == kNoChunk) return false;
    const NSUInteger at = chunk * kPassesPerChunk * 2 + index % (kPassesPerChunk * 2);
    if (render_encoder != nil) {
        [render_encoder writeTimestampWithGranularity:MTL4TimestampGranularityRelaxed
                                           afterStage:index % 2 == 0 ? MTLRenderStageVertex : MTLRenderStageFragment
                                             intoHeap:device->counters atIndex:at];
    } else {
        [compute_encoder writeTimestampWithGranularity:MTL4TimestampGranularityRelaxed intoHeap:device->counters atIndex:at];
    }
    return true;
}

bool CommandState::wait_here() {
    const BumpAllocator::Slice anchor = scratch(256, "timestamp");
    if (!anchor.buffer) return false;
    [compute_encoder fillBuffer:anchor.buffer->metal range:NSMakeRange(anchor.offset, 4) value:0];
    return true;
}

bool CommandState::finish() {
    if (finished) return errors.empty();
    if (rendering) error(ErrorCode::conflict, "submit", "a rendering was not ended");
    if (!open_passes.empty()) error(ErrorCode::conflict, "submit", std::format("pass '{}' was not ended", passes[open_passes.back()].name));
    rendering = false;
    if (errors.empty() && barrier_from != 0) compute("submit", 0);
    close_encoder();
    [recorder->buffer endCommandBuffer];
    finished = true;
    return errors.empty();
}

BumpAllocator::Slice CommandState::upload(std::uint64_t size, std::string_view command) {
    auto slice = recorder->upload.allocate(*device, size, kBlockAlignment);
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

bool CommandState::check_slots(std::string_view command) {
    for (std::size_t i = 0; i < pipeline->bindings.size(); ++i) {
        if ((bound_slots & (1u << i)) != 0) continue;
        error(ErrorCode::invalid_value, command, std::format("slot {} ('{}') of pipeline '{}' is not bound", i, pipeline->bindings[i].name, pipeline->label));
        return false;
    }
    return true;
}

bool CommandState::prepare_dispatch(std::string_view command) {
    if (!pipeline || pipeline->compute == nil) {
        error(ErrorCode::conflict, command, "no compute pipeline is bound");
        return false;
    }
    if (const auto& arguments = pipeline->table_arguments; arguments && !arguments->allocation->resident()) {
        error(ErrorCode::conflict, command, std::format("the intersection arguments '{}' were evicted", arguments->desc.label));
        return false;
    }
    return check_slots(command);
}

bool CommandState::prepare_draw(std::string_view command, bool mesh) {
    if (!rendering) {
        error(ErrorCode::conflict, command, "not inside a rendering");
        return false;
    }
    if (!pipeline || pipeline->render == nil || pipeline->graphics.mesh.empty() == mesh) {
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

void CommandState::expect_built(const std::shared_ptr<Accel>& accel) {
    if (!accel->built && !built_here.contains(accel)) built_before.insert(accel);
}

bool CommandState::inputs_resident(const Accel& blas, std::string_view command) {
    for (const auto& input : blas.inputs) {
        if (input->allocation->resident()) continue;
        error(ErrorCode::conflict, command, std::format("geometry buffer '{}' was evicted", input->desc.label));
        return false;
    }
    return true;
}

void CommandState::build_or_refit_tlas(AccelHandle handle, std::span<const TlasInstance> instances, bool refit) {
    const std::string_view command = refit ? "refit_tlas" : "build_tlas";
    const auto tlas = accel(handle, command, true);
    if (!tlas) return;
    if (instances.empty() || instances.size() > tlas->tlas.max_instances)
        return error(ErrorCode::invalid_value, command, std::format("{} instances, allowed is 1 to {}", instances.size(), tlas->tlas.max_instances));
    const auto count = static_cast<std::uint32_t>(instances.size());

    std::map<AccelHandle, std::shared_ptr<Accel>> blases;
    const BumpAllocator::Slice slice = upload(instances.size() * sizeof(MTLIndirectAccelerationStructureInstanceDescriptor), command);
    if (!slice.buffer) return;
    auto* out = reinterpret_cast<MTLIndirectAccelerationStructureInstanceDescriptor*>(slice.data());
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
        MTLIndirectAccelerationStructureInstanceDescriptor d{};
        for (std::size_t c = 0; c < 4; ++c)
            d.transformationMatrix.columns[c] = MTLPackedFloat3Make(in.transform[c], in.transform[4 + c], in.transform[8 + c]);
        d.mask = in.mask;
        d.userID = in.id;
        d.accelerationStructureID = blas->metal.gpuResourceID;
        out[i] = d;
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
    const id<MTL4ComputeCommandEncoder> encoder = accel_encoder(command);
    if (encoder == nil || !space.buffer) return;
    MTL4InstanceAccelerationStructureDescriptor* d = instance_descriptor(tlas->tlas, count, slice.address());
    const MTL4BufferRange range = MTL4BufferRangeMake(space.address(), space.buffer->desc.size - space.offset);
    if (refit) [encoder refitAccelerationStructure:tlas->metal descriptor:d destination:nil scratchBuffer:range];
    else [encoder buildAccelerationStructure:tlas->metal descriptor:d scratchBuffer:range];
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

void CommandList::begin_pass(std::string_view name) {
    CommandState& s = *state_;
    if (s.rendering) return s.error(ErrorCode::conflict, "begin_pass", "not allowed inside a rendering");
    if (s.passes.size() >= kMaxPasses) return s.error(ErrorCode::limit_exceeded, "begin_pass", std::format("more than {} passes", kMaxPasses));
    const auto index = static_cast<std::uint32_t>(s.passes.size());
    s.passes.push_back({.name = std::string(name), .depth = static_cast<std::uint32_t>(s.open_passes.size())});
    if (index % kPassesPerChunk == 0) s.chunks.push_back(s.device->take_chunk());
    @autoreleasepool {
        if (s.untimed) s.take_timestamp(index * 2);  // what ran since the last pass is not part of this one
    }
    s.encoder_done = true;  // each pass gets encoders of its own, labelled with its name
    s.open_passes.push_back(index);
    s.unstarted.push_back(index);
}

void CommandList::end_pass() {
    @autoreleasepool {
        CommandState& s = *state_;
        if (s.rendering) return s.error(ErrorCode::conflict, "end_pass", "not allowed inside a rendering");
        if (s.open_passes.empty()) return s.error(ErrorCode::conflict, "end_pass", "no pass is open");
        const std::uint32_t index = s.open_passes.back();
        s.open_passes.pop_back();
        s.encoder_done = true;
        if (std::erase(s.unstarted, index) != 0) return;  // empty
        if (s.untimed) s.take_timestamp(index * 2 + 1);   // otherwise it ends with a pass inside it
        s.passes[index].end = s.last_timestamp;
        s.encoder_done = true;
    }
}

void CommandList::barrier(Use before, Use after) {
    if (state_->rendering) return state_->error(ErrorCode::conflict, "barrier", "not allowed inside a rendering");
    if (!state_->allowed(before | after, "barrier")) return;
    state_->add_barrier(before == Use::none ? MTLStageAll : to_metal(before), to_metal(after));
}

void CommandList::barrier(TextureHandle handle, Use before, Use after, std::uint32_t first_mip, std::uint32_t mip_count) {
    CommandState& s = *state_;
    if (s.rendering) return s.error(ErrorCode::conflict, "barrier", "not allowed inside a rendering");
    const auto texture = s.texture(handle, "barrier");
    if (!texture) return;
    const std::uint32_t mips = texture->desc.mips;
    if (mip_count == kAllMips && first_mip < mips) mip_count = mips - first_mip;
    if (first_mip >= mips || mip_count == 0 || mip_count > mips - first_mip)
        return s.error(ErrorCode::invalid_value, "barrier", std::format("mips {}+{} are outside texture '{}'", first_mip, mip_count, texture->desc.label));
    if (!s.allowed(before, *texture, "barrier") || !s.allowed(after, *texture, "barrier")) return;
    if (const auto problem = s.texture_uses.try_emplace(texture, mips).first->second.transition(first_mip, mip_count, before, after))
        return s.error(ErrorCode::conflict, "barrier", std::format("texture '{}': {}", texture->desc.label, *problem));
    s.add_barrier(before == Use::none ? MTLStageAll : to_metal(before), to_metal(after));
}

void CommandList::activate(TextureHandle handle, Use previous, Use after) {
    CommandState& s = *state_;
    if (s.rendering) return s.error(ErrorCode::conflict, "activate", "not allowed inside a rendering");
    const auto texture = s.texture(handle, "activate");
    if (!texture || !s.allowed(previous, "activate") || !s.allowed(after, *texture, "activate")) return;
    s.texture_uses.try_emplace(texture, texture->desc.mips).first->second.transition(0, texture->desc.mips, Use::none, after);
    s.add_barrier(previous == Use::none ? MTLStageAll : to_metal(previous), to_metal(after), true);
}

// ---- binding

void CommandList::bind_pipeline(PipelineHandle handle) {
    @autoreleasepool {
        CommandState& s = *state_;
        s.bound_slots = 0;
        s.pipeline = s.device->pipelines.get(handle);
        if (!s.pipeline)
            return s.error(ErrorCode::not_found, "bind_pipeline", std::format("stale or invalid pipeline handle (index {}, generation {})", handle.index, handle.generation));
        if (s.pipeline->render == nil) return;  // compute state is set by dispatch, once an encoder exists
        if (!s.rendering) return s.error(ErrorCode::conflict, "bind_pipeline", "a graphics pipeline needs a rendering");
        const GraphicsPipelineDesc& d = s.pipeline->graphics;
        [s.render_encoder setRenderPipelineState:s.pipeline->render];
        if (s.pipeline->depth != nil) [s.render_encoder setDepthStencilState:s.pipeline->depth];
        [s.render_encoder setCullMode:d.cull == CullMode::none ? MTLCullModeNone : d.cull == CullMode::front ? MTLCullModeFront : MTLCullModeBack];
        [s.render_encoder setFrontFacingWinding:d.front_counter_clockwise ? MTLWindingCounterClockwise : MTLWindingClockwise];
    }
}

namespace {
// The slot's reflection, or null after recording an error.
const ShaderBinding* slot_of(CommandState& s, std::uint32_t slot, std::string_view command) {
    if (!s.pipeline) {
        s.error(ErrorCode::conflict, command, "no pipeline is bound");
    } else if (slot >= s.pipeline->bindings.size()) {
        s.error(ErrorCode::invalid_value, command, std::format("pipeline '{}' has {} slots, not a slot {}", s.pipeline->label, s.pipeline->bindings.size(), slot));
    } else {
        return &s.pipeline->bindings[slot];
    }
    return nullptr;
}
void wrong_kind(CommandState& s, const ShaderBinding& b, std::string_view command) {
    s.error(ErrorCode::invalid_value, command, std::format("'{}' of pipeline '{}' is a {}", b.name, s.pipeline->label, to_string(b.kind)));
}
}  // namespace

void CommandList::bind_block(std::uint32_t slot, std::span<const std::byte> data) {
    @autoreleasepool {
        CommandState& s = *state_;
        const ShaderBinding* b = slot_of(s, slot, "bind_block");
        if (b == nullptr) return;
        if (b->kind != BindingKind::block) return wrong_kind(s, *b, "bind_block");
        if (data.size() != b->size)
            return s.error(ErrorCode::invalid_value, "bind_block", std::format("'{}' of pipeline '{}' has {} bytes, got {}", b->name, s.pipeline->label, b->size, data.size()));
        const BumpAllocator::Slice slice = s.upload(data.size(), "bind_block");
        if (!slice.buffer) return;
        std::memcpy(slice.data(), data.data(), data.size());
        [s.recorder->table setAddress:slice.address() atIndex:b->native_index];
        s.bound_slots |= 1u << slot;
    }
}

void CommandList::bind_buffer(std::uint32_t slot, BufferHandle handle, std::uint64_t offset) {
    CommandState& s = *state_;
    const ShaderBinding* b = slot_of(s, slot, "bind_buffer");
    if (b == nullptr) return;
    if (b->kind == BindingKind::acceleration_structure) return wrong_kind(s, *b, "bind_buffer");
    const bool block = b->kind == BindingKind::block;
    const auto buffer = s.buffer(handle, "bind_buffer", Access::read, offset, block ? (b->size + 3) / 4 * 4 : 4);
    if (!buffer) return;
    if (block && offset % kBlockAlignment != 0)
        return s.error(ErrorCode::invalid_value, "bind_buffer", std::format("a block needs an offset that is a multiple of {}", kBlockAlignment));
    [s.recorder->table setAddress:buffer->metal.gpuAddress + offset atIndex:b->native_index];
    s.bound_slots |= 1u << slot;
}

void CommandList::bind_acceleration_structure(std::uint32_t slot, AccelHandle handle) {
    CommandState& s = *state_;
    const ShaderBinding* b = slot_of(s, slot, "bind_acceleration_structure");
    if (b == nullptr) return;
    if (b->kind != BindingKind::acceleration_structure) return wrong_kind(s, *b, "bind_acceleration_structure");
    const auto tlas = s.accel(handle, "bind_acceleration_structure", true);
    if (!tlas) return;
    s.expect_built(tlas);
    [s.recorder->table setResource:tlas->metal.gpuResourceID atBufferIndex:b->native_index];
    s.bound_slots |= 1u << slot;
}

// ---- compute

void CommandList::dispatch(std::uint32_t x, std::uint32_t y, std::uint32_t z) {
    @autoreleasepool {
        CommandState& s = *state_;
        if (!s.prepare_dispatch("dispatch") || x == 0 || y == 0 || z == 0) return;
        if (std::max({x, y, z}) > kMaxGroups) return s.error(ErrorCode::limit_exceeded, "dispatch", std::format("{}x{}x{} groups, at most {} per dimension", x, y, z, kMaxGroups));
        const id<MTL4ComputeCommandEncoder> encoder = s.compute("dispatch", MTLStageDispatch);
        if (encoder == nil) return;
        [encoder setComputePipelineState:s.pipeline->compute];
        [encoder dispatchThreadgroups:MTLSizeMake(x, y, z) threadsPerThreadgroup:s.pipeline->group_size];
    }
}

void CommandList::dispatch_indirect(BufferHandle args, std::uint64_t offset) {
    @autoreleasepool {
        CommandState& s = *state_;
        const auto buffer = s.buffer(args, "dispatch_indirect", Access::read, offset, sizeof(DispatchArgs));
        if (!buffer || !s.prepare_dispatch("dispatch_indirect")) return;
        const id<MTL4ComputeCommandEncoder> encoder = s.compute("dispatch_indirect", 0);  // there may be no groups
        if (encoder == nil) return;
        [encoder setComputePipelineState:s.pipeline->compute];
        [encoder dispatchThreadgroupsWithIndirectBuffer:buffer->metal.gpuAddress + offset threadsPerThreadgroup:s.pipeline->group_size];
    }
}

// ---- graphics

void CommandList::begin_rendering(const RenderingDesc& desc) {
    @autoreleasepool {
        CommandState& s = *state_;
        constexpr std::string_view command = "begin_rendering";
        if (s.rendering) return s.error(ErrorCode::conflict, command, "a rendering is already open");
        if (s.queue != QueueType::graphics) return s.error(ErrorCode::invalid_value, command, "needs the graphics queue");
        if (desc.colors.size() > 8 || (desc.colors.empty() && !desc.depth.texture)) return s.error(ErrorCode::invalid_value, command, "needs 1 to 8 color attachments, or depth");
        MTL4RenderPassDescriptor* pass = [MTL4RenderPassDescriptor new];
        std::uint32_t width = 0, height = 0;
        std::vector<std::tuple<const Texture*, std::uint32_t, std::uint32_t>> attached;
        const auto attach = [&](MTLRenderPassAttachmentDescriptor* a, TextureHandle handle, std::uint32_t mip, std::uint32_t layer, LoadOp load, StoreOp store,
                                Use wanted, Format* format) {
            const auto texture = s.texture(handle, command);
            if (!texture) return false;
            const TextureDesc& t = texture->desc;
            if (!s.use(texture, command, wanted, mip, 1)) return false;
            const std::uint32_t layers = t.kind == TextureKind::d3 ? mip_size(t.depth_or_layers, mip) : t.depth_or_layers;
            if (!has(t.usage, TextureUsage::attachment) || is_depth(t.format) != (format == &s.target_depth) || layer >= layers) {
                s.error(ErrorCode::invalid_value, command, std::format("texture '{}' cannot be attached this way", t.label));
                return false;
            }
            if (std::ranges::contains(attached, std::tuple(texture.get(), mip, layer))) {
                s.error(ErrorCode::invalid_value, command, std::format("mip {} layer {} of texture '{}' is attached twice", mip, layer, t.label));
                return false;
            }
            attached.emplace_back(texture.get(), mip, layer);
            const std::uint32_t w = mip_size(t.width, mip), h = mip_size(t.height, mip);
            if (width != 0 && (w != width || h != height)) {
                s.error(ErrorCode::invalid_value, command, std::format("attachment '{}' is {}x{}, others are {}x{}", t.label, w, h, width, height));
                return false;
            }
            width = w;
            height = h;
            a.texture = texture->metal;
            a.level = mip;
            if (t.kind == TextureKind::d3) a.depthPlane = layer;
            else a.slice = layer;
            a.loadAction = load_action(load);
            a.storeAction = store_action(store);
            if (format != nullptr) *format = t.format;
            return true;
        };
        s.target_colors.clear();
        s.target_depth = Format::undefined;
        s.target_depth_read_only = false;
        for (std::size_t i = 0; i < desc.colors.size(); ++i) {
            const ColorAttachment& c = desc.colors[i];
            Format format{};
            if (!attach(pass.colorAttachments[i], c.texture, c.mip, c.layer, c.load, c.store, Use::color_target, &format)) return;
            const auto clear = [&](std::size_t n) { return static_cast<double>(c.clear[n]); };
            pass.colorAttachments[i].clearColor = MTLClearColorMake(clear(0), clear(1), clear(2), clear(3));
            s.target_colors.push_back(format);
        }
        if (const DepthAttachment& d = desc.depth; d.texture) {
            // Read-only depth may be sampled by the same pass.
            if (d.read_only && d.load != LoadOp::load) return s.error(ErrorCode::invalid_value, command, "read-only depth must be loaded");
            s.target_depth_read_only = d.read_only;
            if (const auto texture = s.device->textures.get(d.texture); texture && d.load == LoadOp::load) {
                const auto it = s.texture_uses.find(texture);
                s.target_depth_read_only |= it != s.texture_uses.end() && it->second.is(d.mip, Use::depth_read);
            }
            if (!attach(pass.depthAttachment, d.texture, d.mip, d.layer, d.load, d.store, s.target_depth_read_only ? Use::depth_read : Use::depth_target, &s.target_depth)) return;
            pass.depthAttachment.clearDepth = static_cast<double>(d.clear);
        }
        s.close_encoder();
        s.render_encoder = [s.recorder->buffer renderCommandEncoderWithDescriptor:pass];
        if (s.render_encoder == nil) return s.error(ErrorCode::internal, command, "Metal refused the render pass");
        s.render_encoder.label = ns(s.open_passes.empty() ? s.label : s.passes[s.open_passes.back()].name);
        [s.render_encoder setArgumentTable:s.recorder->table atStages:MTLRenderStageVertex | MTLRenderStageFragment | MTLRenderStageObject | MTLRenderStageMesh];
        s.flush_barrier(s.render_encoder, kRenderStages);
        s.start_passes();
        s.encoder_used = true;
        s.rendering = true;
        s.drawn = false;
        s.pipeline = nullptr;
        s.bound_slots = 0;
        s.vertex_bytes = 0;
        s.index_buffer = nullptr;
        s.target_width = width;
        s.target_height = height;
        set_viewport({0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1});
        set_scissor({0, 0, width, height});
    }
}

void CommandList::end_rendering() {
    CommandState& s = *state_;
    if (!s.rendering) return s.error(ErrorCode::conflict, "end_rendering", "no rendering is open");
    s.rendering = false;
    s.encoder_done = true;  // end_pass may still add a timestamp
    s.pipeline = nullptr;
}

void CommandList::set_viewport(const Viewport& v) {
    CommandState& s = *state_;
    if (!s.rendering) return s.error(ErrorCode::conflict, "set_viewport", "not inside a rendering");
    [s.render_encoder setViewport:MTLViewport{static_cast<double>(v.x), static_cast<double>(v.y), static_cast<double>(v.width),
                                              static_cast<double>(v.height), static_cast<double>(v.min_depth), static_cast<double>(v.max_depth)}];
}

void CommandList::set_scissor(const Rect& r) {
    CommandState& s = *state_;
    if (!s.rendering) return s.error(ErrorCode::conflict, "set_scissor", "not inside a rendering");
    if (r.x > s.target_width || r.width > s.target_width - r.x || r.y > s.target_height || r.height > s.target_height - r.y)
        return s.error(ErrorCode::invalid_value, "set_scissor", "outside the attachments");
    [s.render_encoder setScissorRect:MTLScissorRect{r.x, r.y, r.width, r.height}];
}

void CommandList::set_vertex_buffer(BufferHandle handle, std::uint64_t offset) {
    CommandState& s = *state_;
    if (!s.rendering) return s.error(ErrorCode::conflict, "set_vertex_buffer", "not inside a rendering");
    const auto buffer = s.buffer(handle, "set_vertex_buffer", Access::read, offset, 4);
    if (!buffer) return;
    [s.recorder->table setAddress:buffer->metal.gpuAddress + offset atIndex:kVertexBufferIndex];
    s.vertex_bytes = buffer->desc.size - offset;
}

void CommandList::set_index_buffer(BufferHandle handle, std::uint64_t offset, IndexType type) {
    CommandState& s = *state_;
    if (!s.rendering) return s.error(ErrorCode::conflict, "set_index_buffer", "not inside a rendering");
    s.index_buffer = s.buffer(handle, "set_index_buffer", Access::read, offset, 4);
    s.index_offset = offset;
    s.index_type = type;
}

namespace {
MTLPrimitiveType primitive(const Pipeline& p) {
    return p.graphics.topology == Topology::triangles ? MTLPrimitiveTypeTriangle
           : p.graphics.topology == Topology::lines   ? MTLPrimitiveTypeLine
                                                      : MTLPrimitiveTypePoint;
}
struct Indices {
    MTLIndexType type;
    MTLGPUAddress address;
    std::uint64_t length;
    std::uint64_t size;
};
std::optional<Indices> indices(CommandState& s, std::string_view command) {
    if (!s.index_buffer) {
        s.error(ErrorCode::invalid_value, command, "no index buffer is set");
        return std::nullopt;
    }
    const bool wide = s.index_type == IndexType::u32;
    return Indices{wide ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16, s.index_buffer->metal.gpuAddress + s.index_offset,
                   s.index_buffer->desc.size - s.index_offset, wide ? 4u : 2u};
}
}  // namespace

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
    s.worked(kRenderStages);
    [s.render_encoder drawPrimitives:primitive(*s.pipeline) vertexStart:a.first_vertex vertexCount:a.vertex_count
                       instanceCount:a.instance_count baseInstance:a.first_instance];
}

void CommandList::draw_indexed(const DrawIndexedArgs& a) {
    CommandState& s = *state_;
    if (!s.prepare_draw("draw_indexed", false) || a.index_count == 0 || a.instance_count == 0) return;
    const auto i = indices(s, "draw_indexed");
    if (!i) return;
    const std::uint64_t offset = a.first_index * i->size;
    if (offset + a.index_count * i->size > i->length) return s.error(ErrorCode::invalid_value, "draw_indexed", "indices outside the index buffer");
    s.worked(kRenderStages);
    [s.render_encoder drawIndexedPrimitives:primitive(*s.pipeline) indexCount:a.index_count indexType:i->type indexBuffer:i->address + offset
                          indexBufferLength:i->length - offset instanceCount:a.instance_count baseVertex:a.vertex_offset baseInstance:a.first_instance];
}

void CommandList::draw_mesh(std::uint32_t x, std::uint32_t y, std::uint32_t z) {
    CommandState& s = *state_;
    if (!s.prepare_draw("draw_mesh", true) || x == 0 || y == 0 || z == 0) return;
    if (std::max({x, y, z}) > kMaxGroups || std::uint64_t{x} * y * z > kMaxMeshGroups)
        return s.error(ErrorCode::limit_exceeded, "draw_mesh", std::format("{}x{}x{} groups, at most {} per dimension and {} in total", x, y, z, kMaxGroups, kMaxMeshGroups));
    s.worked(kRenderStages);
    [s.render_encoder drawMeshThreadgroups:MTLSizeMake(x, y, z) threadsPerObjectThreadgroup:s.pipeline->object_group_size threadsPerMeshThreadgroup:s.pipeline->group_size];
}

void CommandList::draw_indirect(BufferHandle args, std::uint64_t offset, std::uint32_t count) {
    CommandState& s = *state_;
    const auto buffer = s.buffer(args, "draw_indirect", Access::read, offset, std::uint64_t{count} * sizeof(DrawArgs));
    if (!buffer || !s.prepare_draw("draw_indirect", false)) return;
    for (std::uint32_t i = 0; i < count; ++i)
        [s.render_encoder drawPrimitives:primitive(*s.pipeline) indirectBuffer:buffer->metal.gpuAddress + offset + i * sizeof(DrawArgs)];
}

void CommandList::draw_indexed_indirect(BufferHandle args, std::uint64_t offset, std::uint32_t count) {
    CommandState& s = *state_;
    const auto buffer = s.buffer(args, "draw_indexed_indirect", Access::read, offset, std::uint64_t{count} * sizeof(DrawIndexedArgs));
    if (!buffer || !s.prepare_draw("draw_indexed_indirect", false)) return;
    const auto i = indices(s, "draw_indexed_indirect");
    if (!i) return;
    for (std::uint32_t n = 0; n < count; ++n)
        [s.render_encoder drawIndexedPrimitives:primitive(*s.pipeline) indexType:i->type indexBuffer:i->address indexBufferLength:i->length
                                 indirectBuffer:buffer->metal.gpuAddress + offset + n * sizeof(DrawIndexedArgs)];
}

void CommandList::draw_mesh_indirect(BufferHandle args, std::uint64_t offset) {
    CommandState& s = *state_;
    const auto buffer = s.buffer(args, "draw_mesh_indirect", Access::read, offset, sizeof(DispatchArgs));
    if (!buffer || !s.prepare_draw("draw_mesh_indirect", true)) return;
    [s.render_encoder drawMeshThreadgroupsWithIndirectBuffer:buffer->metal.gpuAddress + offset threadsPerObjectThreadgroup:s.pipeline->object_group_size
                                   threadsPerMeshThreadgroup:s.pipeline->group_size];
}

// ---- copies

void CommandList::copy_buffer(BufferHandle from, std::uint64_t from_offset, BufferHandle to, std::uint64_t to_offset, std::uint64_t size) {
    @autoreleasepool {
        CommandState& s = *state_;
        const auto source = s.buffer(from, "copy_buffer", Access::read, from_offset, size), target = s.buffer(to, "copy_buffer", Access::copy_to, to_offset, size);
        if (!source || !target || size == 0) return;
        if (source == target && from_offset < to_offset + size && to_offset < from_offset + size)
            return s.error(ErrorCode::invalid_value, "copy_buffer", std::format("the ranges {}+{} and {}+{} of buffer '{}' overlap", from_offset, size, to_offset, size, source->desc.label));
        [s.compute("copy_buffer", MTLStageBlit) copyFromBuffer:source->metal sourceOffset:from_offset toBuffer:target->metal destinationOffset:to_offset size:size];
    }
}

void CommandList::fill_buffer(BufferHandle handle, std::uint64_t offset, std::uint64_t size, std::uint8_t value) {
    @autoreleasepool {
        CommandState& s = *state_;
        const auto buffer = s.buffer(handle, "fill_buffer", Access::fill, offset, size);
        if (!buffer || size == 0) return;
        [s.compute("fill_buffer", MTLStageBlit) fillBuffer:buffer->metal range:NSMakeRange(offset, size) value:value];
    }
}

void CommandList::update_buffer(BufferHandle to, std::uint64_t offset, std::span<const std::byte> data) {
    @autoreleasepool {
        CommandState& s = *state_;
        const auto buffer = s.buffer(to, "update_buffer", Access::copy_to, offset, data.size());
        if (!buffer || data.empty()) return;
        const BumpAllocator::Slice slice = s.upload(data.size(), "update_buffer");
        if (!slice.buffer) return;
        std::memcpy(slice.data(), data.data(), data.size());
        [s.compute("update_buffer", MTLStageBlit) copyFromBuffer:slice.buffer->metal sourceOffset:slice.offset toBuffer:buffer->metal destinationOffset:offset size:data.size()];
    }
}

namespace {
struct Region {
    MTLSize size;
    NSUInteger slice;
    MTLOrigin origin;
};
// One layer or depth slice of one mip, or an error.
std::optional<Region> region(CommandState& s, const Texture& t, std::uint32_t mip, std::uint32_t slice, std::string_view command) {
    const bool volume = t.desc.kind == TextureKind::d3;
    if (mip >= t.desc.mips || slice >= (volume ? mip_size(t.desc.depth_or_layers, mip) : t.desc.depth_or_layers)) {
        s.error(ErrorCode::invalid_value, command, std::format("mip {} slice {} is outside texture '{}'", mip, slice, t.desc.label));
        return std::nullopt;
    }
    return Region{MTLSizeMake(mip_size(t.desc.width, mip), mip_size(t.desc.height, mip), 1), volume ? 0 : slice, MTLOriginMake(0, 0, volume ? slice : 0)};
}
}  // namespace

void CommandList::upload_texture(TextureHandle to, std::uint32_t mip, std::uint32_t slice, std::span<const std::byte> data) {
    @autoreleasepool {
        CommandState& s = *state_;
        constexpr std::string_view command = "upload_texture";
        const auto texture = s.texture(to, command);
        if (!texture) return;
        const auto r = region(s, *texture, mip, slice, command);
        if (!r || !s.use(texture, command, Use::copy_write, mip, 1)) return;
        const std::uint64_t row = row_bytes(texture->desc.format, static_cast<std::uint32_t>(r->size.width));
        const std::uint64_t size = row * row_count(texture->desc.format, static_cast<std::uint32_t>(r->size.height));
        if (data.size() != size)
            return s.error(ErrorCode::invalid_value, command, std::format("mip {} of '{}' has {} bytes, got {}", mip, texture->desc.label, size, data.size()));
        const BumpAllocator::Slice staging = s.upload(data.size(), command);
        if (!staging.buffer) return;
        std::memcpy(staging.data(), data.data(), data.size());
        [s.compute(command, MTLStageBlit) copyFromBuffer:staging.buffer->metal sourceOffset:staging.offset sourceBytesPerRow:row sourceBytesPerImage:0 sourceSize:r->size
                                 toTexture:texture->metal destinationSlice:r->slice destinationLevel:mip destinationOrigin:r->origin];
    }
}

void CommandList::copy_texture(TextureHandle from, TextureHandle to) {
    @autoreleasepool {
        CommandState& s = *state_;
        const auto source = s.texture(from, "copy_texture"), target = s.texture(to, "copy_texture");
        if (!source || !target) return;
        const TextureDesc &a = source->desc, &b = target->desc;
        if (a.kind != b.kind || a.format != b.format || a.width != b.width || a.height != b.height || a.depth_or_layers != b.depth_or_layers || a.mips != b.mips)
            return s.error(ErrorCode::invalid_value, "copy_texture", std::format("'{}' and '{}' differ in size or format", a.label, b.label));
        if (!s.use(source, "copy_texture", Use::copy_read) || !s.use(target, "copy_texture", Use::copy_write)) return;
        [s.compute("copy_texture", MTLStageBlit) copyFromTexture:source->metal toTexture:target->metal];
    }
}

void CommandList::copy_texture_to_buffer(TextureHandle from, std::uint32_t mip, std::uint32_t slice, BufferHandle to, std::uint64_t offset) {
    @autoreleasepool {
        CommandState& s = *state_;
        constexpr std::string_view command = "copy_texture_to_buffer";
        const auto texture = s.texture(from, command);
        if (!texture) return;
        const auto r = region(s, *texture, mip, slice, command);
        if (!r || !s.use(texture, command, Use::copy_read, mip, 1)) return;
        const std::uint32_t pitch = copy_row_pitch(texture->desc.format, static_cast<std::uint32_t>(r->size.width));
        const auto buffer = s.buffer(to, command, Access::copy_to, offset, std::uint64_t{pitch} * row_count(texture->desc.format, static_cast<std::uint32_t>(r->size.height)));
        if (!buffer) return;
        if (offset % kCopyOffsetAlignment != 0) return s.error(ErrorCode::invalid_value, command, std::format("the buffer offset must be a multiple of {}", kCopyOffsetAlignment));
        [s.compute(command, MTLStageBlit) copyFromTexture:texture->metal sourceSlice:r->slice sourceLevel:mip sourceOrigin:r->origin sourceSize:r->size toBuffer:buffer->metal
                          destinationOffset:offset destinationBytesPerRow:pitch destinationBytesPerImage:0];
    }
}

// ---- acceleration structures

void CommandList::build_blas(AccelHandle handle) {
    @autoreleasepool {
        CommandState& s = *state_;
        const auto blas = s.accel(handle, "build_blas", false);
        if (!blas) return;
        if (blas->compact_capacity != 0) return s.error(ErrorCode::invalid_value, "build_blas", "a compaction target can only be filled by compact_blas");
        if (!s.inputs_resident(*blas, "build_blas")) return;
        const BumpAllocator::Slice scratch = s.scratch(blas->build_scratch, "build_blas");
        const id<MTL4ComputeCommandEncoder> encoder = s.accel_encoder("build_blas");
        if (encoder == nil || !scratch.buffer) return;
        [encoder buildAccelerationStructure:blas->metal descriptor:blas->geometry
                              scratchBuffer:MTL4BufferRangeMake(scratch.address(), scratch.buffer->desc.size - scratch.offset)];
        s.built_here.insert(blas);
        ++s.blas_builds[blas];
    }
}

void CommandList::refit_blas(AccelHandle handle) {
    @autoreleasepool {
        CommandState& s = *state_;
        const auto blas = s.accel(handle, "refit_blas", false);
        if (!blas) return;
        if (!blas->blas.allow_refit) return s.error(ErrorCode::conflict, "refit_blas", std::format("BLAS '{}' lacks allow_refit", blas->blas.label));
        if (!s.inputs_resident(*blas, "refit_blas")) return;
        s.expect_built(blas);
        const BumpAllocator::Slice scratch = s.scratch(blas->refit_scratch, "refit_blas");
        const id<MTL4ComputeCommandEncoder> encoder = s.accel_encoder("refit_blas");
        if (encoder == nil || !scratch.buffer) return;
        [encoder refitAccelerationStructure:blas->metal descriptor:blas->geometry destination:nil
                              scratchBuffer:MTL4BufferRangeMake(scratch.address(), scratch.buffer->desc.size - scratch.offset)];
    }
}

void CommandList::build_tlas(AccelHandle tlas, std::span<const TlasInstance> instances) {
    @autoreleasepool { state_->build_or_refit_tlas(tlas, instances, false); }
}
void CommandList::refit_tlas(AccelHandle tlas, std::span<const TlasInstance> instances) {
    @autoreleasepool { state_->build_or_refit_tlas(tlas, instances, true); }
}

void CommandList::query_compacted_size(AccelHandle handle) {
    @autoreleasepool {
        CommandState& s = *state_;
        const auto blas = s.accel(handle, "query_compacted_size", false);
        if (!blas) return;
        s.expect_built(blas);
        const id<MTL4ComputeCommandEncoder> encoder = s.accel_encoder("query_compacted_size");
        if (encoder == nil) return;
        auto buffer = s.device->make_buffer({.size = 16, .memory = MemoryType::readback, .category = MemoryCategory::staging, .label = "compacted size"});
        if (!buffer) return s.error(buffer.error().front().code, "query_compacted_size", buffer.error().front().message);
        *static_cast<std::uint64_t*>((*buffer)->metal.contents) = 0;
        [encoder writeCompactedAccelerationStructureSize:blas->metal toBuffer:MTL4BufferRangeMake((*buffer)->metal.gpuAddress, 8)];
        const auto built = s.blas_builds.find(blas);
        s.size_queries.push_back({blas, std::move(*buffer), built == s.blas_builds.end() ? 0 : built->second});
    }
}

void CommandList::compact_blas(AccelHandle from, AccelHandle to) {
    @autoreleasepool {
        CommandState& s = *state_;
        const auto source = s.accel(from, "compact_blas", false), target = s.accel(to, "compact_blas", false);
        if (!source || !target) return;
        if (target->compact_capacity == 0 || target->geometry != source->geometry)
            return s.error(ErrorCode::invalid_value, "compact_blas", "the target does not come from create_compacted_blas of this source");
        if (s.blas_builds.contains(source))
            return s.error(ErrorCode::conflict, "compact_blas", std::format("BLAS '{}' was built again after the target was created for it", source->blas.label));
        s.compactions.emplace_back(source, target);  // whether other lists built it is known on submit
        s.expect_built(source);
        [s.accel_encoder("compact_blas") copyAndCompactAccelerationStructure:source->metal toAccelerationStructure:target->metal];
        s.built_here.insert(target);
    }
}

// ---- upscaling

// What went wrong inside MetalFX, or an empty string.
std::string CommandState::encode(const Upscaler& upscaler) {
    std::string thrown;
    @try {
        [upscaler.metal encodeToCommandBuffer:recorder->buffer];
        return thrown;
    } @catch (NSException* e) {
        const std::string reason = e.reason != nil ? e.reason.UTF8String : "no reason given";
        // MetalFX asks for this while the GPU is being traced, and the validation layer's encoder does not have it.
        const bool traced = reason.find("globalTraceObjectID") != std::string::npos;
        thrown = std::format("MetalFX failed{} ({}: {})", traced ? " under API validation while system tracing is on; run without MTL_DEBUG_LAYER" : "", e.name.UTF8String, reason);
    } @catch (...) {
        thrown = "MetalFX failed (an exception without a description)";
    }
    // Its encoder may still be open. Nobody else can close it, and Metal ends the process if the command buffer is ended,
    // used or released like that. So all of it stays as it is, once per upscaler, and the list goes on with a new one; it
    // has an error now and will never be submitted.
    (void)CFBridgingRetain(recorder->buffer);
    (void)CFBridgingRetain(recorder->allocator);
    (void)CFBridgingRetain(upscaler.metal);
    recorder->allocator = [device->metal newCommandAllocator];
    recorder->buffer = [device->metal newCommandBuffer];
    recorder->buffer.label = ns(label);
    [recorder->buffer beginCommandBufferWithAllocator:recorder->allocator];
    return thrown;
}

void CommandList::upscale(UpscalerHandle handle, const UpscaleInputs& in) {
    @autoreleasepool {
        CommandState& s = *state_;
        constexpr std::string_view command = "upscale";
        const auto upscaler = s.device->upscalers.get(handle);
        if (!upscaler) return s.error(ErrorCode::not_found, command, "stale or invalid upscaler handle");
        s.device->collect();
        // Counted until the list has finished or was dropped.
        const bool too_many = ++*upscaler->in_flight > kMaxUpscalesInFlight;
        s.held.emplace_back(nullptr, [count = upscaler->in_flight](void*) { --*count; });
        if (too_many)
            return s.error(ErrorCode::limit_exceeded, command, std::format("{} uses of the upscaler are not finished; wait for older frames", kMaxUpscalesInFlight));
        const UpscalerDesc& d = upscaler->desc;
        const auto fetch = [&](TextureHandle h, Format format, std::uint32_t width, std::uint32_t height, Use use, MTLTextureUsage usage) -> std::shared_ptr<Texture> {
            auto t = s.texture(h, command);
            if (!t) return nullptr;
            if (t->desc.format != format || t->desc.width != width || t->desc.height != height || (t->metal.usage & usage) != usage) {
                s.error(ErrorCode::invalid_value, command, std::format("texture '{}' must be {} {}x{}{}", t->desc.label, to_string(format), width, height,
                        (t->metal.usage & usage) != usage ? "; its usage flags are missing one the scaler needs" : ""));
                return nullptr;
            }
            return s.use(t, command, use) ? t : nullptr;
        };
        const id<MTL4FXTemporalScaler> scaler = upscaler->metal;
        const auto color = fetch(in.color, d.color, d.input_width, d.input_height, Use::compute_read, scaler.colorTextureUsage);
        const auto depth = fetch(in.depth, d.depth, d.input_width, d.input_height, Use::compute_read, scaler.depthTextureUsage);
        const auto motion = fetch(in.motion, d.motion, d.input_width, d.input_height, Use::compute_read, scaler.motionTextureUsage);
        const auto output = fetch(in.output, d.output, d.output_width, d.output_height, Use::compute_write, scaler.outputTextureUsage);
        const auto exposure = in.exposure ? fetch(in.exposure, Format::r16_float, 1, 1, Use::compute_read, MTLTextureUsageShaderRead) : nullptr;
        if (!color || !depth || !motion || !output || (in.exposure && !exposure)) return;

        // MetalFX encodes its own passes. Its fence is the documented way to order them (the validation layer rejects a
        // scaler without one), and the barriers extend that order to everything before and after.
        s.add_barrier(MTLStageAll, MTLStageAll);
        const id<MTL4ComputeCommandEncoder> before = s.compute(command, 0);
        if (before == nil) return;
        if (!s.wait_here()) return;
        const std::lock_guard lock(s.device->submit_mutex);  // the scaler object holds the inputs as mutable state
        if (!upscaler->failure.empty()) return s.error(ErrorCode::conflict, command, "this upscaler cannot be used any more: " + upscaler->failure);
        [before updateFence:upscaler->fence afterEncoderStages:kComputeStages];
        s.close_encoder();
        scaler.colorTexture = color->metal;
        scaler.depthTexture = depth->metal;
        scaler.motionTexture = motion->metal;
        scaler.outputTexture = output->metal;
        scaler.exposureTexture = exposure ? exposure->metal : nil;
        scaler.inputContentWidth = d.input_width;
        scaler.inputContentHeight = d.input_height;
        scaler.jitterOffsetX = -in.jitter[0];
        scaler.jitterOffsetY = -in.jitter[1];
        scaler.motionVectorScaleX = in.motion_scale[0];
        scaler.motionVectorScaleY = in.motion_scale[1];
        scaler.depthReversed = in.reversed_depth;
        scaler.reset = in.reset;
        scaler.fence = upscaler->fence;
        upscaler->failure = s.encode(*upscaler);
        if (!upscaler->failure.empty()) return s.error(ErrorCode::internal, command, upscaler->failure);
        s.add_barrier(MTLStageAll, MTLStageAll);
        const id<MTL4ComputeCommandEncoder> after = s.compute(command, 0);
        [after waitForFence:upscaler->fence beforeEncoderStages:kComputeStages];
        if (!s.wait_here()) return;
        s.add_barrier(MTLStageAll, MTLStageAll);
    }
}

}  // namespace aether::rhi
