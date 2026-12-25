#include "aether/platform/files.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdlib>
#include <format>
#include <system_error>

namespace aether::platform {
namespace {

namespace fs = std::filesystem;

std::unexpected<Errors> io_error(std::string_view what, const fs::path& path, int code) {
    const ErrorCode kind = code == ENOENT                   ? ErrorCode::not_found
                           : code == EACCES || code == EPERM ? ErrorCode::permission_denied
                           : code == ENAMETOOLONG            ? ErrorCode::invalid_value
                                                             : ErrorCode::internal;
    return fail(kind, std::format("{}: {}", what, std::system_category().message(code)), path.string());
}

class Fd {
public:
    explicit Fd(int fd) : fd_(fd) {}
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    ~Fd() { close(); }
    int get() const { return fd_; }
    int close() {
        const int result = fd_ >= 0 ? ::close(fd_) : 0;
        fd_ = -1;
        return result;
    }

private:
    int fd_;
};

bool has_nul(const fs::path& path) { return path.native().find('\0') != fs::path::string_type::npos; }

template <class String>
Result<String> read_whole(const fs::path& path, std::size_t max_bytes, Links links) {
    if (has_nul(path)) return fail(ErrorCode::invalid_value, "path contains a NUL byte");
    // O_NONBLOCK so opening a FIFO cannot hang.
    const Fd fd(::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | (links == Links::refuse ? O_NOFOLLOW : 0)));
    if (fd.get() < 0 && errno == ELOOP && links == Links::refuse) return fail(ErrorCode::permission_denied, "it is a link", path.string());
    if (fd.get() < 0) return io_error("cannot open", path, errno);
    struct stat info {};
    if (::fstat(fd.get(), &info) != 0) return io_error("cannot stat", path, errno);
    if (!S_ISREG(info.st_mode)) return fail(ErrorCode::invalid_value, "not a regular file", path.string());
    String out;
    // Sized once: a buffer that grows leaves each smaller one behind.
    if (info.st_size > 0) out.reserve(std::min(static_cast<std::size_t>(info.st_size), max_bytes));
    std::array<char, 1 << 16> buffer;
    for (;;) {
        const ssize_t n = ::read(fd.get(), buffer.data(), buffer.size());
        if (n < 0) {
            if (errno == EINTR) continue;
            return io_error("cannot read", path, errno);
        }
        if (n == 0) return out;
        if (static_cast<std::size_t>(n) > max_bytes - out.size()) {
            return fail(ErrorCode::limit_exceeded, std::format("file is larger than {} bytes", max_bytes),
                        path.string());
        }
        out.append(buffer.data(), static_cast<std::size_t>(n));
    }
}

}  // namespace

Result<void> create_private_file(const fs::path& path, std::string_view data) {
    if (has_nul(path)) return fail(ErrorCode::invalid_value, "path contains a NUL byte");
    std::string temp = (path.parent_path() / ".aether-XXXXXX").string();
    Fd fd(::mkstemp(temp.data()));  // mode 0600
    if (fd.get() < 0) return io_error("cannot create a file", path, errno);
    const auto abandon = [&](std::string_view what, int code) {
        ::unlink(temp.c_str());
        return io_error(what, path, code);
    };
    while (!data.empty()) {
        const ssize_t n = ::write(fd.get(), data.data(), data.size());
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return abandon("cannot write", errno);
        data.remove_prefix(static_cast<std::size_t>(n));
    }
    if (::fsync(fd.get()) != 0 || fd.close() != 0) return abandon("cannot sync", errno);
    // Not rename, which would replace one that another process made meanwhile.
    if (::link(temp.c_str(), path.c_str()) != 0) {
        if (errno != EEXIST) return abandon("cannot create", errno);
        ::unlink(temp.c_str());
        return fail(ErrorCode::conflict, "there is such a file already", path.string());
    }
    ::unlink(temp.c_str());
    return {};
}

std::chrono::system_clock::time_point system_time(fs::file_time_type time) {
    return std::chrono::time_point_cast<std::chrono::system_clock::duration>(std::chrono::file_clock::to_sys(time));
}

Result<std::string> read_file(const fs::path& path, std::size_t max_bytes, Links links) {
    return read_whole<std::string>(path, max_bytes, links);
}
Result<LargeString> read_large_file(const fs::path& path, std::size_t max_bytes, Links links) {
    return read_whole<LargeString>(path, max_bytes, links);
}

Result<void> write_file_atomic(const fs::path& path, std::string_view data, Links follow) {
    if (has_nul(path)) return fail(ErrorCode::invalid_value, "path contains a NUL byte");
    // Follow links by hand so that the file they name is replaced, not the link.
    fs::path target = path;
    for (int links = 0; follow == Links::follow; ++links) {
        std::error_code ec;
        if (fs::symlink_status(target, ec).type() != fs::file_type::symlink) break;
        if (links == 40) return fail(ErrorCode::invalid_value, "too many symbolic links", path.string());
        const fs::path next = fs::read_symlink(target, ec);
        if (ec) return io_error("cannot read link", target, ec.value());
        target = next.is_absolute() ? next : target.parent_path() / next;
    }
    mode_t mode = 0644;
    struct stat existing {};
    if ((follow == Links::follow ? ::stat : ::lstat)(target.c_str(), &existing) == 0) {
        if (follow == Links::refuse && S_ISLNK(existing.st_mode)) {
            // The rename below puts the new file where the link was.
        } else if (!S_ISREG(existing.st_mode)) return fail(ErrorCode::invalid_value, "not a regular file", path.string());
        if (S_ISREG(existing.st_mode)) mode = existing.st_mode & 07777;
    } else if (errno != ENOENT) {
        return io_error("cannot stat", path, errno);
    }
    // A short name of its own, so that a target near the name length limit still works.
    const fs::path directory = target.has_parent_path() ? target.parent_path() : fs::path(".");
    std::string temp = (directory / ".aether-XXXXXX").string();
    Fd fd(::mkstemp(temp.data()));
    if (fd.get() < 0) return io_error("cannot create a temporary file", path, errno);
    const auto abandon = [&](std::string_view what) {
        const int code = errno;
        ::unlink(temp.c_str());
        return io_error(what, path, code);
    };
    while (!data.empty()) {
        // macOS refuses a single write of 2 GiB or more.
        const ssize_t n = ::write(fd.get(), data.data(), std::min(data.size(), std::size_t{1} << 30));
        if (n < 0) {
            if (errno == EINTR) continue;
            return abandon("cannot write");
        }
        data.remove_prefix(static_cast<std::size_t>(n));
    }
    if (::fchmod(fd.get(), mode) != 0) return abandon("cannot set permissions");
    if (::fsync(fd.get()) != 0) return abandon("cannot sync");
    if (fd.close() != 0) return abandon("cannot close");
    if (::rename(temp.c_str(), target.c_str()) != 0) return abandon("cannot replace");
    return {};
}

}  // namespace aether::platform
