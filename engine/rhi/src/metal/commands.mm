#include <algorithm>
#include <cstring>
#include <format>

#include "internal.h"

namespace aether::rhi {
namespace detail {
namespace {

constexpr MTLStages kComputeStages = MTLStageDispatch | MTLStageBlit | MTLStageAccelerationStructure;
constexpr MTLStages kGeometryStages = MTLStageVertex | MTLStageObject | MTLStageMesh;
constexpr MTLStages kRenderStages = kGeometryStages | MTLStageFragment | MTLStageTile;
constexpr std::array<MTLStages, 5> kStageGroups{kGeometryStages, MTLStageFragment | MTLStageTile, MTLStageDispatch, MTLStageBlit, MTLStageAccelerationStructure};

MTLLoadAction load_action(LoadOp op) {
    return op == LoadOp::load ? MTLLoadActionLoad : op == LoadOp::clear ? MTLLoadActionClear : MTLLoadActionDontCare;
}
MTLStoreAction store_action(StoreOp op) { return op == StoreOp::store ? MTLStoreActionStore : MTLStoreActionDontCare; }
MTLSize size_of(const DispatchArgs& groups) { return MTLSizeMake(groups.x, groups.y, groups.z); }
MTLSize size_of(const Region& r) { return MTLSizeMake(r.width, r.height, 1); }
NSUInteger layer_of(const Texture& t, const Region& r) { return t.desc.kind == TextureKind::d3 ? 0 : r.slice; }
MTLOrigin origin_of(const Texture& t, const Region& r) { return MTLOriginMake(0, 0, t.desc.kind == TextureKind::d3 ? r.slice : 0); }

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

bool CommandState::open() {
    @autoreleasepool {
        recorder->buffer.label = ns(label);
        [recorder->buffer beginCommandBufferWithAllocator:recorder->allocator];
        return true;
    }
}

void CommandState::close() {
    @autoreleasepool {
        if (errors.empty() && barrier_from != 0) compute("submit", 0);
        close_encoder();
        [recorder->buffer endCommandBuffer];
    }
}

void CommandState::abandon() {
    if (finished) return;
    @autoreleasepool {
        close_encoder();
        [recorder->buffer endCommandBuffer];
    }
}

// ---- encoders, barriers, timers

void CommandState::order(Use before, Use after) { add_barrier(before == Use::none ? MTLStageAll : to_metal(before), to_metal(after)); }
void CommandState::transition(const Texture&, Use before, Use after, std::uint32_t, std::uint32_t) { order(before, after); }  // Metal has no layouts
void CommandState::take_over(const Texture&, Use previous, Use after) {
    add_barrier(previous == Use::none ? MTLStageAll : to_metal(previous), to_metal(after), true);
}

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
    if (!outside(command)) return nil;
    if (compute_encoder == nil || encoder_done) {
        close_encoder();
        compute_encoder = [recorder->buffer computeCommandEncoder];
        compute_encoder.label = ns(open_passes.empty() ? label : passes[open_passes.back()].name);
        [compute_encoder setArgumentTable:recorder->table];
    }
    if (device->full_barriers) add_barrier(MTLStageAll, MTLStageAll);
    flush_barrier(compute_encoder, kComputeStages);
    worked(stage);
    start_passes();
    encoder_used = true;
    return compute_encoder;
}

void CommandState::expect_pass(std::uint32_t index) {
    if (index % kPassesPerChunk == 0) recorder->chunks.push_back(device->take_chunk());
}

void CommandState::take_timestamp(std::uint32_t index) {
    @autoreleasepool {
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
}

// In-encoder timestamps: in the Metal 4 probe, command-buffer ones misplaced pass boundaries by over 10%. Each pass has
// encoders of its own, so the relaxed granularity is as accurate here as the precise one, which costs about 17 us per pass.
bool CommandState::timestamp(std::uint32_t index) {
    const std::uint32_t chunk = recorder->chunks[index / (kPassesPerChunk * 2)];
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

// ---- binding

void CommandState::set_pipeline(const Pipeline& p) {
    if (p.is_compute) return;  // compute state is set by dispatch, once an encoder exists
    const GraphicsPipelineDesc& d = p.graphics;
    [render_encoder setRenderPipelineState:p.render];
    if (p.depth != nil) [render_encoder setDepthStencilState:p.depth];
    [render_encoder setCullMode:d.cull == CullMode::none ? MTLCullModeNone : d.cull == CullMode::front ? MTLCullModeFront : MTLCullModeBack];
    [render_encoder setFrontFacingWinding:d.front_counter_clockwise ? MTLWindingCounterClockwise : MTLWindingClockwise];
}

bool CommandState::set_block(std::uint32_t slot, std::span<const std::byte> data) {
    @autoreleasepool {
        const BumpAllocator::Slice slice = upload(data.size(), "bind_block");
        if (!slice.buffer) return false;
        std::memcpy(slice.data(), data.data(), data.size());
        [recorder->table setAddress:slice.address() atIndex:pipeline->bindings[slot].native_index];
        return true;
    }
}

bool CommandState::set_buffer(std::uint32_t slot, const Buffer& buffer, std::uint64_t offset) {
    [recorder->table setAddress:buffer.address() + offset atIndex:pipeline->bindings[slot].native_index];
    return true;
}

void CommandState::set_accel(std::uint32_t slot, const Accel& tlas) {
    [recorder->table setResource:tlas.metal.gpuResourceID atBufferIndex:pipeline->bindings[slot].native_index];
}

// ---- compute

void CommandState::run_dispatch(DispatchArgs groups) {
    @autoreleasepool {
        const id<MTL4ComputeCommandEncoder> encoder = compute("dispatch", MTLStageDispatch);
        [encoder setComputePipelineState:pipeline->compute];
        [encoder dispatchThreadgroups:size_of(groups) threadsPerThreadgroup:pipeline->group_size];
    }
}

void CommandState::run_dispatch(const Indirect& groups) {
    @autoreleasepool {
        const id<MTL4ComputeCommandEncoder> encoder = compute("dispatch_indirect", 0);  // there may be no groups
        [encoder setComputePipelineState:pipeline->compute];
        [encoder dispatchThreadgroupsWithIndirectBuffer:groups.buffer->address() + groups.offset threadsPerThreadgroup:pipeline->group_size];
    }
}

// ---- graphics

bool CommandState::open_rendering(const RenderingDesc& desc, const std::vector<Target>& colors, const Target& depth) {
    @autoreleasepool {
        MTL4RenderPassDescriptor* pass = [MTL4RenderPassDescriptor new];
        const auto attach = [](MTLRenderPassAttachmentDescriptor* a, const Target& t, LoadOp load, StoreOp store) {
            a.texture = t.texture->metal;
            a.level = t.mip;
            if (t.texture->desc.kind == TextureKind::d3) a.depthPlane = t.layer;
            else a.slice = t.layer;
            a.loadAction = load_action(load);
            a.storeAction = store_action(store);
        };
        for (std::size_t i = 0; i < colors.size(); ++i) {
            const ColorAttachment& c = desc.colors[i];
            attach(pass.colorAttachments[i], colors[i], c.load, c.store);
            const auto clear = [&](std::size_t n) { return static_cast<double>(c.clear[n]); };
            pass.colorAttachments[i].clearColor = MTLClearColorMake(clear(0), clear(1), clear(2), clear(3));
        }
        if (depth.texture) {
            attach(pass.depthAttachment, depth, desc.depth.load, desc.depth.store);
            pass.depthAttachment.clearDepth = static_cast<double>(desc.depth.clear);
        }
        close_encoder();
        render_encoder = [recorder->buffer renderCommandEncoderWithDescriptor:pass];
        if (render_encoder == nil) {
            error(ErrorCode::internal, "begin_rendering", "Metal refused the render pass");
            return false;
        }
        render_encoder.label = ns(open_passes.empty() ? label : passes[open_passes.back()].name);
        [render_encoder setArgumentTable:recorder->table atStages:MTLRenderStageVertex | MTLRenderStageFragment | MTLRenderStageObject | MTLRenderStageMesh];
        if (device->full_barriers) add_barrier(MTLStageAll, MTLStageAll);
        flush_barrier(render_encoder, kRenderStages);
        start_passes();
        encoder_used = true;
        drawn = false;
        return true;
    }
}

void CommandState::set(const Viewport& v) {
    [render_encoder setViewport:MTLViewport{static_cast<double>(v.x), static_cast<double>(v.y), static_cast<double>(v.width),
                                            static_cast<double>(v.height), static_cast<double>(v.min_depth), static_cast<double>(v.max_depth)}];
}

void CommandState::set(const Rect& r) { [render_encoder setScissorRect:MTLScissorRect{r.x, r.y, r.width, r.height}]; }

void CommandState::set_vertices(const Buffer& buffer, std::uint64_t offset) { [recorder->table setAddress:buffer.address() + offset atIndex:kVertexBufferIndex]; }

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
Indices indices(const CommandState& s) {
    const bool wide = s.index_type == IndexType::u32;
    return Indices{wide ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16, s.index_buffer->address() + s.index_offset,
                   s.index_buffer->desc.size - s.index_offset, wide ? 4u : 2u};
}
}  // namespace

void CommandState::run(const DrawArgs& a) {
    worked(kRenderStages);
    [render_encoder drawPrimitives:primitive(*pipeline) vertexStart:a.first_vertex vertexCount:a.vertex_count
                     instanceCount:a.instance_count baseInstance:a.first_instance];
}

void CommandState::run(const DrawIndexedArgs& a) {
    const Indices i = indices(*this);
    const std::uint64_t offset = a.first_index * i.size;
    worked(kRenderStages);
    [render_encoder drawIndexedPrimitives:primitive(*pipeline) indexCount:a.index_count indexType:i.type indexBuffer:i.address + offset
                        indexBufferLength:i.length - offset instanceCount:a.instance_count baseVertex:a.vertex_offset baseInstance:a.first_instance];
}

void CommandState::run_mesh(DispatchArgs groups) {
    worked(kRenderStages);
    [render_encoder drawMeshThreadgroups:size_of(groups) threadsPerObjectThreadgroup:pipeline->object_group_size threadsPerMeshThreadgroup:pipeline->group_size];
}

void CommandState::run(const Indirect& a) {
    for (std::uint32_t i = 0; i < a.count; ++i)
        [render_encoder drawPrimitives:primitive(*pipeline) indirectBuffer:a.buffer->address() + a.offset + i * sizeof(DrawArgs)];
}

void CommandState::run_indexed(const Indirect& a) {
    const Indices i = indices(*this);
    for (std::uint32_t n = 0; n < a.count; ++n)
        [render_encoder drawIndexedPrimitives:primitive(*pipeline) indexType:i.type indexBuffer:i.address indexBufferLength:i.length
                               indirectBuffer:a.buffer->address() + a.offset + n * sizeof(DrawIndexedArgs)];
}

void CommandState::run_mesh(const Indirect& a) {
    [render_encoder drawMeshThreadgroupsWithIndirectBuffer:a.buffer->address() + a.offset threadsPerObjectThreadgroup:pipeline->object_group_size
                                 threadsPerMeshThreadgroup:pipeline->group_size];
}

// ---- copies

void CommandState::copy(const Buffer& from, std::uint64_t from_offset, const Buffer& to, std::uint64_t to_offset, std::uint64_t size) {
    @autoreleasepool { [compute("copy_buffer", MTLStageBlit) copyFromBuffer:from.metal sourceOffset:from_offset toBuffer:to.metal destinationOffset:to_offset size:size]; }
}

void CommandState::fill(const Buffer& buffer, std::uint64_t offset, std::uint64_t size, std::uint8_t value) {
    @autoreleasepool { [compute("fill_buffer", MTLStageBlit) fillBuffer:buffer.metal range:NSMakeRange(offset, size) value:value]; }
}

void CommandState::copy(const Buffer& from, std::uint64_t offset, std::uint64_t pitch, const Texture& to, const Region& r) {
    @autoreleasepool {
        [compute("upload_texture", MTLStageBlit) copyFromBuffer:from.metal sourceOffset:offset sourceBytesPerRow:pitch sourceBytesPerImage:0 sourceSize:size_of(r)
                                                      toTexture:to.metal destinationSlice:layer_of(to, r) destinationLevel:r.mip destinationOrigin:origin_of(to, r)];
    }
}

void CommandState::copy(const Texture& from, const Texture& to) {
    @autoreleasepool { [compute("copy_texture", MTLStageBlit) copyFromTexture:from.metal toTexture:to.metal]; }
}

void CommandState::copy(const Texture& from, const Region& r, const Buffer& to, std::uint64_t offset, std::uint64_t pitch) {
    @autoreleasepool {
        [compute("copy_texture_to_buffer", MTLStageBlit) copyFromTexture:from.metal sourceSlice:layer_of(from, r) sourceLevel:r.mip sourceOrigin:origin_of(from, r) sourceSize:size_of(r)
                                                                toBuffer:to.metal destinationOffset:offset destinationBytesPerRow:pitch destinationBytesPerImage:0];
    }
}

// ---- acceleration structures

NativeInstance native_instance(const TlasInstance& in, const Accel& blas) {
    NativeInstance d{};
    for (std::size_t c = 0; c < 4; ++c) d.transformationMatrix.columns[c] = MTLPackedFloat3Make(in.transform[c], in.transform[4 + c], in.transform[8 + c]);
    d.mask = in.mask;
    d.userID = in.id;
    d.accelerationStructureID = blas.metal.gpuResourceID;
    return d;
}

namespace {
MTL4BufferRange range(const BumpAllocator::Slice& s) { return MTL4BufferRangeMake(s.address(), s.buffer->desc.size - s.offset); }
}  // namespace

void CommandState::build(const Accel& blas, const BumpAllocator::Slice& scratch, bool refit) {
    @autoreleasepool {
        const id<MTL4ComputeCommandEncoder> encoder = accel_encoder(refit ? "refit_blas" : "build_blas");
        if (refit) [encoder refitAccelerationStructure:blas.metal descriptor:blas.geometry destination:nil scratchBuffer:range(scratch)];
        else [encoder buildAccelerationStructure:blas.metal descriptor:blas.geometry scratchBuffer:range(scratch)];
    }
}

void CommandState::build(const Accel& tlas, std::uint32_t count, const BumpAllocator::Slice& instances, const BumpAllocator::Slice& scratch, bool refit) {
    @autoreleasepool {
        const id<MTL4ComputeCommandEncoder> encoder = accel_encoder(refit ? "refit_tlas" : "build_tlas");
        MTL4InstanceAccelerationStructureDescriptor* d = instance_descriptor(tlas.tlas, count, instances.address());
        if (refit) [encoder refitAccelerationStructure:tlas.metal descriptor:d destination:nil scratchBuffer:range(scratch)];
        else [encoder buildAccelerationStructure:tlas.metal descriptor:d scratchBuffer:range(scratch)];
    }
}

void CommandState::measure(const Accel& blas, const std::shared_ptr<Buffer>& size) {
    @autoreleasepool { [accel_encoder("query_compacted_size") writeCompactedAccelerationStructureSize:blas.metal toBuffer:MTL4BufferRangeMake(size->address(), 8)]; }
}

void CommandState::compact(const Accel& from, const Accel& to) {
    @autoreleasepool { [accel_encoder("compact_blas") copyAndCompactAccelerationStructure:from.metal toAccelerationStructure:to.metal]; }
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

}  // namespace detail

using namespace detail;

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
        if (*upscaler->stuck) {
            const id<MTL4FXTemporalScaler> fresh = s.device->make_scaler(d);
            if (fresh == nil) return s.error(ErrorCode::internal, command, "no scaler in place of one whose commands were dropped");
            s.held.emplace_back(nullptr, [old = upscaler->metal](void*) {});
            upscaler->metal = fresh;
            *upscaler->stuck = false;
        }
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
        s.held.emplace_back(nullptr, [sent = s.sent, stuck = upscaler->stuck](void*) {
            if (!*sent) *stuck = true;
        });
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
