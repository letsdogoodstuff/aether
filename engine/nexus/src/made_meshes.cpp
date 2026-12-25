// The triangles that a run's colliders have from made meshes: into a saved game or beside a snapshot, and out of them again.

#include "made_meshes.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>

#include "aether/physics/physics.h"
#include "aether/platform/files.h"
#include "internal.h"

namespace aether::nexus {
namespace {

namespace fs = std::filesystem;
constexpr std::size_t kVertex = 3 * sizeof(float), kTriangle = 3 * sizeof(std::uint32_t);
constexpr std::string_view kPiece = "piece-";
static_assert(sizeof(Vec3) == kVertex);

// The positions, then the indices, as they are in memory.
std::string bytes_of_shape(const physics::Geometry& g) {
    std::string out(g.positions.size() * kVertex + g.indices.size() * sizeof(std::uint32_t), '\0');
    std::memcpy(out.data(), g.positions.data(), g.positions.size() * kVertex);
    std::memcpy(out.data() + g.positions.size() * kVertex, g.indices.data(), g.indices.size() * sizeof(std::uint32_t));
    return out;
}

// Null if they are not triangles that mesh.set would have taken.
std::shared_ptr<const physics::Geometry> shape_of_bytes(std::string_view bytes, std::uint64_t vertices, std::uint64_t triangles) {
    if (vertices < 3 || vertices > kMadeVertices || triangles < 1 || triangles > kMadeIndices / 3 || bytes.size() != vertices * kVertex + triangles * kTriangle) return nullptr;
    auto out = std::make_shared<physics::Geometry>();
    out->positions.resize(vertices);
    out->indices.resize(triangles * 3);
    std::memcpy(out->positions.data(), bytes.data(), vertices * kVertex);
    std::memcpy(out->indices.data(), bytes.data() + vertices * kVertex, triangles * kTriangle);
    if (!std::ranges::all_of(out->positions, [](Vec3 p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); })) return nullptr;
    if (!std::ranges::all_of(out->indices, [&](std::uint32_t i) { return i < vertices; })) return nullptr;
    return out;
}

bool is_hash(std::string_view text) {
    return text.size() == 16 && std::ranges::all_of(text, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}
fs::path piece_file(const fs::path& folder, std::string_view hash) { return folder / std::format("{}{}.mesh", kPiece, hash); }

Json line_of(const std::string& mesh, const physics::Geometry& g) {
    return Json(Json::Object{{"mesh", mesh}, {"vertices", std::uint64_t{g.positions.size()}}, {"triangles", std::uint64_t{g.indices.size() / 3}}});
}

}  // namespace

bool made_name(std::string_view name) {
    const auto allowed = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' || c == '/'; };
    return !name.empty() && name.size() <= kMadeName && std::ranges::all_of(name, allowed);
}

Json shapes_for_save(const MadeShapes& shapes) {
    Json out = Json::make_array();
    for (const auto& [mesh, geometry] : shapes) {
        if (!geometry) continue;
        Json one = line_of(mesh, *geometry);
        one.set("data", base64_of(bytes_of_shape(*geometry)));
        out.push(std::move(one));
    }
    return out;
}

MadeShapes shapes_from(const Json& saved, const fs::path& folder, std::map<std::string, std::string>& problems) {
    MadeShapes out;
    const Json* all = saved.find("shapes");
    if (!all) return out;
    if (!all->as_array() || all->as_array()->size() > kMadeMeshes) {
        problems.emplace("the meshes that the game made", "their list is not as written");
        return out;
    }
    std::uint64_t together = 0;
    for (const Json& one : *all->as_array()) {
        const Json *mesh = one.find("mesh"), *v = one.find("vertices"), *t = one.find("triangles"), *data = one.find("data"), *piece = one.find("piece");
        const std::string_view name = mesh && mesh->as_string() ? std::string_view(*mesh->as_string()) : std::string_view{};
        if (!name.starts_with(kMadePrefix) || !made_name(name.substr(kMadePrefix.size()))) {
            problems.emplace("a mesh that the game made", "its name is not one");
            continue;
        }
        const auto broken = [&](std::string why) { problems.emplace(name, std::move(why)); };
        const std::uint64_t vertices = v ? v->as_uint().value_or(0) : 0, triangles = t ? t->as_uint().value_or(0) : 0;
        if (vertices > kMadeVertices || (together += vertices) > kMadeTogether) {
            broken("it has more vertices than a made mesh may have");
            continue;
        }
        std::optional<std::string> bytes;
        if (data && data->as_string()) {
            bytes = bytes_of(*data->as_string());
        } else if (piece && piece->as_string() && is_hash(*piece->as_string()) && !folder.empty()) {
            const fs::path file = piece_file(folder, *piece->as_string());
            auto read = platform::read_file(file, kMadeVertices * kVertex + kMadeIndices * sizeof(std::uint32_t));
            if (!read) {
                broken(std::format("its file {} cannot be read", file.filename().string()));
                continue;
            }
            if (content_hash(*read) != *piece->as_string()) {
                broken(std::format("its file {} is damaged", file.filename().string()));
                continue;
            }
            bytes = std::move(*read);
        }
        auto geometry = bytes ? shape_of_bytes(*bytes, vertices, triangles) : nullptr;
        if (geometry) out.insert_or_assign(std::string(name), std::move(geometry));
        else broken("its triangles are not as written");
    }
    return out;
}

Result<Json> ShapeFiles::write(const fs::path& snapshot, const MadeShapes& shapes) {
    const fs::path folder = snapshot.parent_path();
    Json out = Json::make_array();
    std::set<std::string> names;
    std::map<std::shared_ptr<const physics::Geometry>, std::string> now;  // and those that are not used any more are let go
    for (const auto& [mesh, geometry] : shapes) {
        if (!geometry) continue;
        const auto known = there_.find(geometry);
        std::error_code error;
        std::string hash = known != there_.end() ? known->second : std::string();
        if (hash.empty() || !fs::exists(piece_file(folder, hash), error)) {
            const std::string bytes = bytes_of_shape(*geometry);
            hash = content_hash(bytes);
            if (auto done = platform::write_file_atomic(piece_file(folder, hash), bytes); !done) return fail(std::move(done.error()));
        }
        Json one = line_of(mesh, *geometry);
        one.set("piece", hash);
        out.push(std::move(one));
        names.insert(piece_file({}, hash).string());
        now.insert_or_assign(geometry, std::move(hash));
    }
    there_ = std::move(now);
    named_.insert_or_assign(snapshot, std::move(names));
    return out;
}

void ShapeFiles::clean(const fs::path& folder, const std::vector<fs::path>& snapshots) {
    std::error_code error;
    std::vector<fs::path> pieces;
    for (fs::directory_iterator it(folder, error), end; !error && it != end; it.increment(error))
        if (it->path().filename().string().starts_with(kPiece)) pieces.push_back(it->path());
    if (pieces.empty()) {
        named_.clear();
        return;
    }
    std::erase_if(named_, [&](const auto& one) { return std::ranges::find(snapshots, one.first) == snapshots.end(); });
    for (const fs::path& snapshot : snapshots) {
        if (named_.contains(snapshot)) continue;
        const auto saved = read_save(snapshot);
        if (!saved) return;  // damaged, or another program has it: nobody knows what it names, so all of them stay this time
        std::set<std::string>& own = named_[snapshot];
        if (const Json* all = saved->find("shapes"); all && all->as_array())
            for (const Json& one : *all->as_array())
                if (const Json* piece = one.find("piece"); piece && piece->as_string() && is_hash(*piece->as_string())) own.insert(piece_file({}, *piece->as_string()).string());
    }
    std::set<std::string> needed;
    for (const auto& [snapshot, own] : named_) needed.insert(own.begin(), own.end());
    for (const fs::path& piece : pieces)
        if (!needed.contains(piece.filename().string())) fs::remove(piece, error);
}

}  // namespace aether::nexus
