// Which cells of the cache hear of geometry that moved: a door always, what never rests only for a while.
#include <algorithm>
#include <cstdint>
#include <vector>

#include "gpu.h"
#include "moves.h"

using aether::radiance::Moves;
namespace {

constexpr std::uint32_t kDoor = 3, kBall = 7;
Moves::Box at(float x, float size = 1) { return {{x, 0, 0}, {x + size, size, size}}; }
// How often cells at x are told in frames 1 to `frames`, if each is lit in every frame. `changes(frame, moves)` stirs what moves.
template <class F>
std::vector<std::uint32_t> told(float x, std::uint32_t frames, F changes) {
    Moves moves;
    std::vector<std::uint32_t> out;
    for (std::uint32_t f = 1; f <= frames; ++f) {
        moves.begin(f);
        changes(f, moves);
        CHECK(moves.sweeps().size() <= Moves::kMost);
        for (const Moves::Sweep& s : moves.sweeps())
            if (s.last == f && x > s.box.low[0] - s.reach && x < s.box.high[0] + s.reach) {
                out.push_back(f);
                break;
            }
    }
    return out;
}

}  // namespace

TEST_CASE("at the end of a movement every place that it passed is told, near ones only") {
    const auto slide = [](std::uint32_t f, Moves& m) { if (f <= 60) m.stir(kDoor, at(static_cast<float>(f)), f, true); };
    for (const float x : {1.0f, 30.0f, 61.0f}) {
        const auto frames = told(x, 200, slide);
        REQUIRE(!frames.empty());
        CHECK(frames.back() == 60);
    }
    // A box of 1 m is noticed up to 10 m, however far it went.
    CHECK(told(-8, 200, slide).back() == 60);
    CHECK(told(-12, 200, slide).empty());
    CHECK(told(74, 200, slide).empty());
}

TEST_CASE("what never rests falls silent, and a door beside it is heard") {
    const auto ball = [](std::uint32_t f, Moves& m) { m.stir(kBall, at(f % 2 == 0 ? 0.0f : 0.1f), f, true); };
    const auto alone = told(0, 1000, ball);
    CHECK(alone.size() == Moves::kTire);
    CHECK(alone.back() == Moves::kTire);
    const auto beside = told(0, 1000, [&](std::uint32_t f, Moves& m) {
        ball(f, m);
        if (f >= 500 && f < 530) m.stir(kDoor, at(2 + static_cast<float>(f - 500) * 0.05f), f, true);
    });
    CHECK(beside.size() == Moves::kTire + 30);
    CHECK(beside.back() == 529);
    // A short rest does not refresh it, a long one does.
    const auto pauses = [](std::uint32_t rest) {
        return told(0, 1000, [rest](std::uint32_t f, Moves& m) { if (f <= 200 || (f > 200 + rest && f <= 300 + rest)) m.stir(kBall, at(f % 2 == 0 ? 0.0f : 0.1f), f, true); });
    };
    CHECK(pauses(60).size() == Moves::kTire + 2);  // and each time it comes to rest, see below
    CHECK(pauses(200).size() == Moves::kTire + 1 + 100);
}

TEST_CASE("what moved for long is heard once more where it comes to rest") {
    const auto gate = [](std::uint32_t f, Moves& m) { if (f <= 300) m.stir(kDoor, at(static_cast<float>(f) * 0.1f), f, true); };
    CHECK(told(30, 500, gate).back() == 300 + Moves::kRest);
    CHECK(told(0, 500, gate).back() == Moves::kTire);
}

TEST_CASE("rounding is no movement, however often it comes, and a slow door is one") {
    // As a scene does that computes the place of a thing at rest anew in every frame, or as physics does.
    const auto trembles = [](std::uint32_t f) { return f % 7 == 0 || f % 11 < 2 ? 4.8e-7f : 0.0f; };
    const auto rests = told(0, 2000, [&](std::uint32_t f, Moves& m) { if (trembles(f) != trembles(f - 1)) m.stir(kDoor, at(trembles(f)), f, true); });
    CHECK(rests.size() == 1);  // once, since nothing is known of it before
    CHECK(told(0, 2000, [&](std::uint32_t f, Moves& m) { if (f % 13 == 0) m.stir(kDoor, at(f % 26 == 0 ? 4.8e-7f : 0), f, true); }).size() == 1);
    // Half a minute later it is slammed.
    const auto slams = told(0, 2000, [&](std::uint32_t f, Moves& m) { if (f == 1800 || trembles(f) != trembles(f - 1)) m.stir(kDoor, at((f < 1800 ? 0.0f : 0.5f) + trembles(f)), f, true); });
    CHECK(slams.size() == 2);
    CHECK(slams.back() == 1800);
    // 0.3 mm per frame, for less than two seconds: the last word comes within 1 mm of the end.
    const auto creeps = told(0, 400, [](std::uint32_t f, Moves& m) { if (f <= 100) m.stir(kDoor, at(static_cast<float>(f) * 0.0003f), f, true); });
    CHECK(creeps.size() >= 24);
    CHECK(creeps.back() >= 96);
    // One that never ends falls silent as well. It is heard again when it has been at rest for as long.
    const auto creeps_on = told(0, 2000, [](std::uint32_t f, Moves& m) { if (f <= 1000) m.stir(kDoor, at(static_cast<float>(f) * 0.0001f), f, true); });
    CHECK(creeps_on.size() <= 14);
    CHECK(creeps_on.back() > 1000);
    CHECK(creeps_on.back() <= 1000 + Moves::kTire);
    // What moved for long and trembles at its end is heard there.
    const auto stops = told(0, 600, [&](std::uint32_t f, Moves& m) { if (f <= 300 || trembles(f) != trembles(f - 1)) m.stir(kDoor, at(static_cast<float>(std::min(f, 300u)) * 0.01f + trembles(f)), f, true); });
    CHECK(stops.back() == 300 + Moves::kRest);
    // What bends may do so within the same box.
    CHECK(told(0, 400, [](std::uint32_t f, Moves& m) { if (f <= 100) m.stir(kDoor, at(0), f, false); }).size() == 100);
}

TEST_CASE("a wall that turns clear is heard, all at once or slowly, and a flame whose opacity wavers a little is not") {
    const auto sudden = told(0, 200, [](std::uint32_t f, Moves& m) { if (f == 50) m.fade(kDoor, at(1), f, 1, 0); });
    REQUIRE(sudden.size() == 1);
    CHECK(sudden[0] == 50);
    const auto opacity = [](std::uint32_t f) { return 1 - static_cast<float>(std::min(f, 100u)) * 0.01f; };
    const auto slow = told(0, 300, [&](std::uint32_t f, Moves& m) { m.fade(kDoor, at(1), f, opacity(f - 1), opacity(f)); });
    REQUIRE(!slow.empty());
    CHECK(slow.back() >= 90);
    CHECK(slow.back() <= 100);
    const auto wavers = [](std::uint32_t f) { return f % 24 < 12 ? 0.5f : 0.45f; };
    CHECK(told(0, 1000, [&](std::uint32_t f, Moves& m) { m.fade(kDoor, at(1), f, wavers(f - 1), wavers(f)); }).empty());
    CHECK(told(0, 200, [](std::uint32_t f, Moves& m) { m.fade(kDoor, at(1), f, 1, 1); }).empty());  // another colour
    // One that wavers by much is heard for two seconds, and once more when it has come to rest.
    const auto flickers = [](std::uint32_t f) { return f > 600 ? 0.7f : f % 24 < 12 ? 0.7f : 0.3f; };
    const auto much = told(0, 1000, [&](std::uint32_t f, Moves& m) { m.fade(kDoor, at(1), f, flickers(f - 1), flickers(f)); });
    CHECK(much.size() == 11);
    CHECK(std::ranges::count_if(much, [](std::uint32_t f) { return f > 140; }) == 1);
    CHECK(much.back() > 600);
    // A door of glass that turns clear and solid every three seconds is heard each time.
    const auto door = [](std::uint32_t f) { return f / 180 % 2 == 0 ? 1.0f : 0.0f; };
    CHECK(told(0, 1000, [&](std::uint32_t f, Moves& m) { m.fade(kDoor, at(1), f, door(f - 1), door(f)); }) == std::vector<std::uint32_t>{180, 360, 540, 720, 900});
}

TEST_CASE("more movements than there are boxes still reach every place") {
    const auto crowd = [](std::uint32_t f, Moves& m) { if (f == 5) for (std::uint32_t i = 0; i < 100; ++i) m.stir(i, at(static_cast<float>(i) * 40), f, true); };
    for (std::uint32_t i = 0; i < 100; ++i) CHECK(told(static_cast<float>(i) * 40, 10, crowd) == std::vector<std::uint32_t>{5});
}

TEST_CASE("a cell that was not lit for long knows that something is forgotten") {
    Moves moves;
    moves.begin(1), moves.stir(kDoor, at(0), 1, true);
    CHECK(moves.forgotten() == 0);
    moves.begin(Moves::kMemory);
    CHECK(moves.forgotten() == 0);
    moves.begin(Moves::kMemory + 1);
    CHECK(moves.forgotten() == 1);
    moves.lose(200);
    CHECK(moves.forgotten() == 200);
}
