// Reflections in radiance mode: that they show the scene, with the right light, and follow the settings.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>

#include "aether/radiance/reference.h"
#include "aether/shader/package.h"
#include "gpu.h"
#include "ray_scene.h"

using namespace test;

namespace {
double luminance(Vec3 c) { return static_cast<double>(0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z); }
std::string surface(std::string_view color, double roughness, double metallic) { return std::format(R"({{"base_color":{},"roughness":{},"metallic":{}}})", color, roughness, metallic); }
EntityId put(Stage& s, std::string_view mesh, std::string_view position, std::string_view scale, std::string_view material) {
    return s.add({{"MeshRenderer", std::format(R"({{"mesh":"asset:{}"}})", mesh)}, {"Transform", std::format(R"({{"position":{},"scale":{}}})", position, scale)}, {"Material", material}});
}
void radiant(render::RenderRequest& q) { q.settings.mode = render::Mode::radiance; }
bool reflects(const render::RenderResult& r) {
    return std::ranges::any_of(r.passes, [](const render::PassTime& p) { return p.name.starts_with("refl."); });
}

// A sunlit yard. The ball is behind the camera, so that only the mirror can show it.
const Vec3 kEye{0.6f, 1.5f, 4}, kInto{-0.2f, 1.1f, 0};
void yard(Stage& s, bool with_mirror) {
    s.add({{"DirectionalLight", R"({"lux":60000})"}, {"Transform", R"({"rotation":{"deg":[-50,-30,0]}})"}});
    s.add({{"SkyLight", R"({"nits":4000})"}});
    put(s, "box", "[0,-0.1,4]", "[30,0.2,30]", surface("[0.4,0.4,0.4]", 1, 0));
    put(s, "sphere", "[-1.3,0.9,6]", "[1.8,1.8,1.8]", surface("[0.8,0.05,0.03]", 1, 0));
    put(s, "box", "[1.6,0.7,5.5]", "[0.8,1.4,0.8]", surface("[0.05,0.1,0.7]", 1, 0));
    if (with_mirror) put(s, "box", "[0,1.5,-0.05]", "[4,3,0.1]", surface("[1,1,1]", 0, 1));
}

// Balls of 1 m, coarser than Aether's own, as other programs make them: "blown:8" is a cube of 8 x 8 squares on each side, blown up.
class Blown final : public render::MeshSource {
public:
    std::shared_ptr<const render::Mesh> find_mesh(std::string_view name) override {
        if (!name.starts_with("blown:")) return nullptr;
        const std::uint32_t n = static_cast<std::uint32_t>(std::stoul(std::string(name.substr(6))));
        render::MeshData m;
        for (std::uint32_t side = 0; side < 6; ++side) {
            const auto first = static_cast<std::uint32_t>(m.positions.size());
            const std::uint32_t axis = side / 2;
            const float to = side % 2 == 0 ? 1.0f : -1.0f;
            for (std::uint32_t j = 0; j <= n; ++j)
                for (std::uint32_t i = 0; i <= n; ++i) {
                    float p[3];
                    p[axis] = to;
                    p[(axis + 1) % 3] = to * (2 * static_cast<float>(i) / static_cast<float>(n) - 1);
                    p[(axis + 2) % 3] = 2 * static_cast<float>(j) / static_cast<float>(n) - 1;
                    const float length = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
                    m.normals.push_back({p[0] / length, p[1] / length, p[2] / length});
                    m.positions.push_back({0.5f * p[0] / length, 0.5f * p[1] / length, 0.5f * p[2] / length});
                }
            for (std::uint32_t j = 0; j < n; ++j)
                for (std::uint32_t i = 0; i < n; ++i) {
                    const std::uint32_t a = first + j * (n + 1) + i, b = a + 1, c = a + n + 1, d = c + 1;
                    for (const std::uint32_t v : {a, b, d, a, d, c}) m.indices.push_back(v);
                }
        }
        auto made = render::Mesh::create(std::string(name), std::move(m));
        return made ? *made : nullptr;
    }
};

// A room with windows on one side, and a ball of polished metal, `lift` above its floor.
void room_with_ball(Stage& s, std::string_view ball, float lift) {
    s.add({{"DirectionalLight", R"({"lux":60000})"}, {"Transform", R"({"rotation":{"deg":[-14.35,83.3,0]}})"}});
    s.add({{"SkyLight", R"({"nits":3000})"}});
    s.add({{"PointLight", R"({"lumens":1200,"color":[1,0.62,0.32]})"}, {"Transform", R"({"position":[1.7,2.3,-5]})"}});
    const std::string white = surface("[0.78,0.77,0.74]", 0.9, 0);
    put(s, "box", "[0,-0.1,-3]", "[6.4,0.2,6.4]", surface("[0.62,0.6,0.57]", 0.25, 0));
    put(s, "box", "[0,3.1,-3]", "[6.4,0.2,6.4]", white);
    put(s, "box", "[-3.1,1.5,-3]", "[0.2,3,6.4]", surface("[0.75,0.06,0.04]", 0.9, 0));
    put(s, "box", "[0,1.5,-6.1]", "[6.4,3,0.2]", white);
    put(s, "box", "[0,1.5,0.1]", "[6.4,3,0.2]", white);
    put(s, "box", "[3.1,0.45,-3]", "[0.2,0.9,6.4]", white);
    put(s, "box", "[3.1,2.75,-3]", "[0.2,0.5,6.4]", white);
    put(s, "box", "[3.1,1.7,-1.15]", "[0.2,1.6,2.7]", white);
    put(s, "box", "[3.1,1.7,-5.35]", "[0.2,1.6,1.7]", white);
    put(s, "box", "[-1.5,0.8,-4.7]", "[0.7,1.6,0.7]", surface("[0.1,0.45,0.14]", 0.7, 0));
    put(s, "box", "[-0.2,0.35,-3.3]", "[0.7,0.7,0.7]", surface("[0.85,0.85,0.85]", 0.7, 0));
    s.add({{"MeshRenderer", std::format(R"({{"mesh":"{}"}})", ball)}, {"Transform", std::format(R"({{"position":[1.25,{},-3.9],"scale":[0.9,0.9,0.9]}})", 0.45f + lift)}, {"Material", surface("[0.95,0.93,0.88]", 0.05, 1)}});
}
}  // namespace

TEST_CASE("a mirror shows what stands behind the camera, as the camera behind the mirror sees it") {
    Stage with, without;
    yard(with, true);
    yard(without, false);
    const auto as = [](bool on) { return [on](auto& q) { radiant(q); q.width = 320; q.height = 192; q.frames = 32; q.settings.reflections = on; }; };
    const auto camera = look(kEye, kInto, 45);
    const auto mirrored = look({kEye.x, kEye.y, -kEye.z}, {kInto.x, kInto.y, -kInto.z}, 45);
    const auto on = draw(with.extract(), camera, {Buffer::hdr, Buffer::metallic}, as(true)), off = draw(with.extract(), camera, {Buffer::hdr}, as(false));
    const auto right = draw(without.extract(), mirrored, {Buffer::hdr}, as(true));
    save(on.images[0], "reflection_mirror", 13);
    save(right.images[0], "reflection_mirror_expected", 13);
    double error = 0, all = 0, red_on = 0, red_off = 0, red = 0;
    for (std::uint32_t y = 0; y < 192; ++y)
        for (std::uint32_t x = 0; x < 320; ++x) {
            if (pixel(on.images[1], x, y).x < 1) continue;
            const Vec3 a = pixel(on.images[0], x, y), b = pixel(right.images[0], 319 - x, y), c = pixel(off.images[0], x, y);
            error += std::fabs(luminance(a) - luminance(b));
            all += luminance(b);
            const auto is_red = [](Vec3 v) { return v.x > 4 * v.y ? 1.0 : 0.0; };
            red_on += is_red(a), red_off += is_red(c), red += is_red(b);
        }
    MESSAGE("the mirror is off by ", 100 * error / all, " % on average; pixels of the red ball ", red_on, " of ", red, ", without reflections ", red_off);
    CHECK(red > 1000);
    CHECK(relative(red_on, red) < 0.05);
    CHECK(red_off == 0);
    CHECK(error / all < 0.1);  // the mirror lights the yard too, 7% on average, which the picture without it lacks
    CHECK(reflects(on));
    CHECK_FALSE(reflects(off));
}

TEST_CASE("under a uniform sky a metal and a rough white ball disappear, although they reflect each other") {
    for (const double roughness : {0.0, 0.15, 0.3, 0.42, 0.7, 1.0}) {
        Stage s;
        s.add({{"SkyLight", R"({"nits":1000})"}});
        put(s, "sphere", "[-0.55,0,0]", "[1,1,1]", surface("[1,1,1]", roughness, 1));
        put(s, "sphere", "[0.55,0,0]", "[1,1,1]", surface("[1,1,1]", 1, 0));
        const auto r = draw(s.extract(), look({0, 0, 6}, {0, 0, 0}, 20), {Buffer::hdr}, [](auto& q) { radiant(q); q.width = 320; q.height = 160; q.frames = 32; });
        const Vec3 metal = mean(r.images[0], 95, 80, 20), rough = mean(r.images[0], 225, 80, 20);
        const auto numbers = render::statistics(r.images[0]).channels[1];
        MESSAGE("roughness ", roughness, ": metal ", metal.y, " nits, the rough ball ", rough.y, ", lowest pixel ", numbers.min, ", highest ", numbers.max);
        CHECK(relative(static_cast<double>(metal.y), 1000) < 0.02);
        CHECK(relative(static_cast<double>(rough.y), 1000) < 0.02);
        CHECK(numbers.min > 850);
        CHECK(numbers.max < 1100);
    }
}

namespace {
// The renderer's own sky as a panorama for the path tracer, taken from six pictures without the sun's disk. It thereby also
// tells whether the rays' sky is turned like the visible one.
struct Panorama { std::uint32_t width = 256, height = 128; std::vector<std::array<float, 4>> texels; };
Panorama sky_of(std::string_view sun, std::string_view turn) {
    Stage s;
    const EntityId light = s.add({{"DirectionalLight", sun}, {"Transform", turn}});
    s.patch(light, "DirectionalLight", R"({"angular_diameter":0})");
    const auto scene = s.extract();
    struct Face { render::RenderCamera camera; render::Image image; };
    std::vector<Face> faces;
    constexpr std::uint32_t kSide = 512;
    for (const Vec3 to : {Vec3{1, 0, 0}, Vec3{-1, 0, 0}, Vec3{0, 1, 0}, Vec3{0, -1, 0}, Vec3{0, 0, 1}, Vec3{0, 0, -1}}) {
        const auto camera = look({0, 0, 0}, to, 90);
        faces.push_back({camera, std::move(draw(scene, camera, {Buffer::hdr}, [](auto& q) { q.width = q.height = kSide; q.ev100 = 13.0f; }).images[0])});
    }
    Panorama p;
    for (std::uint32_t y = 0; y < p.height; ++y)
        for (std::uint32_t x = 0; x < p.width; ++x) {
            Vec3 sum;
            for (int i = 0; i < 4; ++i) {
                const float u = (static_cast<float>(x) + 0.25f + 0.5f * static_cast<float>(i & 1)) / static_cast<float>(p.width), v = (static_cast<float>(y) + 0.25f + 0.5f * static_cast<float>(i >> 1)) / static_cast<float>(p.height);
                const float phi = (u - 0.5f) * 6.2831853f, theta = v * 3.14159265f;  // as map_direction in sky.slang
                const Vec3 d{std::sin(theta) * std::sin(phi), std::cos(theta), -std::sin(theta) * std::cos(phi)};
                const Face* best = nullptr;
                float depth = 0;
                const auto along = [&](const render::RenderCamera& c, std::size_t column) { return d.x * c.transform.m[column * 4] + d.y * c.transform.m[column * 4 + 1] + d.z * c.transform.m[column * 4 + 2]; };
                for (const Face& f : faces)
                    if (const float z = -along(f.camera, 2); z > depth) depth = z, best = &f;
                const auto at = [&](float w) { return std::min(static_cast<std::uint32_t>(std::max((w * 0.5f + 0.5f) * kSide, 0.0f)), kSide - 1); };
                const Vec3 c = pixel(best->image, at(along(best->camera, 0) / depth), at(-along(best->camera, 1) / depth));
                sum = {sum.x + c.x / 4, sum.y + c.y / 4, sum.z + c.z / 4};
            }
            p.texels.push_back({sum.x, sum.y, sum.z, 1});
        }
    return p;
}
}  // namespace

TEST_CASE("a golden ball over a fountain in a village shows what the path tracer finds") {
    constexpr std::string_view kSun = R"({"lux":100000,"color":{"srgb":"#fff1de"}})", kTurn = R"({"rotation":{"deg":[-38,-52,0]}})";
    const auto camera = look({-2.3f, 3.6f, 3.7f}, {0, 3.4f, 0}, 30);
    const Panorama sky = sky_of(kSun, kTurn);
    for (const double roughness : {0.05, 0.18, 0.4}) {
        Stage s;
        s.add({{"DirectionalLight", kSun}, {"Transform", kTurn}});
        s.add({{"SkyLight", "{}"}});
        put(s, "box", "[0,-0.05,0]", "[200,0.1,200]", surface(R"({"srgb":"#6d8450"})", 0.95, 0));
        put(s, "cylinder", "[0,0.1,0]", "[21,0.2,21]", surface(R"({"srgb":"#a89f92"})", 0.8, 0));
        put(s, "cylinder", "[0,1.7,0]", "[0.6,2.2,0.6]", surface(R"({"srgb":"#d8d0c2"})", 0.7, 0));
        put(s, "cylinder", "[0,2.7,0]", "[2.2,0.22,2.2]", surface(R"({"srgb":"#d8d0c2"})", 0.7, 0));
        put(s, "sphere", "[0,3.45,0]", "[1.2,1.2,1.2]", surface(R"({"srgb":"#ffc65a"})", roughness, 1));
        for (const auto& [x, z, color] : {std::tuple{-13, 8, "#d9c3a0"}, {-4, 14, "#c98e6b"}, {8, 12, "#dcd5c4"}, {12, -9, "#b9775c"}, {-14, -8, "#cfae86"}}) {
            put(s, "box", std::format("[{},2.2,{}]", x, z), "[6.5,4.4,6.5]", surface(std::format(R"({{"srgb":"{}"}})", color), 0.9, 0));
            put(s, "cone", std::format("[{},5.9,{}]", x, z), "[9,3,9]", surface(R"({"srgb":"#8a3f2c"})", 0.75, 0));
        }
        const auto scene = s.extract();
        constexpr std::uint32_t kWidth = 256, kHeight = 192;
        const auto ours = draw(scene, camera, {Buffer::indirect, Buffer::metallic}, [](auto& q) { radiant(q); q.width = kWidth; q.height = kHeight; q.frames = 32; });

        auto rays = ok(render::RayScene::create(device()));
        const auto posed = ok(render::Posed::create(device(), AETHER_SHADER_DIR));
        rays.set_sky(radiance::RtSky::Kind::panorama, {1, 1, 1}, sky.width, sky.height, sky.texels, scene->sky.diffuse);
        auto list = ok(device().begin_commands());
        ok(rays.update(list, scene, posed, 16, false));
        ok(device().wait(ok(device().submit(std::move(list)))));
        const auto trace = ok(shader::load_package(std::filesystem::path(AETHER_TEST_SHADER_DIR) / "path_trace.shader")), table = ok(shader::load_package(std::filesystem::path(AETHER_SHADER_DIR) / "brdf_table.shader"));
        auto tracer = ok(radiance::ReferenceTracer::create(device(), rays.rt(), {.path_trace = trace, .brdf_table = table}));
        ok(tracer.start({.width = kWidth, .height = kHeight}, {.transform = camera.transform, .fov_y = camera.fov_y}));
        ok(tracer.advance(256));
        const auto exact = ok(tracer.image());

        // Metal has no diffuse light, so its indirect light is the reflection, without the sun's highlight.
        constexpr std::uint32_t kBlock = 8;
        std::vector<double> ratios;
        double error = 0;
        for (std::uint32_t y = 0; y + kBlock <= kHeight; y += kBlock)
            for (std::uint32_t x = 0; x + kBlock <= kWidth; x += kBlock) {
                double a = 0, b = 0;
                bool ball = true;
                for (std::uint32_t j = 0; j < kBlock * kBlock; ++j) {
                    const std::uint32_t px = x + j % kBlock, py = y + j / kBlock;
                    const std::size_t i = std::size_t{py} * kWidth + px;
                    ball = ball && pixel(ours.images[1], px, py).x == 1;
                    const auto of = [&](const std::vector<std::array<float, 3>>& v) { return luminance({v[i][0], v[i][1], v[i][2]}); };
                    a += luminance(pixel(ours.images[0], px, py));
                    b += of(exact.direct_specular) + of(exact.indirect_specular) - of(exact.analytic_specular);
                }
                if (!ball) continue;
                ratios.push_back(a / b), error += std::fabs(a - b) / b;
            }
        const std::size_t blocks = ratios.size();
        REQUIRE(blocks > 50);
        // Not the sum: the path tracer finds sunlight that the ball throws on the plate by chance, and a few sparks hold 8% of all.
        std::ranges::nth_element(ratios, ratios.begin() + static_cast<std::ptrdiff_t>(blocks / 2));
        const double middle = ratios[blocks / 2];
        MESSAGE("roughness ", roughness, ": ours / path tracer in the middle block ", middle, ", mean error of blocks of 8x8 pixels ", 100 * error / static_cast<double>(blocks), " %, over ", blocks);
        const auto name = std::format("reflection_ball_{}", static_cast<int>(roughness * 100));
        save(ours.images[0], name, 14.4f);
        auto traced = ours.images[0];
        for (std::size_t i = 0; i < std::size_t{kWidth} * kHeight; ++i)
            for (std::size_t c = 0; c < 3; ++c) traced.values[i * traced.channels + c] = exact.direct_specular[i][c] + exact.indirect_specular[i][c] - exact.analytic_specular[i][c];
        save(traced, name + "_expected", 14.4f);
        CHECK(relative(middle, 1) < 0.05);
        CHECK(error / static_cast<double>(blocks) < 0.1);
    }
}

// Where two bodies touch, the points at which the cells of the GI collect light can all be hidden from the place that a ray meets. Such rays
// did not count, and a mirror has no others: its pixels stayed black for good.
TEST_CASE("a polished ball that touches the floor has no pixel without mirrored light") {
    Blown balls;
    std::size_t without_any = 0;
    // In the picture after a cut hardly any cell is lit, and at the edge of the ball there may be no probe either. How many pixels that leaves
    // is chance: in seven runs, 56 cases, none to 1.92 %, 0.40 % in the mean. So the mean of the eight cases is judged, and a ceiling holds for
    // each. The goal for that was 1.5 % and is missed in 3 of the 56. The ceiling is the worst case and a reserve; without guesses
    // 3.5 to 5.1 % were black.
    double at_first = 0, worst_at_first = 0;
    for (const char* ball : {"blown:8", "blown:6", "blown:12", "asset:sphere"})
        for (const float lift : {0.0f, 0.002f}) {
            Stage s;
            s.extractor = render::Extractor(&balls);
            room_with_ball(s, ball, lift);
            const auto scene = s.extract();
            const auto camera = look({0.3f, 1.5f, -0.35f}, {-0.1359f, 1.1269f, -3.9f}, 60);
            std::string counts;
            for (const std::uint32_t before : {0u, 4u, 64u}) {
                const auto r = draw(scene, camera, {Buffer::hdr, Buffer::direct, Buffer::metallic}, [&](auto& q) { radiant(q); q.width = 1920; q.height = 1080; q.frames_before = before; });
                // A metal sends out nothing but what it mirrors: the lights, which are in `direct`, and everything else.
                struct Seen { std::uint32_t x, y; double lights, rest; };
                std::vector<Seen> seen;
                double usual = 0;
                for (std::uint32_t y = 0; y < 1080; ++y)
                    for (std::uint32_t x = 0; x < 1920; ++x) {
                        if (pixel(r.images[2], x, y).x < 0.99f) continue;
                        const double lights = luminance(pixel(r.images[1], x, y));
                        seen.push_back({x, y, lights, luminance(pixel(r.images[0], x, y)) - lights});
                        usual += seen.back().rest;
                    }
                REQUIRE(seen.size() > 20000);
                usual /= static_cast<double>(seen.size());
                std::size_t black = 0;
                counts += "\n   ";
                for (const Seen& p : seen) {
                    // Both are half floats. In the image of a lamp the rest is lost in their rounding.
                    if (p.lights > 0.1 * usual || p.rest > 2e-3 * p.lights) continue;
                    if (++black <= 8) counts += std::format(" {},{}", p.x, p.y);
                }
                counts += std::format(" = {} of {}", black, seen.size());
                const double share = static_cast<double>(black) / static_cast<double>(seen.size());
                if (before == 0) at_first += share / 8, worst_at_first = std::max(worst_at_first, share);
                else without_any += black;
                if (before == 64 && lift == 0) save(r.images[0], std::string("reflection_") + (ball[0] == 'b' ? "blown" + std::string(ball + 6) : "sphere"), 11);
            }
            MESSAGE(std::string(ball), ", lifted by ", lift, " m: pixels without mirrored light in pictures 1, 5 and 65:", counts);
        }
    MESSAGE("pixels without mirrored light in picture 1: ", 100 * at_first, " % in the mean, ", 100 * worst_at_first, " % in the worst case");
    CHECK(without_any == 0);
    CHECK(at_first < 0.01);
    CHECK(worst_at_first < 0.025);
}

TEST_CASE("reflections come and go in a live view with the settings, the mode, cuts and sizes, and a still picture converges") {
    Stage s;
    yard(s, true);
    const auto scene = s.extract();
    constexpr float kEv = 13;
    struct Step { const char* what; bool radiance, on, fewer; float turned; std::uint32_t width; bool cut; };
    // Each lasts for 200 pictures, after which the view must look like the averaged picture of the same settings.
    constexpr Step kSteps[] = {{"radiance", true, true, false, 0, 320, true},      {"without reflections", true, false, false, 0, 320, false}, {"with them again", true, true, false, 0, 320, false},
                               {"fewer rays", true, true, true, 0, 320, false},    {"fast", false, true, false, 0, 320, false},                {"radiance again", true, true, false, 0, 320, false},
                               {"another view", true, true, false, 0.8f, 320, true}, {"another size", true, true, false, 0.8f, 400, false}};
    for (const Step& step : kSteps) {
        const std::uint32_t height = step.width * 3 / 5;
        const auto camera = look({kEye.x + step.turned, kEye.y, kEye.z}, kInto, 45);
        const auto settings = [&] {
            render::Settings out{.mode = step.radiance ? render::Mode::radiance : render::Mode::fast};
            out.reflections = step.on;
            out.fewer_rays = step.fewer;
            return out;
        }();
        std::vector<std::vector<std::uint8_t>> shown;
        const auto take = [&](const render::LiveResult& r) {
            for (const auto& p : r.pictures) {
                if (p.width != step.width) continue;  // of the step before
                auto& tight = shown.emplace_back(std::size_t{p.width} * p.height * 4);
                for (std::size_t y = 0; y < p.height; ++y) std::memcpy(&tight[y * p.width * 4], p.rgba.data() + y * p.pitch, std::size_t{p.width} * 4);
            }
        };
        for (int i = 0; i < 200; ++i)
            take(ok(renderer().live({.scene = scene, .camera = camera, .width = step.width, .height = height, .ev100 = kEv, .settings = settings, .cut = step.cut && i == 0, .read_back = i == 5 || i > 197})));
        take(ok(renderer().live({.scene = scene, .camera = camera, .width = step.width, .height = height, .ev100 = kEv, .settings = settings})));
        take(ok(renderer().live({.scene = scene, .camera = camera, .width = step.width, .height = height, .ev100 = kEv, .settings = settings})));
        REQUIRE(shown.size() == 3);
        // A capture in between would take the live view's place, so it comes from a renderer of its own.
        static const auto other = ok(render::Renderer::create(device(), {.shaders = AETHER_SHADER_DIR}));
        const auto still = ok(other->render({.scene = scene, .camera = camera, .width = step.width, .height = height, .frames = 128, .ev100 = kEv, .settings = settings})).images[0].bytes;
        const auto apart = [&](const std::vector<std::uint8_t>& a) {
            double sum = 0;
            for (std::size_t i = 0; i < a.size(); ++i) sum += std::abs(int{a[i]} - int{still[i]});
            return sum / static_cast<double>(a.size()) * 4 / 3;
        };
        MESSAGE(std::string(step.what), ": of 255, the live view is off by ", apart(shown[0]), " in picture 6 and by ", apart(shown.back()), " in picture 200");
        CHECK(apart(shown[0]) < 3);
        CHECK(apart(shown.back()) < 0.4);
    }
    ok(renderer().finish_live());
}

TEST_CASE("without reflections there is no memory for them, and a failure to make them is an error that says so") {
    Stage s;
    yard(s, true);
    const auto scene = s.extract();
    constexpr std::uint32_t kWidth = 1920, kHeight = 1080;
    const auto used = [] { return device().memory()[rhi::MemoryCategory::radiance].bytes; };
    const auto with = [&](render::Mode mode, bool on) {
        draw(scene, look(kEye, kInto, 45), {Buffer::final}, [&](auto& q) { q.width = kWidth; q.height = kHeight; q.frames_before = 1; q.settings.mode = mode; q.settings.reflections = on; });
        ok(device().wait_idle());
        return used();
    };
    const auto fast = with(render::Mode::fast, true), off = with(render::Mode::radiance, false), on = with(render::Mode::radiance, true), off_again = with(render::Mode::radiance, false), fast_again = with(render::Mode::fast, true);
    MESSAGE("bytes of radiance memory at 1920x1080: fast ", fast, ", radiance without reflections ", off, ", with them ", on);
    CHECK(fast_again == fast);
    CHECK(off_again == off);
    CHECK(on > off + std::uint64_t{kWidth} * kHeight * 40);

    // Shaders without one of theirs.
    const std::filesystem::path folder = std::filesystem::path(AETHER_TEST_SHADER_DIR) / "incomplete_shaders";
    std::filesystem::create_directories(folder);
    for (const auto& file : std::filesystem::directory_iterator(AETHER_SHADER_DIR))
        if (file.path().extension() == ".shader" && file.path().stem() != "refl_trace") std::filesystem::copy_file(file.path(), folder / file.path().filename(), std::filesystem::copy_options::overwrite_existing);
    const auto incomplete = ok(render::Renderer::create(device(), {.shaders = folder}));
    render::RenderRequest request{.scene = scene, .camera = look(kEye, kInto, 45), .width = 64, .height = 64, .frames_before = 1, .ev100 = 13.0f};
    request.settings.mode = render::Mode::radiance;
    const auto refused = incomplete->render(request);
    REQUIRE_FALSE(refused);
    MESSAGE(refused.error().front().message);
    CHECK(refused.error().front().message.contains("reflections=false"));
    request.settings.reflections = false;
    CHECK(incomplete->render(request));
}
