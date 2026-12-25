#pragma once

// The component schema registry: the single source for validation, JSON read and write, and
// discovery.

#include <optional>
#include <span>
#include <string_view>
#include <variant>
#include <vector>

#include "aether/core/error.h"
#include "aether/scene/components.h"

namespace aether::scene {

enum class FieldType : std::uint8_t { boolean, number, string, asset, enumeration, vec3, color, rotation, json, list };

// number -> float; string, asset, enumeration -> std::string; vec3, color -> Vec3; rotation -> Quat; json -> Json (an object); list -> Json (an array).
using FieldValue = std::variant<bool, float, std::string, Vec3, Quat, Json>;

struct FieldSchema {
    std::string_view name;
    FieldType type{};
    std::string_view unit;              // "", "m", "rad", "lx", "lm", "cd/m2", "EV100"
    std::optional<float> min;           // inclusive; per element for vec3 and color
    std::optional<float> max;
    std::vector<std::string_view> enum_values;
    std::string_view doc;
    FieldValue default_value;
    FieldValue (*get)(const ComponentValue&) = nullptr;
    void (*set)(ComponentValue&, const FieldValue&) = nullptr;  // unchecked; alternative must match `type`
};

struct ComponentSchema {
    ComponentType type{};
    std::string_view name;
    std::string_view doc;
    std::vector<FieldSchema> fields;
    // Rules between fields; null if there are none.
    void (*check)(const ComponentValue&, std::string_view path, Errors&) = nullptr;
};

std::span<const ComponentSchema> component_schemas();  // indexed by ComponentType
const ComponentSchema& schema_of(ComponentType type);
const ComponentSchema* find_component(std::string_view name);
ComponentValue default_component(ComponentType type);

// Appends one error per invalid field; `path` is the path of the component.
void validate_component(const ComponentValue& value, std::string_view path, Errors& errors);
// Canonical stored form: rotations are normalised. Call on valid values only.
void canonicalize_component(ComponentValue& value);

// Which fields are written. What `not_default` leaves out is what component_from_json fills in over default_component(), to the bit.
enum class Fields : std::uint8_t { all, not_default };

// In schema order. With `not_default` a component of nothing but defaults is an empty object.
Json component_to_json(const ComponentValue& value, Fields which = Fields::all);

// Applies the fields present in `json` over `base`; absent fields keep their value. Unknown
// fields are errors. Returns the validated result, or every error found.
// Accepted forms: vec3 [x,y,z]; color [r,g,b] linear or {"srgb":"#rrggbb"}; angles (unit rad) a
// number, {"rad":n} or {"deg":n}; rotation [x,y,z,w], or {"deg":[x,y,z]} / {"rad":[x,y,z]} Euler
// angles applied about fixed X, then Y, then Z.
Result<ComponentValue> component_from_json(ComponentValue base, const Json& json, std::string_view path);

Json describe_component(ComponentType type);
Json describe_components();

}  // namespace aether::scene
