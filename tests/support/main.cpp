// The main of every test program. One that tested nothing has not passed: it ends with kSkipped when a case called
// test::skip(), which tests/CMakeLists.txt has ctest show as Skipped, and fails when no case fits its filters.
#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>

#include <cstdio>
#include <string_view>

namespace {
constexpr int kSkipped = 77;
bool skipped = false, empty = false;

struct Empty : doctest::IReporter {
    explicit Empty(const doctest::ContextOptions&) {}
    void test_run_end(const doctest::TestRunStats& run) override { empty = run.numTestCasesPassingFilters == 0; }
    void report_query(const doctest::QueryData&) override {}
    void test_run_start() override {}
    void test_case_start(const doctest::TestCaseData&) override {}
    void test_case_reenter(const doctest::TestCaseData&) override {}
    void test_case_end(const doctest::CurrentTestCaseStats&) override {}
    void test_case_exception(const doctest::TestCaseException&) override {}
    void subcase_start(const doctest::SubcaseSignature&) override {}
    void subcase_end() override {}
    void log_assert(const doctest::AssertData&) override {}
    void log_message(const doctest::MessageData&) override {}
    void test_case_skipped(const doctest::TestCaseData&) override {}
};
REGISTER_LISTENER("empty", 1, Empty);
}  // namespace

namespace test {
void skip(std::string_view why) {
    skipped = true;
    std::printf("SKIPPED: %.*s\n", static_cast<int>(why.size()), why.data());
}
}  // namespace test

int main(int argc, char** argv) {
    doctest::Context context(argc, argv);
    if (const int code = context.run(); code != 0 || context.shouldExit()) return code;
    if (empty) std::printf("FAILED: no test case fits the filters\n");
    return empty ? 1 : skipped ? kSkipped : 0;
}
