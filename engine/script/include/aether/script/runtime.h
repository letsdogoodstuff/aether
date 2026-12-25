#pragma once

// Runs the scripts of one scene. Everything a script can do goes through Host, in terms that have nothing to do with the
// language: a command by name, and components field by field. Nothing here is thread-safe.

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "aether/core/error.h"
#include "aether/core/typed.h"
#include "aether/core/id.h"
#include "aether/core/log.h"
#include "aether/core/math.h"
#include "aether/scene/schema.h"

namespace aether::script {

// An input action as a script sees it in one tick.
struct Action {
    float x = 0, y = 0;  // of a direction or a turn
    bool held = false, was_held = false;  // in this tick and the one before
};

// The mouse pointer while the game has the cursor free. Bits of `held` and `before`: 1 left, 2 right, 4 middle.
struct Pointer {
    float x = 0, y = 0, aspect = 1, wheel = 0;  // x, y: 0 to 1 from the picture's top left
    float height = 1080;                         // of the picture, in pixels
    std::uint8_t held = 0, before = 0;          // in this tick and the one before
    bool over_ui = false;                       // a screen of ui() is under it, or a menu is open
    bool has_ray = false;                       // the scene has a camera
    Vec3 origin{}, direction{};                 // from that camera through the pointer, world space
};

// A typed array that a call was given, taken as it is instead of as a JSON array; the arguments hold an empty one for it.
struct Numbers {
    std::string name;
    std::vector<double> values;
};

class Host {
public:
    // call(), with the typed arrays among the arguments. Who takes none refuses them. What it puts into `returned`
    // becomes typed arrays in the result.
    virtual Result<Json> call_numbers(std::string_view command, const Json& args, const std::vector<Numbers>& numbers,
                                      [[maybe_unused]] std::vector<TypedResult>& returned) {
        if (!numbers.empty()) return fail(ErrorCode::invalid_value, "typed arrays are not taken here", numbers.front().name);
        return call(command, args);
    }
    virtual std::optional<Pointer> pointer() { return std::nullopt; }
    // Empty if there is no action of that name.
    virtual std::optional<Action> action(std::string_view name) = 0;
    // The command layer, as tools have it.
    virtual Result<Json> call(std::string_view command, const Json& args) = 0;
    // An entity ID or /path.
    virtual std::optional<EntityId> find(std::string_view reference) = 0;
    virtual bool alive(EntityId entity) = 0;
    virtual std::string describe(EntityId entity) = 0;  // its path, or else its ID
    // One field of a component, by the index in its schema. Empty if the entity has no such component.
    virtual bool has(EntityId entity, scene::ComponentType type) = 0;
    virtual std::optional<scene::FieldValue> read(EntityId entity, scene::ComponentType type, std::size_t field) = 0;
    virtual Result<void> write(EntityId entity, scene::ComponentType type, std::size_t field, const scene::FieldValue& value) = 0;
    virtual void log(LogLevel level, std::string_view message) = 0;

protected:
    ~Host() = default;
};

// How much a script may do before it is switched off. Work is counted, not timed, so that a slow or busy computer has
// the same run as a fast one. A step is 100 loop turns or calls of the script, more for what the engine does for it: about
// 2 µs on an M4, between 0.6 and 3 by the kind of work.
struct Limits {
    std::size_t memory = std::size_t{16} << 20;  // of one script file, shared by the entities that run it
    std::size_t most_memory = std::size_t{256} << 20;  // that a file may ask for (memory_mb in script({...}))
    std::size_t asked_memory = std::size_t{768} << 20;  // allowed to all files that asked for more than `memory`, together
    std::uint64_t call_steps = 5'000;            // one event of one entity: about 10 ms
    std::uint64_t start_steps = 50'000;          // start(), and loading a file
    std::uint64_t tick_steps = 15'000;           // all scripts of one tick together; those that do not fit go first in the next
    double backstop_ms = 250;                    // of the clock, for what counting does not see
};

struct Problem {
    EntityId entity{};  // 0: of the file as a whole
    std::string file;
    int line = 0, column = 0;  // 0 if unknown
    std::string message;
    bool skipped = false;       // at a network table: the call was passed over, the script stays on
    std::uint32_t player = 0;   // whose message the call was for; 0: none
    bool rests = false;         // and the call is left alone for a second
    bool slow = false;          // of a skipped call: it ran out of steps or time
    bool clock = false;         // it ran past backstop_ms: another run of the same inputs may not be cut there
};

// The JavaScript of a script and of the files it imports, by path within the project.
struct Module {
    std::string path, code;
};

struct Contact {
    EntityId other{};
    bool entered = false;
};

// What became of the way that nav.go sent an entity on: for on_arrive and on_no_path.
struct NavEvent {
    bool arrived = false;
    Vec3 at{};  // where it arrived, or the nearest it got
    std::string reason;
    std::vector<EntityId> blocked_by;
};

// One JavaScript heap for each script file.
class Runtime {
public:
    explicit Runtime(Host& host, Limits limits = {});
    ~Runtime();
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    // Loads or replaces the script `file`. Entities that run it go on with the new code and keep their state where its
    // shape allows; one that was switched off starts again. On failure the old code stays.
    std::optional<Problem> load(const std::string& file, const std::vector<Module>& modules);
    bool loaded(const std::string& file) const;
    struct Memory {
        std::size_t used = 0, allowed = 0;  // bytes of the file's heap
    };
    std::optional<Memory> memory(const std::string& file) const;  // none while it is not loaded

    // Puts `file` (loaded) on the entity, or changes its params. Nothing is run yet.
    void attach(EntityId entity, const std::string& file, const Json& params);
    void detach(EntityId entity);
    std::vector<EntityId> entities() const;  // ascending
    // Whether it has on_enter or on_leave and is running: only then are contacts worth finding.
    bool watches(EntityId entity) const;

    // `seconds` of the simulation: what Date in a script says.
    void begin_tick(double seconds);
    // start() if it has not run yet, on_enter and on_leave for what came and went, on_arrive and on_no_path, update(dt).
    // False if the tick is full and the entity has had no turn: its contacts and events are then the caller's to keep.
    bool tick(EntityId entity, const std::vector<Contact>& contacts, double dt, const std::vector<NavEvent>& events = {});

    // What the script's ui() shows now: a tree as ui.box() and the others make it, not checked here; null if it shows
    // nothing. Empty if the tick is full and it has had no turn: what it showed before stays. ui() only reads: the game is
    // closed to it, and the random numbers it takes are given back.
    std::optional<Json> draw(EntityId entity);

    // While the game is paused only scripts that say `always: true` run: tick() and draw() leave the others as they are
    // (draw answers nothing), and messages to them are dropped.
    void freeze(bool frozen);
    // Whether the script that is running now says `always: true`; asked from within Host::call.
    bool acting_always() const;
    // Whether a network table is open, host or guest; `seconds` of the run, going on while the game is paused. While it
    // is, a call of a script that fails (an exception, its memory, its steps or time) is skipped and the script stays on:
    // other players must not be able to switch a script off. The third call in a row that ran out of steps or time, or the
    // sixtieth that threw, rests for a second and is then tried again. A call for a player's message (on_net, and
    // on_message of what was sent from there) never rests. this.state may be half changed by a call that failed.
    void at_table(bool open, double seconds);
    // Which call of the entity's script rests, and why; empty if none.
    std::string resting(EntityId entity) const;
    // Steps of the calls made for each player's messages since the last time this was asked.
    std::map<std::uint32_t, std::uint64_t> take_player_work();
    // Processor time of the same calls. Another on each computer and each run: whoever acts on it has to record what it did.
    std::map<std::uint32_t, double> take_player_ms();
    // on_ui of the entity's script: what was done on its screen. Call it between tick() and deliver().
    void ui_event(EntityId entity, const Json& event);
    // on_net of the entity's script, also while frozen. `bytes` of the event (base64) arrives as `data`, an ArrayBuffer.
    // Call it between tick() and deliver().
    void net_event(EntityId entity, const Json& event);

    // What is posted from here on is that of this player's message, as what a script sends while it hears one; 0: nobody's.
    // For code in C++ that is called for a player's message.
    void caused_by(std::uint32_t player);
    // A message for on_message of `to`, or of every script if `to` is 0. Scripts post theirs with entity.send and scene.send.
    void post(EntityId to, EntityId from, std::string name, Json data = {});
    // Gives out what was posted, in the order of posting; what receivers send goes into the next round, at most 8. After
    // this nothing is waiting: call it in the tick in which things were posted.
    void deliver();

    // Why an entity's script is switched off; empty while it runs.
    std::string stopped(EntityId entity) const;
    std::vector<Problem> take_problems();

    // For a saved game, between two ticks: each instance's `this.state`, whether it has started, who is inside it, why it is
    // switched off, and where each file's random numbers are. Fails, naming the entity and the field, on a value that cannot
    // be written down (a function, a class instance, a promise). Module-level variables are not saved.
    Result<Json> save();
    // Onto instances that have been attached anew, of files loaded anew; start() does not run again. Where a file's code is
    // not the code that saved, state is taken over as after a change of the file.
    Result<void> restore(const Json& saved);

    struct Impl;

private:
    std::optional<Problem> load(const std::string& file, const std::vector<Module>& modules, bool anew);
    std::unique_ptr<Impl> impl_;
};

// What a script file may say about a parameter: its default, and limits for numbers. A default that is an entity is
// {"entity": "/path"}. Used by Runtime and by whoever checks the params of a scene. Empty if the value fits.
std::string param_problem(const Json& declared, const Json& given);

}  // namespace aether::script
