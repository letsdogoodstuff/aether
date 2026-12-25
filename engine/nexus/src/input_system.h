#pragma once

#include <set>

#include "aether/input/input.h"
#include "internal.h"

namespace aether::nexus {

// The first system of a tick: takes the actions from the devices and from sim.input, and keeps them.
class InputSystem final : public SimSystem {
public:
    struct Run {
        std::uint64_t at = 0, ticks = 0;
        input::Frame frame;
        Json::Array ui{};  // what was done on screens, and pause asked from outside; such a run is one tick
        std::optional<input::Pointer> pointer{};
        Json::Array net{};  // what happened at the network table; such a run is one tick
        // What was asked of authors' scripts, the sources with it, and what the clock decided about them; one tick too.
        Json::Array authors{};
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
    // `recorded`: a recording played again.
    Result<void> queue(const std::vector<Run>& runs, bool recorded = false);
    State action(std::string_view name) const;  // of this tick
    // Of this tick: what the devices did with menus, and the events that were asked for. ScriptSystem makes events of the
    // former, adds them to the latter and has all of them kept.
    const input::Menu& controls() const { return controls_; }
    Json::Array take_events() { return std::exchange(events_, {}); }
    void keep(const Json::Array& events, std::uint64_t tick);
    Result<void> queue_event(Json event);  // for the next tick
    Result<void> queue_pointed(Json event, const input::Pointer& point, std::uint64_t after);  // with the pointer of that tick
    // Network events that sim.input brought for this tick. A run that has any is a replay: it opens no table.
    Json::Array take_net() { return std::exchange(net_, {}); }
    bool replaying() const { return replaying_; }
    void keep_net(const Json::Array& events, std::uint64_t tick);  // in the record, up to 256 MiB of them
    // Of authors' scripts (commands_author.cpp), likewise. A run that was given any does what they say and no more.
    Json::Array take_authors(std::uint64_t tick);  // up to that tick
    const std::map<std::uint64_t, Json::Array>& authors_to_come() const { return queued_authors_; }
    bool replaying_authors() const { return replaying_authors_; }
    void keep_authors(const Json::Array& done, std::uint64_t tick);
    void keep_debt(Json event, std::uint64_t tick);              // of the network, found after the tick's events were kept
    bool record_cut() const { return net_bytes_ > kMostNetBytes; }
    const std::vector<Run>& record() const { return record_; }
    // For saved games: what "pressed" and "released" compare. The record starts anew.
    const input::Frame& previous() const { return previous_; }
    const input::Frame& current() const { return current_; }
    void restore(input::Frame previous, input::Frame current) { previous_ = std::move(previous), current_ = std::move(current); }
    // Actions and pointer buttons that are still down from before a restore(): in the next tick they are held, not pressed.
    void keep_held(input::Frame held, std::optional<input::Pointer> pointer) { kept_ = std::move(held), kept_pointer_ = pointer; }
    // The pointer in this tick and the one before; nullopt while there is none.
    const std::optional<input::Pointer>& pointer() const { return pointer_; }
    const std::optional<input::Pointer>& pointer_before() const { return pointer_before_; }
    void restore_pointer(std::optional<input::Pointer> before, std::optional<input::Pointer> now) { pointer_before_ = before, pointer_ = now; }
    void free_cursor(bool free);
    bool cursor_free() const { return cursor_free_; }

private:
    std::filesystem::file_time_type written() const;
    std::optional<std::filesystem::file_time_type> read_;  // the time of the input.json that was read
    Engine::Impl& engine_;
    std::optional<input::Map> map_;
    input::Frame previous_, current_, kept_;
    input::Menu controls_;
    std::set<std::string, std::less<>> hushed_;  // actions held while a field was typed into, unseen until let go
    Json::Array events_, net_;
    static constexpr std::size_t kMostNetBytes = std::size_t{256} << 20;
    std::size_t net_bytes_ = 0;
    bool replaying_ = false;
    Run* run_of(std::uint64_t tick);  // the record's run of this tick alone; null when the record is full
    bool replaying_authors_ = false;
    std::map<std::uint64_t, Json::Array> queued_events_, queued_net_, queued_authors_;  // by tick
    std::map<std::uint64_t, input::Frame> queued_;  // by tick
    std::map<std::uint64_t, input::Pointer> queued_pointer_;
    std::set<std::uint64_t> recorded_;  // ticks whose pointer is of a recording
    std::optional<input::Pointer> pointer_before_, pointer_, kept_pointer_;
    bool cursor_free_ = false;
    std::vector<Run> record_;
    bool early_ = false;
};

}  // namespace aether::nexus
