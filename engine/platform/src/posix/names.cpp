#include "../names.h"

namespace aether::platform {

bool is_link(std::filesystem::file_status status) { return status.type() == std::filesystem::file_type::symlink; }
bool same_name(const std::filesystem::path& a, const std::filesystem::path& b) { return a == b; }
bool means_another_name(const std::filesystem::path&) { return false; }
std::string_view refused_root(const std::filesystem::path&) { return {}; }

}  // namespace aether::platform
