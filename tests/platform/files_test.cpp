#include <cstdlib>
#include <filesystem>
#include <optional>

#include "aether/platform/files.h"
#include "aether/platform/process.h"
#include "support.h"
#include "system.h"

using namespace aether;
using namespace aether::platform;
using test::errors;
using test::ok;
using test::TempDir;
namespace fs = std::filesystem;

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
    CHECK(errors(read_file(dir.path / std::string(300, 'n'))).front().code == ErrorCode::invalid_value);  // no system takes such a name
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

TEST_CASE("atomic write replaces the file rather than rewriting it") {
    const TempDir dir;
    ok(write_file_atomic(dir.path / "file", "old"));
    fs::create_hard_link(dir.path / "file", dir.path / "witness");
    ok(write_file_atomic(dir.path / "file", "new"));
    CHECK(ok(read_file(dir.path / "witness")) == "old");  // the old bytes were never touched
    CHECK(ok(read_file(dir.path / "file")) == "new");
}

namespace {
#ifdef _WIN32
constexpr fs::perms kMarked = fs::perms::owner_read | fs::perms::group_read | fs::perms::others_read;
#else
constexpr fs::perms kMarked = fs::perms::owner_read | fs::perms::owner_write;
#endif
}  // namespace

TEST_CASE("atomic write keeps the mode, follows links and takes long names") {
    const TempDir dir;
    const fs::path real = dir.path / "real";
    ok(write_file_atomic(real, "a"));
    // Windows has only one of these marks, that a file may not be written.
    fs::permissions(real, kMarked);
    fs::create_symlink("real", dir.path / "link");
    fs::create_symlink("link", dir.path / "chain");
    ok(write_file_atomic(dir.path / "chain", "b"));
    CHECK(fs::is_symlink(dir.path / "chain"));
    CHECK(fs::is_symlink(dir.path / "link"));
    CHECK(ok(read_file(real)) == "b");
    CHECK((fs::status(real).permissions() & kMarked) == kMarked);
    CHECK((fs::status(real).permissions() & fs::perms::others_write) == fs::perms::none);
    fs::permissions(real, fs::perms::owner_read | fs::perms::owner_write);  // Windows deletes no other file

    fs::create_symlink("later", dir.path / "dangling");
    ok(write_file_atomic(dir.path / "dangling", "c"));
    CHECK(ok(read_file(dir.path / "later")) == "c");
    fs::create_symlink("loop", dir.path / "loop");
    CHECK_FALSE(write_file_atomic(dir.path / "loop", "x"));
    CHECK(errors(write_file_atomic(dir.path, "x")).front().code == ErrorCode::invalid_value);

    ok(write_file_atomic(dir.path / std::string(255, 'n'), "x"));
    // A failed replace leaves no temporary file behind.
    const auto count = [&] { return std::distance(fs::directory_iterator(dir.path), fs::directory_iterator()); };
    const auto before = count();
    CHECK_FALSE(write_file_atomic(dir.path / std::string(256, 'n'), "x"));
    CHECK(count() == before);
}

TEST_CASE("a replace that fails at the last step removes its temporary file") {
    const TempDir dir;
    const fs::path file = dir.path / "locked";
    ok(write_file_atomic(file, "old"));
    {
        const test::Fixed fixed(file);  // rename over it is refused
        CHECK_FALSE(write_file_atomic(file, "new"));
    }
    CHECK(ok(read_file(file)) == "old");
    CHECK(std::distance(fs::directory_iterator(dir.path), fs::directory_iterator()) == 1);
}

namespace {
// The user's folders are somewhere else as long as one exists.
struct Elsewhere {
    TempDir dir;
#ifdef _WIN32
    const char* name = "LOCALAPPDATA";
    fs::path programs = dir.path;
#else
    const char* name = "HOME";
    fs::path programs = dir.path / "Library/Application Support";  // where saved games are since the first export: it must stay so
#endif
    std::optional<std::string> before;
    Elsewhere() {
        if (const char* value = std::getenv(name)) before = value;
        test::set_environment(name, dir.path.string().c_str());
    }
    ~Elsewhere() { test::set_environment(name, before ? before->c_str() : nullptr); }
    Elsewhere(const Elsewhere&) = delete;
    Elsewhere& operator=(const Elsewhere&) = delete;
};
}  // namespace

TEST_CASE("a game's own folder is where it always was, and is made if it is not there") {
    const Elsewhere user;
    const fs::path folder = user.programs / "local.my-Game2";
    CHECK(ok(application_data("local.my-Game2")) == folder);
    CHECK(fs::is_directory(folder));
    ok(write_file_atomic(folder / "one.save", "saved"));
    CHECK(ok(application_data("local.my-Game2")) == folder);
    CHECK(ok(read_file(folder / "one.save")) == "saved");
}

TEST_CASE("a game's id cannot lead to another folder") {
    const Elsewhere user;
    ok(application_data("good"));
    const std::string nul("a\0b", 3), longest(128, 'a');
    CHECK(ok(application_data(longest)) == user.programs / longest);
    for (const std::string& id : {std::string(), std::string("."), std::string(".."), std::string(".hidden"), std::string("../x"), std::string("a/../../x"), std::string("a/b"),
                                  std::string("a\\b"), std::string("/a"), std::string("C:a"), std::string("a b"), std::string("\xc3\xa9"), nul, longest + "a"}) {
        const auto refused = errors(application_data(id));
        CHECK_MESSAGE(refused.front().code == ErrorCode::invalid_value, id);
    }
#ifdef _WIN32
    for (const char* id : {"nul", "CON", "com1.game", "game."}) CHECK_MESSAGE(errors(application_data(id)).front().code == ErrorCode::invalid_value, id);
#endif
    CHECK(std::distance(fs::directory_iterator(user.programs), fs::directory_iterator()) == 2);  // none of them made anything
}

TEST_CASE("a game's folder that cannot be made is an error") {
    const Elsewhere user;
    fs::create_directories(user.programs);
    ok(write_file_atomic(user.programs / "taken", "a file"));
    CHECK(errors(application_data("taken")).front().code == ErrorCode::permission_denied);
    test::set_environment(user.name, nullptr);
    CHECK(errors(application_data("good")).front().code == ErrorCode::not_found);
}
