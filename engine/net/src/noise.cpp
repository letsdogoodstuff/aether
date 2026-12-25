#include "aether/net/noise.h"

#include <cstdlib>
#include <utility>
#include <vector>

#include <sodium.h>

namespace aether::net {
namespace {

constexpr std::string_view kName = "Noise_NNpsk0_25519_ChaChaPoly_SHA256";
constexpr std::string_view kAlphabet = "23456789ABCDEFGHJKLMNPQRSTUVWXYZ";
constexpr std::size_t kCodeLength = 16, kTag = crypto_aead_chacha20poly1305_ietf_ABYTES;
static_assert(kAlphabet.size() == 32);

void ready() {
    // Without it there is no random number to be had, and nothing to fall back on.
    static const bool is = sodium_init() >= 0;
    if (!is) std::abort();
}

const unsigned char* bytes(std::string_view text) { return reinterpret_cast<const unsigned char*>(text.data()); }
unsigned char* bytes(std::string& text) { return reinterpret_cast<unsigned char*>(text.data()); }
std::string_view view(const Key& key) { return {reinterpret_cast<const char*>(key.data()), key.size()}; }

Key sha256(std::string_view one, std::string_view two = {}) {
    crypto_hash_sha256_state state;
    crypto_hash_sha256_init(&state);
    crypto_hash_sha256_update(&state, bytes(one), one.size());
    crypto_hash_sha256_update(&state, bytes(two), two.size());
    Key out;
    crypto_hash_sha256_final(&state, out.data());
    return out;
}

Key hmac(const Key& key, std::string_view one, std::string_view two = {}) {
    crypto_auth_hmacsha256_state state;
    crypto_auth_hmacsha256_init(&state, key.data(), key.size());
    crypto_auth_hmacsha256_update(&state, bytes(one), one.size());
    crypto_auth_hmacsha256_update(&state, bytes(two), two.size());
    Key out;
    crypto_auth_hmacsha256_final(&state, out.data());
    sodium_memzero(&state, sizeof(state));
    return out;
}

// HKDF as section 4.3 has it.
std::array<Key, 3> hkdf(const Key& chaining, std::string_view material) {
    const Key temporary = hmac(chaining, material);
    std::array<Key, 3> out;
    out[0] = hmac(temporary, "\x01");
    out[1] = hmac(temporary, view(out[0]), "\x02");
    out[2] = hmac(temporary, view(out[1]), "\x03");
    return out;
}

std::array<unsigned char, 12> nonce_of(std::uint64_t number) {
    std::array<unsigned char, 12> out{};
    for (std::size_t i = 0; i < 8; ++i) out[4 + i] = static_cast<unsigned char>(number >> (8 * i));
    return out;
}

}  // namespace

Cipher::~Cipher() { sodium_memzero(key_.data(), key_.size()); }

std::string Cipher::encrypt(std::string_view plain, std::string_view associated) {
    std::string out(plain.size() + kTag, '\0');
    const auto nonce = nonce_of(number_++);
    crypto_aead_chacha20poly1305_ietf_encrypt(bytes(out), nullptr, bytes(plain), plain.size(), bytes(associated), associated.size(), nullptr,
                                              nonce.data(), key_.data());
    return out;
}

std::optional<std::string> Cipher::decrypt(std::string_view sealed, std::string_view associated) {
    if (sealed.size() < kTag) return std::nullopt;
    std::string out(sealed.size() - kTag, '\0');
    const auto nonce = nonce_of(number_);
    if (crypto_aead_chacha20poly1305_ietf_decrypt(bytes(out), nullptr, nullptr, bytes(sealed), sealed.size(), bytes(associated),
                                                  associated.size(), nonce.data(), key_.data()) != 0)
        return std::nullopt;
    ++number_;
    return out;
}

Handshake::Handshake(bool initiator, const Key& psk, std::string_view prologue, const Key* ephemeral) : initiator_(initiator), psk_(psk) {
    ready();
    // The name is longer than a hash, so it is hashed (section 5.2).
    h_ = sha256(kName);
    ck_ = h_;
    mix_hash(prologue);
    if (ephemeral) e_ = *ephemeral;
    has_key_ = ephemeral != nullptr;
}

Handshake::~Handshake() {
    for (Key* key : {&psk_, &ck_, &e_}) sodium_memzero(key->data(), key->size());
}

void Handshake::mix_hash(std::string_view data) { h_ = sha256(view(h_), data); }

void Handshake::mix_key(std::string_view material) {
    const auto out = hkdf(ck_, material);
    ck_ = out[0];
    cipher_ = Cipher(out[1]);
}

void Handshake::mix_key_and_hash(std::string_view material) {
    const auto out = hkdf(ck_, material);
    ck_ = out[0];
    mix_hash(view(out[1]));
    cipher_ = Cipher(out[2]);
}

std::string Handshake::encrypt_and_hash(std::string_view plain) {
    std::string out = cipher_.encrypt(plain, view(h_));
    mix_hash(out);
    return out;
}

std::string Handshake::write(std::string_view payload) {
    if (failed_ || step_ != (initiator_ ? 0 : 1)) return {};
    if (step_ == 0) mix_key_and_hash(view(psk_));
    // Made only now: a host does this work for nobody whose first message did not pass.
    if (!has_key_) randombytes_buf(e_.data(), e_.size());
    has_key_ = true;
    crypto_scalarmult_curve25519_base(e_public_.data(), e_.data());
    std::string out(view(e_public_));
    mix_hash(out);
    mix_key(out);  // as `e` does wherever a pre-shared key is used (section 9.2)
    if (step_ == 1) {
        Key shared;
        if (crypto_scalarmult_curve25519(shared.data(), e_.data(), remote_.data()) != 0) {
            failed_ = true;
            return {};
        }
        mix_key(view(shared));
        sodium_memzero(shared.data(), shared.size());
    }
    out += encrypt_and_hash(payload);
    ++step_;
    return out;
}

std::optional<std::string> Handshake::read(std::string_view message) {
    const auto wrong = [this] {
        failed_ = true;
        return std::optional<std::string>{};
    };
    if (failed_ || step_ != (initiator_ ? 1 : 0) || message.size() < remote_.size() + kTag) return wrong();
    if (step_ == 0) mix_key_and_hash(view(psk_));
    const std::string_view their = message.substr(0, remote_.size());
    std::copy(their.begin(), their.end(), remote_.begin());
    mix_hash(their);
    mix_key(their);
    if (step_ == 1) {
        Key shared;
        if (crypto_scalarmult_curve25519(shared.data(), e_.data(), remote_.data()) != 0) return wrong();
        mix_key(view(shared));
        sodium_memzero(shared.data(), shared.size());
    }
    const std::string_view sealed = message.substr(remote_.size());
    auto payload = cipher_.decrypt(sealed, view(h_));
    if (!payload) return wrong();
    mix_hash(sealed);
    ++step_;
    return payload;
}

std::pair<Cipher, Cipher> Handshake::split() const {
    const auto out = hkdf(ck_, {});
    const Cipher first(out[0]), second(out[1]);
    return initiator_ ? std::pair{first, second} : std::pair{second, first};
}

void wipe(std::string& secret) {
    sodium_memzero(secret.data(), secret.size());
    secret.clear();
}

std::string make_room_code() {
    ready();
    std::string out;
    for (std::size_t i = 0; i < kCodeLength; ++i) {
        if (i && i % 4 == 0) out += '-';
        out += kAlphabet[randombytes_uniform(static_cast<std::uint32_t>(kAlphabet.size()))];
    }
    return out;
}

std::optional<Key> key_of_room_code(std::string_view code) {
    ready();
    std::string plain;
    for (char c : code) {
        if (c == ' ' || c == '-' || c == '\t' || c == '\r' || c == '\n') continue;
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        if (kAlphabet.find(c) == std::string_view::npos || plain.size() == kCodeLength) return std::nullopt;
        plain += c;
    }
    if (plain.size() != kCodeLength) return std::nullopt;
    return sha256("aether room code\x01", plain);
}

}  // namespace aether::net
