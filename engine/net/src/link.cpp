#include "aether/net/link.h"

#include <charconv>

#include "aether/net/session.h"

namespace aether::net {
namespace {

// A frame is its length (32 bits, least byte first, without itself), one byte of kind, and the body.
constexpr std::string_view kMagic = "AENT\x01";  // the last byte is the version of the protocol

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
    for (const char c : text)
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) return false;
    return valid_utf8(text);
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

Link Link::player_side(std::string_view name) {
    Link link(false);
    std::string body(kMagic);
    body += name.substr(0, kMostName);
    link.say(Kind::hello, body);
    return link;
}

void Link::say(Kind kind, std::string_view body) {
    put32(out_, static_cast<std::uint32_t>(body.size() + 1));
    out_ += static_cast<char>(kind);
    out_ += body;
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
    body += host_name.substr(0, kMostName);
    say(Kind::welcome, body);
    admitted_ = true;
}

std::optional<Link::Got> Link::next() {
    const auto wrong = [this](const char* why) -> std::optional<Got> {
        broken_ = why;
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
    const std::string_view left = std::string_view(in_).substr(read_);
    if (left.size() < 4) return rest();
    const std::size_t size = get32(left);
    // Judged by its length before any of it is waited for.
    if (size == 0 || size - 1 > (admitted_ ? kMostMessage : kMostUnadmitted)) return wrong("a frame of a length that cannot be");
    if (left.size() - 4 < size) return rest();
    const auto kind = static_cast<Kind>(left[4]);
    std::string_view body = left.substr(5, size - 1);
    read_ += 4 + size;
    Got got{.kind = kind};
    switch (kind) {
    case Kind::hello:
        if (!host_ || admitted_ || greeted_) return wrong("a greeting out of turn");
        if (!body.starts_with(kMagic)) return wrong("not this protocol, or another version of it");
        body.remove_prefix(kMagic.size());
        if (body.size() > kMostName || !plain_text(body)) return wrong("a name that cannot be");
        greeted_ = true;
        got.name = body;
        break;
    case Kind::welcome:
        if (host_ || admitted_ || body.size() < 4) return wrong("a welcome out of turn");
        got.peer = get32(body);
        body.remove_prefix(4);
        if (got.peer <= kHost || body.size() > kMostName || !plain_text(body)) return wrong("a welcome that cannot be");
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
