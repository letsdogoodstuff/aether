#pragma once

#include "aether/input/input.h"
#include "internal.h"

namespace aether::nexus {

// The first system of a tick: takes the actions from the devices and from sim.input, and keeps them.
class InputSystem final : public SimSystem {
public:
    struct Run {
        std::uint64_t at = 0, ticks = 0;
        input::Frame frame;
    };
    struct State {
        float x = 0, y = 0;
        bool held = false, was_held = false;
    };

    explicit InputSystem(Engine::Impl& engine) : engine_(engine) {}
    std::string_view name() const override { return "input"; }
    void tick(SimContext& context) override;
    void reset() override;

    const input::Map& map();
    Result<void> queue(const std::vector<Run>& runs);
    State action(std::string_view name) const;  // of this tick
    const std::vector<Run>& record() const { return record_; }

private:
    Engine::Impl& engine_;
    std::optional<input::Map> map_;
    input::Frame previous_, current_;
    std::map<std::uint64_t, input::Frame> queued_;  // by tick
    std::vector<Run> record_;
    bool early_ = false;
};

}  // namespace aether::nexus
