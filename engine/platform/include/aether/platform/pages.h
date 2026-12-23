#pragma once

// Memory for large buffers: pixels, mips, file contents, geometry. macOS keeps large blocks that are
// freed to malloc and counts them against the process; blocks of kPageThreshold bytes and more are
// therefore mapped on their own and unmapped when freed. Smaller ones come from the heap.

#include <cstddef>
#include <string>
#include <vector>

namespace aether::platform {

inline constexpr std::size_t kPageThreshold = std::size_t{1} << 20;

// `bytes` must be the same in both calls. Throws std::bad_alloc.
[[nodiscard]] void* page_allocate(std::size_t bytes);
void page_free(void* memory, std::size_t bytes) noexcept;

// The same with malloc's contract (the size is remembered, failure is null), for the allocation hooks
// of third-party code.
extern "C" {
void* aether_large_malloc(std::size_t bytes) noexcept;
void* aether_large_realloc(void* memory, std::size_t bytes) noexcept;
void aether_large_free(void* memory) noexcept;
}

template <class T>
struct PageAllocator {
    using value_type = T;
    PageAllocator() = default;
    template <class U>
    constexpr PageAllocator(const PageAllocator<U>&) noexcept {}
    [[nodiscard]] T* allocate(std::size_t n) {
        static_assert(alignof(T) <= alignof(std::max_align_t));
        return static_cast<T*>(page_allocate(n * sizeof(T)));
    }
    void deallocate(T* memory, std::size_t n) noexcept { page_free(memory, n * sizeof(T)); }
    friend bool operator==(const PageAllocator&, const PageAllocator&) noexcept { return true; }
};

template <class T>
using LargeVector = std::vector<T, PageAllocator<T>>;
using LargeString = std::basic_string<char, std::char_traits<char>, PageAllocator<char>>;

}  // namespace aether::platform
