#include "system.h"

#include <doctest/doctest.h>

#include <windows.h>

#include <aclapi.h>
#include <fcntl.h>
#include <io.h>
#include <psapi.h>
#include <sddl.h>
#include <time.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <format>
#include <fstream>
#include <map>
#include <mutex>
#include <random>
#include <sstream>
#include <utility>

namespace test {

namespace fs = std::filesystem;

namespace {
std::string folder_prefix() { return "aether-"; }
fs::path temporary_root() { return fs::canonical(fs::temp_directory_path()); }
long long own_process() { return ::GetCurrentProcessId(); }
bool process_alive(long long pid) {
    const HANDLE process = ::OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
    if (!process) return ::GetLastError() != ERROR_INVALID_PARAMETER;
    const bool alive = ::WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
    ::CloseHandle(process);
    return alive;
}
fs::path persons_folder() {
    const wchar_t* local = ::_wgetenv(L"LOCALAPPDATA");
    return local && *local ? fs::path(local) / "Aether" : fs::path();
}
}  // namespace

#include "system_common.inc"

// For us alone, as mkdtemp makes it elsewhere, whatever the rights of the folder it is in.
TempDir::TempDir() {
    std::random_device random;
    path = fs::canonical(fs::temp_directory_path()) / std::format("aether-{}-{:08x}", ::GetCurrentProcessId(), random());
    HANDLE token = nullptr;
    alignas(TOKEN_USER) BYTE user[256];
    DWORD size = 0;
    REQUIRE(::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token));
    REQUIRE(::GetTokenInformation(token, TokenUser, user, sizeof user, &size));
    ::CloseHandle(token);
    LPWSTR name = nullptr;
    REQUIRE(::ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(user)->User.Sid, &name));
    // All rights for the system, administrators and the user, also on what is made inside, and none from the folder above.
    const std::wstring rights = std::format(L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;{})", name);
    ::LocalFree(name);
    SECURITY_ATTRIBUTES made{.nLength = sizeof made};
    REQUIRE(::ConvertStringSecurityDescriptorToSecurityDescriptorW(rights.c_str(), SDDL_REVISION_1, &made.lpSecurityDescriptor, nullptr));
    const BOOL done = ::CreateDirectoryW(path.c_str(), &made);
    ::LocalFree(made.lpSecurityDescriptor);
    REQUIRE(done);
}
TempDir::~TempDir() {
    std::error_code ignored;
    // A process that has just been ended may still have files open for an instant.
    for (int i = 0; i < 100; ++i) {
        fs::remove_all(path, ignored);
        if (!ignored) return;
        ::Sleep(20);
    }
}

void TempDir::write(const std::string& relative, std::string_view data) const {
    fs::create_directories((path / relative).parent_path());
    std::ofstream(path / relative, std::ios::binary).write(data.data(), static_cast<std::streamsize>(data.size()));
}

// Administrators may be allowed to pass over all rights, as a program for backups does. It is switched off in an ordinary program, but
// on in every one that is started over SSH.
static void obey_rights() {
    HANDLE token = nullptr;
    REQUIRE(::OpenProcessToken(::GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &token));
    for (const wchar_t* const name : {L"SeBackupPrivilege", L"SeRestorePrivilege"}) {
        TOKEN_PRIVILEGES off{.PrivilegeCount = 1};
        REQUIRE(::LookupPrivilegeValueW(nullptr, name, &off.Privileges[0].Luid));
        ::AdjustTokenPrivileges(token, FALSE, &off, 0, nullptr, nullptr);
    }
    ::CloseHandle(token);
}

// Rights of folders are lists here; the read-only mark of a folder means nothing. So one entry forbids it to everybody, first of all.
void let_write(const fs::path& folder, bool allowed) {
    obey_rights();
    PACL old = nullptr, changed = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    std::wstring name = folder.native();
    REQUIRE(::GetNamedSecurityInfoW(name.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &old, nullptr, &descriptor) == ERROR_SUCCESS);
    if (allowed) {
        // Takes the forbidding entry out again, which is the only one that is not inherited.
        for (DWORD i = old->AceCount; i-- > 0;) {
            void* entry = nullptr;
            if (::GetAce(old, i, &entry) && static_cast<ACE_HEADER*>(entry)->AceType == ACCESS_DENIED_ACE_TYPE) ::DeleteAce(old, i);
        }
        changed = old;
    } else {
        EXPLICIT_ACCESSW deny{};
        PSID sid = nullptr;
        SID_IDENTIFIER_AUTHORITY world = SECURITY_WORLD_SID_AUTHORITY;
        REQUIRE(::AllocateAndInitializeSid(&world, 1, SECURITY_WORLD_RID, 0, 0, 0, 0, 0, 0, 0, &sid));
        deny.grfAccessPermissions = FILE_ADD_FILE | FILE_ADD_SUBDIRECTORY | FILE_DELETE_CHILD;
        deny.grfAccessMode = DENY_ACCESS;
        deny.grfInheritance = NO_INHERITANCE;
        deny.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        deny.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
        deny.Trustee.ptstrName = static_cast<LPWSTR>(sid);
        REQUIRE(::SetEntriesInAclW(1, &deny, old, &changed) == ERROR_SUCCESS);
        ::FreeSid(sid);
    }
    REQUIRE(::SetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, changed, nullptr) == ERROR_SUCCESS);
    if (changed != old) ::LocalFree(changed);
    ::LocalFree(descriptor);
}

// Unix sockets and files have no mode here, but the rights of their folder: no entry may let in anybody but the user, the system and administrators.
bool is_private(const fs::path& file) {
    PACL list = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (::GetNamedSecurityInfoW(file.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &list, nullptr, &descriptor) != ERROR_SUCCESS) return false;
    HANDLE token = nullptr;
    BYTE user[256];
    DWORD size = 0;
    bool fine = list && ::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token) && ::GetTokenInformation(token, TokenUser, user, sizeof user, &size);
    for (DWORD i = 0; fine && i < list->AceCount; ++i) {
        void* entry = nullptr;
        ::GetAce(list, i, &entry);
        if (static_cast<ACE_HEADER*>(entry)->AceType != ACCESS_ALLOWED_ACE_TYPE) continue;
        const PSID sid = &static_cast<ACCESS_ALLOWED_ACE*>(entry)->SidStart;
        fine = ::EqualSid(sid, reinterpret_cast<TOKEN_USER*>(user)->User.Sid) || ::IsWellKnownSid(sid, WinLocalSystemSid) || ::IsWellKnownSid(sid, WinBuiltinAdministratorsSid);
    }
    if (token) ::CloseHandle(token);
    ::LocalFree(descriptor);
    return fine;
}

// What another program does that has the file open without sharing.
Fixed::Fixed(const fs::path& file) : file_(file), held_(::CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr)) {
    REQUIRE(held_ != INVALID_HANDLE_VALUE);
}
Fixed::~Fixed() { ::CloseHandle(held_); }

void set_environment(const char* name, const char* value) { ::_putenv_s(name, value ? value : ""); }

void set_time_zone(const char* name) {
    // The C runtime knows no names of cities. Half an hour is what matters in the one that the test gives.
    set_environment("TZ", name ? "IST-5:30" : nullptr);
    ::_tzset();
}

static PROCESS_MEMORY_COUNTERS_EX charged() {
    PROCESS_MEMORY_COUNTERS_EX info{};
    info.cb = sizeof info;
    ::GetProcessMemoryInfo(::GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&info), sizeof info);
    return info;
}
double megabytes_used() { return static_cast<double>(charged().PrivateUsage) / 1e6; }
double most_megabytes_used() { return static_cast<double>(charged().PeakPagefileUsage) / 1e6; }
double cpu_seconds() {
    FILETIME ignored, kernel, user;
    REQUIRE(::GetProcessTimes(::GetCurrentProcess(), &ignored, &ignored, &kernel, &user));
    const auto s = [](FILETIME t) { return static_cast<double>(static_cast<std::uint64_t>(t.dwHighDateTime) << 32 | t.dwLowDateTime) * 1e-7; };
    return s(kernel) + s(user);
}

Pipe make_pipe() {
    int ends[2];
    REQUIRE(::_pipe(ends, 1 << 16, _O_BINARY | _O_NOINHERIT) == 0);
    return {.read = ends[0], .write = ends[1]};
}
void close_file(int file) {
    if (file >= 0) ::_close(file);
}
std::ptrdiff_t write_some(int file, std::string_view bytes) {
    return ::_write(file, bytes.data(), static_cast<unsigned>(std::min(bytes.size(), std::size_t{1} << 20)));
}
std::ptrdiff_t read_some(int file, std::span<char> into, int timeout_ms) {
    const auto pipe = reinterpret_cast<HANDLE>(::_get_osfhandle(file));
    for (const ULONGLONG begun = ::GetTickCount64();;) {
        DWORD ready = 0;
        if (!::PeekNamedPipe(pipe, nullptr, 0, nullptr, &ready, nullptr)) return 0;
        if (ready > 0) return ::_read(file, into.data(), static_cast<unsigned>(std::min<std::size_t>(into.size(), ready)));
        if (timeout_ms >= 0 && ::GetTickCount64() - begun >= static_cast<ULONGLONG>(timeout_ms)) return 0;
        ::Sleep(1);
    }
}

namespace {

// By ID, so that it means the process that we started for as long as nobody has waited for it.
std::mutex mutex;
std::map<long, HANDLE> started;

struct Opened {
    HANDLE handle = nullptr;
    bool ours = false;
    explicit Opened(long process) {
        const std::lock_guard guard(mutex);
        if (const auto known = started.find(process); known != started.end()) handle = known->second;
        else handle = ::OpenProcess(PROCESS_TERMINATE | PROCESS_SUSPEND_RESUME | SYNCHRONIZE, FALSE, static_cast<DWORD>(process)), ours = true;
    }
    ~Opened() {
        if (ours && handle) ::CloseHandle(handle);
    }
};

std::wstring wide(const std::string& text) { return fs::path(std::u8string(text.begin(), text.end())).native(); }

std::wstring quoted(const std::wstring& word) {
    if (!word.empty() && word.find_first_of(L" \t\"") == std::wstring::npos) return word;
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

// Not declared in any header, but there since Windows XP; debuggers and Process Explorer use them.
void suspend_or_resume(long process, const char* function) {
    const Opened opened(process);
    REQUIRE(opened.handle);
    using Call = LONG(NTAPI*)(HANDLE);
    const auto call = reinterpret_cast<Call>(reinterpret_cast<void*>(::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), function)));
    REQUIRE(call);
    REQUIRE(call(opened.handle) >= 0);
}

// What is in it ends when its last handle closes, that is with this process.
HANDLE group() {
    static const HANDLE job = [] {
        const HANDLE made = ::CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_BREAKAWAY_OK;
        ::SetInformationJobObject(made, JobObjectExtendedLimitInformation, &limits, sizeof limits);
        return made;
    }();
    return job;
}

// As start, and in that job as well before it runs, if one is given.
long launch(const std::vector<std::string>& words, int input, int output, const How& how, HANDLE job) {
    STARTUPINFOEXW info{};
    info.StartupInfo.cb = sizeof info;
    info.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    info.StartupInfo.hStdInput = reinterpret_cast<HANDLE>(::_get_osfhandle(input));
    info.StartupInfo.hStdOutput = reinterpret_cast<HANDLE>(::_get_osfhandle(output));
    info.StartupInfo.hStdError = how.errors_too ? info.StartupInfo.hStdOutput : ::GetStdHandle(STD_ERROR_HANDLE);
    std::vector<HANDLE> handles{info.StartupInfo.hStdInput, info.StartupInfo.hStdOutput};
    if (!how.errors_too && info.StartupInfo.hStdError && info.StartupInfo.hStdError != INVALID_HANDLE_VALUE && ::GetFileType(info.StartupInfo.hStdError) != FILE_TYPE_CHAR) handles.push_back(info.StartupInfo.hStdError);
    for (const HANDLE each : handles) REQUIRE(::SetHandleInformation(each, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT));
    SIZE_T size = 0;
    ::InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<BYTE> room(size);
    info.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(room.data());
    REQUIRE(::InitializeProcThreadAttributeList(info.lpAttributeList, 1, 0, &size));
    REQUIRE(::UpdateProcThreadAttribute(info.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles.data(), handles.size() * sizeof(HANDLE), nullptr, nullptr));
    std::wstring line;
    for (const std::string& word : words) line += (line.empty() ? L"" : L" ") + quoted(wide(word));
    PROCESS_INFORMATION made{};
    const BOOL done = ::CreateProcessW(wide(words[0]).c_str(), line.data(), nullptr, nullptr, TRUE, EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED | (job ? CREATE_NO_WINDOW : 0), nullptr, how.folder.empty() ? nullptr : how.folder.c_str(), &info.StartupInfo, &made);
    CAPTURE(::GetLastError());
    REQUIRE(done);
    ::DeleteProcThreadAttributeList(info.lpAttributeList);
    ::AssignProcessToJobObject(group(), made.hProcess);
    if (job && !::AssignProcessToJobObject(job, made.hProcess)) {  // then it would not end with the test
        const DWORD why = ::GetLastError();
        ::TerminateProcess(made.hProcess, 0xDEAD);
        FAIL("the program cannot be put into a job of its own: error " << why);
    }
    ::ResumeThread(made.hThread);
    ::CloseHandle(made.hThread);
    ::_close(input);
    ::_close(output);
    const std::lock_guard guard(mutex);
    started[static_cast<long>(made.dwProcessId)] = made.hProcess;
    return static_cast<long>(made.dwProcessId);
}
}  // namespace

long start(const std::vector<std::string>& words, int input, int output, const How& how) { return launch(words, input, output, how, nullptr); }
int wait_for(long process) {
    HANDLE handle = nullptr;
    {
        const std::lock_guard guard(mutex);
        const auto known = started.find(process);
        if (known == started.end()) return -1;
        handle = known->second;
        started.erase(known);
    }
    ::WaitForSingleObject(handle, INFINITE);
    DWORD code = 0;
    ::GetExitCodeProcess(handle, &code);
    ::CloseHandle(handle);
    return code == 0xDEAD ? -1 : static_cast<int>(code);
}
// What on_stop_request of engine/platform listens to besides the console.
void ask_to_end(long process) {
    const HANDLE event = ::OpenEventW(EVENT_MODIFY_STATE, FALSE, std::format(L"Global\\aether-stop-{}", process).c_str());
    REQUIRE(event);
    REQUIRE(::SetEvent(event));
    ::CloseHandle(event);
}
// It may have ended by itself already.
void kill(long process) {
    const Opened opened(process);
    if (opened.handle) ::TerminateProcess(opened.handle, 0xDEAD);
}
void halt(long process) { suspend_or_resume(process, "NtSuspendProcess"); }
void go_on(long process) { suspend_or_resume(process, "NtResumeProcess"); }


Family::Family(const std::vector<std::string>& words, const fs::path& log, std::string mark) : mark_(std::move(mark)), job_(::CreateJobObjectW(nullptr, nullptr)) {
    REQUIRE(job_);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;  // and nothing may leave it
    REQUIRE(::SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limits, sizeof limits));
    const int nothing = ::_wopen(L"NUL", _O_RDONLY | _O_BINARY);
    REQUIRE(nothing >= 0);
    // The handle itself has to write at the end: _O_APPEND is only for who writes through this runtime.
    const HANDLE file = ::CreateFileW(log.c_str(), FILE_APPEND_DATA | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(file != INVALID_HANDLE_VALUE);
    const int output = ::_open_osfhandle(reinterpret_cast<std::intptr_t>(file), _O_BINARY);
    REQUIRE(output >= 0);
    first_ = launch(words, nothing, output, {.errors_too = true}, job_);
}
Family::~Family() {
    ::TerminateJobObject(job_, 0xDEAD);
    if (first_ != -1) wait();
    ::CloseHandle(job_);
}
int Family::wait() { return wait_for(std::exchange(first_, -1)); }
void Family::ask_to_end() { test::ask_to_end(first_); }  // which passes it on
void Family::kill_newest() {
    // The job says who is in it. A number may have gone to another program since, so what is opened by it has to be in the job too.
    alignas(JOBOBJECT_BASIC_PROCESS_ID_LIST) std::array<BYTE, sizeof(JOBOBJECT_BASIC_PROCESS_ID_LIST) + 64 * sizeof(ULONG_PTR)> room{};
    REQUIRE(::QueryInformationJobObject(job_, JobObjectBasicProcessIdList, room.data(), static_cast<DWORD>(room.size()), nullptr));
    const auto& list = *reinterpret_cast<const JOBOBJECT_BASIC_PROCESS_ID_LIST*>(room.data());
    const auto file_of = [](HANDLE process) {
        std::wstring path(32'768, L'\0');
        DWORD size = static_cast<DWORD>(path.size());
        path.resize(::QueryFullProcessImageNameW(process, 0, path.data(), &size) ? size : 0);
        return path;
    };
    // The same program as the first of them: not a compiler or a console of the system that is there as well.
    const HANDLE first = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(first_));
    REQUIRE(first);
    const std::wstring program = file_of(first);
    ::CloseHandle(first);
    HANDLE newest = nullptr;
    ULONGLONG born = 0;
    for (DWORD i = 0; i < list.NumberOfProcessIdsInList; ++i) {
        const HANDLE one = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE, FALSE, static_cast<DWORD>(list.ProcessIdList[i]));
        BOOL ours = FALSE;
        FILETIME made{}, ended{}, kernel{}, user{};
        if (one && ::IsProcessInJob(one, job_, &ours) && ours && ::GetProcessTimes(one, &made, &ended, &kernel, &user) && file_of(one) == program)
            if (const ULONGLONG at = (ULONGLONG{made.dwHighDateTime} << 32) | made.dwLowDateTime; at > born) {
                born = at;
                if (newest) ::CloseHandle(newest);
                newest = one;
                continue;
            }
        if (one) ::CloseHandle(one);
    }
    REQUIRE(newest);
    MESSAGE("ends process " << ::GetProcessId(newest) << ", " << fs::path(program).string() << ", which this test has started");
    CHECK(::TerminateProcess(newest, 0xDEAD));
    ::CloseHandle(newest);
}

}  // namespace test
