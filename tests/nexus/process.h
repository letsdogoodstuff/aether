#pragma once

// A child process with pipes on its stdin and stdout.

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>

#include <vector>

#include "harness.h"

extern char** environ;

namespace test {

struct Process {
    pid_t pid = -1;
    int in = -1;
    int out = -1;
    std::string buffer;

    explicit Process(std::vector<std::string> words) {
        ::signal(SIGPIPE, SIG_IGN);
        int to[2], from[2];
        REQUIRE(::pipe(to) == 0);
        REQUIRE(::pipe(from) == 0);
        posix_spawn_file_actions_t files;
        posix_spawn_file_actions_init(&files);
        posix_spawn_file_actions_adddup2(&files, to[0], 0);
        posix_spawn_file_actions_adddup2(&files, from[1], 1);
        for (const int fd : {to[0], to[1], from[0], from[1]}) posix_spawn_file_actions_addclose(&files, fd);
        std::vector<char*> argv;
        for (std::string& w : words) argv.push_back(w.data());
        argv.push_back(nullptr);
        REQUIRE(posix_spawn(&pid, words[0].c_str(), &files, nullptr, argv.data(), environ) == 0);
        posix_spawn_file_actions_destroy(&files);
        ::close(to[0]);
        ::close(from[1]);
        in = to[1];
        out = from[0];
    }
    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;
    ~Process() {
        close_input();
        if (out >= 0) ::close(out);
        if (pid > 0) {
            ::kill(pid, SIGKILL);
            ::waitpid(pid, nullptr, 0);
        }
    }
    void close_input() {
        if (in >= 0) ::close(in);
        in = -1;
    }
    void write_line(const std::string& text) {
        const std::string line = text + "\n";
        std::size_t sent = 0;
        while (sent < line.size()) {
            const ssize_t n = ::write(in, line.data() + sent, line.size() - sent);
            REQUIRE(n > 0);
            sent += static_cast<std::size_t>(n);
        }
    }
    // Empty at end of file or after 30 s.
    std::string read_line() {
        for (;;) {
            if (const std::size_t end = buffer.find('\n'); end != std::string::npos) {
                std::string line = buffer.substr(0, end);
                buffer.erase(0, end + 1);
                return line;
            }
            pollfd entry{out, POLLIN, 0};
            if (::poll(&entry, 1, 30'000) <= 0) return {};
            char chunk[4096];
            const ssize_t n = ::read(out, chunk, sizeof(chunk));
            if (n <= 0) return {};
            buffer.append(chunk, static_cast<std::size_t>(n));
        }
    }
    Json exchange(const std::string& message) {
        write_line(message);
        const std::string line = read_line();
        REQUIRE_MESSAGE(!line.empty(), "no reply to " << message);
        return J(line);
    }
    int wait() {
        int status = -1;
        ::waitpid(pid, &status, 0);
        pid = -1;
        return status;
    }
};

}  // namespace test
