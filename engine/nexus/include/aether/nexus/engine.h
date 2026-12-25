#pragma once

// The headless engine: both worlds, transactions, journal and command execution. The thread that
// constructs an Engine (or last called bind_thread) owns it, and every other member must be
// called from that thread. The logger is the exception.

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "aether/core/error.h"
#include "aether/core/json_value.h"
#include "aether/core/log.h"
#include "aether/nexus/sim.h"
#include "aether/scene/world.h"

namespace aether::input { class Devices; }
namespace aether::render { class LiveScene; }
namespace aether::window { class Control; }

namespace aether::net {
class Carrier;
}

namespace aether::nexus {

struct EngineOptions {
    std::filesystem::path project = ".";  // scene files must stay inside it
    // Where saved games and caches are written; empty: in the project. A shipped game may not write into itself.
    std::filesystem::path data{};
    // A shipped game's cooked assets: a folder with the cooked files and index.json, {source path: cache key}. Empty:
    // assets are imported from their sources in the project.
    std::filesystem::path cooked{};
    // For tests and a run that nobody sits at: the files that answer game.pick, in order; further picks are cancelled.
    // Empty: a pick waits for its answer (game.choose).
    std::vector<std::filesystem::path> picks{};
    // Whether a game that asks for it (network.json "lan") may open its table to other machines, and join one there:
    // `aether run --lan`, and an exported game that is played. Otherwise the network is this machine alone.
    bool open_network = false;
    // Who the player is at network tables (docs/architecture/network.md). The file that holds their secret, made when
    // they first join one; with `user_identity` and no file named, player.key in the user's application data; else a
    // secret that ends with the run.
    std::filesystem::path identity{};
    bool user_identity = false;
    std::size_t max_batch_ops = 100'000;
    std::size_t max_page = 200;
    std::size_t max_entities = 1'000'000;
    std::size_t max_transactions = 16;    // each holds a copy of the world
    std::size_t max_snapshots = 64;
    std::size_t max_journal_entries = 1000;
    std::size_t max_journal_deltas = 250'000;
    std::chrono::milliseconds txn_timeout{600'000};
    std::chrono::milliseconds command_timeout{60'000};
    double tick_hz = 60.0;
    // The project's C++ (game/) has full access to the computer. It is built if the person allowed this project before,
    // or with trust_code, which is remembered. Only the person who starts the engine sets it: no command does.
    bool trust_code = false;
    std::filesystem::path user_folder{};  // where that is remembered; empty: the user's own folder for Aether
    // Scripts by others than the game's makers (author.load): every author is off at the start, until the host says otherwise.
    // And what one of them, and all together, may do in a tick, in steps as script::Limits has them; a game may raise both.
    bool authors_off = false;
    // The guard has started the game again after a crash: all are off for as long as this engine is there, and nobody switches
    // one on. It is not the host's word: a saved game has them as they were. A replay does as its record says.
    bool authors_shut = false;
    std::uint64_t author_steps = 1'000, authors_steps = 2'500;
    // How long no file may come before a tick goes on without those that it reads (figures, clips, meshes of colliders, models that
    // it places), and a window without those of a new level's picture.
    std::chrono::milliseconds asset_wait{60'000};
    std::chrono::milliseconds slower_assets{0};  // for tests: every import takes this much longer, as from a slow disk
    // While a game with C++ plays: a picture of the run beside its data every `snapshot_every` seconds, at
    // game.checkpoint() and at the end, the last two kept. game.recover goes back to one.
    bool snapshots = false;
    std::filesystem::path guard{};  // where they and crash reports go, under .aether/guard; empty: with the other data
    // An exported game's C++, built by the export (the shipped engine loads it; a developer's engine builds game/).
    std::filesystem::path game_library{};
    double snapshot_every = 5;
    std::function<void()> on_snapshot{};  // after one is written, on the thread that wrote it
};

class Engine {
public:
    explicit Engine(EngineOptions options = {});
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // Runs one request envelope and returns the response envelope. Never throws. `connection`
    // identifies the caller: its session, scopes and open transactions. `cancelled`, if given,
    // may be set from any thread.
    Json handle(std::uint64_t connection, const Json& request, const std::atomic<bool>* cancelled = nullptr);
    // The same without waiting for work that goes on in another thread, such as rendering: `respond` is called once,
    // before this returns or later from another thread. It must keep `cancelled` alive.
    void submit(std::uint64_t connection, const Json& request, const std::atomic<bool>* cancelled,
                std::function<void(Json)> respond);
    // Rolls back the connection's open transactions.
    void disconnect(std::uint64_t connection);
    // The tick boundary: runs due simulation ticks and expires idle transactions.
    void advance(std::chrono::steady_clock::time_point now);
    // When advance() next has something to do.
    std::optional<std::chrono::steady_clock::time_point> next_wakeup() const;

    // Keeps <project>/.aether/recovery.scene while there are unsaved changes, and first restores the
    // scene an earlier engine left there (unless `discard`). Call once, on the owning thread, before
    // handling requests. Problems are reported in `status` and as warnings; the engine works on.
    // Makes this the one engine of its project, or fails naming the one that is. Call before serving;
    // enable_recovery does it too, and an engine refused there cannot save.
    Result<void> claim_project(const std::filesystem::path& socket);
    void enable_recovery(bool discard = false);
    // After enable_recovery, for a project without any scene file and without recovered work: opens what scene.new makes
    // with content "default". Does nothing for other projects.
    void open_default_scene();
    // A clean exit: writes unsaved changes out, or removes the recovery file when there are none.
    // Destroying an engine without this looks like a crash to the next one.
    void shutdown();
    // What game.recover does, for a host that has not that command: an exported game. On the engine's thread.
    Result<void> recover(const std::string& snapshot, bool cpp = true);
    // What the process above has for a run that it starts again (platform/guard): "hold <snapshot>" keeps that one,
    // "table <players> <max bytes> <next number> <code> <table id> <limits or -> <name>" opens the table again under the same room code.
    void told_by_guard(const std::vector<std::string>& lines);

    // The scene for a window: the running world, or else the authored one. advance() keeps it current while it is
    // watched. Exists only in builds with the renderer (AETHER_RENDER).
    std::shared_ptr<render::LiveScene> live_scene();
    // Where a window reports keyboard, mouse and gamepad; active() while a run is playing.
    std::shared_ptr<input::Devices> input_devices();
    // What the window.* commands act on. Must live until no more commands run; null: there is no window. Exists only in
    // builds with a window (AETHER_WINDOW).
    void set_window(window::Control* window);
    // What game.pick asks whoever sits at the computer with. It is called on the engine's thread with a model or an image
    // wanted; `done` is to be called once, from any thread: the file, or none if they cancelled, or why there is no
    // dialog. Empty: there is nobody to ask, and a pick waits for game.choose.
    using FileAnswer = std::function<void(Result<std::optional<std::filesystem::path>>)>;
    using FileChooser = std::function<void(bool image, FileAnswer done)>;
    void set_file_chooser(FileChooser chooser);

    // Plays the simulation's sounds through the default audio device. For a process that somebody sits at: tests and
    // headless runs do without, and audio.capture needs none. With `silent`, miniaudio's null backend: nothing is heard.
    Result<void> open_audio_device(bool silent = false);

    // What carries network play (net.host and the like); without one those report that they failed. Set before a run.
    void set_network(std::shared_ptr<net::Carrier> carrier);

    // For a shipped game and its export. compile_scripts gives {"scripts": {entry: {"files": [{path, code}]}}} for the
    // project's scripts `entries`, or their compile errors; ship_scripts takes that in place of the compiler.
    Result<Json> compile_scripts(const std::vector<std::string>& entries);
    Result<void> ship_scripts(const Json& scripts);
    // Whether files that the scene names are still being read. A shipped game shows its loading picture until they are there. What a
    // tick reads is waited for in any case.
    bool assets_loading() const;
    // Whether game.quit has been called in a shipped game: its player then closes the window and ends.
    bool quit_asked() const;

    void add_system(std::unique_ptr<SimSystem> system);
    void bind_thread();
    Logger& log();
    const scene::World& authored() const;
    const scene::World* running() const;  // null when simulation is stopped

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};

}  // namespace aether::nexus
