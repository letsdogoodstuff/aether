#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <vector>

namespace aether::rhi {

// Where the numbers of a value lie: `count` of `size` bytes each, one directly after the other.
struct Scalars {
    std::uint32_t offset = 0, size = 0, count = 1;
    friend bool operator==(const Scalars&, const Scalars&) = default;
};
// Neighbours become one entry, so that equal layouts give equal lists.
inline void add_scalars(std::vector<Scalars>& list, const Scalars& s) {
    if (s.count == 0) return;
    if (!list.empty() && list.back().size == s.size && list.back().offset + list.back().size * list.back().count == s.offset) list.back().count += s.count;
    else list.push_back(s);
}

namespace detail {

template <class T>
inline constexpr bool is_std_array = false;
template <class T, std::size_t N>
inline constexpr bool is_std_array<std::array<T, N>> = true;

// Looks into arrays and aggregates. False if a type does not show its members.
template <class T>
bool host_scalars(std::uint32_t offset, std::vector<Scalars>& out) {
    if constexpr (std::is_arithmetic_v<T> || std::is_enum_v<T> || std::is_pointer_v<T>) {
        add_scalars(out, {offset, sizeof(T), 1});
        return true;
    } else if constexpr (std::is_bounded_array_v<T> || is_std_array<T>) {
        using Element = std::remove_cvref_t<decltype(std::declval<T&>()[0])>;
        for (std::size_t i = 0; i < sizeof(T) / sizeof(Element); ++i)
            if (!host_scalars<Element>(offset + static_cast<std::uint32_t>(i * sizeof(Element)), out)) return false;
        return true;
    } else if constexpr (std::is_aggregate_v<T> && !std::is_union_v<T> && std::is_default_constructible_v<T>) {
#if defined(__clang__) && __has_builtin(__builtin_structured_binding_size)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc++26-extensions"
        static const T value{};
        const auto& [... member] = value;
        const auto at = [](const auto& m) { return static_cast<std::uint32_t>(reinterpret_cast<const std::byte*>(&m) - reinterpret_cast<const std::byte*>(&value)); };
        return (host_scalars<std::remove_cvref_t<decltype(member)>>(offset + at(member), out) && ...);
#pragma clang diagnostic pop
#else
        return false;  // needs structured binding packs (C++26, or clang 21 as an extension)
#endif
    } else {
        return false;
    }
}

}  // namespace detail

// Empty if T, or something in it, does not show its members. Made once per type.
template <class T>
const std::vector<Scalars>& host_layout() {
    static const std::vector<Scalars> layout = [] {
        std::vector<Scalars> out;
        if (!detail::host_scalars<T>(0, out)) out.clear();
        return out;
    }();
    return layout;
}

}  // namespace aether::rhi
