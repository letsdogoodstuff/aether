// Runs the realtime GI on a benchmark scene and judges it: images of every buffer, GPU time per pass, and the difference from the
// reference path tracer. See usage().
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <iostream>
#include <map>
#include <numbers>
#include <optional>
#include <set>
#include <sstream>

#include "aether/platform/files.h"
#include "aether/radiance/reference.h"
#include "aether/shader/compiler.h"
#include "benchmark_scene.h"
#include "runner.h"

using namespace aether;
using namespace aether::radiance;
namespace fs = std::filesystem;
namespace {

[[noreturn]] void stop(std::string_view message) {
    std::cerr << "gi_lab: " << message << "\n";
    std::exit(1);
}
template <class T>
T must(Result<T> r) {
    if (!r) stop(r.error().front().path + ": " + r.error().front().message);
    if constexpr (!std::is_void_v<T>) return std::move(*r);
}

using lab::Image;
using lab::Rgb;
using lab::luminance;

// ---- PNG with stored blocks
std::uint32_t crc32(std::string_view data) {
    std::uint32_t c = ~0u;
    for (const char ch : data) {
        c ^= static_cast<unsigned char>(ch);
        for (int k = 0; k < 8; ++k) c = (c & 1) != 0 ? 0xEDB88320u ^ c >> 1 : c >> 1;
    }
    return ~c;
}
void big_endian(std::string& out, std::uint32_t v) {
    for (int shift = 24; shift >= 0; shift -= 8) out += static_cast<char>(v >> shift);
}
bool pictures = true;
void write_png(const fs::path& path, const Image& image, float exposure) {
    if (!pictures) return;
    // Radiance views use the ACES fit by Narkowicz; an exposure of 0 writes the values as they are.
    const auto encode = [&](float v) {
        if (exposure > 0) {
            v *= exposure;
            v = std::clamp(v * (2.51f * v + 0.03f) / (v * (2.43f * v + 0.59f) + 0.14f), 0.0f, 1.0f);
            v = v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1 / 2.4f) - 0.055f;
        }
        return static_cast<char>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255));
    };
    std::string rows;
    for (std::uint32_t y = 0; y < image.height; ++y) {
        rows += '\0';
        for (std::uint32_t x = 0; x < image.width; ++x)
            for (const float v : image.pixels[std::size_t{y} * image.width + x]) rows += encode(v);
    }
    std::string data = "\x78\x01", png = "\x89PNG\r\n\x1a\n", header;
    std::uint32_t a = 1, b = 0;
    for (const char ch : rows) a = (a + static_cast<unsigned char>(ch)) % 65521, b = (b + a) % 65521;
    for (std::size_t at = 0; at < rows.size(); at += 65535) {
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(65535, rows.size() - at));
        data += at + n == rows.size() ? '\1' : '\0';
        for (const std::uint32_t v : {n & 0xFF, n >> 8, ~n & 0xFF, ~n >> 8 & 0xFF}) data += static_cast<char>(v);
        data.append(rows, at, n);
    }
    big_endian(data, b << 16 | a);
    big_endian(header, image.width);
    big_endian(header, image.height);
    header += std::string("\x08\x02\x00\x00\x00", 5);
    for (const auto& [type, body] : {std::pair<std::string, std::string>{"IHDR", header}, {"IDAT", data}, {"IEND", ""}}) {
        big_endian(png, static_cast<std::uint32_t>(body.size()));
        png += type + body;
        big_endian(png, crc32(type + body));
    }
    must(platform::write_file_atomic(path, png));
}

struct Options {
    fs::path scene;
    std::string camera = "main", out = "out/lab";
    std::uint32_t width = 1280, height = 720;
    int frames = 120, at = 0;
    bool animate = false, bench = false, dump = false;
    std::uint32_t reference = 0;  // samples per pixel
    std::uint32_t bounces = kMaxBounces;  // of the reference: 1 is direct light only
    std::vector<GiImage> views;
    std::map<std::string, float> set;
    int sequence = 0;             // write every n-th frame: the light that arrives, and the finished picture (-full)
    int sequence_from = 0;        // from this one on
    int drift = 0;                // judge the light over time by every n-th frame from frame `drift_from` on, and show its mean
    int drift_from = 240;
    fs::path blocks;              // of --react: the light of blocks of 16 x 16 pixels as 32-bit floats, frame after frame
    int stats = 0;                // print the counters every n-th frame
    int jitter = 0;               // jitter the sample points like temporal anti-aliasing, and average the final image over so many frames
    int react = 0;                // animation frame in which something is switched; reports how fast the light follows
    float sun_from = 0;           // degrees by which directional lights are turned in the first frame
    int sky = 0;                  // the sky comes in a texture that says every n-th frame that its content changed; it does not, so nothing may be seen of it
    float sun = 0;                // degrees per frame by which directional lights turn. A day of 10 minutes at 60 FPS: 0.01
    float flicker = 0;            // local lights get brighter and darker by this share, once in kFlicker frames
    float glow = 0;               // the same for glowing materials
    float flames = 0;             // every local light flickers by itself by up to this share, see flame_at
    int flame_steps = 1;          // and changes only every n-th frame
    fs::path times;               // the time of every frame: number, CPU ms to record it, GPU ms of gi.*, of all passes, whether the light counts as switched
    int swing = 0;                // the animation runs from its first frame to this one and back, for ever
    std::optional<int> hold;      // moving objects stay where they are in this frame, so that --react sees only the light change
    bool torch = false;           // one more lamp that flickers and lights nothing here: far away and with a range of 1 m
};

void usage() {
    std::cerr << "gi_lab <scene.json> [--camera name] [--size WxH] [--frames n] [--at animation_frame] [--animate]\n"
                 "       [--reference spp [--bounces n]] [--views all|name,...] [--set key=value] [--sequence n [--sequence-from frame]] [--react frame [--blocks file]] [--sun degrees_per_frame] [--sun-from degrees] [--sky n] [--flicker share] [--flames share [--flame-steps n]] [--times file] [--glow share] [--swing frame] [--torch] [--hold frame] [--jitter n] [--stats n] [--drift n [--drift-from frame]] [--bench] [--dump] [--no-png] [--out prefix]\n"
                 "--dump writes <prefix>.exr: light (ours), direct (analytic lights), emissive, and with --reference, by the path tracer: truth (as light), straight and bounced (from every source, before and after the first bounce)\n"
                 "keys: guide filter jitter occlusion temporal bounce_rays lit_cells adaptive max_history cell_size cells active level_distance\n";
    std::exit(2);
}
Options parse(int argc, char** argv) {
    Options o;
    const std::vector<std::string> args(argv + 1, argv + argc);
    for (std::size_t i = 0; i < args.size(); ++i) {
        const auto next = [&]() -> const std::string& { return i + 1 < args.size() ? args[++i] : (usage(), args[0]); };
        const std::string& a = args[i];
        if (a == "--camera") o.camera = next();
        else if (a == "--size") { if (std::sscanf(next().c_str(), "%ux%u", &o.width, &o.height) != 2) usage(); }
        else if (a == "--frames") o.frames = std::stoi(next());
        else if (a == "--at") o.at = std::stoi(next());
        else if (a == "--animate") o.animate = true;
        else if (a == "--bench") o.bench = true;
        else if (a == "--dump") o.dump = true;
        else if (a == "--reference") o.reference = static_cast<std::uint32_t>(std::stoul(next()));
        else if (a == "--bounces") o.bounces = static_cast<std::uint32_t>(std::stoul(next()));
        else if (a == "--react") o.react = std::stoi(next()), o.animate = true;
        else if (a == "--sun") o.sun = std::stof(next());
        else if (a == "--sun-from") o.sun_from = std::stof(next());
        else if (a == "--sky") o.sky = std::stoi(next());
        else if (a == "--flicker") o.flicker = std::stof(next());
        else if (a == "--flames") o.flames = std::stof(next());
        else if (a == "--flame-steps") o.flame_steps = std::max(1, std::stoi(next()));
        else if (a == "--times") o.times = next();
        else if (a == "--glow") o.glow = std::stof(next());
        else if (a == "--torch") o.torch = true;
        else if (a == "--swing") o.swing = std::stoi(next());
        else if (a == "--hold") o.hold = std::stoi(next());
        else if (a == "--sequence") o.sequence = std::stoi(next());
        else if (a == "--sequence-from") o.sequence_from = std::stoi(next());
        else if (a == "--stats") o.stats = std::stoi(next());
        else if (a == "--drift") o.drift = std::stoi(next());
        else if (a == "--drift-from") o.drift_from = std::stoi(next());
        else if (a == "--blocks") o.blocks = next();
        else if (a == "--jitter") o.jitter = std::stoi(next());
        else if (a == "--out") o.out = next();
        else if (a == "--no-png") pictures = false;
        else if (a == "--set") {
            const std::string& kv = next();
            const auto eq = kv.find('=');
            if (eq == std::string::npos) usage();
            o.set[kv.substr(0, eq)] = std::stof(kv.substr(eq + 1));
        } else if (a == "--views") {
            std::stringstream list(next());
            for (std::string name; std::getline(list, name, ',');)
                for (std::uint32_t v = 1; v < static_cast<std::uint32_t>(GiImage::count); ++v)
                    if (name == "all" || name == to_string(static_cast<GiImage>(v))) o.views.push_back(static_cast<GiImage>(v));
        } else if (o.scene.empty() && !a.starts_with("--")) o.scene = a;
        else usage();
    }
    if (o.scene.empty()) usage();
    if ((o.sun != 0 || o.sun_from != 0 || o.sky != 0 || o.flicker != 0 || o.flames != 0 || o.glow != 0) && o.reference > 0) stop("--reference shows the scene as written, so it cannot be compared with --sun, --sky, --flicker or --glow");
    return o;
}

double median(std::vector<double> v, double at = 0.5) {
    if (v.empty()) return 0;
    std::ranges::sort(v);
    return v[std::min(v.size() - 1, static_cast<std::size_t>(at * static_cast<double>(v.size())))];
}

constexpr int kFlicker = 10;  // frames per wave: 6 Hz at 60 FPS
std::array<float, 2> flicker_at(int frame) {
    const float a = 2 * std::numbers::pi_v<float> * static_cast<float>(frame % kFlicker) / kFlicker;
    return {std::sin(a), std::cos(a)};
}

// The wavering of a flame, -1 to 1: four waves from 1.3 to 9 Hz, a little faster for each further lamp. With `steps` it holds still between.
float flame_at(int lamp, int frame, int steps) {
    if (steps > 1) frame = std::max(0, frame - (frame + lamp * 3) % steps);
    constexpr std::array<float, 4> kHertz{1.3f, 3.1f, 5.7f, 9.2f}, kPart{0.4f, 0.3f, 0.2f, 0.1f};
    float sum = 0;
    for (std::size_t k = 0; k < 4; ++k)
        sum += kPart[k] * std::sin(2 * std::numbers::pi_v<float> * kHertz[k] * (1 + 0.07f * static_cast<float>(lamp)) * static_cast<float>(frame) / 60 + static_cast<float>(lamp * 7 + static_cast<int>(k) * 3));
    return sum;
}

class Lab {
public:
    explicit Lab(const Options& options)
        : o(options), source(must(lab::BenchmarkScene::load(o.scene))), compiler({.cache_dir = fs::path(AETHER_LAB_BUILD_DIR) / "shader-cache", .module_dir = {}, .logger = &logger}),
          device(must(rhi::Device::create({.logger = &logger}))), scene(must(RtScene::create(device, {.build_triangles_per_frame = 4'000'000}))) {
        const lab::Camera* c = source.camera(o.camera);
        if (c == nullptr) stop("no camera '" + o.camera + "'");
        camera = *c;
        eye = lab::look(camera.position, camera.target, camera.fov_y, static_cast<float>(o.width) / static_cast<float>(o.height));
        GiSettings set;
        const auto value = [&](const char* key, auto& out) { if (const auto at = o.set.find(key); at != o.set.end()) out = static_cast<std::remove_reference_t<decltype(out)>>(at->second); };
        const auto flag = [&](const char* key, bool& out) { if (const auto at = o.set.find(key); at != o.set.end()) out = at->second != 0; };
        flag("aim", set.aim_at_emitters), flag("guide", set.guide_by_light), flag("filter", set.filter), flag("jitter", set.jitter), flag("occlusion", set.occlusion), flag("temporal", set.temporal);
        value("bounce_rays", set.bounce_rays), value("lit_cells", set.lit_cells), value("adaptive", set.max_adaptive_probes), value("max_history", set.max_history);
        value("first_frame", set.first_frame), value("cells", set.cache_cells), value("active", set.active_frames), value("cell_size", set.cell_size), value("level_distance", set.level_distance);
        runner.emplace(must(lab::Runner::create(device, compiler, scene, o.width, o.height, set)));
    }

    rhi::Submission frame(int animation_frame, bool stats) {
        auto c = must(device.begin_commands(rhi::QueueType::graphics, "lab"));
        RtFrame changes;
        {
            const auto pass = c.pass("scene");
            RtSceneInput input = source.at(animation_frame);
            if (o.sun != 0 || o.sun_from != 0 || o.flicker != 0 || o.flames != 0 || o.glow != 0 || o.torch) {
                // Around the vertical axis, so that it never sets.
                lights.assign(input.lights.begin(), input.lights.end());
                const float angle = (o.sun_from + o.sun * static_cast<float>(light_frame)) * std::numbers::pi_v<float> / 180, s = std::sin(angle), k = std::cos(angle), wave = flicker_at(light_frame)[0];
                int lamp = 0;
                for (RtLight& l : lights) {
                    if (l.type == RtLightType::directional) l.direction = {l.direction.x * k + l.direction.z * s, l.direction.y, l.direction.z * k - l.direction.x * s};
                    else l.intensity *= (1 + o.flicker * wave) * (1 + o.flames * flame_at(lamp++, light_frame, o.flame_steps));
                }
                if (o.torch) lights.push_back({.id = ~std::uint64_t{0}, .type = RtLightType::point, .position = {eye.view.eye.x + 100, eye.view.eye.y + 500, eye.view.eye.z}, .intensity = 100 * (1 + 0.3f * wave), .range = 1});
                input.lights = lights;
                if (o.glow != 0) {
                    materials.assign(input.materials.begin(), input.materials.end());
                    for (RtMaterial& m : materials)
                        for (float* e : {&m.emissive.x, &m.emissive.y, &m.emissive.z}) *e *= 1 + o.glow * wave;
                    input.materials = materials;
                }
                ++light_frame;
            }
            if (o.sky > 0 && input.sky.kind == RtSky::Kind::panorama) {
                if (!sky) {
                    sky.emplace(must(device.create_texture({.format = rhi::Format::rgba32_float, .width = input.sky.width, .height = input.sky.height, .label = "sky of the lab"})));
                    c.barrier(*sky, rhi::Use::none, rhi::Use::copy_write);
                    c.upload_texture(*sky, 0, 0, std::as_bytes(input.sky.texels));
                    c.barrier(*sky, rhi::Use::copy_write, rhi::Use::compute_read);
                }
                input.sky.version = 2 + static_cast<std::uint64_t>(sky_frame++ / o.sky);
                input.sky.texels = {};
                input.sky.handle = *sky;
            }
            changes = must(scene.update(c, input));
        }
        if (o.jitter > 0) eye.view.jitter = lab::jitter_of(number++);
        must(runner->frame(c, eye, changes));
        if (stats) runner->gi().copy_stats(c);
        return must(device.submit(std::move(c)));
    }
    // Diffuse light the surfaces send on, cached on disk. First what arrived straight from lights, emissive surfaces and sky, then the rest.
    std::array<Image, 2> reference(std::uint32_t samples) {
        const fs::path file = fs::path(AETHER_LAB_BUILD_DIR) / "references" / std::format("{}-{}-{}-{}x{}-{}-{}-{}.bin", source.name, o.camera, o.at, o.width, o.height, samples, o.bounces, fs::last_write_time(o.scene).time_since_epoch().count());
        const Image empty{o.width, o.height, std::vector<Rgb>(std::size_t{o.width} * o.height)};
        std::array<Image, 2> out{empty, empty};
        const std::size_t size = empty.pixels.size() * sizeof(Rgb);
        if (const auto cached = platform::read_file(file); cached && cached->size() == size * 2) {
            for (std::size_t i = 0; i < 2; ++i) std::memcpy(out[i].pixels.data(), cached->data() + i * size, size);
            return out;
        }
        const auto path_trace = must(lab::load_shader(compiler, lab::shader_root() / "radiance/reference/path_trace.slang")), table = must(lab::load_shader(compiler, lab::shader_root() / "brdf_table.slang"));
        auto tracer = must(ReferenceTracer::create(device, scene, {path_trace, table}));
        must(tracer.start({.width = o.width, .height = o.height, .last_bounce = o.bounces}, {.transform = eye.camera_to_world, .fov_y = camera.fov_y}));
        const auto progress = must(tracer.advance(samples));
        std::cout << std::format("reference: {} samples, {:.0f} ms of GPU time\n", progress.samples, progress.gpu_ms);
        const auto result = must(tracer.image());
        std::string bytes(size * 2, '\0');
        for (std::size_t i = 0; i < empty.pixels.size(); ++i)
            for (std::size_t n = 0; n < 3; ++n) out[0].pixels[i][n] = result.direct_diffuse[i][n], out[1].pixels[i][n] = result.indirect_diffuse[i][n];
        for (std::size_t i = 0; i < 2; ++i) std::memcpy(bytes.data() + i * size, out[i].pixels.data(), size);
        fs::create_directories(file.parent_path());
        must(platform::write_file_atomic(file, bytes));
        return out;
    }

    Options o;
    Logger logger;
    lab::BenchmarkScene source;
    shader::Compiler compiler;
    rhi::Device device;
    RtScene scene;
    std::optional<lab::Runner> runner;
    lab::Camera camera;
    lab::Eye eye;
    std::vector<RtLight> lights;  // with --sun, --flicker, --glow and --torch: what the scene was last given
    std::vector<RtMaterial> materials;
    int number = 0, light_frame = 0, sky_frame = 0;
    std::optional<rhi::Owned<rhi::TextureHandle>> sky;
};

bool inside(const std::vector<std::array<float, 2>>& polygon, float x, float y) {
    bool in = false;
    for (std::size_t i = 0, j = polygon.size() - 1; i < polygon.size(); j = i++)
        if ((polygon[i][1] > y) != (polygon[j][1] > y) && x < (polygon[j][0] - polygon[i][0]) * (y - polygon[i][1]) / (polygon[j][1] - polygon[i][1]) + polygon[i][0]) in = !in;
    return in;
}

// `ours` and `truth`: light from everything but analytic lights, sent on diffusely.
void compare(const Image& ours, const Image& truth, const std::vector<lab::Region>& regions, const std::string& camera) {
    double a = 0, b = 0;
    for (std::size_t i = 0; i < ours.pixels.size(); ++i) a += static_cast<double>(luminance(ours.pixels[i])), b += static_cast<double>(luminance(truth.pixels[i]));
    // Errors of 8x8 blocks, which hardly contain the reference's noise. Relative to the block, and at least a tenth of the mean.
    const double floor = 0.1 * b / static_cast<double>(truth.pixels.size());
    std::vector<double> errors;
    for (std::uint32_t y = 0; y + 8 <= ours.height; y += 8)
        for (std::uint32_t x = 0; x + 8 <= ours.width; x += 8) {
            double p = 0, q = 0;
            for (std::uint32_t k = 0; k < 64; ++k) {
                const std::size_t i = std::size_t{y + k / 8} * ours.width + x + k % 8;
                p += static_cast<double>(luminance(ours.pixels[i])) / 64, q += static_cast<double>(luminance(truth.pixels[i])) / 64;
            }
            if (q > 0) errors.push_back(std::abs(p - q) / std::max(q, floor));  // not the empty background
        }
    double mean_error = 0;
    for (const double e : errors) mean_error += e / static_cast<double>(errors.size());
    std::cout << std::format("GI light against the reference: mean luminance {:.3f} nits, reference {:.3f}, bias {:+.1f}%\n", a / static_cast<double>(ours.pixels.size()), b / static_cast<double>(ours.pixels.size()), (a / b - 1) * 100);
    std::cout << std::format("8x8 blocks, relative error: mean {:.1f}%, median {:.1f}%, 95th percentile {:.1f}%\n", mean_error * 100, median(errors) * 100, median(errors, 0.95) * 100);
    for (const auto& r : regions) {
        if (r.camera != camera) continue;
        std::array<double, 3> p{}, q{};
        double count = 0;
        for (std::uint32_t y = 0; y < ours.height; ++y)
            for (std::uint32_t x = 0; x < ours.width; ++x)
                if (inside(r.polygon, (static_cast<float>(x) + 0.5f) / static_cast<float>(ours.width), (static_cast<float>(y) + 0.5f) / static_cast<float>(ours.height))) {
                    const std::size_t i = std::size_t{y} * ours.width + x;
                    for (std::size_t n = 0; n < 3; ++n) p[n] += static_cast<double>(ours.pixels[i][n]), q[n] += static_cast<double>(truth.pixels[i][n]);
                    count += 1;
                }
        if (count == 0) continue;
        std::cout << std::format("  {:24} ours {:9.4g} {:9.4g} {:9.4g}   reference {:9.4g} {:9.4g} {:9.4g}   ratio {:.2f} {:.2f} {:.2f}\n", r.name, p[0] / count, p[1] / count, p[2] / count, q[0] / count, q[1] / count,
                                 q[2] / count, p[0] / q[0], p[1] / q[1], p[2] / q[2]);
    }
}

// Judges how the light follows a switch: how fast, how evenly, and how still it is when nothing changes.
class Reaction {
public:
    static constexpr std::uint32_t kBlock = 16;   // pixels
    static constexpr std::uint32_t kWindow = 16;  // half pixels: evenness is judged in 32x32 pixels of one flat surface
    // `flickers`: the light itself comes and goes with kFlicker. That wave is taken out of the variation at rest, whatever its delay.
    Reaction(std::uint32_t width, std::uint32_t height, int at, bool flickers) : width_(width), height_(height), at_(at), flickers_(flickers), mean_(std::size_t{width} * height), square_(mean_.size()), wave_(mean_.size()) {}

    void add(int frame, const Image& light) {
        std::vector<double> blocks(std::size_t{(width_ + kBlock - 1) / kBlock} * ((height_ + kBlock - 1) / kBlock));
        std::vector<_Float16> half(std::size_t{width_ / 2} * (height_ / 2));
        const bool still = frame >= at_ - still_ && frame < at_;
        const auto wave = flicker_at(frame);
        const auto span = static_cast<float>(still_);
        for (std::uint32_t y = 0; y < height_; ++y)
            for (std::uint32_t x = 0; x < width_; ++x) {
                const std::size_t i = std::size_t{y} * width_ + x;
                const float v = luminance(light.pixels[i]);
                blocks[std::size_t{y / kBlock} * ((width_ + kBlock - 1) / kBlock) + x / kBlock] += static_cast<double>(v) / (kBlock * kBlock);
                if (x / 2 < width_ / 2 && y / 2 < height_ / 2) half[std::size_t{y / 2} * (width_ / 2) + x / 2] += static_cast<_Float16>(v / 4);
                if (still) mean_[i] += v / span, square_[i] += v * v / span, wave_[i][0] += v * wave[0] / span, wave_[i][1] += v * wave[1] / span;
            }
        blocks_.push_back(std::move(blocks));
        half_.push_back(std::move(half));
    }
    void write(const fs::path& file) const {
        std::string bytes;
        for (const auto& blocks : blocks_)
            for (const double v : blocks) {
                const auto one = std::bit_cast<std::array<char, 4>>(static_cast<float>(v));
                bytes.append(one.data(), one.size());
            }
        must(platform::write_file_atomic(file, bytes));
    }

    // `surface`: the packed normal and instance of every pixel.
    void report(const Image& surface) const {
        const int frames = static_cast<int>(blocks_.size());
        const auto share = [](double part, double whole) { return whole > 0 ? part / whole : 0; };
        // At rest: standard deviation over time, relative to the mean.
        double pixels = 0, pixel_count = 0, large = 0, large_count = 0, every = 0, every_count = 0, brightest = 0;
        for (std::size_t i = 0; i < mean_.size(); ++i)
            if (mean_[i] > 0) pixels += static_cast<double>(std::sqrt(std::max(0.0f, square_[i] - mean_[i] * mean_[i] - true_variance(wave_[i]))) / mean_[i]), pixel_count += 1;
        const auto mean = [&](std::size_t block, int from, int to) { double sum = 0; for (int f = from; f < to; ++f) sum += blocks_[static_cast<std::size_t>(f)][block] / (to - from); return sum; };
        for (std::size_t b = 0; b < blocks_[0].size(); ++b) brightest = std::max(brightest, mean(b, at_ - still_, at_));
        for (std::size_t b = 0; b < blocks_[0].size(); ++b) {
            const double m = mean(b, at_ - still_, at_);
            if (m <= 0) continue;
            double sum = 0;
            std::array<float, 2> wave{};
            for (int f = at_ - still_; f < at_; ++f) {
                const double off = blocks_[static_cast<std::size_t>(f)][b] - m;
                sum += off * off / still_;
                for (std::size_t k = 0; k < 2; ++k) wave[k] += static_cast<float>(off) * flicker_at(f)[k] / static_cast<float>(still_);
            }
            const double varies = std::sqrt(std::max(0.0, sum - static_cast<double>(true_variance(wave)))) / m;
            every += varies, every_count += 1;
            if (m > kLit * brightest) large += varies, large_count += 1;
        }
        std::cout << std::format("still for {} frames: light varies over time by {:.2f}% per pixel, {:.2f}% per block of 16x16 that receives light ({} of {}; old count, every block with any light: {:.2f}%)\n",
                                 still_, 100 * share(pixels, pixel_count), 100 * share(large, large_count), large_count, every_count, 100 * share(every, every_count));

        // Speed, in blocks where the switch changes the light by more than a fifth.
        double before = 0, after = 0;
        std::vector<std::size_t> chosen;
        for (std::size_t i = 0; i < blocks_[0].size(); ++i) {
            const double was = mean(i, at_ - 10, at_), is = mean(i, frames - 20, frames);
            if (std::abs(is - was) > 0.2 * std::max(is, was)) chosen.push_back(i), before += was, after += is;
        }
        const auto until = [&](double part) {  // the frame of the switch counts as 1
            for (int f = at_; f < frames; ++f) {
                double now = 0;
                for (const std::size_t i : chosen) now += blocks_[static_cast<std::size_t>(f)][i];
                if (std::abs(now - before) >= part * std::abs(after - before)) return f - at_ + 1;
            }
            return -1;
        };
        const double count = std::max<double>(1, static_cast<double>(chosen.size()));
        std::cout << std::format("switched in frame {}: {:.0f}% of the image changes, there from {:.4g} to {:.4g} nits; half of the change after {} frames, 90% after {}, 98% after {}\n", at_,
                                 100 * static_cast<double>(chosen.size()) / static_cast<double>(blocks_[0].size()), before / count, after / count, until(0.5), until(0.9), until(0.98));

        // Evenness: light divided by its settled value, less its slope over the window. What is left are patches.
        const std::uint32_t across = width_ / 2, down = height_ / 2;
        std::vector<float> settled(std::size_t{across} * down);
        for (int f = frames - 20; f < frames; ++f)
            for (std::size_t i = 0; i < settled.size(); ++i) settled[i] += static_cast<float>(half_[static_cast<std::size_t>(f)][i]) / 20;
        std::vector<std::array<std::uint32_t, 2>> windows;
        for (std::uint32_t y = 0; y + kWindow <= down; y += kWindow)
            for (std::uint32_t x = 0; x + kWindow <= across; x += kWindow) {
                const auto key = [&](std::uint32_t px, std::uint32_t py) { std::array<std::uint32_t, 2> k{}; std::memcpy(k.data(), surface.pixels[std::size_t{py} * width_ + px].data(), sizeof k); return k; };
                const auto first = key(x * 2, y * 2);
                bool flat = first[1] != 0;
                for (std::uint32_t py = y * 2; flat && py < (y + kWindow) * 2; ++py)
                    for (std::uint32_t px = x * 2; flat && px < (x + kWindow) * 2; ++px) flat = key(px, py) == first;
                if (flat) windows.push_back({x, y});
            }
        const auto patches = [&](int f) {
            const auto& light = half_[static_cast<std::size_t>(f)];
            double total = 0;
            for (const auto& [x0, y0] : windows) {
                constexpr double n = kWindow * kWindow, middle = (kWindow - 1) / 2.0, spread = (kWindow * kWindow - 1) / 12.0;
                double sum = 0, sx = 0, sy = 0, squares = 0;
                for (std::uint32_t y = 0; y < kWindow; ++y)
                    for (std::uint32_t x = 0; x < kWindow; ++x) {
                        const std::size_t i = std::size_t{y0 + y} * across + x0 + x;
                        const double v = static_cast<double>(light[i]) / std::max(static_cast<double>(settled[i]), 1e-6);
                        sum += v, sx += v * (x - middle), sy += v * (y - middle), squares += v * v;
                    }
                const double average = sum / n;
                const double rest = squares / n - average * average - (sx * sx + sy * sy) / (n * n * spread);
                total += std::sqrt(std::max(0.0, rest)) / std::max(average, 1e-6) / static_cast<double>(windows.size());
            }
            return total * 100;
        };
        if (windows.empty()) return;
        double peak = 0, first60 = 0, end = 0, start = 0;
        int peak_at = 0;
        std::string line;
        for (int f = at_; f < std::min(frames, at_ + 60); ++f) {
            const double p = patches(f);
            if (p > peak) peak = p, peak_at = f - at_ + 1;
            first60 += p / 60;
            const int k = f - at_ + 1;
            if (k == 1 || k == 3 || k == 5 || k == 8 || k == 12 || k == 16 || k == 24 || k == 32 || k == 48) line += std::format(" {}:{:.1f}", k, p);
        }
        for (int i = 1; i <= 10; ++i) end += patches(frames - i) / 10, start += patches(at_ - i) / 10;
        std::cout << std::format("evenness on {} flat windows of 32x32 pixels, patches in %: before the switch {:.2f}, peak {:.2f} after {} frames, mean of 60 frames {:.2f}, settled {:.2f}; by frame{}\n", windows.size(), start, peak, peak_at,
                                 first60, end, line);
    }

private:
    static constexpr double kLit = 1e-3;  // of the brightest block: below it, a block is black, and what little it holds varies by any amount
    float true_variance(const std::array<float, 2>& wave) const { return flickers_ ? 2 * (wave[0] * wave[0] + wave[1] * wave[1]) : 0; }
    std::uint32_t width_, height_;
    int at_;
    int still_ = std::clamp((at_ - 100) / kFlicker * kFlicker, 40, 200);  // frames before the switch by which calm is judged: whole waves of kFlicker, 200 if the run is long enough
    bool flickers_;
    std::vector<std::vector<double>> blocks_;
    std::vector<std::vector<_Float16>> half_;
    std::vector<float> mean_, square_;
    std::vector<std::array<float, 2>> wave_;
};

// How much the light varies over many seconds while nothing changes: the standard deviation over time by the mean, for blocks of 32 pixels.
class Drift {
public:
    void add(const Image& light) {
        if (sum_.pixels.empty()) sum_ = {light.width, light.height, std::vector<Rgb>(light.pixels.size())};
        const std::uint32_t across = light.width / 32, down = light.height / 32;
        std::vector<double> blocks(std::size_t{across} * down);
        double whole = 0;
        for (std::uint32_t y = 0; y < light.height; ++y)
            for (std::uint32_t x = 0; x < light.width; ++x) {
                const Rgb& v = light.pixels[std::size_t{y} * light.width + x];
                const auto l = static_cast<double>(luminance(v));
                whole += l / static_cast<double>(light.pixels.size());
                if (y / 32 < down && x / 32 < across) blocks[std::size_t{y / 32} * across + x / 32] += l / 1024;
                for (std::size_t n = 0; n < 3; ++n) sum_.pixels[std::size_t{y} * light.width + x][n] += v[n];
            }
        blocks_.push_back(std::move(blocks)), whole_.push_back(whole);
    }
    Image mean() const {
        Image out = sum_;
        for (Rgb& v : out.pixels) for (float& c : v) c /= static_cast<float>(whole_.size());
        return out;
    }
    void report() const {
        const auto of = [](const std::vector<double>& v) {
            double mean = 0, square = 0;
            for (const double x : v) mean += x / static_cast<double>(v.size());
            for (const double x : v) square += (x - mean) * (x - mean) / static_cast<double>(v.size() - 1);
            return std::array{mean, mean > 0 ? std::sqrt(square) / mean : 0};
        };
        std::vector<double> varies, series;
        for (std::size_t b = 0; b < blocks_[0].size(); ++b) {
            series.clear();
            for (const auto& f : blocks_) series.push_back(f[b]);
            if (const auto [mean, share] = of(series); mean > 0) varies.push_back(share);
        }
        double all = 0;
        for (const double v : varies) all += v / static_cast<double>(varies.size());
        const auto [mean, share] = of(whole_);
        std::cout << std::format("DRIFT over {} pictures: whole image {:.5g} nits, varies by {:.2f}%; blocks of 32x32 pixels vary by {:.2f}% (median {:.2f}, 95th percentile {:.2f}, highest {:.2f})\n", whole_.size(), mean, share * 100, all * 100,
                                 median(varies) * 100, median(varies, 0.95) * 100, std::ranges::max(varies) * 100);
    }
private:
    Image sum_;
    std::vector<std::vector<double>> blocks_;
    std::vector<double> whole_;
};

int run(const Options& o) {
    if (o.react > 0 && (o.react < 40 || o.frames < o.react + 80)) stop("--react needs 40 frames before the switch and 80 after it");
    Lab lab(o);
    lab.source.hold = o.hold;
    fs::create_directories(fs::path(o.out).parent_path());
    // The scene's structures first, so that no frame of the GI misses geometry.
    for (int i = 0; i < 64; ++i) {
        auto c = must(lab.device.begin_commands());
        const auto update = must(lab.scene.update(c, lab.source.at(o.at)));
        must(lab.device.wait(must(lab.device.submit(std::move(c)))));
        if (update.stats.waiting_meshes == 0 && update.stats.compacted == 0 && i > 2) {
            std::cout << std::format("{}: {} instances, {} unique triangles, {} lights\n", lab.source.name, update.stats.instances, update.stats.unique_triangles, update.stats.lights);
            break;
        }
    }

    Drift drift;
    std::map<std::string, std::vector<double>> times;
    std::vector<std::string> order;
    std::vector<double> totals;
    std::vector<rhi::Submission> flight;
    Reaction reaction(o.width, o.height, o.react, o.flicker != 0 || o.glow != 0);
    std::vector<double> recording;
    std::string rows;
    const auto collect = [&](rhi::Submission s) {
        must(lab.device.wait(s));
        double total = 0, all = 0;
        bool switched = false;
        std::string passes;
        for (const auto& t : must(lab.device.timings(s))) {
            if (!times.contains(t.name)) order.push_back(t.name);
            times[t.name].push_back(t.duration_ms);
            if (t.name.starts_with("gi.")) total += t.duration_ms;
            all += t.duration_ms;
            switched |= t.name == "gi.change";
            passes += std::format("{}:{:.3f};", t.name, t.duration_ms);
        }
        rows += std::format("{} {:.3f} {:.3f} {:.3f} {} {}\n", totals.size(), recording[totals.size()], total, all, switched ? 1 : 0, passes);
        totals.push_back(total);
    };
    for (int f = 0; f < o.frames; ++f) {
        const auto began = std::chrono::steady_clock::now();
        flight.push_back(lab.frame(o.swing > 0 ? o.swing - std::abs(o.swing - f % (2 * o.swing)) : o.animate ? o.at + f : o.at, f + 1 == o.frames || (o.stats > 0 && f % o.stats == 0)));
        recording.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count());
        if (flight.size() >= 3) {  // keeps the GPU busy
            collect(flight.front());
            flight.erase(flight.begin());
        }
        if (o.stats > 0 && f % o.stats == 0) {
            must(lab.device.wait_idle());
            const auto t = must(lab.runner->gi().read_stats());
            std::cout << std::format("frame {:4}: probes {} wanted {} cells {} waiting {} lit {} split {} evicted {} refused {} unlit {}\n", f, t.probes, t.adaptive_wanted, t.cells, t.cells_waiting, t.cells_lit, t.cells_split,
                                     t.cells_evicted, t.cells_refused, t.rays_unlit);
        }
        if (o.drift > 0 && f >= o.drift_from && f % o.drift == 0) {
            must(lab.device.wait_idle());
            drift.add(must(lab.runner->read("result")));
        }
        if (o.react > 0) {
            must(lab.device.wait_idle());
            reaction.add(f, must(lab.runner->read("result")));
        }
        if (o.sequence > 0 && f >= o.sequence_from && f % o.sequence == 0) {
            must(lab.device.wait_idle());
            const Image light = must(lab.runner->read("result")), layer = must(lab.runner->diffuse_layer(lab.eye)), emissive = must(lab.runner->read("emissive")),
                        direct = must(lab.runner->direct_light(lab.eye, 8));
            Image full = light;
            for (std::size_t i = 0; i < full.pixels.size(); ++i)
                for (std::size_t n = 0; n < 3; ++n) full.pixels[i][n] = light.pixels[i][n] * layer.pixels[i][n] + direct.pixels[i][n] + emissive.pixels[i][n];
            write_png(std::format("{}-{:04}.png", o.out, f), light, lab.camera.exposure);
            write_png(std::format("{}-{:04}-full.png", o.out, f), full, lab.camera.exposure);
        }
    }
    for (const auto s : flight) collect(s);
    if (!o.times.empty()) must(platform::write_file_atomic(o.times, rows));
    if (o.react > 0) {
        if (!o.blocks.empty()) reaction.write(o.blocks);
        reaction.report(must(lab.runner->read("normal")));
    }
    const auto stats = must(lab.runner->gi().read_stats());
    std::cout << std::format("probes {} (adaptive wanted {}), cells {}, waiting {}, lit {}, split {}, evicted {}, refused {}, rays on unlit cells {}\n", stats.probes, stats.adaptive_wanted, stats.cells,
                             stats.cells_waiting, stats.cells_lit, stats.cells_split, stats.cells_evicted, stats.cells_refused, stats.rays_unlit);
    if (o.bench) {
        double load[3]{};
        getloadavg(load, 3);
        std::cout << std::format("GPU time in ms over {} frames at {}x{}, load {:.1f} {:.1f}\n", totals.size(), o.width, o.height, load[0], load[1]);
        const std::size_t skip = std::min<std::size_t>(totals.size() / 4, 60);
        const auto late = [&](const std::vector<double>& v) { return std::vector<double>(v.begin() + static_cast<std::ptrdiff_t>(std::min(skip, v.size() - 1)), v.end()); };
        for (const std::string& name : order)
            if (times[name].size() > 4) std::cout << std::format("  {:20} median {:6.3f}  p95 {:6.3f}\n", name, median(late(times[name])), median(late(times[name]), 0.95));
        std::cout << std::format("  {:20} median {:6.3f}  p95 {:6.3f}\n", "all gi.*", median(late(totals)), median(late(totals), 0.95));
    }

    for (const GiImage v : o.views) {
        const bool light = v == GiImage::result || v == GiImage::gathered || v == GiImage::probe_radiance || v == GiImage::probe_filtered || v == GiImage::cache_light;
        write_png(std::format("{}-{}.png", o.out, to_string(v)), must(lab.runner->show(v)), light ? lab.camera.exposure : 0);
    }
    if (o.drift > 0) drift.report();
    const Image arriving = o.drift > 0 ? drift.mean() : must(lab.runner->read("result"));
    Image light = arriving;
    if (o.jitter > 0) {
        for (Rgb& v : light.pixels) v = {};
        for (int f = 0; f < o.jitter; ++f) {
            must(lab.device.wait(lab.frame(o.animate ? o.at + o.frames + f : o.at, false)));
            const Image now = must(lab.runner->read("result")), layer = must(lab.runner->diffuse_layer_once(lab.eye));
            for (std::size_t i = 0; i < light.pixels.size(); ++i)
                for (std::size_t n = 0; n < 3; ++n) light.pixels[i][n] += now.pixels[i][n] * layer.pixels[i][n] / static_cast<float>(o.jitter);
        }
        lab.eye.view.jitter = {};
    }
    const Image layer = must(lab.runner->diffuse_layer(lab.eye)),
                emissive = must(lab.runner->read("emissive")), direct = must(lab.runner->direct_light(lab.eye, 32));
    Image full = arriving;
    for (std::size_t i = 0; i < light.pixels.size(); ++i)
        for (std::size_t n = 0; n < 3; ++n) {
            if (o.jitter == 0) light.pixels[i][n] *= layer.pixels[i][n];
            full.pixels[i][n] = light.pixels[i][n] + direct.pixels[i][n] + emissive.pixels[i][n];
        }
    std::vector<ExrChannel> dump;
    const auto keep = [&](const std::string& name, const Image& image) {
        for (std::size_t n = 0; n < 3; ++n) {
            ExrChannel& c = dump.emplace_back(ExrChannel{name + "." + "RGB"[n], {}});
            for (const Rgb& v : image.pixels) c.values.push_back(v[n]);
        }
    };
    const auto save = [&] { if (o.dump) must(platform::write_file_atomic(o.out + ".exr", must(write_exr(o.width, o.height, dump)))); };
    keep("light", light), keep("direct", direct), keep("emissive", emissive), keep("layer", layer);
    if (o.reference == 0) save();
    write_png(o.out + "-full.png", full, lab.camera.exposure);
    write_png(o.out + "-light.png", light, lab.camera.exposure);
    if (o.reference > 0) {
        const auto reference = lab.reference(o.reference);
        Image truth = reference[0], truth_full = truth;
        double analytic = 0, straight = 0;
        for (std::size_t i = 0; i < truth.pixels.size(); ++i) {
            analytic += static_cast<double>(luminance(direct.pixels[i])), straight += static_cast<double>(luminance(reference[0].pixels[i]));
            for (std::size_t n = 0; n < 3; ++n) truth.pixels[i][n] += reference[1].pixels[i][n], truth_full.pixels[i][n] = truth.pixels[i][n];
        }
        const auto count = static_cast<double>(truth.pixels.size());
        std::cout << std::format("direct light: {:.3f} nits from analytic lights by the lab; reference {:.3f} including emissive surfaces and sky\n", analytic / count, straight / count);
        for (std::size_t i = 0; i < truth.pixels.size(); ++i)
            for (std::size_t n = 0; n < 3; ++n) {
                truth_full.pixels[i][n] += emissive.pixels[i][n];
                truth.pixels[i][n] -= direct.pixels[i][n];
            }
        keep("truth", truth), keep("straight", reference[0]), keep("bounced", reference[1]), save();
        write_png(o.out + "-full-reference.png", truth_full, lab.camera.exposure);
        write_png(o.out + "-light-reference.png", truth, lab.camera.exposure);
        // Where we differ: red is too bright, blue too dark, full color at 25%. Averaged over 4x4 pixels against the reference's noise.
        Image off = truth;
        for (std::uint32_t y = 0; y < off.height; ++y)
            for (std::uint32_t x = 0; x < off.width; ++x) {
                float p = 0, q = 0;
                for (std::uint32_t k = 0; k < 16; ++k) {
                    const std::size_t i = std::size_t{std::min(y / 4 * 4 + k / 4, off.height - 1)} * off.width + std::min(x / 4 * 4 + k % 4, off.width - 1);
                    p += luminance(light.pixels[i]), q += luminance(truth.pixels[i]);
                }
                const float e = q > 0 ? std::clamp((p / q - 1) * 4, -1.0f, 1.0f) : 0;
                off.pixels[std::size_t{y} * off.width + x] = {1 + std::min(e, 0.0f), 1 - std::abs(e), 1 - std::max(e, 0.0f)};
            }
        write_png(o.out + "-error.png", off, 0);
        compare(light, truth, lab.source.regions, o.camera);
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) { return run(parse(argc, argv)); }
