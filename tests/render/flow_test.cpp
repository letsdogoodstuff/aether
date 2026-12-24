// Water that flows and falls: how fast, where to, and what stands still beside it.
#include <algorithm>
#include <array>
#include <format>

#include "falls.h"
#include "film.h"

using namespace test;

namespace {
constexpr std::string_view kPlane = R"({"mesh":"asset:plane"})", kBox = R"({"mesh":"asset:box"})", kSky = R"({"nits":100})";
constexpr float kPi = 3.14159265f;
std::string place(double x, double y, double z, double sx = 1, double sy = 1, double sz = 1) {
    return std::format(R"({{"position":[{},{},{}],"scale":[{},{},{}]}})", x, y, z, sx, sy, sz);
}
constexpr std::string_view kBlack = R"({"base_color":[0,0,0],"roughness":1})";
std::string black_water(double flow, double foam = 0, double wave_height = 0) {
    return std::format(R"({{"base_color":[0.01,0.01,0.01],"clear_depth":4,"wave_height":{},"foam":{},"flow":{}}})", wave_height, foam, flow);
}

// A river 4 m wide that runs towards +Z at the height 3.6 m, falls over an edge at z = 0 as water with that speed does, and runs on at
// the height 0. V is in metres along its course.
constexpr float kLip = 1.5f, kFallen = 3.6f;  // m/s, m
constexpr double kFlow = 1.5;                 // as kLip
float reach_of(float drop) { return kLip * std::sqrt(2 * drop / 9.81f); }
render::MeshData river(bool falls = true, float after = 10) {
    std::vector<std::array<float, 2>> course{{-8, kFallen}, {-4, kFallen}, {0, kFallen}};  // z, y
    if (falls) {
        for (int i = 1; i <= 24; ++i) {
            const float drop = kFallen * static_cast<float>(i * i) / (24 * 24);
            course.push_back({reach_of(drop), kFallen - drop});
        }
        if (after > 0)
            for (const float z : {0.05f, 1.0f, 4.0f, after}) course.push_back({reach_of(kFallen) + z, 0});
    }
    render::MeshData data;
    float v = 0;
    for (std::size_t i = 0; i < course.size(); ++i) {
        const auto& before = course[i == 0 ? 0 : i - 1];
        const auto& next = course[std::min(i + 1, course.size() - 1)];
        if (i > 0) v += std::hypot(course[i][0] - before[0], course[i][1] - before[1]);
        const float dz = next[0] - before[0], dy = next[1] - before[1], l = std::hypot(dz, dy);
        for (const float u : {0.0f, 1.0f}) {
            data.positions.push_back({4 * u - 2, course[i][1], course[i][0]});
            data.normals.push_back({0, dz / l, -dy / l});
            data.tangents.push_back({1, 0, 0, 1});
            data.uvs.push_back({u, v});
        }
        const auto n = static_cast<std::uint32_t>(2 * i);
        if (i > 0) data.indices.insert(data.indices.end(), {n - 2, n, n - 1, n - 1, n, n + 1});
    }
    return data;
}
// Two triangles of 40 x 40 m on a level.
render::MeshData sheet(std::vector<std::array<float, 2>> uvs) {
    render::MeshData data;
    data.positions = {{-20, 0, -20}, {-20, 0, 20}, {20, 0, -20}, {20, 0, 20}};
    data.normals.assign(4, {0, 1, 0});
    data.uvs = std::move(uvs);
    data.indices = {0, 1, 2, 2, 1, 3};
    return data;
}
struct Meshes final : render::MeshSource {
    std::shared_ptr<const render::Mesh> mesh;
    explicit Meshes(render::MeshData data) : mesh(ok(render::Mesh::create("own", std::move(data)))) {}
    std::shared_ptr<const render::Mesh> find_mesh(std::string_view reference) override { return reference == "own.glb" ? mesh : render::builtin_mesh(reference); }
};
constexpr std::string_view kOwn = R"({"mesh":"own.glb"})";

std::shared_ptr<const render::RenderScene> at(Stage& s, std::uint64_t tick) {
    return s.extractor.extract(s.world, s.world.revision(), tick, nullptr, static_cast<double>(tick) / 60);
}
std::vector<render::Image> drawn(const std::shared_ptr<const render::RenderScene>& scene, const render::RenderCamera& camera, std::vector<Buffer> buffers = {Buffer::hdr}, std::uint32_t size = 256) {
    return draw(scene, camera, std::move(buffers), [&](auto& q) { q.width = q.height = size; q.ev100 = 8; q.frames = 1; q.settings.aerial_perspective = 0; }).images;
}
double green(const render::Image& image, int x, int y) { return static_cast<double>(pixel(image, static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(y)).y); }
double green(const render::Image& image, double x, double y) {  // between pixels
    const int i = static_cast<int>(std::floor(x)), j = static_cast<int>(std::floor(y));
    const double a = x - i, b = y - j;
    return (green(image, i, j) * (1 - a) + green(image, i + 1, j) * a) * (1 - b) + (green(image, i, j + 1) * (1 - a) + green(image, i + 1, j + 1) * a) * b;
}
double difference(const render::Image& a, const render::Image& b) {
    double sum = 0, all = 0;
    for (std::size_t i = 0; i < a.values.size(); ++i) sum += static_cast<double>(std::fabs(a.values[i] - b.values[i])), all += static_cast<double>(a.values[i]);
    return sum / all;
}
}  // namespace

TEST_CASE("flow carries what is on the water towards rising V, as fast as it says") {
    // How many rows down the picture has moved, that is towards +Z: where it differs least from the one before.
    const auto rows = [](const render::Image& a, const render::Image& b) {
        int best = 0;
        double least = 1e30;
        for (int by = -30; by <= 30; ++by) {
            double sum = 0;
            for (int y = 40; y < 216; y += 2)
                for (int x = 40; x < 216; x += 2) sum += std::fabs(green(a, x, y) - green(b, x, y + by));
            if (sum < least) least = sum, best = by;
        }
        return best;
    };
    const auto moved = [&](std::string_view mesh, double flow, double turned, render::MeshSource* source = nullptr) {
        Stage s;
        s.extractor = render::Extractor(source);
        s.add({{"SkyLight", kSky}});
        s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, -0.12, 0, 40, 1, 40)}, {"Material", kBlack}});
        const double size = source != nullptr ? 1 : 40;
        s.add({{"MeshRenderer", mesh}, {"Transform", std::format(R"({{"scale":[{0},1,{0}],"rotation":{{"deg":[0,{1},0]}}}})", size, turned)}, {"Material", black_water(flow, 1, 0.05)}});
        const auto camera = look({0, 6, 0.01f}, {0, 0, 0}, 40);
        const auto first = at(s, 600), later = at(s, 612);
        CHECK(later->issues.empty());
        return rows(drawn(first, camera)[0], drawn(later, camera)[0]);
    };
    // A fifth of a second at 1 m/s, and 256 rows show 2 * 6 * tan 20 degrees = 4.37 m.
    Meshes bare(sheet({{0, 0}, {0, 1}, {1, 0}, {1, 1}}));  // no tangents: the way of V follows from the picture
    const int with = moved(kPlane, 1, 0), against = moved(kPlane, 1, 180), backwards = moved(kPlane, -1, 0), still = moved(kPlane, 0, 0), without_tangents = moved(kOwn, 1, 0, &bare);
    CAPTURE(with);
    CAPTURE(against);
    CAPTURE(backwards);
    CAPTURE(still);
    CAPTURE(without_tangents);
    CHECK(std::abs(with - 12) <= 2);
    CHECK(std::abs(against + 12) <= 2);
    CHECK(std::abs(backwards + 12) <= 2);
    CHECK(std::abs(still) <= 2);
    CHECK(std::abs(without_tangents - 12) <= 2);
}

TEST_CASE("level water stays still on a mesh whose texture coordinates do not say where it would run") {
    const auto seen = [](std::vector<std::array<float, 2>> uvs, double flow, std::size_t issues) {
        Meshes meshes(sheet(std::move(uvs)));
        Stage s;
        s.extractor = render::Extractor(&meshes);
        s.add({{"SkyLight", kSky}});
        s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, -0.12, 0, 40, 1, 40)}, {"Material", kBlack}});
        s.add({{"MeshRenderer", kOwn}, {"Transform", place(0, 0, 0)}, {"Material", black_water(flow, 1, 0.05)}});
        const auto scene = at(s, 600);
        CHECK(scene->issues.size() == issues);
        return drawn(scene, look({0, 6, 0.01f}, {0, 0, 0}, 40))[0];
    };
    CHECK(difference(seen({}, 0, 0), seen({}, 1, 1)) < 1e-4);
    const std::vector<std::array<float, 2>> same{{0, 0.5f}, {0, 0.5f}, {1, 0.5f}, {1, 0.5f}};
    CHECK(difference(seen(same, 0, 0), seen(same, 1, 1)) < 1e-4);
}

TEST_CASE("a scene knows when the one was that its motion is from") {
    Stage s;
    const auto seconds = [&](std::uint64_t tick) { return at(s, tick)->previous_seconds * 60; };
    CHECK(seconds(6) == doctest::Approx(6));  // none before it
    CHECK(seconds(9) == doctest::Approx(6));
    CHECK(seconds(9) == doctest::Approx(6));  // the same tick again
    CHECK(seconds(10) == doctest::Approx(9));
}

TEST_CASE("a fall is found in a river that runs level before it and after it") {
    const render::MeshData falls = river(), level = river(false);
    const Mat4 moved{.m = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 10, 0, 0, 1}};
    const auto feet = render::feet_of(falls, {0, static_cast<std::uint32_t>(falls.indices.size())}, moved);
    REQUIRE(feet.size() == 1);
    CHECK(feet[0].height > kFallen - 0.2f);
    CHECK(feet[0].height <= kFallen);
    CHECK(std::fabs(feet[0].a.y) < 0.01f);
    CHECK(std::fabs(feet[0].b.y) < 0.01f);
    CHECK(std::fabs(std::fabs(feet[0].a.x - feet[0].b.x) - 4) < 0.01f);
    CHECK(std::fabs((feet[0].a.x + feet[0].b.x) / 2 - 10) < 0.01f);
    CHECK(render::feet_of(level, {0, static_cast<std::uint32_t>(level.indices.size())}, moved).empty());
}

namespace {
// The river before a black rock, seen from the front: 1.8 m high at the middle, 9 m from the edge.
struct Cascade {
    static constexpr int kSize = 512;
    Meshes meshes{river()};
    Stage s;
    float begins = 0;  // how far below the edge it is steep
    explicit Cascade(double foam = 0) {
        s.extractor = render::Extractor(&meshes);
        s.add({{"SkyLight", kSky}});
        s.add({{"MeshRenderer", kOwn}, {"Transform", place(0, 0, 0)}, {"Material", black_water(kFlow, foam)}});
        s.add({{"MeshRenderer", kBox}, {"Transform", place(0, 1.5, -4.1, 8, 4, 8)}, {"Material", kBlack}});
        begins = kFallen - render::feet_of(meshes.mesh->data(), meshes.mesh->data().parts[0], {})[0].height;
    }
    static render::RenderCamera camera() { return look({0, 1.8f, 9}, {0, 1.8f, 0}, 40); }
    float scale(float drop) const { return static_cast<float>(kSize) / 2 / (std::tan(20 * kPi / 180) * (9 - reach_of(begins + drop))); }  // pixels per metre
    int row(float drop) const { return static_cast<int>(static_cast<float>(kSize) / 2 - (kFallen - begins - drop - 1.8f) * scale(drop)); }
    std::vector<double> across(const render::Image& image, float drop) const {
        std::vector<double> out;
        for (float x = -1.6f; x < 1.6f; x += 0.03f) out.push_back(green(image, kSize / 2 + static_cast<int>(std::floor(x * scale(drop))), row(drop)));
        return out;
    }
};
double alike(const std::vector<double>& a, const std::vector<double>& b) {
    double ab = 0, aa = 0, bb = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const double x = a[i] - middle_of(a), y = b[i] - middle_of(b);
        ab += x * y, aa += x * x, bb += y * y;
    }
    return ab / std::sqrt(aa * bb);
}
}  // namespace

TEST_CASE("water falls as fast as gravity makes it, and is the whiter for it") {
    Cascade c;
    const auto seen = [&](std::uint64_t tick) { return drawn(at(c.s, tick), Cascade::camera(), {Buffer::hdr}, Cascade::kSize)[0]; };
    const auto first = seen(600), later = seen(615);  // a quarter of a second
    const float drop = 1, speed = std::sqrt(kLip * kLip + 2 * 9.81f * drop), then = speed * 0.25f + 9.81f / 2 * 0.0625f;
    const double carried = alike(c.across(first, drop), c.across(later, drop + then)), stayed = alike(c.across(first, drop), c.across(later, drop));
    MESSAGE("after a quarter of a second the streaks from 1 m below the edge are ", then, " m lower: likeness ", carried, ", and at the old place ", stayed);
    CHECK(carried > 0.7);
    CHECK(stayed < 0.5);
    const auto light = [&](float from) {
        double sum = 0;
        for (int i = 0; i < 10; ++i) sum += middle_of(c.across(first, from + 0.05f * static_cast<float>(i))) / 10;
        return sum;
    };
    MESSAGE("light of the sheet near its edge ", light(0.1f), ", 3 m below it ", light(2.8f));
    CHECK(light(2.8f) > 1.5 * light(0.1f));
    CHECK(difference(first, seen(600)) == 0);  // the same moment, the same picture
}

TEST_CASE("a sheet that falls tears into gaps that show the rock, and only where it is fast") {
    // The same sheet before a rock that glows and before one that does not: what the difference shows is what comes through.
    const auto seen = [](double nits) {
        Cascade c;
        c.s.add({{"MeshRenderer", kBox}, {"Transform", place(0, 1.5, -0.1, 8, 4, 0.1)}, {"Material", std::format(R"({{"base_color":[0,0,0],"roughness":1,"emissive_nits":{},"emissive_lights":false}})", nits)}});
        const auto image = drawn(at(c.s, 600), Cascade::camera(), {Buffer::hdr}, Cascade::kSize)[0];
        return std::array{c.across(image, 0.15f), c.across(image, 3)};
    };
    const auto bright = seen(1000), dark = seen(0);
    const auto through = [&](std::size_t where) {
        std::vector<double> share;
        for (std::size_t i = 0; i < bright[where].size(); ++i) share.push_back((bright[where][i] - dark[where][i]) / 1000);
        std::ranges::sort(share);
        return share;
    };
    const auto slow = through(0), fast = through(1);
    MESSAGE("of the rock's light comes through, median and most: ", slow[slow.size() / 2], " and ", slow.back(), " near the edge, ", fast[fast.size() / 2], " and ", fast.back(), " at 3 m below it");
    CHECK(fast.back() > 0.7);
    CHECK(fast[fast.size() / 2] < 0.3);
    CHECK(slow.back() < 0.5);
}

TEST_CASE("water foams and ripples where a fall arrives, also if it does neither by itself") {
    Meshes meshes(river(true, 0));  // the sheet ends at the height 0
    const auto pool = [&](double foam, std::string_view sky, std::uint64_t tick, bool sun = false) {
        Stage s;
        s.extractor = render::Extractor(&meshes);
        s.add({{"SkyLight", sky}});
        s.add({{"MeshRenderer", kOwn}, {"Transform", place(0, 0, 0)}, {"Material", black_water(kFlow, foam)}});
        s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, 0.05, 0, 60, 1, 60)}, {"Material", black_water(0)}});
        if (sun) s.add({{"DirectionalLight", R"({"lux":100000})"}, {"Transform", R"({"rotation":{"deg":[-50,0,0]}})"}});  // behind the camera
        return at(s, tick);
    };
    const auto light = [&](double foam, float z) { return static_cast<double>(mean(drawn(pool(foam, kSky, 600), look({0, 6, z + 0.01f}, {0, 0, z}, 20))[0], 128, 128, 20).y); };
    const float foot = reach_of(kFallen);
    const std::array near{light(0, foot + 0.5f), light(0.5, foot + 0.5f), light(1, foot + 0.5f)};
    const std::array far{light(0, foot + 8), light(1, foot + 8)};
    MESSAGE("light of the pool at the foot without foam, with half and with all of it: ", near[0], ", ", near[1], ", ", near[2], "; 8 m away ", far[0], " and ", far[1]);
    CHECK(near[1] > near[0] + 10);
    CHECK(near[2] > near[1] + 10);
    CHECK(far[0] == far[1]);
    // Ripples: seen by what they mirror of a sky that is brighter lower down. Without a sun it would be black.
    const auto ripples = [&](float z) {
        const auto camera = look({0, 1.5f, z + 3}, {0, 0, z}, 20);
        const auto first = drawn(pool(0, R"({"clouds":0})", 600, true), camera)[0], later = drawn(pool(0, R"({"clouds":0})", 615, true), camera)[0];
        REQUIRE(mean(first, 128, 128, 100).y > 1);
        return difference(first, later);
    };
    const double at_foot = ripples(foot + 1), away = ripples(foot + 9);
    MESSAGE("a quarter of a second changes the pool by ", at_foot, " of its light 1 m from the foot, and by ", away, " at 9 m");
    CHECK(at_foot > 0.02);
    CHECK(away < 0.001);
}

TEST_CASE("the picture moves only where water flows") {
    Meshes meshes(river());
    const auto seen = [&](std::string_view material, std::uint64_t tick) {
        Stage s;
        s.extractor = render::Extractor(&meshes);
        s.add({{"SkyLight", kSky}});
        s.add({{"DirectionalLight", R"({"lux":1000})"}, {"Transform", R"({"rotation":{"deg":[-50,30,0]}})"}});
        s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, -0.15, 0, 60, 1, 60)}, {"Material", R"({"base_color":[0.3,0.3,0.3],"base_color_texture":"asset:tiles"})"}});
        s.add({{"MeshRenderer", kBox}, {"Transform", place(0, 1.4, -4.2, 4, 3, 8)}, {"Material", R"({"base_color":[0.2,0.2,0.2]})"}});
        s.add({{"MeshRenderer", kPlane}, {"Transform", place(11, 0, 2, 10, 1, 10)}, {"Material", black_water(0)}});  // still water beside it, too far for the ripples from the foot
        s.add({{"MeshRenderer", kOwn}, {"Transform", place(0, 0, 0)}, {"Material", material}});
        return drawn(at(s, tick), look({6, 6, 16}, {4, 0.5f, 0}, 50))[0];
    };
    // Where the river is, one that glows and lets nothing through says: through the gaps of a sheet that falls one sees what is behind it.
    const std::string water = black_water(kFlow, 0.6, 0.03);
    const auto glowing = seen(R"({"base_color":[0,0,0],"emissive_nits":5000,"emissive_lights":false})", 600), first = seen(water, 600), later = seen(water, 612);
    std::array<std::array<int, 2>, 2> pixels{};  // [the river is there][it has changed]
    for (int y = 0; y < 256; ++y)
        for (int x = 0; x < 256; ++x) ++pixels[green(glowing, x, y) > 1000][green(first, x, y) != green(later, x, y)];
    MESSAGE("of ", pixels[1][0] + pixels[1][1], " pixels of the river ", pixels[1][1], " have changed after a fifth of a second, of ", pixels[0][0] + pixels[0][1], " others ", pixels[0][1]);
    CHECK(pixels[1][0] + pixels[1][1] > 5000);
    CHECK(pixels[1][1] > 0.8 * (pixels[1][0] + pixels[1][1]));
    CHECK(pixels[0][1] == 0);
}

TEST_CASE("motion vectors lead back to where a streak was") {
    Cascade c;
    const auto before = drawn(at(c.s, 600), Cascade::camera(), {Buffer::hdr}, Cascade::kSize), now = drawn(at(c.s, 602), Cascade::camera(), {Buffer::hdr, Buffer::motion}, Cascade::kSize);
    double led = 0, stayed = 0;
    int streaks = 0, all = 0;
    for (float drop = 0.4f; drop < 3; drop += 0.05f)
        for (float x = -1.5f; x < 1.5f; x += 0.04f) {
            const int i = Cascade::kSize / 2 + static_cast<int>(x * c.scale(drop)), j = c.row(drop);
            const Vec3 way = pixel(now[1], static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(j));
            ++all;
            if (std::hypot(way.x, way.y) < 0.5f) continue;  // a gap, or clear water: one sees the rock
            ++streaks;
            led += std::fabs(green(now[0], i, j) - green(before[0], i + static_cast<double>(way.x), j + static_cast<double>(way.y)));
            stayed += std::fabs(green(now[0], i, j) - green(before[0], i, j));
            // Down the sheet, two ticks long. The picture is of what lies closer below.
            const float speed = std::sqrt(kLip * kLip + 2 * 9.81f * drop), went = speed / 30 - 9.81f / 2 / 900;
            if (std::fabs(x) < 0.1f) CHECK(relative(static_cast<double>(-way.y), static_cast<double>(went * c.scale(drop))) < 0.15);
        }
    MESSAGE(streaks, " of ", all, " points move with the water. What was there two ticks before differs by ", led / streaks, " nits where motion leads, by ", stayed / streaks, " at the same place");
    CHECK(streaks > all / 2);
    CHECK(led < 0.35 * stayed);
}

namespace {
// What a picture has of the contrast and of the light of what falls, when it is compared with the same moment standing still, long enough to
// converge. At this exposure nothing is cut off.
struct Kept { double contrast = 0, light = 0; };
constexpr std::uint32_t kPictures = 40;
template <class SceneAt>
std::vector<double> falling(render::Mode mode, Film way, SceneAt&& scene_at) {
    way.size = Cascade::kSize, way.ev100 = 7, way.mode = mode, way.count = 1;
    return film(way, scene_at, [](std::uint32_t) { return Cascade::camera(); })[0];
}
Kept kept(const std::vector<double>& picture, const std::vector<double>& truth) {
    const Cascade c;
    double a = 0, b = 0, points = 0, both = 0, own = 0;
    const auto all = [&](auto&& what) {
        for (float drop = 0.4f; drop < 3; drop += 0.05f)
            for (float x = -1.5f; x < 1.5f; x += 0.04f) {
                const std::size_t i = static_cast<std::size_t>(c.row(drop)) * Cascade::kSize + static_cast<std::size_t>(Cascade::kSize / 2 + static_cast<int>(std::floor(x * c.scale(drop))));
                what(truth[i], picture[i]);
            }
    };
    all([&](double t, double p) { a += t, b += p, ++points; });
    all([&](double t, double p) { both += (t - a / points) * (p - b / points), own += (t - a / points) * (t - a / points); });
    return {both / own, b / a};
}
}  // namespace

TEST_CASE("streaks that fall are as sharp in a live picture as those that stand still") {
    Cascade c;
    for (const render::Mode mode : {render::Mode::fast, render::Mode::radiance}) {
        const auto runs = [&](std::uint32_t i) { return at(c.s, 600 + i); };
        const auto moment = at(c.s, 600 + kPictures);
        const auto truth = falling(mode, {.before = 128, .standing = true}, [&](std::uint32_t) { return moment; });
        const Kept live = kept(falling(mode, {.before = kPictures}, runs), truth), single = kept(falling(mode, {.before = kPictures, .alone = true}, runs), truth);
        MESSAGE(to_string(mode), ", of the contrast and the light of streaks that stand still, falling ones have in a live picture ", live.contrast, " and ", live.light, "; if nothing is averaged over time ", single.contrast,
                " and ", single.light);
        CHECK(live.contrast > 0.8);
        CHECK(std::fabs(single.light - 1) < 0.02);
        // Streaks grow whiter as they fall, and the average over time also holds them as they were up to eight pictures ago: 7 % too dark, a known
        // fault of shaders/temporal.slang, see docs/backlog.md. Streaks that keep their whiteness have 1.004 of their light, white boards that
        // fall as fast 1.013.
        CHECK(live.light > 0.9);
        CHECK(live.light < 1.05);
    }
}
