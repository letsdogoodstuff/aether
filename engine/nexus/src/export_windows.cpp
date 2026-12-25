// The export on Windows: a folder with the program, Microsoft's runtime beside it as Windows looks for it there, and the rest in data.
#include <algorithm>
#include <system_error>

#include "aether/platform/library.h"
#include "aether/platform/process.h"
#include "export_platform.h"

namespace aether::nexus {

namespace fs = std::filesystem;

namespace {
#ifdef _DEBUG
constexpr bool kDebugRuntime = true;
#else
constexpr bool kDebugRuntime = false;
#endif
}  // namespace

Result<Bundle> bundle(const fs::path& out, const std::string& title, const std::string& id) {
    // Only a computer with Visual Studio has the debug runtime, and nobody may hand it on.
    if (kDebugRuntime) return fail(ErrorCode::capability_missing, "a debug build cannot export a game on Windows: use a release build");
    if (!fits_every_system(id)) return fail(ErrorCode::invalid_value, "Windows cannot name a folder like this id: it ends in a dot, or is the name of a device", "id");
    const fs::path app = out / title;
    return Bundle{.app = app, .program = app / (title + ".exe"), .resources = app / "data", .library = app / platform::library_file("game")};
}

// The linker put the symbols beside the DLL, in a .pdb: that is kept for the developer and not shipped.
Result<void> finish_library(const fs::path& library, const fs::path& symbols) {
    std::error_code error;
    fs::create_directories(symbols, error);
    const fs::path pdb = fs::path(library).replace_extension(".pdb");
    if (fs::exists(pdb, error)) fs::rename(pdb, symbols / pdb.filename(), error);
    for (const char* ending : {".lib", ".exp"}) fs::remove(fs::path(library).replace_extension(ending), error);
    return {};
}

fs::path built_player() { return platform::executable_path().parent_path() / "aether_player.exe"; }

Result<std::vector<Foreign>> finish_bundle(const Bundle& made, const std::string&, const std::string&, const fs::path& player) {
    // The build put them there (engine/player/CMakeLists.txt and engine/rhi/cmake/d3d12.cmake).
    const fs::path here = player.parent_path(), runtime = here / "redist";
    std::vector<Foreign> out;
    std::error_code error;
    for (fs::directory_iterator it(runtime, error), end; !error && it != end; it.increment(error))
        if (it->path().extension() == ".dll")
            out.push_back({.file = it->path().filename().string(), .of = "Microsoft Visual C++ runtime",
                           .licence = "Microsoft's licence terms of Visual Studio, which let you hand it on unchanged with your program: https://aka.ms/vs/18/redistribution"});
    if (out.empty()) return fail(ErrorCode::not_found, "Microsoft's C++ runtime is not where the build puts it: " + runtime.string(), "player");
    std::ranges::sort(out, {}, &Foreign::file);
    for (const Foreign& one : out) {
        fs::copy_file(runtime / one.file, made.app / one.file, error);
        if (error) return fail(ErrorCode::permission_denied, "cannot copy " + one.file + ": " + error.message());
    }
    // Without its debug layer, d3d12SDKLayers.dll.
    const fs::path direct3d = fs::path("D3D12") / "D3D12Core.dll";
    fs::create_directories(made.app / "D3D12", error);
    if (!error) fs::copy_file(here / direct3d, made.app / direct3d, error);
    if (error) return fail(ErrorCode::not_found, "cannot copy " + (here / direct3d).string() + ": " + error.message(), "player");
    out.push_back({.file = direct3d.generic_string(), .of = "Microsoft DirectX 12 Agility SDK",
                   .licence = "Microsoft's licence terms, in data/LICENSES.txt: whoever plays the game has to agree to terms that protect Microsoft as these do"});
    return out;
}

// The build compiles all of them.
Result<bool> precompile_shaders(const fs::path&, const fs::path&) { return true; }

ReadyPipelines ready_pipelines(const fs::path&, const fs::path&, const fs::path&, const fs::path&, bool) {
    return {.said = "not compiled: for Windows this version cannot, so the first start on each computer takes some seconds longer"};
}

}  // namespace aether::nexus
