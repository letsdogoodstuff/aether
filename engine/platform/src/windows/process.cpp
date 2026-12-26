#include "aether/platform/process.h"

#include "win.h"

#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <timeapi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <format>
#include <string>
#include <thread>
#include <utility>

#include "../folders.h"
#include "aether/platform/sockets.h"

namespace aether::platform {

LowerPriority::LowerPriority() : before_(GetThreadPriority(GetCurrentThread())) { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); }
LowerPriority::~LowerPriority() { SetThreadPriority(GetCurrentThread(), before_); }

std::chrono::nanoseconds thread_processor_time() {
    FILETIME created{}, ended{}, kernel{}, user{};
    if (!::GetThreadTimes(::GetCurrentThread(), &created, &ended, &kernel, &user)) return {};
    const auto ticks = [](const FILETIME& t) { return (std::uint64_t{t.dwHighDateTime} << 32) | t.dwLowDateTime; };
    return std::chrono::nanoseconds((ticks(kernel) + ticks(user)) * 100);  // of 100 ns each
}
namespace {

namespace fs = std::filesystem;

// As the C runtime and CommandLineToArgvW read it back.
std::wstring quoted(const std::wstring& word) {
    if (!word.empty() && word.find_first_of(L" \t\n\v\"") == std::wstring::npos) return word;
    std::wstring out = L"\"";
    std::size_t slashes = 0;
    for (const wchar_t c : word) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        out.append(c == L'"' ? 2 * slashes + 1 : slashes, L'\\');
        slashes = 0;
        out += c;
    }
    out.append(2 * slashes, L'\\');
    return out + L'"';
}

std::wstring environment(const wchar_t* name) {
    std::wstring out(::GetEnvironmentVariableW(name, nullptr, 0), L'\0');
    if (!out.empty()) out.resize(::GetEnvironmentVariableW(name, out.data(), static_cast<DWORD>(out.size())));
    return out;
}

void (*stop_handler)() = nullptr;

BOOL WINAPI on_console(DWORD event) {
    if (stop_handler) stop_handler();
    // Closing the window, logging off and shutting down end the process as soon as this returns: leave it time to save.
    if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT) ::Sleep(10'000);
    return TRUE;
}

}  // namespace

std::wstring command_line(const std::vector<std::string>& words) {
    std::wstring line;
    for (const std::string& word : words) {
        if (!line.empty()) line += L' ';
        line += quoted(fs::path(std::u8string(word.begin(), word.end())).native());
    }
    return line;
}

std::int64_t process_id() { return ::GetCurrentProcessId(); }

std::chrono::system_clock::time_point process_start() {
    FILETIME start{}, unused{};
    if (!::GetProcessTimes(::GetCurrentProcess(), &start, &unused, &unused, &unused)) return std::chrono::system_clock::now();
    return since_1601(static_cast<std::int64_t>((std::uint64_t{start.dwHighDateTime} << 32) | start.dwLowDateTime));
}

fs::path home_directory() { return environment(L"USERPROFILE"); }

fs::path programs_folder() { return environment(L"LOCALAPPDATA"); }

fs::path find_program(std::string_view name) {
    fs::path file{std::u8string(name.begin(), name.end())};
    if (!file.has_extension()) file += L".exe";
    const std::wstring path = environment(L"PATH");
    std::wstring_view rest = path;
    while (!rest.empty()) {
        const std::size_t end = rest.find(L';');
        std::wstring_view directory = rest.substr(0, end);
        if (directory.size() >= 2 && directory.front() == L'"' && directory.back() == L'"') directory = directory.substr(1, directory.size() - 2);
        fs::path candidate = fs::path(directory) / file;
        std::error_code ignored;
        if (!directory.empty() && fs::is_regular_file(candidate, ignored)) return candidate;
        if (end == std::wstring_view::npos) break;
        rest.remove_prefix(end + 1);
    }
    return {};
}

fs::path this_program(const char*) {
    std::wstring name(MAX_PATH, L'\0');
    for (;;) {
        const DWORD size = ::GetModuleFileNameW(nullptr, name.data(), static_cast<DWORD>(name.size()));
        if (size == 0) return {};
        if (size < name.size()) {
            name.resize(size);
            return name;
        }
        name.resize(name.size() * 2);
    }
}

fs::path executable_path() {
    std::error_code error;
    const fs::path name = this_program(nullptr);
    return name.empty() ? name : fs::canonical(name, error);
}

void use_plain_stdio() {
    for (const int file : {0, 1, 2}) (void)::_setmode(file, _O_BINARY);
    ::SetConsoleOutputCP(CP_UTF8);
}

void on_stop_request(void (*handler)()) {
    stop_handler = handler;
    ::SetConsoleCtrlHandler(on_console, TRUE);
    // There is no SIGTERM: a program without a window can only be killed. This event takes its place. Only its user may set it, which
    // is what the system lets others do with an object that names no rights.
    static HANDLE event = nullptr, wait = nullptr;
    if (event) return;
    event = ::CreateEventW(nullptr, TRUE, FALSE, std::format(L"Global\\aether-stop-{}", ::GetCurrentProcessId()).c_str());
    if (event) ::RegisterWaitForSingleObject(&wait, event, [](void*, BOOLEAN) { stop_handler(); }, nullptr, INFINITE, WT_EXECUTEONLYONCE);
}

void ignore_hang_ups() {}  // it does so anyway

FineTimer::FineTimer() { ::timeBeginPeriod(1); }
FineTimer::~FineTimer() { ::timeEndPeriod(1); }

Result<Background> Background::start(const std::vector<std::string>& words, const fs::path& log) {
    const auto problem = [&](std::string_view what) {
        const DWORD code = ::GetLastError();
        return fail(ErrorCode::internal, std::format("{} {}: {}", what, words.front(), std::system_category().message(static_cast<int>(code))));
    };
    SECURITY_ATTRIBUTES inherited{.nLength = sizeof(SECURITY_ATTRIBUTES), .lpSecurityDescriptor = nullptr, .bInheritHandle = TRUE};
    const Handle nothing(::CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherited, OPEN_EXISTING, 0, nullptr));
    const Handle output(::CreateFileW(long_path(log).c_str(), FILE_APPEND_DATA | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &inherited, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!nothing || !output) return problem("cannot open the log for");
    // Only these two handles go to the new process, whatever else is open.
    std::array<HANDLE, 2> handles{nothing.get(), output.get()};
    SIZE_T size = 0;
    ::InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<std::byte> room(size);
    STARTUPINFOEXW info{};
    info.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(room.data());
    if (!::InitializeProcThreadAttributeList(info.lpAttributeList, 1, 0, &size)) return problem("cannot prepare");
    struct Attributes {
        LPPROC_THREAD_ATTRIBUTE_LIST list;
        ~Attributes() { ::DeleteProcThreadAttributeList(list); }
    } const attributes{info.lpAttributeList};
    if (!::UpdateProcThreadAttribute(info.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles.data(), sizeof(handles), nullptr, nullptr)) return problem("cannot prepare");
    info.StartupInfo.cb = sizeof(info);
    info.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    info.StartupInfo.hStdInput = nothing.get();
    info.StartupInfo.hStdOutput = info.StartupInfo.hStdError = output.get();
    const std::wstring line = command_line(words);
    const fs::path program(std::u8string(words.front().begin(), words.front().end()));
    PROCESS_INFORMATION made{};
    // Without a window and with a console of its own, so that closing ours does not end it. Where our own process is in a job that
    // ends with us (some terminals and ssh do that), it leaves the job if that is allowed.
    constexpr DWORD flags = EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP | CREATE_UNICODE_ENVIRONMENT;
    bool started = false;
    for (const DWORD more : {static_cast<DWORD>(CREATE_BREAKAWAY_FROM_JOB), DWORD{0}}) {
        std::wstring copy = line;  // the call may write into it
        started = ::CreateProcessW(program.c_str(), copy.data(), nullptr, nullptr, TRUE, flags | more, nullptr, nullptr, &info.StartupInfo, &made);
        if (started || ::GetLastError() != ERROR_ACCESS_DENIED) break;
    }
    if (!started) return problem("cannot start");
    ::CloseHandle(made.hThread);
    return Background(number_of(made.hProcess));
}

Background::Background(Background&& other) noexcept : process_(std::exchange(other.process_, -1)) {}
Background& Background::operator=(Background&& other) noexcept {
    if (this != &other) {
        if (process_ != -1) ::CloseHandle(handle_of(process_));
        process_ = std::exchange(other.process_, -1);
    }
    return *this;
}
Background::~Background() {
    if (process_ != -1) ::CloseHandle(handle_of(process_));
}

bool Background::ended() {
    if (process_ != -1 && ::WaitForSingleObject(handle_of(process_), 0) == WAIT_OBJECT_0) {
        ::CloseHandle(handle_of(process_));
        process_ = -1;
    }
    return process_ == -1;
}

int Background::wait() {
    if (process_ == -1) return -1;
    DWORD code = 0;
    const bool told = ::WaitForSingleObject(handle_of(process_), INFINITE) == WAIT_OBJECT_0 && ::GetExitCodeProcess(handle_of(process_), &code);
    ::CloseHandle(handle_of(process_));
    process_ = -1;
    return told ? static_cast<int>(code) : -1;
}

// Pipes cannot be waited for together with sockets, so a thread hands on what comes in through a socket.
Input::Input(int input) {
    int other_end = -1;
    if (!join_local(input_, other_end)) return;
    set_waiting(other_end, true);
    std::thread([source = reinterpret_cast<HANDLE>(::_get_osfhandle(input)), other_end] {
        std::array<char, 1 << 16> chunk;
        for (DWORD n = 0; ::ReadFile(source, chunk.data(), static_cast<DWORD>(chunk.size()), &n, nullptr) && n > 0;) {
            std::string_view rest(chunk.data(), n);
            while (!rest.empty()) {
                const std::ptrdiff_t sent = send_some(other_end, rest);
                if (sent <= 0) break;
                rest.remove_prefix(static_cast<std::size_t>(sent));
            }
            if (!rest.empty()) break;  // nobody reads any more
        }
        close_socket(other_end);
    }).detach();  // it may wait for input that never comes, and ends with the process
}
Input::~Input() { close_socket(input_); }
int Input::socket() const { return input_; }
std::ptrdiff_t Input::read_some(std::span<char> into) { return receive_some(input_, into); }

bool write_all(int output, std::string_view bytes) {
    const HANDLE to = reinterpret_cast<HANDLE>(::_get_osfhandle(output));
    while (!bytes.empty()) {
        DWORD n = 0;
        if (!::WriteFile(to, bytes.data(), static_cast<DWORD>(std::min(bytes.size(), std::size_t{1} << 30)), &n, nullptr)) return false;
        bytes.remove_prefix(n);
    }
    return true;
}

struct DeepThread::State {
    HANDLE thread = nullptr;
    std::function<void()> work;
    ~State() {
        if (thread) ::CloseHandle(thread);
    }
};

std::optional<DeepThread> DeepThread::start(std::size_t stack, std::function<void()> work) {
    DeepThread out;
    out.state_ = std::make_shared<State>();
    out.state_->work = std::move(work);
    const auto run = [](void* state) -> unsigned {
        static_cast<State*>(state)->work();
        return 0;
    };
    // Reserved, not taken: memory is used as deep as the stack gets.
    out.state_->thread = reinterpret_cast<HANDLE>(::_beginthreadex(nullptr, static_cast<unsigned>(stack), run, out.state_.get(), STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr));
    if (!out.state_->thread) return std::nullopt;
    return out;
}

void DeepThread::join() {
    if (state_) ::WaitForSingleObject(state_->thread, INFINITE);
    state_.reset();
}

}  // namespace aether::platform
