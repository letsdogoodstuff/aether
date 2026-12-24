#include "internal.h"

#include <algorithm>
#include <cstring>
#include <format>

namespace aether::rhi {
namespace detail {
namespace {

D3D12_SHADER_BYTECODE code_of(const ShaderProgram& program, const std::string& name) {
    if (name.empty()) return {};
    const ShaderEntryPoint& entry = *program.entry_point(name);
    return {program.code.data() + entry.code_offset, entry.code_size};
}

// Every global parameter becomes one to three root parameters. At 16 of them that is 64 numbers at most, all that D3D12 allows.
Result<void> make_root(ID3D12Device* device, const ShaderProgram& program, Pipeline& pipeline) {
    std::vector<D3D12_ROOT_PARAMETER1> parameters;
    std::deque<std::vector<D3D12_DESCRIPTOR_RANGE1>> ranges;  // that the parameters point to
    const auto add = [&](D3D12_ROOT_PARAMETER_TYPE type, std::uint32_t index, std::uint32_t space, D3D12_ROOT_DESCRIPTOR_FLAGS flags) {
        D3D12_ROOT_PARAMETER1 p{};
        p.ParameterType = type;
        p.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        p.Descriptor = {.ShaderRegister = index, .RegisterSpace = space, .Flags = flags};
        parameters.push_back(p);
        return static_cast<int>(parameters.size()) - 1;
    };
    const auto add_table = [&](std::vector<D3D12_DESCRIPTOR_RANGE1> all) {
        ranges.push_back(std::move(all));
        D3D12_ROOT_PARAMETER1 p{};
        p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        p.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        p.DescriptorTable = {.NumDescriptorRanges = static_cast<UINT>(ranges.back().size()), .pDescriptorRanges = ranges.back().data()};
        parameters.push_back(p);
        return static_cast<int>(parameters.size()) - 1;
    };
    for (const ShaderBinding& b : program.bindings) {
        BindingLayout layout;
        // What is bound may change between two draws of a list, as barriers of ours order the writes and not the driver.
        if (b.kind != BindingKind::block) {
            const bool write = b.kind == BindingKind::buffer && b.writable;
            layout.direct = add(write ? D3D12_ROOT_PARAMETER_TYPE_UAV : D3D12_ROOT_PARAMETER_TYPE_SRV, b.native_index, b.native_space, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE);
            pipeline.layouts.push_back(std::move(layout));
            continue;
        }
        for (const ShaderField& f : b.fields)
            for (const NativePart& part : f.native) (part.kind == NativeKind::numbers ? layout.copied : part.kind == NativeKind::sampler ? layout.sampled : layout.viewed).push_back(part);
        layout.plain = layout.viewed.empty() && layout.sampled.empty() && std::ranges::all_of(layout.copied, [](const NativePart& part) { return part.offset == part.place; });
        for (const NativePart& part : layout.copied)
            if (std::uint64_t{part.place} + part.size > b.native_size || std::uint64_t{part.offset} + part.size > b.size) return bad(b.name, std::format("shader '{}' has numbers of this block outside of it", program.name));
        for (const auto* parts : {&layout.viewed, &layout.sampled})
            for (const NativePart& part : *parts)
                if (std::uint64_t{part.offset} + sizeof(Descriptor) > b.size) return bad(b.name, std::format("shader '{}' has a resource of this block outside of it", program.name));
        if (b.native_size > 0) layout.numbers = add(D3D12_ROOT_PARAMETER_TYPE_CBV, b.native_index, b.native_space, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE);
        const auto range = [&](const NativePart& part) {
            const bool sampler = part.kind == NativeKind::sampler;
            return D3D12_DESCRIPTOR_RANGE1{.RangeType = sampler ? D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER : part.writable ? D3D12_DESCRIPTOR_RANGE_TYPE_UAV : D3D12_DESCRIPTOR_RANGE_TYPE_SRV, .NumDescriptors = 1,
                                           .BaseShaderRegister = part.place, .RegisterSpace = b.native_space, .Flags = sampler ? D3D12_DESCRIPTOR_RANGE_FLAG_NONE : D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE,
                                           .OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND};
        };
        const auto table = [&](const std::vector<NativePart>& parts) {
            std::vector<D3D12_DESCRIPTOR_RANGE1> all;
            for (const NativePart& part : parts) {
                const D3D12_DESCRIPTOR_RANGE1 next = range(part);
                if (!all.empty() && all.back().RangeType == next.RangeType && all.back().BaseShaderRegister + all.back().NumDescriptors == next.BaseShaderRegister) ++all.back().NumDescriptors;
                else all.push_back(next);
            }
            return add_table(std::move(all));
        };
        if (!layout.viewed.empty()) layout.views = table(layout.viewed);
        if (!layout.sampled.empty()) layout.samplers = table(layout.sampled);
        pipeline.layouts.push_back(std::move(layout));
    }
    D3D12_VERSIONED_ROOT_SIGNATURE_DESC d{};
    d.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
    d.Desc_1_1 = {.NumParameters = static_cast<UINT>(parameters.size()), .pParameters = parameters.data(), .NumStaticSamplers = 0, .pStaticSamplers = nullptr,
                  .Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT | D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED | D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED};
    ComPtr<ID3DBlob> blob, message;
    HRESULT r = D3D12SerializeVersionedRootSignature(&d, &blob, &message);
    if (FAILED(r)) return fail(refused(r, std::format("no root signature for shader '{}': {}", program.name, message ? std::string_view(static_cast<const char*>(message->GetBufferPointer()), message->GetBufferSize()) : "")));
    r = device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&pipeline.root));
    if (FAILED(r)) return fail(refused(r, std::format("D3D12 refuses the root signature of shader '{}'", program.name)));
    return {};
}

// ---- vertex inputs

struct Semantic {
    std::string name;
    std::uint32_t index = 0;
};
// The names of a vertex shader's inputs, in the order in which it declares them, but for those that the system fills in. D3D12
// connects attributes by name and Metal by number, and so do we; the names are in the part ISG1 of the compiled shader.
std::vector<Semantic> inputs_of(std::string_view code) {
    std::vector<Semantic> out;
    const auto number = [&](std::size_t at) {
        std::uint32_t value = 0;
        if (at + sizeof(value) <= code.size()) std::memcpy(&value, code.data() + at, sizeof(value));
        return value;
    };
    constexpr std::size_t kHeader = 32, kElement = 32;  // of the container; of one input
    if (!code.starts_with("DXBC")) return out;
    for (std::uint32_t part = 0; part < number(28); ++part) {
        const std::size_t start = number(kHeader + part * 4);
        if (start + 8 > code.size() || code.substr(start, 4) != "ISG1") continue;
        const std::size_t data = start + 8;
        for (std::uint32_t i = 0; i < number(data); ++i) {
            const std::size_t element = data + number(data + 4) + i * kElement;
            if (element + kElement > code.size()) break;
            const std::size_t name = data + number(element + 4);
            if (number(element + 12) != 0 || name >= code.size()) continue;  // SV_VertexID and the like
            out.push_back({std::string(code.substr(name, code.substr(name).find('\0'))), number(element + 8)});
        }
    }
    return out;
}

D3D12_RENDER_TARGET_BLEND_DESC blend_of(BlendMode mode) {
    const D3D12_BLEND source = mode == BlendMode::alpha ? D3D12_BLEND_SRC_ALPHA : D3D12_BLEND_ONE, behind = mode == BlendMode::additive ? D3D12_BLEND_ONE : D3D12_BLEND_INV_SRC_ALPHA;
    return {.BlendEnable = mode != BlendMode::opaque, .LogicOpEnable = FALSE, .SrcBlend = source, .DestBlend = behind, .BlendOp = D3D12_BLEND_OP_ADD, .SrcBlendAlpha = D3D12_BLEND_ONE, .DestBlendAlpha = behind,
            .BlendOpAlpha = D3D12_BLEND_OP_ADD, .LogicOp = D3D12_LOGIC_OP_NOOP, .RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL};
}

// One part of a pipeline state stream, which is how pipelines with mesh shaders are described.
template <D3D12_PIPELINE_STATE_SUBOBJECT_TYPE Type, class T>
struct alignas(void*) Part {
    D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type = Type;
    T value{};
};

}  // namespace

Result<std::shared_ptr<Pipeline>> DeviceState::make_pipeline(const ShaderProgram& program, const GraphicsPipelineDesc& desc) {
    auto pipeline = std::make_shared<Pipeline>();
    if (auto ok = make_root(device.Get(), program, *pipeline); !ok) return std::unexpected(std::move(ok.error()));

    struct {
        Part<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE, ID3D12RootSignature*> root;
        Part<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS, D3D12_SHADER_BYTECODE> vertex;
        Part<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS, D3D12_SHADER_BYTECODE> amplification;
        Part<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS, D3D12_SHADER_BYTECODE> mesh;
        Part<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS, D3D12_SHADER_BYTECODE> fragment;
        Part<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND, D3D12_BLEND_DESC> blend;
        Part<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK, UINT> mask;
        Part<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER, D3D12_RASTERIZER_DESC> raster;
        Part<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL, D3D12_DEPTH_STENCIL_DESC> depth;
        Part<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT, D3D12_INPUT_LAYOUT_DESC> inputs;
        Part<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY, D3D12_PRIMITIVE_TOPOLOGY_TYPE> topology;
        Part<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS, D3D12_RT_FORMAT_ARRAY> colors;
        Part<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT, DXGI_FORMAT> depth_format;
        Part<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC, DXGI_SAMPLE_DESC> samples;
    } s;
    s.root.value = pipeline->root.Get();
    s.vertex.value = code_of(program, desc.vertex);
    s.amplification.value = code_of(program, desc.amplification);
    s.mesh.value = code_of(program, desc.mesh);
    s.fragment.value = code_of(program, desc.fragment);
    s.blend.value.IndependentBlendEnable = TRUE;
    for (std::size_t i = 0; i < std::size(s.blend.value.RenderTarget); ++i) s.blend.value.RenderTarget[i] = blend_of(i < desc.colors.size() ? desc.colors[i].blend : BlendMode::opaque);
    s.mask.value = ~0u;
    s.raster.value = {.FillMode = D3D12_FILL_MODE_SOLID, .CullMode = desc.cull == CullMode::none ? D3D12_CULL_MODE_NONE : desc.cull == CullMode::front ? D3D12_CULL_MODE_FRONT : D3D12_CULL_MODE_BACK,
                      .FrontCounterClockwise = desc.front_counter_clockwise, .DepthBias = 0, .DepthBiasClamp = 0, .SlopeScaledDepthBias = 0, .DepthClipEnable = TRUE, .MultisampleEnable = FALSE,
                      .AntialiasedLineEnable = FALSE, .ForcedSampleCount = 0, .ConservativeRaster = D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF};
    const D3D12_DEPTH_STENCILOP_DESC keep{.StencilFailOp = D3D12_STENCIL_OP_KEEP, .StencilDepthFailOp = D3D12_STENCIL_OP_KEEP, .StencilPassOp = D3D12_STENCIL_OP_KEEP, .StencilFunc = D3D12_COMPARISON_FUNC_ALWAYS};
    s.depth.value = {.DepthEnable = desc.depth != Format::undefined, .DepthWriteMask = desc.depth_write ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO, .DepthFunc = to_d3d12(desc.depth_compare),
                     .StencilEnable = FALSE, .StencilReadMask = 0, .StencilWriteMask = 0, .FrontFace = keep, .BackFace = keep};
    s.topology.value = desc.topology == Topology::triangles ? D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE : desc.topology == Topology::lines ? D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE : D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
    s.colors.value.NumRenderTargets = static_cast<UINT>(desc.colors.size());
    for (std::size_t i = 0; i < desc.colors.size(); ++i) s.colors.value.RTFormats[i] = to_dxgi(desc.colors[i].format);
    s.depth_format.value = to_dxgi(desc.depth);
    s.samples.value = {1, 0};

    std::vector<Semantic> names;
    std::vector<D3D12_INPUT_ELEMENT_DESC> elements;
    if (!desc.vertex_attributes.empty()) {
        const ShaderEntryPoint& entry = *program.entry_point(desc.vertex);
        names = inputs_of(std::string_view(program.code).substr(entry.code_offset, entry.code_size));
        if (names.size() > desc.vertex_attributes.size()) return bad("vertex_attributes", std::format("'{}' has {} inputs, and {} attributes are given", desc.vertex, names.size(), desc.vertex_attributes.size()));
        for (std::size_t i = 0; i < names.size(); ++i) {
            const VertexAttribute& a = desc.vertex_attributes[i];
            elements.push_back({.SemanticName = names[i].name.c_str(), .SemanticIndex = names[i].index, .Format = to_dxgi(a.format), .InputSlot = 0, .AlignedByteOffset = a.offset,
                                .InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, .InstanceDataStepRate = 0});
        }
        s.inputs.value = {elements.data(), static_cast<UINT>(elements.size())};
    }
    const D3D12_PIPELINE_STATE_STREAM_DESC stream{.SizeInBytes = sizeof(s), .pPipelineStateSubobjectStream = &s};
    if (const HRESULT r = device->CreatePipelineState(&stream, IID_PPV_ARGS(&pipeline->state)); FAILED(r)) return fail(refused(r, std::format("D3D12 refuses pipeline '{}'", desc.label)));
    pipeline->state->SetName(wide(desc.label).c_str());
    return pipeline;
}

Result<std::shared_ptr<Pipeline>> DeviceState::make_pipeline(const ShaderProgram& program, const ComputePipelineDesc& desc) {
    auto pipeline = std::make_shared<Pipeline>();
    if (auto ok = make_root(device.Get(), program, *pipeline); !ok) return std::unexpected(std::move(ok.error()));
    const D3D12_COMPUTE_PIPELINE_STATE_DESC d{.pRootSignature = pipeline->root.Get(), .CS = code_of(program, desc.entry), .NodeMask = 0, .CachedPSO = {}, .Flags = D3D12_PIPELINE_STATE_FLAG_NONE};
    if (const HRESULT r = device->CreateComputePipelineState(&d, IID_PPV_ARGS(&pipeline->state)); FAILED(r)) return fail(refused(r, std::format("D3D12 refuses pipeline '{}'", desc.label)));
    pipeline->state->SetName(wide(desc.label).c_str());
    return pipeline;
}

// ---- acceleration structures

// Without the second flag a ray may be told of a triangle more than once, and a shader that multiplies what each surface lets through
// counts it as two. Measured without it on driver 565.90: 4 to 11 % of the triangles met were told again, but for large ones none
// ("a ray is told of each triangle once"). Microsoft describes the flag for any-hit shaders and says nothing about inline rays.
static D3D12_RAYTRACING_GEOMETRY_FLAGS geometry_flags(bool opaque) { return opaque ? D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE : D3D12_RAYTRACING_GEOMETRY_FLAG_NO_DUPLICATE_ANYHIT_INVOCATION; }

Result<std::shared_ptr<Accel>> DeviceState::make_blas(const BlasDesc& desc, std::span<const std::shared_ptr<Buffer>> inputs) {
    Accel plan;
    plan.blas = desc;
    auto input = inputs.begin();
    for (const TriangleGeometry& t : desc.triangles) {
        D3D12_RAYTRACING_GEOMETRY_DESC g{};
        g.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        g.Flags = geometry_flags(t.opaque);
        g.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
        g.Triangles.VertexCount = t.vertex_count;
        g.Triangles.VertexBuffer = {.StartAddress = (*input++)->address() + t.vertex_offset, .StrideInBytes = t.vertex_stride};
        if (t.indices) {
            g.Triangles.IndexFormat = t.index_type == IndexType::u32 ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT;
            g.Triangles.IndexCount = t.triangle_count * 3;
            g.Triangles.IndexBuffer = (*input++)->address() + t.index_offset;
        } else {
            g.Triangles.VertexCount = t.triangle_count * 3;  // there may be more of them
        }
        plan.geometry.push_back(g);
    }
    for (const BoxGeometry& b : desc.boxes) {
        D3D12_RAYTRACING_GEOMETRY_DESC g{};
        g.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_PROCEDURAL_PRIMITIVE_AABBS;
        g.Flags = geometry_flags(b.opaque);
        g.AABBs = {.AABBCount = b.count, .AABBs = {.StartAddress = (*input++)->address() + b.offset, .StrideInBytes = b.stride}};
        plan.geometry.push_back(g);
    }
    const auto described = plan.build_inputs(0, 0);
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO sizes{};
    device->GetRaytracingAccelerationStructurePrebuildInfo(&described, &sizes);
    if (sizes.ResultDataMaxSizeInBytes == 0) return bad("triangles", std::format("D3D12 does not take the geometry of '{}'", desc.label));
    auto accel = make_accel(sizes.ResultDataMaxSizeInBytes, desc.label);
    if (!accel) return accel;
    (*accel)->geometry = std::move(plan.geometry);
    (*accel)->build_scratch = sizes.ScratchDataSizeInBytes;
    (*accel)->refit_scratch = sizes.UpdateScratchDataSizeInBytes;
    return accel;
}

Result<std::shared_ptr<Accel>> DeviceState::make_tlas(const TlasDesc& desc) {
    Accel plan;
    plan.top_level = true;
    plan.tlas = desc;
    const auto described = plan.build_inputs(desc.max_instances, 0);
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO sizes{};
    device->GetRaytracingAccelerationStructurePrebuildInfo(&described, &sizes);
    auto accel = make_accel(sizes.ResultDataMaxSizeInBytes, desc.label);
    if (!accel) return accel;
    (*accel)->build_scratch = sizes.ScratchDataSizeInBytes;
    (*accel)->refit_scratch = sizes.UpdateScratchDataSizeInBytes;
    const auto place = view_pool->take({.kind = DescriptorPool::Kind::accel});
    if (!place) return fail(Error{.code = ErrorCode::limit_exceeded, .message = std::format("no place for a view of '{}'", desc.label)});
    (*accel)->view = std::make_unique<Place>(view_pool, *place);
    D3D12_SHADER_RESOURCE_VIEW_DESC v{};
    v.ViewDimension = D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE;
    v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    v.RaytracingAccelerationStructure.Location = (*accel)->address;
    device->CreateShaderResourceView(nullptr, &v, view_pool->source(*place));
    view_pool->publish(*place);
    return accel;
}

}  // namespace detail

using namespace detail;

Result<Descriptor> Device::tlas_descriptor(AccelHandle handle) {
    const auto accel = state_->accels.get(handle);
    if (!accel || !accel->top_level) return state_->failure("TLAS descriptor", Error{.code = ErrorCode::not_found, .message = "stale handle, or not a top-level structure"});
    return Descriptor{accel->view->index};
}

Result<Descriptor> Device::intersection_table(PipelineHandle) {
    return state_->failure("intersection table", Error{.code = ErrorCode::not_found, .message = "stale pipeline, or it has no intersection functions"});
}

}  // namespace aether::rhi
