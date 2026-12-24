#pragma once

#include <doctest/doctest.h>

#include <algorithm>
#include <string>
#include <string_view>

#include "aether/core/error.h"

namespace test {

// For a case that cannot test anything here, because files are missing: say which, then return. The ctest entry it is in
// becomes Skipped instead of Passed, also when its other cases ran; a failure among them stays a failure. Where the graphics system's
// checks write what they find it stays Passed: CTest does not look for errors in what was skipped.
void skip(std::string_view why);  // main.cpp

template <class T>
T ok(aether::Result<T> result) {
    if (!result) FAIL(result.error().front().path, ": ", result.error().front().message);
    return std::move(*result);
}

inline void ok(const aether::Result<void>& result) {
    if (!result) FAIL(result.error().front().path, ": ", result.error().front().message);
}

template <class T>
aether::Errors errors(const aether::Result<T>& result) {
    REQUIRE_FALSE(result.has_value());
    return result.error();
}

inline bool has_path(const aether::Errors& all, std::string_view path) {
    return std::ranges::any_of(all, [&](const aether::Error& e) { return e.path == path; });
}

}  // namespace test
