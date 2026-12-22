#include "aether/scene/diff.h"

#include "aether/scene/schema.h"
#include "aether/scene/serialize.h"

namespace aether::scene {
namespace {

std::optional<ComponentValue> find_in(const EntityRecord& record, ComponentType type) {
    for (const ComponentValue& c : record.components) {
        if (type_of(c) == type) return c;
    }
    return std::nullopt;
}

EntityChange compare(const EntityRecord& a, const EntityRecord& b) {
    EntityChange out{.id = a.id, .parent = {}, .components = {}};
    if (a.parent != b.parent) out.parent = ParentChange{a.parent, b.parent};
    for (std::size_t i = 0; i < kComponentTypeCount; ++i) {
        const auto type = static_cast<ComponentType>(i);
        ComponentChange change{.type = type, .before = find_in(a, type), .after = find_in(b, type), .fields = {}};
        if (change.before == change.after) continue;
        if (change.before && change.after) {
            for (const FieldSchema& f : schema_of(type).fields) {
                if (f.get(*change.before) != f.get(*change.after)) change.fields.push_back(f.name);
            }
        }
        out.components.push_back(std::move(change));
    }
    return out;
}

}  // namespace

SceneDiff diff(const Snapshot& before, const Snapshot& after) {
    SceneDiff out;
    const auto& a = before.records();
    const auto& b = after.records();
    std::size_t i = 0;
    std::size_t j = 0;
    while (i < a.size() || j < b.size()) {
        if (j == b.size() || (i < a.size() && a[i]->id < b[j]->id)) {
            out.removed.push_back(*a[i++]);
        } else if (i == a.size() || b[j]->id < a[i]->id) {
            out.added.push_back(*b[j++]);
        } else {
            if (a[i] != b[j]) {
                EntityChange change = compare(*a[i], *b[j]);
                if (change.parent || !change.components.empty()) out.changed.push_back(std::move(change));
            }
            ++i;
            ++j;
        }
    }
    return out;
}

Json to_json(const SceneDiff& difference) {
    Json added = Json::make_array();
    for (const EntityRecord& r : difference.added) added.push(record_to_json(r));
    Json removed = Json::make_array();
    for (const EntityRecord& r : difference.removed) removed.push(record_to_json(r));
    const auto parent = [](EntityId id) { return id ? Json(to_string(id)) : Json(); };
    Json changed = Json::make_array();
    for (const EntityChange& change : difference.changed) {
        Json entity = Json::make_object();
        entity.set("id", to_string(change.id));
        if (change.parent) {
            entity.set("parent", Json::make_object()
                                     .set("before", parent(change.parent->before))
                                     .set("after", parent(change.parent->after)));
        }
        Json components = Json::make_object();
        for (const ComponentChange& c : change.components) {
            Json item = Json::make_object();
            item.set("before", c.before ? component_to_json(*c.before) : Json());
            item.set("after", c.after ? component_to_json(*c.after) : Json());
            if (!c.fields.empty()) {
                Json fields = Json::make_array();
                for (const std::string_view name : c.fields) fields.push(name);
                item.set("fields", std::move(fields));
            }
            components.set(schema_of(c.type).name, std::move(item));
        }
        entity.set("components", std::move(components));
        changed.push(std::move(entity));
    }
    Json out = Json::make_object();
    out.set("added", std::move(added)).set("removed", std::move(removed)).set("changed", std::move(changed));
    return out;
}

}  // namespace aether::scene
