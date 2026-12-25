// The main of every test program. One that tested nothing has not passed: it ends with kSkipped when a case called
// test::skip(), which tests/CMakeLists.txt has ctest show as Skipped, and fails when no case fits its filters.
#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>

#include "system.h"

#include <cstdio>
#include <cstdlib>
#include <string>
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

// CTest calls an entry Skipped without a look at what it wrote. With these checks of Metal and Direct3D that is where their errors are, so
// such an entry has to pass or fail; what it left out stands in its output.
bool output_counts() {
    for (const char* name : {"MTL_SHADER_VALIDATION", "AETHER_D3D12_DEBUG"})
        if (const char* value = std::getenv(name); value != nullptr && std::string_view(value) != "0") return true;
    return false;
}
}  // namespace

namespace test {
void skip(std::string_view why) {
    skipped = true;
    std::printf("SKIPPED: %.*s\n", static_cast<int>(why.size()), why.data());
}
}  // namespace test

int main(int argc, char** argv) {
    test::use_own_folders();
    const std::string allowed = test::persons_allowed_list();
    doctest::Context context(argc, argv);
    const int code = context.run();
    for (const auto& folder : test::left_behind()) std::printf("left in the temporary folder: %s\n", folder.string().c_str());
    test::remove_own_folders();
    // No test may touch what is the person's.
    if (const std::string fault = test::allowed_list_fault(allowed); !fault.empty()) {
        std::printf("FAILED: the person's list of allowed projects was changed:\n%s", fault.c_str());
        return 1;
    }
    if (code != 0 || context.shouldExit()) return code;
    if (empty) std::printf("FAILED: no test case fits the filters\n");
    return empty ? 1 : skipped && !output_counts() ? kSkipped : 0;
}
