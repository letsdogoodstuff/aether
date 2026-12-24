#pragma once

// A child process with pipes on its stdin and stdout.

#include <vector>

#include "harness.h"

namespace test {

struct Process {
    long pid = -1;
    int in = -1;
    int out = -1;
    std::string buffer;

    explicit Process(const std::vector<std::string>& words, const How& how = {}) {
        const Pipe to = make_pipe(), from = make_pipe();
        pid = start(words, to.read, from.write, how);
        in = to.write;
        out = from.read;
    }
    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;
    ~Process() {
        close_input();
        close_file(out);
        if (pid > 0) {
            test::kill(pid);
            wait();
        }
    }
    void close_input() {
        close_file(in);
        in = -1;
    }
    void write_line(const std::string& text) {
        const std::string line = text + "\n";
        for (std::string_view rest = line; !rest.empty();) {
            const std::ptrdiff_t n = write_some(in, rest);
            REQUIRE(n > 0);
            rest.remove_prefix(static_cast<std::size_t>(n));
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
            char chunk[4096];
            const std::ptrdiff_t n = read_some(out, chunk, 30'000);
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
    // Its exit code, or -1 if it was killed.
    int wait() {
        const int code = wait_for(pid);
        pid = -1;
        return code;
    }
};

}  // namespace test
