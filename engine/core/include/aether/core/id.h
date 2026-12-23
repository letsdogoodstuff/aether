#pragma once

#include <atomic>
#include <compare>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace aether {

// Stable entity identity. 0 means "none". Written as "e_" plus 16 lowercase hex digits.
struct EntityId {
    std::uint64_t value = 0;

    explicit operator bool() const { return value != 0; }
    friend auto operator<=>(EntityId, EntityId) = default;
};

// Bounds both IDs and next_id. IDs are issued below it, so a saved next_id is always loadable.
inline constexpr std::uint64_t kMaxEntityId = (std::uint64_t{1} << 63) - 1;

std::string to_string(EntityId id);
std::optional<EntityId> parse_entity_id(std::string_view text);  // exact form only

// Hands out increasing IDs and never repeats one. Thread-safe; shared between forked worlds.
class IdAllocator {
public:
    explicit IdAllocator(std::uint64_t next = 1) : next_(next) {}
    EntityId allocate();  // 0 once IDs are exhausted
    // Guarantees that `id` and everything below it is never handed out again.
    void reserve_through(EntityId id);
    std::uint64_t next() const { return next_.load(); }

private:
    std::atomic<std::uint64_t> next_;
};

// Mixes the ID with a per-process random seed, so chosen IDs cannot be made to collide.
std::size_t hash_id(EntityId id) noexcept;

}  // namespace aether

template <>
struct std::hash<aether::EntityId> {
    std::size_t operator()(aether::EntityId id) const noexcept { return aether::hash_id(id); }
};
