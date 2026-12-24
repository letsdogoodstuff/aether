// The documents of a game: files of its own beside its saved games (campaigns, a library), which its scripts may list,
// read and write. Nothing else of the computer's files is in reach: a document has a name, never a path.

#include <algorithm>
#include <chrono>
#include <format>

#include "aether/platform/files.h"
#include "internal.h"

namespace aether::nexus {
namespace {

namespace fs = std::filesystem;

constexpr std::size_t kMostBytes = std::size_t{4} << 20;   // of one document
constexpr std::uintmax_t kMostTotal = std::size_t{256} << 20;  // of all of them
constexpr std::size_t kMostDocuments = 1000, kMostName = 128, kMostPart = 64, kMostParts = 4;

// Under the folder of the saved games. The version before each write lies under the same name in a folder of its own, so
// that no name can be taken for it.
const fs::path kNow = fs::path("saves") / "documents", kBefore = fs::path("saves") / "documents-before";

// A name that means the same file on every system: Windows and macOS hold "a" and "A" to be one, Windows keeps some
// names for devices and drops a dot at the end.
bool sound_part(std::string_view part) {
    if (part.empty() || part.size() > kMostPart || part.front() == '.' || part.back() == '.') return false;
    if (!std::ranges::all_of(part, [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.'; })) return false;
    const std::string_view stem = part.substr(0, part.find('.'));
    if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul") return false;
    return !(stem.size() == 4 && (stem.starts_with("com") || stem.starts_with("lpt")) && stem[3] >= '0' && stem[3] <= '9');
}

bool sound_name(std::string_view name) {
    if (name.size() > kMostName) return false;
    std::size_t parts = 0;
    for (std::size_t from = 0;; ++parts) {
        const std::size_t to = name.find('/', from);
        if (!sound_part(name.substr(from, to == std::string_view::npos ? to : to - from))) return false;
        if (to == std::string_view::npos) return parts < kMostParts;
        from = to + 1;
    }
}

// Where the document of this name lies under `folder`, not reached through a link out of the game's data.
Result<fs::path> place(const Engine::Impl& engine, const fs::path& folder, std::string_view name) {
    if (!sound_name(name))
        return fail({.code = ErrorCode::invalid_value, .message = std::format("\"{}\" is no name of a document", name.substr(0, 200)), .path = "name",
                     .hint = "up to 4 parts with / between, each 1 to 64 of a-z, 0-9, _, - and . (not first or last), no capitals, and not a device of "
                             "Windows such as con or com1: \"campaigns/ash-road.json\""});
    const fs::path& data = data_directory(engine.options);
    std::error_code error;
    fs::create_directories(data, error);
    const fs::path relative = folder / fs::path(name);
    auto inside = platform::resolve_within(data, relative);
    if (!inside) return fail(std::move(inside.error()));
    return data / relative;
}

std::string when_of(const fs::path& path) {
    std::error_code error;
    const auto when = fs::last_write_time(path, error);
    return error ? std::string() : std::format("{:%FT%TZ}", std::chrono::floor<std::chrono::seconds>(platform::system_time(when)));
}

struct Found {
    std::string name;
    std::uintmax_t bytes = 0;
    fs::file_time_type when{};
};
// Those that are there (kNow) or were kept (kBefore), sorted by name. What has a name that could not have been written here
// is not a document.
std::vector<Found> all(const Engine::Impl& engine, const fs::path& folder) {
    const fs::path root = data_directory(engine.options) / folder;
    std::vector<Found> out;
    std::error_code error;
    for (fs::recursive_directory_iterator it(root, error), end; !error && it != end && out.size() < 4 * kMostDocuments; it.increment(error)) {
        std::error_code one;
        if (it->is_symlink(one) || !it->is_regular_file(one)) continue;
        const auto u8 = it->path().lexically_relative(root).generic_u8string();
        std::string name(u8.begin(), u8.end());
        if (sound_name(name)) out.push_back({std::move(name), it->file_size(one), it->last_write_time(one)});
    }
    std::ranges::sort(out, {}, &Found::name);
    return out;
}

// Of the kept ones, those whose document is gone.
std::vector<Found> removed_ones(const std::vector<Found>& now, std::vector<Found> before) {
    std::erase_if(before, [&](const Found& one) { return std::ranges::binary_search(now, one.name, {}, &Found::name); });
    return before;
}

// Folders that a file which is gone has left empty would keep their name from being a document.
void tidy(const fs::path& root, fs::path at) {
    std::error_code error;
    while ((at = at.parent_path()) != root && at.native().size() > root.native().size() && fs::is_empty(at, error) && !error && fs::remove(at, error)) {}
}

// What is kept of removed documents counts against the limits of the documents, and the oldest of them go first. `latest`
// has just been removed and stays. The versions before the documents that are there stay too: one each.
void forget_old(const Engine::Impl& engine, std::string_view latest = {}) {
    const fs::path root = data_directory(engine.options) / kBefore;
    const std::vector<Found> now = all(engine, kNow), before = all(engine, kBefore);
    std::uintmax_t bytes = 0;
    for (const Found& one : now) bytes += one.bytes;
    for (const Found& one : before) bytes += one.bytes;
    std::vector<Found> gone = removed_ones(now, before);
    std::size_t count = now.size() + gone.size();
    std::ranges::stable_sort(gone, {}, &Found::when);
    for (const Found& one : gone) {
        if (count <= kMostDocuments && bytes <= kMostTotal) break;
        std::error_code error;
        if (one.name == latest || !fs::remove(root / one.name, error)) continue;
        tidy(root, root / one.name);
        --count, bytes -= one.bytes;
    }
}

Result<Reply> list(Call& call) {
    const Json* folder = call.args.find("folder");
    const std::string prefix = folder ? *folder->as_string() + "/" : std::string();
    const Json* asked = call.args.find("removed");
    const bool gone = asked && asked->as_bool().value_or(false);
    Json documents = Json::make_array();
    const std::vector<Found> now = all(call.engine, kNow);
    for (const Found& one : gone ? removed_ones(now, all(call.engine, kBefore)) : now) {
        if (!one.name.starts_with(prefix)) continue;
        std::error_code error;
        const fs::path& data = data_directory(call.engine.options);
        documents.push(Json(Json::Object{{"name", one.name}, {"bytes", std::uint64_t{one.bytes}}, {"when", when_of(data / (gone ? kBefore : kNow) / one.name)},
                                         {"previous", gone || fs::is_regular_file(data / kBefore / one.name, error)}}));
    }
    Reply reply;
    reply.result.set("documents", std::move(documents));
    return reply;
}

Result<Reply> read(Call& call) {
    const std::string name = *call.args.find("name")->as_string();
    const Json* previous = call.args.find("previous");
    const bool older = previous && previous->as_bool().value_or(false);
    const auto path = place(call.engine, older ? kBefore : kNow, name);
    if (!path) return fail(std::move(path.error()));
    std::error_code error;
    if (!fs::is_regular_file(*path, error))
        return fail({.code = ErrorCode::not_found,
                     .message = std::format("there is no {}document \"{}\"", older ? "earlier version of the " : "", name), .path = "name",
                     .hint = "document.list says which there are"});
    auto content = platform::read_file(*path, kMostBytes);
    if (!content) return fail(std::move(content.error()));
    if (!parse_json(write_json(Json(*content))))
        return fail(ErrorCode::invalid_value, std::format("\"{}\" is not text (UTF-8): something else has written it", name), "name");
    Reply reply;
    reply.result.set("bytes", std::uint64_t{content->size()}).set("when", when_of(*path)).set("content", std::move(*content));
    return reply;
}

Result<void> put(const fs::path& path, std::string_view content) {
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    if (error || fs::is_directory(path, error))
        return fail(ErrorCode::conflict, "one name is both a document and a folder of documents: " + path.filename().string(), "name");
    return platform::write_file_atomic(path, content);
}

// Keeps `content` as the version before of `name`. A removed document may lie in the way, as a file where a folder is
// needed or the other way round: it goes, for the documents that are there come first.
Result<void> keep(const Engine::Impl& engine, std::string_view name, std::string_view content) {
    const auto before = place(engine, kBefore, name);
    if (!before) return fail(std::move(before.error()));
    const fs::path root = data_directory(engine.options) / kBefore;
    std::error_code error;
    fs::path at = root;
    for (const fs::path& part : fs::path(name)) {
        at /= part;
        if (at != *before && fs::is_regular_file(at, error)) fs::remove(at, error);
    }
    if (fs::is_directory(*before, error)) fs::remove_all(*before, error);
    return put(*before, content);
}

Result<Reply> remove(Call& call) {
    const std::string name = *call.args.find("name")->as_string();
    const auto path = place(call.engine, kNow, name);
    if (!path) return fail(std::move(path.error()));
    std::error_code error;
    if (!fs::is_regular_file(*path, error))
        return fail({.code = ErrorCode::not_found, .message = std::format("there is no document \"{}\"", name), .path = "name", .hint = "document.list says which there are"});
    const auto content = platform::read_file(*path, kMostBytes);
    if (!content) return fail(std::move(content.error()));
    // Written even if the same is there: its time is that of the removal.
    if (auto done = keep(call.engine, name, *content); !done) return fail(std::move(done.error()));
    if (!fs::remove(*path, error) || error) return fail(ErrorCode::internal, std::format("\"{}\" cannot be removed: {}", name, error.message()), "name");
    tidy(data_directory(call.engine.options) / kNow, *path);
    forget_old(call.engine, name);
    Reply reply;
    reply.result.set("name", name).set("previous", true);
    return reply;
}

Result<Reply> write(Call& call) {
    const std::string name = *call.args.find("name")->as_string();
    const std::string& content = *call.args.find("content")->as_string();
    const auto path = place(call.engine, kNow, name);
    if (!path) return fail(std::move(path.error()));
    const auto before = place(call.engine, kBefore, name);
    if (!before) return fail(std::move(before.error()));
    if (content.size() > kMostBytes)
        return fail({.code = ErrorCode::limit_exceeded, .message = std::format("the content is {} bytes; a document holds at most {}", content.size(), kMostBytes),
                     .path = "content", .hint = "split it into several documents"});
    std::uintmax_t total = content.size();
    std::size_t others = 0;
    for (const Found& one : all(call.engine, kNow))
        if (one.name != name) total += one.bytes, ++others;
    if (others >= kMostDocuments || total > kMostTotal)
        return fail(ErrorCode::limit_exceeded, std::format("a game's documents are at most {} and {} bytes together; this one would pass that", kMostDocuments, kMostTotal), "content");
    std::error_code error;
    bool kept = fs::is_regular_file(*before, error);
    if (fs::is_regular_file(*path, error)) {
        // Writing what is there already would leave nothing earlier to go back to.
        const auto old = platform::read_file(*path, kMostBytes);
        if (old && *old != content) {
            if (auto done = keep(call.engine, name, *old); !done) return fail(std::move(done.error()));
            kept = true;
        }
    }
    if (auto done = put(*path, content); !done) return fail(std::move(done.error()));
    forget_old(call.engine);
    kept = fs::is_regular_file(*before, error);
    Reply reply;
    reply.result.set("name", name).set("bytes", std::uint64_t{content.size()}).set("previous", kept);
    return reply;
}

}  // namespace

void register_document_commands(Registry& registry) {
    using namespace shape;
    const Shape name = string("Of the document: \"campaigns/ash-road.json\". Lower case letters, digits, _ - . and / between folders", kMostName);
    registry.add({.name = "document.list", .game = true,
                  .doc = "The documents of the game: its own files, kept beside its saved games.",
                  .kind = CommandKind::query,
                  .args = object({{"folder", string("Only those in this folder", kMostName)},
                                  {"removed", boolean("Instead, those that document.remove took away and that can still be brought back")}}),
                  .result = object({{"documents", array(map(""), "name, bytes, when, previous: whether an earlier version is kept")}}),
                  .handler = &list});
    registry.add({.name = "document.read", .game = true,
                  .doc = "The text of a document, or with previous the version before its last change. What a script reads is not in "
                         "sim.recording: a run that depends on it repeats only with the same documents.",
                  .kind = CommandKind::query,
                  .args = object({{"name", name, true}, {"previous", boolean("")}}),
                  .result = object({{"content", string("")}, {"bytes", integer("")}, {"when", string("UTC")}}),
                  .handler = &read});
    registry.add({.name = "document.remove", .game = true,
                  .doc = "Remove a document. Its last text is kept as the version before: document.read with previous gives it, to write it "
                         "again, and document.list with removed names it. Removed ones count against the limits, and the oldest go first.",
                  .kind = CommandKind::mutation,
                  .args = object({{"name", name, true}}),
                  .result = object({{"name", string("")}, {"previous", boolean("Its text is kept")}}),
                  .permission = "sim.control", .handler = &remove});
    registry.add({.name = "document.write", .game = true,
                  .doc = "Write a document: all of it or nothing, and the version it replaces is kept (document.read with previous). "
                         "Text of at most 4 MB; for data, JSON.stringify it.",
                  .kind = CommandKind::mutation,
                  .args = object({{"name", name, true}, {"content", string(""), true}}),
                  .result = object({{"name", string("")}, {"bytes", integer("")}, {"previous", boolean("Whether an earlier version is kept")}}),
                  .permission = "sim.control", .handler = &write});
}

}  // namespace aether::nexus
