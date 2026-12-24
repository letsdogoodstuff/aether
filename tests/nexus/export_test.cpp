// `aether export`: what goes into the application, what does not, and, on the GPU, that it plays as the engine does.
#include <sys/wait.h>

#include <fstream>
#include <sstream>

#include "aether/nexus/engine.h"
#include "aether/nexus/export.h"
#include "harness.h"
#include "process.h"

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
std::pair<std::string, bool> run(const std::string& command) {
    std::FILE* pipe = ::popen((command + " 2>&1").c_str(), "r");
    REQUIRE(pipe);
    std::string out;
    for (char buffer[4096]; std::fgets(buffer, sizeof buffer, pipe);) out += buffer;
    const int status = ::pclose(pipe);
    return {out, WIFEXITED(status) && WEXITSTATUS(status) == 0};
}

struct Project {
    TempDir dir;
    fs::path root = dir.path / "game", out = dir.path / "out";
    Project() { REQUIRE(run(AETHER_EXE " new '" + root.string() + "'").second); }
    Result<Json> exported(const std::string& title = {}) {
        return nexus::export_game({.project = root, .out = out, .title = title, .player = AETHER_PLAYER});
    }
};

std::string why(const Result<Json>& result) { return result ? std::string() : result.error().front().message; }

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
    fs::create_symlink(p.dir.path / "private.wav", p.root / "sounds/step_3.wav");
    const auto first = p.exported();
    REQUIRE_MESSAGE(first, why(first));
    const fs::path app = *first->find("app")->as_string(), resources = app / "Contents/Resources";
    CHECK(fs::exists(app / "Contents/MacOS/game"));
    CHECK(fs::exists(app / "Contents/Info.plist"));
    CHECK(fs::exists(resources / "scripts.json"));
    CHECK(fs::exists(resources / "cooked/index.json"));
    CHECK(fs::exists(resources / "game/sounds/step_1.wav"));
    CHECK(fs::exists(resources / "game/sounds/step_2.wav"));
    CHECK(fs::exists(resources / "game/voice/hello.wav"));
    CHECK_FALSE(fs::exists(resources / "game/unused.wav"));
    CHECK_FALSE(fs::exists(resources / "game/sounds/step_3.wav"));
    for (const auto& entry : fs::recursive_directory_iterator(app)) CHECK(entry.path().extension() != ".ts");
    const std::string licences = contents(resources / "LICENSES.txt");
    for (const char* part : {"The FreeType Project", "Jolt Physics", "quickjs-ng", "SDL", "HarfBuzz"}) CHECK_MESSAGE(licences.contains(part), part);
    CHECK_FALSE(contents(app / "Contents/MacOS/game").contains("/Users/"));

    // The folder of saved games is named by the id, which stays when the title changes.
    CHECK(contents(p.root / "export.json").contains("\"local.game\""));
    const auto renamed = p.exported("Another Name");
    REQUIRE_MESSAGE(renamed, why(renamed));
    CHECK(contents(fs::path(*renamed->find("app")->as_string()) / "Contents/Resources/game.json").contains("\"local.game\""));
}

TEST_CASE("an export refuses what would not work") {
    Project p;
    write(p.out / "game.app/mine.txt", "not an export");
    CHECK(why(p.exported()).contains("not an exported game"));
    CHECK(fs::exists(p.out / "game.app/mine.txt"));
    fs::remove_all(p.out);
    write(p.root / "export.json", R"({"include": ["nothing/*.wav"]})");
    CHECK(why(p.exported()).contains("names nothing"));
    fs::remove(p.root / "export.json");
    write(p.root / "scripts/walk.ts", "export default script({ update() { aether.call(\"assets.import\", {}) } })\n");
    const auto refused = p.exported();
    REQUIRE_FALSE(refused);
    CHECK(why(refused).contains("scripts/walk.ts:1:"));
    CHECK_FALSE(fs::exists(p.out / "game.app"));
    CHECK_FALSE(fs::exists(p.root / "export.json"));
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
    const auto exported = p.exported();
    REQUIRE_MESSAGE(exported, why(exported));
    const std::string app = *exported->find("app")->as_string();
    fs::rename(p.root, p.dir.path / "moved");
    const auto play = [&](const std::string& more) {
        return run("cd / && '" + app + "/Contents/MacOS/game' --mute --data '" + (p.dir.path / "data").string() + "' " + more);
    };
    const auto whole = play("--ticks 120 --inputs '" + (p.dir.path / "recording.json").string() + "'");
    REQUIRE_MESSAGE(whole.second, whole.first);
    CHECK_MESSAGE(whole.first.contains(expected), whole.first);
    CHECK_FALSE(whole.first.contains("problem:"));
    // Half, saved, and the rest in another process.
    const auto half = play("--ticks 60 --save half --inputs '" + (p.dir.path / "recording.json").string() + "'");
    REQUIRE_MESSAGE(half.second, half.first);
    CHECK(fs::exists(p.dir.path / "data/saves/half.save"));
    const auto rest = play("--ticks 60 --load half");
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
        const std::string game = "cd / && '" + *made->find("app")->as_string() + "/Contents/MacOS/game' --mute --no-focus --display 1 --data '";
        const std::string inputs = "' --inputs '" + (q.dir.path / "menu.json").string() + "' --ticks ";
        const auto hash = [](const std::string& printed) {
            const std::size_t at = printed.find("\"all\":");
            return at == std::string::npos ? std::string() : printed.substr(at, 24);
        };
        const auto saved = run(game + (q.dir.path / "a").string() + inputs + "3");
        const auto loaded = run(game + (q.dir.path / "b").string() + inputs + "8");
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
        const std::string game = "cd / && '" + *made->find("app")->as_string() + "/Contents/MacOS/game' --mute --data '";
        const auto counted = run(game + (q.dir.path / "counted").string() + "' --ticks 120");
        REQUIRE_MESSAGE(counted.second, counted.first);
        CHECK_MESSAGE(counted.first.contains("\"tick\":5"), counted.first);
        CHECK(fs::exists(q.dir.path / "counted/saves/last.save"));
        // As a player starts it, with nothing that would end it but the game itself.
        const auto played = run(game + (q.dir.path / "played").string() + "' --no-focus --display 1");
        CHECK_MESSAGE(played.second, played.first);
        CHECK(fs::exists(q.dir.path / "played/saves/last.save"));
    }

    // Playing has changed nothing in the application: its signature still holds.
    const auto sealed = run("/usr/bin/codesign --verify --strict '" + app + "'");
    CHECK_MESSAGE(sealed.second, sealed.first);

    fs::rename(p.dir.path / "moved", p.root);
    const auto exporting = AETHER_EXE " export --project '" + p.root.string() + "' --out '" + p.out.string() + "' --check '" + (p.dir.path / "recording.json").string() + "'";
    const auto checked = run(exporting);
    CHECK_MESSAGE(checked.second, checked.first);
    // A name that the export cannot see is found by playing.
    write(p.root / "scripts/walk.ts", "export default script({ update() { aether.call(\"audio.play\", { entity: \"/player\", clip: [\"so\", \"nds/x.wav\"].join(\"\") }) } })\n");
    const auto missed = run(exporting);
    CHECK_FALSE(missed.second);
    CHECK_MESSAGE(missed.first.contains("nds/x.wav"), missed.first);
    // A damaged game says so.
    fs::remove(fs::path(app) / "Contents/Resources/game.json");
    const auto damaged = play("--ticks 1");
    CHECK_FALSE(damaged.second);
    CHECK_MESSAGE(damaged.first.contains("missing or damaged"), damaged.first);
}
#endif
