#include "guard_shared.h"

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <thread>

namespace aether::platform::guard {

Kept g_kept;

namespace {
std::atomic<std::uint64_t> g_entries{0};  // how often a thread has gone into the game's code
// When the game's thread went into the game's code, in milliseconds of the steady clock; 0: it is not there.
std::atomic<std::int64_t> g_entered{0};
thread_local int t_depth = 0;

std::int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
}  // namespace

void add_image(const std::string& path, std::uint64_t base, std::uint64_t end) {
    const std::size_t i = g_kept.image_count.load();
    if (i >= kImages || path.size() >= sizeof g_kept.images[i].path) return;
    g_kept.images[i].base = base, g_kept.images[i].end = end;
    std::memcpy(g_kept.images[i].path, path.c_str(), path.size() + 1);
    g_kept.image_count = i + 1;
}

void note_tick(std::uint64_t tick) { g_kept.tick = tick; }

void note_input(std::string_view line) {
    const std::uint64_t i = g_kept.line_count.load();
    char* to = g_kept.lines[i % kLines];
    const std::size_t n = std::min(line.size(), kLine - 1);
    std::memcpy(to, line.data(), n);
    std::replace(to, to + n, '\n', ' ');
    to[n] = 0;
    g_kept.line_count = i + 1;
}

InGameCode::InGameCode() {
    if (!g_kept.installed.load()) return;
    ready_thread();  // whichever thread runs the game: a stack that runs out is reported too
    if (t_depth++ == 0) {
        game_thread_is_here();
        g_entered = now_ms();
        g_entries.fetch_add(1);
    }
}
InGameCode::~InGameCode() {
    if (!g_kept.installed.load() || t_depth == 0) return;
    if (--t_depth == 0) g_entered = 0;
}
OutsideGameCode::OutsideGameCode() : held_(g_entered.load()) {
    if (held_) held_ = now_ms() - held_ + 1, g_entered = 0;
}
OutsideGameCode::~OutsideGameCode() {
    if (held_) g_entered = now_ms() - (held_ - 1);
}

void wait_for_hang(std::int64_t milliseconds) {
    // The time is added up from short looks, not read off a clock: what stood still (the computer asleep, the process
    // stopped) counts as one look at most.
    std::uint64_t seen = 0;
    std::int64_t spent = 0, before = now_ms();
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(std::min<std::int64_t>(milliseconds / 4 + 1, 250)));
        const std::int64_t now = now_ms(), passed = std::min<std::int64_t>(now - before, 300);
        before = now;
        if (const std::uint64_t entry = g_entries.load(); entry != seen) seen = entry, spent = 0;
        if (!g_entered.load()) continue;
        if ((spent += passed) > milliseconds) return;
    }
}

std::optional<Record> parse_record(const std::filesystem::path& record) {
    std::ifstream in(record, std::ios::binary);
    if (!in) return std::nullopt;
    Record out;
    std::vector<std::uint64_t> addresses;
    for (std::string line; std::getline(in, line);) {
        const std::size_t space = line.find(' ');
        if (space == std::string::npos) continue;
        const std::string key = line.substr(0, space), rest = line.substr(space + 1);
        if (key == "what") out.crash.what = rest;
        else if (key == "at") out.crash.at = std::strtoull(rest.c_str(), nullptr, 10);
        else if (key == "tick") out.crash.tick = std::strtoull(rest.c_str(), nullptr, 10);
        else if (key == "time") out.crash.unix_time = std::strtoll(rest.c_str(), nullptr, 10);
        else if (key == "input") out.crash.inputs.push_back(rest);
        else if (key == "frame") addresses.push_back(std::strtoull(rest.c_str(), nullptr, 10));
        else if (key == "image") {
            char* at = nullptr;
            const std::uint64_t base = std::strtoull(rest.c_str(), &at, 10);
            const std::uint64_t end = std::strtoull(at, &at, 10);
            if (at && *at == ' ') out.images.push_back({base, end, at + 1});
        }
    }
    if (out.crash.what.empty()) return std::nullopt;
    for (const std::uint64_t address : addresses) {
        const auto image = std::ranges::find_if(out.images, [&](const Found& f) { return address >= f.base && address < f.end; });
        const bool known = image != out.images.end();
        out.crash.frames.push_back({.address = address, .offset = known ? address - image->base : address, .image = known ? image->path : std::string(), .function = {}, .file = {}, .line = 0});
    }
    return out;
}

void name_frame(Crash& crash, std::size_t which, std::vector<Frame> named) {
    if (named.empty()) return;
    const Frame bare = crash.frames[which];
    for (Frame& f : named) f.address = bare.address, f.offset = bare.offset, f.image = bare.image;
    const auto at = crash.frames.erase(crash.frames.begin() + static_cast<std::ptrdiff_t>(which));
    crash.frames.insert(at, std::make_move_iterator(named.begin()), std::make_move_iterator(named.end()));
}

}  // namespace aether::platform::guard
