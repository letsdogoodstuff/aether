#include "internal.h"

#include <algorithm>
#include <cstring>
#include <format>

namespace aether::rhi::detail {
namespace {

constexpr D3D12_BARRIER_SYNC kGeometry = D3D12_BARRIER_SYNC_INDEX_INPUT | D3D12_BARRIER_SYNC_VERTEX_SHADING;
constexpr D3D12_BARRIER_SYNC kPixels = D3D12_BARRIER_SYNC_PIXEL_SHADING | D3D12_BARRIER_SYNC_DEPTH_STENCIL | D3D12_BARRIER_SYNC_RENDER_TARGET;
constexpr D3D12_BARRIER_SYNC kCopies = D3D12_BARRIER_SYNC_COPY | D3D12_BARRIER_SYNC_CLEAR_UNORDERED_ACCESS_VIEW;
constexpr D3D12_BARRIER_SYNC kBuilds = D3D12_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE | D3D12_BARRIER_SYNC_COPY_RAYTRACING_ACCELERATION_STRUCTURE | D3D12_BARRIER_SYNC_EMIT_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO;
constexpr std::array kStageGroups{kGeometry, kPixels, D3D12_BARRIER_SYNC_COMPUTE_SHADING, kCopies, kBuilds, D3D12_BARRIER_SYNC_EXECUTE_INDIRECT};

bool meets(D3D12_BARRIER_SYNC sync, D3D12_BARRIER_SYNC group) {
    if ((sync & D3D12_BARRIER_SYNC_ALL) != 0) return true;  // a bit of its own
    if ((sync & D3D12_BARRIER_SYNC_ALL_SHADING) != 0 && (group & (kGeometry | kPixels | D3D12_BARRIER_SYNC_COMPUTE_SHADING)) != 0) return true;
    return (sync & group) != 0;
}

void add(Scope& to, const Scope& more) {
    to.sync |= more.sync;
    to.access |= more.access;
}

// What a global barrier from or to everything names: a compute list takes no accesses of the graphics stages.
D3D12_BARRIER_ACCESS all_writes(QueueType queue) {
    constexpr D3D12_BARRIER_ACCESS compute = D3D12_BARRIER_ACCESS_UNORDERED_ACCESS | D3D12_BARRIER_ACCESS_COPY_DEST | D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_WRITE;
    return queue == QueueType::compute ? compute : compute | D3D12_BARRIER_ACCESS_RENDER_TARGET;
}
D3D12_BARRIER_ACCESS all_reads(QueueType queue) {
    constexpr D3D12_BARRIER_ACCESS compute = D3D12_BARRIER_ACCESS_CONSTANT_BUFFER | D3D12_BARRIER_ACCESS_SHADER_RESOURCE | D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT | D3D12_BARRIER_ACCESS_COPY_SOURCE | D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_READ;
    return queue == QueueType::compute ? compute : compute | D3D12_BARRIER_ACCESS_VERTEX_BUFFER | D3D12_BARRIER_ACCESS_INDEX_BUFFER;
}

// D3D12 refuses the whole list for a global barrier
// - from COMMON, but to COMMON: see all_writes;
// - with a stage that has none of its accesses beside it: so both are always added together;
// - from a depth write, but to depth. What a texture for depth holds has a barrier of its own; here only the order counts;
// - with an access of the graphics stages, in a compute list.
// Measured on Agility SDK 1.621.0, driver 565.90, not documented. tests/rhi/barrier_rules_win32.cpp shows it.
D3D12_GLOBAL_BARRIER global_barrier(const Scope& from, const Scope& to) {
    D3D12_BARRIER_ACCESS before = from.access;
    if ((before & D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE) != 0) before = (before & ~D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE) | D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ;
    return {.SyncBefore = from.sync, .SyncAfter = to.sync, .AccessBefore = before, .AccessAfter = to.access};
}

// Where and how a use reaches memory. For buffers and acceleration structures if there is no texture.
Scope scope_of(Use use, const Texture* texture) {
    Scope out;
    const auto add = [&](Use bit, D3D12_BARRIER_SYNC sync, D3D12_BARRIER_ACCESS access) {
        if (!any(use & bit)) return;
        out.sync |= sync;
        out.access |= access;
    };
    // A texture that is only for storage is read as such, in the same layout as when it is written.
    const bool stored = texture != nullptr && !has(texture->desc.usage, TextureUsage::sampled);
    const D3D12_BARRIER_ACCESS read = texture == nullptr ? D3D12_BARRIER_ACCESS_SHADER_RESOURCE | D3D12_BARRIER_ACCESS_CONSTANT_BUFFER : stored ? D3D12_BARRIER_ACCESS_UNORDERED_ACCESS : D3D12_BARRIER_ACCESS_SHADER_RESOURCE;
    const D3D12_BARRIER_ACCESS write = texture == nullptr ? D3D12_BARRIER_ACCESS_UNORDERED_ACCESS | D3D12_BARRIER_ACCESS_SHADER_RESOURCE : D3D12_BARRIER_ACCESS_UNORDERED_ACCESS;
    add(Use::indirect_args, D3D12_BARRIER_SYNC_EXECUTE_INDIRECT, D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT);
    add(Use::vertex_input, D3D12_BARRIER_SYNC_VERTEX_SHADING | D3D12_BARRIER_SYNC_INDEX_INPUT, D3D12_BARRIER_ACCESS_VERTEX_BUFFER | D3D12_BARRIER_ACCESS_INDEX_BUFFER);
    add(Use::vertex_read, D3D12_BARRIER_SYNC_VERTEX_SHADING, read);
    add(Use::fragment_read, D3D12_BARRIER_SYNC_PIXEL_SHADING, read);
    add(Use::compute_read, D3D12_BARRIER_SYNC_COMPUTE_SHADING, read);
    add(Use::copy_read, D3D12_BARRIER_SYNC_COPY, D3D12_BARRIER_ACCESS_COPY_SOURCE);
    add(Use::depth_read, D3D12_BARRIER_SYNC_DEPTH_STENCIL, D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ);
    add(Use::accel_input, D3D12_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE, D3D12_BARRIER_ACCESS_SHADER_RESOURCE);
    add(Use::accel_read, D3D12_BARRIER_SYNC_COMPUTE_SHADING | D3D12_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE | D3D12_BARRIER_SYNC_COPY_RAYTRACING_ACCELERATION_STRUCTURE | D3D12_BARRIER_SYNC_EMIT_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO,
        D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_READ);
    add(Use::compute_write, D3D12_BARRIER_SYNC_COMPUTE_SHADING, write);
    add(Use::fragment_write, D3D12_BARRIER_SYNC_PIXEL_SHADING, write);
    add(Use::color_target, D3D12_BARRIER_SYNC_RENDER_TARGET, D3D12_BARRIER_ACCESS_RENDER_TARGET);
    add(Use::depth_target, D3D12_BARRIER_SYNC_DEPTH_STENCIL, D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ | D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE);
    // fill_buffer clears a view for unordered access.
    if (texture == nullptr) add(Use::copy_write, D3D12_BARRIER_SYNC_COPY | D3D12_BARRIER_SYNC_CLEAR_UNORDERED_ACCESS_VIEW, D3D12_BARRIER_ACCESS_COPY_DEST | D3D12_BARRIER_ACCESS_UNORDERED_ACCESS);
    else add(Use::copy_write, D3D12_BARRIER_SYNC_COPY, D3D12_BARRIER_ACCESS_COPY_DEST);
    add(Use::accel_write, D3D12_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE | D3D12_BARRIER_SYNC_COPY_RAYTRACING_ACCELERATION_STRUCTURE,
        D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_READ | D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_WRITE);
    return out;
}

// The one layout that serves all of the uses. CommandShared::allowed() has refused those that have none.
D3D12_BARRIER_LAYOUT layout_of(Use use, const Texture& texture) {
    constexpr Use shader_reads = Use::vertex_read | Use::fragment_read | Use::compute_read;
    if (use == Use::none) return D3D12_BARRIER_LAYOUT_UNDEFINED;
    if (use == Use::present) return D3D12_BARRIER_LAYOUT_PRESENT;
    if (any(use & (Use::compute_write | Use::fragment_write))) return D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS;
    if (any(use & Use::color_target)) return D3D12_BARRIER_LAYOUT_RENDER_TARGET;
    if (any(use & Use::depth_target)) return D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE;
    if (any(use & Use::copy_write)) return D3D12_BARRIER_LAYOUT_COPY_DEST;
    if (use == Use::depth_read) return D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_READ;
    if (any(use & Use::depth_read)) return D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_GENERIC_READ_COMPUTE_QUEUE_ACCESSIBLE;
    if (use == Use::copy_read) return D3D12_BARRIER_LAYOUT_COPY_SOURCE;
    if (any(use & shader_reads) && !has(texture.desc.usage, TextureUsage::sampled)) return D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS;
    if (any(use & Use::copy_read)) return D3D12_BARRIER_LAYOUT_GENERIC_READ;
    return D3D12_BARRIER_LAYOUT_SHADER_RESOURCE;
}

D3D12_TEXTURE_BARRIER layout_barrier(const Texture& texture, Use before, Use after, std::uint32_t first_mip, std::uint32_t mip_count) {
    const Scope from = scope_of(before, &texture), to = scope_of(after, &texture);
    const std::uint32_t layers = texture.desc.kind == TextureKind::d3 ? 1 : texture.desc.depth_or_layers;
    D3D12_TEXTURE_BARRIER b{.SyncBefore = from.sync, .SyncAfter = to.sync, .AccessBefore = from.access, .AccessAfter = to.access, .LayoutBefore = layout_of(before, texture), .LayoutAfter = layout_of(after, texture),
                            .pResource = texture.resource.Get(), .Subresources = {.IndexOrFirstMipLevel = first_mip, .NumMipLevels = mip_count, .FirstArraySlice = 0, .NumArraySlices = layers, .FirstPlane = 0, .NumPlanes = 1},
                            .Flags = D3D12_TEXTURE_BARRIER_FLAG_NONE};
    if (before == Use::none) {  // what the memory was used for before has to be over, but not kept
        b.SyncBefore = D3D12_BARRIER_SYNC_ALL;
        b.AccessBefore = D3D12_BARRIER_ACCESS_NO_ACCESS;
        b.Flags = D3D12_TEXTURE_BARRIER_FLAG_DISCARD;
    }
    if (before == Use::present) b.SyncBefore = D3D12_BARRIER_SYNC_NONE, b.AccessBefore = D3D12_BARRIER_ACCESS_NO_ACCESS;
    if (after == Use::present) b.SyncAfter = D3D12_BARRIER_SYNC_NONE, b.AccessAfter = D3D12_BARRIER_ACCESS_NO_ACCESS;
    return b;
}

D3D12_TEXTURE_COPY_LOCATION place_in(const Texture& texture, const Region& r) {
    const std::uint32_t layer = texture.desc.kind == TextureKind::d3 ? 0 : r.slice;
    D3D12_TEXTURE_COPY_LOCATION out{};
    out.pResource = texture.resource.Get();
    out.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    out.SubresourceIndex = r.mip + layer * texture.desc.mips;
    return out;
}

D3D12_TEXTURE_COPY_LOCATION place_in(const Buffer& buffer, std::uint64_t offset, std::uint64_t pitch, const Texture& texture, const Region& r) {
    const Format format = texture.desc.format;
    const auto whole = [&](std::uint32_t size) { return is_block(format) ? (size + 3) / 4 * 4 : size; };  // blocks
    D3D12_TEXTURE_COPY_LOCATION out{};
    out.pResource = buffer.resource.Get();
    out.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    out.PlacedFootprint = {.Offset = offset, .Footprint = {.Format = is_depth(format) ? DXGI_FORMAT_R32_TYPELESS : to_dxgi(format), .Width = whole(r.width), .Height = whole(r.height), .Depth = 1, .RowPitch = static_cast<UINT>(pitch)}};
    return out;
}

}  // namespace

bool CommandState::open() {
    if (!recorder->list && !device->make_list(*recorder)) return false;
    ID3D12GraphicsCommandList7* list = recorder->list.Get();
    if (FAILED(list->Reset(recorder->allocator.Get(), nullptr))) return false;
    if (!label.empty()) list->SetName(wide(label).c_str());
    const std::array<ID3D12DescriptorHeap*, 2> heaps{device->view_pool->heap(), device->sampler_pool->heap()};
    list->SetDescriptorHeaps(static_cast<UINT>(heaps.size()), heaps.data());
    list->EndQuery(recorder->timestamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
    recorder->taken[0] = true;
    return true;
}

void CommandState::close() {
    if (errors.empty()) flush_barriers();
    ID3D12GraphicsCommandList7* list = recorder->list.Get();
    list->EndQuery(recorder->timestamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);
    std::vector<bool>& taken = recorder->taken;
    taken[1] = true;
    for (std::size_t first = 0; first < taken.size();) {  // only what was taken can be copied
        std::size_t end = first;
        while (end < taken.size() && taken[end]) ++end;
        if (end > first) list->ResolveQueryData(recorder->timestamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, static_cast<UINT>(first), static_cast<UINT>(end - first), recorder->ticks->resource.Get(), first * sizeof(std::uint64_t));
        first = end + 1;
    }
    if (const HRESULT r = shut(); FAILED(r)) error(ErrorCode::internal, "submit", std::format("D3D12 refuses the commands ({}); AETHER_D3D12_DEBUG=1 tells which", reason_of(r)));
}

HRESULT CommandState::shut() {
    const HRESULT r = recorder->list->Close();
    if (FAILED(r)) recorder->list.Reset();  // such a list can never be used again; its allocator can
    return r;
}

void CommandState::abandon() {
    if (!finished) shut();
}

// ---- barriers, timers

ID3D12GraphicsCommandList7* CommandState::work(D3D12_BARRIER_SYNC stages) {
    waits_for_all |= device->full_barriers;
    flush_barriers();
    start_passes();
    worked(stages);
    return recorder->list.Get();
}

ID3D12GraphicsCommandList7* CommandState::draw() {
    worked(kGeometry | kPixels);
    return recorder->list.Get();
}

void CommandState::worked(D3D12_BARRIER_SYNC stages) {
    for (std::size_t i = 0; i < owed.size(); ++i)
        if (meets(stages, kStageGroups[i])) owed[i] = {};
}

void CommandState::order(Use before, Use after) {
    const Scope from = scope_of(before, nullptr);
    Scope to = scope_of(after, nullptr);
    // Fragments trace, too. D3D12 allows this access only with the stages of all shaders together, so it is asked for only where a
    // build may lie before: also behind a barrier for others that read the structure, whose flush did not reach the fragments.
    if ((before == Use::none || any(before & (Use::accel_write | Use::accel_read))) && any(after & Use::fragment_read)) add(to, {D3D12_BARRIER_SYNC_ALL_SHADING, D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_READ});
    if (to.sync == D3D12_BARRIER_SYNC_NONE || (from.sync == D3D12_BARRIER_SYNC_NONE && before != Use::none)) return;
    if (before == Use::none) waits_for_all = true;
    add(global_from, from);
    add(global_to, to);
}

void CommandState::transition(const Texture& texture, Use before, Use after, std::uint32_t first_mip, std::uint32_t mip_count) {
    if (after == Use::none) return;  // the next barrier discards what is in it
    // Barriers of one call have no order among them.
    const auto same = [&](const D3D12_TEXTURE_BARRIER& b) {
        const auto& s = b.Subresources;
        return b.pResource == texture.resource.Get() && s.IndexOrFirstMipLevel < first_mip + mip_count && first_mip < s.IndexOrFirstMipLevel + s.NumMipLevels;
    };
    if (std::ranges::any_of(layouts, same)) flush_barriers();
    layouts.push_back(layout_barrier(texture, before, after, first_mip, mip_count));
}

// First what the other resources wrote has to leave the caches, and only then may this one write to the same memory, which
// discarding does.
void CommandState::take_over(const Texture& texture, Use previous, Use after) {
    flush_barriers();
    if (after == Use::none) return;
    global_from = scope_of(previous, nullptr);
    global_to = scope_of(after, &texture);
    waits_for_all = global_from.sync == D3D12_BARRIER_SYNC_NONE;
    const D3D12_BARRIER_SYNC reached = global_to.sync;
    flush_barriers();
    D3D12_TEXTURE_BARRIER b = layout_barrier(texture, Use::none, after, 0, texture.desc.mips);
    b.SyncBefore = reached;
    layouts.push_back(b);
    flush_barriers();
}

void CommandState::flush_barriers() {
    const Scope everything{D3D12_BARRIER_SYNC_ALL, all_writes(queue)};
    if (waits_for_all) global_from = everything;
    if (device->full_barriers && waits_for_all) global_to = {D3D12_BARRIER_SYNC_ALL, all_writes(queue) | all_reads(queue)};
    const auto before = owed;  // barriers of one call have no order among them
    Scope passed_from, passed_to;
    const auto pass_on = [&](Scope from, const Scope& to) {
        if (from.sync == D3D12_BARRIER_SYNC_NONE || to.sync == D3D12_BARRIER_SYNC_NONE) return;
        Scope earlier;
        if (from.sync != D3D12_BARRIER_SYNC_ALL)
            for (std::size_t i = 0; i < owed.size(); ++i)
                if (meets(from.sync, kStageGroups[i])) add(earlier, before[i]);
        if ((earlier.sync & D3D12_BARRIER_SYNC_ALL) != 0) earlier = everything;  // the bit goes alone
        if (earlier.sync != D3D12_BARRIER_SYNC_NONE) add(passed_from, earlier), add(passed_to, to);
        // A texture whose contents are dropped has no access before.
        if (from.access == D3D12_BARRIER_ACCESS_NO_ACCESS) from = from.sync == D3D12_BARRIER_SYNC_ALL ? everything : Scope{};
        add(from, earlier);
        if ((from.sync & D3D12_BARRIER_SYNC_ALL) != 0) from = everything;
        for (std::size_t i = 0; i < owed.size(); ++i)
            if (meets(to.sync, kStageGroups[i])) add(owed[i], from);
    };
    pass_on(global_from, global_to);
    for (const D3D12_TEXTURE_BARRIER& b : layouts) pass_on({b.SyncBefore, b.AccessBefore}, {b.SyncAfter, b.AccessAfter});
    if ((passed_from.sync & D3D12_BARRIER_SYNC_ALL) != 0) passed_from = everything;

    std::array<D3D12_GLOBAL_BARRIER, 2> globals{};
    std::array<D3D12_BARRIER_GROUP, 2> groups{};
    UINT32 global_count = 0, count = 0;
    if (global_to.sync != D3D12_BARRIER_SYNC_NONE) globals[global_count++] = global_barrier(global_from, global_to);
    if (passed_to.sync != D3D12_BARRIER_SYNC_NONE) globals[global_count++] = global_barrier(passed_from, passed_to);
    if (global_count > 0) {
        groups[count].Type = D3D12_BARRIER_TYPE_GLOBAL;
        groups[count].NumBarriers = global_count;
        groups[count++].pGlobalBarriers = globals.data();
    }
    if (!layouts.empty()) {
        groups[count].Type = D3D12_BARRIER_TYPE_TEXTURE;
        groups[count].NumBarriers = static_cast<UINT32>(layouts.size());
        groups[count++].pTextureBarriers = layouts.data();
    }
    if (count > 0) recorder->list->Barrier(count, groups.data());
    global_from = global_to = {};
    waits_for_all = false;
    layouts.clear();
}

void CommandState::take_timestamp(std::uint32_t index) {
    if (!device->desc.gpu_timers) return;
    recorder->list->EndQuery(recorder->timestamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, kOwnTimestamps + index);
    recorder->taken[kOwnTimestamps + index] = true;
    last_timestamp = static_cast<int>(index);
    untimed = false;
}

// ---- binding

void CommandState::set_pipeline(const Pipeline& p) {
    ID3D12GraphicsCommandList7* list = recorder->list.Get();
    list->SetPipelineState(p.state.Get());
    if (p.is_compute) return list->SetComputeRootSignature(p.root.Get());
    list->SetGraphicsRootSignature(p.root.Get());
    const Topology t = p.graphics.topology;
    if (p.graphics.mesh.empty()) list->IASetPrimitiveTopology(t == Topology::triangles ? D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST : t == Topology::lines ? D3D_PRIMITIVE_TOPOLOGY_LINELIST : D3D_PRIMITIVE_TOPOLOGY_POINTLIST);
    give_vertices();
}

std::optional<std::uint32_t> CommandState::table(std::uint32_t count, std::string_view command) {
    Recorder& r = *recorder;
    const std::uint32_t room = device->view_pool->chunk_size();
    if (r.chunks.empty() || r.used + count > room) {
        const auto chunk = count <= room ? device->view_pool->take_chunk() : std::nullopt;
        if (!chunk) {
            error(ErrorCode::limit_exceeded, command, std::format("no room for a table of {} views: the lists that are not finished use {} chunks of {}", count, kViewChunks, room));
            return std::nullopt;
        }
        r.chunks.push_back(*chunk);
        r.used = 0;
    }
    return r.chunks.back() + std::exchange(r.used, r.used + count);
}

// Puts the view of one part of a block into its table.
bool CommandState::write_view(const NativePart& part, const ShaderBinding& binding, std::uint64_t descriptor, std::uint32_t place) {
    using Kind = DescriptorPool::Kind;
    DescriptorPool& pool = *device->view_pool;
    const D3D12_CPU_DESCRIPTOR_HANDLE to = pool.cpu(place);
    const DescriptorPool::Info* info = pool.info(descriptor);
    const auto wrong = [&](std::string message) {
        const auto field = std::ranges::find_if(binding.fields, [&](const ShaderField& f) { return part.offset >= f.offset && part.offset < f.offset + std::max(f.size, 1u); });
        error(ErrorCode::invalid_value, "bind_block", std::format("'{}.{}' of pipeline '{}' {}", binding.name, field == binding.fields.end() ? "?" : field->name, pipeline->label, message));
        return false;
    };
    const Kind wanted = part.kind == NativeKind::buffer ? Kind::buffer : part.kind == NativeKind::acceleration_structure ? Kind::accel : part.writable ? Kind::storage : Kind::texture;
    if (descriptor != 0 && (info == nullptr || info->kind != wanted))
        return wrong(wanted == Kind::buffer    ? "needs a buffer_descriptor"
                     : wanted == Kind::accel   ? "needs a tlas_descriptor"
                     : wanted == Kind::storage ? "needs a storage_descriptor"
                                               : "needs a texture_descriptor");
    if (wanted != Kind::buffer || descriptor == 0) {
        const std::uint32_t from = descriptor != 0 ? static_cast<std::uint32_t>(descriptor)
                                   : wanted == Kind::buffer  ? (part.writable ? null_writable_buffer : null_buffer)
                                   : wanted == Kind::accel   ? null_accel
                                   : wanted == Kind::storage ? null_storage
                                                             : null_texture;
        device->device->CopyDescriptorsSimple(1, to, pool.source(from), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        return true;
    }
    const bool raw = part.size == 0;  // a ByteAddressBuffer
    const std::uint64_t element = raw ? 4 : part.size;
    if (raw && info->offset % D3D12_RAW_UAV_SRV_BYTE_ALIGNMENT != 0) return wrong(std::format("needs a buffer from an offset that is a multiple of {}", D3D12_RAW_UAV_SRV_BYTE_ALIGNMENT));
    if (info->offset % element != 0) return wrong(std::format("has elements of {} bytes, and offset {} is not a multiple of that", element, info->offset));
    const auto count = static_cast<UINT>(info->size / element);
    if (count == 0) return wrong(std::format("has elements of {} bytes, and the buffer ends before one", element));
    if (part.writable) {
        if (D3D12_HEAP_PROPERTIES heap{}; SUCCEEDED(info->resource->GetHeapProperties(&heap, nullptr)) && heap.Type != D3D12_HEAP_TYPE_DEFAULT) return wrong("may be written, and the GPU cannot write an upload buffer");
        D3D12_UNORDERED_ACCESS_VIEW_DESC v{};
        v.Format = raw ? DXGI_FORMAT_R32_TYPELESS : DXGI_FORMAT_UNKNOWN;
        v.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        v.Buffer = {.FirstElement = info->offset / element, .NumElements = count, .StructureByteStride = part.size, .CounterOffsetInBytes = 0, .Flags = raw ? D3D12_BUFFER_UAV_FLAG_RAW : D3D12_BUFFER_UAV_FLAG_NONE};
        device->device->CreateUnorderedAccessView(info->resource, nullptr, &v, to);
    } else {
        D3D12_SHADER_RESOURCE_VIEW_DESC v{};
        v.Format = raw ? DXGI_FORMAT_R32_TYPELESS : DXGI_FORMAT_UNKNOWN;
        v.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        v.Buffer = {.FirstElement = info->offset / element, .NumElements = count, .StructureByteStride = part.size, .Flags = raw ? D3D12_BUFFER_SRV_FLAG_RAW : D3D12_BUFFER_SRV_FLAG_NONE};
        device->device->CreateShaderResourceView(info->resource, &v, to);
    }
    return true;
}

void CommandState::set_root(int parameter, D3D12_GPU_DESCRIPTOR_HANDLE table) {
    if (pipeline->is_compute) recorder->list->SetComputeRootDescriptorTable(static_cast<UINT>(parameter), table);
    else recorder->list->SetGraphicsRootDescriptorTable(static_cast<UINT>(parameter), table);
}

bool CommandState::set_block(std::uint32_t slot, std::span<const std::byte> data) {
    const ShaderBinding& binding = pipeline->bindings[slot];
    const BindingLayout& layout = pipeline->layouts[slot];
    const auto descriptor = [&](const NativePart& part) {
        std::uint64_t value = 0;
        std::memcpy(&value, data.data() + part.offset, sizeof(value));
        return value;
    };
    if (layout.numbers >= 0) {
        const BumpAllocator::Slice slice = upload(binding.native_size, "bind_block");
        if (!slice.buffer) return false;
        for (const NativePart& part : layout.copied) std::memcpy(slice.data() + part.place, data.data() + part.offset, part.size);
        if (pipeline->is_compute) recorder->list->SetComputeRootConstantBufferView(static_cast<UINT>(layout.numbers), slice.address());
        else recorder->list->SetGraphicsRootConstantBufferView(static_cast<UINT>(layout.numbers), slice.address());
    }
    if (layout.views >= 0) {
        const auto first = table(static_cast<std::uint32_t>(layout.viewed.size()), "bind_block");
        if (!first) return false;
        for (std::uint32_t i = 0; i < layout.viewed.size(); ++i)
            if (!write_view(layout.viewed[i], binding, descriptor(layout.viewed[i]), *first + i)) return false;
        set_root(layout.views, device->view_pool->gpu(*first));
    }
    if (layout.samplers >= 0) {
        std::vector<std::uint32_t> places;
        for (const NativePart& part : layout.sampled) {
            const std::uint64_t value = descriptor(part);
            if (device->sampler_pool->info(value) == nullptr) {
                error(ErrorCode::invalid_value, "bind_block", std::format("'{}' of pipeline '{}' has something at offset {} that is not a sampler_descriptor", binding.name, pipeline->label, part.offset));
                return false;
            }
            places.push_back(static_cast<std::uint32_t>(value));
        }
        const std::size_t count = places.size();
        const std::uint32_t first = device->sampler_table(std::move(places));
        if (first == 0 && count > 1) {
            error(ErrorCode::limit_exceeded, "bind_block", "too many different sets of samplers");
            return false;
        }
        set_root(layout.samplers, device->sampler_pool->gpu(first));
    }
    return true;
}

bool CommandState::set_buffer(std::uint32_t slot, const Buffer& buffer, std::uint64_t offset) {
    const ShaderBinding& binding = pipeline->bindings[slot];
    const BindingLayout& layout = pipeline->layouts[slot];
    const std::uint64_t address = buffer.address() + offset;
    ID3D12GraphicsCommandList7* list = recorder->list.Get();
    if (binding.kind == BindingKind::block) {
        if (!layout.plain) {
            error(ErrorCode::invalid_value, "bind_buffer", std::format("D3D12 lays block '{}' of pipeline '{}' out differently, so its bytes cannot come from a buffer: use bind_block", binding.name, pipeline->label));
            return false;
        }
        if (pipeline->is_compute) list->SetComputeRootConstantBufferView(static_cast<UINT>(layout.numbers), address);
        else list->SetGraphicsRootConstantBufferView(static_cast<UINT>(layout.numbers), address);
        return true;
    }
    if (binding.writable && buffer.desc.memory != MemoryType::gpu) {
        error(ErrorCode::invalid_value, "bind_buffer", std::format("'{}' of pipeline '{}' may be written, and the GPU cannot write upload buffer '{}'", binding.name, pipeline->label, buffer.desc.label));
        return false;
    }
    const auto parameter = static_cast<UINT>(layout.direct);
    if (pipeline->is_compute) binding.writable ? list->SetComputeRootUnorderedAccessView(parameter, address) : list->SetComputeRootShaderResourceView(parameter, address);
    else binding.writable ? list->SetGraphicsRootUnorderedAccessView(parameter, address) : list->SetGraphicsRootShaderResourceView(parameter, address);
    return true;
}

void CommandState::set_accel(std::uint32_t slot, const Accel& tlas) {
    const auto parameter = static_cast<UINT>(pipeline->layouts[slot].direct);
    if (pipeline->is_compute) recorder->list->SetComputeRootShaderResourceView(parameter, tlas.address);
    else recorder->list->SetGraphicsRootShaderResourceView(parameter, tlas.address);
}

// ---- compute

void CommandState::run_dispatch(DispatchArgs groups) { work(D3D12_BARRIER_SYNC_COMPUTE_SHADING)->Dispatch(groups.x, groups.y, groups.z); }
void CommandState::run_dispatch(const Indirect& groups) { work(D3D12_BARRIER_SYNC_COMPUTE_SHADING)->ExecuteIndirect(device->dispatch_args.Get(), 1, groups.buffer->resource.Get(), groups.offset, nullptr, 0); }

// ---- graphics

bool CommandState::open_rendering(const RenderingDesc& desc, const std::vector<Target>& colors, const Target& depth) {
    ID3D12GraphicsCommandList7* list = work(D3D12_BARRIER_SYNC_NONE);
    const auto discard = [&](const Target& t) {
        const std::uint32_t layer = t.texture->desc.kind == TextureKind::d3 ? 0 : t.layer;
        const D3D12_DISCARD_REGION region{.NumRects = 0, .pRects = nullptr, .FirstSubresource = t.mip + layer * t.texture->desc.mips, .NumSubresources = 1};
        if (t.texture->desc.kind != TextureKind::d3) list->DiscardResource(t.texture->resource.Get(), &region);  // a volume would lose its other slices
    };
    const D3D12_CPU_DESCRIPTOR_HANDLE first = recorder->targets->GetCPUDescriptorHandleForHeapStart();
    const UINT step = device->device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    for (std::size_t i = 0; i < colors.size(); ++i) {
        const Target& t = colors[i];
        D3D12_RENDER_TARGET_VIEW_DESC v{};
        v.Format = to_dxgi(t.texture->desc.format);
        if (t.texture->desc.kind == TextureKind::d3) {
            v.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE3D;
            v.Texture3D = {.MipSlice = t.mip, .FirstWSlice = t.layer, .WSize = 1};
        } else {
            v.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
            v.Texture2DArray = {.MipSlice = t.mip, .FirstArraySlice = t.layer, .ArraySize = 1, .PlaneSlice = 0};
        }
        const D3D12_CPU_DESCRIPTOR_HANDLE target{first.ptr + i * step};
        device->device->CreateRenderTargetView(t.texture->resource.Get(), &v, target);
        if (desc.colors[i].load == LoadOp::clear) list->ClearRenderTargetView(target, desc.colors[i].clear.data(), 0, nullptr);
        else if (desc.colors[i].load == LoadOp::discard) discard(t);
    }
    D3D12_CPU_DESCRIPTOR_HANDLE depth_target{};
    if (depth.texture) {
        depth_target = recorder->depth->GetCPUDescriptorHandleForHeapStart();
        D3D12_DEPTH_STENCIL_VIEW_DESC v{};
        v.Format = DXGI_FORMAT_D32_FLOAT;
        v.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY;
        v.Flags = target_depth_read_only ? D3D12_DSV_FLAG_READ_ONLY_DEPTH : D3D12_DSV_FLAG_NONE;
        v.Texture2DArray = {.MipSlice = depth.mip, .FirstArraySlice = depth.layer, .ArraySize = 1};
        device->device->CreateDepthStencilView(depth.texture->resource.Get(), &v, depth_target);
        if (desc.depth.load == LoadOp::clear) list->ClearDepthStencilView(depth_target, D3D12_CLEAR_FLAG_DEPTH, desc.depth.clear, 0, 0, nullptr);
        else if (desc.depth.load == LoadOp::discard) discard(depth);
    }
    list->OMSetRenderTargets(static_cast<UINT>(colors.size()), colors.empty() ? nullptr : &first, TRUE, depth.texture ? &depth_target : nullptr);
    vertices = 0;
    return true;
}

void CommandState::set(const Viewport& v) {
    const D3D12_VIEWPORT viewport{.TopLeftX = v.x, .TopLeftY = v.y, .Width = v.width, .Height = v.height, .MinDepth = v.min_depth, .MaxDepth = v.max_depth};
    recorder->list->RSSetViewports(1, &viewport);
}

void CommandState::set(const Rect& r) {
    const D3D12_RECT rect{static_cast<LONG>(r.x), static_cast<LONG>(r.y), static_cast<LONG>(r.x + r.width), static_cast<LONG>(r.y + r.height)};
    recorder->list->RSSetScissorRects(1, &rect);
}

// D3D12 wants the stride, which the pipeline has, with the address. Either may come first.
void CommandState::give_vertices() {
    if (vertices == 0 || !pipeline || pipeline->is_compute || pipeline->graphics.vertex_attributes.empty()) return;
    const D3D12_VERTEX_BUFFER_VIEW view{.BufferLocation = vertices, .SizeInBytes = static_cast<UINT>(vertex_bytes), .StrideInBytes = pipeline->graphics.vertex_stride};
    recorder->list->IASetVertexBuffers(0, 1, &view);
}

void CommandState::set_vertices(const Buffer& buffer, std::uint64_t offset) {
    vertices = buffer.address() + offset;
    give_vertices();
}

void CommandState::set_indices() {
    const D3D12_INDEX_BUFFER_VIEW view{.BufferLocation = index_buffer->address() + index_offset, .SizeInBytes = static_cast<UINT>(index_buffer->desc.size - index_offset), .Format = index_type == IndexType::u32 ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT};
    recorder->list->IASetIndexBuffer(&view);
}

// Nothing can have come between these and begin_rendering that has to wait: a rendering has no barriers.
void CommandState::run(const DrawArgs& a) { draw()->DrawInstanced(a.vertex_count, a.instance_count, a.first_vertex, a.first_instance); }
void CommandState::run(const DrawIndexedArgs& a) { draw()->DrawIndexedInstanced(a.index_count, a.instance_count, a.first_index, a.vertex_offset, a.first_instance); }
void CommandState::run_mesh(DispatchArgs groups) { draw()->DispatchMesh(groups.x, groups.y, groups.z); }
void CommandState::run(const Indirect& a) { if (a.count > 0) draw()->ExecuteIndirect(device->draw_args.Get(), a.count, a.buffer->resource.Get(), a.offset, nullptr, 0); }
void CommandState::run_indexed(const Indirect& a) { if (a.count > 0) draw()->ExecuteIndirect(device->draw_indexed_args.Get(), a.count, a.buffer->resource.Get(), a.offset, nullptr, 0); }
void CommandState::run_mesh(const Indirect& a) { draw()->ExecuteIndirect(device->mesh_args.Get(), 1, a.buffer->resource.Get(), a.offset, nullptr, 0); }

// ---- copies

void CommandState::copy(const Buffer& from, std::uint64_t from_offset, const Buffer& to, std::uint64_t to_offset, std::uint64_t size) {
    work(kCopies)->CopyBufferRegion(to.resource.Get(), to_offset, from.resource.Get(), from_offset, size);
}

void CommandState::copy(const Buffer& from, std::uint64_t offset, std::uint64_t pitch, const Texture& to, const Region& r) {
    const auto source = place_in(from, offset, pitch, to, r), target = place_in(to, r);
    work(kCopies)->CopyTextureRegion(&target, 0, 0, to.desc.kind == TextureKind::d3 ? r.slice : 0, &source, nullptr);
}

void CommandState::copy(const Texture& from, const Texture& to) { work(kCopies)->CopyResource(to.resource.Get(), from.resource.Get()); }

void CommandState::copy(const Texture& from, const Region& r, const Buffer& to, std::uint64_t offset, std::uint64_t pitch) {
    const auto source = place_in(from, r), target = place_in(to, offset, pitch, from, r);
    const D3D12_BOX slice{0, 0, r.slice, r.width, r.height, r.slice + 1};
    work(kCopies)->CopyTextureRegion(&target, 0, 0, 0, &source, from.desc.kind == TextureKind::d3 ? &slice : nullptr);
}

void CommandState::fill(const Buffer& buffer, std::uint64_t offset, std::uint64_t size, std::uint8_t value) {
    const auto place = table(1, "fill_buffer");
    if (!place) return;
    ID3D12GraphicsCommandList7* list = work(kCopies);
    const UINT word = value * 0x01010101u;
    const std::array<UINT, 4> words{word, word, word, word};
    constexpr std::uint64_t kMost = std::uint64_t{1} << D3D12_REQ_BUFFER_RESOURCE_TEXEL_COUNT_2_TO_EXP;  // elements of one view
    const std::uint64_t end = (offset + size) / 4;
    std::optional<std::uint32_t> at = place;
    for (std::uint64_t first = offset / 4; first < end; first += kMost) {
        if (!at) at = table(1, "fill_buffer");  // the GPU reads the last one later
        if (!at) return;
        D3D12_UNORDERED_ACCESS_VIEW_DESC v{};
        v.Format = DXGI_FORMAT_R32_UINT;
        v.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        v.Buffer.FirstElement = first;
        v.Buffer.NumElements = static_cast<UINT>(std::min(kMost, end - first));
        const D3D12_CPU_DESCRIPTOR_HANDLE own = recorder->clears->GetCPUDescriptorHandleForHeapStart();
        device->device->CreateUnorderedAccessView(buffer.resource.Get(), nullptr, &v, own);
        device->device->CreateUnorderedAccessView(buffer.resource.Get(), nullptr, &v, device->view_pool->cpu(*at));
        list->ClearUnorderedAccessViewUint(device->view_pool->gpu(*at), own, buffer.resource.Get(), words.data(), 0, nullptr);
        at.reset();
    }
}

// ---- acceleration structures

NativeInstance native_instance(const TlasInstance& in, const Accel& blas) {
    NativeInstance d{};
    static_assert(sizeof(d.Transform) == sizeof(in.transform));
    std::memcpy(d.Transform, in.transform.data(), sizeof(d.Transform));  // three rows of four, too
    d.InstanceID = in.id & 0xFFFFFF;
    d.InstanceMask = in.mask;
    d.AccelerationStructure = blas.address;
    return d;
}

D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS Accel::build_inputs(std::uint32_t count, std::uint64_t instances) const {
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS in{};
    in.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    if (top_level) {
        in.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
        in.Flags = tlas.allow_refit ? D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE : D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_NONE;
        in.NumDescs = count;
        in.InstanceDescs = instances;
    } else {
        in.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        in.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_COMPACTION |  // any may be asked for its compacted size
                   (blas.fast_build ? D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD : D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE);
        if (blas.allow_refit) in.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE;
        in.NumDescs = static_cast<UINT>(geometry.size());
        in.pGeometryDescs = geometry.data();
    }
    return in;
}

namespace {
void build_into(ID3D12GraphicsCommandList7* list, const Accel& accel, std::uint32_t count, std::uint64_t instances, std::uint64_t scratch, bool refit) {
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC d{.DestAccelerationStructureData = accel.address, .Inputs = accel.build_inputs(count, instances),
                                                         .SourceAccelerationStructureData = refit ? accel.address : 0, .ScratchAccelerationStructureData = scratch};
    if (refit) d.Inputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
    list->BuildRaytracingAccelerationStructure(&d, 0, nullptr);
}
}  // namespace

void CommandState::build(const Accel& blas, const BumpAllocator::Slice& scratch, bool refit) { build_into(work(kBuilds), blas, 0, 0, scratch.address(), refit); }

void CommandState::build(const Accel& tlas, std::uint32_t count, const BumpAllocator::Slice& instances, const BumpAllocator::Slice& scratch, bool refit) {
    build_into(work(kBuilds), tlas, count, instances.address(), scratch.address(), refit);
}

// The GPU writes the size to memory of its own first, as nothing but a copy can reach a readback buffer.
void CommandState::measure(const Accel& blas, const std::shared_ptr<Buffer>& size) {
    const BumpAllocator::Slice space = scratch(sizeof(std::uint64_t), "query_compacted_size");
    if (!space.buffer) return;
    ID3D12GraphicsCommandList7* list = work(kBuilds | kCopies);
    const D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC d{.DestBuffer = space.address(), .InfoType = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE};
    list->EmitRaytracingAccelerationStructurePostbuildInfo(&d, 1, &blas.address);
    const D3D12_GLOBAL_BARRIER written{.SyncBefore = D3D12_BARRIER_SYNC_EMIT_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO, .SyncAfter = D3D12_BARRIER_SYNC_COPY,
                                       .AccessBefore = D3D12_BARRIER_ACCESS_UNORDERED_ACCESS, .AccessAfter = D3D12_BARRIER_ACCESS_COPY_SOURCE};
    D3D12_BARRIER_GROUP group{};
    group.Type = D3D12_BARRIER_TYPE_GLOBAL;
    group.NumBarriers = 1;
    group.pGlobalBarriers = &written;
    list->Barrier(1, &group);
    list->CopyBufferRegion(size->resource.Get(), 0, space.buffer->resource.Get(), space.offset, sizeof(std::uint64_t));
}

void CommandState::compact(const Accel& from, const Accel& to) {
    work(kBuilds)->CopyRaytracingAccelerationStructure(to.address, from.address, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_COMPACT);
}

}  // namespace aether::rhi::detail

namespace aether::rhi {

void CommandList::upscale(UpscalerHandle, const UpscaleInputs&) { state_->error(ErrorCode::not_found, "upscale", "stale or invalid upscaler handle"); }

}  // namespace aether::rhi
