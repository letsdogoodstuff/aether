#pragma once

// The Windows headers, for the files of this folder only.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <windows.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace aether::platform {

// Handles have 32 significant bits, also in 64-bit programs, so they fit the small numbers of our headers:
// https://learn.microsoft.com/en-us/windows/win32/winprog64/interprocess-communication
inline int number_of(HANDLE handle) { return handle == INVALID_HANDLE_VALUE || !handle ? -1 : static_cast<int>(reinterpret_cast<std::intptr_t>(handle)); }
inline HANDLE handle_of(int handle) { return reinterpret_cast<HANDLE>(static_cast<std::intptr_t>(handle)); }

// The system counts time in units of 100 ns since 1601, as the library does for files.
inline std::chrono::system_clock::time_point since_1601(std::int64_t ticks) {
    const std::chrono::duration<std::int64_t, std::ratio<1, 10'000'000>> since_1970(ticks - 116'444'736'000'000'000);
    return std::chrono::system_clock::time_point(std::chrono::duration_cast<std::chrono::system_clock::duration>(since_1970));
}

class Handle {
public:
    explicit Handle(HANDLE handle) : handle_(handle == INVALID_HANDLE_VALUE ? nullptr : handle) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { close(); }
    HANDLE get() const { return handle_; }
    explicit operator bool() const { return handle_ != nullptr; }
    HANDLE release() {
        const HANDLE out = handle_;
        handle_ = nullptr;
        return out;
    }
    bool close() {
        const HANDLE handle = release();
        return !handle || ::CloseHandle(handle);
    }

private:
    HANDLE handle_;
};

// Long paths need this form unless the user has switched them on for the whole system.
std::filesystem::path long_path(const std::filesystem::path& path);
// The words as one line, which the new process takes apart into the same words.
std::wstring command_line(const std::vector<std::string>& words);
// Whether the process of that ID runs as our user.
bool runs_as_us(unsigned long process);

}  // namespace aether::platform
