// The clouds of the computed sky: that what lights the scene is what one sees, and that both stay calm while they drift.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <functional>
#include <numbers>
#include <tuple>

#include "gpu.h"

using namespace test;

namespace {
double luminance(Vec3 c) { return static_cast<double>(0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z); }
constexpr float kDegrees = 0.0174532925f;

// Level white ground, seen from above, under a sun without a disk.
struct Field {
    Stage s;
    EntityId air;
    Field(double sun, const char* sky, double wide = 0) {
        const std::string turn = std::format(R"({{"rotation":{{"deg":[{},0,0]}}}})", -sun);
        s.add({{"DirectionalLight", std::format(R"({{"lux":100000,"cast_shadows":false,"angular_diameter":{}}})", wide)}, {"Transform", turn}});
        air = s.add({{"SkyLight", sky}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[1000,1,1000]})"}, {"Material", R"({"base_color":[1,1,1],"roughness":1})"}});
    }
    std::shared_ptr<const render::RenderScene> at(double seconds, std::uint64_t tick = 0) { return s.extractor.extract(s.world, 1, tick, nullptr, seconds); }
};
const render::RenderCamera kDown = look({0, 5, 0}, {0, 0, 0.01f}, 2);

double sky_on_ground(const std::shared_ptr<const render::RenderScene>& scene) {
    const auto r = draw(scene, kDown, {Buffer::indirect}, [](auto& q) { q.width = q.height = 32; q.settings.ambient_occlusion = q.settings.sky_visibility = false; q.settings.aerial_perspective = 0; });
    return luminance(mean(r.images[0], 16, 16, 4));
}
}  // namespace

TEST_CASE("clouds are there unless the scene says otherwise, and light it as they look") {
    for (const double sun : {60.0, 15.0}) {
        CAPTURE(sun);
        Field cloudy(sun, R"({"diffuse":1})"), clear(sun, R"({"cloud_cover":0,"diffuse":1})");
        CHECK(cloudy.at(0)->sky.clouds == 0.4f);  // the level that was set beside Unreal's, to the bit
        CHECK(clear.at(0)->sky.clouds == 0);
        const double lit[2] = {sky_on_ground(clear.at(0)), sky_on_ground(cloudy.at(0))};
        // The same from the background: light through a level surface, from the upper halves of five square views.
        double seen[2]{};
        double brightest[2]{};
        for (const int with : {0, 1}) {
            const auto scene = (with == 1 ? cloudy : clear).at(0);
            double sum = 0, total = 0;
            for (const Vec3 to : {Vec3{0, 1, 0}, Vec3{1, 0, 0}, Vec3{-1, 0, 0}, Vec3{0, 0, 1}, Vec3{0, 0, -1}}) {
                const auto r = draw(scene, look({0, 5, 0}, {to.x, 5 + to.y, to.z}, 90), {Buffer::hdr}, [](auto& q) { q.frames = 32; q.settings.aerial_perspective = 0; });
                for (std::uint32_t y = 0; y < (to.y > 0 ? 256u : 128u); ++y)
                    for (std::uint32_t x = 0; x < 256; ++x) {
                        const double u = (x + 0.5) / 128 - 1, v = 1 - (y + 0.5) / 128, w = std::pow(1 + u * u + v * v, -1.5);
                        const double up = (to.y > 0 ? 1 : v) / std::sqrt(1 + u * u + v * v), nits = luminance(pixel(r.images[0], x, y));
                        total += w * up;
                        sum += w * up * nits;
                        brightest[with] = std::max(brightest[with], nits);
                    }
            }
            seen[with] = sum / total;
        }
        MESSAGE("sun at ", sun, ": the sky's light on level ground, clear ", lit[0], ", with clouds ", lit[1], "; as seen ", seen[0], " and ", seen[1], "; brightest ", brightest[0], " and ", brightest[1]);
        CHECK(relative(lit[1], seen[1]) < 0.05);
        CHECK(lit[1] > 1.05 * lit[0]);  // white heaps in place of blue air
    }
}

TEST_CASE("clouds cover the share of the sky that the setting says, and 1 covers all of it") {
    // A sun overhead whose disk is as wide as the sky, less the same picture without a disk: what is left is the disk as it comes through the clouds, so each pixel says
    // how much they hide there. All of the sky, weighted as level ground sees it, from 16 places spread evenly over the 48 km after which the map of the clouds repeats.
    constexpr Vec3 kTo[]{{0, 1, 0}, {1, 0, 0}, {-1, 0, 0}, {0, 0, 1}, {0, 0, -1}};
    const auto disk = [&](Field& with, Field& without, const Vec3& to, float x, float z) {
        const auto view = look({x, 5, z}, {x + to.x * 10, 5 + to.y * 10, z + to.z * 10 + (to.y > 0 ? 0.01f : 0)}, 90);
        std::vector<double> left(64 * 64);
        for (Field* field : {&with, &without}) {
            const auto r = draw(field->at(0), view, {Buffer::hdr}, [](auto& q) { q.width = q.height = 64, q.frames = 4, q.settings.aerial_perspective = 0; });
            for (std::uint32_t i = 0; i < 64 * 64; ++i) left[i] += (field == &with ? 1 : -1) * luminance(pixel(r.images[0], i % 64, i / 64));
        }
        return left;
    };
    std::array<std::vector<double>, 5> open;
    {
        const char* clear = R"({"cloud_cover":0})";
        Field with(90, clear, std::numbers::pi), without(90, clear);
        for (std::size_t i = 0; i < 5; ++i) open[i] = disk(with, without, kTo[i], 0, 0);
    }
    for (const double wanted : {0.16, 0.35, 0.6, 0.85, 1.0}) {
        const std::string sky = std::format(R"({{"cloud_cover":{}}})", wanted);
        Field with(90, sky.c_str(), std::numbers::pi), without(90, sky.c_str());
        double hidden = 0, all = 0;
        for (int place = 0; place < 16; ++place)
            for (std::size_t i = 0; i < 5; ++i) {
                const auto seen = disk(with, without, kTo[i], static_cast<float>(place % 4) * 12000, static_cast<float>(place / 4) * 12000);
                for (std::uint32_t y = 0; y < (i == 0 ? 64u : 31u); ++y)
                    for (std::uint32_t x = 0; x < 64; ++x) {
                        const double u = (x + 0.5) / 32 - 1, v = 1 - (y + 0.5) / 32, w = (i == 0 ? 1 : v) * std::pow(1 + u * u + v * v, -2);
                        all += w;
                        hidden += w * (1 - seen[y * 64 + x] / open[i][y * 64 + x]);
                    }
            }
        MESSAGE("cloud_cover ", wanted, ": ", hidden / all, " of the sky is hidden");
        CHECK(std::fabs(hidden / all - wanted) < 0.06);
        if (wanted == 1.0) CHECK(hidden / all > 0.985);
    }
}

TEST_CASE("clouds look the same every time, from day to night") {
    for (const double sun : {90.0, 30.0, 3.0, -2.0, -8.0}) {
        CAPTURE(sun);
        Field field(sun, R"({"cloud_cover":0.53})");
        std::vector<std::vector<float>> seen;
        for (const float yaw : {0.0f, 180.0f, 0.0f}) {
            const Vec3 to{std::sin(yaw * kDegrees) * 10, 5 + 4, std::cos(yaw * kDegrees) * 10};
            seen.push_back(draw(field.at(30), look({0, 5, 0}, to, 60), {Buffer::hdr}, [](auto& q) { q.frames = 4; q.ev100 = {}; }).images[0].values);
        }
        CHECK(std::ranges::all_of(seen[0], [](float v) { return std::isfinite(v) && v >= 0; }));
        CHECK(std::ranges::all_of(seen[1], [](float v) { return std::isfinite(v) && v >= 0; }));
        CHECK(seen[0] == seen[2]);
        CHECK(seen[0] != seen[1]);
    }
}

TEST_CASE("long after sunset the arc over the sunken sun does not light every cloud") {
    // Away from the sun, a closed layer against the same sky without clouds. With the plain mean of the sky the clouds were far brighter than it, and orange.
    double light[2]{}, red[2]{};
    for (const int with : {0, 1}) {
        Field field(-8, with == 1 ? R"({"cloud_cover":1})" : R"({"cloud_cover":0})");
        const auto r = draw(field.at(30), look({0, 5, 0}, {0, 15, 10}, 40), {Buffer::hdr}, [](auto& q) { q.frames = 32; q.ev100 = {}; });
        const Vec3 c = mean(r.images[0], 128, 128, 100);
        light[with] = luminance(c);
        red[with] = static_cast<double>(c.x / c.y);
    }
    MESSAGE("sun at -8: a closed layer over the clear sky ", light[1] / light[0], ", red to green ", red[0], " and ", red[1]);
    CHECK(light[1] < 0.95 * light[0]);  // 0.77; with the plain mean of the sky 1.64, with at most twice what level ground gets 1.11
    CHECK(red[1] < 2.0);  // 1.66; with the plain mean 2.39
}

TEST_CASE("the light of drifting clouds follows them without steps") {
    // A minute of the simulation in 900 pictures, and then as long a rest as the tables need.
    Field field(30, "{}");
    constexpr int kDrifts = 900, kRests = 200;
    constexpr double kFrom = 100, kSeconds = 60;
    for (const auto mode : {render::Mode::fast, render::Mode::radiance}) {
        CAPTURE(std::string(render::to_string(mode)));
        std::vector<double> light;
        const auto take = [&](const render::LiveResult& r) {
            for (const auto& p : r.pictures) {
                double sum = 0;
                for (std::size_t y = 0; y < p.height; ++y)
                    for (std::size_t x = 0; x < p.width; ++x) sum += static_cast<double>(p.rgba[y * p.pitch + x * 4 + 1]);
                light.push_back(sum / static_cast<double>(std::size_t{p.width} * p.height));
            }
        };
        std::shared_ptr<const render::RenderScene> scene;
        for (int i = 0; i < kDrifts + kRests; ++i) {
            if (i < kDrifts) scene = field.at(kFrom + kSeconds * i / (kDrifts - 1), static_cast<std::uint64_t>(i));
            render::LiveRequest q{.scene = scene, .camera = kDown, .width = 64, .height = 64, .ev100 = 14.0f, .cut = i == 0, .read_back = true};
            q.settings.mode = mode;
            take(ok(renderer().live(q)));
        }
        take(ok(renderer().finish_live()));
        REQUIRE(light.size() == kDrifts + kRests);
        double step = 0;
        for (std::size_t i = 60; i < kDrifts; ++i) step = std::max(step, std::fabs(light[i] - light[i - 1]));
        const double least = *std::min_element(light.begin() + 60, light.end()), most = *std::max_element(light.begin() + 60, light.end());
        const auto fresh = [&] {
            light.clear();
            for (int i = 0; i < kRests; ++i) {
                render::LiveRequest q{.scene = scene, .camera = kDown, .width = 64, .height = 64, .ev100 = 14.0f, .cut = i == 0, .read_back = true};
                q.settings.mode = mode;
                take(ok(renderer().live(q)));
            }
            take(ok(renderer().finish_live()));
            return light.back();
        };
        const double last = light.back(), anew = fresh();
        MESSAGE(std::string(render::to_string(mode)), ", of 255: ", least, " to ", most, " while they drift; the largest step ", step, "; at the end ", last, ", made anew ", anew);
        CHECK(step < 0.35);
        CHECK(std::fabs(last - anew) < 0.5);
    }
}

namespace {
using Bytes = std::vector<std::uint8_t>;
// `count` pictures of a live view, 480 x 270; gives those from number `from` on.
void film(int count, int from, const std::function<void(int, render::LiveRequest&)>& at, const std::function<void(const Bytes&)>& got) {
    int n = 0;
    const auto take = [&](const render::LiveResult& r) {
        for (const auto& p : r.pictures) {
            if (n++ < from) continue;
            Bytes tight(std::size_t{p.width} * p.height * 4);
            for (std::size_t y = 0; y < p.height; ++y) std::memcpy(&tight[y * p.width * 4], p.rgba.data() + y * p.pitch, std::size_t{p.width} * 4);
            got(tight);
        }
    };
    for (int i = 0; i < count; ++i) {
        render::LiveRequest q{.scene = {}, .camera = {}, .width = 480, .height = 270, .ev100 = 14.0f, .cut = i == 0, .read_back = true};
        at(i, q);
        take(ok(renderer().live(q)));
    }
    take(ok(renderer().finish_live()));
}
}  // namespace

TEST_CASE("clouds that drift do not flicker") {
    // Means of 8 x 8 pixels, from one picture to the next. Nothing else is in view, and a cloud goes a twentieth of a pixel meanwhile.
    for (const double sun : {45.0, 6.0}) {
        Field field(sun, "{}");
        for (const float yaw : {0.0f, 180.0f}) {
            std::vector<float> before, steps;
            film(160, 80, [&](int i, auto& q) {
                q.scene = field.at(100 + i / 60.0, static_cast<std::uint64_t>(i));
                q.camera = look({0, 5, 0}, {std::sin(yaw * kDegrees) * 10, 5 + 4, std::cos(yaw * kDegrees) * 10}, 40);
                q.ev100 = sun > 10 ? 14.3f : 12.0f;
            }, [&](const Bytes& p) {
                std::vector<float> now(std::size_t{60} * 33);
                for (std::size_t y = 0; y < 33 * 8; ++y)
                    for (std::size_t x = 0; x < 480; ++x) now[y / 8 * 60 + x / 8] += static_cast<float>(p[(y * 480 + x) * 4 + 1]) / 64;
                for (std::size_t k = 0; k < before.size(); ++k) steps.push_back(std::fabs(now[k] - before[k]));
                before = std::move(now);
            });
            std::ranges::sort(steps);
            const float usual = steps[steps.size() / 2], rare = steps[steps.size() * 999 / 1000], most = steps.back();
            MESSAGE("sun at ", sun, std::string(yaw == 0 ? ", away from it" : ", towards it"), ", of 255 per picture: ", usual, " usually, ", rare, " in one of a thousand, ", most, " at most");
            CHECK(rare < 1);
            CHECK(most < 2);
        }
    }
}

TEST_CASE("clouds at rest arrive at the averaged picture, and are only a little softer where fewer pixels are drawn") {
    Stage s;
    benchmark_outdoors(s);
    const auto scene = s.extract();
    CHECK(scene->sky.clouds > 0);
    const auto camera = look({0.6f, 1.7f, 7.2f}, {0, 0.9f, 0}, 45);
    render::Settings settings{.ambient_occlusion = false};
    const auto native = draw(scene, camera, {Buffer::final}, [&](auto& q) { q.width = 480, q.height = 270, q.frames = 512, q.ev100 = 14.0f, q.settings = settings; }).images[0].bytes;
    for (const auto& [scale, count, limit] : {std::tuple(1.0f, 136, 0.5), std::tuple(2.0f / 3, 296, 1.0), std::tuple(0.5f, 520, 1.5)}) {
        settings.resolution_scale = scale;
        Bytes last;
        film(count, count - 1, [&](int, auto& q) { q.scene = scene, q.camera = camera, q.settings = settings; }, [&](const Bytes& p) { last = p; });
        REQUIRE(last.size() == native.size());
        double sum = 0;
        for (std::size_t i = 0; i < last.size(); ++i) sum += (int{last[i]} - int{native[i]}) * (int{last[i]} - int{native[i]});
        const double error = std::sqrt(sum / static_cast<double>(last.size()) * 4 / 3);
        MESSAGE("scale ", scale, ": ", error, " of 255 from the native average after ", count, " pictures");
        CHECK(error < limit);  // without clouds 0.17, 0.21 and 0.22
    }
}

TEST_CASE("a view that turns finds its clouds without ghosts or dots") {
    // The picture at the end of a slow turn against the one that stood there all the time.
    Field field(35, "{}");
    const auto scene = field.at(50);
    constexpr std::uint32_t kWide = 640, kHigh = 360;
    const auto film = [&](bool turns, int count) {
        std::vector<std::uint8_t> last;
        const auto take = [&](const render::LiveResult& r) {
            for (const auto& p : r.pictures) {
                last.resize(std::size_t{kWide} * kHigh * 4);
                for (std::size_t y = 0; y < kHigh; ++y) std::memcpy(&last[y * kWide * 4], p.rgba.data() + y * p.pitch, std::size_t{kWide} * 4);
            }
        };
        for (int i = 0; i < count; ++i) {
            const float yaw = (turns ? static_cast<float>(count - 1 - i) / -6 : 0.0f) * kDegrees;
            render::LiveRequest q{.scene = scene, .camera = look({0, 5, 0}, {std::sin(yaw) * 10, 5 + 4, -std::cos(yaw) * 10}, 50), .width = kWide, .height = kHigh, .ev100 = 14.0f, .cut = i == 0, .read_back = i + 1 == count};
            take(ok(renderer().live(q)));
        }
        take(ok(renderer().finish_live()));
        return last;
    };
    const auto rest = film(false, 200), turned = film(true, 90);
    REQUIRE(rest.size() == turned.size());
    double all = 0, edge = 0;  // rms, of 255: the last 32 columns came into view at the end
    std::size_t n = 0, m = 0;
    for (std::size_t y = 0; y < kHigh * 2 / 3; ++y)
        for (std::size_t x = 0; x < kWide; ++x)
            for (std::size_t c = 0; c < 3; ++c) {
                const double d = static_cast<double>(rest[(y * kWide + x) * 4 + c]) - static_cast<double>(turned[(y * kWide + x) * 4 + c]);
                if (x + 32 < kWide) all += d * d, ++n;
                else edge += d * d, ++m;
            }
    all = std::sqrt(all / static_cast<double>(n)), edge = std::sqrt(edge / static_cast<double>(m));
    MESSAGE("of 255, rms: ", all, " from the picture at rest, ", edge, " where the sky came into view last");
    CHECK(all < 3);
    CHECK(edge < 5);
}
