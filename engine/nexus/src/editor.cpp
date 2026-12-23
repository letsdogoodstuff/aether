#include <algorithm>

#include "internal.h"

namespace aether::nexus {

const ComponentValue* component_in(const EntityRecord& record, ComponentType type) {
    for (const ComponentValue& c : record.components) {
        if (scene::type_of(c) == type) return &c;
    }
    return nullptr;
}

void put_component(EntityRecord& record, ComponentType type, const ComponentValue* value) {
    auto it = std::ranges::lower_bound(record.components, static_cast<std::size_t>(type), {},
                                       [](const ComponentValue& c) { return c.index(); });
    const bool present = it != record.components.end() && scene::type_of(*it) == type;
    if (value && present) *it = *value;
    else if (value) record.components.insert(it, *value);
    else if (present) record.components.erase(it);
}

std::vector<EntityId> subtree(const World& world, EntityId root) {
    std::vector<EntityId> out{root};
    for (std::size_t i = 0; i < out.size(); ++i) {
        const std::vector<EntityId> children = world.children(out[i]);
        out.insert(out.end(), children.begin(), children.end());
    }
    return out;
}

Touch& Editor::touch(EntityId id) {
    const auto [it, fresh] = touched_.try_emplace(id);
    if (fresh) it->second.before = world_.record(id);
    return it->second;
}

Result<EntityId> Editor::create(std::vector<ComponentValue> components, EntityId parent) {
    auto id = world_.create(std::move(components), parent);
    if (id) {
        Touch& t = touched_[*id];  // did not exist before
        t.written = bit(kEntitySlot);
    }
    return id;
}

Result<void> Editor::set(EntityId id, ComponentValue value, std::string_view path) {
    const ComponentType type = scene::type_of(value);
    Touch& t = touch(id);
    auto result = world_.set(id, std::move(value), path);
    if (result) t.written |= bit(type);
    return result;
}

Result<void> Editor::patch(EntityId id, std::string_view component, const Json& fields, std::string_view path) {
    Touch& t = touch(id);
    auto result = world_.patch(id, component, fields, path);
    if (result) t.written |= bit(scene::find_component(component)->type);
    return result;
}

Result<void> Editor::remove(EntityId id, ComponentType type) {
    Touch& t = touch(id);
    auto result = world_.remove(id, type);
    if (result) t.written |= bit(type);
    return result;
}

Result<void> Editor::destroy(EntityId id) {
    if (!world_.alive(id)) return fail(ErrorCode::not_found, "no such entity");
    const std::vector<EntityId> all = subtree(world_, id);
    for (const EntityId each : all) touch(each);
    auto removed = world_.destroy(id);
    if (!removed) return fail(std::move(removed.error()));
    for (const EntityId each : all) touched_[each].written |= bit(kEntitySlot);
    return {};
}

Result<void> Editor::set_parent(EntityId id, EntityId parent) {
    Touch& t = touch(id);
    auto result = world_.set_parent(id, parent);
    // Even when it is already there: the caller was told it is, and will rely on it.
    if (result) t.written |= bit(kParentSlot);
    return result;
}

void Editor::note_read(EntityId id, std::uint32_t slots) { touch(id).read |= slots; }

std::vector<Delta> Editor::deltas() const {
    std::vector<Delta> out;
    out.reserve(touched_.size());
    for (const auto& [id, t] : touched_) {
        if (!t.written) continue;
        Delta d{.id = id, .before = t.before, .after = world_.record(id)};
        if (d.before != d.after) out.push_back(std::move(d));
    }
    return out;
}

void Editor::revert() {
    std::vector<EntityRecord> upserts;
    std::vector<EntityId> removals;
    for (auto& [id, t] : touched_) {
        if (!t.written) continue;
        if (t.before) upserts.push_back(*t.before);
        else if (world_.alive(id)) removals.push_back(id);
    }
    // Restoring a state that was valid cannot fail.
    (void)world_.apply(upserts, removals);
}

}  // namespace aether::nexus
