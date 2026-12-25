// Pictures drawn with fewer pixels than are shown: at rest they become the native ones, and nothing but detail may depend on the scale.
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>

#include "../rhi/metalfx.h"
#include "gpu.h"

using namespace test;

namespace {
constexpr std::uint32_t kWidth = 480, kHeight = 270;
using Bytes = std::vector<std::uint8_t>;

// As on a Mac without MetalFX.
render::Renderer& without_metalfx() {
    static const auto r = ok(render::Renderer::create(device(), {.shaders = AETHER_SHADER_DIR, .metalfx = false}));
    return *r;
}
bool has_metalfx() { return device().has(rhi::Capability::temporal_upscaler); }

struct Live {
    render::Renderer* by = &renderer();
    Bytes last;
    std::vector<Bytes> all;
    render::LiveResult state;
    int pictures = 0;
    void show(render::LiveRequest q) {
        q.width = kWidth;
        q.height = kHeight;
        q.cut = pictures++ == 0;
        q.read_back = true;
        state = ok(by->live(q));
        take(state);
    }
    void finish() { take(ok(by->finish_live())); }

private:
    void take(const render::LiveResult& r) {
        for (const auto& p : r.pictures) {
            CHECK(p.width == kWidth);
            CHECK(p.height == kHeight);
            last.resize(std::size_t{p.width} * p.height * 4);
            for (std::size_t y = 0; y < p.height; ++y) std::memcpy(&last[y * p.width * 4], p.rgba.data() + y * p.pitch, std::size_t{p.width} * 4);
            all.push_back(last);
        }
    }
};
// Of 255, per channel.
double rms(const Bytes& a, const Bytes& b) {
    REQUIRE(a.size() == b.size());
    double sum = 0;
    for (std::size_t i = 0; i < a.size(); ++i) sum += (int{a[i]} - int{b[i]}) * (int{a[i]} - int{b[i]});
    return std::sqrt(sum / static_cast<double>(a.size()) * 4 / 3);
}
// Means of blocks of `side` pixels: the picture without its detail.
Bytes coarse(const Bytes& p, std::uint32_t side) {
    Bytes out;
    for (std::uint32_t y = 0; y + side <= kHeight; y += side)
        for (std::uint32_t x = 0; x + side <= kWidth; x += side)
            for (std::uint32_t c = 0; c < 4; ++c) {
                std::uint32_t sum = 0;
                for (std::uint32_t j = 0; j < side; ++j)
                    for (std::uint32_t i = 0; i < side; ++i) sum += p[((y + j) * std::size_t{kWidth} + x + i) * 4 + c];
                out.push_back(static_cast<std::uint8_t>((sum + side * side / 2) / (side * side)));
            }
    return out;
}
void keep(const Bytes& p, const std::string& name) { save(render::Image{.buffer = Buffer::final, .width = kWidth, .height = kHeight, .channels = 4, .bytes = p}, name); }
}  // namespace

TEST_CASE("the drawn size follows the setting, within its limits") {
    const auto size = [](float scale, render::Extent output) { return render::drawn_size({.resolution_scale = scale}, output); };
    CHECK(render::Settings{}.resolution_scale == 1);
    CHECK(size(1, {1919, 1081}) == render::Extent{1919, 1081});
    CHECK(size(0.6667f, {1920, 1080}) == render::Extent{1280, 720});
    CHECK(size(2.0f / 3, {1920, 1080}) == render::Extent{1280, 720});
    CHECK(size(0.8333f, {1920, 1080}) == render::Extent{1600, 900});
    CHECK(size(0.5f, {2560, 1440}) == render::Extent{1280, 720});
    CHECK(size(0.1f, {2560, 1440}) == render::Extent{1280, 720});
    CHECK(size(3, {100, 50}) == render::Extent{100, 50});
    CHECK(size(0.5f, {1, 1}) == render::Extent{1, 1});
}

TEST_CASE("soft shadows at rest are as smooth as in a native picture with as many samples") {
    Stage s;
    room_at_night(s);
    const auto scene = s.extract();
    const auto camera = look({0.4f, 1.6f, 5.6f}, {0, 1.1f, -0.5f}, 48);
    const auto native = draw(scene, camera, {Buffer::final}, [&](auto& q) { q.width = kWidth, q.height = kHeight, q.frames = 1024, q.ev100 = 6.0f, q.settings.ambient_occlusion = false; }).images[0].bytes;
    // Only where the right picture is smooth, so that edges do not count.
    const auto grain = [&](const Bytes& picture) {
        double sum = 0, count = 0;
        for (std::size_t y = 1; y + 1 < kHeight; ++y)
            for (std::size_t x = 1; x + 1 < kWidth; ++x) {
                const auto at = [&](const Bytes& of, std::size_t i, std::size_t j) { return static_cast<int>(of[(j * kWidth + i) * 4 + 1]); };
                int low = 255, high = 0;
                for (std::size_t j = y - 1; j <= y + 1; ++j)
                    for (std::size_t i = x - 1; i <= x + 1; ++i) low = std::min(low, at(native, i, j)), high = std::max(high, at(native, i, j));
                if (high - low > 4) continue;
                const double off = at(picture, x, y) - at(native, x, y);
                sum += off * off, count += 1;
            }
        REQUIRE(count > kWidth * kHeight / 4);
        return std::sqrt(sum / count);
    };
    double full = 0;
    for (const float scale : {1.0f, 2.0f / 3, 0.5f}) {
        Live live{.by = &without_metalfx()};
        render::Settings settings{.ambient_occlusion = false};
        settings.resolution_scale = scale;
        for (int i = 0; i <= static_cast<int>(32 / (scale * scale)); ++i) live.show({.scene = scene, .camera = camera, .ev100 = 6.0f, .settings = settings});
        live.finish();
        const double found = grain(live.last);
        if (scale == 1) full = found;
        MESSAGE("scale ", scale, ", values: grain ", found, " of 255");
        CHECK(found < 1.4 * full + 0.1);
    }
}

TEST_CASE("a still view converges to the native picture at any scale, and says when it has") {
    // How near it comes in radiance mode is measured in the look without the blurred share of local exposure, 0.950 of 255 at half scale. That look is
    // even, which hides some of the grain. With the default the same light comes to 1.024 and 1.015, and without any local exposure to 1.014, so it is
    // not the blur that adds it, and the default has a limit of its own.
    struct Case { bool radiant, as_by_default; double limit; };
    for (const auto& [radiant, as_by_default, limit] : {Case{false, true, 1}, Case{true, false, 1}, Case{true, true, 1.1}}) {
        Stage s;
        if (radiant) room_at_night(s);
        else benchmark_outdoors(s), s.add({{"SkyLight", R"({"cloud_cover":0})"}});  // which are drawn coarser: cloud_test.cpp
        const auto scene = s.extract();
        render::Settings settings{.mode = radiant ? render::Mode::radiance : render::Mode::fast, .ambient_occlusion = false};  // see below
        if (!as_by_default) settings.local_exposure_blur = 0;
        const auto camera = radiant ? look({0.4f, 1.6f, 5.6f}, {0, 1.1f, -0.5f}, 48) : look({0.6f, 1.7f, 7.2f}, {0, 0.9f, 0}, 45);
        const float ev100 = radiant ? 6.54f : 14.54f;
        const auto native = draw(scene, camera, {Buffer::final}, [&](auto& q) {
            q.width = kWidth, q.height = kHeight, q.frames = 512, q.frames_before = 256, q.ev100 = ev100;
            q.settings = settings;
        }).images[0].bytes;
        for (const auto& [scale, metalfx] : {std::pair{1.0f, true}, std::pair{2.0f / 3, true}, std::pair{2.0f / 3, false}, std::pair{0.5f, true}, std::pair{0.5f, false}}) {
            if (radiant && as_by_default && !(scale == 0.5f && metalfx)) continue;  // the same light, only where it is hardest
            settings.resolution_scale = scale;
            render::LiveRequest q{.scene = scene, .camera = camera, .ev100 = ev100, .settings = settings};
            Live live{.by = metalfx ? &renderer() : &without_metalfx()};
            const int needed = static_cast<int>((radiant ? 256 : 128) / (scale * scale)) + 8;
            for (int i = 0; i < needed / 2; ++i) live.show(q);
            CHECK_FALSE(live.state.settled);
            for (int i = needed / 2; i < needed; ++i) live.show(q);
            CHECK(live.state.settled);
            CHECK(live.state.upscaler == (scale == 1 ? render::Upscaler::none : metalfx && has_metalfx() ? render::Upscaler::metalfx : render::Upscaler::own));
            live.finish();
            const double error = rms(live.last, native);
            MESSAGE(std::string(radiant ? "radiance" : "fast"), std::string(as_by_default ? "" : " without the blurred share"), ", scale ", scale, std::string(metalfx ? "" : ", without MetalFX"), ", values: ", error, " of 255 after ", needed, " pictures");
            keep(live.last, std::format("upscale_still_{}{}_{}", radiant ? "radiance" : "fast", radiant && as_by_default ? "_default" : "", static_cast<int>(scale * 100)));
            CHECK(error < limit);
        }
    }
}

TEST_CASE("a capture has the output's size and the native picture's detail at any scale, and other buffers the size drawn") {
    Stage s;
    benchmark_outdoors(s);
    s.add({{"SkyLight", R"({"cloud_cover":0})"}});  // which are drawn coarser: cloud_test.cpp
    const auto scene = s.extract();
    const auto camera = look({0.6f, 1.7f, 7.2f}, {0, 0.9f, 0}, 45);
    const auto at = [&](float scale, std::uint32_t frames) {
        return draw(scene, camera, {Buffer::final, Buffer::hdr, Buffer::depth}, [&](auto& q) { q.width = kWidth, q.height = kHeight, q.frames = frames, q.ev100 = 14.0f, q.settings.resolution_scale = scale, q.settings.ambient_occlusion = false; });
    };
    const auto native = at(1, 512);
    for (const float scale : {2.0f / 3, 0.5f}) {
        const auto drawn = render::drawn_size({.resolution_scale = scale}, {kWidth, kHeight});
        const auto one = at(scale, 1), many = at(scale, 512);
        for (std::size_t i = 0; i < 2; ++i) CHECK(many.images[i].width == kWidth);
        CHECK(many.images[2].width == drawn.width);
        CHECK(many.images[2].height == drawn.height);
        CHECK(many.images[2].values.size() == std::size_t{drawn.width} * drawn.height);
        const double error = rms(many.images[0].bytes, native.images[0].bytes), single = rms(one.images[0].bytes, native.images[0].bytes);
        MESSAGE("scale ", scale, ", values: ", error, " of 255 after 512 frames, ", single, " after 1");
        CHECK(error < 1);
        CHECK(single < 20);  // one frame already covers every pixel
    }
}

TEST_CASE("exposure, bloom and local exposure are the same at any scale") {
    struct Case { const char* name; void (*make)(Stage&); render::RenderCamera camera; };
    for (const Case& c : {Case{"room", room_at_night, look({0.4f, 1.6f, 5.6f}, {0, 1.1f, -0.5f}, 48)}, Case{"outdoors", benchmark_outdoors, look({0.6f, 1.7f, 7.2f}, {0, 0.9f, 0}, 45)}}) {
        Stage s;
        c.make(s);
        const auto scene = s.extract();
        const auto at = [&](float scale, float bloom, float local) {
            return draw(scene, c.camera, {Buffer::final}, [&](auto& q) {
                q.width = kWidth, q.height = kHeight, q.ev100.reset();
                q.frames = static_cast<std::uint32_t>(128 / (scale * scale));  // as many samples for each pixel, since bloom spreads the noise of small highlights
                q.settings.ambient_occlusion = false;  // looks through whole pixels, so it depends a little on their size
                q.settings.resolution_scale = scale, q.settings.bloom = bloom, q.settings.local_exposure = local;
            });
        };
        for (const auto& [bloom, local] : {std::pair{0.0f, 0.0f}, std::pair{0.4f, 0.0f}, std::pair{0.0f, 0.6f}, std::pair{0.05f, 0.2f}}) {
            const auto native = at(1, bloom, local);
            for (const float scale : {2.0f / 3, 0.5f}) {
                const auto r = at(scale, bloom, local);
                const double error = rms(coarse(r.images[0].bytes, 10), coarse(native.images[0].bytes, 10));
                MESSAGE(std::string(c.name), ", scale ", scale, ", bloom ", bloom, ", local ", local, ", values: EV100 off by ", r.ev100 - native.ev100, ", ", error, " of 255 without detail");
                CHECK(std::fabs(r.ev100 - native.ev100) < 0.05);
                CHECK(error < 1);
            }
        }
    }
}

TEST_CASE("a moving view drawn smaller is closer to the native picture than its single frames are") {
    Stage s;
    benchmark_outdoors(s);
    const auto scene = s.extract();
    const auto camera = [](int i) {
        const float a = 0.6f + static_cast<float>(i - 40) * 0.004f;
        return look({7.2f * std::sin(a), 1.7f, 7.2f * std::cos(a)}, {0, 0.9f, 0}, 45);
    };
    const auto still = [&](float scale, std::uint32_t frames) {
        return draw(scene, camera(40), {Buffer::final}, [&](auto& q) { q.width = kWidth, q.height = kHeight, q.frames = frames, q.ev100 = 14.0f, q.settings.resolution_scale = scale; }).images[0].bytes;
    };
    const auto right = still(1, 256);
    for (const auto& [scale, metalfx] : {std::pair{1.0f, true}, std::pair{2.0f / 3, true}, std::pair{2.0f / 3, false}, std::pair{0.5f, true}, std::pair{0.5f, false}}) {
        Live live{.by = metalfx ? &renderer() : &without_metalfx()};
        for (int i = 0; i <= 40; ++i) live.show({.scene = scene, .camera = camera(i), .ev100 = 14.0f, .settings = {.resolution_scale = scale}});
        live.finish();
        const double moving = rms(live.last, right), single = rms(still(scale, 1), right);
        MESSAGE("scale ", scale, std::string(metalfx ? "" : ", without MetalFX"), ", values: ", moving, " of 255, a single frame ", single);
        keep(live.last, std::format("upscale_moving_{}", static_cast<int>(scale * 100)));
        CHECK(moving < 0.85 * single);
    }
}

TEST_CASE("the scale changes while the window runs, and captures in between disturb nothing") {
    Stage s;
    benchmark_outdoors(s);
    const auto scene = s.extract();
    render::LiveRequest q{.scene = scene, .camera = look({0.6f, 1.7f, 7.2f}, {0, 0.9f, 0}, 45), .ev100 = 14.0f};
    const auto native = draw(scene, q.camera, {Buffer::final}, [](auto& r) { r.width = kWidth, r.height = kHeight, r.frames = 256, r.ev100 = 14.0f; }).images[0].bytes;
    Live live;
    for (const float scale : {1.0f, 0.5f, 0.75f, 0.6f, 1.0f, 0.51f}) {
        q.settings.resolution_scale = scale;
        for (int i = 0; i < 40; ++i) {
            live.show(q);
            if (i == 20) {
                draw(scene, q.camera, {Buffer::final}, [&](auto& r) { r.width = 200, r.height = 100, r.frames = 2, r.settings.resolution_scale = 0.7f; });
            }
        }
    }
    live.finish();
    const double error = rms(live.last, native);
    MESSAGE("after five changes, values: ", error, " of 255");
    CHECK(error < 4);
}

TEST_CASE("measure: what depends on the size drawn" * doctest::skip()) {
    Stage s;
    benchmark_outdoors(s);
    const auto scene = s.extract();
    const auto camera = look({0.6f, 1.7f, 7.2f}, {0, 0.9f, 0}, 45);
    for (const std::uint32_t height : {270u, 1080u})
        for (const auto& [occlusion, sky] : {std::pair{false, false}, std::pair{true, false}, std::pair{false, true}, std::pair{true, true}}) {
            const auto at = [&](float scale) {
                return draw(scene, camera, {Buffer::final}, [&](auto& q) {
                    q.width = height * 16 / 9, q.height = height, q.frames = height == 270 ? 512 : 128, q.ev100 = 14.0f;
                    q.settings.resolution_scale = scale, q.settings.ambient_occlusion = occlusion, q.settings.sky_visibility = sky;
                }).images[0];
            };
            const auto native = at(1);
            for (const float scale : {2.0f / 3, 0.5f}) {
                const auto small = at(scale);
                double error = 0, mean = 0;
                for (std::size_t i = 0; i < small.bytes.size(); ++i) mean += int{small.bytes[i]} - int{native.bytes[i]};
                error = rms(small.bytes, native.bytes);
                MESSAGE(height, " lines, scale ", scale, ", occlusion ", occlusion, ", sky ", sky, ", values: ", error, " of 255, brighter by ", mean / static_cast<double>(small.bytes.size()) * 4 / 3);
            }
        }
}

// MetalFX draws what moves and our own accumulation what rests. Neither the way from one to the other nor back may show.
double largest_patch(const Bytes& a, const Bytes& b) {
    double most = 0;
    for (std::size_t y = 0; y + 16 <= kHeight; y += 16)
        for (std::size_t x = 0; x + 16 <= kWidth; x += 16)
            for (std::size_t c = 0; c < 3; ++c) {
                int sum = 0;
                for (std::size_t j = 0; j < 256; ++j) {
                    const std::size_t i = ((y + j / 16) * kWidth + x + j % 16) * 4 + c;
                    sum += int{a[i]} - int{b[i]};
                }
                most = std::max(most, std::fabs(sum / 256.0));
            }
    return most;
}
TEST_CASE("the change between moving and resting shows no more than in the native picture") {
    for (const bool radiant : {false, true}) {
        Stage s;
        if (radiant) room_at_night(s);
        else benchmark_outdoors(s);
        const auto scene = s.extract(), same = s.extract(1);  // the same things as another scene count as a change
        const auto camera = [&](int i) {
            const float a = 0.6f + static_cast<float>(std::min(i, 30) - 30) * 0.004f;
            return radiant ? look({0.4f + (a - 0.6f) * 5, 1.6f, 5.6f}, {0, 1.1f, -0.5f}, 48) : look({7.2f * std::sin(a), 1.7f, 7.2f * std::cos(a)}, {0, 0.9f, 0}, 45);
        };
        // In the pictures after the last that moved, and after the scene was replaced: how much each differs from the one before.
        // `patch`: the most that the mean of 16 x 16 pixels changed, which a jump in brightness would show in.
        struct Steps { double comes = 0, rests = 0, goes = 0, patch = 0; };
        const auto steps = [&](float scale, render::Renderer& by) {
            Live live{.by = &by};
            for (int i = 0; i < 140; ++i)
                live.show({.scene = i < 100 ? scene : i % 2 == 0 ? same : scene, .camera = camera(i), .ev100 = radiant ? 6.0f : 14.0f, .settings = {.mode = radiant ? render::Mode::radiance : render::Mode::fast, .resolution_scale = scale}});
            live.finish();
            Steps out;
            std::string list;
            for (int i = 31; i < 140; ++i) {
                const double step = rms(live.all[static_cast<std::size_t>(i)], live.all[static_cast<std::size_t>(i - 1)]);
                double& most = i < 60 ? out.comes : i < 100 ? out.rests : out.goes;
                most = std::max(most, step);
                out.patch = std::max(out.patch, largest_patch(live.all[static_cast<std::size_t>(i)], live.all[static_cast<std::size_t>(i - 1)]));
                if (i < 48 || (i >= 98 && i < 106)) list += std::format(" {:.2f}", step);
            }
            MESSAGE(std::string(radiant ? "radiance" : "fast"), ", scale ", scale, ", values: ", out.comes, " coming to rest, ", out.rests, " at rest, ", out.goes, " moving again, largest patch ", out.patch, ":", list);
            return out;
        };
        const Steps native = steps(1, renderer());
        for (const float scale : {2.0f / 3, 0.5f}) {
            const Steps mixed = steps(scale, renderer()), own = steps(scale, without_metalfx());
            for (const Steps& s2 : {mixed, own}) {
                CHECK(s2.comes < 1.1 * native.comes);
                CHECK(s2.rests < 1.1 * native.rests);
                CHECK(s2.goes < 1.1 * native.goes);
                CHECK(s2.patch < 1.2 * native.patch + 0.2);
            }
        }
    }
}

TEST_CASE("our own upscaler draws while the size changes, until there is a scaler for the last size") {
    if (!has_metalfx()) return skip("MetalFX");
    Stage s;
    benchmark_outdoors(s);
    const auto scene = s.extract();
    const auto by = ok(render::Renderer::create(device(), {.shaders = AETHER_SHADER_DIR}));
    double slowest = 0;
    const auto show = [&](std::uint32_t width, bool cut) {
        const auto begun = std::chrono::steady_clock::now();
        const auto r = ok(by->live({.scene = scene, .camera = look({0.6f, 1.7f, 7.2f}, {0, 0.9f, 0}, 45), .width = width, .height = 270, .ev100 = 14.0f, .settings = {.resolution_scale = 0.5f}, .cut = cut, .read_back = true}));
        slowest = std::max(slowest, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begun).count());
        CHECK(r.upscaler_problem.empty());
        return r.upscaler;
    };
    // Not in one CHECK, which catches what a failed picture throws: the other seventy would be drawn then, and a GPU that has
    // failed may take its time for each.
    const auto shows = [&](std::uint32_t width, bool cut, render::Upscaler expected) {
        const render::Upscaler by_whom = show(width, cut);
        CHECK(by_whom == expected);
    };
    const auto becomes_metalfx = [&](std::uint32_t width) {
        for (const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20); std::chrono::steady_clock::now() < end;)
            if (show(width, false) == render::Upscaler::metalfx) return true;
        return false;
    };
    // A cut waits for it.
    shows(480, true, render::Upscaler::metalfx);
    slowest = 0;
    // Too short for each size.
    for (std::uint32_t width = 482; width < 520; width += 2)
        for (int i = 0; i < 3; ++i) shows(width, false, render::Upscaler::own);
    // Long enough for one to be begun, which is then not wanted any more.
    for (int i = 0; i < 12; ++i) shows(600, false, render::Upscaler::own);
    shows(640, false, render::Upscaler::own);
    const bool became = becomes_metalfx(640);
    CHECK(became);
    MESSAGE("slowest picture meanwhile, values: ", slowest, " ms");
    // A picture of another size in between costs nothing: the scaler is still there.
    ok(by->render({.scene = scene, .camera = look({0.6f, 1.7f, 7.2f}, {0, 0.9f, 0}, 45), .width = 200, .height = 100, .frames = 1, .ev100 = 14.0f, .buffers = {Buffer::final}}));
    shows(640, false, render::Upscaler::metalfx);
    // The renderer may go while one is being made.
    for (int i = 0; i < 10; ++i) show(700, false);
    ok(by->finish_live());
}

TEST_CASE("where MetalFX does not work, our own upscaler draws every picture") {
    if (!has_metalfx()) return skip("MetalFX");
    Stage s;
    benchmark_outdoors(s);
    const render::LiveRequest q{.scene = s.extract(), .camera = look({0.6f, 1.7f, 7.2f}, {0, 0.9f, 0}, 45), .ev100 = 14.0f, .settings = {.resolution_scale = 0.5f}};
    for (const int works : {0, 5}) {  // so many pictures, before it breaks
        const auto by = ok(render::Renderer::create(device(), {.shaders = AETHER_SHADER_DIR}));
        Live live{.by = by.get()};
        for (int i = 0; i < works; ++i) live.show(q);
        CHECK(live.state.upscaler == (works == 0 ? render::Upscaler::none : render::Upscaler::metalfx));
        {
            const BrokenMetalFX broken;
            for (int i = 0; i < 3; ++i) live.show(q);
        }
        for (int i = 0; i < 3; ++i) live.show(q);  // and not again
        CHECK(live.state.upscaler == render::Upscaler::own);
        CHECK(live.state.upscaler_problem.find("broken for a test") != std::string::npos);
        live.finish();
        CHECK(live.all.size() == static_cast<std::size_t>(works) + 6);
    }
}
