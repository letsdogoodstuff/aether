// The engine as a shipped game links it: which commands it has.
#include <fstream>
#include <regex>
#include <sstream>

#include "aether/nexus/registry.h"
#include "support.h"

using namespace aether;

TEST_CASE("a game registers the commands marked for games and no others") {
    std::vector<std::string> names;
    for (const nexus::CommandSpec& spec : nexus::builtin_registry().all()) {
        CHECK(spec.game);
        names.push_back(spec.name);
    }
    std::ranges::sort(names);
    // Adding to this list gives every exported game, and so its scripts' authors, that command.
    std::vector<std::string> expected{
        "animator.play", "assets.instantiate", "audio.play", "audio.stop", "audio.volume",
        "author.area", "author.file", "author.load", "author.send", "author.status", "author.unload", "document.list", "document.read", "document.remove", "document.write", "entity.create", "entity.destroy", "entity.duplicate", "entity.patch",
        "entity.remove", "entity.reparent", "entity.set", "game.assets", "game.call", "game.carried", "game.cursor", "game.forget", "game.load", "game.load_level", "game.pause", "game.pick", "game.picked", "game.quit", "game.read", "game.restart", "game.save", "game.saves",
        "mesh.list", "mesh.remove", "mesh.set", "nav.go", "nav.path", "nav.state", "nav.stop", "net.addresses", "net.code", "net.drop", "net.host", "net.join", "net.leave", "net.new_code", "net.peers", "net.send", "render.settings", "scene.apply", "scene.load", "scene.query",
        "sim.animation", "sim.contacts", "sim.hash", "sim.impulse", "sim.input", "sim.motion", "sim.move", "sim.place",
        "sim.play", "sim.raycast", "sim.sees", "sim.step", "sim.velocity", "terrain.add", "terrain.query", "terrain.remove", "terrain.status", "ui.drag", "ui.focus", "ui.press", "ui.scroll", "ui.type"};
    if (!AETHER_DRAWS) std::erase(expected, "render.settings");
    CHECK(names == expected);
}

TEST_CASE("every command that a script's types offer is in a game") {
    std::ifstream in(AETHER_DOCS "/scripting/aether.d.ts");
    std::stringstream text;
    text << in.rdbuf();
    const std::string types = text.str();
    const std::size_t from = types.find("interface Commands {"), to = types.find("\n}", from);
    REQUIRE(from != std::string::npos);
    const std::string commands = types.substr(from, to - from);
    const std::regex name("\n  \"([a-z_.]+)\": ");
    std::size_t found = 0;
    for (std::sregex_iterator it(commands.begin(), commands.end(), name), end; it != end; ++it, ++found)
        if (AETHER_DRAWS || (*it)[1] != "render.settings") CHECK_MESSAGE(nexus::builtin_registry().find((*it)[1].str()), (*it)[1].str());
    CHECK(found > 20);
}
