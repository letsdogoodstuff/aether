#include "aether/nexus/shape.h"

#include <algorithm>
#include <cmath>
#include <format>

#include "aether/scene/schema.h"

namespace aether::nexus {
namespace shape {
namespace {
Shape make(ShapeKind kind, std::string doc) {
    Shape out;
    out.kind = kind;
    out.doc = std::move(doc);
    return out;
}
}  // namespace
Shape any(std::string doc) { return make(ShapeKind::any, std::move(doc)); }
Shape boolean(std::string doc) { return make(ShapeKind::boolean, std::move(doc)); }
Shape integer(std::string doc, std::optional<double> min, std::optional<double> max) {
    Shape out = make(ShapeKind::integer, std::move(doc));
    out.min = min;
    out.max = max;
    return out;
}
Shape number(std::string doc, std::optional<double> min, std::optional<double> max) {
    Shape out = integer(std::move(doc), min, max);
    out.kind = ShapeKind::number;
    return out;
}
Shape string(std::string doc, std::optional<double> max_bytes) {
    Shape out = make(ShapeKind::string, std::move(doc));
    out.max = max_bytes;
    return out;
}
Shape one_of(std::vector<std::string> values, std::string doc) {
    Shape out = make(ShapeKind::string, std::move(doc));
    out.values = std::move(values);
    return out;
}
Shape array(Shape item, std::string doc, std::optional<double> min, std::optional<double> max) {
    Shape out = make(ShapeKind::array, std::move(doc));
    out.items.push_back(std::move(item));
    out.min = min;
    out.max = max;
    return out;
}
Shape object(std::vector<Field> fields, std::string doc) {
    Shape out = make(ShapeKind::object, std::move(doc));
    out.fields = std::move(fields);
    return out;
}
Shape map(std::string doc) { return make(ShapeKind::map, std::move(doc)); }
Shape components(std::string doc) { return make(ShapeKind::components, std::move(doc)); }
Shape component_name(std::string doc) { return make(ShapeKind::component_name, std::move(doc)); }
}  // namespace shape

namespace {

std::string_view kind_name(ShapeKind kind) {
    switch (kind) {
        case ShapeKind::any: return "any";
        case ShapeKind::boolean: return "boolean";
        case ShapeKind::integer: return "integer";
        case ShapeKind::number: return "number";
        case ShapeKind::string:
        case ShapeKind::component_name: return "string";
        case ShapeKind::array: return "array";
        case ShapeKind::object:
        case ShapeKind::map:
        case ShapeKind::components: return "object";
    }
    return "any";
}

std::string component_names() {
    std::string out;
    for (const scene::ComponentSchema& schema : scene::component_schemas()) {
        if (!out.empty()) out += ", ";
        out += schema.name;
    }
    return out;
}

}  // namespace

void validate(const Shape& s, const Json& value, std::string_view path, Errors& errors) {
    const auto report = [&](std::string message, std::string hint = {}) {
        add_error(errors, {.code = ErrorCode::invalid_value, .message = std::move(message), .path = std::string(path),
                           .got = summarize(value), .hint = std::move(hint)});
    };
    const auto wrong_type = [&] {
        report(std::format("expected {} {}", s.kind == ShapeKind::array || kind_name(s.kind) == "integer" ||
                                                     kind_name(s.kind) == "object" ? "an" : "a",
                           kind_name(s.kind)));
    };
    const auto check_range = [&](double v, std::string_view what) {
        if ((s.min && v < *s.min) || (s.max && v > *s.max)) {
            std::string range = s.min && s.max ? std::format("between {} and {}", *s.min, *s.max)
                                : s.min        ? std::format("at least {}", *s.min)
                                               : std::format("at most {}", *s.max);
            add_error(errors, {.code = s.max && v > *s.max ? ErrorCode::limit_exceeded : ErrorCode::invalid_value,
                               .message = std::format("{} must be {}", what, range), .path = std::string(path),
                               .got = summarize(value)});
        }
    };
    switch (s.kind) {
        case ShapeKind::any: return;
        case ShapeKind::boolean:
            if (!value.as_bool()) wrong_type();
            return;
        case ShapeKind::integer:
        case ShapeKind::number: {
            const auto v = value.as_number();
            if (!v || !std::isfinite(*v) || (s.kind == ShapeKind::integer && std::floor(*v) < *v)) return wrong_type();
            // Handlers convert to integers and floats; these keep every conversion defined.
            if (std::fabs(*v) > (s.kind == ShapeKind::integer ? 9.007199254740992e15 : 1e30)) {
                return report("number is too large");
            }
            check_range(*v, "value");
            return;
        }
        case ShapeKind::string: {
            const std::string* v = value.as_string();
            if (!v) return wrong_type();
            if (s.max && static_cast<double>(v->size()) > *s.max) return report("string is too long");
            if (!s.values.empty() && std::ranges::find(s.values, *v) == s.values.end()) {
                std::string options;
                for (const std::string& option : s.values) {
                    if (!options.empty()) options += ", ";
                    options += option;
                }
                report("not a known value", "One of: " + options);
            }
            return;
        }
        case ShapeKind::component_name: {
            const std::string* v = value.as_string();
            if (!v) return wrong_type();
            if (!scene::find_component(*v)) report("unknown component", "One of: " + component_names());
            return;
        }
        case ShapeKind::array: {
            const Json::Array* array = value.as_array();
            if (!array) return wrong_type();
            check_range(static_cast<double>(array->size()), "item count");
            if (s.items.empty() || s.items.front().kind == ShapeKind::any) return;
            for (std::size_t i = 0; i < array->size() && errors.size() < kMaxErrors; ++i) {
                validate(s.items.front(), (*array)[i], index_path(path, i), errors);
            }
            return;
        }
        case ShapeKind::map:
            if (!value.as_object()) wrong_type();
            return;
        case ShapeKind::components: {
            const Json::Object* object = value.as_object();
            if (!object) return wrong_type();
            for (const auto& [key, item] : *object) {
                if (!scene::find_component(key)) {
                    add_error(errors, {.code = ErrorCode::invalid_value, .message = "unknown component",
                                       .path = join_path(path, key), .hint = "One of: " + component_names()});
                }
            }
            return;
        }
        case ShapeKind::object: {
            const Json::Object* object = value.as_object();
            if (!object) return wrong_type();
            for (const auto& [key, item] : *object) {
                const auto field = std::ranges::find(s.fields, key, &Field::name);
                if (field == s.fields.end()) {
                    std::string names;
                    for (const Field& f : s.fields) {
                        if (!names.empty()) names += ", ";
                        names += f.name;
                    }
                    add_error(errors, {.code = ErrorCode::invalid_value, .message = "unknown key",
                                       .path = join_path(path, key),
                                       .hint = names.empty() ? "No keys are accepted here" : "Keys: " + names});
                } else {
                    validate(field->shape, item, join_path(path, key), errors);
                }
            }
            for (const Field& f : s.fields) {
                if (f.required && !value.find(f.name)) {
                    add_error(errors, {.code = ErrorCode::invalid_value, .message = "required key is missing",
                                       .path = join_path(path, f.name), .hint = f.shape.doc});
                }
            }
            return;
        }
    }
}

namespace {

Json components_schema() {
    Json properties = Json::make_object();
    for (const scene::ComponentSchema& component : scene::component_schemas()) {
        Json fields = Json::make_object();
        for (const scene::FieldSchema& f : component.fields) {
            Json out = Json::make_object();
            std::string doc(f.doc);
            if (!f.unit.empty()) doc += std::format(" ({})", f.unit);
            const auto limit = [&](std::string_view low, std::string_view high) {
                if (f.min) out.set(low, *f.min);
                if (f.max) out.set(high, *f.max);
            };
            switch (f.type) {
                case scene::FieldType::boolean: out.set("type", "boolean"); break;
                case scene::FieldType::json: out.set("type", "object"); break;
                case scene::FieldType::list: out.set("type", "array"); break;
                case scene::FieldType::number:
                    if (f.unit == "rad") doc += "; a number or {\"deg\":n}";
                    else out.set("type", "number");
                    limit("minimum", "maximum");
                    break;
                case scene::FieldType::string:
                case scene::FieldType::asset: out.set("type", "string"); break;
                case scene::FieldType::enumeration: {
                    out.set("type", "string");
                    Json values = Json::make_array();
                    for (const std::string_view v : f.enum_values) values.push(v);
                    out.set("enum", std::move(values));
                    break;
                }
                case scene::FieldType::vec3: out.set("type", "array"); doc += "; [x,y,z]"; break;
                case scene::FieldType::color: doc += "; linear [r,g,b] in 0..1, or {\"srgb\":\"#rrggbb\"}"; break;
                case scene::FieldType::rotation:
                    doc += "; quaternion [x,y,z,w], or Euler {\"deg\":[x,y,z]} applied X then Y then Z";
                    break;
            }
            out.set("description", std::move(doc));
            fields.set(f.name, std::move(out));
        }
        Json out = Json::make_object();
        out.set("type", "object").set("description", component.doc).set("properties", std::move(fields));
        out.set("additionalProperties", false);
        properties.set(component.name, std::move(out));
    }
    Json out = Json::make_object();
    out.set("type", "object").set("properties", std::move(properties)).set("additionalProperties", false);
    return out;
}

}  // namespace

Json to_json_schema(const Shape& s) {
    Json out = Json::make_object();
    if (s.kind == ShapeKind::components) out = components_schema();
    else if (s.kind != ShapeKind::any) out.set("type", kind_name(s.kind));
    if (!s.doc.empty()) out.set("description", s.doc);
    if (!s.values.empty()) {
        Json values = Json::make_array();
        for (const std::string& v : s.values) values.push(v);
        out.set("enum", std::move(values));
    }
    if (s.kind == ShapeKind::component_name) {
        Json values = Json::make_array();
        for (const scene::ComponentSchema& c : scene::component_schemas()) values.push(c.name);
        out.set("enum", std::move(values));
    }
    const bool array = s.kind == ShapeKind::array;
    const auto limit = [&](std::string_view key, double v) {
        if (array || s.kind == ShapeKind::integer) out.set(key, static_cast<std::int64_t>(v));
        else out.set(key, v);
    };
    if (s.min) limit(array ? "minItems" : "minimum", *s.min);
    if (s.max && s.kind == ShapeKind::string) out.set("maxLength", static_cast<std::int64_t>(*s.max));
    else if (s.max) limit(array ? "maxItems" : "maximum", *s.max);
    if (array && !s.items.empty()) out.set("items", to_json_schema(s.items.front()));
    if (s.kind == ShapeKind::object) {
        Json properties = Json::make_object();
        Json required = Json::make_array();
        for (const Field& f : s.fields) {
            properties.set(f.name, to_json_schema(f.shape));
            if (f.required) required.push(f.name);
        }
        out.set("properties", std::move(properties));
        if (!required.as_array()->empty()) out.set("required", std::move(required));
        out.set("additionalProperties", false);
    }
    return out;
}

std::string help_text(const Shape& s, int indent) {
    std::string out;
    for (const Field& f : s.fields) {
        std::string type(f.shape.kind == ShapeKind::components ? "components" : kind_name(f.shape.kind));
        if (!f.shape.values.empty()) {
            type.clear();
            for (const std::string& v : f.shape.values) type += (type.empty() ? "" : "|") + v;
        }
        out += std::format("{:{}}{} <{}>{}  {}\n", "", indent, f.name, type, f.required ? " (required)" : "",
                           f.shape.doc);
        if (f.shape.kind == ShapeKind::object) out += help_text(f.shape, indent + 2);
        if (f.shape.kind == ShapeKind::array && !f.shape.items.empty()) out += help_text(f.shape.items[0], indent + 2);
    }
    return out;
}

}  // namespace aether::nexus
