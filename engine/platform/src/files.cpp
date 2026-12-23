#include "aether/platform/files.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdlib>
#include <deque>
#include <format>
#include <system_error>

namespace aether::platform {
namespace {

namespace fs = std::filesystem;

std::unexpected<Errors> io_error(std::string_view what, const fs::path& path, int code) {
    const ErrorCode kind = code == ENOENT                   ? ErrorCode::not_found
                           : code == EACCES || code == EPERM ? ErrorCode::permission_denied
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
Result<String> read_whole(const fs::path& path, std::size_t max_bytes) {
    if (has_nul(path)) return fail(ErrorCode::invalid_value, "path contains a NUL byte");
    // O_NONBLOCK so opening a FIFO cannot hang.
    const Fd fd(::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK));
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

Result<std::string> read_file(const fs::path& path, std::size_t max_bytes) {
    return read_whole<std::string>(path, max_bytes);
}
Result<LargeString> read_large_file(const fs::path& path, std::size_t max_bytes) {
    return read_whole<LargeString>(path, max_bytes);
}

Result<void> write_file_atomic(const fs::path& path, std::string_view data) {
    if (has_nul(path)) return fail(ErrorCode::invalid_value, "path contains a NUL byte");
    // Follow links by hand so that the file they name is replaced, not the link.
    fs::path target = path;
    for (int links = 0;; ++links) {
        std::error_code ec;
        if (fs::symlink_status(target, ec).type() != fs::file_type::symlink) break;
        if (links == 40) return fail(ErrorCode::invalid_value, "too many symbolic links", path.string());
        const fs::path next = fs::read_symlink(target, ec);
        if (ec) return io_error("cannot read link", target, ec.value());
        target = next.is_absolute() ? next : target.parent_path() / next;
    }
    mode_t mode = 0644;
    struct stat existing {};
    if (::stat(target.c_str(), &existing) == 0) {
        if (!S_ISREG(existing.st_mode)) return fail(ErrorCode::invalid_value, "not a regular file", path.string());
        mode = existing.st_mode & 07777;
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

Result<fs::path> resolve_within(const fs::path& root, const fs::path& path) {
    if (has_nul(path) || has_nul(root)) return fail(ErrorCode::invalid_value, "path contains a NUL byte");
    std::error_code ec;
    const fs::path base = fs::canonical(root, ec);
    if (ec) return fail(ErrorCode::not_found, "root does not exist: " + ec.message(), root.string());

    fs::path current = path.is_absolute() ? path.root_path() : base;
    const fs::path relative = path.relative_path();
    std::deque<fs::path> pending(relative.begin(), relative.end());
    int links = 0;
    while (!pending.empty()) {
        const fs::path part = std::move(pending.front());
        pending.pop_front();
        if (part.empty() || part == ".") continue;
        if (part == "..") {
            current = current.parent_path();
            continue;
        }
        const fs::path next = current / part;
        const fs::file_status status = fs::symlink_status(next, ec);
        if (ec && status.type() != fs::file_type::not_found) {
            return fail(ErrorCode::permission_denied, "cannot inspect path: " + ec.message(), next.string());
        }
        if (status.type() != fs::file_type::symlink) {
            current = next;
            continue;
        }
        if (++links > 40) return fail(ErrorCode::invalid_value, "too many symbolic links", path.string());
        const fs::path target = fs::read_symlink(next, ec);
        if (ec) return fail(ErrorCode::permission_denied, "cannot read link: " + ec.message(), next.string());
        if (target.is_absolute()) current = target.root_path();
        const fs::path rest = target.relative_path();
        pending.insert(pending.begin(), rest.begin(), rest.end());
    }
    const auto [end, unused] = std::mismatch(base.begin(), base.end(), current.begin(), current.end());
    if (end != base.end()) {
        return fail(ErrorCode::permission_denied, "path is outside the allowed directory", path.string());
    }
    return current;
}

}  // namespace aether::platform
