#include "aether/scene/world.h"

#include <algorithm>
#include <cmath>
#include <atomic>
#include <array>
#include <entt/entt.hpp>
#include <exception>
#include <format>
#include <unordered_map>
#include <unordered_set>

#include "aether/scene/schema.h"

namespace aether::scene {
namespace {

// 64-bit: EnTT's default 32-bit handles alias beyond 1,048,575 live entities.
enum class Handle : std::uint64_t {};
using Registry = entt::basic_registry<Handle>;

struct Node {
    EntityId id{};
    EntityId parent{};
    std::vector<EntityId> children;  // unordered, so removal is O(1)
    std::size_t index_in_parent = 0;
    std::array<std::uint64_t, kComponentTypeCount> versions{};
    std::uint64_t structure = 0;
    std::shared_ptr<const EntityRecord> cache;  // the current record, if built since the last change
};

struct NameKey {
    EntityId parent;
    std::string name;
    friend bool operator==(const NameKey&, const NameKey&) = default;
};
struct NameHash {
    std::size_t operator()(const NameKey& key) const {
        return std::hash<std::string>{}(key.name) ^ (std::hash<EntityId>{}(key.parent) * 0x9E3779B97F4A7C15ull);
    }
};
using NameIndex = std::unordered_map<NameKey, EntityId, NameHash>;

// Calls fn with std::type_identity<T> for the component type.
template <std::size_t I = 0, class F>
decltype(auto) with_type(ComponentType type, F&& fn) {
    using T = std::variant_alternative_t<I, ComponentValue>;
    if constexpr (I + 1 < kComponentTypeCount) {
        if (static_cast<std::size_t>(type) != I) return with_type<I + 1>(type, std::forward<F>(fn));
    }
    return fn(std::type_identity<T>{});
}

ComponentType type_at(std::size_t i) { return static_cast<ComponentType>(i); }

const ComponentValue* find_in(const EntityRecord& record, ComponentType type) {
    for (const ComponentValue& c : record.components) {
        if (type_of(c) == type) return &c;
    }
    return nullptr;
}

const std::string* name_in(const EntityRecord& record) {
    const ComponentValue* c = find_in(record, ComponentType::name);
    return c ? &std::get<Name>(*c).value : nullptr;
}

// Puts components in type order and canonical form. False on duplicates or invalid values.
void prepare(std::vector<ComponentValue>& components, std::string_view path, Errors& errors) {
    std::ranges::stable_sort(components, {}, [](const ComponentValue& c) { return c.index(); });
    for (std::size_t i = 0; i < components.size(); ++i) {
        const std::string_view name = schema_of(type_of(components[i])).name;
        if (i > 0 && components[i].index() == components[i - 1].index()) {
            add_error(errors, {.code = ErrorCode::invalid_value,
                               .message = "component given twice",
                               .path = join_path(path, name)});
            continue;
        }
        const std::size_t before = errors.size();
        validate_component(components[i], join_path(path, name), errors);
        if (errors.size() == before) canonicalize_component(components[i]);
    }
}

Error duplicate_path(std::string path, const std::string& name, EntityId other) {
    return {.code = ErrorCode::invalid_value,
            .message = std::format("a sibling is already named '{}'", name.substr(0, 255)),
            .path = std::move(path),
            .got = summarize(Json(name)),
            .hint = other ? "It is " + to_string(other) + ". Change that one with entity.set or entity.patch, or choose another name" : "Names must be unique among siblings"};
}

Error too_deep(std::string path) {
    return {.code = ErrorCode::limit_exceeded,
            .message = std::format("hierarchy would be deeper than {}", kMaxHierarchyDepth),
            .path = std::move(path)};
}

Error over_limit(std::size_t limit) {
    return {.code = ErrorCode::limit_exceeded,
            .message = std::format("a world holds at most {} entities", limit),
            .path = "entities"};
}

Error no_entity(EntityId id, std::string path = {}) {
    return {.code = ErrorCode::not_found, .message = "no such entity", .path = std::move(path),
            .got = Json(to_string(id))};
}

}  // namespace

struct World::Impl {
    Registry registry;
    std::unordered_map<EntityId, Handle> ids;
    NameIndex names;
    std::vector<EntityId> roots;
    const std::uint64_t lineage = next_lineage();
    static std::uint64_t next_lineage() {
        static std::atomic<std::uint64_t> last{0};
        return ++last;
    }
    std::uint64_t revision = 0;
    std::vector<Change> changes;   // ascending by revision
    std::uint64_t changes_from = 0;  // the list holds everything after this revision
    std::size_t limit = kMaxEntities;
    std::shared_ptr<IdAllocator> allocator = std::make_shared<IdAllocator>();

    Node* node(EntityId id) {
        const auto it = ids.find(id);
        return it == ids.end() ? nullptr : &registry.get<Node>(it->second);
    }
    Handle handle(EntityId id) const { return ids.at(id); }

    const std::string* name_of(EntityId id) const {
        const Name* name = registry.try_get<Name>(handle(id));
        return name ? &name->value : nullptr;
    }

    std::vector<EntityId>& children_of(EntityId parent) { return parent ? node(parent)->children : roots; }

    // Links a detached node under its `parent` field and indexes its name.
    void attach(EntityId id) {
        Node& n = *node(id);
        auto& siblings = children_of(n.parent);
        n.index_in_parent = siblings.size();
        siblings.push_back(id);
        if (const std::string* name = name_of(id)) names[{n.parent, *name}] = id;
    }

    void detach(EntityId id) {
        Node& n = *node(id);
        if (const std::string* name = name_of(id)) names.erase({n.parent, *name});
        auto& siblings = children_of(n.parent);
        const EntityId last = siblings.back();
        siblings[n.index_in_parent] = last;
        node(last)->index_in_parent = n.index_in_parent;
        siblings.pop_back();
    }

    Node& add_node(EntityId id, EntityId parent) {
        const Handle e = registry.create();
        ids.emplace(id, e);
        Node& n = registry.emplace<Node>(e);
        n.id = id;
        n.parent = parent;
        n.structure = revision;
        note(id, 0, true);
        return n;
    }

    // Appends to the list of changes, dropping its older half when it has grown long.
    void note(EntityId id, std::uint32_t components, bool structure) {
        if (!changes.empty()) {
            Change& last = changes.back();
            if (last.revision == revision && last.id == id) {
                last.components |= components;
                last.structure |= structure;
                return;
            }
        }
        if (changes.size() >= std::max<std::size_t>(1 << 16, 4 * ids.size())) {
            const auto half = changes.begin() + static_cast<std::ptrdiff_t>(changes.size() / 2);
            changes_from = std::prev(half)->revision;
            changes.erase(changes.begin(), half);
        }
        changes.push_back({revision, id, components, structure});
    }

    void erase_node(EntityId id) {
        note(id, 0, true);
        const auto it = ids.find(id);
        registry.destroy(it->second);
        ids.erase(it);
    }

    void put(Handle e, const ComponentValue& value) {
        std::visit([&](const auto& c) { registry.emplace_or_replace<std::decay_t<decltype(c)>>(e, c); }, value);
    }
    void erase(Handle e, ComponentType type) {
        with_type(type, [&]<class T>(std::type_identity<T>) { registry.remove<T>(e); });
    }
    const void* raw(Handle e, ComponentType type) const {
        return with_type(type, [&]<class T>(std::type_identity<T>) -> const void* { return registry.try_get<T>(e); });
    }
    std::optional<ComponentValue> value(Handle e, ComponentType type) const {
        return with_type(type, [&]<class T>(std::type_identity<T>) -> std::optional<ComponentValue> {
            if (const T* c = registry.try_get<T>(e)) return ComponentValue(*c);
            return std::nullopt;
        });
    }

    EntityRecord build_record(Handle e) const {
        const Node& n = registry.get<Node>(e);
        EntityRecord out{.id = n.id, .parent = n.parent, .components = {}};
        for (std::size_t i = 0; i < kComponentTypeCount; ++i) {
            if (auto c = value(e, type_at(i))) out.components.push_back(std::move(*c));
        }
        return out;
    }

    // Stamps a component change at the current revision.
    void touch(Node& n, ComponentType type) {
        n.versions[static_cast<std::size_t>(type)] = revision;
        n.cache.reset();
        note(n.id, 1u << static_cast<unsigned>(type), false);
    }

    std::size_t depth(EntityId id) {
        std::size_t out = 0;
        for (; id; id = node(id)->parent) ++out;
        return out;
    }

    // Levels in the subtree rooted at id, itself included.
    std::size_t height(EntityId id) {
        std::size_t out = 0;
        std::vector<std::pair<EntityId, std::size_t>> stack{{id, 1}};
        while (!stack.empty()) {
            const auto [current, level] = stack.back();
            stack.pop_back();
            out = std::max(out, level);
            for (const EntityId child : node(current)->children) stack.emplace_back(child, level + 1);
        }
        return out;
    }

    // Validates records for insertion beside the current content and returns them in canonical
    // form. Records with ID 0 are reported and otherwise ignored.
    std::vector<EntityRecord> check_records(std::span<const EntityRecord> input, std::uint64_t id_limit,
                                            Errors& errors) {
        std::vector<EntityRecord> records(input.begin(), input.end());
        std::unordered_map<EntityId, std::size_t> index;
        index.reserve(records.size());
        for (std::size_t i = 0; i < records.size(); ++i) {
            EntityRecord& r = records[i];
            const std::string at = index_path("entities", i);
            prepare(r.components, at + ".components", errors);
            const char* problem = nullptr;
            if (!r.id || r.id.value > kMaxEntityId) problem = "invalid entity ID";
            else if (r.id.value >= id_limit) problem = "entity ID is not below next_id";
            else if (ids.contains(r.id)) problem = "entity is already alive";
            else if (!index.emplace(r.id, i).second) problem = "entity ID appears twice";
            if (problem) {
                add_error(errors, {.code = ErrorCode::invalid_value, .message = problem, .path = at + ".id",
                                   .got = Json(to_string(r.id))});
                r.id = {};
            }
        }

        NameIndex added;
        for (std::size_t i = 0; i < records.size(); ++i) {
            const EntityRecord& r = records[i];
            if (!r.id) continue;
            if (r.parent && !index.contains(r.parent) && !ids.contains(r.parent)) {
                add_error(errors, no_entity(r.parent, index_path("entities", i) + ".parent"));
                continue;
            }
            if (const std::string* name = name_in(r)) {
                const NameKey key{r.parent, *name};
                EntityId other{};
                if (const auto it = names.find(key); it != names.end()) other = it->second;
                else if (const auto [slot, fresh] = added.emplace(key, r.id); !fresh) other = slot->second;
                if (other) {
                    add_error(errors, duplicate_path(index_path("entities", i) + ".components.Name.value", *name,
                                                     other));
                }
            }
        }

        // Depth of each record, iteratively; a chain that meets itself is a cycle.
        constexpr std::size_t kVisiting = SIZE_MAX;
        std::vector<std::size_t> depths(records.size(), 0);
        std::vector<std::size_t> chain;
        for (std::size_t start = 0; start < records.size(); ++start) {
            if (!records[start].id || depths[start] != 0) continue;
            chain.clear();
            std::size_t base = 0;
            std::size_t i = start;
            bool cycle = false;
            for (;;) {
                if (depths[i] == kVisiting) { cycle = true; break; }
                if (depths[i] != 0) { base = depths[i]; break; }
                depths[i] = kVisiting;
                chain.push_back(i);
                const EntityId parent = records[i].parent;
                if (!parent) break;
                const auto it = index.find(parent);
                if (it == index.end()) {
                    if (ids.contains(parent)) base = depth(parent);
                    break;
                }
                i = it->second;
            }
            if (cycle) {
                add_error(errors, {.code = ErrorCode::invalid_value, .message = "parents form a cycle",
                                   .path = index_path("entities", i) + ".parent",
                                   .got = Json(to_string(records[i].parent))});
            }
            for (std::size_t k = chain.size(); k-- > 0;) {
                depths[chain[k]] = ++base;
                if (!cycle && base == kMaxHierarchyDepth + 1) {
                    add_error(errors, too_deep(index_path("entities", chain[k]) + ".parent"));
                }
            }
        }
        return records;
    }

    // Inserts records already accepted by check_records, at the current revision.
    void insert(const std::vector<EntityRecord>& records) {
        // Only for bulk inserts: reserving for one at a time would rehash over and over.
        if (records.size() > 1) ids.reserve(ids.size() + records.size());
        for (const EntityRecord& r : records) {
            Node& n = add_node(r.id, r.parent);
            const Handle e = handle(r.id);
            for (const ComponentValue& c : r.components) {
                put(e, c);
                touch(n, type_of(c));
            }
        }
        for (const EntityRecord& r : records) attach(r.id);
    }
    // Removes `extra` and makes the entities in `changed` equal to their records, as one revision.
    // The caller has checked that the result is a valid world.
    void replace(const std::vector<std::shared_ptr<const EntityRecord>>& changed, const std::vector<EntityId>& extra) {
        if (changed.empty() && extra.empty()) return;
        ++revision;

        // Unlink everything that moves before relinking, so no intermediate name clash can occur.
        for (const EntityId id : extra) detach(id);
        for (const auto& target : changed) {
            if (node(target->id)) detach(target->id);
        }
        for (const EntityId id : extra) erase_node(id);
        for (const auto& target : changed) {
            if (!node(target->id)) add_node(target->id, target->parent);
            allocator->reserve_through(target->id);
        }
        for (const auto& target : changed) {
            Node& n = *node(target->id);
            const Handle e = handle(target->id);
            if (n.parent != target->parent) {
                n.parent = target->parent;
                n.structure = revision;
                note(n.id, 0, true);
            }
            for (std::size_t i = 0; i < kComponentTypeCount; ++i) {
                const ComponentType type = type_at(i);
                const ComponentValue* wanted = find_in(*target, type);
                const auto current = value(e, type);
                if (wanted && (!current || *current != *wanted)) {
                    put(e, *wanted);
                    touch(n, type);
                } else if (!wanted && current) {
                    erase(e, type);
                    touch(n, type);
                }
            }
            n.cache = target;
        }
        for (const auto& target : changed) attach(target->id);
    }
};

const Snapshot::Records& Snapshot::records() const {
    static const Records empty;
    return records_ ? *records_ : empty;
}

const EntityRecord* Snapshot::find(EntityId id) const {
    const Records& all = records();
    const auto it = std::ranges::lower_bound(all, id, {}, [](const auto& r) { return r->id; });
    return it != all.end() && (*it)->id == id ? it->get() : nullptr;
}

World::World() : impl_(std::make_unique<Impl>()) {}
World::World(World&&) noexcept = default;
World& World::operator=(World&&) noexcept = default;
World::~World() = default;

Result<World> World::from_records(std::span<const EntityRecord> records, std::uint64_t next_id) noexcept {
    if (next_id == 0 || next_id > kMaxEntityId) {
        return fail(ErrorCode::invalid_value, "next_id is out of range", "next_id");
    }
    if (records.size() > kMaxEntities) return fail(over_limit(kMaxEntities));
    World world;
    Errors errors;
    const auto checked = world.impl_->check_records(records, next_id, errors);
    if (!errors.empty()) return fail(std::move(errors));
    world.impl_->revision = 1;
    world.impl_->insert(checked);
    world.impl_->allocator = std::make_shared<IdAllocator>(next_id);
    return world;
}

World World::fork() const noexcept {
    World out;
    Impl& to = *out.impl_;
    to.allocator = impl_->allocator;
    to.revision = impl_->revision;
    to.changes_from = impl_->revision;
    to.limit = impl_->limit;
    // Same handles in the new registry, so the index can be copied whole.
    for (auto [e, n] : impl_->registry.view<Node>().each()) {
        const Handle copy = to.registry.create(e);
        to.registry.emplace<Node>(copy, n);
        for (std::size_t i = 0; i < kComponentTypeCount; ++i) {
            with_type(type_at(i), [&]<class T>(std::type_identity<T>) {
                if (const T* c = impl_->registry.try_get<T>(e)) to.registry.emplace<T>(copy, *c);
            });
        }
        if (copy != e) std::terminate();  // a fresh registry always honours the requested handle
    }
    to.ids = impl_->ids;
    to.names = impl_->names;
    to.roots = impl_->roots;
    return out;
}

Result<EntityId> World::create(std::vector<ComponentValue> components, EntityId parent) noexcept {
    Impl& w = *impl_;
    Errors errors;
    prepare(components, {}, errors);
    if (parent && !w.node(parent)) add_error(errors, no_entity(parent, "parent"));
    if (!errors.empty()) return fail(std::move(errors));
    if (parent && w.depth(parent) >= kMaxHierarchyDepth) return fail(too_deep("parent"));
    EntityRecord record{.id = {}, .parent = parent, .components = std::move(components)};
    if (const std::string* name = name_in(record)) {
        if (const auto it = w.names.find({parent, *name}); it != w.names.end()) {
            return fail(duplicate_path("Name.value", *name, it->second));
        }
    }
    if (w.ids.size() >= w.limit) return fail(over_limit(w.limit));
    record.id = w.allocator->allocate();
    if (!record.id) return fail(ErrorCode::limit_exceeded, "entity IDs are exhausted");
    ++w.revision;
    w.insert({record});
    return record.id;
}

Result<std::vector<EntityRecord>> World::destroy(EntityId id) noexcept {
    Impl& w = *impl_;
    if (!w.node(id)) return fail(no_entity(id));
    std::vector<EntityRecord> removed;
    std::vector<EntityId> pending{id};
    for (std::size_t i = 0; i < pending.size(); ++i) {  // breadth first: parents first
        std::vector<EntityId> children = w.node(pending[i])->children;
        std::ranges::sort(children);
        pending.insert(pending.end(), children.begin(), children.end());
    }
    removed.reserve(pending.size());
    for (const EntityId each : pending) removed.push_back(w.build_record(w.handle(each)));
    ++w.revision;
    w.detach(id);
    for (const EntityRecord& r : removed) {
        if (r.id != id) {
            if (const std::string* name = name_in(r)) w.names.erase({r.parent, *name});
        }
    }
    for (const EntityRecord& r : removed) w.erase_node(r.id);
    return removed;
}

Result<void> World::revive(std::span<const EntityRecord> records) noexcept {
    Impl& w = *impl_;
    if (records.empty()) return {};
    if (w.ids.size() > w.limit || records.size() > w.limit - w.ids.size()) return fail(over_limit(w.limit));
    Errors errors;
    const auto checked = w.check_records(records, w.allocator->next(), errors);
    if (!errors.empty()) return fail(std::move(errors));
    ++w.revision;
    w.insert(checked);
    return {};
}

bool World::alive(EntityId id) const { return impl_->ids.contains(id); }
std::size_t World::size() const { return impl_->ids.size(); }
void World::set_entity_limit(std::size_t limit) { impl_->limit = std::min(limit, kMaxEntities); }
std::size_t World::entity_limit() const { return impl_->limit; }
std::uint64_t World::revision() const { return impl_->revision; }
std::uint64_t World::next_id() const { return impl_->allocator->next(); }
void World::reserve_ids(std::uint64_t next) {
    if (next > 1) impl_->allocator->reserve_through(EntityId{std::min(next, kMaxEntityId) - 1});
}

std::vector<EntityId> World::entities() const {
    std::vector<EntityId> out;
    out.reserve(impl_->ids.size());
    for (const auto& entry : impl_->ids) out.push_back(entry.first);
    std::ranges::sort(out);
    return out;
}

Result<void> World::set(EntityId id, ComponentValue value, std::string_view path) noexcept {
    Impl& w = *impl_;
    Node* n = w.node(id);
    if (!n) return fail(no_entity(id));
    const ComponentType type = type_of(value);
    const std::string prefix(path.empty() ? schema_of(type).name : path);
    Errors errors;
    validate_component(value, prefix, errors);
    if (!errors.empty()) return fail(std::move(errors));
    canonicalize_component(value);
    const Handle e = w.handle(id);
    if (const auto* name = std::get_if<Name>(&value)) {
        const auto it = w.names.find({n->parent, name->value});
        if (it != w.names.end() && it->second != id) {
            return fail(duplicate_path(join_path(prefix, "value"), name->value, it->second));
        }
        if (const std::string* old = w.name_of(id)) w.names.erase({n->parent, *old});
        w.names[{n->parent, name->value}] = id;
    }
    ++w.revision;
    w.put(e, value);
    w.touch(*n, type);
    return {};
}

std::size_t World::set_transforms(std::span<const EntityId> ids, std::span<const Transform> values, std::uint8_t* done) noexcept {
    Impl& w = *impl_;
    const ComponentSchema& schema = schema_of(ComponentType::transform);
    const float most_position = schema.fields[0].max.value_or(1e9f), most_scale = schema.fields[2].max.value_or(1e6f);
    const auto within = [](Vec3 v, float most) { return std::fabs(v.x) <= most && std::fabs(v.y) <= most && std::fabs(v.z) <= most; };  // false for NaN
    const std::uint64_t next = w.revision + 1;
    std::size_t taken = 0;
    for (std::size_t i = 0; i < ids.size() && i < values.size(); ++i) {
        if (done) done[i] = 0;
        Node* n = w.node(ids[i]);
        if (!n) continue;
        Transform value = values[i];
        const Quat& q = value.rotation;
        const float squared = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
        if (!within(value.position, most_position) || !within(value.scale, most_scale) || !(squared >= 1e-12f) || !std::isfinite(squared)) continue;
        if (std::fabs(squared - 1.0f) > 1e-5f) {
            const float length = std::sqrt(squared);
            value.rotation = {q.x / length, q.y / length, q.z / length, q.w / length};
        }
        w.revision = next;
        w.registry.emplace_or_replace<Transform>(w.handle(ids[i]), value);
        w.touch(*n, ComponentType::transform);
        if (done) done[i] = 1;
        ++taken;
    }
    return taken;
}

Result<void> World::patch(EntityId id, std::string_view component, const Json& fields, std::string_view path) noexcept {
    Impl& w = *impl_;
    if (!w.node(id)) return fail(no_entity(id));
    const std::string prefix(path.empty() ? component : path);
    const ComponentSchema* schema = find_component(component);
    if (!schema) {
        return fail({.code = ErrorCode::invalid_value, .message = "unknown component", .path = prefix,
                     .got = summarize(Json(component))});
    }
    auto base = w.value(w.handle(id), schema->type);
    auto value = component_from_json(base ? std::move(*base) : default_component(schema->type), fields, prefix);
    if (!value) return fail(std::move(value.error()));
    return set(id, std::move(*value), prefix);
}

Result<void> World::remove(EntityId id, ComponentType type) noexcept {
    Impl& w = *impl_;
    Node* n = w.node(id);
    if (!n) return fail(no_entity(id));
    const Handle e = w.handle(id);
    if (!w.raw(e, type)) {
        return fail(ErrorCode::not_found, "entity has no such component", std::string(schema_of(type).name));
    }
    if (type == ComponentType::name) w.names.erase({n->parent, *w.name_of(id)});
    ++w.revision;
    w.erase(e, type);
    w.touch(*n, type);
    return {};
}

const void* World::raw(EntityId id, ComponentType type) const {
    const auto it = impl_->ids.find(id);
    return it == impl_->ids.end() ? nullptr : impl_->raw(it->second, type);
}

std::optional<ComponentValue> World::component(EntityId id, ComponentType type) const {
    if (!alive(id)) return std::nullopt;
    return impl_->value(impl_->handle(id), type);
}

std::optional<EntityRecord> World::record(EntityId id) const {
    if (!alive(id)) return std::nullopt;
    return impl_->build_record(impl_->handle(id));
}

Result<void> World::set_parent(EntityId child, EntityId parent) noexcept {
    Impl& w = *impl_;
    Node* n = w.node(child);
    if (!n) return fail(no_entity(child));
    if (parent && !w.node(parent)) return fail(no_entity(parent, "parent"));
    if (n->parent == parent) return {};
    for (EntityId at = parent; at; at = w.node(at)->parent) {
        if (at == child) {
            return fail({.code = ErrorCode::invalid_value,
                         .message = "an entity cannot be a child of itself or of its descendants",
                         .path = "parent", .got = Json(to_string(parent))});
        }
    }
    if (parent && w.depth(parent) + w.height(child) > kMaxHierarchyDepth) return fail(too_deep("parent"));
    if (const std::string* name = w.name_of(child)) {
        if (const auto it = w.names.find({parent, *name}); it != w.names.end()) {
            return fail(duplicate_path("parent", *name, it->second));
        }
    }
    ++w.revision;
    w.detach(child);
    n->parent = parent;
    n->structure = w.revision;
    w.note(child, 0, true);
    n->cache.reset();
    w.attach(child);
    return {};
}

EntityId World::parent(EntityId id) const {
    const Node* n = impl_->node(id);
    return n ? n->parent : EntityId{};
}

std::vector<EntityId> World::children(EntityId id) const {
    std::vector<EntityId> out;
    if (!id) out = impl_->roots;
    else if (const Node* n = impl_->node(id)) out = n->children;
    std::ranges::sort(out);
    return out;
}

std::optional<std::string> World::path(EntityId id) const {
    if (!alive(id)) return std::nullopt;
    std::vector<const std::string*> segments;
    for (EntityId at = id; at; at = impl_->node(at)->parent) {
        const std::string* name = impl_->name_of(at);
        if (!name) return std::nullopt;
        segments.push_back(name);
    }
    std::string out;
    for (std::size_t i = segments.size(); i-- > 0;) {
        out += '/';
        out += *segments[i];
    }
    return out;
}

std::optional<EntityId> World::find_path(std::string_view path) const {
    if (path.size() < 2 || path.front() != '/') return std::nullopt;
    EntityId at{};
    std::size_t depth = 0;
    while (!path.empty()) {
        path.remove_prefix(1);  // the '/'
        const std::size_t end = std::min(path.find('/'), path.size());
        if (end == 0 || ++depth > kMaxHierarchyDepth) return std::nullopt;
        const auto it = impl_->names.find({at, std::string(path.substr(0, end))});
        if (it == impl_->names.end()) return std::nullopt;
        at = it->second;
        path.remove_prefix(end);
    }
    return at;
}

Result<EntityId> World::resolve(std::string_view reference) const {
    std::optional<EntityId> id;
    if (reference.starts_with('/')) id = find_path(reference);
    else id = parse_entity_id(reference);
    if (id && alive(*id)) return *id;
    if (!id && !reference.starts_with('/')) {
        return fail({.code = ErrorCode::invalid_value, .message = "not an entity ID or path",
                     .got = summarize(Json(reference)), .hint = "Use e_<16 hex digits> or /a/path"});
    }
    return fail({.code = ErrorCode::not_found, .message = "no such entity", .got = summarize(Json(reference))});
}

std::optional<Mat4> World::world_transform(EntityId id) const {
    if (!alive(id)) return std::nullopt;
    Mat4 out;
    for (EntityId at = id; at; at = impl_->node(at)->parent) {
        if (const Transform* t = impl_->registry.try_get<Transform>(impl_->handle(at))) {
            out = compose(t->position, t->rotation, t->scale) * out;
        }
    }
    return out;
}

std::vector<std::pair<EntityId, Mat4>> World::world_transforms() const {
    Impl& w = *impl_;
    std::vector<std::pair<EntityId, Mat4>> out;
    out.reserve(w.ids.size());
    const auto visit = [&](const std::vector<EntityId>& ids, const Mat4& parent) {
        for (const EntityId id : ids) {
            const Transform* t = w.registry.try_get<Transform>(w.handle(id));
            out.emplace_back(id, t ? parent * compose(t->position, t->rotation, t->scale) : parent);
        }
    };
    visit(w.roots, Mat4{});
    for (std::size_t i = 0; i < out.size(); ++i) {
        const Mat4 parent = out[i].second;  // copy: visit grows `out`
        visit(w.node(out[i].first)->children, parent);
    }
    return out;
}

std::vector<EntityId> World::query(std::span<const ComponentType> all_of) const {
    if (all_of.empty()) return entities();
    const Registry& registry = impl_->registry;
    // Walk the rarest storage and test the rest.
    ComponentType rarest = all_of.front();
    std::size_t fewest = SIZE_MAX;
    for (const ComponentType type : all_of) {
        const std::size_t count = with_type(type, [&]<class T>(std::type_identity<T>) {
            const auto* storage = registry.storage<T>();
            return storage ? storage->size() : std::size_t{0};
        });
        if (count < fewest) {
            fewest = count;
            rarest = type;
        }
    }
    std::vector<EntityId> out;
    out.reserve(fewest);
    with_type(rarest, [&]<class T>(std::type_identity<T>) {
        for (const Handle e : registry.view<const T>()) {
            const bool match = std::ranges::all_of(
                all_of, [&](ComponentType type) { return type == rarest || impl_->raw(e, type) != nullptr; });
            if (match) out.push_back(registry.get<Node>(e).id);
        }
    });
    std::ranges::sort(out);
    return out;
}

std::uint64_t World::component_version(EntityId id, ComponentType type) const {
    const Node* n = impl_->node(id);
    return n ? n->versions[static_cast<std::size_t>(type)] : 0;
}

std::optional<std::span<const Change>> World::changes_since(std::uint64_t revision) const {
    const Impl& w = *impl_;
    if (revision < w.changes_from) return std::nullopt;
    const auto from = std::ranges::upper_bound(w.changes, revision, {}, &Change::revision);
    return std::span<const Change>(from, w.changes.end());
}

std::uint64_t World::lineage() const { return impl_->lineage; }

std::uint64_t World::structure_version(EntityId id) const {
    const Node* n = impl_->node(id);
    return n ? n->structure : 0;
}

Snapshot World::snapshot() const noexcept {
    Impl& w = *impl_;
    auto records = std::make_shared<Snapshot::Records>();
    records->reserve(w.ids.size());
    for (auto [e, n] : w.registry.view<Node>().each()) {
        if (!n.cache) n.cache = std::make_shared<const EntityRecord>(w.build_record(e));
        records->push_back(n.cache);
    }
    std::ranges::sort(*records, {}, [](const auto& r) { return r->id; });
    Snapshot out;
    out.records_ = std::move(records);
    out.revision_ = w.revision;
    return out;
}

Result<void> World::restore(const Snapshot& snapshot) noexcept {
    Impl& w = *impl_;
    // A snapshot only ever holds a valid world, so only this world's limit needs checking. An
    // unchanged size is always allowed, so lowering the limit does not strand existing content.
    if (snapshot.size() > std::max(w.limit, w.ids.size())) return fail(over_limit(w.limit));
    std::vector<std::shared_ptr<const EntityRecord>> changed;
    for (const auto& target : snapshot.records()) {
        Node* n = w.node(target->id);
        if (n) {
            if (n->cache == target) continue;
            if (w.build_record(w.handle(target->id)) == *target) {
                n->cache = target;
                continue;
            }
        }
        changed.push_back(target);
    }
    std::vector<EntityId> extra;
    for (const auto& entry : w.ids) {
        if (!snapshot.find(entry.first)) extra.push_back(entry.first);
    }
    std::ranges::sort(extra);  // the hash is seeded; keep internal order the same from run to run
    w.replace(changed, extra);
    return {};
}

Result<void> World::apply(std::span<const EntityRecord> upserts, std::span<const EntityId> removals) noexcept {
    Impl& w = *impl_;
    Errors errors;
    if (upserts.size() > kMaxEntities) return fail(over_limit(w.limit));
    std::unordered_set<EntityId> gone;
    std::vector<EntityId> removed;  // `gone` in the caller's order, for repeatable results
    for (const EntityId id : removals) {
        if (!w.ids.contains(id)) add_error(errors, no_entity(id));
        if (gone.insert(id).second) removed.push_back(id);
    }
    std::vector<EntityRecord> records(upserts.begin(), upserts.end());
    std::unordered_map<EntityId, const EntityRecord*> index;
    index.reserve(records.size());
    for (std::size_t i = 0; i < records.size(); ++i) {
        EntityRecord& r = records[i];
        const std::string at = index_path("entities", i);
        prepare(r.components, at + ".components", errors);
        if (!r.id || r.id.value >= w.allocator->next() || gone.contains(r.id) || !index.emplace(r.id, &r).second) {
            add_error(errors, {.code = ErrorCode::invalid_value, .message = "invalid or repeated entity ID",
                               .path = at + ".id", .got = Json(to_string(r.id))});
        }
    }
    if (!errors.empty()) return fail(std::move(errors));

    const auto created = static_cast<std::size_t>(
        std::ranges::count_if(records, [&](const EntityRecord& r) { return !w.ids.contains(r.id); }));
    if (created > 0 && w.ids.size() - gone.size() + created > w.limit) return fail(over_limit(w.limit));

    for (const EntityRecord& r : records) {
        if (r.parent && !index.contains(r.parent) && (!w.ids.contains(r.parent) || gone.contains(r.parent))) {
            add_error(errors, no_entity(r.parent, "parent"));
        }
    }
    for (const EntityId id : removed) {
        for (const EntityId child : w.node(id)->children) {
            if (!gone.contains(child) && !index.contains(child)) {
                add_error(errors, {.code = ErrorCode::invalid_value, .message = "a removed entity still has children",
                                   .path = "parent", .got = Json(to_string(child))});
            }
        }
    }
    NameIndex claimed;
    for (const EntityRecord& r : records) {
        const std::string* name = name_in(r);
        if (!name) continue;
        const NameKey key{r.parent, *name};
        EntityId other{};
        if (const auto [slot, fresh] = claimed.emplace(key, r.id); !fresh) other = slot->second;
        else if (const auto it = w.names.find(key);
                 it != w.names.end() && !gone.contains(it->second) && !index.contains(it->second)) {
            other = it->second;
        }
        if (other) add_error(errors, duplicate_path("Name.value", *name, other));
    }
    if (!errors.empty()) return fail(std::move(errors));

    const auto final_parent = [&](EntityId id) {
        const auto it = index.find(id);
        return it != index.end() ? it->second->parent : w.node(id)->parent;
    };
    const auto moved = [&](EntityId id) {
        const auto it = index.find(id);
        return it != index.end() && w.ids.contains(id) && it->second->parent != w.node(id)->parent;
    };
    for (const EntityRecord& r : records) {
        std::size_t depth = 0;
        for (EntityId at = r.id; at && depth <= kMaxHierarchyDepth; at = final_parent(at)) ++depth;
        // A moved entity carries the descendants that stay with it; other moved ones are checked themselves.
        std::size_t below = 0;
        if (depth <= kMaxHierarchyDepth && moved(r.id)) {
            std::vector<std::pair<EntityId, std::size_t>> stack{{r.id, 0}};
            while (!stack.empty()) {
                const auto [current, level] = stack.back();
                stack.pop_back();
                below = std::max(below, level);
                for (const EntityId child : w.node(current)->children) {
                    if (!gone.contains(child) && !moved(child)) stack.emplace_back(child, level + 1);
                }
            }
        }
        if (depth + below > kMaxHierarchyDepth) {
            // An endless walk up is a cycle.
            add_error(errors, too_deep("parent"));
            break;
        }
    }
    if (!errors.empty()) return fail(std::move(errors));

    std::vector<std::shared_ptr<const EntityRecord>> changed;
    for (EntityRecord& r : records) {
        if (w.ids.contains(r.id) && w.build_record(w.handle(r.id)) == r) continue;
        changed.push_back(std::make_shared<const EntityRecord>(std::move(r)));
    }
    w.replace(changed, removed);
    return {};
}

}  // namespace aether::scene
