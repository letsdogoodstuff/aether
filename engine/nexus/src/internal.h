#pragma once

#include <atomic>
#include <array>
#include <chrono>
#include <cstdint>
#include <vector>
#include <deque>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>

#include "aether/animation/player.h"
#include "aether/assets/types.h"
#include "aether/input/input.h"
#include "aether/core/json.h"
#include "aether/nexus/engine.h"
#include "aether/nexus/project.h"
#include "aether/nexus/registry.h"
#include "aether/scene/schema.h"
#include "aether/script/runtime.h"
#include "made_meshes.h"
#include "recovery.h"

namespace aether::assets { class AssetDatabase; }
namespace aether::animation { class Library; class Player; }
namespace aether::assets { struct MeshData; }
namespace aether::physics { struct Geometry; struct TerrainShape; class World; }
namespace aether::script { struct NavEvent; struct Numbers; }
namespace aether::ui { struct Picture; }

namespace aether::ui {
struct Picture;
}

namespace aether::nexus {

// Snapshots of the run and the line that says it was brought back; commands_guard.cpp.
struct Guard {
    std::chrono::steady_clock::time_point last{};
    bool checkpoint = false;  // game.checkpoint() since the last one
    std::uint64_t number = 0;
    std::set<std::string> held;  // snapshots that are not to be removed
    std::string last_run;        // the newest when the engine started
    std::uint64_t since = 0;     // the number of this run's first snapshot, or of the run it goes on from
    bool said_playing = false;
    struct Written {
        std::string problem;    // why it was not written, if it was not
        bool picture = false;   // it was the run that could not be written out, not the file: that is tried once more
    };
    std::future<Written> writing;
    bool writing_failed = false;  // the picture of the last one, so that the next is not tried out of turn too
    bool said_unwritten = false;
    std::shared_ptr<ShapeFiles> pieces = std::make_shared<ShapeFiles>();  // of whoever writes
    std::string last_input, table;
    std::string notice, notice_detail;  // what the player reads, and below it, in a development run, the place in the code
    bool left_out = false, also_left_out = false;  // also_left_out: the notice says it under its line
    std::chrono::steady_clock::time_point notice_until{};
    bool again = false;               // a snapshot failed and is to be tried once more
    bool failed_for_a_test = false;
    bool notice_pressed = false;       // the button that closed it has not been let go
    std::uint8_t pointer_buttons = 0;  // that were down at the tick before, taken or not
    std::shared_ptr<const ui::Picture> under, composed;
};

using scene::ComponentType;
using scene::ComponentValue;
using scene::EntityRecord;
using scene::kComponentTypeCount;
using scene::World;
using Clock = std::chrono::steady_clock;

// One slot per thing a session can change on an entity: its components, parent and existence.
inline constexpr std::size_t kParentSlot = kComponentTypeCount;
inline constexpr std::size_t kEntitySlot = kComponentTypeCount + 1;
inline constexpr std::size_t kSlotCount = kComponentTypeCount + 2;
// Per transaction. Past either, commit conflicts if anything at all has changed.
inline constexpr std::size_t kMaxRecordedQueries = 64;
inline constexpr std::size_t kMaxRecordedPaths = 100'000;
// Changed entities times recorded queries that commit will evaluate before giving up likewise.
inline constexpr std::size_t kMaxQueryChecks = 1'000'000;
using SessionName = std::shared_ptr<const std::string>;
// Whether these scopes reach the whole scene.
bool unrestricted(const std::vector<std::string>& scopes);
constexpr std::uint32_t bit(std::size_t slot) { return 1u << slot; }
constexpr std::uint32_t bit(ComponentType type) { return bit(static_cast<std::size_t>(type)); }

// The net change to one entity. Either side may be absent (created, destroyed).
struct Delta {
    EntityId id{};
    std::optional<EntityRecord> before;
    std::optional<EntityRecord> after;
};

// What an editor knows about an entity it has read or is about to change.
struct Touch {
    std::optional<EntityRecord> before;
    std::uint32_t written = 0;  // slots
    std::uint32_t read = 0;
};
using Touched = std::map<EntityId, Touch>;

const ComponentValue* component_in(const EntityRecord& record, ComponentType type);
void put_component(EntityRecord& record, ComponentType type, const ComponentValue* value);

// Edits one world and remembers the previous state of everything it changes.
class Editor {
public:
    explicit Editor(World& target) : world_(target) {}
    World& world() { return world_; }
    Touched& touched() { return touched_; }

    Result<EntityId> create(std::vector<ComponentValue> components, EntityId parent);
    Result<void> set(EntityId id, ComponentValue value, std::string_view path);
    Result<void> patch(EntityId id, std::string_view component, const Json& fields, std::string_view path);
    Result<void> remove(EntityId id, ComponentType type);
    Result<void> destroy(EntityId id);
    Result<void> set_parent(EntityId id, EntityId parent);
    void note_read(EntityId id, std::uint32_t slots);

    std::vector<Delta> deltas() const;
    // Puts the world back as it was before this editor.
    void revert();

private:
    Touch& touch(EntityId id);
    World& world_;
    Touched touched_;
};

// Where saved games and caches are written.
inline const std::filesystem::path& data_directory(const EngineOptions& options) { return options.data.empty() ? options.project : options.data; }

// Parents before children.
std::vector<EntityId> subtree(const World& world, EntityId root);
// The box of a mesh, built in or imported, in its own space; none while it is not there.
std::optional<assets::Bounds> mesh_bounds(const Engine::Impl& engine, std::string_view reference);

struct Connection {
    std::string session;
    std::vector<std::string> scopes{"*"};
    bool opened = false;
    bool saw_other_instance = false;  // it was connected to an engine that is gone
};

// What the last start found, for the notice each session gets once.
struct Restored {
    std::size_t entities = 0;
    std::chrono::system_clock::time_point saved_at;
};

struct SessionHistory {
    std::vector<std::uint64_t> undo;  // journal entry numbers
    std::vector<std::uint64_t> redo;
};

struct Txn {
    std::string id;
    std::string session;
    std::string label;
    std::uint64_t connection = 0;
    // Two forks taken at begin: `base` is never edited, so its versions are the authored world's
    // as of then. The overlay's version numbers mean nothing outside the overlay.
    World base;
    World overlay;
    Touched touched;
    bool by_narrow = false;
    std::uint64_t base_revision = 0;
    Clock::time_point last_used;

    // What the transaction was told, to be asked again at commit: queries (as their arguments),
    // the paths its operations named, the subtrees it copied and the placements it computed from.
    std::set<std::string> queries{};
    std::set<std::string> paths{};
    std::set<EntityId> subtrees{}, placements{};
    bool too_many = false;  // more than can be checked: any change at all then conflicts

    void record_query(const Json& args) {
        if (queries.size() < kMaxRecordedQueries) queries.insert(write_json(args));
        else if (!queries.contains(write_json(args))) too_many = true;
    }
    void record_path(const std::string& path) {
        if (paths.size() < kMaxRecordedPaths) paths.insert(path);
        else if (!paths.contains(path)) too_many = true;
    }
};

// A scene write by another session, as a warning owed to everybody who saw the old scene.
struct Replaced {
    std::string by, scene;
};

// A change already made under a client's request key.
struct Done {
    std::string what;  // command and arguments, so that a key cannot stand for two things
    Json response;
};

struct JournalEntry {
    std::uint64_t number = 0;
    std::string session;
    std::string label;
    std::string kind;  // commit, undo, redo, restore, keep
    std::uint64_t revision = 0;
    std::chrono::system_clock::time_point time;
    std::vector<Delta> deltas;
    bool undone = false;
};

struct Simulation {
    enum class State : std::uint8_t { stopped, playing, paused };
    State state = State::stopped;
    std::optional<World> world;
    std::uint64_t tick = 0;
    bool frozen = false;  // game.pause, from the tick after it was asked for
    std::uint64_t still = 0;  // ticks of the run in which it was
    // Seconds of the game that ran: the one clock of what is seen. It stands while the game is paused.
    double clock(double tick_hz) const { return static_cast<double>(tick - still) / tick_hz; }
    Clock::time_point next_tick{};
    std::set<std::pair<EntityId, ComponentType>> driven;
    std::uint64_t driven_world = 0, driven_revision = 0;  // how far forget_dead has looked
    MadeMeshes meshes;  // mesh.set
    MadeShapes solids;  // of a saved run that was put back: what its colliders use, until the game makes the mesh again or removes it
    bool restart = false;  // asked for during the tick, done when it is over
    bool quit = false;     // the same for game.quit
    std::string load;      // the slot of a game.load, the same; of this and a restart the one asked for last
    // game.load_level: where the run is in another scene than the authored one, that scene, its path in the project, and
    // the value that came along.
    std::optional<scene::World> level;
    std::string level_path;
    Json carried;
    struct Level {
        std::string path;
        scene::World world;
        Json carried;
    };
    std::optional<Level> next_level;  // asked for during the tick; of this, game.load and restart the one asked for last
    // What the ticks read from files (assets_awaited): whether it is there, or given up; until when it is waited for at most, while it
    // is; and what the run went without, or got after that.
    bool files_there = false;
    std::optional<Clock::time_point> loading_until;
    Clock::duration waited{};  // by this tick, since a file last came: no longer than EngineOptions::asset_wait
    struct Without {
        std::uint64_t at = 0;  // the first tick for which that is so
        std::string file;
        std::string problem;   // empty: it has come
    };
    std::vector<Without> without;
    // Calls of scripts that the clock cut short, the first of them: another run of the same inputs may not cut there.
    struct Cut {
        std::uint64_t at = 0;
        std::string file;
    };
    std::vector<Cut> cut;
    std::uint64_t cuts = 0;  // all of them
    // Files that a new level brought along and that a window's picture still waits for (picture_awaited), and until when at most. No
    // part of the run's state: how long the picture takes changes when a tick comes, never what it does.
    std::set<std::string> undrawn;
    Clock::time_point undrawn_until{};
    // What the run's changes are against: the level, or the authored world.
    const scene::World& base(const scene::World& authored) const { return level ? *level : authored; }
};

struct Call {
    Engine::Impl& engine;
    const Json& args;
    std::uint64_t connection;
    Connection& session;
    Txn* txn = nullptr;
    bool dry_run = false;
    const std::atomic<bool>* cancel_flag = nullptr;
    Clock::time_point deadline{};  // for a script by Engine::Impl::worked()
    bool script = false;  // from a script: acts on the running world, and is not journalled
    const std::vector<script::Numbers>* numbers = nullptr;  // the typed arrays of a script's call (mesh.set)
    double waited_assets_s = 0;  // before this call: the command was put off until assets were in

    // Fails once the request is cancelled or out of time.
    Result<void> checkpoint() const;
};

struct Engine::Impl {
    explicit Impl(EngineOptions opts);

    // Structured `got` values for this request's errors, by error path. Error::got is flattened by
    // core so that client input is never echoed back; these are scene values, built here.

    EngineOptions options;
    std::thread::id owner = std::this_thread::get_id();
    Logger logger;
    std::string instance;
    Clock::time_point started = Clock::now();

    World authored;
    World scratch;  // equal in content to `authored` between commands; direct edits try themselves here
    std::uint64_t revision_offset = 0;
    std::uint64_t saved_revision = 0;
    std::string scene_path;
    // What each scene file held when this engine last read or wrote it, to notice other writers.
    std::map<std::string, std::uint64_t> seen_files;
    std::uint64_t scene_hash = 0;  // of scene_path's file; 0 if unknown
    std::optional<ProjectClaim> claim;
    std::string held_elsewhere;  // why this engine may not save: another one has the project

    std::unordered_map<std::uint64_t, Connection> connections;
    std::map<std::string, SessionHistory> histories;
    std::map<std::string, std::unique_ptr<Txn>> transactions;
    std::deque<std::string> expired;
    std::uint64_t next_txn = 1;

    std::deque<JournalEntry> journal;
    std::size_t journal_deltas = 0;
    std::uint64_t next_entry = 1;
    // Who last changed each slot. Names are shared; entries for entities long gone are pruned.
    std::unordered_map<EntityId, std::array<SessionName, kSlotCount>> writers;
    std::map<std::string, SessionName> writer_names;
    SessionName writer_name(const std::string& session);
    void prune_writers();
    struct Kept {
        scene::Snapshot snapshot;
        std::string owner;
        bool by_narrow = false;  // a session limited to part of the scene
    };
    std::map<std::string, Kept> snapshots;

    Simulation sim;
    std::vector<std::unique_ptr<SimSystem>> systems;
    class PhysicsSystem* physics = nullptr;  // the one in `systems`, for the commands that ask it
    class ScriptSystem* scripts = nullptr;   // likewise
    class NavSystem* nav = nullptr;          // likewise
    class TerrainSystem* terrain = nullptr;  // likewise, commands_terrain.cpp
    class InputSystem* input = nullptr;      // likewise
    std::shared_ptr<input::Devices> devices;  // what the window reports to
    bool ticking = false;                    // systems are running
    std::atomic<int> game_code = 0;          // calls into the game's C++ that are under way, in a tick or outside one
    // game.restart, game.quit, game.load and game.load_level: what they ask for waits while this holds, for a system of a
    // tick or the game's own code may be on the stack. do_asked() does it, when the tick or the call that ran the code ends.
    bool must_wait() const { return ticking || game_code > 0; }
    void do_asked();
    std::string save_asked;                  // the slot a script asked to save to, done when the tick is over
    bool quit_asked = false;                 // a shipped game has asked to end
    bool changing_level = false;             // with `restarting`: the record of inputs goes on as well
    bool level_changed = false;              // by the last tick
    bool restarting = false;                 // while the systems are reset for game.restart: what a new run keeps of the old
    std::optional<bool> freeze_asked;        // game.pause, for the next tick
    std::set<EntityId> scripts_changed;      // whose Script the request being handled has committed
    void between_ticks(const std::function<void(SimContext&)>& work);  // with a context, as a system has in a tick

    class AudioSystem* audio = nullptr;      // likewise, commands_audio.cpp
    class NetSystem* net = nullptr;          // likewise, commands_net.cpp
    class GameSystem* game = nullptr;        // likewise, commands_game.cpp
    class AuthorSystem* authors = nullptr;   // likewise, commands_author.cpp
    bool keeping_table = false;              // while the systems are reset for a saved game: the network table stays
    // While capture.video films the run tick by tick: only it moves the game, no clock, and no file that has changed is taken up.
    struct Filming {
        bool on = false;
        bool own = false;  // the film's own command is running, which is not refused
        std::size_t picture = 0, pictures = 0;
    };
    Filming filming;
    Guard guard;
    std::vector<std::uint64_t> code_swaps;   // ticks of this run at which the C++ was swapped: its record cannot be replayed

    std::unique_ptr<RecoveryStore> recovery;
    std::string recovery_problem;  // why there is no store, or what was wrong at start
    bool interrupted = false;      // the last engine in this project did not leave cleanly
    std::optional<Restored> restored_at_start;
    bool world_is_recovered = false;  // the authored world came from a recovery file and was not saved
    std::uint64_t captured_revision = 0;
    std::uint64_t seen_failures = 0;
    std::optional<Clock::time_point> capture_due;
    double capture_ms = 0;  // the latest snapshot, on this thread
    std::set<std::string> told_restart;
    std::map<std::string, std::uint64_t> told_problem;  // session to the last trouble it heard of
    std::map<std::string, Replaced> replaced;           // sessions not yet told
    std::map<std::string, Done> done;                   // by session and request key
    std::deque<std::string> done_order;
    // After a command has replaced the scene: tell the others, and keep the old one from coming back.
    void scene_replaced(const std::string& by, const std::string& scene);
    void reserve_ids(std::uint64_t next);

    void enable_recovery(bool discard);
    void recovery_tick(Clock::time_point now);
    RecoveryImage capture();
    void drop_recovery_if_clean();
    void shutdown();
    Json recovery_status() const;
    std::string recovery_trouble() const;
    void add_notices(const Json& request, std::uint64_t connection, Json& response);
    Json handle_request(std::uint64_t connection, const Json& request, const std::atomic<bool>* cancelled);

    std::uint64_t revision() const { return revision_offset + authored.revision(); }
    bool dirty() const { return revision() != saved_revision; }
    Connection& connection(std::uint64_t id);
    JournalEntry* find_entry(std::uint64_t number);

    // Applies deltas to the authored world, journals them and forwards them to a running world.
    // `sync_scratch` is false when the scratch world already holds the change.
    Result<std::uint64_t> commit(std::vector<Delta> deltas, const std::string& session, std::string label,
                                 std::string kind, bool sync_scratch, Reply& reply, bool forward = true);
    // Fails unless every path the deltas touch is within the session's scene.write scope.
    // `after` is a world in which the deltas have happened.
    Result<void> check_scopes(const Connection& session, const World& after, const std::vector<Delta>& deltas) const;
    void forward(const std::vector<Delta>& deltas, Reply& reply);
    void run_tick(std::vector<double>* took = nullptr);  // ms of each system, in their order
    bool live_outdated() const;  // these three in commands_render.cpp, only with AETHER_RENDER
    void publish_live();
    Json gpu_status() const;  // null if the GPU never failed
    void replace_world(World world);

    Json handle(std::uint64_t connection, const Json& request, const std::atomic<bool>* cancelled);

    std::function<void(std::function<void(Result<Reply>)>)> later;  // of the request being handled, see Reply
    // Work that waits for something without holding up other commands: each is called at every tick until it
    // returns true. Whoever adds one answers through its own Reply::later.
    std::vector<std::function<bool(Clock::time_point)>> waiting;
    // Sources of the assets that `world` names whose textures are not final, sorted. In commands_assets.cpp.
    std::vector<std::string> incomplete_assets(const World& world) const;
    // Imports, in the background, the files that `world` names and that no command has asked for. So a loaded or
    // recovered scene, and every way of setting a reference, shows its models without anyone importing them.
    void request_referenced(const scene::EntityRecord& record);  // of a change
    Result<void> set_in_run(EntityId id, scene::ComponentValue value);  // by a system or the game's code, which drives it from here on
    void publish_waiting();                                             // to a window: the picture stands
    bool watched() const;                                               // by a window or a recording
    void check_pixels();  // AssetDatabase::check_pixels, if there is a database
    void note_references();  // of the whole scene, after it has been replaced
    std::uint64_t worlds = 0;  // how often the authored world was replaced by another
    std::uint64_t levels = 0;  // how often the run went to another scene: for the picture of it that is another world too
    bool references_unread = true;
    // References that show nothing, or not yet: warnings with code asset_missing or asset_loading, entity and reference.
    Json::Array asset_issues(const World& world) const;
    window::Control* window = nullptr;                              // not ours
    std::shared_ptr<struct AssetState> assets;                      // commands_assets.cpp, as the next five
    void assets_tick(Clock::time_point now);
    void apply_imports();  // what has been read by now is there from here on
    // The clock without the time that ticks have waited for files: a script's command has a second of it, however slow the disk is.
    Clock::time_point worked() const { return Clock::now() - waited_for_files; }
    Clock::duration waited_for_files{};
    Clock::time_point file_came{};  // when an import last ended, well or badly
    // True: `request` is assets.instantiate of a file that has to be imported first. `run` is then called once the
    // import is over or its time is up, with `gone` if the connection has closed meanwhile.
    bool await_import(std::uint64_t connection, const Json& request, const std::atomic<bool>* cancelled, std::function<void(bool gone)> run);
    std::optional<Clock::time_point> assets_wakeup() const;
    Json assets_status() const;
    const assets::AssetDatabase* asset_database() const;            // null until a command needs it
    std::uint64_t assets_version = 0;                               // rises when the content of any asset changes
    std::uint64_t meshes_version = 0;                               // and this one with Simulation::meshes
    std::shared_ptr<struct PlayerFiles> player_files;               // commands_pick.cpp
    void picks_tick();                                              // takes up what was read, and finishes what is in
    bool picks_importing() const;
    bool picks_waiting() const;                                     // for a dialog or an import
    Engine::FileChooser file_chooser;
    std::shared_ptr<struct AnimationState> animation;               // commands_animation.cpp, as the next two
    animation::Library& clips() const;
    // Of the running world, or of the authored one. After look() it has what the world shows.
    animation::Player& poses(bool running) const;
    // What an Animator is in, in the running world after its last tick. The last is what its component names; those before it are
    // being left. Empty if it is no Animator. Cheap enough for scripts to ask at every tick.
    struct ClipState {
        std::string clip;
        double seconds = 0, length = 0;  // into the clip, and of it; length 0 while its file is not imported
        bool ended = false;              // it does not loop and has come to its end
        bool loop = true;
        float speed = 1, weight = 1;
        int layer = -1;    // the slot of Animator.layers; -1: of the clip itself
        std::string from;  // of a slot
        bool additive = false;
    };
    // The Animator's clips, and after them those of its slots, in the slots' order and each oldest first.
    std::vector<ClipState> clip_states(EntityId animator) const;
    // The component of `animator` in `world` changed so that a clip plays from its start, also the one that it is in already. A
    // name without '#' is looked for in the file of the clip before and in that of the meshes. What is not given stays.
    struct Play {
        std::string clip;
        std::optional<float> blend, speed, time;
        std::optional<bool> loop;
        // Into a slot of Animator.layers instead, with what only a slot has. An empty clip stops it.
        std::optional<std::size_t> layer;
        std::optional<std::string> from;
        std::optional<float> weight, blend_out;
        std::optional<bool> additive;
        std::optional<std::pair<std::string, float>> reference;  // clip and time
    };
    Result<scene::Animator> played(const World& world, EntityId animator, const Play& what) const;
    static Result<Play> play_of(const Json& args);  // of the arguments of animator.play, whose types the shape has checked
    std::shared_ptr<struct RenderState> rendering;                  // commands_render.cpp; last, so that it stops first
};

// Runs `body` as one atomic change: inside the call's transaction, or as its own commit.
Result<Reply> mutate(Call& call, const std::string& label, const std::string& kind,
                     const std::function<Result<void>(Editor&, Reply&)>& body, bool forward = true);

void register_scene_commands(Registry& registry);
void register_query_commands(Registry& registry);
void register_txn_commands(Registry& registry);
void register_sim_commands(Registry& registry);
void register_animation_commands(Registry& registry);
void register_physics_commands(Registry& registry);
// Put these among the systems of a new engine, in the order in which they run: physics finds what animation has moved.
void add_animation(Engine::Impl& engine);
void add_physics(Engine::Impl& engine);
// Navigation, commands_nav.cpp. Its system comes after the scripts, which may send, and before animation and physics.
void register_nav_commands(Registry& registry);
void add_nav(Engine::Impl& engine);
void nav_release(Engine::Impl& engine, EntityId id);  // sim.move with a velocity takes over
// What became of its way in the last tick, for its script; each is handed out once.
std::vector<script::NavEvent> take_nav_events(Engine::Impl& engine, EntityId id);
physics::World& physics_world(Engine::Impl& engine);  // of the running world, up to date
// The triangles behind a mesh collider, as physics takes them; null while there are none. commands_physics.cpp.
std::shared_ptr<const physics::Geometry> collision_geometry(Engine::Impl& engine, std::string_view reference);
void register_script_commands(Registry& registry);
void register_ui_commands(Registry& registry);
// What the running game's scripts show over its picture; null if nothing.
std::shared_ptr<const ui::Picture> ui_picture(Engine::Impl& engine);
bool ui_typing(Engine::Impl& engine);  // a field of a screen has the keyboard
void register_input_commands(Registry& registry);
void register_net_commands(Registry& registry);
void add_net(Engine::Impl& engine);  // the second system
// commands_save.cpp
std::string base64_of(std::string_view bytes);
std::optional<std::string> bytes_of(std::string_view text);
std::string content_hash(std::string_view bytes);  // 16 hexadecimal digits
void add_input(Engine::Impl& engine);  // the first system
void add_scripts(Engine::Impl& engine);  // before physics, which then moves what scripts told it
void game_saving(Engine::Impl& engine);  // says what a saved game will not hold
void add_game(Engine::Impl& engine);     // the project's C++, before the scripts; commands_game.cpp
Json game_snapshot(Engine::Impl& engine);                            // what the C++ keeps, for a snapshot
void game_restore(Engine::Impl& engine, const Json& kept);          // put back as the game asks for it
// What game.save holds, for a snapshot: quickly if the game goes on. Only copies are made here; calling what comes back, once,
// writes them out as Json and touches nothing of the engine, so it may be on another thread.
using PictureLater = std::function<Result<Json>()>;
Result<PictureLater> picture_of_run(Engine::Impl& engine, bool goes_on);
std::string as_save_text(const Json& saved);
bool shows_run(const Engine::Impl& engine, const Txn* txn, const Json& args);  // commands_render.cpp; which world a picture is of
Result<Json> read_save(const std::filesystem::path& path);
// `pieces`: the folder of the snapshot, where the triangles of made meshes are.
Result<std::vector<std::string>> put_run(Engine::Impl& engine, const Json& saved, const std::filesystem::path& pieces = {});
// Takes the entities that are gone out of what the simulation drives: the set and the saves would grow with every one.
void forget_dead(Simulation& sim);
void guard_tick(Engine::Impl& engine);
void guard_quit(Engine::Impl& engine);
void guard_start(Engine::Impl& engine);
Result<void> guard_recover(Engine::Impl& engine, const std::string& snapshot, bool cpp);  // what game.recover does
void guard_hold(Engine::Impl& engine, const std::string& snapshot);
// `player` is shown; `detail` goes to the log and, in a development run, under it.
void guard_notice(Engine::Impl& engine, const std::string& player, const std::string& detail = {});
// Takes from the pointer of a tick the buttons that closed the notice, up to the letting go. The input system asks before
// it records the tick, so that the record holds what the game saw and a replay, which has no notice, sees the same.
void guard_pointer(Engine::Impl& engine, std::optional<input::Pointer>& pointer);
void guard_left_out(Engine::Impl& engine);  // a script of somebody else (EngineOptions::authors_shut); the player hears it once
std::shared_ptr<const ui::Picture> guard_picture(Engine::Impl& engine, std::shared_ptr<const ui::Picture> under);
void register_guard_commands(Registry& registry);
void game_ui(Engine::Impl& engine, EntityId screen, const Json& event);
void register_game_commands(Registry& registry);
// What game code asks of the script system, which has it; commands_script.cpp.
Result<Json> call_as_game(Engine::Impl& engine, std::string_view command, const Json& args, const std::vector<script::Numbers>& numbers);
std::optional<script::Action> game_action(Engine::Impl& engine, std::string_view name);
std::optional<script::Pointer> game_pointer(Engine::Impl& engine);
void game_emit(Engine::Impl& engine, EntityId to, std::string name, Json data);
// on_net of the game's C++, for one event as the table's share lets it through (commands_script.cpp); `of`: the player
// whose share it is, or 0. Returns the milliseconds its pieces of parallel() kept the game waiting.
double game_heard(Engine::Impl& engine, const Json& event, std::uint32_t of);
// Whether that player has so much work from later() out that no more of theirs is heard for now.
bool game_holds(Engine::Impl& engine, std::uint32_t player);
// later()'s results and on_tick: at a table after on_net, which the script system hands out, so it calls this then.
void game_run(Engine::Impl& engine, double dt);
bool game_waits(Engine::Impl& engine);  // it has not had this tick's turn yet
// Scripts by others than the game's makers: a player's, or an AI's (commands_author.cpp). Their system comes after the game's
// scripts. They are not among those: neither runtime nor commands, and no Script component.
void register_author_commands(Registry& registry);
void add_authors(Engine::Impl& engine);
bool is_author_entry(const Json& entry);  // of a recording
bool any_authors(const Engine::Impl& engine);
Json save_authors(Engine::Impl& engine, bool snapshot);  // null: there are none
Result<void> load_authors(Engine::Impl& engine, const Json& saved);
void author_ui(Engine::Impl& engine, EntityId on, const Json& event);  // what was done on a screen of theirs
// In the script system, for them. A screen of theirs has this bit in its key, beside the entity's number.
inline constexpr std::uint64_t kAuthorScreen = std::uint64_t{1} << 62;
std::string show_author(Engine::Impl& engine, EntityId on, const std::string& author, const Json& tree);  // null: no screen; what is wrong with it
std::uint64_t author_said(Engine::Impl& engine, SimContext& context, const Json& event, EntityId from);  // on_author of the scripts; the steps it took
Result<std::vector<script::Module>> script_modules(Engine::Impl& engine, const std::string& path);      // waits for the compiler
bool scripts_drawing(const Engine::Impl& engine);
void game_author(Engine::Impl& engine, std::string_view author, std::string_view name, EntityId from, const Json& data);  // on_author of the C++
// What is within 2 cm of an entity's collider, or in its sensor, as of the last step; ascending.
std::vector<EntityId> touching(Engine::Impl& engine, EntityId entity);
std::vector<EntityId> passed(Engine::Impl& engine, EntityId entity);
// Sound, commands_audio.cpp. Its system is the last: it hears where the others have put things.
void register_audio_commands(Registry& registry);
void add_audio(Engine::Impl& engine);
void audio_follow(Engine::Impl& engine);  // tells a device of play and pause
bool audio_outdated(const Engine::Impl& engine);
// The engine's own mix from now on, for a recording with sound: see window::RecordDesc::sound. Ends with the function.
std::function<void(std::chrono::steady_clock::time_point, double, bool, std::vector<std::int16_t>&)> audio_tap(Engine::Impl& engine);
void fork_running(Engine::Impl& engine);  // commands_sim.cpp: a new run, paused
void forget_run(Engine::Impl& engine);    // likewise: stopped

// Saved games (commands_save.cpp). Each system writes and reads its own part.
void register_save_commands(Registry& registry);
void register_document_commands(Registry& registry);  // commands_document.cpp
void register_mesh_commands(Registry& registry);      // commands_mesh.cpp
// Terrain, commands_terrain.cpp. Its system comes first, so that the others find the ground of the tick.
void register_terrain_commands(Registry& registry);
void add_terrain(Engine::Impl& engine);
// The collision shapes of the pieces of an entity's Terrain, as it is solid now; in its own space.
std::vector<physics::TerrainShape> terrain_shapes(Engine::Impl& engine, const scene::World& world, EntityId id);
void meshes_changed(Engine::Impl& engine);            // commands_physics.cpp: the bodies are asked about their triangles again
MadeShapes made_shapes(Engine::Impl& engine);         // likewise: of the made meshes that the run's colliders name; null: nobody has made it
void save_if_asked(Engine::Impl& engine);
void load_asked(Engine::Impl& engine, const std::string& slot);  // a script's game.load; commands_save.cpp
void change_level(Engine::Impl& engine);  // to sim.next_level; commands_sim.cpp
bool has_permission(const std::vector<std::string>& scopes, std::string_view permission);  // engine.cpp
bool scripts_ready(Engine::Impl& engine);  // whether the running world's scripts are compiled; commands_script.cpp
bool sounds_playing(const Engine::Impl& engine);  // commands_audio.cpp
// No tick runs without the files that it reads, so that how long an import takes decides nothing in the game: the meshes below an
// Animator, its clips, and the meshes of colliders, which paths are found over too. What is only drawn is not waited for. A file
// that is missing, broken or not there after EngineOptions::asset_wait is gone without; the log and sim.recording say so.
// commands_assets.cpp.
bool assets_awaited(Engine::Impl& engine);  // whether the run still has to wait
void await_assets(Engine::Impl& engine);    // blocks, for a tick that is asked for now
// Whether somebody who watches still has to wait for the picture of a new level. The clock of a playing run stands meanwhile, except
// at a table (net), where one slow disk would stop everybody.
bool picture_awaited(Engine::Impl& engine);
Json loading_status(const Engine::Impl& engine);  // what of these two is waited for; null: nothing
void want_assets(Engine::Impl& engine);     // the run is in another scene: asks for all that it names; waits, unless advance() does
void await_file(Engine::Impl& engine, std::string_view reference);  // for a script's question about it
// A model that the game's code names, a player's picked file or one of the project: asked for if nothing has yet, without waiting.
// Its name in the database, or why it cannot be.
Result<std::string> want_file(Engine::Impl& engine, std::string given);
std::string import_problem(const Engine::Impl& engine, std::string_view file);  // why it has no content and none is on its way; else empty
// In a tick: components or the parent of an entity have changed. `below`: with what is below it.
void await_files_of(Engine::Impl& engine, EntityId id, bool below);
void quit_run(Engine::Impl& engine);     // what game.quit does; commands_sim.cpp
// Has the reply wait until the scripts that the request put on entities are checked, and adds what is wrong as warnings.
void check_changed_scripts(Engine::Impl& engine, Reply& reply);  // commands_script.cpp
// Scripts that went wrong since the last call, and every one that does not run now; the same file.
Json take_broken_scripts(Engine::Impl& engine);
// Players whose messages wait for their turn at the scripts in such numbers that no more should be picked up.
std::vector<std::uint32_t> players_behind(Engine::Impl& engine);
std::vector<Json> script_warnings(Engine::Impl& engine);
// sim.step's "actions": checked first, then queued for the next `ticks`; commands_input.cpp.
Result<input::Frame> actions_of(Engine::Impl& engine, const Json& actions);
Result<void> queue_actions(Engine::Impl& engine, input::Frame frame, std::uint64_t ticks);
void restart_run(Engine::Impl& engine);  // back to the first tick, playing or paused as before; commands_sim.cpp
// on_message(name) of each entity that an animation event fired on; commands_script.cpp.
void compile_scripts_ahead(Engine::Impl& engine);                       // of the authored scene; returns at once
// The project's aether.d.ts, made again if it is there and says something else; commands_script.cpp.
void refresh_types(Engine::Impl& engine);
void script_events(Engine::Impl& engine, SimContext& context, std::span<const animation::Player::Fired> fired);
Result<Json> save_scripts(Engine::Impl& engine);                        // commands_script.cpp
Result<void> load_scripts(Engine::Impl& engine, const Json& saved);     // likewise
// The actions of `held` that are a menu's and not the game's, and keeping them from it in a game loaded over this one.
std::set<std::string, std::less<>> menu_inputs(Engine::Impl& engine, const input::Frame& held);
void withhold_inputs(Engine::Impl& engine, const std::set<std::string, std::less<>>& names);
std::function<Json()> save_physics(Engine::Impl& engine, std::string& exact, Result<void>* holds);  // commands_physics.cpp; `holds`: whether load_physics() will take it
Result<void> load_physics(Engine::Impl& engine, const Json& bodies, std::string_view exact, const Json& cooking);
// What a mesh collider of this model is made of: every triangle up to 200,000; above that the finest detail level under it
// whose error at `scale` is under 1 cm, else the finest that a collider may have. `fits` false: there is none.
struct ColliderLevel {
    std::uint32_t level = 0;
    std::size_t triangles = 0;
    float error = 0;  // metres, unscaled
    bool fits = true;
};
ColliderLevel collider_level(const assets::MeshData& mesh, float scale, std::size_t most);
Json save_cooking(Engine::Impl& engine);  // large meshes that are solid or on the way; null if there are none
// Navigation and sound: null where there is nothing to hold. `exact`: the run is the one that saved, on the same build;
// else those under way are only sent off again to where they were going.
Json save_terrain(Engine::Impl& engine);                                 // commands_terrain.cpp
Result<void> load_terrain(Engine::Impl& engine, const Json& saved);      // before physics reads the world
Json save_navigation(Engine::Impl& engine);                             // commands_nav.cpp
Result<void> load_navigation(Engine::Impl& engine, const Json& saved, bool exact);
Json save_audio(Engine::Impl& engine);                                  // commands_audio.cpp
Result<void> load_audio(Engine::Impl& engine, const Json& saved, std::vector<std::string>& warnings);
void register_asset_commands(Registry& registry);
void register_pick_commands(Registry& registry);  // commands_pick.cpp
// The project's database, made by the first that needs it (commands_assets.cpp).
Result<assets::AssetDatabase*> project_assets(Engine::Impl& engine);
// Whether the caller's scopes allow importing this path of the project; empty: any.
Result<void> may_import(const Connection& session, const std::string& path);
// Where a player's files are kept (commands_pick.cpp).
Result<std::filesystem::path> player_files_folder(const EngineOptions& options);
// Outside the saved games: a friend's folder must not bring cooked files, which are believed.
std::filesystem::path player_cache_folder(const EngineOptions& options);
// The file of "user:<digest>.png" or ".jpg"; none for any other name.
std::optional<std::filesystem::path> player_image_file(const EngineOptions& options, std::string_view reference);
void register_export_commands(Registry& registry);  // export.cpp, not in a shipped game
void register_render_commands(Registry& registry);

}  // namespace aether::nexus
