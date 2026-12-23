#include "aether/nexus/server.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <format>
#include <map>
#include <mutex>
#include <system_error>
#include <thread>

#include "aether/core/json.h"

namespace aether::nexus {
namespace {

using Clock = std::chrono::steady_clock;

constexpr JsonLimits kRequestLimits{.max_bytes = kMaxRequestBytes, .max_depth = 64, .max_values = std::size_t{4} << 20};
// Stop reading from a client that has this much unread output.
constexpr std::size_t kPauseUnsent = std::size_t{8} << 20;

std::unexpected<Errors> os_error(std::string_view what) {
    return fail(ErrorCode::internal, std::format("{}: {}", what, std::system_category().message(errno)));
}

void set_nonblocking(int fd) {
    ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    ::fcntl(fd, F_SETFD, FD_CLOEXEC);
}

struct Work {
    std::uint64_t connection = 0;
    Json request{};
    std::shared_ptr<std::atomic<bool>> cancel{};
    std::string key{};  // the request id as text
    std::size_t bytes = 0;
    bool disconnect = false;
};

// Per-connection queues taken in turn, so a client with many requests waiting delays another
// by at most one of them.
class WorkQueue {
public:
    void push(Work item) {
        items_[item.connection].push_back(std::move(item));
        ++size_;
    }
    bool empty() const { return size_ == 0; }
    Work pop() {  // only when not empty
        auto it = items_.upper_bound(last_);
        if (it == items_.end()) it = items_.begin();
        last_ = it->first;
        Work out = std::move(it->second.front());
        it->second.pop_front();
        if (it->second.empty()) items_.erase(it);
        --size_;
        return out;
    }

private:
    std::map<std::uint64_t, std::deque<Work>> items_;
    std::uint64_t last_ = 0;
    std::size_t size_ = 0;
};

struct Response {
    std::uint64_t connection = 0;
    Json body;
    std::string key;
    std::size_t bytes = 0;
};

struct Peer {
    int fd = -1;
    FrameBuffer input;
    std::deque<std::string> output{};
    std::size_t sent = 0;     // of output.front()
    std::size_t unsent = 0;   // total bytes queued
    std::size_t pending = 0;  // requests not yet answered
    std::multimap<std::string, std::shared_ptr<std::atomic<bool>>> cancels{};
    Clock::time_point read_progress = Clock::now();
    Clock::time_point write_progress = Clock::now();
    bool closing = false;  // drop once the output is flushed
    bool dead = false;
};

}  // namespace

struct Server::Impl {
    // How answers that come later, from another thread, find the server while it exists.
    struct Mailbox {
        std::mutex mutex;
        Impl* server = nullptr;  // guarded by mutex
    };

    Engine& engine;
    ServerOptions options;
    int listener = -1;
    int lock = -1;
    std::array<int, 2> wake{-1, -1};
    std::thread io;
    std::atomic<bool> stopping = false;

    std::mutex mutex;
    std::condition_variable ready;
    WorkQueue work;                   // guarded by mutex
    std::deque<Response> responses;   // guarded by mutex

    // Owned by the IO thread.
    std::map<std::uint64_t, Peer> peers;
    std::uint64_t next_connection = 1;
    std::size_t pending_bytes = 0;

    std::shared_ptr<Mailbox> mailbox = std::make_shared<Mailbox>();

    Impl(Engine& target, ServerOptions opts) : engine(target), options(std::move(opts)) { mailbox->server = this; }
    ~Impl() {
        {
            const std::lock_guard guard(mailbox->mutex);
            mailbox->server = nullptr;
        }
        stopping = true;
        poke();
        if (io.joinable()) io.join();
        for (auto& [id, peer] : peers) ::close(peer.fd);
        if (listener >= 0) {
            ::close(listener);
            ::unlink(options.socket.c_str());
        }
        for (const int fd : {wake[0], wake[1], lock}) {
            if (fd >= 0) ::close(fd);
        }
    }

    void poke() const {
        const char byte = 1;
        if (wake[1] >= 0) (void)!::write(wake[1], &byte, 1);  // a full pipe already wakes
    }

    void send(Peer& peer, const Json& body) {
        if (peer.dead) return;
        std::string text = write_json(body);
        if (text.size() > kMaxResponseBytes) {
            Json error = Json::make_object();
            error.set("id", body.find("id") ? *body.find("id") : Json()).set("ok", false);
            error.set("error", to_json(Error{.code = ErrorCode::limit_exceeded,
                                             .message = "the response is too large; ask for less"}));
            text = write_json(error);
        }
        if (peer.unsent > options.max_unsent_bytes) {
            peer.dead = true;  // it is not reading
            return;
        }
        if (peer.output.empty()) peer.write_progress = Clock::now();
        peer.output.push_back(encode_frame(text));
        peer.unsent += peer.output.back().size();
    }

    void reject(Peer& peer, const Errors& errors) {
        Json out = Json::make_object();
        out.set("id", Json()).set("ok", false).set("error", to_json(errors));
        send(peer, out);
    }

    bool wants_input(const Peer& peer) const {
        return !peer.closing && peer.pending < options.max_pending_requests && peer.unsent < kPauseUnsent &&
               pending_bytes < options.max_pending_bytes;
    }

    void take_request(std::uint64_t id, Peer& peer, const std::string& frame) {
        auto parsed = parse_json(frame, kRequestLimits);
        if (!parsed) return reject(peer, parsed.error());
        const Json* request_id = parsed->find("id");
        // It is echoed back, so it has to be something small.
        if (request_id && !request_id->is_null() && !request_id->as_number() &&
            (!request_id->as_string() || request_id->as_string()->size() > 256)) {
            return reject(peer, {Error{.code = ErrorCode::invalid_value,
                                       .message = "id must be a number or a short string", .path = "id"}});
        }
        const std::string key = request_id && !request_id->is_null() ? write_json(*request_id) : std::string();
        const Json* cmd = parsed->find("cmd");
        // Cancellation cannot wait in the queue behind what it cancels.
        if (cmd && cmd->as_string() && *cmd->as_string() == "cancel") {
            const Json* args = parsed->find("args");
            const Json* target = args ? args->find("id") : nullptr;
            bool found = false;
            if (target) {
                const auto [first, last] = peer.cancels.equal_range(write_json(*target));
                for (auto it = first; it != last; ++it) {
                    it->second->store(true);
                    found = true;
                }
            }
            Json out = Json::make_object();
            out.set("id", request_id ? *request_id : Json()).set("ok", true);
            out.set("result", Json(Json::Object{{"cancelled", found}}));
            return send(peer, out);
        }
        Work item{.connection = id, .request = std::move(*parsed), .cancel = std::make_shared<std::atomic<bool>>(false),
                  .key = key, .bytes = frame.size()};
        if (!key.empty()) peer.cancels.emplace(key, item.cancel);
        ++peer.pending;
        pending_bytes += item.bytes;
        {
            const std::lock_guard guard(mutex);
            work.push(std::move(item));
        }
        ready.notify_one();
    }

    void take_frames(std::uint64_t id, Peer& peer) {
        while (!peer.dead && wants_input(peer)) {
            auto frame = peer.input.next();
            if (!frame) {
                // The stream cannot be resynchronised.
                reject(peer, frame.error());
                peer.closing = true;
                return;
            }
            if (!*frame) return;
            take_request(id, peer, **frame);
        }
    }

    void read_from(std::uint64_t id, Peer& peer) {
        std::array<char, 1 << 16> chunk;
        // Bounded per turn, so one client cannot keep the others waiting.
        for (int i = 0; i < 16 && wants_input(peer); ++i) {
            const ssize_t n = ::recv(peer.fd, chunk.data(), chunk.size(), 0);
            if (n > 0) {
                peer.input.append({chunk.data(), static_cast<std::size_t>(n)});
                peer.read_progress = Clock::now();
                take_frames(id, peer);
                continue;
            }
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return;
            peer.dead = true;  // closed; a partial frame is discarded
            return;
        }
    }

    void write_to(Peer& peer) {
        while (!peer.output.empty()) {
            const std::string& front = peer.output.front();
            const ssize_t n = ::send(peer.fd, front.data() + peer.sent, front.size() - peer.sent, MSG_NOSIGNAL);
            if (n < 0) {
                if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) peer.dead = true;
                return;
            }
            peer.write_progress = Clock::now();
            peer.sent += static_cast<std::size_t>(n);
            if (peer.sent == front.size()) {
                peer.unsent -= front.size();
                peer.sent = 0;
                peer.output.pop_front();
            }
        }
    }

    void accept_clients() {
        for (;;) {
            const int fd = ::accept(listener, nullptr, nullptr);
            if (fd < 0) return;
            set_nonblocking(fd);
            uid_t uid = 0;
            gid_t gid = 0;
            if (::getpeereid(fd, &uid, &gid) != 0 || uid != ::getuid()) {
                ::close(fd);
                continue;
            }
            if (peers.size() >= options.max_clients) {
                Peer refused{.fd = fd, .input = FrameBuffer(0)};
                reject(refused, {Error{.code = ErrorCode::limit_exceeded, .message = "too many clients",
                                       .retryable = true}});
                write_to(refused);
                ::close(fd);
                continue;
            }
            peers.emplace(next_connection++, Peer{.fd = fd, .input = FrameBuffer(options.max_request_bytes)});
        }
    }

    void deliver_responses() {
        std::deque<Response> batch;
        {
            const std::lock_guard guard(mutex);
            batch.swap(responses);
        }
        for (Response& response : batch) {
            pending_bytes -= response.bytes;
            const auto it = peers.find(response.connection);
            if (it == peers.end()) continue;
            Peer& peer = it->second;
            --peer.pending;
            if (const auto entry = peer.cancels.find(response.key); entry != peer.cancels.end()) {
                peer.cancels.erase(entry);
            }
            send(peer, response.body);
            // Waiting for the engine is not a stall.
            peer.read_progress = Clock::now();
        }
    }

    void drop_dead() {
        const auto now = Clock::now();
        // Half-received frames share one budget; over it, the largest sender goes.
        std::size_t buffered = 0;
        Peer* largest = nullptr;
        for (auto& [id, peer] : peers) {
            buffered += peer.input.buffered();
            if (!largest || peer.input.buffered() > largest->input.buffered()) largest = &peer;
        }
        if (largest && buffered > options.max_pending_bytes) largest->dead = true;
        for (auto it = peers.begin(); it != peers.end();) {
            Peer& peer = it->second;
            if (!peer.output.empty() && now - peer.write_progress > options.stall_timeout) peer.dead = true;
            if (peer.input.buffered() && wants_input(peer) && now - peer.read_progress > options.stall_timeout) {
                peer.dead = true;
            }
            if (peer.closing && peer.output.empty()) peer.dead = true;
            if (!peer.dead) {
                ++it;
                continue;
            }
            ::close(peer.fd);
            for (const auto& [key, cancel] : peer.cancels) cancel->store(true);  // nobody waits for it
            {
                const std::lock_guard guard(mutex);
                work.push({.connection = it->first, .disconnect = true});
            }
            ready.notify_one();
            it = peers.erase(it);
        }
    }

    void serve() {
        std::vector<pollfd> fds;
        std::vector<std::uint64_t> ids;
        while (!stopping) {
            fds.clear();
            ids.clear();
            fds.push_back({wake[0], POLLIN, 0});
            fds.push_back({listener, POLLIN, 0});
            for (auto& [id, peer] : peers) {
                const int events = (wants_input(peer) ? POLLIN : 0) | (peer.output.empty() ? 0 : POLLOUT);
                // A client that is not to be read is left out entirely unless there is output,
                // or a hang-up would spin the loop.
                fds.push_back({events ? peer.fd : -1, static_cast<short>(events), 0});
                ids.push_back(id);
            }
            if (::poll(fds.data(), static_cast<nfds_t>(fds.size()), 200) < 0 && errno != EINTR) break;
            if (fds[0].revents) {
                std::array<char, 256> sink;
                while (::read(wake[0], sink.data(), sink.size()) > 0) {
                }
            }
            deliver_responses();
            for (std::size_t i = 2; i < fds.size(); ++i) {
                const auto it = peers.find(ids[i - 2]);
                if (it == peers.end()) continue;
                if (fds[i].revents & (POLLIN | POLLHUP | POLLERR)) read_from(it->first, it->second);
            }
            if (fds[1].revents) accept_clients();
            for (auto& [id, peer] : peers) {
                take_frames(id, peer);  // frames held back by back-pressure
                if (!peer.dead) write_to(peer);
            }
            drop_dead();
        }
        // Flush what the engine has finished, without waiting for anybody.
        deliver_responses();
        for (auto& [id, peer] : peers) write_to(peer);
    }
};

Server::Server(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Server::~Server() = default;

const std::filesystem::path& Server::socket() const { return impl_->options.socket; }

Result<std::unique_ptr<Server>> Server::start(Engine& engine, ServerOptions options) {
    if (options.socket.empty()) options.socket = default_socket_path();
    auto impl = std::make_unique<Impl>(engine, std::move(options));
    const std::filesystem::path path = impl->options.socket;
    if (auto ok = prepare_socket_directory(path); !ok) return fail(std::move(ok.error()));

    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (path.string().size() >= sizeof(address.sun_path)) {
        return fail(ErrorCode::invalid_value, "socket path is too long", path.string());
    }
    std::memcpy(address.sun_path, path.c_str(), path.string().size() + 1);

    // The lock, not the socket file, says whether an engine is alive: a killed one leaves its file.
    impl->lock = ::open((path.string() + ".lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (impl->lock < 0) return os_error("cannot open the lock file");
    if (::flock(impl->lock, LOCK_EX | LOCK_NB) != 0) {
        return fail(ErrorCode::conflict, "an engine is already serving " + path.string());
    }
    if (::pipe(impl->wake.data()) != 0) return os_error("cannot create a pipe");
    set_nonblocking(impl->wake[0]);
    set_nonblocking(impl->wake[1]);
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return os_error("cannot create a socket");
    ::unlink(path.c_str());
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 ||
        ::chmod(path.c_str(), 0600) != 0 || ::listen(fd, 64) != 0) {
        auto error = os_error("cannot listen on " + path.string());
        ::close(fd);
        return error;
    }
    set_nonblocking(fd);
    impl->listener = fd;
    impl->io = std::thread([state = impl.get()] { state->serve(); });
    return std::unique_ptr<Server>(new Server(std::move(impl)));
}

void Server::stop() {
    impl_->stopping = true;
    impl_->poke();
}

void Server::run() {
    Impl& s = *impl_;
    s.engine.bind_thread();
    while (!s.stopping) {
        {
            std::unique_lock guard(s.mutex);
            // Bounded, so that stop() from a signal handler is noticed.
            auto until = Clock::now() + std::chrono::milliseconds(100);
            if (const auto next = s.engine.next_wakeup(); next && *next < until) until = *next;
            s.ready.wait_until(guard, until, [&] { return !s.work.empty() || s.stopping.load(); });
        }
        // The tick boundary. Commands get a slice, then simulation gets its turn again.
        s.engine.advance(Clock::now());
        const auto slice = Clock::now() + std::chrono::milliseconds(8);
        do {
            Work item;
            {
                const std::lock_guard guard(s.mutex);
                if (s.work.empty()) break;
                item = s.work.pop();
            }
            if (item.disconnect) {
                s.engine.disconnect(item.connection);
                continue;
            }
            // Rendering answers later, from its own thread, and meanwhile the next command runs.
            s.engine.submit(item.connection, item.request, item.cancel.get(),
                            [mailbox = s.mailbox, connection = item.connection, cancel = item.cancel, key = item.key,
                             bytes = item.bytes](Json body) {
                const std::lock_guard open(mailbox->mutex);
                if (!mailbox->server) return;
                {
                    const std::lock_guard guard(mailbox->server->mutex);
                    mailbox->server->responses.push_back(
                        {.connection = connection, .body = std::move(body), .key = key, .bytes = bytes});
                }
                mailbox->server->poke();
            });
        } while (Clock::now() < slice && !s.stopping);
    }
}

}  // namespace aether::nexus
