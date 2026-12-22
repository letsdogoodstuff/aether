#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>

#include "aether/core/error.h"

namespace aether::platform {

// Reads a regular file. Fails with limit_exceeded above max_bytes.
Result<std::string> read_file(const std::filesystem::path& path, std::size_t max_bytes = std::size_t{1} << 30);

// Writes to a temporary file beside `path`, syncs it, then renames it over `path`, so readers see
// the old or the new content and never a partial one. The parent directory must exist.
Result<void> write_file_atomic(const std::filesystem::path& path, std::string_view data);

// Resolves `path` (relative to `root`, or absolute) following every symlink, including dangling
// ones, and fails with permission_denied if the result is outside `root`. `root` must exist.
// The answer reflects the file system at the time of the call.
Result<std::filesystem::path> resolve_within(const std::filesystem::path& root, const std::filesystem::path& path);

}  // namespace aether::platform
