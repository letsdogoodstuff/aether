#include <sstream>
#include "aether/net/noise.h"
#include "net_system.h"
#include <algorithm>
#include <cmath>
#include <format>
#include <future>
#include <random>

#include "aether/nexus/guard.h"
#include "input_system.h"
#include "internal.h"
#include "net_system.h"
#include "aether/platform/files.h"
#include "aether/platform/guard.h"
#include "aether/platform/process.h"

namespace aether::nexus {

bool unrestricted(const std::vector<std::string>& scopes) {
    return std::ranges::any_of(scopes, [](const std::string& s) {
        return s == "*" || s == "scene.write" || s == "scene.write:/**";
    });
}

namespace {

constexpr std::size_t kMaxAffected = 1000;

bool path_allowed(const std::vector<std::string>& scopes, std::string_view path) {
    for (const std::string& scope : scopes) {
        constexpr std::string_view kPrefix = "scene.write:";
        if (!scope.starts_with(kPrefix)) continue;
        std::string_view pattern = std::string_view(scope).substr(kPrefix.size());
        if (pattern.ends_with("/**")) {
            pattern.remove_suffix(3);
            if (path == pattern || (path.starts_with(pattern) && path.substr(pattern.size()).starts_with('/'))) {
                return true;
            }
        } else if (path == pattern) {
            return true;
        }
    }
    return false;
}

std::string random_instance() {
    std::random_device device;
    return std::format("{:08x}{:08x}", device(), device());
}

}  // namespace

bool has_permission(const std::vector<std::string>& scopes, std::string_view permission) {
    if (permission.empty()) return true;
    return std::ranges::any_of(scopes, [&](const std::string& s) {
        return s == "*" || s == permission ||
               (s.starts_with(permission) && s.size() > permission.size() && s[permission.size()] == ':');
    });
}

Result<void> Call::checkpoint() const {
    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
        return fail(ErrorCode::cancelled, "the request was cancelled; nothing was changed");
    }
    if ((script ? engine.worked() : Clock::now()) > deadline) {
        return fail(Error{.code = ErrorCode::timeout, .message = "the command ran out of time; nothing was changed",
                          .hint = "Raise timeout_ms or split the batch", .retryable = true});
    }
    return {};
}

Engine::Impl::Impl(EngineOptions opts) : options(std::move(opts)), instance(random_instance()) {
    // Stay under the World's own capacity, so that this is the limit a client meets.
    options.max_entities = std::min(options.max_entities, scene::kMaxEntities);
    scratch = authored.fork();
    saved_revision = revision();
}

Connection& Engine::Impl::connection(std::uint64_t id) {
    const auto [it, fresh] = connections.try_emplace(id);
    if (fresh) it->second.session = std::format("client-{}", id);
    return it->second;
}

JournalEntry* Engine::Impl::find_entry(std::uint64_t number) {
    for (JournalEntry& entry : journal) {
        if (entry.number == number) return &entry;
    }
    return nullptr;
}

Result<void> Engine::Impl::check_scopes(const Connection& session, const World& after,
                                        const std::vector<Delta>& deltas) const {
    if (unrestricted(session.scopes)) return {};
    std::unordered_map<EntityId, const Delta*> changed;
    for (const Delta& d : deltas) changed.emplace(d.id, &d);

    // The path an entity has, or had before the deltas.
    const auto path_of = [&](EntityId id, bool before) -> std::optional<std::string> {
        std::vector<std::string> segments;
        for (std::size_t depth = 0; id && depth <= scene::kMaxHierarchyDepth; ++depth) {
            std::optional<EntityRecord> record;
            const auto it = changed.find(id);
            if (it != changed.end()) record = before ? it->second->before : it->second->after;
            else record = after.record(id);
            if (!record) return std::nullopt;
            const ComponentValue* name = component_in(*record, ComponentType::name);
            if (!name) return std::nullopt;
            segments.push_back(std::get<scene::Name>(*name).value);
            id = record->parent;
        }
        std::string out;
        for (std::size_t i = segments.size(); i-- > 0;) out += "/" + segments[i];
        return out;
    };
    const auto require = [&](EntityId id, bool before) -> Result<void> {
        const auto path = path_of(id, before);
        if (path && path_allowed(session.scopes, *path)) return {};
        std::string scopes;
        for (const std::string& s : session.scopes) scopes += (scopes.empty() ? "" : ", ") + s;
        return fail({.code = ErrorCode::permission_denied,
                     .message = std::format("session '{}' may not change {}", session.session,
                                            path ? *path : "an unnamed entity " + to_string(id)),
                     .got = Json(path ? *path : to_string(id)),
                     .hint = "Its scopes are: " + scopes});
    };
    for (const Delta& d : deltas) {
        if (d.before) {
            if (auto r = require(d.id, true); !r) return r;
        }
        if (d.after) {
            if (auto r = require(d.id, false); !r) return r;
        }
        // A rename or move changes the paths of everything below.
        const auto moved = [&] {
            if (!d.before || !d.after) return false;
            const ComponentValue* a = component_in(*d.before, ComponentType::name);
            const ComponentValue* b = component_in(*d.after, ComponentType::name);
            return d.before->parent != d.after->parent || (a == nullptr) != (b == nullptr) || (a && b && *a != *b);
        };
        if (moved()) {
            for (const EntityId each : subtree(after, d.id)) {
                if (auto r = require(each, true); !r) return r;
                if (auto r = require(each, false); !r) return r;
            }
        }
    }
    return {};
}

Result<std::uint64_t> Engine::Impl::commit(std::vector<Delta> deltas, const std::string& session, std::string label,
                                           std::string kind, bool sync_scratch, Reply& reply, bool forward_changes) {
    std::erase_if(deltas, [](const Delta& d) { return d.before == d.after; });
    if (deltas.empty()) return std::uint64_t{0};
    std::vector<EntityRecord> upserts;
    std::vector<EntityId> removals;
    for (const Delta& d : deltas) {
        if (d.after) upserts.push_back(*d.after);
        else removals.push_back(d.id);
    }
    const auto created = static_cast<std::size_t>(std::ranges::count_if(deltas, [](const Delta& d) { return !d.before; }));
    if (created && authored.size() + created > options.max_entities + removals.size()) {
        return fail(ErrorCode::limit_exceeded, std::format("a scene holds at most {} entities", options.max_entities));
    }
    if (auto applied = authored.apply(upserts, removals); !applied) return fail(std::move(applied.error()));
    for (const Delta& d : deltas) {
        const ComponentValue* now = d.after ? component_in(*d.after, ComponentType::script) : nullptr;
        const ComponentValue* was = d.before ? component_in(*d.before, ComponentType::script) : nullptr;
        if (now && (!was || !(*was == *now))) scripts_changed.insert(d.id);
    }
    if (sync_scratch) {
        if (!scratch.apply(upserts, removals)) scratch = authored.fork();
    }

    const SessionName name = writer_name(session);
    for (const Delta& d : deltas) {
        auto& slots = writers[d.id];
        if (!d.before || !d.after) slots[kEntitySlot] = name;
        if (d.before && d.after) {
            if (d.before->parent != d.after->parent) slots[kParentSlot] = name;
            for (std::size_t i = 0; i < kComponentTypeCount; ++i) {
                const auto type = static_cast<ComponentType>(i);
                const ComponentValue* a = component_in(*d.before, type);
                const ComponentValue* b = component_in(*d.after, type);
                if ((a == nullptr) != (b == nullptr) || (a && *a != *b)) slots[i] = name;
            }
        } else if (d.after) {
            for (std::size_t i = 0; i < kComponentTypeCount; ++i) slots[i] = name;
        }
        reply.affected.push_back(d.id);
        if (d.after) request_referenced(*d.after);
    }

    if (forward_changes && sim.state != Simulation::State::stopped) {
        if (sim.level) reply.warnings.emplace_back("the run is in " + sim.level_path + ": the edit is made to the authored scene, not to the running one");
        else forward(deltas, reply);
    }

    const std::uint64_t number = next_entry++;
    journal_deltas += deltas.size();
    journal.push_back({.number = number, .session = session, .label = std::move(label), .kind = std::move(kind),
                       .revision = revision(), .time = std::chrono::system_clock::now(), .deltas = std::move(deltas),
                       .undone = false});
    while (journal.size() > 1 &&
           (journal.size() > options.max_journal_entries || journal_deltas > options.max_journal_deltas)) {
        const std::uint64_t gone = journal.front().number;
        journal_deltas -= journal.front().deltas.size();
        journal.pop_front();
        for (auto& [who, history] : histories) {
            std::erase(history.undo, gone);
            std::erase(history.redo, gone);
        }
        // Sessions with nothing left to undo are forgotten, however many there have been.
        std::erase_if(histories, [](const auto& h) { return h.second.undo.empty() && h.second.redo.empty(); });
    }
    prune_writers();
    logger.log(LogLevel::debug, "commit", session, Json(Json::Object{{"entry", number}, {"revision", revision()}}));
    return number;
}

namespace {
// Whether a tick may now read other files for the entity or for what is below it.
bool reads_other_files(const Delta& d) {
    if (!d.before || !d.after || d.before->parent != d.after->parent) return d.after.has_value();
    return std::ranges::any_of(std::array{ComponentType::mesh_renderer, ComponentType::animator, ComponentType::collider}, [&](ComponentType type) {
        const ComponentValue *was = component_in(*d.before, type), *now = component_in(*d.after, type);
        return now && (!was || !(*was == *now));
    });
}
}  // namespace

void forget_dead(Simulation& sim) {
    if (!sim.world) return;
    const World& world = *sim.world;
    const bool same = sim.driven_world == world.lineage();
    if (same && sim.driven_revision == world.revision()) return;
    const auto changes = same ? world.changes_since(sim.driven_revision) : std::nullopt;
    if (!changes) {
        std::erase_if(sim.driven, [&](const auto& key) { return !world.alive(key.first); });
    } else {
        for (const scene::Change& change : *changes)
            if (change.structure && !world.alive(change.id))
                for (auto it = sim.driven.lower_bound({change.id, ComponentType{}}); it != sim.driven.end() && it->first == change.id;) it = sim.driven.erase(it);
    }
    sim.driven_world = world.lineage();
    sim.driven_revision = world.revision();
}

Result<Reply> mutate(Call& call, const std::string& label, const std::string& kind,
                     const std::function<Result<void>(Editor&, Reply&)>& body, bool forward) {
    Engine::Impl& engine = call.engine;
    if (call.script) {
        // On the running world, and simulation drives what it writes: no journal, no undo.
        Editor editor(*engine.sim.world);
        Reply reply;
        Result<void> done = body(editor, reply);
        if (done && engine.sim.world->size() > engine.options.max_entities)
            done = fail(ErrorCode::limit_exceeded, std::format("a scene holds at most {} entities", engine.options.max_entities));
        if (!done) {
            editor.revert();
            return fail(std::move(done.error()));
        }
        for (const Delta& d : editor.deltas()) {
            reply.affected.push_back(d.id);
            if (!d.after) continue;
            engine.request_referenced(*d.after);
            for (const ComponentValue& value : d.after->components) {
                const ComponentType type = scene::type_of(value);
                const ComponentValue* was = d.before ? component_in(*d.before, type) : nullptr;
                if (!was || !(*was == value)) engine.sim.driven.emplace(d.id, type);
            }
            // What is made comes one by one, with all below it.
            if (reads_other_files(d)) await_files_of(engine, d.id, d.before.has_value());
        }
        return reply;
    }
    World& target = call.txn ? call.txn->overlay : engine.scratch;
    Editor editor(target);
    Reply reply;
    Result<void> done = body(editor, reply);
    // A transaction grows over many calls, so it is bounded here as well as at commit.
    const std::size_t most = engine.options.max_entities;
    if (done && (target.size() > most || (call.txn && call.txn->touched.size() + editor.touched().size() > 2 * most))) {
        done = fail(ErrorCode::limit_exceeded, std::format("a scene holds at most {} entities", most));
    }
    std::vector<Delta> deltas;
    if (done) {
        deltas = editor.deltas();
        done = engine.check_scopes(call.session, target, deltas);
    }
    const bool keep = done && !call.dry_run;

    if (call.txn) {
        if (!keep) editor.revert();
        for (auto& [id, t] : editor.touched()) {
            if (!keep) t.written = 0;  // what a failed call read still counts
            const auto [slot, fresh] = call.txn->touched.try_emplace(id, t);
            if (!fresh) {
                slot->second.written |= t.written;
                slot->second.read |= t.read;
            }
        }
    } else if (!keep) {
        editor.revert();
    }
    if (!done) return fail(std::move(done.error()));

    if (call.dry_run) {
        reply.result.set("dry_run", true).set("would_change", deltas.size());
        return reply;
    }
    if (call.txn) {
        for (const Delta& d : deltas) {
            reply.affected.push_back(d.id);
            if (d.after) engine.request_referenced(*d.after);
        }
        reply.result.set("txn", call.txn->id);
        return reply;
    }
    auto entry = engine.commit(std::move(deltas), call.session.session, label, kind, false, reply, forward);
    if (!entry) {
        editor.revert();
        return fail(std::move(entry.error()));
    }
    if (*entry) {
        engine.histories[call.session.session].undo.push_back(*entry);
        engine.histories[call.session.session].redo.clear();
        reply.result.set("entry", *entry);
    }
    return reply;
}

void Engine::Impl::forward(const std::vector<Delta>& deltas, Reply& reply) {
    World& world = *sim.world;
    std::vector<EntityRecord> upserts;
    std::set<EntityId> removals;
    Json skipped = Json::make_array();
    std::size_t skipped_count = 0;
    const auto skip = [&](EntityId id, std::string_view what, std::string_view reason) {
        if (++skipped_count > 100) return;
        skipped.push(Json(Json::Object{{"entity", to_string(id)}, {"component", what}, {"reason", reason}}));
    };
    std::set<EntityId> arriving;
    for (const Delta& d : deltas) {
        if (!d.before && d.after) arriving.insert(d.id);
    }
    for (const Delta& d : deltas) {
        if (!d.after) {
            if (world.alive(d.id)) {
                for (const EntityId each : subtree(world, d.id)) removals.insert(each);
            }
            continue;
        }
        if (!d.before) {
            if (d.after->parent && !world.alive(d.after->parent) && !arriving.contains(d.after->parent)) {
                skip(d.id, "entity", "its parent no longer exists in the running world");
            } else {
                upserts.push_back(*d.after);
            }
            continue;
        }
        auto record = world.record(d.id);
        if (!record) {
            skip(d.id, "entity", "it no longer exists in the running world");
            continue;
        }
        for (std::size_t i = 0; i < kComponentTypeCount; ++i) {
            const auto type = static_cast<ComponentType>(i);
            const ComponentValue* before = component_in(*d.before, type);
            const ComponentValue* after = component_in(*d.after, type);
            if ((before == nullptr) == (after == nullptr) && (!before || *before == *after)) continue;
            if (sim.driven.contains({d.id, type})) skip(d.id, scene::schema_of(type).name, "driven by simulation");
            else put_component(*record, type, after);
        }
        if (d.before->parent != d.after->parent) {
            if (!d.after->parent || world.alive(d.after->parent) || arriving.contains(d.after->parent)) {
                record->parent = d.after->parent;
            } else {
                skip(d.id, "parent", "the new parent does not exist in the running world");
            }
        }
        upserts.push_back(std::move(*record));
    }
    std::erase_if(upserts, [&](const EntityRecord& r) { return removals.contains(r.id); });
    const std::vector<EntityId> gone(removals.begin(), removals.end());
    if (!world.apply(upserts, gone)) {
        // Something simulation did is in the way (a name, usually). Take what still fits.
        if (auto r = world.apply({}, gone); !r) skip(gone.front(), "entity", r.error().front().message);
        for (const EntityRecord& record : upserts) {
            if (auto r = world.apply({&record, 1}, {}); !r) skip(record.id, "entity", r.error().front().message);
        }
    }
    if (std::ranges::any_of(deltas, reads_other_files)) sim.files_there = false;  // looked for before the next tick
    Json out = Json::make_object();
    out.set("forwarded", true);
    if (skipped_count) {
        out.set("not_forwarded", std::move(skipped)).set("not_forwarded_total", skipped_count);
        reply.warnings.emplace_back("some edits were not forwarded to the running world");
    }
    reply.result.set("running", std::move(out));
}

namespace {

class Context final : public SimContext {
public:
    explicit Context(Engine::Impl& engine) : engine_(engine) {}
    const World& world() const override { return *engine_.sim.world; }
    Result<void> set(EntityId id, ComponentValue value) override { return engine_.set_in_run(id, std::move(value)); }
    double dt() const override { return 1.0 / engine_.options.tick_hz; }
    std::uint64_t tick() const override { return engine_.sim.tick; }

private:
    Engine::Impl& engine_;
};

}  // namespace

void Engine::Impl::run_tick(std::vector<double>* took) {
    sim.waited = {};
    await_assets(*this);
    ++sim.tick;
    Context context(*this);
    ticking = true;
    const bool frozen = sim.frozen;
    if (frozen) ++sim.still;
    for (const auto& system : systems) {
        if (frozen && system->game_time()) {
            if (took) took->push_back(0);  // one time for each system
            continue;
        }
        const auto began = took ? Clock::now() : Clock::time_point{};
        try {
            system->tick(context);
        } catch (const std::exception& e) {
            logger.log(LogLevel::error, "sim", std::format("system {} failed: {}", system->name(), e.what()));
            sim.state = Simulation::State::paused;
        }
        if (took) took->push_back(std::chrono::duration<double, std::milli>(Clock::now() - began).count());
    }
    ticking = false;
    if (const auto asked = std::exchange(freeze_asked, std::nullopt)) sim.frozen = *asked;
    forget_dead(sim);
    save_if_asked(*this);
    guard_tick(*this);
    do_asked();  // after the save above
}

void Engine::Impl::do_asked() {
    // game.quit, or else the last asked of game.load and game.restart.
    if (std::exchange(sim.quit, false)) {
        guard_quit(*this);
        quit_run(*this);
    }
    else if (!sim.load.empty()) load_asked(*this, std::exchange(sim.load, {}));
    else if (sim.next_level) change_level(*this);
    else if (sim.restart) restart_run(*this);
}

void Engine::Impl::between_ticks(const std::function<void(SimContext&)>& work) {
    sim.waited = {};
    Context context(*this);
    ticking = true;
    work(context);
    ticking = false;
}

SessionName Engine::Impl::writer_name(const std::string& session) {
    SessionName& slot = writer_names[session];
    if (!slot) slot = std::make_shared<const std::string>(session);
    return slot;
}

void Engine::Impl::prune_writers() {
    if (writers.size() <= 2 * authored.size() + 4096) return;
    // Entities an open transaction saw must keep theirs: its conflict report names them.
    std::erase_if(writers, [&](const auto& entry) {
        return !authored.alive(entry.first) &&
               std::ranges::none_of(transactions, [&](const auto& t) { return t.second->base.alive(entry.first); });
    });
    std::erase_if(writer_names, [](const auto& entry) { return entry.second.use_count() == 1; });
}

void Engine::Impl::reserve_ids(std::uint64_t next) {
    authored.reserve_ids(next);
    scratch = authored.fork();
}

void Engine::Impl::scene_replaced(const std::string& by, const std::string& scene) {
    if (recovery) recovery->supersede(revision(), "", "");
    for (const auto& [id, c] : connections) {
        if (c.session != by) replaced[c.session] = {by, scene};
    }
    for (const auto& [session, history] : histories) {
        if (session != by) replaced[session] = {by, scene};
    }
    replaced.erase(by);
    compile_scripts_ahead(*this);
}

void Engine::Impl::replace_world(World world) {
    // IDs go on from where they were: one held by a session must never come to mean something else.
    world.reserve_ids(authored.next_id());
    const std::uint64_t previous = revision();
    authored = std::move(world);
    scratch = authored.fork();
    revision_offset = previous + 1 - authored.revision();
    sim = Simulation{};
    ++meshes_version;
    for (const auto& system : systems) system->reset();
    transactions.clear();
    journal.clear();
    journal_deltas = 0;
    histories.clear();
    writers.clear();
    snapshots.clear();
    world_is_recovered = false;
    references_unread = true;  // a whole new scene: looked through once, then only what changes
    ++worlds;
}

namespace {

// A change can wait for a write already in progress and then needs one itself, so what a crash loses
// is at most max(delay, write) + write. The delay shrinks as writes get slower, which keeps that
// within two seconds while a write takes under 0.9 s; beyond that it is two writes.
std::chrono::milliseconds recovery_delay(const std::optional<RecoveryWrite>& last) {
    const double write = last ? last->write_ms : 0;
    return std::chrono::milliseconds(static_cast<std::int64_t>(std::clamp(1800 - 2 * write, 100.0, 1000.0)));
}
constexpr std::chrono::milliseconds kRecoveryRetry{5000};

std::uint64_t clock_ids() {
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    return static_cast<std::uint64_t>(ms) << 10;
}

double seconds_since(std::chrono::system_clock::time_point then) {
    const std::chrono::duration<double> age = std::chrono::system_clock::now() - then;
    return std::max(0.0, std::round(age.count() * 10) / 10);
}

}  // namespace

void Engine::Impl::enable_recovery(bool discard) {
    if (!claim) {
        if (auto taken = ProjectClaim::take(options.project, {})) {
            claim = std::move(*taken);
        } else {
            held_elsewhere = taken.error().front().message;
            recovery_problem = held_elsewhere + ". This engine cannot save and keeps no recovery file";
            logger.log(LogLevel::warn, "recovery", recovery_problem);
            reserve_ids(clock_ids());
            return;
        }
    }
    auto opened = RecoveryStore::open(options.project);
    if (!opened) {
        recovery_problem = opened.error().front().message;
        logger.log(LogLevel::warn, "recovery", recovery_problem);
        // Nothing can be recorded, so start far above anything an earlier engine will have reached.
        reserve_ids(clock_ids());
        return;
    }
    recovery = std::move(*opened);
    interrupted = recovery->interrupted();
    reserve_ids(recovery->id_floor());
    if (discard) recovery->remove();
    if (!recovery->has_file()) return;

    auto found = recovery->load();
    if (found && found->world.size() > options.max_entities) {
        found = fail(ErrorCode::limit_exceeded, "the recovered scene has more entities than this engine allows");
    }
    if (!found) {
        recovery_problem = "the recovery file could not be read: " + found.error().front().message;
        const auto moved = recovery->set_aside();
        recovery_problem += moved ? ". It was kept as " + moved->string() : ". " + moved.error().front().message;
        logger.log(LogLevel::warn, "recovery", recovery_problem);
        return;
    }
    // A save or a discard came after this file was written: it would bring back older work.
    if (recovery->superseded()) {
        recovery->remove();
        return;
    }
    replace_world(std::move(found->world));
    scene_path = found->scene_path;
    scene_hash = found->scene_hash;
    if (scene_hash && !scene_path.empty()) {
        if (const auto file = platform::resolve_within(options.project, scene_path)) seen_files[file->string()] = scene_hash;
    }
    saved_revision = revision() - 1;  // unsaved
    captured_revision = revision();   // the file already holds it
    world_is_recovered = true;
    restored_at_start = Restored{.entities = authored.size(), .saved_at = found->saved_at};
    logger.log(LogLevel::warn, "recovery", std::format("restored {} entities with unsaved changes", authored.size()));
}

namespace {
// Looks everywhere but in hidden folders. A project too large to search is not a new one.
bool has_scene_file(const std::filesystem::path& project) {
    std::error_code error;
    std::filesystem::recursive_directory_iterator at(project, std::filesystem::directory_options::skip_permission_denied, error), end;
    for (int seen = 0; !error && at != end; at.increment(error)) {
        if (++seen > 20'000 || at->path().extension() == ".scene") return true;
        if (at->path().filename().string().starts_with('.')) at.disable_recursion_pending();
    }
    return static_cast<bool>(error);
}
}  // namespace

void Engine::open_default_scene() {
    Impl& e = *impl_;
    if (e.authored.size() != 0 || e.dirty() || e.restored_at_start || !e.recovery_problem.empty()) return;
    // A project's main.scene is what it opens with.
    std::error_code error;
    if (std::filesystem::is_regular_file(e.options.project / "main.scene", error)) {
        const Json loaded = handle(0, Json(Json::Object{{"id", 0}, {"cmd", "scene.load"}, {"args", Json(Json::Object{{"path", "main.scene"}})}}));
        const Json* const opened = loaded.find("ok");
        if (!opened || !opened->as_bool().value_or(false)) e.logger.log(LogLevel::error, "scene", "cannot open main.scene: " + write_json(loaded));
        return;
    }
    if (has_scene_file(e.options.project)) return;
    const Json reply = handle(0, Json(Json::Object{{"id", 0}, {"cmd", "scene.new"}, {"args", Json(Json::Object{{"content", "default"}})}}));
    const Json* const ok = reply.find("ok");
    if (ok && ok->as_bool().value_or(false)) e.logger.log(LogLevel::info, "scene", "a new project: opened the default scene with /floor, /sun and /camera; --empty starts without them");
}

RecoveryImage Engine::Impl::capture() {
    const auto begin = Clock::now();
    RecoveryImage image{.snapshot = authored.snapshot(), .next_id = authored.next_id(), .revision = revision(),
                        .scene_path = scene_path, .scene_hash = scene_hash, .time = std::chrono::system_clock::now()};
    capture_ms = std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
    return image;
}

void Engine::Impl::recovery_tick(Clock::time_point now) {
    if (!recovery) return;
    if (const std::uint64_t failed = recovery->failures(); failed != seen_failures) {
        seen_failures = failed;
        captured_revision = 0;
        capture_due = now + kRecoveryRetry;
        logger.log(LogLevel::warn, "recovery", "cannot write the recovery file: " + recovery->error());
    }
    if (!dirty() || revision() == captured_revision) {
        capture_due.reset();
        return;
    }
    // Measured from the first unsaved change, so that continuous editing cannot put it off.
    if (!capture_due) capture_due = now + recovery_delay(recovery->last_write());
    if (now < *capture_due || !recovery->idle()) return;
    captured_revision = revision();
    capture_due.reset();
    recovery->write(capture());
}

void Engine::Impl::drop_recovery_if_clean() {
    if (!recovery || dirty()) return;
    world_is_recovered = false;
    capture_due.reset();
    if (captured_revision != 0 || recovery->has_file()) recovery->remove();
    captured_revision = 0;
}

void Engine::Impl::shutdown() {
    platform::guard::tell("ending");  // from here on nothing is to be started again, whatever happens
    guard_quit(*this);
    if (!recovery) return;
    recovery->wait();
    if (dirty()) {
        recovery->write(capture());
        recovery->wait();
        if (const std::string problem = recovery->error(); !problem.empty()) {
            logger.log(LogLevel::error, "recovery", "unsaved changes are lost: " + problem);
            return;  // leave the marker: the next engine should say so
        }
    } else {
        recovery->remove();
    }
    recovery->close_cleanly(authored.next_id());
    recovery.reset();
}

std::string Engine::Impl::recovery_trouble() const {
    if (recovery) {
        if (std::string now = recovery->error(); !now.empty()) return "cannot write the recovery file: " + now;
    }
    return recovery_problem;
}

Json Engine::Impl::recovery_status() const {
    Json out = Json::make_object();
    out.set("enabled", recovery != nullptr).set("restarted_after_interruption", interrupted);
    const std::string trouble = recovery_trouble();
    out.set("problem", trouble.empty() ? Json() : Json(trouble));
    out.set("scene_is_recovered", world_is_recovered);
    if (restored_at_start) {
        out.set("restored_at_start", Json(Json::Object{{"entities", restored_at_start->entities},
                                                       {"age_seconds", seconds_since(restored_at_start->saved_at)}}));
    }
    if (!recovery) return out;
    out.set("file", recovery->file().string());
    out.set("unsaved_changes_pending", dirty() && (revision() != captured_revision || !recovery->idle()));
    out.set("snapshot_ms", capture_ms);
    if (const auto last = recovery->last_write()) {
        out.set("last_written", Json(Json::Object{{"entities", last->entities},
                                                  {"revision", last->revision},
                                                  {"age_seconds", seconds_since(last->time)},
                                                  {"write_ms", last->write_ms}}));
    }
    Json aside = Json::make_array();
    for (const auto& path : recovery->set_aside_files()) {
        if (aside.as_array()->size() == 10) break;
        aside.push(path.string());
    }
    out.set("unreadable_files", std::move(aside));
    return out;
}

// Warnings every session is owed once: that the engine it knew is gone, and that recovery is broken.
void Engine::Impl::add_notices(const Json& request, std::uint64_t connection_id, Json& response) {
    const Json* cmd = request.find("cmd");
    if (cmd && cmd->as_string() && (*cmd->as_string() == "session.open" || *cmd->as_string() == "cancel")) return;
    Connection& caller = connection(connection_id);
    std::string session = caller.session;
    if (const Json* given = request.find("session");
        given && given->as_string() && !given->as_string()->empty() && given->as_string()->size() <= 128) {
        session = *given->as_string();
    }
    std::vector<Json> notices;
    if (caller.saw_other_instance || (interrupted && !told_restart.contains(session))) {
        caller.saw_other_instance = false;
        told_restart.insert(session);
        Json notice = Json::make_object();
        std::string message = "The engine restarted. ";
        if (restored_at_start) {
            const double age = seconds_since(restored_at_start->saved_at);
            message += std::format("The unsaved scene was recovered: {} entities, {:.0f} s old; later changes are lost. ",
                                   restored_at_start->entities, age);
            notice.set("recovered", Json(Json::Object{{"entities", restored_at_start->entities}, {"age_seconds", age}}));
        } else {
            message += "No scene was recovered: it started empty, so load a saved scene if you need one. ";
            notice.set("recovered", Json());
        }
        message += "Undo history, snapshots, open transactions and any running simulation were lost.";
        notice.set("code", "engine_restarted").set("message", std::move(message));
        Json lost = Json::make_array();
        for (const char* what : {"undo_history", "snapshots", "transactions", "simulation"}) lost.push(what);
        notice.set("lost", std::move(lost));
        notices.push_back(std::move(notice));
    }
    // Each time writing starts to fail anew is news.
    const std::uint64_t episode = 1 + (recovery ? recovery->episodes() : 0);
    if (const std::string trouble = recovery_trouble(); !trouble.empty() && told_problem[session] != episode) {
        told_problem[session] = episode;
        notices.push_back(Json(Json::Object{{"code", "recovery_problem"}, {"message", trouble}}));
    }
    if (const auto it = replaced.find(session); it != replaced.end()) {
        const std::string now_open = it->second.scene.empty() ? "an empty scene" : it->second.scene;
        notices.push_back(Json(Json::Object{
            {"code", "scene_replaced"},
            {"message", std::format("Session '{}' replaced the whole scene with {}. IDs and query results from before "
                                    "no longer apply, and undo history and transactions are gone.",
                                    it->second.by, now_open)},
            {"by", it->second.by}}));
        replaced.erase(it);
    }
    // Names are the client's to choose, so these cannot be allowed to grow without end.
    if (told_restart.size() > 10'000) told_restart.clear();
    if (told_problem.size() > 10'000) told_problem.clear();
    if (notices.empty()) return;
    Json warnings = Json::make_array();
    for (Json& notice : notices) warnings.push(std::move(notice));
    if (const Json* existing = response.find("warnings"); existing && existing->as_array()) {
        for (const Json& each : *existing->as_array()) warnings.push(each);
    }
    response.set("warnings", std::move(warnings));
}

Json Engine::Impl::handle(std::uint64_t connection_id, const Json& request, const std::atomic<bool>* cancelled) {
    Json response = handle_request(connection_id, request, cancelled);
    if (std::this_thread::get_id() != owner) return response;
    // Before the response leaves: every ID it can mention is then on record.
    if (recovery) recovery->cover_ids(authored.next_id());
    drop_recovery_if_clean();
    if (request.as_object()) add_notices(request, connection_id, response);
    return response;
}

Json Engine::Impl::handle_request(std::uint64_t connection_id, const Json& request,
                                 const std::atomic<bool>* cancelled) {
    if (!filming.on && input && input->changed_on_disk()) refresh_types(*this);
    Json id;
    const auto failure = [&](const Errors& errors) {
        Json body = to_json(errors);
        Json out = Json::make_object();
        out.set("id", id).set("ok", false).set("error", std::move(body)).set("revision", revision());
        return out;
    };
    const auto bad = [&](std::string message, std::string path = {}) {
        return failure({Error{.code = ErrorCode::invalid_value, .message = std::move(message), .path = std::move(path)}});
    };
    if (std::this_thread::get_id() != owner) {
        return failure({Error{.code = ErrorCode::internal, .message = "command run off the thread that owns the world"}});
    }
    const Json::Object* envelope = request.as_object();
    if (!envelope) return bad("a request must be a JSON object");

    std::string cmd, session_name, txn_id, request_key;
    Json args = Json::make_object();
    bool dry_run = false;
    std::optional<std::uint64_t> timeout_ms;
    // The id first, so that every later error can carry it.
    if (const Json* value = request.find("id")) {
        if (value->as_string() && value->as_string()->size() > 256) return bad("id is longer than 256 bytes", "id");
        if (value->as_string() || value->as_number()) id = *value;
        else if (!value->is_null()) return bad("id must be a string or a number", "id");
    }
    for (const auto& [key, value] : *envelope) {
        const std::string* text = value.as_string();
        if (key == "id") continue;
        if (key == "cmd" && text) cmd = *text;
        else if (key == "args" && value.as_object()) args = value;
        else if (key == "args" && value.is_null()) continue;
        else if (key == "session" && text && !text->empty() && text->size() <= 128) session_name = *text;
        else if (key == "txn" && text) txn_id = *text;
        else if (key == "request_key" && text && !text->empty() && text->size() <= 128) request_key = *text;
        else if (key == "dry_run" && value.as_bool()) dry_run = *value.as_bool();
        else if (key == "timeout_ms" && value.as_uint()) timeout_ms = value.as_uint();
        else if (key == "cmd" || key == "args" || key == "session" || key == "txn" || key == "dry_run" ||
                 key == "timeout_ms" || key == "request_key") {
            return bad("wrong type for an envelope key", key);
        } else {
            return bad("unknown envelope key", join_path("", key));
        }
    }
    const CommandSpec* spec = builtin_registry().find(cmd);
    if (!spec) {
        return failure({Error{.code = ErrorCode::unknown_command, .message = "unknown command",
                              .got = summarize(Json(cmd)), .hint = "Use describe to list commands"}});
    }

    // What could change the run would make another film of it.
    if (filming.on && !filming.own && spec->kind != CommandKind::query && cmd != "cancel" && cmd != "session.open") {
        return failure({Error{.code = ErrorCode::conflict,
                              .message = std::format("capture.video is filming the game, picture {} of {}: only it moves the run until it is done", filming.picture, filming.pictures),
                              .hint = "Wait, or stop it: cancel with the film's request id from the connection that asked, or close that connection"}});
    }

    Connection& caller = connection(connection_id);
    Connection effective = caller;
    if (!session_name.empty()) {
        if (caller.opened && session_name != caller.session && !unrestricted(caller.scopes)) {
            return failure({Error{.code = ErrorCode::permission_denied,
                                  .message = "a scoped connection may not act as another session", .path = "session"}});
        }
        effective.session = session_name;
    }
    if (!has_permission(effective.scopes, spec->permission)) {
        return failure({Error{.code = ErrorCode::permission_denied,
                              .message = std::format("{} needs the {} scope", spec->name, spec->permission)}});
    }
    Errors errors;
    validate(spec->args, args, "", errors);
    if (!errors.empty()) return failure(errors);
    if (dry_run && !spec->dry_run) return bad(spec->name + " does not support dry_run", "dry_run");

    // A change retried under the same key is answered as it was, not made again. This comes before the
    // transaction is looked up, because a commit that worked has closed it.
    std::string done_key, what;
    if (!request_key.empty() && spec->kind != CommandKind::query && !dry_run) {
        done_key = effective.session + '\n' + request_key;
        what = cmd + '\n' + txn_id + '\n' + write_json(args);
        if (const auto it = done.find(done_key); it != done.end()) {
            if (it->second.what != what) return bad("this request_key was used for a different request", "request_key");
            Json again = it->second.response;
            again.set("id", id).set("replayed", true);
            return again;
        }
    }

    Txn* txn = nullptr;
    if (!txn_id.empty()) {
        if (!spec->in_txn) return bad(spec->name + " cannot run inside a transaction", "txn");
        const auto it = transactions.find(txn_id);
        if (it == transactions.end()) {
            const bool was = std::ranges::find(expired, txn_id) != expired.end();
            return failure({Error{.code = ErrorCode::not_found,
                                  .message = was ? "the transaction expired and was rolled back" : "no such transaction",
                                  .path = "txn", .got = summarize(Json(txn_id)), .hint = "Begin a new one with txn.begin"}});
        }
        txn = it->second.get();
        if (txn->session != effective.session) {
            return failure({Error{.code = ErrorCode::permission_denied,
                                  .message = "the transaction belongs to session " + txn->session, .path = "txn"}});
        }
        txn->last_used = Clock::now();
    }

    const auto timeout = timeout_ms ? std::chrono::milliseconds(std::min<std::uint64_t>(*timeout_ms, 3'600'000))
                                    : options.command_timeout;
    Call call{.engine = *this, .args = args, .connection = connection_id, .session = effective, .txn = txn,
              .dry_run = dry_run, .cancel_flag = cancelled, .deadline = Clock::now() + timeout};
    if (auto live = call.checkpoint(); !live) return failure(live.error());

    note_references();
    scripts_changed.clear();
    Result<Reply> reply = fail(ErrorCode::internal, "no handler");
    try {
        reply = spec->handler(call);
    } catch (const std::exception& e) {
        // Out of memory, essentially. The scratch world may hold half a change.
        scratch = authored.fork();
        if (txn) transactions.erase(txn_id);
        reply = fail(ErrorCode::internal, std::format("{} failed: {}", spec->name, e.what()));
    }
    // session.open is the one command that changes the connection itself.
    if (spec->name == "session.open" && reply) caller = effective;
    if (!reply) {
        logger.log(LogLevel::info, "command",
                   std::format("{} failed: {}", spec->name, reply.error().front().message));
        return failure(reply.error());
    }

    note_references();  // a load replaces the whole scene
    check_changed_scripts(*this, *reply);
    later = std::move(reply->later);
    Json out = Json::make_object();
    out.set("id", id).set("ok", true).set("result", std::move(reply->result));
    if (!reply->affected.empty()) {
        Json affected = Json::make_array();
        const std::size_t shown = std::min(reply->affected.size(), kMaxAffected);
        for (std::size_t i = 0; i < shown; ++i) affected.push(to_string(reply->affected[i]));
        out.set("affected", std::move(affected)).set("affected_total", reply->affected.size());
    }
    out.set("revision", revision()).set("warnings", Json(std::move(reply->warnings)));
    if (!done_key.empty()) {
        done.emplace(done_key, Done{.what = std::move(what), .response = out});
        done_order.push_back(done_key);
        if (done_order.size() > 256) {
            done.erase(done_order.front());
            done_order.pop_front();
        }
    }
    return out;
}

Engine::Engine(EngineOptions options) : impl_(std::make_unique<Impl>(std::move(options))) {
    impl_->devices = std::make_shared<input::Devices>();
    add_terrain(*impl_);
    add_input(*impl_);
    add_net(*impl_);
    add_game(*impl_);
    add_scripts(*impl_);
    add_authors(*impl_);
    add_nav(*impl_);
    add_animation(*impl_);
    add_physics(*impl_);
    add_audio(*impl_);
    compile_scripts_ahead(*impl_);  // a recovered scene was put there before there was anyone to compile
}
Engine::~Engine() = default;

Json Engine::handle(std::uint64_t connection, const Json& request, const std::atomic<bool>* cancelled) {
    std::promise<Json> response;
    submit(connection, request, cancelled, [&](Json r) { response.set_value(std::move(r)); });
    std::future<Json> answer = response.get_future();
    // There is no loop of a server here, so ticks that an answer waits for happen here.
    while (!impl_->waiting.empty() && answer.wait_for(std::chrono::milliseconds(5)) != std::future_status::ready) advance(Clock::now());
    return answer.get();
}

void Engine::submit(std::uint64_t connection, const Json& request, const std::atomic<bool>* cancelled,
                    std::function<void(Json)> respond) {
    // A model that is placed before it is imported: the command runs when the import is over.
    if (impl_->await_import(connection, request, cancelled, [this, connection, request, cancelled, respond](bool gone) {
            if (!gone) return respond(impl_->handle(connection, request, cancelled));
            respond(Json(Json::Object{{"id", request.find("id") ? *request.find("id") : Json()}, {"ok", false},
                                      {"error", to_json(Errors{{.code = ErrorCode::cancelled, .message = "the connection closed"}})}}));
        }))
        return;
    impl_->later = nullptr;
    Json response = impl_->handle(connection, request, cancelled);
    const auto later = std::exchange(impl_->later, nullptr);
    if (!later) return respond(std::move(response));
    later([response = std::move(response), respond = std::move(respond)](Result<Reply> reply) {
        Json out = response;
        if (reply) {
            Json::Array warnings = *out.find("warnings")->as_array();
            for (Json& w : reply->warnings) warnings.push_back(std::move(w));
            out.set("result", std::move(reply->result)).set("warnings", Json(std::move(warnings)));
        } else {
            out = Json::make_object();
            out.set("id", *response.find("id")).set("ok", false).set("error", to_json(reply.error()));
            out.set("revision", *response.find("revision")).set("warnings", *response.find("warnings"));
        }
        respond(std::move(out));
    });
}

void Engine::disconnect(std::uint64_t connection) {
    std::erase_if(impl_->transactions, [&](const auto& entry) {
        if (entry.second->connection != connection) return false;
        impl_->logger.log(LogLevel::info, "txn", "rolled back after disconnect: " + entry.first);
        return true;
    });
    impl_->connections.erase(connection);
}

bool Engine::quit_asked() const { return impl_->quit_asked; }

void Engine::advance(Clock::time_point now) {
    Impl& w = *impl_;
    w.recovery_tick(now);
    w.note_references();  // a recovered scene arrives without a command
    w.assets_tick(now);
    for (auto& step : std::exchange(w.waiting, {}))
        if (!step(now)) w.waiting.push_back(std::move(step));
    // The clock begins with the scripts, or how long the compiler takes would decide what they find.
    const bool undrawn = picture_awaited(w), loading = assets_awaited(w) || (undrawn && !w.net->at_a_table());
    if (w.filming.on) {
        w.sim.next_tick = now + std::chrono::milliseconds(5);  // the film gives the ticks, and none are owed afterwards
    } else if (w.sim.state == Simulation::State::playing && (loading || !scripts_ready(w))) {
        w.sim.next_tick = now + std::chrono::milliseconds(5);
    } else if (w.sim.state == Simulation::State::playing) {
        const auto step = std::chrono::duration_cast<Clock::duration>(
            std::chrono::duration<double>(1.0 / w.options.tick_hz));
        // At most five ticks to catch up; beyond that simulation time slips.
        for (int i = 0; i < 5 && w.sim.next_tick <= now; ++i) {
            w.level_changed = false;
            w.run_tick();
            w.sim.next_tick += step;
            if (w.level_changed) break;  // its scripts are compiled before it goes on
            if (w.sim.tick == 0) break;  // restarted: it begins like any run, with its scripts
            if (w.sim.state != Simulation::State::playing) break;  // the tick ended the run
        }
        if (w.sim.next_tick <= now) w.sim.next_tick = now + step;
    }
    audio_follow(w);
    std::erase_if(w.transactions, [&](const auto& entry) {
        if (now - entry.second->last_used < w.options.txn_timeout) return false;
        w.expired.push_back(entry.first);
        if (w.expired.size() > 256) w.expired.pop_front();
        w.logger.log(LogLevel::warn, "txn", "expired and rolled back: " + entry.first);
        return true;
    });
#ifdef AETHER_RENDER
    w.publish_live();
#endif
}

std::optional<Clock::time_point> Engine::next_wakeup() const {
    std::optional<Clock::time_point> out;
    const auto consider = [&](Clock::time_point t) {
        if (!out || t < *out) out = t;
    };
    if (impl_->sim.state == Simulation::State::playing) consider(impl_->sim.next_tick);
    if (impl_->filming.on) consider(Clock::now() + std::chrono::milliseconds(1));  // the next picture, as soon as it can be taken
    if (audio_outdated(*impl_)) consider(Clock::now());
    if (const auto busy = impl_->assets_wakeup()) consider(*busy);
    if (!impl_->waiting.empty()) consider(Clock::now() + std::chrono::milliseconds(20));
    for (const auto& [id, txn] : impl_->transactions) consider(txn->last_used + impl_->options.txn_timeout);
    // While a write is in progress an overdue capture must not spin the loop.
    if (impl_->capture_due) consider(std::max(*impl_->capture_due, Clock::now() + std::chrono::milliseconds(20)));
#ifdef AETHER_RENDER
    if (impl_->sim.loading_until || !impl_->sim.undrawn.empty()) consider(Clock::now() + std::chrono::milliseconds(5));
    else if (impl_->live_outdated()) consider(Clock::now());
#endif
    return out;
}

void Engine::enable_recovery(bool discard) {
    impl_->enable_recovery(discard);
    guard_start(*impl_);
}
Result<void> Engine::claim_project(const std::filesystem::path& socket) {
    auto taken = ProjectClaim::take(impl_->options.project, socket);
    if (!taken) return fail(std::move(taken.error()));
    impl_->claim = std::move(*taken);
    return {};
}
void Engine::shutdown() { impl_->shutdown(); }
Result<void> Engine::recover(const std::string& snapshot, bool cpp) { return guard_recover(*impl_, snapshot, cpp); }
void Engine::told_by_guard(const std::vector<std::string>& lines) {
    guard_start(*impl_);  // again where enable_recovery did it: it only notes what is there
    for (const std::string& line : lines) {
        if (line.starts_with("hold ")) guard_hold(*impl_, line.substr(5));
        if (line == "fresh") {
            const auto data = impl_->options.guard.empty() ? data_directory(impl_->options) : impl_->options.guard;
            if (const auto report = crash_report(data)) guard_notice(*impl_, "The game had a problem and started again.", crash_line(*report) + ". There was nothing to go back to: it starts anew.");
            crash_dealt_with(data);
        }
        if (!line.starts_with("table ")) continue;
        std::istringstream in(line.substr(6));
        std::uint32_t players = 0;
        std::size_t most = 0;
        std::string room, table, limits, name;
        std::uint32_t first = 0;
        in >> players >> most >> first >> room >> table >> limits;
        std::getline(in >> std::ws, name);
        std::ranges::replace(table, '\x1f', ' ');
        if (auto opened = impl_->net->host(name, players, most, table, room, first, limits == "-" ? std::string() : limits); !opened)
            impl_->logger.log(LogLevel::error, "guard", "the table could not be opened again: " + opened.error().front().message);
        net::wipe(room);
    }
}
std::shared_ptr<input::Devices> Engine::input_devices() { return impl_->devices; }

void Engine::add_system(std::unique_ptr<SimSystem> system) { impl_->systems.push_back(std::move(system)); }
void Engine::bind_thread() { impl_->owner = std::this_thread::get_id(); }
Logger& Engine::log() { return impl_->logger; }
const World& Engine::authored() const { return impl_->authored; }
const World* Engine::running() const { return impl_->sim.world ? &*impl_->sim.world : nullptr; }

}  // namespace aether::nexus
