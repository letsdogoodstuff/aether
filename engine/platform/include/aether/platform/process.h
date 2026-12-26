#pragma once

// This process, those it starts, and threads with a stack of their own size.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "aether/core/error.h"

namespace aether::platform {

std::int64_t process_id();
// The processor time that the calling thread has used. Windows counts it in steps of about 16 ms.
std::chrono::nanoseconds thread_processor_time();

// While one lives, the thread that made it comes after the program's own threads where the processor is short: for long
// work that no picture waits for. macOS: the utility class of quality of service. Windows: below normal (unvalidated).
// Elsewhere it does nothing, since a thread there may not take its old place again.
class LowerPriority {
public:
    LowerPriority();
    ~LowerPriority();
    LowerPriority(const LowerPriority&) = delete;
    LowerPriority& operator=(const LowerPriority&) = delete;

private:
    [[maybe_unused]] int before_ = 0;
};
// When the system started this process, before any of its code ran.
std::chrono::system_clock::time_point process_start();

// The user's own folder, or an empty path if the system does not say.
std::filesystem::path home_directory();
// The folder in which a game keeps its saves, caches and log for this user, made if it is not there:
// ~/Library/Application Support/<id> on macOS, %LOCALAPPDATA%\<id> on Windows. `id` names the game: 1 to 128 of a-z, A-Z, 0-9, dot and
// hyphen, no dot in front, and on Windows not the name of a device. Anything else is invalid_value, so that no id leads elsewhere.
// not_found if the system does not say where such folders belong, permission_denied if this one cannot be made.
Result<std::filesystem::path> application_data(std::string_view id);
// The first program of that name on the PATH, or an empty path.
std::filesystem::path find_program(std::string_view name);
// Where this program is, given what it was called.
std::filesystem::path this_program(const char* argv0);
// The file of the program that is running, with links followed; empty if the system does not say.
std::filesystem::path executable_path();

// Standard input and output carry bytes: no line ends are changed, and text is UTF-8.
void use_plain_stdio();
// Calls `handler` when the user or the system asks this process to end. It may run on any thread or interrupt one, so it may only
// set flags and wake others. On Windows, where no signal says so to a program without a window, whoever sets the event
// Global\aether-stop-<process ID> asks for it too.
void on_stop_request(void (*handler)());
// Writing to a pipe or socket that nobody reads any more fails, instead of ending this process.
void ignore_hang_ups();

// While one exists, waits end within about a millisecond of their time. Elsewhere than on Windows they do anyway.
class FineTimer {
public:
    FineTimer();
    ~FineTimer();
    FineTimer(const FineTimer&) = delete;
    FineTimer& operator=(const FineTimer&) = delete;
};

// A program that goes on when this one ends, with nothing on its input and its output appended to `log`.
class Background {
public:
    static Result<Background> start(const std::vector<std::string>& words, const std::filesystem::path& log);
    Background(Background&& other) noexcept;
    Background& operator=(Background&& other) noexcept;
    Background(const Background&) = delete;
    Background& operator=(const Background&) = delete;
    ~Background();  // it goes on
    bool ended();
    // Waits for it to end. Its exit code, or -1 if it did not end of itself or has been waited for.
    int wait();

private:
    explicit Background(int process) : process_(process) {}
    int process_ = -1;
};

// Bytes from a pipe, file or terminal (`input` is a file descriptor), for a caller that waits for sockets at the same time.
class Input {
public:
    explicit Input(int input);
    ~Input();
    Input(const Input&) = delete;
    Input& operator=(const Input&) = delete;
    int socket() const;  // for wait_sockets
    // As receive_some.
    std::ptrdiff_t read_some(std::span<char> into);

private:
    int input_ = -1;
};
// Writes all of it to a file descriptor, waiting as long as it takes. False once nobody reads.
bool write_all(int output, std::string_view bytes);

// A thread with as much stack as asked for. A std::thread has 512 KB on macOS.
class DeepThread {
public:
    DeepThread() = default;
    // Nothing if the system has no thread to give.
    static std::optional<DeepThread> start(std::size_t stack, std::function<void()> work);
    void join();  // once

private:
    struct State;
    std::shared_ptr<State> state_;
};

}  // namespace aether::platform
