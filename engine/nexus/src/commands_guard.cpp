// The engine's side of the guard: snapshots of the run between two ticks, the way back to one, and the line that tells
// the player. platform/guard catches the crash; guard_report.cpp says what it was.
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <format>
#include <fstream>
#include <future>

#include "aether/nexus/guard.h"
#include "aether/platform/files.h"
#include "aether/platform/guard.h"
#include "aether/ui/ui.h"
#include "input_system.h"
#include "internal.h"
#include "net_system.h"

namespace aether::nexus {
namespace {

namespace fs = std::filesystem;
fs::path guard_data(const Engine::Impl& engine) { return engine.options.guard.empty() ? data_directory(engine.options) : engine.options.guard; }
constexpr auto kCheckpointsApart = std::chrono::milliseconds(500);

std::int64_t unix_now() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// For the guard's own test: the Nth snapshot is left half written and the process is killed there.
void die_writing(const fs::path& file, const std::string& text) {
#ifndef AETHER_SHIPPED
    static int count = 0;
    const char* at = std::getenv("AETHER_TEST_DIE_WRITING_SNAPSHOT");
    if (!at || ++count != std::atoi(at)) return;
    const fs::path once = file.parent_path() / "died-writing";
    std::error_code ec;
    if (fs::exists(once, ec)) return;  // the run that comes after is let be
    std::ofstream(once) << "once";
    std::ofstream(file, std::ios::binary) << text.substr(0, text.size() / 2);
    std::abort();
#else
    (void)file, (void)text;
#endif
}

// Every file of the folder that is a snapshot by its name, whole or not, and its number.
std::vector<std::pair<std::uint64_t, fs::path>> snapshot_files(const fs::path& folder) {
    std::vector<std::pair<std::uint64_t, fs::path>> out;
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        unsigned long long n = 0;
        if (std::sscanf(it->path().filename().string().c_str(), "snap-%llu-", &n) == 1) out.emplace_back(n, it->path());
    }
    return out;
}

void tell_since(Guard& guard, std::uint64_t since) {
    guard.since = since;
    platform::guard::tell("since " + std::to_string(since));
}

// What the writing of the last one said.
void written(Engine::Impl& engine) {
    if (!engine.guard.writing.valid()) return;
    const std::string problem = engine.guard.writing.get();
    if (!problem.empty() && !std::exchange(engine.guard.said_unwritten, true))
        engine.logger.log(LogLevel::error, "guard", "snapshots are not written: " + problem);
}

void take(Engine::Impl& engine, char why) {
    Guard& guard = engine.guard;
    if (!engine.sim.world) return;
    written(engine);
    const auto began = Clock::now();
    auto saved = picture_of_run(engine, why != 'q');
    if (!saved) {
        engine.logger.log(LogLevel::warn, "guard", "no snapshot: " + saved.error().front().message);
        return;
    }
    if (engine.game) saved->set("kept", game_snapshot(engine));
    if (std::getenv("AETHER_TEST_TIME_SNAPSHOT"))
        engine.logger.log(LogLevel::info, "guard", std::format("snapshot taken on the tick's thread in {:.2f} ms", std::chrono::duration<double, std::milli>(Clock::now() - began).count()));
    const fs::path folder = guard_folder(guard_data(engine));
    std::error_code ec;
    fs::create_directories(folder, ec);
    if (!guard.number)
        for (const auto& [n, path] : snapshot_files(folder)) guard.number = std::max(guard.number, n);
    if (!guard.since) tell_since(guard, guard.number + 1);
    saved->set("since", guard.since);
    if (engine.net && engine.net->at_a_table()) saved->set("table", engine.net->snapshot_state());
    const fs::path file = folder / std::format("snap-{:08}-{}-{}.save", ++guard.number, unix_now(), why);
    guard.writing = std::async(std::launch::async, [saved = std::move(*saved), file, folder, held = guard.held, data = guard_data(engine),
                                                    told = engine.options.on_snapshot]() -> std::string {
        const std::string text = as_save_text(saved);
        constexpr std::size_t kMost = std::size_t{256} << 20;  // what reading takes
        if (text.size() > kMost) return std::format("the run is {} MiB, and a snapshot is at most 256", text.size() >> 20);
        die_writing(fs::path(file).concat(".tmp"), text);
        if (auto done = platform::write_file_atomic(file, text); !done) return done.error().front().message;
        // The last two that are whole stay, and whatever the guard may still go back to. All else goes, whole or not.
        const std::vector<Snapshot> all = snapshots(data);
        std::set<fs::path> kept;
        for (std::size_t i = 0; i < all.size(); ++i)
            if (i < 2 || held.contains(all[i].path.filename().string())) kept.insert(all[i].path.filename());
        std::error_code error;
        for (const auto& [n, path] : snapshot_files(folder))
            if (!kept.contains(path.filename()) && !held.contains(path.filename().string())) fs::remove(path, error);
        if (told) told();
        return std::string();
    });
}

// What the player did, for the report of a crash: the actions held and where the pointer is. Nothing that was typed.
void note_inputs(Engine::Impl& engine) {
    std::string line;
    for (const auto& [name, value] : engine.input->current()) line += " " + name;
    if (const auto pointer = engine.input->pointer()) line += std::format(" pointer {:.3f} {:.3f} buttons {}", pointer->x, pointer->y, pointer->buttons);
    if (line == engine.guard.last_input) return;
    engine.guard.last_input = line;
    platform::guard::note_input(std::format("tick {}:{}", engine.sim.tick, line));
}

Result<Reply> recover(Engine::Impl& engine, const Json* name, const Json* cpp) {
    const fs::path data = guard_data(engine);
    const std::optional<Json> report = crash_report(data);
    const std::vector<Snapshot> all = snapshots(data);
    std::string wanted = name ? *name->as_string() : std::string();
    if (wanted.empty() && report)
        if (const Json* s = report->find("snapshot"); s && s->as_string()) wanted = *s->as_string();
    const Snapshot* chosen = nullptr;
    for (const Snapshot& s : all) {
        if (s.path.filename().string() == wanted) chosen = &s;
    }
    if (!chosen && !name) {
        // What the last run ended with, if this one has written over it since.
        if (!engine.guard.last_run.empty()) {
            for (const Snapshot& s : all)
                if (s.path.filename().string() == engine.guard.last_run) chosen = &s;
        }
        if (!chosen && !all.empty()) {
            chosen = &all.front();
        }
    }
    if (!chosen) return fail(ErrorCode::not_found, name ? "there is no whole snapshot \"" + wanted + "\"" : "there is no snapshot to go back to", "snapshot");
    auto saved = read_save(chosen->path);
    if (!saved) return fail(std::move(saved.error()));
    auto put = put_run(engine, *saved);
    if (!put) return fail(std::move(put.error()));
    engine.sim.state = Simulation::State::playing;
    engine.sim.next_tick = Clock::now();
    want_assets(engine);
    if (const Json* since = saved->find("since"); since && since->as_uint()) tell_since(engine.guard, *since->as_uint());
    if (const Json* table = saved->find("table"); table && engine.net) engine.net->broke_off(*table);
    const Json* kept = saved->find("kept");
    if (engine.game) game_restore(engine, kept && (!cpp || cpp->as_bool().value_or(true)) ? *kept : Json::make_array());
    const std::int64_t age = std::max<std::int64_t>(0, unix_now() - chosen->unix_time);
    std::string line;
    if (report) {
        const Json* at = report->find("time");
        const std::int64_t lost = std::max<std::int64_t>(0, static_cast<std::int64_t>(at ? at->as_uint().value_or(0) : 0) - chosen->unix_time);
        line = std::format("{}. It goes on from {}{}.", crash_line(*report), lost < 2 ? std::string("just before that") : std::format("{} seconds before that", lost),
                           cpp && !cpp->as_bool().value_or(true) ? ", without what its C++ kept" : "");
        crash_dealt_with(data);
    } else {
        line = std::format("Restored from {} seconds ago.", age);
    }
    guard_notice(engine, line);
    Json warnings = Json::make_array();
    for (const std::string& w : *put) warnings.push(w);
    Reply reply;
    reply.result.set("snapshot", chosen->path.filename().string()).set("tick", engine.sim.tick).set("said", line).set("warnings", std::move(warnings));
    return reply;
}

Result<Reply> game_recover(Call& call) { return recover(call.engine, call.args.find("snapshot"), call.args.find("cpp")); }

}  // namespace

Result<void> guard_recover(Engine::Impl& engine, const std::string& snapshot, bool cpp) {
    const Json name(snapshot), with(cpp);
    if (auto done = recover(engine, &name, &with); !done) return std::unexpected(done.error());
    return {};
}

void guard_tick(Engine::Impl& engine) {
    platform::guard::note_tick(engine.sim.tick);
    // For the process above: a tick has run, so a crash from here on is not one of starting.
    if (engine.sim.tick && !std::exchange(engine.guard.said_playing, true)) platform::guard::tell("playing");
    note_inputs(engine);
    Guard& guard = engine.guard;
    // The room code stays in memory, here and in the process above.
    if (platform::guard::guarded() && engine.net) {
        const std::string hosting = engine.net->hosting();
        if (hosting != guard.table) {
            guard.table = hosting;
            platform::guard::tell(hosting.empty() ? std::string("no-table") : "table " + hosting);
        }
    }
    if (!engine.options.snapshots || engine.sim.state != Simulation::State::playing || engine.input->replaying()) return;
    const auto now = Clock::now();
    const auto since = now - guard.last;
    const bool due = since >= std::chrono::duration<double>(engine.options.snapshot_every) || (guard.checkpoint && since >= kCheckpointsApart);
    if (!due) return;
    const char why = guard.checkpoint ? 'c' : 't';
    guard.checkpoint = false;
    guard.last = now;
    take(engine, why);
}

void guard_quit(Engine::Impl& engine) {
    if (!engine.options.snapshots || !engine.sim.world) return;
    take(engine, 'q');
    written(engine);
}

void guard_start(Engine::Impl& engine) {
    if (!engine.options.snapshots) return;
    const auto report = crash_report(guard_data(engine));
    if (report)
        if (const Json* s = report->find("snapshot"); s && s->as_string()) engine.guard.held.insert(*s->as_string());
    if (!engine.guard.since) {
        std::uint64_t highest = 0;
        for (const auto& [n, path] : snapshot_files(guard_folder(guard_data(engine)))) highest = std::max(highest, n);
        tell_since(engine.guard, highest + 1);
    }
    const auto all = snapshots(guard_data(engine));
    if (all.empty()) return;
    engine.guard.last_run = all.front().path.filename().string();
    engine.guard.held.insert(engine.guard.last_run);
}

void guard_hold(Engine::Impl& engine, const std::string& snapshot) { engine.guard.held.insert(snapshot); }

constexpr std::string_view kLeftOut = "Scripts by other players are off until the game is started anew.";

void guard_left_out(Engine::Impl& engine) {
    if (std::exchange(engine.guard.left_out, true)) return;
    std::string before = std::move(engine.guard.notice);
    guard_notice(engine, std::string(kLeftOut));
    if (!before.empty()) engine.guard.notice = before + " " + engine.guard.notice;
}

void guard_notice(Engine::Impl& engine, const std::string& line) {
    engine.logger.log(LogLevel::warn, "guard", line);
    // They are left out while the snapshot is read, before it is said that there was a crash.
    engine.guard.notice = engine.guard.notice == kLeftOut ? line + " " + std::string(kLeftOut) : line;
    engine.guard.notice_until = Clock::now() + std::chrono::seconds(12);
    engine.guard.composed.reset();
}

std::shared_ptr<const ui::Picture> guard_picture(Engine::Impl& engine, std::shared_ptr<const ui::Picture> under) {
    Guard& guard = engine.guard;
    if (guard.notice.empty()) return under;
    if (Clock::now() >= guard.notice_until) {
        guard.notice.clear();
        guard.composed.reset();
        return under;
    }
    if (guard.composed && guard.under == under) return guard.composed;
    const Json box(Json::Object{
        {"kind", "box"},
        {"style", Json(Json::Object{{"position", "absolute"}, {"left", 40}, {"right", 40}, {"bottom", 40}, {"padding", 16},
                                    {"backgroundColor", "#101418e6"}, {"alignItems", "center"}})},
        {"children", Json(Json::Array{Json(Json::Object{{"kind", "text"}, {"text", guard.notice},
                                                        {"style", Json(Json::Object{{"color", "#ffffff"}, {"fontSize", 28}})}})})}});
    const auto root = ui::parse(Json(Json::Object{{"kind", "box"}, {"children", Json(Json::Array{box})}}));
    if (!root) return under;
    auto out = under ? std::make_shared<ui::Picture>(*under) : std::make_shared<ui::Picture>();
    out->screens.push_back(std::make_shared<const ui::Node>(*root));
    out->keys.push_back(0);
    guard.under = std::move(under);
    guard.composed = std::move(out);
    return guard.composed;
}

void register_guard_commands(Registry& registry) {
    using namespace shape;
    registry.add({.name = "game.recover",
                  .doc = "Goes back to a snapshot of the run: after a crash of the game's C++ (game.status names it), or what the last run ended "
                         "with. The engine keeps one every few seconds while the game has C++ and plays. It never goes back by itself in a run "
                         "without a window.",
                  .kind = CommandKind::mutation,
                  .args = object({{"snapshot", string("Which; without it, the one of the crash or else the newest of the last run")},
                                  {"cpp", boolean("false: without what the C++ kept, which then starts fresh")}}),
                  .result = object({{"snapshot", string("")}, {"tick", integer("")}, {"said", string("What the player is told")},
                                    {"warnings", array(string(""), "")}}),
                  .handler = &game_recover});
}

}  // namespace aether::nexus
