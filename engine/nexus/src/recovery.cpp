#include "recovery.h"

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <format>

#include "aether/core/json.h"
#include "aether/platform/files.h"
#include "aether/scene/serialize.h"

// The file is one line of JSON describing it, then a scene document. The line carries the length
// and checksum of the document, so that truncation and damage are detected.

namespace aether::nexus {
namespace {

namespace fs = std::filesystem;
constexpr std::size_t kMaxHeader = 8192;

std::uint64_t checksum(std::string_view text) {  // FNV-1a: against accidents, not attackers
    std::uint64_t hash = 0xcbf29ce484222325ull;
    for (const char c : text) hash = (hash ^ static_cast<unsigned char>(c)) * 0x100000001b3ull;
    return hash;
}

std::int64_t to_ms(std::chrono::system_clock::time_point time) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(time.time_since_epoch()).count();
}

}  // namespace

Result<std::unique_ptr<RecoveryStore>> RecoveryStore::open(const fs::path& project) {
    auto directory = platform::resolve_within(project, ".aether");
    if (!directory) return fail(std::move(directory.error()));
    std::error_code error;
    fs::create_directories(*directory, error);
    if (error) return fail(ErrorCode::permission_denied, "cannot create " + directory->string() + ": " + error.message());

    std::unique_ptr<RecoveryStore> store(new RecoveryStore);
    store->directory_ = *directory;
    const fs::path lock = *directory / "lock";
    store->lock_ = ::open(lock.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    // Without a lock file (a read-only directory) nothing can be written, but a file can be read.
    if (store->lock_ >= 0 && ::flock(store->lock_, LOCK_EX | LOCK_NB) != 0) {
        return fail(ErrorCode::conflict, "another engine has this project open; this one keeps no recovery file");
    }

    const fs::path marker = *directory / "running";
    store->interrupted_ = fs::exists(marker, error) || store->has_file();
    if (auto written = platform::write_file_atomic(marker, "an engine is running, or was killed\n"); !written) {
        store->error_ = written.error().front().message;
    } else {
        (void)platform::write_file_atomic(*directory / ".gitignore", "*\n");
    }
    // Left behind by an engine killed in the middle of a write.
    for (fs::directory_iterator it(*directory, error), end; !error && it != end; it.increment(error)) {
        std::error_code ignored;
        if (it->path().filename().string().starts_with(".aether-")) fs::remove(it->path(), ignored);
    }
    store->thread_ = std::thread([self = store.get()] { self->serve(); });
    return store;
}

RecoveryStore::~RecoveryStore() {
    {
        const std::lock_guard guard(mutex_);
        stopping_ = true;
    }
    changed_.notify_all();
    if (thread_.joinable()) thread_.join();
    if (lock_ >= 0) ::close(lock_);
}

bool RecoveryStore::has_file() const {
    std::error_code error;
    return fs::exists(file(), error);
}

Result<RecoveredScene> RecoveryStore::load() const {
    auto text = platform::read_file(file(), scene::kSceneLimits.max_bytes + kMaxHeader);
    if (!text) return fail(std::move(text.error()));
    const std::string_view all = *text;
    const std::size_t end = all.substr(0, kMaxHeader).find('\n');
    if (end == std::string_view::npos) return fail(ErrorCode::invalid_value, "the recovery file has no header");
    const auto header = parse_json(all.substr(0, end));
    const std::string_view body = all.substr(end + 1);
    const auto number = [&](const char* key) -> std::optional<std::uint64_t> {
        const Json* v = header ? header->find(key) : nullptr;
        return v ? v->as_uint() : std::nullopt;
    };
    const Json* path = header ? header->find("scene_path") : nullptr;
    if (number("recovery") != std::uint64_t{1} || !number("bytes") || !number("saved_at_ms") || !path ||
        !path->as_string()) {
        return fail(ErrorCode::invalid_value, "the recovery file has a bad header");
    }
    if (*number("bytes") != body.size()) {
        return fail(ErrorCode::invalid_value, std::format("the recovery file is truncated or damaged: {} bytes of {}",
                                                          body.size(), *number("bytes")));
    }
    const Json* sum = header->find("checksum");
    if (!sum || !sum->as_string() || *sum->as_string() != std::format("{:016x}", checksum(body))) {
        return fail(ErrorCode::invalid_value, "the recovery file is damaged: its checksum does not match");
    }
    auto world = scene::load_scene(body);
    if (!world) return fail(std::move(world.error()));
    return RecoveredScene{.world = std::move(*world), .scene_path = *path->as_string(),
                          .saved_at = std::chrono::system_clock::time_point(std::chrono::milliseconds(
                              static_cast<std::int64_t>(*number("saved_at_ms"))))};
}

Result<fs::path> RecoveryStore::set_aside() {
    const std::int64_t now = to_ms(std::chrono::system_clock::now());
    std::error_code error;
    for (std::int64_t n = now;; ++n) {
        const fs::path to = directory_ / std::format("recovery.unreadable-{}.scene", n);
        if (fs::exists(to, error)) continue;
        fs::rename(file(), to, error);
        if (!error) return to;
        blocked_ = true;
        return fail(ErrorCode::permission_denied, "cannot move the unreadable recovery file: " + error.message());
    }
}

std::vector<fs::path> RecoveryStore::set_aside_files() const {
    std::vector<fs::path> out;
    std::error_code error;
    for (fs::directory_iterator it(directory_, error), end; !error && it != end; it.increment(error)) {
        if (it->path().filename().string().starts_with("recovery.unreadable-")) out.push_back(it->path());
    }
    std::ranges::sort(out);
    return out;
}

void RecoveryStore::remove_set_aside_files() {
    for (const fs::path& path : set_aside_files()) {
        std::error_code ignored;
        fs::remove(path, ignored);
    }
}

bool RecoveryStore::idle() const {
    const std::lock_guard guard(mutex_);
    return !busy_ && !pending_;
}

void RecoveryStore::write(RecoveryImage image) {
    {
        const std::lock_guard guard(mutex_);
        pending_ = std::move(image);
        remove_after_ = false;
    }
    changed_.notify_all();
}

void RecoveryStore::remove() {
    const std::lock_guard guard(mutex_);
    pending_.reset();
    if (blocked_) return;
    remove_after_ = busy_;
    std::error_code ignored;
    fs::remove(file(), ignored);
}

void RecoveryStore::wait() {
    std::unique_lock guard(mutex_);
    changed_.wait(guard, [&] { return !busy_ && !pending_; });
}

void RecoveryStore::close_cleanly() {
    std::error_code ignored;
    fs::remove(directory_ / "running", ignored);
}

std::optional<RecoveryWrite> RecoveryStore::last_write() const {
    const std::lock_guard guard(mutex_);
    return last_;
}

std::uint64_t RecoveryStore::failures() const {
    const std::lock_guard guard(mutex_);
    return failures_;
}

std::string RecoveryStore::error() const {
    const std::lock_guard guard(mutex_);
    return error_;
}

Result<void> RecoveryStore::write_now(const RecoveryImage& image) {
    if (blocked_) return fail(ErrorCode::permission_denied, "an unreadable recovery file is in the way");
    std::string body = std::format(R"({{"format":"aether.scene","version":{},"next_id":"{}","entities":[)",
                                   scene::kSceneFormatVersion, to_string(EntityId{image.next_id}));
    const char* separator = "\n";
    for (const auto& record : image.snapshot.records()) {
        body += separator;
        body += write_json(scene::record_to_json(*record));
        separator = ",\n";
        if (body.size() > scene::kSceneLimits.max_bytes) {
            return fail(ErrorCode::limit_exceeded, "the scene is too large for a recovery file");
        }
    }
    body += "\n]}\n";
    const Json header(Json::Object{{"recovery", 1},
                                   {"saved_at_ms", to_ms(image.time)},
                                   {"revision", image.revision},
                                   {"scene_path", image.scene_path},
                                   {"entities", image.snapshot.size()},
                                   {"bytes", body.size()},
                                   {"checksum", std::format("{:016x}", checksum(body))}});
    std::string data = write_json(header);
    data += '\n';
    data += body;
    return platform::write_file_atomic(file(), data);
}

void RecoveryStore::serve() {
    std::unique_lock guard(mutex_);
    for (;;) {
        changed_.wait(guard, [&] { return pending_ || stopping_; });
        if (!pending_) return;  // stopping
        RecoveryImage image = std::move(*pending_);
        pending_.reset();
        busy_ = true;
        guard.unlock();
        const auto started = std::chrono::steady_clock::now();
        const Result<void> written = write_now(image);
        const std::chrono::duration<double, std::milli> took = std::chrono::steady_clock::now() - started;
        const RecoveryWrite done{.revision = image.revision, .entities = image.snapshot.size(), .time = image.time,
                                 .write_ms = took.count()};
        image = {};  // release the snapshot without the lock
        guard.lock();
        busy_ = false;
        if (written) {
            last_ = done;
            error_.clear();
        } else {
            ++failures_;
            error_ = written.error().front().message;
        }
        if (remove_after_) {
            std::error_code ignored;
            fs::remove(file(), ignored);
            remove_after_ = false;
        }
        changed_.notify_all();
    }
}

}  // namespace aether::nexus
