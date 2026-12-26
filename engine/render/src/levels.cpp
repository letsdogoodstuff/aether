#include "levels.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <tuple>

#include "vec.h"

namespace aether::render {

namespace {

// Levels change what a mesh looks like, so what is see-through, and water that the renderer reads the shape of, stays.
bool may_change(const RenderScene& s, const RenderInstance& i) {
    const SurfaceMaterial& m = s.materials[i.material];
    return i.figure == kNoFigure && i.piece == 0 && !i.backdrop && !(m.see_through() && m.alpha_cutoff < 0) && m.flow == 0 && !m.water();
}

std::size_t triangles(const Mesh& m) { return m.data().indices.size() / 3; }

// What may come later than the scene that names it: rays trace what lets no light through as built ahead, and nothing else.
bool may_wait(const RenderScene& s, const RenderInstance& i) {
    const SurfaceMaterial& m = s.materials[i.material];
    return i.figure == kNoFigure && s.meshes[i.mesh]->data().skin.empty() && !m.see_through() && m.flow == 0 && !m.water();
}

// Only the vertices that a level uses, in the order in which it comes to them.
std::shared_ptr<const Mesh> compacted(const std::shared_ptr<const Mesh>& base, std::uint32_t level) {
    const MeshData& d = base->data();
    const MeshLevel& from = d.levels[level - 1];
    MeshData out;
    out.parts = from.parts;
    out.weighted_layers = d.weighted_layers;
    out.indices.reserve(from.indices.size());
    std::vector<std::uint32_t> number(d.positions.size(), ~0u);
    for (const std::uint32_t i : from.indices) {
        if (number[i] == ~0u) {
            number[i] = static_cast<std::uint32_t>(out.positions.size());
            out.positions.push_back(d.positions[i]);
            out.normals.push_back(d.normals[i]);
            if (!d.uvs.empty()) out.uvs.push_back(d.uvs[i]);
            if (!d.tangents.empty()) out.tangents.push_back(d.tangents[i]);
            if (!d.colors.empty()) out.colors.push_back(d.colors[i]);
            if (!d.layer_weights.empty()) out.layer_weights.push_back(d.layer_weights[i]);
        }
        out.indices.push_back(number[i]);
    }
    auto mesh = Mesh::create(base->name(), std::move(out));
    return mesh ? std::move(*mesh) : base;
}

// The coarsest level whose error stays within `limit` pixels.
std::uint32_t coarsest(const MeshData& d, float scale, float limit) {
    std::uint32_t level = 0;
    while (level < d.levels.size() && d.levels[level].error * scale <= limit) ++level;
    return level;
}

}  // namespace

LevelView level_view(const RenderCamera& camera, std::uint32_t height) {
    const float across = camera.orthographic ? camera.ortho_height : 2 * std::tan(camera.fov_y / 2);
    return {.eye = column(camera.transform, 3), .near_plane = camera.near_plane, .focal = static_cast<float>(height) / std::max(across, 1e-6f), .orthographic = camera.orthographic};
}

float pixels_per_metre(std::span<const LevelView> views, const Mat4& transform, const Bounds& bounds) {
    const float scale = std::max({length(column(transform, 0)), length(column(transform, 1)), length(column(transform, 2))});
    float most = 0;
    for (const LevelView& v : views) {
        const Vec3 nearest{std::clamp(v.eye.x, bounds.min.x, bounds.max.x), std::clamp(v.eye.y, bounds.min.y, bounds.max.y), std::clamp(v.eye.z, bounds.min.z, bounds.max.z)};
        const float away = v.orthographic ? 1.0f : std::max(length(nearest - v.eye), std::max(v.near_plane, 1e-3f));
        most = std::max(most, v.focal / away);
    }
    return most * scale;
}

std::array<std::uint64_t, 2> LevelRoom::of(const RenderScene& scene) {
    std::array<std::uint64_t, 2> all{};
    std::unordered_map<std::uint64_t, std::array<std::uint64_t, 2>> kept;
    std::vector<bool> used;
    for (const auto& mesh : scene.meshes) {
        const auto [at, fresh] = kept.try_emplace(mesh->id());
        if (!fresh) continue;
        std::array<std::uint64_t, 2>& room = at->second;
        if (const auto was = counted_.find(mesh->id()); was != counted_.end()) {
            room = was->second;
        } else {
            const MeshData& d = mesh->data();
            room = {d.positions.size(), d.indices.size()};
            for (const MeshLevel& level : d.levels) {  // a level keeps only the vertices that it names
                used.assign(d.positions.size(), false);
                for (const std::uint32_t i : level.indices)
                    if (!used[i]) used[i] = true, ++room[0];
                room[1] += level.indices.size();
            }
        }
        all[0] += room[0], all[1] += room[1];
    }
    counted_ = std::move(kept);
    return all;
}

std::shared_ptr<const Mesh> Levels::mesh_of(const std::shared_ptr<const Mesh>& base, std::uint32_t level, bool wait, bool make) {
    if (level == 0) return base;
    Made& made = made_[base->id()];
    if (made.levels.empty()) {
        made.base = base;
        made.levels.resize(base->data().levels.size());
        made.coming.resize(base->data().levels.size());
    }
    std::shared_ptr<const Mesh>& slot = made.levels[level - 1];
    if (slot) return slot;
    std::future<std::shared_ptr<const Mesh>>& coming = made.coming[level - 1];
    if (coming.valid()) {
        if (!wait && coming.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return nullptr;
        return slot = coming.get();
    }
    if (!make) return nullptr;
    // A large one takes milliseconds to make, which a live picture does not have.
    const std::size_t count = base->data().levels[level - 1].indices.size() / 3;
    if (!wait && count > 20'000) {
        coming = std::async(std::launch::async, compacted, base, level);
        return nullptr;
    }
    if (!wait) {
        if (count > made_left_) return nullptr;
        made_left_ -= count;
    }
    return slot = compacted(base, level);
}

std::shared_ptr<const RenderScene> Levels::choose(const std::shared_ptr<const RenderScene>& scene, std::span<const LevelView> views, float error_pixels, bool live, Staging* staging) {
    const RenderScene& s = *scene;
    const bool any = error_pixels > 0 && std::ranges::any_of(s.meshes, [](const auto& m) { return !m->data().levels.empty() && m->data().skin.empty(); });
    if (!live && !any) return scene;

    // All parts of an entity get the same level, the finest that any of them asks for.
    const auto key = [&](const RenderInstance& i) { return i.entity.value * 0x9E3779B97F4A7C15u ^ s.meshes[i.mesh]->id(); };
    struct One {
        float scale = 0;  // pixels per metre of the mesh
        std::uint32_t mesh = 0, level = 0;
    };
    std::unordered_map<std::uint64_t, One> entities;
    if (any)
        for (const RenderInstance& i : s.instances) {
            const MeshData& d = s.meshes[i.mesh]->data();
            if (d.levels.empty() || !d.skin.empty()) continue;
            One& one = entities[key(i)];
            one.mesh = i.mesh;
            one.scale = may_change(s, i) ? std::max(one.scale, pixels_per_metre(views, i.transform, i.bounds)) : std::numeric_limits<float>::infinity();
        }
    for (auto& [k, one] : entities) {
        const MeshData& d = s.meshes[one.mesh]->data();
        const bool exact = !std::isfinite(one.scale);
        one.level = exact ? 0 : coarsest(d, one.scale, error_pixels);
        const auto at = live ? shown_.find(k) : shown_.end();
        if (!live || at == shown_.end() || exact) continue;
        const std::uint32_t before = std::min<std::uint32_t>(at->second, static_cast<std::uint32_t>(d.levels.size()));
        if (before == 0 || d.levels[before - 1].error * one.scale <= error_pixels) one.level = std::max(before, coarsest(d, one.scale, 0.8f * error_pixels));
    }
    if (live) {
        shown_.clear();
        for (const auto& [k, one] : entities) shown_.emplace(k, one.level);
    }

    // The mesh of each instance.
    std::vector<std::shared_ptr<const Mesh>> with(s.instances.size());
    std::vector<std::shared_ptr<const Mesh>> ahead;
    // Instances that keep what they showed until another level of their mesh is there, and which one that is.
    struct Change {
        float first = 0;  // finer ones by pixels per metre, the nearest first, then coarser ones, which only save work
        std::shared_ptr<const Mesh> base;
        std::uint32_t level = 0;
    };
    std::vector<Change> changes;
    made_left_ = kMadePerPicture;
    std::unordered_set<std::uint64_t> at_once, asked;
    std::size_t left = kAtOnce;
    std::unordered_map<std::uint64_t, int> late;
    const auto instance_key = [](const RenderInstance& i) { return (i.entity.value * 0x9E3779B97F4A7C15u ^ i.part) * 0x9E3779B97F4A7C15u ^ i.piece; };
    for (std::size_t n = 0; n < s.instances.size(); ++n) {
        const RenderInstance& i = s.instances[n];
        const std::shared_ptr<const Mesh>& base = s.meshes[i.mesh];
        const auto found = entities.find(key(i));
        const std::uint32_t level = found != entities.end() ? found->second.level : 0;
        const bool staged = staging != nullptr && may_wait(s, i);
        if (!staged) {
            with[n] = mesh_of(base, level, true);
            continue;
        }
        const auto last = last_.find(instance_key(i));
        std::shared_ptr<const Mesh> before = last != last_.end() && i.part < last->second->data().parts.size() ? last->second : nullptr;
        // Another level of what it shows: not made before the picture that takes it in.
        const bool changes_level = before && !base->data().levels.empty();
        std::shared_ptr<const Mesh> wanted = mesh_of(base, level, false, !changes_level);
        if (wanted && (present_.contains(wanted->id()) || at_once.contains(wanted->id()) || staging->ready(*wanted))) {
            with[n] = std::move(wanted);
            continue;
        }
        if (!changes_level) {
            const auto waited = late_.find(instance_key(i));
            const int pictures = waited != late_.end() ? waited->second + 1 : 1;
            if (pictures > kLate) {
                with[n] = wanted ? std::move(wanted) : mesh_of(base, level, true);
                continue;
            }
            late.emplace(instance_key(i), pictures);
            if (wanted && triangles(*wanted) <= left) {
                left -= triangles(*wanted);
                at_once.insert(wanted->id());
                with[n] = std::move(wanted);
                continue;
            }
            if (wanted && asked.insert(wanted->id()).second) ahead.push_back(wanted);
        } else {
            const std::size_t count = level == 0 ? triangles(*base) : base->data().levels[level - 1].indices.size() / 3;
            const float scale = found != entities.end() ? found->second.scale : 0.0f;
            changes.push_back({count > triangles(*before) ? scale : -1 / std::max(scale, 1e-6f), base, level});
        }
        with[n] = std::move(before);
        staging->waiting = true;
    }
    // Changes of level share a picture as far as its work goes, and one comes whatever its size. Not while the pictures are
    // late, though not forever; once begun they go on.
    if (!changes.empty() && (staging->on_time || waited_ >= kPatience)) {
        std::ranges::stable_sort(changes, std::greater{}, &Change::first);
        std::size_t meshes = 0, count = 0, bytes = 0;
        const auto add = [&](const Mesh& m) {
            ++meshes;
            count += triangles(m);
            bytes += m.data().positions.size() * 48 + m.data().indices.size() * 4;
        };
        for (const auto& m : ahead) add(*m);
        for (const Change& change : changes) {
            if (meshes >= kFinerMeshes || bytes >= kFinerBytes) break;
            const std::size_t size = change.level == 0 ? triangles(*change.base) : change.base->data().levels[change.level - 1].indices.size() / 3;
            if (!ahead.empty() && count + size > kFinerTriangles) continue;
            const std::shared_ptr<const Mesh> mesh = mesh_of(change.base, change.level, false);
            if (!mesh || !asked.insert(mesh->id()).second) continue;
            add(*mesh);
            ahead.push_back(mesh);
        }
    }
    waited_ = changes.empty() ? 0 : std::min(waited_ + 1, kPatience);
    if (staging != nullptr) staging->ahead = std::move(ahead);
    if (live) late_ = std::move(late);

    std::vector<const Mesh*> of(s.instances.size());
    bool differs = false;
    for (std::size_t n = 0; n < s.instances.size(); ++n) {
        of[n] = with[n].get();
        differs |= of[n] != s.meshes[s.instances[n].mesh].get();
    }
    std::shared_ptr<const RenderScene> out = scene;
    if (differs && scene == from_ && of == of_) {
        out = to_;
    } else if (differs) {
        auto made = std::make_shared<RenderScene>(s);
        // The meshes that are shown, in the order of those they come from, the finer of one mesh first.
        using Which = std::tuple<std::uint32_t, std::size_t, std::uint64_t>;
        const auto which = [](std::uint32_t source, const Mesh& m) { return Which{source, ~triangles(m), m.id()}; };
        std::map<Which, std::pair<std::uint32_t, std::shared_ptr<const Mesh>>> number;
        for (std::size_t n = 0; n < s.instances.size(); ++n)
            if (with[n]) number.try_emplace(which(s.instances[n].mesh, *with[n]), 0, with[n]);
        for (const RenderFigure& f : s.figures)
            for (const RenderFigure::Part& p : f.parts) number.try_emplace(which(p.mesh, *s.meshes[p.mesh]), 0, s.meshes[p.mesh]);
        made->meshes.clear();
        for (auto& [w, at] : number) {
            at.first = static_cast<std::uint32_t>(made->meshes.size());
            made->meshes.push_back(at.second);
        }
        made->instances.clear();
        for (std::size_t n = 0; n < s.instances.size(); ++n) {
            if (!with[n]) continue;
            made->instances.push_back(s.instances[n]);
            made->instances.back().mesh = number.at(which(s.instances[n].mesh, *with[n])).first;
        }
        for (RenderFigure& f : made->figures)
            for (RenderFigure::Part& p : f.parts) p.mesh = number.at(which(p.mesh, *s.meshes[p.mesh])).first;
        std::ranges::stable_sort(made->instances, {}, [](const RenderInstance& i) { return std::tuple(i.mesh, i.part, i.entity); });
        from_ = scene;
        of_ = std::move(of);
        out = to_ = std::move(made);
    } else {
        from_ = to_ = nullptr;
    }
    if (live) {
        last_.clear();
        present_.clear();
        for (std::size_t n = 0; n < s.instances.size(); ++n) {
            if (!with[n]) continue;
            last_.emplace(instance_key(s.instances[n]), with[n]);
            present_.insert(with[n]->id());
        }
    }
    std::erase_if(made_, [](const auto& one) { return one.second.base.expired(); });
    return out;
}

}  // namespace aether::render
