// What a client hears when the GPU fails: an answer, soon, and the next picture is drawn again. The scene is not affected.
#include <chrono>

#include "harness.h"
#include "support.h"
#include "testing.h"
#include "validation_layer.h"

using namespace test;

namespace {

constexpr std::string_view kDevice = "render";  // the label of the one for captures

}  // namespace

TEST_CASE("a capture whose GPU fails is answered with the error, and the next one gets a new device") {
    TempDir dir;
    Engine engine{EngineOptions{.project = dir.path}};
    Caller call{engine};
    const auto capture = [&] { return call("capture", R"({"width":64,"height":64,"frames":2})"); };
    REQUIRE(ok(call("scene.new", R"({"content":"default","discard":true})")));
    const Json before = at(call("status"), "result.scene");
    REQUIRE(ok(capture()));
    CHECK(at(call("status"), "result.gpu_failures").is_null());

    // An error that the GPU reports.
    REQUIRE(rhi::testing::lose(kDevice, "made up by a test") == 1);
    const Json failed = capture();
    INFO(write_json(failed));
    CHECK_FALSE(ok(failed));
    CHECK(str(failed, "error.code") == "device_lost");
    CHECK(at(failed, "error.retryable") == Json(true));
    CHECK(str(failed, "error.message").contains("made up by a test"));
    CHECK(at(failed, "result.images").is_null());
    CHECK(num(call("status"), "result.gpu_failures.captures.devices_lost") == 1);
    CHECK(str(call("status"), "result.gpu_failures.captures.reason") == "made up by a test");
    CHECK(at(call("status"), "result.gpu_failures.captures.works_again") == Json(false));
    REQUIRE(ok(capture()));
    CHECK(at(call("status"), "result.gpu_failures.captures.works_again") == Json(true));

    // One that stands still and reports nothing.
    rhi::testing::set_stall_limit(kDevice, 2);
    auto held = rhi::testing::hold(kDevice);
    const auto begun = std::chrono::steady_clock::now();
    const Json stuck = capture();
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - begun).count();
    MESSAGE("the answer took ", took, " s");
    CHECK(str(stuck, "error.code") == "device_lost");
    CHECK(took > 2);
    CHECK(took < 2.5);
    REQUIRE(ok(capture()));
    CHECK(num(call("status"), "result.gpu_failures.captures.devices_lost") == 2);
    CHECK(at(call("status"), "result.scene") == before);
}

TEST_CASE("a video that does without MetalFX after the GPU failed says why") {
    struct Allowed {
        ~Allowed() { rhi::testing::allow_scalers(); }
    } allowed;
    TempDir dir;
    Engine engine{EngineOptions{.project = dir.path}};
    Caller call{engine};
    REQUIRE(ok(call("scene.new", R"({"content":"default","discard":true})")));
    REQUIRE(ok(call("capture", R"({"width":64,"height":64,"frames":2})")));
    complete_validation_layer();  // now that there is a device
    const auto video = [&] { return call("capture.video", R"({"width":480,"height":270,"seconds":0.3,"orbit":{"degrees":5},"exposure":14,"settings":{"resolution_scale":0.5}})"); };
    const Json with = video();
    REQUIRE_MESSAGE(ok(with), write_json(with));
    if (write_json(with).contains("does not offer it")) return skip("MetalFX");
    CHECK_MESSAGE(str(with, "result.upscaler") == "metalfx", write_json(with));
    CHECK_FALSE(write_json(with).contains("metalfx_unavailable"));

    REQUIRE(rhi::testing::lose(kDevice, "made up by a test") >= 1);  // the one that stood still in the case above is never freed
    CHECK(str(video(), "error.code") == "device_lost");
    const Json without = video();
    REQUIRE_MESSAGE(ok(without), write_json(without));
    CHECK(str(without, "result.upscaler") == "own");
    CHECK_MESSAGE(write_json(at(without, "warnings")).contains("the GPU failed within 10 s of making a MetalFX scaler"), write_json(without));
}
