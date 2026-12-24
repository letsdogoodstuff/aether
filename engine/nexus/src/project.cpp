#include "aether/nexus/project.h"

#include <chrono>
#include <format>
#include <thread>
#include <utility>

#include "aether/core/json.h"
#include "aether/nexus/protocol.h"
#include "aether/platform/files.h"
#include "aether/platform/locks.h"
#include "aether/platform/process.h"
#include "aether/platform/sockets.h"

namespace aether::nexus {
namespace {

// Where the holder says who it is: beside the sockets, named after the directory's identity.
std::filesystem::path note_path(const std::filesystem::path& project) {
    const std::string identity = platform::directory_identity(project);
    return identity.empty() ? std::filesystem::path() : platform::runtime_directory() / ("held-" + identity);
}

std::optional<ProjectHolder> read_note(const std::filesystem::path& path) {
    if (path.empty() || platform::is_link(path)) return std::nullopt;
    const auto text = platform::read_file(path, 2048);
    if (!text) return std::nullopt;
    const auto note = parse_json(*text);
    if (!note) return std::nullopt;
    const Json* pid = note->find("pid");
    const Json* socket = note->find("socket");
    if (!pid || !pid->as_uint() || !socket || !socket->as_string()) return std::nullopt;
    return ProjectHolder{.pid = static_cast<long>(*pid->as_uint()), .socket = *socket->as_string()};
}

}  // namespace

Result<ProjectClaim> ProjectClaim::take(const std::filesystem::path& project, const std::filesystem::path& socket) {
    platform::LockAttempt attempt = platform::lock_directory(project);
    // A few tries: somebody asking who holds it holds it for an instant.
    for (int tries = 0; attempt.held && tries < 20; ++tries) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        attempt = platform::lock_directory(project);
    }
    if (attempt.held) {
        std::string who;
        if (const auto holder = read_note(note_path(project))) {
            who = std::format(" (pid {}{})", holder->pid,
                              holder->socket.empty() ? std::string() : ", socket " + holder->socket);
        }
        return fail(ErrorCode::conflict, "another engine has this project open" + who +
                                             "; connect to that one, or stop it first: " + project.string());
    }
    if (attempt.lock == -1) return fail(ErrorCode::permission_denied, "cannot open the project directory " + project.string());
    ProjectClaim claim(attempt.lock);
    const std::filesystem::path note = note_path(project);
    if (!note.empty() && prepare_socket_directory(note).has_value() && !platform::is_link(note)) {
        // Advice for messages only: the lock is what counts.
        (void)platform::write_file_atomic(note, write_json(Json(Json::Object{{"pid", static_cast<std::uint64_t>(platform::process_id())},
                                                                            {"socket", socket.string()}})));
    }
    return claim;
}

ProjectClaim::ProjectClaim(ProjectClaim&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}

ProjectClaim& ProjectClaim::operator=(ProjectClaim&& other) noexcept {
    if (this != &other) {
        platform::unlock(fd_);
        fd_ = std::exchange(other.fd_, -1);
    }
    return *this;
}

ProjectClaim::~ProjectClaim() {
    platform::unlock(fd_);
}

std::optional<ProjectHolder> project_holder(const std::filesystem::path& project) {
    if (!platform::directory_locked(project)) return std::nullopt;
    return read_note(note_path(project));
}

}  // namespace aether::nexus
