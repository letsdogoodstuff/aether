#include <algorithm>
#include <format>

#include "internal.h"

namespace aether::rhi {
namespace detail {
namespace {

Result<void> check_entry(const ShaderProgram& program, std::string_view name, ShaderStage stage) {
    const ShaderEntryPoint* entry = program.entry_point(name);
    if (entry == nullptr) return bad(to_string(stage), std::format("shader '{}' has no entry point '{}'", program.name, name));
    if (entry->stage != stage)
        return bad(to_string(stage), std::format("entry point '{}' is a {} shader, not {}", name, to_string(entry->stage), to_string(stage)));
    return {};
}

Result<void> check_program(const ShaderProgram& program) {
    if (!takes(program.format)) return bad("format", std::format("shader '{}' was compiled to {}, which this backend does not take", program.name, to_string(program.format)));
    if (program.bindings.size() > kMaxBindings)
        return bad("bindings", std::format("shader '{}' has {} global parameters, at most {} fit", program.name, program.bindings.size(), kMaxBindings));
    return {};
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

}  // namespace

Result<void> check(const DeviceState& device, const ShaderProgram& program, const GraphicsPipelineDesc& desc) {
    const bool mesh = !desc.mesh.empty();
    if (mesh == !desc.vertex.empty()) return bad("vertex", "name either a vertex or a mesh entry point");
    if (!mesh && !desc.amplification.empty()) return bad("amplification", "amplification needs a mesh entry point");
    if (mesh && !desc.vertex_attributes.empty()) return bad("vertex_attributes", "mesh pipelines have no vertex attributes");
    if (mesh)
        if (auto ok = device.need(Capability::mesh_shaders, "a mesh pipeline"); !ok) return ok;
    if (auto ok = check_program(program); !ok) return ok;
    if (desc.colors.size() > 8) return bad("colors", "at most 8 color targets");
    if (desc.depth != Format::undefined && !is_depth(desc.depth)) return bad("depth", "not a depth format");
    const auto entry = [&](const std::string& name, ShaderStage stage) { return name.empty() ? Result<void>{} : check_entry(program, name, stage); };
    if (auto ok = entry(desc.fragment, ShaderStage::fragment); !ok) return ok;
    if (auto ok = entry(desc.mesh, ShaderStage::mesh); !ok) return ok;
    if (auto ok = entry(desc.amplification, ShaderStage::amplification); !ok) return ok;
    if (auto ok = entry(desc.vertex, ShaderStage::vertex); !ok) return ok;
    if (desc.vertex_attributes.size() > kMaxVertexAttributes) return bad("vertex_attributes", std::format("{} vertex attributes, at most {} are possible", desc.vertex_attributes.size(), kMaxVertexAttributes));
    if (!desc.vertex_attributes.empty() && (desc.vertex_stride % 4 != 0 || desc.vertex_stride > kMaxVertexStride))
        return bad("vertex_stride", std::format("{} is not a multiple of 4 up to {}", desc.vertex_stride, kMaxVertexStride));
    for (const VertexAttribute& a : desc.vertex_attributes) {
        if (a.format != Format::r32_float && a.format != Format::rg32_float && a.format != Format::rgba32_float && a.format != Format::rgba8_unorm)
            return bad("vertex_attributes", std::format("{} is not a vertex format", to_string(a.format)));
        if (a.offset % 4 != 0) return bad("vertex_attributes", std::format("offset {} is not a multiple of 4", a.offset));
        if (std::uint64_t{a.offset} + bytes_per_pixel(a.format) > desc.vertex_stride) return bad("vertex_stride", "an attribute lies outside the stride");
    }
    for (const ColorTarget& c : desc.colors) {
        if (is_depth(c.format) || is_block(c.format) || c.format == Format::undefined || c.format >= Format::count) return bad("colors", std::format("{} is not a color format to render to", to_string(c.format)));
        if (is_integer(c.format) && c.blend != BlendMode::opaque) return bad("colors", std::format("{} cannot be blended", to_string(c.format)));
    }
    return {};
}

Result<void> check(const DeviceState& device, const ShaderProgram& program, const ComputePipelineDesc& desc) {
    if (!desc.intersection.function.empty())
        if (auto ok = device.need(Capability::intersection_functions, "a pipeline with an intersection function"); !ok) return ok;
    if (auto ok = check_program(program); !ok) return ok;
    if (auto ok = check_entry(program, desc.entry, ShaderStage::compute); !ok) return ok;
    const auto [x, y, z] = program.entry_point(desc.entry)->group_size;
    const std::uint64_t threads = std::uint64_t{x} * y * z;
    if (threads == 0 || threads > device.limits.max_threads_per_group)
        return bad("numthreads", std::format("{} threads per group, allowed is 1 to {}", threads, device.limits.max_threads_per_group));
    return {};
}

Result<std::vector<std::shared_ptr<Buffer>>> check(DeviceState& device, const BlasDesc& desc) {
    if (auto ok = device.need(Capability::ray_query, "an acceleration structure"); !ok) return std::unexpected(std::move(ok.error()));
    if (desc.triangles.empty() == desc.boxes.empty()) return bad("triangles", "needs triangles or boxes, and not both");
    std::vector<std::shared_ptr<Buffer>> inputs;
    for (std::size_t i = 0; i < desc.triangles.size(); ++i) {
        const TriangleGeometry& t = desc.triangles[i];
        const std::string path = index_path("triangles", i);
        const std::uint64_t indices = std::uint64_t{t.triangle_count} * 3;
        if (t.triangle_count == 0 || t.vertex_count == 0 || t.vertex_stride < 12 || t.vertex_stride % 4 != 0 || (!t.indices && t.vertex_count < indices))
            return bad(path, std::format("{} triangles, {} vertices, stride {} do not describe a mesh", t.triangle_count, t.vertex_count, t.vertex_stride));
        auto vertices = input(device, t.vertices, t.vertex_offset, std::uint64_t{t.vertex_stride} * (t.vertex_count - 1) + 12, path + ".vertices");
        if (!vertices) return std::unexpected(std::move(vertices.error()));
        inputs.push_back(std::move(*vertices));
        if (!t.indices) continue;
        auto index = input(device, t.indices, t.index_offset, indices * (t.index_type == IndexType::u32 ? 4 : 2), path + ".indices");
        if (!index) return std::unexpected(std::move(index.error()));
        inputs.push_back(std::move(*index));
    }
    for (std::size_t i = 0; i < desc.boxes.size(); ++i) {
        const BoxGeometry& b = desc.boxes[i];
        const std::string path = index_path("boxes", i);
        if (b.count == 0 || b.stride < 24 || b.stride % 8 != 0 || b.offset % 8 != 0)
            return bad(path, std::format("{} boxes at offset {} with stride {}: needs one or more, a stride from 24, and both a multiple of 8", b.count, b.offset, b.stride));
        auto boxes = input(device, b.boxes, b.offset, std::uint64_t{b.stride} * (b.count - 1) + 24, path + ".boxes");
        if (!boxes) return std::unexpected(std::move(boxes.error()));
        inputs.push_back(std::move(*boxes));
    }
    return inputs;
}

void DeviceShared::count(const PipelineState& pipeline, const ShaderProgram& program, std::initializer_list<std::string_view> entries) {
    const std::lock_guard lock(report_mutex);
    ++(pipeline.ready ? pipeline_report.ready : pipeline_report.compiled);
    if (!pipeline.ready) pipeline_report.missing.insert(pipeline.label);
    for (const std::string_view entry : entries)
        if (!entry.empty()) pipeline_report.shaders.insert(std::format("{}.{}", program.name, entry));
}

}  // namespace detail

using namespace detail;

PipelineReport Device::pipelines() const {
    const std::lock_guard lock(state_->report_mutex);
    return state_->pipeline_report;
}

Result<Owned<PipelineHandle>> Device::create_graphics_pipeline(const ShaderProgram& program, const GraphicsPipelineDesc& desc) {
    if (auto ok = check(*state_, program, desc); !ok) return state_->failure("create graphics pipeline", std::move(ok.error()));
    auto pipeline = state_->make_pipeline(program, desc);
    if (!pipeline) return state_->failure("create graphics pipeline", std::move(pipeline.error()));
    (*pipeline)->label = desc.label;
    (*pipeline)->graphics = desc;
    (*pipeline)->bindings = program.bindings;
    state_->count(**pipeline, program, {desc.vertex, desc.amplification, desc.mesh, desc.fragment});
    return Owned<PipelineHandle>(state_, state_->pipelines.insert(std::move(*pipeline)));
}

Result<Owned<PipelineHandle>> Device::create_compute_pipeline(const ShaderProgram& program, const ComputePipelineDesc& desc) {
    if (auto ok = check(*state_, program, desc); !ok) return state_->failure("create compute pipeline", std::move(ok.error()));
    auto pipeline = state_->make_pipeline(program, desc);
    if (!pipeline) return state_->failure("create compute pipeline", std::move(pipeline.error()));
    (*pipeline)->label = desc.label;
    (*pipeline)->bindings = program.bindings;
    (*pipeline)->is_compute = true;
    state_->count(**pipeline, program, {desc.entry});
    return Owned<PipelineHandle>(state_, state_->pipelines.insert(std::move(*pipeline)));
}

Result<Owned<AccelHandle>> Device::create_blas(const BlasDesc& desc) {
    auto inputs = check(*state_, desc);
    if (!inputs) return state_->failure("create BLAS", std::move(inputs.error()));
    auto accel = state_->make_blas(desc, *inputs);
    if (!accel) return state_->failure("create BLAS", std::move(accel.error()));
    (*accel)->blas = desc;
    (*accel)->inputs = std::move(*inputs);
    (*accel)->origin = std::make_shared<const int>(0);
    return Owned<AccelHandle>(state_, state_->accels.insert(std::move(*accel)));
}

Result<Owned<AccelHandle>> Device::create_tlas(const TlasDesc& desc) {
    if (auto ok = state_->need(Capability::ray_query, "an acceleration structure"); !ok) return state_->failure("create TLAS", std::move(ok.error()));
    if (desc.max_instances == 0 || desc.max_instances > (1u << 24))
        return state_->failure("create TLAS", Error{.code = ErrorCode::invalid_value, .message = "max_instances must be 1 to 16777216", .path = "max_instances"});
    auto accel = state_->make_tlas(desc);
    if (!accel) return state_->failure("create TLAS", std::move(accel.error()));
    (*accel)->top_level = true;
    (*accel)->tlas = desc;
    return Owned<AccelHandle>(state_, state_->accels.insert(std::move(*accel)));
}

}  // namespace aether::rhi
