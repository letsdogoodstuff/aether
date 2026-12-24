#include "aether/animation/library.h"

#include <algorithm>
#include <format>

#include "aether/assets/database.h"
#include "aether/assets/scene.h"

namespace aether::animation {

using assets::AssetHandle, assets::AssetType;

void Library::refresh(std::uint64_t version) {
    if (version_ == version) return;
    version_ = version;
    places_.clear();
    // Rigs and clips stay if a new look finds the same in the new content, as after a change of textures only. So poses do not
    // count as changed then.
    for (auto it = clips_.begin(); it != clips_.end();) {
        it->second.current = false;
        const bool used = it->first.first.use_count() > 1 && std::ranges::any_of(rigs_, [&](const auto& r) { return r.second.rig == it->first.first; });
        it = used ? std::next(it) : clips_.erase(it);
    }
}

Library::Place& Library::place(const std::string& reference) {
    const auto [it, fresh] = places_.try_emplace(reference);
    if (!fresh) return it->second;
    const assets::AssetDatabase* db = database_();
    if (db == nullptr) return it->second;
    if (const auto handle = db->find(reference)) it->second.asset = handle->value;
    const std::string_view whole = reference;
    if (const auto model = db->find(whole.substr(0, whole.find('#')))) it->second.model = model->value;
    return it->second;
}

std::shared_ptr<const Rig> Library::rig_of(std::uint64_t model) {
    const assets::AssetDatabase* db = database_();
    const auto content = db != nullptr && model != 0 ? db->model(AssetHandle{model}) : nullptr;
    if (!content) return nullptr;
    RigEntry& entry = rigs_[model];
    if (entry.model.lock() == content) return entry.rig;
    auto made = Rig::create(*content);
    entry.model = content;
    if (!made) entry.rig = nullptr;
    else if (!entry.rig || !entry.rig->same_as(**made)) entry.rig = std::move(*made);
    return entry.rig;
}

std::shared_ptr<const Rig> Library::rig(const std::string& reference) { return rig_of(place(reference).model); }

std::optional<SkinUse> Library::skin(const std::string& mesh) {
    Place& p = place(mesh);
    if (p.skin_known) return p.skin;
    const assets::AssetDatabase* db = database_();
    const auto content = db != nullptr && p.asset != 0 ? db->model(AssetHandle{p.asset}) : nullptr;
    const auto info = content ? db->info(AssetHandle{p.asset}) : std::nullopt;
    const auto index = content ? db->index_of(AssetHandle{p.asset}) : std::nullopt;
    p.skin_known = true;
    if (!info || !index || info->type != AssetType::mesh) return p.skin;
    std::vector<Mat4> places;
    for (const assets::Node& node : content->nodes) {
        const Mat4 local = compose(node.local.position, node.local.rotation, node.local.scale);
        places.push_back(node.parent >= 0 ? places[static_cast<std::size_t>(node.parent)] * local : local);
        if (node.mesh != static_cast<std::int32_t>(*index) || node.skin < 0) continue;
        if (auto found = rig_of(p.model)) p.skin = SkinUse{std::move(found), static_cast<std::uint32_t>(node.skin), affine_inverse(places.back())};
        break;
    }
    return p.skin;
}

const Library::ClipFound& Library::clip(const std::string& reference, const std::shared_ptr<const Rig>& rig) {
    ClipEntry& entry = clips_[{rig, reference}];
    if (entry.current) return entry.found;
    entry.current = true;
    const Place& p = place(reference);
    const assets::AssetDatabase* db = database_();
    const auto content = db != nullptr && p.model != 0 ? db->model(AssetHandle{p.model}) : nullptr;
    const auto info = content && p.asset != 0 ? db->info(AssetHandle{p.asset}) : std::nullopt;
    const auto index = info ? db->index_of(AssetHandle{p.asset}) : std::nullopt;
    if (!content) {
        entry.found = {};
    } else if (!info || !index || info->type != AssetType::animation) {
        std::string list;
        std::vector<std::string> names;
        for (const assets::AnimationData& a : content->animations) names.push_back(a.name);
        const std::vector<std::string> keys = assets::sub_asset_keys(names);
        for (std::size_t i = 0; i < std::min<std::size_t>(keys.size(), 12); ++i) list += (i == 0 ? "" : ", ") + keys[i];
        const std::string file = reference.substr(0, reference.find('#'));
        entry.found = {nullptr, keys.empty() ? std::format("{} has no clips", file)
                                             : std::format("'{}' is not a clip. {}#animation/ has {}{}", reference, file, list, keys.size() > 12 ? std::format(" and {} more", keys.size() - 12) : "")};
        entry.content.clear();
    } else if (!entry.found.clip || entry.content != info->content_hash) {
        auto made = Clip::create(*rig, *content, *index);
        entry.content = info->content_hash;
        entry.found = made ? ClipFound{std::move(*made), {}} : ClipFound{nullptr, made.error().front().message};
    }
    return entry.found;
}

}  // namespace aether::animation
