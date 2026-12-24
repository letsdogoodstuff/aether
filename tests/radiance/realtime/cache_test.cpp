// The irradiance cache's table: insertion under contention, eviction, waiting times, split cells.
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <map>
#include <random>
#include <set>
#include <vector>

#include "gi_gpu.h"

using namespace test;
namespace {

struct Point { float4 position, normal; };
using uint4 = std::array<std::uint32_t, 4>;
constexpr std::uint32_t kNoCell = ~0u, kValid = 1, kSplit = 2, kSlots = 16;  // as in gi_cache.slang
enum Counter : std::size_t { full, cells, waiting, chosen, evicted, split };

struct CacheBlock {
    rhi::Descriptor tags, keys, touched, updated, points, light, counters, history, links, lots;
    float4 eye;
    float level_distance;
    std::uint32_t bucket_mask, frame, pad = 0;
};
static_assert(sizeof(CacheBlock) == 112);

class Table {
public:
    explicit Table(std::uint32_t cells, std::uint32_t budget = 1024) : cells_(cells), budget_(budget) {
        const auto make = [&](std::uint64_t stride, const char* label) { return readback(cells_ * stride, label); };
        tags = make(4, "tags"), keys = make(8, "keys"), touched = make(4, "touched"), updated = make(4, "updated");
        points = make(32, "points"), light = make(8, "light"), waiting_list = make(8, "waiting"), chosen_list = make(4, "chosen"), lots = make(8, "lots");
        counters = readback(80 * 4, "counters");
    }
    // Runs one kernel of the test program over the points.
    std::vector<uint4> over(const std::string& entry, const std::vector<Point>& list, bool probe = true, std::uint32_t mark = kValid) {
        const Buffer in = upload(list), out = readback(list.size() * sizeof(uint4));
        const CacheBlock head = block();
        struct Tail { rhi::Descriptor points, result, chosen; std::uint32_t count, probe, mark, pad; } tail{
            ok(device().buffer_descriptor(in)), ok(device().buffer_descriptor(out)), ok(device().buffer_descriptor(chosen_list)),
            static_cast<std::uint32_t>(list.size()), probe, mark, 0};
        run_block(test_, entry, head, tail, [&](rhi::CommandList& c) { c.dispatch((static_cast<std::uint32_t>(list.size()) + 63) / 64); });
        const auto r = mapped<uint4>(out);
        return {r.begin(), r.end()};
    }
    void manage() {
        const CacheBlock head = block();
        struct Tail { rhi::Descriptor waiting, chosen; std::uint32_t budget, keep, active, pad; } tail{
            ok(device().buffer_descriptor(waiting_list)), ok(device().buffer_descriptor(chosen_list)), budget_, keep_frames, active_frames, 0};
        const auto step = [&](const char* entry, auto dispatch) { run_block(manage_, entry, head, tail, dispatch); };
        step("begin", [](rhi::CommandList& c) { c.dispatch(1); });
        step("scan", [&](rhi::CommandList& c) { c.dispatch(cells_ / 64); });
        step("divide", [](rhi::CommandList& c) { c.dispatch(1); });
        step("choose", [&](rhi::CommandList& c) { c.dispatch_indirect(counters, 8 * 4); });
        step("finish", [](rhi::CommandList& c) { c.dispatch(1); });
    }
    std::uint32_t count(Counter c) const { return mapped<std::uint32_t>(counters)[c]; }
    // The newest sample point's x.
    float sample_x(std::uint32_t cell) const { return mapped<float>(points)[cell * 8 + 4]; }

    Buffer tags, keys, touched, updated, points, light, waiting_list, chosen_list, lots, counters;
    std::uint32_t frame = 1, keep_frames = 20, active_frames = 8;

private:
    CacheBlock block() const {
        const auto d = [](const Buffer& b) { return ok(device().buffer_descriptor(b)); };
        return {d(tags), d(keys), d(touched), d(updated), d(points), d(light), d(counters), d(counters), d(counters), d(lots), {0, 0, 0, 0.125f}, 8, cells_ / kSlots - 1, frame};
    }
    template <class Head, class Tail, class F>
    static void run_block(const rhi::ShaderProgram& program, const std::string& entry, const Head& head, const Tail& tail, F dispatch) {
        static std::map<std::string, Pipeline> pipelines;
        auto& p = pipelines[program.name + entry];
        if (!p) p = compute_pipeline(program, entry);
        std::vector<std::byte> bytes((sizeof(Head) + sizeof(Tail) + 15) / 16 * 16);  // a block with a float4 is padded to 16
        std::memcpy(bytes.data(), &head, sizeof head);
        std::memcpy(bytes.data() + sizeof head, &tail, sizeof tail);
        const std::uint32_t expected = program.binding("params")->size;
        REQUIRE(expected == bytes.size());
        run([&](rhi::CommandList& c) {
            c.bind_pipeline(p);
            c.bind_block(0, bytes);
            dispatch(c);
        });
    }
    std::uint32_t cells_, budget_;
    rhi::ShaderProgram test_ = compile_gi(shader_path("cache.slang")), manage_ = compile_gi(gi_shader_dir() / "gi_cache_manage.slang");
};

std::vector<Point> floor_points(std::uint32_t count, float extent, unsigned seed = 1) {
    std::mt19937 random(seed);
    std::uniform_real_distribution<float> at(-extent, extent);
    std::vector<Point> out(count);
    for (Point& p : out) p = {{at(random), 0, at(random), 0}, {0, 1, 0, 0}};
    return out;
}

}  // namespace

TEST_CASE("every cell is inserted once, however many threads touch it") {
    Table table(32768);
    // 65536 points on a floor of 64 x 64 cells: about 16 threads race for each.
    const auto points = floor_points(1 << 16, 4);
    const auto first = table.over("touch", points);
    std::map<std::array<std::uint32_t, 2>, std::set<std::uint32_t>> cells_of_key;
    for (const uint4& r : first) {
        REQUIRE(r[0] != kNoCell);
        cells_of_key[{r[1], r[2]}].insert(r[0]);
    }
    CHECK(cells_of_key.size() == 64 * 64);
    for (const auto& [key, cells] : cells_of_key) CHECK(cells.size() == 1);
    std::uint32_t used = 0;
    for (const std::uint32_t tag : mapped<std::uint32_t>(table.tags)) used += tag != 0;
    CHECK(used == cells_of_key.size());
    CHECK(table.count(full) == 0);
    // Later lookups find the same cells, not lit yet, with a stored sample inside the cell.
    const auto again = table.over("look", points);
    for (std::size_t i = 0; i < points.size(); ++i) {
        CHECK(again[i][0] == first[i][0]);
        CHECK(again[i][1] == 0);
        CHECK(std::bit_cast<float>(again[i][2]) < 0.125f * 1.5f);
        CHECK(again[i][3] == 3);
    }
}

TEST_CASE("a crowd of threads that wants the same new cells inserts each once") {
    // Copies fill the bucket, and rays that then find no room bring no light.
    for (const bool together : {false, true}) {  // whether the threads of a group want the same cell
        constexpr std::uint32_t kRounds = 50, kCells = 64, kPoints = 1 << 16;
        Table table(32768);
        std::uint32_t refused = 0, strange = 0;
        for (std::uint32_t round = 0; round < kRounds; ++round) {
            std::vector<Point> points(kPoints);
            for (std::uint32_t i = 0; i < kPoints; ++i) {
                const std::uint32_t cell = round * kCells + (together ? i / (kPoints / kCells) : i % kCells);
                points[i] = {{(static_cast<float>(cell % 57) - 28) * 0.125f + 0.06f, 0, (static_cast<float>(cell / 57) - 28) * 0.125f + 0.06f, 0}, {0, 1, 0, 0}};
            }
            const auto result = table.over("touch", points);
            const auto keys = mapped<std::array<std::uint32_t, 2>>(table.keys);
            for (const uint4& r : result) r[0] == kNoCell ? ++refused : strange += keys[r[0]] != std::array{r[1], r[2]};
        }
        const auto tags = mapped<std::uint32_t>(table.tags);
        std::uint32_t used = 0, copies = 0;
        for (std::size_t i = 0; i < tags.size(); ++i) {
            const auto bucket = tags.begin() + static_cast<std::ptrdiff_t>(i / kSlots * kSlots), here = tags.begin() + static_cast<std::ptrdiff_t>(i);
            if (*here != 0) ++used, copies += std::find(bucket, here, *here) != here;
        }
        MESSAGE((together ? "threads of a group together" : "threads of a group apart"), ": ", kRounds * kCells, " cells took ", used, " places, ", copies, " of them copies; of ", kRounds * kPoints, " points ", refused, " found no room and ", strange, " a cell with another key");
        CHECK(used == kRounds * kCells);
        CHECK(copies == 0);
        CHECK(strange == 0);
        CHECK(refused == 0);
    }
}

TEST_CASE("sides and distances use different cells") {
    Table table(2048);
    const auto r = table.over("touch", {{{1, 1, 1, 0}, {0, 1, 0, 0}}, {{1, 1, 1, 0}, {0, -1, 0, 0}}, {{1, 1, 1, 0}, {1, 0, 0, 0}}, {{1, 1, 1, 0}, {0, 0.9f, 0.43589f, 0}},
                                        {{20, 0, 0, 0}, {0, 1, 0, 0}}, {{20.4f, 0, 0.4f, 0}, {0, 1, 0, 0}}, {{-1, 1, 1, 0}, {0, 1, 0, 0}}});
    CHECK(r[0][0] != r[1][0]);
    CHECK(r[0][0] != r[2][0]);
    CHECK(r[0][0] == r[3][0]);  // nearly the same direction
    CHECK(r[4][0] == r[5][0]);  // 20 m away the cells are 0.5 m wide
    CHECK(r[0][0] != r[6][0]);
}

TEST_CASE("a full table refuses insertions, counts them and stays intact") {
    Table table(128);
    const auto points = floor_points(4096, 4);
    const auto r = table.over("touch", points);
    std::set<std::uint32_t> cells;
    std::uint32_t refused = 0;
    for (const uint4& v : r) v[0] == kNoCell ? void(++refused) : void(cells.insert(v[0]));
    CHECK(cells.size() == 128);
    CHECK(refused > 0);
    CHECK(table.count(full) == refused);
    const auto again = table.over("look", points);
    for (std::size_t i = 0; i < points.size(); ++i) CHECK((again[i][0] == r[i][0]));
}

TEST_CASE("unused cells are evicted and their room is used again") {
    Table table(2048);
    const auto keep = floor_points(500, 1, 1), drop = floor_points(500, 1, 2);
    std::vector<Point> away = drop;
    for (Point& p : away) p.position[1] = 1;  // on another floor
    table.over("touch", keep);
    table.over("touch", away);
    table.manage();
    const std::uint32_t both = table.count(cells);
    for (table.frame = 2; table.frame <= 1 + table.keep_frames; ++table.frame) {
        table.over("touch", keep);
        table.manage();
        CHECK(table.count(evicted) == 0);
    }
    table.over("touch", keep);
    table.manage();
    CHECK(table.count(evicted) > 0);
    CHECK(table.count(cells) == both - table.count(evicted));
    for (const uint4& r : table.over("look", away)) CHECK(r[0] == kNoCell);
    for (const uint4& r : table.over("look", keep)) CHECK(r[0] != kNoCell);
    for (const uint4& r : table.over("touch", away)) CHECK(r[0] != kNoCell);
}

TEST_CASE("links notice when their cell is gone, whatever took its place") {
    Table table(32768);
    std::uint32_t followed = 0, places = 0;
    for (int round = 0; round < 4; ++round) {
        // A floor in another height every time, with nearly as many cells as the table has places.
        auto points = floor_points(1 << 17, 10.5f, static_cast<unsigned>(round));
        for (Point& p : points) p.position[1] = 0.5f * static_cast<float>(round);
        table.over("touch", points);
        std::vector<Point> links;
        for (const uint4& r : table.over("link", points)) links.push_back({{static_cast<float>(r[0] & 0xFFFF), static_cast<float>(r[0] >> 16), 0, 0}, {}});
        for (const uint4& r : table.over("follow", links)) CHECK(r[0] == r[1]);
        table.frame += table.keep_frames + 1;
        table.manage();
        for (Point& p : points) p.normal[1] = -1;  // other cells, just as many
        std::set<std::uint32_t> used;
        for (const uint4& r : table.over("touch", points)) used.insert(r[0]);
        places += static_cast<std::uint32_t>(used.size());
        std::set<std::uint32_t> wrong;
        const auto after = table.over("follow", links);
        for (const uint4& r : after) if (r[0] != kNoCell) wrong.insert(r[0]);
        followed += static_cast<std::uint32_t>(wrong.size());
        table.frame += table.keep_frames + 1;
        table.manage();
    }
    MESSAGE("of ", places, " places that were used again, old links still lead to ", followed);
    CHECK(places > 60000);
    CHECK(followed == 0);
}

TEST_CASE("the budget is never exceeded and nobody waits longer than necessary") {
    constexpr std::uint32_t budget = 1024;
    Table table(32768, budget);
    const auto seen = floor_points(1 << 15, 2.5f);  // 40 x 40 cells
    auto behind = floor_points(1 << 15, 2.5f, 9);
    for (Point& p : behind) p.position[1] = 3;
    std::map<std::uint32_t, std::uint32_t> last;  // cell -> frame of its update
    std::uint32_t longest_seen = 0, longest_behind = 0;
    std::set<std::uint32_t> behind_cells;
    for (table.frame = 1; table.frame <= 24; ++table.frame) {
        table.over("touch", seen, true);
        for (const uint4& r : table.over("touch", behind, false)) behind_cells.insert(r[0]);
        table.manage();
        CHECK(table.count(waiting) == 3200);
        CHECK(table.count(chosen) <= budget);
        CHECK(table.count(chosen) > budget * 9 / 10);
        const auto list = mapped<std::uint32_t>(table.chosen_list);
        std::set<std::uint32_t> unique(list.begin(), list.begin() + table.count(chosen));
        CHECK(unique.size() == table.count(chosen));
        for (const std::uint32_t cell : unique) {
            if (last.contains(cell)) {
                std::uint32_t& longest = behind_cells.contains(cell) ? longest_behind : longest_seen;
                longest = std::max(longest, table.frame - last[cell]);
            }
            last[cell] = table.frame;
        }
        table.over("lit", seen);
        if (table.frame == 4) CHECK(last.size() == 3200);  // new cells first: all lit after 3200 / 1024 frames
    }
    MESSAGE("longest wait: ", longest_seen, " frames if seen by probes, ", longest_behind, " if not");
    // Seen cells get two thirds of the budget, so their fair wait is 1600 / 683 = 2.3 frames, and 4.7 for the others. Chance
    // decides among cells that waited equally long, and cell numbers depend on which thread inserted first: allow twice that.
    CHECK(longest_seen <= 5);
    CHECK(longest_behind <= 10);
    for (const uint4& r : table.over("look", seen)) CHECK(r[1] == 1);
}

TEST_CASE("a new cell is lit at once, however many others wait") {
    // The others are drawn by lot, in some frames a few more than there is room for.
    constexpr std::uint32_t kBudget = 1024, kNewPerFrame = 32, kFrames = 60;
    Table table(32768, kBudget);
    const auto seen = floor_points(1 << 15, 3.5f);  // 56 x 56 cells
    std::uint32_t late = 0, idle = 0;
    for (table.frame = 1; table.frame <= kFrames; ++table.frame) {
        table.over("touch", seen);
        std::vector<Point> fresh(kNewPerFrame);
        for (std::uint32_t i = 0; i < kNewPerFrame; ++i) {
            const std::uint32_t cell = table.frame * kNewPerFrame + i;
            fresh[i] = {{(static_cast<float>(cell % 57) - 28) * 0.125f + 0.06f, 3, (static_cast<float>(cell / 57) - 28) * 0.125f + 0.06f, 0}, {0, 1, 0, 0}};
        }
        const auto cells_now = table.over("touch", fresh);
        table.manage();
        const auto list = mapped<std::uint32_t>(table.chosen_list);
        const std::set<std::uint32_t> lit(list.begin(), list.begin() + table.count(chosen));
        CHECK(lit.size() == table.count(chosen));
        CHECK(table.count(chosen) <= kBudget);
        if (table.frame > 5) {  // the floor itself is no longer new
            for (const uint4& r : cells_now) late += !lit.contains(r[0]);
            idle += kBudget - table.count(chosen);
        }
        table.over("lit", seen);
    }
    MESSAGE("new cells that had to wait: ", late, " of ", (kFrames - 5) * kNewPerFrame, "; places left empty per frame ", static_cast<double>(idle) / (kFrames - 5));
    CHECK(late == 0);
    CHECK(idle < (kFrames - 5) * kBudget / 20);
}

TEST_CASE("a cell replaces its oldest rays first and spreads the new ones evenly, however many frames lie between its turns") {
    for (const std::uint32_t apart : {1u, 2u, 3u, 4u, 5u, 8u}) {
        Table table(1024);
        std::vector<Point> points(64);
        for (std::size_t i = 0; i < points.size(); ++i)
            points[i] = {{static_cast<float>(i % 8) * 0.125f + 0.06f, 0, static_cast<float>(i / 8) * 0.125f + 0.06f, 0}, {0, 1, 0, 0}};
        table.over("touch", points);
        std::vector<std::array<int, 16>> parts(points.size());  // rays of each cell that went to each part of its hemisphere
        std::vector<std::uint32_t> places(points.size());
        int skipped = 0, uneven = 0;
        for (int turn = 1; turn <= 16; ++turn) {
            table.frame += apart;
            const auto rays = table.over("aim", points);
            for (std::size_t i = 0; i < points.size(); ++i) {
                REQUIRE(rays[i][1] != kNoCell);
                for (int k = 0; k < 4; ++k) {
                    const std::uint32_t ray = rays[i][0] >> (8 * k) & 0xFF;
                    places[i] |= 1u << (ray & 15);
                    ++parts[i][ray >> 4];
                }
                if (turn % 4 == 0) skipped += std::popcount(~places[i] & 0xFFFFu), places[i] = 0;  // 4 turns of 4 rays fill all 16
            }
        }
        for (const auto& cell : parts)
            for (const int rays : cell) uneven += rays != 4;
        CAPTURE(apart);
        CHECK(skipped == 0);
        CHECK(uneven == 0);
    }
}

TEST_CASE("every hit of a frame has the same chance to become the cell's sample") {
    Table table(2048);
    // Sorted from one side of the cell to the other, as rays are that run in the order of the image.
    constexpr std::uint32_t kPoints = 4096, kFrames = 300;
    std::vector<Point> seen(kPoints), other(kPoints);
    for (std::uint32_t i = 0; i < kPoints; ++i) {
        const float t = (static_cast<float>(i) + 0.5f) / kPoints;
        seen[i] = {{0.01f + 0.06f * t, 0, 0.05f, 0}, {0, 1, 0, 0}};
        other[i] = {{0.09f + 0.02f * t, 0, 0.05f, 0}, {0, 1, 0, 0}};
    }
    double sum = 0, squares = 0, alone = 0;
    for (table.frame = 1; table.frame <= kFrames; ++table.frame) {
        const std::uint32_t cell = table.over("touch", seen)[0][0];
        // Rays of cells leave the sample alone where a probe's ray hit in the same frame.
        REQUIRE(table.over("touch", other, false)[0][0] == cell);
        const double x = static_cast<double>(table.sample_x(cell));
        CHECK(x < 0.071);
        sum += x / kFrames, squares += x * x / kFrames;
        table.manage();
        // Where none did, they decide.
        table.over("touch", other, false);
        CHECK(static_cast<double>(table.sample_x(cell)) > 0.089);
        alone += static_cast<double>(table.sample_x(cell)) / kFrames;
        table.manage();
    }
    const double spread = std::sqrt(squares - sum * sum);
    MESSAGE("mean of the samples ", sum, " m, spread ", spread, " m; of cells' rays alone ", alone, " m");
    // Even over 6 cm: mean 0.04, spread 0.0173. The mean of 300 of them is off by 0.001.
    CHECK(std::abs(sum - 0.04) < 0.004);
    CHECK(std::abs(spread - 0.0173) < 0.002);
    CHECK(std::abs(alone - 0.1) < 0.0015);
}

TEST_CASE("points in a split cell use smaller cells") {
    Table table(2048);
    const std::vector<Point> points{{{0.02f, 0, 0.02f, 0}, {0, 1, 0, 0}}, {{0.1f, 0, 0.02f, 0}, {0, 1, 0, 0}}};
    auto r = table.over("touch", points);
    CHECK(r[0][0] == r[1][0]);
    table.manage();
    table.over("lit", points, true, kValid | kSplit);
    ++table.frame;
    const auto smaller = table.over("touch", points);
    CHECK(smaller[0][0] != r[0][0]);
    CHECK(smaller[0][0] != smaller[1][0]);
    r = table.over("look", points);
    CHECK(r[0][3] == 2);
    CHECK(r[0][1] == 0);  // the light of the large cell is not used
    table.manage();
    CHECK(table.count(split) == 1);
    CHECK(table.count(chosen) == 2);
}
