#pragma once

// Noise_NNpsk0_25519_ChaChaPoly_SHA256 of the Noise Protocol Framework, revision 34 (https://noiseprotocol.org/noise.html),
// that pattern and no other, on libsodium's primitives. The pre-shared key comes from the room code.

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace aether::net {

using Key = std::array<unsigned char, 32>;

// One direction after the handshake. The number of the message is the nonce, so none can be left out, repeated or moved.
class Cipher {
public:
    Cipher() = default;
    explicit Cipher(const Key& key) : key_(key) {}
    Cipher(const Cipher&) = default;
    Cipher& operator=(const Cipher&) = default;
    ~Cipher();

    std::string encrypt(std::string_view plain, std::string_view associated = {});
    std::optional<std::string> decrypt(std::string_view sealed, std::string_view associated = {});

private:
    Key key_{};
    std::uint64_t number_ = 0;
};

// The two messages: `psk, e` from the one who begins (a player), `e, ee` in answer.
class Handshake {
public:
    // `ephemeral` is for the published test vectors alone; without it a new key is made.
    Handshake(bool initiator, const Key& psk, std::string_view prologue, const Key* ephemeral = nullptr);
    Handshake(const Handshake&) = default;
    Handshake& operator=(const Handshake&) = default;
    ~Handshake();

    // The next message; only in one's turn.
    std::string write(std::string_view payload);
    // Its payload; nothing if it is not what the other side of this key would have sent. It is over then.
    std::optional<std::string> read(std::string_view message);
    bool done() const { return step_ == 2; }
    // Once done: to send with and to receive with.
    std::pair<Cipher, Cipher> split() const;
    const Key& hash() const { return h_; }

private:
    void mix_hash(std::string_view data);
    void mix_key(std::string_view material);
    void mix_key_and_hash(std::string_view material);
    std::string encrypt_and_hash(std::string_view plain);

    bool initiator_, failed_ = false, has_key_ = false;
    int step_ = 0;
    Key psk_{}, h_{}, ck_{}, e_{}, e_public_{}, remote_{};
    Cipher cipher_;
};

// Overwrites a secret and empties it.
void wipe(std::string& secret);
// A new room code: 16 characters of 32, without 0, O, 1 and I, so 80 bits; in groups of four.
std::string make_room_code();
// The key of a code as it was typed or pasted (either case, spaces and dashes as they come); nothing if it is none.
std::optional<Key> key_of_room_code(std::string_view code);

}  // namespace aether::net
