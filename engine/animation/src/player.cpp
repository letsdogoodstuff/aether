#include "aether/animation/player.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <format>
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

}  // namespace

struct Player::Cache {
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
    for (const auto& [id, state] : states_) out.push_back({id, state.seen, state.layers});
    std::ranges::sort(out, {}, &Kept::entity);
    return out;
}

void Player::restore(std::vector<Kept> kept) {
    forget();
    for (Kept& k : kept) states_[k.entity] = {std::move(k.seen), std::move(k.layers)};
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

void Player::fire(const scene::Animator& a, const Playing& p, EntityId animator, double before, bool fresh) {
    const Json::Array* events = a.events.as_array();
    if (!events || events->empty() || p.clip.empty()) return;
    double length = 0;
    if (const auto it = caches_.find(animator); it != caches_.end())
        for (const auto& cache : it->second)
            if (const auto& found = library_.clip(p.clip, cache->pose.rig); found.clip) {
                length = static_cast<double>(found.clip->seconds());
                break;
            }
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
        if (fresh) {
            s.layers = {playing_of(now)};
        } else if (!(s.seen == now)) {
            Playing& top = s.layers.back();
            if (now.clip != s.seen.clip || now.restart != s.seen.restart) {
                Playing next = playing_of(now);
                next.blend_time = now.blend_time;
                s.layers.push_back(std::move(next));
                if (s.layers.size() > kMaxLayers) s.layers.erase(s.layers.begin());
                starts = true;
            } else {
                if (now.time != s.seen.time) {
                    top.seconds = static_cast<double>(now.time);
                    starts = true;
                }
                if (top.loop && !now.loop) {
                    // It ends with this round, not with the one long past.
                    const auto cached = caches_.find(id);
                    if (cached != caches_.end())
                        for (const auto& cache : cached->second)
                            if (const auto& found = library_.clip(top.clip, cache->pose.rig); found.clip && found.clip->seconds() > 0) {
                                const auto length = static_cast<double>(found.clip->seconds());
                                top.seconds -= std::floor(top.seconds / length) * length;
                                break;
                            }
                }
                top.loop = now.loop;
                top.speed = now.speed;
            }
        }
        s.seen = now;
        for (Playing& p : s.layers) {
            const double before = p.seconds;
            p.seconds += static_cast<double>(p.speed) * dt;
            if (&p == &s.layers.back()) fire(now, p, id, before, starts);
            p.since += dt;
            clamp(p, id);
        }
        // What lies below a clip that is fully there is not seen again.
        for (std::size_t i = s.layers.size(); i-- > 1;)
            if (s.layers[i].weight() >= 1) {
                s.layers.erase(s.layers.begin(), s.layers.begin() + static_cast<std::ptrdiff_t>(i));
                break;
            }
    }
}

std::vector<Playing> Player::playing(const scene::World& world, EntityId animator) const {
    if (const auto it = states_.find(animator); it != states_.end()) return it->second.layers;
    const auto* a = world.get<scene::Animator>(animator);
    return a != nullptr ? std::vector{playing_of(*a)} : std::vector<Playing>{};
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
        const std::vector<Playing> layers = playing(world, id);
        if (rigs.empty() && !layers.back().clip.empty())
            if (auto rig = library_.rig(layers.back().clip)) rigs.push_back(std::move(rig));

        std::vector<std::unique_ptr<Cache>>& caches = caches_[id];
        Figure figure{.entity = id};
        std::string problem;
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
            if (cache.pose.number == 0 || !std::ranges::equal(cache.layers, wanted, same)) {
                cache.poser.pose(*rigs[r], wanted, cache.pose.joints);
                cache.pose.number = next_number();
                cache.layers = std::move(wanted);
            }
            figure.poses.push_back(cache.pose);
        }
        caches.resize(rigs.size());
        if (!plays && !problem.empty()) problems_.push_back({id, "Animator.clip: " + problem});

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
