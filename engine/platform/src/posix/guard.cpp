#include "aether/platform/guard.h"

#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cxxabi.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <thread>

#include "aether/platform/process.h"

#ifdef __APPLE__
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <sys/ucontext.h>
#else
#include <ucontext.h>
#endif
#include <dlfcn.h>

extern char** environ;

namespace aether::platform::guard {
namespace fs = std::filesystem;
namespace {

// Everything the handler reads is here, of a fixed size, filled beforehand.
char g_record[4096];
struct Image {
    std::uint64_t base = 0, end = 0;
    char path[1024] = {};
};
constexpr std::size_t kImages = 256;
Image g_images[kImages];
std::atomic<std::size_t> g_image_count{0};
constexpr std::size_t kLines = 64, kLine = 200;
char g_lines[kLines][kLine];
std::atomic<std::uint64_t> g_line_count{0};
std::atomic<std::uint64_t> g_tick{0};
std::atomic<bool> g_installed{false}, g_hung{false}, g_stop{false};
std::atomic<pthread_t> g_writer{};  // the thread that writes the record
std::atomic<int> g_running{0};       // above: the child
std::atomic<std::uint64_t> g_entries{0};  // how often a thread has gone into the game's code
// When the game's thread went into the game's code, in milliseconds of the steady clock; 0: it is not there.
std::atomic<std::int64_t> g_entered{0};
std::atomic<pthread_t> g_thread{};
thread_local int t_depth = 0;

std::int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Only what is safe in a signal handler from here to the end of `handle`.
struct Writer {
    int file;
    void text(const char* s, std::size_t n) {
        while (n) {
            const ssize_t did = ::write(file, s, n);
            if (did <= 0) return;
            s += did, n -= static_cast<std::size_t>(did);
        }
    }
    void text(const char* s) { text(s, std::strlen(s)); }
    void number(std::uint64_t value, unsigned base = 10) {
        char out[24];
        std::size_t at = sizeof out;
        do out[--at] = "0123456789abcdef"[value % base], value /= base;
        while (value);
        text(out + at, sizeof out - at);
    }
};

void handle(int signal, siginfo_t* info, void* context) {
    // One thread writes. A second fault of its own ends it; any other waits for the end, or it would cut the record short.
    pthread_t none{};
    if (!g_writer.compare_exchange_strong(none, pthread_self())) {
        if (pthread_equal(pthread_self(), none)) _exit(kCrashExit);
        for (;;) ::pause();
    }
    ::alarm(5);
    ::signal(SIGALRM, SIG_DFL);
    const int file = ::open(g_record, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (file < 0) _exit(kCrashExit);
    Writer out{file};
    const bool hung = g_hung.load();
    out.text("what ");
    out.text(hung                   ? "hang"
             : signal == SIGABRT    ? "abort"
             : signal == SIGTRAP    ? "trap"
             : signal == SIGFPE     ? "arithmetic fault"
             : signal == SIGILL     ? "illegal instruction"
                                    : "bad memory access");
    out.text("\nat ");
    out.number(info && (signal == SIGSEGV || signal == SIGBUS) ? reinterpret_cast<std::uint64_t>(info->si_addr) : 0);
    out.text("\ntick ");
    out.number(g_tick.load());
    out.text("\ntime ");
    out.number(static_cast<std::uint64_t>(::time(nullptr)));
    out.text("\n");
    for (std::size_t i = 0, n = std::min(g_image_count.load(), kImages); i < n; ++i) {
        out.text("image ");
        out.number(g_images[i].base);
        out.text(" ");
        out.number(g_images[i].end);
        out.text(" ");
        out.text(g_images[i].path);
        out.text("\n");
    }
    const std::uint64_t lines = g_line_count.load();
    for (std::uint64_t i = lines > kLines ? lines - kLines : 0; i < lines; ++i) {
        out.text("input ");
        out.text(g_lines[i % kLines], ::strnlen(g_lines[i % kLines], kLine));
        out.text("\n");
    }

    std::uint64_t pc = 0, lr = 0, fp = 0;
    const auto* uc = static_cast<const ucontext_t*>(context);
#if defined(__APPLE__) && defined(__aarch64__)
    pc = __darwin_arm_thread_state64_get_pc(uc->uc_mcontext->__ss);
    lr = __darwin_arm_thread_state64_get_lr(uc->uc_mcontext->__ss);
    fp = __darwin_arm_thread_state64_get_fp(uc->uc_mcontext->__ss);
#elif defined(__APPLE__)
    pc = uc->uc_mcontext->__ss.__rip, fp = uc->uc_mcontext->__ss.__rbp;
#elif defined(__aarch64__)
    pc = uc->uc_mcontext.pc, lr = uc->uc_mcontext.regs[30], fp = uc->uc_mcontext.regs[29];
#else
    pc = static_cast<std::uint64_t>(uc->uc_mcontext.gregs[REG_RIP]), fp = static_cast<std::uint64_t>(uc->uc_mcontext.gregs[REG_RBP]);
#endif
    const auto frame = [&](std::uint64_t address) {
        out.text("frame ");
        out.number(address);
        out.text("\n");
    };
    frame(pc);
    // A leaf function has not pushed its caller: the link register has it.
    if (lr) frame(lr - 1);
    std::uint64_t low = 0, high = 0;
#ifdef __APPLE__
    high = reinterpret_cast<std::uint64_t>(pthread_get_stackaddr_np(pthread_self()));
    low = high - pthread_get_stacksize_np(pthread_self());
#else
    low = fp, high = fp + (std::uint64_t{64} << 20);
#endif
    for (int i = 0; i < 48 && fp >= low && fp + 16 <= high && (fp & 7) == 0; ++i) {
        const auto* at = reinterpret_cast<const std::uint64_t*>(fp);
        std::uint64_t back = at[1];
#if defined(__APPLE__) && defined(__arm64e__)
        back &= 0x0000007fffffffffULL;
#endif
        if (!back) break;
        if (back - 1 != lr - 1 || i > 0) frame(back - 1);
        if (at[0] <= fp) break;
        fp = at[0];
    }
    ::close(file);
    static const char said[] = "aether: the game crashed; the record is in .aether/guard\n";
    static_cast<void>(::write(2, said, sizeof said - 1));
    _exit(kCrashExit);
}

void hung_handler(int signal, siginfo_t* info, void* context) {
    g_hung = true;
    handle(signal, info, context);
}

void add_image(const std::string& path, std::uint64_t base, std::uint64_t end) {
    const std::size_t i = g_image_count.load();
    if (i >= kImages || path.size() >= sizeof g_images[i].path) return;
    g_images[i].base = base, g_images[i].end = end;
    std::memcpy(g_images[i].path, path.c_str(), path.size() + 1);
    g_image_count = i + 1;
}

struct AltStack {
    std::unique_ptr<char[]> memory;
    AltStack() : memory(std::make_unique<char[]>(std::size_t{256} << 10)) {
        stack_t stack{};
        stack.ss_sp = memory.get();
        stack.ss_size = std::size_t{256} << 10;
        ::sigaltstack(&stack, nullptr);
    }
    ~AltStack() {
        stack_t stack{};
        stack.ss_flags = SS_DISABLE;
        ::sigaltstack(&stack, nullptr);
    }
};

constexpr int kChannel = 3;
constexpr const char* kGuardedName = "AETHER_GUARD_CHANNEL";

}  // namespace

void ready_thread() {
    if (!g_installed.load()) return;
    thread_local const AltStack stack;
}

void note_image(const std::string& path, const void* inside) {
    Dl_info info{};
    if (!inside || !::dladdr(inside, &info) || !info.dli_fbase) return;
    const auto base = reinterpret_cast<std::uint64_t>(info.dli_fbase);
    std::uint64_t end = base + (std::uint64_t{256} << 20);
#ifdef __APPLE__
    const auto* header = static_cast<const mach_header_64*>(info.dli_fbase);
    const auto* command = reinterpret_cast<const load_command*>(header + 1);
    for (std::uint32_t i = 0; i < header->ncmds; ++i) {
        if (command->cmd == LC_SEGMENT_64) {
            const auto* segment = reinterpret_cast<const segment_command_64*>(command);
            if (std::strcmp(segment->segname, "__TEXT") == 0) end = base + segment->vmsize;
        }
        command = reinterpret_cast<const load_command*>(reinterpret_cast<const char*>(command) + command->cmdsize);
    }
#endif
    add_image(path.empty() ? std::string(info.dli_fname ? info.dli_fname : "") : path, base, end);
}

void note_tick(std::uint64_t tick) { g_tick = tick; }

void note_input(std::string_view line) {
    const std::uint64_t i = g_line_count.load();
    char* to = g_lines[i % kLines];
    const std::size_t n = std::min(line.size(), kLine - 1);
    std::memcpy(to, line.data(), n);
    std::replace(to, to + n, '\n', ' ');
    to[n] = 0;
    g_line_count = i + 1;
}

void install(const std::filesystem::path& record, double hang_seconds) {
    const std::string path = record.string();
    if (g_installed.exchange(true) || path.size() >= sizeof g_record) return;
    std::memcpy(g_record, path.c_str(), path.size() + 1);
    g_thread = pthread_self();
    note_image(executable_path().string(), reinterpret_cast<const void*>(&install));
    ready_thread();
    struct sigaction action{};
    sigemptyset(&action.sa_mask);
    action.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
    action.sa_sigaction = &handle;
    for (const int signal : {SIGSEGV, SIGBUS, SIGABRT, SIGTRAP, SIGFPE, SIGILL}) ::sigaction(signal, &action, nullptr);
    action.sa_sigaction = &hung_handler;
    ::sigaction(SIGUSR2, &action, nullptr);
    const auto limit = static_cast<std::int64_t>(hang_seconds * 1000);
    if (limit <= 0) return;
    std::thread([limit] {
        // The time is added up from short looks, not read off a clock: what stood still (the computer asleep, the process
        // stopped) counts as one look at most.
        std::uint64_t seen = 0;
        std::int64_t spent = 0, before = now_ms();
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(std::min<std::int64_t>(limit / 4 + 1, 250)));
            const std::int64_t now = now_ms(), passed = std::min<std::int64_t>(now - before, 300);
            before = now;
            if (const std::uint64_t entry = g_entries.load(); entry != seen) seen = entry, spent = 0;
            if (!g_entered.load()) continue;
            if ((spent += passed) > limit) {
                pthread_kill(g_thread.load(), SIGUSR2);
                return;
            }
        }
    }).detach();
}

InGameCode::InGameCode() {
    if (!g_installed.load()) return;
    ready_thread();  // whichever thread runs the game: a stack that runs out is reported too
    if (t_depth++ == 0) {
        g_thread = pthread_self();
        g_entered = now_ms();
        g_entries.fetch_add(1);
    }
}
InGameCode::~InGameCode() {
    if (!g_installed.load() || t_depth == 0) return;
    if (--t_depth == 0) g_entered = 0;
}
OutsideGameCode::OutsideGameCode() : held_(g_entered.load()) {
    if (held_) held_ = now_ms() - held_ + 1, g_entered = 0;
}
OutsideGameCode::~OutsideGameCode() {
    if (held_) g_entered = now_ms() - (held_ - 1);
}

std::optional<Crash> read_record(const std::filesystem::path& record) {
    std::ifstream in(record);
    if (!in) return std::nullopt;
    Crash out;
    std::vector<std::uint64_t> addresses;
    struct Found {
        std::uint64_t base, end;
        std::string path;
    };
    std::vector<Found> images;
    for (std::string line; std::getline(in, line);) {
        const std::size_t space = line.find(' ');
        if (space == std::string::npos) continue;
        const std::string key = line.substr(0, space), rest = line.substr(space + 1);
        if (key == "what") out.what = rest;
        else if (key == "at") out.at = std::strtoull(rest.c_str(), nullptr, 10);
        else if (key == "tick") out.tick = std::strtoull(rest.c_str(), nullptr, 10);
        else if (key == "time") out.unix_time = std::strtoll(rest.c_str(), nullptr, 10);
        else if (key == "input") out.inputs.push_back(rest);
        else if (key == "frame") addresses.push_back(std::strtoull(rest.c_str(), nullptr, 10));
        else if (key == "image") {
            char* at = nullptr;
            const std::uint64_t base = std::strtoull(rest.c_str(), &at, 10);
            const std::uint64_t end = std::strtoull(at, &at, 10);
            if (at && *at == ' ') images.push_back({base, end, at + 1});
        }
    }
    if (out.what.empty()) return std::nullopt;
    for (const std::uint64_t address : addresses) {
        const auto image = std::ranges::find_if(images, [&](const Found& f) { return address >= f.base && address < f.end; });
        out.frames.push_back({address, image == images.end() ? address : address - image->base, image == images.end() ? std::string() : image->path, {}, {}, 0});
    }
    // Apple's own, not the program in /usr/bin that asks a person without the tools to install them.
    std::error_code ec;
    fs::path tool;
    for (const char* at : {"/Library/Developer/CommandLineTools/usr/bin/atos", "/Applications/Xcode.app/Contents/Developer/usr/bin/atos"})
        if (tool.empty() && fs::exists(at, ec)) tool = at;
    if (tool.empty()) {
        // A player's computer: the names of functions, as the loader knows them.
        for (const Found& image : images) {
            if (std::ranges::none_of(out.frames, [&](const Frame& f) { return f.image == image.path; })) continue;
            void* loaded = ::dlopen(image.path.c_str(), RTLD_LAZY | RTLD_LOCAL);
            void* known = loaded ? ::dlsym(loaded, "aether_game_load") : nullptr;
            Dl_info here{};
            if (!known || !::dladdr(known, &here)) continue;
            for (Frame& f : out.frames) {
                Dl_info info{};
                if (f.image == image.path && ::dladdr(reinterpret_cast<const char*>(here.dli_fbase) + (f.address - image.base), &info) && info.dli_sname)
                {
                    int failed = 0;
                    char* plain = abi::__cxa_demangle(info.dli_sname, nullptr, nullptr, &failed);
                    f.function = !failed && plain ? plain : info.dli_sname;
                    std::free(plain);
                }
            }
        }
        return out;
    }
    // One run per image: "function (in name) (/full/path.cpp:12)", inlined ones first, an empty line after each address.
    for (const Found& image : images) {
        std::vector<std::string> words{tool.string(), "-o", image.path, "-l", std::format("0x{:x}", image.base), "-fullPath", "-i"};
        std::vector<std::size_t> which;
        for (std::size_t i = 0; i < out.frames.size(); ++i)
            if (out.frames[i].image == image.path) which.push_back(i), words.push_back(std::format("0x{:x}", out.frames[i].address));
        if (which.empty()) continue;
        const fs::path said = fs::path(record).concat(std::format(".{}.atos", process_id()));
        fs::remove(said, ec);
        auto run = Background::start(words, said);
        if (!run) continue;
        run->wait();
        std::ifstream lines(said);
        std::vector<std::vector<Frame>> groups(1);
        for (std::string line; std::getline(lines, line);) {
            if (line.empty()) {
                if (!groups.back().empty()) groups.emplace_back();
                continue;
            }
            const std::size_t in_at = line.find(" (in ");
            if (in_at == std::string::npos) continue;  // an address that could not be named
            Frame frame;
            frame.image = image.path;
            frame.function = line.substr(0, in_at);
            const std::size_t open = line.rfind(" (");
            const std::size_t colon = line.rfind(':');
            if (open != std::string::npos && open > in_at && colon != std::string::npos && colon > open && line.back() == ')') {
                frame.file = line.substr(open + 2, colon - open - 2);
                frame.line = std::atoi(line.c_str() + colon + 1);
            }
            groups.back().push_back(std::move(frame));
        }
        fs::remove(said, ec);
        // From the back, so that the places of the earlier ones stay.
        for (std::size_t i = which.size(); i-- > 0;) {
            if (i >= groups.size() || groups[i].empty()) continue;
            for (Frame& f : groups[i]) f.address = out.frames[which[i]].address, f.offset = out.frames[which[i]].offset;
            out.frames.erase(out.frames.begin() + static_cast<std::ptrdiff_t>(which[i]));
            out.frames.insert(out.frames.begin() + static_cast<std::ptrdiff_t>(which[i]), groups[i].begin(), groups[i].end());
        }
    }
    return out;
}

Result<Child> Child::start(const std::vector<std::string>& words, const std::vector<std::string>& first) {
    int pair[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0) return fail(ErrorCode::internal, "cannot make the guard's channel");
    for (const int end : pair) ::fcntl(end, F_SETFD, FD_CLOEXEC);
    // Kept above the number the child gets it as, so that the move to it is a move.
    for (int& end : pair)
        if (end <= kChannel) {
            const int higher = ::fcntl(end, F_DUPFD_CLOEXEC, kChannel + 1);
            ::close(end);
            end = higher;
        }
    std::string text;
    for (const std::string& line : first) text += line + "\n";
    static_cast<void>(write_all(pair[0], text));
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_adddup2(&files, pair[1], kChannel);
    std::vector<std::string> copies = words, variables;
    for (char** at = environ; at && *at; ++at)
        if (!std::string_view(*at).starts_with(std::string(kGuardedName) + "=")) variables.emplace_back(*at);
    variables.push_back(std::string(kGuardedName) + "=" + std::to_string(kChannel));
    std::vector<char*> argv, envp;
    for (std::string& word : copies) argv.push_back(word.data());
    for (std::string& v : variables) envp.push_back(v.data());
    argv.push_back(nullptr), envp.push_back(nullptr);
    pid_t pid = 0;
    const int code = posix_spawn(&pid, copies.front().c_str(), &files, nullptr, argv.data(), envp.data());
    posix_spawn_file_actions_destroy(&files);
    ::close(pair[1]);
    if (code != 0) {
        ::close(pair[0]);
        return fail(ErrorCode::internal, "cannot start " + copies.front() + ": error " + std::to_string(code));
    }
    // A stop asked of the one that waits is meant for the one that runs.
    g_running = pid;
    for (const int signal : {SIGINT, SIGTERM, SIGHUP})
        ::signal(signal, [](int which) {
            g_stop = true;  // whatever the child ends with, nothing is started after it
            if (const int to = g_running.load(); to > 0) ::kill(to, which == SIGHUP ? SIGTERM : which);
        });
    if (g_stop) ::kill(pid, SIGTERM);  // asked while there was no child
    return Child(pid, pair[0]);
}

Child::Child(Child&& other) noexcept
    : process_(std::exchange(other.process_, -1)), channel_(std::exchange(other.channel_, -1)), read_(std::move(other.read_)) {}
Child& Child::operator=(Child&& other) noexcept {
    std::swap(process_, other.process_);
    std::swap(channel_, other.channel_);
    std::swap(read_, other.read_);
    return *this;
}
Child::~Child() {
    if (channel_ >= 0) ::close(channel_);
}

std::optional<std::string> Child::line() {
    for (;;) {
        if (const std::size_t end = read_.find('\n'); end != std::string::npos) {
            std::string out = read_.substr(0, end);
            read_.erase(0, end + 1);
            return out;
        }
        char buffer[512];
        const ssize_t n = ::read(channel_, buffer, sizeof buffer);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return std::nullopt;
        read_.append(buffer, static_cast<std::size_t>(n));
    }
}

int Child::wait() {
    if (process_ <= 0) return -1;
    int status = 0;
    pid_t got = -1;
    do got = ::waitpid(process_, &status, 0);
    while (got < 0 && errno == EINTR);
    process_ = -1;
    g_running = 0;
    if (got > 0 && WIFEXITED(status)) return WEXITSTATUS(status);
    return got > 0 && WIFSIGNALED(status) ? -WTERMSIG(status) : -1;
}

bool Child::stop_asked() { return g_stop; }

bool running(std::int64_t process) { return process > 0 && (::kill(static_cast<pid_t>(process), 0) == 0 || errno == EPERM); }

bool guarded() {
    static const bool yes = std::getenv(kGuardedName) != nullptr;
    return yes;
}

void tell(std::string_view line) {
    if (guarded()) static_cast<void>(write_all(kChannel, std::string(line) + "\n"));
}

std::vector<std::string> told() {
    std::vector<std::string> out;
    if (!guarded()) return out;
    // Not for the compiler and whatever else is started from here.
    ::fcntl(kChannel, F_SETFD, FD_CLOEXEC);
    static std::string rest;
    ::unsetenv(kGuardedName);  // whatever is started from here is not this one's child
    pollfd entry{kChannel, POLLIN, 0};
    while (::poll(&entry, 1, 0) > 0) {
        char buffer[512];
        const ssize_t n = ::read(kChannel, buffer, sizeof buffer);
        if (n <= 0) break;
        rest.append(buffer, static_cast<std::size_t>(n));
    }
    for (std::size_t end; (end = rest.find('\n')) != std::string::npos; rest.erase(0, end + 1)) out.push_back(rest.substr(0, end));
    return out;
}

}  // namespace aether::platform::guard
