#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "aether/assets/types.h"
#include "aether/core/error.h"
#include "aether/scene/world.h"

namespace aether::assets {

// Creates one entity per node under a new root named `name` below `parent`, with Name, Transform,
// MeshRenderer ("<asset>#mesh/<key>"), Camera and light components. All or nothing. Returns the root.
Result<EntityId> instantiate(scene::World& world, const Model& model, std::string_view asset, std::string name,
                             EntityId parent = {});

// The asset references one entity's components hold, empty ones left out.
std::vector<std::string> references_of(const scene::EntityRecord& record);

// Every asset reference held by components of the snapshot, sorted, without duplicates.
std::vector<std::string> asset_references(const scene::Snapshot& snapshot);

// The name part of sub-asset references: the item's name if it is unique, else its index.
std::vector<std::string> sub_asset_keys(const std::vector<std::string>& names);

}  // namespace aether::assets
