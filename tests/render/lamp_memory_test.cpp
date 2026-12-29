// Direct light remembers per tile which lamps can be seen there (shaders/direct_rays.slang). The memory may only save work: every picture is what it
// would be if every pixel asked for every lamp. Each film here is drawn three times: with the memory, by a renderer that asks for every lamp, and by one
// whose memory never looks for anything new. The last one has to fail in every film, or the film shows nothing.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <mutex>
#include <set>

#include "aether/platform/files.h"
#include "gpu.h"

using namespace test;

namespace {
constexpr std::uint32_t kWidth = 640, kHeight = 360;
constexpr int kOff = 8;    // of 255: what the eye may see
constexpr int kLate = 2;   // pictures that light may be late

// `name` is every_lamp or never_looks, or nothing for the engine as it is. `alone`: only direct light reaches the screen, each picture as it was drawn.
// Every film gets a renderer of its own: GI keeps what it gathered of a world and goes on in its random numbers, also over a cut, so the second film of
// a renderer would begin with what the first one left behind.
std::uint32_t starts_from = 5;  // lamps, for these scenes that have so many; the engine takes the memory up later
std::unique_ptr<render::Renderer> fresh(const std::string& name, bool alone = false) {
    if (name.empty() && !alone) return ok(render::Renderer::create(device(), {.shaders = AETHER_SHADER_DIR, .remember_lamps_from = starts_from}));
    const std::filesystem::path made = std::filesystem::path(AETHER_TEST_SHADER_DIR) / "lamp_memory", folder = made / "ready" / ((name.empty() ? "engine" : name) + (alone ? "_alone" : ""));
    static std::set<std::filesystem::path> ready;
    if (ready.insert(folder).second) {
        const auto put = [&](const std::filesystem::path& from) { std::filesystem::copy_file(from, folder / from.filename(), std::filesystem::copy_options::overwrite_existing); };
        std::filesystem::create_directories(folder);
        std::filesystem::copy(AETHER_SHADER_DIR, folder, std::filesystem::copy_options::overwrite_existing | std::filesystem::copy_options::recursive);
        if (!name.empty()) put(made / name / "direct_rays.shader"), put(made / name / "direct_rays_plain.shader");  // the second one is for scenes in which no lamp throws a picture
        if (alone) put(made / "alone" / "resolve.shader"), put(made / "alone" / "temporal.shader");
    }
    return ok(render::Renderer::create(device(), {.shaders = folder, .remember_lamps_from = starts_from}));
}

EntityId box(Stage& s, float x, float y, float z, float w, float h, float d) {
    return s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", std::format(R"({{"position":[{},{},{}],"scale":[{},{},{}]}})", x, y, z, w, h, d)},
                  {"Material", R"({"base_color":[0.5,0.5,0.5],"roughness":0.8})"}});
}
EntityId lamp(Stage& s, float x, float y, float z, float lumens, float range = 30) {
    return s.add({{"PointLight", std::format(R"({{"lumens":{},"range":{},"source_radius":0.02}})", lumens, range)}, {"Transform", std::format(R"({{"position":[{},{},{}]}})", x, y, z)}});
}
void floor_and_night(Stage& s, float side) {
    s.add({{"SkyLight", R"({"intensity":0})"}});
    box(s, 0, -0.1f, 0, side, 0.2f, side);
}
// A hall with a wall across it that has a gap of 6 cm, as beside a door: what is behind the wall reaches the floor in front only as a narrow strip.
// Two more closed rooms hold lamps that nothing in the hall can see.
void hall(Stage& s) {
    floor_and_night(s, 30);
    box(s, -4.03f, 2, -2, 8, 4, 0.2f);
    box(s, 4.03f, 2, -2, 8, 4, 0.2f);
    lamp(s, 0.4f, 1.2f, -4, 3000);  // behind the gap
    for (const float side : {-1.0f, 1.0f}) {
        box(s, side * 9, 2, 1, 0.2f, 4, 10);
        for (const float z : {-0.5f, 2.5f}) lamp(s, side * 10.5f, 1.5f, z, 1500);
    }
    lamp(s, -3, 1.6f, 3, 200);  // in the hall
    lamp(s, 3, 0.4f, 1, 60);
    box(s, 2.4f, 0.5f, 1.4f, 0.3f, 1, 0.3f);  // casts a shadow of the low lamp
}
const render::RenderCamera kHall = look({0.5f, 3.2f, 5.5f}, {0, 0, -0.5f}, 55);

struct Late {
    std::size_t off = 0, longer = 0;  // pixels times pictures off by more than kOff, and pixels that are for more than kLate pictures in a row
    int most = 0, longest = 0;
    double light = 1;                 // of all pictures, over that of the other renderer
    std::string each;                 // pixels off, picture by picture
};
using Film = std::vector<render::Pixels>;
using Shots = std::vector<render::LiveRequest>;

void append(Film& film, const render::LiveResult& result) {
    for (const auto& p : result.pictures) {
        render::Pixels tight{.width = p.width, .height = p.height, .rgba = std::vector<std::uint8_t>(std::size_t{p.width} * p.height * 4)};
        for (std::size_t y = 0; y < p.height; ++y) std::memcpy(&tight.rgba[y * p.width * 4], p.rgba.data() + y * p.pitch, std::size_t{p.width} * 4);
        film.push_back(std::move(tight));
    }
}
Film draw_film(const std::string& name, const Shots& shots, bool alone = false) {
    const auto made = fresh(name, alone);
    render::Renderer& r = *made;
    Film out;
    const auto take = [&](const render::LiveResult& result) { append(out, result); };
    for (const auto& q : shots) {
        if (q.cut && &q != &shots.front()) take(ok(r.finish_live()));  // a cut drops what is under way
        take(ok(r.live(q)));
    }
    take(ok(r.finish_live()));
    REQUIRE(out.size() == shots.size());
    return out;
}
Late compare(const Film& film, const Film& right) {
    static const auto linear = [] {
        std::array<double, 256> out{};
        for (std::size_t i = 0; i < out.size(); ++i) out[i] = std::pow(static_cast<double>(i) / 255, 2.2);
        return out;
    }();
    Late out;
    double sums[2] = {};
    std::vector<int> run;
    std::vector<bool> counted;
    for (std::size_t i = 0; i < film.size(); ++i) {
        const auto &a = film[i], &b = right[i];
        REQUIRE(a.rgba.size() == b.rgba.size());
        if (run.size() != a.rgba.size() / 4) run.assign(a.rgba.size() / 4, 0), counted.assign(run.size(), false);
        std::size_t here = 0;
        for (std::size_t p = 0; p < a.rgba.size(); p += 4) {
            int d = 0;
            for (std::size_t c = 0; c < 3; ++c) {
                d = std::max(d, std::abs(int{a.rgba[p + c]} - int{b.rgba[p + c]}));
                sums[0] += linear[a.rgba[p + c]], sums[1] += linear[b.rgba[p + c]];
            }
            out.most = std::max(out.most, d);
            int& n = run[p / 4];
            n = d > kOff ? n + 1 : 0;
            here += n > 0 ? 1u : 0u;
            out.longest = std::max(out.longest, n);
            if (n > kLate && !counted[p / 4]) counted[p / 4] = true, ++out.longer;
        }
        out.off += here;
        out.each += std::format("{} ", here);
    }
    if (sums[1] > 0) out.light = sums[0] / sums[1];
    return out;
}
std::string words(const Late& d) {
    return std::format("{} pixels off by more than {} of 255 for more than {} pictures (longest {}), {} off at all, at most by {}; light {:.5f}", d.longer, kOff, kLate, d.longest, d.off, d.most, d.light);
}

// Direct light has no chance in it that does not come from the number of the picture, so two renderers draw the same.
void check_exactly(const std::string& where, const Shots& shots, bool alone) {
    const Film right = draw_film("every_lamp", shots, alone);
    const Late found = compare(draw_film("", shots, alone), right), control = compare(draw_film("never_looks", shots, alone), right);
    MESSAGE(where, ": ", words(found));
    MESSAGE("   a memory that never looks: ", words(control));
    if (found.off != 0) MESSAGE("   pixels off by picture: ", found.each);
    if (alone) {
        const Late again = compare(draw_film("every_lamp", shots, alone), right);
        MESSAGE("   every lamp once more: ", words(again));
        CHECK_MESSAGE(again.most == 0, where, ": direct light differs from itself");
    }
    CHECK_MESSAGE(found.longer == 0, where);
    CHECK_MESSAGE(std::fabs(found.light - 1) < 0.001, where);
    CHECK_MESSAGE(control.longer > 0, where, ": the film shows nothing, as a memory that never looks passes as well");
}
// The whole picture in radiance mode: GI does not gather the same twice, not even in two new renderers, so no film can be held against one other. Eight
// films with the memory and eight without are drawn by turns. The middle one of the 64 pairs across may have a tenth more late pixels than the middle
// one of the 28 pairs without the memory, and light may differ by 0.1 %, or twice the standard deviation of the films without it. Where those differ by
// more than 0.5 % among themselves nothing can be told: GI then goes one of two ways (validation.md, Many lamps behind walls).
void check_among_others(const std::string& where, const Shots& shots) {
    std::vector<Film> films[2];  // without, with
    for (std::size_t i = 0; i < 16; ++i) films[i % 2].push_back(draw_film(i % 2 != 0 ? "" : "every_lamp", shots));
    std::vector<double> late[3], light;  // pairs without, with, across; the films without and then those with, over the first
    double apart = 0;
    for (std::size_t i = 0; i < 8; ++i)
        for (std::size_t j = 0; j < 8; ++j) {
            for (std::size_t k = 0; k < 2 && j < i; ++k) {
                const Late d = compare(films[k][i], films[k][j]);
                late[k].push_back(static_cast<double>(d.longer));
                if (k == 0) apart = std::max(apart, std::fabs(d.light - 1));
            }
            late[2].push_back(static_cast<double>(compare(films[1][i], films[0][j]).longer));
        }
    for (const auto& group : films)
        for (const Film& f : group) light.push_back(compare(f, films[0][0]).light);
    const auto middle = [](std::vector<double>& v) {
        std::ranges::sort(v);
        return (v[(v.size() - 1) / 2] + v[v.size() / 2]) / 2;
    };
    const double before = middle(late[0]), with = middle(late[1]), across = middle(late[2]);
    double mean[2] = {}, spread = 0;
    for (std::size_t i = 0; i < 16; ++i) mean[i / 8] += light[i] / 8;
    for (std::size_t i = 0; i < 8; ++i) spread += (light[i] - mean[0]) * (light[i] - mean[0]) / 7;
    spread = std::sqrt(spread);
    MESSAGE(where, ": late pixels, middle of all pairs: without the memory ", before, ", with it ", with, ", across ", across, "; light ", 100 * (mean[1] / mean[0] - 1),
            " %, where films without it are up to ", 100 * apart, " % apart, standard deviation ", 100 * spread, " %");
    if (apart > 0.005) {
        MESSAGE("   nothing can be told: GI goes one of two ways here");
        return;
    }
    CHECK_MESSAGE(across <= 1.1 * before, where);
    CHECK_MESSAGE(std::fabs(mean[1] - mean[0]) < std::max(0.001, 2 * spread), where);
}
// `at` sets each picture up; at 60 a second, nothing known before the first.
void check_film(const std::string& name, int count, const std::function<void(int, render::LiveRequest&)>& at) {
    const auto shots = [&](render::Mode mode, bool alone) {
        Shots out;
        for (int i = 0; i < count; ++i) {
            render::LiveRequest q{.scene = {}, .camera = kHall, .width = kWidth, .height = kHeight, .ev100 = 6, .cut = i == 0, .read_back = true};
            q.settings.mode = mode;
            if (alone) q.settings.bloom = q.settings.local_exposure = q.settings.vignette = 0;  // they would spread what is off
            at(i, q);
            out.push_back(std::move(q));
        }
        return out;
    };
    check_exactly(name + ", fast", shots(render::Mode::fast, false), false);
    check_exactly(name + ", radiance, direct light alone", shots(render::Mode::radiance, true), true);
    if (std::getenv("AETHER_LONG")) return check_among_others(name + ", radiance, whole picture", shots(render::Mode::radiance, false));  // minutes, and chance has a say
    static std::once_flag told;
    std::call_once(told, [] {
        std::puts("Left out: the whole picture in radiance mode, eight films with the lamp memory against eight without. AETHER_LONG=1 render_tests -sf=\"*lamp_memory_test*\" draws them (docs/architecture/validation.md, Many lamps behind walls).");
    });
}
// Everything rests for longer than a tile remembers, then something happens.
constexpr int kSettled = 45;
float way(int i, int from, int pictures) { return std::clamp(static_cast<float>(i - from) / static_cast<float>(pictures), 0.0f, 1.0f); }
}  // namespace

TEST_CASE("lamps that walls hide are left out without losing light, at rest and under way") {
    if (!device().has(rhi::Capability::ray_query)) return;
    Stage s;
    hall(s);
    const auto scene = s.extract();
    // At rest: the average of many pictures.
    const auto shot = [&](render::Renderer& r) {
        render::RenderRequest q{.scene = scene, .camera = kHall, .width = kWidth, .height = kHeight, .frames = 96, .ev100 = 6, .buffers = {Buffer::direct}};
        q.settings.shadows = render::Shadows::rays;
        return std::move(ok(r.render(q)).images[0]);
    };
    const auto found = shot(*fresh("")), expected = shot(*fresh("every_lamp"));
    double total = 0, total_expected = 0, worst = 0;
    std::size_t differing = 0;
    for (std::uint32_t y = 0; y < kHeight; ++y)
        for (std::uint32_t x = 0; x < kWidth; ++x) {
            const double a = static_cast<double>(pixel(found, x, y).y), b = static_cast<double>(pixel(expected, x, y).y);
            total += a, total_expected += b;
            if (std::fabs(a - b) > 0.01 * b + 1e-4) ++differing, worst = std::max(worst, std::fabs(a - b));
        }
    MESSAGE("at rest: mean ", total / (kWidth * kHeight), ", every lamp ", total_expected / (kWidth * kHeight), ", pixels off: ", differing, ", worst by ", worst);
    CHECK(relative(total, total_expected) < 0.001);
    CHECK(differing < 20);

    check_film("turning about", 80, [&](int i, render::LiveRequest& q) {
        q.scene = scene;
        const float yaw = 2.5f * std::sin(static_cast<float>(i) * 0.03f);
        q.camera = look({0.5f, 1.7f, 1.5f}, {0.5f + 6 * std::sin(yaw), 1, 1.5f - 6 * std::cos(yaw)}, 55);
    });
}

TEST_CASE("fewer lamps than the memory is taken up for are asked as ever, and it comes and goes with their number") {
    if (!device().has(rhi::Capability::ray_query)) return;
    const std::uint32_t start = render::RendererDesc{}.remember_lamps_from;
    REQUIRE(start > 8);
    // The hall with its seven lamps, and others in the closed rooms beside it, up to one less than the start. The last one shines in the hall.
    Stage s;
    hall(s);
    box(s, -0.2f, 1.5f, 2.2f, 1.6f, 3, 0.3f);
    for (std::uint32_t i = 7; i + 1 < start; ++i) lamp(s, i % 2 != 0 ? 11.0f : -11.0f, 1, -2 + 0.4f * static_cast<float>(i - 7), 100);
    const auto few = s.extract(1);
    lamp(s, -1.5f, 1.4f, 2, 900);
    const auto enough = s.extract(2);

    // What a renderer holds, in a device of its own: with too few lamps not a byte more than one that never takes the memory up, also after they were enough.
    struct Seen {
        std::vector<Film> films;
        std::vector<std::uint64_t> bytes;
    };
    const auto draw = [&](std::uint32_t from) {
        Seen out;
        auto own = ok(rhi::Device::create({}));
        auto r = ok(render::Renderer::create(own, {.shaders = AETHER_SHADER_DIR, .remember_lamps_from = from}));
        for (const auto& scene : {few, enough, few}) {
            Film film;
            for (int i = 0; i < 6; ++i)
                append(film, ok(r->live({.scene = scene, .camera = look({0.05f * static_cast<float>(i), 1.7f, 6}, {0, 0.3f, -0.5f}, 55), .width = kWidth, .height = kHeight, .ev100 = 6, .cut = i == 0, .read_back = true})));
            append(film, ok(r->finish_live()));
            ok(own.wait_idle());
            const auto m = own.memory();
            out.films.push_back(std::move(film));
            out.bytes.push_back(m[rhi::MemoryCategory::render_target].bytes + m[rhi::MemoryCategory::general].bytes);
        }
        return out;
    };
    const auto same = [](const Film& a, const Film& b) { return a.size() == 6 && std::ranges::equal(a, b, [](const render::Pixels& x, const render::Pixels& y) { return x.rgba == y.rgba; }); };
    const Seen engine = draw(start), never = draw(~0u);
    MESSAGE("bytes with ", start - 1, ", ", start, " and ", start - 1, " lamps: ", engine.bytes[0], " ", engine.bytes[1], " ", engine.bytes[2], "; never taken up: ", never.bytes[0], " ", never.bytes[1], " ", never.bytes[2]);
    CHECK(same(engine.films[0], never.films[0]));
    CHECK(same(engine.films[2], never.films[2]));
    CHECK(engine.bytes[0] == never.bytes[0]);
    CHECK(engine.bytes[2] == never.bytes[2]);
    CHECK(engine.bytes[1] >= never.bytes[1] + std::uint64_t{4} * kWidth * kHeight);

    // Under way: enough while the camera walks past the pillar, one too few, and enough again on the way back.
    starts_from = start;
    check_film("the lamps become enough, too few and enough again", 150, [&](int i, render::LiveRequest& q) {
        q.scene = (i >= 15 && i < 80) || i >= 95 ? enough : few;
        q.camera = look({-2.5f + 5.5f * (way(i, 20, 55) - way(i, 98, 45)), 1.7f, 6}, {0, 0.3f, -0.5f}, 55);
    });
    starts_from = 5;
}

TEST_CASE("the camera walks past a pillar that hid a strip of light") {
    if (!device().has(rhi::Capability::ray_query)) return;
    Stage s;
    hall(s);
    box(s, -0.2f, 1.5f, 2.2f, 1.6f, 3, 0.3f);  // before the light that falls through the gap; nothing moves but the camera
    const auto scene = s.extract();
    check_film("a pillar is passed", kSettled + 70, [&](int i, render::LiveRequest& q) {  // 5 m/s
        q.scene = scene;
        q.camera = look({-2.5f + 5.5f * way(i, kSettled, 66), 1.7f, 6}, {0, 0.3f, -0.5f}, 55);
    });
}

// It lies under everything, throws no shadow and counts as moved, though each place on it is where another was: what tiles know stays true.
TEST_CASE("a ground follows the eye in steps") {
    if (!device().has(rhi::Capability::ray_query)) return;
    Stage s;
    hall(s);
    box(s, -0.2f, 1.5f, 2.2f, 1.6f, 3, 0.3f);
    const EntityId ground = box(s, 0, 0.01f, 0, 60, 0.02f, 60);
    s.patch(ground, "MeshRenderer", R"({"cast_shadows":false})");
    const auto eye = [](int i) { return -2.5f + 5.5f * way(i, kSettled, 66); };
    std::vector<std::shared_ptr<const render::RenderScene>> scenes;
    for (int i = 0; i < kSettled + 70; ++i) {
        // A step of one metre takes two pictures, as the window shows what lies between two ticks.
        s.patch(ground, "Transform", std::format(R"({{"position":[{},0.01,0]}})", (std::round(eye(i)) + std::round(eye(std::max(i - 1, 0)))) / 2));
        scenes.push_back(s.extract(static_cast<std::uint64_t>(i)));
    }
    check_film("a ground follows the eye", static_cast<int>(scenes.size()), [&](int i, render::LiveRequest& q) {
        q.scene = scenes[static_cast<std::size_t>(i)];
        q.camera = look({eye(i), 1.7f, 6}, {0, 0.3f, -0.5f}, 55);
    });
}

TEST_CASE("something slides, turns and swings, with a shadow and without") {
    if (!device().has(rhi::Capability::ray_query)) return;
    for (const bool casts : {true, false}) {
        Stage s;
        hall(s);
        const EntityId plate = box(s, -3, 0.5f, 0, 2.5f, 0.1f, 2), card = box(s, -1.8f, 0.4f, 1.5f, 1, 0.8f, 0.05f);
        // A lamp in an open chest lights only what comes up above its rim: nothing in the hall but the card.
        lamp(s, -3.8f, 0.4f, 2, 1500);
        for (const float side : {-0.8f, 0.8f}) box(s, -3.8f + side, 0.45f, 2, 0.05f, 0.9f, 1.65f), box(s, -3.8f, 0.45f, 2 + side, 1.65f, 0.9f, 0.05f);
        for (const EntityId id : {plate, card}) s.patch(id, "MeshRenderer", casts ? R"({"cast_shadows":true})" : R"({"cast_shadows":false})");
        std::vector<std::shared_ptr<const render::RenderScene>> scenes;
        for (int i = 0; i < kSettled + 70; ++i) {
            // The plate goes through the strip of light, 6 m/s and then half a metre at a time. The card rises within its own plane, half a metre at a time as well
            // towards the end, and swings, up to 6 degrees a picture.
            const float x = i < kSettled + 30 ? -3 + 0.1f * static_cast<float>(std::max(i - kSettled, 0)) : 0.5f * std::floor(static_cast<float>(i - kSettled - 30) / 8);
            const float y = i < kSettled + 30 ? 0.4f + 0.9f * way(i, kSettled, 30) : std::min(1.3f + 0.5f * std::floor(static_cast<float>(i - kSettled - 30) / 12), 2.3f);
            const float half = -0.25f + (i < kSettled + 15 ? 0 : std::sin(static_cast<float>(i - kSettled - 15) * 0.1f) / 2);
            s.patch(plate, "Transform", std::format(R"({{"position":[{},0.5,0]}})", x));
            s.patch(card, "Transform", std::format(R"({{"position":[-1.8,{},1.5],"rotation":[0,{},0,{}]}})", y, std::sin(half), std::cos(half)));
            scenes.push_back(s.extract(static_cast<std::uint64_t>(i)));
        }
        check_film(casts ? "a plate slides and a card swings" : "a plate slides and a card swings, without shadows", static_cast<int>(scenes.size()),
                   [&](int i, render::LiveRequest& q) { q.scene = scenes[static_cast<std::size_t>(i)]; });
    }
}

TEST_CASE("light through a slit, a lattice and a keyhole is not missed") {
    if (!device().has(rhi::Capability::ray_query)) return;
    // Three walls side by side, each with a lamp of its own behind it, and boards before the openings.
    Stage s;
    floor_and_night(s, 20);
    const float x[3] = {-3.2f, 0, 3.2f};
    for (int k = 0; k < 3; ++k) {
        lamp(s, x[k], 1.4f, -2.2f, 4000);
        box(s, x[k] - 0.95f, 1.5f, -1, 1.3f, 3, 0.05f), box(s, x[k] + 0.95f, 1.5f, -1, 1.3f, 3, 0.05f);  // leave 60 cm in the middle
        box(s, x[k], 2.5f, -1, 0.6f, 1, 0.05f), box(s, x[k], 0.25f, -1, 0.6f, 0.5f, 0.05f);             // and there 1.5 m of height
        for (const float side : {-1.0f, 1.0f}) box(s, x[k] + side * 1.6f, 1.5f, -2, 0.05f, 3, 2);
        box(s, x[k], 1.5f, -3, 3.2f, 3, 0.05f), box(s, x[k], 3, -2, 3.2f, 0.05f, 2.1f);
    }
    for (const float side : {-1.0f, 1.0f}) box(s, x[0] + side * 0.1525f, 1.25f, -1, 0.295f, 1.5f, 0.05f);  // a slit of 1 cm
    for (int bar = 0; bar < 15; ++bar) box(s, x[1] - 0.28f + 0.04f * static_cast<float>(bar), 1.25f, -1, 0.02f, 1.5f, 0.05f);  // bars of 2 cm, 2 cm apart
    for (int bar = 0; bar < 15; ++bar) box(s, x[1], 0.55f + 0.1f * static_cast<float>(bar), -1, 0.6f, 0.02f, 0.05f);
    for (const float side : {-1.0f, 1.0f}) box(s, x[2] + side * 0.16f, 1.25f, -1, 0.28f, 1.5f, 0.05f), box(s, x[2], 1.25f + side * 0.385f, -1, 0.04f, 0.73f, 0.05f);  // a hole of 4 cm
    const EntityId board = box(s, 0, 1.25f, -0.9f, 9, 1.6f, 0.04f);
    lamp(s, 0, 2.6f, 4, 30), lamp(s, 9, 2, -9, 500);  // and two more, for enough lamps
    const auto camera = look({0, 3.4f, 4.2f}, {0, 0, 0.6f}, 60);
    std::vector<std::shared_ptr<const render::RenderScene>> scenes;
    for (int i = 0; i < kSettled + 45; ++i) {
        s.patch(board, "Transform", std::format(R"({{"position":[0,{},-0.9]}})", 1.25f + 2.2f * way(i, kSettled, 12)));
        scenes.push_back(s.extract(static_cast<std::uint64_t>(i)));
    }
    const auto shot = [&](render::Renderer& r) {
        render::RenderRequest q{.scene = scenes.back(), .camera = camera, .width = kWidth, .height = kHeight, .frames = 128, .ev100 = 6, .buffers = {Buffer::direct}};
        q.settings.shadows = render::Shadows::rays;
        return std::move(ok(r.render(q)).images[0]);
    };
    const auto found = shot(*fresh("")), expected = shot(*fresh("every_lamp"));
    std::size_t differing = 0, lit = 0;
    double total = 0, total_expected = 0;
    for (std::uint32_t y = 0; y < kHeight; ++y)
        for (std::uint32_t i = 0; i < kWidth; ++i) {
            const double a = static_cast<double>(pixel(found, i, y).y), b = static_cast<double>(pixel(expected, i, y).y);
            total += a, total_expected += b;
            lit += b > 0.5 ? 1u : 0u;
            differing += std::fabs(a - b) > 0.01 * b + 1e-4 ? 1u : 0u;
        }
    MESSAGE("at rest: ", lit, " pixels lit, ", differing, " differ, light ", total / total_expected);
    CHECK(relative(total, total_expected) < 0.001);
    CHECK(differing < 20);
    check_film("a board goes from the slit, the lattice and the keyhole", static_cast<int>(scenes.size()), [&](int i, render::LiveRequest& q) {
        q.scene = scenes[static_cast<std::size_t>(i)];
        q.camera = camera;
    });
}

TEST_CASE("a lamp comes out, is lit, comes to be, reaches further, or is carried") {
    if (!device().has(rhi::Capability::ray_query)) return;
    const auto film = [](const char* name, int count, const std::function<EntityId(Stage&)>& first, const std::function<void(Stage&, EntityId, int)>& change) {
        Stage s;
        hall(s);
        const EntityId one = first(s);
        std::vector<std::shared_ptr<const render::RenderScene>> scenes;
        for (int i = 0; i < count; ++i) {
            change(s, one, i);
            scenes.push_back(s.extract(static_cast<std::uint64_t>(i)));
        }
        check_film(name, count, [&](int i, render::LiveRequest& q) { q.scene = scenes[static_cast<std::size_t>(i)]; });
    };
    film("a lamp comes over the wall", kSettled + 40, [](Stage& s) { return lamp(s, -1, 1, -3, 4000); }, [](Stage& s, EntityId id, int i) {
        const float t = way(i, kSettled, 20);
        s.patch(id, "Transform", std::format(R"({{"position":[-1,{},{}]}})", 1 + 3.8f * std::min(t * 2, 1.0f), -3 + 4 * t));
    });
    film("a lamp is lit", kSettled + 12, [](Stage& s) { return lamp(s, -1.5f, 1.4f, 2, 0); }, [](Stage& s, EntityId id, int i) {
        if (i == kSettled) s.patch(id, "PointLight", R"({"lumens":1500})");
    });
    film("one lamp goes, another comes", kSettled + 12, [](Stage& s) { return lamp(s, 10.5f, 1, 1, 900); }, [](Stage& s, EntityId id, int i) {
        if (i == kSettled) ok(s.world.destroy(id)), lamp(s, -1.5f, 1.4f, 2, 1500);
    });
    film("a lamp reaches further", kSettled + 12, [](Stage& s) { return lamp(s, -1.5f, 3.5f, 1, 3000, 2); }, [](Stage& s, EntityId id, int i) {
        if (i == kSettled) s.patch(id, "PointLight", R"({"range":30})");
    });
    film("a lamp is carried through the hall, behind the wall and back", 110, [](Stage& s) { return lamp(s, -4, 1.3f, 1, 800); }, [](Stage& s, EntityId id, int i) {
        const float t = static_cast<float>(i) / 109;
        s.patch(id, "Transform", std::format(R"({{"position":[{},1.3,{}]}})", -4 + 8 * t, 1 - 5 * std::sin(3.14159f * t)));
    });
}

TEST_CASE("painted spots turn into view among distant and backward lamps") {
    if (!device().has(rhi::Capability::ray_query)) return;
    Stage s;
    floor_and_night(s, 20);
    const auto bank = [&](bool on) {
        auto copy = std::make_shared<render::RenderScene>(*s.extract(on ? 1u : 0u));
        for (std::uint32_t i = 0; i < 16; ++i) {
            const float x = i < 10 ? -2.5f + 0.7f * static_cast<float>(i) : 60.0f;
            // Eight change together, more than a tile can ask for outright.
            // Two stay turned away, six never reach the visible floor.
            const float y = on && i < 8 ? -1.0f : 1.0f;
            copy->lights.push_back({.entity = {100 + i}, .type = render::LightType::spot, .position = {x, 2.5f, 0}, .direction = {0, y, 0},
                                    .right = {-2, 1.3f, 0}, .up = {0.9f, 1, 0}, .intensity = 600, .range = 3.5f, .cos_outer = 0.92f,
                                    .half_width = 1, .half_height = 1});
        }
        return copy;
    };
    const auto away = bank(false), toward = bank(true);
    Shots shots;
    for (int i = 0; i < 20; ++i)
        shots.push_back({.scene = i < 8 ? away : toward, .camera = look({0, 4, 3}, {0, 0, 0}, 55), .width = 320, .height = 180, .ev100 = 6,
                         .settings = {.shadows = render::Shadows::rays, .bloom = 0, .local_exposure = 0, .vignette = 0},
                         .cut = i == 0, .read_back = true});
    check_exactly("painted spotlight discovery", shots, true);
}

TEST_CASE("something that hid a lamp goes, changes its shape or lets light through") {
    if (!device().has(rhi::Capability::ray_query)) return;
    const auto film = [](const char* name, const std::function<void(Stage&, EntityId)>& change) {
        Stage s;
        hall(s);
        lamp(s, -1.5f, 1.2f, 1.2f, 1500);
        const EntityId shade = box(s, -1.5f, 1, 1.9f, 1.6f, 2, 0.2f);
        s.patch(box(s, -8, 0.2f, 4, 0.2f, 0.4f, 0.2f), "Material", R"({"alpha_mode":"blend","opacity":0.5})");  // the renderer starts anew with the first thing in a world that is clear
        std::vector<std::shared_ptr<const render::RenderScene>> scenes;
        for (int i = 0; i < kSettled + 12; ++i) {
            if (i == kSettled) change(s, shade);
            scenes.push_back(s.extract(static_cast<std::uint64_t>(i)));
        }
        check_film(name, static_cast<int>(scenes.size()), [&](int i, render::LiveRequest& q) { q.scene = scenes[static_cast<std::size_t>(i)]; });
    };
    film("a board is taken away", [](Stage& s, EntityId id) { ok(s.world.destroy(id)); });
    film("a board gets other triangles", [](Stage& s, EntityId id) { s.patch(id, "MeshRenderer", R"({"mesh":"asset:sphere"})"); });
    film("a board throws no shadow any more", [](Stage& s, EntityId id) { s.patch(id, "MeshRenderer", R"({"cast_shadows":false})"); });
    film("a board is seen by the camera alone", [](Stage& s, EntityId id) { s.patch(id, "MeshRenderer", R"({"light_visible":false})"); });
    film("a board becomes clear", [](Stage& s, EntityId id) { s.patch(id, "Material", R"({"alpha_mode":"blend","opacity":0.1})"); });
}

namespace {
constexpr float kDoorway = 1.6f, kWall = 3;
// Five rooms of 10 x 10 m without a ceiling, 0 1 2 in a row and 3 4 beside 0 1, with a doorway between neighbours and eight lamps in each (one has seven).
// All lamps reach all rooms, and walls hide most of them.
void dungeon(Stage& s) {
    s.add({{"SkyLight", R"({"intensity":0})"}});
    box(s, 15, -0.1f, 10, 30, 0.2f, 20);
    const auto wall = [&](float x, float z, bool along_x, bool doorway) {  // 10 m from x, z
        const auto part = [&](float from, float to, float bottom, float top) {
            const float m = (from + to) / 2, l = to - from, y = (bottom + top) / 2, h = top - bottom;
            along_x ? box(s, x + m, y, z, l, h, 0.4f) : box(s, x, y, z + m, 0.4f, h, l);
        };
        if (!doorway) return part(0, 10, 0, kWall);
        part(0, 5 - kDoorway / 2, 0, kWall), part(5 + kDoorway / 2, 10, 0, kWall), part(5 - kDoorway / 2, 5 + kDoorway / 2, 2.2f, kWall);
    };
    for (const auto& [x, z, along_x, doorway] : {std::tuple{0.0f, 0.0f, true, false}, {10.0f, 0.0f, true, false}, {20.0f, 0.0f, true, false}, {0.0f, 10.0f, true, true}, {10.0f, 10.0f, true, true},
                                                 {20.0f, 10.0f, true, false}, {0.0f, 20.0f, true, false}, {10.0f, 20.0f, true, false}, {0.0f, 0.0f, false, false}, {10.0f, 0.0f, false, true},
                                                 {20.0f, 0.0f, false, true}, {30.0f, 0.0f, false, false}, {0.0f, 10.0f, false, false}, {10.0f, 10.0f, false, true}, {20.0f, 10.0f, false, false}})
        wall(x, z, along_x, doorway);
    int lamps = 0;
    for (const auto& [x, z] : {std::pair{0.0f, 0.0f}, {10.0f, 0.0f}, {20.0f, 0.0f}, {0.0f, 10.0f}, {10.0f, 10.0f}}) {
        for (const float px : {3.0f, 7.0f})
            for (const float pz : {3.0f, 7.0f}) box(s, x + px, 1.5f, z + pz, 0.5f, 3, 0.5f);
        for (const auto& [lx, ly, lz] : {std::tuple{0.45f, 2.0f, 2.0f}, {0.45f, 2.0f, 8.0f}, {9.55f, 2.0f, 2.0f}, {9.55f, 2.0f, 8.0f}, {2.0f, 2.0f, 0.45f}, {8.0f, 2.0f, 9.55f}, {3.0f, 1.2f, 5.2f}, {7.2f, 1.2f, 4.6f}})
            if (++lamps < 40) s.add({{"PointLight", R"({"lumens":350,"range":23.6,"source_radius":0.01})"}, {"Transform", std::format(R"({{"position":[{},{},{}]}})", x + lx, ly, z + lz)}});
    }
}
// The door between 0 and 1 after `open` of its quarter turn into room 1, about its hinge at 10, 4.2.
void turn_door(Stage& s, EntityId door, float open) {
    const float a = open * 1.5707963f;
    s.patch(door, "Transform", std::format(R"({{"position":[{},1.1,{}],"rotation":[0,{},0,{}],"scale":[0.12,2.2,1.6]}})", 10 + 0.8f * std::sin(a), 4.2f + 0.8f * std::cos(a), std::sin(a / 2), std::cos(a / 2)));
}
const render::RenderCamera kInside = look({18.6f, 1.65f, 8.4f}, {12, 1.1f, 3.4f}, 60), kAbove = look({15, 13, 14.5f}, {14, 0, 6}, 50);
}  // namespace

TEST_CASE("a dungeon of five rooms with 39 lamps: a door opens, closes and opens again") {
    if (!device().has(rhi::Capability::ray_query)) return;
    Stage s;
    dungeon(s);
    const EntityId door = box(s, 0, 0, 0, 1, 1, 1);
    std::vector<std::shared_ptr<const render::RenderScene>> scenes;
    for (int i = 0; i < 175; ++i) {  // in half a second each
        turn_door(s, door, way(i, kSettled, 30) - way(i, 80, 15) + way(i, 140, 30));
        scenes.push_back(s.extract(static_cast<std::uint64_t>(i)));
    }
    for (const auto& [name, camera] : {std::pair{"the door, inside", kInside}, {"the door, from above", kAbove}})
        check_film(name, static_cast<int>(scenes.size()), [&](int i, render::LiveRequest& q) { q.scene = scenes[static_cast<std::size_t>(i)], q.camera = camera, q.ev100 = 1; });
}

TEST_CASE("a dungeon of five rooms with 39 lamps: somebody stands, then runs") {
    if (!device().has(rhi::Capability::ray_query)) return;
    Stage s;
    dungeon(s);
    const EntityId door = box(s, 0, 0, 0, 1, 1, 1);
    turn_door(s, door, 0);
    // From above a figure's shadow is narrower than the tiles that ask each other, so there it is a cart of 2 m.
    for (const auto& [name, camera, wide] : {std::tuple{"the runner, inside", kInside, 0.4f}, {"a cart, from above", kAbove, 2.0f}}) {
        const EntityId body = box(s, 12, 0.9f, 5, 0.4f, 1.8f, wide);
        std::vector<std::shared_ptr<const render::RenderScene>> scenes;
        for (int i = 0; i < 110; ++i) {  // 5 m/s
            s.patch(body, "Transform", std::format(R"({{"position":[{},0.9,5]}})", 12 + 5.0f / 60 * std::max(static_cast<float>(i - kSettled), 0.0f)));
            scenes.push_back(s.extract(static_cast<std::uint64_t>(i)));
        }
        check_film(name, static_cast<int>(scenes.size()), [&](int i, render::LiveRequest& q) { q.scene = scenes[static_cast<std::size_t>(i)], q.camera = camera, q.ev100 = 1; });
        ok(s.world.destroy(body));
    }
}

TEST_CASE("a dungeon of five rooms with 39 lamps: the camera walks, cuts to another room, and its picture grows") {
    if (!device().has(rhi::Capability::ray_query)) return;
    Stage s;
    dungeon(s);
    const auto scene = s.extract();
    check_film("walking from room to room", 120, [&](int i, render::LiveRequest& q) {  // 5 m/s, past pillars and through a doorway
        const float x = 14 + 5.0f / 60 * static_cast<float>(i);
        q.scene = scene, q.ev100 = 1, q.camera = look({x, 1.65f, 5}, {x + 4, 1.2f, 5 + 3 * std::sin(static_cast<float>(i) * 0.05f)}, 60);
    });
    // Without a cut being told: a picture of another place, and then one of another size.
    check_film("another room, then another size", 60, [&](int i, render::LiveRequest& q) {
        q.scene = scene, q.ev100 = 1, q.camera = i < 30 ? kInside : look({5, 1.65f, 19}, {5, 1, 12}, 60);
        if (i >= 45) q.width = 800, q.height = 450;
    });
}

namespace {
// A board of 1 x 2 m that hangs on one joint, as a figure would.
const std::shared_ptr<const render::Mesh>& board_mesh() {
    static const auto mesh = [] {
        render::MeshData m;
        for (int axis = 0; axis < 3; ++axis)
            for (const float side : {-1.0f, 1.0f}) {
                const auto first = static_cast<std::uint32_t>(m.positions.size());
                for (const auto& [u, v] : {std::pair{-1.0f, -1.0f}, {1.0f, -1.0f}, {1.0f, 1.0f}, {-1.0f, 1.0f}}) {
                    float p[3] = {}, n[3] = {};
                    p[axis] = side, p[(axis + 1) % 3] = u * side, p[(axis + 2) % 3] = v, n[axis] = side;
                    m.positions.push_back({p[0] * 0.5f, p[1] + 1, p[2] * 0.1f});
                    m.normals.push_back({n[0], n[1], n[2]});
                    m.uvs.push_back({(u + 1) / 2, (v + 1) / 2});
                    m.skin.push_back(render::skin_vertex({0, 0, 0, 0}, {1, 0, 0, 0}));
                }
                for (const std::uint32_t k : {0u, 1u, 2u, 0u, 2u, 3u}) m.indices.push_back(first + k);
            }
        return ok(render::Mesh::create("board on a joint", std::move(m)));
    }();
    return mesh;
}
void add_board(render::RenderScene& s, Mat4 joint, Mat4 before, Mat4 stands, std::uint64_t number, std::uint64_t pose) {
    const auto known = std::ranges::find(s.meshes, board_mesh());
    const auto mesh = static_cast<std::uint32_t>(known - s.meshes.begin());
    if (known == s.meshes.end()) s.meshes.push_back(board_mesh());
    s.materials.push_back({.base_color = {0.4f, 0.4f, 0.4f}, .roughness = 0.7f});
    render::RenderFigure f{.entity = {5000 + number}, .pose = pose, .transform = stands, .previous_transform = stands};
    f.parts.push_back({.entity = {6000 + number}, .mesh = mesh, .first_joint = 0, .visible = true});
    f.joints = {joint}, f.previous_joints = {before};
    s.instances.push_back({.entity = {6000 + number}, .mesh = mesh, .part = 0, .material = static_cast<std::uint32_t>(s.materials.size() - 1), .figure = static_cast<std::uint32_t>(s.figures.size()),
                           .transform = stands, .previous_transform = stands, .bounds = render::transform_bounds(stands * joint, board_mesh()->bounds())});
    s.figures.push_back(std::move(f));
}
}  // namespace

TEST_CASE("a figure that hid a lamp bends away") {
    if (!device().has(rhi::Capability::ray_query)) return;
    Stage s;
    hall(s);
    lamp(s, -1.5f, 1.2f, 1.2f, 1500);
    std::vector<std::shared_ptr<const render::RenderScene>> scenes;
    const auto joint = [](int i) { return compose({1.6f * way(i, kSettled, 20), 0, 0}, quat_from_euler(0, 0, -0.9f * way(i, kSettled, 20)), {1, 1, 1}); };
    for (int i = 0; i < kSettled + 35; ++i) {
        auto scene = std::make_shared<render::RenderScene>(*s.extract(static_cast<std::uint64_t>(i)));
        add_board(*scene, joint(i), joint(std::max(i - 1, 0)), compose({-1.5f, 0, 1.9f}, {}, {1, 1, 1}), 0, i <= kSettled ? 1 : static_cast<std::uint64_t>(i));
        scenes.push_back(std::move(scene));
    }
    check_film("a figure bends away", static_cast<int>(scenes.size()), [&](int i, render::LiveRequest& q) { q.scene = scenes[static_cast<std::size_t>(i)]; });
}
