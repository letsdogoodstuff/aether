// The guard is not built for Windows yet: nothing is caught and nothing is started again.
#include "aether/platform/guard.h"

namespace aether::platform::guard {

void install(const std::filesystem::path&, double) {}
void ready_thread() {}
void note_image(const std::string&, const void*) {}
void note_tick(std::uint64_t) {}
void note_input(std::string_view) {}
InGameCode::InGameCode() = default;
InGameCode::~InGameCode() = default;
OutsideGameCode::OutsideGameCode() = default;
OutsideGameCode::~OutsideGameCode() = default;
std::optional<Crash> read_record(const std::filesystem::path&) { return std::nullopt; }
Result<Child> Child::start(const std::vector<std::string>&, const std::vector<std::string>&) {
    return fail(ErrorCode::internal, "the guard is not built for Windows yet");
}
Child::Child(Child&& other) noexcept = default;
Child& Child::operator=(Child&& other) noexcept = default;
Child::~Child() = default;
std::optional<std::string> Child::line() { return std::nullopt; }
int Child::wait() { return -1; }
bool Child::stop_asked() { return false; }
bool running(std::int64_t) { return false; }
bool guarded() { return false; }
void tell(std::string_view) {}
std::vector<std::string> told() { return {}; }

}  // namespace aether::platform::guard
