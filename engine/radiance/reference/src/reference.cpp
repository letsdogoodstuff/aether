#include "aether/radiance/reference.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>

namespace aether::radiance {
namespace {

using rhi::Use;
using Buffer = rhi::Owned<rhi::BufferHandle>;
using Clock = std::chrono::steady_clock;
using Sum = std::array<float, 4>;

constexpr std::size_t kLayers = 9;
constexpr std::uint32_t kGroup = 8;
constexpr std::uint32_t kTableSize = 64;  // of brdf.slang

// Params of path_trace.slang.
struct Block {
    RtSceneView scene;
    std::array<float, 4> eye{}, forward{}, right{}, up{};
    std::uint32_t width = 0, height = 0, first_row = 0, sampling = 0;
    std::uint32_t first_sample = 0, samples = 0, first_bounce = 0, last_bounce = 0;
    std::uint32_t seed = 0, model = 0, roulette_from = 0;
    float clamp_indirect = 0;
    rhi::Descriptor brdf_table{}, clamped{}, sums{};
    std::uint64_t pad = 0;
};
static_assert(sizeof(Block) == 304);

constexpr std::string_view kMagic = "AETHREF3";
struct Header {
    std::uint32_t width, height, first_bounce, last_bounce, sampling, model, seed, roulette_from;
    float clamp_indirect;
    std::array<float, 16> camera;
    float fov_y;
    std::uint32_t orthographic;
    float ortho_height;
    std::uint32_t samples;
    std::uint32_t key_size;
};
Header header(const ReferenceSettings& s, const ReferenceCamera& c) {
    return {s.width, s.height, s.first_bounce, s.last_bounce, static_cast<std::uint32_t>(s.sampling), static_cast<std::uint32_t>(s.model), s.seed, s.roulette_from,
            s.clamp_indirect, c.transform.m, c.fov_y, c.orthographic ? 1u : 0u, c.ortho_height, 0, 0};
}

}  // namespace

ReferenceImage::Rgb ReferenceImage::total(std::size_t i) const {
    Rgb sum{};
    for (const auto* layer : {&emission, &direct_diffuse, &indirect_diffuse, &direct_specular, &indirect_specular})
        for (std::size_t c = 0; c < 3; ++c) sum[c] += (*layer)[i][c];
    return sum;
}

struct ReferenceTracer::State {
    State(rhi::Device& d, const RtScene& s) : device(&d), scene(&s) {}

    rhi::Device* device;
    const RtScene* scene;
    rhi::Owned<rhi::PipelineHandle> pipeline;
    rhi::Owned<rhi::TextureHandle> table;
    rhi::Owned<rhi::SamplerHandle> clamped;
    rhi::Descriptor table_descriptor, clamped_descriptor;

    ReferenceSettings settings;
    ReferenceCamera camera;
    Buffer sums;
    std::uint32_t samples = 0;
    double ms_per_sample = 0;  // of one pixel, from the last submission; 0: unknown
    bool started = false;

    std::uint64_t bytes() const { return std::uint64_t{settings.width} * settings.height * kLayers * sizeof(Sum); }
    Result<void> run(const auto& record) {
        auto list = device->begin_commands(rhi::QueueType::graphics, "reference");
        if (!list) return std::unexpected(list.error());
        record(*list);
        auto submission = device->submit(std::move(*list));
        if (!submission) return std::unexpected(submission.error());
        return device->wait(*submission, std::chrono::seconds(30));
    }
    // Copies the sums to `out`, or `in` to the sums.
    Result<void> transfer(std::span<std::byte> out, std::span<const std::byte> in);
};

Result<ReferenceTracer> ReferenceTracer::create(rhi::Device& device, const RtScene& scene, const ReferencePrograms& programs) {
    auto s = std::make_unique<State>(device, scene);
    auto pipeline = device.create_compute_pipeline(programs.path_trace, {.entry = "path_trace", .intersection = scene.intersection(), .label = "reference"});
    if (!pipeline) return std::unexpected(pipeline.error());
    s->pipeline = std::move(*pipeline);
    auto table_pipeline = device.create_compute_pipeline(programs.brdf_table, {.entry = "brdf_table", .label = "brdf table"});
    if (!table_pipeline) return std::unexpected(table_pipeline.error());

    auto table = device.create_texture({.format = rhi::Format::rg32_float, .width = kTableSize, .height = kTableSize, .usage = rhi::TextureUsage::sampled | rhi::TextureUsage::storage,
                                        .category = rhi::MemoryCategory::radiance, .label = "brdf table"});
    if (!table) return std::unexpected(table.error());
    auto sampler = device.create_sampler({.mip = rhi::Filter::nearest, .address = rhi::AddressMode::clamp});
    if (!sampler) return std::unexpected(sampler.error());
    auto target = device.storage_descriptor(*table), read = device.texture_descriptor(*table), clamped = device.sampler_descriptor(*sampler);
    for (const auto* d : {&target, &read, &clamped})
        if (!*d) return std::unexpected(d->error());
    auto done = s->run([&](rhi::CommandList& c) {
        c.barrier(*table, Use::none, Use::compute_write);
        c.bind_pipeline(*table_pipeline);
        c.bind_block(0, *target);
        c.dispatch(kTableSize / kGroup, kTableSize / kGroup);
        c.barrier(*table, Use::compute_write, Use::compute_read);
    });
    if (!done) return std::unexpected(done.error());
    s->table = std::move(*table);
    s->clamped = std::move(*sampler);
    s->table_descriptor = *read;
    s->clamped_descriptor = *clamped;
    return ReferenceTracer(std::move(s));
}
ReferenceTracer::ReferenceTracer(std::unique_ptr<State> state) : state_(std::move(state)) {}
ReferenceTracer::ReferenceTracer(ReferenceTracer&&) noexcept = default;
ReferenceTracer& ReferenceTracer::operator=(ReferenceTracer&&) noexcept = default;
ReferenceTracer::~ReferenceTracer() = default;

// Without the table the sky would be dark, or noisy, and nothing would say why.
static Result<void> can_sample(const RtSceneView& view) {
    if ((view.flags & kRtNoSkyTable) == 0) return {};
    return fail(ErrorCode::invalid_value, "the path tracer samples the sky by a table, which a sky given as a texture handle does not have; give the scene the sky's texels", "sky");
}

Result<void> ReferenceTracer::start(const ReferenceSettings& settings, const ReferenceCamera& camera) {
    State& s = *state_;
    if (settings.width == 0 || settings.height == 0 || settings.width > 16384 || settings.height > 16384) return fail(ErrorCode::invalid_value, "the image size must be 1 to 16384", "width");
    if (settings.last_bounce > kMaxBounces || settings.first_bounce > settings.last_bounce)
        return fail(ErrorCode::invalid_value, std::format("bounces must satisfy first <= last <= {}", kMaxBounces), "last_bounce");
    if (const auto view = s.scene->view(s.pipeline); view)
        if (auto ok = can_sample(*view); !ok) return ok;
    s.started = false;
    s.settings = settings;
    s.camera = camera;
    s.samples = 0;
    s.ms_per_sample = 0;
    auto sums = s.device->create_buffer({.size = s.bytes(), .category = rhi::MemoryCategory::radiance, .label = "reference sums"});
    if (!sums) return std::unexpected(sums.error());
    s.sums = std::move(*sums);
    auto cleared = s.run([&](rhi::CommandList& c) {
        c.fill_buffer(s.sums, 0, s.bytes(), 0);
        c.barrier(Use::copy_write, Use::compute_write);
    });
    s.started = cleared.has_value();
    return cleared;
}

Result<ReferenceProgress> ReferenceTracer::advance(std::uint32_t target, double seconds, double submission_ms) {
    State& s = *state_;
    if (!s.started) return fail(ErrorCode::conflict, "start an image first");
    const ReferenceSettings& set = s.settings;
    const auto view = s.scene->view(s.pipeline);
    if (!view) return std::unexpected(view.error());
    if (auto ok = can_sample(*view); !ok) return std::unexpected(ok.error());
    const auto sums = s.device->buffer_descriptor(s.sums);
    if (!sums) return std::unexpected(sums.error());

    Block block{.scene = *view, .width = set.width, .height = set.height, .sampling = static_cast<std::uint32_t>(set.sampling), .first_bounce = set.first_bounce, .last_bounce = set.last_bounce,
                .seed = set.seed, .model = static_cast<std::uint32_t>(set.model), .roulette_from = set.roulette_from, .clamp_indirect = set.clamp_indirect,
                .brdf_table = s.table_descriptor, .clamped = s.clamped_descriptor, .sums = *sums};
    const auto& m = s.camera.transform.m;
    const float half = s.camera.orthographic ? s.camera.ortho_height / 2 : std::tan(s.camera.fov_y / 2);
    const float wide = half * static_cast<float>(set.width) / static_cast<float>(set.height);
    block.eye = {m[12], m[13], m[14], s.camera.orthographic ? 1.0f : 0.0f};
    block.forward = {-m[8], -m[9], -m[10], 0};
    block.right = {m[0] * wide, m[1] * wide, m[2] * wide, 0};
    block.up = {m[4] * half, m[5] * half, m[6] * half, 0};

    ReferenceProgress progress;
    const auto begin = Clock::now();
    const double pixels = static_cast<double>(set.width) * set.height;
    while (s.samples < target && std::chrono::duration<double>(Clock::now() - begin).count() < seconds) {
        // Either several samples for the whole image, or one sample cut into bands. An unknown cost starts small.
        const double affordable = s.ms_per_sample > 0 ? submission_ms / s.ms_per_sample : 65536;
        const auto passes = static_cast<std::uint32_t>(std::clamp(affordable / pixels, 1.0, static_cast<double>(std::min(target - s.samples, 256u))));
        std::uint32_t row = 0;
        while (row < set.height) {
            const double now = s.ms_per_sample > 0 ? submission_ms / s.ms_per_sample : 65536;
            std::uint32_t rows = set.height - row;
            if (now < pixels * passes) rows = std::min(rows, std::max(kGroup, static_cast<std::uint32_t>(now / set.width / passes) / kGroup * kGroup));
            block.first_row = row;
            block.first_sample = s.samples;
            block.samples = passes;
            auto list = s.device->begin_commands(rhi::QueueType::graphics, "reference");
            if (!list) return std::unexpected(list.error());
            {
                const auto scope = list->pass("path trace");
                list->bind_pipeline(s.pipeline);
                list->bind_block(0, block);
                list->dispatch((set.width + kGroup - 1) / kGroup, (rows + kGroup - 1) / kGroup);
                list->barrier(Use::compute_write, Use::compute_read | Use::compute_write);
            }
            const auto submitted = Clock::now();
            auto submission = s.device->submit(std::move(*list));
            if (!submission) return std::unexpected(submission.error());
            if (auto ok = s.device->wait(*submission, std::chrono::seconds(30)); !ok) return std::unexpected(ok.error());
            // By the wall clock, which can only overstate. The device's pass timer read less than 60% of it for 48 of 300
            // equal submissions, and a cost believed too low makes the next submission too long.
            const double ms = std::chrono::duration<double, std::milli>(Clock::now() - submitted).count();
            progress.gpu_ms += ms;
            progress.longest_submission_ms = std::max(progress.longest_submission_ms, ms);
            const double cost = ms / (static_cast<double>(set.width) * rows * passes);
            // Rise at once, and fall slowly, since bands differ in cost.
            s.ms_per_sample = std::max({cost, s.ms_per_sample * 0.5, 1e-9});
            row += rows;
        }
        s.samples += passes;
    }
    progress.samples = s.samples;
    progress.done = s.samples >= target;
    return progress;
}

Result<void> ReferenceTracer::State::transfer(std::span<std::byte> out, std::span<const std::byte> in) {
    const bool reading = !out.empty();
    auto staging = device->create_buffer({.size = bytes(), .memory = reading ? rhi::MemoryType::readback : rhi::MemoryType::upload, .category = rhi::MemoryCategory::staging, .label = "reference sums"});
    if (!staging) return std::unexpected(staging.error());
    auto mapped = device->map(*staging);
    if (!mapped) return std::unexpected(mapped.error());
    if (!reading) std::memcpy(mapped->data(), in.data(), in.size());
    auto done = run([&](rhi::CommandList& c) {
        if (reading) {
            c.barrier(Use::compute_write, Use::copy_read);
            c.copy_buffer(sums, 0, *staging, 0, bytes());
        } else {
            c.barrier(Use::compute_write, Use::copy_write);
            c.copy_buffer(*staging, 0, sums, 0, bytes());
            c.barrier(Use::copy_write, Use::compute_read | Use::compute_write);
        }
    });
    if (done && reading) std::memcpy(out.data(), mapped->data(), out.size());
    return done;
}

Result<ReferenceImage> ReferenceTracer::image() {
    State& s = *state_;
    if (!s.started || s.samples == 0) return fail(ErrorCode::conflict, "the image has no samples yet");
    const std::size_t pixels = std::size_t{s.settings.width} * s.settings.height;
    std::vector<Sum> sums(pixels * kLayers);
    if (auto ok = s.transfer(std::as_writable_bytes(std::span(sums)), {}); !ok) return std::unexpected(ok.error());

    ReferenceImage image{.width = s.settings.width, .height = s.settings.height, .samples = s.samples};
    const auto layer = [&](std::size_t number, std::vector<ReferenceImage::Rgb>& out, bool per_hit) {
        out.resize(pixels);
        for (std::size_t i = 0; i < pixels; ++i) {
            const Sum& v = sums[number * pixels + i];
            const float divisor = per_hit ? std::max(sums[5 * pixels + i][3], 1.0f) : static_cast<float>(s.samples);
            out[i] = {v[0] / divisor, v[1] / divisor, v[2] / divisor};
        }
    };
    layer(0, image.emission, false);
    layer(1, image.direct_diffuse, false);
    layer(2, image.indirect_diffuse, false);
    layer(3, image.direct_specular, false);
    layer(4, image.indirect_specular, false);
    layer(5, image.albedo, true);
    layer(6, image.normal, true);
    layer(7, image.analytic_diffuse, false);
    layer(8, image.analytic_specular, false);
    image.depth.resize(pixels);
    image.error.resize(pixels);
    const double n = s.samples;
    for (std::size_t i = 0; i < pixels; ++i) {
        const float hits = sums[5 * pixels + i][3];
        image.depth[i] = hits > 0 ? sums[6 * pixels + i][3] / hits : 1e10f;
        const ReferenceImage::Rgb t = image.total(i);
        const double mean = 0.2126 * static_cast<double>(t[0]) + 0.7152 * static_cast<double>(t[1]) + 0.0722 * static_cast<double>(t[2]);
        const double variance = static_cast<double>(sums[4 * pixels + i][3]) / n - mean * mean;
        image.error[i] = static_cast<float>(std::sqrt(std::max(variance, 0.0) / std::max(n - 1, 1.0)));
        image.rays += static_cast<double>(sums[i][3]);
    }
    return image;
}

Result<std::string> ReferenceTracer::save(std::string_view scene_key) {
    State& s = *state_;
    if (!s.started) return fail(ErrorCode::conflict, "start an image first");
    Header h = header(s.settings, s.camera);
    h.samples = s.samples;
    h.key_size = static_cast<std::uint32_t>(scene_key.size());
    std::string out(kMagic);
    out.append(reinterpret_cast<const char*>(&h), sizeof(h)).append(scene_key);
    const std::size_t at = out.size();
    out.resize(at + s.bytes());
    if (auto ok = s.transfer(std::as_writable_bytes(std::span(out).subspan(at)), {}); !ok) return std::unexpected(ok.error());
    return out;
}

Result<void> ReferenceTracer::load(std::string_view state, std::string_view scene_key) {
    State& s = *state_;
    if (!s.started) return fail(ErrorCode::conflict, "start the same image first");
    Header h{};
    const std::size_t prefix = kMagic.size() + sizeof(h);
    if (state.size() < prefix || !state.starts_with(kMagic)) return fail(ErrorCode::invalid_value, "not a saved reference image");
    std::memcpy(&h, state.data() + kMagic.size(), sizeof(h));
    Header expected = header(s.settings, s.camera);
    expected.samples = h.samples;
    expected.key_size = h.key_size;
    if (std::memcmp(&h, &expected, sizeof(h)) != 0 || h.key_size != scene_key.size() || state.substr(prefix, h.key_size) != scene_key)
        return fail(ErrorCode::conflict, "the saved image has other settings, another camera or another scene");
    if (state.size() != prefix + h.key_size + s.bytes()) return fail(ErrorCode::invalid_value, "the saved image is cut short");
    if (auto ok = s.transfer({}, std::as_bytes(std::span(state)).subspan(prefix + h.key_size)); !ok) return ok;
    s.samples = h.samples;
    return {};
}

}  // namespace aether::radiance
