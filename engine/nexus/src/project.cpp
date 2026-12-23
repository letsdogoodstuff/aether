#include "aether/nexus/project.h"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <format>
#include <thread>
#include <utility>

#include "aether/core/json.h"
#include "aether/nexus/protocol.h"

namespace aether::nexus {
namespace {

// Where the holder says who it is: beside the sockets, named after the directory's identity.
std::filesystem::path note_path(int directory) {
    struct stat info {};
    if (::fstat(directory, &info) != 0) return {};
    return std::format("/tmp/aether-{}/held-{:x}-{:x}", ::getuid(), static_cast<std::uint64_t>(info.st_dev),
                       static_cast<std::uint64_t>(info.st_ino));
}

int open_directory(const std::filesystem::path& project) {
    return ::open(project.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
}

std::optional<ProjectHolder> read_note(const std::filesystem::path& path) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return std::nullopt;
    char buffer[2048];
    const ssize_t n = ::read(fd, buffer, sizeof(buffer));
    ::close(fd);
    if (n <= 0) return std::nullopt;
    const auto note = parse_json(std::string_view(buffer, static_cast<std::size_t>(n)));
    if (!note) return std::nullopt;
    const Json* pid = note->find("pid");
    const Json* socket = note->find("socket");
    if (!pid || !pid->as_uint() || !socket || !socket->as_string()) return std::nullopt;
    return ProjectHolder{.pid = static_cast<long>(*pid->as_uint()), .socket = *socket->as_string()};
}

}  // namespace

Result<ProjectClaim> ProjectClaim::take(const std::filesystem::path& project, const std::filesystem::path& socket) {
    const int fd = open_directory(project);
    if (fd < 0) return fail(ErrorCode::permission_denied, "cannot open the project directory " + project.string());
    ProjectClaim claim(fd);
    // A few tries: somebody asking who holds it holds it for an instant.
    for (int attempt = 0; ::flock(fd, LOCK_EX | LOCK_NB) != 0; ++attempt) {
        if (attempt < 20) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }
        std::string who;
        if (const auto holder = read_note(note_path(fd))) {
            who = std::format(" (pid {}{})", holder->pid,
                              holder->socket.empty() ? std::string() : ", socket " + holder->socket);
        }
        return fail(ErrorCode::conflict, "another engine has this project open" + who +
                                             "; connect to that one, or stop it first: " + project.string());
    }
    const std::filesystem::path note = note_path(fd);
    if (!note.empty() && prepare_socket_directory(note).has_value()) {
        const std::string text = write_json(Json(Json::Object{{"pid", static_cast<std::uint64_t>(::getpid())},
                                                              {"socket", socket.string()}}));
        const int out = ::open(note.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (out >= 0) {
            // Advice for messages only: the lock is what counts.
            (void)!::write(out, text.data(), text.size());
            ::close(out);
        }
    }
    return claim;
}

ProjectClaim::ProjectClaim(ProjectClaim&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}

ProjectClaim& ProjectClaim::operator=(ProjectClaim&& other) noexcept {
    if (this != &other) {
        if (fd_ >= 0) ::close(fd_);
        fd_ = std::exchange(other.fd_, -1);
    }
    return *this;
}

ProjectClaim::~ProjectClaim() {
    if (fd_ >= 0) ::close(fd_);
}

std::optional<ProjectHolder> project_holder(const std::filesystem::path& project) {
    const int fd = open_directory(project);
    if (fd < 0) return std::nullopt;
    std::optional<ProjectHolder> out;
    if (::flock(fd, LOCK_SH | LOCK_NB) != 0) out = read_note(note_path(fd));
    ::close(fd);
    return out;
}

}  // namespace aether::nexus
