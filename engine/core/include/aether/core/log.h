#pragma once

#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "aether/core/json_value.h"

namespace aether {

enum class LogLevel : std::uint8_t { trace, debug, info, warn, error };

struct LogRecord {
    std::uint64_t sequence = 0;  // 1-based, never reused within a Logger
    std::chrono::system_clock::time_point time{};
    LogLevel level = LogLevel::info;
    std::string category;
    std::string message;
    Json fields;
};

struct LogQuery {
    LogLevel min_level = LogLevel::trace;
    std::string category{};            // exact match; empty matches all
    std::string contains{};            // substring of the message; empty matches all
    std::uint64_t after_sequence = 0;
    std::size_t limit = 200;
    bool from_oldest = false;          // false: the newest `limit` matches. Results are oldest first either way.
};

// Structured logger keeping the newest `capacity` records in memory. Thread-safe.
class Logger {
public:
    using Sink = std::function<void(const LogRecord&)>;

    explicit Logger(std::size_t capacity = 4096) : capacity_(capacity) {}

    void log(LogLevel level, std::string_view category, std::string_view message, Json fields = {});
    std::vector<LogRecord> query(const LogQuery& query = {}) const;
    std::uint64_t dropped() const;  // records pushed out of the ring
    void set_min_level(LogLevel level);
    // Called outside the lock, possibly from several threads at once. It must not throw.
    void set_sink(Sink sink);

private:
    mutable std::mutex mutex_;
    std::deque<LogRecord> ring_;
    std::size_t capacity_;
    std::uint64_t last_sequence_ = 0;
    std::uint64_t dropped_ = 0;
    LogLevel min_level_ = LogLevel::trace;
    Sink sink_;
};

}  // namespace aether
