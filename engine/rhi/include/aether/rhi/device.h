#pragma once

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "aether/core/log.h"
#include "aether/rhi/shader.h"
#include "aether/rhi/types.h"

namespace aether::rhi {

namespace detail {
class DeviceState;
class CommandState;
void destroy(DeviceState& device, BufferHandle handle);
void destroy(DeviceState& device, TextureHandle handle);
void destroy(DeviceState& device, SamplerHandle handle);
void destroy(DeviceState& device, HeapHandle handle);
void destroy(DeviceState& device, PipelineHandle handle);
void destroy(DeviceState& device, AccelHandle handle);
void destroy(DeviceState& device, UpscalerHandle handle);
void destroy(DeviceState& device, SwapchainHandle handle);
}  // namespace detail

// Unique ownership of a GPU object. The handle goes stale at once; the memory is released when every command list
// begun before that point has finished on the GPU or was dropped. Outliving the device is allowed.
template <class H>
class Owned {
public:
    Owned() = default;
    Owned(std::weak_ptr<detail::DeviceState> device, H handle) : device_(std::move(device)), handle_(handle) {}
    Owned(Owned&& other) noexcept : device_(std::move(other.device_)), handle_(std::exchange(other.handle_, {})) {}
    Owned& operator=(Owned&& other) noexcept {
        if (this != &other) {
            reset();
            device_ = std::move(other.device_);
            handle_ = std::exchange(other.handle_, {});
        }
        return *this;
    }
    ~Owned() { reset(); }

    H get() const { return handle_; }
    operator H() const { return handle_; }
    explicit operator bool() const { return static_cast<bool>(handle_); }
    void reset() {
        if (handle_)
            if (const auto device = device_.lock()) detail::destroy(*device, handle_);
        handle_ = {};
    }

private:
    std::weak_ptr<detail::DeviceState> device_;
    H handle_{};
};

struct VertexAttribute {
    Format format = Format::rgba32_float;  // r32, rg32 or rgba32 float, or rgba8_unorm
    std::uint32_t offset = 0;
};
enum class Topology : std::uint8_t { triangles, lines, points };
enum class CullMode : std::uint8_t { none, front, back };
enum class BlendMode : std::uint8_t { opaque, alpha, premultiplied, additive };

struct ColorTarget {
    Format format = Format::undefined;
    BlendMode blend = BlendMode::opaque;
};
struct GraphicsPipelineDesc {
    std::string vertex{};         // entry point; empty for a mesh pipeline
    std::string amplification{};  // optional, mesh pipelines only
    std::string mesh{};           // entry point; needs Capability::mesh_shaders
    std::string fragment{};       // optional
    std::vector<VertexAttribute> vertex_attributes{};  // from one interleaved buffer, see set_vertex_buffer
    std::uint32_t vertex_stride = 0;
    std::vector<ColorTarget> colors{};
    Format depth = Format::undefined;
    bool depth_write = true;
    CompareOp depth_compare = CompareOp::greater;  // reversed depth
    Topology topology = Topology::triangles;
    CullMode cull = CullMode::back;
    bool front_counter_clockwise = true;
    std::string label{};
};

// A function run during traversal for every non-opaque triangle; needs Capability::intersection_functions. Its table is
// created with the pipeline, so a reload swaps both. `arguments` is bound to it at slot 0.
struct IntersectionDesc {
    std::string function{};
    BufferHandle arguments{};
    std::uint64_t arguments_offset = 0;
};
struct ComputePipelineDesc {
    std::string entry = "main";
    IntersectionDesc intersection{};
    std::string label{};
};

// Pipelines that were compiled when a program was built, so that not even its very first start has to. Metal takes no part
// of them if they are for another type of GPU, or do not fit its system; then, and if a file is damaged or `cache` cannot
// be written, each pipeline is compiled when it is made, as without them, and the log says why.
struct ReadyPipelines {
    std::filesystem::path folder{};  // of the files from pack_pipelines(), one for each type of GPU; empty: none
    std::filesystem::path cache{};   // the one for this GPU is unpacked here on the first start, about twice its size
};

struct DeviceDesc {
    std::vector<Capability> disable{};  // treated as missing; for tests and for comparing code paths
    bool gpu_timers = true;
    Logger* logger = nullptr;  // optional; must outlive the device
    std::string label = "aether";
    ReadyPipelines ready{};
    // Metal only: with a folder here, the device remembers its pipelines for write_pipeline_script(). Their shaders have to be
    // metallibs and are written into it, as the script names files: keep it until that is compiled.
    std::filesystem::path record_into{};
};
// How the pipelines of a device came to be, so far.
struct PipelineReport {
    std::uint32_t ready = 0;           // taken from DeviceDesc::ready
    std::uint32_t compiled = 0;        // the others
    std::set<std::string> missing{};   // the labels of those
    std::set<std::string> shaders{};   // what all of them run, as "program.entry"
};
struct SwapchainDesc {
    void* native_layer = nullptr;  // a CAMetalLayer*, or an HWND on Windows, which can have only one swapchain at a time
    // SDR: bgra8_srgb, bgra8_unorm or rgb10a2_unorm, which show sRGB, or rgba16_float, which is linear with 1 as white.
    // HDR: rgba16_float, linear with 1 as SDR white and more above it, or rgb10a2_unorm, which holds HDR10 (PQ, BT.2020).
    Format format = Format::bgra8_srgb;
    std::uint32_t width = 0, height = 0;  // in pixels
    // On: acquire() waits for the display, so frames start at even intervals. Off: as fast as possible, may tear.
    bool vsync = true;
    bool hdr = false;
    std::uint32_t max_fps = 0;  // with vsync; 0 is the display's own rate. The display rounds it to a rate it can keep.
    // With vsync, how early an image is offered before the display is to show it. 1: a picture that is begun with the image is
    // shown at the third refresh after that if the GPU has finished it two refreshes after that, and else later. With max_fps
    // the two refreshes are those a picture stays, where that is more, and it is shown one refresh after them. 2: the image is
    // offered one frame of max_fps earlier (one refresh, two at half the rate), so the picture has that much longer and is
    // shown that much later. For pictures that are else done sometimes before that time and sometimes after it. 1 and 2 are
    // the only values: any other is an error. On D3D12 it is how many pictures may wait for the display.
    std::uint32_t frame_latency = 1;
};
// What became of a presented image. Times are in seconds since the swapchain was created.
struct PresentTiming {
    std::uint64_t frame = 0;  // what present() returned
    double acquired = 0;
    std::optional<double> shown;  // empty if it was dropped, and always on displays that do not tell (virtual ones). On D3D12 also if
                                  // the next picture was shown before anyone asked
    // When the GPU was done with all that was submitted up to present(), on the same clock as `acquired` and `shown`; empty if
    // that is not known.
    std::optional<double> finished;
};

// Records commands for one queue. Not thread-safe; use one list per thread. Recording never fails at the call: errors
// are collected and returned by Device::submit, which then executes nothing.
class CommandList {
public:
    explicit CommandList(std::unique_ptr<detail::CommandState> state);
    CommandList(CommandList&&) noexcept;
    CommandList& operator=(CommandList&&) noexcept;
    ~CommandList();  // dropping an unsubmitted list is allowed

    const Errors& errors() const;

    // A named GPU timer and debug group. Passes may nest and may contain several renderings.
    void begin_pass(std::string_view name);
    void end_pass();
    class PassScope {
    public:
        PassScope(CommandList& list, std::string_view name) : list_(list) { list_.begin_pass(name); }
        PassScope(const PassScope&) = delete;
        PassScope& operator=(const PassScope&) = delete;
        ~PassScope() { list_.end_pass(); }

    private:
        CommandList& list_;
    };
    [[nodiscard]] PassScope pass(std::string_view name) { return PassScope(*this, name); }

    // Commands are otherwise free to overlap and reorder. `before` lists what earlier commands did, `after` what later
    // ones do. Consecutive barriers are merged. Not allowed inside a rendering.
    void barrier(Use before, Use after);  // buffers and acceleration structures
    void barrier(TextureHandle texture, Use before, Use after, std::uint32_t first_mip = 0,
                 std::uint32_t mip_count = kAllMips);
    // Starts using a placed texture whose memory other resources used as `previous`, which cannot be depth_target. Its contents
    // are undefined.
    void activate(TextureHandle texture, Use previous, Use after);

    // Binding a pipeline clears all slots. Every slot the program declares must be bound before a draw or dispatch.
    void bind_pipeline(PipelineHandle pipeline);
    void bind_block(std::uint32_t slot, std::span<const std::byte> data);  // copied
    template <class T>
        requires std::is_trivially_copyable_v<T>
    void bind_block(std::uint32_t slot, const T& data) {
        bind_block(slot, std::as_bytes(std::span(&data, 1)));
    }
    // For a buffer, or for a block of numbers alone whose bytes HLSL would lay out as C++ does; D3D12 refuses other blocks.
    void bind_buffer(std::uint32_t slot, BufferHandle buffer, std::uint64_t offset = 0);
    void bind_acceleration_structure(std::uint32_t slot, AccelHandle tlas);

    void dispatch(std::uint32_t groups_x, std::uint32_t groups_y = 1, std::uint32_t groups_z = 1);
    void dispatch_indirect(BufferHandle args, std::uint64_t offset = 0);  // DispatchArgs

    void begin_rendering(const RenderingDesc& desc);  // sets a full viewport and scissor
    void end_rendering();
    void set_viewport(const Viewport& viewport);
    void set_scissor(const Rect& rect);
    void set_vertex_buffer(BufferHandle buffer, std::uint64_t offset = 0);
    void set_index_buffer(BufferHandle buffer, std::uint64_t offset = 0, IndexType type = IndexType::u32);
    void draw(const DrawArgs& args);
    void draw_indexed(const DrawIndexedArgs& args);
    void draw_mesh(std::uint32_t groups_x, std::uint32_t groups_y = 1, std::uint32_t groups_z = 1);
    void draw_indirect(BufferHandle args, std::uint64_t offset = 0, std::uint32_t count = 1);
    void draw_indexed_indirect(BufferHandle args, std::uint64_t offset = 0, std::uint32_t count = 1);
    void draw_mesh_indirect(BufferHandle args, std::uint64_t offset = 0);  // DispatchArgs

    void copy_buffer(BufferHandle from, std::uint64_t from_offset, BufferHandle to, std::uint64_t to_offset,
                     std::uint64_t size);
    void fill_buffer(BufferHandle buffer, std::uint64_t offset, std::uint64_t size, std::uint8_t value);
    void update_buffer(BufferHandle to, std::uint64_t offset, std::span<const std::byte> data);  // copied now
    // Whole mip of one layer or depth slice; row_count() rows of row_bytes(), tightly packed: a backend that wants rows aligned, as
    // D3D12 does, spreads them itself.
    void upload_texture(TextureHandle to, std::uint32_t mip, std::uint32_t slice, std::span<const std::byte> data);
    void copy_texture(TextureHandle from, TextureHandle to);  // same size and format, all mips and layers
    // Whole mip of one layer or depth slice; row_count() rows, copy_row_pitch() apart, so there is padding between them. `offset`
    // is a multiple of kCopyOffsetAlignment.
    void copy_texture_to_buffer(TextureHandle from, std::uint32_t mip, std::uint32_t slice, BufferHandle to,
                                std::uint64_t offset);

    // Builds and refits need barriers like any write: accel_input -> build -> accel_write -> accel_read.
    void build_blas(AccelHandle blas);
    void refit_blas(AccelHandle blas);  // after its vertex positions changed
    void build_tlas(AccelHandle tlas, std::span<const TlasInstance> instances);
    void refit_tlas(AccelHandle tlas, std::span<const TlasInstance> instances);  // same count and BLASes, new transforms
    void query_compacted_size(AccelHandle blas);
    void compact_blas(AccelHandle from, AccelHandle to);  // `to` comes from Device::create_compacted_blas

    // At most kMaxUpscalesInFlight uses of one upscaler may be recorded or running; wait for older frames first.
    void upscale(UpscalerHandle upscaler, const UpscaleInputs& inputs);

private:
    friend class Device;
    std::unique_ptr<detail::CommandState> state_;
};

// Thread-safe, except that a swapchain belongs to one thread. Waits for the GPU on destruction.
class Device {
public:
    static Result<Device> create(const DeviceDesc& desc = {});
    Device(Device&&) noexcept;
    Device& operator=(Device&&) noexcept;
    ~Device();

    const std::string& name() const;
    bool has(Capability capability) const;
    std::optional<std::string> why_not(Capability capability) const;  // for people to read; none if the device has it
    std::vector<Capability> capabilities() const;
    const Limits& limits() const;
    MemoryReport memory();
    const std::string& gpu_type() const;  // as Apple's compilers name it, such as "applegpu_g16g"; empty with D3D12

    Result<Owned<BufferHandle>> create_buffer(const BufferDesc& desc);
    Result<std::span<std::byte>> map(BufferHandle buffer);  // upload and readback memory; valid while it lives
    Result<Owned<HeapHandle>> create_heap(const HeapDesc& desc);
    Result<Footprint> footprint(const TextureDesc& desc);
    Result<Owned<TextureHandle>> create_texture(const TextureDesc& desc);
    Result<Owned<TextureHandle>> create_placed_texture(const TextureDesc& desc, HeapHandle heap, std::uint64_t offset);
    Result<Owned<SamplerHandle>> create_sampler(const SamplerDesc& desc);
    Result<Owned<UpscalerHandle>> create_upscaler(const UpscalerDesc& desc);

    // Pipeline creation is slow unless DeviceDesc::ready has it; call it from a job.
    Result<Owned<PipelineHandle>> create_graphics_pipeline(const ShaderProgram& program, const GraphicsPipelineDesc& desc);
    Result<Owned<PipelineHandle>> create_compute_pipeline(const ShaderProgram& program, const ComputePipelineDesc& desc);
    PipelineReport pipelines() const;
    // Descriptions of all that a device with DeviceDesc::record_into made, from which Apple's metal-tt compiles for any GPU. It
    // wants the file to be named *.mtl4-json.
    Result<void> write_pipeline_script(const std::filesystem::path& file);

    Result<Owned<AccelHandle>> create_blas(const BlasDesc& desc);
    Result<Owned<AccelHandle>> create_tlas(const TlasDesc& desc);
    // After query_compacted_size finished on the GPU, and until the next build is submitted.
    Result<std::uint64_t> compacted_size(AccelHandle blas);
    Result<Owned<AccelHandle>> create_compacted_blas(AccelHandle blas);

    // `stride`: bytes of one element of the StructuredBuffer that a shader sees there. It is needed where the shader reaches it through
    // a DescriptorHandle, as D3D12 has it in the view; for a resource field of a block it is known from the shader. 0: as
    // BufferDesc::element_size, which it must equal if both are given. `offset` is a multiple of it.
    Result<Descriptor> buffer_descriptor(BufferHandle buffer, std::uint64_t offset = 0, std::uint32_t stride = 0);
    Result<Descriptor> texture_descriptor(TextureHandle texture, std::uint32_t first_mip = 0,
                                          std::uint32_t mip_count = kAllMips);
    Result<Descriptor> storage_descriptor(TextureHandle texture, std::uint32_t mip = 0);  // RWTexture, WTexture
    Result<Descriptor> sampler_descriptor(SamplerHandle sampler);
    Result<Descriptor> tlas_descriptor(AccelHandle tlas);
    Result<Descriptor> intersection_table(PipelineHandle pipeline);

    // Everything starts resident. An evicted resource gives its memory back to the system's discretion and must not be
    // used, directly or through a descriptor, until it is resident again. Direct use is a reported error.
    Result<void> set_resident(BufferHandle buffer, bool resident);
    Result<void> set_resident(TextureHandle texture, bool resident);

    Result<CommandList> begin_commands(QueueType queue = QueueType::graphics, std::string_view label = {});
    // Runs after everything submitted earlier to the same queue has started, and after `waits` have finished.
    Result<Submission> submit(CommandList list, std::span<const Submission> waits = {});
    bool finished(Submission submission) const;  // or the device is lost: there is nothing to wait for
    // Why the device is lost, if it is: the first error that the GPU reported, or that a wait saw the GPU finish nothing for ten
    // seconds, which ends every wait, however long it may take; and which work was in flight then. From then on begin_commands,
    // submit, wait, acquire and present fail at once with ErrorCode::device_lost, also for work that was finished, as nothing
    // made since can be trusted. Only a new device helps.
    std::optional<std::string> lost() const;
    Result<void> wait(Submission submission, std::chrono::milliseconds timeout = std::chrono::seconds(10));
    Result<void> wait_idle(std::chrono::milliseconds timeout = std::chrono::seconds(10));
    // Passes of a finished submission, in begin order. Kept for the last 64 submissions of each queue.
    Result<std::vector<PassTiming>> timings(Submission submission);
    // Milliseconds on the GPU for all of a finished submission, beyond the end of those before it on the same queue. Comes
    // from Metal's report on the list, or on D3D12 from the times at its two ends, and not from the passes, so it can judge
    // them. Kept as long.
    Result<double> gpu_time(Submission submission);

    // For a host that uses the same GPU beside us, such as a game engine whose plug-in we are. Objects of Metal or D3D12, not
    // retained.
    Result<void*> native_texture(TextureHandle texture);  // id<MTLTexture>, ID3D12Resource*
    void* native_event(QueueType queue) const;  // id<MTLSharedEvent>, ID3D12Fence*; reaches Submission::value when that is finished
    // What is submitted to the queue from now on starts when the host's event or fence, of the same type, has reached the value.
    void wait_for_native(QueueType queue, void* event, std::uint64_t value);

    // Swapchains are to be created, configured and used on the thread that runs the window's events.
    Result<Owned<SwapchainHandle>> create_swapchain(const SwapchainDesc& desc);
    // Changes anything but the layer, for instance when the window was resized. Not while an image waits for present, unless
    // only max_fps differs: that takes nothing but the rate, and no picture is lost.
    Result<void> configure_swapchain(SwapchainHandle swapchain, const SwapchainDesc& desc);
    // The next back buffer: attachment usage, starts in Use::none, must reach Use::present. Valid until present. An image
    // that no submitted list has used, because the frame failed, is returned again. If the window is hidden, or the GPU
    // is far behind, this fails after a tenth of a second with a retryable error, the only one: skip the frame.
    Result<TextureHandle> acquire(SwapchainHandle swapchain);
    Result<std::uint64_t> present(SwapchainHandle swapchain);  // returns the number of the frame, from 1
    // Presents whose outcome became known since the last call, in order; at most the latest 256.
    Result<std::vector<PresentTiming>> present_timings(SwapchainHandle swapchain);

private:
    explicit Device(std::shared_ptr<detail::DeviceState> state);
    std::shared_ptr<detail::DeviceState> state_;
};

// Puts what metal-tt compiled for one type of GPU into `folder` for DeviceDesc::ready, packed and with checksums.
Result<void> pack_pipelines(const std::filesystem::path& compiled, std::string_view gpu_type, const std::filesystem::path& folder);

}  // namespace aether::rhi
