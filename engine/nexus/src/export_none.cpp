// Systems without an export of their own, and builds without the window that a game opens.
#include "export_platform.h"

namespace aether::nexus {
namespace {
std::unexpected<Errors> none() { return fail(ErrorCode::capability_missing, "this build cannot export a game: so far that needs macOS and a build with a window"); }
}  // namespace

Result<Bundle> bundle(const std::filesystem::path&, const std::string&) { return none(); }
Result<void> finish_bundle(const Bundle&, const std::string&, const std::string&) { return none(); }
Result<bool> precompile_shaders(const std::filesystem::path&, const std::filesystem::path&) { return false; }

}  // namespace aether::nexus
