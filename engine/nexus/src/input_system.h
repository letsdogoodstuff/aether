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
    // Drops the map if input.json is not as it was read; true then, and the first time.
    bool changed_on_disk();
    Result<void> queue(const std::vector<Run>& runs);
    State action(std::string_view name) const;  // of this tick
    const std::vector<Run>& record() const { return record_; }
    // For saved games: what "pressed" and "released" compare. The record starts anew.
    const input::Frame& previous() const { return previous_; }
    const input::Frame& current() const { return current_; }
    void restore(input::Frame previous, input::Frame current) { previous_ = std::move(previous), current_ = std::move(current); }
    // Actions that are still down from before a restore(): in the next tick they are held, not pressed.
    void keep_held(input::Frame held) { kept_ = std::move(held); }

private:
    std::filesystem::file_time_type written() const;
    std::optional<std::filesystem::file_time_type> read_;  // the time of the input.json that was read
    Engine::Impl& engine_;
    std::optional<input::Map> map_;
    input::Frame previous_, current_, kept_;
    std::map<std::uint64_t, input::Frame> queued_;  // by tick
    std::vector<Run> record_;
    bool early_ = false;
};

}  // namespace aether::nexus
