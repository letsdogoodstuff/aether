#pragma once

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <memory>

#include "../realtime/lab/engine_program.h"
#include "../realtime/lab/runner.h"
#include "../reference/scenes.h"
#include "aether/radiance/reflections.h"

namespace test {

inline RtMaterial matte(float albedo, float nits = 0) { return {.base_color = {albedo, albedo, albedo}, .emissive = {nits, nits, nits}, .roughness = 1, .specular = 0}; }
inline RtMaterial metal(float roughness) { return {.base_color = {0.9f, 0.9f, 0.9f}, .roughness = roughness, .metallic = 1}; }

// The realtime GI and the reflections in a scene of the test's making.
class Stage {
public:
    SceneData data;
    RtScene scene;
    lab::Eye eye;
    std::uint32_t width, height;

    Stage(SceneData d, Vec3 from, Vec3 to, ReflectionSettings settings = {}, std::uint32_t w = 320, std::uint32_t h = 192)
        : data(std::move(d)), scene(make_scene(data)), eye(lab::look(from, to, kFovY, static_cast<float>(w) / static_cast<float>(h))), width(w), height(h) {
        const char *other_gi = std::getenv("AETHER_LAB_GI_SHADERS"), *other = std::getenv("AETHER_LAB_REFL_SHADERS");  // for experiments on a copy, as in the lab
        const std::filesystem::path root = AETHER_SHADER_ROOT, gi_shaders = other_gi != nullptr ? other_gi : AETHER_GI_SHADER_DIR, shaders = other != nullptr ? std::filesystem::path(other) : root / "radiance/reflections";
        const std::vector<std::filesystem::path> dirs{shaders, gi_shaders, root / "radiance/rt_scene", root};
        const auto compile = [&](const shader::CompileRequest& request) -> Result<rhi::ShaderProgram> {
            auto out = compiler().compile(request);
            if (!out.program) return std::unexpected(shader::to_errors(out.diagnostics));
            return std::move(*out.program);
        };
        gi_ = std::make_unique<RealtimeGi>(ok(RealtimeGi::create(device(), scene, {.width = w, .height = h, .load = [&](std::string_view name) { return compile(lab::engine_program(gi_shaders, name, dirs)); }})));
        reflections_ = std::make_unique<Reflections>(ok(Reflections::create(device(), scene, *gi_, {.width = w, .height = h, .settings = settings, .load = [&](std::string_view name) {
            return compile(lab::engine_program(shaders, name, dirs)); }})));
        surfaces_ = compute_pipeline(ok(compile({.source = AETHER_LAB_SHADER, .include_dirs = dirs})), "surfaces", scene.intersection());
        using rhi::Format;
        for (const auto& [name, format] : {std::pair{"depth", Format::r32_float}, {"normal", Format::rg32_uint}, {"albedo", Format::rgba16_float}, {"surface", Format::rgba16_float},
                                           {"emissive", Format::rgba16_float}, {"motion", Format::rg16_float}})
            textures_.emplace(name, texture(describe(format, name)));
        run([&](rhi::CommandList& c) { for (const auto& [name, t] : textures_) c.barrier(t, Use::none, Use::compute_read); });
    }

    // A cut: the camera jumped before the first of them. Without the GI its cells learn nothing new, as where only reflections look.
    void frames(int count, bool cut = false, bool with_gi = true) {
        for (int i = 0; i < count; ++i) {
            auto c = ok(device().begin_commands());
            const RtFrame changes = ok(scene.update(c, data.input()));
            eye.view.jitter = lab::jitter_of(number_);
            eye.view.previous_clip_from_world = number_ > 0 ? previous_ : eye.view.clip_from_world;
            previous_ = eye.view.clip_from_world;
            for (const auto& [name, t] : textures_) c.barrier(t, Use::compute_read, Use::compute_write);
            c.bind_pipeline(surfaces_);
            c.bind_block(0, parameters());
            c.dispatch((width + 7) / 8, (height + 7) / 8);
            for (const auto& [name, t] : textures_) c.barrier(t, Use::compute_write, Use::compute_read);
            const GiSurfaces g{textures_.at("depth"), textures_.at("normal"), textures_.at("albedo"), textures_.at("surface"), textures_.at("motion")};
            if (with_gi) ok(gi_->record(c, changes, {.surfaces = g, .view = eye.view, .cut = cut && i == 0}));
            ok(reflections_->record(c, changes, {.surfaces = g, .view = eye.view, .cut = cut && i == 0}));
            reflections_->copy_stats(c);
            ok(device().wait(ok(device().submit(std::move(c)))));
            ++number_;
        }
    }

    ReflectionSettings& settings() { return reflections_->settings(); }
    std::uint32_t rays() const { return ok(reflections_->read_stats()).rays; }  // that pixels asked for in the latest frame
    using Pixels = std::vector<std::array<float, 3>>;
    // The light that arrives within the lobe of each pixel, in nits, in the latest frame alone. Zero beside metal, if `only_metals`.
    Pixels result(bool only_metals = true) const {
        const auto light = read_texture_as<std::array<_Float16, 4>>(reflections_->result(), describe(rhi::Format::rgba16_float, ""), Use::compute_read);
        Pixels out(light.size());
        const std::vector<bool> shown = metals();
        for (std::size_t i = 0; i < out.size(); ++i)
            if (shown[i] || !only_metals) out[i] = {static_cast<float>(light[i][0]), static_cast<float>(light[i][1]), static_cast<float>(light[i][2])};
        return out;
    }
    std::vector<bool> metals() const {
        const auto surface = read_texture_as<std::array<_Float16, 4>>(textures_.at("surface"), describe(rhi::Format::rgba16_float, ""), Use::compute_read);
        std::vector<bool> out(surface.size());
        for (std::size_t i = 0; i < out.size(); ++i) out[i] = static_cast<float>(surface[i][1]) > 0.5f;
        return out;
    }
    struct Range { double low = 1e30, mean = 0, high = 0; std::size_t count = 0; };
    Range light() const {  // luminance on metal
        const Pixels image = result();
        const std::vector<bool> shown = metals();
        Range r;
        for (std::size_t i = 0; i < image.size(); ++i) {
            if (!shown[i]) continue;
            const double v = luminance(image[i]);
            CHECK(std::isfinite(v));
            r.low = std::min(r.low, v), r.high = std::max(r.high, v), r.mean += v;
            ++r.count;
        }
        REQUIRE(r.count > 0);
        r.mean /= static_cast<double>(r.count);
        return r;
    }
    ReferenceCamera reference_camera() const { return {.transform = eye.camera_to_world, .fov_y = kFovY}; }
    static constexpr float kFovY = 1.0f;

private:
    struct Params {  // of lab.slang
        RtSceneView scene;
        Mat4 clip_from_world, previous_clip_from_world;
        std::array<float, 4> eye, forward, right, up;
        std::array<std::uint32_t, 2> size;
        std::array<float, 2> jitter;
        std::uint32_t frame, light_samples = 0, pad0 = 0, pad1 = 0;
        rhi::Descriptor depth, normal, albedo, surface, emissive, motion, gi, reflections, brdf_table, clamped, sums;
        std::array<std::uint32_t, 2> pad2{};
    };
    rhi::TextureDesc describe(rhi::Format format, std::string label) const {
        return {.format = format, .width = width, .height = height, .usage = rhi::TextureUsage::sampled | rhi::TextureUsage::storage, .category = rhi::MemoryCategory::render_target, .label = std::move(label)};
    }
    Params parameters() const {
        const auto four = [](Vec3 v, float w) { return std::array<float, 4>{v.x, v.y, v.z, w}; };
        const auto storage = [&](const char* name) { return ok(device().storage_descriptor(textures_.at(name))); };
        const GiView& v = eye.view;
        return {ok(scene.view(surfaces_)), v.clip_from_world, v.previous_clip_from_world, four(v.eye, 0), four(v.forward, v.near_plane), four(v.right, v.far_plane), four(v.up, 0), {width, height}, v.jitter,
                static_cast<std::uint32_t>(number_), 0, 0, 0, storage("depth"), storage("normal"), storage("albedo"), storage("surface"), storage("emissive"), storage("motion"), {}, {}, {}, {}, {}, {}};
    }
    std::unique_ptr<RealtimeGi> gi_;
    std::unique_ptr<Reflections> reflections_;
    Pipeline surfaces_;
    std::map<std::string, Texture> textures_;
    Mat4 previous_{};
    int number_ = 0;
};

}  // namespace test
