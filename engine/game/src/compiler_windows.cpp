// clang-cl, which takes cl's words and Microsoft's headers and libraries, and finds those by itself. Written, never run on Windows yet.
#include "compiler.h"

#include <cstdlib>
#include <format>
#include <fstream>

#include "aether/platform/files.h"
#include "aether/platform/process.h"

namespace aether::gamecode {
namespace fs = std::filesystem;
namespace {

// The engine's own runtime: abort() and the like then come to one place, whoever calls them.
#ifdef _DEBUG
constexpr const char* kRuntime = "/MDd";
#else
constexpr const char* kRuntime = "/MD";
#endif

fs::path folder(const char* variable) {
    const char* const value = std::getenv(variable);
    return value ? fs::path(value) : fs::path();
}

// Visual Studio may be in any folder. Its installer brings a program that knows: https://github.com/microsoft/vswhere/wiki
fs::path of_visual_studio(const fs::path& into) {
    const fs::path tool = folder("ProgramFiles(x86)") / "Microsoft Visual Studio" / "Installer" / "vswhere.exe", said = into / "vswhere.log";
    std::error_code ec;
    if (!fs::is_regular_file(tool, ec)) return {};
    fs::remove(said, ec);
    auto run = platform::Background::start({tool.string(), "-latest", "-products", "*", "-requires", "Microsoft.VisualStudio.Component.VC.Llvm.Clang", "-property", "installationPath", "-utf8"}, said);
    if (!run || run->wait() != 0) return {};
    std::string at;
    std::ifstream lines(said, std::ios::binary);
    std::getline(lines, at);
    while (!at.empty() && (at.back() == '\r' || at.back() == ' ')) at.pop_back();
    if (at.empty()) return {};
    const fs::path compiler = fs::path(at) / "VC" / "Tools" / "Llvm" / "x64" / "bin" / "clang-cl.exe";
    return fs::is_regular_file(compiler, ec) ? compiler : fs::path();
}

}  // namespace

const std::string_view kObjectSuffix = ".obj";

Compiler find_compiler(const fs::path& into) {
    std::error_code ec;
    const fs::path llvm = folder("ProgramFiles") / "LLVM" / "bin";
    fs::path found = platform::find_program("clang-cl");
    if (found.empty()) found = of_visual_studio(into);
    if (found.empty() && fs::is_regular_file(llvm / "clang-cl.exe", ec)) found = llvm / "clang-cl.exe";
    if (!found.empty()) return {.cpp = found, .c = found, .missing = {}};
    return {.cpp = {}, .c = {}, .missing = std::format("there is no C++ compiler: install Visual Studio or its Build Tools with \"Desktop development with C++\" and the component "
                                                       "\"C++ Clang Compiler for Windows\" (clang-cl.exe is not in PATH, not in Visual Studio and not in {})", llvm.string())};
}

std::string unsupported(const Options& options) {
    return options.sanitize.empty() ? std::string() : "\"sanitize\" in game/build.json works on macOS only so far";
}

std::vector<std::string> compile_words(const Compiler& compiler, const Options& options, const Files& files) {
    const bool c = files.source.extension() == ".c";
    // /clang: hands a word on as it is. /Z7 keeps what a debugger needs in the object, so that six may be compiled at once.
    std::vector<std::string> out{(c ? compiler.c : compiler.cpp).string(), "/nologo", "/c", kRuntime, "/EHsc", "/Z7", "/utf-8", "/arch:AVX2", "/clang:-ffp-contract=off",
                                 std::format("/clang:-O{}", options.optimize), "/clang:-fdiagnostics-format=clang", "-D_USE_MATH_DEFINES", "-DNOMINMAX", "-DWIN32_LEAN_AND_MEAN",
                                 "-D_CRT_SECURE_NO_WARNINGS", "-D_CRT_NONSTDC_NO_WARNINGS", "-I" AETHER_GAME_INCLUDE};
    for (const fs::path& include : options.includes) out.push_back("-I" + include.string());
    for (const std::string& define : options.defines) out.push_back("-D" + define);
    if (!options.release_of.empty()) out.push_back("/clang:-ffile-prefix-map=" + options.release_of.string() + "=.");
    if (c) out.push_back("/clang:-std=c11");
    else
        // /W4 is -Wall -Wextra here, and /Wall would be every warning there is. A mistake that the hardened library finds ends in
        // abort(), which the guard hears of; its own way ends the process without a word:
        // https://github.com/microsoft/STL/wiki/STL-Hardening
        for (const char* const word : {"/clang:-std=c++23", "-D_MSVC_STL_HARDENING=1", "-D_STL_CALL_ABORT_INSTEAD_OF_INVALID_PARAMETER", "/W4", "-Wno-unused-parameter",
                                       "-Werror=return-type", "-Werror=uninitialized", "-Werror=sometimes-uninitialized", "-Werror=dangling", "-Werror=return-stack-address",
                                       "-Werror=format", "-Werror=delete-non-abstract-non-virtual-dtor"})
            out.push_back(word);
    for (const std::string& word : {std::string("/clang:-MMD"), "/clang:-MF" + files.dependencies.string(), "/Fo" + files.object.string(), std::string("--"), files.source.string()}) out.push_back(word);
    return out;
}

Result<std::vector<std::string>> link_words(const Compiler& compiler, const Options&, const std::vector<fs::path>& objects, const fs::path& library, const fs::path& into) {
    // The objects are listed in a file, because a command line has at most 32767 characters.
    std::string list;
    for (const fs::path& object : objects) list += "\"" + object.string() + "\"\n";
    const fs::path file = into / "link.rsp";
    if (auto done = platform::write_file_atomic(file, list); !done) return fail(std::move(done.error()));
    // PDBALTPATH keeps the maker's folders out of what players get.
    return std::vector<std::string>{compiler.cpp.string(), "/nologo", "/LD", kRuntime, "-fuse-ld=lld", "@" + file.string(), "/Fe" + library.string(), "/link", "/DEBUG",
                                    "/INCREMENTAL:NO", "/PDB:" + fs::path(library).replace_extension(".pdb").string(), "/PDBALTPATH:%_PDB%", "/IMPLIB:" + (into / "obj" / "game.lib").string()};
}

std::string unloadable(const Options&) { return {}; }

}  // namespace aether::gamecode
