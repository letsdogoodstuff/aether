// Pipelines compiled ahead of time: the files that pack_pipelines() writes, and what a device takes from them.
#include <CommonCrypto/CommonDigest.h>
#include <compression.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <fstream>
#include <system_error>

#include "aether/core/json.h"
#include "internal.h"

namespace aether::rhi {
namespace detail {
namespace {

namespace fs = std::filesystem;
using Bytes = std::vector<std::byte>;
using Sum = std::array<unsigned char, CC_SHA256_DIGEST_LENGTH>;

constexpr std::uint64_t kLargest = std::uint64_t{1} << 30;  // of a file of pipelines, packed or not
constexpr std::array<char, 8> kMark{'A', 'E', 'P', 'I', 'P', 'E', 'S', '1'};

// In front of the packed bytes.
struct Head {
    std::array<char, 8> mark = kMark;
    std::uint64_t packed = 0, unpacked = 0;
    Sum packed_sum{}, unpacked_sum{};
};
static_assert(sizeof(Head) == 88);

Sum sum_of(std::span<const std::byte> bytes) {
    Sum out{};
    CC_SHA256(bytes.data(), static_cast<CC_LONG>(bytes.size()), out.data());
    return out;
}

std::unexpected<Errors> cannot(std::string_view what, const fs::path& file) { return fail(ErrorCode::internal, std::format("cannot {} {}", what, file.string())); }

Result<Bytes> read(const fs::path& file, std::uint64_t most = kLargest + sizeof(Head)) {
    std::error_code error;
    const std::uint64_t size = fs::file_size(file, error);
    if (error) return cannot("read", file);
    Bytes out(std::min(size, most));
    std::ifstream in(file, std::ios::binary);
    if (!in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(out.size()))) return cannot("read", file);
    return out;
}

// Written beside it and renamed, so that nobody ever sees half of it; who has the file before open keeps that one.
Result<void> write(const fs::path& file, std::initializer_list<std::span<const std::byte>> parts) {
    std::error_code error;
    const fs::path beside = file.string() + std::format(".{}.part", getpid());
    {
        std::ofstream out(beside, std::ios::binary | std::ios::trunc);
        for (const auto& part : parts) out.write(reinterpret_cast<const char*>(part.data()), static_cast<std::streamsize>(part.size()));
        out.close();
        if (out) fs::rename(beside, file, error);
        if (out && !error) return {};
    }
    fs::remove(beside, error);
    return cannot("write", file);
}

// With its API validation on, Metal puts a setting into the script that its own metal-tt refuses as unknown (macOS 26.6.1, Metal
// toolchain 32023.921). Empty, it says nothing and is left out. One that says something would be lost, which is an error.
constexpr std::string_view kValidation = "shader_validation_configuration";
Result<Json> without_validation(const Json& from) {
    if (const Json::Array* const list = from.as_array()) {
        Json out = Json::make_array();
        for (const Json& one : *list) {
            auto kept = without_validation(one);
            if (!kept) return kept;
            out.push(std::move(*kept));
        }
        return out;
    }
    if (const Json::Object* const object = from.as_object()) {
        Json::Object out;
        for (const auto& [name, value] : *object) {
            if (name == kValidation) {
                if (value.as_object() != nullptr && value.as_object()->empty()) continue;
                return fail(ErrorCode::conflict, std::format("Metal's validation is on, which metal-tt does not know: {} is {}", kValidation, write_json(value)));
            }
            auto kept = without_validation(value);
            if (!kept) return kept;
            out.emplace_back(name, std::move(*kept));
        }
        return Json(std::move(out));
    }
    return from;
}

fs::path packed_name(const fs::path& folder, std::string_view gpu_type) { return folder / (std::string(gpu_type) + ".pipelines"); }

// The one for this GPU, unpacked. Metal must not see a file with wrong bytes: some of them end the process, and others are used
// as if nothing were wrong (macOS 26.6.1).
Result<fs::path> unpacked(const ReadyPipelines& from, std::string_view gpu_type) {
    const fs::path file = packed_name(from.folder, gpu_type), out = from.cache / (std::string(gpu_type) + ".archive");
    const auto damaged = [&](std::string_view how) { return fail(ErrorCode::invalid_value, std::format("{} is damaged: {}", file.string(), how)); };
    std::error_code error;
    if (!fs::is_regular_file(file, error)) return fail(ErrorCode::not_found, std::format("there are none for {} in {}", gpu_type, from.folder.string()));
    const auto first = read(file, sizeof(Head));
    if (!first) return std::unexpected(first.error());
    Head head;
    if (first->size() != sizeof(Head)) return damaged("it ends too early");
    std::memcpy(&head, first->data(), sizeof(Head));
    if (head.mark != kMark || head.unpacked == 0 || head.unpacked > kLargest) return damaged("it does not begin as such a file does");

    const auto sound = [&] {
        if (fs::file_size(out, error) != head.unpacked || error) return false;
        const auto there = read(out);
        return there && sum_of(*there) == head.unpacked_sum;
    };
    if (sound()) return out;  // from an earlier start

    const auto all = read(file);
    if (!all) return std::unexpected(all.error());
    const auto packed = std::span(*all).subspan(sizeof(Head));
    if (packed.size() != head.packed || sum_of(packed) != head.packed_sum) return damaged("its bytes are not those that were written");
    Bytes bytes(head.unpacked + 1);  // one more, to notice what is longer
    const std::size_t made = compression_decode_buffer(reinterpret_cast<std::uint8_t*>(bytes.data()), bytes.size(), reinterpret_cast<const std::uint8_t*>(packed.data()),
                                                       packed.size(), nullptr, COMPRESSION_LZFSE);
    if (made != head.unpacked) return damaged("it cannot be unpacked");
    fs::create_directories(from.cache, error);
    if (auto written = write(out, {std::span(bytes).first(made)}); !written) return std::unexpected(written.error());
    if (!sound()) return fail(ErrorCode::internal, std::format("{} does not hold what was written to it", out.string()));
    return out;
}

}  // namespace

void DeviceState::open_ready() {
    if (desc.ready.folder.empty()) return;
    const auto file = unpacked(desc.ready, gpu_type);
    std::string why;
    bool harmless = false;  // a GPU that nobody compiled for, or a system that is newer or older
    if (file) {
        NSError* error = nil;
        ready = [metal newArchiveWithURL:[NSURL fileURLWithPath:ns(file->string())] error:&error];
        if (ready != nil) return;
        harmless = true;
        why = metal_errors(error, "Metal refuses them").front().message;
    } else {
        harmless = file.error().front().code == ErrorCode::not_found;
        why = file.error().front().message;
    }
    if (desc.logger != nullptr) desc.logger->log(harmless ? LogLevel::info : LogLevel::warn, "rhi", "no pipelines are ready, so each is compiled when it is first needed: " + why);
}

Result<void> DeviceState::start_recording(MTL4CompilerDescriptor* with) {
    if (desc.record_into.empty()) return {};
    std::error_code error;
    fs::create_directories(desc.record_into, error);
    if (error) return fail(ErrorCode::permission_denied, std::format("cannot make {}: {}", desc.record_into.string(), error.message()), "record_into");
    MTL4PipelineDataSetSerializerDescriptor* d = [MTL4PipelineDataSetSerializerDescriptor new];
    // Never CaptureBinaries, which keeps them compiled: with it Metal ends the process (docs/architecture/rhi.md).
    d.configuration = MTL4PipelineDataSetSerializerConfigurationCaptureDescriptors;
    recorded = [metal newPipelineDataSetSerializerWithDescriptor:d];
    if (recorded == nil) return fail(ErrorCode::internal, "Metal does not record pipelines");
    with.pipelineDataSetSerializer = recorded;
    return {};
}

// The script names the file that a library came from, so there has to be one.
Result<NSURL*> DeviceState::recorded_library(const ShaderProgram& program) const {
    const auto bytes = std::as_bytes(std::span(program.code));
    const Sum sum = sum_of(bytes);
    std::string name;
    for (std::size_t i = 0; i < 12; ++i) name += std::format("{:02x}", sum[i]);
    const fs::path file = fs::absolute(desc.record_into) / (name + ".metallib");
    std::error_code error;
    if (!fs::is_regular_file(file, error))
        if (auto written = write(file, {bytes}); !written) return std::unexpected(written.error());
    return [NSURL fileURLWithPath:ns(file.string())];
}

}  // namespace detail

using namespace detail;

Result<void> Device::write_pipeline_script(const std::filesystem::path& file) {
    @autoreleasepool {
        const auto failed = [&](Errors why) { return state_->failure("write pipeline script", std::move(why)); };
        if (state_->recorded == nil) return failed({Error{.code = ErrorCode::conflict, .message = "the device was made without DeviceDesc::record_into"}});
        const auto turn = compile_turn();
        NSError* error = nil;
        NSData* script = [state_->recorded serializeAsPipelinesScriptWithError:&error];
        if (script == nil) return failed(metal_errors(error, "Metal"));
        const auto parsed = parse_json(std::string_view(static_cast<const char*>(script.bytes), script.length));
        if (!parsed) return failed(parsed.error());
        const auto known = without_validation(*parsed);
        if (!known) return failed(known.error());
        const std::string text = write_json(*known);
        if (auto written = write(file, {std::as_bytes(std::span(text))}); !written) return failed(std::move(written.error()));
        return {};
    }
}

Result<void> pack_pipelines(const std::filesystem::path& compiled, std::string_view gpu_type, const std::filesystem::path& folder) {
    if (gpu_type.empty() || !std::ranges::all_of(gpu_type, [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'; })) return bad("gpu_type", "not a type of GPU");
    const auto bytes = read(compiled);
    if (!bytes) return std::unexpected(bytes.error());
    if (bytes->empty() || bytes->size() > kLargest) return bad("compiled", std::format("{} holds {} bytes", compiled.string(), bytes->size()));
    std::vector<std::byte> packed(bytes->size() + 4096);  // what does not shrink grows by a few bytes
    packed.resize(compression_encode_buffer(reinterpret_cast<std::uint8_t*>(packed.data()), packed.size(), reinterpret_cast<const std::uint8_t*>(bytes->data()),
                                            bytes->size(), nullptr, COMPRESSION_LZFSE));
    if (packed.empty()) return fail(ErrorCode::internal, std::format("cannot pack {}", compiled.string()));
    const Head head{.packed = packed.size(), .unpacked = bytes->size(), .packed_sum = sum_of(packed), .unpacked_sum = sum_of(*bytes)};
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    return write(packed_name(folder, gpu_type), {std::as_bytes(std::span(&head, 1)), packed});
}

}  // namespace aether::rhi
