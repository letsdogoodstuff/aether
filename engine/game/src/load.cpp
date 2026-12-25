// A built library, loaded. In a file of its own: an exported game takes this and nothing of the compiler's part.
#include <format>

#include "aether/gamecode.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace aether::gamecode {

namespace fs = std::filesystem;

Built load(const fs::path& library) {
    Built out;
#if defined(_WIN32)
    const HMODULE handle = LoadLibraryW(library.c_str());  // never freed
    if (!handle) {
        out.diagnostics.push_back({"", 0, 0, true, std::format("cannot load {}: error {}", library.filename().string(), GetLastError())});
        return out;
    }
    out.load = reinterpret_cast<AetherGameLoad>(reinterpret_cast<void*>(GetProcAddress(handle, "aether_game_load")));
#else
    void* handle = dlopen(library.c_str(), RTLD_NOW | RTLD_LOCAL);  // never closed
    if (!handle) {
        out.diagnostics.push_back({"", 0, 0, true, dlerror()});
        return out;
    }
    out.load = reinterpret_cast<AetherGameLoad>(dlsym(handle, "aether_game_load"));
#endif
    if (!out.load) out.diagnostics.push_back({"", 0, 0, true, "the code has no AETHER_GAME(game) { ... }"});
    out.library = library;
    out.ok = out.load != nullptr;
    return out;
}

}  // namespace aether::gamecode
