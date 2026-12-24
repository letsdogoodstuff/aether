#include <algorithm>
#include <format>
#include <iterator>

#include "aether/scene/diff.h"
#include "aether/scene/serialize.h"
#include "internal.h"
#include "query.h"

namespace aether::nexus {
namespace {

std::string text_of(const Json& args, std::string_view key) {
    const Json* v = args.find(key);
    return v && v->as_string() ? *v->as_string() : std::string();
}

std::string_view slot_name(std::size_t slot) {
    if (slot == kParentSlot) return "parent";
    if (slot == kEntitySlot) return "entity";
    return scene::schema_of(static_cast<ComponentType>(slot)).name;
}

// The value of one slot of a record, for reporting.
Json slot_value(const std::optional<EntityRecord>& record, std::size_t slot) {
    if (!record) return Json();
    if (slot == kEntitySlot) return scene::record_to_json(*record);
    if (slot == kParentSlot) return record->parent ? Json(to_string(record->parent)) : Json();
    const ComponentValue* c = component_in(*record, static_cast<ComponentType>(slot));
    return c ? scene::component_to_json(*c) : Json();
}

constexpr const char* kClosed =
    "Nothing was changed, and the transaction is closed: begin a new one, read the current values and try again";

struct Conflicts {
    Engine::Impl& engine;
    const char* hint = "Nothing was changed. Read the current values and try again";
    bool retryable = true;
    Errors errors{};

    std::string writer(EntityId id, std::size_t slot) const {
        const auto it = engine.writers.find(id);
        if (it == engine.writers.end()) return {};
        const SessionName& name = it->second[slot] ? it->second[slot] : it->second[kEntitySlot];
        return name ? *name : std::string();
    }

    void add(EntityId id, std::size_t slot, Json base, Json current, Json proposed, std::string message = {}) {
        const std::string by = writer(id, slot);
        if (message.empty()) {
            message = std::format("{} of {} was changed by session '{}'", slot_name(slot), to_string(id), by);
        }
        Json got = Json::make_object();
        got.set("entity", to_string(id)).set("component", slot_name(slot)).set("session", by);
        if (const auto path = engine.authored.path(id)) got.set("path", *path);
        got.set("base", std::move(base)).set("current", std::move(current)).set("proposed", std::move(proposed));
        std::string at = std::format("{}.{}", to_string(id), slot_name(slot));
        add_error(errors, {.code = ErrorCode::conflict,
                           .message = std::move(message),
                           .path = std::move(at),
                           .hint = hint,
                           .retryable = retryable,
                           .detail = std::move(got)});
    }

    // Something the transaction was told is no longer so.
    void stale(std::string message, std::string path, Json got = {}) {
        Error error{.code = ErrorCode::conflict, .message = std::move(message), .path = std::move(path),
                    .hint = hint, .retryable = retryable};
        if (!got.is_null()) error.detail = std::move(got);
        add_error(errors, std::move(error));
    }
};

// Applies deltas already checked for conflicts, as one commit by the caller's session.
Result<std::uint64_t> apply_deltas(Call& call, std::vector<Delta> deltas, const std::string& label,
                                   const std::string& kind, Reply& reply) {
    Engine::Impl& engine = call.engine;
    std::erase_if(deltas, [](const Delta& d) { return d.before == d.after; });
    std::vector<EntityRecord> upserts, previous;
    std::vector<EntityId> removals, created;
    for (const Delta& d : deltas) {
        if (d.after) upserts.push_back(*d.after);
        else removals.push_back(d.id);
        if (d.before) previous.push_back(*d.before);
        else created.push_back(d.id);
    }
    // Capacity first: below, every refusal means the scene no longer fits the change. (World::apply
    // calls a cycle limit_exceeded, so its code cannot tell the two apart.)
    if (created.size() > removals.size() &&
        engine.scratch.size() + created.size() - removals.size() > engine.options.max_entities) {
        return fail(ErrorCode::limit_exceeded,
                    std::format("a scene holds at most {} entities", engine.options.max_entities));
    }
    // Try on the scratch world first: names, cycles and depth are only checkable as a whole.
    if (auto tried = engine.scratch.apply(upserts, removals); !tried) {
        Errors errors = std::move(tried.error());
        for (Error& e : errors) {
            e.code = ErrorCode::conflict;
            e.message = "conflicts with the current scene: " + e.message;
            e.retryable = true;
        }
        return fail(std::move(errors));
    }
    const auto undo_scratch = [&] {
        if (!engine.scratch.apply(previous, created)) engine.scratch = engine.authored.fork();
    };
    if (auto allowed = engine.check_scopes(call.session, engine.scratch, deltas); !allowed) {
        undo_scratch();
        return fail(std::move(allowed.error()));
    }
    auto entry = engine.commit(std::move(deltas), call.session.session, label, kind, false, reply);
    if (!entry) undo_scratch();
    return entry;
}

// ---- Transactions ----

Result<Reply> begin(Call& call) {
    Engine::Impl& engine = call.engine;
    if (engine.transactions.size() >= engine.options.max_transactions) {
        return fail({.code = ErrorCode::limit_exceeded,
                     .message = std::format("at most {} transactions may be open", engine.options.max_transactions),
                     .retryable = true});
    }
    const bool narrow = !unrestricted(call.session.scopes);
    if (narrow) {
        // Narrow sessions, whatever names they take, leave half the slots to the others.
        std::size_t theirs = 0, mine = 0;
        for (const auto& [id, t] : engine.transactions) {
            theirs += t->by_narrow;
            mine += t->by_narrow && t->session == call.session.session;
        }
        if (theirs >= engine.options.max_transactions / 2 || mine >= engine.options.max_transactions / 4) {
            return fail({.code = ErrorCode::limit_exceeded,
                         .message = std::format("a session limited to part of the scene may have {} transactions open, "
                                                "and all such sessions together {}",
                                                engine.options.max_transactions / 4, engine.options.max_transactions / 2),
                         .retryable = true});
        }
    }
    auto txn = std::make_unique<Txn>();
    txn->by_narrow = narrow;
    txn->id = std::format("t_{}", engine.next_txn++);
    txn->session = call.session.session;
    txn->label = text_of(call.args, "label");
    txn->connection = call.connection;
    txn->base = engine.authored.fork();
    txn->overlay = engine.authored.fork();
    txn->base_revision = engine.revision();
    txn->last_used = Clock::now();
    Reply reply;
    reply.result.set("txn", txn->id).set("base_revision", txn->base_revision);
    engine.transactions.emplace(txn->id, std::move(txn));
    return reply;
}

Result<std::map<std::string, std::unique_ptr<Txn>>::iterator> owned(Call& call) {
    const std::string id = text_of(call.args, "txn");
    const auto it = call.engine.transactions.find(id);
    if (it == call.engine.transactions.end()) {
        const bool was = std::ranges::find(call.engine.expired, id) != call.engine.expired.end();
        return fail({.code = ErrorCode::not_found,
                     .message = was ? "the transaction expired and was rolled back" : "no such transaction",
                     .path = "txn", .got = summarize(Json(id))});
    }
    if (it->second->session != call.session.session) {
        return fail(ErrorCode::permission_denied, "the transaction belongs to session " + it->second->session, "txn");
    }
    return it;
}

Result<Reply> rollback(Call& call) {
    auto it = owned(call);
    if (!it) return fail(std::move(it.error()));
    call.engine.transactions.erase(*it);
    return Reply{};
}

// An entity the two worlds give different answers about, and what each says.
void report_change(Conflicts& conflicts, const World& now, const Query& query, const std::string& args, EntityId id,
                   const World& base, bool was, bool is) {
    std::string by;
    for (EntityId at = id; at && by.empty(); at = now.alive(at) ? now.parent(at) : base.parent(at)) {
        for (std::size_t slot = 0; slot < kSlotCount && by.empty(); ++slot) by = conflicts.writer(at, slot);
    }
    Json got = Json::make_object();
    got.set("entity", to_string(id)).set("component", "query").set("session", by);
    got.set("base", was ? query.row(base, id) : Json()).set("current", is ? query.row(now, id) : Json());
    got.set("proposed", Json()).set("query", *parse_json(args));
    conflicts.stale(std::format("a query this transaction made now answers differently: {} was changed by session '{}'",
                                to_string(id), by),
                    to_string(id) + ".query", std::move(got));
}

// Asks the current world everything the transaction was told, and compares with the world it began on.
Result<void> verify_reads(Call& call, Txn& txn, Conflicts& conflicts) {
    Engine::Impl& engine = call.engine;
    const World& base = txn.base;
    const World& now = engine.authored;
    if (now.revision() == base.revision()) return {};  // nothing has happened since
    if (txn.too_many) {
        conflicts.stale("the transaction read more than can be checked, and the scene has changed since it began", "txn");
        return {};
    }
    for (const std::string& path : txn.paths) {
        if (base.find_path(path) != now.find_path(path)) {
            conflicts.stale(std::format("the path {} no longer names what it did when the transaction used it",
                                        path.substr(0, 200)),
                            "path");
        }
    }
    if (txn.queries.empty() && txn.subtrees.empty() && txn.placements.empty()) return {};

    const scene::SceneDiff difference = scene::diff(base.snapshot(), now.snapshot());
    std::set<EntityId> changed, affected;
    // Whose answers can differ: the changed entities; everything below one whose name, place or
    // transform changed (paths, world positions); and parents whose list of children changed.
    const auto below = [&](const World& world, EntityId id) {
        if (!world.alive(id) || affected.size() >= now.size() + base.size()) return;
        for (const EntityId each : subtree(world, id)) affected.insert(each);
    };
    const auto note = [&](EntityId id, const EntityRecord* before, const EntityRecord* after) {
        changed.insert(id);
        affected.insert(id);
        const EntityId from = before ? before->parent : EntityId{}, to = after ? after->parent : EntityId{};
        if (from != to || !before || !after) {
            if (from) affected.insert(from);
            if (to) affected.insert(to);
        }
        const auto differs = [&](ComponentType type) {
            const ComponentValue* a = before ? component_in(*before, type) : nullptr;
            const ComponentValue* b = after ? component_in(*after, type) : nullptr;
            return (a == nullptr) != (b == nullptr) || (a && *a != *b);
        };
        if (from != to || differs(ComponentType::name) || differs(ComponentType::transform)) {
            below(base, id);
            below(now, id);
        }
    };
    for (const EntityRecord& r : difference.added) note(r.id, nullptr, &r);
    for (const EntityRecord& r : difference.removed) note(r.id, &r, nullptr);
    const scene::Snapshot before = base.snapshot(), after = now.snapshot();
    for (const scene::EntityChange& c : difference.changed) note(c.id, before.find(c.id), after.find(c.id));
    if (affected.empty()) return {};

    for (const EntityId root : txn.subtrees) {
        for (const World* world : {&base, &now}) {
            if (!world->alive(root)) continue;
            for (const EntityId each : subtree(*world, root)) {
                if (changed.contains(each)) {
                    conflicts.stale(std::format("{}, which this transaction copied, has since changed", to_string(each)),
                                    to_string(each));
                    break;
                }
            }
        }
    }
    for (const EntityId id : txn.placements) {
        const auto was = base.world_transform(id), is = now.world_transform(id);
        if (was.has_value() != is.has_value() || (was && !std::equal(std::begin(was->m), std::end(was->m),
                                                                      std::begin(is->m)))) {
            conflicts.stale(std::format("{} has moved since this transaction placed something relative to it",
                                        to_string(id)),
                            to_string(id) + ".Transform");
        }
    }

    if (affected.size() * txn.queries.size() > kMaxQueryChecks) {
        conflicts.stale("too much has changed since the transaction began to check what it read", "txn");
        return {};
    }
    std::size_t checked = 0;
    for (const std::string& text : txn.queries) {
        const auto args = parse_json(text);
        if (!args) continue;
        auto parsed = Query::parse(*args, engine.options.max_page);
        if (parsed) parsed->mesh_bounds = [&engine](std::string_view reference) { return mesh_bounds(engine, reference); };
        if (!parsed) continue;  // it was refused then, so it told nothing
        const Query& q = *parsed;
        const auto resolved = [&](const World& world) {
            std::set<EntityId> out;
            for (const std::string& each : q.ids) {
                if (auto id = world.resolve(each)) out.insert(*id);
            }
            return out;
        };
        const std::set<EntityId> then_ids = resolved(base), now_ids = resolved(now);
        const auto in = [&](const World& world, const std::set<EntityId>& ids, EntityId id) {
            return world.alive(id) && (!q.by_id || ids.contains(id)) && q.matches(world, id);
        };
        // The answer is a count and a page. It differs if the count of matches does, before or
        // after the cursor, or if anything on the page does.
        std::vector<std::pair<EntityId, std::pair<bool, bool>>> suspects;
        std::ptrdiff_t balance = 0, balance_after = 0;
        for (const EntityId id : affected) {
            if (++checked % 1024 == 0) {
                if (auto live = call.checkpoint(); !live) return live;
            }
            const bool was = in(base, then_ids, id), is = in(now, now_ids, id);
            if (!was && !is) continue;
            balance += (is ? 1 : 0) - (was ? 1 : 0);
            if (id > q.after) balance_after += (is ? 1 : 0) - (was ? 1 : 0);
            if (!q.count_only && id > q.after && (was != is || q.row(base, id) != q.row(now, id))) {
                suspects.push_back({id, {was, is}});
            }
        }
        if (balance != 0 || balance_after != 0) {
            for (const EntityId id : affected) {
                const bool was = in(base, then_ids, id), is = in(now, now_ids, id);
                if (was != is) {
                    report_change(conflicts, now, q, text, id, base, was, is);
                    break;
                }
            }
            continue;
        }
        if (suspects.empty()) continue;
        // Find where the page ended. Rows past it were never shown.
        std::vector<EntityId> candidates = q.by_id ? std::vector<EntityId>(then_ids.begin(), then_ids.end())
                                                   : base.query(q.with);
        std::size_t shown = 0;
        EntityId last{UINT64_MAX};
        for (const EntityId id : candidates) {
            if (id <= q.after || !q.matches(base, id)) continue;
            if (++shown == q.limit) {
                last = id;
                break;
            }
        }
        for (const auto& [id, state] : suspects) {
            if (id <= last) {
                report_change(conflicts, now, q, text, id, base, state.first, state.second);
                break;
            }
        }
    }
    return {};
}

Result<Reply> commit(Call& call) {
    Engine::Impl& engine = call.engine;
    auto it = owned(call);
    if (!it) return fail(std::move(it.error()));
    Conflicts conflicts{.engine = engine, .hint = kClosed, .retryable = false};
    Conflicts reads = conflicts;  // reported after the writes, which say more
    // A commit that runs out of time or is cancelled while checking leaves the transaction open.
    if (auto checked = verify_reads(call, *(*it)->second, reads); !checked) return fail(std::move(checked.error()));
    // Whatever happens next, this transaction is finished.
    const std::unique_ptr<Txn> txn = std::move((*it)->second);
    engine.transactions.erase(*it);

    const World& now = engine.authored;
    std::vector<Delta> deltas;
    const auto created_here = [&](EntityId id) {
        const auto found = txn->touched.find(id);
        return found != txn->touched.end() && !found->second.before;
    };
    for (const auto& [id, t] : txn->touched) {
        const std::uint32_t used = t.written | t.read;
        if (!used) continue;
        const std::optional<EntityRecord> proposed = txn->overlay.record(id);
        if (!t.before) {  // created here
            if (!proposed) continue;
            if (proposed->parent && !now.alive(proposed->parent) && !created_here(proposed->parent)) {
                conflicts.add(proposed->parent, kEntitySlot, Json("alive"), Json(), Json("a parent of " + to_string(id)),
                              "the parent " + to_string(proposed->parent) + " no longer exists");
            }
            deltas.push_back({id, std::nullopt, proposed});
            continue;
        }
        std::optional<EntityRecord> current = now.record(id);
        if (!current) {
            conflicts.add(id, kEntitySlot, slot_value(t.before, kEntitySlot), Json(),
                          slot_value(proposed, kEntitySlot));
            continue;
        }
        const bool destroys = (t.written & bit(kEntitySlot)) && !proposed;
        const std::uint32_t check = destroys ? ~0u : used;
        for (std::size_t i = 0; i < kComponentTypeCount; ++i) {
            if ((check & bit(i)) && now.component_version(id, static_cast<ComponentType>(i)) !=
                                       txn->base.component_version(id, static_cast<ComponentType>(i))) {
                conflicts.add(id, i, slot_value(t.before, i), slot_value(current, i), slot_value(proposed, i));
            }
        }
        if ((check & bit(kParentSlot)) && now.structure_version(id) != txn->base.structure_version(id)) {
            conflicts.add(id, kParentSlot, slot_value(t.before, kParentSlot), slot_value(current, kParentSlot),
                          slot_value(proposed, kParentSlot));
        }
        if (destroys) {
            for (const EntityId child : now.children(id)) {
                const auto found = txn->touched.find(child);
                if (found == txn->touched.end() || !found->second.before) {
                    conflicts.add(child, kParentSlot, Json(), Json(to_string(id)), Json(),
                                  std::format("{} was put under {}, which this transaction destroys",
                                              to_string(child), to_string(id)));
                }
            }
            deltas.push_back({id, std::move(current), std::nullopt});
            continue;
        }
        if (!t.written || !proposed) continue;
        EntityRecord merged = *current;
        for (std::size_t i = 0; i < kComponentTypeCount; ++i) {
            if (!(t.written & bit(i))) continue;
            const auto type = static_cast<ComponentType>(i);
            put_component(merged, type, component_in(*proposed, type));
        }
        if (t.written & bit(kParentSlot)) {
            merged.parent = proposed->parent;
            if (merged.parent && !now.alive(merged.parent) && !created_here(merged.parent)) {
                conflicts.add(merged.parent, kEntitySlot, Json("alive"), Json(), Json("a parent of " + to_string(id)),
                              "the parent " + to_string(merged.parent) + " no longer exists");
            }
        }
        deltas.push_back({id, std::move(current), std::move(merged)});
    }
    std::ranges::move(reads.errors, std::back_inserter(conflicts.errors));
    if (!conflicts.errors.empty()) return fail(std::move(conflicts.errors));

    Reply reply;
    std::string label = text_of(call.args, "label");
    if (label.empty()) label = txn->label.empty() ? "transaction " + txn->id : txn->label;
    auto entry = apply_deltas(call, std::move(deltas), label, "commit", reply);
    if (!entry) {
        for (Error& e : entry.error()) {
            if (e.code != ErrorCode::conflict) continue;
            e.hint = kClosed;
            e.retryable = false;
        }
        return fail(std::move(entry.error()));
    }
    if (*entry) {
        engine.histories[call.session.session].undo.push_back(*entry);
        engine.histories[call.session.session].redo.clear();
        reply.result.set("entry", *entry);
    }
    return reply;
}

// ---- Undo and redo ----

// Reapplies (redo) or reverses (undo) a journal entry, refusing if what it left has since changed.
Result<Reply> replay(Call& call, bool redo) {
    Engine::Impl& engine = call.engine;
    SessionHistory& history = engine.histories[call.session.session];
    std::uint64_t number = 0;
    if (const Json* v = call.args.find("entry")) {
        number = static_cast<std::uint64_t>(*v->as_number());
    } else {
        const auto& stack = redo ? history.redo : history.undo;
        if (stack.empty()) {
            return fail(ErrorCode::not_found, std::format("this session has nothing to {}", redo ? "redo" : "undo"));
        }
        number = stack.back();
    }
    JournalEntry* entry = engine.find_entry(number);
    if (!entry || (entry->kind == "undo" || entry->kind == "redo")) {
        return fail(ErrorCode::not_found, "no such change in the history (undo and redo refer to the original entry)",
                    "entry");
    }
    if (entry->undone != redo) {
        return fail(ErrorCode::invalid_value, redo ? "that change has not been undone" : "that change is already undone",
                    "entry");
    }

    const World& now = engine.authored;
    Conflicts conflicts{.engine = engine};
    std::vector<Delta> deltas;
    std::set<EntityId> involved;
    for (const Delta& d : entry->deltas) involved.insert(d.id);
    for (const Delta& d : entry->deltas) {
        const std::optional<EntityRecord>& expected = redo ? d.before : d.after;
        const std::optional<EntityRecord>& wanted = redo ? d.after : d.before;
        std::optional<EntityRecord> current = now.record(d.id);
        if (!expected) {
            if (current) {
                conflicts.add(d.id, kEntitySlot, Json(), slot_value(current, kEntitySlot),
                              slot_value(wanted, kEntitySlot));
            } else {
                deltas.push_back({d.id, std::nullopt, wanted});
            }
            continue;
        }
        if (!current) {
            conflicts.add(d.id, kEntitySlot, slot_value(expected, kEntitySlot), Json(),
                          slot_value(wanted, kEntitySlot));
            continue;
        }
        std::optional<EntityRecord> target = wanted;
        const auto compare = [&](std::size_t slot) {
            conflicts.add(d.id, slot, slot_value(expected, slot), slot_value(current, slot), slot_value(wanted, slot));
        };
        if (wanted) target = current;
        for (std::size_t i = 0; i < kComponentTypeCount; ++i) {
            const auto type = static_cast<ComponentType>(i);
            const ComponentValue* e = component_in(*expected, type);
            const ComponentValue* w = wanted ? component_in(*wanted, type) : nullptr;
            // Destroying needs the whole entity unchanged; otherwise only what the entry changed.
            const bool relevant = !wanted || (e == nullptr) != (w == nullptr) || (e && *e != *w);
            if (!relevant) continue;
            const ComponentValue* c = component_in(*current, type);
            if ((e == nullptr) != (c == nullptr) || (e && *e != *c)) compare(i);
            else if (wanted) put_component(*target, type, w);
        }
        if (!wanted || expected->parent != wanted->parent) {
            if (current->parent != expected->parent) compare(kParentSlot);
            else if (wanted) target->parent = wanted->parent;
        }
        if (!wanted) {
            for (const EntityId child : now.children(d.id)) {
                if (!involved.contains(child)) {
                    conflicts.add(child, kParentSlot, Json(), Json(to_string(d.id)), Json(),
                                  std::format("{} has since been put under {}", to_string(child), to_string(d.id)));
                }
            }
        }
        deltas.push_back({d.id, std::move(current), std::move(target)});
    }
    if (!conflicts.errors.empty()) return fail(std::move(conflicts.errors));

    Reply reply;
    const std::string label = std::format("{} of #{} ({})", redo ? "redo" : "undo", number, entry->label);
    const std::string owner = entry->session;
    auto done = apply_deltas(call, std::move(deltas), label, redo ? "redo" : "undo", reply);
    if (!done) return fail(std::move(done.error()));
    if (JournalEntry* again = engine.find_entry(number)) {
        again->undone = !redo;
        for (auto& [name, each] : engine.histories) {
            std::erase(each.undo, number);
            std::erase(each.redo, number);
        }
        SessionHistory& mine = engine.histories[call.session.session];
        (redo ? mine.undo : mine.redo).push_back(number);
    }
    reply.result.set("entry", number).set("by", owner);
    return reply;
}

Result<Reply> undo(Call& call) { return replay(call, false); }
Result<Reply> redo(Call& call) { return replay(call, true); }

Result<Reply> history(Call& call) {
    const std::string session = text_of(call.args, "session");
    std::size_t limit = 20;
    if (const Json* v = call.args.find("limit")) limit = static_cast<std::size_t>(*v->as_number());
    std::uint64_t before = UINT64_MAX;
    if (const Json* v = call.args.find("before")) before = static_cast<std::uint64_t>(*v->as_number());
    Json entries = Json::make_array();
    const auto& journal = call.engine.journal;
    for (auto it = journal.rbegin(); it != journal.rend() && entries.as_array()->size() < limit; ++it) {
        if (it->number >= before || (!session.empty() && it->session != session)) continue;
        std::size_t created = 0, destroyed = 0, changed = 0;
        Json ids = Json::make_array();
        for (const Delta& d : it->deltas) {
            if (!d.before) ++created;
            else if (!d.after) ++destroyed;
            else ++changed;
            if (ids.as_array()->size() < 20) ids.push(to_string(d.id));
        }
        Json out = Json::make_object();
        out.set("entry", it->number).set("session", it->session).set("label", it->label).set("kind", it->kind);
        out.set("revision", it->revision);
        out.set("time_ms",
                std::chrono::duration_cast<std::chrono::milliseconds>(it->time.time_since_epoch()).count());
        out.set("created", created).set("changed", changed).set("destroyed", destroyed).set("undone", it->undone);
        out.set("entities", std::move(ids));
        entries.push(std::move(out));
    }
    Reply reply;
    reply.result.set("entries", std::move(entries));
    return reply;
}

// ---- Snapshots ----

Result<scene::Snapshot> snapshot_named(Call& call, const std::string& name, const std::string& path) {
    if (name == "current") return call.engine.authored.snapshot();
    const auto it = call.engine.snapshots.find(name);
    if (it == call.engine.snapshots.end()) return fail(ErrorCode::not_found, "no such snapshot", path);
    return it->second.snapshot;
}

Result<Reply> snapshot_create(Call& call) {
    Engine::Impl& engine = call.engine;
    const std::string name = text_of(call.args, "name");
    if (name.empty() || name.size() > 128 || name == "current") {
        return fail(ErrorCode::invalid_value, "a snapshot name is 1 to 128 bytes and not \"current\"", "name");
    }
    if (engine.snapshots.contains(name)) return fail(ErrorCode::invalid_value, "a snapshot has this name", "name");
    if (engine.snapshots.size() >= engine.options.max_snapshots) {
        return fail(ErrorCode::limit_exceeded, "too many snapshots; delete one", "name");
    }
    const bool narrow = !unrestricted(call.session.scopes);
    if (narrow) {
        std::size_t theirs = 0, mine = 0;
        for (const auto& [each, kept] : engine.snapshots) {
            theirs += kept.by_narrow;
            mine += kept.by_narrow && kept.owner == call.session.session;
        }
        if (theirs >= engine.options.max_snapshots / 2 || mine >= engine.options.max_snapshots / 8) {
            return fail(ErrorCode::limit_exceeded,
                        std::format("a session limited to part of the scene may keep {} snapshots, and all such sessions "
                                    "together {}; delete one of yours",
                                    engine.options.max_snapshots / 8, engine.options.max_snapshots / 2),
                        "name");
        }
    }
    engine.snapshots.emplace(name, Engine::Impl::Kept{engine.authored.snapshot(), call.session.session, narrow});
    Reply reply;
    reply.result.set("name", name).set("entities", engine.authored.size());
    return reply;
}

Result<Reply> snapshot_list(Call& call) {
    Json list = Json::make_array();
    for (const auto& [name, kept] : call.engine.snapshots) {
        list.push(Json(Json::Object{{"name", name}, {"entities", kept.snapshot.size()}, {"session", kept.owner}}));
    }
    Reply reply;
    reply.result.set("snapshots", std::move(list));
    return reply;
}

Result<Reply> snapshot_delete(Call& call) {
    const auto it = call.engine.snapshots.find(text_of(call.args, "name"));
    if (it == call.engine.snapshots.end()) return fail(ErrorCode::not_found, "no such snapshot", "name");
    // A name can be claimed by anyone, so it is not enough to reach what the unrestricted made.
    if (!unrestricted(call.session.scopes) && !(it->second.by_narrow && it->second.owner == call.session.session)) {
        return fail(ErrorCode::permission_denied,
                    "a session limited to part of the scene may delete only its own snapshots; this one is " +
                        it->second.owner + "'s",
                    "name");
    }
    call.engine.snapshots.erase(it);
    return Reply{};
}

Result<Reply> snapshot_diff(Call& call) {
    auto from = snapshot_named(call, text_of(call.args, "from"), "from");
    if (!from) return fail(std::move(from.error()));
    const std::string to_name = text_of(call.args, "to");
    auto to = snapshot_named(call, to_name.empty() ? "current" : to_name, "to");
    if (!to) return fail(std::move(to.error()));
    scene::SceneDiff difference = scene::diff(*from, *to);
    const std::size_t added = difference.added.size(), removed = difference.removed.size(),
                      changed = difference.changed.size();
    constexpr std::size_t kShown = 200;
    if (added > kShown) difference.added.resize(kShown);
    if (removed > kShown) difference.removed.resize(kShown);
    if (changed > kShown) difference.changed.resize(kShown);
    Reply reply;
    reply.result.set("added_total", added).set("removed_total", removed).set("changed_total", changed);
    reply.result.set("diff", scene::to_json(difference));
    return reply;
}

Result<Reply> snapshot_restore(Call& call) {
    Engine::Impl& engine = call.engine;
    const std::string name = text_of(call.args, "name");
    auto target = snapshot_named(call, name, "name");
    if (!target) return fail(std::move(target.error()));
    const scene::Snapshot current = engine.authored.snapshot();
    const scene::SceneDiff difference = scene::diff(current, *target);
    std::vector<Delta> deltas;
    for (const EntityRecord& r : difference.removed) deltas.push_back({r.id, r, std::nullopt});
    for (const EntityRecord& r : difference.added) deltas.push_back({r.id, std::nullopt, r});
    for (const scene::EntityChange& c : difference.changed) deltas.push_back({c.id, *current.find(c.id), *target->find(c.id)});
    Reply reply;
    auto entry = apply_deltas(call, std::move(deltas), "restore " + name, "restore", reply);
    if (!entry) return fail(std::move(entry.error()));
    if (*entry) {
        engine.histories[call.session.session].undo.push_back(*entry);
        engine.histories[call.session.session].redo.clear();
        reply.result.set("entry", *entry);
    }
    return reply;
}

}  // namespace

void register_txn_commands(Registry& registry) {
    using namespace shape;
    const Field txn{"txn", string("Transaction ID from txn.begin"), true};
    const Field entry{"entry", integer("Journal entry; default: this session's latest", 1)};
    registry.add({.name = "txn.begin",
                  .doc = "Open a private copy of the scene. Pass the returned txn with later calls; nobody else sees "
                         "the changes until txn.commit. Idle transactions expire and a lost connection rolls them back.",
                  .kind = CommandKind::mutation, .args = object({{"label", string("Shown in history", 256)}}),
                  .result = object({{"txn", string("")}, {"base_revision", integer("")}}),
                  .permission = "scene.write", .handler = &begin});
    registry.add({.name = "txn.commit",
                  .doc = "Publish a transaction. Fails with conflict, changing nothing, if anything it read or wrote "
                         "was changed by others. The transaction is closed either way.",
                  .kind = CommandKind::mutation, .args = object({txn, {"label", string("Shown in history", 256)}}),
                  .result = object({{"entry", integer("Journal entry, for txn.undo")}}),
                  .permission = "scene.write", .undoable = true, .handler = &commit});
    registry.add({.name = "txn.rollback", .doc = "Discard a transaction.", .kind = CommandKind::mutation,
                  .args = object({txn}), .permission = "scene.write", .handler = &rollback});
    registry.add({.name = "txn.undo",
                  .doc = "Reverse a committed change as a new commit. Conflicts if it has since been overwritten.",
                  .kind = CommandKind::mutation, .args = object({entry}),
                  .result = object({{"entry", integer("The entry undone")}, {"by", string("Its session")}}),
                  .permission = "scene.write", .handler = &undo});
    registry.add({.name = "txn.redo", .doc = "Reapply an undone change.", .kind = CommandKind::mutation,
                  .args = object({entry}),
                  .result = object({{"entry", integer("The entry redone")}, {"by", string("Its session")}}),
                  .permission = "scene.write", .handler = &redo});
    registry.add({.name = "txn.history", .doc = "Committed changes, newest first, with who made them.",
                  .args = object({{"limit", integer("Default 20", 1, 200)},
                                  {"session", string("Only this session's")},
                                  {"before", integer("Only entries older than this one", 1)}}),
                  .result = object({{"entries", array(map(""), "")}}), .handler = &history});

    const Field name{"name", string("Snapshot name"), true};
    registry.add({.name = "snapshot.create", .doc = "Remember the current authored world under a name.",
                  .kind = CommandKind::mutation, .args = object({name}), .permission = "scene.write",
                  .handler = &snapshot_create});
    registry.add({.name = "snapshot.list", .doc = "Named snapshots.", .handler = &snapshot_list});
    registry.add({.name = "snapshot.delete", .doc = "Forget a snapshot.", .kind = CommandKind::mutation,
                  .args = object({name}), .permission = "scene.write", .handler = &snapshot_delete});
    registry.add({.name = "snapshot.diff", .doc = "What differs between two snapshots, or a snapshot and now.",
                  .args = object({{"from", string("Snapshot name"), true},
                                  {"to", string("Snapshot name, or \"current\" (default)")}}),
                  .handler = &snapshot_diff});
    registry.add({.name = "snapshot.restore", .doc = "Make the scene equal to a snapshot, as an undoable commit.",
                  .kind = CommandKind::mutation, .args = object({name}), .permission = "scene.write",
                  .undoable = true, .handler = &snapshot_restore});
}

}  // namespace aether::nexus
