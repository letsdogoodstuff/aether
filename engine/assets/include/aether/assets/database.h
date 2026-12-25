#pragma once

// The asset registry, import cache and file watcher.
//
// Owned by one thread (the simulation thread). Imports run as jobs and become visible only in
// apply_completed(), which the engine calls at a tick boundary. Handles never change meaning: a
// reimport replaces the content behind them and raises `version`; a failed one keeps the last good
// content and records why.
//
// With compression on (the default), a new source is published with rgba8 textures as soon as it is
// imported; a background encode later publishes the same content as bc7 and bc5, raising the version
// again. Only the encoded form is cached.

#include <chrono>
#include <map>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "aether/assets/settings.h"
#include "aether/assets/types.h"
#include "aether/core/error.h"
#include "aether/core/jobs.h"
#include "aether/core/log.h"

namespace aether::assets {

struct AssetHandle {
    std::uint64_t value = 0;
    explicit operator bool() const { return value != 0; }
    friend auto operator<=>(AssetHandle, AssetHandle) = default;
};

enum class AssetType : std::uint8_t { model, mesh, material, texture, animation };
enum class AssetStatus : std::uint8_t {
    pending,  // first import not applied yet
    ready,
    failed,   // never imported successfully
    stale,    // the last import failed; content is the last good one
    removed,  // the source no longer contains it
};
std::string_view to_string(AssetType type);
std::string_view to_string(AssetStatus status);

struct AssetInfo {
    AssetHandle handle{};
    std::string ref;     // "dir/file.glb" or "dir/file.glb#mesh/name"
    std::string name;
    AssetType type = AssetType::model;
    AssetStatus status = AssetStatus::pending;
    std::uint64_t version = 0;  // successful content changes
    std::string source;         // path relative to the asset root
    std::vector<std::string> dependencies;  // files (model) and sub-asset refs
    std::string content_hash;
    Bounds bounds{};
    std::uint64_t triangles = 0;
    std::uint64_t ray_triangles = 0;  // unique: each mesh counted once however often it is placed
    std::uint32_t materials = 0, textures = 0;
    std::uint64_t memory_bytes = 0;
    bool importing = false;  // an import of its source is queued or running
    bool preview = false;  // the published textures are reduced; full ones are on the way
    bool encoding = false;  // textures are still rgba8 and a background encode will replace them
    std::vector<Warning> warnings;
    std::vector<Error> errors;  // of the last failed import
};
Json to_json(const AssetInfo& info);

struct AssetQuery {
    std::optional<AssetType> type{};
    std::optional<AssetStatus> status{};
    std::string text{};  // case-insensitive substring of ref or name
    std::uint64_t min_triangles = 0;
    std::uint64_t max_triangles = UINT64_MAX;
    bool with_warnings = false;
    std::size_t offset = 0;
    std::size_t limit = 200;
};

struct AssetPage {
    std::vector<AssetInfo> items;  // by ref
    std::size_t total = 0;         // matches before offset and limit
};

struct ImportEvent {
    AssetHandle handle{};  // the model (or image texture package)
    std::string source;
    bool ok = false;
    bool changed = false;    // content differs from what was there
    bool cache_hit = false;
    bool textures_encoded = false;  // this is the background encode replacing rgba8 textures
    double seconds = 0;             // in the job
    Errors errors;
};

struct DatabaseConfig {
    std::filesystem::path root;       // existing directory holding the sources
    std::filesystem::path cache_dir;  // created if absent; empty disables the cache
    ImportSettings settings{};        // defaults for sources imported without their own
    ImportLimits limits{};
    std::uint64_t max_unique_ray_triangles = 1'500'000;  // warn above this per model
    // Least recently used cooked files are removed above this; 0 is no limit.
    std::uint64_t max_cache_bytes = std::uint64_t{4} << 30;
    // RGBA8 texture bytes that imports may hold while the background encode has not reached them. A
    // model that would go over it, while others are held, is published at once as a preview (textures
    // reduced to kPreviewTextureSize, warning "texture_preview"), and the encoder imports it again
    // later, one model at a time, so that importing many files does not pile up every uncompressed copy.
    std::size_t max_uncompressed_bytes = std::size_t{192} << 20;
    // Publish final models without their texel bytes where the cooked file has them (pixels.h). For
    // hosts that upload to a GPU; off, model() holds everything.
    bool release_pixels = false;
    // For a shipped game, which carries its assets cooked and not their sources: source path to cache key. With entries
    // here, `cache_dir` holds the cooked files and is only read, no source is looked at, and a path that is not listed fails.
    std::map<std::string, std::string> cooked{};
    // Files that came in while running, of a player's own, named "user:<name>". They are imported from here in a shipped
    // game too, with their cooked forms in files_cache, and have to be self-contained. Empty: there are none.
    // Whoever puts a file there makes the folder; the cache is made when it is first needed.
    std::filesystem::path files{};
    // Where their cooked forms go. It must be a folder that nobody hands on: what lies there is believed, as `cache_dir`
    // is. Empty: "cache" below `files`. Their imports also end after 300 s of processor time and 8 GiB of unpacked
    // pictures, unless file_limits says otherwise.
    std::filesystem::path files_cache{};
    ImportLimits file_limits{};
    std::chrono::milliseconds slower{0};  // for tests: every import takes this much longer, as from a slow disk
};

// What names a file of DatabaseConfig::files.
inline constexpr std::string_view kFilePrefix = "user:";

class AssetDatabase {
public:
    // `jobs` and `log` must outlive the database.
    static Result<std::unique_ptr<AssetDatabase>> open(DatabaseConfig config, JobSystem& jobs, Logger* log = nullptr);
    ~AssetDatabase();  // waits for running imports, stops encodes and discards both
    AssetDatabase(const AssetDatabase&) = delete;
    AssetDatabase& operator=(const AssetDatabase&) = delete;
    // The key under which the cooked file of an imported source lies in the cache; empty while it is not there in its
    // final form. For the export of a game.
    std::string cache_key_of(std::string_view path) const;

    // Queues an import of `path` (relative to the root). The handle is valid at once. The settings
    // are kept beside the source in "<path>.import", so they hold after a restart too; a change of
    // that file counts as a change of the source. Fails for an unimportable or outside path, and for
    // settings that cannot be saved.
    Result<AssetHandle> request_import(std::string_view path, std::optional<ImportSettings> settings = {});
    // What an import of `path` would use now: the defaults with what its file says.
    ImportSettings settings_of(std::string_view path) const;
    // Looks whether the cooked files that dropped texel bytes would be read from are still there.
    // What is gone, or failed to read, is imported again from the source.
    void check_pixels();
    // Swaps in finished imports. Call at a tick boundary.
    std::vector<ImportEvent> apply_completed();
    void wait_idle();  // until no import or encode is running; does not apply
    std::size_t pending() const;   // imports not applied yet, including images a scan has yet to request
    std::size_t previews() const;  // published models and images whose textures are still reduced
    std::size_t encoding() const;  // background encodes queued, running or not applied yet
    std::size_t unfinished() const;  // sources being imported, or whose published textures are not final
    // request_import, wait for the import (not the encode), apply. For tools and tests.
    Result<AssetHandle> import_now(std::string_view path, std::optional<ImportSettings> settings = {});
    // Requests every importable file under the root that is not registered; images that a model
    // uses are left to the model. Returns the number of imports run (it waits for them and applies).
    Result<std::size_t> scan();
    // The same without waiting: looks through `directory` (empty: the whole root), requests the models
    // now and, from apply_completed() once they are in, the images none of them uses. Returns what it
    // requested now. Fails with limit_exceeded, requesting nothing, for a tree with too much in it.
    Result<std::vector<std::string>> request_scan(std::string_view directory = {});

    // Looks at the files of every source. One that changed, and then stayed unchanged until the next
    // call, is re-imported. Returns the sources requested by this call.
    std::vector<std::string> poll_files();

    // Drops every source whose file no longer exists, with all its assets: their handles become
    // invalid. Returns the sources dropped. Until this is called a deleted source stays `stale`.
    std::vector<std::string> forget_deleted();
    // Applies max_cache_bytes now; returns the bytes the cache then holds.
    std::uint64_t trim_cache();

    // Drops one source and all its assets, as forget_deleted does. False: there is none of that name.
    bool forget(std::string_view source);

    std::optional<AssetHandle> find(std::string_view ref) const;  // an "asset:" prefix is accepted
    std::optional<AssetInfo> info(AssetHandle handle) const;
    // The content, of a model or of the model that contains a sub-asset; null before the first
    // successful import. The object never changes; hold it as long as needed.
    std::shared_ptr<const Model> model(AssetHandle handle) const;
    // Index of a sub-asset within model()'s meshes, materials or textures.
    std::optional<std::uint32_t> index_of(AssetHandle handle) const;

    AssetPage search(const AssetQuery& query = {}) const;
    // Assets no reference reaches: a referenced model keeps everything in it, a referenced sub-asset
    // keeps its model, its materials and textures.
    std::vector<AssetInfo> unused(std::span<const std::string> references) const;
    // Groups of two or more meshes, materials or textures with identical content.
    std::vector<std::vector<AssetInfo>> duplicates() const;

private:
    struct Impl;
    explicit AssetDatabase(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace aether::assets
