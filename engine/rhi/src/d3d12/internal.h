#pragma once

#pragma clang diagnostic ignored "-Wlanguage-extension-token"  // __uuidof, which IID_PPV_ARGS is made of

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <thread>

namespace aether::rhi::detail {
using AllocationObject = ID3D12Pageable*;
}

#include "../shared/state.h"

namespace aether::rhi::detail {

using Microsoft::WRL::ComPtr;

DXGI_FORMAT to_dxgi(Format format);
D3D12_COMPARISON_FUNC to_d3d12(CompareOp op);
std::wstring wide(std::string_view text);
std::string narrow(const wchar_t* text);
std::string reason_of(HRESULT result);  // its name or text, and its number
Error refused(HRESULT result, std::string message);  // what D3D12 did not do, and why

constexpr bool takes(ShaderFormat format) { return format == ShaderFormat::dxil; }
inline constexpr std::uint64_t kUploadRowAlignment = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;  // of the rows of a texture in a buffer it is copied from

// Descriptors, in two parts. The first is kept: a Descriptor of ours is the number of its place there, which is what shaders index
// ResourceDescriptorHeap or SamplerDescriptorHeap with. Each of those is written twice, as only a heap that shaders do not see
// may be copied from. The second part holds the tables of blocks, in chunks that belong to a command list until it has finished.
class DescriptorPool {
public:
    // What a kept place holds, so that a block can be checked when it is bound, and a view of a buffer made for the shader's element.
    enum class Kind : std::uint8_t { none, texture, storage, buffer, accel, sampler };
    struct Info {
        Kind kind = Kind::none;
        ID3D12Resource* resource = nullptr;  // of a buffer
        std::uint64_t offset = 0, size = 0;  // of a buffer: where the view starts, and the bytes from there on
    };

    Result<void> init(ID3D12Device* device, D3D12_DESCRIPTOR_HEAP_TYPE type, std::uint32_t kept, std::uint32_t chunks, std::uint32_t chunk_size);
    std::optional<std::uint32_t> take(const Info& info);  // empty if all are in use
    void give(std::uint32_t place);
    void publish(std::uint32_t place) const;  // once its source is written
    const Info* info(std::uint64_t descriptor) const;  // null if it is none of ours

    std::optional<std::uint32_t> take_chunk();  // the first place in it
    void give_chunk(std::uint32_t first);
    std::uint32_t chunk_size() const { return chunk_size_; }

    ID3D12DescriptorHeap* heap() const { return visible_.Get(); }
    D3D12_CPU_DESCRIPTOR_HANDLE source(std::uint32_t place) const { return {source_start_.ptr + SIZE_T{place} * step_}; }
    D3D12_CPU_DESCRIPTOR_HANDLE cpu(std::uint32_t place) const { return {cpu_start_.ptr + SIZE_T{place} * step_}; }
    D3D12_GPU_DESCRIPTOR_HANDLE gpu(std::uint32_t place) const { return {gpu_start_.ptr + UINT64{place} * step_}; }

private:
    ID3D12Device* device_ = nullptr;
    D3D12_DESCRIPTOR_HEAP_TYPE type_{};
    ComPtr<ID3D12DescriptorHeap> sources_, visible_;
    D3D12_CPU_DESCRIPTOR_HANDLE source_start_{}, cpu_start_{};
    D3D12_GPU_DESCRIPTOR_HANDLE gpu_start_{};
    std::uint32_t step_ = 0, chunk_size_ = 0;
    std::mutex mutex_;
    std::vector<Info> infos_;
    std::vector<std::uint32_t> free_, free_chunks_;
};

// A kept place, for as long as this lives.
class Place {
public:
    Place(std::shared_ptr<DescriptorPool> pool, std::uint32_t index) : index(index), pool_(std::move(pool)) {}
    Place(const Place&) = delete;
    Place& operator=(const Place&) = delete;
    ~Place() { pool_->give(index); }
    const std::uint32_t index;

private:
    std::shared_ptr<DescriptorPool> pool_;
};
inline constexpr std::uint32_t kKeptViews = 1u << 17, kViewChunks = 128, kViewChunkSize = 1024;
inline constexpr std::uint32_t kKeptSamplers = 1024;  // the other half of the 2048 is for tables with more than one
// The first places are never given away. An empty Descriptor leads to them, so that a shader reads zeros and writes nothing.
enum NullPlace : std::uint32_t { null_texture, null_storage, null_buffer, null_writable_buffer, null_accel, null_places };

struct Buffer : BufferState {
    std::uint64_t address() const { return gpu; }
    std::byte* data() const { return mapped; }
    ComPtr<ID3D12Resource> resource;
    std::uint64_t gpu = 0;
    std::byte* mapped = nullptr;
    std::mutex views_mutex;
    std::map<std::pair<std::uint64_t, std::uint32_t>, std::unique_ptr<Place>> views;  // by offset and element
};

struct Heap {
    ComPtr<ID3D12Heap> heap;
    HeapDesc desc;
    std::unique_ptr<Allocation> allocation;
};

struct Texture : TextureState {
    ComPtr<ID3D12Resource> resource;
    std::mutex views_mutex;
    std::map<std::tuple<std::uint32_t, std::uint32_t, bool>, std::unique_ptr<Place>> views;  // by first mip, count, and whether for writing
};

std::shared_ptr<Texture> wrap(ComPtr<ID3D12Resource> resource, const TextureDesc& desc);

struct Sampler {
    std::uint32_t place = 0;
};

// How a global parameter of the program reaches the shader: root parameters by number, or -1.
struct BindingLayout {
    int numbers = -1;               // the constant buffer of a block
    int views = -1, samplers = -1;  // descriptor tables of a block
    int direct = -1;                // a buffer or an acceleration structure, by address
    std::vector<NativePart> copied, viewed, sampled;
    bool plain = true;  // the bytes of the block are those of its constant buffer
};
struct Pipeline : PipelineState {
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> state;
    std::vector<BindingLayout> layouts;
};

struct Accel : AccelState {
    void take_geometry(const Accel& from) { geometry = from.geometry; }
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS build_inputs(std::uint32_t count, std::uint64_t instances) const;
    ComPtr<ID3D12Resource> resource;
    std::uint64_t address = 0;
    std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> geometry;  // bottom level
    std::unique_ptr<Place> view;                           // top level
};
using NativeInstance = D3D12_RAYTRACING_INSTANCE_DESC;
NativeInstance native_instance(const TlasInstance& instance, const Accel& blas);

struct Upscaler {};
struct Swapchain : SwapchainState {
    Swapchain() = default;
    Swapchain(const Swapchain&) = delete;
    Swapchain& operator=(const Swapchain&) = delete;
    ~Swapchain();
    ComPtr<IDXGISwapChain3> chain;
    std::array<std::uint32_t, 2> size{};
    DXGI_FORMAT format{};
    int flags = 0;
    bool may_tear = false;
    HANDLE ready = nullptr;  // counts how many more pictures DXGI takes
    bool waited = false;     // for the next picture
    bool hidden = false;     // as DXGI said to the last picture
    HMONITOR monitor = nullptr;
    double hz = 60;          // of that monitor
    std::vector<std::weak_ptr<Texture>> given;
    ComPtr<ID3D12Fence> fence;  // of its own, to know when a picture was presented
    std::uint64_t signalled = 0;
    HANDLE event = nullptr;
    struct Sent {
        UINT number = 0;  // DXGI's
        std::uint64_t submission = 0;
        PresentTiming timing;
    };
    std::deque<Sent> sent, done;  // presented, and those of which we know what became of them
};
inline constexpr std::string_view kLayer = "a window (HWND)";
bool is_layer(void* native);

// Everything a command list needs from D3D12, pooled because creating it is slow.
inline constexpr std::uint32_t kOwnTimestamps = 2;  // at the start and at the end of a list, before those of the passes
struct Recorder : RecorderState {
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList7> list;
    ComPtr<ID3D12DescriptorHeap> targets, depth, clears;  // that shaders do not see: read while recording
    ComPtr<ID3D12QueryHeap> timestamps;
    std::shared_ptr<Buffer> ticks;  // they are copied to
    std::vector<bool> taken;
    std::vector<std::uint32_t> chunks;  // of DeviceState::view_pool
    std::uint32_t used = 0;             // of the last of them
};

struct Queue : QueueState {
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12Fence> fence;
    double ms_per_tick = 0;
};

class DeviceState : public DeviceShared, public std::enable_shared_from_this<DeviceState> {
public:
    ~DeviceState();
    Result<void> init(const DeviceDesc& desc);
    void collect() { collect_finished(); }
    void commit_residency() {}
    void ask_driver(MemoryReport& report) const;

    std::unique_ptr<Recorder> make_recorder(QueueType queue);  // null if D3D12 refuses
    bool make_list(Recorder& recorder) const;                  // when it has none
    void reset(Recorder& recorder);                            // needs lifetime_mutex; the GPU is through with it
    std::vector<double> read_times(const Pending& pending, Feedback::Span& list);
    void execute(CommandState& commands, std::span<const Submission> waits, std::uint64_t value);  // needs submit_mutex

    Result<std::shared_ptr<Buffer>> make_buffer(const BufferDesc& desc);
    Result<std::shared_ptr<Accel>> make_accel(std::uint64_t size, std::string_view label);
    // Of what was checked. They fill in only what is D3D12's.
    Result<std::shared_ptr<Pipeline>> make_pipeline(const ShaderProgram& program, const GraphicsPipelineDesc& desc);
    Result<std::shared_ptr<Pipeline>> make_pipeline(const ShaderProgram& program, const ComputePipelineDesc& desc);
    Result<std::shared_ptr<Accel>> make_blas(const BlasDesc& desc, std::span<const std::shared_ptr<Buffer>> inputs);
    Result<std::shared_ptr<Accel>> make_tlas(const TlasDesc& desc);

    Result<void> open(Swapchain& swapchain);  // with the desc it has
    Result<void> configure(Swapchain& swapchain, const SwapchainDesc& desc, bool only_pace);
    Result<std::shared_ptr<Texture>> next_image(Swapchain& swapchain);  // null if there is none for now
    Result<void> show(Swapchain& swapchain);
    std::vector<PresentTiming> take_timings(Swapchain& swapchain);
    void close(Swapchain& swapchain);  // the window is free then

    Result<ComPtr<ID3D12Resource>> make_resource(const D3D12_RESOURCE_DESC1& desc, D3D12_HEAP_TYPE heap, std::string_view label);
    std::uint64_t size_of(const D3D12_RESOURCE_DESC1& desc, std::uint64_t* alignment = nullptr) const;
    std::uint32_t sampler_table(std::vector<std::uint32_t> places);  // where a table with these begins; 0 if there is no room

    ComPtr<IDXGIAdapter3> adapter;
    ComPtr<ID3D12Device10> device;
    std::shared_ptr<DescriptorPool> view_pool, sampler_pool;
    std::array<Queue, 2> queues;
    ComPtr<ID3D12CommandSignature> dispatch_args, draw_args, draw_indexed_args, mesh_args;

private:
    void make_nulls();
    void watch();  // on a thread of its own: reports what the GPU has finished
    std::string removed() const;  // why the device is

    std::array<HANDLE, 3> events_{};  // to stop, and one for the fence of each queue
    std::thread watcher_;
    std::mutex samplers_mutex_;
    std::vector<std::pair<SamplerDesc, std::uint32_t>> sampler_places_;  // the same sampler has one place, for good
    std::map<std::vector<std::uint32_t>, std::uint32_t> sampler_tables_;
    std::uint32_t sampler_table_end_ = kKeptSamplers;
    friend class rhi::Device;
};

// Where and how memory is reached.
struct Scope {
    D3D12_BARRIER_SYNC sync = D3D12_BARRIER_SYNC_NONE;
    D3D12_BARRIER_ACCESS access = D3D12_BARRIER_ACCESS_COMMON;
};

class CommandState : public CommandShared {
public:
    CommandState() = default;
    CommandState(const CommandState&) = delete;
    CommandState& operator=(const CommandState&) = delete;
    ~CommandState();
    bool finish();  // false if anything was wrong

    // The shared part calls these after its checks.
    bool open();
    HRESULT shut();  // the list of the recorder
    void close();
    void abandon();  // the list was dropped
    void expect_pass(std::uint32_t) {}
    void pass_edge() {}
    void take_timestamp(std::uint32_t index);  // after everything recorded so far
    void order(Use before, Use after);
    void transition(const Texture& texture, Use before, Use after, std::uint32_t first_mip, std::uint32_t mip_count);
    void take_over(const Texture& texture, Use previous, Use after);
    void set_pipeline(const Pipeline& pipeline);
    bool set_block(std::uint32_t slot, std::span<const std::byte> data);
    bool set_buffer(std::uint32_t slot, const Buffer& buffer, std::uint64_t offset);
    void set_accel(std::uint32_t slot, const Accel& tlas);
    void run_dispatch(DispatchArgs groups);
    void run_dispatch(const Indirect& groups);
    bool open_rendering(const RenderingDesc& desc, const std::vector<Target>& colors, const Target& depth);
    void set(const Viewport& viewport);
    void set(const Rect& scissor);
    void set_vertices(const Buffer& buffer, std::uint64_t offset);
    void set_indices();
    void run(const DrawArgs& args);
    void run(const DrawIndexedArgs& args);
    void run(const Indirect& args);
    void run_indexed(const Indirect& args);
    void run_mesh(DispatchArgs groups);
    void run_mesh(const Indirect& groups);
    void copy(const Buffer& from, std::uint64_t from_offset, const Buffer& to, std::uint64_t to_offset, std::uint64_t size);
    void copy(const Buffer& from, std::uint64_t offset, std::uint64_t pitch, const Texture& to, const Region& region);
    void copy(const Texture& from, const Texture& to);
    void copy(const Texture& from, const Region& region, const Buffer& to, std::uint64_t offset, std::uint64_t pitch);
    void fill(const Buffer& buffer, std::uint64_t offset, std::uint64_t size, std::uint8_t value);
    void build(const Accel& blas, const BumpAllocator::Slice& scratch, bool refit);
    void build(const Accel& tlas, std::uint32_t count, const BumpAllocator::Slice& instances, const BumpAllocator::Slice& scratch, bool refit);
    void measure(const Accel& blas, const std::shared_ptr<Buffer>& size);
    void compact(const Accel& from, const Accel& to);

    void build_or_refit_tlas(AccelHandle tlas, std::span<const TlasInstance> instances, bool refit);
    BumpAllocator::Slice upload(std::uint64_t size, std::string_view command, std::uint64_t alignment = kBlockAlignment);  // null buffer on failure
    BumpAllocator::Slice scratch(std::uint64_t size, std::string_view command);

    ID3D12GraphicsCommandList7* work(D3D12_BARRIER_SYNC stages);  // the list, for a command in these that has to wait for the barriers so far
    ID3D12GraphicsCommandList7* draw();  // the same inside a rendering, which has no barriers
    void worked(D3D12_BARRIER_SYNC stages);
    void flush_barriers();
    std::optional<std::uint32_t> table(std::uint32_t count, std::string_view command);  // places for views in a row, or an error
    bool write_view(const NativePart& part, const ShaderBinding& binding, std::uint64_t descriptor, std::uint32_t place);
    void set_root(int parameter, D3D12_GPU_DESCRIPTOR_HANDLE table);
    void give_vertices();

    // A barrier passes on what its first stage was made to wait for, even if nothing ran there. D3D12 promises that only for a
    // barrier whose SyncBefore has all of the SyncAfter before it. So this keeps, for each of kStageGroups, what it waits for since
    // its last command, and with a barrier from there goes a global one from that. Nothing at first: a list begins when all before
    // it is over.
    std::array<Scope, 6> owed{};
    bool waits_for_all = false;  // the barrier to come is behind everything
    Scope global_from, global_to;
    std::vector<D3D12_TEXTURE_BARRIER> layouts;
    std::uint64_t vertices = 0;  // address
};

}  // namespace aether::rhi::detail
