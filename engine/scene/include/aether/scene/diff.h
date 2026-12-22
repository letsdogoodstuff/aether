#pragma once

#include <optional>
#include <string_view>
#include <vector>

#include "aether/scene/world.h"

namespace aether::scene {

struct ComponentChange {
    ComponentType type{};
    std::optional<ComponentValue> before;  // empty: added
    std::optional<ComponentValue> after;   // empty: removed
    std::vector<std::string_view> fields;  // changed field names when both sides exist
};

struct ParentChange {
    EntityId before{};
    EntityId after{};
};

struct EntityChange {
    EntityId id{};
    std::optional<ParentChange> parent;
    std::vector<ComponentChange> components;
};

struct SceneDiff {
    std::vector<EntityRecord> added;
    std::vector<EntityRecord> removed;
    std::vector<EntityChange> changed;  // all three ascending by ID
    bool empty() const { return added.empty() && removed.empty() && changed.empty(); }
};

SceneDiff diff(const Snapshot& before, const Snapshot& after);
Json to_json(const SceneDiff& difference);

}  // namespace aether::scene
