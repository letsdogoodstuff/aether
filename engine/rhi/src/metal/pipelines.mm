#include <algorithm>
#include <charconv>
#include <format>

#include "internal.h"

namespace aether::rhi {
namespace detail {

Errors metal_errors(NSError* error, std::string_view what) {
    const std::string text = error != nil ? error.localizedDescription.UTF8String : "no details from Metal";
    Errors errors;
    std::size_t begin = 0;
    while (begin < text.size()) {
        const std::size_t end = std::min(text.find('\n', begin), text.size());
        const std::string_view line(text.data() + begin, end - begin);
        begin = end + 1;
        // "<file>:<line>:<column>: error: <message>"; Slang's #line directives make the file a .slang file.
        constexpr std::string_view marker = ": error: ";
        const std::size_t at = line.find(marker);
        if (at == std::string_view::npos || at == 0) continue;
        add_error(errors, {.code = ErrorCode::compile_failed, .message = std::string(line.substr(at + marker.size())), .path = std::string(line.substr(0, at))});
    }
    if (errors.empty()) errors.push_back({.code = ErrorCode::compile_failed, .message = std::format("{}: {}", what, text.substr(0, 2000))});
    return errors;
}

namespace {

// Runs an asynchronous MTL4Compiler call and waits for it. With API validation on, the synchronous calls return an
// NSError that is already freed (seen on macOS 26.6.1); these do not.
template <class T>
struct Compiled {
    T object = nil;
    NSError* error = nil;
};
template <class T, class Start>
Compiled<T> await(const Start& start) {
    __block Compiled<T> result;
    const dispatch_semaphore_t done = dispatch_semaphore_create(0);
    const auto turn = compile_turn();
    start(^(T object, NSError* error) {
      result.object = object;
      result.error = error;
      dispatch_semaphore_signal(done);
    });
    dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
    return result;
}

// Asked directly, an archive says with null that it does not have the pipeline. In MTL4CompilerTaskOptions it would be silent
// about it. Whether the driver still compiles something then is not documented, so it waits for its turn too.
template <class T, class Ask>
T from_ready(const Ask& ask) {
    const auto turn = compile_turn();
    return ask();
}

Result<id<MTLLibrary>> make_library(DeviceState& device, const ShaderProgram& program) {
    NSError* error = nil;
    id<MTLLibrary> library = nil;
    if (device.recorded != nil) {
        if (program.format != ShaderFormat::metallib) return bad(program.name, "only a metallib can be recorded, as metal-tt reads it from a file");
        const auto file = device.recorded_library(program);
        if (!file) return std::unexpected(file.error());
        library = [device.metal newLibraryWithURL:*file error:&error];
    } else if (program.format == ShaderFormat::metallib) {
        const dispatch_data_t data = dispatch_data_create(program.code.data(), program.code.size(), nullptr, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
        library = [device.metal newLibraryWithData:data error:&error];
    } else {
        MTL4LibraryDescriptor* d = [MTL4LibraryDescriptor new];
        d.source = ns(program.code);
        d.name = ns(program.name);
        d.options = [MTLCompileOptions new];
        d.options.languageVersion = MTLLanguageVersion4_0;
        const auto compiled = await<id<MTLLibrary>>([&](auto handler) { [device.compiler newLibraryWithDescriptor:d completionHandler:handler]; });
        library = compiled.object;
        error = compiled.error;
    }
    if (library == nil) return fail(metal_errors(error, std::format("shader '{}'", program.name)));
    return library;
}

MTL4LibraryFunctionDescriptor* function(id<MTLLibrary> library, std::string_view name) {
    MTL4LibraryFunctionDescriptor* f = [MTL4LibraryFunctionDescriptor new];
    f.library = library;
    f.name = ns(name);
    return f;
}

MTLSize size_of(const ShaderProgram& program, std::string_view entry) {
    const auto& size = program.entry_point(entry)->group_size;
    return MTLSizeMake(size[0], size[1], size[2]);
}

Result<void> check_indices(const ShaderProgram& program) {
    for (const ShaderBinding& b : program.bindings)
        if (b.native_index >= kVertexBufferIndex) return bad(b.name, "the binding index is reserved for vertex data");
    return {};
}

MTLVertexFormat vertex_format(Format format) {
    return format == Format::r32_float    ? MTLVertexFormatFloat
           : format == Format::rg32_float ? MTLVertexFormatFloat2
           : format == Format::rgba32_float ? MTLVertexFormatFloat4
                                            : MTLVertexFormatUChar4Normalized;
}

void set_blend(MTL4RenderPipelineColorAttachmentDescriptor* c, BlendMode mode) {
    if (mode == BlendMode::opaque) return;
    c.blendingState = MTL4BlendStateEnabled;
    c.sourceRGBBlendFactor = mode == BlendMode::alpha ? MTLBlendFactorSourceAlpha : MTLBlendFactorOne;
    c.sourceAlphaBlendFactor = MTLBlendFactorOne;
    c.destinationRGBBlendFactor = c.destinationAlphaBlendFactor = mode == BlendMode::additive ? MTLBlendFactorOne : MTLBlendFactorOneMinusSourceAlpha;
}

}  // namespace

std::unique_lock<std::mutex> compile_turn() {
    static std::mutex turns;
    return std::unique_lock(turns);
}

Result<std::shared_ptr<Pipeline>> DeviceState::make_pipeline(const ShaderProgram& program, const GraphicsPipelineDesc& desc) {
    @autoreleasepool {
        if (auto ok = check_indices(program); !ok) return std::unexpected(std::move(ok.error()));
        auto library = make_library(*this, program);
        if (!library) return std::unexpected(std::move(library.error()));
        auto pipeline = std::make_shared<Pipeline>();
        MTL4LibraryFunctionDescriptor* const fragment = desc.fragment.empty() ? nil : function(*library, desc.fragment);
        const auto set_colors = [&](MTL4RenderPipelineColorAttachmentDescriptorArray* colors) {
            for (std::size_t i = 0; i < desc.colors.size(); ++i) {
                colors[i].pixelFormat = to_metal(desc.colors[i].format);
                set_blend(colors[i], desc.colors[i].blend);
            }
        };

        MTL4PipelineDescriptor* descriptor = nil;
        if (!desc.mesh.empty()) {
            MTL4MeshRenderPipelineDescriptor* d = [MTL4MeshRenderPipelineDescriptor new];
            pipeline->group_size = size_of(program, desc.mesh);
            d.meshFunctionDescriptor = function(*library, desc.mesh);
            d.requiredThreadsPerMeshThreadgroup = pipeline->group_size;
            if (!desc.amplification.empty()) {
                pipeline->object_group_size = size_of(program, desc.amplification);
                d.objectFunctionDescriptor = function(*library, desc.amplification);
                d.requiredThreadsPerObjectThreadgroup = pipeline->object_group_size;
            }
            d.fragmentFunctionDescriptor = fragment;
            set_colors(d.colorAttachments);
            descriptor = d;
        } else {
            MTL4RenderPipelineDescriptor* d = [MTL4RenderPipelineDescriptor new];
            d.vertexFunctionDescriptor = function(*library, desc.vertex);
            d.fragmentFunctionDescriptor = fragment;
            if (!desc.vertex_attributes.empty()) {
                MTLVertexDescriptor* v = [MTLVertexDescriptor vertexDescriptor];
                for (std::size_t i = 0; i < desc.vertex_attributes.size(); ++i) {
                    v.attributes[i].format = vertex_format(desc.vertex_attributes[i].format);
                    v.attributes[i].offset = desc.vertex_attributes[i].offset;
                    v.attributes[i].bufferIndex = kVertexBufferIndex;
                }
                v.layouts[kVertexBufferIndex].stride = desc.vertex_stride;
                d.vertexDescriptor = v;
            }
            d.inputPrimitiveTopology = desc.topology == Topology::triangles ? MTLPrimitiveTopologyClassTriangle
                                       : desc.topology == Topology::lines   ? MTLPrimitiveTopologyClassLine
                                                                            : MTLPrimitiveTopologyClassPoint;
            set_colors(d.colorAttachments);
            descriptor = d;
        }
        descriptor.label = ns(desc.label);
        pipeline->render = from_ready<id<MTLRenderPipelineState>>([&] { return [ready newRenderPipelineStateWithDescriptor:descriptor error:nil]; });
        pipeline->ready = pipeline->render != nil;
        if (!pipeline->ready) {
            const auto compiled = await<id<MTLRenderPipelineState>>([&](auto handler) {
                [compiler newRenderPipelineStateWithDescriptor:descriptor compilerTaskOptions:nil completionHandler:handler];
            });
            pipeline->render = compiled.object;
            if (pipeline->render == nil) return fail(metal_errors(compiled.error, std::format("pipeline '{}'", desc.label)));
        }
        if (desc.depth != Format::undefined) {
            MTLDepthStencilDescriptor* d = [MTLDepthStencilDescriptor new];
            d.depthCompareFunction = to_metal(desc.depth_compare);
            d.depthWriteEnabled = desc.depth_write;
            pipeline->depth = [metal newDepthStencilStateWithDescriptor:d];
        }
        return pipeline;
    }
}

Result<std::shared_ptr<Pipeline>> DeviceState::make_pipeline(const ShaderProgram& program, const ComputePipelineDesc& desc) {
    @autoreleasepool {
        const IntersectionDesc& intersection = desc.intersection;
        if (auto ok = check_indices(program); !ok) return std::unexpected(std::move(ok.error()));
        auto library = make_library(*this, program);
        if (!library) return std::unexpected(std::move(library.error()));
        auto pipeline = std::make_shared<Pipeline>();
        pipeline->group_size = size_of(program, desc.entry);
        MTL4ComputePipelineDescriptor* d = [MTL4ComputePipelineDescriptor new];
        d.label = ns(desc.label);
        d.computeFunctionDescriptor = function(*library, desc.entry);
        d.requiredThreadsPerThreadgroup = pipeline->group_size;
        if (!intersection.function.empty()) {
            if (![(*library).functionNames containsObject:ns(intersection.function)])
                return bad("intersection.function", std::format("shader '{}' has no intersection function '{}'", program.name, intersection.function));
            d.staticLinkingDescriptor = [MTL4StaticLinkingDescriptor new];
            d.staticLinkingDescriptor.functionDescriptors = @[ function(*library, intersection.function) ];
        }
        pipeline->compute = from_ready<id<MTLComputePipelineState>>([&] { return [ready newComputePipelineStateWithDescriptor:d error:nil]; });
        pipeline->ready = pipeline->compute != nil;
        if (!pipeline->ready) {
            const auto compiled = await<id<MTLComputePipelineState>>([&](auto handler) {
                [compiler newComputePipelineStateWithDescriptor:d compilerTaskOptions:nil completionHandler:handler];
            });
            pipeline->compute = compiled.object;
            if (pipeline->compute == nil) return fail(metal_errors(compiled.error, std::format("pipeline '{}'", desc.label)));
        }
        if (intersection.function.empty()) return pipeline;

        MTLIntersectionFunctionTableDescriptor* t = [MTLIntersectionFunctionTableDescriptor new];
        t.functionCount = 1;  // all geometry uses entry 0, as no table offsets are set
        pipeline->table = [pipeline->compute newIntersectionFunctionTableWithDescriptor:t];
        const id<MTLFunctionHandle> handle = [pipeline->compute functionHandleWithName:ns(intersection.function)];
        if (pipeline->table == nil || handle == nil) return fail(ErrorCode::internal, "Metal refused the intersection function table");
        [pipeline->table setFunction:handle atIndex:0];
        if (intersection.arguments) {
            pipeline->table_arguments = buffers.get(intersection.arguments);
            if (!pipeline->table_arguments || intersection.arguments_offset >= pipeline->table_arguments->desc.size || intersection.arguments_offset % 4 != 0)
                return bad("intersection.arguments", "stale buffer handle, or offset unaligned or outside the buffer");
            if (pipeline->table_arguments->desc.memory == MemoryType::readback) return bad("intersection.arguments", "shaders cannot use a readback buffer");
            [pipeline->table setBuffer:pipeline->table_arguments->metal offset:intersection.arguments_offset atIndex:0];
        }
        pipeline->table_allocation = allocate(pipeline->table, MemoryCategory::acceleration_structure, pipeline->table.allocatedSize);
        return pipeline;
    }
}

Result<std::shared_ptr<Accel>> DeviceState::make_blas(const BlasDesc& desc, std::span<const std::shared_ptr<Buffer>> inputs) {
    @autoreleasepool {
        NSMutableArray* geometry = [NSMutableArray new];
        auto input = inputs.begin();
        for (const TriangleGeometry& t : desc.triangles) {
            MTL4AccelerationStructureTriangleGeometryDescriptor* g = [MTL4AccelerationStructureTriangleGeometryDescriptor new];
            g.vertexBuffer = MTL4BufferRangeMake((*input++)->address() + t.vertex_offset, std::uint64_t{t.vertex_stride} * (t.vertex_count - 1) + 12);
            g.vertexFormat = MTLAttributeFormatFloat3;
            g.vertexStride = t.vertex_stride;
            g.triangleCount = t.triangle_count;
            g.opaque = t.opaque;
            if (t.indices) {
                g.indexBuffer = MTL4BufferRangeMake((*input++)->address() + t.index_offset, std::uint64_t{t.triangle_count} * 3 * (t.index_type == IndexType::u32 ? 4 : 2));
                g.indexType = t.index_type == IndexType::u32 ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16;
            }
            [geometry addObject:g];
        }
        for (const BoxGeometry& b : desc.boxes) {
            MTL4AccelerationStructureBoundingBoxGeometryDescriptor* g = [MTL4AccelerationStructureBoundingBoxGeometryDescriptor new];
            g.boundingBoxBuffer = MTL4BufferRangeMake((*input++)->address() + b.offset, std::uint64_t{b.stride} * (b.count - 1) + 24);
            g.boundingBoxStride = b.stride;
            g.boundingBoxCount = b.count;
            g.opaque = b.opaque;
            [geometry addObject:g];
        }
        MTL4PrimitiveAccelerationStructureDescriptor* d = [MTL4PrimitiveAccelerationStructureDescriptor new];
        d.geometryDescriptors = geometry;
        d.usage = (desc.allow_refit ? MTLAccelerationStructureUsageRefit : MTLAccelerationStructureUsageNone) |
                  (desc.fast_build ? MTLAccelerationStructureUsagePreferFastBuild : MTLAccelerationStructureUsageNone);
        const MTLAccelerationStructureSizes sizes = [metal accelerationStructureSizesWithDescriptor:d];
        auto accel = make_accel(sizes.accelerationStructureSize, desc.label);
        if (!accel) return accel;
        (*accel)->geometry = d;
        (*accel)->build_scratch = sizes.buildScratchBufferSize;
        (*accel)->refit_scratch = sizes.refitScratchBufferSize;
        if ((*accel)->build_scratch > kPooledScratch) {
            auto space = make_buffer({.size = (*accel)->build_scratch, .category = MemoryCategory::staging, .label = "scratch"});
            if (space) (*accel)->first_scratch = std::move(*space);  // otherwise the build asks again, and says so
        }
        return accel;
    }
}

Result<std::shared_ptr<Accel>> DeviceState::make_tlas(const TlasDesc& desc) {
    @autoreleasepool {
        const MTLAccelerationStructureSizes sizes = [metal accelerationStructureSizesWithDescriptor:instance_descriptor(desc, desc.max_instances, 0)];
        auto accel = make_accel(sizes.accelerationStructureSize, desc.label);
        if (!accel) return accel;
        (*accel)->build_scratch = sizes.buildScratchBufferSize;
        (*accel)->refit_scratch = sizes.refitScratchBufferSize;
        return accel;
    }
}

MTL4InstanceAccelerationStructureDescriptor* instance_descriptor(const TlasDesc& desc, std::uint32_t count, MTLGPUAddress address) {
    MTL4InstanceAccelerationStructureDescriptor* d = [MTL4InstanceAccelerationStructureDescriptor new];
    d.instanceDescriptorType = MTLAccelerationStructureInstanceDescriptorTypeIndirect;
    d.instanceDescriptorStride = sizeof(MTLIndirectAccelerationStructureInstanceDescriptor);
    d.instanceDescriptorBuffer = MTL4BufferRangeMake(address, d.instanceDescriptorStride * count);
    d.instanceCount = count;
    d.usage = desc.allow_refit ? MTLAccelerationStructureUsageRefit : MTLAccelerationStructureUsageNone;
    return d;
}

Result<std::shared_ptr<Accel>> DeviceState::make_accel(std::uint64_t size, std::string_view label) {
    auto accel = std::make_shared<Accel>();
    accel->metal = [metal newAccelerationStructureWithSize:size];
    if (accel->metal == nil)
        return fail(Error{.code = ErrorCode::limit_exceeded, .message = std::format("out of memory for acceleration structure '{}' of {} bytes", label, size)});
    accel->metal.label = ns(label);
    accel->allocation = allocate(accel->metal, MemoryCategory::acceleration_structure, accel->metal.allocatedSize);
    return accel;
}

}  // namespace detail

using namespace detail;

Result<Descriptor> Device::intersection_table(PipelineHandle handle) {
    const auto pipeline = state_->pipelines.get(handle);
    if (!pipeline || pipeline->table == nil)
        return state_->failure("intersection table", Error{.code = ErrorCode::not_found, .message = "stale pipeline, or it has no intersection functions"});
    return Descriptor{pipeline->table.gpuResourceID._impl};
}

Result<Descriptor> Device::tlas_descriptor(AccelHandle handle) {
    const auto accel = state_->accels.get(handle);
    if (!accel || !accel->top_level) return state_->failure("TLAS descriptor", Error{.code = ErrorCode::not_found, .message = "stale handle, or not a top-level structure"});
    return Descriptor{accel->metal.gpuResourceID._impl};
}

}  // namespace aether::rhi
