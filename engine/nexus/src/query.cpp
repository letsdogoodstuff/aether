#include "query.h"

#include <algorithm>
#include <cmath>

#include "aether/scene/schema.h"

namespace aether::nexus {
namespace {

using scene::ComponentType;
using scene::ComponentValue;
using scene::World;

std::string text_of(const Json& args, std::string_view key) {
    const Json* v = args.find(key);
    return v && v->as_string() ? *v->as_string() : std::string();
}

// '*' matches any run of characters, '?' any one.
bool glob(std::string_view pattern, std::string_view text) {
    std::size_t p = 0, t = 0, star = std::string_view::npos, resume = 0;
    while (t < text.size()) {
        if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            resume = t;
        } else if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == text[t])) {
            ++p;
            ++t;
        } else if (star != std::string_view::npos) {
            p = star + 1;
            t = ++resume;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') ++p;
    return p == pattern.size();
}

// "Component" or "Component.field" (and, for conditions, ".x", ".y", ".z").
Result<std::pair<const scene::ComponentSchema*, std::vector<std::string>>> split_field(const std::string& text,
                                                                                      const std::string& path) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    for (;;) {
        const std::size_t end = text.find('.', start);
        parts.push_back(text.substr(start, end - start));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    const scene::ComponentSchema* schema = scene::find_component(parts[0]);
    if (!schema) return fail(ErrorCode::invalid_value, "unknown component in '" + text.substr(0, 100) + "'", path);
    if (parts.size() > 1 && std::ranges::none_of(schema->fields, [&](const auto& f) { return f.name == parts[1]; })) {
        return fail(ErrorCode::invalid_value, "unknown field in '" + text.substr(0, 100) + "'", path);
    }
    parts.erase(parts.begin());
    return std::pair{schema, parts};
}

bool compare(const QueryCondition& c, const Json& actual) {
    const bool equal = actual == c.value;
    if (c.op == "eq") return equal;
    if (c.op == "ne") return !equal;
    if (c.op == "contains") {
        const std::string* a = actual.as_string();
        const std::string* b = c.value.as_string();
        return a && b && a->contains(*b);
    }
    const auto a = actual.as_number();
    const auto b = c.value.as_number();
    if (!a || !b) return false;
    // Fields are floats; compare in float so that "eq 0.1" and "le 0.1" agree.
    const float x = static_cast<float>(*a), y = static_cast<float>(*b);
    if (c.op == "lt") return x < y;
    if (c.op == "le") return x <= y;
    if (c.op == "gt") return x > y;
    return x >= y;
}

bool satisfies(const scene::World& world, EntityId id, const QueryCondition& c) {
    const auto value = world.component(id, c.type);
    if (!value) return false;
    const Json fields = scene::component_to_json(*value);
    const Json* field = fields.find(c.field);
    if (c.element >= 0) {
        const Json::Array* array = field->as_array();
        if (!array || static_cast<std::size_t>(c.element) >= array->size()) return false;
        field = &(*array)[static_cast<std::size_t>(c.element)];
    }
    // Vectors compare element by element, in float.
    if (const Json::Array* a = field->as_array()) {
        const Json::Array* b = c.value.as_array();
        bool equal = b && a->size() == b->size();
        for (std::size_t i = 0; equal && i < a->size(); ++i) {
            const auto x = (*a)[i].as_number(), y = (*b)[i].as_number();
            equal = x && y && !(static_cast<float>(*x) < static_cast<float>(*y)) &&
                    !(static_cast<float>(*y) < static_cast<float>(*x));
        }
        return c.op == "eq" ? equal : c.op == "ne" && !equal;
    }
    if (field->as_number() && c.value.as_number() && (c.op == "eq" || c.op == "ne")) {
        const bool equal = static_cast<float>(*field->as_number()) >= static_cast<float>(*c.value.as_number()) &&
                           static_cast<float>(*field->as_number()) <= static_cast<float>(*c.value.as_number());
        return equal == (c.op == "eq");
    }
    return compare(c, *field);
}

Vec3 vec(const Json& v) {
    const Json::Array& a = *v.as_array();
    return {static_cast<float>(*a[0].as_number()), static_cast<float>(*a[1].as_number()),
            static_cast<float>(*a[2].as_number())};
}

}  // namespace

std::optional<assets::Bounds> bounds_in_world(const scene::World& world, EntityId id,
                                              const std::function<std::optional<assets::Bounds>(std::string_view)>& mesh_bounds) {
    std::optional<assets::Bounds> out;
    std::vector<EntityId> open{id};
    while (!open.empty()) {
        const EntityId at = open.back();
        open.pop_back();
        for (const EntityId child : world.children(at)) open.push_back(child);
        const auto* renderer = world.get<scene::MeshRenderer>(at);
        if (!renderer) continue;
        const auto box = mesh_bounds(renderer->mesh);
        if (!box) continue;
        const Mat4 m = *world.world_transform(at);
        const float centre[3]{(box->min.x + box->max.x) / 2, (box->min.y + box->max.y) / 2, (box->min.z + box->max.z) / 2};
        const float half[3]{(box->max.x - box->min.x) / 2, (box->max.y - box->min.y) / 2, (box->max.z - box->min.z) / 2};
        float low[3], high[3];
        for (std::size_t row = 0; row < 3; ++row) {
            float c = m.m[12 + row], h = 0;
            for (std::size_t column = 0; column < 3; ++column) {
                c += m.m[column * 4 + row] * centre[column];
                h += std::fabs(m.m[column * 4 + row]) * half[column];
            }
            low[row] = c - h;
            high[row] = c + h;
        }
        if (!out) out = assets::Bounds{{low[0], low[1], low[2]}, {high[0], high[1], high[2]}};
        out->min = {std::min(out->min.x, low[0]), std::min(out->min.y, low[1]), std::min(out->min.z, low[2])};
        out->max = {std::max(out->max.x, high[0]), std::max(out->max.y, high[1]), std::max(out->max.z, high[2])};
    }
    return out;
}

Json box_json(const assets::Bounds& b) {
    const auto three = [](float x, float y, float z) { return Json(Json::Array{x, y, z}); };
    return Json(Json::Object{{"min", three(b.min.x, b.min.y, b.min.z)}, {"max", three(b.max.x, b.max.y, b.max.z)},
                             {"size", three(b.max.x - b.min.x, b.max.y - b.min.y, b.max.z - b.min.z)}});
}

Result<Query> Query::parse(const Json& args, std::size_t max_page) {
    Query q;
    Errors errors;
    if (const Json* v = args.find("with")) {
        for (const Json& each : *v->as_array()) q.with.push_back(scene::find_component(*each.as_string())->type);
    }
    if (const Json* v = args.find("where")) {
        const Json::Array& list = *v->as_array();
        for (std::size_t i = 0; i < list.size(); ++i) {
            const std::string at = index_path("where", i);
            auto split = split_field(text_of(list[i], "field"), at + ".field");
            if (!split) {
                add_error(errors, std::move(split.error().front()));
                continue;
            }
            auto& [schema, parts] = *split;
            int element = -1;
            if (parts.size() == 2) {
                element = parts[1] == "x" ? 0 : parts[1] == "y" ? 1 : parts[1] == "z" ? 2 : parts[1] == "w" ? 3 : -1;
            }
            if (parts.empty() || parts.size() > 2 || (parts.size() == 2 && element < 0)) {
                add_error(errors, {.code = ErrorCode::invalid_value, .message = "expected Component.field",
                                   .path = at + ".field"});
                continue;
            }
            q.conditions.push_back({schema->type, parts[0], element, text_of(list[i], "op"), *list[i].find("value")});
        }
    }
    if (const Json* v = args.find("fields")) {
        for (std::size_t i = 0; i < v->as_array()->size(); ++i) {
            const std::string& field = *(*v->as_array())[i].as_string();
            if (field != "path" && field != "parent" && field != "children" && field != "world_position" && field != "bounds") {
                auto split = split_field(field, index_path("fields", i));
                if (!split || split->second.size() > 1) {
                    add_error(errors, {.code = ErrorCode::invalid_value,
                                       .message = "expected path, parent, children, world_position, bounds, Component or "
                                                  "Component.field",
                                       .path = index_path("fields", i), .got = summarize(Json(field))});
                    continue;
                }
            }
            q.fields.push_back(field);
        }
    }
    if (!errors.empty()) return fail(std::move(errors));
    if (const Json* v = args.find("ids")) {
        q.by_id = true;
        for (const Json& each : *v->as_array()) q.ids.push_back(*each.as_string());
    }
    q.name = text_of(args, "name");
    q.prefix = text_of(args, "path_prefix");
    while (q.prefix.ends_with('/')) q.prefix.pop_back();
    if (const Json* r = args.find("region")) {
        q.region = true;
        if (r->find("center") && r->find("radius") && !r->find("min") && !r->find("max")) {
            q.center = vec(*r->find("center"));
            q.radius = static_cast<float>(*r->find("radius")->as_number());
        } else if (r->find("min") && r->find("max") && !r->find("center") && !r->find("radius")) {
            q.low = vec(*r->find("min"));
            q.high = vec(*r->find("max"));
        } else {
            return fail(ErrorCode::invalid_value, "give center and radius, or min and max", "region");
        }
    }
    if (const Json* v = args.find("limit")) q.limit = static_cast<std::size_t>(*v->as_number());
    q.limit = std::min(q.limit, max_page);
    if (const Json* v = args.find("after")) {
        const auto parsed = parse_entity_id(*v->as_string());
        if (!parsed) return fail(ErrorCode::invalid_value, "after is the next_after of the previous page", "after");
        q.after = *parsed;
    }
    q.count_only = args.find("count_only") && *args.find("count_only")->as_bool();
    return q;
}

bool Query::matches(const World& world, EntityId id) const {
    for (const ComponentType type : with) {
        if (!world.component(id, type)) return false;
    }
    if (!name.empty()) {
        const auto* n = world.get<scene::Name>(id);
        if (!n || !glob(name, n->value)) return false;
    }
    if (!prefix.empty()) {
        const auto path = world.path(id);
        if (!path || !path->starts_with(prefix) || (path->size() > prefix.size() && (*path)[prefix.size()] != '/')) {
            return false;
        }
    }
    if (region) {
        const Mat4 m = *world.world_transform(id);
        const Vec3 p{m.m[12], m.m[13], m.m[14]};
        if (radius >= 0) {
            const float x = p.x - center.x, y = p.y - center.y, z = p.z - center.z;
            if (!(x * x + y * y + z * z <= radius * radius)) return false;
        } else if (!(p.x >= low.x && p.x <= high.x && p.y >= low.y && p.y <= high.y && p.z >= low.z && p.z <= high.z)) {
            return false;
        }
    }
    return std::ranges::all_of(conditions, [&](const QueryCondition& c) { return satisfies(world, id, c); });
}

Json Query::row(const World& world, EntityId id) const {
    const scene::EntityRecord record = *world.record(id);
    Json out = Json::make_object();
    out.set("id", to_string(id));
    if (const auto path = world.path(id)) out.set("path", *path);
    if (record.parent) out.set("parent", to_string(record.parent));
    if (fields.empty()) {
        Json has = Json::make_array();
        for (const ComponentValue& c : record.components) has.push(scene::schema_of(scene::type_of(c)).name);
        out.set("has", std::move(has));
        return out;
    }
    Json components = Json::make_object();
    for (const std::string& field : fields) {
        if (field == "path" || field == "parent") continue;
        if (field == "bounds") {
            if (mesh_bounds)
                if (const auto box = bounds_in_world(world, id, mesh_bounds)) out.set("bounds", box_json(*box));
            continue;
        }
        if (field == "children") {
            Json children = Json::make_array();
            for (const EntityId child : world.children(id)) children.push(to_string(child));
            out.set("children", std::move(children));
            continue;
        }
        if (field == "world_position") {
            const Mat4 m = *world.world_transform(id);
            out.set("world_position", Json(Json::Array{m.m[12], m.m[13], m.m[14]}));
            continue;
        }
        const std::size_t dot = field.find('.');
        const std::string component = field.substr(0, dot);
        const ComponentType type = scene::find_component(component)->type;
        const auto value = world.component(id, type);
        if (!value) continue;
        const Json full = scene::component_to_json(*value);
        if (dot == std::string::npos) {
            components.set(component, full);
        } else {
            Json part = components.find(component) ? *components.find(component) : Json::make_object();
            part.set(field.substr(dot + 1), *full.find(field.substr(dot + 1)));
            components.set(component, std::move(part));
        }
    }
    out.set("components", std::move(components));
    return out;
}

}  // namespace aether::nexus
