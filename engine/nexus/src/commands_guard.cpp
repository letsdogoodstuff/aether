// The engine's side of the guard: snapshots of the run between two ticks, the way back to one, and the line that tells
// the player. platform/guard catches the crash; guard_report.cpp says what it was.
#include <thread>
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
constexpr auto kNoticeFor = std::chrono::seconds(4);

// The notice, in units of a picture 1080 high: at the top, in the middle, always this big, so that where it is is known
// without laying it out.
constexpr float kNoticeTop = 24;
struct NoticeSize {
    float width, height;
};
NoticeSize notice_size(const Guard& guard) {
    const bool more = guard.also_left_out || !guard.notice_detail.empty();
    return {more || guard.notice.size() > 50 ? 900.f : 640.f, 56.f + (guard.also_left_out ? 30.f : 0.f) + (guard.notice_detail.empty() ? 0.f : 36.f)};
}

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

// For the tests of what goes on while one is being written: its writer waits this long before it starts.
void written_slowly() {
#ifndef AETHER_SHIPPED
    if (const char* ms = std::getenv("AETHER_TEST_SLOW_SNAPSHOT")) std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(ms)));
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
    Guard& guard = engine.guard;
    if (!guard.writing.valid()) return;
    const Guard::Written done = guard.writing.get();
    if (done.picture) {
        // As for one that could not be taken: once more at the next tick.
        guard.again = guard.writing_failed = !guard.writing_failed;
        engine.logger.log(LogLevel::warn, "guard", "no snapshot: " + done.problem + (guard.again ? "; it is tried once more" : ""));
        return;
    }
    guard.writing_failed = false;
    if (!done.problem.empty() && !std::exchange(guard.said_unwritten, true))
        engine.logger.log(LogLevel::error, "guard", "snapshots are not written: " + done.problem);
}

void take(Engine::Impl& engine, char why, bool retried = false) {
    Guard& guard = engine.guard;
    if (!engine.sim.world) return;
    written(engine);
    const auto began = Clock::now();
    auto saved = picture_of_run(engine, why != 'q');
    const char* failing = std::getenv("AETHER_TEST_FAIL_SNAPSHOT");
    const bool fails_later = failing && std::string_view(failing) == "writing";
    if (saved && failing && !fails_later && !std::exchange(guard.failed_for_a_test, true))
        saved = fail(ErrorCode::internal, "AETHER_TEST_FAIL_SNAPSHOT asked for this one to fail");
    if (!saved) {
        // Once more: at the next tick, or at once where there is none to come.
        guard.again = !guard.again;
        engine.logger.log(LogLevel::warn, "guard", "no snapshot: " + saved.error().front().message + (guard.again ? "; it is tried once more" : ""));
        if (why == 'q' && guard.again && !retried) take(engine, why, true);
        return;
    }
    guard.again = false;
    PictureLater picture = std::move(*saved);
    if (fails_later && !std::exchange(guard.failed_for_a_test, true))
        picture = [] { return Result<Json>(fail(ErrorCode::internal, "AETHER_TEST_FAIL_SNAPSHOT asked for this one to fail")); };
    // The closing one is written out here: nothing is waiting for a tick, and it may still be tried again.
    if (why == 'q') {
        auto now = picture();
        if (!now) {
            engine.logger.log(LogLevel::warn, "guard", "no snapshot: " + now.error().front().message + (retried ? "" : "; it is tried once more"));
            if (!retried) take(engine, why, true);
            return;
        }
        picture = [done = std::make_shared<Json>(std::move(*now))] { return Result<Json>(std::move(*done)); };
    }
    std::optional<Json> kept_by_game;
    if (engine.game) kept_by_game = game_snapshot(engine);
    MadeShapes shapes = made_shapes(engine);
    if (std::getenv("AETHER_TEST_TIME_SNAPSHOT"))
        engine.logger.log(LogLevel::info, "guard", std::format("snapshot taken on the tick's thread in {:.2f} ms", std::chrono::duration<double, std::milli>(Clock::now() - began).count()));
    const fs::path folder = guard_folder(guard_data(engine));
    std::error_code ec;
    fs::create_directories(folder, ec);
    if (!guard.number)
        for (const auto& [n, path] : snapshot_files(folder)) guard.number = std::max(guard.number, n);
    if (!guard.since) tell_since(guard, guard.number + 1);
    std::optional<Json> table;
    if (engine.net && engine.net->at_a_table()) table = engine.net->snapshot_state();
    const fs::path file = folder / std::format("snap-{:08}-{}-{}.save", ++guard.number, unix_now(), why);
    guard.writing = std::async(std::launch::async, [picture = std::move(picture), kept_by_game = std::move(kept_by_game), since = guard.since,
                                                    table = std::move(table), shapes = std::move(shapes), pieces = guard.pieces, file, folder, held = guard.held,
                                                    data = guard_data(engine), told = engine.options.on_snapshot]() mutable -> Guard::Written {
        const auto tidy = [&] {
            std::vector<fs::path> left;
            for (const auto& [n, path] : snapshot_files(folder)) left.push_back(path);
            pieces->clean(folder, left);
        };
        tidy();  // of a snapshot that could not be written
        written_slowly();
        auto saved = picture();
        if (!saved) return {saved.error().front().message, true};
        if (kept_by_game) saved->set("kept", std::move(*kept_by_game));
        saved->set("since", since);
        if (table) saved->set("table", std::move(*table));
        // First, or a crash in between would leave a snapshot that names what is not there.
        auto named = pieces->write(file, shapes);
        if (!named) return {named.error().front().message};
        if (!named->as_array()->empty()) saved->set("shapes", std::move(*named));
        const std::string text = as_save_text(*saved);
        constexpr std::size_t kMost = std::size_t{256} << 20;  // what reading takes
        if (text.size() > kMost) return {std::format("the run is {} MiB, and a snapshot is at most 256", text.size() >> 20)};
        die_writing(fs::path(file).concat(".tmp"), text);
        if (auto done = platform::write_file_atomic(file, text); !done) return {done.error().front().message};
        // The last two that are whole stay, and whatever the guard may still go back to. All else goes, whole or not.
        const std::vector<Snapshot> all = snapshots(data);
        std::set<fs::path> kept;
        for (std::size_t i = 0; i < all.size(); ++i)
            if (i < 2 || held.contains(all[i].path.filename().string())) kept.insert(all[i].path.filename());
        std::error_code error;
        for (const auto& [n, path] : snapshot_files(folder))
            if (!kept.contains(path.filename()) && !held.contains(path.filename().string())) fs::remove(path, error);
        tidy();
        if (told) told();
        return {};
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
    written(engine);  // or it might take away what is read here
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
    auto put = put_run(engine, *saved, guard_folder(data));
    if (!put) return fail(std::move(put.error()));
    for (const std::string& w : *put) engine.logger.log(LogLevel::warn, "guard", w);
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
        guard_notice(engine, "The game had a problem and went back " + (lost < 2 ? std::string("a moment.") : std::format("{} seconds.", lost)), line);
    } else {
        line = std::format("Restored from {} seconds ago.", age);
        guard_notice(engine, line);
    }
    Json warnings = Json::make_array();
    for (const std::string& w : *put) warnings.push(w);
    Reply reply;
    reply.result.set("snapshot", chosen->path.filename().string()).set("tick", engine.sim.tick).set("said", line).set("warnings", std::move(warnings));
    if (!engine.must_wait()) engine.do_asked();  // what on_restore asked for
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
    if (guard.writing.valid() && guard.writing.wait_for(std::chrono::seconds(0)) == std::future_status::ready) written(engine);
    const auto now = Clock::now();
    const auto since = now - guard.last;
    const bool due = guard.again || since >= std::chrono::duration<double>(engine.options.snapshot_every) || (guard.checkpoint && since >= kCheckpointsApart);
    if (!due) return;
    // Never two at once, and no tick waits for one: while the last is still being written, the one that is due is taken at the
    // first tick after it is done.
    if (guard.writing.valid()) return;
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
    Guard& guard = engine.guard;
    if (std::exchange(guard.left_out, true)) return;
    if (guard.notice.empty()) return guard_notice(engine, std::string(kLeftOut));
    engine.logger.log(LogLevel::warn, "guard", std::string(kLeftOut));
    guard.also_left_out = true;
    guard.composed.reset();
}

void guard_notice(Engine::Impl& engine, const std::string& player, const std::string& detail) {
    engine.logger.log(LogLevel::warn, "guard", detail.empty() ? player : detail);
    // They are left out while the snapshot is read, before it is said that there was a crash.
    engine.guard.also_left_out = engine.guard.notice == kLeftOut && player != kLeftOut;
    engine.guard.notice = player;
#ifdef AETHER_SHIPPED
    engine.guard.notice_detail.clear();  // a file and a line say nothing to a player
#else
    engine.guard.notice_detail = detail;
#endif
    engine.guard.notice_until = Clock::now() + kNoticeFor;
    engine.guard.composed.reset();
}

void guard_pointer(Engine::Impl& engine, std::optional<input::Pointer>& pointer) {
    Guard& guard = engine.guard;
    const std::uint8_t down = pointer ? pointer->buttons : 0;
    const std::uint8_t before = std::exchange(guard.pointer_buttons, down);
    if (!down) guard.notice_pressed = false;
    if (down && !before && !guard.notice.empty() && Clock::now() < guard.notice_until && engine.input->cursor_free()) {  // held, the cursor is nowhere
        const NoticeSize size = notice_size(guard);
        const float x = pointer->x * pointer->aspect * 1080 - (pointer->aspect * 1080 - size.width) / 2, y = pointer->y * 1080 - kNoticeTop;
        if (x >= 0 && x < size.width && y >= 0 && y < size.height) {
            guard.notice.clear();
            guard.composed.reset();
            guard.notice_pressed = true;
        }
    }
    if (guard.notice_pressed) pointer->buttons = 0;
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
    const auto text = [](const std::string& what, const char* color, int size) {
        return Json(Json::Object{{"kind", "text"}, {"text", what}, {"style", Json(Json::Object{{"color", color}, {"fontSize", size}})}});
    };
    Json lines = Json::make_array();
    lines.push(text(guard.notice, "#ffffff", 24));
    if (guard.also_left_out) lines.push(text(std::string(kLeftOut), "#ffffff", 20));
    if (!guard.notice_detail.empty()) lines.push(text(guard.notice_detail, "#a8b0b8", 16));
    const NoticeSize size = notice_size(guard);
    const Json box(Json::Object{{"kind", "box"},
                                {"style", Json(Json::Object{{"width", size.width}, {"height", size.height}, {"backgroundColor", "#101418e6"},
                                                            {"alignItems", "center"}, {"justifyContent", "center"}})},
                                {"children", std::move(lines)}});
    const Json across(Json::Object{{"kind", "box"},
                                   {"style", Json(Json::Object{{"position", "absolute"}, {"left", 0}, {"right", 0}, {"top", kNoticeTop}, {"alignItems", "center"}})},
                                   {"children", Json(Json::Array{box})}});
    const auto root = ui::parse(Json(Json::Object{{"kind", "box"}, {"children", Json(Json::Array{across})}}));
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
                  .result = object({{"snapshot", string("")}, {"tick", integer("")}, {"said", string("What happened, with the place in the code")},
                                    {"warnings", array(string(""), "")}}),
                  .handler = &game_recover});
}

}  // namespace aether::nexus
