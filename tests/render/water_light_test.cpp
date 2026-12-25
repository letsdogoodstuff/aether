// Light that comes from water: rays see it as the eye does. A pool with a light bottom, a sun, a black sky, and a wall in its own shade.
#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <functional>
#include <numbers>
#include <vector>

#include "aether/radiance/reference.h"
#include "aether/shader/package.h"
#include "gpu.h"

using namespace test;

namespace {
constexpr std::uint32_t kSide = 96;
constexpr std::string_view kBox = R"({"mesh":"asset:box"})", kPlane = R"({"mesh":"asset:plane"})";
constexpr double kPool = 8, kHigh = 3, kClear = 2.5, kDown = 0.8191520443, kAlong = 0.5721770, kBehind = 0.0400109;  // the sun: 55 degrees up, 4 behind the wall
constexpr std::array<double, 3> kSand{0.6, 0.5, 0.35}, kDeep{0.05, 0.25, 0.3};
using Colour = std::array<double, 3>;

std::string place(double x, double y, double z, double sx, double sy, double sz) { return std::format(R"({{"position":[{},{},{}],"scale":[{},{},{}]}})", x, y, z, sx, sy, sz); }
std::string matt(double r, double g, double b) { return std::format(R"({{"base_color":[{},{},{}],"roughness":1}})", r, g, b); }

// What one bounce of the sun off the pool brings to the wall at the height `high`, as irradiance over pi and over the sun's: by way of every
// point of its surface that lies farther than `from`. What the surface mirrors is dark here. `passes`: what a sheet that stands at `from` lets
// through of the light that crosses it at a height.
Colour closed_form(double depth, bool water, double high = 1.5, double from = 0, const std::function<double(double)>& passes = [](double) { return 1.0; }) {
    constexpr int n = 400;
    const auto dark = [](double x, double y, double z) {  // the wall is in the way to the sun
        const double back = z / kBehind;
        return y + back * kDown < kHigh && std::fabs(x - back * kAlong) < kPool / 2;
    };
    Colour sum{};
    const double most = *std::ranges::max_element(kDeep);
    for (int i = 0; i < n; ++i)
        for (int k = 0; k < n; ++k) {
            const double x = (i + 0.5) / n * kPool - kPool / 2, z = from + (k + 0.5) / n * (kPool - from);
            const double far = std::sqrt(x * x + high * high + z * z), cosine = high / far, size = kPool / n * (kPool - from) / n;
            const double arrives = z / far * size * cosine / (far * far) / std::numbers::pi * passes(high * (1 - from / z));
            const double way = depth / cosine, bx = x + x / far * way, bz = z + z / far * way, mirrors = water ? 0.02 + 0.98 * std::pow(1 - cosine, 5) : 0;
            const double bottom = std::fabs(bx) < kPool / 2 && bz < kPool && !dark(bx, -depth, bz) ? 1 : 0, surface = dark(x, 0, z) ? 0 : 1;
            for (std::size_t c = 0; c < 3; ++c) {
                const double clear = water ? std::exp(-3.912 / kClear * way / std::max(kDeep[c] / most, 0.05)) : 1;
                sum[c] += arrives * (1 - mirrors) * (bottom * kSand[c] * clear + surface * kDeep[c] * (1 - clear)) / std::numbers::pi;
            }
        }
    return sum;
}
Colour of(Vec3 v) { return {static_cast<double>(v.x), static_cast<double>(v.y), static_cast<double>(v.z)}; }
std::string text(const Colour& c) { return std::format("{:.0f} {:.0f} {:.0f}", c[0], c[1], c[2]); }

struct Pool {
    Stage s;
    EntityId sun{}, bottom{}, water{};
    explicit Pool(render::MeshSource* source = nullptr) {
        if (source != nullptr) s.extractor = render::Extractor(source);
        sun = s.add({{"DirectionalLight", R"({"lux":100000})"}, {"Transform", toward()}});
        s.add({{"SkyLight", R"({"color":[0,0,0],"intensity":0})"}});
        s.add({{"MeshRenderer", kBox}, {"Transform", place(0, kHigh / 2, -0.05, kPool, kHigh, 0.1)}, {"Material", matt(0.2, 0.2, 0.2)}});
        bottom = s.add({{"MeshRenderer", kBox}, {"Transform", place(0, -1.05, kPool / 2, kPool, 0.1, kPool)}, {"Material", matt(kSand[0], kSand[1], kSand[2])}});
    }
    static std::string toward() {  // the rotation that takes -Z to the way of the sun
        const double x = kAlong, y = -kDown, z = kBehind, w = 1 - z, l = std::sqrt(y * y + x * x + w * w);  // cross of (0, 0, -1) and it, and 1 + their dot
        return std::format(R"({{"rotation":[{},{},{},{}]}})", y / l, -x / l, 0.0, w / l);
    }
    void deep(double depth) { s.patch(bottom, "Transform", std::format(R"({{"position":[0,{},{}]}})", -depth - 0.05, kPool / 2)); }
    void fill(double level = 0, double from = 0) {
        water = s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, level, (from + kPool) / 2, kPool, 1, kPool - from)}, {"Material", std::format(R"({{"base_color":[{},{},{}],"clear_depth":{}}})", kDeep[0], kDeep[1], kDeep[2], kClear)}});
    }
};
struct Seen { Colour ours, exact; };
struct Pictures {  // of the same view, in nits: ours, and that of the path tracer
    std::vector<Colour> ours, exact;
    Seen mean(std::uint32_t left, std::uint32_t right, std::uint32_t top, std::uint32_t bottom) const {  // the last ones count too
        Seen sum{};
        const double count = (right - left + 1) * (bottom - top + 1);
        for (std::uint32_t y = top; y <= bottom; ++y)
            for (std::uint32_t x = left; x <= right; ++x)
                for (std::size_t c = 0; c < 3; ++c) sum.ours[c] += ours[std::size_t{y} * kSide + x][c] / count, sum.exact[c] += exact[std::size_t{y} * kSide + x][c] / count;
        return sum;
    }
};
Pictures pictures(Stage& s, const render::RenderCamera& camera, std::uint32_t samples) {
    const auto scene = s.extract();
    REQUIRE(scene->issues.empty());
    const auto image = draw(scene, camera, {Buffer::hdr}, [](auto& q) {
        q.width = q.height = kSide;
        q.frames = 96;
        q.ev100 = 13;
        q.settings.mode = render::Mode::radiance;
        q.settings.aerial_perspective = 0;
    }).images[0];
    const radiance::RtScene* rays = ok(renderer().ray_scene_for_reference());
    REQUIRE(rays != nullptr);
    const auto trace = ok(shader::load_package(std::filesystem::path(AETHER_TEST_SHADER_DIR) / "path_trace.shader")), table = ok(shader::load_package(std::filesystem::path(AETHER_SHADER_DIR) / "brdf_table.shader"));
    auto tracer = ok(radiance::ReferenceTracer::create(device(), *rays, {.path_trace = trace, .brdf_table = table}));
    ok(tracer.start({.width = kSide, .height = kSide}, {.transform = camera.transform, .fov_y = camera.fov_y}));
    ok(tracer.advance(samples));
    const auto found = ok(tracer.image());
    Pictures out;
    for (std::uint32_t i = 0; i < kSide * kSide; ++i) {
        const auto exact = found.total(i);
        out.ours.push_back(of(mean(image, i % kSide, i / kSide, 0)));
        out.exact.push_back({static_cast<double>(exact[0]), static_cast<double>(exact[1]), static_cast<double>(exact[2])});
    }
    return out;
}
Seen seen(Stage& s, const render::RenderCamera& camera, std::uint32_t samples = 512, std::uint32_t half = 6) {
    return pictures(s, camera, samples).mean(kSide / 2 - half, kSide / 2 + half, kSide / 2 - half, kSide / 2 + half);
}
double bright(const Colour& c) { return 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2]; }
const render::RenderCamera kAtWall = look({0, 1.5f, 3}, {0, 1.5f, 0}, 20);
}  // namespace

TEST_CASE("a pool lights the wall beside it with the colour of its water, not with that of its dry bottom") {
    for (const double depth : {0.3, 1.0}) {
        Pool pool;
        pool.deep(depth);
        const Seen dry = seen(pool.s, kAtWall);
        pool.fill();
        const Seen wet = seen(pool.s, kAtWall);
        const Colour dry_form = closed_form(depth, false), wet_form = closed_form(depth, true);
        const double nits = 0.2 * 1e5 * kDown;  // of the wall, from the closed form
        MESSAGE(depth, " m, nits of the wall. Dry: ours ", text(dry.ours), ", path tracer ", text(dry.exact), ", closed form ", text({dry_form[0] * nits, dry_form[1] * nits, dry_form[2] * nits}), "; with water: ours ",
                text(wet.ours), ", path tracer ", text(wet.exact), ", closed form ", text({wet_form[0] * nits, wet_form[1] * nits, wet_form[2] * nits}));
        // The closed form has one bounce and nothing that mirrors. Both add about as much in either pool.
        CHECK(relative(bright(dry.ours), bright(dry.exact)) < 0.05);
        CHECK(relative(bright(wet.ours), bright(wet.exact)) < 0.08);
        CHECK(relative(bright(wet.exact) / bright(dry.exact), bright(wet_form) / bright(dry_form)) < 0.12);
        CHECK(relative(bright(wet.ours) / bright(dry.ours), bright(wet_form) / bright(dry_form)) < 0.12);
        CHECK(wet.ours[2] > 2 * wet.ours[0]);  // it was sandy
    }
}

TEST_CASE("the foot of a wall that stands in a pool has the light above the water, not that below it") {
    // The wall goes on down to the bottom. Right below the surface it is lit by dry sand, above it by sand seen through the water. A screen probe
    // stands for 4 cm of it here, as in a picture of 1080 lines from 3.5 m away, and what probes share with each other and with pixels must stop at the
    // surface. Light changes fast at a foot, also at a dry one, and probes that far apart make it too bright. So the wet one is measured by the dry one.
    constexpr float kEye = 0.7f, kAway = 2, kAim = 0.06f, kWide = 7;
    const auto row = [&](float height) {  // of the picture, for a height on the wall
        const float turn = std::atan2(height - kEye, kAway) - std::atan2(kAim - kEye, kAway), side = static_cast<float>(kSide) / 2;
        return static_cast<std::uint32_t>(side * (1 - std::tan(turn) / std::tan(kWide / 2 * std::numbers::pi_v<float> / 180)));
    };
    const auto foot = [&](double depth) {
        Pool pool;
        pool.deep(depth);
        if (depth > 0) {
            pool.s.add({{"MeshRenderer", kBox}, {"Transform", place(0, -depth / 2, -0.05, kPool, depth, 0.1)}, {"Material", matt(0.2, 0.2, 0.2)}});
            pool.fill();
        }
        const Seen s = pictures(pool.s, look({0, kEye, kAway}, {0, kAim, 0}, kWide), 1024).mean(kSide / 2 - 32, kSide / 2 + 32, row(0.1f) + 1, row(0) - 1);
        const std::string over = depth > 0 ? std::format("{} m of water", depth) : "dry ground";
        MESSAGE(over, ", 0 to 10 cm above it: ours ", text(s.ours), ", path tracer ", text(s.exact), " nits");
        return s;
    };
    const Seen dry = foot(0);
    const double usual = bright(dry.ours) / bright(dry.exact);
    for (const double depth : {0.3, 1.0}) {
        const Seen wet = foot(depth);
        // 0.05 for chance: in 16 runs the wet ones were 0.04 to 0.12 off, the dry one 0.11 to 0.14. Without the stop at the surface: 0.25 and 0.67.
        CHECK(relative(bright(wet.ours), bright(wet.exact)) < usual - 1 + 0.05);
        // The sand is red and the water takes all of that away, so what comes from below the surface shows in red: it was 5 and 6 times too much.
        CHECK(wet.ours[0] < 1.3 * usual * wet.exact[0]);
    }
}

TEST_CASE("a mirror shows a pool as the eye sees it") {
    // The same way through the water once by way of the mirror, which stands in the pool, and once from behind it, where the mirror is away.
    std::array<Colour, 2> found;
    std::array<double, 2> grain{};  // of the first pictures: how far a pixel is from the mean of its neighbours
    for (const bool mirrored : {true, false}) {
        const std::size_t which = mirrored ? 0 : 1;
        Pool pool;
        pool.deep(0.4);
        pool.fill();
        if (mirrored) pool.s.add({{"MeshRenderer", kBox}, {"Transform", place(0, 1.3, 3, 3, 2.2, 0.02)}, {"Material", R"({"base_color":[1,1,1],"metallic":1,"roughness":0})"}});
        for (const std::uint32_t frames : {8u, 128u}) {
            const auto image = draw(pool.s.extract(), mirrored ? look({0, 2.5f, 5}, {0, 1.3f, 3.01f}, 10) : look({0, 2.5f, 1.02f}, {0, 1.3f, 3.01f}, 10), {Buffer::hdr}, [&](auto& q) {
                q.width = q.height = kSide;
                q.frames = frames;
                q.ev100 = 13;
                q.settings.mode = render::Mode::radiance;
                q.settings.aerial_perspective = 0;
            }).images[0];
            found[which] = of(mean(image, kSide / 2, kSide / 2, 20));
            if (frames == 8)
                for (std::uint32_t y = kSide / 2 - 20; y <= kSide / 2 + 20; ++y)
                    for (std::uint32_t x = kSide / 2 - 20; x <= kSide / 2 + 20; ++x) grain[which] += relative(bright(of(mean(image, x, y, 0))), bright(of(mean(image, x, y, 1)))) / (41 * 41);
        }
    }
    MESSAGE("in the mirror ", text(found[0]), ", directly ", text(found[1]), " nits; grain after 8 pictures ", grain[0], " and ", grain[1]);
    CHECK(relative(bright(found[0]), bright(found[1])) < 0.06);
    CHECK(relative(found[0][2], found[1][2]) < 0.08);
    CHECK(grain[0] < 0.015);  // measured 0.007, and 0.035 where refl_filter does not know of the chance (kRayRough)
}

TEST_CASE("a crystal that glows in a pool lights the wall through its water") {
    // The path tracer knows the way through the water for every ray, those that are aimed at the crystal and those that find it by chance.
    std::array<Seen, 2> found;
    for (const bool water : {false, true}) {
        Pool pool;
        pool.deep(1);
        pool.s.patch(pool.sun, "DirectionalLight", R"({"lux":0})");
        pool.s.add({{"MeshRenderer", kBox}, {"Transform", place(0, -0.75, 1.5, 0.5, 0.5, 0.5)}, {"Material", R"({"base_color":[0,0,0],"roughness":1,"emissive_nits":200000})"}});
        if (water) pool.fill();
        found[water ? 1 : 0] = seen(pool.s, kAtWall);
    }
    MESSAGE("dry ", text(found[0].ours), ", in the water ", text(found[1].ours), " nits; path tracer ", text(found[0].exact), " and ", text(found[1].exact));
    // What the water leaves of the light. Dry, the wall has 9 % less of it than the path tracer says (docs/backlog.md).
    CHECK(relative(bright(found[1].ours) / bright(found[0].ours), bright(found[1].exact) / bright(found[0].exact)) < 0.08);
    CHECK(bright(found[1].exact) < 0.7 * bright(found[0].exact));  // else it says nothing
}

TEST_CASE("water that lies behind what a ray meets does nothing to it") {
    std::array<Seen, 2> found;
    for (const bool water : {false, true}) {
        Pool pool;
        pool.deep(0);
        if (water) pool.fill(-0.5);  // below the ground, and wider than the wall sees
        found[water ? 1 : 0] = seen(pool.s, kAtWall);
    }
    MESSAGE("without water ", text(found[0].ours), ", with water below the ground ", text(found[1].ours), " nits; path tracer ", text(found[0].exact), " and ", text(found[1].exact));
    CHECK(relative(bright(found[1].ours), bright(found[0].ours)) < 0.01);
    CHECK(relative(bright(found[1].exact), bright(found[0].exact)) < 0.01);
}

TEST_CASE("below the surface the light is the same at every depth, and a little less than without water") {
    // Even light from above, the eye in the water. Nothing tells there how much water is over it, see kStopsBelow in rt_scene.slang.
    std::array<Seen, 3> found;
    for (const int which : {0, 1, 2}) {
        const double depth = which == 2 ? 2 : 1;
        Stage s;
        s.add({{"SkyLight", R"({"nits":1000,"diffuse":1})"}});
        s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, -depth, 0, 60, 1, 60)}, {"Material", matt(0.5, 0.5, 0.5)}});
        if (which > 0) s.add({{"MeshRenderer", kPlane}, {"Transform", place(0, 0, 0, 60, 1, 60)}, {"Material", R"({"base_color":[0.05,0.25,0.3],"clear_depth":2.5})"}});
        const auto down = static_cast<float>(-depth);
        found[static_cast<std::size_t>(which)] = seen(s, look({0, down + 0.6f, 1}, {0, down, 0}, 30), 256, 12);
    }
    MESSAGE("without water ", text(found[0].ours), ", 1 m below ", text(found[1].ours), ", 2 m below ", text(found[2].ours), " nits; path tracer ", text(found[0].exact), ", ", text(found[1].exact), ", ", text(found[2].exact));
    for (const Seen& f : found) CHECK(relative(bright(f.ours), bright(f.exact)) < 0.05);
    CHECK(relative(bright(found[2].ours), bright(found[1].ours)) < 0.05);
    CHECK(bright(found[1].ours) < 0.95 * bright(found[0].ours));
    CHECK(bright(found[1].ours) > 0.65 * bright(found[0].ours));
}

TEST_CASE("a pool behind a sheet that falls is darker than its dry bottom, by as much as the sheet lets through") {
    // One mesh, 8 m wide: a sheet that falls 0.8 m, 1.65 m before the wall, and the pool that it feeds from there on. The wall is seen 0.5 m above
    // the pool, so it finds all of the pool through the sheet; the ground between them is black. Only what the pool changes is compared, since the
    // sheet itself is bright as well, and only in red: that is what this water takes away, while green and blue stay about as bright.
    constexpr double kFoot = 1.65, kTall = 0.8, kAt = 0.5, kFlow = 1.5;
    struct Own final : render::MeshSource {
        std::shared_ptr<const render::Mesh> mesh;
        std::shared_ptr<const render::Mesh> find_mesh(std::string_view reference) override { return reference == "own.glb" ? mesh : render::builtin_mesh(reference); }
    };
    const auto river = [](bool pool) {
        render::MeshData data;
        const auto strip = [&](Vec3 from, Vec3 to, Vec3 normal, float v, float length) {
            constexpr std::uint32_t kAcross = 8, kDownwards = 8;
            const auto first = static_cast<std::uint32_t>(data.positions.size());
            for (std::uint32_t k = 0; k <= kDownwards; ++k)
                for (std::uint32_t i = 0; i <= kAcross; ++i) {
                    const float t = static_cast<float>(k) / kDownwards, u = static_cast<float>(i) / kAcross;
                    data.positions.push_back({static_cast<float>(kPool) * (u - 0.5f), std::lerp(from.y, to.y, t), std::lerp(from.z, to.z, t)});
                    data.normals.push_back(normal);
                    data.tangents.push_back({1, 0, 0, 1});
                    data.uvs.push_back({u, v + t * length});
                    if (const std::uint32_t n = first + k * (kAcross + 1) + i; k > 0 && i > 0) data.indices.insert(data.indices.end(), {n - kAcross - 2, n - 1, n - kAcross - 1, n - kAcross - 1, n - 1, n});
                }
        };
        const auto foot = static_cast<float>(kFoot), tall = static_cast<float>(kTall), end = static_cast<float>(kPool);
        strip({0, tall, foot}, {0, 0, foot}, {0, 0, 1}, 0, tall);
        if (pool) strip({0, 0, foot}, {0, 0, end}, {0, 1, 0}, tall, end - foot);
        return data;
    };
    const auto light = [&](bool sheet, bool water) {
        Own source;
        source.mesh = ok(render::Mesh::create("own", river(water)));
        Pool pool(&source);
        pool.deep(1);
        pool.s.add({{"MeshRenderer", kBox}, {"Transform", place(0, -0.01, kFoot / 2, kPool, 0.02, kFoot)}, {"Material", matt(0, 0, 0)}});
        if (sheet) pool.s.add({{"MeshRenderer", R"({"mesh":"own.glb"})"}, {"Transform", place(0, 0, 0, 1, 1, 1)}, {"Material", std::format(R"({{"base_color":[{},{},{}],"clear_depth":{},"flow":{},"foam":0}})", kDeep[0], kDeep[1], kDeep[2], kClear, kFlow)}});
        else if (water) pool.fill(0, kFoot);
        return seen(pool.s, look({0, static_cast<float>(kAt), 1.2f}, {0, static_cast<float>(kAt), 0}, 30));
    };
    // What the sheet lets through, from the numbers of shaders/water.slang and not from falls.cpp: it is 0.1 m thick at its upper edge and gets
    // thinner as it gets faster, stops 0.7 as milky water, and is white where it tears. By how bright the light looks, as falls.cpp has it.
    const auto lets = [](double height) {
        const double now = std::sqrt(kFlow * kFlow + 2 * 9.81 * (kTall - height)), fast = std::min(now / 8, 1.0);
        const double white = std::lerp(0.5, 1.0, fast) * std::lerp(0.06, 0.84, fast), there = 1 - 0.083 * std::pow(fast, 4);
        double through = 0;
        for (std::size_t c = 0; c < 3; ++c) {
            const double clear = 0.3 * std::exp(-3.912 / kClear * 0.1 * kFlow / now / std::max(kDeep[c] / *std::ranges::max_element(kDeep), 0.05));
            through += std::array{0.2126, 0.7152, 0.0722}[c] * (1 - there * (1 - clear * (1 - white)));
        }
        return through;
    };
    const auto changes = [&](const std::function<double(double)>& passes) { return closed_form(1, false, kAt, kFoot, passes)[0] - closed_form(1, true, kAt, kFoot, passes)[0]; };
    const double share = changes(lets) / changes([](double) { return 1.0; });
    const Seen dry = light(false, false), wet = light(false, true), dry_behind = light(true, false), wet_behind = light(true, true);
    const double ours = (dry_behind.ours[0] - wet_behind.ours[0]) / (dry.ours[0] - wet.ours[0]);
    const double exact = (dry_behind.exact[0] - wet_behind.exact[0]) / (dry.exact[0] - wet.exact[0]);
    MESSAGE("nits of the wall, ours: dry ", text(dry.ours), ", water ", text(wet.ours), ", behind a sheet dry ", text(dry_behind.ours), ", water ", text(wet_behind.ours), "; path tracer: ", text(dry.exact), ", ", text(wet.exact), ", ",
            text(dry_behind.exact), ", ", text(wet_behind.exact), "; at the foot the sheet lets ", lets(0), " through, half way up ", lets(kTall / 2), "; of what the pool changes ", share, " by its numbers, ours ", ours, ", path tracer ", exact);
    CHECK(share > 0.1);  // enough to tell
    // 7 % (0.1 stops), as the pool without a sheet agrees with its closed form, and as much again since a difference of two pictures has the noise of both.
    CHECK(relative(ours, share) < 0.14);
    CHECK(relative(exact, share) < 0.14);
}
