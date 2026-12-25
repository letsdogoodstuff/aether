// game.pick: a player's own file, taken in while the game runs. A script gets a name for it and never a path or a byte.
// The file is copied to <data>/saves/.files/<digest of its content>.<kind> and imported from there like any asset
// ("user:<digest>.<kind>"); "<digest>.<kind>.json" beside it says what it is, and is written once the import is in. So
// the name holds at the next start, on any computer that is given the same file.

#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>
#include <future>
#include <mutex>

#include "aether/assets/database.h"
#include "aether/assets/import.h"
#include "aether/core/math.h"
#include "aether/platform/files.h"
#include "internal.h"

namespace aether::nexus {
namespace {

namespace fs = std::filesystem;
using assets::AssetDatabase;
using assets::AssetStatus;
using assets::AssetType;

// Unity's version takes 64 MiB to a game's host after shrinking a model, and STL files of 2,000,000 triangles.
constexpr std::uint64_t kMostFileBytes = std::uint64_t{512} << 20;
constexpr std::uint64_t kMostFilesBytes = std::uint64_t{4} << 30;
constexpr std::size_t kMostFiles = 1024;
constexpr std::uint64_t kSlowTriangles = 1'000'000;
constexpr std::size_t kMostPicks = 64;  // that are remembered
constexpr std::size_t kMostName = 100;
constexpr std::size_t kMostParts = 1000;  // of each kind, that a manifest lists
constexpr std::string_view kManifest = ".json";
// What a script is told of a kept file, of all that its manifest says.
constexpr std::string_view kTold[]{"bytes", "triangles", "bounds", "unit", "meshes", "materials", "animations", "notes"};

enum class State : std::uint8_t { choosing, cancelled, importing, ready, failed };
constexpr std::string_view kStates[]{"choosing", "cancelled", "importing", "ready", "failed"};

// What the other thread makes of the chosen path.
struct Taken {
    std::string error;    // for the player: no path in it
    std::string id;       // "<digest>.<kind>"
    std::uint64_t bytes = 0;
    bool added = false;   // it was not there before
};

struct Pick {
    bool image = false;
    State state = State::choosing;
    std::string name;
    std::string asset;  // "user:..." once copied
    std::string error;
    std::future<Taken> taking;
    bool asked = false;  // a dialog is up for it, or about to be
    std::uint64_t bytes = 0;
    bool added = false;
};

}  // namespace

// Where dialogs leave their answers, from whatever thread; it outlives the engine if a dialog does.
struct Answers {
    std::mutex mutex;
    std::map<std::uint64_t, Result<std::optional<fs::path>>> by_pick;
};

struct PlayerFiles {
    std::shared_ptr<Answers> answers = std::make_shared<Answers>();
    fs::path folder, cache;
    std::map<std::uint64_t, Pick> picks;
    std::uint64_t next = 1;
    std::size_t answered = 0;  // of EngineOptions::picks
};

namespace {

// ---- the folder

struct Kept {
    std::string id;  // "<digest>.<kind>"
    Json manifest;
};

bool is_id(std::string_view id) {
    const std::size_t dot = id.find('.');
    if (dot != 32 || !std::ranges::all_of(id.substr(0, dot), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); })) return false;
    const std::string_view kind = id.substr(dot + 1);
    return kind == "glb" || kind == "png" || kind == "jpg" || kind == "stl";
}

std::optional<Json> manifest_of(const fs::path& folder, const std::string& id) {
    std::error_code ec;
    const auto text = platform::read_file(folder / (id + std::string(kManifest)), std::size_t{4} << 20, platform::Links::refuse);
    if (!text || !fs::is_regular_file(fs::symlink_status(folder / id, ec))) return std::nullopt;
    auto parsed = parse_json(*text, {.max_bytes = std::size_t{4} << 20});
    if (!parsed || !parsed->as_object() || !parsed->find("name") || !parsed->find("name")->as_string() || !parsed->find("bytes")) return std::nullopt;
    return std::move(*parsed);
}

std::vector<Kept> kept(const fs::path& folder) {
    std::vector<Kept> out;
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::string name = it->path().filename().string();
        if (!name.ends_with(kManifest)) continue;
        name.resize(name.size() - kManifest.size());
        if (!is_id(name)) continue;
        if (auto manifest = manifest_of(folder, name)) out.push_back({std::move(name), std::move(*manifest)});
    }
    std::ranges::sort(out, {}, &Kept::id);
    return out;
}

// As it is on the disk: a manifest may have been edited.
std::uint64_t size_on_disk(const fs::path& file) {
    std::error_code ec;
    if (!fs::is_regular_file(fs::symlink_status(file, ec))) return 0;
    const std::uintmax_t size = fs::file_size(file, ec);
    return ec ? 0 : size;
}

// Files of players, listed or not, and how much they take.
std::pair<std::size_t, std::uint64_t> held(const fs::path& folder) {
    std::pair<std::size_t, std::uint64_t> out{};
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
        if (is_id(it->path().filename().string())) ++out.first, out.second += size_on_disk(it->path());
    return out;
}

// What a killed run left behind: files half written, and files whose import never ended. An hour old, so that
// nothing another run of the game is busy with goes.
void clean_up(const fs::path& folder) {
    std::error_code ec;
    std::vector<fs::path> left;
    const auto before = fs::file_time_type::clock::now() - std::chrono::hours(1);
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        std::error_code each;
        const bool missing = is_id(name) && !fs::exists(folder / (name + std::string(kManifest)), each);
        const bool orphan = missing && !each;  // a failed look is no answer
        if (!orphan && !name.starts_with(".aether-")) continue;
        if (const auto written = fs::last_write_time(it->path(), each); !each && written < before) left.push_back(it->path());
    }
    for (const fs::path& file : left) fs::remove(file, ec);
}



// ---- reading the chosen file, on a thread of its own

// The file's name without folder or ending, as far as it is text.
std::string name_of(const fs::path& path) {
    const std::u8string stem = path.stem().u8string();
    const std::string_view in(reinterpret_cast<const char*>(stem.data()), stem.size());
    std::string out;
    for (std::size_t i = 0; i < in.size() && out.size() < kMostName;) {
        const auto lead = static_cast<unsigned char>(in[i]);
        const std::size_t length = lead < 0x80 ? 1 : lead >= 0xC2 && lead <= 0xDF ? 2 : lead >= 0xE0 && lead <= 0xEF ? 3 : lead >= 0xF0 && lead <= 0xF4 ? 4 : 0;
        const bool whole = length != 0 && i + length <= in.size() &&
                           std::ranges::all_of(in.substr(i + 1, length - 1), [](char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; });
        if (whole && !(length == 1 && (lead < 0x20 || lead == 0x7F))) out.append(in.substr(i, length));
        i += whole ? length : 1;
    }
    return out.empty() ? "file" : out;
}

std::string extension_of(const fs::path& path) {
    std::string out = path.extension().string();
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

// The kind by the content where it says, or else by the name: a player's files are often misnamed.
Result<std::string> kind_of(std::string_view bytes, const std::string& extension) {
    if (bytes.starts_with("\x89PNG\r\n\x1a\n")) return std::string("png");
    if (bytes.starts_with("\xFF\xD8\xFF")) return std::string("jpg");
    if (bytes.starts_with("glTF")) return std::string("glb");
    if (bytes.starts_with("GIF8") || bytes.starts_with("Kaydara FBX Binary") || extension == ".fbx" ||
        (bytes.size() >= 12 && bytes.starts_with("RIFF") && bytes.substr(8, 4) == "WEBP"))
        return fail(ErrorCode::capability_missing, "this kind can't be used yet (.fbx, .gif, .webp)");
    if (extension == ".gltf") return std::string("glb");  // text glTF goes by the same importer
    if (extension == ".stl") return std::string("stl");
    return fail(ErrorCode::capability_missing, "this is not a model or an image that can be used (.glb, .gltf, .stl, .png, .jpg)");
}

Taken take(const fs::path& from, const fs::path& folder, bool image) {
    const auto failed = [](std::string why) { return Taken{.error = std::move(why)}; };
    std::error_code ec;
    if (!fs::is_regular_file(from, ec)) return failed("there is no such file");
    const std::uintmax_t size = fs::file_size(from, ec);
    if (ec) return failed("the file cannot be read");
    if (size == 0) return failed("the file is empty");
    if (size > kMostFileBytes) return failed(std::format("the file has {} MiB; at most {} MiB can be taken", (size + (1 << 20) - 1) >> 20, kMostFileBytes >> 20));
    const auto bytes = platform::read_large_file(from, kMostFileBytes);
    if (!bytes) return failed("the file cannot be read");
    const std::string_view text(bytes->data(), bytes->size());
    const auto kind = kind_of(text, extension_of(from));
    if (!kind) return failed(kind.error().front().message);
    const bool is_image = *kind == "png" || *kind == "jpg";
    if (is_image != image) return failed(is_image ? "that is an image, and a model was asked for" : "that is a model, and an image was asked for");

    Taken out{.id = assets::content_digest(text).substr(0, 32) + "." + *kind, .bytes = text.size()};
    if (manifest_of(folder, out.id)) return out;
    if (platform::is_link(folder)) return failed("the folder of kept files is a link");
    // A link under that name is not the file: the new one takes its place.
    const bool was = fs::is_regular_file(fs::symlink_status(folder / out.id, ec));
    const auto [files, held_bytes] = held(folder);
    const std::uint64_t total = held_bytes + (was ? 0 : text.size());
    if (!was && files >= kMostFiles) return failed(std::format("{} files are kept, which is the most; remove one first", kMostFiles));
    if (total > kMostFilesBytes) return failed(std::format("the kept files would have more than {} GiB together; remove some first", kMostFilesBytes >> 30));
    fs::create_directories(folder, ec);
    if (ec || !platform::write_file_atomic(folder / out.id, text, platform::Links::refuse)) return failed("the file cannot be kept: the disk may be full");
    out.added = !was;
    return out;
}

// ---- state

Result<PlayerFiles*> files_of(Engine::Impl& engine) {
    if (!engine.player_files) {
        auto folder = player_files_folder(engine.options);
        if (!folder) return std::unexpected(std::move(folder.error()));
        engine.player_files = std::make_shared<PlayerFiles>();
        engine.player_files->folder = std::move(*folder);
        engine.player_files->cache = player_cache_folder(engine.options);
        clean_up(engine.player_files->folder);
        clean_up(engine.player_files->cache);
    }
    return engine.player_files.get();
}

void choose(PlayerFiles& files, Pick& pick, const fs::path& path) {
    pick.name = name_of(path);
    pick.state = State::importing;
    pick.taking = std::async(std::launch::async, take, path, files.folder, pick.image);
}

void remove_file(const fs::path& folder, const std::string& id) {
    std::error_code ec;
    fs::remove(folder / (id + std::string(kManifest)), ec);
    fs::remove(folder / id, ec);
}

// Drops the database's assets of a file, and what it cooked of them.
void unload(AssetDatabase& db, const fs::path& cache, const std::string& asset) {
    const std::string key = db.cache_key_of(asset);
    std::error_code ec;
    if (const auto handle = db.find(asset))
        if (const auto model = db.model(*handle))
            for (const assets::TextureData& texture : model->textures)
                if (!texture.key.empty()) fs::remove(cache / (texture.key + ".aetex"), ec);
    db.forget(asset);
    if (!key.empty()) fs::remove(cache / (key + ".aecook"), ec);
}

// The box of everything, with the places the file's nodes put it in.
assets::Bounds placed_bounds(const assets::Model& model) {
    assets::Bounds out{};
    bool first = true;
    const auto add = [&](const Vec3& p) {
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return;  // scales may overflow
        if (first) out.min = out.max = {p.x, p.y, p.z};
        first = false;
        out.min = {std::min(out.min.x, p.x), std::min(out.min.y, p.y), std::min(out.min.z, p.z)};
        out.max = {std::max(out.max.x, p.x), std::max(out.max.y, p.y), std::max(out.max.z, p.z)};
    };
    const auto box = [&](const assets::Bounds& b, const Mat4& place) {
        for (int corner = 0; corner < 8; ++corner)
            add(transform_point(place, {corner & 1 ? b.max.x : b.min.x, corner & 2 ? b.max.y : b.min.y, corner & 4 ? b.max.z : b.min.z}));
    };
    std::vector<Mat4> places;
    bool placed = false;
    for (const assets::Node& node : model.nodes) {
        const Mat4 local = compose(node.local.position, node.local.rotation, node.local.scale);
        places.push_back(node.parent >= 0 ? places[static_cast<std::size_t>(node.parent)] * local : local);
        if (node.mesh < 0 || static_cast<std::size_t>(node.mesh) >= model.meshes.size()) continue;
        box(model.meshes[static_cast<std::size_t>(node.mesh)].bounds, places.back());
        placed = true;
    }
    if (!placed)
        for (const assets::MeshData& mesh : model.meshes) box(mesh.bounds, compose({}, {}, {1, 1, 1}));
    return out;
}

// What the manifest says of an import that is in.
Json describe_import(const AssetDatabase& db, const assets::AssetInfo& info, const assets::Model& model, const Pick& pick) {
    Json::Array meshes, materials, animations, notes;
    bool cut = false;
    for (const assets::AssetInfo& part : db.search({.text = pick.asset + "#", .limit = 100'000}).items) {
        Json::Array* list = part.type == AssetType::mesh ? &meshes : part.type == AssetType::material ? &materials : part.type == AssetType::animation ? &animations : nullptr;
        if (!list) continue;
        if (list->size() < kMostParts) list->push_back(Json(part.ref));
        else cut = true;
    }
    if (cut) notes.push_back(Json(std::format("only {} meshes, materials or animations of each are listed", kMostParts)));
    for (const assets::Warning& w : info.warnings) {
        // Nothing is lost by these, and of a large model the note below says it.
        if (w.code == "texture_preview" || w.code == "ray_triangle_budget" || w.code.starts_with("cache_")) continue;
        if (notes.size() < 32) notes.push_back(Json(w.message));
    }
    if (info.triangles >= kSlowTriangles)
        notes.push_back(Json(std::format("it has {} triangles, so it may slow the game down", info.triangles)));
    Json out = Json::make_object();
    out.set("name", pick.name).set("kind", pick.image ? "image" : "model").set("bytes", pick.bytes);
    if (!pick.image) {
        const assets::Bounds b = placed_bounds(model);
        const auto vec = [](const auto& v) { return Json(Json::Array{v.x, v.y, v.z}); };
        out.set("triangles", info.triangles).set("bounds", Json(Json::Object{{"min", vec(b.min)}, {"max", vec(b.max)}}));
        out.set("unit", pick.asset.ends_with(".stl") ? "none" : "m");
        out.set("meshes", std::move(meshes)).set("materials", std::move(materials)).set("animations", std::move(animations));
    }
    out.set("notes", std::move(notes));
    return out;
}

void advance_pick(Engine::Impl& engine, PlayerFiles& files, Pick& pick) {
    const auto give_up = [&](std::string why) {
        pick.state = State::failed;
        pick.error = std::move(why);
    };
    if (pick.taking.valid()) {
        if (pick.taking.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
        Taken taken;
        try {
            taken = pick.taking.get();
        } catch (const std::exception&) {  // out of memory
            return give_up("the file could not be read");
        }
        if (!taken.error.empty()) return give_up(std::move(taken.error));
        pick.asset = std::string(assets::kFilePrefix) + taken.id;
        pick.bytes = taken.bytes;
        pick.added = taken.added;
        const auto db = project_assets(engine);
        if (!db || (!(*db)->find(pick.asset) && !(*db)->request_import(pick.asset))) {
            if (pick.added) remove_file(files.folder, taken.id);
            return give_up("the file cannot be imported");
        }
    }
    const auto db = project_assets(engine);
    if (!db) return give_up("the file cannot be imported");
    const std::string id = pick.asset.substr(assets::kFilePrefix.size());
    const auto handle = (*db)->find(pick.asset);
    const auto info = handle ? (*db)->info(*handle) : std::nullopt;
    if (!info) return give_up("it was removed while it was read");
    if (info->status == AssetStatus::pending) return;
    if (info->status != AssetStatus::ready) {
        const std::string why = info->errors.empty() ? "the file cannot be imported" : info->errors.front().message;
        unload(**db, files.cache, pick.asset);
        if (pick.added) remove_file(files.folder, id);  // one that was kept before may work another time
        return give_up(why);
    }
    if (!manifest_of(files.folder, id)) {
        const auto model = (*db)->model(*handle);
        if (!model) return give_up("the file cannot be imported");
        std::error_code ec;
        if (!fs::is_regular_file(files.folder / id, ec)) return give_up("it was removed while it was read");
        const Json manifest = describe_import(**db, *info, *model, pick);
        const fs::path beside = files.folder / (id + std::string(kManifest));
        const bool written = !platform::is_link(files.folder) && platform::write_file_atomic(beside, write_json(manifest), platform::Links::refuse).has_value();
        // Read back: what cannot be read again would be a file that nothing lists and nothing can remove.
        if (!written || !manifest_of(files.folder, id)) {
            unload(**db, files.cache, pick.asset);
            if (pick.added) remove_file(files.folder, id);
            return give_up(written ? "what the file holds cannot be listed" : "the file cannot be kept: the disk may be full");
        }
    }
    pick.state = State::ready;
}

// ---- commands

std::uint64_t number_of(const Json& args) {
    const Json* v = args.find("pick");
    return v && v->as_uint() ? *v->as_uint() : 0;
}

Result<Pick*> pick_of(PlayerFiles& files, const Json& args) {
    const auto found = files.picks.find(number_of(args));
    if (found == files.picks.end()) return fail(ErrorCode::not_found, "no such pick", "pick");
    return &found->second;
}

Result<Reply> pick_file(Call& call) {
    auto files = files_of(call.engine);
    if (!files) return std::unexpected(std::move(files.error()));
    PlayerFiles& all = **files;
    if (std::ranges::any_of(all.picks, [](const auto& p) { return p.second.state == State::choosing; }))
        return fail(ErrorCode::conflict, "a file is being chosen already");
    // Opened here, so that a project that cannot have one says so at once.
    if (auto db = project_assets(call.engine); !db) return std::unexpected(std::move(db.error()));
    while (all.picks.size() >= kMostPicks) {
        const auto done = std::ranges::find_if(all.picks, [](const auto& p) { return p.second.state != State::importing; });
        if (done == all.picks.end()) return fail(ErrorCode::limit_exceeded, "too many files are being read at once");
        all.picks.erase(done);
    }
    const std::uint64_t number = all.next++;
    Pick& pick = all.picks[number];
    pick.image = *call.args.find("kind")->as_string() == "image";
    if (const auto& queued = call.engine.options.picks; !queued.empty()) {
        if (all.answered < queued.size()) choose(all, pick, queued[all.answered++]);
        else pick.state = State::cancelled;
    } else if (call.engine.file_chooser) {
        pick.asked = true;
        call.engine.file_chooser(pick.image, [answers = all.answers, number](Result<std::optional<fs::path>> chosen) {
            const std::lock_guard lock(answers->mutex);
            answers->by_pick.insert_or_assign(number, std::move(chosen));
        });
    }
    Reply reply;
    reply.result.set("pick", number);
    return reply;
}

Result<Reply> picked(Call& call) {
    auto files = files_of(call.engine);
    if (!files) return std::unexpected(std::move(files.error()));
    // A script sees what the last tick boundary took up, so that a tick does not depend on when it asked.
    if (!call.script) call.engine.assets_tick(Clock::now());
    auto found = pick_of(**files, call.args);
    if (!found) return std::unexpected(std::move(found.error()));
    const Pick& pick = **found;
    Reply reply;
    reply.result.set("state", kStates[static_cast<std::size_t>(pick.state)]);
    if (!pick.name.empty()) reply.result.set("name", pick.name);
    if (pick.state == State::failed) reply.result.set("error", pick.error);
    if (pick.state == State::ready) {
        const auto manifest = manifest_of((*files)->folder, pick.asset.substr(assets::kFilePrefix.size()));
        if (!manifest) return reply.result.set("state", "failed").set("error", "it has been removed"), reply;
        reply.result.set("asset", pick.asset);
        for (const std::string_view key : kTold)
            if (const Json* value = manifest->find(key)) reply.result.set(std::string(key), *value);
    }
    return reply;
}

Result<Reply> answer(Call& call) {
    if (auto allowed = may_import(call.session, ""); !allowed) return std::unexpected(std::move(allowed.error()));
    auto files = files_of(call.engine);
    if (!files) return std::unexpected(std::move(files.error()));
    auto found = pick_of(**files, call.args);
    if (!found) return std::unexpected(std::move(found.error()));
    Pick& pick = **found;
    if (pick.state != State::choosing) return fail(ErrorCode::conflict, "that pick has its answer", "pick");
    const Json *path = call.args.find("path"), *cancel = call.args.find("cancel");
    const bool cancelled = cancel && cancel->as_bool().value_or(false);
    if (cancelled == (path != nullptr)) return fail(ErrorCode::invalid_value, "give a path, or cancel: true", "path");
    if (cancelled) {
        pick.state = State::cancelled;
    } else {
        const std::string& given = *path->as_string();
        if (given.empty() || given.size() > 4096 || given.contains('\0')) return fail(ErrorCode::invalid_value, "give a path of at most 4096 bytes", "path");
        const auto inside = platform::resolve_within(call.engine.options.project, fs::path(std::u8string(given.begin(), given.end())));
        if (!inside) return fail(ErrorCode::permission_denied, "give a file inside the project, as assets.import does", "path");
        choose(**files, pick, *inside);
    }
    Reply reply;
    reply.result.set("state", kStates[static_cast<std::size_t>(pick.state)]);
    return reply;
}

Result<Reply> list_files(Call& call) {
    auto files = files_of(call.engine);
    if (!files) return std::unexpected(std::move(files.error()));
    Json::Array out;
    std::uint64_t used = 0;
    for (const Kept& one : kept((*files)->folder)) {
        Json entry = Json::make_object();
        entry.set("asset", std::string(assets::kFilePrefix) + one.id);
        for (const std::string_view key : {"name", "kind"})
            if (const Json* value = one.manifest.find(key)) entry.set(std::string(key), *value);
        for (const std::string_view key : kTold)
            if (const Json* value = one.manifest.find(key)) entry.set(std::string(key), *value);
        used += size_on_disk((*files)->folder / one.id);
        out.push_back(std::move(entry));
    }
    Reply reply;
    reply.result.set("assets", std::move(out)).set("bytes", used).set("most_bytes", kMostFilesBytes).set("most_files", std::uint64_t{kMostFiles});
    return reply;
}

Result<Reply> forget(Call& call) {
    auto files = files_of(call.engine);
    if (!files) return std::unexpected(std::move(files.error()));
    const std::string asset = *call.args.find("asset")->as_string();
    const std::string id = asset.starts_with(assets::kFilePrefix) ? asset.substr(assets::kFilePrefix.size()) : std::string();
    if (!is_id(id)) return fail(ErrorCode::invalid_value, "give the asset of a picked file, \"user:...\" without a part", "asset");
    std::error_code ec;
    const bool was = fs::exists((*files)->folder / id, ec);
    auto db = project_assets(call.engine);
    if (!db) return std::unexpected(std::move(db.error()));
    unload(**db, (*files)->cache, asset);
    remove_file((*files)->folder, id);
    for (auto& [number, pick] : (*files)->picks)
        if (pick.asset == asset && pick.state == State::importing) pick.state = State::failed, pick.error = "it was removed while it was read";
    ++call.engine.assets_version;
    Reply reply;
    reply.result.set("removed", was);
    return reply;
}

}  // namespace

fs::path player_cache_folder(const EngineOptions& options) { return data_directory(options) / ".aether" / "files_cache"; }

Result<fs::path> player_files_folder(const EngineOptions& options) {
    // A saved-games folder may come from somebody: a link here would have players' files go wherever it points.
    if (platform::is_link(data_directory(options) / "saves" / ".files"))
        return fail(ErrorCode::permission_denied, "the folder of players' files is a link", "saves/.files");
    return platform::resolve_within(data_directory(options), "saves/.files");
}

std::optional<fs::path> player_image_file(const EngineOptions& options, std::string_view reference) {
    if (!reference.starts_with(assets::kFilePrefix)) return std::nullopt;
    const std::string id(reference.substr(assets::kFilePrefix.size()));
    const auto folder = player_files_folder(options);
    std::error_code ec;
    if (!folder || !is_id(id) || (!id.ends_with(".png") && !id.ends_with(".jpg")) || !fs::is_regular_file(fs::symlink_status(*folder / id, ec))) return std::nullopt;
    return *folder / id;
}

void Engine::set_file_chooser(FileChooser chooser) { impl_->file_chooser = std::move(chooser); }

void Engine::Impl::picks_tick() {
    if (!player_files) return;
    decltype(Answers::by_pick) answered;
    {
        const std::lock_guard lock(player_files->answers->mutex);
        answered.swap(player_files->answers->by_pick);
    }
    for (auto& [number, chosen] : answered) {
        const auto found = player_files->picks.find(number);
        if (found == player_files->picks.end() || found->second.state != State::choosing) continue;  // game.choose was first
        Pick& pick = found->second;
        if (!chosen) pick.state = State::failed, pick.error = chosen.error().front().message;
        else if (!*chosen) pick.state = State::cancelled;
        else choose(*player_files, pick, **chosen);
    }
    for (auto& [number, pick] : player_files->picks)
        if (pick.state == State::importing) advance_pick(*this, *player_files, pick);
}

bool Engine::Impl::picks_importing() const {
    return player_files && std::ranges::any_of(player_files->picks, [](const auto& p) { return p.second.state == State::importing; });
}

bool Engine::Impl::picks_waiting() const {
    return picks_importing() ||
           (player_files && std::ranges::any_of(player_files->picks, [](const auto& p) { return p.second.state == State::choosing && p.second.asked; }));
}

void register_pick_commands(Registry& registry) {
    using namespace shape;
    Shape kind = string("model (.glb, .gltf, .stl) or image (.png, .jpg)");
    kind.values = {"model", "image"};
    const Shape number = integer("Which pick", 1);
    registry.add({.name = "game.pick", .game = true,
                  .doc = "Ask the player for a file of their own, a model or an image; game.picked says what became of it. One at a time.",
                  .kind = CommandKind::mutation,
                  .args = object({{"kind", kind, true}}),
                  .result = object({{"pick", number}}),
                  .permission = "sim.control", .handler = &pick_file});
    registry.add({.name = "game.picked", .game = true,
                  .doc = "What became of a pick. state: choosing, cancelled, importing, ready or failed (error says why, for the player). Once ready, "
                         "asset names the file (\"user:...\") wherever an asset is named, in a saved game and at the next start too; of a model, "
                         "meshes, materials and animations name its parts, bounds is in the file's unit (unit: \"m\", or \"none\" for STL, which "
                         "has none), and notes says, a sentence each, what was left out or made smaller.",
                  .kind = CommandKind::query,
                  .args = object({{"pick", number, true}}),
                  .result = object({{"state", string("choosing, cancelled, importing, ready or failed"), true},
                                    {"name", string("The file's, without folder and ending")}, {"error", string("Why it failed")},
                                    {"asset", string("\"user:...\"")}, {"bytes", integer("Of the file")}, {"triangles", integer("")},
                                    {"bounds", any("{min: [x, y, z], max: [x, y, z]}")}, {"unit", string("m, or none")},
                                    {"meshes", array(string(""), "Of a model, as MeshRenderer.mesh takes them")},
                                    {"materials", array(string(""), "")}, {"animations", array(string(""), "")},
                                    {"notes", array(string(""), "What was left out or made smaller")}}),
                  .handler = &picked});
    registry.add({.name = "game.assets", .game = true,
                  .doc = "The files that are kept from earlier picks, with what game.picked said of each.",
                  .kind = CommandKind::query,
                  .args = object({}),
                  .result = object({{"assets", array(map(""), "asset, name, kind, bytes and, as game.picked, the rest")}, {"bytes", integer("Of all files")},
                                    {"most_bytes", integer("")}, {"most_files", integer("")}}),
                  .handler = &list_files});
    registry.add({.name = "game.forget", .game = true,
                  .doc = "Remove a kept file. What still names it shows nothing, as with any missing asset.",
                  .kind = CommandKind::mutation,
                  .args = object({{"asset", string("\"user:...\""), true}}),
                  .result = object({{"removed", boolean("false: there was none")}}),
                  .permission = "sim.control", .handler = &forget});
    registry.add({.name = "game.choose",
                  .doc = "Answer a game.pick in place of the player, for a test or an AI: the file at path, on the computer the engine runs on, or cancel. "
                         "Scripts cannot call it.",
                  .kind = CommandKind::mutation,
                  .args = object({{"pick", number, true}, {"path", string("A file inside the project: from its folder, or absolute")}, {"cancel", boolean("")}}),
                  .result = object({{"state", string("")}}),
                  .permission = "asset.write", .handler = &answer});
}

}  // namespace aether::nexus
