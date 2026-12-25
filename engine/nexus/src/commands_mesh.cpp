// mesh.set, mesh.remove, mesh.list: meshes made while the game runs.

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <limits>
#include <span>

#include "aether/assets/database.h"
#include "aether/physics/physics.h"
#include "aether/script/runtime.h"
#include "internal.h"
#ifdef AETHER_RENDER
#include "aether/render/mesh.h"
#endif

namespace aether::nexus {
namespace {

constexpr std::size_t kMostGroups = 64;

Result<std::string> reference_of(const Json& args) {
    std::string_view name = *args.find("name")->as_string();
    if (name.starts_with(kMadePrefix)) name.remove_prefix(kMadePrefix.size());
    if (!made_name(name))
        return fail(ErrorCode::invalid_value, std::format("a mesh's name is 1 to {} of letters, digits, _ - . and /", kMadeName), "name");
    return std::string(kMadePrefix) + std::string(name);
}

Result<void> need_run(const Engine::Impl& engine) {
    if (engine.sim.world) return {};
    return fail({.code = ErrorCode::conflict, .message = "nothing is running: a mesh made this way belongs to the run",
                 .hint = "sim.play or sim.step first"});
}

// The numbers of an argument: a script's typed array as it is, else the JSON array. Empty if it was not given.
std::span<const double> values(const Call& call, std::string_view key, std::vector<double>& storage) {
    if (call.numbers)
        for (const script::Numbers& one : *call.numbers)
            if (one.name == key) return one.values;
    if (const Json* given = call.args.find(key)) {
        const Json::Array& a = *given->as_array();
        storage.reserve(a.size());
        for (const Json& v : a) storage.push_back(*v.as_number());
    }
    return storage;
}

// Flat numbers, `each` to a vertex; `vertices` 0: any count.
Result<std::vector<float>> numbers(const Call& call, std::string_view key, std::size_t each, std::size_t vertices) {
    std::vector<float> out;
    if (!call.args.find(key)) return out;
    std::vector<double> storage;
    const std::span<const double> a = values(call, key, storage);
    if (vertices != 0 ? a.size() != vertices * each : a.size() % each != 0)
        return fail(ErrorCode::invalid_value,
                    vertices != 0 ? std::format("{} has {} numbers; {} vertices need {}", key, a.size(), vertices, vertices * each)
                                  : std::format("{} has {} numbers, which is not {} to a vertex", key, a.size(), each),
                    std::string(key));
    out.reserve(a.size());
    for (const double v : a) {
        const float f = static_cast<float>(v);
        if (!std::isfinite(f)) return fail(ErrorCode::invalid_value, std::format("{} holds a number that is none, or too large for a mesh", key), std::string(key));
        out.push_back(f);
    }
    return out;
}

std::vector<Vec3> points(const std::vector<float>& v) {
    std::vector<Vec3> out(v.size() / 3);
    for (std::size_t i = 0; i < out.size(); ++i) out[i] = {v[i * 3], v[i * 3 + 1], v[i * 3 + 2]};
    return out;
}

Vec3 unit(Vec3 v, Vec3 otherwise) {
    const float l = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    return l > 1e-20f && std::isfinite(l) ? Vec3{v.x / l, v.y / l, v.z / l} : otherwise;
}
Vec3 minus(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
void add(Vec3& a, Vec3 b) { a = {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 crossed(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float dotted(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

// Smooth over the triangles that share a vertex, the larger ones weighing more.
std::vector<Vec3> smooth_normals(const std::vector<Vec3>& p, const std::vector<std::uint32_t>& indices) {
    std::vector<Vec3> out(p.size());
    for (std::size_t i = 0; i < indices.size(); i += 3) {
        const std::uint32_t a = indices[i], b = indices[i + 1], c = indices[i + 2];
        const Vec3 n = crossed(minus(p[b], p[a]), minus(p[c], p[a]));
        add(out[a], n), add(out[b], n), add(out[c], n);
    }
    for (Vec3& n : out) n = unit(n, {0, 1, 0});
    return out;
}

// For normal maps, from the UVs, with glTF's sense: V runs down, and w gives the bitangent's sign.
std::vector<std::array<float, 4>> tangents_of(const std::vector<Vec3>& p, const std::vector<Vec3>& normals, const std::vector<std::array<float, 2>>& uvs,
                                              const std::vector<std::uint32_t>& indices) {
    std::vector<Vec3> along(p.size()), up(p.size());
    for (std::size_t i = 0; i < indices.size(); i += 3) {
        const std::uint32_t a = indices[i], b = indices[i + 1], c = indices[i + 2];
        const Vec3 e1 = minus(p[b], p[a]), e2 = minus(p[c], p[a]);
        const float u1 = uvs[b][0] - uvs[a][0], u2 = uvs[c][0] - uvs[a][0];
        const float v1 = uvs[a][1] - uvs[b][1], v2 = uvs[a][1] - uvs[c][1];  // upwards
        const float det = u1 * v2 - u2 * v1;
        if (std::abs(det) < 1e-20f) continue;
        const float s = det > 0 ? 1.0f : -1.0f;  // direction only: the area of the triangle weighs it
        const Vec3 t{s * (e1.x * v2 - e2.x * v1), s * (e1.y * v2 - e2.y * v1), s * (e1.z * v2 - e2.z * v1)};
        const Vec3 bt{s * (e2.x * u1 - e1.x * u2), s * (e2.y * u1 - e1.y * u2), s * (e2.z * u1 - e1.z * u2)};
        for (const std::uint32_t v : {a, b, c}) add(along[v], t), add(up[v], bt);
    }
    std::vector<std::array<float, 4>> out(p.size());
    for (std::size_t i = 0; i < p.size(); ++i) {
        const Vec3 n = normals[i], t = along[i];
        const float d = dotted(n, t);
        const Vec3 flat = unit(minus(t, {n.x * d, n.y * d, n.z * d}), unit(crossed(n, std::abs(n.x) < 0.9f ? Vec3{1, 0, 0} : Vec3{0, 1, 0}), {1, 0, 0}));
        out[i] = {flat.x, flat.y, flat.z, dotted(crossed(n, flat), up[i]) < 0 ? -1.0f : 1.0f};
    }
    return out;
}

Result<void> known_material(Engine::Impl& engine, std::string_view reference, const std::string& path) {
    await_file(engine, reference);
    const assets::AssetDatabase* db = engine.asset_database();
    if (!db) return {};
    if (reference.starts_with("asset:")) reference.remove_prefix(6);
    const auto handle = db->find(reference);
    const auto info = handle ? db->info(*handle) : std::nullopt;
    if (info && info->type == assets::AssetType::material) return {};
    return fail({.code = ErrorCode::not_found, .message = std::format("there is no material \"{}\"", reference), .path = path,
                 .hint = "assets.list says which there are"});
}

// What changed is looked at again: by the pictures, which watch this number, and by the bodies if it is about their triangles.
void changed(Engine::Impl& engine, bool triangles = true) {
    ++engine.meshes_version;
    if (triangles) meshes_changed(engine);
}

Result<Reply> set(Call& call) {
    Engine::Impl& engine = call.engine;
    if (auto ok = need_run(engine); !ok) return fail(std::move(ok.error()));
    auto reference = reference_of(call.args);
    if (!reference) return fail(std::move(reference.error()));

    auto flat = numbers(call, "positions", 3, 0);
    if (!flat) return fail(std::move(flat.error()));
    const std::size_t vertices = flat->size() / 3;
    std::vector<double> storage;
    const std::span<const double> given = values(call, "indices", storage);
    if (vertices < 3 || given.empty())
        return fail({.code = ErrorCode::invalid_value, .message = "a mesh needs at least one triangle", .path = "indices", .hint = "mesh.remove takes one away"});
    if (vertices > kMadeVertices || given.size() > kMadeIndices)
        return fail({.code = ErrorCode::limit_exceeded, .message = std::format("a mesh holds at most {} vertices and {} indices", kMadeVertices, kMadeIndices),
                     .path = vertices > kMadeVertices ? "positions" : "indices", .hint = "make it in pieces, each a mesh of its own"});
    if (given.size() % 3 != 0) return fail(ErrorCode::invalid_value, std::format("{} indices are not three to a triangle", given.size()), "indices");
    std::vector<std::uint32_t> indices;
    indices.reserve(given.size());
    for (const double d : given) {
        if (!(d >= 0 && d < static_cast<double>(vertices) && d == std::floor(d)))
            return fail(ErrorCode::invalid_value, std::format("an index is {}; the vertices are 0 to {}", d, vertices - 1), "indices");
        indices.push_back(static_cast<std::uint32_t>(d));
    }

    std::uint64_t all = vertices;
    for (const auto& [name, one] : engine.sim.meshes)
        if (name != *reference) all += one.vertices;
    if (all > kMadeTogether || (engine.sim.meshes.size() >= kMadeMeshes && !engine.sim.meshes.contains(*reference)))
        return fail({.code = ErrorCode::limit_exceeded, .message = std::format("a run holds at most {} made meshes and {} of their vertices together", kMadeMeshes, kMadeTogether),
                     .path = "name", .hint = "mesh.remove what is not shown any more"});

    auto normals = numbers(call, "normals", 3, vertices);
    if (!normals) return fail(std::move(normals.error()));
    auto uvs = numbers(call, "uvs", 2, vertices);
    if (!uvs) return fail(std::move(uvs.error()));
    auto colors = numbers(call, "colors", 4, vertices);
    if (!colors) return fail(std::move(colors.error()));
    auto weights = numbers(call, "layer_weights", 1, 0);
    if (!weights) return fail(std::move(weights.error()));
    const std::size_t weighted = weights->size() / vertices;
    if (call.args.find("layer_weights") && (weights->size() % vertices != 0 || weighted < 1 || weighted > 8))
        return fail(ErrorCode::invalid_value,
                    std::format("layer_weights has {} numbers; {} vertices need {} for one layer, {} for two, up to {} for eight", weights->size(), vertices, vertices, vertices * 2, vertices * 8),
                    "layer_weights");

    MadeMesh made;
    made.vertices = static_cast<std::uint32_t>(vertices);
    made.triangles = static_cast<std::uint32_t>(indices.size() / 3);
    std::vector<std::array<std::uint32_t, 2>> parts;  // first index, count
    if (const Json* groups = call.args.find("groups")) {
        const Json::Array& a = *groups->as_array();
        if (a.size() > kMostGroups) return fail(ErrorCode::limit_exceeded, std::format("a mesh holds at most {} groups", kMostGroups), "groups");
        std::uint64_t at = 0;
        bool named = false;
        for (std::size_t i = 0; i < a.size(); ++i) {
            const std::uint64_t count = static_cast<std::uint64_t>(std::max(*a[i].find("count")->as_number(), 0.0));
            const std::string path = std::format("groups[{}]", i);
            if (count == 0 || count % 3 != 0 || count > indices.size() - at)
                return fail(ErrorCode::invalid_value, std::format("a group takes the next `count` indices, three to a triangle; {} are left", indices.size() - at), path + ".count");
            const Json* material = a[i].find("material");
            made.materials.push_back(material ? *material->as_string() : std::string());
            if (!made.materials.back().empty()) {
                if (auto ok = known_material(engine, made.materials.back(), path + ".material"); !ok) return fail(std::move(ok.error()));
                named = true;
            }
            parts.push_back({static_cast<std::uint32_t>(at), static_cast<std::uint32_t>(count)});
            at += count;
        }
        if (at != indices.size()) return fail(ErrorCode::invalid_value, std::format("the groups hold {} of the {} indices; together they hold all", at, indices.size()), "groups");
        if (!named) made.materials.clear();
    }

    auto geometry = std::make_shared<physics::Geometry>();
    geometry->positions = points(*flat);
    geometry->indices = indices;
    constexpr float kFar = std::numeric_limits<float>::max();
    made.bounds = {{kFar, kFar, kFar}, {-kFar, -kFar, -kFar}};
    for (const Vec3 p : geometry->positions) {
        made.bounds.min = {std::min(made.bounds.min.x, p.x), std::min(made.bounds.min.y, p.y), std::min(made.bounds.min.z, p.z)};
        made.bounds.max = {std::max(made.bounds.max.x, p.x), std::max(made.bounds.max.y, p.y), std::max(made.bounds.max.z, p.z)};
    }
#ifdef AETHER_RENDER
    render::MeshData data;
    data.positions = geometry->positions;
    data.normals = normals->empty() ? smooth_normals(data.positions, indices) : points(*normals);
    for (Vec3& n : data.normals) n = unit(n, {0, 1, 0});
    for (std::size_t i = 0; i * 2 < uvs->size(); ++i) data.uvs.push_back({(*uvs)[i * 2], (*uvs)[i * 2 + 1]});
    if (!data.uvs.empty()) data.tangents = tangents_of(data.positions, data.normals, data.uvs, indices);
    for (std::size_t i = 0; i * 4 < colors->size(); ++i) {
        std::array<float, 4> c{};
        for (std::size_t k = 0; k < 4; ++k) c[k] = std::clamp((*colors)[i * 4 + k], 0.0f, 1.0f);
        data.colors.push_back(c);
    }
    if (!weights->empty()) {
        data.weighted_layers = static_cast<std::uint32_t>(weighted);
        data.layer_weights.resize(vertices);
        for (std::size_t i = 0; i < vertices; ++i) {
            float sum = 0;
            for (std::size_t k = 0; k < weighted; ++k) sum += std::max((*weights)[i * weighted + k], 0.0f);
            for (std::size_t k = 0; k < weighted && sum > 0; ++k)
                data.layer_weights[i][k] = static_cast<std::uint8_t>(std::max((*weights)[i * weighted + k], 0.0f) / sum * 255 + 0.5f);
        }
    }
    data.indices = std::move(indices);
    for (const auto& [first, count] : parts) data.parts.push_back({first, count});
    auto mesh = render::Mesh::create(*reference, std::move(data));
    if (!mesh) return fail(std::move(mesh.error()));
    made.mesh = std::move(*mesh);
#endif
    // The same triangles again, as a game makes them after its saved run was put back: the bodies stay as they are, and what lies on
    // them does not wake.
    bool other = true;
    const auto keep = [&](const std::shared_ptr<const physics::Geometry>& had) {
        if (!had || had->positions != geometry->positions || had->indices != geometry->indices) return;
        made.geometry = had;
        other = false;
    };
    if (const auto had = engine.sim.meshes.find(*reference); had != engine.sim.meshes.end()) keep(had->second.geometry);
    else if (const auto solid = engine.sim.solids.find(*reference); solid != engine.sim.solids.end()) keep(solid->second);
    if (other) made.geometry = std::move(geometry);
    engine.sim.solids.erase(*reference);

    Reply reply;
    reply.result.set("mesh", *reference).set("vertices", std::uint64_t{made.vertices}).set("triangles", std::uint64_t{made.triangles});
    engine.sim.meshes.insert_or_assign(std::move(*reference), std::move(made));
    changed(engine, other);
    return reply;
}

Result<Reply> remove(Call& call) {
    auto reference = reference_of(call.args);
    if (!reference) return fail(std::move(reference.error()));
    const bool solid = call.engine.sim.solids.erase(*reference) != 0, was = call.engine.sim.meshes.erase(*reference) != 0 || solid;
    if (was) changed(call.engine);
    Reply reply;
    reply.result.set("removed", was);
    return reply;
}

Result<Reply> list(Call& call) {
    Json::Array meshes;
    for (const auto& [name, one] : call.engine.sim.meshes)
        meshes.push_back(Json(Json::Object{{"mesh", name}, {"vertices", std::uint64_t{one.vertices}}, {"triangles", std::uint64_t{one.triangles}}}));
    Reply reply;
    reply.result.set("meshes", std::move(meshes));
    return reply;
}

}  // namespace

void register_mesh_commands(Registry& registry) {
    using namespace shape;
    const Shape name = string("Of the mesh: \"ground/3_4\" is \"runtime:ground/3_4\" where a mesh is named", kMadeName + kMadePrefix.size());
    const Shape numbers_of = array(number(""), "");
    const auto flat = [&](std::string doc) {
        Shape out = numbers_of;
        out.doc = std::move(doc);
        return out;
    };
    registry.add({.name = "mesh.set", .game = true,
                  .doc = "Make or replace a mesh while the game runs, for MeshRenderer.mesh and mesh colliders: \"runtime:<name>\". "
                         "Pictures, light and collisions take the new triangles at once, and the old ones are let go. Make what "
                         "changes often, such as terrain, in pieces: only the piece that is set is built again. The mesh belongs "
                         "to the run: sim.reset, game.restart, game.load and a change of level drop it (mesh.list). After game.load colliders "
                         "still have the triangles they had when the game was saved, until the mesh is made again or removed.",
                  .kind = CommandKind::mutation,
                  .args = object({{"name", name, true},
                                  {"positions", flat("x, y, z of each vertex, in metres"), true},
                                  {"indices", flat("Three to a triangle, counter-clockwise seen from the front"), true},
                                  {"normals", flat("x, y, z of each vertex; left out: smooth, from the triangles")},
                                  {"uvs", flat("u, v of each vertex, v downwards as in glTF")},
                                  {"colors", flat("r, g, b, a of each vertex, linear, 0 to 1; they multiply the material's colour")},
                                  {"layer_weights", flat("For a material with layers: of each vertex one number per layer, in their order, at most 8; of any sum, 0 for all of them means the first")},
                                  {"groups", array(object({{"count", integer("The next so many indices", 3), true},
                                                           {"material", string("Material asset; MeshRenderer.material, if set, overrides them all")}}),
                                                   "Parts with a material each, one after another through all indices")}}),
                  .result = object({{"mesh", string("The reference")}, {"vertices", integer("")}, {"triangles", integer("")}}),
                  .permission = "sim.control", .handler = &set});
    registry.add({.name = "mesh.remove", .game = true,
                  .doc = "Drop a mesh that mesh.set made. What still names it is not drawn and collides with nothing.",
                  .kind = CommandKind::mutation,
                  .args = object({{"name", name, true}}),
                  .result = object({{"removed", boolean("false: there was none")}}),
                  .permission = "sim.control", .handler = &remove});
    registry.add({.name = "mesh.list", .game = true,
                  .doc = "The meshes that mesh.set made in this run.",
                  .kind = CommandKind::query,
                  .args = object({}),
                  .result = object({{"meshes", array(map(""), "mesh, vertices, triangles")}}),
                  .handler = &list});
}

}  // namespace aether::nexus
