#pragma once

// TypeScript for scripts: the TypeScript compiler, run by QuickJS on a thread of its own, checks them and takes their
// types off without running them. Lines and columns stay where they were. Development only; a game ships JavaScript.

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "aether/core/error.h"

namespace aether::script {

struct Diagnostic {
    std::string file;  // within the project; empty if of no file
    int line = 0, column = 0;
    int code = 0;  // TypeScript's, e.g. 2322; 0 for our own
    std::string message;
    std::string expected, found;  // for mismatched types
};

struct Compiled {
    std::string entry;
    std::vector<Diagnostic> errors;  // none: the script may run
    std::vector<Diagnostic> warnings;  // it runs, but will surprise: state that a saved game does not hold
    // The entry and all it imports, as JavaScript.
    struct File {
        std::string path, code;
    };
    std::vector<File> files;
    Json params;  // what `params` declares, as far as it is written as plain values; see param_problem()
};

// What one check may take. A file the compiler cannot finish within it is reported, not waited for.
struct CheckLimits {
    double seconds = 20;
    std::size_t memory = std::size_t{512} << 20;
};

class Toolchain {
public:
    explicit Toolchain(CheckLimits limits = {});
    ~Toolchain();  // ends what it is doing and drops the rest; their `done` is not called
    Toolchain(const Toolchain&) = delete;
    Toolchain& operator=(const Toolchain&) = delete;

    // Checks `entry`, a path within `project`, against the declarations `types` (the text of aether.d.ts). `done` is
    // called once, on the toolchain's thread. An answer is kept, and given again without the compiler for as long as
    // `types` and every file that was asked for read the same.
    void compile(std::filesystem::path project, std::string entry, std::string types, std::function<void(Compiled)> done);

    // The same answer, made before anyone has asked for it, to have it at hand. A compiler that is not running yet waits
    // a quarter of a second before it starts, unless compile() is called: an engine that is opened for one question and
    // closed again never starts it.
    void compile_ahead(std::filesystem::path project, std::string entry, std::string types);

    // An answer made earlier, for a game that carries its scripts compiled: compile() of `entry` gives it at once, on
    // the caller's thread, without looking at files. A build without the compiler (AETHER_SHIPPED) knows no others.
    void keep(Compiled answer);
    bool kept(const std::string& entry) const;

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};

}  // namespace aether::script
