#include "aether/shader/pipelines.h"

#include <algorithm>
#include <system_error>

#include "aether/platform/files.h"
#include "aether/platform/process.h"
#include "aether/rhi/device.h"

namespace aether::shader {
namespace {

namespace fs = std::filesystem;

// Runs one of Xcode's tools. The error is what it said.
Result<void> run(std::vector<std::string> words, const fs::path& said) {
    std::error_code error;
    fs::remove(said, error);
    words.insert(words.begin(), {"/usr/bin/xcrun", "-sdk", "macosx"});
    auto started = platform::Background::start(words, said);
    if (!started) return std::unexpected(started.error());
    if (started->wait() == 0) return {};
    auto text = platform::read_file(said, 1 << 20);
    std::string why = text ? std::move(*text) : std::string();
    while (why.ends_with('\n')) why.pop_back();
    if (why.size() > 500) why.erase(0, why.size() - 500);
    std::ranges::replace(why, '\n', ' ');
    return fail(ErrorCode::internal, words[3] + " failed: " + (why.empty() ? "it said nothing" : why));
}

}  // namespace

Result<void> can_compile_pipelines() {
#ifndef __APPLE__
    return fail(ErrorCode::capability_missing, "pipelines are made ready for Metal only");
#else
    std::error_code error;
    const fs::path said = fs::temp_directory_path(error) / ("aether-metal-tt-" + std::to_string(platform::process_id()));
    const auto found = run({"-f", "metal-tt"}, said);
    fs::remove(said, error);
    if (found) return {};
    return fail(ErrorCode::not_found, "Apple's metal-tt is not on this computer, which Xcode 26 or newer gets with `xcodebuild -downloadComponent MetalToolchain`");
#endif
}

Result<void> compile_pipelines(const fs::path& script, const std::vector<std::string>& gpu_types, const fs::path& folder, const fs::path& work) {
    const fs::path compiled = work / "all.archive", said = work / "said";
    // Without a target it compiles for the newest system that it knows, which older ones refuse. Metal 4 begins with 26.0.
    std::vector<std::string> words{"metal-tt", script.string(), "-target", "air64-apple-macos26.0", "-o", compiled.string()};
    for (const std::string& type : gpu_types) words.insert(words.end(), {"-arch", type});
    if (auto made = run(std::move(words), said); !made) return made;
    if (gpu_types.size() == 1) return rhi::pack_pipelines(compiled, gpu_types.front(), folder);  // nothing to take apart, which metal-lipo refuses
    for (const std::string& type : gpu_types) {
        const fs::path one = work / (type + ".archive");
        if (auto taken = run({"metal-lipo", compiled.string(), "-thin", type, "-output", one.string()}, said); !taken) return taken;
        if (auto packed = rhi::pack_pipelines(one, type, folder); !packed) return packed;
        std::error_code error;
        fs::remove(one, error);
    }
    return {};
}

}  // namespace aether::shader
