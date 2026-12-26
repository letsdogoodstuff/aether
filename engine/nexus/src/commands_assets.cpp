// assets.*: import, registry queries and placing imported models in the scene. The work is engine/assets; imports
// run as its jobs, and their results are swapped in at the tick boundary (assets_tick).

#include "aether/assets/import.h"
#include <atomic>
#include <algorithm>
#include <charconv>
#include <format>
#include <limits>

#include "aether/assets/database.h"
#include "aether/assets/pixels.h"
#include "aether/assets/scene.h"
#include "aether/platform/files.h"
#include "aether/physics/physics.h"
#include "internal.h"
#include "net_system.h"
#include "query.h"
#if defined(AETHER_RENDER)
#include "aether/render/mesh.h"
#include "builtin_names.h"
#endif

namespace aether::nexus {

struct AssetState {
    std::atomic<bool> playing{false};  // imports then make one level at a time; declared first, the jobs read it
    JobSystem jobs;  // before the database, which waits for its jobs when destroyed
    std::unique_ptr<assets::AssetDatabase> db;
    std::set<std::string, std::less<>> shipped{};  // the models and pictures that came with a shipped game
    Clock::time_point next_poll{};
};

namespace {

using assets::AssetDatabase;
using assets::AssetHandle;
using assets::AssetInfo;

constexpr std::chrono::milliseconds kPollEvery{500};
constexpr std::chrono::milliseconds kBusyWake{20};
constexpr std::size_t kMostFileTriangles = 4'000'000;  // of a player's file
constexpr std::size_t kListed = 100;
constexpr double kImportWait = 30;  // seconds, the longest assets.instantiate waits

std::string text(const Json& args, std::string_view key) {
    const Json* v = args.find(key);
    return v && v->as_string() ? *v->as_string() : std::string();
}

// Made by the first command that needs it, so that a project without assets costs nothing.
Result<AssetDatabase*> database(Engine::Impl& engine) {
    if (engine.assets) return engine.assets->db.get();
    assets::DatabaseConfig config{.root = engine.options.project, .release_pixels = true, .slower = engine.options.slower_assets};
    const auto files = player_files_folder(engine.options);
    if (files) config.files = *files;  // else there are none, and game.pick says why
    config.files_cache = player_cache_folder(engine.options);
    config.file_limits.max_triangles = kMostFileTriangles;
    if (engine.options.cooked.empty()) {
        const auto cache = platform::resolve_within(data_directory(engine.options), ".aether/asset_cache");
        if (!cache) return std::unexpected(cache.error());
        config.cache_dir = *cache;
    } else {
        config.cache_dir = engine.options.cooked;
        const auto text = platform::read_file(engine.options.cooked / "index.json", std::size_t{64} << 20);
        if (!text) return std::unexpected(text.error());
        const auto index = parse_json(*text, {.max_bytes = std::size_t{64} << 20});
        if (!index || !index->as_object()) return fail(ErrorCode::invalid_value, "the game's asset index is damaged");
        for (const auto& [path, key] : *index->as_object())
            if (key.as_string()) config.cooked.emplace(path, *key.as_string());
    }
    auto state = std::make_shared<AssetState>();
    state->playing = engine.sim.state == Simulation::State::playing;
    config.limits.one_level_at_a_time = config.file_limits.one_level_at_a_time = &state->playing;
    for (const auto& [path, key] : config.cooked) state->shipped.insert(path);
    auto db = AssetDatabase::open(std::move(config), state->jobs, &engine.logger);
    if (!db) return std::unexpected(std::move(db.error()));
    state->db = std::move(*db);
    engine.assets = std::move(state);
    return engine.assets->db.get();
}

// The path rules of scene.load: inside the project after symlinks, relative to it in the answer.
Result<std::string> project_path(const Engine::Impl& engine, const std::string& given) {
    if (given.empty() || given.size() > 1024) return fail(ErrorCode::invalid_value, "give a path of at most 1024 bytes", "path");
    auto resolved = platform::resolve_within(engine.options.project, given);
    if (!resolved) {
        for (Error& e : resolved.error()) e.path = "path";
        return std::unexpected(std::move(resolved.error()));
    }
    std::filesystem::path path = std::filesystem::path(given).lexically_normal();
    std::error_code ec;
    if (path.is_absolute()) {
        const auto root = std::filesystem::canonical(engine.options.project, ec);
        path = resolved->lexically_relative(root);
    }
    std::string out = path.generic_string();
    while (out.size() > 1 && out.ends_with('/')) out.pop_back();
    return out;
}

}  // namespace

// asset.write, whole or for a part of the project: "asset.write:models/**".
Result<void> may_import(const Connection& session, const std::string& path) {
    for (const std::string& scope : session.scopes) {
        if (scope == "*" || scope == "asset.write" || scope == "asset.write:/**") return {};
        constexpr std::string_view kPrefix = "asset.write:";
        if (!scope.starts_with(kPrefix)) continue;
        std::string_view pattern = std::string_view(scope).substr(kPrefix.size());
        if (pattern.starts_with('/')) pattern.remove_prefix(1);
        if (pattern.ends_with("/**")) {
            pattern.remove_suffix(3);
            if (path == pattern || (path.starts_with(pattern) && path.substr(pattern.size()).starts_with('/'))) return {};
        } else if (path == pattern) {
            return {};
        }
    }
    return fail(Error{.code = ErrorCode::permission_denied,
                      .message = std::format("session '{}' may not import {}", session.session, path.empty() ? "the whole project" : path),
                      .path = "path"});
}

namespace {

std::string id_of(AssetHandle handle) { return std::format("a_{}", handle.value); }

// An asset by ID ("a_3") or reference ("models/helmet.glb#mesh/visor", "asset:" allowed).
Result<AssetInfo> lookup(const AssetDatabase& db, const std::string& given) {
    std::optional<AssetHandle> handle;
    if (given.starts_with("a_")) {
        std::uint64_t value = 0;
        const auto [end, error] = std::from_chars(given.data() + 2, given.data() + given.size(), value);
        if (error == std::errc{} && end == given.data() + given.size()) handle = AssetHandle{value};
    }
    if (!handle) handle = db.find(given);
    if (handle) {
        if (auto info = db.info(*handle)) return std::move(*info);
    }
    return fail(Error{.code = ErrorCode::not_found, .message = "no such asset", .path = "asset", .got = summarize(Json(given)),
                      .hint = "Import it with assets.import, or all files with assets.scan; assets.search lists what there is. "
                              "IDs last as long as the engine runs, references are stable"});
}

Result<std::pair<AssetDatabase*, AssetInfo>> requested_asset(Call& call) {
    auto db = database(call.engine);
    if (!db) return std::unexpected(std::move(db.error()));
    auto info = lookup(**db, text(call.args, "asset"));
    if (!info) return std::unexpected(std::move(info.error()));
    return std::pair{*db, std::move(*info)};
}

Json row(const AssetInfo& a) {
    Json out = Json::make_object();
    out.set("id", id_of(a.handle)).set("ref", a.ref).set("type", to_string(a.type)).set("status", to_string(a.status));
    out.set("triangles", a.triangles).set("memory_bytes", a.memory_bytes).set("warnings", a.warnings.size());
    out.set("importing", a.importing).set("encoding", a.encoding).set("preview", a.preview);
    return out;
}

Result<Reply> asset_import(Call& call) {
    auto path = project_path(call.engine, text(call.args, "path"));
    if (!path) return fail(std::move(path.error()));
    if (auto allowed = may_import(call.session, *path); !allowed) return fail(std::move(allowed.error()));
    std::error_code ec;
    if (!std::filesystem::is_regular_file(call.engine.options.project / *path, ec)) {
        return fail(ErrorCode::not_found, "no such file in the project", "path");
    }
    auto db = database(call.engine);
    if (!db) return fail(std::move(db.error()));
    std::optional<assets::ImportSettings> settings;
    const Json *scale = call.args.find("scale"), *nits = call.args.find("emissive_nits_per_unit"), *compression = call.args.find("compression");
    if (scale || nits || compression) {
        settings = (*db)->settings_of(*path);  // what is not given stays as it was
        if (scale) settings->scale = static_cast<float>(*scale->as_number());
        if (nits) settings->emissive_nits_per_unit = static_cast<float>(*nits->as_number());
        if (compression) {
            const std::string level = *compression->as_string();
            settings->compression = level == "none" ? assets::TextureCompression::none
                                    : level == "slow" ? assets::TextureCompression::slow
                                                      : assets::TextureCompression::fast;
        }
    }
    auto handle = (*db)->request_import(*path, settings);
    if (!handle) {
        for (Error& e : handle.error()) e.path = "path";
        return fail(std::move(handle.error()));
    }
    const auto info = (*db)->info(*handle);
    Reply reply;
    reply.result.set("id", id_of(*handle)).set("ref", info->ref).set("status", to_string(info->status)).set("importing", true);
    for (const assets::Warning& w : info->warnings) {
        if (w.code == "import_settings") reply.warnings.push_back(Json(Json::Object{{"code", w.code}, {"message", w.message}}));
    }
    return reply;
}

Result<Reply> asset_scan(Call& call) {
    std::string directory;
    if (const Json* given = call.args.find("path")) {
        auto path = project_path(call.engine, *given->as_string());
        if (!path) return fail(std::move(path.error()));
        if (*path != ".") directory = std::move(*path);
    }
    if (auto allowed = may_import(call.session, directory); !allowed) return fail(std::move(allowed.error()));
    auto db = database(call.engine);
    if (!db) return fail(std::move(db.error()));
    auto queued = (*db)->request_scan(directory);
    if (!queued) return fail(std::move(queued.error()));
    Json list = Json::make_array();
    for (std::size_t i = 0; i < std::min(queued->size(), kListed); ++i) list.push((*queued)[i]);
    Reply reply;
    reply.result.set("queued", std::move(list)).set("queued_total", queued->size()).set("pending", (*db)->pending());
    return reply;
}

Result<Reply> asset_search(Call& call) {
    auto db = database(call.engine);
    if (!db) return fail(std::move(db.error()));
    assets::AssetQuery query;
    query.limit = std::min<std::size_t>(50, call.engine.options.max_page);
    const auto number = [&](std::string_view key, auto& out) {
        if (const Json* v = call.args.find(key)) out = static_cast<std::remove_reference_t<decltype(out)>>(*v->as_number());
    };
    number("min_triangles", query.min_triangles);
    number("max_triangles", query.max_triangles);
    number("offset", query.offset);
    number("limit", query.limit);
    query.limit = std::min(query.limit, call.engine.options.max_page);
    query.text = text(call.args, "text");
    for (const auto type : {assets::AssetType::model, assets::AssetType::mesh, assets::AssetType::material, assets::AssetType::texture, assets::AssetType::animation}) {
        if (text(call.args, "type") == to_string(type)) query.type = type;
    }
    for (const auto status : {assets::AssetStatus::pending, assets::AssetStatus::ready, assets::AssetStatus::failed,
                              assets::AssetStatus::stale, assets::AssetStatus::removed}) {
        if (text(call.args, "status") == to_string(status)) query.status = status;
    }
    if (const Json* v = call.args.find("with_warnings")) query.with_warnings = *v->as_bool();
    const assets::AssetPage page = (*db)->search(query);
    Json list = Json::make_array();
    for (const AssetInfo& a : page.items) list.push(row(a));
    Reply reply;
    reply.result.set("assets", std::move(list)).set("total", page.total).set("pending", (*db)->pending()).set("encoding", (*db)->encoding()).set("previews", (*db)->previews());
    return reply;
}

// A material's values, with each texture it uses as the asset it is and how this material samples it.
Json material_json(const AssetDatabase& db, const AssetInfo& info, const assets::Model& model, const assets::MaterialData& m) {
    const auto color = [](const Vec3& v) { return Json(Json::Array{v.x, v.y, v.z}); };
    const auto pair = [](const auto& v) { return Json(Json::Array{v.x, v.y}); };
    constexpr std::string_view alpha[] = {"opaque", "mask", "blend"};
    constexpr std::string_view wraps[] = {"repeat", "clamp", "mirror"};
    Json out = Json::make_object();
    out.set("base_color", color(m.base_color)).set("opacity", m.opacity).set("metallic", m.metallic).set("roughness", m.roughness);
    out.set("emissive_color", color(m.emissive_color)).set("emissive_nits", m.emissive_nits);
    out.set("normal_scale", m.normal_scale).set("occlusion_strength", m.occlusion_strength);
    out.set("alpha_mode", alpha[static_cast<std::size_t>(m.alpha_mode)]).set("alpha_cutoff", m.alpha_cutoff);
    out.set("double_sided", m.double_sided).set("unlit", m.unlit).set("ior", m.ior);
    out.set("specular", m.specular).set("specular_color", color(m.specular_color));
    out.set("clearcoat", m.clearcoat).set("clearcoat_roughness", m.clearcoat_roughness);
    out.set("clearcoat_normal_scale", m.clearcoat_normal_scale).set("transmission", m.transmission);
    out.set("thickness", m.thickness).set("attenuation_distance", m.attenuation_distance);
    out.set("attenuation_color", color(m.attenuation_color));
    constexpr std::string_view slots[] = {"base_color", "metallic_roughness", "normal", "emissive", "occlusion", "specular",
                                          "specular_color", "clearcoat", "clearcoat_roughness", "clearcoat_normal",
                                          "transmission", "thickness"};
    Json textures = Json::make_object();
    const auto refs = assets::texture_refs(m);
    static_assert(std::size(slots) == std::tuple_size_v<decltype(refs)>);
    for (std::size_t i = 0; i < refs.size(); ++i) {
        const assets::TextureRef& r = *refs[i];
        if (r.texture < 0 || static_cast<std::size_t>(r.texture) >= model.textures.size()) continue;
        const assets::TextureData& t = model.textures[static_cast<std::size_t>(r.texture)];
        Json entry = Json::make_object();
        for (const std::string& dependency : info.dependencies) {
            const auto handle = db.find(dependency);
            if (handle && db.index_of(*handle) == static_cast<std::uint32_t>(r.texture)) entry.set("ref", dependency);
        }
        entry.set("uv_set", r.uv_set).set("offset", pair(r.offset)).set("scale", pair(r.scale)).set("rotation", r.rotation);
        entry.set("wrap_u", wraps[static_cast<std::size_t>(t.wrap_u)]).set("wrap_v", wraps[static_cast<std::size_t>(t.wrap_v)]);
        entry.set("nearest", t.nearest);
        textures.set(std::string(slots[i]), std::move(entry));
    }
    out.set("textures", std::move(textures));
    return out;
}

// Seconds from the first key to the last, and how many nodes it moves.
std::pair<double, std::size_t> length_of(const assets::AnimationData& clip) {
    float begin = std::numeric_limits<float>::max(), end = 0;
    std::set<std::uint32_t> nodes;
    for (const assets::AnimationChannel& c : clip.channels) {
        if (c.times.empty() || c.path == assets::ChannelPath::weights) continue;
        begin = std::min(begin, c.times.front());
        end = std::max(end, c.times.back());
        nodes.insert(c.node);
    }
    return {nodes.empty() ? 0.0 : std::max(0.0, static_cast<double>(end) - static_cast<double>(begin)), nodes.size()};
}

Result<Reply> asset_inspect(Call& call) {
    auto found = requested_asset(call);
    if (!found) return fail(std::move(found.error()));
    auto& [db, info] = *found;
    Reply reply;
    reply.result = assets::to_json(info);
    reply.result.set("id", id_of(info.handle)).set("importing", info.importing);
    const auto model = db->model(info.handle);
    const auto index = db->index_of(info.handle);
    if (model && index && info.type == assets::AssetType::texture && *index < model->textures.size()) {
        const assets::TextureData& t = model->textures[*index];
        constexpr std::string_view formats[] = {"rgba8", "bc7", "bc5"};
        reply.result.set("texture", Json(Json::Object{{"format", formats[static_cast<std::size_t>(t.format)]},
                                                      {"width", t.mips.empty() ? 0 : t.mips[0].width},
                                                      {"height", t.mips.empty() ? 0 : t.mips[0].height},
                                                      {"mips", t.mips.size()},
                                                      {"srgb", t.srgb}}));
    }
    if (model && index && info.type == assets::AssetType::mesh && *index < model->meshes.size()) {
        const ColliderLevel c = collider_level(model->meshes[*index], 1, physics::kMostRestingTriangles);
        Json collider(Json::Object{{"level", c.level}, {"triangles", c.triangles}, {"error_m", c.error}});
        if (!c.fits) collider.set("none", "no detail level is small enough to collide with: use a box");
        reply.result.set("collider", std::move(collider));
    }
    if (model && index && info.type == assets::AssetType::material && *index < model->materials.size()) {
        reply.result.set("material", material_json(*db, info, *model, model->materials[*index]));
    }
    if (model && index && info.type == assets::AssetType::animation && *index < model->animations.size()) {
        const auto [seconds, moved] = length_of(model->animations[*index]);
        reply.result.set("animation", Json(Json::Object{{"seconds", seconds}, {"joints", moved}}));
    }
    if (model && info.type == assets::AssetType::model && !model->animations.empty()) {
        // What an Animator and a Socket of this model can name.
        std::vector<std::string> names;
        for (const assets::AnimationData& clip : model->animations) names.push_back(clip.name);
        const std::vector<std::string> clip_keys = assets::sub_asset_keys(names), nodes = assets::node_keys(*model);
        const std::vector<bool> moving = assets::moves(*model);
        Json clips = Json::make_array(), joints = Json::make_array();
        for (std::size_t i = 0; i < model->animations.size(); ++i)
            clips.push(Json(Json::Object{{"ref", info.ref + "#animation/" + clip_keys[i]}, {"seconds", length_of(model->animations[i]).first}}));
        for (std::size_t i = 0; i < nodes.size(); ++i)
            if (moving[i]) joints.push(nodes[i]);
        reply.result.set("clips", std::move(clips)).set("joints", std::move(joints));
    }
    return reply;
}

// Which entities of the authored world name the asset, or something inside it.
Result<Reply> asset_dependencies(Call& call) {
    auto found = requested_asset(call);
    if (!found) return fail(std::move(found.error()));
    auto& [db, info] = *found;
    Json files = Json::make_array(), inside = Json::make_array(), used_by = Json::make_array();
    for (const std::string& d : info.dependencies) {
        const auto other = db->find(d);
        const auto what = other ? db->info(*other) : std::nullopt;
        if (what && what->ref != info.ref && d.contains('#')) inside.push(row(*what));
        else files.push(d);
    }
    std::size_t users = 0;
    const scene::Snapshot snapshot = call.engine.authored.snapshot();
    for (const auto& record : snapshot.records()) {
        const std::vector<std::string> refs = assets::references_of(*record);
        const bool uses = std::ranges::any_of(refs, [&](std::string_view ref) {
            if (ref.starts_with("asset:")) ref.remove_prefix(6);
            return ref == info.ref || (ref.starts_with(info.ref) && ref.substr(info.ref.size()).starts_with('#'));
        });
        if (!uses || ++users > kListed) continue;
        Json entity = Json::make_object();
        entity.set("id", to_string(record->id));
        if (const auto path = call.engine.authored.path(record->id)) entity.set("path", *path);
        used_by.push(std::move(entity));
    }
    Reply reply;
    reply.result.set("id", id_of(info.handle)).set("ref", info.ref).set("source", info.source);
    reply.result.set("files", std::move(files)).set("assets", std::move(inside));
    reply.result.set("used_by", std::move(used_by)).set("used_by_total", users);
    return reply;
}

Result<Reply> asset_unused(Call& call) {
    auto db = database(call.engine);
    if (!db) return fail(std::move(db.error()));
    const auto references = assets::asset_references(call.engine.authored.snapshot());
    const std::vector<AssetInfo> unused = (*db)->unused(references);
    const Json* from = call.args.find("offset");
    const std::size_t offset = from ? static_cast<std::size_t>(*from->as_number()) : 0;
    Json list = Json::make_array();
    for (std::size_t i = offset; i < unused.size() && i - offset < call.engine.options.max_page; ++i) list.push(row(unused[i]));
    Reply reply;
    reply.result.set("assets", std::move(list)).set("total", unused.size()).set("pending", (*db)->pending());
    return reply;
}

Result<Reply> asset_duplicates(Call& call) {
    auto db = database(call.engine);
    if (!db) return fail(std::move(db.error()));
    const auto groups = (*db)->duplicates();
    Json list = Json::make_array();
    for (std::size_t g = 0; g < std::min(groups.size(), kListed); ++g) {
        Json group = Json::make_array();
        for (std::size_t i = 0; i < std::min(groups[g].size(), kListed); ++i) group.push(row(groups[g][i]));
        list.push(std::move(group));
    }
    Reply reply;
    reply.result.set("groups", std::move(list)).set("total", groups.size()).set("pending", (*db)->pending());
    return reply;
}

// While the game runs: the model has to be there within this call, or a replay would not place it in the same tick. A
// picked file is there once game.picked says ready; a file of the project that nothing has used yet is imported now.
void have_for_game(Call& call) {
    if (const auto file = want_file(call.engine, text(call.args, "asset"))) await_file(call.engine, *file);
}

Result<Reply> asset_instantiate(Call& call) {
    if (call.script) have_for_game(call);
    auto found = requested_asset(call);
    if (!found) {
        // A file that is there was not imported: say why, instead of "no such asset".
        std::string given = text(call.args, "asset");
        if (given.starts_with("asset:")) given.erase(0, 6);
        if (!given.starts_with("a_") && !given.contains('#')) {
            auto path = project_path(call.engine, given);
            std::error_code ec;
            if (path && std::filesystem::is_regular_file(call.engine.options.project / *path, ec)) {
                if (auto allowed = may_import(call.session, *path); !allowed) return fail(std::move(allowed.error()));
                if (call.dry_run) return fail(ErrorCode::not_found, "the file is not imported yet, and a dry run imports nothing", "asset");
            } else if (path && assets::is_importable(*path)) {
                return fail(ErrorCode::not_found, "there is no file " + *path + " in the project", "asset");
            }
        }
        return fail(std::move(found.error()));
    }
    auto& [db, info] = *found;
    if (info.type != assets::AssetType::model) {
        return fail({.code = ErrorCode::invalid_value, .message = "only a model can be placed; this is a " + std::string(to_string(info.type)),
                     .path = "asset", .hint = "Name the file, without '#', or set MeshRenderer.mesh to a mesh reference"});
    }
    const auto model = db->model(info.handle);
    if (!model) {
        if (info.status == assets::AssetStatus::pending) {
            return fail(Error{.code = ErrorCode::conflict, .message = "the import of " + info.ref + " has not finished in the time waited", .path = "asset",
                              .hint = "It goes on: call assets.instantiate again; assets.inspect shows how far it is", .retryable = true});
        }
        std::string why = info.errors.empty() ? "it has no content" : info.errors.front().message;
        return fail(ErrorCode::not_found, "the model was never imported: " + why, "asset");
    }
    const std::string collider = text(call.args, "collider");
    if (collider == "mesh" && !model->skins.empty()) {
        return fail({.code = ErrorCode::invalid_value, .message = "a mesh collider is for what stands still, and this model has a skeleton",
                     .path = "collider", .hint = "Use \"box\", or a CharacterController for a figure that walks"});
    }
    return mutate(call, "instantiate " + info.ref, "commit", [&, &asset = info](Editor& editor, Reply& reply) -> Result<void> {
        World& world = editor.world();
        EntityId parent{};
        if (const Json* p = call.args.find("parent")) {
            if (call.txn && !parse_entity_id(*p->as_string())) call.txn->record_path(*p->as_string());
            auto resolved = world.resolve(*p->as_string());
            if (!resolved) {
                for (Error& e : resolved.error()) e.path = "parent";
                return std::unexpected(std::move(resolved.error()));
            }
            parent = *resolved;
        }
        std::string name = text(call.args, "name");
        if (name.empty()) {
            const std::vector<EntityId> siblings = world.children(parent);
            const auto taken = [&](const std::string& candidate) {
                return std::ranges::any_of(siblings, [&](EntityId id) {
                    const auto* n = world.get<scene::Name>(id);
                    return n && n->value == candidate;
                });
            };
            name = asset.name;
            for (std::size_t n = 2; taken(name); ++n) name = std::format("{}_{}", asset.name, n);
        }
        // Built apart, then copied through the editor, which has to see every entity.
        World built;
        const auto root = assets::instantiate(built, *model, asset.ref, name);
        if (!root) return std::unexpected(root.error());
        std::optional<assets::Bounds> whole;  // in the model's own space
        if (collider == "box") whole = bounds_in_world(built, *root, [&](std::string_view reference) { return mesh_bounds(call.engine, reference); });
        std::unordered_map<EntityId, EntityId> placed{{EntityId{}, parent}};
        EntityId top{};
        for (const EntityId id : subtree(built, *root)) {
            if (auto going = call.checkpoint(); !going) return going;
            auto record = built.record(id);
            const auto has = [&](auto is) { return std::ranges::any_of(record->components, is); };
            const bool collides = has([](const scene::ComponentValue& c) { return std::holds_alternative<scene::Collider>(c); });
            if (collider == "mesh" && !collides && has([](const scene::ComponentValue& c) { return std::holds_alternative<scene::MeshRenderer>(c); })) {
                record->components.emplace_back(scene::Collider{.shape = scene::ColliderShape::mesh});
            }
            if (whole && !collides && id == *root) {
                const Vec3 a = whole->min, b = whole->max;
                record->components.emplace_back(scene::Collider{
                    .size = {std::max(b.x - a.x, 0.01f), std::max(b.y - a.y, 0.01f), std::max(b.z - a.z, 0.01f)},
                    .offset = {(a.x + b.x) / 2, (a.y + b.y) / 2, (a.z + b.z) / 2}});
            }
            auto made = editor.create(std::move(record->components), placed.at(record->parent));
            if (!made) return std::unexpected(std::move(made.error()));
            placed.emplace(id, *made);
            if (!top) top = *made;
        }
        Json transform = Json::make_object();
        for (const char* field : {"position", "rotation", "scale"}) {
            if (const Json* v = call.args.find(field)) transform.set(field, *v);
        }
        if (!transform.as_object()->empty()) {
            if (auto ok = editor.patch(top, "Transform", transform, ""); !ok) return ok;
        }
        reply.result.set("entity", to_string(top)).set("created_total", placed.size() - 1);
        if (const auto path = world.path(top)) reply.result.set("path", *path);
        if (const auto box = bounds_in_world(world, top, [&](std::string_view reference) { return mesh_bounds(call.engine, reference); }))
            reply.result.set("bounds", box_json(*box));
        return {};
    });
}

}  // namespace

Result<AssetDatabase*> project_assets(Engine::Impl& engine) { return database(engine); }

Result<std::string> want_file(Engine::Impl& engine, std::string given) {
    if (given.starts_with("asset:")) given.erase(0, 6);
    if (given.empty() || given.starts_with("a_") || given.contains('#')) return fail(ErrorCode::invalid_value, "give the file of a model, as models/oak.glb", "asset");
    const auto opened = database(engine);
    if (!opened) return std::unexpected(opened.error());
    AssetDatabase& db = **opened;
    if (db.find(given)) return given;
    if (!player_image_file(engine.options, given) && !given.starts_with(assets::kFilePrefix)) {
        auto path = project_path(engine, given);
        if (!path) return path;
        given = std::move(*path);
        if (db.find(given)) return given;
        if (!assets::is_importable(given)) return fail(ErrorCode::invalid_value, "this is not the file of a model", "asset");
        // A shipped game has its models without their sources.
        std::error_code ec;
        if (engine.options.cooked.empty() ? !std::filesystem::is_regular_file(engine.options.project / given, ec) : !engine.assets->shipped.contains(given))
            return fail(ErrorCode::not_found, "there is no such file in the project", "asset");
    }
    if (auto asked = db.request_import(given); !asked) return std::unexpected(std::move(asked.error()));
    return given;
}

std::string import_problem(const Engine::Impl& engine, std::string_view file) {
    const AssetDatabase* db = engine.asset_database();
    const auto handle = db ? db->find(file) : std::nullopt;
    const auto info = handle ? db->info(*handle) : std::nullopt;
    if (info && (info->importing || db->model(*handle))) return {};
    return info && !info->errors.empty() ? info->errors.front().message : "it has no content";
}

void Engine::Impl::apply_imports() {
    if (!assets) return;
    const auto events = assets->db->apply_completed();
    if (events.empty()) return;
    ++assets_version;
    // Only standing still ends a wait: a slow disk that goes on delivering is waited for.
    if (!std::ranges::all_of(events, &assets::ImportEvent::textures_encoded)) {
        file_came = Clock::now();
        sim.waited = {};
        sim.undrawn_until = file_came + options.asset_wait;
        if (sim.loading_until) sim.loading_until = file_came + options.asset_wait;
    }
    // The run goes on with what it was going without: from here on it is another one than it would have been.
    for (std::size_t i = 0, count = sim.without.size(); i < count; ++i) {
        const Simulation::Without one = sim.without[i];
        const bool last = std::ranges::none_of(sim.without.begin() + static_cast<std::ptrdiff_t>(i) + 1, sim.without.end(), [&](const auto& w) { return w.file == one.file; });
        const auto handle = assets->db->find(one.file);
        if (one.problem.empty() || !last || !handle || !assets->db->model(*handle)) continue;
        logger.log(LogLevel::warn, "assets", std::format("{} has come after all: the simulation has it from tick {} on", one.file, sim.tick + 1));
        sim.without.push_back({.at = sim.tick + (ticking ? 0 : 1), .file = one.file, .problem = {}});
    }
}

void Engine::Impl::assets_tick(Clock::time_point now) {
    if (!assets) return;
    assets->playing = sim.state == Simulation::State::playing;
    apply_imports();
    picks_tick();
    if (now >= assets->next_poll) {
        assets->next_poll = now + kPollEvery;
        assets->db->poll_files();
    }
}

std::optional<assets::Bounds> mesh_bounds(const Engine::Impl& engine, std::string_view reference) {
    if (reference.starts_with(kMadePrefix)) {
        const auto it = engine.sim.meshes.find(reference);
        return it != engine.sim.meshes.end() ? std::optional(it->second.bounds) : std::nullopt;
    }
#if defined(AETHER_RENDER)
    if (const auto builtin = render::builtin_mesh(reference)) {
        const render::Bounds& b = builtin->bounds();
        return assets::Bounds{b.min, b.max};
    }
#endif
    const AssetDatabase* db = engine.asset_database();
    if (!db) return std::nullopt;
    const auto handle = db->find(reference);
    const auto info = handle ? db->info(*handle) : std::nullopt;
    const auto content = handle ? db->model(*handle) : nullptr;
    const auto index = handle ? db->index_of(*handle) : std::nullopt;
    if (!info || info->type != assets::AssetType::mesh || !content || !index || *index >= content->meshes.size()) return std::nullopt;
    return content->meshes[*index].bounds;
}

bool Engine::Impl::await_import(std::uint64_t connection_id, const Json& request, const std::atomic<bool>* cancelled, std::function<void(bool)> run) {
    if (std::this_thread::get_id() != owner) return false;
    const Json *cmd = request.find("cmd"), *args = request.find("args");
    if (!cmd || !cmd->as_string() || *cmd->as_string() != "assets.instantiate" || !args || !args->as_object()) return false;
    std::string given = text(*args, "asset");
    if (given.starts_with("asset:")) given.erase(0, 6);
    if (given.empty() || given.starts_with("a_") || given.contains('#')) return false;
    const auto opened = database(*this);
    if (!opened) return false;  // the command says what is wrong
    AssetDatabase* db = *opened;
    const auto pending = [](const AssetDatabase& in, const std::string& name) {
        const auto handle = in.find(name);
        const auto info = handle ? in.info(*handle) : std::nullopt;
        return info && info->status == assets::AssetStatus::pending;
    };
    if (!db->find(given)) {
        const Json* dry = request.find("dry_run");
        if (dry && dry->as_bool() && *dry->as_bool()) return false;
        const auto path = project_path(*this, given);
        std::error_code ec;
        if (!path || !assets::is_importable(*path) || !std::filesystem::is_regular_file(options.project / *path, ec)) return false;
        if (!may_import(connection(connection_id), *path) || !db->request_import(*path)) return false;
        given = *path;
    }
    if (!pending(*db, given)) return false;
    connection(connection_id);  // so that a disconnect during the wait is seen
    double seconds = kImportWait;
    if (const Json* limit = args->find("wait_limit_s"); limit && limit->as_number()) seconds = std::clamp(*limit->as_number(), 0.0, kImportWait);
    std::chrono::milliseconds timeout = options.command_timeout;
    if (const Json* v = request.find("timeout_ms"); v && v->as_number()) timeout = std::chrono::milliseconds(static_cast<std::int64_t>(std::clamp(*v->as_number(), 0.0, 3'600'000.0)));
    // Some of the command's own time must be left for placing it.
    const auto until = Clock::now() + std::min(std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(seconds)), Clock::duration(timeout) * 3 / 4);
    waiting.push_back([this, connection_id, given, until, cancelled, pending, run = std::move(run)](Clock::time_point now) {
        const bool stop = cancelled && cancelled->load(std::memory_order_relaxed);
        if (!stop && now < until && pending(*assets->db, given)) return false;
        run(!connections.contains(connection_id));
        return true;
    });
    return true;
}

bool Engine::assets_loading() const { return (impl_->assets && impl_->assets->db->pending() != 0) || impl_->picks_importing(); }

const AssetDatabase* Engine::Impl::asset_database() const { return assets ? assets->db.get() : nullptr; }

namespace {
// The file a reference names ("asset:models/a.glb#mesh/x"), or empty if it names none, such as a built-in shape.
std::string source_file(std::string_view reference) {
    if (reference.starts_with("asset:")) reference.remove_prefix(6);
    std::string path = std::filesystem::path(reference.substr(0, reference.find('#'))).lexically_normal().generic_string();
    return assets::is_importable(path) ? path : std::string();
}
}  // namespace

namespace {
void request_files(Engine::Impl& engine, const std::vector<std::string>& references) {
    for (const std::string& reference : references) {
        const std::string path = source_file(reference);
        if (path.empty()) continue;
        const auto db = database(engine);
        if (!db) return;
        // A path that leaves the project is refused here; asset_issues says so.
        if (!(*db)->find(path)) (void)(*db)->request_import(path);
    }
}
}  // namespace

namespace {
using Files = std::set<std::string>;

void add_file(Files& files, const std::string& reference) {
    if (std::string path = source_file(reference); !path.empty()) files.insert(std::move(path));
}

void files_of_collider(const World& world, EntityId id, Files& files) {
    const auto* c = world.get<scene::Collider>(id);
    if (!c || c->shape != scene::ColliderShape::mesh) return;
    if (!c->mesh.empty()) add_file(files, c->mesh);
    else if (const auto* renderer = world.get<scene::MeshRenderer>(id)) add_file(files, renderer->mesh);
}

// What a tick reads for the entity, and for all below it. Any mesh below an Animator may have the joints that its clip moves and its
// sockets sit on.
Files files_of(const World& world, EntityId id, bool below) {
    Files files;
    bool figure = false;
    for (EntityId at = world.parent(id); at.value != 0 && !figure; at = world.parent(at)) figure = world.get<scene::Animator>(at) != nullptr;
    std::vector<std::pair<EntityId, bool>> open{{id, figure}};
    while (!open.empty()) {
        auto [at, in_figure] = open.back();
        open.pop_back();
        files_of_collider(world, at, files);
        if (const auto* a = world.get<scene::Animator>(at)) {
            in_figure = true;
            add_file(files, a->clip);
            for (std::size_t i = 0; scene::has_layers(*a) && i < scene::kAnimatorLayers; ++i) {
                const scene::AnimatorLayer layer = scene::animator_layer(*a, i);
                add_file(files, layer.clip);
                add_file(files, layer.reference);
            }
        }
        if (const auto* renderer = in_figure ? world.get<scene::MeshRenderer>(at) : nullptr) add_file(files, renderer->mesh);
        if (!below) break;
        for (const EntityId child : world.children(at)) open.emplace_back(child, in_figure);
    }
    return files;
}

Files files_of(const World& world) {
    Files files;
    for (const EntityId id : world.query(std::array{scene::ComponentType::collider})) files_of_collider(world, id, files);
    for (const EntityId id : world.query(std::array{scene::ComponentType::animator})) files.merge(files_of(world, id, true));
    return files;
}

// Whether the file's content is there. If not: whether it may still come, or else why it does not.
struct Arrival {
    bool there = false, coming = false;
    std::string problem{};
};
Arrival arrival_of(Engine::Impl& engine, const std::string& file) {
    const auto db = database(engine);
    if (!db) return {.problem = db.error().front().message};
    auto handle = (*db)->find(file);
    if (!handle) {
        const auto asked = (*db)->request_import(file);
        if (!asked) return {.problem = asked.error().front().message};
        handle = *asked;
    }
    if ((*db)->model(*handle)) return {.there = true};
    const auto info = (*db)->info(*handle);
    if (info && info->importing) return {.coming = true};
    return {.problem = info && !info->errors.empty() ? info->errors.front().message : "it has no content"};
}

// The last that the run was told of a file that it went without, or null.
const Simulation::Without* told(const Simulation& sim, std::string_view file) {
    const auto it = std::ranges::find(sim.without.rbegin(), sim.without.rend(), file, &Simulation::Without::file);
    return it != sim.without.rend() ? &*it : nullptr;
}

// False: some of the files may still come. Else the run goes on, and without what is missing.
bool settled(Engine::Impl& engine, const Files& files) {
    Simulation& sim = engine.sim;
    std::vector<Simulation::Without> missing;
    bool coming = false;
    for (const std::string& file : files) {
        Arrival a = arrival_of(engine, file);
        if (a.there) continue;
        if (const auto* before = told(sim, file); before && !before->problem.empty()) continue;  // one wait for each file
        coming |= a.coming;
        if (a.coming) a.problem = std::format("it was not read, nor was any other file for {:.3g} s", std::chrono::duration<double>(engine.options.asset_wait).count());
        missing.push_back({.at = sim.tick + (engine.ticking ? 0 : 1), .file = file, .problem = std::move(a.problem)});
    }
    if (coming) {
        const auto now = Clock::now();
        if (!sim.loading_until) sim.loading_until = now + std::max(Clock::duration{}, engine.options.asset_wait - sim.waited);
        if (now < *sim.loading_until) return false;
    }
    sim.loading_until.reset();
    for (Simulation::Without& one : missing) {
        engine.logger.log(LogLevel::warn, "assets", std::format("the simulation goes on without {}: {}", one.file, one.problem));
        sim.without.push_back(std::move(one));
    }
    return true;
}

void await_files(Engine::Impl& engine, const Files& files) {
    const auto began = Clock::now();
    bool waited = false;
    while (!files.empty() && !settled(engine, files)) {
        waited = true;
#ifdef AETHER_RENDER
        engine.publish_waiting();  // a window goes on by itself and can say that it waits
#endif
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        engine.apply_imports();
    }
    if (!waited) return;
    const auto now = Clock::now();
    engine.sim.waited += now - std::max(began, engine.file_came);
    engine.waited_for_files += now - began;
}
}  // namespace

bool assets_awaited(Engine::Impl& engine) {
    Simulation& sim = engine.sim;
    if (sim.world && !sim.files_there) sim.files_there = settled(engine, files_of(*sim.world));
    return sim.world && !sim.files_there;
}

void await_assets(Engine::Impl& engine) {
    if (!engine.sim.world || engine.sim.files_there) return;
    await_files(engine, files_of(*engine.sim.world));
    engine.sim.files_there = true;
}

namespace {
// Whether the file has yet to come for the first time.
bool on_its_way(const Engine::Impl& engine, const std::string& file) {
    const AssetDatabase* db = engine.asset_database();
    const auto handle = db ? db->find(file) : std::nullopt;
    const auto info = handle ? db->info(*handle) : std::nullopt;
    return info && info->importing && info->status == assets::AssetStatus::pending;
}

std::string listed(const Files& files, std::size_t most) {
    std::string out;
    std::size_t i = 0;
    for (const std::string& file : files) {
        if (i++ == most) return out + std::format(" and {} more", files.size() - most);
        out += (out.empty() ? "" : ", ") + file;
    }
    return out;
}
}  // namespace

bool picture_awaited(Engine::Impl& engine) {
    Files& files = engine.sim.undrawn;
    if (files.empty()) return false;
#ifdef AETHER_RENDER
    if (!engine.watched())
#endif
        files.clear();
    std::erase_if(files, [&](const std::string& file) { return !on_its_way(engine, file); });
    if (files.empty()) return false;
    if (Clock::now() < engine.sim.undrawn_until) return true;
    engine.logger.log(LogLevel::warn, "assets", std::format("no file has come for {:.3g} s: the new level is shown without {} that are still being read: {}",
                                                            std::chrono::duration<double>(engine.options.asset_wait).count(), files.size(), listed(files, 20)));
    files.clear();
    return false;
}

Json loading_status(const Engine::Impl& engine) {
    const Simulation& sim = engine.sim;
    if (!sim.world || (!sim.loading_until && sim.undrawn.empty())) return {};
    Files files = sim.undrawn;
    if (sim.loading_until) files.merge(files_of(*sim.world));
    std::erase_if(files, [&](const std::string& file) { return !on_its_way(engine, file); });
    Json names = Json::make_array();
    for (const std::string& file : files)
        if (names.as_array()->size() < 20) names.push(file);
    const auto until = sim.loading_until ? *sim.loading_until : sim.undrawn_until;
    Json out = Json::make_object();
    out.set("files_left", files.size()).set("files", std::move(names)).set("needed_by", sim.loading_until ? "simulation" : "picture");
    out.set("clock_stands", sim.state != Simulation::State::playing || sim.loading_until || !engine.net->at_a_table());
    out.set("at_most_s", std::max(0.0, std::chrono::duration<double>(until - Clock::now()).count()));
    return out;
}

void want_assets(Engine::Impl& engine) {
    const std::vector<std::string> references = assets::asset_references(engine.sim.world->snapshot());
    request_files(engine, references);
    engine.sim.files_there = false;
    for (const std::string& reference : references) add_file(engine.sim.undrawn, reference);
    engine.sim.undrawn_until = Clock::now() + engine.options.asset_wait;
    static_cast<void>(picture_awaited(engine));
    // A run that is playing is held by advance(), which goes on serving its window.
    if (engine.sim.state != Simulation::State::playing) await_assets(engine);
}

void await_file(Engine::Impl& engine, std::string_view reference) {
    Files files;
    add_file(files, std::string(reference));
    await_files(engine, files);
}

void await_files_of(Engine::Impl& engine, EntityId id, bool below) { await_files(engine, files_of(*engine.sim.world, id, below)); }

// The parts of a tick that write a component again and again name the same files each time, or none: only others are looked for.
Result<void> Engine::Impl::set_in_run(EntityId id, scene::ComponentValue value) {
    const ComponentType type = scene::type_of(value);
    const bool read_by_ticks = type == ComponentType::mesh_renderer || type == ComponentType::animator || type == ComponentType::collider;
    const std::vector<std::string> names = assets::references_of(value);
    const auto* solid = std::get_if<scene::Collider>(&value);
    bool same = names.empty() && !read_by_ticks;
    if (!same)
        if (const auto before = sim.world->component(id, type)) {
            const bool reshaped = solid && solid->shape != std::get<scene::Collider>(*before).shape;
            same = !reshaped && names == assets::references_of(*before);
        }
    if (auto written = sim.world->set(id, std::move(value)); !written) return written;
    sim.driven.emplace(id, type);
    if (same) return {};
    request_files(*this, names);
    if (read_by_ticks) await_files_of(*this, id, type == ComponentType::animator);
    return {};
}

void Engine::Impl::request_referenced(const scene::EntityRecord& record) { request_files(*this, assets::references_of(record)); }

void Engine::Impl::check_pixels() {
    if (assets) assets->db->check_pixels();
}

void Engine::Impl::note_references() {
    if (std::exchange(references_unread, false)) request_files(*this, assets::asset_references(authored.snapshot()));
}

Json::Array Engine::Impl::asset_issues(const World& world) const {
    constexpr std::size_t kMost = 100;
    Json::Array out;
    std::size_t more = 0;
    std::set<std::string> told;  // files whose settings were already mentioned
    for (const auto& record : world.snapshot().records()) {
        for (const std::string& reference : assets::references_of(*record)) {
            // A mesh that the game made is in no file and not built in. Outside a run none is made yet.
            if (reference.starts_with(kMadePrefix)) {
                if (sim.world && !sim.meshes.contains(reference) && out.size() < kMost)
                    out.push_back(Json(Json::Object{{"code", "asset_missing"}, {"entity", to_string(record->id)}, {"reference", reference},
                                                    {"message", reference.substr(0, 200) + ": the game has made no mesh of this name (mesh.set, mesh.list)"}}));
                continue;
            }
            const std::string path = source_file(reference);
#if defined(AETHER_RENDER)
            if (const std::string why = unknown_builtin(reference); !why.empty() && out.size() < kMost)
                out.push_back(Json(Json::Object{{"code", "asset_missing"}, {"entity", to_string(record->id)},
                                                {"reference", reference}, {"message", reference.substr(0, 200) + ": " + why}}));
#endif
            if (path.empty()) continue;
            const auto handle = assets ? assets->db->find(path) : std::nullopt;
            const auto info = handle ? assets->db->info(*handle) : std::nullopt;
            const std::string why = info && !info->errors.empty() ? info->errors.front().message : std::string();
            std::string message;
            bool loading = false;
            if (!info) {
                const auto inside = platform::resolve_within(options.project, path);
                std::error_code ec;
                if (!inside) message = "is outside the project, so it is not loaded";
                else if (!std::filesystem::is_regular_file(*inside, ec)) message = "there is no such file";
            } else if (info->status == assets::AssetStatus::pending) {
                loading = true;
                message = "is still loading";
            } else if (info->status == assets::AssetStatus::failed) {
                message = "cannot be loaded: " + why;
            } else if (info->status == assets::AssetStatus::stale) {
                const auto content = assets->db->model(*handle);
                message = content && content->pixels && content->pixels->lost()
                              ? "its file can no longer be loaded and its cooked textures are lost, so a renderer without them shows flat colours: " + why
                              : "its file can no longer be loaded, so the last good version is shown: " + why;
            } else if (reference.contains('#')) {
                std::string_view name = reference;
                if (name.starts_with("asset:")) name.remove_prefix(6);
                const auto part = assets->db->find(name);
                const auto found = part ? assets->db->info(*part) : std::nullopt;
                if (!found || found->status == assets::AssetStatus::removed) message = "the file has no such part";
            }
            if (info && told.insert(path).second) {
                for (const assets::Warning& w : info->warnings) {
                    if (w.code != "import_settings" || out.size() >= kMost) continue;
                    out.push_back(Json(Json::Object{{"code", w.code}, {"reference", path}, {"message", w.message}}));
                }
            }
            if (message.empty()) continue;
            if (out.size() == kMost) {
                ++more;
                continue;
            }
            out.push_back(Json(Json::Object{{"code", loading ? "asset_loading" : "asset_missing"}, {"entity", to_string(record->id)},
                                            {"reference", reference}, {"message", reference.substr(0, 200) + ": " + message}}));
        }
    }
    if (more != 0) out.push_back(Json(Json::Object{{"code", "asset_missing"}, {"message", std::format("and {} more references", more)}}));
    return out;
}

std::vector<std::string> Engine::Impl::incomplete_assets(const World& world) const {
    std::set<std::string> found;
    // Nothing is on its way, so there is no need to walk the scene.
    if (!assets || assets->db->unfinished() == 0) return {};
    for (const std::string& reference : assets::asset_references(world.snapshot())) {
        std::string_view source = reference;
        if (source.starts_with("asset:")) source.remove_prefix(6);
        source = source.substr(0, source.find('#'));
        const auto handle = assets->db->find(source);
        const auto info = handle ? assets->db->info(*handle) : std::nullopt;
        if (info && (info->importing || info->encoding)) found.emplace(source);
    }
    return {found.begin(), found.end()};
}

std::optional<Clock::time_point> Engine::Impl::assets_wakeup() const {
    // Only while there is something to swap in; watching files rides on the server's own slow wake.
    if (!assets || (assets->db->pending() == 0 && assets->db->encoding() == 0 && !picks_waiting())) return std::nullopt;
    return Clock::now() + kBusyWake;
}

Json Engine::Impl::assets_status() const {
    Json out = Json::make_object();
    if (!assets) return out.set("registered", 0).set("pending", 0).set("encoding", 0).set("previews", 0).set("failed", Json::make_array()), out;
    out.set("registered", assets->db->search({.limit = 0}).total);
    out.set("pending", assets->db->pending()).set("encoding", assets->db->encoding()).set("previews", assets->db->previews());
    Json failed = Json::make_array();
    for (const auto status : {assets::AssetStatus::failed, assets::AssetStatus::stale}) {
        for (const AssetInfo& a : assets->db->search({.status = status, .limit = 10}).items) {
            if (a.errors.empty() || failed.as_array()->size() >= 10) continue;
            failed.push(Json(Json::Object{{"id", id_of(a.handle)}, {"ref", a.ref}, {"error", a.errors.front().message}}));
        }
    }
    out.set("failed", std::move(failed));
    return out;
}

void register_asset_commands(Registry& registry) {
    using namespace shape;
    const Shape asset = string("Asset ID (a_3) or reference: \"models/lamp.glb\", \"models/lamp.glb#mesh/shade\"", 1024);
    const Shape rows = array(map("id, ref, type, status, triangles, memory_bytes, warnings, importing, encoding, preview"), "");

    registry.add({.name = "assets.import",
                  .doc = "Import a model (.gltf, .glb) or image (.png, .jpg) from the project directory, or import it again "
                         "with other settings. Settings that differ from "
                         "the default are saved beside the file, in <file>.import, to be committed with the project. Returns at once; the work runs in the background. Poll assets.inspect with the id "
                         "until status is ready (or failed, with the errors), then assets.instantiate places a model.",
                  .kind = CommandKind::job,
                  .args = object({{"path", string("File, relative to the project directory", 1024), true},
                                  {"scale", number("Multiplies the model's size. Default 1; a setting not given keeps its saved value", 1e-6, 1e6)},
                                  {"compression", one_of({"none", "fast", "slow"},
                                                         "Textures: BC7/BC5, made after the import. fast (default) while editing, slow for packaging")},
                                  {"emissive_nits_per_unit", number("Luminance of emissive 1.0, cd/m2. Default 1000; 1 for files that store nits", 0, 1e9)}}),
                  .result = object({{"id", string("Asset ID")}, {"ref", string("Stable reference")}, {"status", string("")}, {"importing", boolean("")}}),
                  .permission = "asset.write", .handler = &asset_import});
    registry.add({.name = "assets.scan",
                  .doc = "Import every model and unreferenced image under a directory that is not registered yet, in the "
                         "background. What a scene references needs no scan: it is imported by itself.",
                  .kind = CommandKind::job,
                  .args = object({{"path", string("Directory, relative to the project; default: the whole project", 1024)}}),
                  .result = object({{"queued", array(string(""), "First 100 files queued now")}, {"queued_total", integer("")},
                                    {"pending", integer("Imports not finished; images follow the models")}}),
                  .permission = "asset.write", .handler = &asset_scan});
    registry.add({.name = "assets.search",
                  .doc = "List imported assets: models and the meshes, materials, textures and animations in them.",
                  .args = object({{"type", one_of({"model", "mesh", "material", "texture", "animation"}, "")},
                                  {"status", one_of({"pending", "ready", "failed", "stale", "removed"}, "stale: the last import failed; the content is older")},
                                  {"text", string("Part of the reference or name, any case", 1024)},
                                  {"min_triangles", integer("", 0)}, {"max_triangles", integer("", 0)},
                                  {"with_warnings", boolean("Only those with warnings")},
                                  {"offset", integer("", 0)}, {"limit", integer("Default 50", 0)}}),
                  .result = object({{"assets", rows}, {"total", integer("")}, {"pending", integer("")}, {"encoding", integer("")}, {"previews", integer("Models whose textures are still reduced")}}),
                  .handler = &asset_search});
    registry.add({.name = "assets.inspect",
                  .doc = "Everything about one asset: status, progress, errors and warnings, size, memory, what it depends on.",
                  .args = object({{"asset", asset, true}}),
                  .result = object({{"id", string("")}, {"ref", string("")}, {"status", string("pending, ready, failed, stale or removed")},
                                    {"importing", boolean("An import is queued or running")},
                                    {"preview", boolean("The textures are reduced; full ones are on the way")},
                                    {"encoding", boolean("Textures are not final (uncompressed, or a reduced preview); it is usable meanwhile")},
                                    {"version", integer("Raised by every change of content")}, {"triangles", integer("")},
                                    {"memory_bytes", integer("")}, {"warnings", array(map(""), "")}, {"error", map("Of a failed import")},
                                    {"texture", map("Of a texture: format, size, mips")},
                                    {"collider", map("Of a mesh: what a mesh collider of it is made of at scale 1: level, triangles, error_m; none, if there is no level to use")},
                                    {"material", map("Of a material: its values and, under textures, ref, uv_set, transform and wrap of each")},
                                    {"animation", map("Of an animation: seconds, and how many joints it moves")},
                                    {"clips", array(object({{"ref", string("For Animator.clip")}, {"seconds", number("")}}), "Of a model that has any")},
                                    {"joints", array(string("For Socket.joint"), "Of a model that moves: the nodes that skins and clips name")}}),
                  .handler = &asset_inspect});
    registry.add({.name = "assets.dependencies",
                  .doc = "What an asset is made of (files, meshes, materials, textures) and which entities reference it.",
                  .args = object({{"asset", asset, true}}),
                  .result = object({{"files", array(string(""), "Source files and other dependencies")}, {"assets", rows},
                                    {"used_by", array(map("id, path"), "First 100 entities that name it or a part of it")},
                                    {"used_by_total", integer("")}}),
                  .handler = &asset_dependencies});
    registry.add({.name = "assets.unused",
                  .doc = "Imported assets that no component of the authored scene references.",
                  .args = object({{"offset", integer("", 0)}}),
                  .result = object({{"assets", rows}, {"total", integer("")}, {"pending", integer("")}}),
                  .handler = &asset_unused});
    registry.add({.name = "assets.duplicates",
                  .doc = "Groups of meshes, materials or textures with identical content.",
                  .result = object({{"groups", array(rows, "First 100 groups")}, {"total", integer("")}, {"pending", integer("")}}),
                  .handler = &asset_duplicates});
    registry.add({.name = "assets.instantiate", .game = true,
                  .doc = "Place a model in the scene as one undoable change: an entity named after the file with one "
                         "child per node, carrying MeshRenderer, Camera and light components. A file that is not imported yet is "
                         "imported first, and the command waits for it. The result has its bounds in the world. From a script or "
                         "the game's C++ it places into the running world, also a player's file (\"user:...\").",
                  .kind = CommandKind::mutation,
                  .args = object({{"asset", asset, true}, {"parent", string("Entity ID or /path; default: a root")},
                                  {"name", string("Name of the new entity; default: the file's", 255)},
                                  {"position", any("[x,y,z] in metres")}, {"rotation", any("[x,y,z,w], or {\"deg\":[x,y,z]}")},
                                  {"scale", any("[x,y,z]")},
                                  {"collider", one_of({"none", "box", "mesh"},
                                                      "box: one box fitted to the model. mesh: its triangles, for what stands still. Default none")},
                                  {"wait_limit_s", number("How long at most to wait for an import. Default 30", 0, kImportWait)}}),
                  .result = object({{"entity", string("ID of the new root")}, {"path", string("")}, {"created_total", integer("")},
                                    {"entry", integer("Journal entry, for txn.undo")}, {"bounds", map("World box in metres: min, max, size")}}),
                  .permission = "scene.write", .undoable = true, .dry_run = true, .in_txn = true, .handler = &asset_instantiate});
}

}  // namespace aether::nexus
