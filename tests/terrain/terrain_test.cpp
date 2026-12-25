#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>

#include "aether/terrain/terrain.h"

using namespace aether;
using namespace aether::terrain;

namespace {

std::vector<Material> materials() {
    return {{.name = "soil", .color = {0.3f, 0.2f, 0.1f}, .color2 = {0.35f, 0.25f, 0.12f}},
            {.name = "grass", .color = {0.1f, 0.4f, 0.1f}, .color2 = {0.15f, 0.5f, 0.1f}},
            {.name = "rock", .color = {0.4f, 0.4f, 0.4f}, .color2 = {0.3f, 0.3f, 0.3f}}};
}

Stroke stroke(const std::string& json) {
    static const std::vector<Material> known = materials();
    auto parsed = parse_json(json);
    REQUIRE_MESSAGE(parsed, json);
    auto made = parse_stroke(*parsed, known, 5, "stroke");
    REQUIRE_MESSAGE(made, json << ": " << (made ? "" : made.error().front().path + " " + made.error().front().message));
    return *made;
}

Field board(float side = 32, float high = 16, float cell = 0.5f) {
    auto made = Field::create({.min = {0, -4, 0}, .max = {side, high - 4, side}, .cell = cell}, materials());
    REQUIRE(made);
    return std::move(*made);
}

std::vector<Stroke> scene() {
    return {
        stroke(R"({"op":"add","material":"soil","shape":{"kind":"ground","from":[0,0],"to":[32,32],"height":0,"relief":0.6,"scale":9}})"),
        stroke(R"({"op":"add","material":"rock","rough":0.4,"shape":{"kind":"hill","center":[9,-1,9],"radius":7,"height":7,"plateau":0.3}})"),
        stroke(R"({"op":"subtract","rough":0.2,"shape":{"kind":"path","points":[[2,1.5,9],[9,1.5,9],[16,1.5,12]],"radius":1.8,"flat":true}})"),
        stroke(R"({"op":"add","material":"rock","shape":{"kind":"prism","points":[[20,20],[28,21],[27,28],[19,27]],"bottom":-1,"top":2.5,"batter":0.2,"round":0.3}})"),
        stroke(R"({"op":"subtract","shape":{"kind":"trench","points":[[0,-1,24],[14,-1.5,22],[32,-1,16]],"width":2,"flare":0.5}})"),
        stroke(R"({"op":"paint","material":"grass","shape":{"kind":"box","min":[0,-4,0],"max":[32,12,16]}})"),
        stroke(R"({"op":"smooth","strength":0.8,"shape":{"kind":"sphere","center":[14,0,22],"radius":4}})"),
        stroke(R"({"op":"flatten","material":"soil","blend":2,"shape":{"kind":"box","min":[12,0,2],"max":[18,1,8]}})"),
        stroke(R"({"op":"add","material":"grass","tag":"mound","shape":{"kind":"sphere","center":[24,1,7],"radius":3}})"),
        stroke(R"({"op":"erase","tag":"mound","shape":{"kind":"box","min":[23,-4,0],"max":[25,12,32]}})"),
    };
}

std::vector<std::uint32_t> all(const Field& f) {
    const auto n = f.pieces();
    std::vector<std::uint32_t> out(n[0] * n[1] * n[2]);
    for (std::uint32_t i = 0; i < out.size(); ++i) out[i] = i;
    return out;
}

bool same_piece(const Piece& a, const Piece& b) {
    return a.positions == b.positions && a.normals == b.normals && a.colors == b.colors && a.indices == b.indices;
}

using Point = std::array<std::uint32_t, 3>;
Point bits(const Vec3& v) {
    Point out{};
    std::memcpy(out.data(), &v, sizeof v);
    return out;
}

}  // namespace

TEST_CASE("the same strokes give the same voxels, however they arrive and on however many threads") {
    const std::vector<Stroke> strokes = scene();
    Field once = board();
    once.set(strokes, nullptr);
    JobSystem jobs(7);
    Field threaded = board();
    threaded.set(strokes, &jobs);
    CHECK(once.hash() == threaded.hash());

    Field stepwise = board();
    for (std::size_t n = 1; n <= strokes.size(); ++n) {
        stepwise.set({strokes.begin(), strokes.begin() + static_cast<std::ptrdiff_t>(n)}, &jobs);
        Field fresh = board();
        fresh.set({strokes.begin(), strokes.begin() + static_cast<std::ptrdiff_t>(n)}, &jobs);
        CHECK_MESSAGE(stepwise.hash() == fresh.hash(), "after stroke " << n);
    }
    // Taking the latest ones away again.
    for (std::size_t n = strokes.size(); n-- > 4;) {
        stepwise.set({strokes.begin(), strokes.begin() + static_cast<std::ptrdiff_t>(n)}, &jobs);
        Field fresh = board();
        fresh.set({strokes.begin(), strokes.begin() + static_cast<std::ptrdiff_t>(n)}, &jobs);
        CHECK_MESSAGE(stepwise.hash() == fresh.hash(), "back to " << n);
    }
    // And changes in the middle of the list.
    for (std::size_t gone = 0; gone < strokes.size(); ++gone) {
        std::vector<Stroke> without = strokes;
        without.erase(without.begin() + static_cast<std::ptrdiff_t>(gone));
        Field changed = board();
        changed.set(strokes, &jobs);
        changed.set(without, &jobs);
        Field fresh = board();
        fresh.set(without, &jobs);
        CHECK_MESSAGE(changed.hash() == fresh.hash(), "without stroke " << gone);
    }
}

TEST_CASE("a list longer than the undo keeps is the same built at once, in halves and undone") {
    std::vector<Stroke> strokes = scene();
    for (int i = 0; i < 80; ++i) {
        const std::string at = std::to_string(3 + i * 7 % 26) + ",1," + std::to_string(3 + i * 11 % 26);
        const char* op = i % 13 == 5 ? "smooth" : i % 3 == 0 ? "subtract" : "add";
        strokes.push_back(stroke(std::string(R"({"op":")") + op + R"(","material":"rock","shape":{"kind":"sphere","radius":1.5,"center":[)" + at + "]}}"));
        if (i % 29 == 17) strokes.push_back(stroke(R"({"op":"erase","shape":{"kind":"sphere","radius":3,"center":[)" + at + "]}}"));
    }
    JobSystem jobs;
    Field once = board(), halves = board();
    once.set(strokes, &jobs);
    halves.set({strokes.begin(), strokes.begin() + 20}, &jobs);
    halves.set(strokes, &jobs);
    CHECK(once.hash() == halves.hash());
    for (const std::size_t n : {strokes.size() - 1, strokes.size() - 20, std::size_t{12}}) {
        const std::vector<Stroke> less{strokes.begin(), strokes.begin() + static_cast<std::ptrdiff_t>(n)};
        once.set(less, &jobs);
        Field fresh = board();
        fresh.set(less, &jobs);
        CHECK_MESSAGE(once.hash() == fresh.hash(), "back to " << n);
    }
}

TEST_CASE("the pieces together are one closed surface, with the same vertices and normals on their borders") {
    Field f = board();
    f.set(scene(), nullptr);
    std::map<Point, Point> normals;
    std::map<std::pair<Point, Point>, int> edges;
    std::size_t triangles = 0, shared = 0, facing = 0;
    for (const std::uint32_t piece : all(f)) {
        const Piece m = f.mesh(piece);
        std::size_t grouped = 0;
        for (const Piece::Group& g : m.groups) grouped += g.count;
        CHECK(grouped == m.indices.size());
        for (std::size_t i = 0; i < m.positions.size(); ++i) {
            const auto [at, added] = normals.emplace(bits(m.positions[i]), bits(m.normals[i]));
            if (!added) {
                ++shared;
                CHECK(at->second == bits(m.normals[i]));
            }
        }
        for (std::size_t i = 0; i < m.indices.size(); i += 3) {
            const Vec3 a = m.positions[m.indices[i]], b = m.positions[m.indices[i + 1]], c = m.positions[m.indices[i + 2]];
            const Vec3 u{b.x - a.x, b.y - a.y, b.z - a.z}, v{c.x - a.x, c.y - a.y, c.z - a.z};
            const Vec3 n{u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x};
            const Vec3 given = m.normals[m.indices[i]];
            facing += n.x * given.x + n.y * given.y + n.z * given.z > 0 ? 1u : 0u;
            ++triangles;
            for (int k = 0; k < 3; ++k) {
                const Point from = bits(m.positions[m.indices[i + static_cast<std::size_t>(k)]]);
                const Point to = bits(m.positions[m.indices[i + static_cast<std::size_t>((k + 1) % 3)]]);
                ++edges[{from, to}];
            }
        }
    }
    CHECK(triangles > 10000);
    CHECK(shared > 100);
    CHECK(facing > triangles * 99 / 100);  // counterclockwise seen from the air
    std::size_t open = 0;
    for (const auto& [edge, count] : edges) {
        const auto back = edges.find({edge.second, edge.first});
        if (back == edges.end() || back->second != count) ++open;
    }
    CHECK(open == 0);
}

TEST_CASE("a stroke changes the pieces it says and no others") {
    Field f = board(64);
    std::vector<Stroke> strokes = scene();
    f.set(strokes, nullptr);
    std::vector<Piece> was;
    for (const std::uint32_t p : all(f)) was.push_back(f.mesh(p));
    for (const std::string& shape : {std::string(R"({"kind":"sphere","center":[16,0,16],"radius":2})"), std::string(R"({"kind":"sphere","center":[30,0,28],"radius":3})")}) {
        strokes.push_back(stroke(R"({"op":"subtract","shape":)" + shape + "}"));
        const std::vector<std::uint32_t> dirty = f.set(strokes, nullptr);
        CHECK(!dirty.empty());
        CHECK(dirty.size() <= 8);
        for (const std::uint32_t p : all(f)) {
            const Piece now = f.mesh(p);
            if (std::ranges::find(dirty, p) == dirty.end()) CHECK_MESSAGE(same_piece(now, was[p]), "piece " << p);
            was[p] = now;
        }
    }
}

TEST_CASE("caves and overhangs: several floors in one column, and rays that go in") {
    Field f = board();
    f.set({stroke(R"({"op":"add","material":"soil","shape":{"kind":"box","min":[0,-4,0],"max":[32,0,32]}})"),
           stroke(R"({"op":"add","material":"rock","shape":{"kind":"box","min":[4,0,4],"max":[14,6,14]}})"),
           stroke(R"({"op":"subtract","shape":{"kind":"box","min":[3,0,6],"max":[15,3,12]}})")},
          nullptr);
    const std::vector<float> floors = f.surfaces(9, 9);
    REQUIRE(floors.size() == 2);
    CHECK(floors[0] == doctest::Approx(6).epsilon(0.03));
    CHECK(floors[1] == doctest::Approx(0).epsilon(0.2));
    CHECK(f.height_below({9, 2, 9}).value() == floors[1]);
    CHECK(f.height_below({9, 20, 9}).value() == floors[0]);
    CHECK_FALSE(f.height_below({9, -2, 9}).has_value());
    CHECK(f.solid({9, 4, 9}));
    CHECK_FALSE(f.solid({9, 1.5f, 9}));
    CHECK(f.material_at({9, 5.8f, 9}) == 2);
    const auto up = f.ray({9, 1.5f, 9}, {0, 1, 0}, 20);
    REQUIRE(up);
    CHECK(up->point.y == doctest::Approx(3).epsilon(0.05));
    CHECK(up->normal.y < -0.9f);
    const auto down = f.ray({20, 10, 20}, {0, -1, 0}, 20);
    REQUIRE(down);
    CHECK(down->distance == doctest::Approx(10).epsilon(0.03));
    CHECK_FALSE(f.ray({20, 10, 20}, {0, 1, 0}, 20));
    CHECK(f.surfaces(-3, 9).empty());
    CHECK_FALSE(f.solid({std::nanf(""), 0, 0}));
}

TEST_CASE("game code asks from many threads, while a copy of the field is changed") {
    Field f = board();
    f.set(scene(), nullptr);
    const std::uint64_t was = f.hash();
    std::vector<Vec3> points;
    for (int z = 0; z < 40; ++z)
        for (int x = 0; x < 40; ++x) points.push_back({static_cast<float>(x) * 0.8f, 6, static_cast<float>(z) * 0.8f});
    std::vector<float> one(points.size()), many(points.size());
    f.heights_below(points, one);
    JobSystem jobs(7);
    Field next = f.clone();
    std::vector<Stroke> more = scene();
    more.push_back(stroke(R"({"op":"subtract","shape":{"kind":"sphere","center":[16,0,16],"radius":6}})"));
    const auto change = jobs.submit([&] { next.set(more, nullptr); });
    REQUIRE(jobs.parallel_for(points.size(), 16, [&](std::size_t a, std::size_t b) {
        f.heights_below(std::span(points).subspan(a, b - a), std::span(many).subspan(a, b - a));
    }));
    REQUIRE(jobs.wait(change));
    CHECK(std::memcmp(one.data(), many.data(), one.size() * sizeof(float)) == 0);
    CHECK(f.hash() == was);
    CHECK(next.hash() != was);
    CHECK(f.material("rock").value() == 2);
    CHECK_FALSE(f.material("gold"));
    next.set(scene(), nullptr);
    CHECK(next.hash() == was);
}

TEST_CASE("materials with a pattern give weights per vertex and one group, and pieces agree where they touch") {
    const auto material = [](std::string_view json) {
        auto made = parse_material(*parse_json(json), "m");
        REQUIRE(made);
        return std::move(*made);
    };
    const std::vector<Material> kinds{material(R"({"name":"soil","kind":"grass"})"), material(R"({"name":"rock","kind":"rock","color":[0.3,0.3,0.3],"strata":0.9})"),
                                      material(R"({"name":"sand","color":[0.4,0.3,0.2]})")};
    CHECK(kinds[0].color == std::array<float, 3>{0.045f, 0.115f, 0.012f});
    CHECK(kinds[1].pattern->strata == 0.9f);
    CHECK_FALSE(kinds[2].pattern);
    auto field = Field::create({.min = {0, -4, 0}, .max = {32, 12, 32}, .cell = 0.5f}, kinds);
    REQUIRE(field);
    field->set({stroke(R"({"op":"add","material":"soil","shape":{"kind":"ground","from":[0,0],"to":[32,32],"height":0}})"),
                stroke(R"({"op":"add","material":"rock","shape":{"kind":"hill","center":[9,-1,9],"radius":7,"height":7}})")},
               nullptr);
    const auto counts = field->pieces();
    std::size_t seen = 0;
    for (std::uint32_t i = 0; i < counts[0] * counts[1] * counts[2]; ++i) {
        const Piece piece = field->mesh(i);
        if (piece.indices.empty()) continue;
        ++seen;
        REQUIRE(piece.groups.size() == 1);
        CHECK(piece.groups[0].count == piece.indices.size());
        REQUIRE(piece.weights.size() == piece.positions.size());
        REQUIRE_FALSE(piece.layers.empty());
        for (const auto& w : piece.weights) {
            int sum = 0;
            for (const std::uint8_t one : w) sum += one;
            CHECK(std::abs(sum - 255) <= 4);
        }
    }
    CHECK(seen > 1);
}

TEST_CASE("a wrong stroke is refused with the field that is wrong") {
    const std::vector<Material> known = materials();
    const auto path = [&](const char* json) {
        const auto made = parse_stroke(*parse_json(json), known, 0, "s");
        return made ? std::string("accepted") : made.error().front().path;
    };
    CHECK(path(R"({"op":"dig","shape":{"kind":"sphere","center":[0,0,0],"radius":1}})") == "s.op");
    CHECK(path(R"({"op":"add","material":"gold","shape":{"kind":"sphere","center":[0,0,0],"radius":1}})") == "s.material");
    CHECK(path(R"({"op":"add","shape":{"kind":"sphere","center":[0,0],"radius":1}})") == "s.shape.center");
    CHECK(path(R"({"op":"add","shape":{"kind":"sphere","center":[0,0,0],"radius":1,"radus":2}})") == "s.shape.radus");
    CHECK(path(R"({"op":"add","shape":{"kind":"path","points":[],"radius":1}})") == "s.shape.points");
    CHECK(path(R"({"op":"add","shape":{"kind":"sphere","center":[0,0,1e30],"radius":1}})") == "s.shape.center");
    CHECK(path(R"({"op":"add"})") == "s.shape");
    CHECK_FALSE(Field::create({.min = {0, 0, 0}, .max = {4000, 100, 4000}}, known));
    CHECK_FALSE(Field::create({.min = {0, 0, 0}, .max = {10, 10, 10}, .cell = 0.01f}, known));
}

// Not run with the others: terrain_tests --no-skip -tc="times*"
TEST_CASE("times of a 40 x 40 m board" * doctest::skip()) {
    const auto ms = [](auto&& fn) {
        const auto from = std::chrono::steady_clock::now();
        fn();
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
    };
    const auto median = [](std::vector<double> v) {
        std::ranges::sort(v);
        return v[v.size() / 2];
    };
    JobSystem jobs;
    // A board of its own: hills, walls, ways, ditches and paint, spread over it.
    std::vector<Stroke> strokes{stroke(R"({"op":"add","material":"soil","shape":{"kind":"ground","from":[0,0],"to":[40,40],"height":0,"relief":0.8,"scale":11}})")};
    const auto at = [](int i, int a, int b) { return std::to_string(2 + (i * a + b) % 36); };
    for (int i = 0; strokes.size() < 200; ++i) {
        const std::string x = at(i, 17, 1), z = at(i, 23, 5), x2 = at(i, 17, 6), z2 = at(i, 23, 11);
        switch (i % 6) {
            case 0: strokes.push_back(stroke(R"({"op":"add","material":"rock","rough":0.3,"shape":{"kind":"hill","center":[)" + x + ",-0.5," + z + R"(],"radius":3,"height":3}})")); break;
            case 1: strokes.push_back(stroke(R"({"op":"add","material":"rock","shape":{"kind":"prism","points":[[)" + x + "," + z + "],[" + x + ".9," + z + "],[" + x + ".9," + z + ".9],[" + x + "," + z + R"(.9]],"bottom":-1,"top":2,"round":0.2}})")); break;
            case 2: strokes.push_back(stroke(R"({"op":"paint","material":"grass","shape":{"kind":"path","points":[[)" + x + ",0," + z + "],[" + x2 + ",0," + z2 + R"(]],"radius":1.5}})")); break;
            case 3: strokes.push_back(stroke(R"({"op":"subtract","shape":{"kind":"sphere","center":[)" + x + ",0.5," + z + R"(],"radius":1.5}})")); break;
            case 4: strokes.push_back(stroke(R"({"op":"add","material":"soil","shape":{"kind":"box","min":[)" + x + ",-1," + z + R"(],"max":[)" + x + ".8,1," + z + R"(.8],"round":0.3}})")); break;
            default: strokes.push_back(stroke(R"({"op":"smooth","shape":{"kind":"sphere","center":[)" + x + ",0," + z + R"(],"radius":2}})")); break;
        }
    }
    const auto mesh = [&](const Field& f, const std::vector<std::uint32_t>& which, JobSystem* on) {
        std::vector<Piece> out(which.size());
        const auto one = [&](std::size_t a, std::size_t b) {
            for (std::size_t i = a; i < b; ++i) out[i] = f.mesh(which[i]);
        };
        if (on) REQUIRE(on->parallel_for(which.size(), 1, one));
        else one(0, which.size());
        return out;
    };
    for (JobSystem* on : {static_cast<JobSystem*>(nullptr), &jobs}) {
        std::vector<double> field, meshes;
        std::size_t triangles = 0, pieces = 0, bytes = 0;
        for (int i = 0; i < 9; ++i) {
            Field f = board(40, 16);
            field.push_back(ms([&] { f.set(strokes, on); }));
            std::vector<Piece> made;
            meshes.push_back(ms([&] { made = mesh(f, all(f), on); }));
            triangles = 0, pieces = made.size(), bytes = f.bytes();
            for (const Piece& p : made) triangles += p.indices.size() / 3;
        }
        std::printf("%s: %zu strokes: field %.1f ms, %zu pieces meshed %.1f ms, %zu triangles, %.1f MB of voxels\n", on ? "all threads" : "one thread",
                    strokes.size(), median(field), pieces, median(meshes), triangles, static_cast<double>(bytes) / 1e6);
    }
    Field f = board(40, 16);
    f.set(strokes, &jobs);
    for (const char* op : {"add", "subtract", "smooth", "paint"}) {
        std::vector<double> apply, meshing, undo;
        std::size_t dirty = 0;
        std::uint64_t work = 0;
        for (int i = 0; i < 21; ++i) {
            std::vector<Stroke> more = strokes;
            more.push_back(stroke(std::string(R"({"op":")") + op + R"(","material":"rock","shape":{"kind":"sphere","radius":3,"center":[)" + at(i, 7, 3) + ",0.5," + at(i, 13, 9) + "]}}"));
            work = f.work(strokes, more);
            std::vector<std::uint32_t> changed;
            apply.push_back(ms([&] { changed = f.set(more, &jobs); }));
            meshing.push_back(ms([&] { mesh(f, changed, &jobs); }));
            dirty = std::max(dirty, changed.size());
            undo.push_back(ms([&] {
                changed = f.set(strokes, &jobs);
                mesh(f, changed, &jobs);
            }));
        }
        std::printf("3 m %s: field %.2f ms, meshes %.2f ms (up to %zu pieces), undone with meshes %.2f ms, work %llu\n", op, median(apply), median(meshing), dirty,
                    median(undo), static_cast<unsigned long long>(work));
    }
    {
        std::vector<Stroke> less = strokes;
        less.erase(less.begin() + 100);
        Field g = board(40, 16);
        g.set(strokes, &jobs);
        std::printf("a stroke out of the middle of the list: %.1f ms\n", ms([&] { mesh(g, g.set(less, &jobs), &jobs); }));
    }
    std::vector<double> times;
    std::size_t floors = 0;
    for (int i = 0; i < 9; ++i)
        times.push_back(ms([&] {
            floors = 0;
            for (int z = 0; z < 80; ++z)
                for (int x = 0; x < 80; ++x) floors += f.surfaces(static_cast<float>(x) * 0.5f + 0.25f, static_cast<float>(z) * 0.5f + 0.25f).size();
        }));
    std::printf("surfaces of 6400 columns: %.2f ms, %zu floors\n", median(times), floors);
}
