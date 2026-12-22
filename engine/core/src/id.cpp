#include "aether/core/id.h"

#include <format>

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

void IdAllocator::reserve_through(EntityId id) {
    std::uint64_t current = next_.load();
    while (current <= id.value && !next_.compare_exchange_weak(current, id.value + 1)) {
    }
}

}  // namespace aether
