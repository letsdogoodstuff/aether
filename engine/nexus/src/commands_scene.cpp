#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <fstream>
#include <numbers>

#include "aether/platform/files.h"
#include "aether/scene/serialize.h"
#include "internal.h"

namespace aether::nexus {

const std::vector<OpSpec>& scene_ops() {
    using namespace shape;
    static const std::vector<OpSpec> ops = [] {
        const Shape entity = string("Entity ID, /path, or a $alias from earlier in the same batch");
        const Shape as = string("Name the new entity \"$x\" so later operations can refer to it");
        const Shape parent = string("Parent: ID, /path or $alias; omit for a root");
        const Shape set = components("Components to add or replace; omitted fields take their defaults");
        const Shape area = object(
            {{"center", array(number("m"), "[x,y,z]", 3, 3), true},
             {"radius", number("Disc radius in the XZ plane, m", 0, 1e6)},
             {"size", array(number("m"), "[x,z] box instead of a disc", 2, 2)}},
            "Where to place copies");
        return std::vector<OpSpec>{
            {"create", "Create an entity. A Transform is always added.",
             object({{"path", string("\"/a/b\", or relative to parent; missing ancestors are created")},
                     {"parent", parent},
                     {"set", set},
                     {"as", as}})},
            {"set", "Add or replace whole components; fields you omit return to their defaults.",
             object({{"entity", entity, true}, {"set", set, true}})},
            {"patch", "Change only the given fields of components, adding missing components.",
             object({{"entity", entity, true},
                     {"patch", components("Fields to change; others keep their values"), true}})},
            {"remove", "Remove components.",
             object({{"entity", entity, true},
                     {"components", array(component_name("Component type"), "Components to remove", 1), true}})},
            {"destroy", "Destroy an entity and its descendants.", object({{"entity", entity, true}})},
            {"reparent", "Move an entity under another parent.",
             object({{"entity", entity, true},
                     {"parent", any("New parent: ID, /path, $alias, or null for root"), true},
                     {"keep", one_of({"local", "world"}, "Which transform to preserve (default local)")}})},
            {"duplicate", "Copy an entity and its descendants.",
             object({{"entity", entity, true},
                     {"parent", parent},
                     {"name", string("Name of the copy; default is the source name with a number")},
                     {"set", components("Applied to the copy's root as a patch")},
                     {"as", as}})},
            {"scatter", "Place many copies at seeded random positions. Give source or set.",
             object({{"source", string("Entity to copy, with its descendants")},
                     {"set", components("Components of each copy, if there is no source")},
                     {"count", integer("Number of copies", 1, 100'000), true},
                     {"area", area, true},
                     {"seed", integer("Same seed, same placement (default 0)", 0, 9e15)},
                     {"parent", parent},
                     {"name", string("Copies are named <name>_<n> (default: source name, or unnamed)")},
                     {"random_yaw", boolean("Random rotation about +Y")},
                     {"scale_range", array(number("factor", 0.001, 1000), "[min,max] uniform random scale", 2, 2)}})},
        };
    }();
    return ops;
}

namespace {

constexpr float kPi = std::numbers::pi_v<float>;

const OpSpec* find_op(std::string_view name) {
    for (const OpSpec& op : scene_ops()) {
        if (op.name == name) return &op;
    }
    return nullptr;
}

struct Batch {
    Call& call;
    Editor& editor;
    std::map<std::string, EntityId, std::less<>> aliases{};
    std::set<std::string, std::less<>> failed{};  // aliases of operations that failed
    Errors errors{};
    std::size_t cost = 0;
    Json::Array warnings{};
    std::map<std::pair<std::uint64_t, std::string>, std::size_t> suffixes{};

    World& world() { return editor.world(); }

    void add(std::string path, std::string message, const Json* got = nullptr, ErrorCode code = ErrorCode::invalid_value,
             std::string hint = {}) {
        Error error{.code = code, .message = std::move(message), .path = std::move(path), .hint = std::move(hint)};
        if (got) error.got = summarize(*got);
        add_error(errors, std::move(error));
    }
    // Scene errors carry paths like "entities[0]..." or "Name.value"; put them under the operation's.
    void add_from(Errors in, const std::string& prefix) {
        for (Error& e : in) {
            if (!prefix.empty() && (e.path.empty() || !e.path.starts_with(prefix))) {
                e.path = e.path.empty() ? prefix : join_path(prefix, e.path);
            }
            add_error(errors, std::move(e));
        }
    }
    bool spend(std::size_t amount, const std::string& path) {
        cost += amount;
        if (cost <= call.engine.options.max_batch_ops) return true;
        add(path, std::format("the batch creates or changes more than {} things", call.engine.options.max_batch_ops),
            nullptr, ErrorCode::limit_exceeded);
        return false;
    }

    // False if the working world has no room for `amount` more entities.
    bool room(std::size_t amount, const std::string& path) {
        const std::size_t most = call.engine.options.max_entities;
        if (world().size() <= most && amount <= most - world().size()) return true;
        add(path, std::format("a scene holds at most {} entities", most), nullptr, ErrorCode::limit_exceeded);
        return false;
    }

    // Nothing when the reference cannot be used; the reason is recorded unless it was already.
    std::optional<EntityId> resolve(const std::string& text, const std::string& path) {
        if (text.starts_with('$')) {
            if (const auto it = aliases.find(text); it != aliases.end()) {
                if (world().alive(it->second)) return it->second;
                add(path, "the entity behind this alias has been destroyed", nullptr, ErrorCode::not_found);
            } else if (!failed.contains(text)) {
                const Json got(text);
                add(path, "unknown alias", &got, ErrorCode::not_found, "Aliases come from \"as\" earlier in the batch");
            }
            return std::nullopt;
        }
        // A path stands for whatever it named; commit checks that it still does.
        if (call.txn && !parse_entity_id(text)) call.txn->record_path(text);
        auto id = world().resolve(text);
        if (id) return *id;
        Error error = std::move(id.error().front());
        error.path = path;
        add_error(errors, std::move(error));
        return std::nullopt;
    }
};

std::string text_of(const Json& args, std::string_view key) {
    const Json* v = args.find(key);
    return v && v->as_string() ? *v->as_string() : std::string();
}

// Components from a "set" object, each applied over its default. False if any is invalid.
bool read_components(Batch& batch, const Json& set, const std::string& path, std::vector<ComponentValue>& out) {
    bool good = true;
    for (const auto& [name, fields] : *set.as_object()) {
        const scene::ComponentSchema* schema = scene::find_component(name);
        auto value = scene::component_from_json(scene::default_component(schema->type), fields, join_path(path, name));
        if (value) {
            out.push_back(std::move(*value));
        } else {
            batch.add_from(std::move(value.error()), "");
            good = false;
        }
    }
    return good;
}

bool has_type(const std::vector<ComponentValue>& components, ComponentType type) {
    return std::ranges::any_of(components, [&](const ComponentValue& c) { return scene::type_of(c) == type; });
}

// A name from the client, checked before anything tries variations of it.
bool usable_name(Batch& batch, const Json& args, const std::string& at) {
    const Json* given = args.find("name");
    if (!given) return true;
    Errors problems;
    scene::validate_component(scene::Name{*given->as_string()}, "name", problems);
    if (problems.empty()) return true;
    problems.front().path = join_path(at, "name");
    add_error(batch.errors, std::move(problems.front()));
    return false;
}

// Creates an entity named `base`, or `base_2`, `base_3`... if a sibling has the name.
Result<EntityId> create_named(Batch& batch, std::vector<ComponentValue> components, EntityId parent,
                              const std::string& base, bool always_number) {
    std::size_t& next = batch.suffixes[{parent.value, base}];
    if (next == 0) next = always_number ? 1 : 0;
    for (;;) {
        // Cut on a character boundary, leaving room for the number.
        std::size_t length = std::min<std::size_t>(base.size(), 240);
        while (length < base.size() && length > 0 && (static_cast<unsigned char>(base[length]) & 0xC0) == 0x80) --length;
        std::string name = base.substr(0, length);
        if (next == 1 && !always_number) next = 2;
        if (next) name += std::format("_{}", next);
        std::vector<ComponentValue> with_name = components;
        with_name.insert(with_name.begin(), scene::Name{name});
        auto id = batch.editor.create(std::move(with_name), parent);
        if (id) {
            next = next ? next + 1 : 2;
            return id;
        }
        // Only a clash is worth another number; `base` was valid, so nothing else reports this path.
        if (id.error().front().path != "Name.value") return id;
        next = next ? next + 1 : 2;
        if (auto live = batch.call.checkpoint(); !live) return fail(std::move(live.error()));
    }
}

std::optional<EntityId> do_create(Batch& batch, const Json& args, const std::string& at) {
    World& world = batch.world();
    EntityId parent{};
    const Json* parent_arg = args.find("parent");
    if (parent_arg) {
        const auto found = batch.resolve(*parent_arg->as_string(), join_path(at, "parent"));
        if (!found) return std::nullopt;
        parent = *found;
    }
    std::vector<ComponentValue> components;
    if (const Json* set = args.find("set")) {
        if (!read_components(batch, *set, join_path(at, "set"), components)) return std::nullopt;
    }
    if (!has_type(components, ComponentType::transform)) components.emplace_back(scene::Transform{});

    const std::string path = text_of(args, "path");
    if (args.find("path")) {
        const std::string where = join_path(at, "path");
        if (has_type(components, ComponentType::name)) {
            batch.add(where, "give path or set.Name, not both");
            return std::nullopt;
        }
        std::string_view rest = path;
        if (rest.starts_with('/')) {
            if (parent_arg) {
                batch.add(where, "an absolute path cannot be combined with parent", args.find("path"));
                return std::nullopt;
            }
            rest.remove_prefix(1);
        }
        std::vector<std::string> segments;
        for (;;) {
            const std::size_t end = rest.find('/');
            segments.emplace_back(rest.substr(0, end));
            if (end == std::string_view::npos) break;
            rest.remove_prefix(end + 1);
        }
        for (const std::string& segment : segments) {
            Errors problems;
            scene::validate_component(scene::Name{segment}, where, problems);
            if (problems.empty()) continue;
            problems.front().path = where;
            add_error(batch.errors, std::move(problems.front()));
            return std::nullopt;
        }
        // The place the caller asked for must still be the same place at commit.
        if (batch.call.txn && (path.starts_with('/') || parent)) {
            std::optional<std::string> under = parent ? world.path(parent) : std::optional<std::string>("");
            if (under) {
                for (std::size_t i = 0; i + 1 < segments.size(); ++i) *under += "/" + segments[i];
                if (!under->empty()) batch.call.txn->record_path(*under);
            }
        }
        // Walk the ancestors, creating the ones that are missing. Children are searched by the
        // parent's path when it has one, which is constant time.
        std::optional<std::string> prefix = parent ? world.path(parent) : std::optional<std::string>("");
        for (std::size_t i = 0; i + 1 < segments.size(); ++i) {
            std::optional<EntityId> child;
            if (prefix) {
                prefix = *prefix + "/" + segments[i];
                child = world.find_path(*prefix);
            } else {
                for (const EntityId each : world.children(parent)) {
                    const auto* name = world.get<scene::Name>(each);
                    if (name && name->value == segments[i]) child = each;
                }
            }
            if (!child) {
                auto made = batch.editor.create({scene::Name{segments[i]}, scene::Transform{}}, parent);
                if (!made) {
                    batch.add_from(std::move(made.error()), where);
                    return std::nullopt;
                }
                child = *made;
            }
            parent = *child;
        }
        components.insert(components.begin(), scene::Name{segments.back()});
    }
    if (!batch.room(1, at)) return std::nullopt;
    auto id = batch.editor.create(std::move(components), parent);
    if (!id) {
        for (Error& e : id.error()) {
            if (e.code == ErrorCode::limit_exceeded) e.path = at;
            else e.path = join_path(at, args.find("path") ? "path" : "set." + e.path);
            const std::string given = text_of(args, "path");
            if (e.path.ends_with("path") && !parent && (given == "/sun" || given == "/floor" || given == "/camera"))
                e.hint += ". New projects start with /sun, /floor and /camera; the option --empty of aether run and aether mcp, or scene.new, starts without";
        }
        batch.add_from(std::move(id.error()), "");
        return std::nullopt;
    }
    return *id;
}

void do_set(Batch& batch, const Json& args, const std::string& at, bool patch) {
    const auto id = batch.resolve(*args.find("entity")->as_string(), join_path(at, "entity"));
    const std::string_view key = patch ? "patch" : "set";
    const Json::Object& components = *args.find(key)->as_object();
    for (const auto& [name, fields] : components) {
        const std::string where = join_path(join_path(at, key), name);
        const scene::ComponentSchema* schema = scene::find_component(name);
        if (!id) {
            // Still report what is wrong with the values.
            auto value = scene::component_from_json(scene::default_component(schema->type), fields, where);
            if (!value) batch.add_from(std::move(value.error()), "");
            continue;
        }
        Result<void> done;
        if (patch) {
            done = batch.editor.patch(*id, name, fields, where);
        } else {
            auto value = scene::component_from_json(scene::default_component(schema->type), fields, where);
            if (!value) {
                batch.add_from(std::move(value.error()), "");
                continue;
            }
            done = batch.editor.set(*id, std::move(*value), where);
        }
        if (!done) batch.add_from(std::move(done.error()), where);
    }
}

struct Pose {
    Vec3 position{};
    Quat rotation{};
    Vec3 scale{1, 1, 1};
};

Quat multiply(const Quat& a, const Quat& b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
Quat conjugate(const Quat& q) { return {-q.x, -q.y, -q.z, q.w}; }
Vec3 rotate(const Quat& q, const Vec3& v) {
    const Quat r = multiply(multiply(q, Quat{v.x, v.y, v.z, 0}), conjugate(q));
    return {r.x, r.y, r.z};
}

// The product of the chain's local transforms; exact while ancestor scales are uniform.
Pose world_pose(const World& world, EntityId id, bool& uniform) {
    Pose out;
    for (EntityId at = id; at; at = world.parent(at)) {
        const auto* t = world.get<scene::Transform>(at);
        if (!t) continue;
        if (at != id && (std::fabs(t->scale.x - t->scale.y) > 1e-6f || std::fabs(t->scale.x - t->scale.z) > 1e-6f)) {
            uniform = false;
        }
        const Vec3 p = rotate(t->rotation, {out.position.x * t->scale.x, out.position.y * t->scale.y,
                                            out.position.z * t->scale.z});
        out.position = {p.x + t->position.x, p.y + t->position.y, p.z + t->position.z};
        out.rotation = multiply(t->rotation, out.rotation);
        out.scale = {out.scale.x * t->scale.x, out.scale.y * t->scale.y, out.scale.z * t->scale.z};
    }
    return out;
}

void do_reparent(Batch& batch, const Json& args, const std::string& at) {
    World& world = batch.world();
    const auto id = batch.resolve(*args.find("entity")->as_string(), join_path(at, "entity"));
    const Json* to = args.find("parent");
    EntityId parent{};
    if (!to->is_null()) {
        const std::string* text = to->as_string();
        if (!text) return batch.add(join_path(at, "parent"), "expected an entity reference or null", to);
        if (!text->empty()) {
            const auto found = batch.resolve(*text, join_path(at, "parent"));
            if (!found) return;
            parent = *found;
        }
    }
    if (!id) return;
    std::optional<scene::Transform> kept;
    if (text_of(args, "keep") == "world" && batch.call.txn) {
        batch.call.txn->placements.insert(*id);
        if (parent) batch.call.txn->placements.insert(parent);
    }
    if (text_of(args, "keep") == "world" && world.parent(*id) != parent) {
        bool uniform = true;
        const Pose child = world_pose(world, *id, uniform);
        Pose base;
        if (parent) {
            base = world_pose(world, parent, uniform);
            if (const auto* t = world.get<scene::Transform>(parent)) {
                if (std::fabs(t->scale.x - t->scale.y) > 1e-6f || std::fabs(t->scale.x - t->scale.z) > 1e-6f) {
                    uniform = false;
                }
            }
        }
        const Vec3 offset = rotate(conjugate(base.rotation),
                                   {child.position.x - base.position.x, child.position.y - base.position.y,
                                    child.position.z - base.position.z});
        const auto divide = [](float a, float b) { return std::fabs(b) > 1e-12f ? a / b : 0.0f; };
        scene::Transform local;
        local.position = {divide(offset.x, base.scale.x), divide(offset.y, base.scale.y),
                          divide(offset.z, base.scale.z)};
        local.rotation = multiply(conjugate(base.rotation), child.rotation);
        local.scale = {divide(child.scale.x, base.scale.x), divide(child.scale.y, base.scale.y),
                       divide(child.scale.z, base.scale.z)};
        kept = local;
        if (!uniform) batch.warnings.emplace_back(at + ": non-uniform parent scale; the world transform is approximate");
    }
    if (auto done = batch.editor.set_parent(*id, parent); !done) return batch.add_from(std::move(done.error()), at);
    if (kept) {
        if (auto done = batch.editor.set(*id, *kept, "Transform"); !done) batch.add_from(std::move(done.error()), at);
    }
}

// Copies `records` (parents first) under `parent`; the root takes `base` as its name, numbered if taken.
std::optional<EntityId> copy_tree(Batch& batch, const std::vector<EntityRecord>& records, EntityId parent,
                                  const std::string& base, bool number, const std::string& at) {
    std::unordered_map<EntityId, EntityId> copies;
    EntityId root{};
    for (const EntityRecord& record : records) {
        std::vector<ComponentValue> components = record.components;
        Result<EntityId> made = fail(ErrorCode::internal, "");
        if (!root) {
            std::erase_if(components, [](const ComponentValue& c) {
                return scene::type_of(c) == ComponentType::name;
            });
            made = base.empty() ? batch.editor.create(std::move(components), parent)
                                : create_named(batch, std::move(components), parent, base, number);
        } else {
            made = batch.editor.create(std::move(components), copies.at(record.parent));
        }
        if (!made) {
            batch.add_from(std::move(made.error()), at);
            return std::nullopt;
        }
        copies.emplace(record.id, *made);
        if (!root) root = *made;
    }
    return root;
}

std::vector<EntityRecord> records_of(const World& world, EntityId root) {
    std::vector<EntityRecord> out;
    for (const EntityId id : subtree(world, root)) out.push_back(*world.record(id));
    return out;
}

std::optional<EntityId> do_duplicate(Batch& batch, const Json& args, const std::string& at) {
    World& world = batch.world();
    const auto source = batch.resolve(*args.find("entity")->as_string(), join_path(at, "entity"));
    if (!source) return std::nullopt;
    EntityId parent = world.parent(*source);
    if (const Json* p = args.find("parent")) {
        const auto found = batch.resolve(*p->as_string(), join_path(at, "parent"));
        if (!found) return std::nullopt;
        parent = *found;
    }
    if (batch.call.txn) batch.call.txn->subtrees.insert(*source);
    const std::vector<EntityRecord> records = records_of(world, *source);
    if (!usable_name(batch, args, at)) return std::nullopt;
    if (!batch.spend(records.size() - 1, at) || !batch.room(records.size(), at)) return std::nullopt;
    std::string name = text_of(args, "name");
    bool exact = !name.empty();
    if (!exact) {
        if (const auto* n = world.get<scene::Name>(*source)) name = n->value;
    }
    const auto root = copy_tree(batch, records, parent, name, false, at);
    if (!root) return std::nullopt;
    if (exact) {
        const auto* given = world.get<scene::Name>(*root);
        if (given && given->value != name) {
            batch.add(join_path(at, "name"), "a sibling already has this name", args.find("name"));
            return std::nullopt;
        }
    }
    if (const Json* set = args.find("set")) {
        for (const auto& [component, fields] : *set->as_object()) {
            const std::string where = join_path(join_path(at, "set"), component);
            if (auto done = batch.editor.patch(*root, component, fields, where); !done) {
                batch.add_from(std::move(done.error()), where);
            }
        }
    }
    return root;
}

// SplitMix64: the same seed gives the same placement on every platform.
struct Random {
    std::uint64_t state;
    float next() {  // [0, 1)
        state += 0x9E3779B97F4A7C15ull;
        std::uint64_t z = state;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        z ^= z >> 31;
        return static_cast<float>(z >> 40) * (1.0f / 16777216.0f);
    }
};

std::optional<EntityId> do_scatter(Batch& batch, const Json& args, const std::string& at) {
    World& world = batch.world();
    const Json& area = *args.find("area");
    const auto number_at = [](const Json& array, std::size_t i) {
        return static_cast<float>(*(*array.as_array())[i].as_number());
    };
    const Vec3 center{number_at(*area.find("center"), 0), number_at(*area.find("center"), 1),
                      number_at(*area.find("center"), 2)};
    const Json* radius = area.find("radius");
    const Json* size = area.find("size");
    if ((radius == nullptr) == (size == nullptr)) {
        batch.add(join_path(at, "area"), "give exactly one of radius and size");
        return std::nullopt;
    }
    EntityId parent{};
    if (const Json* p = args.find("parent")) {
        const auto found = batch.resolve(*p->as_string(), join_path(at, "parent"));
        if (!found) return std::nullopt;
        parent = *found;
    }
    if (!usable_name(batch, args, at)) return std::nullopt;
    std::vector<EntityRecord> source;
    std::string name = text_of(args, "name");
    if (const Json* ref = args.find("source")) {
        const auto found = batch.resolve(*ref->as_string(), join_path(at, "source"));
        if (!found) return std::nullopt;
        if (args.find("set")) {
            batch.add(join_path(at, "set"), "give source or set, not both");
            return std::nullopt;
        }
        if (batch.call.txn) batch.call.txn->subtrees.insert(*found);
        source = records_of(world, *found);
        if (name.empty()) {
            if (const auto* n = world.get<scene::Name>(*found)) name = n->value;
        }
    } else {
        EntityRecord only{.id = EntityId{1}, .parent = {}, .components = {}};
        if (const Json* set = args.find("set")) {
            if (!read_components(batch, *set, join_path(at, "set"), only.components)) return std::nullopt;
        } else {
            batch.add(at.empty() ? "source" : join_path(at, "source"), "give source or set");
            return std::nullopt;
        }
        std::ranges::sort(only.components, {}, [](const ComponentValue& c) { return c.index(); });
        source.push_back(std::move(only));
    }
    scene::Transform base;
    if (const ComponentValue* t = component_in(source.front(), ComponentType::transform)) {
        base = std::get<scene::Transform>(*t);
    }
    float low = 1, high = 1;
    if (const Json* range = args.find("scale_range")) {
        low = number_at(*range, 0);
        high = number_at(*range, 1);
    }
    const auto count = static_cast<std::size_t>(*args.find("count")->as_number());
    if (!batch.spend(count * source.size(), join_path(at, "count")) ||
        !batch.room(count * source.size(), join_path(at, "count"))) {
        return std::nullopt;
    }
    Random random{args.find("seed") ? static_cast<std::uint64_t>(*args.find("seed")->as_number()) : 0};
    const bool yaw = args.find("random_yaw") && *args.find("random_yaw")->as_bool();

    std::optional<EntityId> first;
    for (std::size_t i = 0; i < count; ++i) {
        if (i % 256 == 0) {
            if (auto live = batch.call.checkpoint(); !live) {
                batch.add_from(std::move(live.error()), "");
                return std::nullopt;
            }
        }
        scene::Transform place = base;
        const float a = random.next(), b = random.next(), turn = random.next(), grow = random.next();
        if (radius) {
            const float r = static_cast<float>(*radius->as_number()) * std::sqrt(a);
            place.position = {center.x + r * std::cos(2 * kPi * b), center.y, center.z + r * std::sin(2 * kPi * b)};
        } else {
            place.position = {center.x + (a - 0.5f) * number_at(*size, 0), center.y,
                              center.z + (b - 0.5f) * number_at(*size, 1)};
        }
        if (yaw) place.rotation = multiply(quat_from_euler(0, 2 * kPi * turn, 0), base.rotation);
        const float factor = low + (high - low) * grow;
        place.scale = {base.scale.x * factor, base.scale.y * factor, base.scale.z * factor};
        const ComponentValue moved = place;
        put_component(source.front(), ComponentType::transform, &moved);
        const auto made = copy_tree(batch, source, parent, name, true, at);
        if (!made) return std::nullopt;
        if (!first) first = made;
    }
    return first;
}

// Runs one operation whose arguments are `args` (already stripped of "op").
void run_op(Batch& batch, const OpSpec& op, const Json& args, const std::string& at) {
    const std::size_t before = batch.errors.size();
    validate(op.args, args, at, batch.errors);
    const std::string alias = text_of(args, "as");
    const auto failed = [&] {
        if (!alias.empty()) batch.failed.insert(alias);
    };
    if (batch.errors.size() != before) return failed();
    if (!alias.empty() && (!alias.starts_with('$') || alias.size() < 2 || batch.aliases.contains(alias))) {
        batch.add(join_path(at, "as"), "an alias starts with '$' and is used once", args.find("as"));
        return;
    }
    if (!batch.spend(1, at)) return failed();

    std::optional<EntityId> made;
    if (op.name == "create") {
        made = do_create(batch, args, at);
    } else if (op.name == "set" || op.name == "patch") {
        do_set(batch, args, at, op.name == "patch");
    } else if (op.name == "duplicate") {
        made = do_duplicate(batch, args, at);
    } else if (op.name == "scatter") {
        made = do_scatter(batch, args, at);
    } else if (op.name == "reparent") {
        do_reparent(batch, args, at);
    } else if (const auto id = batch.resolve(*args.find("entity")->as_string(), join_path(at, "entity"))) {
        if (op.name == "destroy") {
            const std::size_t size = subtree(batch.world(), *id).size();
            if (batch.spend(size - 1, at)) {
                if (auto done = batch.editor.destroy(*id); !done) batch.add_from(std::move(done.error()), at);
            }
        } else {
            const Json::Array& names = *args.find("components")->as_array();
            for (std::size_t i = 0; i < names.size(); ++i) {
                const std::string where = index_path(join_path(at, "components"), i);
                const auto type = scene::find_component(*names[i].as_string())->type;
                if (auto done = batch.editor.remove(*id, type); !done) {
                    for (Error& e : done.error()) e.path = where;
                    batch.add_from(std::move(done.error()), "");
                }
            }
        }
    }
    if (batch.errors.size() != before) return failed();
    if (made && !alias.empty()) batch.aliases.emplace(alias, *made);
}

// Fills the result of a batch: what was created (capped) and the aliases.
void report(const Batch& batch, Reply& reply) {
    Json created = Json::make_array();
    std::size_t created_count = 0, destroyed = 0, changed = 0;
    for (const Delta& d : batch.editor.deltas()) {
        if (!d.before) {
            if (++created_count <= 200) created.push(to_string(d.id));
        } else if (!d.after) {
            ++destroyed;
        } else {
            ++changed;
        }
    }
    reply.result.set("created", std::move(created)).set("created_total", created_count);
    reply.result.set("changed", changed).set("destroyed", destroyed);
    Json aliases = Json::make_object();
    std::size_t shown = 0;
    for (const auto& [name, id] : batch.aliases) {
        if (++shown > 1000) break;
        aliases.set(name, to_string(id));
    }
    reply.result.set("aliases", std::move(aliases));
    reply.warnings = batch.warnings;
}

Result<Reply> apply(Call& call) {
    const Json::Array& ops = *call.args.find("ops")->as_array();
    if (ops.size() > call.engine.options.max_batch_ops) {
        return fail(ErrorCode::limit_exceeded,
                    std::format("a batch holds at most {} operations", call.engine.options.max_batch_ops), "ops");
    }
    const std::string label = text_of(call.args, "label");
    return mutate(call, label.empty() ? "scene.apply" : label, "commit",
                  [&](Editor& editor, Reply& reply) -> Result<void> {
        Batch batch{.call = call, .editor = editor};
        for (std::size_t i = 0; i < ops.size() && batch.errors.size() < kMaxErrors; ++i) {
            if (i % 256 == 0) {
                if (auto live = call.checkpoint(); !live) return live;
            }
            const std::string at = index_path("ops", i);
            const Json::Object* object = ops[i].as_object();
            if (!object) {
                batch.add(at, "an operation must be an object", &ops[i]);
                continue;
            }
            const OpSpec* op = find_op(text_of(ops[i], "op"));
            if (!op) {
                batch.add(join_path(at, "op"), "unknown or missing operation", ops[i].find("op"),
                          ErrorCode::invalid_value,
                          "One of: create, set, patch, remove, destroy, reparent, duplicate, scatter");
                continue;
            }
            Json::Object rest;
            rest.reserve(object->size());
            for (const auto& member : *object) {
                if (member.first != "op") rest.push_back(member);
            }
            run_op(batch, *op, Json(std::move(rest)), at);
        }
        if (!batch.errors.empty()) return fail(std::move(batch.errors));
        report(batch, reply);
        return {};
    });
}

// The entity.* commands are single operations without the "ops[0]." prefix.
template <const char* Name>
Result<Reply> single(Call& call) {
    return mutate(call, std::string("entity.") + Name, "commit", [&](Editor& editor, Reply& reply) -> Result<void> {
        Batch batch{.call = call, .editor = editor};
        run_op(batch, *find_op(Name), call.args, "");
        if (!batch.errors.empty()) return fail(std::move(batch.errors));
        report(batch, reply);
        return {};
    });
}

constexpr char kCreate[] = "create";
constexpr char kSet[] = "set";
constexpr char kPatch[] = "patch";
constexpr char kRemove[] = "remove";
constexpr char kDestroy[] = "destroy";
constexpr char kReparent[] = "reparent";
constexpr char kDuplicate[] = "duplicate";

// ---- Scene files ----

Result<std::filesystem::path> scene_file(const Engine::Impl& engine, const std::string& given) {
    if (given.empty()) return fail(ErrorCode::invalid_value, "no scene path yet; give one", "path");
    if (given.size() > 1024) return fail(ErrorCode::invalid_value, "the path is longer than 1024 bytes", "path");
    auto resolved = platform::resolve_within(engine.options.project, given);
    if (!resolved) {
        for (Error& e : resolved.error()) e.path = "path";
    }
    return resolved;
}

// scene.save writes new files and existing scene files, and nothing else in the project: not build
// files, not what is in hidden directories such as .git, and not the engine's own .aether.
Result<void> may_write_scene(const Engine::Impl& engine, const std::filesystem::path& target) {
    std::error_code error;
    const auto root = std::filesystem::weakly_canonical(std::filesystem::absolute(engine.options.project, error), error);
    for (const auto& part : target.lexically_relative(root)) {
        if (part.string().starts_with('.')) {
            return fail(ErrorCode::permission_denied, "scenes are not written into hidden files or directories", "path");
        }
    }
    if (!std::filesystem::exists(target, error)) return {};
    if (std::filesystem::is_regular_file(target, error)) {
        constexpr std::string_view kStart = "{\"format\":\"aether.scene\"";
        std::ifstream in(target, std::ios::binary);
        std::string start(kStart.size(), '\0');
        in.read(start.data(), static_cast<std::streamsize>(start.size()));
        if (in && start == kStart) return {};
        // Perhaps written by hand, with other spacing.
        if (const auto text = platform::read_file(target, scene::kSceneLimits.max_bytes)) {
            if (const auto json = parse_json(*text, scene::kSceneLimits)) {
                const Json* format = json->find("format");
                if (format && format->as_string() && *format->as_string() == "aether.scene") return {};
            }
        }
    }
    return fail(ErrorCode::permission_denied, "the file exists and is not an Aether scene; it was left alone", "path");
}

Result<void> may_replace(const Call& call) {
    Engine::Impl& engine = call.engine;
    const Json* discard = call.args.find("discard");
    if (discard && *discard->as_bool()) return {};
    if (!engine.transactions.empty()) {
        return fail({.code = ErrorCode::conflict, .message = "there are open transactions that would be lost",
                     .hint = "Commit or roll them back, or pass discard: true"});
    }
    if (engine.dirty()) {
        return fail({.code = ErrorCode::conflict, .message = "the scene has unsaved changes",
                     .hint = "Save with scene.save, or pass discard: true"});
    }
    return {};
}

// What a new project looks at: a floor in the sun, which also makes the sky, and a camera. All else is at its defaults.
// The floor has tiles to judge sizes by, and as a whole the colour and the gloss of the one in Unreal's Basic level (its tiles have 0.18 and
// 0.23, roughness 0.5 and 0.65: docs/research/default-look.md); or it is of one matt grey, 0.18, for measurements.
Result<void> furnish(World& world, bool tiles) {
    struct Part { std::string_view name, component, fields, transform; };
    static constexpr std::array<Part, 3> kParts{{
        // To the left of the view and a little behind it: things have a lit and a shaded side, and their shadows can be seen.
        {"sun", "DirectionalLight", "{}", R"({"rotation":{"deg":[-35,-80,0]}})"},
        {"floor", "MeshRenderer", R"({"mesh":"asset:plane"})", R"({"scale":[1000,1,1000]})"},
        {"camera", "Camera", R"({"active":true})", R"({"position":[0,1.7,6],"rotation":{"deg":[-8,0,0]}})"},
    }};
    for (const Part& p : kParts) {
        auto id = world.create({scene::Name{std::string(p.name)}});
        if (!id) return fail(std::move(id.error()));
        for (const auto& [component, fields] : {std::pair{p.component, p.fields}, std::pair{std::string_view("Transform"), p.transform}})
            if (auto ok = world.patch(*id, component, *parse_json(fields)); !ok) return ok;
        if (p.name != "floor") continue;
        // Solid, with its top where it is drawn. Sizes are multiplied by the scale: all 1000 m, 10 cm thick.
        if (auto ok = world.patch(*id, "Collider", *parse_json(R"({"size":[1,0.1,1],"offset":[0,-0.05,0]})")); !ok) return ok;
        const std::string_view material = tiles ? R"({"base_color":[0.21,0.21,0.21],"roughness":0.565,"base_color_texture":"asset:tiles"})" : R"({"base_color":[0.18,0.18,0.18],"roughness":0.8})";
        if (auto ok = world.patch(*id, "Material", *parse_json(material)); !ok) return ok;
    }
    return {};
}

Result<Reply> scene_new(Call& call) {
    if (auto ok = may_replace(call); !ok) return fail(std::move(ok.error()));
    World world;
    world.reserve_ids(call.engine.authored.next_id());
    if (const std::string content = text_of(call.args, "content"); content == "default" || content == "plain")
        if (auto ok = furnish(world, content == "default"); !ok) return fail(std::move(ok.error()));
    call.engine.replace_world(std::move(world));
    call.engine.scene_path.clear();
    call.engine.scene_hash = 0;
    call.engine.saved_revision = call.engine.revision();
    call.engine.scene_replaced(call.session.session, "");
    return Reply{};
}

Result<Reply> scene_load(Call& call) {
    Engine::Impl& engine = call.engine;
    if (auto ok = may_replace(call); !ok) return fail(std::move(ok.error()));
    std::string given = text_of(call.args, "path");
    auto path = scene_file(engine, given);
    if (!path) return fail(path.error());
    // scene.save adds the extension, so loading the same name has to find the file.
    std::error_code ignored;
    if (!std::filesystem::path(given).has_extension() && !std::filesystem::exists(*path, ignored)) {
        given += ".scene";
        path = scene_file(engine, given);
        if (!path) return fail(path.error());
    }
    auto text = platform::read_file(*path, scene::kSceneLimits.max_bytes);
    if (!text) return fail(std::move(text.error()));
    auto world = scene::load_scene(*text);
    if (!world) return fail(std::move(world.error()));
    if (world->size() > engine.options.max_entities) {
        return fail(ErrorCode::limit_exceeded, "the scene has too many entities", "path");
    }
    engine.replace_world(std::move(*world));
    engine.scene_path = given;
    engine.scene_hash = engine.seen_files[path->string()] = checksum(*text);
    engine.saved_revision = engine.revision();
    engine.scene_replaced(call.session.session, given);
    Reply reply;
    reply.result.set("path", path->string()).set("entities", engine.authored.size());
    return reply;
}

// Throws away recovered work and the files set aside as unreadable.
Result<Reply> recovery_discard(Call& call) {
    Engine::Impl& engine = call.engine;
    Reply reply;
    if (engine.world_is_recovered) {
        if (auto ok = may_replace(call); !ok) return fail(std::move(ok.error()));
        // Back to the file the work was based on, or to nothing if there is none that loads.
        std::string from = engine.scene_path;
        std::optional<World> saved;
        if (!from.empty()) {
            if (const auto path = scene_file(engine, from)) {
                if (auto text = platform::read_file(*path, scene::kSceneLimits.max_bytes)) {
                    if (auto world = scene::load_scene(*text); world && world->size() <= engine.options.max_entities) {
                        saved = std::move(*world);
                    }
                }
            }
        }
        if (!saved) from.clear();
        engine.replace_world(saved ? std::move(*saved) : World());
        engine.scene_path = from;
        engine.saved_revision = engine.revision();
        engine.scene_replaced(call.session.session, from);
        reply.result.set("scene", from.empty() ? Json() : Json(from)).set("entities", engine.authored.size());
    }
    reply.result.set("discarded", true);
    if (engine.recovery) engine.recovery->remove_set_aside_files();
    return reply;
}

Result<Reply> scene_save(Call& call) {
    Engine::Impl& engine = call.engine;
    std::string given = text_of(call.args, "path");
    if (given.empty()) given = engine.scene_path;
    if (!given.empty() && !std::filesystem::path(given).has_extension()) given += ".scene";
    const auto path = scene_file(engine, given);
    if (!path) return fail(path.error());
    if (!engine.held_elsewhere.empty()) return fail(ErrorCode::conflict, engine.held_elsewhere);
    if (auto allowed = may_write_scene(engine, *path); !allowed) return fail(std::move(allowed.error()));
    const Json* overwrite = call.args.find("overwrite");
    if (const auto seen = engine.seen_files.find(path->string());
        seen != engine.seen_files.end() && !(overwrite && *overwrite->as_bool())) {
        std::error_code gone;
        if (std::filesystem::exists(*path, gone)) {
            const auto now = platform::read_file(*path, scene::kSceneLimits.max_bytes);
            if (!now || checksum(*now) != seen->second) {
                return fail({.code = ErrorCode::conflict,
                             .message = given + " has changed on disk since this engine loaded or saved it (a checkout or "
                                                "another tool); nothing was written",
                             .path = "path",
                             .hint = "scene.load it to take those changes, save under another name, or pass "
                                     "overwrite: true to replace them"});
            }
        }
    }
    std::error_code ignored;
    std::filesystem::create_directories(path->parent_path(), ignored);
    auto saved = scene::save_scene(engine.authored);
    if (!saved) return fail(std::move(saved.error()));
    const std::string& text = *saved;
    // Recorded first, so that a kill between the two writes cannot restore older work over this.
    if (engine.recovery) engine.recovery->supersede(engine.revision(), given, text);
    if (auto written = platform::write_file_atomic(*path, text); !written) return fail(std::move(written.error()));
    engine.scene_path = given;
    engine.scene_hash = engine.seen_files[path->string()] = checksum(text);
    engine.saved_revision = engine.revision();
    Reply reply;
    reply.result.set("path", path->string()).set("bytes", text.size()).set("entities", engine.authored.size());
    return reply;
}

Result<Reply> scene_validate(Call& call) {
    Engine::Impl& engine = call.engine;
    Reply reply;
    const std::string given = text_of(call.args, "path");
    std::optional<World> loaded;
    if (!given.empty()) {
        const auto path = scene_file(engine, given);
        if (!path) return fail(path.error());
        auto text = platform::read_file(*path, scene::kSceneLimits.max_bytes);
        if (!text) return fail(std::move(text.error()));
        auto world = scene::load_scene(*text);
        if (!world) {
            Json problems = Json::make_array();
            for (const Error& e : world.error()) problems.push(to_json(e));
            reply.result.set("valid", false).set("errors", std::move(problems));
            return reply;
        }
        loaded = std::move(*world);
    }
    const World& world = loaded ? *loaded : engine.authored;
    // A live world is valid by construction; these are things that would surprise in a picture.
    std::size_t lights = 0, cameras = 0, active = 0;
    for (const ComponentType type : {ComponentType::directional_light, ComponentType::point_light,
                                     ComponentType::spot_light, ComponentType::rect_light, ComponentType::sky_light}) {
        lights += world.query({&type, 1}).size();
    }
    const ComponentType camera = ComponentType::camera;
    for (const EntityId id : world.query({&camera, 1})) {
        ++cameras;
        active += world.get<scene::Camera>(id)->active ? 1u : 0u;
    }
    if (world.size() && !lights) reply.warnings.emplace_back("the scene has no lights");
    if (world.size() && !cameras) reply.warnings.emplace_back("the scene has no camera");
    if (active > 1) reply.warnings.emplace_back("more than one camera is marked active");
    Json::Array issues = engine.asset_issues(world);
    if (!issues.empty()) reply.warnings.emplace_back("some asset references show nothing, or not yet; see issues");
    reply.result.set("issues", Json(std::move(issues)));
    reply.result.set("valid", true).set("entities", world.size()).set("lights", lights).set("cameras", cameras);
    // May be meant, so it is no warning.
    const ComponentType sun = ComponentType::directional_light, sky = ComponentType::sky_light;
    const bool given_sky = std::ranges::any_of(world.query({&sky, 1}), [&](EntityId id) { return world.get<scene::SkyLight>(id)->nits > 0; });
    if (!given_sky && std::ranges::any_of(world.query({&sun, 1}), [&](EntityId id) {
            const Vec3 c = world.get<scene::DirectionalLight>(id)->color;
            return std::max({c.x, c.y, c.z}) > 1.25f * std::min({c.x, c.y, c.z});
        }))
        reply.result.set("hints", Json::make_array().push("a DirectionalLight has a tint, which colours the computed sky too; the air already "
                                                          "reddens sunlight, so white is right for a sun"));
    return reply;
}

}  // namespace

void register_scene_commands(Registry& registry) {
    using namespace shape;
    const Shape batch_result = object({{"created", array(string("ID"), "First 200 new IDs")},
                                       {"created_total", integer("")},
                                       {"changed", integer("")},
                                       {"destroyed", integer("")},
                                       {"aliases", map("$alias to ID")},
                                       {"entry", integer("Journal entry, for txn.undo")}});
    const auto mutation = [&](std::string name, std::string doc, Shape args, Result<Reply> (*handler)(Call&)) {
        registry.add({.name = std::move(name), .game = true, .doc = std::move(doc), .kind = CommandKind::mutation,
                      .args = std::move(args), .result = batch_result, .permission = "scene.write",
                      .undoable = true, .dry_run = true, .in_txn = true, .handler = handler});
    };
    const auto entity = [&](const char* op, Result<Reply> (*handler)(Call&)) {
        mutation(std::string("entity.") + op, find_op(op)->doc, find_op(op)->args, handler);
    };
    entity(kCreate, &single<kCreate>);
    entity(kSet, &single<kSet>);
    entity(kPatch, &single<kPatch>);
    entity(kRemove, &single<kRemove>);
    entity(kDestroy, &single<kDestroy>);
    entity(kReparent, &single<kReparent>);
    entity(kDuplicate, &single<kDuplicate>);

    std::string help = "Run a list of operations as one atomic change. Each is {\"op\": name, ...}:";
    for (const OpSpec& op : scene_ops()) {
        help += "\n  " + op.name + " {";
        const char* separator = "";
        for (const Field& f : op.args.fields) {
            help += separator + f.name + (f.required ? "" : "?");
            separator = ", ";
        }
        help += "}: " + op.doc;
    }
    mutation("scene.apply", std::move(help),
             object({{"ops", array(map("An operation"), "Operations, applied in order", 0, 100'000), true},
                     {"label", string("Shown in the history", 256)}}),
             &apply);

    const Shape discard = boolean("Drop unsaved changes and open transactions");
    registry.add({.name = "scene.new", .doc = "Start a new scene. Clears history and snapshots.",
                  .kind = CommandKind::mutation,
                  .args = object({{"content", one_of({"empty", "default", "plain"},
                                                     "default: a solid floor with tiles of 1 m (/floor), a sun, which also makes "
                                                     "the sky (/sun), and a camera (/camera). plain: the same with a floor "
                                                     "of one grey, albedo 0.18, for measurements. Default empty")},
                                  {"discard", discard}}),
                  .permission = "project.write", .handler = &scene_new});
    registry.add({.name = "recovery.discard",
                  .doc = "Discard work recovered after a crash: go back to the last saved scene file (or an empty "
                         "scene) and delete unreadable recovery files. status shows the recovery state.",
                  .kind = CommandKind::mutation, .args = object({{"discard", discard}}),
                  .result = object({{"discarded", boolean("")}, {"scene", string("")}, {"entities", integer("")}}),
                  .permission = "project.write", .handler = &recovery_discard});
    registry.add({.name = "scene.load", .game = true, .doc = "Load a scene file from the project. Clears history and snapshots.",
                  .kind = CommandKind::mutation,
                  .args = object({{"path", string("Relative to the project directory"), true}, {"discard", discard}}),
                  .result = object({{"path", string("")}, {"entities", integer("")}}),
                  .permission = "project.write", .handler = &scene_load});
    registry.add({.name = "scene.save", .doc = "Save the authored world to a scene file in the project. The file holds only the fields that differ from their defaults (describe), and follows those if a later engine has others.",
                  .kind = CommandKind::mutation,
                  .args = object({{"path", string("Relative to the project directory; default: the current file")},
                                  {"overwrite", boolean("Replace the file even if something else changed it since it was loaded")}}),
                  .result = object({{"path", string("")}, {"bytes", integer("")}, {"entities", integer("")}}),
                  .permission = "project.write", .handler = &scene_save});
    registry.add({.name = "scene.validate",
                  .doc = "Check a scene file, or the current world: missing lights or cameras, and referenced assets that are missing or still loading.",
                  .args = object({{"path", string("File to check; default: the current world")}}),
                  .result = object({{"valid", boolean("")}, {"entities", integer("")}, {"lights", integer("")},
                                    {"cameras", integer("")}, {"errors", array(map(""), "")},
                                    {"issues", array(map("code, entity, reference, message"), "Asset references that show nothing, or not yet")},
                                    {"hints", array(string(""), "What may be meant, but often is not")}}),
                  .handler = &scene_validate});
}

}  // namespace aether::nexus
