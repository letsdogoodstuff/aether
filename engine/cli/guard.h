#pragma once
// The process above `aether run`: it starts the engine again when the game's C++ has brought it down, on the snapshot
// from before that, then on the one before, then without what the C++ kept, then it stops. Never round and round.

#include <filesystem>
#include <string>
#include <vector>

namespace aether::cli {

// `words` run one engine. `show`: somebody sits at its window, to be told when it stops for good. Its exit code.
int watch(const std::vector<std::string>& words, const std::filesystem::path& data, bool show);

}  // namespace aether::cli
