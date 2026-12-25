#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>

// For tests only: what a GPU that fails or stands still looks like from above, without a GPU error, which would reach other
// programs too. Not part of aether_rhi, so nothing in the engine can use it. All of it works on every device with this
// DeviceDesc::label and returns or concerns only those that exist now.
namespace aether::rhi::testing {

std::size_t lose(std::string_view label, std::string_view reason);  // as when Metal reports an error; returns how many
// The same, but for the oldest submission that is not over, as Metal would: the reason then tells what that was.
std::size_t fail_oldest(std::string_view label, std::string_view reason);
void allow_scalers();  // again, after a device was lost soon after one was made; for devices created from now on
void set_stall_limit(std::string_view label, double seconds);
// From now on a buffer of more than this is refused, as on a computer that does not have the room; 0: nothing is refused.
void limit_buffers(std::string_view label, std::uint64_t bytes);
// What is submitted from now on does not start before the returned object goes, or after four seconds: then the system lets
// it run without an error (docs/architecture/rhi.md). So set a stall limit below that first.
std::shared_ptr<void> hold(std::string_view label);

}  // namespace aether::rhi::testing
