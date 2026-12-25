#pragma once

// Noise_XNpsk0_25519_ChaChaPoly_SHA256 of the Noise Protocol Framework, revision 34 (https://noiseprotocol.org/noise.html),
// on libsodium's primitives. The pre-shared key comes from the room code; the player's static key is who they are
// (aether/net/link.h). NNpsk0 and XNpsk3 are there for the published test vectors, which between them cover every step of
// XNpsk0.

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

// The messages: `psk, e` from the one who begins (a player), `e, ee` in answer, then `s, se` from the player again.
class Handshake {
public:
    enum class Pattern : std::uint8_t { xn_psk0, nn_psk0, xn_psk3 };

    // `ephemeral` is for the published test vectors alone; without it a new key is made.
    Handshake(bool initiator, const Key& psk, std::string_view prologue, const Key* ephemeral = nullptr, Pattern pattern = Pattern::xn_psk0);
    Handshake(const Handshake&) = default;
    Handshake& operator=(const Handshake&) = default;
    ~Handshake();

    // The next message; only in one's turn.
    std::string write(std::string_view payload);
    // Its payload; nothing if it is not what the other side of this key would have sent. It is over then.
    std::optional<std::string> read(std::string_view message);
    bool done() const { return step_ == messages(); }
    int step() const { return step_; }  // messages written and read so far
    // The initiator's own secret, before it writes the third message.
    void set_static(const Key& secret) { s_ = secret; }
    // At the responder, once done: the initiator's public key, of which they have proved that they hold the secret.
    const Key& remote_static() const { return remote_static_; }
    // Once done: to send with and to receive with.
    std::pair<Cipher, Cipher> split() const;
    const Key& hash() const { return h_; }

private:
    void mix_hash(std::string_view data);
    void mix_key(std::string_view material);
    void mix_key_and_hash(std::string_view material);
    std::string encrypt_and_hash(std::string_view plain);
    std::optional<std::string> decrypt_and_hash(std::string_view sealed);
    bool mix_shared(const Key& secret, const Key& their);
    int messages() const { return pattern_ == Pattern::nn_psk0 ? 2 : 3; }

    Pattern pattern_;
    bool initiator_, failed_ = false, has_key_ = false;
    int step_ = 0;
    Key psk_{}, h_{}, ck_{}, e_{}, e_public_{}, remote_{}, s_{}, remote_static_{};
    Cipher cipher_;
};

// Who a player is at one table (the host keeps it; see docs/architecture/network.md). The player keeps one secret; the key
// shown at a table is made from it and the table's id, so two tables cannot tell that they see the same person.
Key make_identity();                      // random: a new player
std::string make_table_id();              // random: a new table
Key table_hash(std::string_view id);      // what goes over the wire for a table's id
Key player_secret(const Key& identity, const Key& table);
Key public_of(const Key& secret);
std::string who_of(const Key& public_key);  // 32 characters that stand for the key

// Overwrites a secret and empties it.
void wipe(std::string& secret);
void wipe(Key& secret);  // to zeros
// A new room code: 16 characters of 32, without 0, O, 1 and I, so 80 bits; in groups of four.
std::string make_room_code();
// The key of a code as it was typed or pasted (either case, spaces and dashes as they come); nothing if it is none.
std::optional<Key> key_of_room_code(std::string_view code);

}  // namespace aether::net
