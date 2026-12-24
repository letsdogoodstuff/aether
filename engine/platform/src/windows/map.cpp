#include "../map.h"

#include "win.h"

namespace aether::platform {

void* map_pages(std::size_t bytes) noexcept { return ::VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); }
void unmap_pages(void* memory, std::size_t) noexcept { ::VirtualFree(memory, 0, MEM_RELEASE); }

}  // namespace aether::platform
