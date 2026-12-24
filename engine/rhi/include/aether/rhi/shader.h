#pragma once

#include <array>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "aether/core/error.h"
#include "aether/rhi/host_layout.h"

namespace aether::rhi {

enum class ShaderStage : std::uint8_t { compute, vertex, fragment, amplification, mesh, count };
std::string_view to_string(ShaderStage stage);

enum class ShaderFormat : std::uint8_t { msl, metallib, dxil, count };
std::string_view to_string(ShaderFormat format);

// Global shader parameters are bound by slot, in declaration order. Textures and samplers must live inside a block.
enum class BindingKind : std::uint8_t { block, buffer, acceleration_structure, count };
std::string_view to_string(BindingKind kind);

// Where a part of a block lies for the native shader. Metal takes the block's bytes as they are, so there it is not needed. HLSL
// takes the resources out of them, and may place the numbers that are left differently.
enum class NativeKind : std::uint8_t { numbers, texture, buffer, acceleration_structure, sampler, count };
std::string_view to_string(NativeKind kind);
struct NativePart {
    NativeKind kind = NativeKind::numbers;
    bool writable = false;     // a view for unordered access
    std::uint32_t offset = 0;  // in the block
    std::uint32_t place = 0;   // numbers: offset in the constant buffer. Else the register, in the space of the binding.
    std::uint32_t size = 0;    // numbers: bytes. buffer: bytes of one element. Else 0.
    friend bool operator==(const NativePart&, const NativePart&) = default;
};

struct ShaderField {
    std::string name;
    std::string type;  // "data", "texture", "sampler", "buffer", "acceleration_structure", "pointer", "descriptor"
    std::uint32_t offset = 0;
    std::uint32_t size = 0;
    std::vector<Scalars> layout{};  // of everything in it, from the start of the field: rows of a matrix, members of a struct
    std::vector<NativePart> native{};  // dxil only: all of its numbers and resources, those in nested structs and arrays too
};
struct ShaderBinding {
    std::string name;
    BindingKind kind = BindingKind::block;
    std::uint32_t native_index = 0;
    std::uint32_t size = 0;             // block: bytes. buffer: element stride, 0 if unknown
    std::uint32_t native_space = 0;     // dxil only: the register space of native_index and of the fields' registers
    std::uint32_t native_size = 0;      // dxil only, block: bytes of its constant buffer, 0 if it has none
    bool writable = false;              // dxil only, buffer: for unordered access
    std::vector<ShaderField> fields{};  // block only
};
struct ShaderEntryPoint {
    std::string name;
    ShaderStage stage = ShaderStage::compute;
    std::array<std::uint32_t, 3> group_size{1, 1, 1};
    std::uint32_t code_offset = 0, code_size = 0;  // dxil only: its part of ShaderProgram::code, which then has one for each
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

// Compares a C++ struct with the block a shader declares. Every reflected field must be listed. Inside nested structs,
// matrices and arrays the place and size of every number is compared, padding members included, but not their names.
struct HostField {
    std::string_view name;
    std::size_t offset = 0;
    std::size_t size = 0;
    std::span<const Scalars> layout{};  // empty: a type that cannot be looked into, which only fits a single value
};
Result<void> check_block(const ShaderBinding& binding, std::size_t host_size, std::initializer_list<HostField> fields);

}  // namespace aether::rhi

// AETHER_HOST_FIELD(DrawParams, tint) describes one member for check_block.
#define AETHER_HOST_FIELD(Type, member) \
    ::aether::rhi::HostField { #member, offsetof(Type, member), sizeof(Type::member), ::aether::rhi::host_layout<decltype(Type::member)>() }
