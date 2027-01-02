#pragma once

// What every backend has: objects, their lifetime, all checks. A backend's internal.h includes this after it has said what an
// AllocationObject is, and then defines Buffer, Texture, Pipeline, Accel, Recorder, CommandState and DeviceState with what is its
// own. The files beside this one are compiled with that internal.h.

#include <atomic>
#include <deque>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <unordered_map>

#include "aether/rhi/device.h"
#include "feedback.h"
#include "handle_table.h"
#include "use_tracker.h"
#include "views.h"

namespace aether::rhi::detail {

inline constexpr std::uint32_t kMaxPasses = 256;           // per command list
inline constexpr std::uint32_t kMaxBindings = 16;
inline constexpr std::uint32_t kMaxVertexAttributes = 31;  // Metal's limit
inline constexpr std::uint32_t kMaxVertexStride = 2048;    // a D3D12 limit
inline constexpr std::uint32_t kMaxGroups = 65535;         // per dimension, a D3D12 limit
inline constexpr std::uint64_t kMaxMeshGroups = 1u << 22;  // in total, a D3D12 limit
inline constexpr std::uint64_t kBlockAlignment = 256;
inline constexpr std::uint64_t kPooledScratch = 8u << 20;  // that a recorder keeps for the next list

// Unused recorders and their memory. One that was not needed for the last kRecorderAge lists goes, too.
inline constexpr std::size_t kMaxPooledRecorders = 64;
inline constexpr std::uint64_t kMaxPooledBytes = 128u << 20;
inline constexpr std::uint64_t kRecorderAge = 256;
// What streaming or the next frames need again within this many lists is not made anew.
inline constexpr std::uint64_t kBlockAge = 64;

struct Buffer;
struct Heap;
struct Texture;
struct Sampler;
struct Pipeline;
struct Accel;
struct Upscaler;
struct Swapchain;
struct Recorder;

template <class H>
Error stale(H handle, std::string_view kind) {
    return {.code = ErrorCode::not_found,
            .message = std::format("stale or invalid {} handle (index {}, generation {})", kind, handle.index, handle.generation)};
}
std::unexpected<Errors> bad(std::string_view path, std::string message);  // an invalid value
inline std::uint32_t mip_size(std::uint32_t size, std::uint32_t mip) { return std::max(1u, size >> mip); }

// Memory that is counted and kept resident for as long as this object lives.
class Allocation {
public:
    Allocation(DeviceState& device, AllocationObject object, MemoryCategory category, std::uint64_t bytes);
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
    void tell_system(bool resident);   // the backend has it
    DeviceState& device_;
    AllocationObject object_;
    MemoryCategory category_;
    std::atomic<bool> wanted_ = true;
    std::uint64_t evictions_ = 0;
    bool resident_ = false;
    bool living_ = false;  // not in the constructor or the destructor
};

struct BufferState {
    BufferDesc desc;
    std::unique_ptr<Allocation> allocation;
};
struct TextureState {
    TextureDesc desc;
    std::unique_ptr<Allocation> allocation;  // null when placed in a heap or owned by a swapchain
    std::shared_ptr<Heap> heap;
    std::vector<Use> uses;  // per mip, after everything submitted so far; guarded by DeviceState::submit_mutex
    bool gone = false;      // a back buffer that its swapchain had to give up; guarded by the same
};
struct PipelineState {
    std::string label;
    GraphicsPipelineDesc graphics;
    std::vector<ShaderBinding> bindings;
    bool is_compute = false;
    bool ready = false;  // it came from DeviceDesc::ready
    std::shared_ptr<Buffer> table_arguments;  // of the intersection function
};
struct AccelState {
    std::unique_ptr<Allocation> allocation;
    bool top_level = false;
    BlasDesc blas;
    TlasDesc tlas;
    std::vector<std::shared_ptr<Buffer>> inputs;  // keeps geometry alive for refits
    std::uint64_t build_scratch = 0, refit_scratch = 0;
    // Made with the structure if it is too much for the pool, so that the list with the first build does not wait for it. Taken by
    // that build; guarded by DeviceState::memory_mutex.
    std::shared_ptr<Buffer> first_scratch;
    std::shared_ptr<const int> origin;  // the same for a structure and its compaction targets
    // Both guarded by DeviceState::submit_mutex, as only the order of submission says which build a size belongs to.
    std::uint32_t builds = 0;                // submitted; of a compaction target: those of its source when it was measured
    std::shared_ptr<Buffer> compacted_size;  // after the last of them; zero until the GPU has written it
    std::atomic<bool> built = false;         // a build was submitted
    std::uint64_t compact_capacity = 0;      // nonzero: only a compaction target of this size
    // Bottom-level structures the submitted top level points to; guarded by DeviceState::submit_mutex.
    std::vector<std::shared_ptr<Accel>> references;
    std::uint32_t instance_count = 0;

    const std::string& label() const { return top_level ? tlas.label : blas.label; }
};

struct SwapchainState {
    SwapchainDesc desc;
    TextureHandle image;  // acquired, and not presented yet
    std::uint64_t frames = 0;
    double created = 0, acquired = 0;  // by now(); the second is of `image`
};

// A bump allocator over buffers that are reused once the GPU is done with the command list.
class BumpAllocator {
public:
    struct Slice {
        std::shared_ptr<Buffer> buffer;
        std::uint64_t offset = 0;
        std::uint64_t address() const;
        std::byte* data() const;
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

struct RecorderState {
    QueueType queue = QueueType::graphics;
    BumpAllocator upload{MemoryType::upload, 1u << 20, 16u << 20};
    BumpAllocator scratch{MemoryType::gpu, 1u << 20, kPooledScratch};
    std::uint64_t kept = 0;       // bytes of both, while it is in the pool
    std::uint64_t last_used = 0;  // serial of the list that had it
};

struct QueueState {
    std::uint64_t submitted = 0;
    bool outside = false;  // the next submission waits for somebody else's event
};

class DeviceShared {
public:
    bool has(Capability c) const { return available[static_cast<std::size_t>(c)]; }
    std::optional<std::string> why_not(Capability c) const;
    Result<void> need(Capability c, std::string_view operation) const;
    void offer(Capability c, bool present);  // while the device is made
    template <class T>
    std::unexpected<Errors> failure(std::string_view operation, T error) {  // logs
        std::unexpected<Errors> result = fail(std::move(error));
        log(result.error(), operation);
        return result;
    }
    void log(const Errors& errors, std::string_view operation);
    Result<void> alive(std::string_view operation);  // fails if the device is lost, and logs that once

    // Runs `free` work once every command list begun so far is finished.
    void retire(std::shared_ptr<void> object, std::uint64_t bytes = 0, std::function<void()> then = {});
    std::uint64_t begin_serial();
    void drop_serial(std::uint64_t serial);
    std::unique_ptr<Recorder> pooled_recorder(QueueType queue);  // null if there is none
    void return_recorder(std::unique_ptr<Recorder> recorder, std::uint64_t serial);  // needs lifetime_mutex
    // Until the GPU is through with everything submitted. If it is not after stall_limit, the device is lost; false if it is not
    // a second after that either.
    bool wait_reported();
    // Recycles finished submissions and releases retired objects; takes submit_mutex. The backend's collect() calls it.
    void collect_finished();
    void clear_objects();  // all of them, in the right order; once the GPU is through
    Result<void> accept(CommandState& commands);  // needs submit_mutex: checks a list against what was submitted before, and applies it

    void count(const PipelineState& pipeline, const ShaderProgram& program, std::initializer_list<std::string_view> entries);  // for Device::pipelines()

    std::string name;
    std::string gpu_type;
    DeviceDesc desc;
    std::uint64_t largest_buffer = 0;  // testing::limit_buffers
    double list_times = -1;  // AETHER_LIST_TIMES=MS: tells on stderr of every list that held the GPU for at least so long
    bool full_barriers = false;  // AETHER_FULL_BARRIERS=1: everything waits for everything before it, to find where a barrier is missing
    Limits limits;
    std::array<bool, static_cast<std::size_t>(Capability::count)> available{};
    std::array<std::string, static_cast<std::size_t>(Capability::count)> why_missing{};  // empty: the GPU does not offer it

    std::mutex memory_mutex;
    MemoryReport report;

    std::mutex report_mutex;
    PipelineReport pipeline_report;

    std::mutex submit_mutex;
    std::shared_ptr<Feedback> feedback = std::make_shared<Feedback>();
    std::atomic<bool> told_lost = false;

    struct Pending {
        Submission submission;
        std::uint64_t serial = 0;
        std::unique_ptr<Recorder> recorder;
        std::shared_ptr<const std::vector<PassRecord>> passes;
        std::vector<std::shared_ptr<void>> held;
        std::string label;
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
    std::mutex lifetime_mutex;
    std::uint64_t next_serial = 0;
    std::set<std::uint64_t> live_serials;  // command lists being recorded or running
    std::deque<Pending> pending;
    std::deque<Retired> retired;
    Result<Timings> timings_of(Submission submission);
    std::vector<std::unique_ptr<Recorder>> recorders;
    std::uint64_t pooled_bytes = 0;
    std::array<std::deque<Timings>, 2> timings;
    std::array<double, 2> last_ends{};  // per queue, in milliseconds

    HandleTable<BufferHandle, Buffer> buffers;
    HandleTable<HeapHandle, Heap> heaps;
    HandleTable<TextureHandle, Texture> textures;
    HandleTable<SamplerHandle, Sampler> samplers;
    HandleTable<PipelineHandle, Pipeline> pipelines;
    HandleTable<AccelHandle, Accel> accels;
    HandleTable<UpscalerHandle, Upscaler> upscalers;
    HandleTable<SwapchainHandle, Swapchain> swapchains;
    std::set<const void*> layers;  // that have a swapchain; under submit_mutex

private:
    DeviceState& self();
};

std::vector<std::shared_ptr<DeviceState>> devices(std::string_view label);  // that exist now, for testing

Result<void> check(const DeviceState& device, const TextureDesc& desc);
Result<void> check(const DeviceState& device, const ShaderProgram& program, const GraphicsPipelineDesc& desc);
Result<void> check(const DeviceState& device, const ShaderProgram& program, const ComputePipelineDesc& desc);
// The buffers of all geometry in order: vertices, then indices if there are any, or boxes.
Result<std::vector<std::shared_ptr<Buffer>>> check(DeviceState& device, const BlasDesc& desc);

enum class Access : std::uint8_t { read, copy_to, fill };  // of a buffer, by the GPU

struct Target {
    std::shared_ptr<Texture> texture;
    std::uint32_t mip = 0, layer = 0;
};
struct Region {  // one layer or depth slice of one mip
    std::uint32_t mip = 0, slice = 0;
    std::uint32_t width = 0, height = 0;
    std::uint64_t row = 0, rows = 0;  // bytes, and how many
};
struct Indirect {
    std::shared_ptr<Buffer> buffer;
    std::uint64_t offset = 0;
    std::uint32_t count = 1;
};

// A command list with all that is checked. CommandState, which has the same functions in every backend, encodes.
class CommandShared {
public:
    void error(ErrorCode code, std::string_view command, std::string message);
    bool outside(std::string_view command);  // of a rendering, or an error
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
    std::optional<Region> region(const Texture& texture, std::uint32_t mip, std::uint32_t slice, std::string_view command);
    void start_passes();
    // Records an error if `accel` is still not built when this list is submitted.
    void expect_built(const std::shared_ptr<Accel>& accel);
    bool inputs_resident(const Accel& blas, std::string_view command);
    bool prepare_dispatch(std::string_view command);
    bool prepare_draw(std::string_view command, bool mesh);
    bool has_indices(std::string_view command);
    bool check_slots(std::string_view command);
    const ShaderBinding* slot(std::uint32_t slot, std::string_view command);  // its reflection, or null after recording an error
    void wrong_kind(const ShaderBinding& binding, std::string_view command);

    std::shared_ptr<DeviceState> device;
    QueueType queue = QueueType::graphics;
    std::string label;
    std::uint64_t serial = 0;
    Errors errors;
    bool finished = false;
    bool submitted = false;  // the device then tracks the serial
    std::unique_ptr<Recorder> recorder;

    bool rendering = false;  // between begin_rendering and end_rendering
    int last_timestamp = kListStart;
    std::vector<PassRecord> passes;
    std::vector<std::uint32_t> open_passes;
    std::vector<std::uint32_t> unstarted;  // passes without a command so far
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
    std::shared_ptr<std::atomic<bool>> sent = std::make_shared<std::atomic<bool>>(false);  // the GPU has it

protected:
    CommandShared() = default;
    ~CommandShared() = default;
};

}  // namespace aether::rhi::detail
