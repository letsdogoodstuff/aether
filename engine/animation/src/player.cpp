#include "aether/animation/player.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <format>
#include <optional>
#include <unordered_set>

namespace aether::animation {
namespace {

// More than one gets into by changing over at every tick for a while; the oldest go first.
constexpr std::size_t kMaxLayers = 16;

Playing playing_of(const scene::Animator& a) {
    return {.clip = a.clip, .seconds = static_cast<double>(a.time), .speed = a.speed, .loop = a.loop, .blend_time = 0, .since = 0};
}

std::uint64_t next_number() {
    static std::atomic<std::uint64_t> last = 0;
    return ++last;
}

bool same(const Layer& a, const Layer& b) { return a.clip == b.clip && a.seconds == b.seconds && a.loop == b.loop && a.weight == b.weight; }
bool same_over(const Overlay& a, const Overlay& b) {
    return a.group == b.group && a.clip == b.clip && a.seconds == b.seconds && a.loop == b.loop && a.weight == b.weight && a.from == b.from &&
           a.reference == b.reference && a.reference_seconds == b.reference_seconds;
}

Playing playing_of(const scene::AnimatorLayer& l) {
    return {.clip = l.clip, .seconds = static_cast<double>(l.time), .speed = l.speed, .loop = l.loop, .blend_time = l.blend_in, .since = 0,
            .share = l.weight, .blend_out = l.blend_out, .from = l.from, .reference = l.reference, .reference_time = l.reference_time, .additive = l.additive};
}

// What a new Animator is in.
Slots slots_of(const scene::Animator& a) {
    Slots out;
    for (std::size_t i = 0; scene::has_layers(a) && i < out.size(); ++i)
        if (const scene::AnimatorLayer l = scene::animator_layer(a, i); !l.clip.empty()) {
            out[i] = {playing_of(l)};
            out[i].back().blend_time = 0;
        }
    return out;
}

// What lies below a clip that is fully there is not seen again.
void drop_covered(std::vector<Playing>& stack) {
    for (std::size_t i = stack.size(); i-- > 1;)
        if (stack[i].weight() >= 1) {
            stack.erase(stack.begin(), stack.begin() + static_cast<std::ptrdiff_t>(i));
            break;
        }
}

}  // namespace

float Playing::left(double length) const {
    if (loop || speed == 0 || !(length > 0)) return 1;
    const double at = std::clamp(seconds, 0.0, length);
    const double seconds_left = (speed > 0 ? length - at : at) / std::fabs(static_cast<double>(speed));
    if (seconds_left <= 1e-9) return 0;
    return blend_out > 0 ? static_cast<float>(std::min(seconds_left / static_cast<double>(blend_out), 1.0)) : 1.0f;
}

struct Player::Cache {
    std::vector<Overlay> overlays;
    std::vector<Layer> layers;
    Poser poser;
    Pose pose;
};

Player::Player(Library& library) : library_(library) {}
Player::~Player() = default;

const Pose* Figure::on(const Rig* rig) const {
    const auto it = std::ranges::find(poses, rig, [](const Pose& p) { return p.rig.get(); });
    return it == poses.end() ? nullptr : &*it;
}

const Figure* Player::find(EntityId animator) const {
    const auto it = std::ranges::lower_bound(figures_, animator, {}, &Figure::entity);
    return it != figures_.end() && it->entity == animator ? &*it : nullptr;
}

std::vector<Player::Kept> Player::kept() const {
    std::vector<Kept> out;
    out.reserve(states_.size());
    for (const auto& [id, state] : states_) out.push_back({id, state.seen, state.layers, state.slots});
    std::ranges::sort(out, {}, &Kept::entity);
    return out;
}

void Player::restore(std::vector<Kept> kept) {
    forget();
    for (Kept& k : kept) states_[k.entity] = {std::move(k.seen), std::move(k.layers), std::move(k.slots)};
}

void Player::forget() {
    states_.clear();
    caches_.clear();
    figures_.clear();
    sockets_.clear();
    problems_.clear();
    fired_.clear();
}

// Keeps the time of a clip that does not repeat within it, so that it turns round at once when the speed does.
void Player::clamp(Playing& p, EntityId animator) {
    if (p.loop || p.clip.empty()) return;
    const auto it = caches_.find(animator);
    if (it == caches_.end()) return;
    for (const auto& cache : it->second) {
        const auto& found = library_.clip(p.clip, cache->pose.rig);
        if (!found.clip) continue;
        p.seconds = std::clamp(p.seconds, 0.0, static_cast<double>(found.clip->seconds()));
        return;
    }
}

double Player::length_of(const std::string& clip, EntityId animator) const {
    if (const auto it = caches_.find(animator); it != caches_.end())
        for (const auto& cache : it->second)
            if (const auto& found = library_.clip(clip, cache->pose.rig); found.clip) return static_cast<double>(found.clip->seconds());
    return 0;
}

bool Player::follow(Playing& top, EntityId animator, float time, float was_time, float speed, bool loop) const {
    const bool jumps = time != was_time;
    if (jumps) top.seconds = static_cast<double>(time);
    // It ends with this round, not with the one long past.
    if (top.loop && !loop)
        if (const double length = length_of(top.clip, animator); length > 0) top.seconds -= std::floor(top.seconds / length) * length;
    top.loop = loop;
    top.speed = speed;
    return jumps;
}

void Player::fire(const scene::Animator& a, const Playing& p, EntityId animator, double before, bool fresh) {
    const Json::Array* events = a.events.as_array();
    if (!events || events->empty() || p.clip.empty()) return;
    const double length = length_of(p.clip, animator);
    if (!(length > 0)) return;  // perhaps not imported yet
    const bool back = p.seconds < before || (p.seconds == before && p.speed < 0);
    const double low = std::min(before, p.seconds), high = std::max(before, p.seconds);
    std::vector<std::pair<double, const std::string*>> hits;  // where on the way, and its name
    for (const Json& event : *events) {
        const Json *clip = event.find("clip"), *time = event.find("time"), *name = event.find("name");
        if (!clip || !time || !name || !clip->as_string() || !time->as_number() || !name->as_string()) continue;
        if (p.clip != *clip->as_string() && !p.clip.ends_with("#animation/" + *clip->as_string())) continue;
        double t = *time->as_number();
        if (t > length + 1e-4) continue;
        t = std::min(t, length);
        // One round to each side more, for what rounding puts over the edge; the start of a clip has nothing before it.
        double first = 0, last = 0;
        if (p.loop) {
            first = std::floor(low / length) - (fresh && !back ? 0 : 1);
            last = std::min(std::floor(high / length) + (fresh && back ? 0 : 1), first + 18);  // a clip that goes round faster fires no more
        }
        for (double k = first; k <= last; ++k) {
            const double x = k * length + t;
            const bool at_start = fresh && x == before;
            if (at_start || (back ? x < before && x >= p.seconds : x > before && x <= p.seconds)) hits.emplace_back(x, name->as_string());
        }
    }
    std::ranges::stable_sort(hits, [back](const auto& x, const auto& y) { return back ? x.first > y.first : x.first < y.first; });
    for (const auto& [at, name] : hits) fired_.push_back({animator, *name});
}

void Player::advance(const scene::World& world, double dt) {
    fired_.clear();
    const std::array of{scene::ComponentType::animator};
    const std::vector<EntityId> animators = world.query(of);
    if (states_.size() > animators.size()) {
        const std::unordered_set<EntityId> alive(animators.begin(), animators.end());
        std::erase_if(states_, [&](const auto& s) { return !alive.contains(s.first); });
    }
    // clamp() needs the rigs that look() finds. So a new Animator goes on alike whether or not somebody looked at it before.
    if (!std::ranges::all_of(animators, [&](EntityId id) { return caches_.contains(id); })) look(world);
    for (const EntityId id : animators) {
        const scene::Animator& now = *world.get<scene::Animator>(id);
        const auto [it, fresh] = states_.try_emplace(id);
        State& s = it->second;
        bool starts = fresh;  // what is named begins here: new, another clip, or another time
        std::array<bool, scene::kAnimatorLayers> slot_starts{};
        slot_starts.fill(fresh);
        const bool changed = fresh || !(s.seen == now);
        if (fresh) {
            s.layers = {playing_of(now)};
            s.slots = slots_of(now);
        } else if (changed) {
            Playing& top = s.layers.back();
            if (now.clip != s.seen.clip || now.restart != s.seen.restart) {
                Playing next = playing_of(now);
                next.blend_time = now.blend_time;
                s.layers.push_back(std::move(next));
                if (s.layers.size() > kMaxLayers) s.layers.erase(s.layers.begin());
                starts = true;
            } else if (follow(top, id, now.time, s.seen.time, now.speed, now.loop)) {
                starts = true;
            }
            const std::size_t written = now.layers.as_array() ? now.layers.as_array()->size() : 0;
            for (std::size_t k = 0; (scene::has_layers(now) || scene::has_layers(s.seen)) && k < s.slots.size(); ++k) {
                const scene::AnimatorLayer is = scene::animator_layer(now, k), was = scene::animator_layer(s.seen, k);
                std::vector<Playing>& stack = s.slots[k];
                if (is.clip.empty()) {
                    // It stops: a clip that covers nothing comes over it. The blend_out of what is written now, if it is.
                    if (stack.empty() || stack.back().clip.empty()) continue;
                    const bool said = k < written && (*now.layers.as_array())[k].find("blend_out") != nullptr;
                    stack.push_back({.clip = {}, .blend_time = said ? is.blend_out : stack.back().blend_out});
                } else if (stack.empty() || stack.back().clip.empty() || is.clip != was.clip || is.restart != was.restart) {
                    stack.push_back(playing_of(is));
                    slot_starts[k] = true;
                } else {
                    Playing& on = stack.back();
                    slot_starts[k] = follow(on, id, is.time, was.time, is.speed, is.loop);
                    on.share = is.weight;
                    on.blend_out = is.blend_out;
                    on.from = is.from;
                    on.additive = is.additive;
                    on.reference = is.reference;
                    on.reference_time = is.reference_time;
                }
                if (stack.size() > kMaxLayers) stack.erase(stack.begin());
            }
        }
        if (changed) s.seen = now;
        const auto run = [&](std::vector<Playing>& stack, bool from_start) {
            for (Playing& p : stack) {
                const double before = p.seconds;
                p.seconds += static_cast<double>(p.speed) * dt;
                if (&p == &stack.back()) fire(now, p, id, before, from_start);
                p.since += dt;
                clamp(p, id);
            }
            drop_covered(stack);
        };
        run(s.layers, starts);
        for (std::size_t k = 0; k < s.slots.size(); ++k) {
            std::vector<Playing>& stack = s.slots[k];
            if (stack.empty()) continue;
            run(stack, slot_starts[k]);
            if (stack.size() == 1 && stack.front().clip.empty() && stack.front().weight() >= 1) stack.clear();
        }
    }
}

std::vector<Playing> Player::playing(const scene::World& world, EntityId animator) const {
    if (const auto it = states_.find(animator); it != states_.end()) return it->second.layers;
    const auto* a = world.get<scene::Animator>(animator);
    return a != nullptr ? std::vector{playing_of(*a)} : std::vector<Playing>{};
}

Slots Player::slots(const scene::World& world, EntityId animator) const {
    if (const auto it = states_.find(animator); it != states_.end()) return it->second.slots;
    const auto* a = world.get<scene::Animator>(animator);
    return a != nullptr ? slots_of(*a) : Slots{};
}

void Player::look(const scene::World& world) {
    figures_.clear();
    sockets_.clear();
    problems_.clear();
    const std::array animator{scene::ComponentType::animator}, socket{scene::ComponentType::socket};
    const std::vector<EntityId> animators = world.query(animator);
    std::unordered_set<EntityId> placed;
    for (const EntityId id : animators) {
        // Everything below it that has no other Animator nearer.
        std::vector<std::shared_ptr<const Rig>> rigs;
        std::vector<std::pair<EntityId, const scene::Socket*>> found;
        const auto mesh = [&](EntityId e) {
            const auto* m = world.get<scene::MeshRenderer>(e);
            if (m == nullptr) return;
            if (auto rig = library_.rig(m->mesh); rig && !std::ranges::contains(rigs, rig)) rigs.push_back(std::move(rig));
        };
        mesh(id);
        std::vector<EntityId> open = world.children(id);
        std::ranges::reverse(open);
        while (!open.empty()) {
            const EntityId e = open.back();
            open.pop_back();
            if (world.get<scene::Animator>(e) != nullptr) continue;
            mesh(e);
            if (const auto* s = world.get<scene::Socket>(e)) found.emplace_back(e, s);
            const std::vector<EntityId> below = world.children(e);
            open.insert(open.end(), below.rbegin(), below.rend());
        }
        // Not copies: this is done for every figure at every tick.
        const auto known = states_.find(id);
        std::optional<State> unseen;
        if (known == states_.end()) unseen.emplace(State{.seen = {}, .layers = playing(world, id), .slots = slots(world, id)});
        const std::vector<Playing>& layers = unseen ? unseen->layers : known->second.layers;
        const Slots& over = unseen ? unseen->slots : known->second.slots;
        if (rigs.empty() && !layers.back().clip.empty())
            if (auto rig = library_.rig(layers.back().clip)) rigs.push_back(std::move(rig));

        std::vector<std::unique_ptr<Cache>>& caches = caches_[id];
        Figure figure{.entity = id};
        std::string problem, over_problem;
        const auto fault = [&](std::size_t slot, std::string_view key, const std::string& why) {
            const std::string one = std::format("Animator.layers[{}].{}: {}", slot, key, why);
            if (over_problem.find(one) == std::string::npos) over_problem += (over_problem.empty() ? "" : "; ") + one;
        };
        bool plays = layers.back().clip.empty();
        for (std::size_t r = 0; r < rigs.size(); ++r) {
            auto cached = std::ranges::find(caches, rigs[r], [](const auto& c) { return c->pose.rig; });
            if (cached == caches.end()) {
                caches.push_back(std::make_unique<Cache>());
                cached = std::prev(caches.end());
                (*cached)->pose.rig = rigs[r];
            }
            std::rotate(caches.begin() + static_cast<std::ptrdiff_t>(r), cached, std::next(cached));
            Cache& cache = *caches[r];
            std::vector<Layer> wanted;
            for (const Playing& p : layers) {
                Layer l{.clip = nullptr, .seconds = 0, .loop = true, .weight = p.weight()};
                if (!p.clip.empty()) {
                    const Library::ClipFound& clip = library_.clip(p.clip, rigs[r]);
                    if (clip.clip) l = {.clip = clip.clip, .seconds = p.seconds, .loop = p.loop, .weight = p.weight()};
                    if (&p == &layers.back()) {
                        plays |= clip.clip != nullptr;
                        if (problem.empty()) problem = clip.problem;
                    }
                }
                wanted.push_back(std::move(l));
            }
            std::vector<Overlay> overlays;
            for (std::size_t k = 0; k < over.size(); ++k) {
                float uncovered = 1;  // by the clips of the slot that came later
                for (std::size_t i = over[k].size(); i-- > 0 && uncovered > 0;) {
                    const Playing& p = over[k][i];
                    const float cover = uncovered * p.weight();
                    uncovered -= cover;
                    if (p.clip.empty()) continue;
                    const bool top = i + 1 == over[k].size();
                    const Library::ClipFound clip = library_.clip(p.clip, rigs[r]);
                    if (!clip.clip) {
                        if (top && !clip.problem.empty()) fault(k, "clip", clip.problem);
                        continue;
                    }
                    Overlay o{.group = static_cast<std::uint8_t>(k), .clip = clip.clip, .seconds = p.seconds, .loop = p.loop,
                              .weight = cover * p.share * p.left(static_cast<double>(clip.clip->seconds()))};
                    if (!p.from.empty()) {
                        const auto joint = rigs[r]->find(p.from);
                        if (!joint) {
                            // Not on all of the body instead: that would be another picture than was asked for.
                            std::string list;
                            for (std::size_t j = 0; j < std::min<std::size_t>(rigs[r]->size(), 60); ++j) list += (j == 0 ? "" : ", ") + std::string(rigs[r]->name(j));
                            if (r == 0 && top) fault(k, "from", std::format("the figure has no joint '{}'. It has {}", p.from, list));
                            continue;
                        }
                        o.from = *joint;
                    }
                    if (p.additive) {
                        const Library::ClipFound reference = library_.clip(p.reference, rigs[r]);
                        if (!reference.clip) {
                            if (top && !reference.problem.empty()) fault(k, "reference", reference.problem);
                            continue;
                        }
                        o.reference = reference.clip;
                        o.reference_seconds = static_cast<double>(p.reference_time);
                    }
                    if (o.weight > 0) overlays.push_back(std::move(o));
                }
            }
            if (cache.pose.number == 0 || !std::ranges::equal(cache.layers, wanted, same) || !std::ranges::equal(cache.overlays, overlays, same_over)) {
                cache.poser.pose(*rigs[r], wanted, cache.pose.joints, overlays);
                cache.pose.number = next_number();
                cache.layers = std::move(wanted);
                cache.overlays = std::move(overlays);
            }
            figure.poses.push_back(cache.pose);
        }
        caches.resize(rigs.size());
        if (!plays && !problem.empty()) over_problem = "Animator.clip: " + problem + (over_problem.empty() ? "" : "; " + over_problem);
        if (!over_problem.empty()) problems_.push_back({id, std::move(over_problem)});

        for (const auto& [e, s] : found) {
            placed.insert(e);
            const Pose* in = nullptr;
            std::uint32_t joint = 0;
            for (const Pose& p : figure.poses)
                if (const auto j = p.rig->find(s->joint)) {
                    in = &p;
                    joint = *j;
                    break;
                }
            if (in != nullptr) {
                sockets_.push_back({e, id, in->joints[joint]});
            } else if (!figure.poses.empty()) {
                const Rig& rig = *figure.poses.front().rig;
                std::string list;
                for (std::size_t j = 0; j < std::min<std::size_t>(rig.size(), 60); ++j) list += (j == 0 ? "" : ", ") + std::string(rig.name(j));
                problems_.push_back({e, std::format("Socket.joint: the figure has no joint '{}'. It has {}", s->joint, list)});
            }
        }
        figures_.push_back(std::move(figure));
    }
    if (caches_.size() > animators.size()) {
        const std::unordered_set<EntityId> alive(animators.begin(), animators.end());
        std::erase_if(caches_, [&](const auto& c) { return !alive.contains(c.first); });
    }
    // A Socket that hangs below no Animator.
    for (const EntityId e : world.query(socket)) {
        if (placed.contains(e)) continue;
        bool below = false;
        for (EntityId at = world.parent(e); at && !below; at = world.parent(at)) below = world.get<scene::Animator>(at) != nullptr;
        if (!below) problems_.push_back({e, "Socket: there is no Animator above this entity, so it stays where its Transform puts it"});
    }
}

scene::Transform socket_transform(const scene::World& world, const SocketPlace& socket) {
    Mat4 above;
    for (EntityId at = world.parent(socket.entity); at && at != socket.animator; at = world.parent(at))
        if (const auto* t = world.get<scene::Transform>(at)) above = compose(t->position, t->rotation, t->scale) * above;
    const Parts parts = decompose(above == Mat4{} ? socket.place : affine_inverse(above) * socket.place);
    return {.position = parts.translation, .rotation = parts.rotation, .scale = parts.scale};
}

}  // namespace aether::animation
