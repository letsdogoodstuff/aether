#include <atomic>
#include <stdexcept>
#include <thread>

#include "aether/core/id.h"
#include "aether/core/jobs.h"
#include "aether/core/log.h"
#include "support.h"

using namespace aether;

TEST_CASE("entity IDs have one string form") {
    CHECK(to_string(EntityId{0x4d2}) == "e_00000000000004d2");
    CHECK(parse_entity_id("e_00000000000004d2") == EntityId{0x4d2});
    for (const char* bad : {"", "e_", "e_4d2", "e_00000000000004D2", "f_00000000000004d2", "e_00000000000004d2 ",
                            "e_0000000000000000", "e_ffffffffffffffff", "e_000000000000-4d2"}) {
        CAPTURE(bad);
        CHECK_FALSE(parse_entity_id(bad));
    }
    IdAllocator ids;
    CHECK(ids.allocate() == EntityId{1});
    ids.reserve_through(EntityId{10});
    ids.reserve_through(EntityId{3});
    CHECK(ids.allocate() == EntityId{11});
}

TEST_CASE("log ring keeps the newest records and can be queried") {
    Logger log(4);
    for (int i = 0; i < 6; ++i) {
        log.log(i % 2 ? LogLevel::error : LogLevel::info, i < 3 ? "a" : "b", "message " + std::to_string(i),
                Json::make_object().set("i", i));
    }
    CHECK(log.dropped() == 2);
    CHECK(log.query().size() == 4);
    CHECK(log.query().front().sequence == 3);
    CHECK(log.query({.min_level = LogLevel::error}).size() == 2);
    CHECK(log.query({.category = "a"}).size() == 1);
    CHECK(log.query({.contains = "5"}).size() == 1);
    CHECK(log.query({.limit = 1}).front().sequence == 6);
    CHECK(log.query({.after_sequence = 3, .limit = 1, .from_oldest = true}).front().sequence == 4);
    log.set_min_level(LogLevel::error);
    log.log(LogLevel::info, "a", "filtered");
    CHECK(log.query().back().sequence == 6);
}

TEST_CASE("logging and querying from several threads") {
    Logger log(64);
    std::atomic<int> seen = 0;
    log.set_sink([&](const LogRecord&) { ++seen; });
    {
        std::vector<std::jthread> threads;
        for (int t = 0; t < 4; ++t) {
            threads.emplace_back([&] {
                for (int i = 0; i < 500; ++i) {
                    log.log(LogLevel::info, "t", "x");
                    if (i % 50 == 0) (void)log.query();
                }
            });
        }
    }
    CHECK(seen == 2000);
    CHECK(log.query({.limit = 1}).front().sequence == 2000);
}

TEST_CASE("jobs run, nest and report failures") {
    JobSystem jobs(3);
    std::atomic<int> count = 0;
    std::vector<JobSystem::Handle> handles;
    for (int i = 0; i < 100; ++i) handles.push_back(jobs.submit([&] { ++count; }));
    for (const auto& h : handles) test::ok(jobs.wait(h));
    CHECK(count == 100);

    std::vector<int> hits(10007, 0);
    test::ok(jobs.parallel_for(hits.size(), 64, [&](std::size_t b, std::size_t e) {
        for (std::size_t i = b; i < e; ++i) ++hits[i];
    }));
    CHECK(std::ranges::all_of(hits, [](int h) { return h == 1; }));

    // More nested waiters than workers: waiting must make progress.
    std::atomic<int> inner = 0;
    test::ok(jobs.parallel_for(16, 1, [&](std::size_t, std::size_t) {
        CHECK(jobs.parallel_for(16, 1, [&](std::size_t, std::size_t) { ++inner; }));
        CHECK(jobs.wait(jobs.submit([&] { ++inner; })));
    }));
    CHECK(inner == 16 * 17);

    CHECK(test::errors(jobs.wait(jobs.submit([] { throw std::runtime_error("boom"); }))).front().code ==
          ErrorCode::internal);
    CHECK_FALSE(jobs.parallel_for(100, 1, [](std::size_t b, std::size_t) {
        if (b == 50) throw 1;
    }));
    CHECK_FALSE(jobs.wait(nullptr));
    CHECK(jobs.parallel_for(0, 1, [](std::size_t, std::size_t) { FAIL("called"); }));
}

TEST_CASE("destroying the job system runs what is queued") {
    std::atomic<int> count = 0;
    {
        JobSystem jobs(1);
        for (int i = 0; i < 50; ++i) jobs.submit([&] { ++count; });
    }
    CHECK(count == 50);
}
