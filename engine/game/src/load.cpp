// A built library, loaded. In a file of its own: an exported game takes this and nothing of the compiler's part.
#include "aether/gamecode.h"
#include "aether/platform/library.h"

namespace aether::gamecode {

Built load(const std::filesystem::path& library) {
    Built out;
    const auto loaded = platform::load_library(library);
    if (!loaded) {
        out.diagnostics.push_back({"", 0, 0, true, loaded.error().front().message});
        return out;
    }
    out.load = reinterpret_cast<AetherGameLoad>(platform::library_symbol(*loaded, "aether_game_load"));
    if (!out.load) out.diagnostics.push_back({"", 0, 0, true, "the code has no AETHER_GAME(game) { ... }"});
    out.library = library;
    out.ok = out.load != nullptr;
    return out;
}

}  // namespace aether::gamecode
