// A GPU that fails or stands still: every wait ends, and says so. Here it only waits for something that does not come, which is
// legal and disturbs no other program, or an error is made up.
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <thread>

#include "gpu.h"
#include "layer.h"
#include "testing.h"

using namespace test;
using aether::ErrorCode;
using std::chrono::milliseconds;

namespace {

constexpr std::string_view kLabel = "lost test";

struct Lab {
    rhi::Device device = ok(rhi::Device::create({.logger = &logger(), .label = std::string(kLabel)}));
    Buffer target = ok(device.create_buffer({.size = 256}));

    rhi::CommandList list() {
        auto out = ok(device.begin_commands());
        out.fill_buffer(target, 0, 256, 1);
        return out;
    }
    rhi::Submission submit() { return ok(device.submit(list())); }
};

double seconds(const auto& f) {
    const auto begun = std::chrono::steady_clock::now();
    f();
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - begun).count();
}

template <class T>
void is_lost(const aether::Result<T>& result, std::string_view reason) {
    const auto e = errors(result).front();
    CHECK(e.code == ErrorCode::device_lost);
    CHECK_FALSE(e.retryable);
    CHECK_MESSAGE(e.message.contains(reason), e.message);
}

}  // namespace

TEST_CASE("a wait keeps its limit, and a GPU that is slow is not lost") {
    Lab lab;
    auto held = rhi::testing::hold(kLabel);
    const rhi::Submission s = lab.submit();
    for (const auto limit : {milliseconds(500), milliseconds(1500)}) {
        aether::Errors e;
        const double took = seconds([&] { e = errors(lab.device.wait(s, limit)); });
        MESSAGE("a limit of ", limit.count(), " ms took ", took * 1000, " ms");
        CHECK(e.front().code == ErrorCode::timeout);
        CHECK(e.front().retryable);
        CHECK(took >= static_cast<double>(limit.count()) / 1000);
        CHECK(took < static_cast<double>(limit.count()) / 1000 * 1.1);
    }
    CHECK_FALSE(lab.device.finished(s));
    CHECK_FALSE(lab.device.lost());
    held.reset();
    ok(lab.device.wait(s));
    ok(lab.device.wait(lab.submit()));
}

TEST_CASE("an error of the GPU ends a wait at once, though its event is never signalled, and then everything fails with it") {
    Lab lab;
    const rhi::Submission before = lab.submit();
    ok(lab.device.wait(before));
    const auto layer = make_layer();
    const auto chain = ok(lab.device.create_swapchain({.native_layer = layer.get(), .width = 64, .height = 64, .vsync = false}));
    ok(lab.device.acquire(chain));
    auto open = lab.list();
    auto held = rhi::testing::hold(kLabel);
    const rhi::Submission first = lab.submit(), second = lab.submit();
    {
        std::jthread gpu([] {
            std::this_thread::sleep_for(milliseconds(100));
            CHECK(rhi::testing::lose(kLabel, "the cause") == 1);
            rhi::testing::lose(kLabel, "a consequence");
        });
        const double took = seconds([&] { is_lost(lab.device.wait(first), "the cause"); });
        MESSAGE("the wait ended ", took * 1000 - 100, " ms after the error");
        CHECK(took >= 0.1);
        CHECK(took < 0.5);  // and not after the ten seconds it may take
    }
    const double rest = seconds([&] {
        CHECK(lab.device.lost() == "the cause");
        is_lost(lab.device.wait(second), "the cause");
        is_lost(lab.device.wait(before), "the cause");  // nothing is good any more
        is_lost(lab.device.wait_idle(), "the cause");
        is_lost(lab.device.submit(std::move(open)), "the cause");
        is_lost(lab.device.begin_commands(), "the cause");
        is_lost(lab.device.present(chain), "the cause");
        is_lost(lab.device.acquire(chain), "the cause");
        CHECK(lab.device.finished(second));  // so that nobody goes on asking
    });
    MESSAGE("all the others took ", rest * 1000, " ms");
    CHECK(rest < 0.1);
    held.reset();  // the made-up error left work behind
    // Other devices do not mind.
    const Buffer other = gpu_buffer(256);
    run([&](rhi::CommandList& list) { list.fill_buffer(other, 0, 256, 1); });
}

TEST_CASE("the reason tells which work was in flight, for how long, and what it waited for") {
    // Not much later than that: a machine with much to do may take its time.
    const auto was_submitted = [](std::string_view why, std::string_view work, double at_least) {
        const std::string before = std::string(work) + ", submitted ";
        const std::size_t at = why.find(before);
        REQUIRE_MESSAGE(at != why.npos, why);
        const double ago = std::strtod(std::string(why.substr(at + before.size())).c_str(), nullptr);
        CHECK(ago >= at_least);
        CHECK(ago < 5);
    };
    Lab lab;
    if (!lab.device.has(rhi::Capability::compute_queue)) return test::skip("a compute queue");
    const auto work = [&](std::string_view label, rhi::QueueType queue, std::span<const rhi::Submission> waits, std::initializer_list<std::string_view> names) {
        auto list = ok(lab.device.begin_commands(queue, label));
        for (const std::string_view name : names) list.begin_pass(name);  // one in the other
        list.fill_buffer(lab.target, 0, 256, 1);
        for (std::size_t p = 0; p < names.size(); ++p) list.end_pass();
        return ok(lab.device.submit(std::move(list), waits));
    };
    ok(lab.device.wait(work("over before", rhi::QueueType::graphics, {}, {"early"})));
    SUBCASE("when the GPU reports an error") {
        const auto held = rhi::testing::hold(kLabel);
        const rhi::Submission rays = work("rays", rhi::QueueType::compute, {}, {"trace"});
        work("picture", rhi::QueueType::graphics, std::array{rays}, {"light", "shadows"});
        work("next picture", rhi::QueueType::graphics, {}, {"light", "shadows"});
        std::this_thread::sleep_for(milliseconds(120));
        REQUIRE(rhi::testing::fail_oldest(kLabel, "made up") == 1);
        const std::string why = lab.device.lost().value_or("");
        MESSAGE(why);
        CHECK(why.starts_with("made up in 'rays' (compute 1, submitted "));
        was_submitted(why, "'rays' (compute 1", 0.1);
        CHECK(why.contains("; passes: trace)"));
        was_submitted(why, "'picture' (graphics 2", 0.1);
        CHECK(why.contains("; waits for compute 1, which is not finished; passes: light, >shadows)"));
        CHECK(why.contains("'next picture' (graphics 3, "));
        CHECK(why.contains("; the same passes)"));
        CHECK(why.contains("the GPU gave no times for it"));
        CHECK_FALSE(why.contains("over before"));
    }
    SUBCASE("when it stands still") {
        rhi::testing::set_stall_limit(kLabel, 0.5);
        const auto held = rhi::testing::hold(kLabel);
        const rhi::Submission s = work("picture", rhi::QueueType::graphics, {}, {"light"});
        is_lost(lab.device.wait(s), "finished nothing");
        const std::string why = lab.device.lost().value_or("");
        MESSAGE(why);
        was_submitted(why, "; not finished: 'picture' (graphics 2", 0.5);
        CHECK(why.contains("; passes: light)"));
    }
}

TEST_CASE("a GPU that fails soon after MetalFX made a scaler gets no more of them") {
    using rhi::Capability;
    const auto scaler = [](Lab& lab) { return lab.device.create_upscaler({.color = rhi::Format::rgba16_float, .input_width = 64, .input_height = 64, .output_width = 128, .output_height = 128}); };
    if (!Lab{}.device.has(Capability::temporal_upscaler)) return test::skip("MetalFX");
    CHECK_FALSE(Lab{}.device.why_not(Capability::temporal_upscaler));
    {
        Lab lab;
        CHECK(rhi::testing::lose(kLabel, "without one") == 1);
        CHECK(Lab{}.device.has(Capability::temporal_upscaler));
    }
    aether::Logger log;
    const auto warnings = [&] { return std::ranges::count_if(log.query(), [](const auto& r) { return r.message.contains("MetalFX is not used any more"); }); };
    {
        Lab lab;
        ok(scaler(lab));
        REQUIRE(rhi::testing::lose(kLabel, "soon after") == 1);
        CHECK(lab.device.lost()->contains("soon after"));
    }
    const rhi::Device next = ok(rhi::Device::create({.logger = &log}));
    CHECK_FALSE(next.has(Capability::temporal_upscaler));
    const std::string why = next.why_not(Capability::temporal_upscaler).value_or("");
    CHECK_MESSAGE(why.contains("the GPU failed within 10 s of making a MetalFX scaler"), why);
    CHECK_FALSE(next.why_not(Capability::mesh_shaders));
    CHECK(warnings() == 1);
    Lab after;
    const aether::Error refused = errors(scaler(after)).front();
    CHECK(refused.code == ErrorCode::capability_missing);
    CHECK_MESSAGE(refused.message.contains(why), refused.message);
    ok(after.device.wait(after.submit()));
    rhi::testing::allow_scalers();
    Lab again;
    ok(scaler(again));
}

TEST_CASE("a GPU that finishes nothing is lost at the limit, and its device goes without waiting for it") {
    auto lab = std::make_unique<Lab>();
    ok(lab->device.wait(lab->submit()));
    rhi::testing::set_stall_limit(kLabel, 0.5);
    std::this_thread::sleep_for(milliseconds(600));  // had nothing to do meanwhile, which is not standing still
    auto held = rhi::testing::hold(kLabel);
    const rhi::Submission s = lab->submit();
    CHECK(errors(lab->device.wait(s, milliseconds(200))).front().code == ErrorCode::timeout);
    CHECK_FALSE(lab->device.lost());
    const double took = seconds([&] { is_lost(lab->device.wait(s), "finished nothing"); });  // which would wait ten seconds
    CHECK(took > 0.3);  // half a second since it was submitted, and a second look
    CHECK(took < 0.35);
    CHECK(seconds([&] { is_lost(lab->device.wait(s), "finished nothing"); }) < 0.05);
    // The GPU still holds on to the work: what it uses stays, and nobody waits ten seconds for it.
    const double gone = seconds([&] { lab.reset(); });
    MESSAGE("the device took ", gone * 1000, " ms to go");
    CHECK(gone < 1.5);
    held.reset();  // the GPU does the work now, for nobody
    Lab next;
    ok(next.device.wait(next.submit()));
}

TEST_CASE("reports that come right after the limit, as when the process was paused, save the device") {
    Lab lab;
    rhi::testing::set_stall_limit(kLabel, 3);
    auto held = rhi::testing::hold(kLabel);
    const rhi::Submission s = lab.submit();
    std::jthread late([&] {
        std::this_thread::sleep_for(milliseconds(3050));  // the second look ends at 3150
        held.reset();
    });
    const double took = seconds([&] { ok(lab.device.wait(s, milliseconds(3000))); });
    MESSAGE("came after ", took * 1000, " ms");
    CHECK(took > 3);
    CHECK_FALSE(lab.device.lost());
    ok(lab.device.wait(lab.submit()));
}
