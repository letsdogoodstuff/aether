// Screen probe placement on made-up depth images: every pixel gets a probe on its own surface, and none is wasted.
#include <algorithm>
#include <cmath>
#include <map>

#include "gi_gpu.h"
#include "gpu_types.h"
#include "lab/runner.h"

using namespace test;
using aether::Vec3;
namespace gpu = aether::radiance::gpu;
namespace {

constexpr std::uint32_t kWidth = 320, kHeight = 192, kAcross = kWidth / 16, kDown = kHeight / 16, kGrid = kAcross * kDown;

// Camera space: x right, y up, z along the viewing direction. The camera stands at the origin.
struct Pixel { float along = 0; float3 normal{0, 0, -1}; };  // along 0: sky
struct ProbeData { float4 position; std::uint32_t normal, pixel, pad[2]; };
struct Placed {
    std::vector<ProbeData> probes;  // the grid, then the adaptive ones
    std::vector<std::uint32_t> tiles;
    std::uint32_t adaptive = 0, wanted = 0;
};
const lab::Eye kEye = lab::look({0, 0, 0}, {0, 0, -1}, 1.0f, static_cast<float>(kWidth) / static_cast<float>(kHeight));

float3 world(std::uint32_t x, std::uint32_t y, float along) {
    const auto& v = kEye.view;
    const float px = (static_cast<float>(x) + 0.5f) / kWidth * 2 - 1, py = (static_cast<float>(y) + 0.5f) / kHeight * 2 - 1;
    return {(v.forward.x + v.right.x * px - v.up.x * py) * along, (v.forward.y + v.right.y * px - v.up.y * py) * along, (v.forward.z + v.right.z * px - v.up.z * py) * along};
}
std::uint32_t pack_normal(float3 n) {  // as in gi_math.slang; the round trip is tested in blocks_test.cpp
    static const rhi::ShaderProgram program = compile_gi(shader_path("placement.slang"));
    static const Pipeline pipeline = compute_pipeline(program, "pack");
    const Buffer in = upload(std::vector<float4>{{n[0], n[1], n[2], 0}}), out = readback(16);
    const std::array<rhi::Descriptor, 2> block{ok(device().buffer_descriptor(in)), ok(device().buffer_descriptor(out))};
    run([&](rhi::CommandList& c) { c.bind_pipeline(pipeline); c.bind_block(0, block); c.dispatch(1); });
    return mapped<std::uint32_t>(out)[0];
}

class Placement {
public:
    // Two frames on the same image: the second knows how many probes the first wanted.
    Placed run_on(const std::function<Pixel(std::uint32_t, std::uint32_t)>& image, std::uint32_t max_adaptive, std::array<std::uint32_t, 2> offset,
                  std::uint32_t spacing = gpu::kSpacing) {
        std::vector<float> depth(kWidth * kHeight);
        std::vector<std::uint32_t> normal(kWidth * kHeight * 2);
        std::map<float3, std::uint32_t> packed;
        const float n = kEye.view.near_plane, f = kEye.view.far_plane;
        for (std::uint32_t i = 0; i < kWidth * kHeight; ++i) {
            const Pixel p = image(i % kWidth, i / kWidth);
            depth[i] = p.along > 0 ? n * (f - p.along) / (p.along * (f - n)) : 0;
            if (!packed.contains(p.normal)) packed[p.normal] = pack_normal(p.normal);
            normal[i * 2] = packed[p.normal], normal[i * 2 + 1] = 1;
        }
        const Texture depth_image = filled(rhi::Format::r32_float, std::as_bytes(std::span(depth))), normal_image = filled(rhi::Format::rg32_uint, std::as_bytes(std::span(normal)));
        const auto [across, down] = gpu::probe_grid(kWidth, kHeight, spacing);
        const std::uint32_t grid = across * down, capacity = grid + max_adaptive;
        const Buffer probes = readback(std::uint64_t{capacity} * sizeof(ProbeData)), tiles = readback(grid * gpu::kTileWords * 4), counters = readback(64), cache_counters = readback(gpu::kCacheCounters * 4);
        gpu::Gi g{};
        g.view = {kEye.view.clip_from_world, kEye.view.clip_from_world, {}, four(kEye.view.forward, n), four(kEye.view.right, f), four(kEye.view.up, 0), {kWidth, kHeight}, {}};
        g.depth = ok(device().texture_descriptor(depth_image)), g.normal = ok(device().texture_descriptor(normal_image));
        const auto d = [](const Buffer& b) { return ok(device().buffer_descriptor(b)); };
        g.probes = d(probes), g.tiles = d(tiles), g.probe_counters = d(counters);
        g.cache.counters = d(cache_counters);  // `begin` resets one of them
        g.grid = {across, down}, g.offset = offset, g.max_adaptive = max_adaptive;
        g.spacing = spacing, g.inverse_spacing = 1.0f / static_cast<float>(spacing);
        for (g.frame = 1; g.frame <= 2; ++g.frame)
            for (const auto& [entry, x, y] : {std::tuple{"begin", 1u, 1u}, {"place", (across + 7) / 8, (down + 7) / 8}, {"refine_8", kWidth / 64, kHeight / 64}, {"refine_4", kWidth / 32, kHeight / 32}, {"finish", 1u, 1u}}) {
                Pipeline& p = pipelines_[entry];
                if (!p) p = compute_pipeline(program_, entry);
                run([&](rhi::CommandList& c) { c.bind_pipeline(p); c.bind_block(0, g); c.dispatch(x, y); });
            }
        const auto count = mapped<std::uint32_t>(counters);
        const auto all = mapped<ProbeData>(probes);
        const auto lists = mapped<std::uint32_t>(tiles);
        CHECK(count[8] == grid + count[0]);
        CHECK(count[0] <= max_adaptive);
        return {{all.begin(), all.begin() + grid + count[0]}, {lists.begin(), lists.end()}, count[0], count[1] + count[2]};
    }

private:
    static float4 four(Vec3 v, float w) { return {v.x, v.y, v.z, w}; }
    static Texture filled(rhi::Format format, std::span<const std::byte> texels) {
        Texture t = texture({.format = format, .width = kWidth, .height = kHeight, .usage = rhi::TextureUsage::sampled});
        run([&](rhi::CommandList& c) {
            c.barrier(t, Use::none, Use::copy_write);
            c.upload_texture(t, 0, 0, texels);
            c.barrier(t, Use::copy_write, Use::compute_read);
        });
        return t;
    }
    rhi::ShaderProgram program_ = compile_gi(gi_shader_dir() / "gi_probes_place.slang");
    std::map<std::string, Pipeline> pipelines_;
};

// Whether a pixel has a probe on its own surface among those it would look at: the 4 of the grid around it and its tile's own.
bool covered(const Placed& placed, const std::function<Pixel(std::uint32_t, std::uint32_t)>& image, std::uint32_t x, std::uint32_t y, std::array<std::uint32_t, 2> offset) {
    const Pixel here = image(x, y);
    const float3 position = world(x, y, here.along);
    const auto stands_for = [&](std::uint32_t number) {
        const ProbeData& p = placed.probes[number];
        if (p.position[3] <= 0) return false;
        const Pixel there = image(p.pixel & 0xFFFF, p.pixel >> 16);
        const float3 off{p.position[0] - position[0], p.position[1] - position[1], p.position[2] - position[2]};
        return dot(there.normal, here.normal) > 0.9f && std::abs(dot(off, here.normal)) < 0.02f * here.along;
    };
    const int cx = static_cast<int>(std::floor((static_cast<float>(x) - static_cast<float>(offset[0])) / 16)), cy = static_cast<int>(std::floor((static_cast<float>(y) - static_cast<float>(offset[1])) / 16));
    for (int i = 0; i < 4; ++i) {
        const int tx = cx + (i & 1), ty = cy + (i >> 1);
        if (tx >= 0 && ty >= 0 && tx < static_cast<int>(kAcross) && ty < static_cast<int>(kDown) && stands_for(static_cast<std::uint32_t>(ty) * kAcross + static_cast<std::uint32_t>(tx))) return true;
    }
    const std::size_t list = std::size_t{y / 16 * kAcross + x / 16} * 17;
    for (std::uint32_t i = 0; i < std::min(placed.tiles[list], 16u); ++i)
        if (stands_for(placed.tiles[list + 1 + i])) return true;
    return false;
}

}  // namespace

TEST_CASE("probe grids round up at both spacings and the original jitter sequence is unchanged") {
    CHECK(gpu::probe_grid(1920, 1080, 16) == gpu::uint2{120, 68});
    CHECK(gpu::probe_grid(1920, 1080, 24) == gpu::uint2{80, 45});
    CHECK(gpu::probe_grid(1280, 720, 24) == gpu::uint2{54, 30});
    CHECK(gpu::probe_grid(1, 1, 24) == gpu::uint2{1, 1});
    CHECK(gpu::probe_grid(25, 49, 24) == gpu::uint2{2, 3});
    std::array<bool, 24> x{}, y{};
    for (std::uint32_t i = 0; i < 512; ++i) {
        CHECK(gpu::probe_offset(i, 16) == gpu::uint2{(0x80000000u + i * 3242174889u) >> 28, (0x80000000u + i * 2447445414u) >> 28});
        const auto wide = gpu::probe_offset(i, 24);
        REQUIRE(wide[0] < 24);
        REQUIRE(wide[1] < 24);
        x[wide[0]] = y[wide[1]] = true;
    }
    CHECK(std::ranges::count(x, true) == 24);
    CHECK(std::ranges::count(y, true) == 24);
}

TEST_CASE("the wide grid clamps the final probe inside its partial tile") {
    Placement placement;
    const auto flat = [](std::uint32_t, std::uint32_t) { return Pixel{5, {0, 0, 1}}; };
    const auto r = placement.run_on(flat, 50, {23, 23}, 24);
    REQUIRE(r.probes.size() == 14 * 8);
    CHECK(r.adaptive == 0);
    for (std::uint32_t i = 0; i < 14 * 8; ++i) {
        const auto x = std::min(i % 14 * 24 + 23, kWidth - 1), y = i / 14 * 24 + 23;
        CHECK(r.probes[i].pixel == (x | y << 16));
    }
}

TEST_CASE("a flat wall, however slanted, needs no more than the grid") {
    Placement placement;
    for (const float slope : {0.0f, 1.0f, 3.0f, 8.0f}) {  // up to 83 degrees away from facing us
        const float length = std::sqrt(1 + slope * slope);
        const auto wall = [&](std::uint32_t x, std::uint32_t) {  // the plane z = 10 + slope x
            const float across = world(x, 0, 1)[0];
            return Pixel{across * slope < 0.98f ? 10 / (1 - slope * across) : 0, {slope / length, 0, 1 / length}};
        };
        const auto r = placement.run_on(wall, 200, {5, 9});
        CHECK(r.adaptive == 0);
        for (std::uint32_t i = 0; i < kGrid; ++i) {
            const std::uint32_t x = i % kAcross * 16 + 5, y = i / kAcross * 16 + 9;
            REQUIRE(r.probes[i].pixel == (x | y << 16));
            const float along = wall(x, y).along;
            CHECK(r.probes[i].position[3] == doctest::Approx(along).epsilon(1e-3));
            if (along <= 0) continue;
            const float3 at = world(x, y, along);
            for (std::size_t k = 0; k < 3; ++k) CHECK(std::abs(r.probes[i].position[k] - at[k]) < 1e-3f * along);
        }
    }
}

TEST_CASE("sky gets no probes") {
    Placement placement;
    const auto r = placement.run_on([](std::uint32_t, std::uint32_t) { return Pixel{}; }, 200, {0, 0});
    CHECK(r.adaptive == 0);
    for (const auto& p : r.probes) CHECK(p.position[3] == 0);
}

TEST_CASE("both sides of a depth step and thin objects get probes of their own, near the discontinuity only") {
    Placement placement;
    // A wall 10 m away. Before it, at 2 m: a panel from x = 101 on, a pole 5 pixels wide, and a disc 9 pixels across.
    const auto image = [](std::uint32_t x, std::uint32_t y) {
        const auto dx = static_cast<float>(x) - 60, dy = static_cast<float>(y) - 90;
        const bool near = x >= 201 || (x >= 131 && x < 136) || dx * dx + dy * dy < 4.5f * 4.5f;
        return Pixel{near ? 2.0f : 10.0f, {0, 0, 1}};
    };
    for (const std::array<std::uint32_t, 2> offset : {std::array{0u, 0u}, {7u, 3u}, {15u, 15u}, {8u, 11u}}) {
        const auto r = placement.run_on(image, 400, offset);
        std::uint32_t missed = 0, tested = 0, stray = 0;
        for (std::uint32_t y = 8; y < kHeight - 8; ++y)
            for (std::uint32_t x = 8; x < kWidth - 8; ++x, ++tested) missed += covered(r, image, x, y, offset) ? 0 : 1;
        for (std::size_t i = kGrid; i < r.probes.size(); ++i) {
            const std::uint32_t x = r.probes[i].pixel & 0xFFFF;
            const bool near_edge = (x > 201 - 32 && x < 201 + 32) || (x > 131 - 32 && x < 136 + 32) || (x > 55 - 32 && x < 65 + 32);
            stray += near_edge || x < 16 || x >= kWidth - 16 ? 0 : 1;
        }
        MESSAGE("offset ", offset[0], " ", offset[1], ": ", r.adaptive, " adaptive probes, pixels without a probe on their surface: ", missed, " of ", tested);
        CHECK(static_cast<double>(missed) / tested < 0.002);
        CHECK(stray == 0);
    }
}

TEST_CASE("when too many probes are wanted, the shortage is spread over the image") {
    Placement placement;
    // Every 4x4 block has a depth of its own.
    const auto noise = [](std::uint32_t x, std::uint32_t y) { return Pixel{2 + static_cast<float>((x / 4 * 7 + y / 4 * 13) % 29), {0, 0, 1}}; };
    const auto r = placement.run_on(noise, 200, {3, 6});
    CHECK(r.wanted > 1000);
    CHECK(r.adaptive > 150);
    std::array<int, 4> quarter{};
    for (std::size_t i = kGrid; i < r.probes.size(); ++i) ++quarter[((r.probes[i].pixel & 0xFFFF) >= kWidth / 2 ? 1u : 0u) + ((r.probes[i].pixel >> 16) >= kHeight / 2 ? 2u : 0u)];
    MESSAGE("wanted ", r.wanted, ", placed ", r.adaptive, ", by quarter of the image: ", quarter[0], " ", quarter[1], " ", quarter[2], " ", quarter[3]);
    for (const int q : quarter) CHECK(q > static_cast<int>(r.adaptive) / 8);  // half of a fair share
}

TEST_CASE("adaptive probes have exactly one published entry even when a tile or the global pool fills") {
    Placement placement;
    // Every 4x4 square of each 24-pixel tile has a different depth. Thirty-five extra surfaces compete for 16 places.
    const auto dense = [](std::uint32_t x, std::uint32_t y) { return Pixel{2 + static_cast<float>((x / 4) % 6 + ((y / 4) % 6) * 6), {0, 0, 1}}; };
    for (const auto spacing : {16u, 24u}) {
        const auto [across, down] = gpu::probe_grid(kWidth, kHeight, spacing);
        const auto grid = across * down;
        for (const auto budget : {17u, 6400u}) {
            CAPTURE(spacing);
            CAPTURE(budget);
            const auto r = placement.run_on(dense, budget, {3, 2}, spacing);
            std::vector<std::uint32_t> linked(r.adaptive);
            for (std::uint32_t tile = 0; tile < grid; ++tile) {
                const auto list = tile * (gpu::kTileSlots + 1), count = r.tiles[list];
                const auto coarse = r.tiles[grid * (gpu::kTileSlots + 1) + 2 * tile];
                REQUIRE(count <= gpu::kTileSlots);
                REQUIRE(coarse <= count);
                if (budget == 6400 && spacing == 24 && tile % across + 1 < across) CHECK(count == gpu::kTileSlots);
                for (std::uint32_t slot = 0; slot < count; ++slot) {
                    const auto number = r.tiles[list + 1 + slot];
                    REQUIRE(number >= grid);
                    REQUIRE(number < r.probes.size());
                    ++linked[number - grid];
                    const auto pixel = r.probes[number].pixel, x = pixel & 0xFFFF, y = pixel >> 16;
                    CHECK(y / spacing * across + x / spacing == tile);
                    if (slot < coarse) {
                        CHECK(x % 8 == 3);
                        CHECK(y % 8 == 2);
                    }
                }
            }
            CHECK(std::ranges::all_of(linked, [](std::uint32_t n) { return n == 1; }));
        }
    }
}
