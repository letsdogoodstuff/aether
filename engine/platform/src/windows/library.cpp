#include "aether/platform/library.h"

#include "win.h"

#include <format>
#include <system_error>

namespace aether::platform {

std::string library_file(std::string_view name) { return std::string(name) + ".dll"; }

Result<void*> load_library(const std::filesystem::path& path) {
    // Without this, a box on the screen tells of a file that is missing, and the program waits for somebody to close it.
    DWORD before = 0;
    ::SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX, &before);
    // What it needs is looked for beside it, beside the program and in the system's folder: never in PATH or the current folder.
    const HMODULE library = ::LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    const DWORD code = ::GetLastError();
    ::SetThreadErrorMode(before, nullptr);
    if (library) return static_cast<void*>(library);
    return fail(ErrorCode::internal, std::format("cannot load {}: {}", path.string(), std::system_category().message(static_cast<int>(code))));
}

void* library_symbol(void* library, const char* name) { return reinterpret_cast<void*>(::GetProcAddress(static_cast<HMODULE>(library), name)); }

bool address_sanitizer() { return ::GetProcAddress(::GetModuleHandleW(nullptr), "__asan_init") != nullptr; }

}  // namespace aether::platform
