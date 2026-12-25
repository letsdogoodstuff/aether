#include "record.h"

#include <cfloat>
#include <cmath>
#include <cstring>
#include <set>
#include <tuple>

namespace aether::physics {
namespace {

constexpr std::uint32_t kNone = 0xffffffffu;
constexpr std::uint32_t kNoBody = 0x80000000u;  // the bit that no body's id has
constexpr std::uint32_t kMostCached = 65536;  // body pairs, and manifolds: what the contact cache was made for
constexpr std::uint32_t kMostContactPoints = 4;
constexpr std::uint32_t kMostHits = 256;      // of a character
constexpr float kBound = 1e9f;                // of any position, velocity or impulse

// Reads forwards only; after the first thing that is wrong, everything reads as zero and nothing is good.
struct Cursor {
    std::string_view rest;
    bool good = true;

    template <class T>
    T value() {
        T out{};
        if (!good || rest.size() < sizeof out) {
            good = false;
            return out;
        }
        std::memcpy(&out, rest.data(), sizeof out);
        rest.remove_prefix(sizeof out);
        return out;
    }
    void require(bool holds) { good = good && holds; }
    std::uint32_t whole() { return value<std::uint32_t>(); }
    std::uint32_t count(std::uint32_t most) {
        const std::uint32_t n = whole();
        require(n <= most);
        return good ? n : 0;
    }
    bool flag() {
        const auto byte = value<std::uint8_t>();
        require(byte <= 1);
        return byte == 1;
    }
    float number(float bound = kBound) {
        const float f = value<float>();
        require(std::isfinite(f) && std::abs(f) <= bound);
        return good ? f : 0;
    }
    void numbers(int n, float bound = kBound) {
        for (int i = 0; i < n; ++i) number(bound);
    }
    // A direction or a rotation: of length one, or what is made from it is not.
    void unit(int n) {
        float square = 0;
        for (int i = 0; i < n; ++i) {
            const float f = number(2);
            square += f * f;
        }
        require(square > 0.9f && square < 1.1f);
    }
    void skip(std::size_t n) {
        require(rest.size() >= n);
        if (good) rest.remove_prefix(n);
    }
};

}  // namespace

bool well_formed(std::string_view record, std::span<const RecordedBody> bodies, std::size_t characters, float gravity) {
    Cursor in{record};
    std::set<std::uint32_t> ids;
    for (const RecordedBody& b : bodies) ids.insert(b.id);
    const auto known = [&](std::uint32_t id) { in.require(ids.contains(id)); };
    // What a character met may have gone since: Jolt looks for the body by its whole id before it does anything with it.
    const auto met = [&](std::uint32_t id) { in.require((id & kNoBody) == 0); };

    in.require(in.value<std::uint8_t>() == 15);  // everything Jolt can save
    in.require(in.number(1) >= 0);               // the last step's length
    in.require(in.number() == 0 && in.number() == -gravity && in.number() == 0);

    in.require(in.whole() == bodies.size());
    for (const RecordedBody& b : bodies) {
        if (!in.good) break;
        in.require(in.whole() == b.id);
        const bool active = in.flag();
        in.require(b.moves || !active);
        in.numbers(3);  // position
        in.unit(4);     // rotation
        if (!b.moves) continue;
        in.numbers(12);  // velocities, force, torque
        // What tells when it may sleep is set when a body wakes; of one that never has, it is whatever was in memory.
        if (active) {
            in.numbers(12);
            in.require(in.number() >= 0);
        } else {
            in.skip(12 * sizeof(float) + sizeof(float));
        }
        in.flag();  // may sleep
    }

    std::set<std::tuple<std::uint32_t, std::uint32_t>> pairs;
    std::set<std::tuple<std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t>> manifolds;
    const auto manifold_key = [&](std::uint32_t a, std::uint32_t b) {
        const std::uint32_t body1 = in.whole(), part1 = in.whole(), body2 = in.whole(), part2 = in.whole();
        if (a != kNone) in.require((body1 == a && body2 == b) || (body1 == b && body2 == a));
        known(body1);
        known(body2);
        in.require(manifolds.emplace(body1, part1, body2, part2).second && manifolds.size() <= kMostCached);
    };
    for (std::uint32_t i = 0, n = in.count(kMostCached); i < n && in.good; ++i) {
        const std::uint32_t a = in.whole(), b = in.whole();
        known(a);
        known(b);
        in.require(a != b && pairs.emplace(a, b).second);
        in.numbers(6);  // how the two stood to each other
        for (std::uint32_t j = 0, m = in.count(kMostCached); j < m && in.good; ++j) {
            manifold_key(a, b);
            const std::uint32_t points = in.value<std::uint16_t>();
            in.require(points <= kMostContactPoints);
            in.unit(3);     // normal
            in.numbers(3);  // friction
            for (std::uint32_t k = 0; k < points && in.good; ++k) in.numbers(7);
        }
    }
    for (std::uint32_t i = 0, n = in.count(kMostCached); i < n && in.good; ++i) manifold_key(kNone, kNone);
    in.require(in.whole() == 0);  // constraints: there are none

    for (std::size_t c = 0; c < characters && in.good; ++c) {
        in.require(in.whole() <= 3);  // how it stands
        if (const std::uint32_t ground = in.whole(); ground != kNone) met(ground);
        in.whole();  // which part of the ground
        in.numbers(12);  // ground position, normal, velocity; own position
        in.unit(4);
        in.numbers(4);  // velocity, last step
        in.flag();      // too many hits
        for (std::uint32_t i = 0, n = in.count(kMostHits); i < n && in.good; ++i) {
            met(in.whole());
            in.require(in.whole() == kNone);  // no character meets another but by its body
            in.whole();
            in.numbers(12);
            in.numbers(2, FLT_MAX);  // distance and fraction
            in.require(in.value<std::uint8_t>() <= 2);  // how the other moves
            for (int f = 0; f < 4; ++f) in.flag();
        }
    }
    return in.good && in.rest.empty();
}

}  // namespace aether::physics
