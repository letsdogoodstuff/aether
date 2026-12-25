#include "aether/net/link.h"

#include <algorithm>
#include <charconv>
#include <tuple>
#include <utility>

#include "aether/net/session.h"

namespace aether::net {
namespace {

// A frame is its length (32 bits, least byte first, without itself), one byte of kind, and the body.
constexpr std::size_t kMostPlain = 65535 - 16;  // of one Noise message
// The three handshake messages: a key and a tag; a key, the table's id and a tag; a sealed key and a tag.
constexpr std::size_t kHandshake[]{48, 80, 64};

void put32(std::string& out, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) out += static_cast<char>(v >> (8 * i) & 255);
}

std::uint32_t get32(std::string_view in) {
    std::uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= std::uint32_t{static_cast<unsigned char>(in[static_cast<std::size_t>(i)])} << (8 * i);
    return v;
}

}  // namespace

bool valid_utf8(std::string_view text) {
    for (std::size_t i = 0; i < text.size();) {
        const auto first = static_cast<unsigned char>(text[i]);
        if (first < 0x80) {
            ++i;
            continue;
        }
        const std::size_t length = first >= 0xf0 ? 4 : first >= 0xe0 ? 3 : 2;
        if (first < 0xc2 || first > 0xf4 || i + length > text.size()) return false;
        std::uint32_t code = first & (0x7fu >> length);
        for (std::size_t k = 1; k < length; ++k) {
            const auto next = static_cast<unsigned char>(text[i + k]);
            if ((next & 0xc0) != 0x80) return false;
            code = code << 6 | (next & 0x3fu);
        }
        if ((length == 3 && (code < 0x800 || (code >= 0xd800 && code <= 0xdfff))) || (length == 4 && (code < 0x10000 || code > 0x10ffff))) return false;
        i += length;
    }
    return true;
}

bool plain_text(std::string_view text) {
    if (!valid_utf8(text)) return false;
    for (std::size_t i = 0; i < text.size();) {
        const auto first = static_cast<unsigned char>(text[i]);
        const std::size_t length = first >= 0xf0 ? 4 : first >= 0xe0 ? 3 : first >= 0x80 ? 2 : 1;
        std::uint32_t code = length == 1 ? first : first & (0x7fu >> length);
        for (std::size_t k = 1; k < length; ++k) code = code << 6 | (static_cast<unsigned char>(text[i + k]) & 0x3fu);
        i += length;
        // Controls (C0, DEL, C1), what takes no room, and what turns the direction of writing.
        if (code < 0x20 || (code >= 0x7f && code <= 0x9f) || code == 0xad || code == 0x61c || code == 0x180e || (code >= 0x200b && code <= 0x200f) ||
            (code >= 0x2028 && code <= 0x202e) || (code >= 0x2060 && code <= 0x2069) || code == 0xfeff)
            return false;
    }
    return true;
}

std::optional<Address> split_address(std::string_view text, std::uint16_t port) {
    std::string_view host = text, number;
    if (text.starts_with('[')) {
        const std::size_t end = text.find(']');
        if (end == std::string_view::npos) return std::nullopt;
        host = text.substr(1, end - 1);
        const std::string_view rest = text.substr(end + 1);
        if (!rest.empty() && (rest.size() < 2 || rest[0] != ':')) return std::nullopt;
        if (!rest.empty()) number = rest.substr(1);
    } else if (const std::size_t colon = text.find(':'); colon != std::string_view::npos && colon == text.rfind(':')) {
        host = text.substr(0, colon);
        number = text.substr(colon + 1);
        if (number.empty()) return std::nullopt;
    }
    if (!number.empty()) {
        const auto [end, error] = std::from_chars(number.data(), number.data() + number.size(), port);
        if (error != std::errc{} || end != number.data() + number.size() || port == 0) return std::nullopt;
    }
    if (host.empty()) return std::nullopt;
    return Address{std::string(host), port};
}

bool near_address(std::string_view address) {
    if (address.find(':') != std::string_view::npos) {
        // ::1 and, as accept_tcp tells connections apart, its /64; link-local fe80::/10; unique local fc00::/7.
        if (address == "::1" || address == "::") return true;
        const auto starts = [&](std::string_view a, std::string_view b) {
            return address.size() > 4 && address[4] == ':' && (address.substr(0, a.size()) == a || address.substr(0, b.size()) == b);
        };
        return starts("fc", "fd") || starts("fe8", "fe9") || starts("fea", "feb");
    }
    std::uint32_t part[4]{};
    const char* at = address.data();
    const char* const end = at + address.size();
    for (int i = 0; i < 4; ++i) {
        if (i && (at == end || *at++ != '.')) return false;
        const auto [next, error] = std::from_chars(at, end, part[i]);
        if (error != std::errc{} || next == at || part[i] > 255) return false;
        at = next;
    }
    if (at != end) return false;
    const auto [a, b] = std::pair{part[0], part[1]};
    return a == 127 || a == 10 || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168) || (a == 169 && b == 254) || (a == 100 && b >= 64 && b <= 127);
}

bool near_through(std::string_view from, std::string_view local, std::span<const Adapter> adapters) {
    const auto shared = [](std::string_view a) {
        unsigned second = 0;
        return a.starts_with("100.") && std::from_chars(a.data() + 4, a.data() + a.size(), second).ec == std::errc{} && second >= 64 && second <= 127;
    };
    if (!near_address(from)) return false;
    if (!shared(from)) return true;
    if (!shared(local)) return false;
    return std::ranges::any_of(adapters, [&](const Adapter& a) {
        const bool tunnel = a.name.starts_with("utun") || a.name.starts_with("tailscale") || a.name == "Tailscale";
        return tunnel && std::ranges::find(a.addresses, local) != a.addresses.end();
    });
}

Link Link::player_side(const Key& key, std::string_view name, const Key* identity) {
    Link link(false, key);
    link.identity_ = identity ? *identity : make_identity();
    link.name_ = name.empty() ? std::string_view("player") : name.substr(0, kMostName);
    link.record(link.handshake_->write({}));
    return link;
}

void Link::record(std::string_view message) {
    out_ += static_cast<char>(message.size() >> 8);
    out_ += static_cast<char>(message.size() & 255);
    out_ += message;
}

void Link::say(Kind kind, std::string_view body) {
    if (!secured_) return;  // there is nothing to say it under
    std::string frame;
    frame.reserve(body.size() + 5);
    put32(frame, static_cast<std::uint32_t>(body.size() + 1));
    frame += static_cast<char>(kind);
    frame += body;
    for (std::size_t from = 0; from < frame.size(); from += kMostPlain) record(seal_.encrypt(std::string_view(frame).substr(from, kMostPlain)));
}

std::string Link::seal_as_it_is(std::string_view plain) {
    out_.erase(0, sent_);
    sent_ = 0;
    for (std::size_t from = 0; from < plain.size(); from += kMostPlain) record(seal_.encrypt(plain.substr(from, kMostPlain)));
    return std::exchange(out_, {});
}

bool Link::unseal() {
    const auto whole = [this] {
        wire_.erase(0, wire_read_);
        wire_read_ = 0;
        return false;
    };
    const std::string_view left = std::string_view(wire_).substr(wire_read_);
    if (left.size() < 2) return whole();
    const std::size_t size = std::size_t{static_cast<unsigned char>(left[0])} << 8 | static_cast<unsigned char>(left[1]);
    if (!secured_ && size != kHandshake[handshake_->step()]) {
        broken_ = "not the handshake";
        return false;
    }
    if (left.size() - 2 < size) return whole();
    const std::string_view message = left.substr(2, size);
    wire_read_ += 2 + size;
    if (!secured_) {
        const auto payload = handshake_->read(message);
        // Only the host's message carries anything: which table this is.
        if (!payload || payload->size() != (host_ ? 0 : table_.size())) {
            broken_ = "the handshake failed";
            return false;
        }
        if (host_ && !handshake_->done()) {
            const std::string_view table(reinterpret_cast<const char*>(table_.data()), table_.size());
            record(handshake_->write(table));
            return true;
        }
        if (!host_) {
            std::copy(payload->begin(), payload->end(), table_.begin());
            handshake_->set_static(player_secret(identity_, table_));
            wipe(identity_);
            record(handshake_->write({}));
        }
        if (!handshake_->done()) {
            broken_ = "the handshake failed";
            return false;
        }
        if (host_) who_ = who_of(handshake_->remote_static());
        std::tie(seal_, open_) = handshake_->split();
        handshake_.reset();
        secured_ = true;
        if (!host_) say(Kind::hello, name_);
        return true;
    }
    const auto plain = open_.decrypt(message);
    if (!plain) {
        broken_ = "a message that the other side did not send";
        return false;
    }
    // The sender fills each message or ends its frame with it (say). Anything else would make the reader work on
    // messages that carry next to nothing.
    if (plain->empty()) {
        broken_ = "an empty message";
        return false;
    }
    short_ = plain->size() != kMostPlain;
    in_ += *plain;
    return true;
}

void Link::sent(std::size_t bytes) {
    sent_ += bytes;
    if (sent_ == out_.size()) {
        out_.clear();
        sent_ = 0;
    } else if (sent_ > std::size_t{1} << 20) {
        out_.erase(0, sent_);
        sent_ = 0;
    }
}

void Link::admit(std::uint32_t peer, std::string_view host_name) {
    std::string body;
    put32(body, peer);
    body += host_name.empty() ? std::string_view("host") : host_name.substr(0, kMostName);
    say(Kind::welcome, body);
    admitted_ = true;
}

std::optional<Link::Got> Link::next() {
    const auto wrong = [this](const char* why) -> std::optional<Got> {
        broken_ = why;
        wire_.clear();
        wire_read_ = 0;
        in_.clear();
        read_ = 0;
        return std::nullopt;
    };
    const auto rest = [this] {  // nothing whole is left: the front that was read goes
        in_.erase(0, read_);
        read_ = 0;
        return std::optional<Got>{};
    };
    if (!broken_.empty()) return std::nullopt;
    std::size_t size = 0;
    // Noise messages are opened until there is a whole frame, and no further.
    for (;;) {
        const std::string_view have = std::string_view(in_).substr(read_);
        if (secured_ && have.size() >= 4) {
            size = get32(have);
            // Judged by its length before any of it is waited for.
            if (size == 0 || size - 1 > (admitted_ ? kMostMessage : kMostUnadmitted)) return wrong("a frame of a length that cannot be");
            if (host_ && admitted_ && size - 1 > most_) return wrong("a message longer than this table takes");
            if (short_ && have.size() != 4 + size) return wrong("a message cut into pieces");
            if (have.size() - 4 >= size) break;
        } else if (short_ && !have.empty()) {
            return wrong("a message cut into pieces");
        }
        if (!unseal()) return broken_.empty() ? rest() : wrong(broken_.c_str());
    }
    const std::string_view left = std::string_view(in_).substr(read_);
    const auto kind = static_cast<Kind>(left[4]);
    std::string_view body = left.substr(5, size - 1);
    read_ += 4 + size;
    Got got{.kind = kind};
    switch (kind) {
    case Kind::hello:
        if (!host_ || admitted_ || greeted_) return wrong("a greeting out of turn");
        if (body.empty() || body.size() > kMostName || !plain_text(body)) return wrong("a name that cannot be");
        greeted_ = true;
        got.name = body;
        got.who = who_;
        break;
    case Kind::welcome:
        if (host_ || admitted_ || body.size() < 4) return wrong("a welcome out of turn");
        got.peer = get32(body);
        body.remove_prefix(4);
        if (got.peer <= kHost || body.empty() || body.size() > kMostName || !plain_text(body)) return wrong("a welcome that cannot be");
        got.name = body;
        admitted_ = true;
        break;
    case Kind::refuse:
        if (host_ || admitted_ || body.size() > kMostReason || !plain_text(body)) return wrong("a refusal that cannot be");
        got.data = body;
        break;
    case Kind::text:
        if (!admitted_ || !valid_utf8(body)) return wrong("text that cannot be");
        got.data = body;
        break;
    case Kind::bytes:
        if (!admitted_) return wrong("a message before the greeting");
        got.data = body;
        break;
    case Kind::bye:
        if (body.size() > kMostReason || !plain_text(body)) return wrong("a farewell that cannot be");
        got.data = body;
        break;
    case Kind::ping:
        if (!body.empty()) return wrong("a ping that cannot be");
        break;
    default: return wrong("a kind of frame that is not known");
    }
    return got;
}

}  // namespace aether::net
