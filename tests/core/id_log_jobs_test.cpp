
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <exception>
#include <new>
#include <stdexcept>
#include <thread>

#include "aether/core/id.h"
#include "aether/core/jobs.h"
#include "aether/core/log.h"
#include "support.h"
#include "system.h"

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

using namespace std::chrono_literals;

namespace {
template <class F>
bool eventually(F done) {
    for (int i = 0; i < 5000 && !done(); ++i) std::this_thread::sleep_for(1ms);
    return done();
}
}  // namespace

TEST_CASE("submitted jobs start without anyone waiting, and waiting for a running job returns") {
    JobSystem jobs(2);
    std::this_thread::sleep_for(20ms);  // let the workers go to sleep
    std::atomic<bool> started = false;
    const auto job = jobs.submit([&] {
        started = true;
        std::this_thread::sleep_for(50ms);
    });
    REQUIRE(eventually([&] { return started.load(); }));
    test::ok(jobs.wait(job));
}

TEST_CASE("a busy worker's queue still runs when the system is destroyed") {
    std::atomic<int> count = 0;
    {
        JobSystem jobs(1);
        jobs.submit([] { std::this_thread::sleep_for(50ms); });
        for (int i = 0; i < 10; ++i) jobs.submit([&] { ++count; });
    }
    CHECK(count == 10);
}

TEST_CASE("an acyclic wait graph does not deadlock") {
    // The one worker runs a, which waits for b while c, which waits for a, is queued before b.
    auto jobs = std::make_unique<JobSystem>(1);
    std::atomic<bool> c_queued = false;
    std::atomic<int> done = 0;
    const auto a = jobs->submit([&] {
        while (!c_queued) std::this_thread::yield();
        const auto b = jobs->submit([&] { ++done; });
        CHECK(jobs->wait(b));
        ++done;
    });
    jobs->submit([&] {
        CHECK(jobs->wait(a));
        ++done;
    });
    c_queued = true;
    const bool finished = eventually([&] { return done == 3; });
    CHECK(finished);
    if (!finished) (void)jobs.release();  // joining would hang
}

TEST_CASE("waiting does not nest unrelated jobs") {
    JobSystem jobs(2);
    static thread_local int depth = 0;
    std::atomic<int> deepest = 0;
    std::vector<JobSystem::Handle> all;
    for (int i = 0; i < 2000; ++i) {
        all.push_back(jobs.submit([&] {
            ++depth;
            int seen = deepest;
            while (seen < depth && !deepest.compare_exchange_weak(seen, depth)) {
            }
            CHECK(jobs.wait(jobs.submit([] {})));
            --depth;
        }));
    }
    for (const auto& h : all) test::ok(jobs.wait(h));
    CHECK(deepest == 1);
}

TEST_CASE("wait survives the job dropping its handle, and refuses foreign jobs") {
    std::atomic<bool> release = false;  // outlives the workers, which may read it until they are joined
    JobSystem jobs(1);
    JobSystem other(1);
    jobs.submit([&] {
        while (!release) std::this_thread::yield();
    });
    JobSystem::Handle only;
    only = jobs.submit([&] { only.reset(); });  // runs on the waiting thread
    test::ok(jobs.wait(only));
    release = true;
    CHECK_FALSE(other.wait(jobs.submit([] {})));
}

// The next case starts this program again for these, which end it. On Windows each thread has a handler of its own for what
// std::terminate does, and doctest sets that of the main thread; the other threads abort.
static void end_with_42() {
    std::set_terminate([] { std::_Exit(42); });
    std::signal(SIGABRT, [](int) { std::_Exit(42); });
}
TEST_CASE("fatal: allocation failure in a job waited for" * doctest::skip()) {
    end_with_42();
    JobSystem jobs(1);
    (void)jobs.wait(jobs.submit([] { throw std::bad_alloc(); }));
}
TEST_CASE("fatal: allocation failure in a job in parallel" * doctest::skip()) {
    end_with_42();
    JobSystem jobs(1);
    (void)jobs.parallel_for(4, 1, [](std::size_t, std::size_t) { throw std::bad_alloc(); });
}

TEST_CASE("allocation failure inside a job terminates the process") {
    for (const char* how : {"waited for", "in parallel"}) {
        const test::Pipe in = test::make_pipe(), out = test::make_pipe();
        const long child = test::start({AETHER_SELF, "--no-skip", std::string("--test-case=fatal: * job ") + how}, in.read, out.write);
        test::close_file(in.write);
        CHECK(test::wait_for(child) == 42);
        test::close_file(out.read);
    }
}
