// Builds without the window that a game opens.
#include "export_platform.h"

namespace aether::nexus {
namespace {
std::unexpected<Errors> none() { return fail(ErrorCode::capability_missing, "this build cannot export a game: that needs a build with a window"); }
}  // namespace

Result<Bundle> bundle(const std::filesystem::path&, const std::string&, const std::string&) { return none(); }
Result<void> finish_library(const std::filesystem::path&, const std::filesystem::path&) { return {}; }
std::filesystem::path built_player() { return {}; }
Result<std::vector<Foreign>> finish_bundle(const Bundle&, const std::string&, const std::string&, const std::filesystem::path&) { return none(); }
Result<bool> precompile_shaders(const std::filesystem::path&, const std::filesystem::path&) { return false; }
ReadyPipelines ready_pipelines(const std::filesystem::path&, const std::filesystem::path&, const std::filesystem::path&, const std::filesystem::path&, bool) { return {.said = "not compiled"}; }

}  // namespace aether::nexus
