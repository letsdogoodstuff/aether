#include "internal.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <format>

// Asks d3d12.dll for the Agility SDK beside the program, which is newer than what Windows 10 has. Only a program can do that, so
// these have to end up in it and not in a DLL.
extern "C" {
__declspec(dllexport) extern const UINT D3D12SDKVersion = AETHER_AGILITY_SDK;
__declspec(dllexport) extern const char* D3D12SDKPath = ".\\D3D12\\";
}

namespace aether::rhi {
namespace detail {

double now() {
    ULONGLONG time = 0;  // in units of 100 ns, and standing still while the computer sleeps
    QueryUnbiasedInterruptTimePrecise(&time);
    return static_cast<double>(time) * 1e-7;
}

std::wstring wide(std::string_view text) {
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(std::max(size, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
    return out;
}

std::string narrow(const wchar_t* text) {
    const int size = text == nullptr ? 0 : WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (size <= 1) return {};
    std::string out(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), size, nullptr, nullptr);
    out.pop_back();  // the end of the C string
    return out;
}

std::string reason_of(HRESULT result) {
    const auto number = static_cast<std::uint32_t>(result);
    switch (result) {
        case DXGI_ERROR_DEVICE_REMOVED: return std::format("device removed, {:#010x}", number);
        case DXGI_ERROR_DEVICE_HUNG: return std::format("the GPU did not answer: device hung, {:#010x}", number);
        case DXGI_ERROR_DEVICE_RESET: return std::format("device reset, {:#010x}", number);
        case DXGI_ERROR_DRIVER_INTERNAL_ERROR: return std::format("internal error of the driver, {:#010x}", number);
        case DXGI_ERROR_INVALID_CALL: return std::format("invalid call, {:#010x}", number);
        case E_OUTOFMEMORY: return std::format("out of memory, {:#010x}", number);
        case E_INVALIDARG: return std::format("invalid argument, {:#010x}", number);
        default: break;
    }
    std::array<wchar_t, 512> text{};
    const DWORD size = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, static_cast<DWORD>(result), 0, text.data(), static_cast<DWORD>(text.size()), nullptr);
    std::string out = size == 0 ? "no description" : narrow(text.data());
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == '.' || out.back() == ' ')) out.pop_back();
    return std::format("{}, {:#010x}", out, number);
}

Error refused(HRESULT result, std::string message) {
    return {.code = result == E_OUTOFMEMORY ? ErrorCode::limit_exceeded : ErrorCode::internal, .message = std::format("{} ({})", message, reason_of(result))};
}

void Allocation::tell_system(bool resident) {
    if (!living_) return;  // D3D12 makes it resident, and keeps no list that it would have to leave
    if (resident) device_.device->MakeResident(1, &object_);
    else device_.device->Evict(1, &object_);
}

// ---- descriptors

Result<void> DescriptorPool::init(ID3D12Device* device, D3D12_DESCRIPTOR_HEAP_TYPE type, std::uint32_t kept, std::uint32_t chunks, std::uint32_t chunk_size) {
    device_ = device;
    type_ = type;
    chunk_size_ = chunk_size;
    D3D12_DESCRIPTOR_HEAP_DESC desc{.Type = type, .NumDescriptors = kept, .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE, .NodeMask = 0};
    if (const HRESULT r = device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&sources_)); FAILED(r)) return fail(refused(r, "no descriptor heap to copy from"));
    desc.NumDescriptors = kept + chunks * chunk_size;
    desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (const HRESULT r = device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&visible_)); FAILED(r)) return fail(refused(r, std::format("no descriptor heap for {}", desc.NumDescriptors)));
    source_start_ = sources_->GetCPUDescriptorHandleForHeapStart();
    cpu_start_ = visible_->GetCPUDescriptorHandleForHeapStart();
    gpu_start_ = visible_->GetGPUDescriptorHandleForHeapStart();
    step_ = device->GetDescriptorHandleIncrementSize(type);
    infos_.resize(kept);
    for (std::uint32_t i = kept; i-- > 0;) free_.push_back(i);
    for (std::uint32_t i = chunks; i-- > 0;) free_chunks_.push_back(kept + i * chunk_size);
    return {};
}

std::optional<std::uint32_t> DescriptorPool::take(const Info& info) {
    const std::lock_guard lock(mutex_);
    if (free_.empty()) return std::nullopt;
    const std::uint32_t place = free_.back();
    free_.pop_back();
    infos_[place] = info;
    return place;
}

void DescriptorPool::give(std::uint32_t place) {
    const std::lock_guard lock(mutex_);
    infos_[place] = {};
    free_.push_back(place);
}

void DescriptorPool::publish(std::uint32_t place) const { device_->CopyDescriptorsSimple(1, cpu(place), source(place), type_); }

const DescriptorPool::Info* DescriptorPool::info(std::uint64_t descriptor) const {
    return descriptor < infos_.size() && infos_[descriptor].kind != Kind::none ? &infos_[descriptor] : nullptr;
}

std::optional<std::uint32_t> DescriptorPool::take_chunk() {
    const std::lock_guard lock(mutex_);
    if (free_chunks_.empty()) return std::nullopt;
    const std::uint32_t first = free_chunks_.back();
    free_chunks_.pop_back();
    return first;
}

void DescriptorPool::give_chunk(std::uint32_t first) {
    const std::lock_guard lock(mutex_);
    free_chunks_.push_back(first);
}

// ---- the device

namespace {

// 1: the debug layer; 2: with GPU validation, too, which is many times slower. What they find goes to the standard error output,
// and tests look for it there.
int debug_level() {
    static const int level = [] {
        const char* text = std::getenv("AETHER_D3D12_DEBUG");
        return text == nullptr ? 0 : std::atoi(text);
    }();
    return level;
}

void start_debugging() {
    static const bool once = [] {
        ComPtr<ID3D12Debug1> debug;
        if (const HRESULT r = D3D12GetDebugInterface(IID_PPV_ARGS(&debug)); FAILED(r)) {
            std::fprintf(stderr, "D3D12 debug layer: not there (%s)\n", reason_of(r).c_str());
            return true;
        }
        debug->EnableDebugLayer();
        if (debug_level() >= 2) debug->SetEnableGPUBasedValidation(TRUE);
        if (ComPtr<ID3D12DeviceRemovedExtendedDataSettings> settings; SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&settings)))) {
            settings->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
            settings->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
        }
        return true;
    }();
    (void)once;
}

void __stdcall told(D3D12_MESSAGE_CATEGORY, D3D12_MESSAGE_SEVERITY severity, D3D12_MESSAGE_ID id, LPCSTR text, void*) {
    if (severity > D3D12_MESSAGE_SEVERITY_WARNING) return;
    // A clear with another color than the texture was made for is only slower.
    if (id == D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE || id == D3D12_MESSAGE_ID_CLEARDEPTHSTENCILVIEW_MISMATCHINGCLEARVALUE) return;
    std::fprintf(stderr, "D3D12 %s: %s\n", severity == D3D12_MESSAGE_SEVERITY_WARNING ? "warning" : "ERROR", text);
}

template <class T>
bool ask(ID3D12Device* device, D3D12_FEATURE feature, T& answer) {
    return SUCCEEDED(device->CheckFeatureSupport(feature, &answer, sizeof(answer)));
}

}  // namespace

Result<void> DeviceState::init(const DeviceDesc& d) {
    desc = d;
    if (!desc.record_into.empty()) return failure("create device", Error{.code = ErrorCode::capability_missing, .message = "pipelines are recorded with Metal only"});
    if (!desc.ready.folder.empty() && desc.logger != nullptr) desc.logger->log(LogLevel::info, "rhi", "no pipelines are ready, so each is compiled when it is first needed: only Metal's can be");
    if (debug_level() > 0) start_debugging();
    ComPtr<IDXGIFactory6> factory;
    if (const HRESULT r = CreateDXGIFactory2(debug_level() > 0 ? DXGI_CREATE_FACTORY_DEBUG : 0, IID_PPV_ARGS(&factory)); FAILED(r) && FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))))
        return failure("create device", refused(r, "no DXGI"));
    std::string seen;
    for (UINT i = 0; !device; ++i) {
        ComPtr<IDXGIAdapter3> candidate;
        if (FAILED(factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&candidate)))) break;
        DXGI_ADAPTER_DESC1 about{};
        candidate->GetDesc1(&about);
        if ((about.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) continue;
        name = narrow(about.Description);
        if (const HRESULT r = D3D12CreateDevice(candidate.Get(), D3D_FEATURE_LEVEL_12_2, IID_PPV_ARGS(&device)); FAILED(r)) {
            seen += std::format("{}{}: {}", seen.empty() ? "" : "; ", name, reason_of(r));
            device.Reset();
            continue;
        }
        adapter = candidate;
    }
    if (!device)
        return failure("create device", Error{.code = ErrorCode::capability_missing,
                                              .message = seen.empty() ? "no GPU with D3D12" : std::format("no GPU with D3D12 feature level 12_2 ({})", seen),
                                              .hint = "a newer driver may have it; the folder D3D12 with the Agility SDK has to lie beside the program"});
    if (ComPtr<ID3D12InfoQueue1> queue; debug_level() > 0 && SUCCEEDED(device.As(&queue))) {
        DWORD cookie = 0;
        queue->RegisterMessageCallback(told, D3D12_MESSAGE_CALLBACK_FLAG_NONE, nullptr, &cookie);
    }

    D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
    D3D12_FEATURE_DATA_D3D12_OPTIONS5 options5{};
    D3D12_FEATURE_DATA_D3D12_OPTIONS7 options7{};
    D3D12_FEATURE_DATA_D3D12_OPTIONS12 options12{};
    D3D12_FEATURE_DATA_SHADER_MODEL model{D3D_SHADER_MODEL_6_8};
    std::string missing;
    const auto want = [&](bool there, std::string_view what) {
        if (!there) missing += std::format("{}{}", missing.empty() ? "" : ", ", what);
    };
    want(ask(device.Get(), D3D12_FEATURE_D3D12_OPTIONS12, options12) && options12.EnhancedBarriersSupported, "enhanced barriers");
    want(ask(device.Get(), D3D12_FEATURE_SHADER_MODEL, model) && model.HighestShaderModel >= D3D_SHADER_MODEL_6_8, "shader model 6.8");
    want(ask(device.Get(), D3D12_FEATURE_D3D12_OPTIONS, options) && options.ResourceBindingTier >= D3D12_RESOURCE_BINDING_TIER_3, "resource binding tier 3");
    want(options.ResourceHeapTier >= D3D12_RESOURCE_HEAP_TIER_2, "resource heap tier 2");
    if (!missing.empty())
        return failure("create device", Error{.code = ErrorCode::capability_missing, .message = std::format("{} lacks {}", name, missing), .hint = "a newer driver may have it"});
    offer(Capability::ray_query, ask(device.Get(), D3D12_FEATURE_D3D12_OPTIONS5, options5) && options5.RaytracingTier >= D3D12_RAYTRACING_TIER_1_1);
    offer(Capability::mesh_shaders, ask(device.Get(), D3D12_FEATURE_D3D12_OPTIONS7, options7) && options7.MeshShaderTier >= D3D12_MESH_SHADER_TIER_1);
    offer(Capability::compute_queue, true);
    offer(Capability::bc_textures, true);  // every GPU of this feature level

    limits.max_buffer_size = std::uint64_t{D3D12_REQ_RESOURCE_SIZE_IN_MEGABYTES_EXPRESSION_C_TERM} << 20;  // what every GPU with 8 GB takes
    limits.max_texture_size_2d = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
    limits.max_threads_per_group = D3D12_CS_THREAD_GROUP_MAX_THREADS_PER_GROUP;

    view_pool = std::make_shared<DescriptorPool>();
    sampler_pool = std::make_shared<DescriptorPool>();
    if (auto ok = view_pool->init(device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kKeptViews, kViewChunks, kViewChunkSize); !ok) return failure("create device", std::move(ok.error()));
    if (auto ok = sampler_pool->init(device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, kKeptSamplers, 1, D3D12_MAX_SHADER_VISIBLE_SAMPLER_HEAP_SIZE - kKeptSamplers); !ok)
        return failure("create device", std::move(ok.error()));
    make_nulls();

    const auto signature = [&](D3D12_INDIRECT_ARGUMENT_TYPE type, UINT stride, ComPtr<ID3D12CommandSignature>& out) {
        D3D12_INDIRECT_ARGUMENT_DESC argument{};
        argument.Type = type;
        const D3D12_COMMAND_SIGNATURE_DESC s{.ByteStride = stride, .NumArgumentDescs = 1, .pArgumentDescs = &argument, .NodeMask = 0};
        return device->CreateCommandSignature(&s, nullptr, IID_PPV_ARGS(&out));
    };
    static_assert(sizeof(DrawArgs) == sizeof(D3D12_DRAW_ARGUMENTS) && sizeof(DrawIndexedArgs) == sizeof(D3D12_DRAW_INDEXED_ARGUMENTS) && sizeof(DispatchArgs) == sizeof(D3D12_DISPATCH_ARGUMENTS));
    HRESULT made = signature(D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH, sizeof(DispatchArgs), dispatch_args);
    if (SUCCEEDED(made)) made = signature(D3D12_INDIRECT_ARGUMENT_TYPE_DRAW, sizeof(DrawArgs), draw_args);
    if (SUCCEEDED(made)) made = signature(D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED, sizeof(DrawIndexedArgs), draw_indexed_args);
    if (SUCCEEDED(made) && has(Capability::mesh_shaders)) made = signature(D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH, sizeof(DispatchArgs), mesh_args);
    if (FAILED(made)) return failure("create device", refused(made, "no command signatures"));

    for (std::size_t i = 0; i < queues.size(); ++i) {
        const D3D12_COMMAND_QUEUE_DESC q{.Type = i == 0 ? D3D12_COMMAND_LIST_TYPE_DIRECT : D3D12_COMMAND_LIST_TYPE_COMPUTE, .Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL, .Flags = D3D12_COMMAND_QUEUE_FLAG_NONE, .NodeMask = 0};
        HRESULT r = device->CreateCommandQueue(&q, IID_PPV_ARGS(&queues[i].queue));
        if (SUCCEEDED(r)) r = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&queues[i].fence));
        UINT64 frequency = 0;
        if (SUCCEEDED(r)) r = queues[i].queue->GetTimestampFrequency(&frequency);
        if (FAILED(r)) return failure("create device", refused(r, "no command queue"));
        queues[i].queue->SetName(i == 0 ? L"graphics" : L"compute");
        queues[i].ms_per_tick = 1000.0 / static_cast<double>(frequency);
    }
    events_[0] = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    events_[1] = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    events_[2] = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (std::ranges::contains(events_, nullptr)) return failure("create device", Error{.message = "Windows has no events left"});
    watcher_ = std::thread([this] { watch(); });
    return {};
}

DeviceState::~DeviceState() {
    if (watcher_.joinable()) {
        wait_reported();
        SetEvent(events_[0]);
        watcher_.join();
    }
    clear_objects();
    for (const HANDLE event : events_)
        if (event != nullptr) CloseHandle(event);
}

void DeviceState::watch() {
    std::array<std::uint64_t, 2> seen{}, awaited{1, 1};
    for (std::size_t i = 0; i < queues.size(); ++i) queues[i].fence->SetEventOnCompletion(awaited[i], events_[i + 1]);
    bool gone = false;
    for (;;) {
        // A device that was removed signals its fences with the largest number once, and nothing after that.
        const DWORD woken = WaitForMultipleObjects(gone ? 1 : 3, events_.data(), FALSE, gone ? 10 : INFINITE);
        if (woken == WAIT_OBJECT_0) return;
        for (std::size_t i = 0; i < queues.size(); ++i) {
            std::uint64_t done = queues[i].fence->GetCompletedValue();
            std::string error;
            if (done == std::numeric_limits<std::uint64_t>::max()) {
                if (!std::exchange(gone, true)) error = removed();
                const std::lock_guard lock(submit_mutex);
                done = queues[i].submitted;
                if (!error.empty() && done == seen[i]) {  // it was not the work of this queue
                    const std::lock_guard guard(feedback->mutex);
                    feedback->lose(std::move(error));
                }
            }
            while (seen[i] < done) feedback->report(i, ++seen[i], 0, 0, std::exchange(error, {}));
            if (!gone && awaited[i] <= done) queues[i].fence->SetEventOnCompletion(awaited[i] = done + 1, events_[i + 1]);
        }
    }
}

std::string DeviceState::removed() const {
    std::string out = reason_of(device->GetDeviceRemovedReason());
    ComPtr<ID3D12DeviceRemovedExtendedData1> data;
    if (FAILED(device.As(&data))) return out;
    if (D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT1 crumbs{}; SUCCEEDED(data->GetAutoBreadcrumbsOutput1(&crumbs)))
        for (const auto* node = crumbs.pHeadAutoBreadcrumbNode; node != nullptr; node = node->pNext) {
            const UINT last = node->pLastBreadcrumbValue != nullptr ? *node->pLastBreadcrumbValue : 0;
            if (last == 0 || last >= node->BreadcrumbCount) continue;  // not begun, or through
            out += std::format("; list '{}' stopped after command {} of {}, kind {}", narrow(node->pCommandListDebugNameW), last, node->BreadcrumbCount, static_cast<int>(node->pCommandHistory[last]));
        }
    if (D3D12_DRED_PAGE_FAULT_OUTPUT1 fault{}; SUCCEEDED(data->GetPageFaultAllocationOutput1(&fault)) && fault.PageFaultVA != 0) {
        out += std::format("; the GPU read or wrote where nothing is, at {:#x}", fault.PageFaultVA);
        if (fault.pHeadExistingAllocationNode != nullptr) out += std::format(", in '{}'", narrow(fault.pHeadExistingAllocationNode->ObjectNameW));
        if (fault.pHeadRecentFreedAllocationNode != nullptr) out += std::format(", where '{}' was before it was released", narrow(fault.pHeadRecentFreedAllocationNode->ObjectNameW));
    }
    return out;
}

void DeviceState::ask_driver(MemoryReport& out) const {
    DXGI_QUERY_VIDEO_MEMORY_INFO own{}, shared{};
    adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &own);
    adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &shared);
    out.driver_allocated = own.CurrentUsage + shared.CurrentUsage;
    out.budget = own.Budget;  // upload and readback buffers lie in the memory of the computer, where there is more
}

// ---- recorders

std::unique_ptr<Recorder> DeviceState::make_recorder(QueueType queue) {
    auto recorder = std::make_unique<Recorder>();
    recorder->queue = queue;
    const D3D12_COMMAND_LIST_TYPE type = queue == QueueType::graphics ? D3D12_COMMAND_LIST_TYPE_DIRECT : D3D12_COMMAND_LIST_TYPE_COMPUTE;
    const auto heap = [&](D3D12_DESCRIPTOR_HEAP_TYPE kind, UINT count, ComPtr<ID3D12DescriptorHeap>& out) {
        const D3D12_DESCRIPTOR_HEAP_DESC h{.Type = kind, .NumDescriptors = count, .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE, .NodeMask = 0};
        return device->CreateDescriptorHeap(&h, IID_PPV_ARGS(&out));
    };
    const D3D12_QUERY_HEAP_DESC queries{.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP, .Count = kOwnTimestamps + kMaxPasses * 2, .NodeMask = 0};
    if (FAILED(device->CreateCommandAllocator(type, IID_PPV_ARGS(&recorder->allocator))) ||
        !make_list(*recorder) || FAILED(heap(D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 8, recorder->targets)) || FAILED(heap(D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 1, recorder->depth)) ||
        FAILED(heap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1, recorder->clears)) || FAILED(device->CreateQueryHeap(&queries, IID_PPV_ARGS(&recorder->timestamps))))
        return nullptr;
    auto ticks = make_buffer({.size = queries.Count * sizeof(std::uint64_t), .memory = MemoryType::readback, .category = MemoryCategory::staging, .label = "timestamps"});
    if (!ticks) return nullptr;
    recorder->ticks = std::move(*ticks);
    recorder->taken.resize(queries.Count);
    return recorder;
}

bool DeviceState::make_list(Recorder& recorder) const {
    const D3D12_COMMAND_LIST_TYPE type = recorder.queue == QueueType::graphics ? D3D12_COMMAND_LIST_TYPE_DIRECT : D3D12_COMMAND_LIST_TYPE_COMPUTE;
    return SUCCEEDED(device->CreateCommandList1(0, type, D3D12_COMMAND_LIST_FLAG_NONE, IID_PPV_ARGS(&recorder.list)));
}

void DeviceState::reset(Recorder& recorder) {
    recorder.allocator->Reset();
    for (const std::uint32_t chunk : recorder.chunks) view_pool->give_chunk(chunk);
    recorder.chunks.clear();
    recorder.used = 0;
    recorder.taken.assign(recorder.taken.size(), false);
}

std::vector<double> DeviceState::read_times(const Pending& finished, Feedback::Span& list) {
    const Recorder& r = *finished.recorder;
    const auto* ticks = reinterpret_cast<const std::uint64_t*>(r.ticks->mapped);
    const double unit = queues[static_cast<std::size_t>(finished.submission.queue)].ms_per_tick;
    list = {static_cast<double>(ticks[0]) * unit / 1000, static_cast<double>(ticks[1]) * unit / 1000};
    std::vector<double> out;
    for (std::size_t i = kOwnTimestamps; i < r.taken.size(); ++i) out.push_back(r.taken[i] ? static_cast<double>(ticks[i]) * unit : 0);
    return out;
}

void DeviceState::execute(CommandState& commands, std::span<const Submission> waits, std::uint64_t value) {
    const Queue& queue = queues[static_cast<std::size_t>(commands.queue)];
    for (const Submission& wait : waits)
        if (wait.value > 0 && wait.queue != commands.queue) queue.queue->Wait(queues[static_cast<std::size_t>(wait.queue)].fence.Get(), wait.value);
    ID3D12CommandList* const list = commands.recorder->list.Get();
    queue.queue->ExecuteCommandLists(1, &list);
    queue.queue->Signal(queue.fence.Get(), value);
}

}  // namespace detail

using namespace detail;

Result<void> Device::write_pipeline_script(const std::filesystem::path&) {
    return state_->failure("write pipeline script", Error{.code = ErrorCode::capability_missing, .message = "pipelines are recorded with Metal only"});
}

Result<void> pack_pipelines(const std::filesystem::path&, std::string_view, const std::filesystem::path&) {
    return fail(ErrorCode::capability_missing, "pipelines are made ready with Metal only");
}

Result<void*> Device::native_texture(TextureHandle handle) {
    const auto texture = state_->textures.get(handle);
    if (!texture) return state_->failure("native texture", stale(handle, "texture"));
    return static_cast<void*>(texture->resource.Get());
}

void* Device::native_event(QueueType queue) const { return state_->queues[static_cast<std::size_t>(queue)].fence.Get(); }

void Device::wait_for_native(QueueType queue, void* event, std::uint64_t value) {
    const std::lock_guard lock(state_->submit_mutex);
    detail::Queue& q = state_->queues[static_cast<std::size_t>(queue)];
    q.queue->Wait(static_cast<ID3D12Fence*>(event), value);
    q.outside = true;
}

}  // namespace aether::rhi
