// Runs realtime GI and reflections on a scene of benchmarks/ and writes what the compare script and the eye need: EXR files with one
// layer per kind of light, and frame times by the wall clock. See usage().
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <functional>
#include <iostream>
#include <map>
#include <optional>

#include "aether/platform/files.h"
#include "aether/radiance/reference.h"
#include "aether/radiance/reflections.h"
#include "aether/shader/compiler.h"
#include "benchmark_scene.h"

using namespace aether;
using namespace aether::radiance;
using rhi::Use;
namespace fs = std::filesystem;
namespace {

using Clock = std::chrono::steady_clock;

[[noreturn]] void stop(std::string_view message) {
    std::cerr << "refl_lab: " << message << "\n";
    std::exit(1);
}
template <class T>
T must(Result<T> r) {
    if (!r) stop(r.error().front().path + ": " + r.error().front().message);
    if constexpr (!std::is_void_v<T>) return std::move(*r);
}

void usage() {
    std::cerr << "refl_lab <scene.json> [--camera name] [--size WxH] [--at animation_frame] [--animate] [--turn degrees_per_frame] [--slide metres_per_frame] [--hold n]\n"
                 "         [--frames n] [--average n] [--sequence n] [--views name,...] [--set key=value]... [--lights samples] [--bench frames] [--gate frames] [--passes rounds]\n"
                 "         [--versus rounds] [--with key=value]... [--first-frame n] [--out prefix]\n"
                 "After --frames frames, the average of --average frames goes to <prefix>.exr, each with its own jitter. --sequence n also writes every n-th\n"
                 "frame before that to <prefix>-<frame>.exr. Motion starts from a settled image. --hold n stands still at the n-th frame of the motion.\n"
                 "Runs with another --first-frame have other random numbers in the GI, whose light scatters by several percent from run to run.\n"
                 "--versus times what is given by --with, or by the shaders in AETHER_LAB_VERSUS_REFL_SHADERS and AETHER_LAB_VERSUS_GI_SHADERS, against\n"
                 "the rest of the options, by turns in one run.\n"
                 "keys: shadow bounces stages resolve temporal filter probes virtual jitter emissive fewer samples probe_samples history rays\n";
    std::exit(2);
}
struct Options {
    fs::path scene;
    std::string camera = "main", out = "out/refl";
    std::uint32_t width = 1280, height = 720, light_samples = 4, first_frame = 0;
    int at = 0, frames = 120, average = 32, sequence = 0, bench = 0, gate = 0, passes = 0, versus = 0, hold = -1;
    bool animate = false;
    float turn = 0, slide = 0;
    std::vector<ReflectionImage> views;
    std::map<std::string, float> set, with;  // `with`: also set in the other one of --versus
};
Options parse(int argc, char** argv) {
    Options o;
    const std::vector<std::string> args(argv + 1, argv + argc);
    for (std::size_t i = 0; i < args.size(); ++i) {
        const auto next = [&]() -> const std::string& { return i + 1 < args.size() ? args[++i] : (usage(), args[0]); };
        const std::string& a = args[i];
        if (a == "--camera") o.camera = next();
        else if (a == "--size") { if (std::sscanf(next().c_str(), "%ux%u", &o.width, &o.height) != 2) usage(); }
        else if (a == "--at") o.at = std::stoi(next());
        else if (a == "--animate") o.animate = true;
        else if (a == "--turn") o.turn = std::stof(next());
        else if (a == "--slide") o.slide = std::stof(next());
        else if (a == "--hold") o.hold = std::stoi(next());
        else if (a == "--frames") o.frames = std::stoi(next());
        else if (a == "--average") o.average = std::stoi(next());
        else if (a == "--sequence") o.sequence = std::stoi(next());
        else if (a == "--bench") o.bench = std::stoi(next());
        else if (a == "--gate") o.gate = std::stoi(next());
        else if (a == "--passes") o.passes = std::stoi(next());
        else if (a == "--versus") o.versus = std::stoi(next());
        else if (a == "--first-frame") o.first_frame = static_cast<std::uint32_t>(std::stoul(next()));
        else if (a == "--lights") o.light_samples = static_cast<std::uint32_t>(std::stoul(next()));
        else if (a == "--out") o.out = next();
        else if (a == "--set" || a == "--with") {
            const std::string& kv = next();
            const auto eq = kv.find('=');
            if (eq == std::string::npos) usage();
            (a == "--set" ? o.set : o.with)[kv.substr(0, eq)] = std::stof(kv.substr(eq + 1));
        } else if (a == "--views") {
            const std::string list = next() + ",";
            for (std::uint32_t v = 1; v < static_cast<std::uint32_t>(ReflectionImage::count); ++v)
                if (list == "all," || ("," + list).contains("," + std::string(to_string(static_cast<ReflectionImage>(v))) + ",")) o.views.push_back(static_cast<ReflectionImage>(v));
        } else if (o.scene.empty() && !a.starts_with("--")) o.scene = a;
        else usage();
    }
    if (o.scene.empty()) usage();
    return o;
}

struct Params {  // of lab.slang
    RtSceneView scene;
    Mat4 clip_from_world, previous_clip_from_world;
    std::array<float, 4> eye, forward, right, up;
    std::array<std::uint32_t, 2> size;
    std::array<float, 2> jitter;
    std::uint32_t frame, light_samples, pad0 = 0, pad1 = 0;
    rhi::Descriptor depth, normal, albedo, surface, emissive, motion, gi, reflections, brdf_table, clamped, sums;
    std::array<std::uint32_t, 2> pad2{};
};
constexpr std::array<const char*, 6> kSurfaces{"depth", "normal", "albedo", "surface", "emissive", "motion"};
constexpr std::array<const char*, 7> kLayers{"specular", "gi", "emission", "lights", "highlights", "reflectance", "radiance"};

Vec3 sub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 add(Vec3 a, Vec3 b, float s) { return {a.x + b.x * s, a.y + b.y * s, a.z + b.z * s}; }
Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 scaled(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
Vec3 unit(Vec3 a) { return scaled(a, 1 / std::sqrt(dot(a, a))); }
std::array<float, 4> four(Vec3 v, float w) { return {v.x, v.y, v.z, w}; }

GiView look(Vec3 position, Vec3 forward, float fov_y, float aspect) {
    const Vec3 f = unit(forward), r = unit(cross(f, {0, 1, 0})), u = cross(r, f);
    const float t = std::tan(fov_y / 2), n = 0.05f, z = 500;
    GiView v{.eye = position, .forward = f, .right = scaled(r, t * aspect), .up = scaled(u, t), .near_plane = n, .far_plane = z};
    const auto row = [&](Vec3 axis, float s, float w) { return std::array<float, 4>{axis.x * s, axis.y * s, axis.z * s, -dot(axis, position) * s + w}; };
    const std::array<std::array<float, 4>, 4> rows{row(r, 1 / (t * aspect), 0), row(u, 1 / t, 0), row(f, -n / (z - n), n * z / (z - n)), row(f, 1, 0)};
    for (std::size_t i = 0; i < 4; ++i)
        for (std::size_t j = 0; j < 4; ++j) v.clip_from_world.m[j * 4 + i] = rows[i][j];
    v.previous_clip_from_world = v.clip_from_world;
    return v;
}
std::array<float, 2> jitter_of(int frame) {  // 32 even points per pixel, over and over
    const auto k = static_cast<float>(frame % 32);
    return {std::fmod(0.5f + k * 0.7548777f, 1.0f) - 0.5f, std::fmod(0.5f + k * 0.5698403f, 1.0f) - 0.5f};
}

class Lab {
public:
    explicit Lab(const Options& options)
        : o(options), source(must(lab::BenchmarkScene::load(o.scene))), compiler({.cache_dir = fs::path(AETHER_LAB_BUILD_DIR) / "shader-cache", .module_dir = {}, .logger = &logger}),
          device(must(rhi::Device::create({.logger = &logger}))), scene(must(RtScene::create(device, {.build_triangles_per_frame = 4'000'000}))) {
        const lab::Camera* c = source.camera(o.camera);
        if (c == nullptr) stop("no camera '" + o.camera + "'");
        camera = *c;
        const auto settings = [](const std::map<std::string, float>& keys) {
            ReflectionSettings set;
            const auto value = [&](const char* key, auto& out) { if (const auto at = keys.find(key); at != keys.end()) out = static_cast<std::remove_reference_t<decltype(out)>>(at->second); };
            const auto flag = [&](const char* key, bool& out) { if (const auto at = keys.find(key); at != keys.end()) out = at->second != 0; };
            flag("shadow", set.shadow_rays), flag("resolve", set.resolve), flag("temporal", set.temporal), flag("filter", set.filter), flag("probes", set.probes);
            flag("virtual", set.virtual_motion), flag("jitter", set.cache_jitter), flag("emissive", set.emissive_rays), flag("fewer", set.fewer_rays);
            value("samples", set.resolve_samples), value("probe_samples", set.probe_samples), value("history", set.max_history), value("rays", set.rays_per_pixel), value("bounces", set.bounces), value("stages", set.stages);
            return set;
        };
        // For experiments on copies.
        const auto folder = [](const char* variable, fs::path normally) {
            const char* other = std::getenv(variable);
            return other != nullptr ? fs::path(other) : std::move(normally);
        };
        const fs::path root = AETHER_SHADER_ROOT, gi_shaders = folder("AETHER_LAB_GI_SHADERS", AETHER_GI_SHADER_DIR), shaders = folder("AETHER_LAB_REFL_SHADERS", root / "radiance/reflections");
        const auto compile_with = [this, root](const fs::path& path, const fs::path& own, const fs::path& of_gi) -> Result<rhi::ShaderProgram> {
            auto out = compiler.compile({.source = path, .include_dirs = {own, of_gi, root / "radiance/rt_scene", root}});
            if (!out.program) return std::unexpected(shader::to_errors(out.diagnostics));
            return std::move(*out.program);
        };
        const auto compile = [&](const fs::path& path) { return compile_with(path, shaders, gi_shaders); };
        gi = std::make_unique<RealtimeGi>(must(RealtimeGi::create(device, scene, {.width = o.width, .height = o.height, .settings = {.first_frame = o.first_frame}, .load = [&](std::string_view name) { return compile(gi_shaders / (std::string(name) + ".slang")); }})));
        const auto make = [&](const std::map<std::string, float>& keys, const fs::path& own, const fs::path& of_gi) {
            return std::make_unique<Reflections>(must(Reflections::create(device, scene, *gi, {.width = o.width, .height = o.height, .settings = settings(keys), .load = [&](std::string_view name) {
                return compile_with(own / (std::string(name) + ".slang"), own, of_gi); }})));
        };
        reflections = make(o.set, shaders, gi_shaders);
        if (o.versus > 0) {
            std::map<std::string, float> keys = o.with;
            keys.insert(o.set.begin(), o.set.end());
            other = make(keys, folder("AETHER_LAB_VERSUS_REFL_SHADERS", shaders), folder("AETHER_LAB_VERSUS_GI_SHADERS", gi_shaders));
        }
        const auto program = must(compile(AETHER_LAB_SHADER)), table_program = must(compile(root / "brdf_table.slang"));
        surfaces = must(device.create_compute_pipeline(program, {.entry = "surfaces", .intersection = scene.intersection(), .label = "lab.surfaces"}));
        compose = must(device.create_compute_pipeline(program, {.entry = "compose", .intersection = scene.intersection(), .label = "lab.compose"}));
        const auto table_pipeline = must(device.create_compute_pipeline(table_program, {.entry = "brdf_table", .label = "brdf table"}));
        using rhi::Format;
        const auto image = [&](const char* name, Format format, std::uint32_t width, std::uint32_t height) {
            textures.emplace(name, must(device.create_texture({.format = format, .width = width, .height = height, .usage = rhi::TextureUsage::sampled | rhi::TextureUsage::storage,
                                                               .category = rhi::MemoryCategory::render_target, .label = name})));
        };
        for (const auto& [name, format] : {std::pair{"depth", Format::r32_float}, {"normal", Format::rg32_uint}, {"albedo", Format::rgba16_float}, {"surface", Format::rgba16_float},
                                           {"emissive", Format::rgba16_float}, {"motion", Format::rg16_float}, {"shown", Format::rgba16_float}}) image(name, format, o.width, o.height);
        image("table", Format::rg32_float, 64, 64);
        clamped = must(device.create_sampler({.mip = rhi::Filter::nearest, .address = rhi::AddressMode::clamp}));
        sums = must(device.create_buffer({.size = layer_bytes() * kLayers.size(), .label = "lab sums"}));
        auto c0 = must(device.begin_commands());
        c0.barrier(textures.at("table"), Use::none, Use::compute_write);
        c0.bind_pipeline(table_pipeline);
        c0.bind_block(0, must(device.storage_descriptor(textures.at("table"))));
        c0.dispatch(8, 8);
        c0.barrier(textures.at("table"), Use::compute_write, Use::compute_read);
        for (const char* t : kSurfaces) c0.barrier(textures.at(t), Use::none, Use::compute_read);
        c0.barrier(textures.at("shown"), Use::none, Use::compute_read);
        must(device.wait(must(device.submit(std::move(c0)))));
    }
    std::uint64_t layer_bytes() const { return std::uint64_t{o.width} * o.height * 16; }

    // The camera and animation after `moved` frames of motion.
    void place(int moved) {
        if (o.hold >= 0) moved = o.hold;
        const Vec3 f = unit(sub(camera.target, camera.position));
        const float a = o.turn * static_cast<float>(moved) * 0.017453293f, s = std::sin(a), c = std::cos(a);
        const Vec3 turned{f.x * c - f.z * s, f.y, f.x * s + f.z * c}, side = unit(cross(f, {0, 1, 0}));
        view = look(add(camera.position, side, o.slide * static_cast<float>(moved)), turned, camera.fov_y, static_cast<float>(o.width) / static_cast<float>(o.height));
        animation_frame = o.at + (o.animate ? moved : 0);
    }
    Params parameters(rhi::PipelineHandle pipeline) {
        const auto storage = [&](const char* name) { return must(device.storage_descriptor(textures.at(name))); };
        return {must(scene.view(pipeline)), view.clip_from_world, view.previous_clip_from_world, four(view.eye, 0), four(view.forward, view.near_plane), four(view.right, view.far_plane), four(view.up, 0),
                {o.width, o.height}, view.jitter, static_cast<std::uint32_t>(number), o.light_samples, 0, 0, storage("depth"), storage("normal"), storage("albedo"), storage("surface"), storage("emissive"), storage("motion"),
                must(device.texture_descriptor(gi->result())), must(device.texture_descriptor(reflections->result())), must(device.texture_descriptor(textures.at("table"))), must(device.sampler_descriptor(clamped)),
                must(device.buffer_descriptor(sums)), {}};
    }
    enum Compose { no, first, more };
    rhi::Submission frame(int moved, Compose composing = no, bool stats = false, bool with_reflections = true) {
        auto c = must(device.begin_commands(rhi::QueueType::graphics, "lab"));
        place(moved);
        RtFrame changes;
        {
            const auto pass = c.pass("scene");
            changes = must(scene.update(c, source.at(animation_frame)));
        }
        view.jitter = jitter_of(number);
        if (number++ > 0) view.previous_clip_from_world = previous;
        previous = view.clip_from_world;
        {
            const auto pass = c.pass("lab.surfaces");
            for (const char* t : kSurfaces) c.barrier(textures.at(t), Use::compute_read, Use::compute_write);
            c.bind_pipeline(surfaces);
            c.bind_block(0, parameters(surfaces));
            c.dispatch((o.width + 7) / 8, (o.height + 7) / 8);
            for (const char* t : kSurfaces) c.barrier(textures.at(t), Use::compute_write, Use::compute_read);
        }
        const GiSurfaces g{textures.at("depth"), textures.at("normal"), textures.at("albedo"), textures.at("surface"), textures.at("motion")};
        must(gi->record(c, changes, {.surfaces = g, .view = view}));
        if (with_reflections) must(reflections->record(c, changes, {.surfaces = g, .view = view}));
        if (stats) gi->copy_stats(c), reflections->copy_stats(c);
        if (composing != no) {
            if (composing == first) {
                c.barrier(Use::compute_write | Use::copy_read, Use::copy_write);
                c.fill_buffer(sums, 0, layer_bytes() * kLayers.size(), 0);
                c.barrier(Use::copy_write, Use::compute_read | Use::compute_write);
            } else c.barrier(Use::compute_write, Use::compute_read | Use::compute_write);
            for (const char* t : kSurfaces) c.barrier(textures.at(t), Use::compute_read, Use::compute_write);
            c.bind_pipeline(compose);
            c.bind_block(0, parameters(compose));
            c.dispatch((o.width + 7) / 8, (o.height + 7) / 8);
            for (const char* t : kSurfaces) c.barrier(textures.at(t), Use::compute_write, Use::compute_read);
        }
        return must(device.submit(std::move(c)));
    }
    void write(const fs::path& path) {
        const std::uint64_t size = layer_bytes() * kLayers.size();
        auto staging = must(device.create_buffer({.size = size, .memory = rhi::MemoryType::readback, .label = "lab readback"}));
        auto c = must(device.begin_commands());
        c.barrier(Use::compute_write, Use::copy_read);
        c.copy_buffer(sums, 0, staging, 0, size);
        must(device.wait(must(device.submit(std::move(c)))));
        const auto bytes = must(device.map(staging));
        const auto* values = reinterpret_cast<const std::array<float, 4>*>(bytes.data());
        const std::size_t pixels = std::size_t{o.width} * o.height;
        std::vector<ExrChannel> channels;
        for (std::size_t layer = 0; layer < kLayers.size(); ++layer)
            for (std::size_t n = 0; n < 3; ++n) {
                ExrChannel& out = channels.emplace_back(ExrChannel{std::string(kLayers[layer]) + "." + "RGB"[n], std::vector<float>(pixels)});
                for (std::size_t i = 0; i < pixels; ++i) out.values[i] = values[layer * pixels + i][n] / std::max(values[2 * pixels + i][3], 1.0f);  // the emission counts the frames
            }
        fs::create_directories(path.parent_path());
        must(platform::write_file_atomic(path, must(write_exr(o.width, o.height, std::move(channels)))));
    }
    void show(ReflectionImage which, const fs::path& path) {
        const std::uint32_t pitch = rhi::copy_row_pitch(rhi::Format::rgba16_float, o.width);
        auto staging = must(device.create_buffer({.size = std::uint64_t{pitch} * o.height, .memory = rhi::MemoryType::readback, .label = "lab readback"}));
        auto c = must(device.begin_commands());
        c.barrier(textures.at("shown"), Use::compute_read, Use::compute_write);
        must(reflections->show(c, which, 1, textures.at("shown")));
        c.barrier(textures.at("shown"), Use::compute_write, Use::copy_read);
        c.copy_texture_to_buffer(textures.at("shown"), 0, 0, staging, 0);
        c.barrier(textures.at("shown"), Use::copy_read, Use::compute_read);
        must(device.wait(must(device.submit(std::move(c)))));
        const auto bytes = must(device.map(staging));
        std::vector<ExrChannel> channels{{"R", {}}, {"G", {}}, {"B", {}}};
        for (std::uint32_t y = 0; y < o.height; ++y)
            for (std::uint32_t x = 0; x < o.width; ++x) {
                std::array<_Float16, 4> v{};
                std::memcpy(v.data(), bytes.data() + std::size_t{y} * pitch + x * 8, 8);
                for (std::size_t n = 0; n < 3; ++n) channels[n].values.push_back(static_cast<float>(v[n]));
            }
        must(platform::write_file_atomic(path, must(write_exr(o.width, o.height, std::move(channels)))));
    }

    Options o;
    Logger logger;
    lab::BenchmarkScene source;
    shader::Compiler compiler;
    rhi::Device device;
    RtScene scene;
    std::unique_ptr<RealtimeGi> gi;
    std::unique_ptr<Reflections> reflections, other;  // the other one of --versus
    rhi::Owned<rhi::PipelineHandle> surfaces, compose;
    std::map<std::string, rhi::Owned<rhi::TextureHandle>> textures;
    rhi::Owned<rhi::SamplerHandle> clamped;
    rhi::Owned<rhi::BufferHandle> sums;
    lab::Camera camera;
    GiView view;
    Mat4 previous{};
    int number = 0, animation_frame = 0;
};

double median(std::vector<double> v) {
    if (v.empty()) return 0;
    std::ranges::sort(v);
    return v[v.size() / 2];
}

int run(const Options& o) {
    Lab lab(o);
    for (int i = 0; i < 64; ++i) {  // the scene's structures first
        auto c = must(lab.device.begin_commands());
        const auto update = must(lab.scene.update(c, lab.source.at(o.at)));
        must(lab.device.wait(must(lab.device.submit(std::move(c)))));
        if (update.stats.waiting_meshes == 0 && update.stats.compacted == 0 && i > 2) break;
    }
    std::vector<rhi::Submission> flight;
    std::map<std::string, std::vector<double>> times;
    const auto pace = [&](std::size_t most, bool timed = false) {  // three frames in flight keep the GPU busy
        while (flight.size() > most) {
            must(lab.device.wait(flight.front()));
            if (timed)
                for (const auto& t : must(lab.device.timings(flight.front()))) times[t.name].push_back(t.duration_ms);
            flight.erase(flight.begin());
        }
    };
    const bool moving = o.hold < 0 && (o.animate || o.turn != 0 || o.slide != 0);
    const int still = moving ? 90 : 0;  // so that motion starts from a settled image
    for (int f = 0; f < still; ++f) flight.push_back(lab.frame(0)), pace(2);
    for (int f = 0; f < o.frames; ++f) {
        const bool keep = o.sequence > 0 && f % o.sequence == 0;
        flight.push_back(lab.frame(f, keep ? Lab::first : Lab::no, f + 1 == o.frames));
        pace(2);
        if (keep) pace(0), lab.write(std::format("{}-{:04}.exr", o.out, f));
    }
    pace(0);
    const auto s = must(lab.reflections->read_stats());
    const auto g = must(lab.gi->read_stats());
    const double pixels = static_cast<double>(o.width) * o.height;
    std::cout << std::format("{} {} at {}x{}: per pixel {:.3f} rays, {:.3f} second rays, {:.3f} shadow rays; {:.2f}% of the hits dark; GI cells {}, waiting {}, probe rays on unlit cells {}\n", lab.source.name, o.camera, o.width, o.height,
                             s.rays / pixels, s.second_rays / pixels, s.shadow_rays / pixels, 100.0 * s.dark_hits / std::max(1u, s.rays), g.cells, g.cells_waiting, g.rays_unlit);
    if (o.passes > 0) {
        // Wall clock of each pass: blocks of frames that stop after the n-th pass, in turn, so that other work on the machine hits
        // all of them alike. It can only add time, so the smallest block counts; the median tells how disturbed the others were.
        constexpr int kBlock = 100, kFlight = 3;
        constexpr std::array<const char*, 7> kNames{"none", "classify", "trace", "blur", "rough", "gather", "filter"};
        std::array<std::vector<double>, kNames.size()> ms;
        for (int round = 0; round < o.passes; ++round)
            for (std::size_t i = 0; i < ms.size(); ++i) {
                const std::size_t stages = round % 2 == 0 ? i : ms.size() - 1 - i;
                lab.reflections->settings().stages = static_cast<std::uint32_t>(stages);
                const bool any = stages > 0;
                for (int f = 0; f < 10; ++f) flight.push_back(lab.frame(o.frames, Lab::no, false, any)), pace(kFlight - 1);
                pace(0);
                const auto start = Clock::now();
                for (int f = 0; f < kBlock; ++f) flight.push_back(lab.frame(o.frames, Lab::no, false, any)), pace(kFlight - 1);
                pace(0);
                ms[stages].push_back(std::chrono::duration<double, std::milli>(Clock::now() - start).count() / kBlock);
            }
        const auto least = [&](std::size_t i) { return std::ranges::min(ms[i]); };
        std::cout << std::format("wall clock per pass, smallest of {} blocks of {} frames, {} in flight; a frame without reflections {:.2f} ms\n", o.passes, kBlock, kFlight, least(0));
        for (std::size_t i = 1; i < ms.size(); ++i)
            std::cout << std::format("  {:9} {:5.2f} ms, all up to here {:5.2f}, by medians {:5.2f}\n", kNames[i], least(i) - least(i - 1), least(i) - least(0), median(ms[i]) - median(ms[0]));
    }
    if (o.versus > 0) {
        // Three kinds of frames take turns in short blocks: without reflections, with them, with the other ones. What else draws on
        // this machine, such as a terminal, stretches single blocks, so the differences within each round are what is compared.
        constexpr int kSettle = 32, kBlock = 40, kFlight = 3;
        std::array<std::vector<double>, 3> ms;
        for (int round = 0; round < o.versus; ++round)
            for (std::size_t i = 0; i < ms.size(); ++i) {
                const std::size_t kind = (i + static_cast<std::size_t>(round)) % ms.size();
                pace(0);
                if (kind == 2) std::swap(lab.reflections, lab.other);
                const auto run = [&](int count) {
                    for (int f = 0; f < count; ++f) flight.push_back(lab.frame(o.frames, Lab::no, false, kind > 0)), pace(kFlight - 1);
                    pace(0);
                };
                run(kSettle);
                const auto start = Clock::now();
                run(kBlock);
                ms[kind].push_back(std::chrono::duration<double, std::milli>(Clock::now() - start).count() / kBlock);
                if (kind == 2) std::swap(lab.reflections, lab.other);
            }
        const auto apart = [&](std::size_t a, std::size_t b) {  // the median, and between what the middle half lies
            std::vector<double> d(ms[a].size());
            std::ranges::transform(ms[a], ms[b], d.begin(), std::minus{});
            std::ranges::sort(d);
            return std::array{median(d), d[d.size() / 4], d[d.size() - 1 - d.size() / 4]};
        };
        const auto one = apart(1, 0), two = apart(2, 0), more = apart(2, 1);
        std::cout << std::format("wall clock, {} rounds of {} frames by turns, {} in flight, median (middle half): reflections {:.2f} ms ({:.2f} to {:.2f}), the other ones {:.2f} ({:.2f} to {:.2f}), "
                                 "difference {:+.2f} ({:+.2f} to {:+.2f}); by the smallest blocks {:.2f} and {:.2f}\n",
                                 o.versus, kBlock, kFlight, one[0], one[1], one[2], two[0], two[1], two[2], more[0], more[1], more[2],
                                 std::ranges::min(ms[1]) - std::ranges::min(ms[0]), std::ranges::min(ms[2]) - std::ranges::min(ms[0]));
    }
    if (o.gate > 0) {
        // docs/architecture/validation.md: N and N + `gate` frames, three in flight, from idle to idle; the difference over `gate`.
        constexpr int kShort = 100, kFlight = 3;
        const auto seconds = [&](int count, bool with) {
            pace(0);
            const auto start = Clock::now();
            for (int i = 0; i < count; ++i) flight.push_back(lab.frame(o.frames, Lab::no, false, with)), pace(kFlight - 1);
            pace(0);
            return std::chrono::duration<double>(Clock::now() - start).count();
        };
        std::array<double, 2> ms{};
        for (std::size_t with = 0; with < 2; ++with) {
            const double few = seconds(kShort, with == 1);
            ms[with] = (seconds(kShort + o.gate, with == 1) - few) * 1000 / o.gate;
        }
        double load[3]{};
        getloadavg(load, 3);
        std::cout << std::format("gate, wall clock of {} frames, {} in flight: {:.2f} ms per frame with reflections, {:.2f} without, so {:.2f} ms for them; load {:.1f}\n", o.gate, kFlight, ms[1], ms[0], ms[1] - ms[0], load[0]);
    }
    if (o.bench > 0) {
        // By turns with and without reflections, so that a change of the machine's load meets both alike.
        std::array<std::vector<double>, 2> ms;
        constexpr int kTurn = 50;
        for (int f = 0; f < o.bench; f += kTurn)
            for (std::size_t with = 0; with < 2; ++with) {
                for (int i = 0; i < 4; ++i) flight.push_back(lab.frame(o.frames, Lab::no, false, with == 1)), pace(2);
                const auto start = Clock::now();
                for (int i = 0; i < kTurn; ++i) flight.push_back(lab.frame(o.frames, Lab::no, false, with == 1)), pace(2, with == 1);
                ms[with].push_back(std::chrono::duration<double, std::milli>(Clock::now() - start).count() / kTurn);
            }
        pace(0);
        double load[3]{};
        getloadavg(load, 3);
        std::cout << std::format("wall clock: {:.2f} ms per frame with reflections, {:.2f} without, so {:.2f} ms for them (medians of {} runs of {} frames; load {:.1f})\n", median(ms[1]), median(ms[0]), median(ms[1]) - median(ms[0]),
                                 ms[0].size(), kTurn, load[0]);
        std::cout << "GPU timers:";
        for (const auto& [name, v] : times)
            if (name.starts_with("refl.")) std::cout << std::format("  {} {:.2f}", name.substr(5), median(v));
        std::cout << "\n";
    }
    for (const ReflectionImage v : o.views) lab.show(v, std::format("{}-{}.exr", o.out, to_string(v)));
    if (o.average > 0) {
        for (int f = 0; f < o.average; ++f) flight.push_back(lab.frame(moving ? o.frames - 1 : 0, f == 0 ? Lab::first : Lab::more)), pace(2);
        pace(0);
        lab.write(o.out + ".exr");
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) { return run(parse(argc, argv)); }
