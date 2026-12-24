#include "internal.h"

#include <algorithm>
#include <cfloat>
#include <format>

namespace aether::rhi {
namespace detail {

DXGI_FORMAT to_dxgi(Format format) {
    switch (format) {
        case Format::r8_unorm: return DXGI_FORMAT_R8_UNORM;
        case Format::rg8_unorm: return DXGI_FORMAT_R8G8_UNORM;
        case Format::rgba8_unorm: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case Format::rgba8_srgb: return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        case Format::bgra8_unorm: return DXGI_FORMAT_B8G8R8A8_UNORM;
        case Format::bgra8_srgb: return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        case Format::rgb10a2_unorm: return DXGI_FORMAT_R10G10B10A2_UNORM;
        case Format::rg11b10_float: return DXGI_FORMAT_R11G11B10_FLOAT;
        case Format::r16_float: return DXGI_FORMAT_R16_FLOAT;
        case Format::rg16_float: return DXGI_FORMAT_R16G16_FLOAT;
        case Format::rgba16_float: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case Format::r32_float: return DXGI_FORMAT_R32_FLOAT;
        case Format::rg32_float: return DXGI_FORMAT_R32G32_FLOAT;
        case Format::rgba32_float: return DXGI_FORMAT_R32G32B32A32_FLOAT;
        case Format::r8_uint: return DXGI_FORMAT_R8_UINT;
        case Format::r16_uint: return DXGI_FORMAT_R16_UINT;
        case Format::r32_uint: return DXGI_FORMAT_R32_UINT;
        case Format::rg32_uint: return DXGI_FORMAT_R32G32_UINT;
        case Format::rgba32_uint: return DXGI_FORMAT_R32G32B32A32_UINT;
        case Format::d32_float: return DXGI_FORMAT_D32_FLOAT;
        case Format::bc1_unorm: return DXGI_FORMAT_BC1_UNORM;
        case Format::bc1_srgb: return DXGI_FORMAT_BC1_UNORM_SRGB;
        case Format::bc3_unorm: return DXGI_FORMAT_BC3_UNORM;
        case Format::bc3_srgb: return DXGI_FORMAT_BC3_UNORM_SRGB;
        case Format::bc4_unorm: return DXGI_FORMAT_BC4_UNORM;
        case Format::bc5_unorm: return DXGI_FORMAT_BC5_UNORM;
        case Format::bc6h_ufloat: return DXGI_FORMAT_BC6H_UF16;
        case Format::bc6h_float: return DXGI_FORMAT_BC6H_SF16;
        case Format::bc7_unorm: return DXGI_FORMAT_BC7_UNORM;
        case Format::bc7_srgb: return DXGI_FORMAT_BC7_UNORM_SRGB;
        case Format::undefined:
        case Format::count: break;
    }
    return DXGI_FORMAT_UNKNOWN;
}

D3D12_COMPARISON_FUNC to_d3d12(CompareOp op) {
    switch (op) {
        case CompareOp::never: return D3D12_COMPARISON_FUNC_NEVER;
        case CompareOp::less: return D3D12_COMPARISON_FUNC_LESS;
        case CompareOp::equal: return D3D12_COMPARISON_FUNC_EQUAL;
        case CompareOp::less_equal: return D3D12_COMPARISON_FUNC_LESS_EQUAL;
        case CompareOp::greater: return D3D12_COMPARISON_FUNC_GREATER;
        case CompareOp::not_equal: return D3D12_COMPARISON_FUNC_NOT_EQUAL;
        case CompareOp::greater_equal: return D3D12_COMPARISON_FUNC_GREATER_EQUAL;
        case CompareOp::always: return D3D12_COMPARISON_FUNC_ALWAYS;
    }
    return D3D12_COMPARISON_FUNC_NEVER;
}

std::shared_ptr<Texture> wrap(ComPtr<ID3D12Resource> resource, const TextureDesc& desc) {
    auto texture = std::make_shared<Texture>();
    resource->SetName(wide(desc.label).c_str());
    texture->resource = std::move(resource);
    texture->desc = desc;
    texture->uses.assign(desc.mips, Use::none);
    return texture;
}

namespace {

D3D12_RESOURCE_DESC1 describe_buffer(std::uint64_t size, D3D12_RESOURCE_FLAGS flags) {
    return {.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Alignment = 0, .Width = size, .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1, .Format = DXGI_FORMAT_UNKNOWN,
            .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR, .Flags = flags, .SamplerFeedbackMipRegion = {}};
}

D3D12_RESOURCE_DESC1 describe(const TextureDesc& t) {
    D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE;
    if (has(t.usage, TextureUsage::attachment)) flags |= is_depth(t.format) ? D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL : D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    if (has(t.usage, TextureUsage::storage) || has(t.usage, TextureUsage::storage_atomic)) flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    return {.Dimension = t.kind == TextureKind::d3 ? D3D12_RESOURCE_DIMENSION_TEXTURE3D : D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Alignment = 0, .Width = t.width, .Height = t.height,
            .DepthOrArraySize = static_cast<UINT16>(t.depth_or_layers), .MipLevels = static_cast<UINT16>(t.mips),
            .Format = is_depth(t.format) ? DXGI_FORMAT_R32_TYPELESS : to_dxgi(t.format),  // depth is read as a color
            .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN, .Flags = flags, .SamplerFeedbackMipRegion = {}};
}

// Black, and depth 0, which is far: clears with these are the fast ones.
std::optional<D3D12_CLEAR_VALUE> clear_value(const TextureDesc& t) {
    if (!has(t.usage, TextureUsage::attachment)) return std::nullopt;
    D3D12_CLEAR_VALUE value{};
    value.Format = to_dxgi(t.format);
    return value;
}

D3D12_SHADER_RESOURCE_VIEW_DESC read_view(const TextureDesc& t, std::uint32_t first, std::uint32_t count) {
    D3D12_SHADER_RESOURCE_VIEW_DESC v{};
    v.Format = is_depth(t.format) ? DXGI_FORMAT_R32_FLOAT : to_dxgi(t.format);
    v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    switch (t.kind) {
        case TextureKind::d2:
            v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            v.Texture2D = {.MostDetailedMip = first, .MipLevels = count, .PlaneSlice = 0, .ResourceMinLODClamp = 0};
            break;
        case TextureKind::d2_array:
            v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
            v.Texture2DArray = {.MostDetailedMip = first, .MipLevels = count, .FirstArraySlice = 0, .ArraySize = t.depth_or_layers, .PlaneSlice = 0, .ResourceMinLODClamp = 0};
            break;
        case TextureKind::cube:
            v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
            v.TextureCube = {.MostDetailedMip = first, .MipLevels = count, .ResourceMinLODClamp = 0};
            break;
        case TextureKind::d3:
            v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
            v.Texture3D = {.MostDetailedMip = first, .MipLevels = count, .ResourceMinLODClamp = 0};
            break;
    }
    return v;
}

D3D12_UNORDERED_ACCESS_VIEW_DESC write_view(const TextureDesc& t, std::uint32_t mip) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC v{};
    v.Format = to_dxgi(t.format);
    switch (t.kind) {
        case TextureKind::d2:
            v.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
            v.Texture2D = {.MipSlice = mip, .PlaneSlice = 0};
            break;
        case TextureKind::d2_array:
        case TextureKind::cube:
            v.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
            v.Texture2DArray = {.MipSlice = mip, .FirstArraySlice = 0, .ArraySize = t.depth_or_layers, .PlaneSlice = 0};
            break;
        case TextureKind::d3:
            v.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
            v.Texture3D = {.MipSlice = mip, .FirstWSlice = 0, .WSize = ~0u};
            break;
    }
    return v;
}

Error no_place(std::string_view label) {
    return {.code = ErrorCode::limit_exceeded, .message = std::format("no place for a view of '{}': all {} are in use", label, kKeptViews)};
}

// Of a texture. The same view is made once.
Result<Descriptor> view(DeviceState& device, Texture& texture, std::uint32_t first, std::uint32_t count, bool write) {
    const std::uint32_t mips = texture.desc.mips;
    if (count == kAllMips && first < mips) count = mips - first;
    if (first >= mips || count == 0 || count > mips - first)
        return device.failure("texture descriptor", Error{.code = ErrorCode::invalid_value, .message = std::format("mips {}+{} are outside texture '{}' with {}", first, count, texture.desc.label, mips), .path = "first_mip"});
    const std::lock_guard lock(texture.views_mutex);
    std::unique_ptr<Place>& cached = texture.views[{first, count, write}];
    if (!cached) {
        DescriptorPool& pool = *device.view_pool;
        const auto place = pool.take({.kind = write ? DescriptorPool::Kind::storage : DescriptorPool::Kind::texture});
        if (!place) return device.failure("texture descriptor", no_place(texture.desc.label));
        cached = std::make_unique<Place>(device.view_pool, *place);
        if (write) {
            const auto v = write_view(texture.desc, first);
            device.device->CreateUnorderedAccessView(texture.resource.Get(), nullptr, &v, pool.source(*place));
        } else {
            const auto v = read_view(texture.desc, first, count);
            device.device->CreateShaderResourceView(texture.resource.Get(), &v, pool.source(*place));
        }
        pool.publish(*place);
    }
    return Descriptor{cached->index};
}

}  // namespace

std::uint64_t DeviceState::size_of(const D3D12_RESOURCE_DESC1& d, std::uint64_t* alignment) const {
    D3D12_RESOURCE_ALLOCATION_INFO1 one{};
    const D3D12_RESOURCE_ALLOCATION_INFO info = device->GetResourceAllocationInfo2(0, 1, &d, &one);
    if (alignment != nullptr) *alignment = info.Alignment;
    return info.SizeInBytes;
}

// Each has memory of its own, so that it can be evicted alone.
Result<ComPtr<ID3D12Resource>> DeviceState::make_resource(const D3D12_RESOURCE_DESC1& d, D3D12_HEAP_TYPE heap, std::string_view label) {
    const D3D12_HEAP_PROPERTIES where{.Type = heap, .CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN, .MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN, .CreationNodeMask = 0, .VisibleNodeMask = 0};
    ComPtr<ID3D12Resource> out;
    if (const HRESULT r = device->CreateCommittedResource3(&where, D3D12_HEAP_FLAG_NONE, &d, D3D12_BARRIER_LAYOUT_UNDEFINED, nullptr, nullptr, 0, nullptr, IID_PPV_ARGS(&out)); FAILED(r))
        return fail(refused(r, std::format("no memory for '{}' of {} bytes", label, d.Width)));
    out->SetName(wide(label).c_str());
    return out;
}

Result<std::shared_ptr<Buffer>> DeviceState::make_buffer(const BufferDesc& d) {
    if (d.size == 0 || d.size > limits.max_buffer_size)
        return fail(Error{.code = d.size == 0 ? ErrorCode::invalid_value : ErrorCode::limit_exceeded,
                          .message = std::format("buffer '{}' has size {}, allowed is 1 to {}", d.label, d.size, limits.max_buffer_size),
                          .path = "size"});
    const auto described = describe_buffer(d.size, d.memory == MemoryType::gpu ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE);
    auto resource = make_resource(described, d.memory == MemoryType::gpu ? D3D12_HEAP_TYPE_DEFAULT : d.memory == MemoryType::upload ? D3D12_HEAP_TYPE_UPLOAD : D3D12_HEAP_TYPE_READBACK, d.label);
    if (!resource) return std::unexpected(std::move(resource.error()));
    auto buffer = std::make_shared<Buffer>();
    buffer->resource = std::move(*resource);
    buffer->desc = d;
    buffer->gpu = buffer->resource->GetGPUVirtualAddress();
    if (d.memory != MemoryType::gpu) {
        const D3D12_RANGE nothing{0, 0};  // of an upload buffer is read by the CPU
        void* mapped = nullptr;
        if (const HRESULT r = buffer->resource->Map(0, d.memory == MemoryType::upload ? &nothing : nullptr, &mapped); FAILED(r)) return fail(refused(r, std::format("cannot map buffer '{}'", d.label)));
        buffer->mapped = static_cast<std::byte*>(mapped);
    }
    buffer->allocation = std::make_unique<Allocation>(*this, buffer->resource.Get(), d.category, size_of(described));
    return buffer;
}

Result<std::shared_ptr<Accel>> DeviceState::make_accel(std::uint64_t size, std::string_view label) {
    constexpr std::uint64_t alignment = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT;
    const auto described = describe_buffer((size + alignment - 1) / alignment * alignment, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS | D3D12_RESOURCE_FLAG_RAYTRACING_ACCELERATION_STRUCTURE);
    auto resource = make_resource(described, D3D12_HEAP_TYPE_DEFAULT, label);
    if (!resource) return std::unexpected(std::move(resource.error()));
    auto accel = std::make_shared<Accel>();
    accel->resource = std::move(*resource);
    accel->address = accel->resource->GetGPUVirtualAddress();
    accel->allocation = std::make_unique<Allocation>(*this, accel->resource.Get(), MemoryCategory::acceleration_structure, size_of(described));
    return accel;
}

// What an empty Descriptor leads to.
void DeviceState::make_nulls() {
    for (std::uint32_t i = 0; i < null_places; ++i) (void)view_pool->take({});  // the first places, in order
    const auto read = [&](std::uint32_t place, D3D12_SHADER_RESOURCE_VIEW_DESC v) {
        v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        device->CreateShaderResourceView(nullptr, &v, view_pool->source(place));
        view_pool->publish(place);
    };
    const auto write = [&](std::uint32_t place, const D3D12_UNORDERED_ACCESS_VIEW_DESC& v) {
        device->CreateUnorderedAccessView(nullptr, nullptr, &v, view_pool->source(place));
        view_pool->publish(place);
    };
    D3D12_SHADER_RESOURCE_VIEW_DESC r{};
    r.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    r.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    r.Texture2D.MipLevels = 1;
    read(null_texture, r);
    r = {};
    r.Format = DXGI_FORMAT_R32_TYPELESS;
    r.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    r.Buffer.NumElements = 1;
    r.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
    read(null_buffer, r);
    r = {};
    r.ViewDimension = D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE;
    read(null_accel, r);
    D3D12_UNORDERED_ACCESS_VIEW_DESC w{};
    w.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    w.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    write(null_storage, w);
    w = {};
    w.Format = DXGI_FORMAT_R32_TYPELESS;
    w.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    w.Buffer.NumElements = 1;
    w.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
    write(null_writable_buffer, w);

    const auto place = sampler_pool->take({.kind = DescriptorPool::Kind::sampler});
    const D3D12_SAMPLER_DESC plain{.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT, .AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP, .AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP, .AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                   .MipLODBias = 0, .MaxAnisotropy = 1, .ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER, .BorderColor = {}, .MinLOD = 0, .MaxLOD = FLT_MAX};
    device->CreateSampler(&plain, sampler_pool->source(*place));
    sampler_pool->publish(*place);
}

std::uint32_t DeviceState::sampler_table(std::vector<std::uint32_t> places) {
    if (places.size() == 1) return places.front();
    const std::lock_guard lock(samplers_mutex_);
    if (const auto found = sampler_tables_.find(places); found != sampler_tables_.end()) return found->second;
    const auto count = static_cast<std::uint32_t>(places.size());
    if (count > D3D12_MAX_SHADER_VISIBLE_SAMPLER_HEAP_SIZE - sampler_table_end_) return 0;
    const std::uint32_t first = std::exchange(sampler_table_end_, sampler_table_end_ + count);
    for (std::uint32_t i = 0; i < count; ++i) device->CopyDescriptorsSimple(1, sampler_pool->cpu(first + i), sampler_pool->source(places[i]), D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
    sampler_tables_.emplace(std::move(places), first);
    return first;
}

}  // namespace detail

using namespace detail;

Result<Owned<HeapHandle>> Device::create_heap(const HeapDesc& desc) {
    constexpr std::uint64_t alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    const std::uint64_t size = (desc.size + alignment - 1) / alignment * alignment;
    const D3D12_HEAP_DESC d{.SizeInBytes = size, .Properties = {.Type = D3D12_HEAP_TYPE_DEFAULT, .CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN, .MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN, .CreationNodeMask = 0, .VisibleNodeMask = 0},
                            .Alignment = alignment, .Flags = D3D12_HEAP_FLAG_ALLOW_ALL_BUFFERS_AND_TEXTURES};
    auto heap = std::make_shared<Heap>();
    const HRESULT r = desc.size == 0 ? E_INVALIDARG : state_->device->CreateHeap(&d, IID_PPV_ARGS(&heap->heap));
    if (FAILED(r)) return state_->failure("create heap", Error{.code = ErrorCode::limit_exceeded, .message = std::format("cannot allocate heap '{}' of {} bytes ({})", desc.label, desc.size, reason_of(r))});
    heap->heap->SetName(wide(desc.label).c_str());
    heap->desc = desc;
    heap->allocation = std::make_unique<Allocation>(*state_, heap->heap.Get(), desc.category, size);
    return Owned<HeapHandle>(state_, state_->heaps.insert(std::move(heap)));
}

Result<Footprint> Device::footprint(const TextureDesc& desc) {
    if (auto ok = check(*state_, desc); !ok) return state_->failure("footprint", std::move(ok.error()));
    Footprint out;
    out.size = state_->size_of(describe(desc), &out.alignment);
    if (out.size == ~std::uint64_t{0}) return state_->failure("footprint", Error{.code = ErrorCode::invalid_value, .message = std::format("D3D12 does not take texture '{}'", desc.label)});
    return out;
}

Result<Owned<TextureHandle>> Device::create_texture(const TextureDesc& desc) {
    if (auto ok = check(*state_, desc); !ok) return state_->failure("create texture", std::move(ok.error()));
    const auto described = describe(desc);
    const auto clear = clear_value(desc);
    const D3D12_HEAP_PROPERTIES where{.Type = D3D12_HEAP_TYPE_DEFAULT, .CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN, .MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN, .CreationNodeMask = 0, .VisibleNodeMask = 0};
    ComPtr<ID3D12Resource> resource;
    if (const HRESULT r = state_->device->CreateCommittedResource3(&where, D3D12_HEAP_FLAG_NONE, &described, D3D12_BARRIER_LAYOUT_UNDEFINED, clear ? &*clear : nullptr, nullptr, 0, nullptr, IID_PPV_ARGS(&resource)); FAILED(r))
        return state_->failure("create texture", refused(r, std::format("no memory for texture '{}'", desc.label)));
    auto texture = wrap(resource, desc);
    texture->allocation = std::make_unique<Allocation>(*state_, resource.Get(), desc.category, state_->size_of(described));
    return Owned<TextureHandle>(state_, state_->textures.insert(std::move(texture)));
}

Result<Owned<TextureHandle>> Device::create_placed_texture(const TextureDesc& desc, HeapHandle heap_handle, std::uint64_t offset) {
    const auto heap = state_->heaps.get(heap_handle);
    if (!heap) return state_->failure("create placed texture", stale(heap_handle, "heap"));
    const auto size = footprint(desc);
    if (!size) return std::unexpected(size.error());
    if (offset % size->alignment != 0 || offset > heap->desc.size || size->size > heap->desc.size - offset)
        return state_->failure("create placed texture",
            Error{.code = ErrorCode::invalid_value, .message = std::format("texture '{}' needs {} bytes aligned to {}; offset {} does not fit heap '{}' of {}", desc.label,
                                         size->size, size->alignment, offset, heap->desc.label, heap->desc.size), .path = "offset"});
    const auto described = describe(desc);
    const auto clear = clear_value(desc);
    ComPtr<ID3D12Resource> resource;
    if (const HRESULT r = state_->device->CreatePlacedResource2(heap->heap.Get(), offset, &described, D3D12_BARRIER_LAYOUT_UNDEFINED, clear ? &*clear : nullptr, 0, nullptr, IID_PPV_ARGS(&resource)); FAILED(r))
        return state_->failure("create placed texture", refused(r, std::format("D3D12 refused texture '{}'", desc.label)));
    auto texture = wrap(resource, desc);
    texture->heap = heap;
    return Owned<TextureHandle>(state_, state_->textures.insert(std::move(texture)));
}

Result<Owned<SamplerHandle>> Device::create_sampler(const SamplerDesc& desc) {
    if (desc.max_anisotropy < 1 || desc.max_anisotropy > 16)
        return state_->failure("create sampler", Error{.code = ErrorCode::invalid_value, .message = "anisotropy must be 1 to 16", .path = "max_anisotropy"});
    auto sampler = std::make_shared<Sampler>();
    const std::lock_guard lock(state_->samplers_mutex_);
    const auto same = [&](const auto& known) {
        const SamplerDesc& k = known.first;
        return k.min_mag == desc.min_mag && k.mip == desc.mip && k.address == desc.address && k.max_anisotropy == desc.max_anisotropy && k.compare == desc.compare;
    };
    if (const auto found = std::ranges::find_if(state_->sampler_places_, same); found != state_->sampler_places_.end()) {
        sampler->place = found->second;
        return Owned<SamplerHandle>(state_, state_->samplers.insert(std::move(sampler)));
    }
    const auto place = state_->sampler_pool->take({.kind = DescriptorPool::Kind::sampler});
    if (!place) return state_->failure("create sampler", Error{.code = ErrorCode::limit_exceeded, .message = std::format("more than {} different samplers", kKeptSamplers)});
    const auto filter = [](Filter f) { return f == Filter::linear ? D3D12_FILTER_TYPE_LINEAR : D3D12_FILTER_TYPE_POINT; };
    const auto mode = [](AddressMode a) {
        return a == AddressMode::repeat ? D3D12_TEXTURE_ADDRESS_MODE_WRAP : a == AddressMode::mirror ? D3D12_TEXTURE_ADDRESS_MODE_MIRROR : D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    };
    const auto reduction = desc.compare == CompareOp::never ? D3D12_FILTER_REDUCTION_TYPE_STANDARD : D3D12_FILTER_REDUCTION_TYPE_COMPARISON;
    const bool anisotropic = desc.max_anisotropy > 1 && desc.min_mag == Filter::linear && desc.mip == Filter::linear;
    const D3D12_SAMPLER_DESC d{.Filter = anisotropic ? D3D12_ENCODE_ANISOTROPIC_FILTER(reduction) : D3D12_ENCODE_BASIC_FILTER(filter(desc.min_mag), filter(desc.min_mag), filter(desc.mip), reduction),
                               .AddressU = mode(desc.address.u), .AddressV = mode(desc.address.v), .AddressW = mode(desc.address.v), .MipLODBias = 0, .MaxAnisotropy = desc.max_anisotropy,
                               .ComparisonFunc = to_d3d12(desc.compare), .BorderColor = {}, .MinLOD = 0, .MaxLOD = FLT_MAX};
    state_->device->CreateSampler(&d, state_->sampler_pool->source(*place));
    state_->sampler_pool->publish(*place);
    state_->sampler_places_.emplace_back(desc, *place);
    sampler->place = *place;
    return Owned<SamplerHandle>(state_, state_->samplers.insert(std::move(sampler)));
}

Result<Descriptor> Device::buffer_descriptor(BufferHandle handle, std::uint64_t offset, std::uint32_t stride) {
    const auto buffer = state_->buffers.get(handle);
    if (!buffer) return state_->failure("buffer descriptor", stale(handle, "buffer"));
    if (auto wrong = check_buffer_view(buffer->desc, offset, stride)) return state_->failure("buffer descriptor", std::move(*wrong));
    if (stride == 0) stride = buffer->desc.element_size;
    const std::lock_guard lock(buffer->views_mutex);
    std::unique_ptr<Place>& cached = buffer->views[{offset, stride}];
    if (!cached) {
        DescriptorPool& pool = *state_->view_pool;
        const std::uint64_t size = buffer->desc.size - offset;
        const auto place = pool.take({.kind = DescriptorPool::Kind::buffer, .resource = buffer->resource.Get(), .offset = offset, .size = size});
        if (!place) return state_->failure("buffer descriptor", no_place(buffer->desc.label));
        cached = std::make_unique<Place>(state_->view_pool, *place);
        D3D12_SHADER_RESOURCE_VIEW_DESC v{};
        v.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        if (stride == 0) {  // only a block can use it, which knows the size of its elements
            v.Format = DXGI_FORMAT_R32_TYPELESS;
            v.Buffer = {.FirstElement = 0, .NumElements = 1, .StructureByteStride = 0, .Flags = D3D12_BUFFER_SRV_FLAG_RAW};
        } else {
            v.Buffer = {.FirstElement = offset / stride, .NumElements = static_cast<UINT>(size / stride), .StructureByteStride = stride, .Flags = D3D12_BUFFER_SRV_FLAG_NONE};
        }
        state_->device->CreateShaderResourceView(stride == 0 ? nullptr : buffer->resource.Get(), &v, pool.source(*place));
        pool.publish(*place);
    }
    return Descriptor{cached->index};
}

Result<Descriptor> Device::texture_descriptor(TextureHandle handle, std::uint32_t first_mip, std::uint32_t mip_count) {
    const auto texture = state_->textures.get(handle);
    if (!texture) return state_->failure("texture descriptor", stale(handle, "texture"));
    if (!rhi::has(texture->desc.usage, TextureUsage::sampled))
        return state_->failure("texture descriptor", Error{.code = ErrorCode::invalid_value, .message = std::format("texture '{}' lacks sampled usage", texture->desc.label), .path = "usage"});
    return view(*state_, *texture, first_mip, mip_count, false);
}

Result<Descriptor> Device::storage_descriptor(TextureHandle handle, std::uint32_t mip) {
    const auto texture = state_->textures.get(handle);
    if (!texture) return state_->failure("storage descriptor", stale(handle, "texture"));
    if (!rhi::has(texture->desc.usage, TextureUsage::storage) && !rhi::has(texture->desc.usage, TextureUsage::storage_atomic))
        return state_->failure("storage descriptor", Error{.code = ErrorCode::invalid_value, .message = std::format("texture '{}' lacks storage usage", texture->desc.label), .path = "usage"});
    return view(*state_, *texture, mip, 1, true);
}

Result<Descriptor> Device::sampler_descriptor(SamplerHandle handle) {
    const auto sampler = state_->samplers.get(handle);
    if (!sampler) return state_->failure("sampler descriptor", stale(handle, "sampler"));
    return Descriptor{sampler->place};
}

Result<Owned<UpscalerHandle>> Device::create_upscaler(const UpscalerDesc&) {
    return state_->failure("create upscaler", std::move(state_->need(Capability::temporal_upscaler, "an upscaler").error()));
}

}  // namespace aether::rhi
