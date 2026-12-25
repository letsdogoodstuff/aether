#include "runner.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <span>

#include "engine_program.h"

namespace lab {
using namespace aether;
using namespace aether::radiance;
using rhi::Use;
namespace fs = std::filesystem;
namespace {

struct Params {
    RtSceneView scene;
    Mat4 clip_from_world, previous_clip_from_world;
    std::array<float, 4> eye, forward, right, up;
    std::array<std::uint32_t, 2> size;
    std::array<float, 2> jitter;
    std::uint32_t frame, samples, pad0 = 0, pad1 = 0;
    rhi::Descriptor depth, normal, albedo, surface, emissive, motion, light, pad2{};
};
constexpr std::array<const char*, 6> kSurfaces{"depth", "normal", "albedo", "surface", "emissive", "motion"};

Vec3 sub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 scaled(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
Vec3 unit(Vec3 a) { return scaled(a, 1 / std::sqrt(dot(a, a))); }
std::array<float, 4> four(Vec3 v, float w) { return {v.x, v.y, v.z, w}; }

}  // namespace

#define TRY(name, expression) \
    auto name##_result = (expression); \
    if (!name##_result) return std::unexpected(name##_result.error()); \
    auto name = std::move(*name##_result)

Eye look(Vec3 position, Vec3 target, float fov_y, float aspect) {
    const Vec3 f = unit(sub(target, position)), r = unit(cross(f, {0, 1, 0})), u = cross(r, f);
    const float t = std::tan(fov_y / 2), n = 0.05f, z = 500;
    Eye e;
    e.camera_to_world = {{r.x, r.y, r.z, 0, u.x, u.y, u.z, 0, -f.x, -f.y, -f.z, 0, position.x, position.y, position.z, 1}};
    e.view = {.eye = position, .forward = f, .right = scaled(r, t * aspect), .up = scaled(u, t), .near_plane = n, .far_plane = z};
    // clip = (x / (t aspect), y / t, n (far - w) / (far - n), w) with w the distance along the viewing direction.
    const auto row = [&](Vec3 axis, float s, float w) { return std::array<float, 4>{axis.x * s, axis.y * s, axis.z * s, -dot(axis, position) * s + w}; };
    const std::array<std::array<float, 4>, 4> rows{row(r, 1 / (t * aspect), 0), row(u, 1 / t, 0), row(f, -n / (z - n), n * z / (z - n)), row(f, 1, 0)};
    for (std::size_t i = 0; i < 4; ++i)
        for (std::size_t j = 0; j < 4; ++j) e.view.clip_from_world.m[j * 4 + i] = rows[i][j];
    e.view.previous_clip_from_world = e.view.clip_from_world;
    return e;
}

std::array<float, 2> jitter_of(int frame) {
    const auto k = static_cast<float>(frame % 32);
    return {std::fmod(0.5f + k * 0.7548777f, 1.0f) - 0.5f, std::fmod(0.5f + k * 0.5698403f, 1.0f) - 0.5f};
}

fs::path shader_root() {
    const char* other = std::getenv("AETHER_LAB_SHADERS");
    return other != nullptr ? other : AETHER_SHADER_ROOT;
}

namespace {
std::vector<fs::path> include_dirs() { return {shader_root() / "radiance/realtime", shader_root() / "radiance/rt_scene", shader_root()}; }

Result<rhi::ShaderProgram> compiled(shader::Compiler& compiler, const shader::CompileRequest& request) {
    auto out = compiler.compile(request);
    if (!out.program) return std::unexpected(shader::to_errors(out.diagnostics));
    return std::move(*out.program);
}
}  // namespace

Result<rhi::ShaderProgram> load_shader(shader::Compiler& compiler, const fs::path& path) { return compiled(compiler, {.source = path, .include_dirs = include_dirs()}); }

Result<Runner> Runner::create(rhi::Device& device, shader::Compiler& compiler, const RtScene& scene, std::uint32_t width, std::uint32_t height, const GiSettings& settings) {
    Runner r;
    r.device_ = &device, r.scene_ = &scene, r.width_ = width, r.height_ = height;
    TRY(gi, RealtimeGi::create(device, scene, {.width = width, .height = height, .settings = settings, .load = [&](std::string_view name) {
        return compiled(compiler, engine_program(shader_root() / "radiance/realtime", name, include_dirs()));
    }}));
    r.gi_ = std::make_unique<RealtimeGi>(std::move(gi));
    TRY(program, load_shader(compiler, AETHER_LAB_SHADER));
    TRY(surfaces, device.create_compute_pipeline(program, {.entry = "surfaces", .intersection = scene.intersection(), .label = "lab.surfaces"}));
    TRY(direct, device.create_compute_pipeline(program, {.entry = "direct", .intersection = scene.intersection(), .label = "lab.direct"}));
    TRY(layer, device.create_compute_pipeline(program, {.entry = "layer", .intersection = scene.intersection(), .label = "lab.layer"}));
    r.surfaces_ = std::move(surfaces), r.direct_ = std::move(direct), r.layer_ = std::move(layer);
    using rhi::Format;
    for (const auto& [name, format] : {std::pair{"depth", Format::r32_float}, {"normal", Format::rg32_uint}, {"albedo", Format::rgba16_float}, {"surface", Format::rgba16_float},
                                       {"emissive", Format::rgba16_float}, {"motion", Format::rg16_float}, {"light", Format::rgba16_float}, {"shown", Format::rgba16_float}}) {
        TRY(texture, device.create_texture({.format = format, .width = width, .height = height, .usage = rhi::TextureUsage::sampled | rhi::TextureUsage::storage,
                                            .category = rhi::MemoryCategory::render_target, .label = name}));
        r.textures_.emplace(name, std::move(texture));
    }
    return r;
}

Result<std::vector<std::byte>> Runner::parameters(const Eye& eye, rhi::PipelineHandle pipeline, std::uint32_t frame, std::uint32_t samples) {
    TRY(scene, scene_->view(pipeline));
    const auto storage = [&](const char* name) { return *device_->storage_descriptor(textures_.at(name)); };
    const Params p{scene, eye.view.clip_from_world, previous_, four(eye.view.eye, 0), four(eye.view.forward, eye.view.near_plane), four(eye.view.right, eye.view.far_plane), four(eye.view.up, 0),
                   {width_, height_}, eye.view.jitter, frame, samples, 0, 0, storage("depth"), storage("normal"), storage("albedo"), storage("surface"), storage("emissive"), storage("motion"), storage("light"), {}};
    const auto bytes = std::as_bytes(std::span(&p, 1));
    return std::vector<std::byte>(bytes.begin(), bytes.end());
}

Result<void> Runner::frame(rhi::CommandList& c, const Eye& eye, const RtFrame& scene, bool cut) {
    if (number_++ == 0) {
        previous_ = eye.view.clip_from_world;
        for (const char* t : kSurfaces) c.barrier(textures_.at(t), Use::none, Use::compute_read);
        c.barrier(textures_.at("shown"), Use::none, Use::compute_read);
        c.barrier(textures_.at("light"), Use::none, Use::compute_read);
    }
    TRY(p, parameters(eye, surfaces_, number_, 1));
    {
        const auto pass = c.pass("lab.surfaces");
        record_surfaces(c, p);
        for (const char* t : kSurfaces) c.barrier(textures_.at(t), Use::compute_write, Use::compute_read);
    }
    GiInputs in{.surfaces = {textures_.at("depth"), textures_.at("normal"), textures_.at("albedo"), textures_.at("surface"), textures_.at("motion")}, .view = eye.view, .cut = cut};
    in.view.previous_clip_from_world = previous_;
    previous_ = eye.view.clip_from_world;
    return gi_->record(c, scene, in);
}

Result<Image> Runner::read(const std::string& name) {
    const rhi::TextureHandle t = name == "result" ? gi_->result() : textures_.at(name).get();
    const rhi::Format format = name == "depth" ? rhi::Format::r32_float : name == "motion" ? rhi::Format::rg16_float : name == "normal" ? rhi::Format::rg32_uint : rhi::Format::rgba16_float;
    const std::uint32_t pitch = rhi::copy_row_pitch(format, width_), size = rhi::bytes_per_pixel(format);
    TRY(staging, device_->create_buffer({.size = std::uint64_t{pitch} * height_, .memory = rhi::MemoryType::readback, .label = "lab readback"}));
    TRY(c, device_->begin_commands());
    c.barrier(t, Use::compute_read, Use::copy_read);
    c.copy_texture_to_buffer(t, 0, 0, staging, 0);
    c.barrier(t, Use::copy_read, Use::compute_read);
    TRY(submission, device_->submit(std::move(c)));
    if (auto done = device_->wait(submission); !done) return std::unexpected(done.error());
    TRY(bytes, device_->map(staging));
    Image image{width_, height_, std::vector<Rgb>(std::size_t{width_} * height_)};
    for (std::size_t y = 0; y < height_; ++y)
        for (std::size_t x = 0; x < width_; ++x) {
            Rgb& out = image.pixels[y * width_ + x];
            const std::byte* from = bytes.data() + y * pitch + x * size;
            if (format == rhi::Format::r32_float || format == rhi::Format::rg32_uint) std::memcpy(out.data(), from, size);
            else {
                std::array<_Float16, 4> v{};
                std::memcpy(v.data(), from, size);
                out = {static_cast<float>(v[0]), static_cast<float>(v[1]), static_cast<float>(v[2])};
            }
        }
    return image;
}

Result<Image> Runner::show(GiImage which, float scale) {
    TRY(c, device_->begin_commands());
    c.barrier(textures_.at("shown"), Use::compute_read, Use::compute_write);
    if (auto shown = gi_->show(c, which, scale, textures_.at("shown")); !shown) return std::unexpected(shown.error());
    c.barrier(textures_.at("shown"), Use::compute_write, Use::compute_read);
    TRY(submission, device_->submit(std::move(c)));
    if (auto done = device_->wait(submission); !done) return std::unexpected(done.error());
    return read("shown");
}

void Runner::record_surfaces(rhi::CommandList& c, std::span<const std::byte> block) {
    for (const char* t : kSurfaces) c.barrier(textures_.at(t), Use::compute_read, Use::compute_write);
    c.bind_pipeline(surfaces_);
    c.bind_block(0, block);
    c.dispatch((width_ + 7) / 8, (height_ + 7) / 8);
}

Result<Image> Runner::draw(const Eye& eye, rhi::PipelineHandle pipeline, std::uint32_t frame) {
    TRY(surfaces, parameters(eye, surfaces_, frame, 1));
    TRY(p, parameters(eye, pipeline, frame, 8));
    TRY(c, device_->begin_commands());
    record_surfaces(c, surfaces);
    c.barrier(Use::compute_write, Use::compute_read | Use::compute_write);
    c.barrier(textures_.at("light"), Use::compute_read, Use::compute_write);
    c.bind_pipeline(pipeline);
    c.bind_block(0, p);
    c.dispatch((width_ + 7) / 8, (height_ + 7) / 8);
    c.barrier(textures_.at("light"), Use::compute_write, Use::compute_read);
    for (const char* t : kSurfaces) c.barrier(textures_.at(t), Use::compute_write, Use::compute_read);
    TRY(submission, device_->submit(std::move(c)));
    if (auto done = device_->wait(submission); !done) return std::unexpected(done.error());
    return read("light");
}

Result<Image> Runner::average(Eye eye, rhi::PipelineHandle pipeline, std::uint32_t passes) {
    const Eye centre = eye;
    Image sum{width_, height_, std::vector<Rgb>(std::size_t{width_} * height_)};
    for (std::uint32_t i = 0; i < passes; ++i) {
        eye.view.jitter = jitter_of(static_cast<int>(i));
        TRY(one, draw(eye, pipeline, i));
        for (std::size_t j = 0; j < one.pixels.size(); ++j)
            for (std::size_t n = 0; n < 3; ++n) sum.pixels[j][n] += one.pixels[j][n] / static_cast<float>(passes);
    }
    if (auto restored = draw(centre, layer_, 0); !restored) return restored;
    return sum;
}
Result<Image> Runner::diffuse_layer(const Eye& eye) { return average(eye, layer_, 16); }
Result<Image> Runner::direct_light(const Eye& eye, std::uint32_t passes) { return average(eye, direct_, passes); }

}  // namespace lab
