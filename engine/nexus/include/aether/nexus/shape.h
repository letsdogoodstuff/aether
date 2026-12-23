#pragma once

// A small schema language for command arguments and results. One description yields validation,
// JSON Schema (for MCP) and help text.

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "aether/core/error.h"

namespace aether::nexus {

enum class ShapeKind : std::uint8_t {
    any,
    boolean,
    integer,
    number,
    string,
    array,
    object,          // fixed fields; unknown keys are errors
    map,             // any keys
    components,      // {"Transform": {...}, ...}; fields are checked by the scene schema
    component_name,  // one component type name
};

struct Field;

struct Shape {
    ShapeKind kind = ShapeKind::any;
    std::string doc{};
    std::vector<std::string> values{};  // allowed strings
    std::optional<double> min{};        // numbers: inclusive; arrays: item count
    std::optional<double> max{};
    std::vector<Shape> items{};         // array element shape, at most one
    std::vector<Field> fields{};
};

struct Field {
    std::string name;
    Shape shape;
    bool required = false;
};

namespace shape {
Shape any(std::string doc);
Shape boolean(std::string doc);
Shape integer(std::string doc, std::optional<double> min = {}, std::optional<double> max = {});
Shape number(std::string doc, std::optional<double> min = {}, std::optional<double> max = {});
Shape string(std::string doc, std::optional<double> max_bytes = {});
Shape one_of(std::vector<std::string> values, std::string doc);
Shape array(Shape item, std::string doc, std::optional<double> min = {}, std::optional<double> max = {});
Shape object(std::vector<Field> fields, std::string doc = {});
Shape map(std::string doc);
Shape components(std::string doc);
Shape component_name(std::string doc);
}  // namespace shape

// Appends one error per problem.
void validate(const Shape& shape, const Json& value, std::string_view path, Errors& errors);
// JSON Schema 2020-12.
Json to_json_schema(const Shape& shape);
// Indented "name  type  required  doc" lines.
std::string help_text(const Shape& shape, int indent = 2);

}  // namespace aether::nexus
