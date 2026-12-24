#pragma once

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "aether/core/error.h"

namespace aether::rhi {

// A generation-checked reference. Using one after its object was destroyed is a reported error.
template <class Tag>
struct Handle {
    std::uint32_t index = 0;
    std::uint32_t generation = 0;  // 0 is never issued

    explicit operator bool() const { return generation != 0; }
    friend auto operator<=>(Handle, Handle) = default;
};
using BufferHandle = Handle<struct BufferTag>;
using TextureHandle = Handle<struct TextureTag>;
using SamplerHandle = Handle<struct SamplerTag>;
using HeapHandle = Handle<struct HeapTag>;
using PipelineHandle = Handle<struct PipelineTag>;
using AccelHandle = Handle<struct AccelTag>;
using UpscalerHandle = Handle<struct UpscalerTag>;
using SwapchainHandle = Handle<struct SwapchainTag>;

// What a shader stores to reach a resource: 8 bytes, the layout of a resource field or a Slang DescriptorHandle<T>.
// It is not checked once written to memory, so keep the resource alive while shaders can read the descriptor.
struct Descriptor {
    std::uint64_t value = 0;
    friend bool operator==(Descriptor, Descriptor) = default;
};

enum class Capability : std::uint8_t {
    ray_query,               // acceleration structures, opaque inline rays in compute
    intersection_functions,  // alpha test inside traversal, see ComputePipelineDesc::intersection
    mesh_shaders,
    compute_queue,
    temporal_upscaler,
    bc_textures,  // the bc* formats
    count,
};
std::string_view to_string(Capability capability);

struct Limits {
    std::uint64_t max_buffer_size = 0;
    std::uint32_t max_texture_size_2d = 0;
    std::uint32_t max_threads_per_group = 0;
};

enum class Format : std::uint8_t {
    undefined,
    r8_unorm, rg8_unorm, rgba8_unorm, rgba8_srgb, bgra8_unorm, bgra8_srgb, rgb10a2_unorm, rg11b10_float,
    r16_float, rg16_float, rgba16_float, r32_float, rg32_float, rgba32_float,
    r8_uint, r16_uint, r32_uint, rg32_uint, rgba32_uint,
    d32_float,
    // Blocks of 4x4 texels; need Capability::bc_textures. Sampled only, and the largest mip is a multiple of 4 each way (a
    // D3D12 rule). bc1 has 1-bit alpha, bc3 has 8-bit alpha, bc4 is R, bc5 is RG, bc6h is RGB half float.
    bc1_unorm, bc1_srgb, bc3_unorm, bc3_srgb, bc4_unorm, bc5_unorm, bc6h_ufloat, bc6h_float, bc7_unorm, bc7_srgb,
    count,
};
std::string_view to_string(Format format);
std::uint32_t bytes_per_pixel(Format format);  // 0 for block formats
inline bool is_depth(Format format) { return format == Format::d32_float; }
inline bool is_integer(Format format) { return format >= Format::r8_uint && format <= Format::rgba32_uint; }
inline bool is_block(Format format) { return format >= Format::bc1_unorm && format <= Format::bc7_srgb; }
// Memory layout of a mip for all formats: `row_count` rows of `row_bytes`, where a row is one of blocks for block
// formats. Mips smaller than a block still take a whole one.
std::uint32_t row_bytes(Format format, std::uint32_t width);
std::uint32_t row_count(Format format, std::uint32_t height);

// Reported by Device::memory(). Give resources the category of the system that owns them.
enum class MemoryCategory : std::uint8_t {
    general, geometry, texture, render_target, acceleration_structure, radiance, transient, staging, count,
};
std::string_view to_string(MemoryCategory category);

enum class MemoryType : std::uint8_t {
    gpu,       // not mapped
    upload,    // mapped, written by the CPU and read by the GPU, which must not write it
    readback,  // mapped, written by copy commands and read by the CPU; nothing else can use it (a D3D12 rule)
};

inline constexpr std::uint32_t kMaxElementSize = 2048;  // of a structured buffer (a D3D12 rule)

struct BufferDesc {
    std::uint64_t size = 0;
    MemoryType memory = MemoryType::gpu;
    MemoryCategory category = MemoryCategory::general;
    std::uint32_t element_size = 0;  // of what shaders see in it, if it is always the same: Device::buffer_descriptor checks it
    std::string label{};
};

enum class TextureKind : std::uint8_t { d2, d2_array, cube, d3 };

enum class TextureUsage : std::uint8_t {
    sampled = 1,
    storage = 2,
    attachment = 4,       // color or depth target
    storage_atomic = 8,   // r32_uint only
};
constexpr TextureUsage operator|(TextureUsage a, TextureUsage b) {
    return static_cast<TextureUsage>(static_cast<unsigned>(a) | static_cast<unsigned>(b));
}
constexpr bool has(TextureUsage set, TextureUsage bit) {
    return (static_cast<unsigned>(set) & static_cast<unsigned>(bit)) != 0;
}

struct TextureDesc {
    TextureKind kind = TextureKind::d2;
    Format format = Format::undefined;
    std::uint32_t width = 1;
    std::uint32_t height = 1;
    std::uint32_t depth_or_layers = 1;  // 6 for a cube
    std::uint32_t mips = 1;
    TextureUsage usage = TextureUsage::sampled;
    MemoryCategory category = MemoryCategory::texture;
    std::string label{};
};

// Placed textures share a heap and may overlap. The render graph decides offsets; see CommandList::activate.
struct HeapDesc {
    std::uint64_t size = 0;
    MemoryCategory category = MemoryCategory::transient;
    std::string label{};
};
struct Footprint {
    std::uint64_t size = 0;
    std::uint64_t alignment = 0;
};

enum class Filter : std::uint8_t { nearest, linear };
enum class AddressMode : std::uint8_t { repeat, mirror, clamp };
struct AddressModes {  // what lies outside of a texture, to the sides and up and down. The depth of a volume is as v.
    AddressMode u = AddressMode::repeat, v = AddressMode::repeat;
    constexpr AddressModes() = default;
    constexpr AddressModes(AddressMode both) : u(both), v(both) {}  // so `.address = AddressMode::clamp` sets both
    constexpr AddressModes(AddressMode sides, AddressMode up_down) : u(sides), v(up_down) {}
    friend constexpr bool operator==(const AddressModes&, const AddressModes&) = default;
};
enum class CompareOp : std::uint8_t { never, less, equal, less_equal, greater, not_equal, greater_equal, always };

struct SamplerDesc {
    Filter min_mag = Filter::linear;
    Filter mip = Filter::linear;
    AddressModes address{};
    std::uint32_t max_anisotropy = 1;
    CompareOp compare = CompareOp::never;  // anything else makes a comparison sampler
    std::string label{};
};

// How a resource is used: pipeline stage, access and texture layout in one value. Read uses may be combined; a texture can
// only be in one write use, and in no other then. Reads come before all writes. The compute queue knows no vertex, fragment
// or target uses (a D3D12 rule).
enum class Use : std::uint32_t {
    none = 0,  // as `before`: contents may be discarded
    indirect_args = 1u << 0,
    vertex_input = 1u << 1,  // vertex and index buffers
    vertex_read = 1u << 2,   // shader reads in vertex, amplification and mesh stages
    fragment_read = 1u << 3,  // tracing, too
    compute_read = 1u << 4,
    copy_read = 1u << 5,
    depth_read = 1u << 6,
    accel_input = 1u << 7,  // geometry read by a bottom-level build
    accel_read = 1u << 8,   // traced in compute, or referenced by a top-level build
    present = 1u << 9,
    compute_write = 1u << 16,  // includes atomics, and reads: of textures only with one or four channels (a D3D12 rule)
    fragment_write = 1u << 17,
    color_target = 1u << 18,
    depth_target = 1u << 19,
    copy_write = 1u << 20,
    accel_write = 1u << 21,
};
constexpr Use operator|(Use a, Use b) {
    return static_cast<Use>(static_cast<std::uint32_t>(a) | static_cast<std::uint32_t>(b));
}
constexpr Use operator&(Use a, Use b) {
    return static_cast<Use>(static_cast<std::uint32_t>(a) & static_cast<std::uint32_t>(b));
}
constexpr bool any(Use use) { return use != Use::none; }
std::string to_string(Use use);

inline constexpr std::uint32_t kAllMips = ~0u;

struct Viewport {
    float x = 0, y = 0, width = 0, height = 0, min_depth = 0, max_depth = 1;
};
struct Rect {
    std::uint32_t x = 0, y = 0, width = 0, height = 0;
};

enum class LoadOp : std::uint8_t { load, clear, discard };
enum class StoreOp : std::uint8_t { store, discard };

struct ColorAttachment {
    TextureHandle texture;
    LoadOp load = LoadOp::clear;
    StoreOp store = StoreOp::store;
    std::array<float, 4> clear{};
    std::uint32_t mip = 0;
    std::uint32_t layer = 0;
};
struct DepthAttachment {
    TextureHandle texture{};  // empty: no depth
    LoadOp load = LoadOp::clear;
    StoreOp store = StoreOp::store;
    float clear = 0;  // reversed depth: 0 is far
    std::uint32_t mip = 0;
    std::uint32_t layer = 0;
    // The texture is in Use::depth_read, which shaders may share: only tested. Implied if this list brought it there.
    bool read_only = false;
};
struct RenderingDesc {
    std::vector<ColorAttachment> colors{};
    DepthAttachment depth{};
};

enum class IndexType : std::uint8_t { u16, u32 };

// Argument layouts of indirect commands. Identical on Metal, D3D12 and Vulkan. SV_VertexID is not: on Metal it contains first_vertex
// or vertex_offset, on D3D12 it does not, and SV_StartVertexLocation has to be added there.
struct DrawArgs {
    std::uint32_t vertex_count = 0, instance_count = 1, first_vertex = 0, first_instance = 0;
};
struct DrawIndexedArgs {
    std::uint32_t index_count = 0, instance_count = 1, first_index = 0;
    std::int32_t vertex_offset = 0;
    std::uint32_t first_instance = 0;
};
struct DispatchArgs {
    std::uint32_t x = 1, y = 1, z = 1;
};

// Acceleration structures. A bottom-level structure holds triangles or boxes, not both (a D3D12 rule).
struct TriangleGeometry {
    BufferHandle vertices;  // float3 positions
    std::uint64_t vertex_offset = 0;
    std::uint32_t vertex_stride = 12;
    std::uint32_t vertex_count = 0;
    BufferHandle indices{};  // empty: three vertices per triangle
    std::uint64_t index_offset = 0;
    IndexType index_type = IndexType::u32;
    std::uint32_t triangle_count = 0;
    bool opaque = true;
};
struct BoxGeometry {
    BufferHandle boxes;  // min and max as six floats; offset and stride are multiples of 8 (a D3D12 rule)
    std::uint64_t offset = 0;
    std::uint32_t stride = 24;
    std::uint32_t count = 0;
    bool opaque = false;
};
struct BlasDesc {
    std::vector<TriangleGeometry> triangles{};
    std::vector<BoxGeometry> boxes{};
    bool allow_refit = false;
    bool fast_build = false;
    std::string label{};
};
struct TlasDesc {
    std::uint32_t max_instances = 0;
    bool allow_refit = false;
    std::string label{};
};
struct TlasInstance {
    std::array<float, 12> transform{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};  // object to world, 3 rows of 4
    AccelHandle blas;
    std::uint32_t id = 0;  // 24 bits; CommittedInstanceID in shaders
    std::uint8_t mask = 0xFF;
};

struct UpscalerDesc {
    Format color = Format::rgba16_float;
    Format depth = Format::d32_float;
    Format motion = Format::rg16_float;
    Format output = Format::rgba16_float;
    std::uint32_t input_width = 0, input_height = 0;
    std::uint32_t output_width = 0, output_height = 0;
    bool auto_exposure = false;
    std::string label{};
};
// MetalFX reuses internal memory while the GPU still reads it when more than 40 to 48 uses are queued (measured with
// shader validation, macOS 26.6.1; not documented). Far above any sensible frame latency.
inline constexpr int kMaxUpscalesInFlight = 8;
struct UpscaleInputs {
    TextureHandle color, depth, motion;  // in Use::compute_read
    TextureHandle output;                // in Use::compute_write
    TextureHandle exposure{};            // optional 1x1 r16_float, in Use::compute_read
    std::array<float, 2> jitter{};       // sample offset from the pixel centre, in input pixels, +y down
    std::array<float, 2> motion_scale{1, 1};  // motion * scale = offset to the previous position, in input pixels
    bool reversed_depth = true;
    bool reset = false;  // drop history
};

enum class QueueType : std::uint8_t { graphics, compute };

// A point on a queue's timeline.
struct Submission {
    QueueType queue = QueueType::graphics;
    std::uint64_t value = 0;
};

struct PassTiming {
    std::string name;
    std::uint32_t depth = 0;  // nesting level
    // False: no commands, no timestamps were free, or what Metal reported cannot be right, as for a pass that was over
    // before an older submission. The duration is then 0.
    bool measured = false;
    double start_ms = 0;     // from the start of the submission
    double duration_ms = 0;  // from the end of what ran before it, so passes one after the other add up
};

struct MemoryUse {
    std::uint64_t bytes = 0;
    std::uint64_t count = 0;
};
struct MemoryReport {
    std::array<MemoryUse, static_cast<std::size_t>(MemoryCategory::count)> categories{};
    std::uint64_t total = 0;             // sum of the categories
    std::uint64_t resident = 0;          // part of the total that is not evicted
    std::uint64_t driver_allocated = 0;  // as the driver counts it, for this process
    std::uint64_t budget = 0;            // above this the system may start paging
    std::uint64_t awaiting_release = 0;  // destroyed, but possibly still in use by the GPU; included in total

    const MemoryUse& operator[](MemoryCategory c) const { return categories[static_cast<std::size_t>(c)]; }
};

// How a texture lies in a buffer that it is copied to, on every backend: rows of row_bytes(), each begun at a multiple of 256 bytes,
// and the first at a multiple of 512 (D3D12 rules). copy_row_pitch() is from one row to the next.
constexpr std::uint32_t kCopyRowAlignment = 256;
constexpr std::uint32_t kCopyOffsetAlignment = 512;
std::uint32_t copy_row_pitch(Format format, std::uint32_t width);

}  // namespace aether::rhi
