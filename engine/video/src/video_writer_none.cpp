#include "aether/video/video_writer.h"

// Where no encoder of the system is used yet: every video is refused, and nothing else can be reached.
namespace aether::video {
namespace {
Error missing() { return {.code = ErrorCode::capability_missing, .message = "videos can only be written on macOS and Windows so far", .hint = "take pictures with capture instead"}; }
}  // namespace

struct VideoWriter::Impl {};
VideoWriter::VideoWriter(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
VideoWriter::~VideoWriter() = default;
Result<std::unique_ptr<VideoWriter>> VideoWriter::create(const Desc&) { return fail(missing()); }
Result<void> VideoWriter::add(std::span<const std::byte>, std::uint32_t, double) { return fail(missing()); }
Result<void> VideoWriter::add_sound(std::span<const std::int16_t>) { return fail(missing()); }
Result<void> VideoWriter::finish(double) { return fail(missing()); }

}  // namespace aether::video
