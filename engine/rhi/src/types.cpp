#include <algorithm>
#include <format>
#include <map>
#include <optional>

#include "aether/rhi/shader.h"
#include "aether/rhi/types.h"

namespace aether::rhi {
namespace {

struct FormatInfo {
    std::string_view name;
    std::uint32_t bytes;  // of a texel, or of a 4x4 block
};
constexpr std::array<FormatInfo, static_cast<std::size_t>(Format::count)> kFormats{{
    {"undefined", 0},
    {"r8_unorm", 1}, {"rg8_unorm", 2}, {"rgba8_unorm", 4}, {"rgba8_srgb", 4}, {"bgra8_unorm", 4}, {"bgra8_srgb", 4},
    {"rgb10a2_unorm", 4}, {"rg11b10_float", 4},
    {"r16_float", 2}, {"rg16_float", 4}, {"rgba16_float", 8}, {"r32_float", 4}, {"rg32_float", 8}, {"rgba32_float", 16},
    {"r8_uint", 1}, {"r16_uint", 2}, {"r32_uint", 4}, {"rg32_uint", 8}, {"rgba32_uint", 16},
    {"d32_float", 4},
    {"bc1_unorm", 8}, {"bc1_srgb", 8}, {"bc3_unorm", 16}, {"bc3_srgb", 16}, {"bc4_unorm", 8}, {"bc5_unorm", 16},
    {"bc6h_ufloat", 16}, {"bc6h_float", 16}, {"bc7_unorm", 16}, {"bc7_srgb", 16},
}};

template <std::size_t N>
std::string_view pick(const std::array<std::string_view, N>& names, std::size_t index) {
    return index < N ? names[index] : "invalid";
}

}  // namespace

std::string_view to_string(Capability capability) {
    static constexpr std::array<std::string_view, 6> names{"ray_query", "intersection_functions", "mesh_shaders",
                                                           "compute_queue", "temporal_upscaler", "bc_textures"};
    return pick(names, static_cast<std::size_t>(capability));
}

std::string_view to_string(Format format) {
    const auto i = static_cast<std::size_t>(format);
    return i < kFormats.size() ? kFormats[i].name : "invalid";
}

std::uint32_t bytes_per_pixel(Format format) {
    const auto i = static_cast<std::size_t>(format);
    return i < kFormats.size() && !is_block(format) ? kFormats[i].bytes : 0;
}

std::uint32_t row_bytes(Format format, std::uint32_t width) {
    const auto i = static_cast<std::size_t>(format);
    return i < kFormats.size() ? kFormats[i].bytes * (is_block(format) ? (width + 3) / 4 : width) : 0;
}

std::uint32_t row_count(Format format, std::uint32_t height) { return is_block(format) ? (height + 3) / 4 : height; }

std::string_view to_string(MemoryCategory category) {
    static constexpr std::array<std::string_view, 8> names{
        "general", "geometry", "texture", "render_target", "acceleration_structure", "radiance", "transient", "staging"};
    return pick(names, static_cast<std::size_t>(category));
}

std::string_view to_string(ShaderStage stage) {
    static constexpr std::array<std::string_view, 5> names{"compute", "vertex", "fragment", "amplification", "mesh"};
    return pick(names, static_cast<std::size_t>(stage));
}

std::string_view to_string(ShaderFormat format) {
    static constexpr std::array<std::string_view, 3> names{"msl", "metallib", "dxil"};
    return pick(names, static_cast<std::size_t>(format));
}

std::string_view to_string(NativeKind kind) {
    static constexpr std::array<std::string_view, 5> names{"numbers", "texture", "buffer", "acceleration_structure", "sampler"};
    return pick(names, static_cast<std::size_t>(kind));
}

std::string_view to_string(BindingKind kind) {
    static constexpr std::array<std::string_view, 3> names{"block", "buffer", "acceleration_structure"};
    return pick(names, static_cast<std::size_t>(kind));
}

std::string to_string(Use use) {
    static constexpr std::array<std::pair<Use, std::string_view>, 16> names{{
        {Use::indirect_args, "indirect_args"}, {Use::vertex_input, "vertex_input"}, {Use::vertex_read, "vertex_read"},
        {Use::fragment_read, "fragment_read"}, {Use::compute_read, "compute_read"}, {Use::copy_read, "copy_read"},
        {Use::depth_read, "depth_read"}, {Use::accel_input, "accel_input"}, {Use::accel_read, "accel_read"},
        {Use::present, "present"}, {Use::compute_write, "compute_write"}, {Use::fragment_write, "fragment_write"},
        {Use::color_target, "color_target"}, {Use::depth_target, "depth_target"}, {Use::copy_write, "copy_write"},
        {Use::accel_write, "accel_write"},
    }};
    std::string out;
    for (const auto& [bit, name] : names) {
        if (!any(use & bit)) continue;
        if (!out.empty()) out += '|';
        out += name;
    }
    return out.empty() ? "none" : out;
}

std::uint32_t copy_row_pitch(Format format, std::uint32_t width) {
    return (row_bytes(format, width) + kCopyRowAlignment - 1) / kCopyRowAlignment * kCopyRowAlignment;
}

const ShaderEntryPoint* ShaderProgram::entry_point(std::string_view entry_name) const {
    const auto it = std::ranges::find(entry_points, entry_name, &ShaderEntryPoint::name);
    return it == entry_points.end() ? nullptr : &*it;
}

const ShaderBinding* ShaderProgram::binding(std::string_view binding_name) const {
    const auto it = std::ranges::find(bindings, binding_name, &ShaderBinding::name);
    return it == bindings.end() ? nullptr : &*it;
}

namespace {

// The first number that one side has and the other has not, or nullopt. A 64-bit value may be two of 32 bits on one side.
std::optional<std::string> difference(std::span<const Scalars> shader, std::span<const Scalars> host) {
    const auto starts = [](std::span<const Scalars> list) {
        std::map<std::uint32_t, std::uint32_t> out;  // offset and size
        for (const Scalars& s : list)
            for (std::uint32_t i = 0; i < s.count; ++i) {
                const std::uint32_t at = s.offset + i * s.size;
                if (s.size == 8) out.insert({{at, 4}, {at + 4, 4}});
                else out.emplace(at, s.size);
            }
        return out;
    };
    const auto a = starts(shader), b = starts(host);
    for (const auto& [at, size] : a) {
        const auto found = b.find(at);
        if (found == b.end()) return std::format("the shader has a value of {} bytes at {}, C++ has none there", size, at);
        if (found->second != size) return std::format("at {} the shader has a value of {} bytes, C++ one of {}", at, size, found->second);
    }
    // Padding at the end does no harm. Elsewhere it could be a member at the wrong place, as after a float3.
    const std::uint32_t end = a.empty() ? 0 : a.rbegin()->first;
    for (const auto& [at, size] : b)
        if (at < end && !a.contains(at)) return std::format("C++ has a value of {} bytes at {}, the shader has none there (declare padding on both sides)", size, at);
    return std::nullopt;
}

}  // namespace

Result<void> check_block(const ShaderBinding& binding, std::size_t host_size, std::initializer_list<HostField> fields) {
    Errors errors;
    const auto report = [&](std::string message, std::string_view field) {
        add_error(errors, {.code = ErrorCode::invalid_value, .message = std::move(message),
                           .path = join_path(binding.name, field)});
    };
    if (binding.kind != BindingKind::block) report("not a parameter block", "");
    for (const ShaderField& field : binding.fields) {
        const auto* host = std::ranges::find(fields, field.name, &HostField::name);
        if (host == fields.end()) {
            report("shader field has no C++ member", field.name);
        } else if (host->offset != field.offset || host->size != field.size) {
            report(std::format("C++ offset {} size {}, shader offset {} size {}", host->offset, host->size, field.offset,
                               field.size), field.name);
        } else if (field.layout.size() > 1 || (!field.layout.empty() && field.layout[0].count > 1)) {
            if (host->layout.empty()) report("the C++ type cannot be compared with what is in the shader's: use an aggregate", field.name);
            else if (auto problem = difference(field.layout, host->layout)) report(std::move(*problem), field.name);
        }
    }
    for (const HostField& host : fields)
        if (std::ranges::find(binding.fields, host.name, &ShaderField::name) == binding.fields.end())
            report("C++ member is not in the shader block", host.name);
    if (host_size != binding.size) {
        std::string message = std::format("the C++ struct has {} bytes, the shader block {}", host_size, binding.size);
        if (errors.empty() && !binding.fields.empty()) {  // then only its end can be wrong
            const ShaderField& last = *std::ranges::max_element(binding.fields, {}, &ShaderField::offset);
            message += std::format("; every field matches, and the last, '{}', ends at {}, so C++ {} {} bytes of padding there", last.name, last.offset + last.size,
                                   host_size < binding.size ? "needs" : "has", host_size < binding.size ? binding.size - host_size : host_size - binding.size);
            if (host_size > binding.size) message += " too many";
        }
        add_error(errors, {.code = ErrorCode::invalid_value, .message = std::move(message), .path = binding.name});
    }
    if (!errors.empty()) return fail(std::move(errors));
    return {};
}

}  // namespace aether::rhi
