#pragma once

#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "internal.h"

namespace aether::nexus {

// Scripts by others than the game's makers: a player's, or what an AI writes while people play (docs/scripting/authors.md).
// JavaScript. The game says who an author is: one name, one heap, one budget a tick, after the game's own scripts.
//
// Nothing in here trusts what an author hands in. An author's scripts reach the world only through Author below, and what
// they change in a tick is written when their turn is over: a turn that the clock had to end has changed nothing, so that a
// replay, which has no clock, leaves it out.
class AuthorSystem final : public SimSystem {
public:
    explicit AuthorSystem(Engine::Impl& engine);
    ~AuthorSystem() override;
    std::string_view name() const override { return "author"; }
    bool game_time() const override { return true; }
    void tick(SimContext& context) override;
    void reset() override;

    // One thing asked, by the game or a tool, as the record has it: {do: "load", author, entity, source}, ... In a replay the
    // record says what was done, and the caller gets what it got then.
    Result<void> ask(Json what);
    Json status(const std::string& author, bool times) const;
    Json status(bool times) const;  // of all
    void screen_event(EntityId on, const Json& event);

    bool any() const { return !authors_.empty(); }
    Json save(bool snapshot);  // one of the guard's, which come by themselves
    Result<void> load(const Json& saved);

private:
    using Ended = script::Runtime::Ended;  // more time or memory than an author may take: their scripts are off then
    struct Author;
    // An author's files by name. One that is handed in anew is for what is loaded after it: what runs goes on with the old one.
    using Files = std::map<std::string, std::shared_ptr<const std::string>>;
    struct Script {
        std::string source;
        std::optional<Files> with;  // the files as it was loaded; none while it does not run
        std::string file;   // in the runtime, named after what it is made of; empty while it does not run
        std::string error;  // why it does not
    };
    struct Mail {
        EntityId to{};
        std::string name;
        Json data;
    };

    // What the clock saw and no step has counted, in ms: that is made up for by waiting. By name, so that no new seat clears it.
    struct Owed {
        double turns = 0, loads = 0;
    };

    Author& author(const std::string& name);  // with a seat from now on
    bool shut(const std::string& name, bool matters);
    void free_seats();
    Result<void> apply(const Json& what);
    void repeat(const Json& what);  // of a replay's record: also what went wrong, for what that left behind
    void look_up(std::uint64_t tick);
    std::string too_early(const std::string& name) const;
    Result<void> put(Author& a, EntityId on, const std::string& source);
    std::string begin(Author& a, EntityId on, Script& script, Ended& ended);  // compiled and attached; why not
    std::vector<script::Module> modules_for(const Author& a, const Script& script) const;
    void end(Author& a, EntityId on);
    void changed(Author& a, EntityId on);  // the script there is another, or none: what a save has read of it is of no use
    void stop(Author& a);  // no heap, no screens, nothing waiting
    std::uint64_t turn(Author& a, Ended& ended);
    std::string settle(Author& a);
    void show(Author& a, EntityId on, const Json& tree);
    void report(Author& a);
    void hand_out();
    double seconds() const;
    bool replaying() const;

    void read_off();
    void write_off();

    Engine::Impl& engine_;
    SimContext* context_ = nullptr;
    std::map<std::string, std::unique_ptr<Author>> authors_;
    std::map<std::string, std::vector<script::Module>> released_;
    std::set<std::string> off_;  // by the host, over runs and starts
    bool off_read_ = false, off_broken_ = false;
    std::map<std::string, bool> said_off_;  // by author.off in this run, or by the record of a replay
    std::set<std::string> shut_;  // who is off by the guard and not by the host: saved games have them as they were
    std::uint64_t each_, all_;   // steps
    Json::Array asked_;          // since the last turn, for the record; in a replay what its record has for the next turn
    std::deque<Json> due_;       // of a replay: what of that has not been done yet
    std::uint64_t due_tick_ = 0;
    std::string next_, handed_;  // who had no turn; whose message was last
    std::map<std::string, Owed> owed_;
    double debt_ = 0, loads_ = 0;  // the same of all together
    Ended ended_ = Ended::no;      // whether what is being asked took more than an author may
    bool early_ = false;           // whether it did not even begin, as there is too much owed
    bool unlike_ = false;        // the replay went on where the run it is of cannot have: no author runs in the rest of it
};

}  // namespace aether::nexus
