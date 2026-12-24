#include "aether/platform/locks.h"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdint>
#include <format>

namespace aether::platform {
namespace {

LockAttempt locked(int fd) {
    if (fd < 0) return {};
    if (::flock(fd, LOCK_EX | LOCK_NB) == 0) return {.lock = fd};
    ::close(fd);
    return {.held = true};
}

int open_directory(const std::filesystem::path& directory) { return ::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC); }

}  // namespace

LockAttempt lock_file(const std::filesystem::path& file) {
    return locked(::open(file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600));
}

LockAttempt lock_directory(const std::filesystem::path& directory) { return locked(open_directory(directory)); }

bool directory_locked(const std::filesystem::path& directory) {
    const int fd = open_directory(directory);
    if (fd < 0) return false;
    const bool held = ::flock(fd, LOCK_SH | LOCK_NB) != 0;
    ::close(fd);
    return held;
}

std::string directory_identity(const std::filesystem::path& directory) {
    struct stat info {};
    if (::stat(directory.c_str(), &info) != 0) return {};
    return std::format("{:x}-{:x}", static_cast<std::uint64_t>(info.st_dev), static_cast<std::uint64_t>(info.st_ino));
}

void unlock(int lock) noexcept {
    if (lock >= 0) ::close(lock);
}

}  // namespace aether::platform
