// The guard on Windows, from Microsoft's public documentation. Written, never run yet.
//
// A crash comes as a structured exception that nobody has handled, or as a call of abort(). The thread that crashed may have no
// stack left and may hold any lock, the one of the heap too. So it does nothing but wake another thread, which was made
// beforehand, and wait; that one writes the record into a file that has been open since the start, and ends the process.
#include "../guard_shared.h"

#include "win.h"

#include <crtdbg.h>
#include <dbghelp.h>
#include <stdlib.h>
#include <werapi.h>

#include <array>
#include <csignal>
#include <format>
#include <memory>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

#include "aether/platform/process.h"

namespace aether::platform::guard {
namespace fs = std::filesystem;
namespace {

constexpr DWORD kCppException = 0xE06D7363;  // a C++ exception, as others see it
constexpr DWORD kFailFast = 0xC0000602;      // RaiseFailFastException, which no handler hears of
constexpr DWORD kFaultInCallback = 0xC000041D;  // a fault in a window's procedure that the system has kept from us
constexpr DWORD kBadStack = 0xC0000028;
constexpr DWORD kLongest = 5'000;            // for writing the record, in milliseconds

// ---- the side that crashes

HANDLE g_file = nullptr;   // the record: gone when the process ends, unless there was a crash
HANDLE g_asked = nullptr;  // an event: there is something to write
std::atomic<DWORD> g_writer{0};  // the thread whose crash is written; any other waits for the end
std::atomic<DWORD> g_thread{0};  // the one that runs the game's code
struct Fault {
    const char* what = "";
    std::uint64_t at = 0;
    const CONTEXT* context = nullptr;  // on the stack of the thread that waits; null for a hang
};
Fault g_fault;

struct File {
    HANDLE handle;
    void write(const char* s, std::size_t n) {
        DWORD did = 0;
        ::WriteFile(handle, s, static_cast<DWORD>(n), &did, nullptr);
    }
};

[[noreturn]] void end_now() {
    // Not ExitProcess: that runs code of every library, in a process that is broken.
    ::TerminateProcess(::GetCurrentProcess(), kCrashExit);
    for (;;) ::Sleep(INFINITE);
}

// A function of its own: only a call inside __try is sure to be caught, a read written there is not (Clang's MSVC compatibility).
__declspec(noinline) DWORD64 read_word(DWORD64 address) { return *reinterpret_cast<const volatile DWORD64*>(address); }

// The callers, by the tables that every x64 program carries: https://learn.microsoft.com/en-us/cpp/build/exception-handling-x64
// The stack may be damaged, and then reading it is a fault of its own: what was found until there stays.
void write_stack(Lines<File>& out, CONTEXT* context) {
    out.frame(context->Rip);
    __try {
        for (int i = 0; i < 48; ++i) {
            const DWORD64 before = context->Rsp;
            DWORD64 image = 0;
            RUNTIME_FUNCTION* const entry = ::RtlLookupFunctionEntry(context->Rip, &image, nullptr);
            if (entry) {
                void* data = nullptr;
                DWORD64 frame = 0;
                ::RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, context->Rip, entry, context, &data, &frame, nullptr);
            } else {
                // A function without an entry has moved nothing: its caller is on top. So it is after a call of a null pointer, too.
                context->Rip = read_word(context->Rsp);
                context->Rsp += sizeof(DWORD64);
            }
            if (!context->Rip || context->Rsp <= before) return;
            out.frame(context->Rip - 1);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// The thread that writes. It has been waiting since the start.
void write_record() {
    static CONTEXT context;  // large, and wants to lie at a multiple of 16
    ::WaitForSingleObject(g_asked, INFINITE);
    FILE_DISPOSITION_INFO stays{.DeleteFile = FALSE};
    ::SetFileInformationByHandle(g_file, FileDispositionInfo, &stays, sizeof stays);
    FILETIME now{};
    ::GetSystemTimeAsFileTime(&now);
    const std::int64_t ticks = static_cast<std::int64_t>((std::uint64_t{now.dwHighDateTime} << 32) | now.dwLowDateTime);
    File file{g_file};
    Lines out(file);
    out.head(g_fault.what, g_fault.at, static_cast<std::uint64_t>((ticks - 116'444'736'000'000'000) / 10'000'000));
    if (g_fault.context) {
        context = *g_fault.context;
        write_stack(out, &context);
    } else if (const HANDLE thread = ::OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, g_thread.load())) {
        // It is stopped wherever it is, perhaps with a lock that looking for a function wants too. The rest of the record is
        // written already, and whoever asked for it ends the process after a while.
        context.ContextFlags = CONTEXT_FULL;
        if (::SuspendThread(thread) != static_cast<DWORD>(-1) && ::GetThreadContext(thread, &context)) write_stack(out, &context);
    }
    ::CloseHandle(g_file);
    File{::GetStdHandle(STD_ERROR_HANDLE)}.write("aether: the game crashed; the record is in .aether/guard\n", 57);
    end_now();
}

// On the thread that has crashed, or the one that has seen a hang. Needs hardly any stack.
[[noreturn]] void report(const char* what, std::uint64_t at, const CONTEXT* context) {
    DWORD none = 0;
    if (!g_writer.compare_exchange_strong(none, ::GetCurrentThreadId())) {
        if (none == ::GetCurrentThreadId()) end_now();  // a second fault of its own
        for (;;) ::Sleep(INFINITE);
    }
    g_fault = {.what = what, .at = at, .context = context};
    ::SetEvent(g_asked);
    ::Sleep(kLongest);  // the record is written and the process ended long before that
    end_now();
}

// The exception's name in a record; null for one that is none of these.
const char* name_of(DWORD code) {
    switch (code) {
        case STATUS_ACCESS_VIOLATION:
        case STATUS_IN_PAGE_ERROR:
        case STATUS_STACK_OVERFLOW:  // macOS calls it that too: the page after the stack cannot be reached
        case STATUS_GUARD_PAGE_VIOLATION:
        case STATUS_DATATYPE_MISALIGNMENT:
        case STATUS_ARRAY_BOUNDS_EXCEEDED: return "bad memory access";
        case STATUS_BREAKPOINT:
        case STATUS_ASSERTION_FAILURE: return "trap";
        case STATUS_ILLEGAL_INSTRUCTION:
        case STATUS_PRIVILEGED_INSTRUCTION: return "illegal instruction";
        case STATUS_INTEGER_DIVIDE_BY_ZERO:
        case STATUS_INTEGER_OVERFLOW:
        case STATUS_FLOAT_DIVIDE_BY_ZERO:
        case STATUS_FLOAT_INVALID_OPERATION:
        case STATUS_FLOAT_OVERFLOW: return "arithmetic fault";
        default: return nullptr;
    }
}

LONG CALLBACK on_exception(EXCEPTION_POINTERS* e) {
    const EXCEPTION_RECORD& r = *e->ExceptionRecord;
    const bool has_address = (r.ExceptionCode == STATUS_ACCESS_VIOLATION || r.ExceptionCode == STATUS_IN_PAGE_ERROR) && r.NumberParameters >= 2;
    const char* const name = name_of(r.ExceptionCode);  // else a C++ exception that nobody catches, a damaged heap, or what is raised by name
    report(name ? name : "abort", has_address ? r.ExceptionInformation[1] : 0, e->ContextRecord);
}
// Sees every exception first, also those that somebody handles, so it takes one kind only: a heap found damaged may end the process
// before the filter for what nobody handles is asked.
LONG CALLBACK on_first_chance(EXCEPTION_POINTERS* e) {
    return e->ExceptionRecord->ExceptionCode == STATUS_HEAP_CORRUPTION ? on_exception(e) : EXCEPTION_CONTINUE_SEARCH;
}

[[noreturn]] void from_here(const char* what) {
    CONTEXT context;
    ::RtlCaptureContext(&context);
    report(what, 0, &context);
}
void on_abort(int) {
    // It is asked once only: another thread's abort() would end the process while the record is being written.
    std::signal(SIGABRT, on_abort);
    from_here("abort");
}
void on_wrong_argument(const wchar_t*, const wchar_t*, const wchar_t*, unsigned, std::uintptr_t) { from_here("abort"); }
void on_pure_call() { from_here("abort"); }

// ---- the names of a record

// As DbgHelp has it from the .pdb beside the library. It is for one thread at a time.
class Names {
public:
    explicit Names(const Found& image) : base_(image.base) {
        const fs::path file(image.path);
        ::SymSetOptions(SYMOPT_UNDNAME | SYMOPT_LOAD_LINES | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_NO_PROMPTS);
        // The folder is given: without one it follows _NT_SYMBOL_PATH, which may ask servers on the internet.
        open_ = ::SymInitializeW(this, file.parent_path().c_str(), FALSE);
        if (open_) ::SymLoadModuleExW(this, nullptr, file.c_str(), nullptr, image.base, static_cast<DWORD>(image.end - image.base), nullptr, 0);
        // A game that players have comes without its .pdb. Then all that is known is what the library exports, and every address
        // would be named after the nearest of those: rather none.
        IMAGEHLP_MODULEW64 module{.SizeOfStruct = sizeof(IMAGEHLP_MODULEW64)};
        known_ = open_ && ::SymGetModuleInfoW64(this, image.base, &module) && module.SymType == SymPdb;
    }
    ~Names() {
        if (open_) ::SymCleanup(this);
    }
    Names(const Names&) = delete;
    Names& operator=(const Names&) = delete;

    std::vector<Frame> at(std::uint64_t address) {
        std::vector<Frame> out;
        if (!known_) return out;
        // Functions that were built into others, innermost first; then the one that they are in.
        DWORD context = 0, index = 0;
        const DWORD inside = ::SymAddrIncludeInlineTrace(this, address);
        if (inside && ::SymQueryInlineTrace(this, address, 0, address, address, &context, &index))
            for (DWORD i = 0; i < inside; ++i, ++context)
                if (DWORD64 from = 0; ::SymFromInlineContextW(this, address, context, &from, symbol()))
                    if (Frame f{.function = name()}; add_line(f, [&](DWORD* off, IMAGEHLP_LINEW64* line) { return ::SymGetLineFromInlineContextW(this, address, context, 0, off, line); }))
                        out.push_back(std::move(f));
        if (DWORD64 from = 0; ::SymFromAddrW(this, address, &from, symbol())) {
            Frame f{.function = name()};
            add_line(f, [&](DWORD* off, IMAGEHLP_LINEW64* line) { return ::SymGetLineFromAddrW64(this, address, off, line); });
            out.push_back(std::move(f));
        }
        return out;
    }

private:
    SYMBOL_INFOW* symbol() {
        auto* const info = reinterpret_cast<SYMBOL_INFOW*>(room_.data());
        *info = {};
        info->SizeOfStruct = sizeof(SYMBOL_INFOW);
        info->MaxNameLen = kName;
        return info;
    }
    // With parentheses, as on macOS; what a function takes is left out: "f()" takes nothing, "f(...)" something.
    std::string name() {
        const auto& info = *reinterpret_cast<const SYMBOL_INFOW*>(room_.data());
        const std::u8string text = fs::path(std::wstring(info.Name, std::min<std::size_t>(info.NameLen, kName - 1))).u8string();
        std::string out(text.begin(), text.end());
        DWORD takes = 0;
        if (info.TypeIndex && ::SymGetTypeInfo(this, base_, info.TypeIndex, TI_GET_CHILDRENCOUNT, &takes)) out += takes ? "(...)" : "()";
        return out;
    }
    template <class Ask>
    static bool add_line(Frame& f, Ask ask) {
        IMAGEHLP_LINEW64 line{.SizeOfStruct = sizeof(IMAGEHLP_LINEW64)};
        DWORD off = 0;
        if (!ask(&off, &line) || !line.FileName) return false;
        const std::u8string file = fs::path(line.FileName).u8string();
        f.file.assign(file.begin(), file.end());
        f.line = static_cast<int>(line.LineNumber);
        return true;
    }

    static constexpr ULONG kName = 2'000;
    std::uint64_t base_;
    bool open_ = false, known_ = false;
    alignas(SYMBOL_INFOW) std::array<std::byte, sizeof(SYMBOL_INFOW) + kName * sizeof(wchar_t)> room_{};
};

// ---- the side above

std::atomic<bool> g_stop{false};
std::mutex g_running_mutex;
HANDLE g_running = nullptr;       // the event by which the child is asked to stop; see on_stop_request
HANDLE g_running_child = nullptr;  // and the child, for as long as that is there
constexpr DWORD kPatience = 10'000;

void ask_child_to_stop() {
    const std::lock_guard lock(g_running_mutex);
    if (!g_running) return;
    ::SetEvent(g_running);
    // Not every program listens to that; then it is ended, as SIGTERM does it elsewhere.
    HANDLE child = nullptr;
    if (!::DuplicateHandle(::GetCurrentProcess(), g_running_child, ::GetCurrentProcess(), &child, 0, FALSE, DUPLICATE_SAME_ACCESS)) return;
    std::thread([child] {
        if (::WaitForSingleObject(child, kPatience) == WAIT_TIMEOUT) ::TerminateProcess(child, 1);
        ::CloseHandle(child);
    }).detach();
}

void no_child() {
    const std::lock_guard lock(g_running_mutex);
    if (g_running) ::CloseHandle(std::exchange(g_running, nullptr));
    g_running_child = nullptr;
}

// The child is in it, and ends with this process, however that ends. What the child starts is not in it: a browser that a game
// opened stays, and a compiler ends by itself.
HANDLE job() {
    static const HANDLE made = [] {
        const HANDLE out = ::CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_SILENT_BREAKAWAY_OK;
        if (out) ::SetInformationJobObject(out, JobObjectExtendedLimitInformation, &limits, sizeof limits);
        return out;
    }();
    return made;
}

// No box that waits for somebody to close it. A program hands the first on to those it starts.
void no_boxes() {
    ::SetErrorMode(::GetErrorMode() | SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    ::_set_error_mode(_OUT_TO_STDERR);
#ifdef _DEBUG  // whose runtime has boxes of its own
    for (const int kind : {_CRT_ASSERT, _CRT_ERROR}) ::_CrtSetReportMode(kind, _CRTDBG_MODE_FILE), ::_CrtSetReportFile(kind, _CRTDBG_FILE_STDERR);
#endif
}

// In the child: what it reads from the one above and writes to it.
struct Channel {
    HANDLE read = nullptr, write = nullptr;
};
const Channel& channel() {
    static const Channel made = [] {
        wchar_t text[64] = {};
        const DWORD n = ::GetEnvironmentVariableW(fs::path(kGuardedName).c_str(), text, 64);
        Channel out;
        unsigned long long read = 0, write = 0;
        if (n == 0 || n >= 64 || ::swscanf_s(text, L"%llu:%llu", &read, &write) != 2) return out;
        out.read = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(read)), out.write = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(write));
        return out;
    }();
    return made;
}

}  // namespace

void game_thread_is_here() { g_thread = ::GetCurrentThreadId(); }

void ready_thread() {
    if (!g_kept.installed.load()) return;
    thread_local const bool ready = [] {
        ULONG bytes = 64 << 10;  // stays for the handling when the rest has run out
        return ::SetThreadStackGuarantee(&bytes) != 0;
    }();
    static_cast<void>(ready);
}

void note_image(const std::string& path, const void* inside) {
    HMODULE image = nullptr;
    if (!inside || !::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(inside), &image)) return;
    const auto base = reinterpret_cast<std::uint64_t>(image);
    const auto* const dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* const head = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + static_cast<std::uint64_t>(dos->e_lfanew));
    add_image(path, base, base + head->OptionalHeader.SizeOfImage);
}

void install(const fs::path& record, double hang_seconds) {
    if (g_kept.installed.exchange(true)) return;
    // For this process alone, and nothing of the machine is set: no box, and if the system makes a report of its own after all (it does
    // for the few ends that nobody can catch), it leaves the memory of the game out and asks nobody.
    no_boxes();
    ::WerSetFlags(WER_FAULT_REPORTING_FLAG_NOHEAP | WER_FAULT_REPORTING_FLAG_QUEUE | WER_FAULT_REPORTING_NO_UI);
    game_thread_is_here();
    note_image(executable_path().string(), reinterpret_cast<const void*>(&install));
    ready_thread();
    // It is there from now on, but goes with this process whatever ends it, and until then nobody else can open it.
    g_file = ::CreateFileW(long_path(record).c_str(), GENERIC_WRITE | DELETE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    FILE_DISPOSITION_INFO goes{.DeleteFile = TRUE};
    if (g_file != INVALID_HANDLE_VALUE) ::SetFileInformationByHandle(g_file, FileDispositionInfo, &goes, sizeof goes);
    g_asked = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::thread(write_record).detach();
    ::SetUnhandledExceptionFilter(on_exception);
    ::AddVectoredExceptionHandler(1, on_first_chance);
    // The runtime has ways of its own to end a process. They are one for the program and the game's library, which share it.
    // Reporting stays on, though no report is made: without it an abort() that no handler hears ends with 3, as if the game had chosen to.
    ::_set_abort_behavior(0, _WRITE_ABORT_MSG);
    std::signal(SIGABRT, on_abort);
    ::_set_invalid_parameter_handler(on_wrong_argument);
    ::_set_purecall_handler(on_pure_call);
    const auto limit = static_cast<std::int64_t>(hang_seconds * 1000);
    if (limit <= 0) return;
    std::thread([limit] {
        wait_for_hang(limit);
        report("hang", 0, nullptr);
    }).detach();
}

std::optional<Crash> read_record(const fs::path& record) {
    auto read = parse_record(record);
    if (!read) return std::nullopt;
    Crash& out = read->crash;
    static std::mutex mutex;
    const std::lock_guard lock(mutex);
    for (const Found& image : read->images) {
        if (std::ranges::none_of(out.frames, [&](const Frame& f) { return f.image == image.path; })) continue;
        const auto names = std::make_unique<Names>(image);
        for (std::size_t i = out.frames.size(); i-- > 0;)
            if (out.frames[i].image == image.path) name_frame(out, i, names->at(out.frames[i].address));
    }
    return out;
}

Result<Child> Child::start(const std::vector<std::string>& words, const std::vector<std::string>& first) {
    const auto problem = [&](std::string_view what) {
        const DWORD code = ::GetLastError();
        return fail(ErrorCode::internal, std::format("{} {}: {}", what, words.front(), std::system_category().message(static_cast<int>(code))));
    };
    no_boxes();
    // At the end of a session this one is asked after the child (from high to low, and 0x280 is what all begin with), or the job
    // would take the game away while it saves.
    ::SetProcessShutdownParameters(0x27F, 0);
    std::string text;
    for (const std::string& line : first) text += line + "\n";
    // One pipe each way. The first holds all that the child is told before it is there to read.
    const auto pipe = [](std::unique_ptr<Handle>& read, std::unique_ptr<Handle>& write, std::size_t size) {
        HANDLE r = nullptr, w = nullptr;
        if (!::CreatePipe(&r, &w, nullptr, static_cast<DWORD>(size))) return false;
        read = std::make_unique<Handle>(r), write = std::make_unique<Handle>(w);
        return true;
    };
    std::unique_ptr<Handle> child_read, to_child, from_child, child_write;
    if (!pipe(child_read, to_child, text.size() + 4096) || !pipe(from_child, child_write, 65'536)) return problem("cannot make the guard's channel for");
    File{to_child->get()}.write(text.data(), text.size());
    to_child.reset();
    // Exactly these go to the child: its ends of the pipes, and copies of our input and output.
    for (const Handle* end : {child_read.get(), child_write.get()}) ::SetHandleInformation(end->get(), HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    std::vector<HANDLE> handles{child_read->get(), child_write->get()};
    std::vector<std::unique_ptr<Handle>> copies;
    const auto copy = [&](DWORD which) -> HANDLE {
        HANDLE made = nullptr;
        const HANDLE ours = ::GetStdHandle(which);
        if (!ours || ours == INVALID_HANDLE_VALUE || !::DuplicateHandle(::GetCurrentProcess(), ours, ::GetCurrentProcess(), &made, 0, TRUE, DUPLICATE_SAME_ACCESS)) return nullptr;
        copies.push_back(std::make_unique<Handle>(made));
        handles.push_back(made);
        return made;
    };
    STARTUPINFOEXW info{};
    info.StartupInfo.cb = sizeof info;
    info.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    info.StartupInfo.hStdInput = copy(STD_INPUT_HANDLE);
    info.StartupInfo.hStdOutput = copy(STD_OUTPUT_HANDLE);
    info.StartupInfo.hStdError = copy(STD_ERROR_HANDLE);
    SIZE_T size = 0;
    ::InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<std::byte> room(size);
    info.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(room.data());
    if (!::InitializeProcThreadAttributeList(info.lpAttributeList, 1, 0, &size)) return problem("cannot prepare");
    struct Attributes {
        LPPROC_THREAD_ATTRIBUTE_LIST list;
        ~Attributes() { ::DeleteProcThreadAttributeList(list); }
    } const attributes{info.lpAttributeList};
    if (!::UpdateProcThreadAttribute(info.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles.data(), handles.size() * sizeof(HANDLE), nullptr, nullptr))
        return problem("cannot prepare");
    const fs::path program(std::u8string(words.front().begin(), words.front().end()));
    const std::wstring variable = fs::path(kGuardedName).native();
    const std::wstring ends = std::format(L"{}:{}", reinterpret_cast<std::uintptr_t>(child_read->get()), reinterpret_cast<std::uintptr_t>(child_write->get()));
    // Not running yet, so that the event to stop it is there before it is. It takes ours in place of making one.
    PROCESS_INFORMATION made{};
    ::SetEnvironmentVariableW(variable.c_str(), ends.c_str());
    std::wstring line = command_line(words);  // the call may write into it
    const BOOL started = ::CreateProcessW(program.c_str(), line.data(), nullptr, nullptr, TRUE, EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT, nullptr,
                                          nullptr, &info.StartupInfo, &made);
    const DWORD why = ::GetLastError();
    // Into the job before it runs. Where a job does not allow another inside it, the game runs all the same.
    if (started && job()) ::AssignProcessToJobObject(job(), made.hProcess);
    ::SetEnvironmentVariableW(variable.c_str(), nullptr);
    if (!started) return ::SetLastError(why), problem("cannot start");
    {
        const std::lock_guard lock(g_running_mutex);
        g_running = ::CreateEventW(nullptr, TRUE, FALSE, std::format(L"Global\\aether-stop-{}", made.dwProcessId).c_str());
        g_running_child = made.hProcess;
    }
    // A stop asked of the one that waits is meant for the one that runs.
    on_stop_request([] {
        g_stop = true;  // whatever the child ends with, nothing is started after it
        ask_child_to_stop();
    });
    if (g_stop) ask_child_to_stop();  // asked while there was no child
    ::ResumeThread(made.hThread);
    ::CloseHandle(made.hThread);
    return Child(number_of(made.hProcess), number_of(from_child->release()));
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
    if (channel_ != -1) ::CloseHandle(handle_of(channel_));
    if (process_ == -1) return;
    no_child();
    ::CloseHandle(handle_of(process_));
}

std::optional<std::string> Child::line() {
    for (;;) {
        if (const std::size_t end = read_.find('\n'); end != std::string::npos) {
            std::string out = read_.substr(0, end);
            read_.erase(0, end + 1);
            return out;
        }
        char buffer[512];
        DWORD n = 0;
        // Ends when nobody holds the other end any more.
        if (!::ReadFile(handle_of(channel_), buffer, sizeof buffer, &n, nullptr)) return std::nullopt;
        read_.append(buffer, n);
    }
}

int Child::wait() {
    if (process_ == -1) return -1;
    DWORD code = 0;
    const bool told = ::WaitForSingleObject(handle_of(process_), INFINITE) == WAIT_OBJECT_0 && ::GetExitCodeProcess(handle_of(process_), &code);
    no_child();
    ::CloseHandle(handle_of(process_));
    process_ = -1;
    return told ? static_cast<int>(code) : -1;
}

bool Child::stop_asked() { return g_stop; }

bool faulted(int code) {
    // By name, because a program that was closed from its console (0xC000013A) or lacks a DLL (0xC0000135) has such a number too.
    switch (const DWORD status = static_cast<DWORD>(code)) {
        case STATUS_HEAP_CORRUPTION:
        case STATUS_STACK_BUFFER_OVERRUN:  // also what __fastfail ends with, whatever its reason, and an abort() that no handler hears
        case kFailFast:
        case kFaultInCallback:
        case kBadStack:
        case STATUS_FATAL_APP_EXIT:
        case kCppException: return true;
        default: return name_of(status) != nullptr;
    }
}

bool running(std::int64_t process) {
    if (process <= 0 || process > 0xFFFFFFFF) return false;
    const Handle handle(::OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(process)));
    if (!handle) return ::GetLastError() == ERROR_ACCESS_DENIED;
    return ::WaitForSingleObject(handle.get(), 0) == WAIT_TIMEOUT;
}

bool guarded() { return channel().write != nullptr; }

void tell(std::string_view line) {
    if (!guarded()) return;
    const std::string text = std::string(line) + "\n";
    File{channel().write}.write(text.data(), text.size());
}

std::vector<std::string> told() {
    std::vector<std::string> out;
    if (!guarded()) return out;
    // Not for the compiler and whatever else is started from here, which is not that one's child.
    for (const HANDLE end : {channel().read, channel().write}) ::SetHandleInformation(end, HANDLE_FLAG_INHERIT, 0);
    ::SetEnvironmentVariableW(fs::path(kGuardedName).c_str(), nullptr);
    static std::string rest;
    char buffer[512];
    // All of it is there, and its other end was closed, before this process ran.
    for (DWORD n = 0; ::ReadFile(channel().read, buffer, sizeof buffer, &n, nullptr) && n > 0;) rest.append(buffer, n);
    for (std::size_t end; (end = rest.find('\n')) != std::string::npos; rest.erase(0, end + 1)) out.push_back(rest.substr(0, end));
    return out;
}

}  // namespace aether::platform::guard
