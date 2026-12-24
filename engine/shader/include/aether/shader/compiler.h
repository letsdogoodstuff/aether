#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "aether/core/error.h"
#include "aether/core/log.h"
#include "aether/rhi/shader.h"

namespace aether::shader {

enum class Severity : std::uint8_t { note, warning, error };
std::string_view to_string(Severity severity);

struct Diagnostic {
    Severity severity = Severity::error;
    std::string code{};  // Slang's, e.g. "E30015"; empty for problems found by Aether, or by Apple's or Microsoft's compiler
    std::string file{};
    std::uint32_t line = 0;  // 1-based, 0 if unknown
    std::uint32_t column = 0;
    std::string message;
};
// A warning of the compiler that makes a metallib of what Slang wrote, often about variables of Slang's own. Compiler makes the
// program all the same and logs those of a shader once, in one line. In a build they are errors: aether_shaderc fails.
// For DXIL there are none: Slang 2026.24.2 always calls dxc with -no-warnings, and no option takes that back. Errors arrive.
bool is_passed_on_warning(const Diagnostic& diagnostic);
Json to_json(const Diagnostic& diagnostic);
// Errors only; `path` is "file:line:column".
Errors to_errors(const std::vector<Diagnostic>& diagnostics);

// What this machine's graphics backend takes, compiled quickly.
#if defined(_WIN32)
inline constexpr rhi::ShaderFormat kLocalFormat = rhi::ShaderFormat::dxil;
#else
inline constexpr rhi::ShaderFormat kLocalFormat = rhi::ShaderFormat::msl;
#endif

struct CompileRequest {
    std::filesystem::path source;
    std::vector<std::string> entry_points{};  // empty: every [shader(...)] function in the file
    std::vector<std::pair<std::string, std::string>> defines{};
    std::vector<std::filesystem::path> include_dirs{};  // the source's directory comes first by itself
    // metallib runs Xcode's compiler, so it is for builds only. dxil needs Microsoft's, which there is only on Windows; shaders then
    // see AETHER_NO_POINTERS.
    rhi::ShaderFormat format = kLocalFormat;
};

// A file the result depends on. An empty hash means the compiler looked there and found nothing.
struct Dependency {
    std::filesystem::path path;
    std::string hash;
};

struct CompileOutput {
    std::optional<rhi::ShaderProgram> program;  // empty if anything failed
    std::vector<Diagnostic> diagnostics{};
    std::vector<Dependency> dependencies{};  // also after a failure
    bool from_cache = false;
    double milliseconds = 0;
};

struct CompilerDesc {
    std::filesystem::path cache_dir{};   // created if missing; empty: no cache
    std::filesystem::path module_dir{};  // the aether.* modules; empty: engine/shader/modules
    std::uint64_t max_cache_bytes = std::uint64_t{256} << 20;  // beyond this, what was not used for longest is deleted
    Logger* logger = nullptr;            // optional; must outlive the compiler
};

// Compiles Slang in this process. Thread-safe; compiles run one at a time, since Slang's global session is not.
// Call it from a job: a compile takes tens of milliseconds. The first one also loads Slang's core module.
class Compiler {
public:
    explicit Compiler(CompilerDesc desc = {});
    ~Compiler();
    CompileOutput compile(const CompileRequest& request);
    static std::string_view version();  // of Slang
    // Of the compiler that makes a metallib, which changes with Xcode or its Metal toolchain. Empty if there is none.
    // Asks another program, once per process.
    static const std::string& metal_version();

private:
    struct State;
    std::unique_ptr<State> state_;
};

// The hash used in Dependency, or empty if the file cannot be read.
std::string hash_file(const std::filesystem::path& path);

}  // namespace aether::shader
