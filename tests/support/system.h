#pragma once

// What tests ask of the system itself: folders, rights and other processes. system_posix.cpp and system_windows.cpp.

#include <cstddef>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace test {

// A new folder for this user, deleted with all in it at the end. Its path is short, because that of a socket may have about 100 bytes.
struct TempDir {
    std::filesystem::path path;
    TempDir();
    ~TempDir();
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    // Makes a file in it, and the folders on the way.
    void write(const std::string& relative, std::string_view data) const;
};

// For support/main.cpp. Before any test: the list of projects that may run C++ is one of this program's own, never the
// person's, and what test programs that were killed have left in the temporary folder is cleared.
void use_own_folders();
void remove_own_folders();
// The person's own list, as it is; and what this program has done to it since, or nothing.
std::string persons_allowed_list();
std::string allowed_list_fault(const std::string& before);
// Folders that this process made and that are still there.
std::vector<std::filesystem::path> left_behind();

// Whether new files can be made in a folder. It has to be given back before the folder can be deleted.
void let_write(const std::filesystem::path& folder, bool allowed);
// Whether only this user can read or write the file.
bool is_private(const std::filesystem::path& file);
// As long as one exists, the file can neither be replaced nor deleted.
class Fixed {
public:
    explicit Fixed(const std::filesystem::path& file);
    ~Fixed();
    Fixed(const Fixed&) = delete;
    Fixed& operator=(const Fixed&) = delete;

private:
    std::filesystem::path file_;
    [[maybe_unused]] void* held_ = nullptr;
};

void set_environment(const char* name, const char* value);  // of this process; null takes it away
void set_time_zone(const char* name);  // of this process; null for the user's own
double megabytes_used();               // what the system charges this process for
double most_megabytes_used();          // since it started
double cpu_seconds();                  // that all its threads have used

// Pipes and processes. Files are file descriptors.
struct Pipe {
    int read = -1, write = -1;
};
Pipe make_pipe();
void close_file(int file);
std::ptrdiff_t write_some(int file, std::string_view bytes);
// 0 at the end and after that much time, negative for ever.
std::ptrdiff_t read_some(int file, std::span<char> into, int timeout_ms = -1);

struct How {
    int seconds = 0;                   // after that many it is ended, so that it does not stay when the test is killed; 0 is never.
                                       // On Windows it always ends with the test
    std::filesystem::path folder = {};  // where it starts; empty for here
    bool errors_too = false;           // what it says on stderr goes to `output` as well
};
// Starts a program with these files as its input and output, and closes them here. Fails the test if it cannot.
long start(const std::vector<std::string>& words, int input, int output, const How& how = {});
int wait_for(long process);     // its exit code, or -1 if something ended it
void ask_to_end(long process);  // as a user does who stops it
void kill(long process);        // at once, whatever it is doing
void halt(long process);        // it does nothing more until go_on
void go_on(long process);

// A program and all that it starts in turn, as the engine with the process above it. Nothing of it outlives this object.
class Family {
public:
    // What it says goes to the end of `log`. On Windows its members are in a job object of their own from before the first of them
    // runs, and nobody else can be meant. Elsewhere they are found by `mark`, a text that is in the command line of each.
    Family(const std::vector<std::string>& words, const std::filesystem::path& log, std::string mark);
    ~Family();
    Family(const Family&) = delete;
    Family& operator=(const Family&) = delete;
    int wait();         // for the first of them; its exit code, or -1 if something ended it
    void ask_to_end();  // as a user does who stops it
    void kill_newest();

private:
    std::string mark_;
    long first_ = -1;
    [[maybe_unused]] void* job_ = nullptr;
};

}  // namespace test
