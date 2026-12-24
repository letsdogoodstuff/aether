// The mesh alone: what a change rebuilds, and when it shows.

#include <doctest/doctest.h>

#include "aether/navigation/navigation.h"

using namespace aether;
using namespace aether::navigation;

namespace {

Piece slab(std::uint64_t id, Vec3 lo, Vec3 hi) {
    auto t = std::make_shared<Triangles>();
    for (int i = 0; i < 8; ++i) t->positions.push_back({i & 1 ? hi.x : lo.x, i & 2 ? hi.y : lo.y, i & 4 ? hi.z : lo.z});
    constexpr std::uint32_t faces[6][4]{{0, 4, 6, 2}, {1, 3, 7, 5}, {0, 1, 5, 4}, {2, 6, 7, 3}, {0, 2, 3, 1}, {4, 5, 7, 6}};
    for (const auto& f : faces)
        for (const int i : {0, 1, 2, 0, 2, 3}) t->indices.push_back(f[i]);
    return {.id = EntityId{id}, .signature = id * 1000 + static_cast<std::uint64_t>(lo.x * 10 + 500), .min = lo, .max = hi, .triangles = t, .convex = true};
}

std::shared_ptr<const Pieces> ground(std::initializer_list<Piece> more) {
    auto out = std::make_shared<Pieces>(Pieces{slab(1, {-40, -1, -40}, {40, 0, 40})});
    out->insert(out->end(), more);
    return out;
}

}  // namespace

TEST_CASE("a changed piece rebuilds its tiles only, and shows after kDelay ticks") {
    JobSystem jobs(3);
    Mesh mesh(Size{}, jobs);
    mesh.update(ground({slab(2, {5, 0, -30}, {6, 2, 30})}), 1);
    const std::uint64_t all = mesh.tiles_built(), version = mesh.version();
    CHECK(all > 100);
    const Vec3 from{2, 0, 0}, to{9, 0, 0};
    const float around = mesh.path(from, to).length;
    CHECK(around > 50);

    const auto without = ground({});
    for (std::uint64_t tick = 2; tick < 2 + kDelay; ++tick) {
        mesh.update(without, tick);
        CHECK(mesh.version() == version);
    }
    mesh.update(without, 2 + kDelay);
    CHECK(mesh.version() == version + 1);
    const std::uint64_t changed = mesh.tiles_built() - all;
    CHECK(changed > 0);
    CHECK(changed < all / 5);
    CHECK(mesh.path(from, to).length == doctest::Approx(7).epsilon(0.05));
    mesh.update(without, 100);
    CHECK(mesh.tiles_built() == all + changed);  // nothing changed, nothing built
}

TEST_CASE("a size is rounded to the safe side") {
    const Size s = rounded({0.24f, 1.35f, 0.3f, 0.87f});
    CHECK(s.radius == doctest::Approx(0.25));
    CHECK(s.height == doctest::Approx(1.35));
    CHECK(s.step == doctest::Approx(0.3));
    CHECK(s.slope == doctest::Approx(0.85));
}
