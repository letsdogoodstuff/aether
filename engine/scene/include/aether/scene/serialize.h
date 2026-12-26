#pragma once

#include <string>
#include <string_view>

#include "aether/core/json.h"
#include "aether/scene/schema.h"
#include "aether/scene/world.h"

namespace aether::scene {

inline constexpr int kSceneFormatVersion = 4, kOldestSceneFormat = 1;  // older ones are read, and look as they did but for kFormerDiffuse
inline constexpr JsonLimits kSceneLimits{.max_bytes = std::size_t{512} << 20, .max_depth = 16};

Json record_to_json(const EntityRecord& record, Fields which = Fields::all);  // {"id", "parent"?, "components"}

// Deterministic: entities ascending by ID, components and fields in schema order, one entity per
// line. Equal content and next_id give identical bytes. Fails with limit_exceeded rather than
// produce a scene over limits.max_bytes, which load_scene would refuse.
// A scene holds only the fields that somebody has changed, so that it follows a default that we change. `Fields::all` is for what has
// to stay as it was under another engine too: saved games.
Result<std::string> save_scene(const World& world, const JsonLimits& limits = kSceneLimits, Fields which = Fields::not_default);
// The same text from a picture of a world that was taken before, with the next_id it had then. May run on another thread than the
// world's: a snapshot does not change.
Result<std::string> save_scene(const Snapshot& snapshot, std::uint64_t next_id, const JsonLimits& limits = kSceneLimits, Fields which = Fields::not_default);

// All or nothing; reports every error found (up to kMaxErrors). Absent component fields take
// their defaults; unknown fields, components and versions are errors.
Result<World> load_scene(std::string_view text, const JsonLimits& limits = kSceneLimits);

}  // namespace aether::scene
