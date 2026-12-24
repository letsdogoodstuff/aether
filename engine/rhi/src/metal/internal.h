#pragma once

#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>
#import <QuartzCore/CAMetalLayer.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <unordered_map>

#include "../handle_table.h"
#include "../use_tracker.h"
#include "../views.h"
#include "aether/rhi/device.h"

namespace aether::rhi::detail {

MTLPixelFormat to_metal(Format format);
MTLCompareFunction to_metal(CompareOp op);
NSString* ns(std::string_view text);
MTLTextureDescriptor* to_metal(const TextureDesc& desc);
MTLStages to_metal(Use use);
struct Texture;
std::shared_ptr<Texture> wrap(id<MTLTexture> metal, const TextureDesc& desc);
MTL4InstanceAccelerationStructureDescriptor* instance_descriptor(const TlasDesc& desc, std::uint32_t count, MTLGPUAddress address);
template <class H>
Error stale(H handle, std::string_view kind) {
    return {.code = ErrorCode::not_found,
            .message = std::format("stale or invalid {} handle (index {}, generation {})", kind, handle.index, handle.generation)};
}
// Splits compiler output into one error per diagnostic, with "file:line:column" as path.
Errors metal_errors(NSError* error, std::string_view what);

// To be held while the driver compiles: one at a time in the whole process. Two at the same moment corrupt the heap inside the
// driver, even with a device and a compiler each (macOS 26.6.1, also without the engine); see docs/architecture/rhi.md.
[[nodiscard]] std::unique_lock<std::mutex> compile_turn();

// Memory that is counted and kept resident for as long as this object lives.
class Allocation {
public:
    Allocation(DeviceState& device, id<MTLAllocation> object, MemoryCategory category, std::uint64_t bytes);
    Allocation(const Allocation&) = delete;
    Allocation& operator=(const Allocation&) = delete;
    ~Allocation();

    bool resident() const { return wanted_; }
    void restore();
    // Eviction has to wait for the GPU. evict() does nothing if the allocation was restored since its ticket was issued,
    // even if it was then to be evicted again: commands recorded in between may still use it.
    std::uint64_t request_eviction();  // 0 if it was requested before
    void evict(std::uint64_t ticket);

    const std::uint64_t bytes;

private:
    void set_resident(bool resident);  // needs memory_mutex
    DeviceState& device_;
    id<MTLAllocation> object_;
    MemoryCategory category_;
    std::atomic<bool> wanted_ = true;
    std::uint64_t evictions_ = 0;
    bool resident_ = false;
};

struct Buffer {
    id<MTLBuffer> metal;
    BufferDesc desc;
    std::unique_ptr<Allocation> allocation;
};

struct Heap {
    id<MTLHeap> metal;
    HeapDesc desc;
    std::unique_ptr<Allocation> allocation;
};

struct Texture {
    id<MTLTexture> metal;
    TextureDesc desc;
    std::unique_ptr<Allocation> allocation;  // null when placed in a heap or owned by a swapchain
    std::shared_ptr<Heap> heap;
    std::mutex views_mutex;
    std::map<std::pair<std::uint32_t, std::uint32_t>, id<MTLTexture>> views;  // by first mip and count
    std::vector<Use> uses;  // per mip, after everything submitted so far; guarded by DeviceState::submit_mutex
};

struct Sampler {
    id<MTLSamplerState> metal;
};

struct Pipeline {
    std::string label;
    id<MTLComputePipelineState> compute;
    id<MTLRenderPipelineState> render;
    id<MTLDepthStencilState> depth;
    GraphicsPipelineDesc graphics;
    std::vector<ShaderBinding> bindings;
    MTLSize group_size{1, 1, 1};         // compute or mesh
    MTLSize object_group_size{1, 1, 1};  // amplification
    id<MTLIntersectionFunctionTable> table;
    std::unique_ptr<Allocation> table_allocation;
    std::shared_ptr<Buffer> table_arguments;
};

struct Accel {
    id<MTLAccelerationStructure> metal;
    std::unique_ptr<Allocation> allocation;
    bool top_level = false;
    BlasDesc blas;
    TlasDesc tlas;
    MTL4PrimitiveAccelerationStructureDescriptor* geometry;  // bottom level
    std::vector<std::shared_ptr<Buffer>> inputs;             // keeps geometry alive for refits
    std::uint64_t build_scratch = 0, refit_scratch = 0;
    // Both guarded by DeviceState::submit_mutex, as only the order of submission says which build a size belongs to.
    std::uint32_t builds = 0;                // submitted; of a compaction target: those of its source when it was measured
    std::shared_ptr<Buffer> compacted_size;  // after the last of them; zero until the GPU has written it
    std::atomic<bool> built = false;  // a build was submitted
    std::uint64_t compact_capacity = 0;  // nonzero: only a compaction target of this size
    // Bottom-level structures the submitted top level points to; guarded by DeviceState::submit_mutex.
    std::vector<std::shared_ptr<Accel>> references;
    std::uint32_t instance_count = 0;

    const std::string& label() const { return top_level ? tlas.label : blas.label; }
};

struct Upscaler {
    id<MTL4FXTemporalScaler> metal;
    id<MTLFence> fence;
    std::shared_ptr<std::atomic<int>> in_flight = std::make_shared<std::atomic<int>>(0);
    UpscalerDesc desc;
    std::string failure{};  // why it cannot be used any more; guarded by submit_mutex
};

class Pacer;  // swapchain.mm
struct PresentLog {
    std::mutex mutex;
    std::map<std::uint64_t, PresentTiming> done;
};
struct Swapchain {
    ~Swapchain();
    CAMetalLayer* layer;
    SwapchainDesc desc;
    std::unique_ptr<Pacer> pacer;  // with vsync
    id<CAMetalDrawable> drawable;
    TextureHandle image;
    std::uint64_t frames = 0;
    double created = 0, acquired = 0;
    std::shared_ptr<PresentLog> log = std::make_shared<PresentLog>();
};

// A bump allocator over buffers that are reused once the GPU is done with the command list.
class BumpAllocator {
public:
    struct Slice {
        std::shared_ptr<Buffer> buffer;
        std::uint64_t offset = 0;
        std::uint64_t address() const { return buffer->metal.gpuAddress + offset; }
        std::byte* data() const { return static_cast<std::byte*>(buffer->metal.contents) + offset; }
    };
    // Recycling keeps at most `keep_size` bytes, so one large upload does not hold its memory forever. A block that no list
    // used for kBlockAge lists goes too, so what loading needed does not stay; only one block of the usual size is kept.
    BumpAllocator(MemoryType memory, std::uint64_t block_size, std::uint64_t keep_size)
        : memory_(memory), block_size_(block_size), keep_size_(keep_size) {}
    Result<Slice> allocate(DeviceState& device, std::uint64_t size, std::uint64_t alignment);
    // Called when the list that had it is done. Keeps at most `budget` bytes, too; returns how much is kept.
    std::uint64_t recycle(std::uint64_t budget, std::uint64_t serial);

private:
    struct Block {
        std::shared_ptr<Buffer> buffer;
        std::uint64_t used = 0;
        std::uint64_t last_used = 0;  // serial of the list that last put something into it
    };
    MemoryType memory_;
    std::uint64_t block_size_, keep_size_;
    std::vector<Block> blocks_;
};

inline constexpr std::uint32_t kMaxPasses = 256;  // per command list
// The whole system has 32 timestamp heaps of at most 4096 entries (measured on macOS 26.6.1), so a device uses one and
// lists take chunks of it.
inline constexpr std::uint32_t kTimestamps = 4096;
inline constexpr std::uint32_t kPassesPerChunk = 32;
inline constexpr std::uint32_t kNoChunk = ~0u;
inline constexpr std::uint32_t kVertexBufferIndex = 30;
inline constexpr std::uint32_t kMaxBindings = 16;
inline constexpr std::uint32_t kMaxVertexAttributes = 31;   // Metal's limit
inline constexpr std::uint32_t kMaxVertexStride = 2048;     // a D3D12 limit

// Everything a command list needs from Metal, pooled because creating it is slow.
struct Recorder {
    id<MTL4CommandAllocator> allocator;
    id<MTL4CommandBuffer> buffer;
    id<MTL4ArgumentTable> table;
    BumpAllocator upload{MemoryType::upload, 1u << 20, 16u << 20};
    BumpAllocator scratch{MemoryType::gpu, 1u << 20, 8u << 20};
    std::uint64_t kept = 0;       // bytes of both, while it is in the pool
    std::uint64_t last_used = 0;  // serial of the list that had it
};
// Unused recorders and their memory. One that was not needed for the last kRecorderAge lists goes, too.
inline constexpr std::size_t kMaxPooledRecorders = 64;
inline constexpr std::uint64_t kMaxPooledBytes = 128u << 20;
inline constexpr std::uint64_t kRecorderAge = 256;
// What streaming or the next frames need again within this many lists is not made anew.
inline constexpr std::uint64_t kBlockAge = 64;

// Timestamps 2n and 2n+1 of a list belong to pass n. They are only taken after work, never before it: a timestamp waits for
// the work before it but does not hold back the work after it, so on a busy GPU one at the start of a pass may be taken when
// the pass is nearly over (measured: 11 of 135 passes of 3.6 ms, the worst read as 0.2 ms). So a pass starts at the last
// timestamp before it, or with its list.
inline constexpr int kListStart = -1, kNoTimestamp = -2;
struct PassRecord {
    std::string name;
    std::uint32_t depth = 0;
    int start = kNoTimestamp, end = kNoTimestamp;  // indices; a pass without commands has none
};

// What a submission was, for the message when the GPU fails.
struct Note {
    std::string label;
    std::shared_ptr<const std::vector<PassRecord>> passes;
    double begun = 0;               // when it was submitted, in seconds of CACurrentMediaTime
    std::vector<Submission> waits;  // of the other queue
    bool outside = false;           // it also waits for an event of somebody else: Device::wait_for_native
};

// Set for the rest of the process when the GPU fails within kScalerSuspect seconds of making a MetalFX scaler, which has happened
// (docs/architecture/rhi.md): devices then have no Capability::temporal_upscaler, and no more scalers are made.
extern std::atomic<bool> no_more_scalers;
constexpr double kScalerSuspect = 10;
std::string why_no_more_scalers();

// Outcome of submissions, filled from Metal's callback thread, which may run after the event was signalled.
struct Feedback {
    // Metal is through with a submission; `error` is empty if all went well.
    void report(std::size_t queue, std::uint64_t value, double start, double end, std::string error);
    void lose(std::string reason);  // needs the mutex; only the first reason counts
    void lose(std::string reason, std::size_t queue, std::uint64_t value, double start, double end);  // the same, with what is known of a submission
    // Both need the mutex. One submission: its label, age, passes and what it waits for. And everything that is not over, but for one.
    std::string describe(std::size_t queue, std::uint64_t value, const std::vector<PassRecord>** passes) const;
    std::string unfinished(std::size_t queue = 0, std::uint64_t value = 0) const;
    // Until `done`, or the device is lost, or so many seconds have passed, or the GPU has stood still for stall_limit. Returns
    // whether it is done.
    bool wait(std::unique_lock<std::mutex>& lock, double seconds, const std::function<bool()>& done);

    std::mutex mutex;
    std::condition_variable changed;
    std::array<std::uint64_t, 2> reported{};          // per queue: these and all before them are over
    std::array<std::set<std::uint64_t>, 2> early{};  // reported out of turn
    std::optional<std::string> lost;                  // why
    double stall_limit = 10;  // seconds in which nothing of what was submitted is finished, after which the device counts as lost
    std::array<std::map<std::uint64_t, Note>, 2> notes;  // of what is not over
    double scaler_made = 0;  // when the last one of MetalFX was, or was begun, in seconds of CACurrentMediaTime
    double progress = 0;  // when the last report came, or work was given to an idle GPU, in seconds of CACurrentMediaTime
    struct Span { double start = 0, end = 0; };  // seconds on the clock of the timestamps
    std::array<std::map<std::uint64_t, Span>, 2> spans;  // of submissions whose timings were not read out yet
    std::array<std::map<std::uint64_t, double>, 2> ends;  // of the last few, for present timings, which come later
};

struct Queue {
    id<MTL4CommandQueue> metal;
    id<MTLSharedEvent> event;
    std::uint64_t submitted = 0;
    bool outside = false;  // the next submission waits for somebody else's event
};

class DeviceState : public std::enable_shared_from_this<DeviceState> {
public:
    ~DeviceState();
    Result<void> init(const DeviceDesc& desc);

    bool has(Capability c) const { return available[static_cast<std::size_t>(c)]; }
    std::optional<std::string> why_not(Capability c) const;
    Result<void> need(Capability c, std::string_view operation) const;
    template <class T>
    std::unexpected<Errors> failure(std::string_view operation, T error);  // logs
    void log(const Errors& errors, std::string_view operation);
    Result<void> alive(std::string_view operation);  // fails if the device is lost, and logs that once

    // Runs `free` work once every command list begun so far is finished.
    void retire(std::shared_ptr<void> object, std::uint64_t bytes = 0, std::function<void()> then = {});
    std::uint64_t begin_serial();
    void drop_serial(std::uint64_t serial);
    std::unique_ptr<Recorder> take_recorder();
    void return_recorder(std::unique_ptr<Recorder> recorder, std::uint64_t serial);  // needs lifetime_mutex
    // Until Metal is through with everything submitted. If it is not after stall_limit, the device is lost; false if it is not
    // a second after that either.
    bool wait_reported();
    std::uint32_t take_chunk();                                     // kNoChunk if all are in use
    void return_chunks(const std::vector<std::uint32_t>& chunks);  // needs lifetime_mutex
    void collect();  // recycles finished submissions and releases retired objects; takes submit_mutex

    Result<std::shared_ptr<Buffer>> make_buffer(const BufferDesc& desc);
    Result<std::shared_ptr<Accel>> make_accel(std::uint64_t size, std::string_view label);
    void commit_residency();  // needs submit_mutex

    std::string name;
    DeviceDesc desc;
    Limits limits;
    std::array<bool, static_cast<std::size_t>(Capability::count)> available{};
    std::array<std::string, static_cast<std::size_t>(Capability::count)> why_missing{};  // empty: the GPU does not offer it
    id<MTLDevice> metal;
    id<MTL4Compiler> compiler;
    double ms_per_tick = 0;

    // Residency and accounting.
    std::mutex memory_mutex;
    id<MTLResidencySet> residency;
    bool residency_dirty = false;
    // With GPU validation on, Metal crashes in the next commit after a heap was freed that had been resident (macOS
    // 26.6.1), so in that mode heaps live as long as the device. Null otherwise.
    NSMutableArray<id<MTLHeap>>* kept_heaps;
    MemoryReport report;

    std::mutex submit_mutex;
    std::array<Queue, 2> queues;
    std::shared_ptr<Feedback> feedback = std::make_shared<Feedback>();
    std::atomic<bool> told_lost = false;

    struct Pending {
        Submission submission;
        std::uint64_t serial = 0;
        std::unique_ptr<Recorder> recorder;
        std::shared_ptr<const std::vector<PassRecord>> passes;
        std::vector<std::uint32_t> chunks;
        std::vector<std::shared_ptr<void>> held;
    };
    struct Retired {
        std::uint64_t serial = 0;
        std::uint64_t bytes = 0;
        std::shared_ptr<void> object;
        std::function<void()> then;
    };
    struct Timings {
        std::uint64_t value = 0;
        double milliseconds = 0;  // of the whole list
        std::vector<PassTiming> passes;
    };
    Result<Timings> timings_of(Submission submission);
    std::mutex lifetime_mutex;
    std::uint64_t next_serial = 0;
    std::set<std::uint64_t> live_serials;  // command lists being recorded or running
    std::deque<Pending> pending;
    std::deque<Retired> retired;
    std::vector<std::unique_ptr<Recorder>> recorders;
    std::uint64_t pooled_bytes = 0;
    id<MTL4CounterHeap> counters;  // null without timers
    std::vector<std::uint32_t> free_chunks;
    std::array<std::deque<Timings>, 2> timings;
    std::array<double, 2> last_ends{};  // per queue, in milliseconds

    // Last, so that objects go before what they refer to.
    HandleTable<BufferHandle, Buffer> buffers;
    HandleTable<HeapHandle, Heap> heaps;
    HandleTable<TextureHandle, Texture> textures;
    HandleTable<SamplerHandle, Sampler> samplers;
    HandleTable<PipelineHandle, Pipeline> pipelines;
    HandleTable<AccelHandle, Accel> accels;
    HandleTable<UpscalerHandle, Upscaler> upscalers;
    HandleTable<SwapchainHandle, Swapchain> swapchains;
    std::set<const void*> layers;  // that have a swapchain; under submit_mutex
};

std::vector<std::shared_ptr<DeviceState>> devices(std::string_view label);  // that exist now, for testing.mm

template <class T>
std::unexpected<Errors> DeviceState::failure(std::string_view operation, T error) {
    std::unexpected<Errors> result = fail(std::move(error));
    log(result.error(), operation);
    return result;
}

enum class Access : std::uint8_t { read, copy_to, fill };  // of a buffer, by the GPU

class CommandState {
public:
    CommandState(std::shared_ptr<DeviceState> device, QueueType queue, std::string_view label);
    CommandState(const CommandState&) = delete;
    CommandState& operator=(const CommandState&) = delete;
    ~CommandState();

    void error(ErrorCode code, std::string_view command, std::string message);
    // Resolve a handle for a command, or record an error and return null.
    std::shared_ptr<Buffer> buffer(BufferHandle handle, std::string_view command, Access access, std::uint64_t offset = 0,
                                   std::uint64_t size = 0);
    bool allowed(Use uses, std::string_view command);  // on this queue
    bool allowed(Use uses, const Texture& texture, std::string_view command);  // and for this texture
    std::shared_ptr<Texture> texture(TextureHandle handle, std::string_view command);
    std::shared_ptr<Accel> accel(AccelHandle handle, std::string_view command, bool top_level);
    // Also checks the use the texture is in. A mip or count out of range is an error.
    bool use(const std::shared_ptr<Texture>& texture, std::string_view command, Use use, std::uint32_t mip = 0,
             std::uint32_t count = kAllMips);

    // Null (and an error) inside a rendering. `stage` is where the command runs, 0 if that is not sure.
    id<MTL4ComputeCommandEncoder> compute(std::string_view command, MTLStages stage);
    id<MTL4ComputeCommandEncoder> accel_encoder(std::string_view command);  // the same, for building structures
    void add_barrier(MTLStages from, MTLStages to, bool alias = false);
    void flush_barrier(id<MTL4CommandEncoder> encoder, MTLStages own_stages);
    void start_passes();
    void take_timestamp(std::uint32_t index);  // after everything recorded so far
    // Records an error if `accel` is still not built when this list is submitted.
    void expect_built(const std::shared_ptr<Accel>& accel);
    bool inputs_resident(const Accel& blas, std::string_view command);
    void build_or_refit_tlas(AccelHandle tlas, std::span<const TlasInstance> instances, bool refit);
    void close_encoder();
    std::string encode(const Upscaler& upscaler);
    bool finish();  // false if anything was wrong

    bool prepare_dispatch(std::string_view command);
    bool prepare_draw(std::string_view command, bool mesh);
    bool check_slots(std::string_view command);
    BumpAllocator::Slice upload(std::uint64_t size, std::string_view command);  // null buffer on failure
    BumpAllocator::Slice scratch(std::uint64_t size, std::string_view command);
    bool timestamp(std::uint32_t index);  // false if none is free
    // Makes the open compute encoder wait for its barrier. The GPU takes a timestamp early if no command does.
    bool wait_here();

    std::shared_ptr<DeviceState> device;
    QueueType queue;
    std::string label;
    std::uint64_t serial = 0;
    Errors errors;
    bool finished = false;
    bool submitted = false;  // the device then tracks the serial
    std::unique_ptr<Recorder> recorder;

    id<MTL4ComputeCommandEncoder> compute_encoder;
    id<MTL4RenderCommandEncoder> render_encoder;
    bool rendering = false;     // between begin_rendering and end_rendering
    int last_timestamp = kListStart;
    // Structures were built, or memory copied or filled, since the last encoder that waited for everything.
    bool accel_work = false, blit_work = false;
    bool encoder_done = false;  // only a timestamp may still be added; the next command opens a new encoder
    bool encoder_used = false;
    MTLStages barrier_from = 0, barrier_to = 0;  // recorded, not yet encoded
    bool barrier_alias = false;
    // Metal's barriers do not chain: waiting for a stage without commands is waiting for nothing, though that stage itself
    // was made to wait. So this keeps, for each of kStageGroups, what it waits for since its last command, and a barrier
    // from it passes that on. At the start of a list this is everything, as nobody knows how the list before will end.
    std::array<MTLStages, 5> owed{MTLStageAll, MTLStageAll, MTLStageAll, MTLStageAll, MTLStageAll};
    void worked(MTLStages stages);  // after a command that surely runs in these stages

    std::vector<PassRecord> passes;
    std::vector<std::uint32_t> chunks;  // of the timestamp heap, one per kPassesPerChunk passes
    std::vector<std::uint32_t> open_passes;
    std::vector<std::uint32_t> unstarted;  // passes without a command so far
    bool drawn = false;                    // something in this rendering, surely
    bool untimed = false;                  // there were commands since last_timestamp

    std::shared_ptr<Pipeline> pipeline;
    std::uint32_t bound_slots = 0;
    std::uint64_t vertex_bytes = 0;  // of the vertex buffer, from the offset on; 0: none is set
    std::shared_ptr<Buffer> index_buffer;
    std::uint64_t index_offset = 0;
    IndexType index_type = IndexType::u32;
    std::vector<Format> target_colors;
    Format target_depth = Format::undefined;
    bool target_depth_read_only = false;
    std::uint32_t target_width = 0, target_height = 0;

    std::unordered_map<std::shared_ptr<Texture>, UseTracker> texture_uses;
    // Applied on submit.
    struct TlasBuild {
        std::shared_ptr<Accel> tlas;
        std::vector<std::shared_ptr<Accel>> references;
        std::uint32_t count = 0;
    };
    std::vector<TlasBuild> tlas_builds;
    struct SizeQuery {
        std::shared_ptr<Accel> blas;
        std::shared_ptr<Buffer> size;
        std::uint32_t builds = 0;  // of this structure in this list, before the query
    };
    std::map<std::shared_ptr<Accel>, std::uint32_t> blas_builds;
    std::vector<SizeQuery> size_queries;
    std::vector<std::pair<std::shared_ptr<Accel>, std::shared_ptr<Accel>>> compactions;  // from, to
    std::set<std::shared_ptr<Accel>> built_here;
    std::set<std::shared_ptr<Accel>> built_before;  // must be built by lists submitted earlier
    std::vector<std::shared_ptr<void>> held;  // released when the list was dropped or has finished
};

}  // namespace aether::rhi::detail
