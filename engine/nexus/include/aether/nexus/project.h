#pragma once

// One engine holds a project. The claim is a lock on the project directory itself, so it is the same
// whichever path or socket leads there, needs no file in the project, and ends with the process.

#include <filesystem>
#include <optional>
#include <string>

#include "aether/core/error.h"

namespace aether::nexus {

struct ProjectHolder {
    long pid = 0;
    std::string socket;  // empty: it serves none
};

class ProjectClaim {
public:
    // Fails with ErrorCode::conflict, naming the holder, if another engine has the project.
    static Result<ProjectClaim> take(const std::filesystem::path& project, const std::filesystem::path& socket);
    ProjectClaim(ProjectClaim&& other) noexcept;
    ProjectClaim& operator=(ProjectClaim&& other) noexcept;
    ProjectClaim(const ProjectClaim&) = delete;
    ProjectClaim& operator=(const ProjectClaim&) = delete;
    ~ProjectClaim();

private:
    explicit ProjectClaim(int fd) : fd_(fd) {}
    int fd_ = -1;
};

// Who holds the project now, if anyone says.
std::optional<ProjectHolder> project_holder(const std::filesystem::path& project);

}  // namespace aether::nexus
