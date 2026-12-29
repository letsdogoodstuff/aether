// What other passes read through gi_lookup.slang.
#include <iterator>

#include "gi_gpu.h"
#include "stage.h"

using namespace test;
namespace {

struct Reading {
    float4 direct, bounce, probes, own;  // w: known, unused, directions the probes knew, known
    double light() const { return lab_luminance(direct) + lab_luminance(bounce); }
    static double lab_luminance(const float4& c) { return static_cast<double>(lab::luminance({c[0], c[1], c[2]})); }
};

// Sends rays through the stage's image, or from another point, and reads the light where they hit.
class Reader {
public:
    static constexpr std::uint32_t kAcross = 64, kDown = 36, kWidth = 320, kHeight = 192;
    explicit Reader(Stage& stage) : stage_(stage) {
        const auto program = compile_gi(shader_path("lookup.slang"));
        own_ = compute_pipeline(program, "own", stage.scene.intersection()), lookup_ = compute_pipeline(program, "lookup", stage.scene.intersection());
    }
    std::vector<Reading> read(float jitter = 0) { return read(stage_.eye.view, jitter); }
    std::vector<Reading> read(const GiView& from, float jitter = 0) {
        struct Params {
            RtSceneView scene;
            GiLookupView lookup;
            std::array<std::uint32_t, 28> cache;
            float4 eye, forward, right, up;
            std::array<std::uint32_t, 2> size, full;
            float jitter;
            std::uint32_t pad;
            rhi::Descriptor output;
        };
        const Buffer out = readback(sizeof(Reading) * kAcross * kDown);
        const auto four = [](Vec3 a) { return float4{a.x, a.y, a.z, 0}; };
        run([&](rhi::CommandList& c) {
            for (const Pipeline* p : {&own_, &lookup_}) {
                const GiLookupView view = stage_.runner.gi().lookup();
                std::array<std::uint32_t, 28> cache{};
                std::copy_n(view.words.begin(), cache.size(), cache.begin());  // GiLookup begins with it
                const Params params{ok(stage_.scene.view(*p)), view, cache, four(from.eye), four(from.forward), four(from.right), four(from.up),
                                    {kAcross, kDown}, {kWidth, kHeight}, jitter, 0, ok(device().buffer_descriptor(out))};
                c.bind_pipeline(*p);
                c.bind_block(0, params);
                c.dispatch((kAcross + 7) / 8, (kDown + 7) / 8);
                c.barrier(Use::compute_write, Use::compute_read | Use::compute_write | Use::indirect_args);  // as realtime.h asks for
            }
        });
        const auto r = mapped<Reading>(out);
        return {r.begin(), r.end()};
    }

private:
    Stage& stage_;
    Pipeline own_, lookup_;
};
double known(const std::vector<Reading>& r) { return static_cast<double>(std::ranges::count_if(r, [](const Reading& v) { return v.direct[3] == 1; })) / static_cast<double>(r.size()); }
double mean(const std::vector<Reading>& r) {
    double sum = 0;
    for (const Reading& v : r) sum += v.light() / static_cast<double>(r.size());
    return sum;
}

}  // namespace

TEST_CASE("the wide grid is shared by GI, probe debug images and reflection lookups") {
    SceneData d;
    d.add(box({-2, 0, -2}, {2, 3, 2}, true), matte(0.5f));
    d.light({.type = RtLightType::point, .position = {0.3f, 2, 0.2f}, .intensity = 1000});
    Stage s(std::move(d), {-1.5f, 1.6f, 1.5f}, {1, 0.8f, -1}, {.max_adaptive_probes = 60, .probe_spacing = 24});
    auto& gi = s.runner.gi();
    CHECK(GiSettings{}.probe_spacing == 16);
    CHECK(gi.probe_count() == 14 * 8 + 60);  // 320 x 192, so the last column is partial
    s.frames(24);
    const auto probes = ok(gi.read_stats()).probes;
    CHECK(probes >= 14 * 8);
    CHECK(probes <= gi.probe_count());
    const auto map = ok(s.runner.show(GiImage::probe_filtered));
    CHECK(std::ranges::all_of(map.pixels, [](const auto& c) { return std::isfinite(lab::luminance(c)); }));
    const auto readings = Reader(s).read();
    const auto lit = std::ranges::count_if(readings, [](const Reading& r) { return r.probes[3] > 0 && Reading::lab_luminance(r.probes) > 0; });
    CHECK(lit > std::ssize(readings) * 9 / 10);

    for (const auto spacing : {0u, 8u, 20u, 32u}) {
        auto bad = RealtimeGi::create(device(), s.scene, {.width = 320, .height = 192, .settings = {.probe_spacing = spacing}});
        REQUIRE_FALSE(bad.has_value());
        CHECK(bad.error().front().path == "gi.settings.probe_spacing");
    }
    // A valid change in place would still leave the existing buffers undersized.
    gi.settings().probe_spacing = 16;
    auto commands = ok(device().begin_commands());
    auto changed = gi.record(commands, {}, {});
    REQUIRE_FALSE(changed.has_value());
    CHECK(changed.error().front().path == "gi.settings.probe_spacing");
}

TEST_CASE("a lookup at a visible surface reads the light that the GI itself uses there") {
    SceneData d;
    d.add(box({-2, 0, -2}, {2, 3, 2}, true), matte(0.5f));
    d.light({.type = RtLightType::point, .position = {0.3f, 2, 0.2f}, .intensity = 1000});
    Stage s(std::move(d), {-1.5f, 1.6f, 1.5f}, {1, 0.8f, -1});
    Reader reader(s);
    s.frames(150);
    const lab::Image result = ok(s.runner.read("result"));
    const auto exact = reader.read(), moved = reader.read(1);
    CHECK(known(exact) == 1);
    CHECK(known(moved) == 1);
    double worst = 0, probes = 0, bounce = 0, pixels = 0;
    for (std::uint32_t y = 0; y < Reader::kDown; ++y)
        for (std::uint32_t x = 0; x < Reader::kAcross; ++x) {
            const Reading& r = exact[y * Reader::kAcross + x];
            REQUIRE(r.own[3] == 1);
            const double own = Reading::lab_luminance(r.own);
            worst = std::max(worst, std::abs(r.light() / own - 1));
            CHECK(r.probes[3] > 128);
            probes += Reading::lab_luminance(r.probes), bounce += Reading::lab_luminance(r.bounce);
            pixels += static_cast<double>(lab::luminance(result.pixels[std::size_t{(y * 2 + 1) * Reader::kHeight / (Reader::kDown * 2)} * Reader::kWidth + (x * 2 + 1) * Reader::kWidth / (Reader::kAcross * 2)]));
        }
    MESSAGE("lookup against the GI's own reading: at most ", worst * 100, "% apart. Against the GI's image: bounce light of the cells ", bounce / pixels, ", probes ", probes / pixels,
            ". Mean light with jitter / without: ", mean(moved) / mean(exact));
    CHECK(worst < 0.002);  // what the GI reads is rounded to half floats
    CHECK(close(probes / pixels, 1, 0.03));
    CHECK(close(bounce / pixels, 1, 0.05));
    CHECK(close(mean(moved) / mean(exact), 1, 0.03));
}

TEST_CASE("a lookup where no ray of the GI goes misses once, then has light for as long as it is asked for") {
    SceneData d;
    d.add(box({-2, 0, -2}, {2, 3, 2}, true), matte(0.5f, 10));
    d.add(box({28, 0, -2}, {32, 3, 2}, true), matte(0.5f, 100));  // another closed room, whose light settles at 200
    Stage s(std::move(d), {-1.5f, 1.6f, 1.5f}, {1, 0.8f, -1});
    const GiView there = lab::look({28.5f, 1.6f, 1.5f}, {31, 0.8f, -1}, 1.2f, 5.0f / 3).view;
    Reader reader(s);
    s.frames(60);
    const double before = s.light().mean;
    const auto first = reader.read(there);
    CHECK(known(first) == 0);
    CHECK(mean(first) == 0);
    s.frames(1);
    const double after_one = known(reader.read(there));
    for (int i = 0; i < 150; ++i) {  // longer than unused cells are kept
        s.frames(1);
        reader.read(there);
    }
    const auto settled = reader.read(there);
    MESSAGE("known one frame after the request: ", after_one, "; after 150 frames: ", known(settled), ", light ", mean(settled), " of 200; light of the visible room before and after: ", before, " ", s.light().mean);
    CHECK(after_one > 0.95);
    CHECK(known(settled) == 1);
    CHECK(close(mean(settled), 200, 0.03));
    CHECK(close(s.light().mean, before, 0.01));
    s.frames(130);  // nobody asks
    CHECK(known(reader.read(there)) == 0);
}
