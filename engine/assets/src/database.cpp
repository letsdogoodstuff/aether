#include "aether/assets/database.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <deque>
#include <format>
#include <map>
#include <mutex>
#include <set>
#include <system_error>
#include <thread>

#include "aether/assets/cooked.h"
#include "aether/assets/import.h"
#include "aether/assets/pixels.h"
#include "aether/assets/scene.h"
#include "aether/assets/texture.h"
#include "aether/platform/files.h"
#include "hash.h"
#include "source.h"
#include "store.h"

namespace aether::assets {
namespace {

namespace fs = std::filesystem;

struct Stamp {
    bool exists = false;
    std::uintmax_t size = 0;
    fs::file_time_type time{};
    friend bool operator==(const Stamp&, const Stamp&) = default;
};
using Stamps = std::map<std::string, Stamp>;

Stamp stamp_of(const fs::path& path) {
    std::error_code ec;
    Stamp s;
    s.time = fs::last_write_time(path, ec);
    if (ec) return {};
    s.size = fs::file_size(path, ec);
    if (ec) return {};
    s.exists = true;
    return s;
}

// A sub-asset as the job describes it; the registry turns these into entries.
struct Item {
    AssetType type = AssetType::mesh;
    std::uint32_t index = 0;
    std::string key, name, content_hash;
    Bounds bounds{};
    std::uint64_t triangles = 0, memory = 0;
    std::uint32_t materials = 0, textures = 0;
    std::vector<std::size_t> uses;  // indices into the item list
};

struct Done {
    std::string path;
    std::uint64_t sequence = 0;
    std::shared_ptr<const Model> model;  // null on failure
    std::string key;
    std::vector<std::string> dependencies;
    std::vector<Item> items;
    std::vector<Warning> warnings;
    Errors errors;
    Stamps stamps;
    bool cache_hit = false;
    double seconds = 0;
    bool final_form = false;  // nothing left to encode
    bool encode_result = false;
    std::size_t held = 0;  // of the backlog, until the encoder is done with the model
    bool preview = false;  // the textures are reduced: the encoder has to import the source again
};

// Removes the least recently used cooked files until at most `limit` bytes remain (0: no limit).
// Only files this cache names are touched. `keep` is never removed.
std::uint64_t trim(const fs::path& directory, std::uint64_t limit, const fs::path& keep = {}) {
    struct File {
        fs::file_time_type used;
        std::uint64_t size;
        fs::path path;
    };
    std::vector<File> files;
    std::uint64_t total = 0;
    std::error_code ec;
    for (fs::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code each;
        if ((it->path().extension() != ".aecook" && it->path().extension() != kTextureSuffix) || it->symlink_status(each).type() != fs::file_type::regular) continue;
        File file{it->last_write_time(each), 0, it->path()};
        if (each) continue;
        file.size = it->file_size(each);
        if (each) continue;
        total += file.size;
        files.push_back(std::move(file));
    }
    std::ranges::sort(files, {}, &File::used);
    for (const File& file : files) {
        if (limit == 0 || total <= limit) break;
        if (file.path == keep) continue;
        std::error_code each;
        fs::remove(file.path, each);
        if (!each) total -= file.size;
    }
    return total;
}

// Gives every texture its final, shared form, then writes the model. A texture that has its own file is not written again.
void write_cache(const fs::path& cached, std::uint64_t limit, Model& model, std::string_view key, TextureStore& store,
                 std::vector<Warning>& warnings) {
    for (TextureData& t : model.textures) {
        if (auto kept = store.keep_final(t); !kept) {
            warnings.push_back({"cache_write_failed", kept.error().front().message, store.file_of(t.key).string()});
        }
    }
    if (cached.empty()) return;
    const platform::LargeString bytes = write_cooked(model, key, [&](const TextureData& t) { return store.filed(t.key); });
    if (limit != 0 && bytes.size() > limit) {
        warnings.push_back({"cache_skipped", "cooked file is larger than the cache limit", cached.string()});
        return;
    }
    if (auto written = platform::write_file_atomic(cached, bytes, store.links()); !written) {
        warnings.push_back({"cache_write_failed", written.error().front().message, cached.string()});
        return;
    }
    std::uint64_t written = bytes.size();
    for (const TextureData& t : model.textures) written += t.byte_size();  // at most: their files may have been there
    if (store.due_for_trim(written, limit)) trim(cached.parent_path(), limit, cached);
}

// Publishes without texel bytes what the cache can give back.
void release(Model& model, const fs::path& cached, const std::string& key) {
    std::error_code ec;
    if (model.textures.empty() || cached.empty() || !fs::exists(cached, ec)) return;
    Pixels::detach(model, cached, key);
}

std::string hash_of(const Model& model) {
    Sha256 hash;
    hash.update(write_cooked(model, ""));
    return hash.hex();
}

std::vector<Item> describe(const Model& model) {
    std::vector<Item> items;
    const auto keys = [](const auto& list) {
        std::vector<std::string> names;
        for (const auto& item : list) names.push_back(item.name);
        return sub_asset_keys(names);
    };
    const auto texture_keys = keys(model.textures);
    for (std::size_t i = 0; i < model.textures.size(); ++i) {
        const TextureData& t = model.textures[i];
        items.push_back({.type = AssetType::texture, .index = static_cast<std::uint32_t>(i), .key = texture_keys[i],
                         .name = t.name, .content_hash = t.content_hash, .memory = t.byte_size(), .uses = {}});
    }
    const auto material_keys = keys(model.materials);
    const std::size_t first_material = items.size();
    for (std::size_t i = 0; i < model.materials.size(); ++i) {
        const MaterialData& m = model.materials[i];
        Item item{.type = AssetType::material, .index = static_cast<std::uint32_t>(i), .key = material_keys[i],
                  .name = m.name, .content_hash = {}, .memory = sizeof(MaterialData), .uses = {}};
        // Content, not name: texture indices are replaced by what the textures contain.
        Model one;
        one.materials.push_back(m);
        one.materials[0].name.clear();
        std::string textures;
        for (TextureRef* ref : texture_refs(one.materials[0])) {
            if (ref->texture >= 0) {
                const auto t = static_cast<std::size_t>(ref->texture);
                textures += model.textures[t].content_hash;
                if (std::ranges::find(item.uses, t) == item.uses.end()) item.uses.push_back(t);
                ref->texture = 0;
            } else {
                textures += '-';
            }
        }
        Sha256 hash;
        hash.update(write_cooked(one, textures));
        item.content_hash = hash.hex();
        item.textures = static_cast<std::uint32_t>(item.uses.size());
        items.push_back(std::move(item));
    }
    const auto mesh_keys = keys(model.meshes);
    for (std::size_t i = 0; i < model.meshes.size(); ++i) {
        const MeshData& mesh = model.meshes[i];
        Item item{.type = AssetType::mesh, .index = static_cast<std::uint32_t>(i), .key = mesh_keys[i],
                  .name = mesh.name, .content_hash = {}, .bounds = mesh.bounds, .triangles = mesh.triangles(),
                  .memory = mesh.byte_size(), .uses = {}};
        Model one;
        one.meshes.push_back(mesh);
        one.meshes[0].name.clear();
        for (Submesh& s : one.meshes[0].submeshes) s.material = -1;
        item.content_hash = hash_of(one);
        std::set<std::int32_t> materials;
        std::set<std::size_t> textures;
        for (const Submesh& s : mesh.submeshes) {
            if (s.material < 0 || !materials.insert(s.material).second) continue;
            const std::size_t at = first_material + static_cast<std::size_t>(s.material);
            item.uses.push_back(at);
            textures.insert(items[at].uses.begin(), items[at].uses.end());
        }
        item.materials = static_cast<std::uint32_t>(materials.size());
        item.textures = static_cast<std::uint32_t>(textures.size());
        items.push_back(std::move(item));
    }
    const auto clip_keys = keys(model.animations);
    for (std::size_t i = 0; i < model.animations.size(); ++i) {
        const AnimationData& clip = model.animations[i];
        Item item{.type = AssetType::animation, .index = static_cast<std::uint32_t>(i), .key = clip_keys[i], .name = clip.name, .content_hash = {}, .uses = {}};
        for (const AnimationChannel& c : clip.channels) item.memory += (c.times.size() + c.values.size()) * sizeof(float);
        Model one;
        one.animations.push_back(clip);
        one.animations[0].name.clear();
        item.content_hash = hash_of(one);
        items.push_back(std::move(item));
    }
    return items;
}

struct Request {
    fs::path root, cache;
    std::string path;   // the source's name
    std::string file;   // where it is, relative to the root: the same, but for a file of DatabaseConfig::files
    ImportSettings settings;
    ImportLimits limits;
    std::uint64_t sequence = 0;
    std::uint64_t cache_limit = 0;
    // The RGBA8 bytes held for the encoder, shared by all imports of a database.
    std::atomic<std::size_t>* backlog = nullptr;
    std::size_t backlog_limit = 0;
    // The key of what is published in final form, if anything: the same content again needs no encode.
    std::string published{};
    Stamp settings_stamp{};  // of "<path>.import", taken before the settings were read from it
    bool release_pixels = false;
    std::shared_ptr<TextureStore> textures{};
    std::optional<std::string> shipped{};  // of a shipped game: the key of its cooked file; empty: it has none
    std::shared_ptr<std::atomic<bool>> cancel{};  // limits.cancel points at it
};

// Fills in the textures a cooked model left to their own files; false if one of those is gone.
bool take_textures(Model& model, TextureStore& store) {
    for (TextureData& t : model.textures) {
        const MipChain& mips = t.mips;
        if (!mips.empty() && !mips[0].bytes.empty()) continue;
        auto found = store.find(t.key);
        if (!found) return false;
        found->texture.name = t.name;
        t = std::move(found->texture);
    }
    return true;
}



fs::path cache_file(const fs::path& cache, const std::string& key) {
    return cache.empty() ? fs::path{} : cache / (key + ".aecook");
}

bool is_gltf(const fs::path& path) {
    std::string ext = path.extension().string();
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext == ".gltf" || ext == ".glb" || ext == ".stl";
}

Done run_import(const Request& r, JobSystem& jobs) {
    const auto start = std::chrono::steady_clock::now();
    const auto wall = fs::file_time_type::clock::now();
    Done done;
    done.path = r.path;
    done.sequence = r.sequence;
    if (r.shipped) {
        const fs::path cached = cache_file(r.cache, *r.shipped);
        Result<Cooked> cooked = fail(ErrorCode::not_found, "this game has no cooked form of it", r.path);
        if (!r.shipped->empty()) {
            auto bytes = platform::read_large_file(cached);
            cooked = bytes ? read_cooked(*bytes) : Result<Cooked>(std::unexpected(std::move(bytes.error())));
            if (cooked && (cooked->key != *r.shipped || !take_textures(cooked->model, *r.textures)))
                cooked = fail(ErrorCode::invalid_value, "its cooked file is damaged", r.path);
        }
        if (!cooked) {
            done.errors = std::move(cooked.error());
        } else {
            done.key = *r.shipped;
            done.cache_hit = done.final_form = true;
            done.items = describe(cooked->model);
            done.warnings = cooked->model.warnings;
            if (r.release_pixels) release(cooked->model, cached, done.key);
            done.model = std::make_shared<const Model>(std::move(cooked->model));
        }
        done.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        return done;
    }
    // Stamped before reading, so that a change during the import is noticed by the next poll.
    done.stamps[r.path] = stamp_of(r.root / r.file);
    done.stamps[r.path + std::string(kSettingsSuffix)] = r.settings_stamp;

    if (r.cancel && *r.cancel) {
        done.errors = {{.code = ErrorCode::conflict, .message = "the import was cancelled", .path = r.path}};
        return done;
    }
    auto bundle = read_source(r.root, r.file, r.limits, &done.dependencies);
    // Whatever else lies among the players' files is not this file's to read.
    if (r.path != r.file && !done.dependencies.empty()) {
        bundle = fail(ErrorCode::permission_denied, "it refers to other files; give one that holds everything", r.path);
        done.dependencies.clear();
    }
    for (const std::string& dependency : done.dependencies) {
        Stamp s = stamp_of(r.root / dependency);
        // Written while we were reading: keep a stamp that cannot match.
        if (s.exists && s.time >= wall) s.size = UINTMAX_MAX;
        done.stamps[dependency] = s;
    }
    std::optional<Model> model;
    bool preview = false;  // import_source reduced the textures; the full ones are a second import
    if (!bundle) {
        done.errors = std::move(bundle.error());
    } else {
        done.key = cache_key(*bundle, r.settings);
        const fs::path cached = cache_file(r.cache, done.key);
        std::vector<Warning> cache_warnings;
        std::error_code ec;
        if (!cached.empty() && fs::exists(cached, ec)) {
            auto bytes = platform::read_large_file(cached, std::size_t{1} << 30, r.limits.links);
            const bool gone = !bytes && bytes.error().front().code == ErrorCode::not_found;  // just evicted
            Result<Cooked> cooked = bytes ? read_cooked(*bytes) : Result<Cooked>(std::unexpected(std::move(bytes.error())));
            const bool whole = cooked && cooked->key == done.key && take_textures(cooked->model, *r.textures);
            if (whole) {
                model = std::move(cooked->model);
                done.cache_hit = true;
                fs::last_write_time(cached, fs::file_time_type::clock::now(), ec);  // recently used
            } else if (!gone && !(cooked && cooked->key == done.key)) {  // a texture file trimmed away is no damage
                cache_warnings.push_back({"cache_corrupt", "cached file was unreadable and has been rebuilt", cached.string()});
            }
        }
        if (!model) {
            const auto keep = [&](std::size_t bytes) {
                // A model alone is always kept, so that a single import is seen as soon as it can be.
                const std::size_t before = r.backlog->fetch_add(bytes);
                if (before == 0 || before + bytes <= r.backlog_limit) {
                    done.held = bytes;
                    return true;
                }
                r.backlog->fetch_sub(bytes);
                preview = true;
                return false;
            };
            auto imported = import_source(*bundle, r.settings, r.limits, &jobs, keep, r.textures.get());
            if (!imported) {
                done.errors = std::move(imported.error());
            } else {
                model = std::move(*imported);
            }
        }
        if (model) {
            done.preview = preview && !model->textures.empty();
            // Textures that others have had encoded already leave nothing to do.
            done.final_form = done.cache_hit || r.settings.compression == TextureCompression::none ||
                              std::ranges::all_of(model->textures, [](const TextureData& t) { return t.format != TextureFormat::rgba8; });
            // Nothing to encode, so the cooked file is already final.
            if (!done.cache_hit && done.final_form) {
                if (r.cancel && *r.cancel) {
                    done.errors = {{.code = ErrorCode::conflict, .message = "the import was cancelled", .path = r.path}};
                    return done;
                }
                write_cache(cached, r.cache_limit, *model, done.key, *r.textures, cache_warnings);
            }
            done.items = describe(*model);
            done.warnings = model->warnings;
            done.warnings.insert(done.warnings.end(), cache_warnings.begin(), cache_warnings.end());
            if (r.release_pixels && done.final_form) release(*model, cached, done.key);
            done.model = std::make_shared<const Model>(std::move(*model));
        }
    }
    done.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    return done;
}

}  // namespace

std::string_view to_string(AssetType type) {
    constexpr std::string_view names[] = {"model", "mesh", "material", "texture", "animation"};
    return names[static_cast<std::size_t>(type)];
}
std::string_view to_string(AssetStatus status) {
    constexpr std::string_view names[] = {"pending", "ready", "failed", "stale", "removed"};
    return names[static_cast<std::size_t>(status)];
}

Json to_json(const AssetInfo& a) {
    Json out = Json::make_object();
    out.set("ref", a.ref);
    out.set("name", a.name);
    out.set("type", to_string(a.type));
    out.set("status", to_string(a.status));
    out.set("version", a.version);
    out.set("source", a.source);
    out.set("content_hash", a.content_hash);
    const auto vec = [](const Vec3& v) { return Json(Json::Array{v.x, v.y, v.z}); };
    Json bounds = Json::make_object();
    bounds.set("min", vec(a.bounds.min));
    bounds.set("max", vec(a.bounds.max));
    out.set("bounds", std::move(bounds));
    out.set("triangles", a.triangles);
    out.set("materials", a.materials);
    out.set("textures", a.textures);
    out.set("memory_bytes", a.memory_bytes);
    out.set("encoding", a.encoding);
    Json dependencies = Json::make_array();
    for (const std::string& d : a.dependencies) dependencies.push(d);
    out.set("dependencies", std::move(dependencies));
    Json warnings = Json::make_array();
    for (const Warning& w : a.warnings) warnings.push(to_json(w));
    out.set("warnings", std::move(warnings));
    if (!a.errors.empty()) out.set("error", to_json(a.errors));
    return out;
}

struct AssetDatabase::Impl {
    std::shared_ptr<TextureStore> textures, file_textures;
    static bool is_file(std::string_view source) { return source.starts_with(kFilePrefix); }
    struct Source {
        std::string path;
        ImportSettings settings;
        std::vector<std::string> settings_problems;
        bool recook = false;  // the texel bytes are gone from the cache: make them again, whatever the key
        AssetHandle handle{};
        std::uint64_t requested = 0, applied = 0;
        std::shared_ptr<const Model> model;
        std::string key;
        std::vector<std::string> dependencies;
        Stamps known;
        std::optional<Stamps> changing;
        Errors errors;
        std::vector<AssetHandle> items;  // sub-assets of the current content
        bool final_form = false;         // the published textures are not waiting for an encode
        bool preview = false;            // they are reduced
        std::shared_ptr<std::atomic<bool>> cancel;
    };
    struct EncodeTask {
        Request request;
        std::string key;
        std::vector<std::string> dependencies;
        std::shared_ptr<const Model> model;  // null: only a preview was published, so import the source first
        std::size_t held = 0;
        std::size_t size = 0;  // bytes of the preview, to finish small models first
    };
    struct Entry {
        AssetInfo info;  // status, errors and source are filled from the Source when read
        std::string source;
        std::optional<std::uint32_t> index;  // unset for the model itself
        bool removed = false;
        std::vector<std::string> uses;       // refs
    };

    DatabaseConfig config;
    JobSystem* jobs = nullptr;
    Logger* log = nullptr;
    std::map<std::string, Source> sources;
    std::map<AssetHandle, Entry> entries;
    std::map<std::string, AssetHandle> by_ref;
    std::uint64_t next_handle = 1;
    std::uint64_t next_sequence = 1;
    std::vector<JobSystem::Handle> running;

    std::mutex mutex;  // guards completed and the encode queue
    std::vector<Done> completed;
    // One encode at a time, on a job of its own that resubmits itself, so that imports keep running.
    // It waits until no import is running, so that every model is seen before anyone's textures are finished.
    std::deque<EncodeTask> encodes;
    std::size_t imports_in_flight = 0;
    JobSystem::Handle encoder;
    bool encoder_running = false;
    bool encode_active = false;  // a task has left the queue and is being encoded
    std::atomic<bool> stopping{false};
    std::atomic<std::size_t> backlog{0};

    // Call with `mutex` held.
    void start_encoder() {
        encoder_running = true;
        encoder = jobs->submit([this] { encode_one(); });
    }

    // Call with `mutex` held.
    bool encoder_has_work() const { return !encodes.empty() && !stopping && imports_in_flight == 0; }

    void encode_one() {
        std::optional<EncodeTask> task;
        {
            const std::lock_guard lock(mutex);
            if (encoder_has_work()) {
                // Held RGBA8 first, to free it; then the previews, smallest first.
                const auto next = std::ranges::min_element(encodes, {}, [](const EncodeTask& t) {
                    return std::pair(t.model == nullptr, t.size);
                });
                task = std::move(*next);
                encodes.erase(next);
                encode_active = true;
            }
        }
        std::optional<Done> done;
        if (task) {
            const std::size_t held = task->held;
            try {
                done = encode(*task);
            } catch (const std::exception& e) {
                report(LogLevel::error, "texture encode failed", Json(e.what()));
            }
            task.reset();
            backlog.fetch_sub(held);
        }
        const std::lock_guard lock(mutex);
        if (done) completed.push_back(std::move(*done));
        encode_active = false;
        if (encoder_has_work()) start_encoder();
        else encoder_running = false;
    }

    std::optional<Done> encode(const EncodeTask& task) {
        const auto start = std::chrono::steady_clock::now();
        const Request& r = task.request;
        std::shared_ptr<const Model> source = task.model;
        if (!source) {
            std::vector<std::string> dependencies;
            auto bundle = read_source(r.root, r.file, r.limits, &dependencies);
            // Changed or gone since the preview: the next poll imports it again.
            if (!bundle || cache_key(*bundle, r.settings) != task.key) return std::nullopt;
            auto full = import_source(*bundle, r.settings, r.limits, jobs, {}, r.textures.get());
            if (!full) {
                report(LogLevel::error, "full texture import failed", Json(full.error().front().message));
                return std::nullopt;
            }
            source = std::make_shared<const Model>(std::move(*full));
        }
        // Two workers stay free for imports.
        const unsigned workers = jobs->worker_count() > 2 ? jobs->worker_count() - 2 : 1;
        auto encoded = compressed(*source, r.settings.compression, jobs, workers, r.cancel ? r.cancel.get() : &stopping, r.textures.get());
        if (!encoded) {
            if (!stopping && !(r.cancel && *r.cancel)) report(LogLevel::error, "texture encode failed", Json(encoded.error().front().message));
            return std::nullopt;
        }
        Model& model = *encoded;
        std::vector<Warning> cache_warnings;
        if (r.cancel && *r.cancel) return std::nullopt;  // forgotten while it was encoded: nothing of it is kept
        write_cache(cache_file(r.cache, task.key), r.cache_limit, model, task.key, *r.textures, cache_warnings);
        Done done;
        done.path = r.path;
        done.sequence = r.sequence;
        done.key = task.key;
        done.dependencies = task.dependencies;
        done.items = describe(model);
        done.warnings = model.warnings;
        done.warnings.insert(done.warnings.end(), cache_warnings.begin(), cache_warnings.end());
        if (r.release_pixels) release(model, cache_file(r.cache, task.key), task.key);
        done.model = std::make_shared<const Model>(std::move(model));
        done.final_form = done.encode_result = true;
        done.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        return done;
    }

    // Posts an import's result and, under the same lock so that it cannot overtake it, queues the encode.
    void post(const Request& request, Done done) {
        const std::lock_guard lock(mutex);
        --imports_in_flight;
        std::optional<EncodeTask> task;
        if (done.model && !done.final_form && done.key != request.published) {
            std::size_t size = 0;
            for (const Item& item : done.items) size += static_cast<std::size_t>(item.memory);
            task = EncodeTask{request, done.key, done.dependencies, done.preview ? nullptr : done.model, done.held, size};
        } else {
            backlog.fetch_sub(done.held);
        }
        completed.push_back(std::move(done));
        if (task) queue(std::move(*task));
        if (!encoder_running && encoder_has_work()) start_encoder();
    }

    // Call with `mutex` held. Replaces what was queued for the same source.
    void queue(EncodeTask task) {
        std::erase_if(encodes, [&](const EncodeTask& t) {
            if (t.request.path != task.request.path) return false;
            backlog.fetch_sub(t.held);
            return true;
        });
        encodes.push_back(std::move(task));
    }

    // Imports again what has lost its texel bytes; once, until that has published or the file changes.
    void recook_lost() {
        for (auto& [path, source] : sources) {
            if (source.recook || source.requested > source.applied || !source.model || !source.model->pixels) continue;
            if (!source.model->pixels->lost()) continue;
            source.recook = true;
            report(LogLevel::warn, "cooked textures lost; importing again",
                   Json(Json::Object{{"source", path}, {"why", source.model->pixels->failure()}}));
            submit(source);
        }
    }

    std::vector<std::string> scan_images;  // found by a scan, waiting for the models that may use them

    std::size_t imports_running() {
        std::size_t finished = 0;
        {
            const std::lock_guard lock(mutex);
            finished = static_cast<std::size_t>(std::ranges::count(completed, false, &Done::encode_result));
        }
        std::size_t waiting = 0;
        for (const auto& [path, source] : sources) waiting += source.requested > source.applied;
        return waiting > finished ? waiting - finished : 0;
    }

    void wait_imports() {
        for (const JobSystem::Handle& job : running) (void)jobs->wait(job);
        running.clear();
    }

    void report(LogLevel level, std::string_view message, Json fields) {
        if (log) log->log(level, "assets", message, std::move(fields));
    }

    Entry& entry_for(const std::string& ref) {
        auto [it, added] = by_ref.try_emplace(ref, AssetHandle{next_handle});
        if (added) {
            Entry& e = entries[it->second];
            e.info.handle = it->second;
            e.info.ref = ref;
            ++next_handle;
        }
        return entries.at(it->second);
    }

    // The model entry's warnings about the settings file, in place of the ones it had.
    bool told_gone = false;

    void show_settings_problems(const Source& source) {
        std::vector<Warning>& warnings = entry_for(source.path).info.warnings;
        std::erase_if(warnings, [](const Warning& w) { return w.code == "import_settings"; });
        for (const std::string& problem : source.settings_problems) warnings.push_back({"import_settings", problem});
    }

    void submit(Source& source) {
        source.requested = next_sequence++;
        // The file beside the source is the one place the settings are kept, so it is read each time.
        const bool mine = is_file(source.path);
        const Stamp settings_stamp = mine ? Stamp{} : stamp_of(config.root / (source.path + std::string(kSettingsSuffix)));
        SavedSettings saved = mine ? SavedSettings{config.settings, {}} : read_import_settings(config.root, source.path, config.settings);
        source.settings = saved.settings;
        // Said once for the project, not for every file of it.
        if (saved.gone && !told_gone) {
            told_gone = true;
            report(LogLevel::info, "import settings that no longer exist (meshlet_*, ray_proxy_*) are ignored",
                   Json(Json::Object{{"first", source.path}}));
        }
        if (saved.problems != source.settings_problems) {
            for (const std::string& problem : saved.problems) {
                report(LogLevel::warn, "import settings", Json(Json::Object{{"source", source.path}, {"problem", problem}}));
            }
        }
        source.settings_problems = std::move(saved.problems);
        show_settings_problems(source);
        if (!source.cancel) source.cancel = std::make_shared<std::atomic<bool>>(false);
        const std::string file = mine ? source.path.substr(kFilePrefix.size()) : source.path;
        Request request{mine ? config.files : config.root, mine ? config.files_cache : config.cache_dir, source.path, file, source.settings,
                        mine ? config.file_limits : config.limits, source.requested, config.max_cache_bytes,
                        &backlog,      config.max_uncompressed_bytes, source.final_form && !source.recook ? source.key : std::string(),
                        settings_stamp,   config.release_pixels, mine ? file_textures : textures};
        request.cancel = source.cancel;
        request.limits.cancel = source.cancel.get();
        if (!mine && !config.cooked.empty()) {
            const auto found = config.cooked.find(source.path);
            request.shipped = found == config.cooked.end() ? std::string() : found->second;
        }
        {
            const std::lock_guard lock(mutex);
            ++imports_in_flight;
        }
        running.push_back(jobs->submit([this, request = std::move(request)] {
            Done done;
            // A result must always arrive, or the source would stay pending.
            try {
                if (config.slower.count() > 0) std::this_thread::sleep_for(config.slower);
                done = run_import(request, *jobs);
            } catch (const std::exception& e) {
                done = Done{};
                done.path = request.path;
                done.sequence = request.sequence;
                done.errors = {{.code = ErrorCode::internal, .message = std::format("import failed: {}", e.what())}};
            }
            post(request, std::move(done));
        }));
    }

    void wait_all() {
        wait_imports();
        for (;;) {
            JobSystem::Handle job;
            {
                const std::lock_guard lock(mutex);
                if (!encoder_running) return;
                job = encoder;
            }
            (void)jobs->wait(job);
            const std::lock_guard lock(mutex);
            if (encoder == job) encoder_running = encode_active = false;  // it threw before it could say so
        }
    }

    AssetInfo info_of(const Entry& e) const {
        AssetInfo out = e.info;
        const Source& s = sources.at(e.source);
        out.source = s.path;
        if (e.removed) out.status = AssetStatus::removed;
        else if (!s.model) out.status = s.errors.empty() ? AssetStatus::pending : AssetStatus::failed;
        else out.status = s.errors.empty() ? AssetStatus::ready : AssetStatus::stale;
        out.importing = s.requested > s.applied;
        out.encoding = !e.removed && s.model && !s.final_form;
        out.preview = !e.removed && s.model && s.preview;
        out.errors = s.errors;
        return out;
    }

    void publish(Source& source, Done& done) {
        const bool image = !is_gltf(source.path);
        source.model = done.model;
        source.recook = false;
        source.key = done.key;
        source.final_form = done.final_form;
        source.preview = done.preview && !done.final_form;
        source.dependencies = done.dependencies;

        Entry& model = entry_for(source.path);
        model.info.name = fs::path(source.path).stem().string();
        model.info.type = image ? AssetType::texture : AssetType::model;
        model.info.version += 1;
        model.info.content_hash = done.key;
        model.info.warnings = done.warnings;
        show_settings_problems(source);
        model.info.dependencies = done.dependencies;
        model.info.triangles = model.info.memory_bytes = 0;
        model.info.materials = static_cast<std::uint32_t>(done.model->materials.size());
        model.info.textures = static_cast<std::uint32_t>(done.model->textures.size());
        model.info.bounds = {};
        model.uses.clear();
        model.removed = false;

        std::set<AssetHandle> present;
        std::vector<std::string> refs(done.items.size());
        source.items.clear();
        bool first_mesh = true;
        for (std::size_t i = 0; i < done.items.size(); ++i) {
            const Item& item = done.items[i];
            model.info.memory_bytes += item.memory;
            model.info.triangles += item.triangles;
            if (item.type == AssetType::mesh) {
                Bounds& b = model.info.bounds;
                // Mesh space, without node transforms.
                if (first_mesh) b = item.bounds;
                b.min = {std::min(b.min.x, item.bounds.min.x), std::min(b.min.y, item.bounds.min.y), std::min(b.min.z, item.bounds.min.z)};
                b.max = {std::max(b.max.x, item.bounds.max.x), std::max(b.max.y, item.bounds.max.y), std::max(b.max.z, item.bounds.max.z)};
                first_mesh = false;
            }
            if (image) continue;
            refs[i] = std::format("{}#{}/{}", source.path, to_string(item.type), item.key);
            Entry& e = entry_for(refs[i]);
            // The same content in another format is a new version too: what is behind the handle changed.
            if (e.info.content_hash != item.content_hash || e.info.memory_bytes != item.memory || e.removed) {
                e.info.version += 1;
            }
            e.source = source.path;
            e.index = item.index;
            e.removed = false;
            e.info.name = item.name.empty() ? item.key : item.name;
            e.info.type = item.type;
            e.info.content_hash = item.content_hash;
            e.info.bounds = item.bounds;
            e.info.triangles = item.triangles;
            e.info.materials = item.materials;
            e.info.textures = item.textures;
            e.info.memory_bytes = item.memory;
            e.uses.clear();
            for (const std::size_t used : item.uses) e.uses.push_back(refs[used]);
            e.info.dependencies = e.uses;
            present.insert(e.info.handle);
            source.items.push_back(e.info.handle);
        }
        for (auto& [handle, e] : entries) {
            if (e.source == source.path && e.index && !present.contains(handle)) e.removed = true;
        }
        // The renderer's rays take the full detail, not the reduced form, so that is what counts.
        if (model.info.triangles > config.max_unique_ray_triangles) {
            model.info.warnings.push_back({"ray_triangle_budget",
                                           std::format("{} unique triangles, and rays trace every one of them; the budget is {}",
                                                       model.info.triangles, config.max_unique_ray_triangles), ""});
        }
    }
};

AssetDatabase::AssetDatabase(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
AssetDatabase::~AssetDatabase() {
    impl_->stopping = true;
    for (const auto& [path, source] : impl_->sources)
        if (source.cancel) *source.cancel = true;
    impl_->wait_all();
}

Result<std::unique_ptr<AssetDatabase>> AssetDatabase::open(DatabaseConfig config, JobSystem& jobs, Logger* log) {
    if (auto valid = validate(config.settings); !valid) return std::unexpected(std::move(valid.error()));
    std::error_code ec;
    config.root = fs::canonical(config.root, ec);
    if (ec || !fs::is_directory(config.root, ec)) return fail(ErrorCode::not_found, "asset root is not a directory");
    if (!config.cache_dir.empty() && config.cooked.empty()) {
        fs::create_directories(config.cache_dir, ec);
        if (ec) return fail(ErrorCode::permission_denied, "cannot create the cache directory: " + ec.message());
    }
    auto impl = std::make_unique<Impl>();
    impl->config = std::move(config);
    // Players' files come from anywhere: one file each, and no link to another.
    impl->config.file_limits.links = platform::Links::refuse;
    impl->config.file_limits.max_files = 0;
    if (impl->config.file_limits.max_processor_seconds == 0) impl->config.file_limits.max_processor_seconds = 300;
    if (impl->config.file_limits.max_unpacked_bytes == 0) impl->config.file_limits.max_unpacked_bytes = std::size_t{8} << 30;
    if (!impl->config.files.empty()) {
        // A folder of saved games may come from a stranger, and a link in it would have us write wherever it points.
        if (impl->config.files_cache.empty()) impl->config.files_cache = impl->config.files / "cache";
        const fs::path cache = impl->config.files_cache;
        std::vector<fs::path> links;
        if (!platform::is_link(cache))
            for (fs::directory_iterator it(cache, ec), end; !ec && it != end; it.increment(ec))
                if (std::error_code each; it->is_symlink(each)) links.push_back(it->path());
        for (const fs::path& link : links) fs::remove(link, ec);
        impl->file_textures = std::make_shared<TextureStore>(cache, platform::Links::refuse);
        if (!platform::is_link(cache)) trim(cache, impl->config.max_cache_bytes);
    }
    impl->textures = std::make_shared<TextureStore>(impl->config.cache_dir);
    impl->jobs = &jobs;
    impl->log = log;
    if (!impl->config.cache_dir.empty() && impl->config.cooked.empty()) trim(impl->config.cache_dir, impl->config.max_cache_bytes);
    return std::unique_ptr<AssetDatabase>(new AssetDatabase(std::move(impl)));
}

Result<AssetHandle> AssetDatabase::request_import(std::string_view path, std::optional<ImportSettings> settings) {
    const bool mine = Impl::is_file(path);
    const fs::path relative = fs::path(mine ? path.substr(kFilePrefix.size()) : path).lexically_normal();
    if (mine) {
        if (impl_->config.files.empty()) return fail(ErrorCode::not_found, "there are no players' files here", std::string(path));
        if (relative.generic_string() != path.substr(kFilePrefix.size()) || relative.has_parent_path())
            return fail(ErrorCode::permission_denied, "that is not the name of a player's file", std::string(path));
        std::error_code ec;
        if (settings || !fs::is_regular_file(fs::symlink_status(impl_->config.files / relative, ec)))
            return fail(ErrorCode::not_found, "there is no such file", std::string(path));
        fs::create_directories(impl_->config.files_cache, ec);  // made with the first file, not with the database
        if (platform::is_link(impl_->config.files) || platform::is_link(impl_->config.files_cache))
            return fail(ErrorCode::permission_denied, "a folder of players' files is a link", std::string(path));
    }
    if (path.find('\0') != std::string_view::npos || relative.empty() || relative.is_absolute() || *relative.begin() == "..") {
        return fail(ErrorCode::permission_denied, "source path must stay inside the asset root", std::string(path));
    }
    if (!is_importable(relative)) return fail(ErrorCode::capability_missing, "not an importable file type", std::string(path));
    // '#' separates a source from its sub-assets in references.
    if (path.find('#') != std::string_view::npos) {
        return fail(ErrorCode::invalid_value, "asset file names must not contain '#'", std::string(path));
    }
    if (auto inside = platform::resolve_within(mine ? impl_->config.files : impl_->config.root, relative); !inside) {
        return std::unexpected(std::move(inside.error()));
    }
    if (settings) {
        if (auto valid = validate(*settings); !valid) return std::unexpected(std::move(valid.error()));
    }
    const std::string key = mine ? std::string(path) : relative.generic_string();
    if (settings) {
        if (auto saved = write_import_settings(impl_->config.root, key, *settings, impl_->config.settings); !saved) {
            return std::unexpected(std::move(saved.error()));
        }
    }
    auto [it, added] = impl_->sources.try_emplace(key);
    Impl::Source& source = it->second;
    if (added) {
        source.path = key;
        Impl::Entry& entry = impl_->entry_for(key);
        entry.source = key;
        entry.info.name = relative.stem().string();
        entry.info.type = is_gltf(relative) ? AssetType::model : AssetType::texture;
        source.handle = entry.info.handle;
    }
    impl_->submit(source);
    return source.handle;
}

void AssetDatabase::check_pixels() {
    for (auto& [path, source] : impl_->sources) {
        if (source.model && source.model->pixels) source.model->pixels->check();
    }
    impl_->recook_lost();
}

std::string AssetDatabase::cache_key_of(std::string_view path) const {
    const auto found = impl_->sources.find(fs::path(path).lexically_normal().generic_string());
    if (found == impl_->sources.end()) return {};
    const Impl::Source& source = found->second;
    return source.model && source.final_form && source.errors.empty() && source.requested == source.applied ? source.key : std::string();
}

ImportSettings AssetDatabase::settings_of(std::string_view path) const {
    const std::string key = fs::path(path).lexically_normal().generic_string();
    return read_import_settings(impl_->config.root, key, impl_->config.settings).settings;
}

std::vector<ImportEvent> AssetDatabase::apply_completed() {
    impl_->recook_lost();
    std::vector<Done> done;
    {
        const std::lock_guard lock(impl_->mutex);
        done.swap(impl_->completed);
    }
    std::ranges::stable_sort(done, {}, &Done::sequence);  // an encode follows its import
    std::vector<ImportEvent> events;
    for (Done& d : done) {
        const auto found = impl_->sources.find(d.path);
        if (found == impl_->sources.end()) continue;  // forgotten meanwhile
        Impl::Source& source = found->second;
        if (d.encode_result) {
            // Wanted if the source still holds the content that was encoded, in its unencoded form.
            if (!source.model || source.key != d.key || source.final_form) continue;
            impl_->publish(source, d);
            events.push_back({.handle = source.handle, .source = source.path, .ok = true, .changed = true,
                              .textures_encoded = true, .seconds = d.seconds, .errors = {}});
            continue;
        }
        source.applied = std::max(source.applied, d.sequence);
        if (d.sequence != source.requested) continue;  // superseded by a later request
        source.known = d.stamps;
        source.changing.reset();
        ImportEvent event{.handle = source.handle, .source = source.path, .ok = d.model != nullptr,
                          .cache_hit = d.cache_hit, .seconds = d.seconds, .errors = d.errors};
        Json fields = Json::make_object();
        fields.set("source", source.path);
        if (d.model) {
            source.errors.clear();
            // The same content, already encoded (there is no cache to say so): keep what is published.
            if (source.model && !source.recook && source.key == d.key && source.final_form && !d.final_form) {
                d.model = source.model;
                d.final_form = true;
            }
            event.changed = !source.model || source.recook || source.key != d.key || (d.final_form && !source.final_form);
            if (event.changed) impl_->publish(source, d);
            fields.set("cache_hit", d.cache_hit);
            fields.set("seconds", d.seconds);
            impl_->report(LogLevel::info, "imported", std::move(fields));
        } else {
            source.errors = d.errors;
            // Watch what the broken source asked for as well as what the good one used.
            if (d.dependencies.empty()) {
                for (const std::string& dependency : source.dependencies) {
                    source.known[dependency] = stamp_of(impl_->config.root / dependency);
                }
            }
            fields.set("error", to_json(d.errors));
            impl_->report(LogLevel::error, source.model ? "import failed; keeping the last good version" : "import failed",
                          std::move(fields));
        }
        events.push_back(std::move(event));
    }
    if (impl_->imports_running() == 0) {
        impl_->wait_imports();  // forget finished jobs
        if (!impl_->scan_images.empty()) {
            std::set<std::string> used;
            for (const auto& [path, source] : impl_->sources) used.insert(source.dependencies.begin(), source.dependencies.end());
            for (const std::string& path : std::exchange(impl_->scan_images, {})) {
                if (!used.contains(path) && !impl_->sources.contains(path)) (void)request_import(path);
            }
        }
    }
    return events;
}

std::size_t AssetDatabase::pending() const {
    std::size_t waiting = impl_->scan_images.size();
    for (const auto& [path, source] : impl_->sources) waiting += source.requested > source.applied;
    return waiting;
}

void AssetDatabase::wait_idle() { impl_->wait_all(); }

std::size_t AssetDatabase::previews() const {
    return static_cast<std::size_t>(std::ranges::count_if(impl_->sources, [](const auto& entry) { return entry.second.preview; }));
}

std::size_t AssetDatabase::unfinished() const {
    return static_cast<std::size_t>(std::ranges::count_if(impl_->sources, [](const auto& entry) {
        const auto& s = entry.second;
        return s.requested > s.applied || (s.model && !s.final_form);
    }));
}

std::size_t AssetDatabase::encoding() const {
    const std::lock_guard lock(impl_->mutex);
    const auto unapplied = static_cast<std::size_t>(std::ranges::count(impl_->completed, true, &Done::encode_result));
    return impl_->encodes.size() + (impl_->encode_active ? 1 : 0) + unapplied;
}

bool AssetDatabase::forget(std::string_view source) {
    const auto found = impl_->sources.find(std::string(source));
    if (found == impl_->sources.end()) return false;
    const std::string path = found->first;
    for (auto entry = impl_->entries.begin(); entry != impl_->entries.end();) {
        if (entry->second.source != path) {
            ++entry;
            continue;
        }
        impl_->by_ref.erase(entry->second.info.ref);
        entry = impl_->entries.erase(entry);
    }
    {
        const std::lock_guard lock(impl_->mutex);
        std::erase_if(impl_->encodes, [&](const Impl::EncodeTask& t) {
            if (t.request.path != path) return false;
            impl_->backlog.fetch_sub(t.held);
            return true;
        });
    }
    if (found->second.cancel) *found->second.cancel = true;
    impl_->sources.erase(found);
    return true;
}

std::vector<std::string> AssetDatabase::forget_deleted() {
    std::vector<std::string> dropped;
    if (!impl_->config.cooked.empty()) return dropped;  // there are no sources to be gone
    for (const auto& [path, source] : impl_->sources) {
        std::error_code ec;
        // Only when the answer is certain, and no import is on its way.
        if (Impl::is_file(path) || source.requested > source.applied || fs::exists(impl_->config.root / path, ec) || ec) continue;
        dropped.push_back(path);
    }
    for (const std::string& path : dropped) forget(path);
    return dropped;
}

std::uint64_t AssetDatabase::trim_cache() {
    return impl_->config.cache_dir.empty() ? 0 : trim(impl_->config.cache_dir, impl_->config.max_cache_bytes);
}

Result<AssetHandle> AssetDatabase::import_now(std::string_view path, std::optional<ImportSettings> settings) {
    auto handle = request_import(path, settings);
    if (!handle) return handle;
    impl_->wait_imports();
    for (const ImportEvent& event : apply_completed()) {
        if (event.handle == *handle && !event.ok) return std::unexpected(event.errors);
    }
    return handle;
}

Result<std::vector<std::string>> AssetDatabase::request_scan(std::string_view directory) {
    constexpr std::size_t kMaxEntries = 200'000, kMaxSources = 4096;
    const fs::path& root = impl_->config.root;
    fs::path from = root;
    if (!directory.empty()) {
        auto inside = platform::resolve_within(root, directory);
        if (!inside) return std::unexpected(std::move(inside.error()));
        from = std::move(*inside);
    }
    std::error_code ec;
    if (!fs::is_directory(from, ec)) return fail(ErrorCode::not_found, "not a directory", std::string(directory));
    std::vector<std::string> models, images;
    std::size_t entries = 0;
    fs::recursive_directory_iterator it(from, fs::directory_options::skip_permission_denied, ec);
    for (const fs::recursive_directory_iterator end; !ec && it != end; it.increment(ec)) {
        if (++entries > kMaxEntries || models.size() + images.size() > kMaxSources) {
            return fail(ErrorCode::limit_exceeded, "too many files to scan; name a smaller directory");
        }
        if (it->path().filename().string().starts_with(".")) {
            if (it->is_directory(ec)) it.disable_recursion_pending();
            continue;
        }
        if (!it->is_regular_file(ec) || !is_importable(it->path())) continue;
        const std::string relative = it->path().lexically_relative(root).generic_string();
        if (impl_->sources.contains(relative)) continue;
        (is_gltf(it->path()) ? models : images).push_back(relative);
    }
    if (ec) return fail(ErrorCode::internal, "cannot scan the asset root: " + ec.message());
    std::ranges::sort(models);
    std::ranges::sort(images);
    std::vector<std::string> requested;
    // A link that leaves the root is not part of the project.
    for (const std::string& path : models) {
        if (request_import(path)) requested.push_back(path);
    }
    // With no model on its way there is nothing to wait for.
    if (impl_->imports_running() == 0 && requested.empty()) {
        std::set<std::string> used;
        for (const auto& [path, source] : impl_->sources) used.insert(source.dependencies.begin(), source.dependencies.end());
        for (const std::string& path : images) {
            if (!used.contains(path) && request_import(path)) requested.push_back(path);
        }
    } else {
        impl_->scan_images.insert(impl_->scan_images.end(), images.begin(), images.end());
    }
    return requested;
}

Result<std::size_t> AssetDatabase::scan() {
    auto requested = request_scan();
    if (!requested) return std::unexpected(std::move(requested.error()));
    const std::size_t before = impl_->sources.size() - requested->size();
    impl_->wait_imports();
    apply_completed();  // requests the images
    impl_->wait_imports();
    apply_completed();
    return impl_->sources.size() - before;
}

std::vector<std::string> AssetDatabase::poll_files() {
    std::vector<std::string> requested;
    for (auto& [path, source] : impl_->sources) {
        if (Impl::is_file(path)) continue;  // only the engine writes those
        if (source.requested > source.applied) continue;  // being imported
        Stamps now;
        for (const auto& [file, stamp] : source.known) now[file] = stamp_of(impl_->config.root / file);
        if (now == source.known) {
            source.changing.reset();
        } else if (source.changing != now) {
            source.changing = std::move(now);  // wait for the writer to finish
        } else {
            source.changing.reset();
            impl_->submit(source);
            requested.push_back(path);
        }
    }
    return requested;
}

std::optional<AssetHandle> AssetDatabase::find(std::string_view ref) const {
    if (ref.starts_with("asset:")) ref.remove_prefix(6);
    const auto it = impl_->by_ref.find(std::string(ref));
    if (it == impl_->by_ref.end()) return std::nullopt;
    return it->second;
}

std::optional<AssetInfo> AssetDatabase::info(AssetHandle handle) const {
    const auto it = impl_->entries.find(handle);
    if (it == impl_->entries.end()) return std::nullopt;
    return impl_->info_of(it->second);
}

std::shared_ptr<const Model> AssetDatabase::model(AssetHandle handle) const {
    const auto it = impl_->entries.find(handle);
    if (it == impl_->entries.end() || it->second.removed) return nullptr;
    return impl_->sources.at(it->second.source).model;
}

std::optional<std::uint32_t> AssetDatabase::index_of(AssetHandle handle) const {
    const auto it = impl_->entries.find(handle);
    if (it == impl_->entries.end() || it->second.removed) return std::nullopt;
    if (it->second.index) return it->second.index;
    if (it->second.info.type == AssetType::texture) return 0;
    return std::nullopt;
}

AssetPage AssetDatabase::search(const AssetQuery& q) const {
    const auto lower = [](std::string_view text) {
        std::string out(text);
        for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return out;
    };
    const std::string text = lower(q.text);
    AssetPage page;
    for (const auto& [ref, handle] : impl_->by_ref) {
        AssetInfo info = impl_->info_of(impl_->entries.at(handle));
        if (q.type && info.type != *q.type) continue;
        if (q.status ? info.status != *q.status : info.status == AssetStatus::removed) continue;
        if (info.triangles < q.min_triangles || info.triangles > q.max_triangles) continue;
        if (q.with_warnings && info.warnings.empty()) continue;
        if (!text.empty() && lower(info.ref).find(text) == std::string::npos && lower(info.name).find(text) == std::string::npos) continue;
        if (page.total++ >= q.offset && page.items.size() < q.limit) page.items.push_back(std::move(info));
    }
    return page;
}

std::vector<AssetInfo> AssetDatabase::unused(std::span<const std::string> references) const {
    std::set<AssetHandle> used;
    std::vector<AssetHandle> open;
    const auto mark = [&](AssetHandle handle) {
        if (used.insert(handle).second) open.push_back(handle);
    };
    for (const std::string& ref : references) {
        const auto handle = find(ref);
        if (!handle) continue;
        const Impl::Entry& e = impl_->entries.at(*handle);
        mark(*handle);
        if (!e.index) {
            for (const AssetHandle item : impl_->sources.at(e.source).items) mark(item);
        }
    }
    for (std::size_t i = 0; i < open.size(); ++i) {
        const Impl::Entry& e = impl_->entries.at(open[i]);
        if (e.index) used.insert(impl_->sources.at(e.source).handle);
        for (const std::string& ref : e.uses) {
            if (const auto handle = find(ref)) mark(*handle);
        }
    }
    std::vector<AssetInfo> out;
    for (const auto& [ref, handle] : impl_->by_ref) {
        const Impl::Entry& e = impl_->entries.at(handle);
        if (!e.removed && !used.contains(handle)) out.push_back(impl_->info_of(e));
    }
    return out;
}

std::vector<std::vector<AssetInfo>> AssetDatabase::duplicates() const {
    std::map<std::pair<AssetType, std::string>, std::vector<AssetInfo>> groups;
    for (const auto& [ref, handle] : impl_->by_ref) {
        const Impl::Entry& e = impl_->entries.at(handle);
        if (e.removed || e.info.type == AssetType::model || e.info.content_hash.empty()) continue;
        // A standalone image is identified by its pixels, like a texture inside a model.
        std::string hash = e.info.content_hash;
        if (!e.index) {
            const auto& model = impl_->sources.at(e.source).model;
            if (!model || model->textures.size() != 1) continue;
            hash = model->textures[0].content_hash;
        }
        groups[{e.info.type, std::move(hash)}].push_back(impl_->info_of(e));
    }
    std::vector<std::vector<AssetInfo>> out;
    for (auto& [key, group] : groups) {
        if (group.size() > 1) out.push_back(std::move(group));
    }
    return out;
}

}  // namespace aether::assets
