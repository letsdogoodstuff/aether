#pragma once
// What catches a crash of a program that runs a game's C++: a record written from inside the dying process, and a
// process above it that starts it again. macOS and Linux; on Windows written, never run.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "aether/core/error.h"

namespace aether::platform::guard {

// What a process ends with after it has written its record.
constexpr int kCrashExit = 86;

// From now on a bad memory access, abort, trap or hang writes `record` and ends the process with kCrashExit; no box of the system
// appears. A hang is
// more than `hang_seconds` without leaving the game's code (see InGameCode). Once in a process, on its main thread.
void install(const std::filesystem::path& record, double hang_seconds);
// A thread that runs game code: gives it room to report that its stack ran out.
void ready_thread();
// Where the program and a loaded library are in memory, so that the record's addresses can be named.
void note_image(const std::string& path, const void* inside);
// For the record: the tick, and the last lines of what the player did (a ring; the oldest drop out).
void note_tick(std::uint64_t tick);
void note_input(std::string_view line);

// Marks the calling thread as being in the game's code, for the hang clock. Nests.
class InGameCode {
public:
    InGameCode();
    ~InGameCode();
    InGameCode(const InGameCode&) = delete;
    InGameCode& operator=(const InGameCode&) = delete;
};
// Back in the engine for a while: that time does not count.
class OutsideGameCode {
public:
    OutsideGameCode();
    ~OutsideGameCode();
    OutsideGameCode(const OutsideGameCode&) = delete;
    OutsideGameCode& operator=(const OutsideGameCode&) = delete;

private:
    std::int64_t held_ = 0;
};

struct Frame {
    std::uint64_t address = 0;
    std::uint64_t offset = 0;  // of the address from the start of its image; the same from run to run of one build
    std::string image, function, file;  // function and file are empty where nothing could name them
    int line = 0;
};
struct Crash {
    std::string what;  // "bad memory access", "abort", "trap", "arithmetic fault", "illegal instruction", "hang"
    std::uint64_t at = 0;  // the address that could not be reached, for a bad access
    std::uint64_t tick = 0;
    std::int64_t unix_time = 0;
    std::vector<Frame> frames;  // innermost first
    std::vector<std::string> inputs;
};
// Reads a record and names what it can: with atos on macOS, from the .pdb beside the library on Windows. Nothing if there is no record.
std::optional<Crash> read_record(const std::filesystem::path& record);
// Whether there is a process of this number.
bool running(std::int64_t process);

// The other side: a program started again and again by one that waits for it. They talk in lines over a socket,
// or on Windows two pipes, that only they have.
class Child {
public:
    // `words` run with this process's input and output. `first` is there for the child to read from the start.
    static Result<Child> start(const std::vector<std::string>& words, const std::vector<std::string>& first);
    Child(Child&& other) noexcept;
    Child& operator=(Child&& other) noexcept;
    ~Child();
    // The child's next line; nothing once it has ended.
    std::optional<std::string> line();
    // After line() has given nothing. The exit code; if a signal ended it, minus its number. On Windows a fault that nobody
    // caught is the exit code itself.
    int wait();
    // Whether this process has been asked to stop (INT, TERM, HUP) since the first child: it was passed on.
    static bool stop_asked();

private:
    Child(int process, int channel) : process_(process), channel_(channel) {}
    int process_ = -1, channel_ = -1;
    std::string read_;
};
// Whether what wait() said means that a fault ended the process, and no record could be made: not that it was told to stop, or killed.
bool faulted(int code);
// In a child that a Child started.
bool guarded();
void tell(std::string_view line);          // to the one above; nothing if there is none
std::vector<std::string> told();           // what has come from it, without waiting

}  // namespace aether::platform::guard
