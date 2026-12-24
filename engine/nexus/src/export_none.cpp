// Systems without an export of their own.
#include "export_platform.h"

namespace aether::nexus {

Result<Bundle> bundle(const std::filesystem::path&, const std::string&) { return fail(ErrorCode::capability_missing, "export is not yet made for this system"); }
Result<void> finish_bundle(const Bundle&, const std::string&, const std::string&) { return fail(ErrorCode::capability_missing, "export is not yet made for this system"); }
Result<bool> precompile_shaders(const std::filesystem::path&, const std::filesystem::path&) { return false; }

}  // namespace aether::nexus
