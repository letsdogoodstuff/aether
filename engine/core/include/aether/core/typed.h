#pragma once

// Numbers that a command answers a script with, as they are: a script gets a typed array, not a JSON array of
// thousands. Tools, which speak JSON, are answered in the result instead.

#include <cstdint>
#include <string>
#include <variant>
#include <vector>

namespace aether {

struct TypedResult {
    std::string name;  // the field of the result that becomes it
    std::variant<std::vector<float>, std::vector<std::int32_t>, std::vector<std::uint8_t>> values;  // Float32Array, Int32Array, Uint8Array
};

}  // namespace aether
