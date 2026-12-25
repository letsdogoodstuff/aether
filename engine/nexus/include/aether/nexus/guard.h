#pragma once
// What is left of a run for the next one when a game's C++ brings it down: snapshots and the report of the crash, in
// <data>/.aether/guard. For the engine and for whoever has to report a crash that it saw from outside. Nothing here is
// sent anywhere.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "aether/core/json.h"

namespace aether::nexus {

std::filesystem::path guard_folder(const std::filesystem::path& data);
// Where a dying engine writes; see platform::guard::install.
std::filesystem::path crash_record(const std::filesystem::path& data);

struct Snapshot {
    std::filesystem::path path;
    std::uint64_t number = 0;
    std::int64_t unix_time = 0;
    char why = 't';  // by the clock, game.checkpoint() ('c'), the game's end ('q')
};
// Newest first. Only those whose content fits their hash: a damaged one is as if it were not there.
std::vector<Snapshot> snapshots(const std::filesystem::path& data);

// Makes a report of a record that a crash has left, if there is one, and returns the report that nobody has dealt with
// yet: {what, where, stack, tick, snapshot, lost_seconds, inputs, ...}.
std::optional<Json> crash_report(const std::filesystem::path& data);
// One line of it, for a person.
std::string crash_line(const Json& report);
void crash_dealt_with(const std::filesystem::path& data);

}  // namespace aether::nexus
