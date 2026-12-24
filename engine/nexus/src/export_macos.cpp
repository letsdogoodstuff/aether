// The export on macOS: an application bundle, and shaders compiled with Apple's compiler where Xcode is there.
#include <system_error>
#include <vector>

#include "aether/platform/files.h"
#include "aether/platform/process.h"
#include "aether/shader/package.h"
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

}  // namespace

Result<Bundle> bundle(const fs::path& out, const std::string& title, const std::string&) {
    const fs::path app = out / (title + ".app");
    return Bundle{.app = app, .program = app / "Contents/MacOS" / title, .resources = app / "Contents/Resources"};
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
