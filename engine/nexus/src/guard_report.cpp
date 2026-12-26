#include <algorithm>
#include <charconv>
#include <format>
#include <fstream>
#include <thread>

#include "aether/nexus/guard.h"
#include "aether/platform/files.h"
#include "aether/platform/guard.h"
#include "aether/platform/library.h"
#include "aether/platform/process.h"

namespace aether::nexus {
namespace {

namespace fs = std::filesystem;

// The same head as a saved game's: the words, the format, the hash of the body and its length.
bool whole(const fs::path& file) {
    const auto text = platform::read_file(file, std::size_t{257} << 20);
    if (!text) return false;
    const std::size_t end = std::string_view(*text).substr(0, 128).find('\n');
    if (end == std::string_view::npos || !std::string_view(*text).starts_with("aether.save ")) return false;
    const std::string_view body = std::string_view(*text).substr(end + 1);
    std::uint64_t hash = 14695981039346656037ull;
    for (const char c : body) hash = (hash ^ static_cast<unsigned char>(c)) * 1099511628211ull;
    return std::string_view(*text).substr(0, end).ends_with(std::format("{:016x} {}", hash, body.size()));
}

// A function's name as a person reads it: without what it takes, and without the words that compilers put before what is in a
// namespace without a name.
std::string short_name(std::string name) {
    for (const std::string_view hidden : {"(anonymous namespace)::", "`anonymous namespace'::", "`anonymous-namespace'::"})
        for (std::size_t at = name.find(hidden); at != std::string::npos; at = name.find(hidden, at)) name.erase(at, hidden.size());
    return name.substr(0, name.find('('));
}

fs::path report_file(const fs::path& data) { return guard_folder(data) / "report.json"; }

std::optional<Json> read_report(const fs::path& data) {
    const auto text = platform::read_file(report_file(data), std::size_t{1} << 20);
    if (!text) return std::nullopt;
    auto parsed = parse_json(*text);
    if (!parsed || !parsed->as_object()) return std::nullopt;
    return std::move(*parsed);
}

// The game's libraries are built into .aether/game of the data folder; an exported game has one, beside its program.
bool of_game(const platform::guard::Frame& f) {
    const std::string name = fs::path(f.image).filename().string();
    return name.starts_with("game-") || name == platform::library_file("game");
}

// Whether another process is making a report at this moment. What one that died on the way left behind is removed.
bool being_read(const fs::path& data) {
    bool busy = false;
    std::error_code ec;
    for (fs::directory_iterator it(guard_folder(data), ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (!name.starts_with("crash.raw.")) continue;
        if (platform::guard::running(std::atoll(name.c_str() + 10))) busy = true;
        else {
            std::error_code gone;
            fs::remove(it->path(), gone);
        }
    }
    return busy;
}

}  // namespace

fs::path guard_folder(const fs::path& data) { return data / ".aether" / "guard"; }
fs::path crash_record(const fs::path& data) { return guard_folder(data) / "crash.raw"; }

std::vector<Snapshot> snapshots(const fs::path& data) {
    std::vector<Snapshot> out;
    std::error_code ec;
    for (fs::directory_iterator it(guard_folder(data), ec), end; !ec && it != end; it.increment(ec)) {
        // snap-<number>-<unix time>-<why>.save
        const std::string name = it->path().filename().string();
        Snapshot s{.path = it->path()};
        char why = 0;
        unsigned long long number = 0;
        long long time = 0;
        int read = 0;
        if (std::sscanf(name.c_str(), "snap-%llu-%lld-%c.save%n", &number, &time, &why, &read) != 3 || static_cast<std::size_t>(read) != name.size()) continue;
        s.number = number, s.unix_time = time, s.why = why;
        if (whole(s.path)) out.push_back(std::move(s));
    }
    std::ranges::sort(out, [](const Snapshot& a, const Snapshot& b) { return a.number > b.number; });
    return out;
}

std::optional<Json> crash_report(const fs::path& data) {
    std::error_code ec;
    // Several may look at once, as the engine's caller and the process above it: who renames the record writes the report.
    const fs::path record = fs::path(crash_record(data)).concat("." + std::to_string(platform::process_id()));
    fs::rename(crash_record(data), record, ec);
    if (!ec) {
        if (const auto crash = platform::guard::read_record(record)) {
            const fs::path project = fs::weakly_canonical(data, ec);
            const platform::guard::Frame* where = nullptr;
            // The path inside the project, with slashes on every system; empty for a file elsewhere.
            const auto inside = [&](const platform::guard::Frame& f) {
                const fs::path out = f.file.empty() ? fs::path() : fs::path(f.file).lexically_relative(project);
                return out.empty() || *out.begin() == ".." ? std::string() : out.generic_string();
            };
            for (const auto& f : crash->frames)
                if (of_game(f) && !inside(f).empty()) { where = &f; break; }
            if (!where)
                for (const auto& f : crash->frames)
                    if (of_game(f)) { where = &f; break; }
            const bool in_game = where != nullptr;
            if (!where)
                for (const auto& f : crash->frames)
                    if (!f.function.empty()) { where = &f; break; }
            const auto said = [&](const platform::guard::Frame& f) {
                const std::string file = inside(f);
                return std::pair(f.function, file.empty() ? fs::path(f.file).filename().string() : file);
            };
            Json stack = Json::make_array(), inputs = Json::make_array();
            for (const auto& f : crash->frames) {
                if (f.function.empty()) continue;
                const auto [function, file] = said(f);
                stack.push(file.empty() ? function : std::format("{} ({}:{})", function, file, f.line));
            }
            for (const std::string& line : crash->inputs) inputs.push(line);
            Json place;
            if (where && !(where->function.empty() && where->file.empty())) {
                const auto [function, file] = said(*where);
                place = Json(Json::Object{{"function", function}, {"file", file}, {"line", std::int64_t{where->line}}});
            }
            // By which the same crash is known again: the function, or without a name the place in its library.
            std::string key;
            if (where && !where->function.empty()) {
                key = where->function;
                // Windows may call every callback just that: then the place tells them apart.
                if (key.starts_with("operator()")) key += " " + said(*where).second + ":" + std::to_string(where->line);
            } else if (!crash->frames.empty()) key = std::format("{}+{:x}", in_game ? "game" : "engine", (where ? *where : crash->frames.front()).offset);
            const auto found = snapshots(data);
            Json report(Json::Object{{"key", key}, {"what", crash->what}, {"in", in_game ? "game" : "engine"}, {"where", std::move(place)}, {"stack", std::move(stack)},
                                     {"tick", crash->tick}, {"time", crash->unix_time},
                                     {"snapshot", found.empty() ? Json() : Json(found.front().path.filename().string())},
                                     {"lost_seconds", found.empty() ? Json() : Json(std::max<std::int64_t>(0, crash->unix_time - found.front().unix_time))},
                                     {"inputs", std::move(inputs)}, {"handled", false}});
            static_cast<void>(platform::write_file_atomic(report_file(data), write_json(report, JsonStyle::pretty)));
        }
        fs::remove(record, ec);
    } else {
        // Another has taken it: its report is worth waiting for, or this one would not know what happened.
        for (int i = 0; i < 100 && being_read(data); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    auto report = read_report(data);
    if (!report) return std::nullopt;
    const Json* handled = report->find("handled");
    if (handled && handled->as_bool().value_or(false)) return std::nullopt;
    return report;
}

std::string crash_line(const Json& report) {
    const auto text = [](const Json* v) { return v && v->as_string() ? *v->as_string() : std::string(); };
    const bool game = text(report.find("in")) == "game";
    std::string out = game ? "The game crashed" : "The engine crashed";
    const Json* where = report.find("where");
    if (game && where && where->find("function")) {
        const std::string function = text(where->find("function")), file = text(where->find("file")), name = short_name(function);
        const Json* line = where->find("line");
        const std::string place = file.empty() ? std::string() : std::format("{}:{}", file, line ? line->as_uint().value_or(0) : 0);
        // A lambda's name says nothing to anybody: the place does.
        const bool lambda = function.contains("$_") || function.contains("<lambda") || function.starts_with("operator()");
        if (!name.empty() && (!lambda || place.empty())) out += " in " + name + (place.empty() ? std::string() : " (" + place + ")");
        else if (!place.empty()) out += " at " + place;
    }
    return out + " (" + text(report.find("what")) + ")";
}

void crash_dealt_with(const fs::path& data) {
    auto report = read_report(data);
    if (!report) return;
    report->set("handled", true);
    static_cast<void>(platform::write_file_atomic(report_file(data), write_json(*report, JsonStyle::pretty)));
}

}  // namespace aether::nexus
