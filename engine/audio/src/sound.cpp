#include <algorithm>
#include <cmath>
#include <numbers>

#include "aether/audio/sound.h"

namespace aether::audio {
namespace {

Vec3 position_of(const Mat4& m) { return {m.m[12], m.m[13], m.m[14]}; }

Sound sound_of(const scene::AudioSource& s) {
    return {.path = s.clip, .volume = s.volume, .pitch = s.pitch, .min_distance = s.min_distance, .max_distance = s.max_distance, .loop = s.loop, .spatial = s.spatial};
}

}  // namespace

float attenuation(float distance, float min_distance, float max_distance) {
    if (distance >= max_distance) return 0;
    const float law = min_distance / std::max(distance, min_distance);
    return law * std::min(1.0f, (max_distance - distance) / (0.2f * max_distance));
}

Ears pan(float side) {
    const float angle = (std::clamp(side, -1.0f, 1.0f) + 1) * std::numbers::pi_v<float> / 4;
    Ears ears{std::cos(angle), std::sin(angle)};
    const float least = 0.25f * std::max(ears.left, ears.right);
    ears.left = std::max(ears.left, least);
    ears.right = std::max(ears.right, least);
    return ears;
}

Listener listener_of(const scene::World& scene, Ease* ease, bool advance) {
    using scene::ComponentType;
    Listener out;
    const ComponentType listens = ComponentType::audio_listener, camera = ComponentType::camera, walks = ComponentType::character_controller;
    const auto lowest = [](const std::vector<EntityId>& ids) { return ids.empty() ? EntityId{} : *std::ranges::min_element(ids); };
    out.entity = lowest(scene.query({&listens, 1}));
    const bool by_camera = !out.entity;
    if (by_camera) {
        std::vector<EntityId> cameras = scene.query({&camera, 1}), active = cameras;
        std::erase_if(active, [&](EntityId id) { return !scene.get<scene::Camera>(id)->active; });
        out.entity = lowest(active.empty() ? cameras : active);
    }
    const auto m = out.entity ? scene.world_transform(out.entity) : std::nullopt;
    if (!m) return out;
    out.position = position_of(*m);
    const Vec3 right{m->m[0], m->m[1], m->m[2]};
    const float length = std::sqrt(right.x * right.x + right.y * right.y + right.z * right.z);
    if (length > 0) out.right = {right.x / length, right.y / length, right.z / length};
    if (!by_camera) return out;
    const float back = std::sqrt(m->m[8] * m->m[8] + m->m[9] * m->m[9] + m->m[10] * m->m[10]);
    if (back <= 0) return out;
    const Vec3 eye = out.position, ahead{-m->m[8] / back, -m->m[9] / back, -m->m[10] / back};
    EntityId nearest{};
    float depth = 0, narrowest = 0;
    bool close = false;
    for (const EntityId id : scene.query({&walks, 1})) {
        const auto at = scene.world_transform(id);
        if (!at) continue;
        const Vec3 p = position_of(*at), v{p.x - eye.x, p.y - eye.y, p.z - eye.z};
        const float all = v.x * v.x + v.y * v.y + v.z * v.z, deep = v.x * ahead.x + v.y * ahead.y + v.z * ahead.z;
        close = close || all < 1.5f * 1.5f;  // seen through its eyes, or over its shoulder
        if (deep <= 0) continue;
        const float wide = std::sqrt(std::max(all - deep * deep, 0.0f)) / deep;
        if (!nearest || wide < narrowest || (wide == narrowest && id < nearest)) nearest = id, narrowest = wide, depth = deep;
    }
    if (close) nearest = {}, depth = 0;
    if (ease) {
        constexpr int kTicks = 30;
        const Vec3 moved{eye.x - ease->eye.x, eye.y - ease->eye.y, eye.z - ease->eye.z};
        const bool cut = ease->camera != out.entity || moved.x * moved.x + moved.y * moved.y + moved.z * moved.z > 4 ||
                         ahead.x * ease->ahead.x + ahead.y * ease->ahead.y + ahead.z * ease->ahead.z < 0.87f;
        int left = ease->left;
        float offset = ease->offset;
        if (cut) left = 0, offset = 0;
        else if (nearest != ease->character) offset = ease->depth - depth, left = kTicks;
        const float now = depth + (left > 0 ? offset * static_cast<float>(left) / kTicks : 0);
        if (advance) *ease = {out.entity, nearest, eye, ahead, now, offset, std::max(left - 1, 0)};
        depth = now;
    }
    out.position = {eye.x + ahead.x * depth, eye.y + ahead.y * depth, eye.z + ahead.z * depth};
    return out;
}

Heard Sounds::hear(const Voice& voice, const scene::World& scene, const Listener& listener) {
    const Sound& s = voice.sound;
    if (!s.spatial) return {.ears = {s.volume, s.volume}, .distance = {}};
    Vec3 at = voice.position;
    if (voice.entity)
        if (const auto m = scene.world_transform(voice.entity)) at = position_of(*m);
    const Vec3 off{at.x - listener.position.x, at.y - listener.position.y, at.z - listener.position.z};
    const float distance = std::sqrt(off.x * off.x + off.y * off.y + off.z * off.z);
    const float side = distance > 1e-4f ? (off.x * listener.right.x + off.y * listener.right.y + off.z * listener.right.z) / distance : 0;
    const float gain = s.volume * attenuation(distance, s.min_distance, s.max_distance);
    const Ears ears = pan(side);
    return {.ears = {gain * ears.left, gain * ears.right}, .distance = distance};
}

Voice* Sounds::find(std::uint64_t id) {
    const auto it = std::ranges::lower_bound(voices_, id, {}, &Voice::id);
    return it != voices_.end() && it->id == id ? &*it : nullptr;
}

std::uint64_t Sounds::add(Voice voice) {
    voice.id = next_++;
    voice.step = step_of(*voice.clip, voice.sound.pitch);
    voices_.push_back(std::move(voice));
    return voices_.back().id;
}

void Sounds::tick(const scene::World& scene, std::uint32_t frames, bool paused) {
    ran_out_.clear();
    const bool was_paused = std::exchange(paused_, paused);
    std::erase_if(voices_, [&](Voice& v) {
        // An entity that is gone takes its sounds along.
        if (v.entity && !scene.alive(v.entity)) return true;
        // Not through any of a tick in which it was held: nothing to go on by.
        if (v.fresh ? paused && !v.sound.while_paused : was_paused && !v.sound.while_paused) return false;
        if (std::exchange(v.fresh, false)) return false;
        v.at += v.step * frames_;
        v.gone_on = true;
        const std::uint64_t end = v.clip->frames() << 32;
        if (v.at < end) return false;
        if (v.sound.loop) {
            v.at %= end;
            return false;
        }
        ran_out_.insert(v.id);
        return true;
    });
    frames_ = frames;

    const scene::ComponentType type = scene::ComponentType::audio_source;
    std::vector<EntityId> ids = scene.query({&type, 1});
    std::ranges::sort(ids);
    std::erase_if(sources_, [&](const auto& entry) {
        if (std::ranges::binary_search(ids, entry.first)) return false;
        stop(entry.second.voice, {});
        return true;
    });
    if (paused) return;  // what changed in a source meanwhile is found when the game goes on
    for (const EntityId id : ids) {
        const scene::AudioSource& s = *scene.get<scene::AudioSource>(id);
        const auto [it, seen_first] = sources_.try_emplace(id);
        Source& source = it->second;
        Voice* voice = source.voice ? find(source.voice) : nullptr;
        bool start = seen_first ? s.autoplay : s.restart != source.restart;
        if (!seen_first && s.clip != source.clip) start = start || voice || s.autoplay;
        const bool changed = !seen_first && (s.restart != source.restart || s.clip != source.clip);
        source.restart = s.restart;
        source.clip = s.clip;
        if (changed && voice) {
            stop(source.voice, {});
            voice = nullptr;
        }
        if (voice) {
            voice->sound = sound_of(s);
            voice->step = step_of(*voice->clip, s.pitch);
        }
        if (changed) source.problem.clear();
        if (!start || s.clip.empty()) continue;
        auto clip = clips_(s.clip);
        if (!clip) {
            const Error& error = clip.error().front();
            source.problem = error.hint.empty() ? error.message : error.message + "; " + error.hint;
            continue;
        }
        source.voice = add({.entity = id, .source = true, .sound = sound_of(s), .clip = std::move(*clip), .fresh = false});
    }
}

Result<std::uint64_t> Sounds::play(const Sound& sound, EntityId entity, std::optional<Vec3> position) {
    auto clip = clips_(sound.path);
    if (!clip) return fail(std::move(clip.error()));
    return add({.entity = entity, .position = position.value_or(Vec3{}), .sound = sound, .clip = std::move(*clip)});
}

std::size_t Sounds::limit(std::size_t most, const scene::World& scene, const Listener& listener) {
    std::vector<std::pair<float, std::uint64_t>> one_offs;  // how loud, and which
    for (const Voice& v : voices_) {
        if (v.source) continue;
        const Ears ears = hear(v, scene, listener).ears;
        one_offs.emplace_back(std::max(ears.left, ears.right), v.id);
    }
    if (one_offs.size() <= most) return 0;
    std::ranges::sort(one_offs);  // ids ascend with age
    std::set<std::uint64_t> gone;
    for (std::size_t i = 0; i < one_offs.size() - most; ++i) gone.insert(one_offs[i].second);
    return std::erase_if(voices_, [&](const Voice& v) { return gone.contains(v.id); });
}

std::size_t Sounds::stop(std::optional<std::uint64_t> voice, EntityId entity) {
    return std::erase_if(voices_, [&](const Voice& v) {
        if (voice) return v.id == *voice;
        return !entity || v.entity == entity;
    });
}

KeptSounds Sounds::kept() const { return {voices_, sources_, ran_out_, next_, frames_, paused_}; }

std::vector<std::string> Sounds::restore(KeptSounds kept) {
    std::vector<std::string> missing;
    std::erase_if(kept.voices, [&](Voice& v) {
        auto clip = clips_(v.sound.path);
        if (!clip) {
            missing.push_back(v.sound.path);
            return true;
        }
        v.clip = std::move(*clip);
        v.step = step_of(*v.clip, v.sound.pitch);
        // The file may be another, shorter one than what played.
        v.at = std::min(v.at, v.clip->frames() << 32);
        return false;
    });
    voices_ = std::move(kept.voices);
    sources_ = std::move(kept.sources);
    ran_out_ = std::move(kept.ran_out);
    next_ = kept.next;
    frames_ = kept.frames;
    paused_ = kept.paused;
    return missing;
}

std::vector<Problem> Sounds::problems() const {
    std::vector<Problem> out;
    for (const auto& [id, source] : sources_)
        if (!source.problem.empty()) out.push_back({id, source.clip, source.problem});
    std::set<std::string_view> told;
    for (const Voice& v : voices_)
        if (v.clip->seconds() > 300 && told.insert(v.sound.path).second)
            out.push_back({v.entity, v.sound.path, "longer than 5 minutes: it is held in memory whole, there is no streaming"});
    return out;
}

void Feed::follow(const Sounds& sounds, const scene::World& scene, const Listener& listener, Sink& sink, std::uint32_t glide) {
    struct Wanted {
        const Voice* voice;
        Ears ears;
        float loudness;
    };
    std::vector<Wanted> wanted;
    for (const Voice& v : sounds.voices()) {
        if (dropped_.contains(v.id) || sounds.held(v)) continue;
        const Ears ears = Sounds::hear(v, scene, listener).ears;
        const float loudness = std::max(ears.left, ears.right);
        if (loudness > 0) wanted.push_back({&v, ears, loudness});  // silent ones are not mixed, they only keep time
    }
    if (wanted.size() > kVoices) {
        std::ranges::stable_sort(wanted, std::greater{}, &Wanted::loudness);
        for (std::size_t i = kVoices; i < wanted.size(); ++i)
            if (!wanted[i].voice->sound.loop) dropped_.insert(wanted[i].voice->id);
        wanted.resize(kVoices);
        std::ranges::sort(wanted, {}, [](const Wanted& w) { return w.voice->id; });
    }
    // Those that lose their place go first, so that the mixer has room.
    std::erase_if(sent_, [&](const auto& entry) {
        const auto it = std::ranges::lower_bound(wanted, entry.first, {}, [](const Wanted& w) { return w.voice->id; });
        if (it != wanted.end() && it->voice->id == entry.first) return false;
        // What ran to its end is left to end by itself: its mixer may be a little behind.
        if (!sounds.ran_out(entry.first)) sink.send({.type = Command::Type::stop, .serial = entry.second.serial});
        return true;
    });
    for (const Wanted& w : wanted) {
        const Voice& v = *w.voice;
        const auto [it, started] = sent_.try_emplace(v.id);
        Sent& sent = it->second;
        Command c{.loop = v.sound.loop, .spatial = v.sound.spatial, .ramp_in = v.gone_on, .clip = v.clip.get(), .position = v.at, .step = v.step, .left = w.ears.left, .right = w.ears.right, .glide = glide};
        // A voice that goes from one place to none, or back, is mixed otherwise: fade the one out and the other in.
        const bool anew = !started && sent.spatial != c.spatial;
        if (anew) sink.send({.type = Command::Type::stop, .serial = sent.serial});
        if (started || anew) {
            sent.serial = next_serial_++;
            c.type = Command::Type::start;
        } else if (sent.left == c.left && sent.right == c.right && sent.step == c.step && sent.loop == c.loop) {
            continue;
        } else {
            c.type = Command::Type::update;
        }
        c.serial = sent.serial;
        sent = {sent.serial, c.left, c.right, c.step, c.loop, c.spatial};
        sink.send(c, c.type == Command::Type::start ? v.clip : nullptr);
    }
}

void Feed::clear(Sink& sink) {
    sink.send({.type = Command::Type::stop_all});
    sent_.clear();
    dropped_.clear();
}

std::uint64_t Feed::serial_of(std::uint64_t voice) const {
    const auto it = sent_.find(voice);
    return it == sent_.end() ? 0 : it->second.serial;
}

}  // namespace aether::audio
