#pragma once
// What an export has to take of a project for its C++, and whether a name that the code asks for is among it. For the
// export, and for a run from the project that is to say so while the game is made.

#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace aether::nexus {

// A text of the code that may be a file's name: without "#part" and "./"; empty if it cannot be one (a path in the
// scene tree, a picked file, a name that is put together at run time).
std::string_view file_name_in(std::string_view text);
// Whether "not_packed" lists it: itself or a folder above it.
bool set_aside(const std::vector<std::string>& not_packed, std::string_view name);
// What is wrong with a name in the code, and what to write into game/build.json about it. Two texts, since an error's
// text is short (kMaxErrorText) and the line to copy must come through whole.
struct Unpacked {
    std::string what, fix;
};
// What a literal of the code is taken for. `all` are the project's files and `packed` those of them that go along, both
// ascending. Nothing: the export may go on.
std::optional<Unpacked> unpacked_problem(std::string_view name, const std::vector<std::string>& all, const std::set<std::string>& packed,
                                         const std::vector<std::string>& files, const std::vector<std::string>& not_packed, bool folder_exists);

}  // namespace aether::nexus
