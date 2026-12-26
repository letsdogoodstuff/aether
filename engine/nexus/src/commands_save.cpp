// Saved games: a picture of the running world between two ticks, as a file, and back. Each system writes its own part
// (save_scripts and the like); here are the scene against the file, the file itself and the commands.
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <format>
#include <map>
#include <set>

#include "aether/animation/player.h"
#include "aether/core/json.h"
#include "aether/platform/files.h"
#include "aether/scene/serialize.h"
#include "input_system.h"
#include "internal.h"
#include "net_system.h"

namespace aether::nexus {
namespace {

namespace fs = std::filesystem;

constexpr std::uint64_t kFormat = 1;
// What Jolt's own record can be read by: its source and the machine. Another one gets positions and velocities only.
constexpr std::string_view kExactBuild = "jolt-cf16769bb0ed arm64 1";
constexpr JsonLimits kLimits{.max_bytes = std::size_t{256} << 20, .max_depth = 24, .max_values = 40'000'000};
constexpr std::string_view kMagic = "aether.save";

std::uint64_t digest(std::string_view bytes) {
    std::uint64_t out = 14695981039346656037ull;
    for (const char c : bytes) out = (out ^ static_cast<unsigned char>(c)) * 1099511628211ull;
    return out;
}
std::string hex(std::uint64_t value) { return std::format("{:016x}", value); }

constexpr std::string_view kDigits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
constexpr std::uint8_t kNoDigit = 255;
constexpr std::array<std::uint8_t, 256> kValueOf = [] {
    std::array<std::uint8_t, 256> out{};
    out.fill(kNoDigit);
    for (std::size_t i = 0; i < kDigits.size(); ++i) out[static_cast<unsigned char>(kDigits[i])] = static_cast<std::uint8_t>(i);
    return out;
}();

// Where saved games are: in the project while it is developed. An exported game will answer with the system's folder for
// its user data, here and nowhere else.
fs::path save_directory(const Engine::Impl& engine) { return data_directory(engine.options) / "saves"; }

Result<fs::path> file_of(const Engine::Impl& engine, std::string_view slot) {
    const auto plain = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-'; };
    if (slot.empty() || slot.size() > 64 || !std::ranges::all_of(slot, plain))
        return fail(ErrorCode::invalid_value, "a slot is 1 to 64 of letters, digits, _ and -", "slot");
    // Not through a link to somewhere else.
    auto inside = platform::resolve_within(data_directory(engine.options), fs::path("saves") / (std::string(slot) + ".save"));
    if (!inside) return fail(std::move(inside.error()));
    return save_directory(engine) / (std::string(slot) + ".save");
}

std::string game_version(const Engine::Impl& engine) {
    const auto text = platform::read_file(engine.options.project / "project.json", 1 << 20);
    if (!text) return {};
    const auto parsed = parse_json(*text);
    const Json* v = parsed ? parsed->find("game_version") : nullptr;
    return v && v->as_string() ? *v->as_string() : std::string();
}


// ---- input and animation, which have no file of their own for this

// A number of a save as the engine can hold and go on computing with.
bool sound(const Json& value) {
    const auto n = value.as_number();
    return n && std::abs(*n) <= 1e9;
}

Json frame_of(const input::Frame& frame) {
    Json out = Json::make_array();
    for (const auto& [name, v] : frame) out.push(Json(Json::Array{name, v.x, v.y, v.held}));
    return out;
}
std::optional<input::Frame> frame_from(const Json* json) {
    if (!json || !json->as_array()) return std::nullopt;
    input::Frame out;
    for (const Json& one : *json->as_array()) {
        const Json::Array* a = one.as_array();
        if (!a || a->size() != 4 || !(*a)[0].as_string() || !sound((*a)[1]) || !sound((*a)[2]) || !(*a)[3].as_bool()) return std::nullopt;
        out[*(*a)[0].as_string()] = {static_cast<float>(*(*a)[1].as_number()), static_cast<float>(*(*a)[2].as_number()), *(*a)[3].as_bool()};
    }
    return out;
}

// A pointer, or null while there is none.
Json pointer_of(const std::optional<input::Pointer>& p) {
    if (!p) return Json();
    Json out(Json::Array{p->x, p->y, p->aspect, p->wheel, std::uint64_t{p->buttons}});
    if (p->height != 1080) out.push(p->height);
    return out;
}
std::optional<input::Pointer> pointer_from(const Json* json) {
    const Json::Array* a = json ? json->as_array() : nullptr;
    if (!a || a->size() < 5 || a->size() > 6 || !std::ranges::all_of(*a, sound)) return std::nullopt;
    const auto at = [&](std::size_t i) { return static_cast<float>(*(*a)[i].as_number()); };
    return input::Pointer{at(0), at(1), at(2), at(3), static_cast<std::uint8_t>((*a)[4].as_uint().value_or(0) & 7), a->size() > 5 ? at(5) : 1080.0f};
}

Json animation_of(Engine::Impl& engine) {
    Json out = Json::make_array();
    for (const animation::Player::Kept& k : engine.poses(true).kept()) {
        Json layers = Json::make_array();
        for (const animation::Playing& p : k.layers) layers.push(Json(Json::Array{p.clip, p.seconds, p.speed, p.loop, p.blend_time, p.since}));
        const Json seen = scene::record_to_json({k.entity, {}, {k.seen}});
        Json one(Json::Object{{"seen", seen}, {"layers", std::move(layers)}});
        // Only figures with something in a slot write more than before.
        if (std::ranges::any_of(k.slots, [](const auto& s) { return !s.empty(); })) {
            Json slots = Json::make_array();
            for (const std::vector<animation::Playing>& stack : k.slots) {
                Json list = Json::make_array();
                for (const animation::Playing& p : stack)
                    list.push(Json(Json::Array{p.clip, p.seconds, p.speed, p.loop, p.blend_time, p.since, p.share, p.blend_out, p.from, p.additive, p.reference, p.reference_time}));
                slots.push(std::move(list));
            }
            one.set("slots", std::move(slots));
        }
        out.push(std::move(one));
    }
    return out;
}

// Records as scene files write them, read by the loader of scene files, which checks all of it.
Result<World> world_of(const Json& like, Json::Array records, std::uint64_t next_id) {
    Json scene = like;
    scene.set("next_id", to_string(EntityId{next_id}));
    scene.set("entities", std::move(records));
    return scene::load_scene(write_json(scene));
}

Result<void> load_animation(Engine::Impl& engine, const Json& saved, const Json& like, std::uint64_t next_id) {
    const auto unfit = [] { return fail(ErrorCode::invalid_value, "the saved animation is not as written", "animation"); };
    if (!saved.as_array()) return unfit();
    Json::Array records;
    for (const Json& one : *saved.as_array()) {
        const Json* seen = one.find("seen");
        if (!seen || !seen->find("id")) return unfit();
        Json record = *seen;
        records.push_back(std::move(record));
    }
    auto seen = world_of(like, std::move(records), next_id);
    if (!seen) return fail(std::move(seen.error()));
    std::vector<animation::Player::Kept> kept;
    for (const Json& one : *saved.as_array()) {
        const Json* id = one.find("seen")->find("id");
        const auto entity = id->as_string() ? seen->resolve(*id->as_string()) : Result<EntityId>(fail(ErrorCode::not_found, ""));
        const Json* layers = one.find("layers");
        if (!entity || !seen->get<scene::Animator>(*entity) || !layers || !layers->as_array()) return unfit();
        animation::Player::Kept k{.entity = *entity, .seen = *seen->get<scene::Animator>(*entity), .layers = {}, .slots = {}};
        if (const Json* slots = one.find("slots")) {
            if (!slots->as_array() || slots->as_array()->size() != k.slots.size()) return unfit();
            for (std::size_t i = 0; i < k.slots.size(); ++i) {
                const Json::Array* stack = (*slots->as_array())[i].as_array();
                if (!stack || stack->size() > 16) return unfit();
                for (const Json& entry : *stack) {
                    const Json::Array* a = entry.as_array();
                    if (!a || a->size() != 12 || !(*a)[0].as_string() || !sound((*a)[1]) || !sound((*a)[2]) || !(*a)[3].as_bool() || !sound((*a)[4]) ||
                        !sound((*a)[5]) || !sound((*a)[6]) || !sound((*a)[7]) || !(*a)[8].as_string() || !(*a)[9].as_bool() || !(*a)[10].as_string() || !sound((*a)[11]))
                        return unfit();
                    const auto f = [&](std::size_t n) { return static_cast<float>(*(*a)[n].as_number()); };
                    k.slots[i].push_back({.clip = *(*a)[0].as_string(), .seconds = *(*a)[1].as_number(), .speed = f(2), .loop = *(*a)[3].as_bool(), .blend_time = f(4),
                                          .since = *(*a)[5].as_number(), .share = f(6), .blend_out = f(7), .from = *(*a)[8].as_string(), .reference = *(*a)[10].as_string(),
                                          .reference_time = f(11), .additive = *(*a)[9].as_bool()});
                }
            }
        }
        for (const Json& layer : *layers->as_array()) {
            const Json::Array* a = layer.as_array();
            if (!a || a->size() != 6 || !(*a)[0].as_string() || !sound((*a)[1]) || !sound((*a)[2]) || !(*a)[3].as_bool() || !sound((*a)[4]) ||
                !sound((*a)[5]))
                return unfit();
            k.layers.push_back({.clip = *(*a)[0].as_string(), .seconds = *(*a)[1].as_number(), .speed = static_cast<float>(*(*a)[2].as_number()),
                                .loop = *(*a)[3].as_bool(), .blend_time = static_cast<float>(*(*a)[4].as_number()), .since = *(*a)[5].as_number()});
        }
        kept.push_back(std::move(k));
    }
    engine.poses(true).restore(std::move(kept));
    engine.poses(true).look(*engine.sim.world);
    return {};
}

// ---- the scene against the file

std::set<std::string> components_of(const Json& record) {
    std::set<std::string> out;
    if (const Json* all = record.find("components"); all && all->as_object())
        for (const auto& [name, value] : *all->as_object())
            if (name != "Name" && name != "Transform") out.insert(name);
    return out;
}
std::string name_of(const Json& record) {
    const Json* all = record.find("components");
    const Json* name = all ? all->find("Name") : nullptr;
    const Json* value = name ? name->find("value") : nullptr;
    return value && value->as_string() ? *value->as_string() : std::string();
}
// What the save saw of an entity of the file, to know it again.
Json was_of(const Json& record) {
    Json components = Json::make_array();
    for (const std::string& c : components_of(record)) components.push(c);
    return Json(Json::Object{{"name", name_of(record)}, {"components", std::move(components)}});
}
// Another kind of thing: another name, and not one of its parts in common.
bool another_kind(const Json& was, const Json& now) {
    const Json* name = was.find("name");
    if (name && name->as_string() && *name->as_string() == name_of(now)) return false;
    const std::set<std::string> have = components_of(now);
    if (const Json* c = was.find("components"); c && c->as_array())
        for (const Json& one : *c->as_array())
            if (one.as_string() && have.contains(*one.as_string())) return false;
    return true;
}

std::uint64_t id_of(const Json& record) {
    const Json* id = record.find("id");
    if (!id || !id->as_string()) return 0;
    std::string_view text = *id->as_string();
    if (!text.starts_with("e_")) return 0;
    text.remove_prefix(2);
    std::uint64_t out = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), out, 16);
    return error == std::errc{} && end == text.data() + text.size() ? out : 0;
}

struct File {
    std::string text;  // as save_scene wrote it, with every field
    Json scene;        // the same, read
    std::map<std::uint64_t, Json> records;
};
// Of the entities, which start on the text's second line. The first holds next_id, which is nobody's state: it tells which IDs were given
// out before, by an earlier run too, and is far higher after an engine that was killed.
// With every field: an entity comes back as it was under an engine with other defaults too, and the hash tells when those have changed the scene.
std::string fingerprint(std::string_view scene) { return hex(digest(scene.substr(std::min(scene.find('\n'), scene.size())))); }
Result<File> scene_file(const scene::Snapshot& world, std::uint64_t next_id) {
    auto text = scene::save_scene(world, next_id, scene::kSceneLimits, scene::Fields::all);
    if (!text) return fail(std::move(text.error()));
    auto parsed = parse_json(*text, scene::kSceneLimits);
    if (!parsed) return fail(std::move(parsed.error()));
    File out{.text = std::move(*text), .scene = std::move(*parsed), .records = {}};
    if (const Json* all = out.scene.find("entities"); all && all->as_array())
        for (const Json& r : *all->as_array()) out.records.emplace(id_of(r), r);
    return out;
}
Result<File> scene_file(const World& world) { return scene_file(world.snapshot(), world.next_id()); }

// ---- the picture

// The picture is made in two steps. take_picture copies what only the game's thread may read; finish_picture turns the copies into
// what is written, on any thread. A snapshot does the second on the thread that writes it: it is by far the longer one.
struct Taken {
    scene::Snapshot authored, running;
    std::uint64_t authored_next = 0, running_next = 0;
    Json game_version, scripts, driven, animation, input, navigation, audio, terrain, cooking, authors, carried;
    std::uint64_t tick = 0, still = 0;
    std::function<Json()> bodies;      // writes the bodies out from their copy
    std::string exact;                 // Jolt's record
    std::optional<std::string> level;  // the scene the run is in, if not the authored one
};

// `holds`: whether it can be put back; it is still good to compare with.
Result<Taken> take_picture(Engine::Impl& engine, Result<void>* holds, bool snapshot) {
    if (!engine.sim.world) return fail(ErrorCode::invalid_value, "the simulation is stopped; there is nothing to save");
    Taken out;
    const World& base = engine.sim.base(engine.authored);
    out.authored = base.snapshot();
    out.authored_next = base.next_id();
    out.running = engine.sim.world->snapshot();
    out.running_next = std::max(engine.sim.world->next_id(), engine.authored.next_id());

    out.driven = Json::make_array();
    forget_dead(engine.sim);  // a command may have destroyed one since the last tick
    for (const auto& [id, type] : engine.sim.driven) out.driven.push(Json(Json::Array{id.value, static_cast<std::uint64_t>(type)}));

    auto scripts = save_scripts(engine);
    if (!scripts) return fail(std::move(scripts.error()));
    out.scripts = std::move(*scripts);
    out.bodies = save_physics(engine, out.exact, holds);
    out.game_version = Json(game_version(engine));
    out.tick = engine.sim.tick;
    out.still = engine.sim.still;
    out.animation = animation_of(engine);
    out.input = Json(Json::Object{{"previous", frame_of(engine.input->previous())}, {"current", frame_of(engine.input->current())},
                                  {"pointer_before", pointer_of(engine.input->pointer_before())}, {"pointer", pointer_of(engine.input->pointer())},
                                  {"cursor_free", engine.input->cursor_free()}});
    out.navigation = save_navigation(engine);
    out.audio = save_audio(engine);
    out.terrain = save_terrain(engine);
    out.cooking = save_cooking(engine);
    out.authors = save_authors(engine, snapshot);
    if (engine.sim.level) out.level = engine.sim.level_path, out.carried = engine.sim.carried;
    return out;
}

Result<Json> finish_picture(Taken taken) {
    // next_id is only in the first line, which the fingerprint leaves out and nothing else reads.
    auto authored = scene_file(taken.authored, taken.authored_next);
    if (!authored) return fail(std::move(authored.error()));
    auto running = scene_file(taken.running, taken.running_next);
    if (!running) return fail(std::move(running.error()));

    Json changed = Json::make_array(), destroyed = Json::make_array();
    for (const auto& [id, record] : running->records) {
        const auto before = authored->records.find(id);
        if (before != authored->records.end() && before->second == record) continue;
        changed.push(Json(Json::Object{{"was", before == authored->records.end() ? Json() : was_of(before->second)}, {"is", record}}));
    }
    for (const auto& [id, record] : authored->records)
        if (!running->records.contains(id)) destroyed.push(Json(Json::Object{{"id", id}, {"was", was_of(record)}}));
    Json out(Json::Object{
        {"game_version", std::move(taken.game_version)},
        {"scene_hash", fingerprint(authored->text)},
        {"tick", taken.tick},
        {"still", taken.still},  // ticks of them in which the game was paused
        {"next_id", taken.running_next},
        {"changed", std::move(changed)},
        {"destroyed", std::move(destroyed)},
        {"driven", std::move(taken.driven)},
        {"scripts", std::move(taken.scripts)},
        {"physics", Json(Json::Object{{"build", std::string(kExactBuild)}, {"bodies", taken.bodies()}, {"exact", base64_of(taken.exact)}})},
        {"animation", std::move(taken.animation)},
        {"input", std::move(taken.input)},
        {"navigation", std::move(taken.navigation)},
        {"audio", std::move(taken.audio)},
        {"not_saved", Json::make_array()},  // what was at work and could not be: nothing, as things are
    });
    if (!taken.terrain.is_null()) out.set("terrain", std::move(taken.terrain));
    if (!taken.cooking.is_null()) out.set("cooking", std::move(taken.cooking));
    if (!taken.authors.is_null()) out.set("authors", std::move(taken.authors));
    // A save without these is of the authored scene.
    if (taken.level) out.set("level", std::move(*taken.level)).set("carried", std::move(taken.carried));
    return out;
}

Result<Json> picture(Engine::Impl& engine, Result<void>* holds = nullptr) {
    auto taken = take_picture(engine, holds, false);
    if (!taken) return fail(std::move(taken.error()));
    return finish_picture(std::move(*taken));
}

// A scene of the project, for a run to be in.
constexpr std::size_t kMostCarried = 64 * 1024;
Result<std::pair<std::string, World>> read_level(const Engine::Impl& engine, std::string path) {
    if (!fs::path(path).has_extension()) path += ".scene";
    const auto inside = platform::resolve_within(engine.options.project, path);
    if (!inside) return fail(inside.error());
    const auto text = platform::read_file(*inside, scene::kSceneLimits.max_bytes);
    if (!text) return fail(ErrorCode::not_found, "there is no scene " + path + " in the project", "path");
    auto world = scene::load_scene(*text);
    if (!world) return fail(std::move(world.error()));
    if (world->size() > engine.options.max_entities) return fail(ErrorCode::limit_exceeded, path + " has too many entities", "path");
    return std::pair(std::move(path), std::move(*world));
}

// What the picture itself does not hold of the made meshes. Of a run that is only put back in its place: all of it. Of a saved one: the
// triangles that its colliders use, and of those that could not be had, why.
struct Made {
    MadeMeshes meshes;
    MadeShapes solids;
    std::map<std::string, std::string> broken;
};

// The running world as the picture has it. On failure the run is left half made: the caller puts another in its place.
Result<std::vector<std::string>> put(Engine::Impl& engine, const Json& saved, Made made) {
    const auto unfit = [](const std::string& why) { return fail(ErrorCode::invalid_value, "the saved game is not as written: " + why); };
    std::vector<std::string> warnings;
    const Json *scene_hash = saved.find("scene_hash"), *tick = saved.find("tick"), *next = saved.find("next_id"), *changed = saved.find("changed"),
               *destroyed = saved.find("destroyed"), *driven = saved.find("driven"), *scripts = saved.find("scripts"), *physics = saved.find("physics"),
               *animation = saved.find("animation"), *input = saved.find("input");
    if (!scene_hash || !scene_hash->as_string() || !tick || !tick->as_uint() || !next || !next->as_uint() || !changed || !changed->as_array() ||
        !destroyed || !destroyed->as_array() || !driven || !driven->as_array() || !scripts || !physics || !animation || !input)
        return unfit("a part is missing");
    // Ticks and ids are counted up from here: room is left above them.
    constexpr std::uint64_t kMostCount = std::uint64_t{1} << 53;
    if (*tick->as_uint() > kMostCount || *next->as_uint() > kMostCount) return unfit("a count is beyond all runs");
    std::optional<std::pair<std::string, World>> level;
    Json carried;
    if (const Json* path = saved.find("level")) {
        if (!path->as_string()) return unfit("the level");
        auto read = read_level(engine, *path->as_string());
        if (!read) return fail(std::move(read.error()));
        level = std::move(*read);
        if (const Json* value = saved.find("carried"); value && write_json(*value).size() <= kMostCarried) carried = *value;
    }
    const World& base = level ? level->second : engine.authored;
    auto file = scene_file(base);
    if (!file) return fail(std::move(file.error()));
    const bool same_scene = fingerprint(file->text) == *scene_hash->as_string();
    if (!same_scene) warnings.push_back("the scene has changed since the save: applied by entity id");

    std::map<std::uint64_t, Json> records = file->records;
    std::set<std::uint64_t> written, gone;
    for (const Json& one : *destroyed->as_array()) {
        const Json *id = one.find("id"), *was = one.find("was");
        if (!id || !id->as_uint() || !was) return unfit("a destroyed entity");
        const auto it = records.find(*id->as_uint());
        if (it == records.end()) continue;
        if (!same_scene && another_kind(*was, it->second)) {
            warnings.push_back(to_string(EntityId{it->first}) + " is another kind of thing now: not destroyed");
            continue;
        }
        gone.insert(it->first);
        records.erase(it);
    }
    for (const Json& one : *changed->as_array()) {
        const Json *was = one.find("was"), *is = one.find("is");
        if (!was || !is || id_of(*is) == 0) return unfit("a changed entity");
        const std::uint64_t id = id_of(*is);
        const auto it = records.find(id);
        std::string why;
        if (was->is_null()) {
            if (it != records.end()) why = "has an entity of the scene in its place";
        } else if (it == records.end()) {
            why = "is not in the scene any more";
        } else if (!same_scene && another_kind(*was, it->second)) {
            why = "is another kind of thing now";
        }
        if (!why.empty()) {
            warnings.push_back(to_string(EntityId{id}) + " " + why + ": skipped");
            continue;
        }
        records[id] = *is;
        written.insert(id);
    }
    // What hangs under something that is gone goes with it.
    const auto parent_of = [](const Json& record) {
        const Json* parent = record.find("parent");
        if (!parent) return std::uint64_t{0};
        Json as_id = Json::make_object();
        as_id.set("id", *parent);
        return id_of(as_id);
    };
    for (bool again = true; again;) {
        again = false;
        for (auto it = records.begin(); it != records.end();) {
            const std::uint64_t parent = parent_of(it->second);
            if (parent == 0 || records.contains(parent)) {
                ++it;
                continue;
            }
            if (!same_scene) warnings.push_back(to_string(EntityId{it->first}) + " has lost its parent: left out");
            gone.insert(it->first);
            written.erase(it->first);
            it = records.erase(it);
            again = true;
        }
    }
    const std::uint64_t next_id = std::max(*next->as_uint(), base.next_id());
    Json::Array all;
    all.reserve(records.size());
    for (auto& [id, record] : records) all.push_back(std::move(record));
    auto built = world_of(file->scene, std::move(all), next_id);
    if (!built) return fail(std::move(built.error()));

    // A save of another scene than the run is in brings a new level, see render_state. A quick load keeps its light.
    const bool another_scene = (engine.sim.level ? engine.sim.level_path : engine.scene_path) != (level ? level->first : engine.scene_path);
    engine.keeping_table = true;
    fork_running(engine);
    engine.keeping_table = false;
    if (!made.meshes.empty()) ++engine.meshes_version;
    engine.sim.meshes = std::move(made.meshes);
    engine.sim.solids = std::move(made.solids);
    if (level) {
        engine.sim.level_path = level->first;
        engine.sim.level = std::move(level->second);
        engine.sim.carried = std::move(carried);
        engine.sim.world = engine.sim.level->fork();
    }
    engine.sim.world->reserve_ids(next_id);
    std::vector<EntityRecord> upserts;
    std::vector<EntityId> removals;
    for (const std::uint64_t id : written)
        if (auto record = built->record(EntityId{id})) upserts.push_back(std::move(*record));
    for (const std::uint64_t id : gone)
        if (engine.sim.world->alive(EntityId{id})) removals.push_back(EntityId{id});
    if (auto applied = engine.sim.world->apply(upserts, removals); !applied) return fail(std::move(applied.error()));
    engine.sim.tick = *tick->as_uint();
    if (const Json* still = saved.find("still")) engine.sim.still = std::min(still->as_uint().value_or(0), engine.sim.tick);
    want_assets(engine);  // what follows is made of them
    if (another_scene) ++engine.levels;
    for (const Json& one : *driven->as_array()) {
        const Json::Array* a = one.as_array();
        if (!a || a->size() != 2 || !(*a)[0].as_uint() || !(*a)[1].as_uint() || *(*a)[1].as_uint() >= scene::kComponentTypeCount) return unfit("what is driven");
        engine.sim.driven.emplace(EntityId{*(*a)[0].as_uint()}, static_cast<ComponentType>(*(*a)[1].as_uint()));
    }
    forget_dead(engine.sim);  // a save of an earlier version carries the dead ones too

    const auto previous = frame_from(input->find("previous")), current = frame_from(input->find("current"));
    if (!previous || !current) return unfit("input");
    engine.input->restore(*previous, *current);
    engine.input->restore_pointer(pointer_from(input->find("pointer_before")), pointer_from(input->find("pointer")));
    if (const Json* free = input->find("cursor_free")) engine.input->free_cursor(free->as_bool().value_or(false));
    if (auto loaded = load_animation(engine, *animation, file->scene, next_id); !loaded) return fail(std::move(loaded.error()));

    if (const Json* terrain = saved.find("terrain"))
        if (auto loaded = load_terrain(engine, *terrain); !loaded) return fail(std::move(loaded.error()));

    const Json *build = physics->find("build"), *bodies = physics->find("bodies"), *exact = physics->find("exact");
    if (!build || !build->as_string() || !bodies || !exact || !exact->as_string()) return unfit("physics");
    const bool same_build = *build->as_string() == kExactBuild && same_scene;
    // Jolt's record is about every body there was: without the triangles of one it is of no use.
    bool exactly = same_build && made.broken.empty();
    if (!bodies->is_null()) {
        std::optional<std::string> raw = same_build ? bytes_of(*exact->as_string()) : std::string();
        if (!raw) return unfit("physics");
        const Json* cooking = saved.find("cooking");
        const auto load = [&] { return load_physics(engine, *bodies, exactly ? std::string_view(*raw) : std::string_view{}, cooking ? *cooking : Json()); };
        auto loaded = load();
        if (!loaded && exactly && loaded.error().front().code == ErrorCode::conflict) {
            // Other bodies than the scene has: a save of an engine that did not write the triangles of made meshes, or did not take in
            // what was made or destroyed after the last tick.
            for (const auto& [mesh, geometry] : made_shapes(engine))
                if (!geometry) made.broken.emplace(mesh, "the save does not have its triangles");
            exactly = false;
            loaded = load();
        }
        if (!loaded) return fail(std::move(loaded.error()));
        if (!exactly) warnings.push_back("not_exact: bodies keep their places and velocities, contacts are found anew");
    }
    for (const auto& [mesh, why] : made.broken) warnings.push_back(std::format("{}: {}. Nothing collides with it until the game makes it again", mesh, why));
    // Absent from a save made before these were held. Navigation after the bodies: it looks at what they are made of, and its record
    // too names what is not there if they are others.
    if (const Json* nav = saved.find("navigation"))
        if (auto loaded = load_navigation(engine, *nav, exactly); !loaded) return fail(std::move(loaded.error()));
    if (const Json* audio = saved.find("audio"))
        if (auto loaded = load_audio(engine, *audio, warnings); !loaded) return fail(std::move(loaded.error()));
    if (auto loaded = load_scripts(engine, *scripts); !loaded) return fail(std::move(loaded.error()));
    if (const Json* authors = saved.find("authors"))
        if (auto loaded = load_authors(engine, *authors); !loaded) return fail(std::move(loaded.error()));
    if (const Json* list = saved.find("not_saved"); list && list->as_array())
        for (const Json& one : *list->as_array())
            if (one.as_string()) warnings.push_back(*one.as_string() + " was at work and is not saved yet");
    return warnings;
}

std::string save_text_of(const Json& saved) {
    const std::string body = write_json(saved);
    return std::format("{} {} {} {}\n", kMagic, kFormat, hex(digest(body)), body.size()) + body;
}

Result<Json> write_save(Engine::Impl& engine, std::string_view slot) {
    auto path = file_of(engine, slot);
    if (!path) return fail(std::move(path.error()));
    Result<void> holds;
    auto saved = picture(engine, &holds);
    if (!saved) return fail(std::move(saved.error()));
    if (!holds) return fail(std::move(holds.error()));  // said now, and not when somebody wants to go on
    if (Json shapes = shapes_for_save(made_shapes(engine)); !shapes.as_array()->empty()) saved->set("shapes", std::move(shapes));
    game_saving(engine);
    const std::string text = save_text_of(*saved);
    if (text.size() > kLimits.max_bytes) return fail(ErrorCode::limit_exceeded, "the saved game would be over 256 MB");
    std::error_code error;
    fs::create_directories(save_directory(engine), error);
    if (error) return fail(ErrorCode::permission_denied, "cannot create saves/: " + error.message());
    if (auto written = platform::write_file_atomic(*path, text); !written) return fail(std::move(written.error()));
    // Snapshots take what authors' scripts keep from here: the next one now, or a crash would find it as it was before.
    if (any_authors(engine)) engine.guard.checkpoint = true;
    return Json(Json::Object{{"path", "saves/" + std::string(slot) + ".save"}, {"tick", engine.sim.tick}, {"bytes", text.size()},
                             {"not_saved", *saved->find("not_saved")}});
}

// The body of a save file, after its length and hash have been found right: nothing of it is looked at before.
Result<Json> read_save_file(const fs::path& path) {
    auto text = platform::read_file(path, kLimits.max_bytes + 128);
    if (!text) return fail(std::move(text.error()));
    const auto damaged = [](const char* why) { return fail(ErrorCode::invalid_value, std::string("this saved game is refused: ") + why); };
    const std::size_t end = std::string_view(*text).substr(0, 128).find('\n');
    if (end == std::string_view::npos) return damaged("it is not a saved game");
    std::string_view head = std::string_view(*text).substr(0, end);
    const auto word = [&] {
        const std::size_t space = std::min(head.find(' '), head.size());
        const std::string_view out = head.substr(0, space);
        head.remove_prefix(std::min(space + 1, head.size()));
        return out;
    };
    if (word() != kMagic) return damaged("it is not a saved game");
    const std::string_view format = word(), hash = word(), length = word();
    if (format != std::to_string(kFormat)) return damaged("it is of another format than this build reads");
    const std::string_view body = std::string_view(*text).substr(end + 1);
    if (length != std::to_string(body.size())) return damaged("its length is not what it says");
    if (hash != hex(digest(body))) return damaged("its content does not fit its hash");
    auto parsed = parse_json(body, kLimits);
    if (!parsed) return fail(std::move(parsed.error()));
    return std::move(*parsed);
}

Result<Reply> game_save(Call& call) {
    Engine::Impl& engine = call.engine;
    const std::string slot = *call.args.find("slot")->as_string();
    Reply reply;
    // A script asks in the middle of a tick: the picture is taken when it is over.
    if (engine.ticking) {
        if (auto path = file_of(engine, slot); !path) return fail(std::move(path.error()));
        engine.save_asked = slot;
        reply.result.set("path", "saves/" + slot + ".save").set("tick", engine.sim.tick).set("bytes", 0).set("not_saved", Json::make_array());
        return reply;
    }
    auto result = write_save(engine, slot);
    if (!result) return fail(std::move(result.error()));
    reply.result = std::move(*result);
    return reply;
}

// Puts the saved game of `slot` in place of what runs, and gives what did not fit. On failure what ran goes on.
Result<std::vector<std::string>> load(Engine::Impl& engine, const std::string& slot) {
    auto path = file_of(engine, slot);
    if (!path) return fail(std::move(path.error()));
    auto saved = read_save_file(*path);
    if (!saved) return fail(std::move(saved.error()));
    return put_run(engine, *saved);
}

}  // namespace

Result<PictureLater> picture_of_run(Engine::Impl& engine, bool goes_on) {
    Result<void> holds;
    auto taken = take_picture(engine, &holds, goes_on);
    if (!taken) return fail(std::move(taken.error()));
    if (!holds) return fail(std::move(holds.error()));  // no way back would lead to it, and it would push out one that does
    return PictureLater([taken = std::make_shared<Taken>(std::move(*taken))] { return finish_picture(std::move(*taken)); });
}
std::string as_save_text(const Json& saved) { return save_text_of(saved); }
Result<Json> read_save(const fs::path& path) { return read_save_file(path); }

std::string content_hash(std::string_view bytes) { return hex(digest(bytes)); }

Result<std::vector<std::string>> put_run(Engine::Impl& engine, const Json& saved, const fs::path& pieces) {
    // What runs now, to go back to if the save turns out not to fit.
    std::optional<Json> before;
    Made was{.meshes = engine.sim.meshes, .solids = engine.sim.solids, .broken = {}};
    if (engine.sim.world)
        if (auto now = picture(engine)) before = std::move(*now);
    const bool playing = engine.sim.state == Simulation::State::playing;
    Made made;
    made.solids = shapes_from(saved, pieces, made.broken);
    auto loaded = put(engine, saved, std::move(made));
    if (!loaded) {
        const Errors errors = std::move(loaded.error());
        if (!before || !put(engine, *before, std::move(was))) forget_run(engine);
        if (before && playing) engine.sim.state = Simulation::State::playing;
        return fail(errors);
    }
    if (playing) engine.sim.state = Simulation::State::playing;
    engine.sim.next_tick = Clock::now();
    return std::move(*loaded);
}

namespace {

Result<Reply> game_load(Call& call) {
    Engine::Impl& engine = call.engine;
    const std::string slot = *call.args.find("slot")->as_string();
    Reply reply;
    // A script asks in the middle of a tick, or the game's code: it happens when that is over.
    if (engine.must_wait()) {
        if (auto path = file_of(engine, slot); !path) return fail(std::move(path.error()));
        engine.sim.load = slot;
        engine.sim.restart = false;
        engine.sim.next_level.reset();
        reply.result.set("tick", engine.sim.tick).set("warnings", Json::make_array());
        if (!engine.ticking) reply.result.set("note", "it is loaded when the game's code has returned");
        return reply;
    }
    auto loaded = load(engine, slot);
    if (!loaded) return fail(std::move(loaded.error()));
    Json warnings = Json::make_array();
    for (const std::string& w : *loaded) warnings.push(w);
    reply.result.set("tick", engine.sim.tick).set("warnings", std::move(warnings));
    return reply;
}

Result<Reply> game_load_level(Call& call) {
    Engine::Impl& engine = call.engine;
    if (engine.sim.state == Simulation::State::stopped) return fail(ErrorCode::invalid_value, "simulation is stopped");
    const std::string path = *call.args.find("path")->as_string();
    Json carried;
    if (const Json* given = call.args.find("carried")) carried = *given;
    if (write_json(carried).size() > kMostCarried) return fail(ErrorCode::limit_exceeded, "what is carried to a level may be 64 KB of JSON", "carried");
    Reply reply;
    reply.result.set("path", path).set("tick", engine.sim.tick);
    auto level = read_level(engine, path);
    if (!level) {
        // A script that asks goes on, and the run with it: the log says why nothing happened.
        if (!engine.ticking) return fail(std::move(level.error()));
        engine.logger.log(LogLevel::error, "script", "game.load_level " + path + ": " + level.error().front().message);
        return reply;
    }
    reply.result.set("path", level->first);
    engine.sim.next_level = Simulation::Level{std::move(level->first), std::move(level->second), std::move(carried)};
    engine.sim.load.clear();
    engine.sim.restart = false;
    if (!engine.must_wait()) change_level(engine);
    else if (!engine.ticking) reply.result.set("note", "the level changes when the game's code has returned");
    return reply;
}

Result<Reply> game_carried(Call& call) {
    Reply reply;
    reply.result.set("carried", call.engine.sim.carried).set("level", call.engine.sim.level_path);
    return reply;
}

Result<Reply> game_saves(Call& call) {
    Json list = Json::make_array();
    std::error_code error;
    std::vector<fs::path> files;
    for (fs::directory_iterator it(save_directory(call.engine), error), end; !error && it != end && files.size() < 1000; it.increment(error))
        if (it->path().extension() == ".save") files.push_back(it->path());
    std::ranges::sort(files);
    for (const fs::path& path : files) {
        Json one(Json::Object{{"slot", path.stem().string()}});
        if (const auto saved = read_save_file(path)) {
            for (const char* key : {"tick", "game_version", "level"})
                if (const Json* v = saved->find(key)) one.set(key, *v);
        } else {
            one.set("error", saved.error().front().message);
        }
        const auto when = fs::last_write_time(path, error);
        if (!error) one.set("when", std::format("{:%FT%TZ}", std::chrono::floor<std::chrono::seconds>(platform::system_time(when))));
        list.push(std::move(one));
    }
    Reply reply;
    reply.result.set("saves", std::move(list));
    return reply;
}

Result<Reply> sim_hash(Call& call) {
    auto saved = picture(call.engine);
    if (!saved) return fail(std::move(saved.error()));
    auto running = scene::save_scene(*call.engine.sim.world, scene::kSceneLimits, scene::Fields::all);
    if (!running) return fail(std::move(running.error()));
    const auto of = [&](const char* key) { return hex(digest(write_json(*saved->find(key)))); };
    Json parts = Json::make_object();
    parts.set("scene", fingerprint(*running)).set("scripts", of("scripts")).set("physics", of("physics"));
    parts.set("animation", of("animation")).set("input", of("input")).set("nav", of("navigation")).set("audio", of("audio"));
    if (saved->find("terrain")) parts.set("terrain", of("terrain"));
    if (saved->find("cooking")) parts.set("cooking", of("cooking"));
    if (saved->find("authors")) parts.set("authors", of("authors"));
    if (call.engine.net->at_a_table()) parts.set("net", hex(digest(write_json(call.engine.net->peers()))));
    if (call.engine.sim.level) parts.set("level", hex(digest(call.engine.sim.level_path + "\n" + write_json(call.engine.sim.carried))));
    Reply reply;
    reply.result.set("tick", call.engine.sim.tick).set("all", hex(digest(write_json(parts)))).set("parts", std::move(parts));
    return reply;
}

}  // namespace

std::string base64_of(std::string_view bytes) {
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        const std::size_t n = std::min<std::size_t>(3, bytes.size() - i);
        std::uint32_t v = 0;
        for (std::size_t k = 0; k < 3; ++k) v = v << 8 | (k < n ? static_cast<unsigned char>(bytes[i + k]) : 0u);
        for (std::size_t k = 0; k < 4; ++k) out += k <= n ? kDigits[(v >> (18 - 6 * k)) & 63] : '=';
    }
    return out;
}
std::optional<std::string> bytes_of(std::string_view text) {
    if (text.size() % 4 != 0) return std::nullopt;
    std::string out;
    out.reserve(text.size() / 4 * 3);
    for (std::size_t i = 0; i < text.size(); i += 4) {
        std::uint32_t v = 0;
        std::size_t pad = 0;
        for (std::size_t k = 0; k < 4; ++k) {
            const char c = text[i + k];
            const std::uint8_t at = kValueOf[static_cast<unsigned char>(c)];
            if (c == '=' && i + 4 == text.size() && k >= 2) ++pad;
            else if (at == kNoDigit || pad) return std::nullopt;
            v = v << 6 | (at == kNoDigit ? 0u : std::uint32_t{at});
        }
        for (std::size_t k = 0; k + pad < 3; ++k) out += static_cast<char>((v >> (16 - 8 * k)) & 255);
    }
    return out;
}

namespace {

}  // namespace

namespace {

Result<Reply> game_pause(Call& call) {
    Engine::Impl& engine = call.engine;
    const bool paused = *call.args.find("paused")->as_bool();
    if (engine.ticking) {
        engine.freeze_asked = paused;
    } else {
        // From outside it is part of what was done to the run, and is recorded with it.
        if (engine.sim.state == Simulation::State::stopped) return fail(ErrorCode::invalid_value, "simulation is stopped");
        if (auto queued = engine.input->queue_event(Json(Json::Object{{"pause", paused}})); !queued) return fail(std::move(queued.error()));
    }
    Reply reply;
    reply.result.set("paused", paused);
    return reply;
}

}  // namespace

void save_if_asked(Engine::Impl& engine) {
    if (engine.save_asked.empty()) return;
    const std::string slot = std::exchange(engine.save_asked, {});
    if (auto written = write_save(engine, slot); !written) engine.logger.log(LogLevel::error, "sim", "game.save " + slot + ": " + written.error().front().message);
}

void load_asked(Engine::Impl& engine, const std::string& slot) {
    // The keys that are down stay down: the one that asked for the game must not count as pressed again in it.
    const input::Frame held = engine.input->current();
    const std::optional<input::Pointer> pointer = engine.input->pointer();
    const std::set<std::string, std::less<>> spent = menu_inputs(engine, held);
    const auto loaded = load(engine, slot);
    if (!loaded) {
        engine.logger.log(LogLevel::error, "sim", "game.load " + slot + ": " + loaded.error().front().message);
        return;
    }
    engine.input->keep_held(held, pointer);
    withhold_inputs(engine, spent);
    for (const std::string& warning : *loaded) engine.logger.log(LogLevel::info, "sim", "game.load " + slot + ": " + warning);
}

void register_save_commands(Registry& registry) {
    using namespace shape;
    const Shape slot = object({{"slot", string("Name of the saved game: letters, digits, _ and -", 64), true}});
    registry.add({.name = "game.save", .game = true,
                  .doc = "Save the running game to <project>/saves/<slot>.save. From a script it happens when the tick is over.",
                  .kind = CommandKind::mutation,
                  .args = slot,
                  .result = object({{"path", string("Within the project")}, {"tick", integer("")}, {"bytes", integer("0 while it waits for the tick to end")},
                                    {"not_saved", array(string(""), "Systems that were at work and are not saved yet")}}),
                  .permission = "sim.control", .handler = &game_save});
    registry.add({.name = "game.load", .game = true,
                  .doc = "Put a saved game in place of the running world, starting the run if it is stopped; start() does not run again. "
                         "On failure what ran goes on. From a script it happens when the tick is over, and a failure is in the log.",
                  .kind = CommandKind::mutation,
                  .args = slot,
                  .result = object({{"tick", integer("")}, {"warnings", array(string(""), "")}}),
                  .permission = "sim.control", .handler = &game_load});
    registry.add({.name = "game.load_level", .game = true,
                  .doc = "Go on in another scene of the project: its scripts start, chance and physics begin as in a new run, the clock and the "
                         "record of inputs go on. From a script it happens when the tick is over; a path that is not there is an error in the log. "
                         "sim.reset and game.restart go back to the authored scene.",
                  .kind = CommandKind::mutation,
                  .args = object({{"path", string("A .scene file of the project", 512), true}, {"carried", any("A value for the next scene, up to 64 KB of JSON; game.carried there")}}),
                  .result = object({{"path", string("")}, {"tick", integer("")}}),
                  .permission = "sim.control", .handler = &game_load_level});
    registry.add({.name = "game.carried", .game = true, .doc = "What game.load_level brought along, and the scene the run is in.",
                  .kind = CommandKind::query,
                  .result = object({{"carried", any("null in the authored scene")}, {"level", string("Empty in the authored scene")}}), .handler = &game_carried});
    registry.add({.name = "game.pause", .game = true,
                  .doc = "Stop or go on with the game: physics, navigation, animation and every script stand still, except scripts that say `always: true`. "
                         "From the next tick; asked for from outside a script it is part of the recorded input.",
                  .kind = CommandKind::mutation,
                  .args = object({{"paused", boolean(""), true}}),
                  .result = object({{"paused", boolean("")}}),
                  .permission = "sim.control", .handler = &game_pause});
    registry.add({.name = "game.saves", .game = true, .doc = "The saved games of the project.", .kind = CommandKind::query,
                  .result = object({{"saves", array(map(""), "slot, tick, game_version, when; or slot and error")}}), .handler = &game_saves});
    registry.add({.name = "sim.hash", .game = true,
                  .doc = "Fingerprints of the running world between two ticks, one per part: two runs that show the same are in the same state. "
                         "Sound is what plays and where each place in its clip is, not what a device puts out.",
                  .kind = CommandKind::query,
                  .result = object({{"tick", integer("")}, {"all", string("")}, {"parts", map("scene, scripts, physics, animation, input, nav, audio")}}),
                  .handler = &sim_hash});
}

}  // namespace aether::nexus
