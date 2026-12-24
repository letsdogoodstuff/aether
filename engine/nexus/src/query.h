#pragma once

// scene.query's filters and rows, one entity at a time, so that a transaction can ask at commit
// whether what it was told is still true.

#include <string>
#include <vector>

#include <functional>
#include <optional>

#include "aether/assets/types.h"
#include "aether/core/json_value.h"
#include "aether/scene/world.h"

namespace aether::nexus {

struct QueryCondition {
    scene::ComponentType type{};
    std::string field;
    int element = -1;  // .x .y .z
    std::string op;
    Json value;
};

// The world box around the meshes of an entity and of everything below it; none if there is no mesh.
std::optional<assets::Bounds> bounds_in_world(const scene::World& world, EntityId id,
                                              const std::function<std::optional<assets::Bounds>(std::string_view)>& mesh_bounds);
Json box_json(const assets::Bounds& box);  // min, max, size

struct Query {
    std::vector<scene::ComponentType> with;
    std::vector<QueryCondition> conditions;
    std::vector<std::string> fields;
    std::vector<std::string> ids;
    bool by_id = false;
    std::string name, prefix;
    bool region = false;
    float radius = -1;
    Vec3 center{}, low{}, high{};
    std::size_t limit = 50;
    EntityId after{};
    bool count_only = false;

    // For the field "bounds": the box of a mesh by its reference. Without it no row has bounds.
    std::function<std::optional<assets::Bounds>(std::string_view)> mesh_bounds{};

    // `args` have passed the command's shape.
    static Result<Query> parse(const Json& args, std::size_t max_page);
    // Everything but the `ids` filter.
    bool matches(const scene::World& world, EntityId id) const;
    // One entry of the answer's `entities`. The entity is alive.
    Json row(const scene::World& world, EntityId id) const;
};

}  // namespace aether::nexus
