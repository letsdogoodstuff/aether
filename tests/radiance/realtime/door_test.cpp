// A door slams between a bright and a dark room. What is left in the dark one is light that the GI remembers or lets through.
#include <algorithm>

#include "gi_gpu.h"
#include "stage.h"

using namespace test;

TEST_CASE("no light comes through a door that has just closed") {
    // Cells that lie across the door were lit from both sides while it was open. A short ray from the point that is read to the point that
    // was lit keeps them apart afterwards. The eye is in the bright room for every other three pictures: cells there would be forgotten
    // otherwise, and nothing could leak. Measured 120 pictures after the door closed, in shares of the light before: 54 starts gave a mean of
    // 0.000018 to 0.000023 and a brightest pixel of 0.0003 at most; 35 starts without those rays 0.0003 to 0.0007, and 0.34 to 0.68.
    for (std::uint32_t run = 0; run < 3; ++run) {
        SceneData rooms;
        rooms.add(box({-3, 0, -2.5f}, {3, 3, 2.5f}, true), matte(0.6f));
        rooms.add(box({-0.05f, -0.01f, -2.51f}, {0.05f, 3.01f, -0.6f}), matte(0.6f)), rooms.add(box({-0.05f, -0.01f, 0.6f}, {0.05f, 3.01f, 2.51f}), matte(0.6f));
        rooms.light({.type = RtLightType::point, .position = {-1.6f, 2.2f, 0.4f}, .intensity = 2000, .range = 20, .radius = 0.05f});
        rooms.add(box({-0.03f, -0.01f, -0.62f}, {0.03f, 3.01f, 0.62f}), matte(0.6f), move({0, -4, 0}));  // the door, below the floor
        Stage s(std::move(rooms), {2.7f, 1.6f, 1.6f}, {-0.2f, 0.7f, -0.4f}, {.first_frame = run * 1009});
        const lab::Eye dark = s.eye, bright = lab::look({-2.7f, 1.6f, 1.6f}, {0.2f, 0.7f, -0.4f}, 1.2f, 320.0f / 192);
        const auto pass = [&](int number) {
            s.eye = number % 6 < 3 ? bright : dark;
            s.frames(1, number % 3 == 0);
        };
        double before = 0;
        for (int i = 0; i < 240; ++i) {
            pass(i);
            if (i % 6 == 5 && i >= 180) before += s.light().mean / 10;
        }
        s.data.objects.back().transform = {};
        for (int i = 1; i <= 120; ++i) pass(i + 4);  // the last one in the dark room
        const auto left = s.light();
        MESSAGE("light in the dark room ", before, " nits; 120 pictures after the door closed, mean ", left.mean / before, ", brightest pixel ", left.high / before, " of that");
        CHECK(before > 10);
        CHECK(left.mean < 1e-4 * before);
        CHECK(left.high < 0.01 * before);
    }
}
