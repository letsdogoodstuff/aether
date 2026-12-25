#pragma once

// One side of one connection, without the socket: what arrives goes in, frames come out, and what is to be sent collects.
// First the Noise handshake under the key of the room code, then everything in Noise's transport messages; each message on
// the wire has its length before it, two bytes, the larger first. Everything that arrives is untrusted, before admission
// and after it.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "aether/net/noise.h"

namespace aether::net {

inline constexpr std::size_t kMostUnadmitted = 1024;  // bytes of a frame before the player is at the table
inline constexpr std::size_t kMostReason = 200;

bool valid_utf8(std::string_view text);
// A name or a reason from elsewhere: valid UTF-8 without control characters, and without the characters that are not
// seen or that turn the direction of writing. A name is never empty. It proves nothing about who sent it.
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
        std::string who;  // of a hello: what stands for the player's key at this table (noise.h)
    };

    // `most_message`: bytes of what a player at the table may send in one message.
    // `table`: the hash of the table's id (table_hash), which the player is told.
    static Link host_side(const Key& key, std::size_t most_message = std::size_t{4} << 20, const Key& table = {}) {
        Link link(true, key);
        link.most_ = most_message;
        link.table_ = table;
        return link;
    }
    // Its first handshake message waits to be sent; the third and the hello follow once the host has answered. `identity`:
    // the player's secret; without one, somebody new.
    static Link player_side(const Key& key, std::string_view name, const Key* identity = nullptr);
    // At the host, once secured: who the player is (who_of their key at this table).
    const std::string& who() const { return who_; }

    void receive(std::string_view bytes) {
        if (broken_.empty()) wire_ += bytes;
    }
    // The next frame that has arrived whole. Nothing when there is none, or once broken() says why the connection must end.
    std::optional<Got> next();
    const std::string& broken() const { return broken_; }

    // At the host, after hello.
    void admit(std::uint32_t peer, std::string_view host_name);
    bool admitted() const { return admitted_; }
    // The handshake is done.
    bool secured() const { return secured_; }
    // The other side has shown that it has the room code: at the host from the first message on, before it is secured.
    bool shown() const { return secured_ || (handshake_ && handshake_->step() > 0 && host_); }
    // Forgets what waits to be sent.
    void discard_pending() {
        out_.clear();
        sent_ = 0;
    }

    void say(Kind kind, std::string_view body = {});
    // For tests: `plain`, whatever it is, sealed and appended to what is pending; returns and removes all of that.
    std::string seal_as_it_is(std::string_view plain);
    // What waits to be sent; the owner takes from its front with sent().
    std::string_view pending() const { return std::string_view(out_).substr(sent_); }
    void sent(std::size_t bytes);

private:
    Link(bool host, const Key& key) : host_(host) { handshake_.emplace(!host, key, kPrologue); }
    static constexpr std::string_view kPrologue = "aether table\x02";  // another version of the protocol finds no table
    void record(std::string_view message);
    // Takes one Noise message off the wire; false while there is not a whole one.
    bool unseal();

    bool host_, admitted_ = false, greeted_ = false, secured_ = false;
    std::optional<Handshake> handshake_;  // until it is done: then its keys are gone
    bool short_ = false;                  // the last message was not full, so it had to end a frame
    std::size_t most_ = std::size_t{4} << 20;
    Cipher seal_, open_;
    Key table_{}, identity_{};  // the host's table; the player's own secret, until it has been used
    std::string who_;
    std::string name_;  // a player's, until it can be said
    std::string wire_, in_, out_, broken_;  // wire_: as it arrived; in_: what was in it
    std::size_t wire_read_ = 0, read_ = 0, sent_ = 0;
};

}  // namespace aether::net
