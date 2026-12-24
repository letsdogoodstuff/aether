#include "aether/platform/locks.h"

#include <format>

#include "win.h"

namespace aether::platform {
namespace {

constexpr DWORD kShareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

// No file can be locked by its directory here, so the lock is a named object that says which directory is meant. It exists as long as
// somebody holds it open, and the system closes it with the process.
std::wstring object_name(const std::filesystem::path& directory) {
    const std::string identity = directory_identity(directory);
    return identity.empty() ? std::wstring() : L"Global\\aether-directory-" + std::wstring(identity.begin(), identity.end());
}

}  // namespace

LockAttempt lock_file(const std::filesystem::path& file) {
    Handle handle(::CreateFileW(long_path(file).c_str(), GENERIC_READ | GENERIC_WRITE, kShareAll, nullptr, OPEN_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    if (!handle || !::GetFileInformationByHandle(handle.get(), &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) return {};
    // Locks are binding here, so it is one byte that no file reaches.
    OVERLAPPED where{};
    where.OffsetHigh = 0x40000000;
    if (!::LockFileEx(handle.get(), LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &where)) return {.held = ::GetLastError() == ERROR_LOCK_VIOLATION};
    return {.lock = number_of(handle.release())};
}

LockAttempt lock_directory(const std::filesystem::path& directory) {
    const std::wstring name = object_name(directory);
    if (name.empty()) return {};
    Handle handle(::CreateMutexExW(nullptr, name.c_str(), 0, SYNCHRONIZE));
    const DWORD code = ::GetLastError();
    // Refused: another user's engine has it.
    if (!handle) return {.held = code == ERROR_ACCESS_DENIED};
    if (code == ERROR_ALREADY_EXISTS) return {.held = true};
    return {.lock = number_of(handle.release())};
}

bool directory_locked(const std::filesystem::path& directory) {
    const std::wstring name = object_name(directory);
    if (name.empty()) return false;
    const Handle handle(::OpenMutexW(SYNCHRONIZE, FALSE, name.c_str()));
    return handle || ::GetLastError() == ERROR_ACCESS_DENIED;
}

std::string directory_identity(const std::filesystem::path& directory) {
    const Handle handle(::CreateFileW(long_path(directory).c_str(), FILE_READ_ATTRIBUTES, kShareAll, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    if (!handle || !::GetFileInformationByHandle(handle.get(), &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) return {};
    return std::format("{:x}-{:x}{:08x}", info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow);
}

void unlock(int lock) noexcept {
    if (lock != -1) ::CloseHandle(handle_of(lock));
}

}  // namespace aether::platform
