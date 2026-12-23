#pragma once

// The recovery file: the authored scene while it has unsaved changes, in <project>/.aether/.
//
// Everything that serialises or writes scene data runs on the store's own thread, from an immutable
// Snapshot. One engine per project holds the store (a lock file).

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "aether/core/error.h"
#include "aether/scene/world.h"

namespace aether::nexus {

struct RecoveryImage {
    scene::Snapshot snapshot;
    std::uint64_t next_id = 0;
    std::uint64_t revision = 0;
    std::string scene_path;
    std::chrono::system_clock::time_point time;
};

struct RecoveredScene {
    scene::World world;
    std::string scene_path;
    std::chrono::system_clock::time_point saved_at;
};

struct RecoveryWrite {
    std::uint64_t revision = 0;
    std::size_t entities = 0;
    std::chrono::system_clock::time_point time;
    double write_ms = 0;  // serialise, write and sync, off the world thread
};

class RecoveryStore {
public:
    // Fails if the directory cannot be made or another engine holds it.
    static Result<std::unique_ptr<RecoveryStore>> open(const std::filesystem::path& project);
    ~RecoveryStore();  // finishes a write in progress
    RecoveryStore(const RecoveryStore&) = delete;
    RecoveryStore& operator=(const RecoveryStore&) = delete;

    // True if the last engine here did not exit cleanly, or left a recovery file.
    bool interrupted() const { return interrupted_; }
    bool has_file() const;
    // The file's scene, or why it cannot be read. Only if has_file().
    Result<RecoveredScene> load() const;
    // Renames an unreadable file out of the way, so that it survives later writes. Returns its new
    // path; on failure nothing is ever written here again.
    Result<std::filesystem::path> set_aside();
    std::vector<std::filesystem::path> set_aside_files() const;
    void remove_set_aside_files();

    bool idle() const;
    // Replaces the file, atomically, in the background. Only when idle().
    void write(RecoveryImage image);
    // Deletes the file now, and again after a write in progress.
    void remove();
    void wait();
    void close_cleanly();  // after wait(): no engine was interrupted

    std::optional<RecoveryWrite> last_write() const;
    std::uint64_t failures() const;
    std::string error() const;  // of the latest write; empty if it succeeded
    std::filesystem::path file() const { return directory_ / "recovery.scene"; }

private:
    RecoveryStore() = default;
    void serve();
    Result<void> write_now(const RecoveryImage& image);

    std::filesystem::path directory_;
    int lock_ = -1;
    bool interrupted_ = false;
    bool blocked_ = false;  // an unreadable file could not be moved

    mutable std::mutex mutex_;
    std::condition_variable changed_;
    std::optional<RecoveryImage> pending_;
    bool busy_ = false;
    bool remove_after_ = false;
    bool stopping_ = false;
    std::optional<RecoveryWrite> last_;
    std::uint64_t failures_ = 0;
    std::string error_;
    std::thread thread_;
};

}  // namespace aether::nexus
