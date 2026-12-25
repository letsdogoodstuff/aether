// The program inside an exported game: <title>.app/Contents/MacOS/<title>, on Windows <title>\<title>.exe. It opens the game
// beside it in a window.
// It has no command server; the only options are for hearing nothing, for scripts by others, for testing, and for the export.
//   --mute        play into a device that makes no sound
//   --authors-off start with every script by a player or an AI switched off (docs/scripting/authors.md)
//   --data DIR    write saved games, caches and the log there instead of the folder that platform::application_data gives
//   --ticks N     run N ticks, print what sim.hash answers once a picture has been shown, and quit
//   --inputs FILE with --ticks: first take the inputs that sim.recording answered, as sim.input takes them
//   --load SLOT   with --ticks: first load that saved game
//   --save SLOT   with --ticks: at the end, save the game there
//   --film FILE   with --ticks: before quitting, record a second of what the window shows (.mp4)
//   --pick FILE   with --ticks: the answer to the next game.pick (given again for the one after it)
//   --record-pipelines FILE --shaders DIR
//                 play nothing: make every pipeline, describe them in FILE for Apple's metal-tt, and print the type of this GPU. The
//                 export asks for it
// On Windows it has no console: what it prints is only there for who redirects it, as `aether export --check` does.

#include <mutex>
#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <mutex>
#include <string>
#include <thread>

#include "aether/core/json.h"
#include "aether/nexus/engine.h"
#include "aether/nexus/guard.h"
#include "aether/platform/guard.h"
#include "guard.h"
#include "aether/assets/texture.h"
#include "aether/platform/files.h"
#include "aether/platform/process.h"
#include "aether/render/renderer.h"
#include "aether/rhi/device.h"
#include "aether/ui/ui.h"
#include "aether/window/viewer.h"
#include "aether/window/window.h"

using namespace aether;
namespace fs = std::filesystem;

namespace {

std::string text(const Json& object, std::string_view key) {
    const Json* value = object.find(key);
    return value && value->as_string() ? *value->as_string() : std::string();
}

Result<Json> read_json(const fs::path& path) {
    auto content = platform::read_file(path, std::size_t{64} << 20);
    if (!content) return std::unexpected(std::move(content.error()));
    return parse_json(*content, {.max_bytes = std::size_t{64} << 20});
}

struct Game {
    nexus::Engine& engine;
    window::Viewer& viewer;
    std::string scene, mode;
    std::uint64_t ticks = 0;  // 0: play until the window is closed
    fs::path film{}, inputs{};
    std::string load{}, save{};
    bool picking = false;  // --pick: ticks wait for a picked file
    std::atomic<bool> quit{false};
    std::atomic<int> asked_mode{-1};
    std::string failure;
    std::vector<std::string> told{};  // by the process above, which started this one again
    fs::path guard{};
    std::chrono::system_clock::time_point start;
    double first_picture = -1;  // seconds after `start`

    Result<Json> command(const char* name, Json args) {
        const Json reply = engine.handle(0, Json(Json::Object{{"id", 0}, {"cmd", name}, {"args", std::move(args)}}));
        if (const Json* ok = reply.find("ok"); ok && ok->as_bool().value_or(false)) return *reply.find("result");
        const Json* problem = reply.find("error");
        return fail(ErrorCode::internal, std::string(name) + ": " + write_json(problem ? *problem : reply));
    }

    // Once all that the scene names is there.
    Result<void> begin() {
        if (!ticks) {
            if (auto playing = command("sim.play", Json::make_object()); !playing) return std::unexpected(playing.error());
            for (const std::string& line : told) {
                if (!line.starts_with("restore ") || line.size() < 11) continue;
                if (auto back = engine.recover(line.substr(10), line[8] == '1'); !back) {
                    engine.log().log(LogLevel::error, "guard", back.error().front().message);
                    // One step less: ending as a crash has the process above take the next.
                    std::_Exit(platform::guard::kCrashExit);
                }
            }
            engine.told_by_guard(told);
            return {};
        }
        if (!load.empty())
            if (auto loaded = command("game.load", Json(Json::Object{{"slot", load}})); !loaded) return std::unexpected(loaded.error());
        if (!inputs.empty()) {
            const auto recorded = read_json(inputs);
            if (!recorded) return std::unexpected(recorded.error());
            if (const Json* swapped = recorded->find("code_swapped"); swapped && swapped->as_array() && !swapped->as_array()->empty())
                return fail(ErrorCode::invalid_value, "the C++ of the game was swapped while these inputs were recorded: they cannot be replayed as they were");
            const Json* runs = recorded->find("runs");
            if (!runs || !runs->as_array()) return fail(ErrorCode::invalid_value, "the inputs have no runs");
            if (runs->as_array()->empty()) return {};
            if (auto taken = command("sim.input", Json(Json::Object{{"runs", *runs}})); !taken) return std::unexpected(taken.error());
        }
        return {};
    }

    // Whether the display has said that it showed the world. One that never says so gets five seconds from the first picture drawn.
    bool picture_shown() const {
        if (viewer.status().first_picture) return true;
        return first_picture >= 0 && std::chrono::duration<double>(std::chrono::system_clock::now() - start).count() > first_picture + 5;
    }

    // On the engine's thread.
    Result<void> play() {
        if (auto loaded = command("scene.load", Json(Json::Object{{"path", scene}})); !loaded) return std::unexpected(loaded.error());
        if (auto set = command("render.settings", Json(Json::Object{{"mode", mode}})); !set) return std::unexpected(set.error());
        bool started = false, filming = false;
        std::atomic<bool> filmed{false};
        std::uint64_t done = 0;
        const auto ran_out = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        while (!quit) {
            const auto now = std::chrono::steady_clock::now();
            if (const int next = asked_mode.exchange(-1); next >= 0)
                if (auto set = command("render.settings", Json(Json::Object{{"mode", render::to_string(static_cast<render::Mode>(next))}})); !set)
                    engine.log().log(LogLevel::warn, "game", set.error().front().message);
            engine.advance(now);
            if (!ticks && engine.quit_asked()) return {};  // game.quit: run() closes the window
            if (first_picture < 0 && viewer.status().pictures > 0) first_picture = std::chrono::duration<double>(std::chrono::system_clock::now() - start).count();
            if (!started) {
                if (!engine.assets_loading() && viewer.status().ready) {
                    started = true;
                    if (auto begun = begin(); !begun) return std::unexpected(begun.error());
                }
            } else if (ticks && done < ticks && !engine.quit_asked() && !(picking && engine.assets_loading())) {
                if (auto stepped = command("sim.step", Json(Json::Object{{"ticks", 1}})); !stepped) return std::unexpected(stepped.error());
                ++done;
            } else if (ticks && !film.empty() && !filming) {
                filming = true;
                viewer.record({.path = film, .seconds = 1}, [&filmed, this](Result<window::Recording> made) {
                    if (!made) engine.log().log(LogLevel::error, "game", made.error().front().message);
                    filmed = true;
                });
            } else if (ticks && (film.empty() || filmed) && (picture_shown() || now > ran_out)) {
                if (!save.empty())
                    if (auto saved = command("game.save", Json(Json::Object{{"slot", save}})); !saved) return std::unexpected(saved.error());
                const auto hash = command("sim.hash", Json::make_object());
                if (!hash) return std::unexpected(hash.error());
                std::printf("%s\n", write_json(*hash).c_str());
                std::fflush(stdout);
                return {};
            }
            auto until = now + std::chrono::milliseconds(ticks ? 1 : 10);
            if (const auto wake = engine.next_wakeup()) until = std::min(until, *wake);
            std::this_thread::sleep_until(until);
        }
        return {};
    }

    void run() {
        engine.bind_thread();
        if (auto ended = play(); !ended) failure = ended.error().front().message;
        viewer.stop();
    }
};

// A PNG or JPEG of the project, or null.
std::shared_ptr<const ui::Pixels> picture_of(const fs::path& project, const std::string& name) {
    const auto file = platform::resolve_within(project, name);
    const auto bytes = file ? platform::read_file(*file, std::size_t{64} << 20) : Result<std::string>(std::unexpected(file.error()));
    if (!bytes) return nullptr;
    auto decoded = assets::decode_image(*bytes);
    if (!decoded) return nullptr;
    return std::make_shared<const ui::Pixels>(ui::Pixels{.width = decoded->width, .height = decoded->height, .rgba = {decoded->bytes.begin(), decoded->bytes.end()}});
}

void pictures_of(const fs::path& project, const ui::Node& node, window::Loading& into) {
    if (!node.src.empty())
        if (auto picture = picture_of(project, node.src)) into.screen_images.emplace(node.src, std::move(picture));
    for (const ui::Node& child : node.children) pictures_of(project, child, into);
}

// project.json "loading": {"ui": a tree as a script's ui() returns it, "image": a PNG or JPEG in the project,
// "background": "#rrggbb"}, each of them optional.
window::Loading loading_of(const fs::path& project, const std::string& title) {
    window::Loading out{.name = title};
    const auto settings = read_json(project / "project.json");
    const Json* loading = settings ? settings->find("loading") : nullptr;
    if (!loading) return out;
    if (const Json* ground = loading->find("background"); ground && ground->as_string())
        if (const auto color = ui::color_from(*ground->as_string()))
            for (int i = 0; i < 3; ++i) out.ground[static_cast<std::size_t>(i)] = static_cast<float>((*color >> (8 * i)) & 0xff) / 255.0f;
    if (const Json* image = loading->find("image"); image && image->as_string()) out.image = picture_of(project, *image->as_string());
    if (const Json* screen = loading->find("ui"))
        if (auto parsed = ui::parse(*screen)) {
            pictures_of(project, *parsed, out);
            out.screen = std::make_shared<const ui::Node>(std::move(*parsed));
        }
    return out;
}

// What the export put beside the program: in data, or in the Resources of an application of macOS.
fs::path files_of_game() {
    const fs::path here = platform::executable_path().parent_path();
    std::error_code error;
    return fs::is_regular_file(here / "data/game.json", error) ? here / "data" : here.parent_path() / "Resources";
}

// In a process of its own, so that whatever happens in Apple's compiler ends no export. No window opens.
int record_pipelines(const fs::path& file, const fs::path& shaders) {
    const auto type = [&]() -> Result<std::string> {
        auto device = rhi::Device::create({.gpu_timers = false, .label = "export", .record_into = file.parent_path() / "libraries"});
        if (!device) return std::unexpected(device.error());
        auto renderer = render::Renderer::create(*device, {.shaders = shaders, .metalfx = false});
        if (!renderer) return std::unexpected(renderer.error());
        if (auto made = (*renderer)->make_all_pipelines(); !made) return std::unexpected(made.error());
        if (auto written = device->write_pipeline_script(file); !written) return std::unexpected(written.error());
        return device->gpu_type();
    }();
    std::printf("%s\n", type ? type->c_str() : type.error().front().message.c_str());
    return type ? 0 : 1;
}

// Where and how the window is, for the process above to open the next one the same way.
std::mutex g_viewer_mutex;
window::Viewer* g_viewer = nullptr;
void tell_place() {
    const std::lock_guard lock(g_viewer_mutex);
    if (!g_viewer) return;
    const window::Status s = g_viewer->status();
    platform::guard::tell(std::format("place {} {} {} {} {} {}", s.position.first, s.position.second, s.pixels.width, s.pixels.height, s.fullscreen ? 1 : 0,
                                      render::to_string(s.settings.mode)));
}

int usage() {
    std::fprintf(stderr, "options: --mute, --no-focus, --authors-off, --display N, --data DIR, --ticks N, --inputs FILE, --load SLOT, --save SLOT, --film FILE, --pick FILE, --record-pipelines FILE --shaders DIR\n");
    return 2;
}

}  // namespace

int main(int argc, char** argv) {
    const auto start = std::chrono::system_clock::now();
    bool mute = false, focus = true, authors_off = false, guard_asked = false;
    std::optional<std::uint32_t> display;
    fs::path data, film, inputs, pipelines, shaders;
    std::string load, save;
    std::vector<fs::path> picks;
    std::uint64_t ticks = 0;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--mute") mute = true;
        else if (arg == "--no-focus") focus = false;
        else if (arg == "--authors-off") authors_off = true;
        else if (arg == "--guard") guard_asked = true;  // start again after a crash in a check run too
        else if (arg == "--display" && i + 1 < argc) {
            const std::string_view value = argv[++i];
            std::uint32_t n = 0;
            if (std::from_chars(value.data(), value.data() + value.size(), n).ec != std::errc{}) return usage();
            display = n;
        }
        else if (arg == "--data" && i + 1 < argc) data = argv[++i];
        else if (arg == "--film" && i + 1 < argc) film = fs::absolute(argv[++i]);
        else if (arg == "--pick" && i + 1 < argc) picks.push_back(fs::absolute(argv[++i]));
        else if (arg == "--inputs" && i + 1 < argc) inputs = fs::absolute(argv[++i]);
        else if (arg == "--load" && i + 1 < argc) load = argv[++i];
        else if (arg == "--save" && i + 1 < argc) save = argv[++i];
        else if (arg == "--record-pipelines" && i + 1 < argc) pipelines = fs::absolute(argv[++i]);
        else if (arg == "--shaders" && i + 1 < argc) shaders = argv[++i];
        else if (arg == "--ticks" && i + 1 < argc) {
            const std::string_view value = argv[++i];
            if (std::from_chars(value.data(), value.data() + value.size(), ticks).ec != std::errc{}) return usage();
        } else if (!arg.starts_with("-psn")) {
            return usage();
        }
    }
    if (!picks.empty() && !ticks) return usage();
    if (!pipelines.empty() || !shaders.empty()) return pipelines.empty() || shaders.empty() ? usage() : record_pipelines(pipelines, shaders);
    // Never silent: somebody who started this from the Finder sees a box. A test run has nobody to close one.
    std::string title = "Game";
    fs::path log_file;
    const auto give_up = [&](const std::string& why) {
        std::fprintf(stderr, "%s: %s\n", title.c_str(), why.c_str());
        if (!ticks) window::show_error(title, title + " cannot go on: " + why + (log_file.empty() ? "" : "\n\nThe log is at " + log_file.string()));
        return 1;
    };
    const fs::path resources = files_of_game();
    const auto settings = read_json(resources / "game.json");
    const auto scripts = read_json(resources / "scripts.json");
    if (!settings || !scripts) {
        return give_up("its files are missing or damaged");
    }
    title = text(*settings, "title");
    fs::path caches;
    const bool data_given = !data.empty();
    if (data.empty()) {
        auto own = platform::application_data(text(*settings, "id"));
        if (!own) return give_up("it has no folder of its own: " + own.error().front().message);
        data = std::move(*own);
#ifdef __APPLE__
        caches = platform::home_directory() / "Library/Caches" / text(*settings, "id");  // which the system may empty
#endif
    }
    if (caches.empty()) caches = data / "cache";
    std::error_code error;
    fs::create_directories(data, error);
    if (error) {
        return give_up("it cannot make its folder " + data.string() + " (" + error.message() + ")");
    }
    log_file = data / "game.log";

    // A game in C++ is guarded: snapshots of the run and a report of a crash, in the user's folder for Aether, and a process
    // above this one that starts it again. Nothing of it leaves this computer.
    const std::string library = text(*settings, "library");
    nexus::EngineOptions options{.project = resources / "game", .data = fs::canonical(data), .cooked = resources / "cooked", .picks = picks};
    std::vector<std::string> told;
    fs::path guard;
    if (!library.empty()) {
        options.game_library = resources / library;
        if (data_given) guard = options.data;
        else if (auto own = platform::application_data("Aether")) guard = *own / "games" / text(*settings, "id");
        if (!guard.empty() && !std::getenv("AETHER_NO_GUARD")) {
            fs::create_directories(nexus::guard_folder(guard), error);
            if ((!ticks || guard_asked) && !platform::guard::guarded()) {
                std::vector<std::string> words(argv, argv + argc);
                words.front() = platform::executable_path().string();
                return cli::watch(words, guard, !ticks && focus);
            }
            told = platform::guard::told();
            static_cast<void>(nexus::crash_report(guard));  // of a record that nobody has read
            platform::guard::install(nexus::crash_record(guard), 10);
            options.guard = guard;
            options.snapshots = true;
            if (const char* every = std::getenv("AETHER_SNAPSHOT_SECONDS")) options.snapshot_every = std::atof(every);
            if (platform::guard::guarded()) options.on_snapshot = tell_place;
        }
    }
    // Not without end, whatever a game or those it plays with make it say: the one before is kept beside it.
    struct Log {
        fs::path file;
        std::FILE* out = nullptr;
        std::size_t size = 0;
        std::mutex mutex;
        void line(const LogRecord& r) {
            static constexpr std::size_t kMost = std::size_t{8} << 20;
            const std::lock_guard lock(mutex);
            if (size > kMost) {
                if (out) std::fclose(out);
                std::error_code error;
                fs::rename(file, fs::path(file).replace_extension("old.log"), error);
                out = std::fopen(file.string().c_str(), "w");
                size = 0;
            }
            if (!out) return;
            const int wrote = std::fprintf(out, "[%s] %s\n", r.category.c_str(), r.message.c_str());
            if (wrote > 0) size += static_cast<std::size_t>(wrote);
            std::fflush(out);
        }
    };
    const auto log = std::make_shared<Log>();
    log->file = log_file;
    log->out = std::fopen(log_file.string().c_str(), told.empty() ? "w" : "a");  // a restart after a crash adds to it
    if (std::error_code sized; !told.empty()) log->size = static_cast<std::size_t>(fs::file_size(log_file, sized));
    if (log->size == static_cast<std::size_t>(-1)) log->size = 0;

    // A game that asks may be reached from other machines; a check run, which nobody sits at, may not.
    options.open_network = options.user_identity = ticks == 0;
    options.authors_off = authors_off;
    nexus::Engine engine(options);
    engine.log().set_sink([log, ticks](const LogRecord& r) {
        if (r.level >= LogLevel::info) log->line(r);
        if (r.level >= LogLevel::warn && ticks) std::fprintf(stderr, "problem: [%s] %s\n", r.category.c_str(), r.message.c_str());
    });
    if (auto shipped = engine.ship_scripts(*scripts); !shipped) {
        return give_up(shipped.error().front().message);
    }
    if (auto opened = engine.open_audio_device(mute); !opened) engine.log().log(LogLevel::warn, "audio", opened.error().front().message);

    const auto size = [&](const char* key, std::uint32_t otherwise) {
        const Json* value = settings->find(key);
        return value && value->as_uint() ? static_cast<std::uint32_t>(std::clamp<std::uint64_t>(*value->as_uint(), 16, 16384)) : otherwise;
    };
    Game* running = nullptr;
    window::ViewerDesc desc{.window = {.pixels = {size("width", 1280), size("height", 720)}, .display = display, .focus = focus && ticks == 0},
                            .shaders = resources / "shaders", .ready = {.folder = resources / "pipelines", .cache = caches}, .title = title, .measurements = false, .start_time = start};
    desc.window.title = title;
    for (const std::string& line : told) {
        int x = 0, y = 0, full = 0;
        unsigned width = 0, height = 0;
        if (std::sscanf(line.c_str(), "place %d %d %u %u %d", &x, &y, &width, &height, &full) != 5) continue;
        desc.window.position = std::pair(x, y);
        desc.fullscreen = full != 0;
        if (!desc.fullscreen) desc.window.pixels = {width, height};
    }
    desc.loading = loading_of(resources / "game", title);
    desc.choose_mode = [&running](render::Mode mode) { running->asked_mode = static_cast<int>(mode); };
    desc.input = engine.input_devices();
    auto viewer = window::Viewer::create(desc, engine.live_scene(), engine.log());
    if (!viewer && desc.window.display) {  // there is no such display: where the system puts it
        desc.window.display.reset();
        viewer = window::Viewer::create(desc, engine.live_scene(), engine.log());
    }
    if (!viewer) {
        return give_up(viewer.error().front().message);
    }
    {
        const std::lock_guard lock(g_viewer_mutex);
        g_viewer = viewer->get();
    }
    // What the last run ended with is offered to somebody who can answer.
    if (options.snapshots && told.empty() && !ticks && focus)
        if (const auto last = nexus::snapshots(guard); !last.empty() && window::confirm("Go on where you left off?", "The last game is still here.", "Go on", "Start new"))
            told.push_back("restore 1 " + last.front().path.filename().string());
    Game game{.engine = engine, .viewer = **viewer, .scene = text(*settings, "scene"), .mode = text(*settings, "mode"), .ticks = ticks, .film = film, .inputs = inputs, .load = load, .save = save, .picking = !picks.empty(), .told = told, .guard = guard, .start = start};
    running = &game;
    // As much stack as the main thread has: the default of a thread is 512 KB, half of which a script may use.
    // A check run has nobody to choose a file: what --pick names answers it.
    if (!ticks)
        engine.set_file_chooser([window = viewer->get()](bool image, nexus::Engine::FileAnswer done) {
            window->choose_file(image ? "Images" : "Models", image ? "png;jpg;jpeg" : "glb;gltf;stl", std::move(done));
        });
    auto thread = platform::DeepThread::start(std::size_t{8} << 20, [&game] {
        platform::guard::ready_thread();
        game.run();
    });
    if (!thread) return give_up("there is no thread for the game");
    const auto ended = (*viewer)->run();
    platform::guard::tell("ending");  // closed: a hang or crash from here on starts nothing again
    game.quit = true;
    thread->join();
    {
        const std::lock_guard lock(g_viewer_mutex);
        g_viewer = nullptr;
    }
    engine.set_file_chooser({});
    const window::Status shown = (*viewer)->status();
    const render::Extent drawn = render::drawn_size(shown.settings, {shown.pixels.width, shown.pixels.height});
    engine.log().log(LogLevel::info, "game", std::format("{} mode, {}x{} drawn, {}x{} shown, {} pictures, the first {:.2f} s after the start{}{}{}",
                                                         render::to_string(shown.settings.mode), drawn.width, drawn.height, shown.pixels.width, shown.pixels.height,
                                                         shown.pictures, game.first_picture,
                                                         shown.first_picture ? "" : shown.visible ? "; the display did not say that it showed one" : "; the window is hidden",
                                                         shown.problem.empty() ? "" : "; cannot draw: ", shown.problem));
    engine.bind_thread();
    engine.shutdown();
    const std::string failure = !game.failure.empty() ? game.failure : ended ? std::string() : ended.error().front().message;
    if (!failure.empty()) {
        engine.log().log(LogLevel::error, "game", failure);
        give_up(failure);
    }
    engine.log().set_sink({});
    if (log->out) std::fclose(log->out);
    return failure.empty() ? 0 : 1;
}
