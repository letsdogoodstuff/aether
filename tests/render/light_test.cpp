// Light units, falloff and the surface model, against formulas computed here in double precision.
#include <cmath>
#include <format>
#include <numbers>
#include <tuple>

#include "gpu.h"

using namespace test;

namespace {
constexpr double kPi = std::numbers::pi;

// GGX with height-correlated Smith masking, multiple-scattering compensation and a Lambert base below it. Written from
// the formulas, not from shaders/brdf.slang.
struct Model {
    double base, metallic, roughness;
    double alpha() const { return roughness * roughness; }
    double f0() const { return 0.04 + (base - 0.04) * metallic; }
    static double lambda(double cosine, double a) { return (std::sqrt(1 + a * a * (1 / (cosine * cosine) - 1)) - 1) / 2; }
    // Reflection without compensation, for given cosines and azimuth between the directions; `f` is its colour head-on.
    double lobe(double nv, double nl, double azimuth, double f) const {
        const double sv = std::sqrt(1 - nv * nv), sl = std::sqrt(1 - nl * nl), vl = nv * nl + sv * sl * std::cos(azimuth);
        const double nh = (nv + nl) / std::sqrt(2 + 2 * vl), vh = std::sqrt((1 + vl) / 2), a2 = alpha() * alpha();
        const double t = nh * nh * (a2 - 1) + 1, d = a2 / (kPi * t * t), g = 1 / (1 + lambda(nv, alpha()) + lambda(nl, alpha()));
        return d * g * (f + (1 - f) * std::pow(1 - vh, 5)) / (4 * nv * nl);
    }
    double albedo(double nv, double f) const {
        constexpr int kN = 400;
        double sum = 0;
        for (int i = 0; i < kN; ++i)
            for (int j = 0; j < kN; ++j) {
                const double nl = (i + 0.5) / kN, azimuth = kPi * (j + 0.5) / kN;
                sum += lobe(nv, nl, azimuth, f) * nl;
            }
        return sum * 2 * kPi / (kN * kN);
    }
    double value(double nv, double nl, double azimuth) const {
        const double gain = 1 + f0() * (1 / albedo(nv, 1) - 1);
        return base * (1 - metallic) * (1 - albedo(nv, f0()) * gain) / kPi + lobe(nv, nl, azimuth, f0()) * gain;
    }
};

std::string material(double base, double metallic, double roughness) {
    return std::format(R"({{"base_color":[{0},{0},{0}],"metallic":{1},"roughness":{2}}})", base, metallic, roughness);
}
void floor_with(Stage& s, const std::string& surface, double size = 200) {
    s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", std::format(R"({{"scale":[{0},1,{0}]}})", size)}, {"Material", surface}});
}
// The direct light at the origin, seen from 30 degrees off the normal in the plane z = 0.
double seen_at_origin(Stage& s) {
    const auto r = draw(s.extract(), look({1.5f, 2.598076f, 0}, {0, 0, 0}, 1), {Buffer::direct}, [](auto& q) { q.width = q.height = 65; });
    return static_cast<double>(pixel(r.images[0], 32, 32).y);
}
const double kEye = std::cos(kPi / 6);
}  // namespace

TEST_CASE("sunlight in lux and point light in lumens give the radiance of the formulas") {
    for (const Model m : {Model{0.5, 0, 0.6}, Model{1, 0, 1}, Model{0.9, 1, 0.45}}) {
        CAPTURE(m.metallic);
        CAPTURE(m.roughness);
        const double tilt = 50 * kPi / 180;
        {
            Stage s;
            floor_with(s, material(m.base, m.metallic, m.roughness));
            // From +z, so a quarter turn away from the eye.
            s.add({{"SkyLight", R"({"intensity":0})"}});  // without a computed sky, lux holds at any elevation
            s.add({{"DirectionalLight", R"({"lux":20000,"angular_diameter":0,"cast_shadows":false})"}, {"Transform", R"({"rotation":{"deg":[-40,0,0]}})"}});
            CHECK(relative(seen_at_origin(s), 20000 * std::cos(tilt) * m.value(kEye, std::cos(tilt), kPi / 2)) < 0.01);
        }
        for (const double d : {0.5, 2.0, 8.0}) {
            Stage s;
            floor_with(s, material(m.base, m.metallic, m.roughness));
            // Without shadows: with them, one picture gives a lamp this faint only on average (shaders/lights.slang).
            s.add({{"PointLight", R"({"lumens":1600,"range":40,"source_radius":0,"cast_shadows":false})"}, {"Transform", std::format(R"({{"position":[0,{},{}]}})", d * std::cos(tilt), d * std::sin(tilt))}});
            CAPTURE(d);
            CHECK(relative(seen_at_origin(s), 1600 / (4 * kPi) / (d * d) * std::cos(tilt) * m.value(kEye, std::cos(tilt), kPi / 2)) < 0.01);
        }
    }
}

TEST_CASE("colour multiplies intensity and is not normalised") {
    Stage s;
    floor_with(s, material(0.5, 0, 1));
    s.add({{"PointLight", R"({"lumens":1000,"color":[1,0.5,0.25],"source_radius":0})"}, {"Transform", R"({"position":[0,2,0]})"}});
    const auto r = draw(s.extract(), look({0, 3, 1}, {0, 0, 0}, 2), {Buffer::direct});
    const Vec3 c = pixel(r.images[0], 128, 128);
    CHECK(relative(static_cast<double>(c.y / c.x), 0.5) < 0.005);
    CHECK(relative(static_cast<double>(c.z / c.x), 0.25) < 0.005);
}

TEST_CASE("the sun's highlight on a small polished ball keeps its light, and single frames find it") {
    Stage s;
    s.add({{"DirectionalLight", R"({"lux":100000,"cast_shadows":false})"}, {"Transform", R"({"rotation":{"deg":[-50,20,0]}})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:sphere"})"}, {"Material", R"({"base_color":[1,1,1],"metallic":1,"roughness":0.05})"}});
    const auto scene = s.extract();
    // Of metal the direct light is the highlight alone. At this exposure even that of the large ball lies below the end of half floats.
    const auto light = [&](std::uint32_t size, float aside, std::uint32_t frames) {
        const auto r = draw(scene, look({0, 0, 12}, {aside, aside * 0.7f, 0}, 6), {Buffer::direct}, [&](auto& q) { q.width = q.height = size, q.frames = frames, q.ev100 = 16.0f; });
        double sum = 0;
        for (const float v : r.images[0].values) sum += static_cast<double>(v);
        return sum / (static_cast<double>(size) * size);
    };
    const double right = light(1024, 0, 64);
    for (const std::uint32_t size : {48u, 200u}) {
        CAPTURE(size);
        double least = 1e30, most = 0;
        for (int i = 0; i < 32; ++i) {  // the ball moves by parts of a pixel
            const double one = light(size, static_cast<float>(i) * 0.0047f, 1);
            least = std::min(least, one), most = std::max(most, one);
        }
        const double all = light(size, 0, 256);
        MESSAGE("a ball of ", size * 4 / 5, " pixels: ", all / right, " of the light of a large one; single frames ", least / right, " to ", most / right);
        CHECK(relative(all, right) < 0.02);
        CHECK(least > 0.5 * right);
        CHECK(most < 2 * right);
    }
}

TEST_CASE("the cone of a spot light holds its lumens") {
    for (const auto& [inner, outer] : {std::pair(0.35, 0.52), std::pair(0.0, 0.9), std::pair(0.6, 0.6)}) {
        CAPTURE(outer);
        double sum = 0;
        // Straight down, the reflected share is the same in every pixel, and the difference between white and black leaves the diffuse part.
        for (const double base : {1.0, 0.0}) {
            Stage s;
            floor_with(s, material(base, 0, 1));
            s.add({{"SpotLight", std::format(R"({{"lumens":2000,"range":60,"source_radius":0,"inner_angle":{},"outer_angle":{}}})", inner, outer)},
                   {"Transform", R"({"position":[0,3,0],"rotation":{"deg":[-90,0,0]}})"}});
            auto camera = look({0, 10, 0}, {0, 0, 0});
            camera.orthographic = true;
            camera.ortho_height = 10;
            const auto r = draw(s.extract(), camera, {Buffer::direct}, [](auto& q) { q.width = q.height = 512; q.frames = 4; });
            double total = 0;
            for (std::uint32_t y = 0; y < 512; ++y)
                for (std::uint32_t x = 0; x < 512; ++x) total += static_cast<double>(pixel(r.images[0], x, y).y);
            sum += (base > 0 ? 1 : -1) * total * (10.0 / 512) * (10.0 / 512);
        }
        const Model white{1, 0, 1};
        const double share = 1 - white.albedo(1, 0.04) * (1 + 0.04 * (1 / white.albedo(1, 1) - 1));
        CHECK(relative(sum * kPi / share, 2000) < 0.01);
    }
}

TEST_CASE("a rectangle in nits gives the irradiance of its form factor") {
    for (const double d : {0.3, 1.0, 4.0}) {
        CAPTURE(d);
        double light = 0;
        for (const double base : {1.0, 0.0}) {
            Stage s;
            floor_with(s, material(base, 0, 1));
            s.add({{"RectLight", R"({"nits":5000,"width":1.2,"height":0.6,"range":100})"}, {"Transform", std::format(R"({{"position":[0,{},0],"rotation":{{"deg":[-90,0,0]}}}})", d)}});
            const auto r = draw(s.extract(), look({1.5f, 2.598076f, 0}, {0, 0, 0}, 1), {Buffer::direct}, [](auto& q) { q.width = q.height = 65; q.frames = 512; q.settings.shadows = render::Shadows::off; });
            light += (base > 0 ? 1 : -1) * static_cast<double>(mean(r.images[0], 32, 32, 8).y);
        }
        const double x = 0.6 / d, y = 0.3 / d, a = std::sqrt(1 + x * x), b = std::sqrt(1 + y * y);
        const double irradiance = 5000 * 2 * (x / a * std::atan(y / a) + y / b * std::atan(x / b));
        const Model white{1, 0, 1};
        const double share = 1 - white.albedo(kEye, 0.04) * (1 + 0.04 * (1 / white.albedo(kEye, 1) - 1));
        CHECK(relative(light * kPi / share, irradiance) < 0.015);
    }
}

TEST_CASE("white furnace: a white surface under light from everywhere returns all of it") {
    // As many suns as there can be, evenly over the hemisphere: together a radiance of 1000 nits.
    constexpr int kSuns = 256;
    for (const double metallic : {0.0, 1.0})
        for (const double roughness : {0.6, 0.8, 1.0}) {
            Stage s;
            floor_with(s, material(1, metallic, roughness));
            s.add({{"SkyLight", R"({"intensity":0})"}});
            for (int i = 0; i < kSuns; ++i) {
                const double z = (i + 0.5) / kSuns, r = std::sqrt(1 - z * z), phi = i * kPi * (3 - std::sqrt(5.0));
                const double pitch = -std::asin(z) * 180 / kPi, yaw = std::atan2(r * std::cos(phi), r * std::sin(phi)) * 180 / kPi;
                s.add({{"DirectionalLight", std::format(R"({{"lux":{},"angular_diameter":0,"cast_shadows":false}})", 1000 * 2 * kPi / kSuns)},
                       {"Transform", std::format(R"({{"rotation":{{"deg":[{},{},0]}}}})", pitch, yaw)}});
            }
            const auto scene = s.extract();
            for (const float x : {0.0f, 2.0f, 5.0f}) {  // 0, 34 and 59 degrees
                const auto r = draw(scene, look({x, 3, 0}, {0, 0, 0}, 1), {Buffer::direct}, [](auto& q) { q.width = q.height = 65; q.settings.shadows = render::Shadows::off; });
                CAPTURE(metallic);
                CAPTURE(roughness);
                CAPTURE(x);
                CHECK(relative(static_cast<double>(pixel(r.images[0], 32, 32).y), 1000) < 0.03);
            }
        }
}

TEST_CASE("gold on level ground is gold from below in fast mode too") {
    // Without rays nothing looks for the ground: it must not mirror the blue haze that the sky has below the horizon.
    const auto from_below = [](render::Mode mode) {
        Stage s;
        s.add({{"DirectionalLight", R"({"lux":100000})"}, {"Transform", R"({"rotation":{"deg":[-45,20,0]}})"}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[100,1,100]})"}, {"Material", R"({"base_color":[0.4,0.4,0.4],"roughness":1})"}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:sphere"})"}, {"Transform", R"({"position":[0,0.5,0]})"}, {"Material", R"({"base_color":[0.7,0.37,0.055],"metallic":1,"roughness":0.25})"}});
        const auto r = draw(s.extract(), look({0, 0.6f, 3}, {0, 0.5f, 0}, 30), {Buffer::hdr}, [&](auto& q) { q.width = 240; q.height = 240; q.frames = 64; q.ev100 = 14.0f; q.settings.mode = mode; });
        Vec3 sum{};
        for (std::uint32_t y = 145; y < 165; ++y)  // the lower half: what it mirrors is a metre or two before it
            for (std::uint32_t x = 100; x < 140; ++x) {
                const Vec3 c = pixel(r.images[0], x, y);
                sum = {sum.x + c.x / 800, sum.y + c.y / 800, sum.z + c.z / 800};
            }
        MESSAGE("from below in ", std::string(to_string(mode)), " mode: ", sum.x, " ", sum.y, " ", sum.z, ", red over blue ", sum.x / sum.z);
        return sum;
    };
    const Vec3 fast = from_below(render::Mode::fast), traced = from_below(render::Mode::radiance);
    CHECK(fast.x / fast.z > 0.75f * traced.x / traced.z);
    CHECK(fast.y / traced.y > 0.5f);
    CHECK(fast.y / traced.y < 2);
}

TEST_CASE("under a uniform sky a white ball disappears") {
    for (const double metallic : {0.0, 1.0})
        for (const double roughness : {0.0, 0.3, 0.7, 1.0}) {
            Stage s;
            s.add({{"SkyLight", R"({"nits":1000})"}});
            s.add({{"MeshRenderer", R"({"mesh":"asset:sphere"})"}, {"Material", material(1, metallic, roughness)}});
            const auto r = draw(s.extract(), look({0, 0, 3}, {0, 0, 0}, 20), {Buffer::hdr}, [](auto& q) { q.settings.ambient_occlusion = false; });
            const auto numbers = render::statistics(r.images[0]);
            CAPTURE(metallic);
            CAPTURE(roughness);
            CHECK(relative(numbers.channels[1].min, 1000) < 0.02);
            CHECK(relative(numbers.channels[1].max, 1000) < 0.02);
        }
}

TEST_CASE("every kind of shadow blocks every kind of light, and only where it should") {
    const std::vector<std::tuple<const char*, const char*, const char*>> lights{
        {"DirectionalLight", R"({"lux":10000})", R"({"rotation":{"deg":[-90,0,0]}})"},
        {"PointLight", R"({"lumens":5000})", R"({"position":[0,4,0]})"},
        {"SpotLight", R"({"lumens":5000,"inner_angle":0.8,"outer_angle":1.0})", R"({"position":[0,4,0],"rotation":{"deg":[-90,0,0]}})"},
        {"RectLight", R"({"nits":20000,"width":0.3,"height":0.3})", R"({"position":[0,4,0],"rotation":{"deg":[-90,0,0]}})"}};
    for (const auto& [name, light, at] : lights)
        for (const auto how : {render::Shadows::maps, render::Shadows::rays}) {
            if (how == render::Shadows::rays && !device().has(rhi::Capability::ray_query)) continue;
            Stage s;
            floor_with(s, material(0.5, 0, 1), 20);
            s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,1,0],"scale":[1,0.1,1]})"}});
            s.add({{name, light}, {"Transform", at}});
            // Under the box, looking past its edge: the middle of the shadow, and a point well outside.
            const auto with = [&](render::Shadows shadows, Vec3 target) {
                const auto r = draw(s.extract(), look({3, 0.6f, 0}, target, 2), {Buffer::direct}, [&](auto& q) { q.frames = 16; q.settings.shadows = shadows; });
                return static_cast<double>(mean(r.images[0], 128, 128, 8).y);
            };
            CAPTURE(name);
            CAPTURE(render::to_string(how));
            CHECK(with(how, {0.1f, 0, 0}) < 0.002 * with(render::Shadows::off, {0.1f, 0, 0}));
            CHECK(relative(with(how, {1.5f, 0, 0}), with(render::Shadows::off, {1.5f, 0, 0})) < 0.005);
        }
}

TEST_CASE("a light panel cut by the horizon of a surface lights it as its visible part does") {
    // A wall right below the middle of a panel sees one half of it. With shadows it must be as bright as without.
    for (const std::string shadows : {"true", "false"}) {
        Stage s;
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,0,-0.5],"scale":[4,4,1]})"}, {"Material", R"({"base_color":[0.5,0.5,0.5],"roughness":1})"}});
        s.add({{"RectLight", std::format(R"({{"nits":1000,"width":1,"height":1,"cast_shadows":{}}})", shadows)}, {"Transform", R"({"position":[0,3,0],"rotation":{"deg":[-90,0,0]}})"}});
        const auto r = draw(s.extract(), look({0, 0, 4}, {0, 0, 0}, 30), {Buffer::direct}, [](render::RenderRequest& q) { q.frames = 64; q.settings.shadows = render::Shadows::rays; });
        // Light through a point (0, 0, 0) of the wall, whose normal is +Z, from the half with z > 0.
        double form = 0;
        constexpr int n = 200;
        for (int i = 0; i < n; ++i)
            for (int j = 0; j < n; ++j) {
                const double x = (i + 0.5) / n - 0.5, z = (j + 0.5) / n / 2, d2 = x * x + z * z + 9;
                form += z * 3 / (d2 * d2) / (n * n) / 2;
            }
        const double expected = 1000 * form / 3.14159265 * 0.5, found = static_cast<double>(mean(r.images[0], r.images[0].width / 2, r.images[0].height / 2, 3).y);
        MESSAGE("cast_shadows ", shadows, ": ", found, " nits, expected about ", expected);
        CHECK(relative(found, expected) < 0.08);  // the reflection takes and gives a little
    }
}
