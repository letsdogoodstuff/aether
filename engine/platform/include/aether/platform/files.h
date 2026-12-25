#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

#include "aether/core/error.h"
#include "aether/platform/pages.h"

namespace aether::platform {

// What is done where the last part of a path is a symbolic link (or, on Windows, a junction). `refuse` is for folders
// that may come from a stranger: a read fails and a write replaces the link itself. Links among the folders on the way
// there are followed either way (is_link tells of one).
enum class Links : std::uint8_t { follow, refuse };

// Reads a regular file. Fails with limit_exceeded above max_bytes.
Result<std::string> read_file(const std::filesystem::path& path, std::size_t max_bytes = std::size_t{1} << 30,
                              Links links = Links::follow);

// The same, into memory that goes back to the system when freed (pages.h).
Result<LargeString> read_large_file(const std::filesystem::path& path, std::size_t max_bytes = std::size_t{1} << 30,
                                    Links links = Links::follow);

// Writes to a temporary file beside the target, syncs it, then renames it over the target, so
// readers see the old or the new content and never a partial one. The parent directory must exist.
// A symbolic link is followed and its target replaced (confine untrusted paths with
// resolve_within first), unless `links` says to refuse: then the link is what is replaced. An existing file keeps its permission bits, but not its owner, ACLs,
// extended attributes or hard links; a new file gets mode 0644.
Result<void> write_file_atomic(const std::filesystem::path& path, std::string_view data, Links links = Links::follow);

// Makes a new file that the user alone can read and write (mode 0600; on Windows an access list with the user alone) and
// that appears whole or not at all. conflict when there is one already, which is left as it is.
Result<void> create_private_file(const std::filesystem::path& path, std::string_view data);

// Resolves `path` (relative to `root`, or absolute) following every symlink, including dangling
// ones, and fails with permission_denied if the result is outside `root`. `root` must exist.
// The answer reflects the file system at the time of the call.
Result<std::filesystem::path> resolve_within(const std::filesystem::path& root, const std::filesystem::path& path);

// The time of a file on the system's clock. The library's own way to it has a different name in each library.
std::chrono::system_clock::time_point system_time(std::filesystem::file_time_type time);

// Whether something else stands behind this path: a symbolic link, or a junction on Windows.
bool is_link(const std::filesystem::path& path);

}  // namespace aether::platform
