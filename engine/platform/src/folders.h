#pragma once

#include <filesystem>

namespace aether::platform {

// Where programs keep what is one user's; empty if the system does not say. Only application_data asks.
std::filesystem::path programs_folder();

}  // namespace aether::platform
