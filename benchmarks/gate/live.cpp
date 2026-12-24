// The gate's measurements on the picture the user sees: Renderer::live, as the window draws it, on the engine's own scene.
//   gate_live <job.json>
// The job names the project, the commands that make the scene, and what to draw; live.py writes it and reads the results.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <mach/mach.h>
#include <fstream>
#include <future>
#include <thread>

#include "aether/core/json.h"
#include "aether/nexus/engine.h"
#include "aether/platform/files.h"
#include "aether/render/live_scene.h"
#include "aether/window/viewer.h"

using namespace aether;
using Clock = std::chrono::steady_clock;

namespace {

[[noreturn]] void stop(const std::string& why) {
    std::fprintf(stderr, "gate_live: %s\n", why.c_str());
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
std::string text(const Json& j, std::string_view key) {
    const Json* v = j.find(key);
    return v && v->as_string() ? *v->as_string() : std::string();
}
double unix_time() { return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count(); }

struct Scene {
    nexus::Engine engine;
    std::shared_ptr<render::LiveScene> live;
    std::shared_ptr<void> watching;
    std::uint64_t next = 1;

    explicit Scene(const std::string& project) : engine({.project = project}), live(engine.live_scene()), watching(render::LiveScene::watch(live)) {}

    Json command(const std::string& name, Json args) {
        Json reply = engine.handle(0, Json(Json::Object{{"id", next++}, {"cmd", name}, {"args", std::move(args)}}));
        if (reply.find("error")) stop(name + ": " + write_json(reply));
        return reply;
    }
    // Until no asset is still being read or packed, and the snapshot holds what was asked for.
    render::LiveScene::View settle() {
        for (int i = 0; i < 12000; ++i) {
            engine.advance(Clock::now());
            const Json reply = command("assets.search", Json(Json::Object{{"limit", 1}}));
            const Json& r = need(reply, "result");
            if (number(r, "pending", 0) == 0 && number(r, "encoding", 0) == 0) {
                engine.advance(Clock::now());
                auto view = live->get();
                if (view.scene) return view;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        stop("the assets did not finish loading");
    }
    void apply(const Json& ops) {
        if (!ops.as_array() || ops.as_array()->empty()) return;
        command("scene.apply", Json(Json::Object{{"ops", ops}}));
    }
};

struct Pose {
    Vec3 from, at;
    float fov_y = 60;  // degrees
};

Vec3 vector(const Json& j) {
    const auto& a = *j.as_array();
    return {static_cast<float>(*a.at(0).as_number()), static_cast<float>(*a.at(1).as_number()), static_cast<float>(*a.at(2).as_number())};
}
Pose pose_of(const Json& j) { return {vector(need(j, "position")), vector(need(j, "look_at")), static_cast<float>(number(j, "fov_y", 60))}; }

// The camera at `pose`, turned about its own place by `yaw` radians around the vertical: what it sees does not move in
// space, so two pictures of a still world differ only by where each point lands. live.py reprojects with the same numbers.
render::RenderCamera camera_of(const Pose& pose, double yaw) {
    Vec3 back{pose.from.x - pose.at.x, pose.from.y - pose.at.y, pose.from.z - pose.at.z};
    const float length = std::sqrt(back.x * back.x + back.y * back.y + back.z * back.z);
    back = {back.x / length, back.y / length, back.z / length};
    const float c = static_cast<float>(std::cos(yaw)), s = static_cast<float>(std::sin(yaw));
    back = {c * back.x + s * back.z, back.y, c * back.z - s * back.x};
    Vec3 right{back.z, 0, -back.x};  // up x back
    const float across = std::sqrt(right.x * right.x + right.z * right.z);
    right = {right.x / across, 0, right.z / across};
    const Vec3 up{back.y * right.z - back.z * right.y, back.z * right.x - back.x * right.z, back.x * right.y - back.y * right.x};
    render::RenderCamera out;
    out.transform.m = {right.x, right.y, right.z, 0, up.x, up.y, up.z, 0, back.x, back.y, back.z, 0, pose.from.x, pose.from.y, pose.from.z, 1};
    out.previous_transform = out.transform;
    out.fov_y = pose.fov_y * 0.01745329252f;
    return out;
}

// What is compared has no lens and no grading, and a linear curve, so that the 8 bits can be turned back into light.
render::Settings settings_of(render::Settings out, const Json& j, bool plain) {
    out.mode = text(j, "mode") == "fast" ? render::Mode::fast : render::Mode::radiance;
    out.resolution_scale = static_cast<float>(number(j, "resolution_scale", 1));
    if (plain) {
        out.tone_curve = render::ToneCurve::linear;
        out.bloom = out.local_exposure = out.vignette = out.exposure_compensation = 0;
        out.aerial_perspective = false;
    }
    return out;
}

// The light of a picture as it is shown: linear, 0 black and 1 white, as 16 bits.
void luminance_of(const render::LivePicture& p, std::vector<std::uint16_t>& out) {
    static const auto table = [] {
        std::array<float, 256> t{};
        for (int i = 0; i < 256; ++i) {
            const float v = static_cast<float>(i) / 255;
            t[static_cast<std::size_t>(i)] = v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
        }
        return t;
    }();
    out.resize(std::size_t{p.width} * p.height);
    for (std::uint32_t y = 0; y < p.height; ++y) {
        const std::byte* row = p.rgba.data() + std::size_t{y} * p.pitch;
        for (std::uint32_t x = 0; x < p.width; ++x) {
            const float l = 0.2126f * table[std::to_integer<std::size_t>(row[x * 4])] + 0.7152f * table[std::to_integer<std::size_t>(row[x * 4 + 1])] +
                            0.0722f * table[std::to_integer<std::size_t>(row[x * 4 + 2])];
            out[std::size_t{y} * p.width + x] = static_cast<std::uint16_t>(l * 65535 + 0.5f);
        }
    }
}

struct Span {
    int from = 0, to = 0;  // [from, to)
    bool holds(int i) const { return i >= from && i < to; }
};
Span span_of(const Json& run, std::string_view key) {
    const Json* v = run.find(key);
    if (!v) return {};
    return {static_cast<int>(*v->as_array()->at(0).as_number()), static_cast<int>(*v->as_array()->at(1).as_number())};
}

// One list of live pictures from a new renderer, so that nothing is left of the last one. Kept, as linear luminance:
// the means of 16x16 blocks of the pictures in "blocks" (.blocks, float), whole pictures in "whole" and "also" (.luma,
// 16 bits), and as shown the pictures in "shown" (.rgba).
void pictures(Scene& scene, rhi::Device& device, const Json& run, std::uint32_t width, std::uint32_t height, const std::string& out) {
    auto renderer = take(render::Renderer::create(device, {.shaders = AETHER_SHADER_DIR}));
    if (const Json* ops = run.find("before")) scene.apply(*ops);
    auto view = scene.settle();
    const Pose pose = pose_of(need(run, "camera"));
    render::LiveRequest request{.scene = view.scene, .width = width, .height = height, .ev100 = static_cast<float>(number(run, "ev100", 10)),
                                .settings = settings_of(view.settings, need(run, "settings"), true)};
    // Pictures from elsewhere first: they move the GI's frame count, so that each run samples in its own way, and leave
    // its cells holding what is outside.
    if (const Json* prelude = run.find("prelude")) {
        request.camera = camera_of(pose_of(need(*prelude, "camera")), 0);
        for (int i = 0; i < static_cast<int>(number(*prelude, "pictures", 0)); ++i) take(renderer->live(request));
        take(renderer->finish_live());
    }
    const int total = static_cast<int>(number(run, "pictures", 1));
    const Span blocks = span_of(run, "blocks"), whole = span_of(run, "whole");
    std::vector<int> also, shown;
    for (auto [key, list] : {std::pair{"also", &also}, std::pair{"shown", &shown}})
        if (const Json* a = run.find(key))
            for (const Json& v : *a->as_array()) list->push_back(static_cast<int>(*v.as_number()));
    const int turn_from = static_cast<int>(number(run, "turn_from", 1e9));
    const double turn = number(run, "turn_deg", 0) * 0.017453292519943295;  // per picture
    std::ofstream luma(out + ".luma", std::ios::binary), grid(out + ".blocks", std::ios::binary), raw(out + ".rgba", std::ios::binary);
    Json::Array kept_whole, kept_blocks, kept_shown;
    std::uint64_t first = 0;
    bool started = false;
    std::vector<std::uint16_t> l;
    const auto take_pictures = [&](render::LiveResult& r) {
        for (const render::LivePicture& p : r.pictures) {
            const int i = static_cast<int>(p.number - first);
            const bool in_whole = whole.holds(i) || std::ranges::find(also, i) != also.end(), in_shown = std::ranges::find(shown, i) != shown.end();
            if (!in_whole && !in_shown && !blocks.holds(i)) continue;
            if (in_shown) {
                for (std::uint32_t y = 0; y < p.height; ++y) raw.write(reinterpret_cast<const char*>(p.rgba.data()) + std::size_t{y} * p.pitch, std::streamsize{p.width} * 4);
                kept_shown.push_back(i);
            }
            if (!in_whole && !blocks.holds(i)) continue;
            luminance_of(p, l);
            if (in_whole) {
                luma.write(reinterpret_cast<const char*>(l.data()), static_cast<std::streamsize>(l.size() * 2));
                kept_whole.push_back(i);
            }
            if (blocks.holds(i)) {
                std::vector<float> means;
                for (std::uint32_t by = 0; by + 16 <= p.height; by += 16)
                    for (std::uint32_t bx = 0; bx + 16 <= p.width; bx += 16) {
                        std::uint64_t sum = 0;
                        for (std::uint32_t y = by; y < by + 16; ++y)
                            for (std::uint32_t x = bx; x < bx + 16; ++x) sum += l[std::size_t{y} * p.width + x];
                        means.push_back(static_cast<float>(sum) / (256.0f * 65535));
                    }
                grid.write(reinterpret_cast<const char*>(means.data()), static_cast<std::streamsize>(means.size() * 4));
                kept_blocks.push_back(i);
            }
        }
    };
    Json::Array changed;
    for (int i = 0; i < total; ++i) {
        if (const Json* events = run.find("events")) {
            for (const Json& e : *events->as_array()) {
                if (static_cast<int>(number(e, "at", -1)) != i) continue;
                scene.apply(need(e, "ops"));
                view = scene.settle();
                if (view.scene == request.scene) stop("the change did not reach the live scene");
                request.scene = view.scene;
                changed.push_back(i);
            }
        }
        const double yaw = i > turn_from ? turn * (i - turn_from) : 0;
        request.camera = camera_of(pose, yaw);
        request.cut = !started;
        request.read_back = true;
        auto r = take(renderer->live(request));
        if (!started) first = r.number, started = true;
        take_pictures(r);
    }
    auto rest = take(renderer->finish_live());
    take_pictures(rest);
    luma.close();
    grid.close();
    raw.close();
    if (!luma || !grid || !raw) stop("cannot write " + out);
    const auto drawn = render::drawn_size(request.settings, {width, height});
    Json info(Json::Object{{"width", width}, {"height", height}, {"drawn_width", drawn.width}, {"drawn_height", drawn.height},
                           {"whole", std::move(kept_whole)}, {"blocks", std::move(kept_blocks)}, {"shown", std::move(kept_shown)}, {"changed", std::move(changed)}});
    take(platform::write_file_atomic(out + ".json", write_json(info)));
    if (const Json* ops = run.find("after")) scene.apply(*ops);
}

Json numbers(const std::vector<double>& values) {
    Json::Array out;
    for (const double v : values) out.push_back(v);
    return Json(std::move(out));
}

// The process's footprint in MB, as /usr/bin/footprint counts it.
double footprint_mb() {
    task_vm_info_data_t info{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count) != KERN_SUCCESS) return 0;
    return static_cast<double>(info.phys_footprint) / (1024.0 * 1024.0);
}

// As fast as it is drawn when no display paces it: the time from picture to picture is that of a whole frame.
Json free_running(rhi::Device& device, const render::LiveScene::View& view, const Json& how, const Pose& pose, std::uint32_t width, std::uint32_t height) {
    auto renderer = take(render::Renderer::create(device, {.shaders = AETHER_SHADER_DIR}));
    render::LiveRequest request{.scene = view.scene, .width = width, .height = height, .ev100 = static_cast<float>(number(how, "ev100", 10)),
                                .settings = settings_of(view.settings, how, false)};
    const double warm = number(how, "warm", 3), seconds = number(how, "seconds", 4);
    const double turn = number(how, "turn", 6) * 0.017453292520;  // degrees a second; 0: the camera rests
    std::vector<double> at, frame_ms, gpu_ms;
    const auto start = Clock::now();
    double last = 0, begun = 0, footprint = 0;
    for (int i = 0;; ++i) {
        const double now = std::chrono::duration<double>(Clock::now() - start).count();
        if (now > warm + seconds) break;
        if (now > 60 && i % 100 == 0) footprint = std::max(footprint, footprint_mb());
        request.camera = camera_of(pose, turn * now);
        auto r = take(renderer->live(request));
        const double after = std::chrono::duration<double>(Clock::now() - start).count();
        if (now > warm && last > 0) {
            if (begun == 0) begun = unix_time();
            at.push_back(after - warm);
            frame_ms.push_back((after - last) * 1000);
            gpu_ms.insert(gpu_ms.end(), r.gpu_ms.begin(), r.gpu_ms.end());
        }
        last = after;
    }
    const double ended = unix_time();
    take(renderer->finish_live());
    return Json(Json::Object{{"at", numbers(at)}, {"frame_ms", numbers(frame_ms)}, {"gpu_ms", numbers(gpu_ms)}, {"begun_unix", begun}, {"ended_unix", ended}, {"footprint_mb", std::max(footprint, footprint_mb())}});
}

// The window itself, as a user has it: paced by the display, with whatever the display makes of the size asked for.
int in_a_window(Scene& scene, const Json& job, std::uint32_t width, std::uint32_t height, Json::Array& results, const std::string& out) {
    auto view = scene.settle();
    const Pose pose = pose_of(need(job, "camera"));
    const Json& list = need(job, "window");
    render::LiveScene::View first = view;
    first.settings = settings_of(view.settings, list.as_array()->at(0), false);
    scene.live->set(first);
    auto viewer = window::Viewer::create({.window = {.pixels = {width, height}, .focus = false}, .even_pace = false, .shaders = AETHER_SHADER_DIR}, scene.live, scene.engine.log());
    if (!viewer) return std::fprintf(stderr, "gate_live: no window: %s\n", viewer.error().front().message.c_str()), 1;
    std::atomic<bool> failed = false;
    std::thread hand([&] {
        for (const Json& how : *list.as_array()) {
            render::LiveScene::View next = view;
            next.settings = settings_of(view.settings, how, false);
            scene.live->set(next);
            const double seconds = number(how, "seconds", 5);
            std::promise<Result<window::Recording>> promise;
            auto future = promise.get_future();
            const auto turn = [&pose](double t, const render::RenderScene&) { return camera_of(pose, 0.10471975512 * t); };
            // A while of turning first, which is not kept: the pipelines of a mode are made on first use.
            std::this_thread::sleep_for(std::chrono::seconds(2));
            std::promise<Result<window::Recording>> warm;
            (*viewer)->record({.seconds = 2, .camera = turn}, [&](Result<window::Recording> r) { warm.set_value(std::move(r)); });
            warm.get_future().wait();
            const double begun = unix_time();
            (*viewer)->record({.seconds = seconds, .camera = turn}, [&](Result<window::Recording> r) { promise.set_value(std::move(r)); });
            const auto r = future.get();
            const double ended = unix_time();
            if (!r) {
                std::fprintf(stderr, "gate_live: %s\n", r.error().front().message.c_str());
                failed = true;
                break;
            }
            std::vector<double> at, gpu, cpu, waited;
            for (const auto& p : r->all) at.push_back(p.begun), gpu.push_back(p.gpu_ms), cpu.push_back(p.cpu_ms), waited.push_back(p.waited_ms);
            const auto drawn = render::drawn_size(r->settings, {r->pixels.width, r->pixels.height});
            results.push_back(Json(Json::Object{{"mode", render::to_string(r->settings.mode)}, {"resolution_scale", static_cast<double>(r->settings.resolution_scale)},
                                           {"pixels", Json(Json::Array{r->pixels.width, r->pixels.height})}, {"drawn", Json(Json::Array{drawn.width, drawn.height})},
                                           {"at", numbers(at)}, {"gpu_ms", numbers(gpu)}, {"cpu_ms", numbers(cpu)}, {"waited_ms", numbers(waited)}, {"frame_ms", numbers(r->frame_ms)},
                                           {"fps", r->pace.fps}, {"low_1_fps", r->pace.low_1_fps}, {"not_shown", r->not_shown}, {"display", r->display.name}, {"hz", static_cast<double>(r->display.hz)},
                                           {"display_times", r->display_times}, {"gpu", r->gpu}, {"begun_unix", begun}, {"ended_unix", ended}}));
        }
        (*viewer)->stop();
    });
    const auto ran = (*viewer)->run();
    hand.join();
    take(platform::write_file_atomic(out + ".window.json", write_json(Json(results))));
    return ran && !failed ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return std::fprintf(stderr, "gate_live <job.json>\n"), 2;
    const Json job = take(parse_json(take(platform::read_file(argv[1]))));
    // It may hold the lock for heavy work, so it must end, even if the display asks for nothing.
    std::thread([limit = number(job, "limit", 240)] {
        std::this_thread::sleep_for(std::chrono::duration<double>(limit));
        std::fprintf(stderr, "gate_live: not done after %.0f s, giving up\n", limit);
        std::_Exit(124);
    }).detach();
    const auto width = static_cast<std::uint32_t>(number(job, "width", 1280)), height = static_cast<std::uint32_t>(number(job, "height", 720));
    const std::string out = text(job, "out");
    Scene scene(text(job, "project"));
    for (const Json& c : *need(job, "setup").as_array()) {
        scene.command(text(c, "cmd"), need(c, "args"));
        scene.engine.advance(Clock::now());
    }
    scene.settle();
    auto device = take(rhi::Device::create());
    if (const Json* runs = job.find("runs"))
        for (const Json& run : *runs->as_array()) {
            const double begun = unix_time();
            pictures(scene, device, run, width, height, out + "." + text(run, "name"));
            std::printf("run %s: %.1f s\n", text(run, "name").c_str(), unix_time() - begun);
            std::fflush(stdout);
        }
    if (const Json* list = job.find("free")) {
        Json::Array results;
        const Pose pose = pose_of(need(job, "camera"));
        for (const Json& how : *list->as_array()) {
            const auto view = scene.settle();
            Json r = free_running(device, view, how, pose, width, height);
            r.set("mode", text(how, "mode")).set("resolution_scale", number(how, "resolution_scale", 1));
            r.set("turn", number(how, "turn", 6));
            results.push_back(std::move(r));
        }
        take(platform::write_file_atomic(out + ".free.json", write_json(Json(results))));
    }
    if (job.find("window")) {
        Json::Array results;
        return in_a_window(scene, job, width, height, results, out);
    }
    return 0;
}
