#pragma once

#include <condition_variable>
#include <deque>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "aether/core/json.h"
#include "aether/core/log.h"
#include "aether/nexus/protocol.h"

namespace aether {

// Sends commands to an engine from a thread of its own, for a caller that must not wait. What fails is logged.
class Caller {
public:
    Caller(std::filesystem::path socket, Logger& log) : socket_(std::move(socket)), log_(log), thread_([this] { run(); }) {}
    Caller(const Caller&) = delete;
    Caller& operator=(const Caller&) = delete;
    ~Caller() {
        {
            const std::lock_guard lock(mutex_);
            ending_ = true;
        }
        wake_.notify_one();
        thread_.join();
    }

    void send(std::string_view command, Json args) {
        const std::lock_guard lock(mutex_);
        requests_.push_back(Json(Json::Object{{"id", 1}, {"cmd", command}, {"args", std::move(args)}}));
        wake_.notify_one();
    }

private:
    void run() {
        for (std::unique_lock lock(mutex_);;) {
            wake_.wait(lock, [&] { return ending_ || !requests_.empty(); });
            if (ending_) return;
            const std::string request = write_json(requests_.front());
            requests_.pop_front();
            lock.unlock();
            if (auto ok = exchange(request); !ok) log_.log(LogLevel::error, "window", ok.error().front().message);
            lock.lock();
        }
    }
    Result<void> exchange(const std::string& request) {
        if (!client_ || !client_->alive()) {
            auto client = nexus::Client::connect(socket_);
            if (!client) return fail(std::move(client.error()));
            client_.emplace(std::move(*client));
        }
        auto sent = client_->send(request, std::chrono::seconds(1));
        // The engine may be busy with a long command, or gone.
        for (;;) {
            if (!sent) break;
            auto reply = client_->receive(std::chrono::milliseconds(200));
            if (reply) {
                const auto parsed = parse_json(*reply, {.max_bytes = nexus::kMaxResponseBytes});
                const Json* const problem = parsed ? parsed->find("error") : nullptr;
                if (problem) return fail(ErrorCode::conflict, "the engine refused: " + write_json(*problem));
                return {};
            }
            if (reply.error().front().code != ErrorCode::timeout) {
                sent = fail(std::move(reply.error()));
                break;
            }
            const std::lock_guard lock(mutex_);
            if (ending_) return {};
        }
        client_.reset();
        return sent;
    }

    const std::filesystem::path socket_;
    Logger& log_;
    std::optional<nexus::Client> client_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Json> requests_;
    bool ending_ = false;
    std::thread thread_;
};

}  // namespace aether
