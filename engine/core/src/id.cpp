#include "aether/core/id.h"

#include <format>
#include <random>

namespace aether {

std::string to_string(EntityId id) { return std::format("e_{:016x}", id.value); }

std::optional<EntityId> parse_entity_id(std::string_view text) {
    if (text.size() != 18 || !text.starts_with("e_")) return std::nullopt;
    std::uint64_t value = 0;
    for (const char c : text.substr(2)) {
        std::uint64_t digit = 0;
        if (c >= '0' && c <= '9') digit = static_cast<std::uint64_t>(c - '0');
        else if (c >= 'a' && c <= 'f') digit = static_cast<std::uint64_t>(c - 'a' + 10);
        else return std::nullopt;
        value = value * 16 + digit;
    }
    if (value == 0 || value > kMaxEntityId) return std::nullopt;
    return EntityId{value};
}

EntityId IdAllocator::allocate() {
    std::uint64_t current = next_.load();
    do {
        if (current >= kMaxEntityId) return {};
    } while (!next_.compare_exchange_weak(current, current + 1));
    return EntityId{current};
}

std::size_t hash_id(EntityId id) noexcept {
    static const std::uint64_t seed = [] {
        std::random_device device;
        return (std::uint64_t{device()} << 32) ^ device();
    }();
    // The splitmix64 finalizer over the ID's block of 256, so chosen IDs cannot cluster while
    // consecutive ones stay in neighbouring buckets (scattering them triples the cost of fork).
    std::uint64_t x = (id.value >> 8) ^ seed;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return static_cast<std::size_t>((x ^ (x >> 31)) + (id.value & 0xFF));
}

void IdAllocator::reserve_through(EntityId id) {
    std::uint64_t current = next_.load();
    while (current <= id.value && !next_.compare_exchange_weak(current, id.value + 1)) {
    }
}

}  // namespace aether
