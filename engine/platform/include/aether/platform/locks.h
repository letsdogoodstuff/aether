#pragma once

// Locks between processes of one machine. They end with the process that holds them, however it ends. A lock is a small number that
// unlock() gives back; -1 is none.

#include <filesystem>
#include <string>

namespace aether::platform {

struct LockAttempt {
    int lock = -1;
    bool held = false;  // somebody else has it; without it and without a lock, the file cannot be opened
};

// Locks the file, made for this user alone if it is not there. A link in its place is not followed.
LockAttempt lock_file(const std::filesystem::path& file);

// Locks a directory itself, so that every path that leads to it meets the same lock, and nothing is written into it.
LockAttempt lock_directory(const std::filesystem::path& directory);
bool directory_locked(const std::filesystem::path& directory);
// A name for the directory itself, the same whichever path leads to it; empty if it cannot be opened.
std::string directory_identity(const std::filesystem::path& directory);

void unlock(int lock) noexcept;

}  // namespace aether::platform
