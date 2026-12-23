#include "aether/platform/pages.h"

#include <sys/mman.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>

// Sanitizers only watch what comes from malloc.
#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define AETHER_PAGES_FROM_MALLOC 1
#endif
#endif

namespace aether::platform {
namespace {

bool mapped(std::size_t bytes) noexcept {
#ifdef AETHER_PAGES_FROM_MALLOC
    (void)bytes;
    return false;
#else
    return bytes >= kPageThreshold;
#endif
}

void* obtain(std::size_t bytes) noexcept {
    if (!mapped(bytes)) return std::malloc(std::max<std::size_t>(bytes, 1));
    void* memory = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    return memory == MAP_FAILED ? nullptr : memory;
}

void release(void* memory, std::size_t bytes) noexcept {
    if (!mapped(bytes)) std::free(memory);
    else ::munmap(memory, bytes);
}

// Keeps what follows it aligned for any type.
struct alignas(16) Header {
    std::size_t total;
};

}  // namespace

void* page_allocate(std::size_t bytes) {
    void* memory = obtain(bytes);
    if (!memory) throw std::bad_alloc();
    return memory;
}

void page_free(void* memory, std::size_t bytes) noexcept {
    if (memory) release(memory, bytes);
}

extern "C" {

void* aether_large_malloc(std::size_t bytes) noexcept {
    if (bytes > std::numeric_limits<std::size_t>::max() - sizeof(Header)) return nullptr;
    const std::size_t total = bytes + sizeof(Header);
    void* memory = obtain(total);
    if (!memory) return nullptr;
    return ::new (memory) Header{total} + 1;
}

void aether_large_free(void* memory) noexcept {
    if (!memory) return;
    Header* header = static_cast<Header*>(memory) - 1;
    release(header, header->total);
}

void* aether_large_realloc(void* memory, std::size_t bytes) noexcept {
    if (!memory) return aether_large_malloc(bytes);
    const std::size_t had = (static_cast<Header*>(memory) - 1)->total - sizeof(Header);
    void* grown = aether_large_malloc(bytes);
    if (!grown) return nullptr;
    std::memcpy(grown, memory, std::min(had, bytes));
    aether_large_free(memory);
    return grown;
}

}  // extern "C"

}  // namespace aether::platform
