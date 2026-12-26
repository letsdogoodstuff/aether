// `aether export`: what goes into the application, what does not, and, on the GPU, that it plays as the engine does.
#include <array>
#include <atomic>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <sstream>
#include <thread>

#include "aether/nexus/engine.h"
#include "aether/nexus/export.h"
#include "aether/platform/locks.h"
#include "aether/platform/sockets.h"
#include "aether/shader/pipelines.h"
#include "display.h"
#include "harness.h"
#include "process.h"
#include "support.h"

using namespace test;
namespace fs = std::filesystem;

namespace {

std::string contents(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

void write(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

// Its output, standard error included, and whether it left with 0.
std::pair<std::string, bool> run(const std::vector<std::string>& words) {
    const Pipe in = make_pipe(), out = make_pipe();
    // Not from the project's folder, which a game has to do without.
    const long process = start(words, in.read, out.write, {.folder = fs::current_path().root_path(), .errors_too = true});
    close_file(in.write);
    std::string said;
    std::array<char, 4096> chunk{};
    for (std::ptrdiff_t n = 0; (n = read_some(out.read, chunk)) > 0;) said.append(chunk.data(), static_cast<std::size_t>(n));
    close_file(out.read);
    return {said, wait_for(process) == 0};
}

struct Project {
    TempDir dir;
    fs::path root = dir.path / "game", out = dir.path / "out";
    std::string id{};
    Project() { REQUIRE(run({AETHER_EXE, "new", root.string()}).second); }
    Result<Json> exported(const std::string& title = {}, bool ready_pipelines = false) {
        return nexus::export_game({.project = root, .out = out, .title = title, .id = id, .ready_pipelines = ready_pipelines, .player = AETHER_PLAYER});
    }
};

std::string why(const Result<Json>& result) { return result ? std::string() : result.error().front().message; }

// Where the export has put things, by its answer.
#ifdef _WIN32
const fs::path kProgram = "game.exe", kResources = "data";
constexpr const char* kFolder = "game";  // of a game with the title "game"
#else
const fs::path kProgram = "Contents/MacOS/game", kResources = "Contents/Resources";
constexpr const char* kFolder = "game.app";
#endif
fs::path app_of(const Result<Json>& made) { return *made->find("app")->as_string(); }

std::vector<std::string> strings(const Json& list) {
    std::vector<std::string> out;
    for (const Json& one : *list.as_array()) out.push_back(*one.as_string());
    return out;
}

}  // namespace

TEST_CASE("an export holds compiled scripts, licences and what a computed name may ask for") {
    Project p;
    write(p.root / "sounds/step_1.wav", "x");
    write(p.root / "sounds/step_2.wav", "x");
    write(p.root / "voice/hello.wav", "x");
    write(p.root / "unused.wav", "x");
    write(p.root / "scripts/walk.ts", contents(p.root / "scripts/walk.ts") + "\nexport const step = (n: number) => \"sounds/step_\" + n + \".wav\"\n");
    write(p.root / "export.json", R"({"include": ["voice/"]})");
    write(p.dir.path / "private.wav", "x");
    write(p.root / "art/title.png", "not yet read");
    write(p.root / "project.json", R"({"loading": {"ui": {"kind": "box", "children": [{"kind": "image", "src": "art/title.png"}, {"kind": "text", "text": "Vault"}]}, "background": "#101218"}})");
    fs::create_symlink(p.dir.path / "private.wav", p.root / "sounds/step_3.wav");
    const auto first = p.exported();
    REQUIRE_MESSAGE(first, why(first));
    const fs::path app = app_of(first), resources = app / kResources;
    CHECK(app == p.out / kFolder);
    CHECK(fs::path(*first->find("program")->as_string()) == app / kProgram);
    CHECK(fs::exists(app / kProgram));
#ifndef _WIN32
    CHECK(fs::exists(app / "Contents/Info.plist"));
#endif
    CHECK(fs::exists(resources / "scripts.json"));
    CHECK(fs::exists(resources / "cooked/index.json"));
    CHECK(fs::exists(resources / "game/sounds/step_1.wav"));
    CHECK(fs::exists(resources / "game/sounds/step_2.wav"));
    CHECK(fs::exists(resources / "game/voice/hello.wav"));
    CHECK_FALSE(fs::exists(resources / "game/unused.wav"));
    CHECK(contents(resources / "game/art/title.png") == "not yet read");
    CHECK_FALSE(fs::exists(resources / "game/sounds/step_3.wav"));
    for (const auto& entry : fs::recursive_directory_iterator(app)) CHECK(entry.path().extension() != ".ts");
    const std::string licences = contents(resources / "LICENSES.txt");
    for (const char* part : {"The FreeType Project", "Jolt Physics", "quickjs-ng", "SDL", "HarfBuzz", "libsodium"}) CHECK_MESSAGE(licences.contains(part), part);
#ifdef NDEBUG  // a debug build names its object files for the debugger, and nobody hands one on
    const std::string program = contents(app / kProgram);
    for (const char* ours : {AETHER_SOURCE, AETHER_BUILD}) {
        CHECK_FALSE(program.contains(ours));
        CHECK_FALSE(program.contains(fs::path(ours).make_preferred().string()));
    }
#ifndef _WIN32
    CHECK_FALSE(program.contains("/Users/"));
#endif
#endif

    // The folder of saved games is named by the id, which stays when the title changes.
    CHECK(contents(p.root / "export.json").contains("\"local.game\""));
    const auto renamed = p.exported("Another Name");
    REQUIRE_MESSAGE(renamed, why(renamed));
    CHECK(contents(app_of(renamed) / kResources / "game.json").contains("\"local.game\""));
}

TEST_CASE("an export names every library in it that others made, with its licence") {
    Project p;
    const auto made = p.exported();
    REQUIRE_MESSAGE(made, why(made));
    std::vector<std::string> named, there;
    for (const Json& one : *made->find("libraries")->as_array()) {
        named.push_back(*one.find("file")->as_string());
        CHECK_FALSE(one.find("of")->as_string()->empty());
        CHECK_FALSE(one.find("licence")->as_string()->empty());
    }
    const fs::path app = app_of(made);
    for (const auto& entry : fs::recursive_directory_iterator(app))
        if (entry.path().extension() == ".dll" || entry.path().extension() == ".dylib") there.push_back(entry.path().lexically_relative(app).generic_string());
    std::ranges::sort(named);
    std::ranges::sort(there);
    CHECK(named == there);
#ifdef _WIN32
    for (const char* needed : {"D3D12/D3D12Core.dll", "msvcp140.dll", "vcruntime140.dll"}) CHECK_MESSAGE(std::ranges::contains(there, needed), needed);
    CHECK(contents(app / "data/LICENSES.txt").contains("DISTRIBUTABLE CODE"));
#else
    CHECK(named.empty());
#endif
}

TEST_CASE("the exported program starts, and says without a window what is wrong") {
    Project p;
    const auto made = p.exported();
    REQUIRE_MESSAGE(made, why(made));
    const std::string program = (app_of(made) / kProgram).string();
#ifdef _WIN32
    // The system opens no console for it: in the header of the program, 2 is one with windows and 3 one with a console.
    const std::string bytes = contents(program);
    const auto number = [&](std::size_t at) { return static_cast<std::size_t>(static_cast<unsigned char>(bytes.at(at))) + 256 * static_cast<std::size_t>(static_cast<unsigned char>(bytes.at(at + 1))); };
    const std::size_t header = number(0x3c);
    REQUIRE(bytes.substr(header, 2) == "PE");
    CHECK(number(header + 0x5c) == 2);
#endif
    const auto unknown = run({program, "--nothing"});
    CHECK_FALSE(unknown.second);
    CHECK_MESSAGE(unknown.first.starts_with("options: "), unknown.first);
    fs::remove(app_of(made) / kResources / "scripts.json");
    const auto damaged = run({program, "--ticks", "1", "--data", (p.dir.path / "data").string()});  // with --ticks it shows no box
    CHECK_FALSE(damaged.second);
    CHECK_MESSAGE(damaged.first.contains("missing or damaged"), damaged.first);
}

TEST_CASE("a game and a user may have names outside ASCII") {
    Project p;
    const fs::path user = p.dir.path / "Zoë Ångström 雪";
    fs::create_directories(user);
    fs::rename(p.root, user / "Spiele");
    p.root = user / "Spiele";
    p.out = user / "fertig";
    const auto made = p.exported("Überfall im Tal");
    REQUIRE_MESSAGE(made, why(made));
    const fs::path program = *made->find("program")->as_string();
    CHECK(program.stem() == "Überfall im Tal");
    REQUIRE(fs::exists(program));
    // It makes its own folder with the log in it, and then ends, as its scripts are none: before it opens a window.
    write(app_of(made) / kResources / "scripts.json", "{}");
#ifdef _WIN32
    const char* const name = "LOCALAPPDATA";
    const fs::path programs = user;
#else
    const char* const name = "HOME";
    const fs::path programs = user / "Library/Application Support";
#endif
    const char* const set = std::getenv(name);
    const std::string before = set ? set : "";
    test::set_environment(name, user.string().c_str());
    const auto started = run({program.string(), "--ticks", "1"});
    test::set_environment(name, set ? before.c_str() : nullptr);
    CHECK_FALSE(started.second);
    CHECK_MESSAGE(started.first.contains("Überfall im Tal: the compiled scripts are damaged"), started.first);
    const std::string id = *made->find("id")->as_string();
    CHECK_MESSAGE(id.starts_with("local.berfall-im-tal-"), id);
    CHECK_MESSAGE(fs::exists(programs / id / "game.log"), started.first);
}

TEST_CASE("two titles have two ids, in lower case, and a title the same one each time") {
    Project p;
    const auto id = [&](const char* title, const char* given = "") {
        fs::remove(p.root / "export.json");
        p.id = given;
        const auto made = p.exported(title);
        REQUIRE_MESSAGE(made, why(made));
        CHECK(made->find("id_is")->as_string()->starts_with(*given ? "given" : "made from the title"));
        CHECK(contents(p.root / "export.json").contains("\"" + *made->find("id")->as_string() + "\""));
        return *made->find("id")->as_string();
    };
    const std::string snow = id("雪山"), fire = id("火山");
    CHECK_MESSAGE(snow != fire, snow);
    CHECK(snow.size() == std::string_view("local.12345678").size());
    CHECK(id("雪山") == snow);
    CHECK(id("My Tal 2") == "local.my-tal-2");
    CHECK(id("Tal", "com.Example.TAL") == "com.example.tal");
}

#ifdef _WIN32
TEST_CASE("an application that runs is not replaced, nor any part of it") {
    Project p;
    const auto made = p.exported();
    REQUIRE_MESSAGE(made, why(made));
    const fs::path program = app_of(made) / kProgram;
    const auto count = [&] { return std::distance(fs::recursive_directory_iterator(app_of(made)), fs::recursive_directory_iterator()); };
    const auto before = count();
    // The game would open its window. This one waits for what it is told.
    fs::copy_file(fs::path(std::getenv("SystemRoot")) / "System32/cmd.exe", program, fs::copy_options::overwrite_existing);
    {
        const Process running({program.string(), "/q", "/k"});
        CHECK_MESSAGE(why(p.exported()).contains("does the game run?"), why(p.exported()));
        CHECK(count() == before);
    }
}
#endif

TEST_CASE("an application exported into the project is no part of the next one") {
    Project p;
    p.out = p.root / "build";
    const auto first = p.exported();
    REQUIRE_MESSAGE(first, why(first));
    // As the other system exports, too.
    write(p.root / "build/Windows/Windows.exe", "x");
    write(p.root / "build/Windows/data/game.json", "{}");
    write(p.root / "build/Windows/data/game/main.scene", "not a scene");
    write(p.root / "build/Mac.app/Contents/Resources/game/main.scene", "not a scene");
    // But a folder that only looks a little like one is the project's.
    write(p.root / "levels/data/game.json", "{}");
    write(p.root / "levels/one.scene", contents(p.root / "main.scene"));
    const auto second = p.exported();
    REQUIRE_MESSAGE(second, why(second));
    const auto before = strings(*first->find("files")), after = strings(*second->find("files"));
    CHECK(after.size() == before.size() + 1);
    for (const std::string& file : after) CHECK_MESSAGE((file == "levels/one.scene" || std::ranges::contains(before, file)), file);
}

TEST_CASE("a title that one of the systems cannot take is refused on both") {
    Project p;
    for (const char* title : {"a/b", "a\\b", "a:b", "What?", "a*b", "a\"b", "<a>", "a|b", ".a", "a.", "a ", "a\tb", "con", "NUL", "nul.game", "Aux ", "com1", "LPT9.x", "com\u00b9",
                              "a title of more than sixty-four characters, which is too long to be one"}) {
        const auto refused = p.exported(title);
        CHECK_MESSAGE(why(refused).starts_with("a title has"), title);
    }
    CHECK_FALSE(fs::exists(p.out));
    for (const char* title : {"Console", "com", "com10", "lpt", "a.con", "\u00c9t\u00e9 & Co. (2)"}) {
        const auto made = p.exported(title);
        CHECK_MESSAGE(made, title << ": " << why(made));
        if (made) CHECK_MESSAGE(fs::exists(fs::path(*made->find("program")->as_string())), title);
    }
}

TEST_CASE("an export refuses what would not work") {
    {
        Project q;
        write(q.root / "project.json", R"({"loading": {"image": "art/none.png"}})");
        const auto refused = q.exported();
        CHECK_FALSE(refused);
        CHECK(why(refused).contains("art/none.png"));
        write(q.root / "project.json", R"({"loading": {"ui": {"kind": "nothing"}}})");
        CHECK(why(q.exported()).contains("loading.ui"));
    }
    Project p;
    const fs::path mine = p.out / kFolder;
    write(mine / "mine.txt", "not an export");
    CHECK(why(p.exported()).contains("not an exported game"));
#ifdef _WIN32
    write(mine / "data/game.json", "the user's own");  // the program is missing
    CHECK(why(p.exported()).contains("not an exported game"));
    CHECK(fs::exists(mine / "data/game.json"));
    p.id = "nul.game";  // names the folder of saved games
    CHECK(why(p.exported()).contains("cannot name a folder"));
    p.id.clear();
#endif
    CHECK(fs::exists(mine / "mine.txt"));
    fs::remove_all(p.out);
    write(p.root / "export.json", R"({"include": ["nothing/*.wav"]})");
    CHECK(why(p.exported()).contains("names nothing"));
    fs::remove(p.root / "export.json");
    write(p.root / "scripts/walk.ts", "export default script({ update() { aether.call(\"assets.import\", {}) } })\n");
    const auto refused = p.exported();
    REQUIRE_FALSE(refused);
    CHECK(why(refused).contains("scripts/walk.ts:1:"));
    CHECK_FALSE(fs::exists(mine));
    CHECK_FALSE(fs::exists(p.root / "export.json"));
}

TEST_CASE("an export succeeds without ready pipelines, and says why") {
    Project p;
    const auto check = [&](const Json& made, const char* says) {
        CHECK_FALSE(made.find("ready_pipelines")->as_bool().value_or(true));
        const std::string pipelines = *made.find("pipelines")->as_string();
        CHECK_MESSAGE(pipelines.starts_with("not compiled"), pipelines);
        CHECK_MESSAGE(pipelines.contains("some seconds longer"), pipelines);
        CHECK_MESSAGE(pipelines.contains(says), pipelines);
        CHECK_FALSE(pipelines.contains('\n'));
        const fs::path app = *made.find("app")->as_string();
        CHECK(fs::exists(app / kResources / "game.json"));
        CHECK_FALSE(fs::exists(app / kResources / "pipelines"));
    };
#ifdef _WIN32
    const auto made = p.exported({}, true);
    REQUIRE_MESSAGE(made, why(made));
    check(*made, "for Windows this version cannot");
#else
    // A computer without Xcode.
    const auto bare = run({"/usr/bin/env", "DEVELOPER_DIR=/nonexistent", AETHER_EXE, "export", "--project", p.root.string(), "--out", p.out.string()});
    REQUIRE_MESSAGE(bare.second, bare.first);
    const auto answer = parse_json(bare.first);
    REQUIRE_MESSAGE(answer, bare.first);
    check(*answer, "metal-tt is not on this computer, which Xcode 26 or newer gets with `xcodebuild -downloadComponent MetalToolchain`");

    if (const auto can = shader::can_compile_pipelines(); !can) return skip(can.error().front().message);
    // The process that lists them dies, or gives up.
    const fs::path player = p.dir.path / "player";
    const auto with = [&](const char* does) {
        write(player, std::string("#!/bin/sh\n") + does + "\n");
        fs::permissions(player, fs::perms::owner_all);
        const auto made = nexus::export_game({.project = p.root, .out = p.out, .player = player, .licences = fs::path(AETHER_PLAYER).parent_path() / "LICENSES.txt"});
        REQUIRE_MESSAGE(made, why(made));
        return *made;
    };
    check(with("kill -KILL $$"), "the player could not list them: it ended without a word");
    check(with("echo no Metal device; exit 1"), "the player could not list them: no Metal device");
    check(with("echo applegpu_g16g"), "metal-tt failed: ");  // and wrote nothing
#endif
}

#ifdef AETHER_GPU_TEST
TEST_CASE("the application plays as the engine does, from its own files, and keeps saved games") {
    Project p;
    const auto ask = [](nexus::Engine& engine, const char* command, const std::string& args) {
        const Json reply = engine.handle(0, Json(Json::Object{{"id", 0}, {"cmd", command}, {"args", J(args)}}));
        REQUIRE_MESSAGE(reply.find("ok")->as_bool().value_or(false), write_json(reply));
        return *reply.find("result");
    };
    std::string expected, recording;
    {
        nexus::Engine engine({.project = p.root});
        ask(engine, "scene.load", R"({"path": "main.scene"})");
        ask(engine, "sim.input", R"({"actions": {"move": [0, 1]}, "ticks": 40})");
        ask(engine, "sim.step", R"({"ticks": 120})");
        expected = *ask(engine, "sim.hash", "{}").find("all")->as_string();
        recording = write_json(ask(engine, "sim.recording", "{}"));
    }
    write(p.dir.path / "recording.json", recording);
    const auto exported = p.exported({}, true);
    REQUIRE_MESSAGE(exported, why(exported));
    const fs::path app = app_of(exported);
    fs::rename(p.root, p.dir.path / "moved");
    const std::vector<std::size_t> displays = displays_for_windows();
    REQUIRE_FALSE(displays.empty());
    const std::string display = std::to_string(displays.front());
    // The game of an application, silent, with its files in `data` and its window where tests may have one.
    const auto play_in = [&](const fs::path& application, const fs::path& data, const std::vector<std::string>& more) {
        std::vector<std::string> words{(application / kProgram).string(), "--mute", "--data", data.string(), "--no-focus", "--display", display};
        words.insert(words.end(), more.begin(), more.end());
        return run(words);
    };
    const auto play = [&](const std::vector<std::string>& more) { return play_in(app, p.dir.path / "data", more); };
    const std::string recorded = (p.dir.path / "recording.json").string();
    const auto whole = play({"--ticks", "120", "--inputs", recorded});
    REQUIRE_MESSAGE(whole.second, whole.first);
    CHECK_MESSAGE(whole.first.contains(expected), whole.first);
    CHECK_FALSE(whole.first.contains("problem:"));
    // The window showed the loading picture before the world's.
    const std::string log = contents(p.dir.path / "data/game.log");
    const std::size_t loading = log.find("] loading picture "), first = log.find("] first picture ");
    REQUIRE_MESSAGE(loading != std::string::npos, log);
    REQUIRE_MESSAGE(first != std::string::npos, log);
    CHECK_MESSAGE(loading < first, log);
#ifndef _WIN32  // which has none to make ready
    // And compiled no pipeline: an export as it is by default has them ready for this Mac, from Apple's tool and nothing else.
    if (const auto can = shader::can_compile_pipelines(); can) {
        const std::string said = *exported->find("pipelines")->as_string();
        CHECK_MESSAGE(exported->find("ready_pipelines")->as_bool().value_or(false), said);
        CHECK_MESSAGE(said.starts_with("compiled for Macs with this one's type of GPU (applegpu_"), said);
        const std::size_t end = log.find(" pipelines were ready, 0 were missing");
        REQUIRE_MESSAGE(end != std::string::npos, log);
        const std::string ready = log.substr(log.find_last_not_of("0123456789", end - 1) + 1, end - log.find_last_not_of("0123456789", end - 1) - 1);
        CHECK_MESSAGE(std::strtol(ready.c_str(), nullptr, 10) > 0, log);
        CHECK_FALSE(log.contains("no pipelines are ready"));
    } else {
        skip(can.error().front().message);
    }
#endif
    // Half, saved, and the rest in another process.
    const auto half = play({"--ticks", "60", "--save", "half", "--inputs", recorded});
    REQUIRE_MESSAGE(half.second, half.first);
    CHECK(fs::exists(p.dir.path / "data/saves/half.save"));
    const auto rest = play({"--ticks", "60", "--load", "half"});
    REQUIRE_MESSAGE(rest.second, rest.first);
    CHECK_MESSAGE(rest.first.contains(expected), rest.first);

    // A script's game.load puts the game back when the tick is over: the same sim.hash as at the save.
    {
        Project q;
        write(q.root / "scripts/walk.ts", "export default script({ state: { n: 0 }, update() { this.entity.transform.position = [++this.state.n, 1, 0]; "
                                          "if (this.input.pressed(\"jump\")) aether.call(\"game.save\", { slot: \"one\" }); "
                                          "if (this.input.pressed(\"attack\")) aether.call(\"game.load\", { slot: \"one\" }) } })\n");
        write(q.dir.path / "menu.json", R"({"tick":8,"runs":[{"at":3,"ticks":1,"actions":{"jump":true}},{"at":8,"ticks":1,"actions":{"attack":true}}]})");
        const auto made = q.exported();
        REQUIRE_MESSAGE(made, why(made));
        const std::string game = *made->find("app")->as_string(), inputs = (q.dir.path / "menu.json").string();
        const auto hash = [](const std::string& printed) {
            const std::size_t at = printed.find("\"all\":");
            return at == std::string::npos ? std::string() : printed.substr(at, 24);
        };
        const auto saved = play_in(game, q.dir.path / "a", {"--inputs", inputs, "--ticks", "3"});
        const auto loaded = play_in(game, q.dir.path / "b", {"--inputs", inputs, "--ticks", "8"});
        REQUIRE_MESSAGE(saved.second, saved.first);
        REQUIRE_MESSAGE(loaded.second, loaded.first);
        CHECK_MESSAGE(loaded.first.contains("\"tick\":3"), loaded.first);
        CHECK_FALSE(loaded.first.contains("problem:"));
        CHECK(!hash(saved.first).empty());
        CHECK(hash(saved.first) == hash(loaded.first));
    }

    // A script's game.quit ends the program with 0, after the save of the same tick.
    {
        Project q;
        write(q.root / "scripts/walk.ts", "export default script({ state: { n: 0 }, update() { if (++this.state.n === 5) { "
                                          "aether.call(\"game.save\", { slot: \"last\" }); aether.call(\"game.quit\") } } })\n");
        const auto made = q.exported();
        REQUIRE_MESSAGE(made, why(made));
        const std::string game = *made->find("app")->as_string();
        const auto counted = play_in(game, q.dir.path / "counted", {"--ticks", "120"});
        REQUIRE_MESSAGE(counted.second, counted.first);
        CHECK_MESSAGE(counted.first.contains("\"tick\":5"), counted.first);
        CHECK(fs::exists(q.dir.path / "counted/saves/last.save"));
        // As a player starts it, with nothing that would end it but the game itself.
        const auto played = play_in(game, q.dir.path / "played", {});
        CHECK_MESSAGE(played.second, played.first);
        CHECK(fs::exists(q.dir.path / "played/saves/last.save"));
        // And where the system puts it, with the keyboard: on the main display.
        if (std::ranges::contains(displays, std::size_t{0})) {
            const auto alone = run({(fs::path(game) / kProgram).string(), "--mute", "--data", (q.dir.path / "alone").string()});
            CHECK_MESSAGE(alone.second, alone.first);
            CHECK(fs::exists(q.dir.path / "alone/saves/last.save"));
            MESSAGE("the game was started on display ", display, ", and once without --display, on the main one");
        } else {
            MESSAGE("the game was started on display ", display, " only. SKIPPED: a start without --display, which would open on the main one; AETHER_TEST_MAIN_DISPLAY=1 asks for it");
        }
    }

#ifndef _WIN32
    // Playing has changed nothing in the application: its signature still holds.
    const auto sealed = run({"/usr/bin/codesign", "--verify", "--strict", app.string()});
    CHECK_MESSAGE(sealed.second, sealed.first);
#endif

    fs::rename(p.dir.path / "moved", p.root);
    const std::vector<std::string> exporting{AETHER_EXE, "export", "--project", p.root.string(), "--out", p.out.string(), "--check", recorded, "--display", display};
    const auto checked = run(exporting);
    CHECK_MESSAGE(checked.second, checked.first);
    // A name that the export cannot see is found by playing.
    write(p.root / "scripts/walk.ts", "export default script({ update() { aether.call(\"audio.play\", { entity: \"/player\", clip: [\"so\", \"nds/x.wav\"].join(\"\") }) } })\n");
    const auto missed = run(exporting);
    CHECK_FALSE(missed.second);
    CHECK_MESSAGE(missed.first.contains("nds/x.wav"), missed.first);
    // A damaged game says so.
    fs::remove(app / kResources / "game.json");
    const auto damaged = play({"--ticks", "1"});
    CHECK_FALSE(damaged.second);
    CHECK_MESSAGE(damaged.first.contains("missing or damaged"), damaged.first);
}
#endif

#ifdef AETHER_GPU_TEST
TEST_CASE("an exported game without network.json opens no port, whatever its script calls") {
    constexpr std::uint16_t kPort = 47800;  // the default
    const auto listening = [] {
        const int socket = platform::connect_loopback(kPort, false);
        if (socket < 0) return false;
        platform::Waiting wait{.socket = socket, .write = true};
        const bool is = platform::wait_sockets({&wait, 1}, 100) && wait.ready && !platform::connect_failed(socket);
        platform::close_socket(socket);
        return is;
    };
    // The port belongs to the machine, and the full check runs the tests of two builds side by side: this case waits for its twin.
    const fs::path alone = fs::temp_directory_path() / "aether-test-port-47800.lock";
    platform::LockAttempt mine = platform::lock_file(alone);
    for (int i = 0; mine.held && i < 3000; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        mine = platform::lock_file(alone);
    }
    REQUIRE_MESSAGE(mine.lock >= 0, "another run of this test holds " << alone.string());
    const std::shared_ptr<void> held(nullptr, [&](void*) { platform::unlock(mine.lock); });
    REQUIRE_MESSAGE(!listening(), "something on this machine already listens at 47800");
    const std::vector<std::size_t> displays = displays_for_windows();
    REQUIRE_FALSE(displays.empty());
    const std::string display = std::to_string(displays.front());
    // With network.json the same game does listen: that shows that the test would see it.
    for (const bool asked : {false, true}) {
        Project p;
        write(p.root / "scripts/walk.ts", "export default script({\n  start() { net.host() },\n  update() {},\n})\n");
        if (asked) write(p.root / "network.json", R"({"enabled": true})");
        const auto made = p.exported();
        REQUIRE_MESSAGE(made, why(made));
        std::atomic<bool> over{false}, heard{false};
        std::thread watch([&] {
            while (!over) {
                if (listening()) heard = true;
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        });
        const auto played = run({(app_of(made) / kProgram).string(), "--mute", "--data", (p.dir.path / "data").string(), "--no-focus", "--display", display,
                                 "--ticks", "600"});
        over = true;
        watch.join();
        CAPTURE(played.first);
        CHECK_MESSAGE(heard.load() == asked, "heard " << heard.load() << ", asked " << asked << (listening() ? "; a stranger still listens at 47800" : ""));
        CHECK(played.first.contains("does not play over the network") == !asked);
    }
}
#endif

namespace {

constexpr std::string_view kNamesFiles = R"cpp(#include <aether/game.h>
#include <string>
AETHER_GAME(game) {
    static bool back = false;
    static int ticks = 0;
    game.on_restore([] { back = true; });
    game.on_tick([&](float) {
        if (++ticks == 150 && !back) {
            volatile int* nowhere = nullptr;
            *nowhere = 1;
        }
        if (ticks == 1) aether::log(std::string("read ") + std::string(game.text("data/words.txt").view()));
    });
}
)cpp";

}  // namespace

#ifndef _WIN32  // C++ games are untried there
TEST_CASE("an export stops at a file that only the C++ names, until game/build.json lists it") {
    Project p;
    TempDir user;
    write(p.root / "game/game.cpp", std::string(kNamesFiles) + "const char* kOther[] = {\"saves.json\", \"sounds/\", \"/Table/board\", \"v {}.json\"};\n");
    write(p.root / "data/words.txt", "hello");
    write(p.root / "sounds/a.wav", "x");
    const auto make = [&](const char* lists) {
        if (lists) write(p.root / "game/build.json", lists);
        return nexus::export_game({.project = p.root, .out = p.out, .ready_pipelines = false, .player = AETHER_PLAYER, .trust_code = true, .user_folder = user.path});
    };
    const auto first = make(nullptr);
    REQUIRE_FALSE(first);
    // One error for each name, and what to write about it beside it, whole.
    std::string said;
    for (const Error& e : first.error()) said += e.message + "\n" + e.hint + "\n";
    CHECK(first.error().size() == 3);
    CHECK_MESSAGE(said.contains("game/game.cpp:12: \"data/words.txt\" is a file of the project"), said);
    CHECK_MESSAGE(said.contains(R"("files": ["data/words.txt"])"), said);
    CHECK_MESSAGE(said.contains(R"("not_packed": ["data/words.txt"])"), said);
    CHECK_MESSAGE(said.contains("\"saves.json\" looks like a file, and the project has none"), said);
    CHECK_MESSAGE(said.contains("\"sounds/\" is a folder of the project"), said);
    CHECK_FALSE(said.contains("/Table"));
    CHECK_FALSE(said.contains("v {}"));
    CHECK_FALSE(fs::exists(p.out / kFolder));

    const auto missing = make(R"({"files": ["data/words.txt", "sounds", "gone.png"], "not_packed": ["saves.json"]})");
    CHECK_MESSAGE(why(missing).contains("\"gone.png\", and the project has no file of that name"), why(missing));
    const auto out = make(R"({"files": ["../private.txt"]})");
    CHECK_MESSAGE(why(out).contains("not a path inside the project"), why(out));
    const auto hidden = make(R"({"files": [".aether"]})");
    CHECK_FALSE(hidden);

    const auto made = make(R"({"files": ["data", "sounds"], "not_packed": ["saves.json"]})");
    REQUIRE_MESSAGE(made, why(made));
    const fs::path app = app_of(made), resources = app / kResources;
    CHECK(contents(resources / "game/data/words.txt") == "hello");
    CHECK(fs::exists(resources / "game/sounds/a.wav"));
    CHECK(contents(resources / "game.json").contains("game.dylib"));
    CHECK(fs::exists(app / "Contents/Frameworks/game.dylib"));
    CHECK_FALSE(fs::exists(resources / "game/game"));  // no sources
    // Signed as one thing, and nothing of this computer's folders in the library.
    CHECK(run({"/usr/bin/codesign", "--verify", "--deep", "--strict", app.string()}).second);
    CHECK_FALSE(contents(app / "Contents/Frameworks/game.dylib").contains("/Users/"));
    CHECK_FALSE(contents(app / "Contents/Frameworks/game.dylib").contains(p.root.string()));

#ifdef AETHER_GPU_TEST
    // The application runs the C++ without a compiler or a question, crashes once, and starts again where it was.
    const std::vector<std::size_t> displays = displays_for_windows();
    REQUIRE_FALSE(displays.empty());
    const fs::path data = p.dir.path / "data";
    ::setenv("AETHER_SNAPSHOT_SECONDS", "1", 1);
    const std::vector<std::string> words{(app / kProgram).string(), "--mute", "--no-focus", "--display", std::to_string(displays.front()),
                                         "--guard", "--data", data.string()};
    const Pipe in = make_pipe(), output = make_pipe();
    const long player = start(words, in.read, output.write, {.folder = fs::current_path().root_path(), .errors_too = true});
    for (int i = 0; i < 600 && !contents(data / "game.log").contains("It goes on"); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    std::this_thread::sleep_for(std::chrono::seconds(1));
    CHECK(std::system(("pkill -TERM -f 'data " + data.string() + "'").c_str()) == 0);
    close_file(in.write);
    wait_for(player);
    close_file(output.read);
    ::unsetenv("AETHER_SNAPSHOT_SECONDS");
    const std::string log = contents(data / "game.log");
    CHECK_MESSAGE(log.contains("read hello"), log);
    CHECK_MESSAGE(log.contains("It goes on"), log);
    CHECK(contents(data / ".aether/guard/report.json").contains("bad memory access"));
#endif
}

TEST_CASE("an exported game has the models that only its C++ names, asked for ahead or not") {
    Project p;
    TempDir user;
    write(p.root / "game/game.cpp", R"cpp(#include <aether/game.h>
AETHER_GAME(game) {
    game.fn("ahead", [&game](aether::Args) {
        const std::string_view models[] = {"models/gone.gltf", "models/oak.gltf"};
        aether::Text why[2];
        return game.prefetch(models, why) == 1 && !why[0].ok() && why[1].ok();
    });
    game.fn("oak", [&game](aether::Args) { return game.instantiate("models/oak.gltf").id != 0; });
    game.fn("elm", [&game](aether::Args) { return game.instantiate("models/elm.gltf").id != 0; });
    game.fn("gone", [&game](aether::Args) { return game.instantiate("models/gone.gltf").id != 0; });
}
)cpp");
    write(p.root / "game/build.json", R"({"files": ["models"], "not_packed": ["models/gone.gltf"]})");
    for (const char* tree : {"oak", "elm"})
        write(p.root / "models" / (std::string(tree) + ".gltf"),
              R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0,"name":"body"}],)"
              R"("meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}],"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]}],)"
              R"("bufferViews":[{"buffer":0,"byteLength":36}],"buffers":[{"byteLength":36,"uri":"data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAA"}]})");
    const auto made = nexus::export_game({.project = p.root, .out = p.out, .ready_pipelines = false, .player = AETHER_PLAYER, .trust_code = true, .user_folder = user.path});
    REQUIRE_MESSAGE(made, why(made));
    CHECK_FALSE(fs::exists(app_of(made) / kResources / "game/models/oak.gltf"));  // only its cooked form
    fs::rename(p.root, p.dir.path / "elsewhere");  // the game has to do without the project
    // The engine as the player links it is in a program of its own (game_test.cpp).
    const auto played = run({"/usr/bin/env", "AETHER_EXPORTED=" + (app_of(made) / kResources).string(), AETHER_GAME_TESTS, "--no-skip",
                             "--test-case=the C++ of an exported game places*"});
    CHECK_MESSAGE(played.second, played.first);
    CHECK_MESSAGE(played.first.contains("1 passed"), played.first);
}

#ifdef AETHER_GPU_TEST
TEST_CASE("an exported game: a restart that its C++ asks for through game.call waits until the code has returned") {
    Project p;
    TempDir user;
    write(p.root / "game/game.cpp", R"cpp(
#include <aether/game.h>
#include <memory>
AETHER_GAME(game) {
    static int registrations = 0;
    ++registrations;
    game.fn("ask", [held = std::make_shared<int>(7), &game](aether::Args) {
        const std::weak_ptr<int> watch = held;
        game.call("game.restart");
        aether::log(!watch.expired() && *held == 7 ? "still here after the restart was asked for" : "freed under the call");
    });
    game.on_tick([&game, ticks = 0](float) mutable {
        ++ticks;
        if (registrations == 1 && ticks == 5) game.call("game.call", R"({"name":"ask"})");
        if (registrations == 2 && ticks == 5) {
            aether::log("and it started again");
            game.call("game.quit");
        }
    });
}
)cpp");
    const auto made = nexus::export_game({.project = p.root, .out = p.out, .ready_pipelines = false, .player = AETHER_PLAYER, .trust_code = true, .user_folder = user.path});
    REQUIRE_MESSAGE(made, why(made));
    const std::vector<std::size_t> displays = displays_for_windows();
    REQUIRE_FALSE(displays.empty());
    const fs::path data = p.dir.path / "data";
    const auto played = run({(app_of(made) / kProgram).string(), "--mute", "--no-focus", "--display", std::to_string(displays.front()), "--data", data.string(),
                             "--ticks", "60"});
    REQUIRE_MESSAGE(played.second, played.first);
    const std::string log = contents(data / "game.log");
    CHECK_MESSAGE(log.contains("still here after the restart was asked for"), log);
    CHECK_MESSAGE(log.contains("and it started again"), log);
}
#endif
#endif
