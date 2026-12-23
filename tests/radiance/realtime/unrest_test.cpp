// When the image may forget its long average: at a switch, but not all the time under light that never rests.
#include <cmath>
#include <cstdint>
#include <vector>

#include "gpu.h"
#include "unrest.h"

using aether::radiance::Unrest;
using Kind = Unrest::Kind;
namespace {

// The frames in which something counts as a switch. `changes(frame, unrest)` tells what changes in a frame and returns whether one of them is one.
template <class F>
std::vector<std::uint32_t> switches(std::uint32_t frames, F changes) {
    Unrest unrest;
    std::vector<std::uint32_t> out;
    for (std::uint32_t f = 1; f <= frames; ++f) {
        const bool rested = unrest.settle(f);
        if (changes(f, unrest) || rested) out.push_back(f);
    }
    return out;
}
using Frames = std::vector<std::uint32_t>;
bool either(bool a, bool b) { return a || b; }  // both happen

}  // namespace

TEST_CASE("a light that changes in every frame is a switch once, and once more when it comes to rest") {
    CHECK(switches(400, [](std::uint32_t f, Unrest& u) { return f <= 100 && u.stir(Kind::light, 7, 0.1f, f); }) == Frames{1, 109});
    CHECK(switches(400, [](std::uint32_t f, Unrest& u) { return u.stir(Kind::sun, 0, 0.002f, f); }) == Frames{1});
    // Many of them, each in every third frame.
    const auto many = switches(300, [](std::uint32_t f, Unrest& u) {
        bool any = false;
        for (std::uint32_t lamp = 0; lamp < 50; ++lamp)
            if ((f + lamp) % 3 == 0) any |= u.stir(Kind::light, lamp, 0.1f, f);
        return any;
    });
    CHECK(many == Frames{1, 2, 3});
}

TEST_CASE("a switch stays one beside a light that never rests, and so does one of that light itself") {
    CHECK(switches(200, [](std::uint32_t f, Unrest& u) { return either(u.stir(Kind::sun, 0, 0.002f, f), f == 90 && u.stir(Kind::light, 7, 1, f)); }) == Frames{1, 90});
    const auto flickers = [](std::uint32_t f, Unrest& u) { return f <= 90 && u.stir(Kind::light, 7, f == 90 ? 1 : 0.2f * std::abs(std::sin(static_cast<float>(f) * 0.6f)), f); };
    CHECK(switches(200, flickers) == Frames{1, 90, 99});
    // On and off twice a second: every time.
    CHECK(switches(100, [](std::uint32_t f, Unrest& u) { return f % 30 == 0 && u.stir(Kind::light, 7, 1, f); }) == Frames{30, 60, 90});
    // Two materials that change in the same frame are one switch.
    CHECK(switches(100, [](std::uint32_t f, Unrest& u) { return f == 5 && either(u.stir(Kind::glow, 0, 0.1f, f), u.stir(Kind::glow, 0, 0.1f, f)); }) == Frames{5});
}

TEST_CASE("a sky that goes on changing after the sun has stopped is waited for") {
    // The renderer blends its sky over 12 frames. By how much it changes is not known.
    const auto day = [](std::uint32_t f, Unrest& u) { return either(f <= 100 && u.stir(Kind::sun, 0, 0.002f, f), f <= 112 && u.stir(Kind::sky, 0, 1, f)); };
    CHECK(switches(300, day) == Frames{1, 109, 121});
}
