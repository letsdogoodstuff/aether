#pragma once

#include <format>
#include <optional>

#include "aether/rhi/types.h"

namespace aether::rhi::detail {

// What is wrong with a view of a buffer that a shader is to read or write, on every backend. D3D12 is the strictest: elements are
// counted from the start of the buffer, and a wrong size of one shows the shader other numbers without any error.
inline std::optional<Error> check_buffer_view(const BufferDesc& desc, std::uint64_t offset, std::uint32_t stride) {
    const auto wrong = [](std::string path, std::string message, std::string hint = {}) { return Error{.code = ErrorCode::invalid_value, .message = std::move(message), .path = std::move(path), .hint = std::move(hint)}; };
    if (desc.memory == MemoryType::readback) return wrong("memory", std::format("shaders cannot use readback buffer '{}'", desc.label), "write to a buffer in GPU memory and copy it");
    if (offset >= desc.size || offset % 4 != 0) return wrong("offset", std::format("offset {} is unaligned or outside buffer '{}'", offset, desc.label));
    if (stride == 0) stride = desc.element_size;
    if (stride == 0) return std::nullopt;
    if (desc.element_size != 0 && stride != desc.element_size)
        return wrong("stride", std::format("buffer '{}' was declared with elements of {} bytes, and this view has {}", desc.label, desc.element_size, stride));
    if (stride % 4 != 0 || stride > kMaxElementSize) return wrong("stride", std::format("an element of {} bytes; a multiple of 4 up to {} is allowed", stride, kMaxElementSize));
    if (offset % stride != 0) return wrong("offset", std::format("offset {} into buffer '{}' is not a multiple of its element, {} bytes", offset, desc.label, stride));
    if (desc.size - offset < stride) return wrong("stride", std::format("buffer '{}' has no whole element of {} bytes after offset {}", desc.label, stride, offset));
    return std::nullopt;
}

}  // namespace aether::rhi::detail
