#pragma once

// What file names mean on this system. Only resolve_within asks.

#include <filesystem>
#include <string_view>

namespace aether::platform {

// Symbolic links, and on Windows junctions.
bool is_link(std::filesystem::file_status status);
// Whether two names in one directory are the same file.
bool same_name(const std::filesystem::path& a, const std::filesystem::path& b);
// Names that the system takes for something else than the file they spell, as "nul", "a.txt:b" and "a." on Windows.
bool means_another_name(const std::filesystem::path& name);
// Why a path cannot be told from its root alone, as "C:a" and "/a" on Windows; empty if it can.
std::string_view refused_root(const std::filesystem::path& path);

}  // namespace aether::platform
