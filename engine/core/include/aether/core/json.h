#pragma once

#include <cstddef>
#include <string>
#include <string_view>

#include "aether/core/error.h"
#include "aether/core/json_value.h"

namespace aether {

struct JsonLimits {
    std::size_t max_bytes = std::size_t{32} << 20;
    std::size_t max_depth = 128;  // nested arrays and objects
    // Values and object keys together. Memory grows with their number far faster than with bytes.
    std::size_t max_values = std::size_t(-1);
};

// Strict RFC 8259. Rejects comments, NaN and Infinity, invalid UTF-8, duplicate object keys,
// trailing content, and anything over the limits.
Result<Json> parse_json(std::string_view text, const JsonLimits& limits = {});

enum class JsonStyle { compact, pretty };

// Never fails: NaN and Infinity are written as null. Running out of memory terminates.
std::string write_json(const Json& value, JsonStyle style = JsonStyle::compact);

}  // namespace aether
