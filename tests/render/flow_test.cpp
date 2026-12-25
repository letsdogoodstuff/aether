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
render::MeshData river(bool falls = true, float after = 10, std::uint32_t columns = 1) {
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
        for (std::uint32_t k = 0; k <= columns; ++k) {
            const float u = static_cast<float>(k) / static_cast<float>(columns);
            data.positions.push_back({4 * u - 2, course[i][1], course[i][0]});
            data.normals.push_back({0, dz / l, -dy / l});
            data.tangents.push_back({1, 0, 0, 1});
            data.uvs.push_back({u, v});
        }
        const std::uint32_t row = columns + 1;
        for (std::uint32_t n = static_cast<std::uint32_t>(i) * row; i > 0 && n < static_cast<std::uint32_t>(i) * row + columns; ++n)
            data.indices.insert(data.indices.end(), {n - row, n, n - row + 1, n - row + 1, n, n + 1});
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
    explicit Cascade(double foam = 0, std::string_view sky = kSky) {
        s.extractor = render::Extractor(&meshes);
        s.add({{"SkyLight", sky}});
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

TEST_CASE("rays see a sheet that falls as white as the eye does on average") {
    // What it sends back in even light, by how far it has fallen: the mean over many moments, before black rock, without what mirrors.
    Cascade c;
    const render::MeshData& mesh = c.meshes.mesh->data();
    const auto feet = render::feet_of(mesh, mesh.parts[0], {});
    const render::SurfaceMaterial water{.base_color = {0.01f, 0.01f, 0.01f}, .opacity = 0.3f, .clear_depth = 4, .flow = kLip};
    std::vector<std::array<float, 4>> colors(mesh.positions.size()), level = colors;
    render::mean_colors(mesh, mesh.parts[0], {}, feet, water, colors, level);
    for (const std::size_t i : {std::size_t{0}, colors.size() - 1}) {  // before it falls and after: as all water
        CHECK(colors[i][3] == 0);
        CHECK(level[i][1] == doctest::Approx(0.01));
        CHECK(level[i][3] == doctest::Approx(1));
    }
    const auto middle = static_cast<std::size_t>(std::ranges::min_element(level, {}, [](const auto& c) { return c[3]; }) - level.begin());
    CHECK(level[middle][3] == 0);
    CHECK(colors[middle][3] > 0.3);
    for (auto& color : colors) color[1] *= color[3];  // what it sends back of the light that arrives, not of the light it stops
    const auto told = [&](float drop) {  // between the vertices of the sheet
        for (std::size_t i = 2; i + 2 < colors.size(); i += 2) {
            const float above = mesh.positions[i].y, below = mesh.positions[i + 2].y, y = kFallen - drop;
            if (above >= y && below < y) return static_cast<double>(colors[i][1] + (colors[i + 2][1] - colors[i][1]) * (above - y) / (above - below));
        }
        return 0.0;
    };
    constexpr std::array drops{0.6f, 1.2f, 1.8f, 2.4f, 3.0f};
    std::array<double, drops.size()> seen{};
    double whole = 0;  // light times metres, from beyond one side to beyond the other, at drops[2]
    for (std::uint64_t moment = 0; moment < 12; ++moment) {
        const auto image = drawn(at(c.s, 600 + moment * 23), Cascade::camera(), {Buffer::hdr}, Cascade::kSize)[0];
        for (std::size_t k = 0; k < drops.size(); ++k) seen[k] += middle_of(c.across(image, drops[k] - c.begins)) / 12;
        for (float side = -2.2f; side < 2.2f; side += 0.02f)
            whole += 0.02 / 12 * green(image, Cascade::kSize / 2 + static_cast<int>(std::floor(side * c.scale(drops[2] - c.begins))), c.row(drops[2] - c.begins));
    }
    // The light on it is not known here, but the same over most of its height.
    std::string text;
    for (std::size_t k = 0; k < drops.size(); ++k) text += std::format(" {:.1f} m {:.1f} nits, told {:.3f};", drops[k], seen[k], told(drops[k]));
    MESSAGE("sent back:", text);
    for (std::size_t k = 0; k < drops.size(); ++k) CHECK(relative(seen[k] / seen[2], told(drops[k]) / told(1.8f)) < 0.15);
    // Its sides are torn. What is left of its 4 m is the same with any number of columns.
    const auto left = [&](std::uint32_t columns) {
        const render::MeshData data = river(true, 10, columns);
        std::vector<std::array<float, 4>> of(data.positions.size()), level = of;
        render::mean_colors(data, {0, static_cast<std::uint32_t>(data.indices.size())}, {}, feet, water, of, level);
        const std::size_t row = 20 * (columns + 1);
        double sum = 0;
        for (std::size_t k = 0; k < columns; ++k) sum += static_cast<double>(of[row + k][1] * of[row + k][3] + of[row + k + 1][1] * of[row + k + 1][3]) / 2 * 4 / columns;
        return sum;
    };
    const double most = left(1000) / left(1), few = left(8) / left(1), metres = whole / seen[2];
    MESSAGE("its light is that of ", metres, " m of its middle; with 8 and with 1000 columns it is ", few, " and ", most, " of that with one");
    CHECK(relative(most, 1.0) < 0.01);
    CHECK(relative(few, 1.0) < 0.01);
    CHECK(relative(metres, 4 - 2 * 0.21) < 0.05);
}

TEST_CASE("in radiance mode a sheet that falls lights the ground before it as a wall of its mean color does, and water mirrors both alike") {
    const Meshes flowing(river(true, 0));
    render::MeshData painted = flowing.mesh->data();
    painted.colors.resize(painted.positions.size());
    std::vector<std::array<float, 4>> level = painted.colors;
    const render::SurfaceMaterial water{.base_color = {0.01f, 0.01f, 0.01f}, .opacity = 0.3f, .clear_depth = 4, .flow = kLip};
    render::mean_colors(painted, painted.parts[0], {}, render::feet_of(painted, painted.parts[0], {}), water, painted.colors, level);
    for (auto& c : painted.colors) c = {c[0] * c[3], c[1] * c[3], c[2] * c[3], 1};  // what it lets through meets the black rock
    const auto light = [&](render::MeshData data, std::string_view material, bool pool = false) {
        Meshes meshes(std::move(data));
        Stage s;
        s.extractor = render::Extractor(&meshes);
        s.add({{"SkyLight", kSky}});
        s.add({{"MeshRenderer", kOwn}, {"Transform", place(0, 0, 0)}, {"Material", material}});
        s.add({{"MeshRenderer", kBox}, {"Transform", place(0, 1.7, -4.1, 8, 3.6, 8)}, {"Material", kBlack}});
        s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, -0.05, 0, 60, 1, 60)}, {"Material", pool ? kBlack : R"({"base_color":[0.5,0.5,0.5],"roughness":1})"}});
        if (pool) s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, 0.05, 0, 60, 1, 60)}, {"Material", black_water(0)}});
        // The pool is seen where nothing from the foot reaches it. It mirrors the middle of the sheet there, and nothing else is bright: its ground is black.
        const float z = reach_of(kFallen) + (pool ? 4.0f : 0.6f);
        const auto image = draw(at(s, 600), pool ? look({0, 1.8f, z + 4}, {0, 0.05f, z}, 3) : look({0, 6, z + 4}, {0, 0, z}, 6), {Buffer::hdr}, [&](auto& q) { q.width = q.height = 96; q.ev100 = 8; q.frames = 64; q.settings.mode = render::Mode::radiance; q.settings.aerial_perspective = 0; }).images[0];
        return static_cast<double>(mean(image, 48, 48, 20).y);
    };
    const double falls = light(river(true, 0), black_water(kFlow)), wall = light(painted, R"({"base_color":[1,1,1]})"), still = light(river(true, 0), black_water(0));
    MESSAGE("light of the ground before a sheet that falls ", falls, ", before a wall of its mean color ", wall, ", before water that does not flow ", still);
    CHECK(relative(falls, wall) < 0.03);
    CHECK(falls > 1.1 * still);
    const double of_fall = light(river(true, 0), black_water(kFlow), true), of_wall = light(painted, R"({"base_color":[1,1,1]})", true), of_still = light(river(true, 0), black_water(0), true);
    MESSAGE("a pool before them mirrors ", of_fall, ", ", of_wall, " and ", of_still);
    CHECK(relative(of_fall, of_wall) < 0.05);
    CHECK(of_fall > 1.5 * of_still);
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
        const auto first = drawn(pool(0, R"({"cloud_cover":0})", 600, true), camera)[0], later = drawn(pool(0, R"({"cloud_cover":0})", 615, true), camera)[0];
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

TEST_CASE("falls show no squares while the light around them is new") {
    // The light cache holds the light on them in cells of half a metre there. A new cell knows few rays, some of the blue sky, some of the ground in the sun.
    Cascade c(0, R"({"nits":1500})");
    c.s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, -0.05, 0, 60, 1, 60)}, {"Material", R"({"base_color":[0.8,0.7,0.5],"roughness":1})"}});
    c.s.add({{"DirectionalLight", R"({"lux":40000})"}, {"Transform", R"({"rotation":{"deg":[-50,180,0]}})"}});  // from behind the rock, so that the falls lie in its shade
    const auto scene = at(c.s, 600);  // the streaks stand still
    CHECK(scene->issues.empty());
    const Film how{.size = Cascade::kSize, .before = 0, .count = 220, .ev100 = 12, .mirrors = false};  // from the very first picture on
    const auto pictures = film(how, [&](std::uint32_t) { return scene; }, [](std::uint32_t) { return Cascade::camera(); });
    // Blocks of an eighth of a metre, four to a cell, with 64 points each. Only the white counts: the rock between the streaks gets its light at another pace.
    constexpr std::size_t kAcross = 24, kDown = 22, kPoints = 64;
    std::vector<std::size_t> places;
    for (std::size_t b = 0; b < kAcross * kDown; ++b)
        for (std::size_t i = 0; i < kPoints; ++i) {
            const float x = -1.5f + 0.125f * (static_cast<float>(b % kAcross) + (static_cast<float>(i % 8) + 0.5f) / 8), drop = 0.4f + 0.125f * (static_cast<float>(b / kAcross) + (static_cast<float>(i / 8) + 0.5f) / 8);
            places.push_back(static_cast<std::size_t>(c.row(drop)) * Cascade::kSize + static_cast<std::size_t>(Cascade::kSize / 2 + static_cast<int>(std::floor(x * c.scale(drop)))));
        }
    std::vector<double> last(places.size());
    for (std::size_t p = 200; p < 220; ++p)
        for (std::size_t i = 0; i < places.size(); ++i) last[i] += pictures[p][places[i]] / 20;
    const double white = std::ranges::max(last);
    CHECK(white < 0.9);  // or the picture's own white would hide it
    std::string text;
    double worst = 0;
    for (const std::size_t number : {0u, 1u, 2u, 4u, 8u, 15u, 30u, 60u, 100u}) {
        // What each block has of its light in the end; 0 where there is hardly any white.
        std::vector<double> has(kAcross * kDown);
        double all = 0, used = 0;
        for (std::size_t b = 0; b < has.size(); ++b) {
            double now = 0, then = 0, points = 0;
            for (std::size_t i = b * kPoints; i < (b + 1) * kPoints; ++i)
                if (last[i] > 0.6 * white) now += pictures[number][places[i]], then += last[i], ++points;
            if (points >= kPoints / 4) has[b] = now / then, all += has[b], ++used;
        }
        all /= used;
        // Hard edges: what a step from block to block has more than the steps before and after it. Squares that differ by h count h, a soft change counts nothing.
        double edges = 0, steps = 0;
        for (std::size_t b = 0; b < has.size(); ++b)
            for (const auto& [next, left] : {std::pair{std::size_t{1}, kAcross - b % kAcross}, std::pair{kAcross, kDown - b / kAcross}}) {
                if (left < 4 || has[b] == 0 || has[b + next] == 0 || has[b + 2 * next] == 0 || has[b + 3 * next] == 0) continue;
                edges += std::fabs(3 * (has[b + 2 * next] - has[b + next]) - (has[b + 3 * next] - has[b])) / all, ++steps;
            }
        CHECK(steps > 300);
        worst = std::max(worst, edges / steps);
        text += std::format(" {}: {:.1f} % ({:.2f} of the light);", number, 100 * edges / steps, all);
    }
    MESSAGE("hard edges on the white of new falls, in picture", text);
    CHECK(worst < 0.1);
}
