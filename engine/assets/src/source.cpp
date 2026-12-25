#include <algorithm>
#include <cctype>
#include <cstring>
#include <format>

#include "aether/assets/cooked.h"
#include "aether/assets/import.h"
#include "aether/core/json.h"
#include "aether/platform/files.h"
#include "hash.h"
#include "source.h"

namespace aether::assets {
namespace {

namespace fs = std::filesystem;

std::string lower_extension(const fs::path& path) {
    std::string ext = path.extension().string();
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext;
}

std::uint32_t read_u32(std::string_view bytes, std::size_t at) {
    std::uint32_t v = 0;
    std::memcpy(&v, bytes.data() + at, 4);
    return v;
}

int hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string percent_decode(std::string_view in) {
    std::string out;
    out.reserve(in.size());
    for (std::size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '%' && i + 2 < in.size() && hex(in[i + 1]) >= 0 && hex(in[i + 2]) >= 0) {
            out += static_cast<char>(hex(in[i + 1]) * 16 + hex(in[i + 2]));
            i += 2;
        } else {
            out += in[i];
        }
    }
    return out;
}

bool leaves(const fs::path& relative) {
    return relative.empty() || relative.is_absolute() || *relative.begin() == "..";
}

}  // namespace

bool is_importable(const fs::path& path) {
    const std::string ext = lower_extension(path);
    return ext == ".gltf" || ext == ".glb" || ext == ".stl" || ext == ".png" || ext == ".jpg" || ext == ".jpeg";
}

Result<Json> gltf_document(std::string_view bytes, const ImportLimits& limits) {
    const auto bad = [](std::string message) { return fail(ErrorCode::invalid_value, std::move(message), "glb"); };
    std::string_view json = bytes;
    if (bytes.starts_with("glTF")) {
        if (bytes.size() < 20) return bad("GLB file is truncated");
        if (read_u32(bytes, 4) != 2) return bad("only GLB version 2 is supported");
        const std::size_t length = read_u32(bytes, 8);
        if (length != bytes.size()) return bad("GLB length does not match the file (truncated or padded)");
        const std::size_t json_length = read_u32(bytes, 12);
        if (read_u32(bytes, 16) != 0x4E4F534A || json_length > length - 20) return bad("GLB has no valid JSON chunk");
        json = bytes.substr(20, json_length);
        const std::size_t rest = 20 + json_length;
        if (length - rest >= 8) {
            if (read_u32(bytes, rest + 4) != 0x004E4942 || read_u32(bytes, rest) > length - rest - 8) {
                return bad("GLB binary chunk is out of range");
            }
        } else if (length != rest) {
            return bad("GLB ends inside a chunk header");
        }
    }
    // A .gltf file is a JSON object; anything else is not a damaged one, just something else.
    std::string_view start = json.starts_with("\xEF\xBB\xBF") ? json.substr(3) : json;
    start.remove_prefix(std::min(start.find_first_not_of(" \t\r\n"), start.size()));
    if (!bytes.starts_with("glTF") && !start.starts_with('{')) return fail(ErrorCode::invalid_value, "not a glTF file");
    auto document = parse_json(json, {limits.max_json_bytes, 64});
    if (document && !document->as_object()) return fail(ErrorCode::invalid_value, "not a glTF document");
    return document;
}

Result<SourceBundle> read_source(const fs::path& root, const std::string& path, const ImportLimits& limits,
                                 std::vector<std::string>* referenced) {
    const fs::path relative = fs::path(path).lexically_normal();
    if (path.find('\0') != std::string::npos || leaves(relative)) {
        return fail(ErrorCode::permission_denied, "source path must stay inside the asset root", path);
    }
    if (!is_importable(relative)) return fail(ErrorCode::capability_missing, "not an importable file type", path);
    auto resolved = platform::resolve_within(root, relative);
    if (!resolved) return std::unexpected(std::move(resolved.error()));
    // Where links are refused, the path as given is opened, not what it leads to.
    auto bytes = platform::read_large_file(limits.links == platform::Links::refuse ? root / relative : *resolved, limits.max_source_bytes, limits.links);
    if (!bytes) return std::unexpected(std::move(bytes.error()));

    SourceBundle bundle;
    bundle.path = relative.generic_string();
    bundle.bytes = std::move(*bytes);
    const std::string ext = lower_extension(relative);
    bundle.kind = ext == ".gltf" || ext == ".glb" ? SourceKind::gltf : ext == ".stl" ? SourceKind::stl : SourceKind::image;
    if (bundle.kind != SourceKind::gltf) return bundle;

    auto document = gltf_document(bundle.bytes, limits);
    if (!document) return std::unexpected(std::move(document.error()));

    // Name everything first, so that a watcher learns of all files even if one is missing.
    struct Reference {
        std::string uri, relative, where;
    };
    std::vector<Reference> references;
    Errors errors;
    for (const char* array : {"buffers", "images"}) {
        const Json* list = document->find(array);
        if (!list || !list->as_array()) continue;
        const Json::Array& items = *list->as_array();
        for (std::size_t i = 0; i < items.size(); ++i) {
            const Json* uri = items[i].find("uri");
            if (!uri || !uri->as_string() || uri->as_string()->starts_with("data:")) continue;
            const std::string& text = *uri->as_string();
            const std::string where = index_path(array, i) + ".uri";
            const std::string decoded = percent_decode(text);
            const std::size_t colon = decoded.find(':');
            if (decoded.empty() || decoded.find('\0') != std::string::npos ||
                (colon != std::string::npos && colon < decoded.find('/'))) {
                add_error(errors, {.code = ErrorCode::permission_denied,
                                   .message = "only relative file paths and data URIs are allowed", .path = where,
                                   .got = Json(text)});
                continue;
            }
            const fs::path joined = (relative.parent_path() / fs::path(decoded)).lexically_normal();
            if (fs::path(decoded).is_absolute() || leaves(joined)) {
                add_error(errors, {.code = ErrorCode::permission_denied, .message = "URI leaves the asset root",
                                   .path = where, .got = Json(text)});
                continue;
            }
            references.push_back({text, joined.generic_string(), where});
            if (limits.max_files == 0) return fail(ErrorCode::permission_denied, "it refers to other files; give one that holds everything", array);
            if (references.size() > limits.max_files) return fail(ErrorCode::limit_exceeded, "too many external files", array);
        }
    }
    for (const Reference& r : references) bundle.dependencies.push_back(r.relative);
    std::ranges::sort(bundle.dependencies);
    const auto repeated = std::ranges::unique(bundle.dependencies);
    bundle.dependencies.erase(repeated.begin(), repeated.end());
    if (referenced) *referenced = bundle.dependencies;

    std::size_t total = bundle.bytes.size();
    std::map<std::string, platform::LargeString> by_path;
    for (const Reference& r : references) {
        auto found = by_path.find(r.relative);
        if (found == by_path.end()) {
            auto file = platform::resolve_within(root, r.relative);
            Result<platform::LargeString> content =
                file ? platform::read_large_file(*file, limits.max_source_bytes)
                     : Result<platform::LargeString>(std::unexpected(std::move(file.error())));
            if (!content) {
                Error error = std::move(content.error().front());
                error.path = r.where;
                error.got = Json(r.uri);
                add_error(errors, std::move(error));
                continue;
            }
            found = by_path.emplace(r.relative, std::move(*content)).first;
        }
        // Counted per URI, since each gets its own copy.
        total += found->second.size();
        if (total > limits.max_total_bytes) return fail(ErrorCode::limit_exceeded, "source and dependencies are too large");
        bundle.files.try_emplace(r.uri);
    }
    // Handed over rather than copied, except to all but the last URI that names a file.
    std::map<std::string, std::size_t> uses;
    for (const Reference& r : references) uses[r.relative] += bundle.files.contains(r.uri) ? 1 : 0;
    for (const Reference& r : references) {
        const auto file = bundle.files.find(r.uri);
        const auto found = by_path.find(r.relative);
        if (file == bundle.files.end() || found == by_path.end() || !file->second.empty()) continue;
        if (--uses[r.relative] == 0) file->second = std::move(found->second);
        else file->second = found->second;
    }
    if (!errors.empty()) return fail(std::move(errors));
    return bundle;
}

std::string content_digest(std::string_view bytes) { return digest_of(bytes); }

std::string cache_key(const SourceBundle& bundle, const ImportSettings& settings) {
    Sha256 hash;
    hash.field(std::format("aether {} {}", kImporterVersion, kCookedVersion));
    hash.field(write_json(to_json(settings)));
    // The source path is not part of the key, but relative URIs are: moved copies share a cook.
    hash.field(bundle.kind == SourceKind::gltf ? "gltf" : bundle.kind == SourceKind::stl ? "stl" : "image");
    hash.field(bundle.bytes);
    for (const auto& [uri, content] : bundle.files) {
        hash.field(uri);
        hash.field(content);
    }
    return hash.hex();
}

Json to_json(const ImportSettings& s) {
    Json out = Json::make_object();
    out.set("scale", s.scale);
    out.set("max_lods", s.max_lods);
    out.set("lod_ratio", s.lod_ratio);
    out.set("lod_max_error", s.lod_max_error);
    out.set("meshlet_max_vertices", s.meshlet_max_vertices);
    out.set("meshlet_max_triangles", s.meshlet_max_triangles);
    out.set("meshlet_cone_weight", s.meshlet_cone_weight);
    out.set("ray_proxy_ratio", s.ray_proxy_ratio);
    out.set("ray_proxy_max_error", s.ray_proxy_max_error);
    out.set("max_texture_size", s.max_texture_size);
    out.set("emissive_nits_per_unit", s.emissive_nits_per_unit);
    constexpr std::string_view compression[] = {"none", "fast", "slow"};
    out.set("compression", compression[std::min<std::size_t>(static_cast<std::size_t>(s.compression), 2)]);
    return out;
}

Result<void> validate(const ImportSettings& s) {
    Errors errors;
    const auto range = [&](double value, double low, double high, const char* name) {
        if (!(value >= low && value <= high)) {
            add_error(errors, {.code = ErrorCode::invalid_value,
                               .message = std::format("{} must be between {} and {}", name, low, high), .path = name});
        }
    };
    range(static_cast<double>(s.scale), 1e-4, 1e4, "scale");
    range(static_cast<double>(s.max_lods), 1, 16, "max_lods");
    range(static_cast<double>(s.lod_ratio), 0.05, 0.95, "lod_ratio");
    range(static_cast<double>(s.lod_max_error), 0, 1, "lod_max_error");
    range(static_cast<double>(s.meshlet_max_vertices), 3, 256, "meshlet_max_vertices");
    range(static_cast<double>(s.meshlet_max_triangles), 1, 512, "meshlet_max_triangles");
    range(static_cast<double>(s.meshlet_cone_weight), 0, 1, "meshlet_cone_weight");
    range(static_cast<double>(s.ray_proxy_ratio), 0.01, 1, "ray_proxy_ratio");
    range(static_cast<double>(s.ray_proxy_max_error), 0, 1, "ray_proxy_max_error");
    range(static_cast<double>(s.max_texture_size), 1, 16384, "max_texture_size");
    range(static_cast<double>(s.emissive_nits_per_unit), 0, 1e6, "emissive_nits_per_unit");
    range(static_cast<double>(s.compression), 0, 2, "compression");
    if (!errors.empty()) return fail(std::move(errors));
    return {};
}

namespace {

constexpr std::size_t kMostSettingsBytes = 64 << 10;
constexpr std::uint64_t kSettingsVersion = 1;

// The file, if there is one, as an object.
Result<std::optional<Json>> settings_document(const std::filesystem::path& root, const std::string& source) {
    const std::string name = source + std::string(kSettingsSuffix);
    // Never through a link that leaves the project.
    const auto inside = platform::resolve_within(root, name);
    if (!inside) return fail(ErrorCode::permission_denied, name + " leads outside the project");
    std::error_code ec;
    if (!std::filesystem::exists(*inside, ec) && !ec) return std::optional<Json>();
    auto text = platform::read_file(*inside, kMostSettingsBytes);
    if (!text) return fail(ErrorCode::invalid_value, name + " cannot be read: " + text.error().front().message);
    auto parsed = parse_json(*text);
    if (!parsed || !parsed->as_object()) return fail(ErrorCode::invalid_value, name + " is not a JSON object");
    return std::optional<Json>(std::move(*parsed));
}

// False if `name` is no setting. A value of the wrong kind or out of range leaves `settings` alone and sets `bad`.
bool read_setting(ImportSettings& settings, std::string_view name, const Json& value, bool& bad) {
    ImportSettings changed = settings;
    bool usable = false;
    const auto real = [&](float& field) {
        if (const auto v = value.as_number()) field = static_cast<float>(*v), usable = true;
    };
    const auto whole = [&](std::uint32_t& field) {
        if (const auto v = value.as_uint(); v && *v <= 0xffffffffu) field = static_cast<std::uint32_t>(*v), usable = true;
    };
    if (name == "scale") real(changed.scale);
    else if (name == "max_lods") whole(changed.max_lods);
    else if (name == "lod_ratio") real(changed.lod_ratio);
    else if (name == "lod_max_error") real(changed.lod_max_error);
    else if (name == "meshlet_max_vertices") whole(changed.meshlet_max_vertices);
    else if (name == "meshlet_max_triangles") whole(changed.meshlet_max_triangles);
    else if (name == "meshlet_cone_weight") real(changed.meshlet_cone_weight);
    else if (name == "ray_proxy_ratio") real(changed.ray_proxy_ratio);
    else if (name == "ray_proxy_max_error") real(changed.ray_proxy_max_error);
    else if (name == "max_texture_size") whole(changed.max_texture_size);
    else if (name == "emissive_nits_per_unit") real(changed.emissive_nits_per_unit);
    else if (name == "compression") {
        const std::string text = value.as_string() ? *value.as_string() : std::string();
        usable = text == "none" || text == "fast" || text == "slow";
        changed.compression = text == "none" ? TextureCompression::none
                              : text == "slow" ? TextureCompression::slow
                                               : TextureCompression::fast;
    } else {
        return false;
    }
    bad = !usable || !validate(changed);
    if (!bad) settings = changed;
    return true;
}

}  // namespace

SavedSettings read_import_settings(const std::filesystem::path& root, const std::string& source, const ImportSettings& defaults) {
    SavedSettings out{.settings = defaults};
    const std::string name = source + std::string(kSettingsSuffix);
    const auto document = settings_document(root, source);
    if (!document) {
        out.problems.push_back(document.error().front().message + "; the default settings are used");
        return out;
    }
    if (!*document) return out;
    for (const auto& [key, value] : *(*document)->as_object()) {
        if (key == "version") {
            const auto version = value.as_uint();
            if (!version || *version > kSettingsVersion) {
                out.problems.push_back(name + " is from a newer version of the engine; what is understood is used");
            }
            continue;
        }
        bool bad = false;
        if (!read_setting(out.settings, key, value, bad)) out.problems.push_back(name + ": the unknown field '" + key.substr(0, 64) + "' is ignored");
        else if (bad) out.problems.push_back(name + ": the value of '" + key + "' cannot be used, so the default is");
    }
    return out;
}

Result<void> write_import_settings(const std::filesystem::path& root, const std::string& source, const ImportSettings& settings,
                                   const ImportSettings& defaults) {
    auto document = settings_document(root, source);
    if (!document) {
        return fail(ErrorCode::invalid_value, document.error().front().message + "; fix or delete it to change the settings");
    }
    const Json wanted = to_json(settings), standard = to_json(defaults);
    Json out = Json::make_object();
    out.set("version", kSettingsVersion);
    bool keep = false;  // something a file is needed for
    if (*document) {
        for (const auto& [key, value] : *(*document)->as_object()) {
            if (key == "version") {
                out.set(key, value);
                keep = keep || !value.as_uint() || *value.as_uint() > kSettingsVersion;
            } else if (!wanted.find(key)) {
                out.set(key, value);
                keep = true;
            }
        }
    }
    for (const auto& [key, value] : *wanted.as_object()) {
        if (value == *standard.find(key)) continue;
        out.set(key, value);
        keep = true;
    }
    const auto file = platform::resolve_within(root, source + std::string(kSettingsSuffix));
    if (!file) return std::unexpected(file.error());
    if (!keep) {
        std::error_code ec;
        if (*document) std::filesystem::remove(*file, ec);
        if (ec) return fail(ErrorCode::internal, "cannot remove " + source + std::string(kSettingsSuffix) + ": " + ec.message());
        return {};
    }
    if (*document && **document == out) return {};  // unchanged: the file keeps its time
    return platform::write_file_atomic(*file, write_json(out, JsonStyle::pretty) + "\n");
}

Json to_json(const Warning& w) {
    Json out = Json::make_object();
    out.set("code", w.code);
    out.set("message", w.message);
    if (!w.path.empty()) out.set("path", w.path);
    return out;
}

}  // namespace aether::assets
