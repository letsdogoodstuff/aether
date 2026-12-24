// One view of a project twice: as a radiance capture draws it, and as the reference path tracer draws the renderer's
// own ray scene, so that both have the project's materials, textures, lights and sky. See kHelp and README.md.
//   reference_view <job.json>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <thread>

#include "aether/core/json.h"
#include "aether/nexus/engine.h"
#include "aether/platform/files.h"
#include "aether/radiance/reference.h"
#include "aether/render/live_scene.h"
#include "aether/render/renderer.h"
#include "aether/shader/package.h"
#include "reference_request.h"

using namespace aether;
using Clock = std::chrono::steady_clock;

namespace {

constexpr const char* kHelp = R"(reference_view <job.json>
Draws a view of a project twice, in linear light in nits: <out> by the path tracer, <out>.ours.exr as radiance mode draws it.
Both show the same light, with the sky's clouds and its haze below the horizon.
Left out of both: the air in front of surfaces, a scene's fog and mist.
Left out of ours, which the path tracer has none of: bloom, vignette, local exposure, exposure compensation, the tone curve.
Only in ours: particles.
So compare <out> with <out>.ours.exr. A capture of the game has air in front of what is far away, and is no match for <out>.
Exit 3: the samples are not all there yet; run it again. It goes on with the samples in <out>.state, or starts over if the job, a file of
the project, or this program is another one since.
)";

[[noreturn]] void stop(const std::string& why) {
    std::fprintf(stderr, "reference_view: %s\n", why.c_str());
    std::exit(1);
}

template <class T> T take(Result<T> r) {
    if (!r) stop(r.error().front().message);
    return std::move(*r);
}
void take(Result<void> r) {
    if (!r) stop(r.error().front().message);
}

const Json& need(const Json& j, std::string_view key) {
    const Json* v = j.find(key);
    if (!v) stop("the job lacks " + std::string(key));
    return *v;
}
double number(const Json& j, std::string_view key, double otherwise) {
    const Json* v = j.find(key);
    return v ? v->as_number().value_or(otherwise) : otherwise;
}
std::string text(const Json& j, std::string_view key, std::string otherwise = {}) {
    const Json* v = j.find(key);
    return v && v->as_string() ? *v->as_string() : otherwise;
}
Vec3 vector(const Json& j) {
    const auto* a = j.as_array();
    if (!a || a->size() != 3) stop("a point needs three numbers");
    return {static_cast<float>(a->at(0).as_number().value_or(0)), static_cast<float>(a->at(1).as_number().value_or(0)),
            static_cast<float>(a->at(2).as_number().value_or(0))};
}

// Looks from `position` to `look_at`, level.
render::RenderCamera camera_of(const Json& j) {
    const Vec3 from = vector(need(j, "position")), at = vector(need(j, "look_at"));
    Vec3 back{from.x - at.x, from.y - at.y, from.z - at.z};
    const float length = std::sqrt(back.x * back.x + back.y * back.y + back.z * back.z);
    back = {back.x / length, back.y / length, back.z / length};
    const float across = std::sqrt(back.x * back.x + back.z * back.z);
    const Vec3 right{back.z / across, 0, -back.x / across};  // up x back
    const Vec3 up{back.y * right.z - back.z * right.y, back.z * right.x - back.x * right.z, back.x * right.y - back.y * right.x};
    render::RenderCamera out;
    out.transform.m = {right.x, right.y, right.z, 0, up.x, up.y, up.z, 0, back.x, back.y, back.z, 0, from.x, from.y, from.z, 1};
    out.previous_transform = out.transform;
    out.fov_y = static_cast<float>(number(j, "fov_y", 60)) * 0.01745329252f;
    return out;
}

// Runs the job's commands and returns the scene once its assets are there.
render::LiveScene::View scene_of(nexus::Engine& engine, const Json& setup) {
    const std::shared_ptr<render::LiveScene> live = engine.live_scene();
    const std::shared_ptr<void> watching = render::LiveScene::watch(live);
    std::uint64_t next = 1;
    const auto command = [&](const std::string& name, const Json& args) {
        Json reply = engine.handle(0, Json(Json::Object{{"id", next++}, {"cmd", name}, {"args", args}}));
        if (reply.find("error")) stop(name + ": " + write_json(reply));
        engine.advance(Clock::now());
        return reply;
    };
    for (const Json& c : *setup.as_array()) command(text(c, "cmd"), need(c, "args"));
    for (int i = 0; i < 12000; ++i) {
        const Json reply = command("assets.search", Json(Json::Object{{"limit", 1}}));
        const Json& r = need(reply, "result");
        if (number(r, "pending", 0) == 0 && number(r, "encoding", 0) == 0)
            if (auto view = live->get(); view.scene) return view;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    stop("the assets did not finish loading");
}

std::uint64_t mixed(std::string_view bytes, std::uint64_t h = 0xcbf29ce484222325) {  // FNV-1a
    for (const char c : bytes) h = (h ^ static_cast<unsigned char>(c)) * 0x100000001b3;
    return h;
}

// Names what the saved samples show: the job, the project's files and the code that traces. Large files count by size and time.
// Folders with a dot in front are the engine's own, and its log changes with every run.
std::string scene_key(const Json& job, const std::filesystem::path& project, const std::filesystem::path& program) {
    namespace fs = std::filesystem;
    Json::Object what;
    for (const auto& [key, value] : *job.as_object())
        if (key != "samples" && key != "seconds" && key != "out") what.emplace_back(key, value);
    const std::string ours = fs::weakly_canonical(text(job, "out")).string();  // the results may lie in the project
    std::map<std::string, std::string> files;
    const auto add = [&](const std::string& name, const fs::path& file) {
        std::error_code error;
        const auto size = fs::file_size(file, error);
        files[name] = size <= 4'000'000 ? std::format("{:x}", mixed(take(platform::read_file(file))))
                                        : std::format("{} {}", size, fs::last_write_time(file, error).time_since_epoch().count());
    };
    for (auto it = fs::recursive_directory_iterator(project); it != fs::recursive_directory_iterator(); ++it) {
        if (it->path().filename().string().starts_with('.')) it.disable_recursion_pending();
        else if (it->is_regular_file() && it->path().extension() != ".log" && !fs::weakly_canonical(it->path()).string().starts_with(ours))
            add(it->path().lexically_relative(project).generic_string(), it->path());
    }
    add("/program", program);
    add("/path_trace", text(job, "path_trace", AETHER_PATH_TRACE));
    std::uint64_t h = mixed(write_json(Json(std::move(what))));
    for (const auto& [name, content] : files) h = mixed(content, mixed(name, h));
    return std::format("{:016x}", h);
}

void write(const std::string& path, std::uint32_t width, std::uint32_t height, const std::vector<radiance::ExrChannel>& channels) {
    take(platform::write_file_atomic(path, take(radiance::write_exr(width, height, channels))));
}

}  // namespace

// Exit 3: the samples are not all there yet; run it again, it goes on from <out>.state if nothing changed since.
int main(int argc, char** argv) {
    if (argc != 2 || std::string_view(argv[1]).starts_with("-")) return std::fputs(kHelp, stderr), 2;
    const Json job = take(parse_json(take(platform::read_file(argv[1]))));
    const auto width = static_cast<std::uint32_t>(number(job, "width", 1280)), height = static_cast<std::uint32_t>(number(job, "height", 720));
    const auto samples = static_cast<std::uint32_t>(number(job, "samples", 0));
    const std::string out = text(job, "out");
    if (out.empty()) stop("the job lacks out");

    nexus::Engine engine({.project = text(job, "project")});
    const auto view = scene_of(engine, need(job, "setup"));
    auto device = take(rhi::Device::create());
    auto renderer = take(render::Renderer::create(device, {.shaders = AETHER_SHADER_DIR}));
    const render::RenderCamera camera = camera_of(need(job, "camera"));
    const auto drawn = take(renderer->render(benchmarks::as_the_path_tracer({.scene = view.scene, .camera = camera, .width = width, .height = height,
                                                                             .frames = static_cast<std::uint32_t>(number(job, "frames", 64)),
                                                                             .ev100 = static_cast<float>(number(job, "ev100", 10)), .settings = view.settings})));
    const auto& image = drawn.images.at(0);
    std::vector<radiance::ExrChannel> channels;
    for (const auto& [name, at] : {std::pair{"B", 2}, std::pair{"G", 1}, std::pair{"R", 0}}) {
        std::vector<float> values(std::size_t{width} * height);
        for (std::size_t i = 0; i < values.size(); ++i) values[i] = image.values[i * image.channels + static_cast<std::size_t>(at)];
        channels.push_back({name, std::move(values)});
    }
    write(out + ".ours.exr", width, height, channels);
    if (samples == 0) return 0;

    const radiance::RtScene* rays = take(renderer->ray_scene_for_reference());
    if (!rays) stop("the renderer traced no rays");
    const auto trace = take(shader::load_package(text(job, "path_trace", AETHER_PATH_TRACE)));
    const auto table = take(shader::load_package(std::string(AETHER_SHADER_DIR) + "/brdf_table.shader"));
    auto tracer = take(radiance::ReferenceTracer::create(device, *rays, {.path_trace = trace, .brdf_table = table}));
    take(tracer.start({.width = width, .height = height}, {.transform = camera.transform, .fov_y = camera.fov_y}));
    const std::string state = out + ".state", key = scene_key(job, text(job, "project"), argv[0]);
    if (std::ifstream(state).good())
        if (const auto went_on = tracer.load(take(platform::read_file(state)), key); !went_on)
            std::printf("reference_view: starts over, as %s was made from something else (%s)\n", state.c_str(), went_on.error().front().message.c_str());
    const auto progress = take(tracer.advance(samples, number(job, "seconds", 150)));
    take(platform::write_file_atomic(state, take(tracer.save(key))));
    const auto reference = take(tracer.image());
    write(out, reference.width, reference.height, radiance::exr_channels(reference));
    std::printf("reference_view: %u of %u samples\n", progress.samples, samples);
    return progress.done ? 0 : 3;
}
