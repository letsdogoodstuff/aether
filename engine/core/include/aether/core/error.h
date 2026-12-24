#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "aether/core/json_value.h"

namespace aether {

// The codes of docs/architecture/command-api.md.
enum class ErrorCode : std::uint8_t {
    unknown_command, invalid_value, not_found, ambiguous, conflict, permission_denied,
    limit_exceeded, capability_missing, compile_failed, cancelled, timeout, device_lost, internal,
};

std::string_view to_string(ErrorCode code);

struct Error {
    ErrorCode code = ErrorCode::internal;
    std::string message;
    std::string path{};                 // e.g. "ops[3].set.Material.roughness"; empty if not applicable
    std::optional<Json> got{};          // offending value, summarised if large
    std::string hint{};
    bool retryable = false;
    // Structured facts the engine itself built, such as what a conflict found. Written as "got" in
    // place of it, whole. Never put request input here unbounded: nothing summarises it.
    std::optional<Json> detail{};
};

// fail(), add_error() and to_json() bound every text (kMaxErrorText bytes) and summarise `got`, so
// errors never echo unbounded input.
inline constexpr std::size_t kMaxErrorText = 512;

// Never empty when returned as a failure.
using Errors = std::vector<Error>;

template <class T>
using Result = std::expected<T, Errors>;

std::unexpected<Errors> fail(Error error);
std::unexpected<Errors> fail(ErrorCode code, std::string message, std::string path = {});
std::unexpected<Errors> fail(Errors errors);

// The "error" object of the response envelope: the first error's fields, plus "errors" (all of
// them, same shape) when there is more than one.
Json to_json(const Error& error);
Json to_json(const Errors& errors);

// Error lists are capped so hostile input cannot produce unbounded output.
inline constexpr std::size_t kMaxErrors = 100;
// Appends unless full. The last slot says that more were omitted.
void add_error(Errors& errors, Error error);

// "a" + "b" -> "a.b"; an empty prefix yields the key. Long keys are truncated.
std::string join_path(std::string_view prefix, std::string_view key);
std::string index_path(std::string_view prefix, std::size_t index);

// A copy of `value` that is safe to echo back: long strings, arrays and objects are replaced.
Json summarize(const Json& value);

}  // namespace aether
