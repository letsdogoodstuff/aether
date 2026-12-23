#pragma once

#include <array>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include "aether/core/error.h"

namespace aether::rhi {

enum class ShaderStage : std::uint8_t { compute, vertex, fragment, amplification, mesh, count };
std::string_view to_string(ShaderStage stage);

enum class ShaderFormat : std::uint8_t { msl, metallib };
std::string_view to_string(ShaderFormat format);

// Global shader parameters are bound by slot, in declaration order. Textures and samplers must live inside a block.
enum class BindingKind : std::uint8_t { block, buffer, acceleration_structure, count };
std::string_view to_string(BindingKind kind);

struct ShaderField {
    std::string name;
    std::string type;  // "data", "texture", "sampler", "buffer", "acceleration_structure", "pointer", "descriptor"
    std::uint32_t offset = 0;
    std::uint32_t size = 0;
};
struct ShaderBinding {
    std::string name;
    BindingKind kind = BindingKind::block;
    std::uint32_t native_index = 0;
    std::uint32_t size = 0;             // block: bytes. buffer: element stride, 0 if unknown
    std::vector<ShaderField> fields{};  // block only
};
struct ShaderEntryPoint {
    std::string name;
    ShaderStage stage = ShaderStage::compute;
    std::array<std::uint32_t, 3> group_size{1, 1, 1};
};

// Compiled code with its reflection. Produced by engine/shader, which the shipped Player only uses to load it.
struct ShaderProgram {
    std::string name;
    ShaderFormat format = ShaderFormat::msl;
    std::string code;
    std::vector<ShaderEntryPoint> entry_points{};
    std::vector<ShaderBinding> bindings{};

    const ShaderEntryPoint* entry_point(std::string_view entry_name) const;
    const ShaderBinding* binding(std::string_view binding_name) const;
};

// Compares a C++ struct with the block a shader declares. Every reflected field must be listed.
struct HostField {
    std::string_view name;
    std::size_t offset = 0;
    std::size_t size = 0;
};
Result<void> check_block(const ShaderBinding& binding, std::size_t host_size, std::initializer_list<HostField> fields);

}  // namespace aether::rhi

// AETHER_HOST_FIELD(DrawParams, tint) describes one member for check_block.
#define AETHER_HOST_FIELD(Type, member) \
    ::aether::rhi::HostField { #member, offsetof(Type, member), sizeof(Type::member) }
