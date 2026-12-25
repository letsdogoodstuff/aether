#include "compiler.h"

#include <dlfcn.h>

#include <format>

#include "aether/platform/process.h"

namespace aether::gamecode {

const std::string_view kObjectSuffix = ".o";

Compiler find_compiler(const std::filesystem::path&) {
    Compiler out{.cpp = platform::find_program("clang++"), .c = platform::find_program("clang"), .missing = {}};
    if (out.cpp.empty() || out.c.empty()) out.missing = "there is no C++ compiler: install Apple's command line tools with xcode-select --install (clang++ is not in PATH)";
    return out;
}

std::string unsupported(const Options&) { return {}; }

std::vector<std::string> compile_words(const Compiler& compiler, const Options& options, const Files& files) {
    const bool c = files.source.extension() == ".c";
    std::vector<std::string> out{(c ? compiler.c : compiler.cpp).string(), "-fPIC", "-g", "-ffp-contract=off", "-fvisibility=hidden",
                                 std::format("-O{}", options.optimize), "-I" AETHER_GAME_INCLUDE};
    for (const auto& include : options.includes) out.push_back("-I" + include.string());
    for (const std::string& define : options.defines) out.push_back("-D" + define);
    if (!options.sanitize.empty()) out.push_back("-fsanitize=" + options.sanitize);
    if (!options.release_of.empty()) out.push_back("-ffile-prefix-map=" + options.release_of.string() + "=.");
    if (c) out.push_back("-std=c11");
    else
        for (const char* const word : {"-std=c++23", "-fvisibility-inlines-hidden", "-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_EXTENSIVE", "-Wall", "-Wextra",
                                       "-Wno-unused-parameter", "-Werror=return-type", "-Werror=uninitialized", "-Werror=sometimes-uninitialized", "-Werror=dangling",
                                       "-Werror=return-stack-address", "-Werror=format", "-Werror=delete-non-abstract-non-virtual-dtor"})
            out.push_back(word);
    for (const std::string& word : {std::string("-MMD"), std::string("-MF"), files.dependencies.string(), std::string("-c"), files.source.string(), std::string("-o"), files.object.string()})
        out.push_back(word);
    return out;
}

Result<std::vector<std::string>> link_words(const Compiler& compiler, const Options& options, const std::vector<std::filesystem::path>& objects,
                                            const std::filesystem::path& library, const std::filesystem::path& into) {
    std::vector<std::string> out{compiler.cpp.string(), "-dynamiclib", "-o", library.string()};
    if (!options.sanitize.empty()) out.push_back("-fsanitize=" + options.sanitize);
    if (!options.release_of.empty()) out.insert(out.end(), {"-Wl,-install_name,@rpath/" + library.filename().string(), "-Wl,-oso_prefix," + into.string()});
    for (const auto& object : objects) out.push_back(object.string());
    return out;
}

std::string unloadable(const Options& options) {
    if (options.sanitize != "address" || ::dlsym(RTLD_DEFAULT, "__asan_init")) return {};
    return "to load a library built with the address sanitizer, start the engine with "
           "DYLD_INSERT_LIBRARIES=$(clang++ -print-resource-dir)/lib/darwin/libclang_rt.asan_osx_dynamic.dylib";
}

}  // namespace aether::gamecode
