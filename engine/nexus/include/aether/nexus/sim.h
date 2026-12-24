#pragma once

#include <cstdint>
#include <string_view>

#include "aether/core/error.h"
#include "aether/scene/world.h"

namespace aether::nexus {

// What a simulation system may do to the running world. Writes go through here so that the
// engine knows which components simulation drives.
class SimContext {
public:
    virtual const scene::World& world() const = 0;
    virtual Result<void> set(EntityId id, scene::ComponentValue value) = 0;
    virtual double dt() const = 0;
    virtual std::uint64_t tick() const = 0;  // 1 for the first tick after play

protected:
    ~SimContext() = default;
};

class SimSystem {
public:
    virtual ~SimSystem() = default;
    virtual std::string_view name() const = 0;
    virtual void tick(SimContext& context) = 0;
    // The running world is new or gone: forget what was built for the one before.
    virtual void reset() {}
    // Stands still while the game is paused (game.pause): the tick is counted, and this system has none of it.
    virtual bool game_time() const { return false; }
};

}  // namespace aether::nexus
