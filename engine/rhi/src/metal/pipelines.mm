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

Result<id<MTLLibrary>> make_library(DeviceState& device, const ShaderProgram& program) {
    if (program.format == ShaderFormat::dxil) return fail(Error{.code = ErrorCode::invalid_value, .message = std::format("shader '{}' was compiled for D3D12, not for Metal", program.name), .path = "format"});
    NSError* error = nil;
    id<MTLLibrary> library = nil;
    if (program.format == ShaderFormat::metallib) {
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

std::unexpected<Errors> bad(std::string_view path, std::string message) {
    return fail(Error{.code = ErrorCode::invalid_value, .message = std::move(message), .path = std::string(path)});
}

MTLSize size_of(const ShaderEntryPoint& entry) {
    return MTLSizeMake(entry.group_size[0], entry.group_size[1], entry.group_size[2]);
}

Result<const ShaderEntryPoint*> find(const ShaderProgram& program, std::string_view name, ShaderStage stage) {
    const ShaderEntryPoint* entry = program.entry_point(name);
    if (entry == nullptr) return bad(to_string(stage), std::format("shader '{}' has no entry point '{}'", program.name, name));
    if (entry->stage != stage)
        return bad(to_string(stage), std::format("entry point '{}' is a {} shader, not {}", name, to_string(entry->stage), to_string(stage)));
    return entry;
}

Result<void> check_bindings(const ShaderProgram& program) {
    if (program.bindings.size() > kMaxBindings)
        return bad("bindings", std::format("shader '{}' has {} global parameters, at most {} fit", program.name, program.bindings.size(), kMaxBindings));
    for (const ShaderBinding& b : program.bindings)
        if (b.native_index >= kVertexBufferIndex) return bad(b.name, "the binding index is reserved for vertex data");
    return {};
}

Result<MTLVertexFormat> vertex_format(Format format) {
    switch (format) {
        case Format::r32_float: return MTLVertexFormatFloat;
        case Format::rg32_float: return MTLVertexFormatFloat2;
        case Format::rgba32_float: return MTLVertexFormatFloat4;
        case Format::rgba8_unorm: return MTLVertexFormatUChar4Normalized;
        default: return bad("vertex_attributes", std::format("{} is not a vertex format", to_string(format)));
    }
}

void set_blend(MTL4RenderPipelineColorAttachmentDescriptor* c, BlendMode mode) {
    if (mode == BlendMode::opaque) return;
    c.blendingState = MTL4BlendStateEnabled;
    c.sourceRGBBlendFactor = mode == BlendMode::alpha ? MTLBlendFactorSourceAlpha : MTLBlendFactorOne;
    c.sourceAlphaBlendFactor = MTLBlendFactorOne;
    c.destinationRGBBlendFactor = c.destinationAlphaBlendFactor = mode == BlendMode::additive ? MTLBlendFactorOne : MTLBlendFactorOneMinusSourceAlpha;
}

Result<std::shared_ptr<Pipeline>> make_graphics(DeviceState& device, const ShaderProgram& program, const GraphicsPipelineDesc& desc) {
    const bool mesh = !desc.mesh.empty();
    if (mesh == !desc.vertex.empty()) return bad("vertex", "name either a vertex or a mesh entry point");
    if (!mesh && !desc.amplification.empty()) return bad("amplification", "amplification needs a mesh entry point");
    if (mesh && !desc.vertex_attributes.empty()) return bad("vertex_attributes", "mesh pipelines have no vertex attributes");
    if (mesh)
        if (auto ok = device.need(Capability::mesh_shaders, "a mesh pipeline"); !ok) return std::unexpected(std::move(ok.error()));
    if (auto ok = check_bindings(program); !ok) return std::unexpected(std::move(ok.error()));
    if (desc.colors.size() > 8) return bad("colors", "at most 8 color targets");
    if (desc.depth != Format::undefined && !is_depth(desc.depth)) return bad("depth", "not a depth format");

    auto pipeline = std::make_shared<Pipeline>();
    pipeline->label = desc.label;
    pipeline->graphics = desc;
    pipeline->bindings = program.bindings;

    auto library = make_library(device, program);
    if (!library) return std::unexpected(std::move(library.error()));
    MTL4LibraryFunctionDescriptor* fragment = nil;
    if (!desc.fragment.empty()) {
        if (auto entry = find(program, desc.fragment, ShaderStage::fragment); !entry) return std::unexpected(std::move(entry.error()));
        fragment = function(*library, desc.fragment);
    }
    const auto set_colors = [&](MTL4RenderPipelineColorAttachmentDescriptorArray* colors) -> Result<void> {
        for (std::size_t i = 0; i < desc.colors.size(); ++i) {
            const Format format = desc.colors[i].format;
            if (is_depth(format) || is_block(format) || to_metal(format) == MTLPixelFormatInvalid) return bad("colors", std::format("{} is not a color format to render to", to_string(format)));
            if (is_integer(format) && desc.colors[i].blend != BlendMode::opaque) return bad("colors", std::format("{} cannot be blended", to_string(format)));
            colors[i].pixelFormat = to_metal(desc.colors[i].format);
            set_blend(colors[i], desc.colors[i].blend);
        }
        return {};
    };

    MTL4PipelineDescriptor* descriptor = nil;
    if (mesh) {
        MTL4MeshRenderPipelineDescriptor* d = [MTL4MeshRenderPipelineDescriptor new];
        auto entry = find(program, desc.mesh, ShaderStage::mesh);
        if (!entry) return std::unexpected(std::move(entry.error()));
        pipeline->group_size = size_of(**entry);
        d.meshFunctionDescriptor = function(*library, desc.mesh);
        d.requiredThreadsPerMeshThreadgroup = pipeline->group_size;
        if (!desc.amplification.empty()) {
            entry = find(program, desc.amplification, ShaderStage::amplification);
            if (!entry) return std::unexpected(std::move(entry.error()));
            pipeline->object_group_size = size_of(**entry);
            d.objectFunctionDescriptor = function(*library, desc.amplification);
            d.requiredThreadsPerObjectThreadgroup = pipeline->object_group_size;
        }
        d.fragmentFunctionDescriptor = fragment;
        if (auto ok = set_colors(d.colorAttachments); !ok) return std::unexpected(std::move(ok.error()));
        descriptor = d;
    } else {
        MTL4RenderPipelineDescriptor* d = [MTL4RenderPipelineDescriptor new];
        if (auto entry = find(program, desc.vertex, ShaderStage::vertex); !entry) return std::unexpected(std::move(entry.error()));
        d.vertexFunctionDescriptor = function(*library, desc.vertex);
        d.fragmentFunctionDescriptor = fragment;
        if (desc.vertex_attributes.size() > kMaxVertexAttributes) return bad("vertex_attributes", std::format("{} vertex attributes, at most {} are possible", desc.vertex_attributes.size(), kMaxVertexAttributes));
        if (!desc.vertex_attributes.empty()) {
            if (desc.vertex_stride % 4 != 0 || desc.vertex_stride > kMaxVertexStride)
                return bad("vertex_stride", std::format("{} is not a multiple of 4 up to {}", desc.vertex_stride, kMaxVertexStride));
            MTLVertexDescriptor* v = [MTLVertexDescriptor vertexDescriptor];
            for (std::size_t i = 0; i < desc.vertex_attributes.size(); ++i) {
                const VertexAttribute& a = desc.vertex_attributes[i];
                const auto format = vertex_format(a.format);
                if (!format) return std::unexpected(format.error());
                if (a.offset % 4 != 0) return bad("vertex_attributes", std::format("offset {} is not a multiple of 4", a.offset));
                if (std::uint64_t{a.offset} + bytes_per_pixel(a.format) > desc.vertex_stride) return bad("vertex_stride", "an attribute lies outside the stride");
                v.attributes[i].format = *format;
                v.attributes[i].offset = a.offset;
                v.attributes[i].bufferIndex = kVertexBufferIndex;
            }
            v.layouts[kVertexBufferIndex].stride = desc.vertex_stride;
            d.vertexDescriptor = v;
        }
        d.inputPrimitiveTopology = desc.topology == Topology::triangles ? MTLPrimitiveTopologyClassTriangle
                                   : desc.topology == Topology::lines   ? MTLPrimitiveTopologyClassLine
                                                                        : MTLPrimitiveTopologyClassPoint;
        if (auto ok = set_colors(d.colorAttachments); !ok) return std::unexpected(std::move(ok.error()));
        descriptor = d;
    }
    descriptor.label = ns(desc.label);
    const auto compiled = await<id<MTLRenderPipelineState>>([&](auto handler) {
        [device.compiler newRenderPipelineStateWithDescriptor:descriptor compilerTaskOptions:nil completionHandler:handler];
    });
    pipeline->render = compiled.object;
    if (pipeline->render == nil) return fail(metal_errors(compiled.error, std::format("pipeline '{}'", desc.label)));
    if (desc.depth != Format::undefined) {
        MTLDepthStencilDescriptor* d = [MTLDepthStencilDescriptor new];
        d.depthCompareFunction = to_metal(desc.depth_compare);
        d.depthWriteEnabled = desc.depth_write;
        pipeline->depth = [device.metal newDepthStencilStateWithDescriptor:d];
    }
    return pipeline;
}

Result<std::shared_ptr<Pipeline>> make_compute(DeviceState& device, const ShaderProgram& program, const ComputePipelineDesc& desc) {
    const IntersectionDesc& intersection = desc.intersection;
    if (!intersection.function.empty())
        if (auto ok = device.need(Capability::intersection_functions, "a pipeline with an intersection function"); !ok)
            return std::unexpected(std::move(ok.error()));
    if (auto ok = check_bindings(program); !ok) return std::unexpected(std::move(ok.error()));
    const auto entry = find(program, desc.entry, ShaderStage::compute);
    if (!entry) return std::unexpected(entry.error());

    auto pipeline = std::make_shared<Pipeline>();
    pipeline->label = desc.label;
    pipeline->bindings = program.bindings;
    pipeline->group_size = size_of(**entry);
    const NSUInteger threads = pipeline->group_size.width * pipeline->group_size.height * pipeline->group_size.depth;
    if (threads == 0 || threads > device.limits.max_threads_per_group)
        return bad("numthreads", std::format("{} threads per group, allowed is 1 to {}", threads, device.limits.max_threads_per_group));

    auto library = make_library(device, program);
    if (!library) return std::unexpected(std::move(library.error()));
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
    const auto compiled = await<id<MTLComputePipelineState>>([&](auto handler) {
        [device.compiler newComputePipelineStateWithDescriptor:d compilerTaskOptions:nil completionHandler:handler];
    });
    pipeline->compute = compiled.object;
    if (pipeline->compute == nil) return fail(metal_errors(compiled.error, std::format("pipeline '{}'", desc.label)));

    if (!intersection.function.empty()) {
        MTLIntersectionFunctionTableDescriptor* t = [MTLIntersectionFunctionTableDescriptor new];
        t.functionCount = 1;  // all geometry uses entry 0, as no table offsets are set
        pipeline->table = [pipeline->compute newIntersectionFunctionTableWithDescriptor:t];
        const id<MTLFunctionHandle> handle = [pipeline->compute functionHandleWithName:ns(intersection.function)];
        if (pipeline->table == nil || handle == nil) return fail(ErrorCode::internal, "Metal refused the intersection function table");
        [pipeline->table setFunction:handle atIndex:0];
        if (intersection.arguments) {
            pipeline->table_arguments = device.buffers.get(intersection.arguments);
            if (!pipeline->table_arguments || intersection.arguments_offset >= pipeline->table_arguments->desc.size || intersection.arguments_offset % 4 != 0)
                return bad("intersection.arguments", "stale buffer handle, or offset unaligned or outside the buffer");
            if (pipeline->table_arguments->desc.memory == MemoryType::readback) return bad("intersection.arguments", "shaders cannot use a readback buffer");
            [pipeline->table setBuffer:pipeline->table_arguments->metal offset:intersection.arguments_offset atIndex:0];
        }
        pipeline->table_allocation = std::make_unique<Allocation>(device, pipeline->table, MemoryCategory::acceleration_structure, pipeline->table.allocatedSize);
    }
    return pipeline;
}

// A buffer range used as geometry.
Result<std::shared_ptr<Buffer>> input(DeviceState& device, BufferHandle handle, std::uint64_t offset, std::uint64_t size, std::string_view path) {
    auto buffer = device.buffers.get(handle);
    if (!buffer) return fail(Error{.code = ErrorCode::not_found, .message = "stale or invalid buffer handle", .path = std::string(path)});
    if (buffer->desc.memory == MemoryType::readback) return bad(path, std::format("buffer '{}' is only for reading back", buffer->desc.label));
    if (offset % 4 != 0 || offset > buffer->desc.size || size > buffer->desc.size - offset)
        return bad(path, std::format("range {}+{} is unaligned or outside buffer '{}' of {} bytes", offset, size, buffer->desc.label, buffer->desc.size));
    return buffer;
}

Result<std::shared_ptr<Accel>> make_blas(DeviceState& device, const BlasDesc& desc) {
    if (auto ok = device.need(Capability::ray_query, "an acceleration structure"); !ok) return std::unexpected(std::move(ok.error()));
    if (desc.triangles.empty() == desc.boxes.empty()) return bad("triangles", "needs triangles or boxes, and not both");
    NSMutableArray* geometry = [NSMutableArray new];
    std::vector<std::shared_ptr<Buffer>> inputs;
    for (std::size_t i = 0; i < desc.triangles.size(); ++i) {
        const TriangleGeometry& t = desc.triangles[i];
        const std::string path = index_path("triangles", i);
        const std::uint64_t indices = std::uint64_t{t.triangle_count} * 3;
        if (t.triangle_count == 0 || t.vertex_count == 0 || t.vertex_stride < 12 || t.vertex_stride % 4 != 0 || (!t.indices && t.vertex_count < indices))
            return bad(path, std::format("{} triangles, {} vertices, stride {} do not describe a mesh", t.triangle_count, t.vertex_count, t.vertex_stride));
        const std::uint64_t vertex_bytes = std::uint64_t{t.vertex_stride} * (t.vertex_count - 1) + 12;
        auto vertices = input(device, t.vertices, t.vertex_offset, vertex_bytes, path + ".vertices");
        if (!vertices) return std::unexpected(std::move(vertices.error()));
        MTL4AccelerationStructureTriangleGeometryDescriptor* g = [MTL4AccelerationStructureTriangleGeometryDescriptor new];
        g.vertexBuffer = MTL4BufferRangeMake((*vertices)->metal.gpuAddress + t.vertex_offset, vertex_bytes);
        g.vertexFormat = MTLAttributeFormatFloat3;
        g.vertexStride = t.vertex_stride;
        g.triangleCount = t.triangle_count;
        g.opaque = t.opaque;
        inputs.push_back(std::move(*vertices));
        if (t.indices) {
            const std::uint64_t index_bytes = indices * (t.index_type == IndexType::u32 ? 4 : 2);
            auto index = input(device, t.indices, t.index_offset, index_bytes, path + ".indices");
            if (!index) return std::unexpected(std::move(index.error()));
            g.indexBuffer = MTL4BufferRangeMake((*index)->metal.gpuAddress + t.index_offset, index_bytes);
            g.indexType = t.index_type == IndexType::u32 ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16;
            inputs.push_back(std::move(*index));
        }
        [geometry addObject:g];
    }
    for (std::size_t i = 0; i < desc.boxes.size(); ++i) {
        const BoxGeometry& b = desc.boxes[i];
        const std::string path = index_path("boxes", i);
        if (b.count == 0 || b.stride < 24 || b.stride % 4 != 0) return bad(path, "no boxes, or a stride below 24 bytes");
        const std::uint64_t bytes = std::uint64_t{b.stride} * (b.count - 1) + 24;
        auto boxes = input(device, b.boxes, b.offset, bytes, path + ".boxes");
        if (!boxes) return std::unexpected(std::move(boxes.error()));
        MTL4AccelerationStructureBoundingBoxGeometryDescriptor* g = [MTL4AccelerationStructureBoundingBoxGeometryDescriptor new];
        g.boundingBoxBuffer = MTL4BufferRangeMake((*boxes)->metal.gpuAddress + b.offset, bytes);
        g.boundingBoxStride = b.stride;
        g.boundingBoxCount = b.count;
        g.opaque = b.opaque;
        inputs.push_back(std::move(*boxes));
        [geometry addObject:g];
    }
    MTL4PrimitiveAccelerationStructureDescriptor* d = [MTL4PrimitiveAccelerationStructureDescriptor new];
    d.geometryDescriptors = geometry;
    d.usage = (desc.allow_refit ? MTLAccelerationStructureUsageRefit : MTLAccelerationStructureUsageNone) |
              (desc.fast_build ? MTLAccelerationStructureUsagePreferFastBuild : MTLAccelerationStructureUsageNone);
    const MTLAccelerationStructureSizes sizes = [device.metal accelerationStructureSizesWithDescriptor:d];
    auto accel = device.make_accel(sizes.accelerationStructureSize, desc.label);
    if (!accel) return accel;
    (*accel)->blas = desc;
    (*accel)->geometry = d;
    (*accel)->inputs = std::move(inputs);
    (*accel)->build_scratch = sizes.buildScratchBufferSize;
    (*accel)->refit_scratch = sizes.refitScratchBufferSize;
    return accel;
}

}  // namespace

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
    accel->allocation = std::make_unique<Allocation>(*this, accel->metal, MemoryCategory::acceleration_structure, accel->metal.allocatedSize);
    return accel;
}

}  // namespace detail

using namespace detail;

Result<Owned<PipelineHandle>> Device::create_graphics_pipeline(const ShaderProgram& program, const GraphicsPipelineDesc& desc) {
    @autoreleasepool {
        auto pipeline = make_graphics(*state_, program, desc);
        if (!pipeline) return state_->failure("create graphics pipeline", std::move(pipeline.error()));
        return Owned<PipelineHandle>(state_, state_->pipelines.insert(std::move(*pipeline)));
    }
}

std::unique_lock<std::mutex> detail::compile_turn() {
    static std::mutex turns;
    return std::unique_lock(turns);
}

Result<Owned<PipelineHandle>> Device::create_compute_pipeline(const ShaderProgram& program, const ComputePipelineDesc& desc) {
    @autoreleasepool {
        auto pipeline = make_compute(*state_, program, desc);
        if (!pipeline) return state_->failure("create compute pipeline", std::move(pipeline.error()));
        return Owned<PipelineHandle>(state_, state_->pipelines.insert(std::move(*pipeline)));
    }
}

Result<Descriptor> Device::intersection_table(PipelineHandle handle) {
    const auto pipeline = state_->pipelines.get(handle);
    if (!pipeline || pipeline->table == nil)
        return state_->failure("intersection table", Error{.code = ErrorCode::not_found, .message = "stale pipeline, or it has no intersection functions"});
    return Descriptor{pipeline->table.gpuResourceID._impl};
}

Result<Owned<AccelHandle>> Device::create_blas(const BlasDesc& desc) {
    @autoreleasepool {
        auto accel = make_blas(*state_, desc);
        if (!accel) return state_->failure("create BLAS", std::move(accel.error()));
        return Owned<AccelHandle>(state_, state_->accels.insert(std::move(*accel)));
    }
}

Result<Owned<AccelHandle>> Device::create_tlas(const TlasDesc& desc) {
    @autoreleasepool {
        if (auto ok = state_->need(Capability::ray_query, "an acceleration structure"); !ok) return state_->failure("create TLAS", std::move(ok.error()));
        if (desc.max_instances == 0 || desc.max_instances > (1u << 24))
            return state_->failure("create TLAS", Error{.code = ErrorCode::invalid_value, .message = "max_instances must be 1 to 16777216", .path = "max_instances"});
        const MTLAccelerationStructureSizes sizes = [state_->metal accelerationStructureSizesWithDescriptor:instance_descriptor(desc, desc.max_instances, 0)];
        auto accel = state_->make_accel(sizes.accelerationStructureSize, desc.label);
        if (!accel) return state_->failure("create TLAS", std::move(accel.error()));
        (*accel)->top_level = true;
        (*accel)->tlas = desc;
        (*accel)->build_scratch = sizes.buildScratchBufferSize;
        (*accel)->refit_scratch = sizes.refitScratchBufferSize;
        return Owned<AccelHandle>(state_, state_->accels.insert(std::move(*accel)));
    }
}

namespace {
struct Measured {
    std::uint64_t size = 0;
    std::uint32_t builds = 0;
};
Result<Measured> measured(DeviceState& device, const Accel* accel) {
    if (accel == nullptr || accel->top_level) return device.failure("compacted size", Error{.code = ErrorCode::not_found, .message = "stale handle, or not a bottom-level structure"});
    const std::lock_guard lock(device.submit_mutex);
    // Zeroed when the query is recorded, so nonzero means the GPU has written it.
    const std::uint64_t size = accel->compacted_size ? *static_cast<const volatile std::uint64_t*>(accel->compacted_size->metal.contents) : 0;
    if (size == 0)
        return fail(Error{.code = ErrorCode::not_found, .message = "no finished query_compacted_size for this structure", .retryable = accel->compacted_size != nullptr});
    return Measured{size, accel->builds};
}
}  // namespace

Result<std::uint64_t> Device::compacted_size(AccelHandle handle) {
    const auto size = measured(*state_, state_->accels.get(handle).get());
    if (!size) return std::unexpected(size.error());
    return size->size;
}

Result<Owned<AccelHandle>> Device::create_compacted_blas(AccelHandle handle) {
    @autoreleasepool {
        const auto source = state_->accels.get(handle);
        const auto size = measured(*state_, source.get());
        if (!size) return std::unexpected(size.error());
        auto accel = state_->make_accel(size->size, source->blas.label + " (compacted)");
        if (!accel) return state_->failure("create compacted BLAS", std::move(accel.error()));
        (*accel)->blas = source->blas;
        (*accel)->geometry = source->geometry;
        (*accel)->builds = size->builds;
        if (source->blas.allow_refit) (*accel)->inputs = source->inputs;
        (*accel)->refit_scratch = source->refit_scratch;
        (*accel)->compact_capacity = size->size;
        return Owned<AccelHandle>(state_, state_->accels.insert(std::move(*accel)));
    }
}

Result<Descriptor> Device::tlas_descriptor(AccelHandle handle) {
    const auto accel = state_->accels.get(handle);
    if (!accel || !accel->top_level) return state_->failure("TLAS descriptor", Error{.code = ErrorCode::not_found, .message = "stale handle, or not a top-level structure"});
    return Descriptor{accel->metal.gpuResourceID._impl};
}

}  // namespace aether::rhi
