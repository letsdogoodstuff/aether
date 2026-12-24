#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace aether::assets {

// SHA-256, for content identity: sources are untrusted and must not be able to collide in the cache.
class Sha256 {
public:
    void update(const void* data, std::size_t size);
    void update(std::string_view text) { update(text.data(), text.size()); }
    // Length-prefixed, so that consecutive fields cannot run into one another.
    void field(std::string_view text);
    std::string hex();  // finishes; call once

private:
    void block(const std::uint8_t* p);
    std::array<std::uint32_t, 8> h_{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                    0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::array<std::uint8_t, 64> buffer_{};
    std::uint64_t length_ = 0;
};

// The same of one piece of text.
inline std::string digest_of(std::string_view text) {
    Sha256 hash;
    hash.update(text);
    return hash.hex();
}

// XXH64, a fast checksum against accidental damage.
std::uint64_t xxh64(std::string_view data);

}  // namespace aether::assets
