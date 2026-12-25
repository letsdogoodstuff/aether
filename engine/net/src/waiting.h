#pragma once

// The events that wait for the game: a queue for each player, taken in turns, so that one player who sends much holds up
// nobody else's words. Not thread-safe; the session that owns it locks.

#include <algorithm>
#include <cstddef>
#include <deque>
#include <map>
#include <span>
#include <utility>
#include <vector>

#include "aether/net/session.h"

namespace aether::net {

class WaitingEvents {
public:
    // Of one player, before nothing more is read from them.
    static constexpr std::size_t kMostEventsEach = 256, kMostBytesEach = kMostMessage;
    static constexpr std::size_t kMostEvents = 4096;  // of all, before a newcomer is told to come back
    static constexpr std::size_t kMostBytes = std::size_t{64} << 20;  // likewise

    void put(Event event) {
        // What is about the table itself goes first; what is about the other side keeps its order with what it said.
        std::uint32_t of = event.peer;
        if (event.type == Event::Type::hosting || event.type == Event::Type::joined || event.type == Event::Type::failed) of = 0;
        if (event.type == Event::Type::lost) of = kHost;
        Queue& queue = queues_[of];
        queue.bytes += event.data.size();
        bytes_ += event.data.size();
        queue.events.push_back(std::move(event));
        ++events_;
    }
    // Up to these many, at least one if there is one; nothing of the players in `hold`.
    std::vector<Event> take(std::size_t most_events, std::size_t most_bytes, std::span<const std::uint32_t> hold) {
        std::vector<Event> out;
        std::size_t taken = 0;
        const auto one = [&](Queue& queue) {
            const std::size_t size = queue.events.front().data.size();
            if (out.size() >= most_events || (!out.empty() && taken + size > most_bytes)) return false;
            taken += size;
            queue.bytes -= size;
            bytes_ -= size;
            out.push_back(std::move(queue.events.front()));
            queue.events.pop_front();
            --events_;
            return true;
        };
        if (const auto own = queues_.find(0); own != queues_.end())
            while (!own->second.events.empty() && one(own->second)) {}
        for (bool more = true; more;) {
            more = false;
            auto at = queues_.upper_bound(turn_);
            for (std::size_t n = queues_.size(); n > 0; --n) {
                if (at == queues_.end()) at = queues_.begin();
                auto& [player, queue] = *at++;
                if (player == 0 || queue.events.empty() || std::ranges::find(hold, player) != hold.end()) continue;
                if (!one(queue)) break;
                turn_ = player;
                more = true;
            }
        }
        std::erase_if(queues_, [](const auto& q) { return q.second.events.empty(); });
        return out;
    }
    bool room(std::uint32_t player) const {
        const auto found = queues_.find(player);
        return found == queues_.end() || (found->second.events.size() < kMostEventsEach && found->second.bytes < kMostBytesEach);
    }
    std::size_t bytes(std::uint32_t player) const {
        const auto found = queues_.find(player);
        return found == queues_.end() ? 0 : found->second.bytes;
    }
    bool full() const { return events_ >= kMostEvents || bytes_ >= kMostBytes; }
    // Drops what that player said and has not been picked up. That they came or went stays.
    void silence(std::uint32_t player) {
        const auto found = queues_.find(player);
        if (found == queues_.end()) return;
        events_ -= std::erase_if(found->second.events, [](const Event& e) { return e.type == Event::Type::message; });
        bytes_ -= found->second.bytes;
        found->second.bytes = 0;
    }

private:
    struct Queue {
        std::deque<Event> events;
        std::size_t bytes = 0;
    };
    std::map<std::uint32_t, Queue> queues_;
    std::size_t events_ = 0, bytes_ = 0;
    std::uint32_t turn_ = 0;
};

}  // namespace aether::net
