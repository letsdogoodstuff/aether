#include <unistd.h>

#include <filesystem>

#include "aether/platform/files.h"
#include "support.h"

using namespace aether;
using namespace aether::platform;
using test::errors;
using test::ok;
namespace fs = std::filesystem;

namespace {
struct TempDir {
    fs::path path;
    TempDir() {
        std::string pattern = (fs::temp_directory_path() / "aether-test-XXXXXX").string();
        REQUIRE(::mkdtemp(pattern.data()) != nullptr);
        path = fs::canonical(pattern);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};
}  // namespace

TEST_CASE("atomic write and read back") {
    const TempDir dir;
    const fs::path file = dir.path / "scene.json";
    ok(write_file_atomic(file, "one"));
    ok(write_file_atomic(file, std::string("two\0three", 9)));
    CHECK(ok(read_file(file)) == std::string("two\0three", 9));
    CHECK(std::distance(fs::directory_iterator(dir.path), fs::directory_iterator()) == 1);  // no leftovers
    CHECK(errors(read_file(file, 3)).front().code == ErrorCode::limit_exceeded);
    CHECK(errors(read_file(dir.path / "absent")).front().code == ErrorCode::not_found);
    CHECK(errors(read_file(dir.path)).front().code == ErrorCode::invalid_value);
    CHECK_FALSE(write_file_atomic(dir.path / "no" / "such" / "file", "x"));
    CHECK_FALSE(read_file(fs::path(std::string("a\0b", 3))));
}

TEST_CASE("resolve_within stays inside the root through dots and symlinks") {
    const TempDir dir;
    const TempDir outside;
    const fs::path root = dir.path / "project";
    fs::create_directories(root / "assets");
    fs::create_directory_symlink(outside.path, root / "escape");
    fs::create_symlink(outside.path / "not-yet", root / "dangling");
    fs::create_directory_symlink("assets", root / "alias");
    fs::create_symlink("loop", root / "loop");

    CHECK(ok(resolve_within(root, "assets/a.glb")) == root / "assets/a.glb");
    CHECK(ok(resolve_within(root, "alias/new/file")) == root / "assets/new/file");
    CHECK(ok(resolve_within(root, root / "assets")) == root / "assets");
    CHECK(ok(resolve_within(root, "")) == root);
    for (const char* bad : {"..", "assets/../..", "../project-sibling", "escape/x", "dangling", "/etc/passwd",
                            "alias/../../x"}) {
        CAPTURE(bad);
        CHECK(errors(resolve_within(root, bad)).front().code == ErrorCode::permission_denied);
    }
    CHECK(errors(resolve_within(root, "loop")).front().code == ErrorCode::invalid_value);
    CHECK_FALSE(resolve_within(dir.path / "absent", "x"));
}
