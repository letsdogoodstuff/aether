#pragma once
// What the guard is on every system: what is at hand when a process dies, how it is written down and read again.
// Catching the crash, and starting a process again, are in posix/guard.cpp and windows/guard.cpp.

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "aether/platform/guard.h"

namespace aether::platform::guard {

struct Image {
    std::uint64_t base = 0, end = 0;
    char path[1024] = {};
};
constexpr std::size_t kImages = 256, kLines = 64, kLine = 200;

// All that a dying process reads is here, of a fixed size, filled beforehand.
struct Kept {
    Image images[kImages];
    std::atomic<std::size_t> image_count{0};
    char lines[kLines][kLine] = {};
    std::atomic<std::uint64_t> line_count{0}, tick{0};
    std::atomic<bool> installed{false};
};
extern Kept g_kept;

void add_image(const std::string& path, std::uint64_t base, std::uint64_t end);

// The environment variable by which a child knows its channel to the one above.
constexpr const char* kGuardedName = "AETHER_GUARD_CHANNEL";

// Of each system: the calling thread is the one that runs the game's code from now on.
void game_thread_is_here();
// Returns once the game's code has held its thread for longer than that.
void wait_for_hang(std::int64_t milliseconds);

// The lines of a record. `Out` has write(const char*, std::size_t), and neither takes memory nor waits for a lock: this runs in a
// process that is broken.
template <class Out>
class Lines {
public:
    explicit Lines(Out& out) : out_(out) {}
    void text(const char* s) { out_.write(s, std::strlen(s)); }
    void number(std::uint64_t value) {
        char digits[24];
        std::size_t at = sizeof digits;
        do digits[--at] = static_cast<char>('0' + value % 10), value /= 10;
        while (value);
        out_.write(digits + at, sizeof digits - at);
    }
    // Everything but the stack.
    void head(const char* what, std::uint64_t at, std::uint64_t unix_time) {
        text("what "), text(what);
        text("\nat "), number(at);
        text("\ntick "), number(g_kept.tick.load());
        text("\ntime "), number(unix_time);
        text("\n");
        for (std::size_t i = 0, n = std::min(g_kept.image_count.load(), kImages); i < n; ++i) {
            const Image& image = g_kept.images[i];
            text("image "), number(image.base), text(" "), number(image.end), text(" "), text(image.path), text("\n");
        }
        const std::uint64_t lines = g_kept.line_count.load();
        for (std::uint64_t i = lines > kLines ? lines - kLines : 0; i < lines; ++i) text("input "), text(g_kept.lines[i % kLines]), text("\n");
    }
    void frame(std::uint64_t address) { text("frame "), number(address), text("\n"); }

private:
    Out& out_;
};

struct Found {
    std::uint64_t base = 0, end = 0;
    std::string path;
};
struct Record {
    Crash crash;  // its frames have their image and offset, and no names yet
    std::vector<Found> images;
};
std::optional<Record> parse_record(const std::filesystem::path& record);
// Puts what a frame is called in its place: several where functions were built into each other, innermost first.
void name_frame(Crash& crash, std::size_t which, std::vector<Frame> named);

}  // namespace aether::platform::guard
