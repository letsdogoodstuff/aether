#include "system.h"

#include <doctest/doctest.h>

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach/mach.h>
#endif

#include <algorithm>
#include <cerrno>
#include <fstream>
#include <sstream>
#include <utility>

extern char** environ;

namespace test {

namespace fs = std::filesystem;

namespace {
std::string folder_prefix() { return "aether-test-"; }
fs::path temporary_root() { return fs::canonical("/tmp"); }
long long own_process() { return ::getpid(); }
bool process_alive(long long pid) { return ::kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM; }
fs::path persons_folder() {
    const char* home = ::getenv("HOME");
    return home && *home ? fs::path(home) / "Library/Application Support/Aether" : fs::path();
}
}  // namespace

#include "system_common.inc"

TempDir::TempDir() {
    std::string pattern = "/tmp/aether-test-" + std::to_string(::getpid()) + "-XXXXXX";
    REQUIRE(::mkdtemp(pattern.data()));
    path = fs::canonical(pattern);
}
TempDir::~TempDir() {
    std::error_code ignored;
    fs::remove_all(path, ignored);
}

void TempDir::write(const std::string& relative, std::string_view data) const {
    fs::create_directories((path / relative).parent_path());
    std::ofstream(path / relative, std::ios::binary).write(data.data(), static_cast<std::streamsize>(data.size()));
}

void let_write(const fs::path& folder, bool allowed) { REQUIRE(::chmod(folder.c_str(), allowed ? 0700 : 0500) == 0); }

bool is_private(const fs::path& file) {
    struct stat info {};
    return ::stat(file.c_str(), &info) == 0 && (info.st_mode & 0777) == 0600;
}

Fixed::Fixed(const fs::path& file) : file_(file) { REQUIRE(::chflags(file_.c_str(), UF_IMMUTABLE) == 0); }
Fixed::~Fixed() { ::chflags(file_.c_str(), 0); }

void set_environment(const char* name, const char* value) {
    if (value) ::setenv(name, value, 1);
    else ::unsetenv(name);
}

void set_time_zone(const char* name) {
    set_environment("TZ", name);
    ::tzset();
}

#ifdef __APPLE__
static task_vm_info_data_t charged() {
    task_vm_info_data_t info{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count);
    return info;
}
double megabytes_used() { return static_cast<double>(charged().phys_footprint) / 1e6; }
double most_megabytes_used() { return static_cast<double>(charged().ledger_phys_footprint_peak) / 1e6; }
#endif

double cpu_seconds() {
    rusage u{};
    ::getrusage(RUSAGE_SELF, &u);
    const auto s = [](timeval t) { return static_cast<double>(t.tv_sec) + static_cast<double>(t.tv_usec) * 1e-6; };
    return s(u.ru_utime) + s(u.ru_stime);
}

Pipe make_pipe() {
    int ends[2];
    REQUIRE(::pipe(ends) == 0);
    for (const int end : ends) ::fcntl(end, F_SETFD, FD_CLOEXEC);
    return {.read = ends[0], .write = ends[1]};
}
void close_file(int file) {
    if (file >= 0) ::close(file);
}
std::ptrdiff_t write_some(int file, std::string_view bytes) { return ::write(file, bytes.data(), bytes.size()); }
std::ptrdiff_t read_some(int file, std::span<char> into, int timeout_ms) {
    pollfd entry{file, POLLIN, 0};
    if (::poll(&entry, 1, timeout_ms) <= 0) return 0;
    return ::read(file, into.data(), into.size());
}

long start(const std::vector<std::string>& words, int input, int output, const How& how) {
    ::signal(SIGPIPE, SIG_IGN);
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_adddup2(&files, input, 0);
    posix_spawn_file_actions_adddup2(&files, output, 1);
    if (how.errors_too) posix_spawn_file_actions_adddup2(&files, output, 2);
    if (!how.folder.empty()) posix_spawn_file_actions_addchdir(&files, how.folder.c_str());
    std::vector<std::string> copies;
    if (how.seconds) copies = {"/usr/bin/perl", "-e", "alarm shift; exec @ARGV", std::to_string(how.seconds)};
    copies.insert(copies.end(), words.begin(), words.end());
    std::vector<char*> argv;
    for (std::string& word : copies) argv.push_back(word.data());
    argv.push_back(nullptr);
    pid_t pid = -1;
    REQUIRE(posix_spawn(&pid, copies[0].c_str(), &files, nullptr, argv.data(), environ) == 0);
    posix_spawn_file_actions_destroy(&files);
    ::close(input);
    ::close(output);
    return pid;
}
int wait_for(long process) {
    int status = 0;
    if (::waitpid(static_cast<pid_t>(process), &status, 0) < 0) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}
void ask_to_end(long process) { REQUIRE(::kill(static_cast<pid_t>(process), SIGTERM) == 0); }
void kill(long process) { ::kill(static_cast<pid_t>(process), SIGKILL); }
void halt(long process) { REQUIRE(::kill(static_cast<pid_t>(process), SIGSTOP) == 0); }
void go_on(long process) { REQUIRE(::kill(static_cast<pid_t>(process), SIGCONT) == 0); }

Family::Family(const std::vector<std::string>& words, const fs::path& log, std::string mark) : mark_(std::move(mark)) {
    const int nothing = ::open("/dev/null", O_RDONLY | O_CLOEXEC), output = ::open(log.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    REQUIRE(nothing >= 0);
    REQUIRE(output >= 0);
    first_ = start(words, nothing, output, {.errors_too = true});
}
Family::~Family() {
    static_cast<void>(std::system(("pkill -KILL -f '" + mark_ + "'").c_str()));
    if (first_ != -1) wait();
}
int Family::wait() { return wait_for(std::exchange(first_, -1)); }
void Family::ask_to_end() { static_cast<void>(std::system(("pkill -TERM -f '" + mark_ + "'").c_str())); }
void Family::kill_newest() { static_cast<void>(std::system(("pkill -KILL -n -f '" + mark_ + "'").c_str())); }

}  // namespace test
