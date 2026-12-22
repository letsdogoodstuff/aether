#include "aether/core/log.h"

#include <algorithm>

namespace aether {

void Logger::log(LogLevel level, std::string_view category, std::string_view message, Json fields) {
    LogRecord record{.time = std::chrono::system_clock::now(),
                     .level = level,
                     .category = std::string(category),
                     .message = std::string(message),
                     .fields = std::move(fields)};
    Sink sink;
    {
        const std::lock_guard lock(mutex_);
        if (level < min_level_) return;
        record.sequence = ++last_sequence_;
        sink = sink_;
        if (capacity_ == 0) {
            ++dropped_;
        } else {
            if (ring_.size() == capacity_) {
                ring_.pop_front();
                ++dropped_;
            }
            ring_.push_back(record);
        }
    }
    if (sink) sink(record);
}

std::vector<LogRecord> Logger::query(const LogQuery& query) const {
    const auto matches = [&](const LogRecord& r) {
        return r.sequence > query.after_sequence && r.level >= query.min_level &&
               (query.category.empty() || r.category == query.category) &&
               (query.contains.empty() || r.message.contains(query.contains));
    };
    std::vector<LogRecord> out;
    const std::lock_guard lock(mutex_);
    if (query.from_oldest) {
        for (auto it = ring_.begin(); it != ring_.end() && out.size() < query.limit; ++it) {
            if (matches(*it)) out.push_back(*it);
        }
    } else {
        for (auto it = ring_.rbegin(); it != ring_.rend() && out.size() < query.limit; ++it) {
            if (matches(*it)) out.push_back(*it);
        }
        std::ranges::reverse(out);
    }
    return out;
}

std::uint64_t Logger::dropped() const {
    const std::lock_guard lock(mutex_);
    return dropped_;
}

void Logger::set_min_level(LogLevel level) {
    const std::lock_guard lock(mutex_);
    min_level_ = level;
}

void Logger::set_sink(Sink sink) {
    const std::lock_guard lock(mutex_);
    sink_ = std::move(sink);
}

}  // namespace aether
