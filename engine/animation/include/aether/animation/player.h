#pragma once

// Plays the Animators of one world: which clips each is in and how far, the poses that follow, and where Sockets are then.

#include <algorithm>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "aether/animation/library.h"
#include "aether/scene/world.h"

namespace aether::animation {

// A clip that an Animator is in. The last one is what its component names; those before are being left.
struct Playing {
    std::string clip;    // reference; empty: the pose in the file
    double seconds = 0;  // may lie outside of the clip, see Layer
    float speed = 1;
    bool loop = true;
    float blend_time = 0;
    double since = 0;    // seconds since it was named
    float weight() const { return blend_time > 0 ? static_cast<float>(std::min(since / static_cast<double>(blend_time), 1.0)) : 1.0f; }
};

struct Pose {
    std::shared_ptr<const Rig> rig;
    std::uint64_t number = 0;  // the same only for the same joints; no other pose in the process has it
    std::vector<Mat4> joints;  // in the space of the Animator's entity
};

struct Figure {
    EntityId entity{};         // with the Animator
    std::vector<Pose> poses;   // one per rig that meshes below it have; or else that of its clip
    const Pose* on(const Rig* rig) const;
};

struct SocketPlace {
    EntityId entity{}, animator{};
    Mat4 place{};  // in the space of the Animator's entity
};

// Lives on the world's thread.
class Player {
public:
    explicit Player(Library& library);
    ~Player();

    // Moves every Animator on by `dt` seconds. A new one starts where its component says. Changes of the component take effect
    // here: another clip, or the same one when `restart` is another number, goes over from what is shown; another time jumps.
    void advance(const scene::World& world, double dt);
    // The events of Animator.events that the last advance() passed, in the order of passing, one Animator after another. Only
    // the clip that the component names fires, not those being left.
    struct Fired {
        EntityId entity{};
        std::string name;
    };
    std::span<const Fired> fired() const { return fired_; }
    // Forgets how far they are: from then on, and before the first advance(), the components alone say what is shown.
    void forget();

    // Works out what the next four return. It changes nothing in how things go on, so pictures may be taken at any time.
    void look(const scene::World& world);
    std::span<const Figure> figures() const { return figures_; }
    const Figure* find(EntityId animator) const;
    std::span<const SocketPlace> sockets() const { return sockets_; }  // parents before children
    struct Problem {
        EntityId entity{};
        std::string message;
    };
    std::span<const Problem> problems() const { return problems_; }

    // What an Animator is in, for a saved game.
    struct Kept {
        EntityId entity{};
        scene::Animator seen;  // the component as last taken in
        std::vector<Playing> layers;
    };
    std::vector<Kept> kept() const;  // ascending by entity
    void restore(std::vector<Kept> kept);  // forgets the rest

    // Oldest first.
    std::vector<Playing> playing(const scene::World& world, EntityId animator) const;
    Library& library() { return library_; }

private:
    struct State {
        scene::Animator seen;
        std::vector<Playing> layers;
    };
    struct Cache;
    void clamp(Playing& p, EntityId animator);
    // What playback passed in going from `before` to p.seconds; `fresh`: it starts at `before`, which counts too.
    void fire(const scene::Animator& a, const Playing& p, EntityId animator, double before, bool fresh);

    Library& library_;
    std::unordered_map<EntityId, State> states_;
    std::unordered_map<EntityId, std::vector<std::unique_ptr<Cache>>> caches_;
    std::vector<Figure> figures_;  // ascending by entity
    std::vector<SocketPlace> sockets_;
    std::vector<Problem> problems_;
    std::vector<Fired> fired_;
};

// The local Transform that puts a Socket in its place: relative to its parent as the world has it now.
scene::Transform socket_transform(const scene::World& world, const SocketPlace& socket);

}  // namespace aether::animation
