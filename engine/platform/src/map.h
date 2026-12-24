#pragma once

#include <cstddef>

namespace aether::platform {

// Empty pages straight from the system, null if it has none.
void* map_pages(std::size_t bytes) noexcept;
void unmap_pages(void* memory, std::size_t bytes) noexcept;

}  // namespace aether::platform
