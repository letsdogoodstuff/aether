#include "aether/platform/library.h"

#include <dlfcn.h>

namespace aether::platform {

std::string library_file(std::string_view name) {
#ifdef __APPLE__
    return std::string(name) + ".dylib";
#else
    return std::string(name) + ".so";
#endif
}

Result<void*> load_library(const std::filesystem::path& path) {
    if (void* const library = ::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL)) return library;
    const char* const why = ::dlerror();
    return fail(ErrorCode::internal, why ? why : "cannot load " + path.string());
}

void* library_symbol(void* library, const char* name) { return ::dlsym(library, name); }

bool address_sanitizer() { return ::dlsym(RTLD_DEFAULT, "__asan_init") != nullptr; }

}  // namespace aether::platform
