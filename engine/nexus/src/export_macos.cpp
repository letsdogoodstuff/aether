// The export on macOS: an application bundle, and shaders and pipelines compiled with Apple's compilers where Xcode is there.
#include <algorithm>
#include <format>
#include <system_error>
#include <vector>

#include "aether/platform/files.h"
#include "aether/platform/library.h"
#include "aether/platform/process.h"
#include "aether/shader/package.h"
#include "aether/shader/pipelines.h"
#include "export_platform.h"

namespace aether::nexus {
namespace {

namespace fs = std::filesystem;

std::string xml(std::string_view text) {
    std::string out;
    for (const char c : text) out += c == '&' ? "&amp;" : c == '<' ? "&lt;" : c == '>' ? "&gt;" : std::string(1, c);
    return out;
}

// Runs a program with these words; true if it left with 0. What it prints goes to `output`, which is begun anew.
bool run(const std::vector<std::string>& words, const fs::path& output) {
    std::error_code error;
    fs::remove(output, error);
    auto started = platform::Background::start(words, output);
    return started && started->wait() == 0;
}

// M1 to M5, as metal-tt names them: the plain one, Pro and Max, and Ultra.
constexpr const char* kMacs[]{"applegpu_g13g", "applegpu_g13s", "applegpu_g13d", "applegpu_g14g", "applegpu_g14s", "applegpu_g14d", "applegpu_g15g",
                              "applegpu_g15s", "applegpu_g15d", "applegpu_g16g", "applegpu_g16s", "applegpu_g17g", "applegpu_g17s", "applegpu_g17d"};

// Has the player describe all pipelines in `script`. Returns the type of this computer's GPU.
Result<std::string> record_pipelines(const fs::path& player, const fs::path& shaders, const fs::path& script, const fs::path& output) {
    const bool made = run({player.string(), "--record-pipelines", script.string(), "--shaders", shaders.string()}, output);
    const auto text = platform::read_file(output, 1 << 20);
    std::string said = text ? *text : std::string();
    while (said.ends_with('\n')) said.pop_back();
    if (!made) {
        if (said.size() > 500) said.erase(0, said.size() - 500);
        std::ranges::replace(said, '\n', ' ');
        return fail(ErrorCode::internal, "the player could not list them: " + (said.empty() ? "it ended without a word" : said));
    }
    if (const std::size_t line = said.rfind('\n'); line != std::string::npos) said.erase(0, line + 1);  // after anything the system said
    return said;
}

// Returns the types of GPU that it compiled for.
Result<std::vector<std::string>> compile_pipelines(const fs::path& player, const fs::path& shaders, const fs::path& folder, const fs::path& work, bool all_macs) {
    if (auto can = shader::can_compile_pipelines(); !can) return std::unexpected(can.error());
    const fs::path script = work / "all.mtl4-json";
    const auto own = record_pipelines(player, shaders, script, work / "said");
    if (!own) return std::unexpected(own.error());
    std::vector<std::string> types{*own};
    if (all_macs) types.assign(std::begin(kMacs), std::end(kMacs));
    if (auto made = shader::compile_pipelines(script, types, folder, work); !made) return std::unexpected(made.error());
    return types;
}

}  // namespace

ReadyPipelines ready_pipelines(const fs::path& player, const fs::path& shaders, const fs::path& folder, const fs::path& work, bool all_macs) {
    std::error_code error;
    fs::remove_all(work, error);
    fs::create_directories(work, error);
    const auto types = compile_pipelines(player, shaders, folder, work, all_macs);
    fs::remove_all(work, error);
    if (!types) {
        fs::remove_all(folder, error);
        return {.said = "not compiled, so the first start on each Mac takes some seconds longer: " + types.error().front().message};
    }
    if (all_macs) return {.made = true, .said = "compiled for every Mac from M1 to M5, whose first start is faster for it"};
    return {.made = true, .said = std::format("compiled for Macs with this one's type of GPU ({}), whose first start is faster for it; --all-macs, or all_macs of project.export, does it for M1 to M5", types->front())};
}

Result<Bundle> bundle(const fs::path& out, const std::string& title, const std::string&) {
    const fs::path app = out / (title + ".app");
    return Bundle{.app = app, .program = app / "Contents/MacOS" / title, .resources = app / "Contents/Resources", .library = app / "Contents/Frameworks" / platform::library_file("game")};
}

Result<void> finish_library(const fs::path& library, const fs::path& symbols) {
    std::error_code error;
    fs::remove_all(symbols, error);
    fs::create_directories(symbols, error);
    const fs::path said = symbols / "said";
    run({"/usr/bin/xcrun", "dsymutil", library.string(), "-o", (symbols / library.filename().concat(".dSYM")).string()}, said);
    // Without the notes on where its objects lay; the names of functions stay, for the report.
    if (!run({"/usr/bin/xcrun", "strip", "-S", library.string()}, said) || !run({"/usr/bin/codesign", "--force", "--sign", "-", library.string()}, said)) {
        const auto why = platform::read_file(said, 1 << 20);
        return fail(ErrorCode::internal, "cannot finish the game's library: " + (why ? why->substr(0, 2000) : std::string()));
    }
    fs::remove(said, error);
    return {};
}

fs::path built_player() { return platform::executable_path().parent_path() / "aether_player"; }

Result<std::vector<Foreign>> finish_bundle(const Bundle& made, const std::string& title, const std::string& id, const fs::path&) {
    const std::string plist =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        "<plist version=\"1.0\"><dict>\n"
        "<key>CFBundleExecutable</key><string>" + xml(title) + "</string>\n"
        "<key>CFBundleIdentifier</key><string>" + id + "</string>\n"
        "<key>CFBundleName</key><string>" + xml(title) + "</string>\n"
        "<key>CFBundlePackageType</key><string>APPL</string>\n"
        "<key>NSHighResolutionCapable</key><true/>\n"
        // macOS asks the player before a program connects to the local network, and shows this sentence.
        "<key>NSLocalNetworkUsageDescription</key><string>To join a table that a friend hosts on this network.</string>\n"
        "</dict></plist>\n";
    if (auto written = platform::write_file_atomic(made.app / "Contents/Info.plist", plist); !written) return std::unexpected(written.error());
    // Signed for this Mac alone (no identity): it seals the files, so that a changed one can be told.
    std::error_code error;
    const fs::path said = fs::temp_directory_path(error) / ("aether-sign-" + std::to_string(platform::process_id()));
    const bool signed_ = run({"/usr/bin/codesign", "--force", "--sign", "-", made.app.string()}, said);
    const auto why = platform::read_file(said, 1 << 20);
    fs::remove(said, error);
    if (!signed_) return fail(ErrorCode::internal, "cannot sign the application: " + (why ? why->substr(0, 2000) : std::string()));
    return std::vector<Foreign>{};
}

// Some shaders are built as Metal source, which the game would compile when it first needs them: about ten seconds when
// radiance mode is first shown.
Result<bool> precompile_shaders(const fs::path& shaders, const fs::path& work) {
    std::error_code error;
    fs::create_directories(work, error);
    const fs::path said = work / "said";
    if (!run({"/usr/bin/xcrun", "-sdk", "macosx", "-f", "metal"}, said)) return false;
    for (fs::directory_iterator it(shaders, error), end; !error && it != end; it.increment(error)) {
        auto program = shader::load_package(it->path());
        if (!program) return std::unexpected(program.error());
        if (program->format != rhi::ShaderFormat::msl) continue;
        const std::string name = it->path().stem().string();
        const fs::path source = work / (name + ".metal"), library = work / (name + ".metallib");
        // A library made by an earlier export from the same source is taken again.
        const auto before = platform::read_file(source, std::size_t{256} << 20);
        std::error_code missing;
        if (!before || *before != program->code || !fs::is_regular_file(library, missing)) {
            fs::remove(library, missing);
            if (auto written = platform::write_file_atomic(source, program->code); !written) return std::unexpected(written.error());
            // The language and the arithmetic of a compile at run time (rhi). Warnings are about Slang's own temporaries.
            if (!run({"/usr/bin/xcrun", "-sdk", "macosx", "metal", "-std=metal4.0", "-w", source.string(), "-o", library.string()}, said)) {
                const auto why = platform::read_file(said, 1 << 20);
                fs::remove(library, missing);
                return fail(ErrorCode::internal, "Apple's compiler refused " + name + ": " + (why ? why->substr(0, 2000) : std::string()));
            }
        }
        auto code = platform::read_file(library, std::size_t{256} << 20);
        if (!code) return std::unexpected(code.error());
        program->format = rhi::ShaderFormat::metallib;
        program->code = std::move(*code);
        if (auto written = platform::write_file_atomic(it->path(), shader::write_package(*program)); !written) return std::unexpected(written.error());
    }
    if (error) return fail(ErrorCode::internal, "cannot read the shaders of the application: " + error.message());
    return true;
}

}  // namespace aether::nexus
