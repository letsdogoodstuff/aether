#include "guard.h"

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <optional>

#include "aether/nexus/guard.h"
#include "aether/platform/guard.h"
#ifdef AETHER_WINDOW
#include "aether/window/window.h"
#endif

namespace aether::cli {

int watch(const std::vector<std::string>& words, const std::filesystem::path& data, bool show) {
    using Clock = std::chrono::steady_clock;
    // A crash this soon after a restart is the same trouble, and the next step back is taken.
    const char* given = std::getenv("AETHER_GUARD_SECONDS");
    const std::chrono::duration<double> soon(given ? std::atof(given) : 30.0);
    struct Step {
        std::string snapshot;  // empty: from the beginning
        bool cpp = true;
    };
    std::vector<Step> steps;
    std::size_t step = 0;
    std::optional<Clock::time_point> playing;  // when the last start again ran its first tick
    bool restarted = false;
    std::uint64_t since = 0;  // the first snapshot of this run: older ones are of another and no step back
    std::map<std::string, int> seen;  // how often trouble has begun at each place, in this sitting
    std::string table, place;
    std::vector<std::string> first;
    for (;;) {
        auto child = platform::guard::Child::start(words, first);
        if (!child) {
            std::fprintf(stderr, "aether: %s\n", child.error().front().message.c_str());
            return 1;
        }
        bool ending = false;
        playing.reset();
        while (const auto line = child->line()) {
            if (*line == "playing") playing = Clock::now();
            else if (*line == "ending") ending = true;
            else if (line->starts_with("since ")) since = std::strtoull(line->c_str() + 6, nullptr, 10);
            else if (line->starts_with("table ")) table = *line;
            else if (*line == "no-table") table.clear();
            else if (line->starts_with("place ")) place = *line;
        }
        const int code = child->wait();
        // Ended by a fault that no record could be made of is a crash too. Being told to stop, or killed, is not.
        bool died = false;
#ifndef _WIN32
        for (const int fault : {SIGSEGV, SIGBUS, SIGABRT, SIGTRAP, SIGFPE, SIGILL, SIGALRM}) died = died || code == -fault;
#endif
        if (code != platform::guard::kCrashExit && !died) return code < 0 ? 1 : code;
        const auto report = nexus::crash_report(data);
        const std::string said = report ? nexus::crash_line(*report) : std::string("The game crashed");
        std::fprintf(stderr, "aether: %s\n", said.c_str());
        // Whoever closed the game or asked it to stop wants it gone, whatever it did on the way out.
        if (ending || platform::guard::Child::stop_asked()) return platform::guard::kCrashExit;
        // The same trouble: it has not played for long enough since it was started again, if it played at all.
        bool thrice = false;
        if (!restarted || (playing && Clock::now() - *playing > soon)) {
            // New trouble. A third time that it begins at one place, however long it played in between, it is not the past
            // that is wrong. The crashes of one trouble count once: each of its steps back gets its turn.
            const Json* key = report ? report->find("key") : nullptr;
            // A crash whose place nothing knows is not the same place as another of the kind.
            thrice = key && key->as_string() && !key->as_string()->empty() && ++seen[*key->as_string()] >= 3;
            steps.clear();
            step = 0;
            auto found = nexus::snapshots(data);
            std::erase_if(found, [&](const nexus::Snapshot& s) { return s.number < since; });
            if (found.empty()) {
                steps.push_back({});
            } else {
                const std::string newest = found[0].path.filename().string();
                steps.push_back({newest});
                if (found.size() > 1) steps.push_back({found[1].path.filename().string()});
                steps.push_back({newest, false});
            }
        }
        if (thrice || step >= steps.size()) {
            const std::string where = (nexus::guard_folder(data) / "report.json").string();
            const std::string why = thrice ? "it has crashed in the same place for the third time" : "it crashes again from every step back";
            std::fprintf(stderr, "aether: %s, so it is not started again. The report: %s\n", why.c_str(), where.c_str());
#ifdef AETHER_WINDOW
            if (show) window::show_error("The game keeps crashing", said + ".\n\nIt was not started again, because " + why + ". The report is in\n" + where);
#else
            (void)show;
#endif
            return platform::guard::kCrashExit;
        }
        const Step next = steps[step++];
        first.clear();
        // What may still be gone back to is not removed by the run that comes now.
        for (const Step& s : steps)
            if (!s.snapshot.empty()) first.push_back("hold " + s.snapshot);
        first.push_back(next.snapshot.empty() ? std::string("fresh") : std::string("restore ") + (next.cpp ? "1 " : "0 ") + next.snapshot);
        if (!table.empty()) first.push_back(table);
        if (!place.empty()) first.push_back(place);
        restarted = true;
    }
}

}  // namespace aether::cli
