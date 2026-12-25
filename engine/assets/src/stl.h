#pragma once

#include <cstddef>
#include <string_view>

#include "aether/core/error.h"
#include "aether/platform/pages.h"

namespace aether::assets {

// A binary or ASCII STL file as a GLB with one mesh, "model", so that everything after it is the glTF import.
// STL is Z-up by custom (it comes from 3D printing) and is turned to Y-up; the numbers are otherwise as written,
// because STL names no unit. Each triangle is wound to agree with its facet normal, where the file states one.
// `max_triangles` 0: no limit but that of the format.
Result<platform::LargeString> stl_to_glb(std::string_view bytes, std::size_t max_triangles);

}  // namespace aether::assets
