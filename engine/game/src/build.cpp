#include "aether/gamecode.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <format>
#include <mutex>
#include <fstream>
#include <map>
#include <set>
#include <thread>

#include "aether/core/json.h"
#include "aether/platform/files.h"
#include "aether/platform/process.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace aether::gamecode {
namespace fs = std::filesystem;
namespace {

bool has_asan() {
#if defined(_WIN32)
    return false;
#else
    return dlsym(RTLD_DEFAULT, "__asan_init") != nullptr;
#endif
}

std::string read(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

std::uint64_t mix(std::uint64_t h, std::string_view bytes) {
    for (char c : bytes) h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ULL;
    return h;
}

fs::file_time_type time_of(const fs::path& file) {
    std::error_code ec;
    const auto t = fs::last_write_time(file, ec);
    return ec ? fs::file_time_type{} : t;
}

bool is_source(const fs::path& p) {
    const std::string e = p.extension().string();
    return e == ".cpp" || e == ".cc" || e == ".cxx" || e == ".c";
}

struct Setup {
    std::vector<fs::path> sources, includes;
    std::vector<std::string> defines;
    std::string sanitize;  // "", "address" or "undefined"
    int optimize = 1;
    std::vector<Diagnostic> wrong;
};

// Every source of a folder, or the file itself.
void add_sources(const fs::path& at, std::vector<fs::path>& out) {
    std::error_code ec;
    if (fs::is_regular_file(at, ec)) {
        out.push_back(at);
        return;
    }
    for (auto it = fs::recursive_directory_iterator(at, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
        if (it->is_regular_file(ec) && is_source(it->path())) out.push_back(it->path());
}

Setup setup_of(const fs::path& project) {
    const fs::path game = project / "game";
    Setup out;
    out.includes.push_back(game);
    bool listed = false;  // "sources" says what is built, in place of everything below game/
    const fs::path file = game / "build.json";
    std::error_code ec;
    if (fs::exists(file, ec)) {
        const auto wrong = [&](std::string why) { out.wrong.push_back({"game/build.json", 0, 0, true, std::move(why)}); };
        const auto parsed = parse_json(read(file));
        if (!parsed || !parsed->as_object()) {
            wrong("not a JSON object");
        } else {
            for (const auto& [key, value] : *parsed->as_object()) {
                const Json::Array* list = value.as_array();
                if (key == "sanitize" && value.as_string() && (*value.as_string() == "address" || *value.as_string() == "undefined" || value.as_string()->empty())) {
                    out.sanitize = *value.as_string();
                } else if (key == "optimize" && value.as_number() && *value.as_number() >= 0 && *value.as_number() <= 3) {
                    out.optimize = static_cast<int>(*value.as_number());
                } else if ((key == "sources" || key == "include" || key == "defines") && list &&
                           std::ranges::all_of(*list, [](const Json& j) { return j.as_string() != nullptr; })) {
                    listed = listed || key == "sources";
                    for (const Json& j : *list) {
                        if (key == "defines") {
                            out.defines.push_back(*j.as_string());
                            continue;
                        }
                        const fs::path at = (game / *j.as_string()).lexically_normal();
                        if (!fs::exists(at, ec)) wrong(std::format("{}: there is no {}", key, *j.as_string()));
                        else if (key == "include") out.includes.push_back(at);
                        else add_sources(at, out.sources);
                    }
                } else if ((key == "files" || key == "not_packed") && list && std::ranges::all_of(*list, [](const Json& j) { return j.as_string() != nullptr; })) {
                    // For the export: see packing_of.
                } else {
                    wrong(std::format("\"{}\": it takes sources, include and defines (lists of text), sanitize (\"address\" or \"undefined\"), optimize (0 to 3), and files and not_packed (lists of text, for the export)", key));
                }
            }
        }
    }
    if (!listed) add_sources(game, out.sources);
    std::ranges::sort(out.sources);
    out.sources.erase(std::unique(out.sources.begin(), out.sources.end()), out.sources.end());
    return out;
}

// "path: a.h b.h \" as -MMD writes it.
std::vector<fs::path> dependencies(const fs::path& file) {
    const std::string text = read(file);
    std::vector<fs::path> out;
    std::size_t i = text.find(": ");
    if (i == std::string::npos) return out;
    std::string word;
    const auto end = [&] {
        if (!word.empty()) out.emplace_back(word);
        word.clear();
    };
    for (i += 2; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '\\' && i + 1 < text.size() && (text[i + 1] == ' ' || text[i + 1] == '#')) word += text[++i];
        else if (c == '\\' && i + 1 < text.size() && (text[i + 1] == '\n' || text[i + 1] == '\r')) ++i;
        else if (c == ' ' || c == '\n' || c == '\r') end();
        else word += c;
    }
    end();
    return out;
}

// The lines of a compiler's output that name a place: "file:line:column: error: text".
void diagnostics_of(const std::string& log, const fs::path& project, std::vector<Diagnostic>& out) {
    std::size_t at = 0;
    while (at < log.size() && out.size() < 100) {
        const std::size_t end = std::min(log.find('\n', at), log.size());
        const std::string_view line(log.data() + at, end - at);
        at = end + 1;
        for (const auto& [word, error] : {std::pair<std::string_view, bool>{": error: ", true}, {": fatal error: ", true}, {": warning: ", false}}) {
            const std::size_t found = line.find(word);
            if (found == std::string_view::npos) continue;
            Diagnostic d{.error = error, .text = std::string(line.substr(found + word.size()))};
            std::string_view place = line.substr(0, found);
            int numbers[2] = {0, 0};
            int count = 0;
            while (count < 2) {
                const std::size_t colon = place.rfind(':');
                if (colon == std::string_view::npos) break;
                int n = 0;
                const auto digits = place.substr(colon + 1);
                if (std::from_chars(digits.data(), digits.data() + digits.size(), n).ptr != digits.data() + digits.size() || digits.empty()) break;
                numbers[count++] = n;
                place = place.substr(0, colon);
            }
            d.line = count == 2 ? numbers[1] : numbers[0];
            d.column = count == 2 ? numbers[0] : 0;
            std::error_code ec;
            const fs::path file(place);
            const fs::path inside = fs::relative(file, project, ec);
            d.file = !ec && file.is_absolute() && !inside.empty() && *inside.begin() != ".." ? inside.generic_string() : std::string(place);
            out.push_back(std::move(d));
            break;
        }
    }
}

// What an object was made from: the words of the command, and each file it read with its time. Equality, not "newer":
// a file that is put back with an older time is a change too.
std::string stamp_of(const std::vector<std::string>& words, const fs::path& deps) {
    std::string out;
    for (const std::string& w : words) out += w + '\n';
    for (const fs::path& dep : dependencies(deps)) out += std::format("{}\t{}\n", dep.string(), time_of(dep).time_since_epoch().count());
    return out;
}

struct Unit {
    fs::path source, object, deps, log, stamp;
    std::vector<std::string> words;
    bool stale = true;
};

}  // namespace

namespace {
Result<fs::path> trust_file(const fs::path& user_folder) {
    if (!user_folder.empty()) return user_folder / "trusted-projects";
    if (const char* given = std::getenv("AETHER_USER_FOLDER"); given && *given) return fs::path(given) / "trusted-projects";
    auto folder = platform::application_data("Aether");
    if (!folder) return fail(std::move(folder.error()));
    return *folder / "trusted-projects";
}
std::string identity(const fs::path& project) {
    std::error_code ec;
    const fs::path real = fs::canonical(project, ec);
    return (ec ? fs::absolute(project, ec) : real).string();
}

// What the person allows for a project in a temporary folder is not written down: the folder goes, and whoever later
// makes one of its name would be allowed to run code.
std::mutex g_for_now_mutex;
std::set<std::string> g_for_now;

bool temporary(const std::string& project) {
    std::error_code ec;
    std::vector<fs::path> roots{fs::temp_directory_path(ec)};
#ifndef _WIN32
    roots.insert(roots.end(), {"/tmp", "/var/tmp", "/var/folders"});
#endif
    for (const fs::path& root : roots) {
        if (root.empty()) continue;
        const fs::path real = fs::weakly_canonical(root, ec);
        const fs::path below = fs::path(project).lexically_relative(ec ? root : real);
        if (!below.empty() && *below.begin() != "..") return true;
    }
    return false;
}
// The list of the person themselves, not one that whoever starts the engine has named.
bool persons_own(const fs::path& user_folder) {
    const char* given = std::getenv("AETHER_USER_FOLDER");
    return user_folder.empty() && !(given && *given);
}

// Whether the folder that a line names is gone for good: not merely on a disk that is not there now.
bool gone(const std::string& line) {
    const fs::path project(line);
    std::error_code ec;
    if (fs::exists(project, ec) || ec) return false;
#if defined(_WIN32)
    return fs::exists(project.root_path(), ec);
#else
    auto part = project.begin();
    if (std::distance(part, project.end()) > 2 && *++part == "Volumes") return fs::exists(fs::path("/Volumes") / *++part, ec);
    return true;
#endif
}
}  // namespace

bool trusted(const fs::path& user_folder, const fs::path& project) {
    const auto file = trust_file(user_folder);
    if (!file) return false;
    const std::string wanted = identity(project);
    if (persons_own(user_folder) && temporary(wanted)) {
        const std::lock_guard lock(g_for_now_mutex);
        return g_for_now.contains(wanted);  // a line of an earlier version counts no more
    }
    std::ifstream in(*file);
    for (std::string line; std::getline(in, line);)
        if (line == wanted) return true;
    return false;
}

Result<void> trust(const fs::path& user_folder, const fs::path& project) {
    const auto file = trust_file(user_folder);
    if (!file) return fail(file.error());
    if (trusted(user_folder, project)) return {};
    const std::string wanted = identity(project);
    if (persons_own(user_folder) && temporary(wanted)) {
        const std::lock_guard lock(g_for_now_mutex);
        g_for_now.insert(wanted);
        return {};
    }
    std::error_code ec;
    fs::create_directories(file->parent_path(), ec);
    // Written anew, without the lines whose folder is gone.
    std::string text;
    std::ifstream in(*file);
    for (std::string line; std::getline(in, line);)
        if (!line.empty() && !gone(line)) text += line + "\n";
    in.close();
    text += wanted + "\n";
    if (!platform::write_file_atomic(*file, text)) return fail(ErrorCode::permission_denied, "cannot write " + file->string());
    return {};
}

Packing packing_of(const fs::path& project) {
    Packing out;
    const fs::path file = project / "game" / "build.json";
    std::error_code ec;
    if (!fs::exists(file, ec)) return out;
    const auto parsed = parse_json(read(file));
    if (!parsed || !parsed->as_object()) {
        out.wrong = "game/build.json is not a JSON object";
        return out;
    }
    for (const auto& [key, list] : {std::pair("files", &out.files), std::pair("not_packed", &out.not_packed)}) {
        const Json* value = parsed->find(key);
        if (!value) continue;
        if (!value->as_array() || !std::ranges::all_of(*value->as_array(), [](const Json& j) { return j.as_string() != nullptr; })) {
            out.wrong = std::format("game/build.json: \"{}\" is a list of paths", key);
            return out;
        }
        for (const Json& j : *value->as_array()) list->push_back(*j.as_string());
    }
    return out;
}

namespace {

// The strings of C++ and C: not those of comments, characters or #include lines.
void scan(std::string_view code, const std::string& file, std::vector<Literal>& out) {
    int line = 1;
    bool include = false;  // this line is one
    for (std::size_t i = 0; i < code.size(); ++i) {
        const char c = code[i];
        const auto pass = [&](std::size_t end) {
            end = std::min(end, code.size());
            line += static_cast<int>(std::count(code.begin() + static_cast<std::ptrdiff_t>(i), code.begin() + static_cast<std::ptrdiff_t>(end), '\n'));
            i = end - 1;
        };
        const auto word = [](char x) { return std::isalnum(static_cast<unsigned char>(x)) || x == '_'; };
        if (c == '\n') {
            ++line, include = false;
        } else if (c == '#' && code.substr(i + 1).substr(0, 32).find("include") != std::string_view::npos) {
            const std::string_view rest = code.substr(i + 1);
            const std::size_t at = rest.find_first_not_of(" \t");
            include = at != std::string_view::npos && rest.substr(at).starts_with("include");
        } else if (code.substr(i, 2) == "//") {
            pass(std::min(code.find('\n', i), code.size()));
        } else if (code.substr(i, 2) == "/*") {
            const std::size_t end = code.find("*/", i + 2);
            pass(end == std::string_view::npos ? code.size() : end + 2);
        } else if (c == '\'' && !(i > 0 && word(code[i - 1]) && i + 1 < code.size() && word(code[i + 1]) && (i + 2 >= code.size() || code[i + 2] != '\''))) {
            // A character, not the mark between digits of 1'000.
            std::size_t j = i + 1;
            while (j < code.size() && code[j] != '\'' && code[j] != '\n') j += code[j] == '\\' ? 2 : 1;
            pass(j + 1);
        } else if (c == 'R' && i + 1 < code.size() && code[i + 1] == '"') {
            const std::size_t open = code.find('(', i + 2);
            if (open == std::string_view::npos || open - i > 20) continue;
            const std::string close = ")" + std::string(code.substr(i + 2, open - i - 2)) + "\"";
            const std::size_t end = code.find(close, open + 1);
            if (end == std::string_view::npos) return;
            out.push_back({file, line, std::string(code.substr(open + 1, end - open - 1))});
            pass(end + close.size());
        } else if (c == '"') {
            std::string text;
            std::size_t j = i + 1;
            for (; j < code.size() && code[j] != '"' && code[j] != '\n'; ++j) {
                if (code[j] == '\\' && j + 1 < code.size()) ++j;
                text += code[j];
            }
            if (!include && !text.empty()) out.push_back({file, line, std::move(text)});
            pass(j + 1);
        }
    }
}

}  // namespace

std::vector<Literal> literals_of(const fs::path& project_given) {
    std::error_code ec;
    const fs::path project = fs::weakly_canonical(project_given, ec);
    const Setup setup = setup_of(project);
    std::set<fs::path> files(setup.sources.begin(), setup.sources.end());
    for (const fs::path& folder : setup.includes) {
        const fs::path inside = folder.lexically_relative(project);
        if (inside.empty() || *inside.begin() == "..") continue;
        for (auto it = fs::recursive_directory_iterator(folder, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            const std::string e = it->path().extension().string();
            if (it->is_regular_file(ec) && (is_source(it->path()) || e == ".h" || e == ".hpp" || e == ".hh" || e == ".inl")) files.insert(it->path());
        }
    }
    std::vector<Literal> out;
    for (const fs::path& file : files) scan(read(file), file.lexically_relative(project).generic_string(), out);
    return out;
}

bool has_code(const fs::path& project) {
    std::error_code ec;
    return fs::is_directory(project / "game", ec);
}

std::vector<std::pair<fs::path, fs::file_time_type>> sources_now(const fs::path& project) {
    std::vector<std::pair<fs::path, fs::file_time_type>> out;
    std::error_code ec;
    const Setup setup = setup_of(project);
    for (const fs::path& file : setup.sources) out.emplace_back(file, time_of(file));
    out.emplace_back(project / "game", time_of(project / "game"));
    out.emplace_back(project / "game" / "build.json", time_of(project / "game" / "build.json"));
    return out;
}

Built build(const fs::path& project_given, const fs::path& into, const fs::path& release) {
    Built out;
    const auto began = std::chrono::steady_clock::now();
    const auto done = [&]() -> Built& {
        out.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
        return out;
    };
    const auto fail_with = [&](std::string why) -> Built& {
        out.diagnostics.push_back({"", 0, 0, true, std::move(why)});
        return done();
    };
    // Windows: LLVM's clang++ with the same words, for the MSVC toolchain. Written without a Windows computer: untried.
#if defined(_WIN32)
    constexpr bool kWindows = true;
#else
    constexpr bool kWindows = false;
#endif
    std::error_code ec;
    const fs::path project = fs::weakly_canonical(project_given, ec);
    out.watched = sources_now(project);
    Setup setup = setup_of(project);
    if (!setup.wrong.empty()) {
        out.diagnostics = setup.wrong;
        return done();
    }
    if (setup.sources.empty()) return fail_with("game/ has no .cpp file");
    const fs::path compiler = platform::find_program("clang++"), c_compiler = platform::find_program("clang");
    if (compiler.empty() || c_compiler.empty())
        return fail_with(kWindows ? "there is no C++ compiler: install LLVM and have its clang++ on PATH, from a Visual Studio command prompt"
                                  : "there is no C++ compiler: install Apple's command line tools (xcode-select --install)");
    fs::create_directories(into / "obj", ec);
    if (ec) return fail_with("cannot make " + into.string());

    std::vector<std::string> common{"-fPIC", "-g", "-ffp-contract=off", "-fvisibility=hidden", std::format("-O{}", setup.optimize),
                                    "-I" AETHER_GAME_INCLUDE};
    if (!release.empty()) {
        if (!setup.sanitize.empty()) return fail_with("game/build.json asks for a sanitizer: that is not for an exported game");
        for (std::string& word : common)
            if (word.starts_with("-O")) word = std::format("-O{}", std::max(setup.optimize, 2));
        common.push_back("-ffile-prefix-map=" + project.string() + "=.");  // no folders of this computer in a game
    }
    if (kWindows) {
        // Position independence and hidden symbols are how a DLL is anyway. CodeView for the .pdb of the linker.
        std::erase(common, std::string("-fPIC"));
        std::erase(common, std::string("-fvisibility=hidden"));
        common.insert(common.end(), {"-gcodeview", "-D_MSVC_STL_HARDENING=1", "-D_CRT_SECURE_NO_WARNINGS"});
    }
    for (const fs::path& include : setup.includes) common.push_back("-I" + include.string());
    for (const std::string& define : setup.defines) common.push_back("-D" + define);
    if (!setup.sanitize.empty()) common.push_back("-fsanitize=" + setup.sanitize);
    const std::vector<std::string> cpp{"-std=c++23", "-fvisibility-inlines-hidden", "-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_EXTENSIVE",
                                       "-Wall", "-Wextra", "-Wno-unused-parameter", "-Werror=return-type", "-Werror=uninitialized",
                                       "-Werror=sometimes-uninitialized", "-Werror=dangling", "-Werror=return-stack-address", "-Werror=format",
                                       "-Werror=delete-non-abstract-non-virtual-dtor"};

    std::vector<Unit> units;
    for (const fs::path& source : setup.sources) {
        Unit u{.source = source};
        const bool c = source.extension() == ".c";
        const std::string name = std::format("{}-{:016x}", source.stem().string(), mix(14695981039346656037ULL, source.string()));
        u.object = into / "obj" / (name + ".o"), u.deps = into / "obj" / (name + ".d");
        u.log = into / "obj" / (name + ".log"), u.stamp = into / "obj" / (name + ".words");
        u.words.push_back((c ? c_compiler : compiler).string());
        u.words.insert(u.words.end(), common.begin(), common.end());
        if (c) u.words.push_back("-std=c11");
        else u.words.insert(u.words.end(), cpp.begin(), cpp.end());
        for (const std::string& word : {std::string("-MMD"), std::string("-MF"), u.deps.string(), std::string("-c"), source.string(), std::string("-o"), u.object.string()})
            u.words.push_back(word);
        u.stale = time_of(u.object) == fs::file_time_type{} || read(u.stamp) != stamp_of(u.words, u.deps);
        units.push_back(std::move(u));
    }

    // Side by side, the changed ones only.
    const std::size_t most = std::clamp<std::size_t>(std::thread::hardware_concurrency(), 1, 6);
    std::vector<std::pair<Unit*, platform::Background>> running;
    bool failed = false;
    const auto wall = fs::file_time_type::clock::now();
    const auto finish_one = [&] {
        auto [unit, process] = std::move(running.front());
        running.erase(running.begin());
        const int code = process.wait();
        diagnostics_of(read(unit->log), project, out.diagnostics);
        if (code == 0) {
            // A file changed while it was being compiled leaves no stamp, so that the next build looks again.
            if (std::ranges::none_of(dependencies(unit->deps), [&](const fs::path& dep) { return time_of(dep) > wall; }))
                std::ofstream(unit->stamp, std::ios::binary) << stamp_of(unit->words, unit->deps);
        } else {
            failed = true;
            fs::remove(unit->object, ec);
            if (std::ranges::none_of(out.diagnostics, [](const Diagnostic& d) { return d.error; }))
                out.diagnostics.push_back({unit->source.string(), 0, 0, true, read(unit->log).substr(0, 2000)});
        }
    };
    for (Unit& u : units) {
        if (!u.stale) continue;
        if (running.size() == most) finish_one();
        fs::remove(u.log, ec);
        fs::remove(u.stamp, ec);
        auto started = platform::Background::start(u.words, u.log);
        if (!started) {
            failed = true;
            out.diagnostics.push_back({u.source.string(), 0, 0, true, started.error().front().message});
            break;
        }
        running.emplace_back(&u, std::move(*started));
        ++out.compiled;
    }
    while (!running.empty()) finish_one();
    // The same header gives the same warning from every file that includes it.
    std::set<std::string> said;
    std::erase_if(out.diagnostics, [&](const Diagnostic& d) { return !said.insert(std::format("{}:{}:{}:{}", d.file, d.line, d.column, d.text)).second; });

    // What was read, for the watch, and what the headers say, for what is kept.
    std::set<fs::path> read_files;
    for (const Unit& u : units)
        for (const fs::path& dep : dependencies(u.deps)) read_files.insert(dep);
    out.headers = 14695981039346656037ULL;
    for (const Unit& u : units) {
        std::uint64_t h = 14695981039346656037ULL;
        std::vector<fs::path> headers = dependencies(u.deps);
        std::ranges::sort(headers);
        for (const fs::path& file : headers)
            if (!is_source(file)) h = mix(mix(h, file.filename().string()), read(file));
        out.units[u.source.string()] = h;
    }
    for (const fs::path& file : read_files) {
        out.watched.emplace_back(file, time_of(file));
        if (!is_source(file)) out.headers = mix(mix(out.headers, file.filename().string()), read(file));
    }
    if (failed) return done();

    static int made = 0;
    const fs::path library = release.empty() ? into / std::format("game-{}-{}.{}", platform::process_id(), ++made, kWindows ? "dll" : "dylib") : release;
    std::vector<std::string> link{compiler.string(), kWindows ? "-shared" : "-dynamiclib", "-o", library.string()};
    if (kWindows) link.insert(link.end(), {"-g", "-Wl,/DEBUG"});
    else if (!release.empty()) link.insert(link.end(), {"-Wl,-install_name,@rpath/libgame.dylib", "-Wl,-oso_prefix," + into.string()});
    if (!setup.sanitize.empty()) link.push_back("-fsanitize=" + setup.sanitize);
    for (const Unit& u : units) link.push_back(u.object.string());
    const fs::path log = into / "link.log";
    fs::remove(log, ec);
    auto linked = platform::Background::start(link, log);
    if (!linked) return fail_with(linked.error().front().message);
    if (linked->wait() != 0) return fail_with(read(log).substr(0, 4000));
    if (setup.sanitize == "address" && !kWindows && !has_asan())
        return fail_with("to load a library built with the address sanitizer, start the engine with "
                         "DYLD_INSERT_LIBRARIES=$(clang++ -print-resource-dir)/lib/darwin/libclang_rt.asan_osx_dynamic.dylib");
    if (!release.empty()) {
        out.library = library;
        out.ok = true;
        return done();
    }
    const auto loading = std::chrono::steady_clock::now();
    const Built loaded = load(library);
    if (!loaded.ok) return fail_with(loaded.diagnostics.front().text);
    out.load = loaded.load;
    out.load_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - loading).count();
    out.library = library;
    out.ok = true;
    return done();
}

}  // namespace aether::gamecode
