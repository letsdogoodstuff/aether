#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "aether/assets/import.h"
#include "aether/assets/settings.h"
#include "aether/core/error.h"
#include "aether/core/json_value.h"

namespace aether::assets {

inline constexpr std::uint32_t kImporterVersion = 3;  // raise when the same input cooks differently

// The JSON document of a .gltf or .glb, after checking the GLB framing and the JSON strictly.
Result<Json> gltf_document(std::string_view bytes, const ImportLimits& limits);

// Import settings that differ from the default are kept beside the source, in "<file>.import",
// to be committed with the project.
inline constexpr std::string_view kSettingsSuffix = ".import";

struct SavedSettings {
    ImportSettings settings;            // the defaults, with what the file says and can be used
    std::vector<std::string> problems;  // what in the file was not used, for the person to see
    bool gone = false;                  // the file names settings of meshlets or the ray proxy, which were removed
};
SavedSettings read_import_settings(const std::filesystem::path& root, const std::string& source, const ImportSettings& defaults);

// Writes what differs from the defaults and removes the file when nothing does. Fields that are not
// understood stay. A file that cannot be read is left alone, and that is an error.
Result<void> write_import_settings(const std::filesystem::path& root, const std::string& source, const ImportSettings& settings,
                                   const ImportSettings& defaults);

}  // namespace aether::assets
