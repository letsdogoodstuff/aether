#pragma once

#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>
#import <QuartzCore/CAMetalLayer.h>

namespace aether::rhi::detail {
using AllocationObject = id<MTLAllocation>;
}

#include "../shared/state.h"

namespace aether::rhi::detail {

MTLPixelFormat to_metal(Format format);
MTLCompareFunction to_metal(CompareOp op);
NSString* ns(std::string_view text);
MTLTextureDescriptor* to_metal(const TextureDesc& desc);
MTLStages to_metal(Use use);
std::shared_ptr<Texture> wrap(id<MTLTexture> metal, const TextureDesc& desc);
MTL4InstanceAccelerationStructureDescriptor* instance_descriptor(const TlasDesc& desc, std::uint32_t count, MTLGPUAddress address);
// Splits compiler output into one error per diagnostic, with "file:line:column" as path.
Errors metal_errors(NSError* error, std::string_view what);

// To be held while the driver compiles: one at a time in the whole process. Two at the same moment corrupt the heap inside the
// driver, even with a device and a compiler each (macOS 26.6.1, also without the engine); see docs/architecture/rhi.md.
[[nodiscard]] std::unique_lock<std::mutex> compile_turn();

constexpr bool takes(ShaderFormat format) { return format == ShaderFormat::msl || format == ShaderFormat::metallib; }
inline constexpr std::uint64_t kUploadRowAlignment = 1;  // of the rows of a texture in a buffer it is copied from

struct Buffer : BufferState {
    std::uint64_t address() const { return metal.gpuAddress; }
    std::byte* data() const { return static_cast<std::byte*>(metal.contents); }
    id<MTLBuffer> metal;
};

struct Heap {
    id<MTLHeap> metal;
    HeapDesc desc;
    std::unique_ptr<Allocation> allocation;
};

struct Texture : TextureState {
    id<MTLTexture> metal;
    std::mutex views_mutex;
    std::map<std::pair<std::uint32_t, std::uint32_t>, id<MTLTexture>> views;  // by first mip and count
};

struct Sampler {
    id<MTLSamplerState> metal;
};

struct Pipeline : PipelineState {
    id<MTLComputePipelineState> compute;
    id<MTLRenderPipelineState> render;
    id<MTLDepthStencilState> depth;
    MTLSize group_size{1, 1, 1};         // compute or mesh
    MTLSize object_group_size{1, 1, 1};  // amplification
    id<MTLIntersectionFunctionTable> table;
    std::unique_ptr<Allocation> table_allocation;
};

struct Accel : AccelState {
    void take_geometry(const Accel& from) { geometry = from.geometry; }
    id<MTLAccelerationStructure> metal;
    MTL4PrimitiveAccelerationStructureDescriptor* geometry;  // bottom level
};
using NativeInstance = MTLIndirectAccelerationStructureInstanceDescriptor;
NativeInstance native_instance(const TlasInstance& instance, const Accel& blas);

struct Upscaler {
    Upscaler() = default;
    ~Upscaler();  // leaves the scaler for the next of its kind, see `spare_scalers`
    Upscaler(const Upscaler&) = delete;
    Upscaler& operator=(const Upscaler&) = delete;
    id<MTL4FXTemporalScaler> metal;
    id<MTLFence> fence;
    std::shared_ptr<std::atomic<int>> in_flight = std::make_shared<std::atomic<int>>(0);
    // A list that used it was dropped. MetalFX waits for that use the next time, and the GPU hangs for 4 s (docs/architecture/rhi.md).
    std::shared_ptr<std::atomic<bool>> stuck = std::make_shared<std::atomic<bool>>(false);
    UpscalerDesc desc;
    id<MTLDevice> device;
    std::string failure{};  // why it cannot be used any more; guarded by submit_mutex
};

class Pacer;  // swapchain.mm
struct PresentLog {
    std::mutex mutex;
    std::map<std::uint64_t, PresentTiming> done;
};
struct Swapchain : SwapchainState {
    Swapchain();
    ~Swapchain();
    CAMetalLayer* layer;
    std::unique_ptr<Pacer> pacer;  // with vsync
    id<CAMetalDrawable> drawable;
    std::shared_ptr<PresentLog> log = std::make_shared<PresentLog>();
};
inline constexpr std::string_view kLayer = "a CAMetalLayer";
bool is_layer(void* native);

// The whole system has 32 timestamp heaps of at most 4096 entries (measured on macOS 26.6.1), so a device uses one and
// lists take chunks of it.
inline constexpr std::uint32_t kTimestamps = 4096;
inline constexpr std::uint32_t kPassesPerChunk = 32;
inline constexpr std::uint32_t kNoChunk = ~0u;
inline constexpr std::uint32_t kVertexBufferIndex = 30;

// Everything a command list needs from Metal, pooled because creating it is slow.
struct Recorder : RecorderState {
    id<MTL4CommandAllocator> allocator;
    id<MTL4CommandBuffer> buffer;
    id<MTL4ArgumentTable> table;
    std::vector<std::uint32_t> chunks;  // of the timestamp heap, one per kPassesPerChunk passes
};

struct Queue : QueueState {
    id<MTL4CommandQueue> metal;
    id<MTLSharedEvent> event;
};

class DeviceState : public DeviceShared, public std::enable_shared_from_this<DeviceState> {
public:
    ~DeviceState();
    Result<void> init(const DeviceDesc& desc);
    void collect();
    void commit_residency();  // needs submit_mutex
    // Memory that is counted, and resident before this returns if it is much: the thread that wants it waits for the system, and
    // not the next one that submits.
    std::unique_ptr<Allocation> allocate(AllocationObject object, MemoryCategory category, std::uint64_t bytes);
    void ask_driver(MemoryReport& report) const;

    std::unique_ptr<Recorder> make_recorder(QueueType queue);  // null if Metal refuses
    void reset(Recorder& recorder);                            // needs lifetime_mutex; the GPU is through with it
    std::uint32_t take_chunk();                                // kNoChunk if all are in use
    std::vector<double> read_times(const Pending& pending, Feedback::Span& list);
    void execute(CommandState& commands, std::span<const Submission> waits, std::uint64_t value);  // needs submit_mutex

    Result<std::shared_ptr<Buffer>> make_buffer(const BufferDesc& desc);
    Result<std::shared_ptr<Accel>> make_accel(std::uint64_t size, std::string_view label);
    // Of what was checked. They fill in only what is Metal's.
    id<MTL4FXTemporalScaler> make_scaler(const UpscalerDesc& desc);
    Result<std::shared_ptr<Pipeline>> make_pipeline(const ShaderProgram& program, const GraphicsPipelineDesc& desc);
    Result<std::shared_ptr<Pipeline>> make_pipeline(const ShaderProgram& program, const ComputePipelineDesc& desc);
    Result<std::shared_ptr<Accel>> make_blas(const BlasDesc& desc, std::span<const std::shared_ptr<Buffer>> inputs);
    Result<std::shared_ptr<Accel>> make_tlas(const TlasDesc& desc);

    Result<void> open(Swapchain& swapchain);  // with the desc it has
    Result<void> configure(Swapchain& swapchain, const SwapchainDesc& desc, bool only_pace);  // which is max_fps and frame_latency
    Result<std::shared_ptr<Texture>> next_image(Swapchain& swapchain);  // null if there is none for now
    Result<void> show(Swapchain& swapchain);
    std::vector<PresentTiming> take_timings(Swapchain& swapchain);
    void close(Swapchain& swapchain);  // the layer is free then

    void open_ready();
    Result<void> start_recording(MTL4CompilerDescriptor* with);
    Result<NSURL*> recorded_library(const ShaderProgram& program) const;

    id<MTLDevice> metal;
    id<MTL4Compiler> compiler;
    id<MTL4Archive> ready;                          // null without DeviceDesc::ready, or if it is of no use here
    id<MTL4PipelineDataSetSerializer> recorded;     // null without DeviceDesc::record_into
    double ms_per_tick = 0;

    id<MTLResidencySet> residency;
    bool residency_dirty = false;
    std::vector<id<MTLResidencySet>> ahead;  // keep new memory resident until `residency` has it; guarded by memory_mutex
    // With GPU validation on, Metal crashes in the next commit after a heap was freed that had been resident (macOS
    // 26.6.1), so in that mode heaps live as long as the device. Null otherwise.
    NSMutableArray<id<MTLHeap>>* kept_heaps;

    std::array<Queue, 2> queues;
    id<MTL4CounterHeap> counters;  // null without timers
    std::vector<std::uint32_t> free_chunks;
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
    void close();
    void abandon();  // the list was dropped
    void expect_pass(std::uint32_t index);
    void pass_edge() { encoder_done = true; }  // each pass gets encoders of its own, labelled with its name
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
    void set_indices() {}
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

    // `stage` is where the command runs, 0 if that is not sure.
    id<MTL4ComputeCommandEncoder> compute(std::string_view command, MTLStages stage);
    id<MTL4ComputeCommandEncoder> accel_encoder(std::string_view command);  // the same, for building structures
    void add_barrier(MTLStages from, MTLStages to, bool alias = false);
    void flush_barrier(id<MTL4CommandEncoder> encoder, MTLStages own_stages);
    void close_encoder();
    std::string encode(const Upscaler& upscaler);
    bool timestamp(std::uint32_t index);  // false if none is free
    // Makes the open compute encoder wait for its barrier. The GPU takes a timestamp early if no command does.
    bool wait_here();

    id<MTL4ComputeCommandEncoder> compute_encoder;
    id<MTL4RenderCommandEncoder> render_encoder;
    // Structures were built, or memory copied or filled, since the last encoder that waited for everything.
    bool accel_work = false, blit_work = false;
    bool encoder_done = false;  // only a timestamp may still be added; the next command opens a new encoder
    bool encoder_used = false;
    bool drawn = false;                          // something in this rendering, surely
    MTLStages barrier_from = 0, barrier_to = 0;  // recorded, not yet encoded
    bool barrier_alias = false;
    // Metal's barriers do not chain: waiting for a stage without commands is waiting for nothing, though that stage itself
    // was made to wait. So this keeps, for each of kStageGroups, what it waits for since its last command, and a barrier
    // from it passes that on. At the start of a list this is everything, as nobody knows how the list before will end.
    std::array<MTLStages, 5> owed{MTLStageAll, MTLStageAll, MTLStageAll, MTLStageAll, MTLStageAll};
    void worked(MTLStages stages);  // after a command that surely runs in these stages
};

}  // namespace aether::rhi::detail
