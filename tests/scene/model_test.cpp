// Random operations on World, checked after every step against a plain model that predicts which
// calls succeed and exactly what they stamp. Time-boxed; the seed is printed.
// Reproduce a failure with AETHER_SEED=<seed>.
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>
#include <set>

#include "aether/core/json.h"
#include "aether/scene/schema.h"
#include "aether/scene/serialize.h"
#include "aether/scene/world.h"
#include "support.h"

using namespace aether;
using namespace aether::scene;

namespace {

struct Entity {
    EntityId parent{};
    std::map<std::size_t, ComponentValue> components;  // by type index
    std::array<std::uint64_t, kComponentTypeCount> versions{};
    std::uint64_t structure = 0;
};
using Content = std::map<EntityId, Entity>;

struct Model {
    Content entities;
    std::uint64_t revision = 0;
    std::size_t limit = kMaxEntities;
};

EntityRecord record_of(EntityId id, const Entity& e) {
    EntityRecord out{.id = id, .parent = e.parent, .components = {}};
    for (const auto& [type, value] : e.components) out.components.push_back(value);
    return out;
}

Entity entity_of(const EntityRecord& r) {
    Entity out;
    out.parent = r.parent;
    for (const ComponentValue& c : r.components) out.components[c.index()] = c;
    return out;
}

bool valid_value(const ComponentValue& value) {
    Errors errors;
    validate_component(value, "c", errors);
    return errors.empty();
}

// The rules a World must satisfy, restated independently.
bool consistent(const Content& all) {
    std::set<std::pair<EntityId, std::string>> names;
    for (const auto& [id, e] : all) {
        std::size_t depth = 0;
        for (EntityId at = id; at; ++depth) {
            const auto it = all.find(at);
            if (it == all.end() || depth >= kMaxHierarchyDepth) return false;
            at = it->second.parent;
        }
        for (const auto& [type, value] : e.components) {
            if (!valid_value(value)) return false;
        }
        if (const auto it = e.components.find(0); it != e.components.end()) {
            if (!names.emplace(e.parent, std::get<Name>(it->second).value).second) return false;
        }
    }
    return true;
}

bool same_content(const Content& a, const Content& b) {
    return std::ranges::equal(a, b, [](const auto& x, const auto& y) {
        return x.first == y.first && record_of(x.first, x.second) == record_of(y.first, y.second);
    });
}

// What restore() and apply() do: stamp only what differs. No change, no revision.
void transition(Model& model, const Content& target) {
    if (same_content(model.entities, target)) return;
    const std::uint64_t now = ++model.revision;
    Content out;
    for (const auto& [id, wanted] : target) {
        const auto old = model.entities.find(id);
        Entity e = old == model.entities.end() ? Entity{} : old->second;
        if (old == model.entities.end() || e.parent != wanted.parent) e.structure = now;
        for (std::size_t t = 0; t < kComponentTypeCount; ++t) {
            const auto before = e.components.find(t);
            const auto after = wanted.components.find(t);
            const bool had = before != e.components.end();
            const bool has = after != wanted.components.end();
            if (had != has || (had && before->second != after->second)) e.versions[t] = now;
        }
        e.parent = wanted.parent;
        e.components = wanted.components;
        out[id] = std::move(e);
    }
    model.entities = std::move(out);
}

void insert(Model& model, EntityId id, const EntityRecord& r) {
    Entity e = entity_of(r);
    e.structure = model.revision;
    for (const auto& [type, value] : e.components) e.versions[type] = model.revision;
    model.entities[id] = std::move(e);
}

struct Run {
    struct Branch {
        World world;
        Model model;
    };

    std::mt19937_64 rng;
    std::vector<Branch> branches;
    std::vector<std::pair<Snapshot, Content>> saved;
    std::vector<std::vector<EntityRecord>> graveyard;
    std::uint64_t next_id = 1;  // shared by every branch, like the allocator

    explicit Run(std::uint64_t seed) : rng(seed) { branches.emplace_back(); }

    std::size_t pick(std::size_t n) { return static_cast<std::size_t>(rng() % n); }
    bool chance(std::size_t one_in) { return pick(one_in) == 0; }

    EntityId any_id(const Model& m) {
        if (m.entities.empty() || chance(12)) return chance(2) ? EntityId{} : EntityId{1 + pick(next_id + 3)};
        auto it = m.entities.begin();
        std::advance(it, static_cast<std::ptrdiff_t>(pick(m.entities.size())));
        return it->first;
    }
    EntityId any_parent(const Model& m) { return chance(3) ? EntityId{} : any_id(m); }

    ComponentValue any_component() {
        static constexpr std::array names{"a", "b", "c", "d", "e", "", "x/y"};
        switch (pick(4)) {
            case 0: return Name{names[pick(chance(8) ? names.size() : 5)]};
            case 1: return Transform{.position = {static_cast<float>(pick(3)), 0, 0}};
            case 2: return Material{.roughness = chance(10) ? 2.0f : static_cast<float>(pick(3)) / 4};
            default: return PointLight{};
        }
    }
    std::vector<ComponentValue> any_components() {
        std::map<std::size_t, ComponentValue> by_type;
        for (std::size_t n = pick(4); n-- > 0;) {
            const ComponentValue c = any_component();
            by_type[c.index()] = c;
        }
        std::vector<ComponentValue> out;
        for (auto& [type, c] : by_type) out.push_back(std::move(c));
        return out;
    }

    void create(World& w, Model& m) {
        const auto components = any_components();
        const EntityId parent = any_parent(m);
        Model candidate = m;
        const EntityId id{next_id};
        insert(candidate, id, {.id = id, .parent = parent, .components = components});
        const bool expected = m.entities.size() < m.limit && consistent(candidate.entities);
        const auto result = w.create(components, parent);
        REQUIRE(result.has_value() == expected);
        if (!expected) return;
        REQUIRE(*result == id);
        ++next_id;
        ++m.revision;
        insert(m, id, {.id = id, .parent = parent, .components = components});
    }

    // set, patch and remove: one component of one entity.
    void change(World& w, Model& m) {
        const EntityId id = any_id(m);
        const bool alive = m.entities.contains(id);
        if (chance(4)) {
            const std::size_t type = any_component().index();
            const bool expected = alive && m.entities[id].components.contains(type);
            if (!alive) m.entities.erase(id);
            REQUIRE(w.remove(id, static_cast<ComponentType>(type)).has_value() == expected);
            if (!expected) return;
            m.entities[id].components.erase(type);
            m.entities[id].versions[type] = ++m.revision;
            return;
        }
        ComponentValue value = any_component();
        Content candidate = m.entities;
        bool expected = alive;
        const bool patch = chance(4);
        if (patch) {
            const float roughness = chance(3) ? 9.0f : 0.25f;
            Material base;
            if (alive && candidate[id].components.contains(component_type_index<Material>())) {
                base = std::get<Material>(candidate[id].components[component_type_index<Material>()]);
            }
            base.roughness = roughness;
            value = base;
            if (alive) candidate[id].components[value.index()] = value;
            expected = expected && consistent(candidate);
            REQUIRE(w.patch(id, "Material", Json::make_object().set("roughness", roughness)).has_value() == expected);
        } else {
            if (alive) candidate[id].components[value.index()] = value;
            expected = expected && valid_value(value) && consistent(candidate);
            REQUIRE(w.set(id, value).has_value() == expected);
        }
        if (!expected) return;
        m.entities = std::move(candidate);
        m.entities[id].versions[value.index()] = ++m.revision;
    }

    template <class T>
    static constexpr std::size_t component_type_index() {
        return static_cast<std::size_t>(component_type_v<T>);
    }

    void reparent(World& w, Model& m) {
        const EntityId child = any_id(m);
        const EntityId parent = any_parent(m);
        const bool known = m.entities.contains(child) && (!parent || m.entities.contains(parent));
        bool expected = known;
        Content candidate = m.entities;
        if (known) {
            candidate[child].parent = parent;
            expected = m.entities[child].parent == parent || consistent(candidate);
        }
        REQUIRE(w.set_parent(child, parent).has_value() == expected);
        if (!expected || m.entities[child].parent == parent) return;
        m.entities = std::move(candidate);
        m.entities[child].structure = ++m.revision;
    }

    void destroy(World& w, Model& m) {
        const EntityId id = any_id(m);
        const bool expected = m.entities.contains(id);
        const auto result = w.destroy(id);
        REQUIRE(result.has_value() == expected);
        if (!expected) return;
        std::set<EntityId> gone{id};
        for (std::size_t before = 0; before != gone.size();) {
            before = gone.size();
            for (const auto& [each, e] : m.entities) {
                if (gone.contains(e.parent)) gone.insert(each);
            }
        }
        REQUIRE(result->size() == gone.size());
        for (const EntityRecord& r : *result) REQUIRE(r == record_of(r.id, m.entities.at(r.id)));
        for (const EntityId each : gone) m.entities.erase(each);
        ++m.revision;
        graveyard.push_back(*result);
    }

    void revive(World& w, Model& m) {
        if (graveyard.empty()) return;
        auto records = graveyard[pick(graveyard.size())];
        if (chance(4)) records.front().parent = any_parent(m);
        Model candidate = m;
        bool expected = m.entities.size() + records.size() <= m.limit;
        for (const EntityRecord& r : records) {
            expected = expected && !candidate.entities.contains(r.id);
            insert(candidate, r.id, r);
        }
        expected = expected && consistent(candidate.entities);
        REQUIRE(w.revive(records).has_value() == expected);
        if (!expected) return;
        ++m.revision;
        for (const EntityRecord& r : records) insert(m, r.id, r);
    }

    void apply(World& w, Model& m) {
        std::vector<EntityRecord> upserts;
        std::vector<EntityId> removals;
        for (std::size_t n = pick(3); n-- > 0;) removals.push_back(any_id(m));
        for (std::size_t n = pick(4); n-- > 0;) {
            const EntityId id = any_id(m);
            EntityRecord r{.id = id, .parent = {}, .components = {}};
            if (m.entities.contains(id)) r = record_of(id, m.entities.at(id));
            else if (chance(2)) r.components = any_components();
            if (chance(2)) r.parent = any_parent(m);
            if (chance(3)) r.components = any_components();
            upserts.push_back(std::move(r));
        }
        bool expected = true;
        Content candidate = m.entities;
        for (const EntityId id : removals) expected = expected && m.entities.contains(id);
        for (const EntityId id : removals) candidate.erase(id);
        std::set<EntityId> seen;
        std::size_t created = 0;
        for (const EntityRecord& r : upserts) {
            expected = expected && r.id && r.id.value < next_id && seen.insert(r.id).second &&
                       std::ranges::find(removals, r.id) == removals.end();
            created += m.entities.contains(r.id) ? 0 : 1;
            candidate[r.id] = entity_of(r);
        }
        expected = expected && consistent(candidate) && (created == 0 || candidate.size() <= m.limit);
        REQUIRE(w.apply(upserts, removals).has_value() == expected);
        if (expected) transition(m, candidate);
    }

    void restore(World& w, Model& m) {
        if (saved.empty()) return;
        const auto& [snapshot, content] = saved[pick(saved.size())];
        const bool expected = content.size() <= std::max(m.limit, m.entities.size());
        REQUIRE(w.restore(snapshot).has_value() == expected);
        if (expected) transition(m, content);
    }

    void fork(std::size_t from) {
        Branch copy{branches[from].world.fork(), branches[from].model};
        if (branches.size() < 3) branches.push_back(std::move(copy));
        else branches[pick(branches.size())] = std::move(copy);
    }

    static void compare(const World& w, const Model& m, std::uint64_t next) {
        REQUIRE(w.revision() == m.revision);
        REQUIRE(w.size() == m.entities.size());
        REQUIRE(w.next_id() == next);
        std::vector<EntityId> ids;
        std::map<EntityId, std::vector<EntityId>> children;
        for (const auto& [id, e] : m.entities) {
            ids.push_back(id);
            children[e.parent].push_back(id);
        }
        REQUIRE(w.entities() == ids);
        REQUIRE(w.children({}) == children[EntityId{}]);
        REQUIRE(w.world_transforms().size() == ids.size());
        for (const auto& [id, e] : m.entities) {
            REQUIRE(w.record(id) == std::optional(record_of(id, e)));
            REQUIRE(w.parent(id) == e.parent);
            REQUIRE(w.children(id) == children[id]);
            REQUIRE(w.structure_version(id) == e.structure);
            for (std::size_t t = 0; t < kComponentTypeCount; ++t) {
                REQUIRE(w.component_version(id, static_cast<ComponentType>(t)) == e.versions[t]);
            }
            if (const auto path = w.path(id)) REQUIRE(w.find_path(*path) == id);
        }
    }

    void step() {
        const std::size_t which = pick(branches.size());
        World& w = branches[which].world;
        Model& m = branches[which].model;
        switch (pick(12)) {
            case 0:
            case 1: create(w, m); break;
            case 2: change(w, m); break;
            case 3: change(w, m); break;
            case 4: reparent(w, m); break;
            case 5: destroy(w, m); break;
            case 6: revive(w, m); break;
            case 7: apply(w, m); break;
            case 8: {
                if (saved.size() < 6) saved.emplace_back(w.snapshot(), m.entities);
                else saved[pick(saved.size())] = {w.snapshot(), m.entities};
                break;
            }
            case 9: restore(w, m); break;
            case 10:
                if (chance(6)) fork(which);
                else change(w, m);
                break;
            default:
                if (chance(4)) {
                    m.limit = chance(2) ? kMaxEntities : pick(16);
                    w.set_entity_limit(m.limit);
                } else {
                    create(w, m);
                }
                break;
        }
        for (const Branch& b : branches) compare(b.world, b.model, next_id);
        const Branch& b = branches[pick(branches.size())];
        if (chance(3)) {  // catches stale cached records
            const Snapshot snapshot = b.world.snapshot();
            REQUIRE(snapshot.size() == b.model.entities.size());
            for (const auto& [id, e] : b.model.entities) REQUIRE(*snapshot.find(id) == record_of(id, e));
        }
        if (chance(50)) {
            const auto text = test::ok(save_scene(b.world));
            REQUIRE(test::ok(save_scene(test::ok(load_scene(text)))) == text);
        }
    }
};

}  // namespace

TEST_CASE("random operations match the model") {
    const char* fixed = std::getenv("AETHER_SEED");
    const std::uint64_t first = fixed ? std::strtoull(fixed, nullptr, 10) : std::random_device{}();
    std::printf("model test: first seed %llu\n", static_cast<unsigned long long>(first));
    const auto stop = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    std::uint64_t seed = first;
    do {
        CAPTURE(seed);
        Run run(seed);
        for (int i = 0; i < 500; ++i) run.step();
        ++seed;
    } while (!fixed && std::chrono::steady_clock::now() < stop);
}
