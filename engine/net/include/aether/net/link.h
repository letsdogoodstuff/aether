#pragma once

// One side of one connection, without the socket: what arrives goes in, frames come out, and what is to be sent collects.
// Everything that arrives is untrusted, before admission and after it.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace aether::net {

inline constexpr std::size_t kMostUnadmitted = 1024;  // bytes of a frame before the player is at the table
inline constexpr std::size_t kMostReason = 200;

bool valid_utf8(std::string_view text);
// A name or a reason from elsewhere: valid UTF-8 without control characters.
bool plain_text(std::string_view text);

class Link {
public:
    enum class Kind : std::uint8_t {
        hello = 1,  // a player asks for a seat: `name`
        welcome,    // the host gives it: `peer`, `name`
        refuse,     // or not: `data` says why
        text,
        bytes,
        bye,  // `data` says why
        ping,
    };
    struct Got {
        Kind kind = Kind::ping;
        std::uint32_t peer = 0;
        std::string name, data;
    };

    static Link host_side() { return Link(true); }
    static Link player_side(std::string_view name);  // its hello waits to be sent

    void receive(std::string_view bytes) {
        if (broken_.empty()) in_ += bytes;
    }
    // The next frame that has arrived whole. Nothing when there is none, or once broken() says why the connection must end.
    std::optional<Got> next();
    const std::string& broken() const { return broken_; }

    // At the host, after hello.
    void admit(std::uint32_t peer, std::string_view host_name);
    bool admitted() const { return admitted_; }

    void say(Kind kind, std::string_view body = {});
    // What waits to be sent; the owner takes from its front with sent().
    std::string_view pending() const { return std::string_view(out_).substr(sent_); }
    void sent(std::size_t bytes);

private:
    explicit Link(bool host) : host_(host) {}
    bool host_, admitted_ = false, greeted_ = false;
    std::string in_, out_, broken_;
    std::size_t read_ = 0, sent_ = 0;
};

}  // namespace aether::net
