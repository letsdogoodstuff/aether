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
// A model that moves (see moves()) gets an Animator on the root and a Socket on each node that moves. With skins, nodes that
// neither show nor carry anything are left out, which is most joints, and skinned meshes and sockets stand right below the root.
Result<EntityId> instantiate(scene::World& world, const Model& model, std::string_view asset, std::string name,
                             EntityId parent = {});

// The asset references one entity's components hold, empty ones left out.
std::vector<std::string> references_of(const scene::EntityRecord& record);
std::vector<std::string> references_of(const scene::ComponentValue& value);

// Every asset reference held by components of the snapshot, sorted, without duplicates.
std::vector<std::string> asset_references(const scene::Snapshot& snapshot);

// Which nodes move: the joints of skins and the targets of clips.
std::vector<bool> moves(const Model& model);
// One name per node that no other node of the model has: its own, or with a number if that is empty or taken. What
// Socket.joint says.
std::vector<std::string> node_keys(const Model& model);

// The name part of sub-asset references: the item's name if it is unique, else its index.
std::vector<std::string> sub_asset_keys(const std::vector<std::string>& names);

}  // namespace aether::assets
