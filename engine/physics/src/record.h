#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace aether::physics {

// A body that Jolt's record must be about: its index and sequence number, and whether it has motion (is not static).
struct RecordedBody {
    std::uint32_t id;
    bool moves;
};

// Jolt reads its saved state as trusting as it wrote it: counts size its arrays, ids index its lists, bytes become bools
// and enums. A saved game is another player's file, so the record is walked first, and Jolt sees it only if it is about
// exactly these bodies (in Jolt's order, by index) and this many characters, holds no number that is not finite and ends
// where it should. This follows the pinned Jolt's SaveState field for field; a new Jolt is a new saved game format.
bool well_formed(std::string_view record, std::span<const RecordedBody> bodies, std::size_t characters, float gravity);

}  // namespace aether::physics
