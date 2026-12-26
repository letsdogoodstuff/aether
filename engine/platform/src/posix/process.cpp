#ifdef __APPLE__
#include <pthread.h>
#include <pthread/qos.h>
#endif
#include <time.h>
#include "aether/platform/process.h"

#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#include <sys/sysctl.h>
#endif

#include <cerrno>
#include <cstdlib>
#include <format>
#include <utility>

#include "../folders.h"

extern char** environ;

namespace aether::platform {

#ifdef __APPLE__
LowerPriority::LowerPriority() {
    qos_class_t now = QOS_CLASS_DEFAULT;
    int relative = 0;
    pthread_get_qos_class_np(pthread_self(), &now, &relative);
    before_ = static_cast<int>(now == QOS_CLASS_UNSPECIFIED ? QOS_CLASS_DEFAULT : now);
    pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
}
LowerPriority::~LowerPriority() { pthread_set_qos_class_self_np(static_cast<qos_class_t>(before_), 0); }
#else
LowerPriority::LowerPriority() = default;
LowerPriority::~LowerPriority() = default;
#endif

std::chrono::nanoseconds thread_processor_time() {
    timespec used{};
    ::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &used);
    return std::chrono::seconds(used.tv_sec) + std::chrono::nanoseconds(used.tv_nsec);
}

namespace fs = std::filesystem;

std::int64_t process_id() { return ::getpid(); }

std::chrono::system_clock::time_point process_start() {
#ifdef __APPLE__
    int name[]{CTL_KERN, KERN_PROC, KERN_PROC_PID, ::getpid()};
    kinfo_proc info{};
    std::size_t size = sizeof info;
    if (::sysctl(name, 4, &info, &size, nullptr, 0) == 0) {
        const timeval t = info.kp_proc.p_starttime;
        return std::chrono::system_clock::time_point(std::chrono::seconds(t.tv_sec) + std::chrono::microseconds(t.tv_usec));
    }
#endif
    return std::chrono::system_clock::now();
}

fs::path home_directory() {
    const char* home = std::getenv("HOME");
    return home ? fs::path(home) : fs::path();
}

fs::path programs_folder() {
    const fs::path home = home_directory();
    return home.empty() ? home : home / "Library/Application Support";
}

fs::path find_program(std::string_view name) {
    const char* path = std::getenv("PATH");
    std::string_view rest = path ? path : "";
    while (!rest.empty()) {
        const std::size_t end = rest.find(':');
        fs::path candidate = fs::path(rest.substr(0, end)) / name;
        if (::access(candidate.c_str(), X_OK) == 0) return candidate;
        if (end == std::string_view::npos) break;
        rest.remove_prefix(end + 1);
    }
    return {};
}

fs::path this_program(const char* argv0) {
    const std::string name = argv0;
    std::error_code error;
    if (name.contains('/')) return fs::absolute(name, error);
    const fs::path found = find_program(name);
    return found.empty() ? found : fs::absolute(found, error);
}

fs::path executable_path() {
    std::error_code error;
#ifdef __APPLE__
    std::uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string path(size, '\0');
    if (_NSGetExecutablePath(path.data(), &size) != 0) return {};
    return fs::canonical(path.c_str(), error);
#else
    return fs::canonical("/proc/self/exe", error);
#endif
}

void use_plain_stdio() {}

void on_stop_request(void (*handler)()) {
    static void (*stop)() = nullptr;
    stop = handler;
    for (const int signal : {SIGINT, SIGTERM}) ::signal(signal, [](int) { stop(); });
}

void ignore_hang_ups() { ::signal(SIGPIPE, SIG_IGN); }

FineTimer::FineTimer() = default;
FineTimer::~FineTimer() = default;

Result<Background> Background::start(const std::vector<std::string>& words, const fs::path& log) {
    posix_spawn_file_actions_t files;
    posix_spawnattr_t attributes;
    posix_spawn_file_actions_init(&files);
    posix_spawnattr_init(&attributes);
    posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&files, 1, log.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
    posix_spawn_file_actions_adddup2(&files, 1, 2);
    // Its own session, so that it outlives us and our terminal, with none of our fds.
    sigset_t all;
    sigfillset(&all);
    posix_spawnattr_setsigdefault(&attributes, &all);
    posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETSID | POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETSIGDEF);
    std::vector<std::string> copies = words;
    std::vector<char*> argv;
    for (std::string& word : copies) argv.push_back(word.data());
    argv.push_back(nullptr);
    pid_t pid = 0;
    const int code = posix_spawn(&pid, copies.front().c_str(), &files, &attributes, argv.data(), environ);
    posix_spawn_file_actions_destroy(&files);
    posix_spawnattr_destroy(&attributes);
    if (code != 0) return fail(ErrorCode::internal, std::format("cannot start {}: error {}", copies.front(), code));
    return Background(pid);
}

Background::Background(Background&& other) noexcept : process_(std::exchange(other.process_, -1)) {}
Background& Background::operator=(Background&& other) noexcept {
    process_ = std::exchange(other.process_, -1);
    return *this;
}
Background::~Background() = default;

bool Background::ended() {
    if (process_ > 0 && ::waitpid(process_, nullptr, WNOHANG) == process_) process_ = -1;
    return process_ <= 0;
}

int Background::wait() {
    if (process_ <= 0) return -1;
    int status = 0;
    pid_t got = -1;
    do got = ::waitpid(process_, &status, 0);
    while (got < 0 && errno == EINTR);
    process_ = -1;
    return got > 0 && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

Input::Input(int input) : input_(input) {}
Input::~Input() = default;
int Input::socket() const { return input_; }
std::ptrdiff_t Input::read_some(std::span<char> into) { return ::read(input_, into.data(), into.size()); }

bool write_all(int output, std::string_view bytes) {
    while (!bytes.empty()) {
        const ssize_t n = ::write(output, bytes.data(), bytes.size());
        if (n >= 0) {
            bytes.remove_prefix(static_cast<std::size_t>(n));
            continue;
        }
        if (errno == EINTR) continue;
        if (errno != EAGAIN) return false;
        pollfd entry{output, POLLOUT, 0};
        ::poll(&entry, 1, -1);
    }
    return true;
}

struct DeepThread::State {
    pthread_t thread{};
    std::function<void()> work;
};

std::optional<DeepThread> DeepThread::start(std::size_t stack, std::function<void()> work) {
    DeepThread out;
    out.state_ = std::make_shared<State>();
    out.state_->work = std::move(work);
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, stack);
    const auto run = [](void* state) -> void* {
        static_cast<State*>(state)->work();
        return nullptr;
    };
    const int refused = pthread_create(&out.state_->thread, &attributes, run, out.state_.get());
    pthread_attr_destroy(&attributes);
    if (refused) return std::nullopt;
    return out;
}

void DeepThread::join() {
    if (state_) pthread_join(state_->thread, nullptr);
    state_.reset();
}

}  // namespace aether::platform
