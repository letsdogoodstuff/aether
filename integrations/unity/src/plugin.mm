// Aether inside Unity: the picture comes from our Metal 4 queue, and Unity's queue waits for it on the GPU.
#import <Metal/Metal.h>

#include <IUnityGraphicsMetal.h>
#include <IUnityInterface.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <map>
#include <mutex>
#include <numbers>
#include <vector>

#include "aether/render/renderer.h"
#include "aether/rhi/device.h"
#include "aether/shader/package.h"
#include "aether_unity.h"

namespace {

using namespace aether;
using namespace aether::render;

constexpr std::uint32_t kRing = 3;
constexpr float kPi = std::numbers::pi_v<float>;
// Nits for a radiance of 1 in URP. Any number would do, since the exposure takes it away again; this one keeps values in a usual range.
constexpr float kNits = 1000;

double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

struct Frame {
    std::shared_ptr<const RenderScene> scene;
    RenderCamera camera;
    float seconds = 0;
    bool cut = false;
    StylizedLighting style{};
    double handed_ms = 0;
};
struct Times {
    std::uint64_t number = 0;
    double begun = 0;       // when the render thread came to it, in seconds
    double handed_ms = 0;   // main thread: Unity's values into our scene
    double waited_ms = 0;   // render thread: for the GPU to finish an older picture
    double drawn_ms = 0;    // render thread: recording and submitting ours
    double joined_ms = 0;   // render thread: the event in Unity's command buffer
    double ours_ms = -1;    // GPU
    double unity_start = 0, unity_end = 0;  // GPU, of the command buffer that shows the picture
    double before_start = 0, before_end = 0;  // GPU, of the one that `split` cut off
    std::uint32_t expected = 0, found[5] = {};
    bool verified = false;
};
struct Params {
    std::uint32_t frame = 0, loops = 0;
};

struct Plugin {
    // Held by whoever works with what follows: the main thread for a moment, the render thread while it draws.
    std::mutex mutex;
    IUnityInterfaces* interfaces = nullptr;
    IUnityGraphicsMetalV2* unity = nullptr;
    std::string problem, about;
    Logger logger;
    std::optional<rhi::Device> device;
    std::unique_ptr<Renderer> renderer;
    rhi::Owned<rhi::PipelineHandle> numbered;
    std::array<rhi::Owned<rhi::TextureHandle>, kRing> ring;
    std::array<id<MTLTexture>, kRing> native, views;
    id<MTLSharedEvent> ours, theirs;             // reached by our queue, and by Unity's
    std::array<std::uint64_t, kRing> released{};  // the value of `theirs` when Unity has read the texture
    std::uint64_t releases = 0;
    std::optional<std::uint32_t> showing;  // the texture that Unity's commands read since the last release
    std::uint32_t width = 0, height = 0;
    AetherOptions options{};
    AetherOptions drawn_with{};
    std::vector<std::shared_ptr<const Mesh>> meshes;
    std::uint64_t world = new_world();
    struct Running { std::uint64_t number = 0; rhi::Submission done; };
    std::deque<Running> running;
    id<MTLBuffer> found;  // five pixels for each frame of a while

    std::mutex frames_mutex;  // for the two threads to pass frames without waiting for a picture
    std::map<std::uint64_t, Frame> frames;
    StylizedLighting style{};
    std::shared_ptr<const RenderScene> last;
    std::vector<std::byte> last_input;

    std::mutex times_mutex;  // Metal's threads write here, too
    std::map<std::uint64_t, Times> times;
};
Plugin* the_plugin = nullptr;
Plugin& plugin() {
    if (the_plugin == nullptr) the_plugin = new Plugin;  // never destroyed: nothing of it may run after main
    return *the_plugin;
}

bool say(Plugin& p, const Errors& errors, std::string_view what) {
    p.problem = std::string(what) + ": " + errors.front().message;
    std::fprintf(stderr, "[aether] %s\n", p.problem.c_str());
    return false;
}

// ---- Unity's space into ours: z changes its sign

Mat4 flipped(const AetherMatrix& u) {
    Mat4 out;
    for (std::size_t column = 0; column < 4; ++column)
        for (std::size_t row = 0; row < 4; ++row) out.m[column * 4 + row] = u.m[column * 4 + row] * ((column == 2) != (row == 2) ? -1.0f : 1.0f);
    return out;
}
Vec3 axis(const Mat4& m, std::size_t column) { return {m.m[column * 4], m.m[column * 4 + 1], m.m[column * 4 + 2]}; }
float length(Vec3 v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }
Vec3 over(Vec3 v, float by) { return by > 0 ? Vec3{v.x / by, v.y / by, v.z / by} : v; }
Vec3 times(Vec3 v, float by) { return {v.x * by, v.y * by, v.z * by}; }
Vec3 vec(const float* v) { return {v[0], v[1], v[2]}; }
Mat4 rigid(Mat4 m) {
    for (std::size_t column = 0; column < 3; ++column) {
        const Vec3 a = over(axis(m, column), length(axis(m, column)));
        m.m[column * 4] = a.x;
        m.m[column * 4 + 1] = a.y;
        m.m[column * 4 + 2] = a.z;
    }
    return m;
}

std::shared_ptr<const RenderScene> make_scene(const Plugin& p, const AetherView& view, std::span<const AetherInstance> instances, std::span<const AetherLamp> lamps,
                                              std::span<const AetherSurface> surfaces, std::uint64_t number) {
    auto scene = std::make_shared<RenderScene>();
    scene->world = p.world;
    scene->revision = scene->tick = number;
    scene->meshes = p.meshes;
    for (const AetherSurface& s : surfaces)
        scene->materials.push_back({.base_color = vec(s.base_color), .emissive = times(vec(s.emission), kNits), .roughness = 1 - s.smoothness, .metallic = s.metallic});
    for (const AetherInstance& i : instances) {
        if (i.mesh >= p.meshes.size() || i.part >= p.meshes[i.mesh]->data().parts.size() || i.surface >= surfaces.size()) continue;
        const Mat4 at = flipped(i.local_to_world);
        scene->instances.push_back({.entity = {i.entity}, .mesh = i.mesh, .part = i.part, .material = i.surface, .cast_shadows = i.casts_shadows != 0,
                                    .transform = at, .previous_transform = at, .bounds = transform_bounds(at, p.meshes[i.mesh]->bounds())});
    }
    std::ranges::sort(scene->instances, {}, [](const RenderInstance& i) { return std::tuple(i.mesh, i.part, i.entity); });
    for (const AetherLamp& u : lamps) {
        const Mat4 frame = rigid(flipped(u.local_to_world));
        RenderLight l;
        l.entity = {u.entity};
        l.type = u.type == 0 ? LightType::directional : u.type == 1 ? LightType::point : LightType::spot;
        l.cast_shadows = u.casts_shadows != 0;
        l.position = axis(frame, 3);
        l.right = axis(frame, 0);
        l.up = axis(frame, 1);
        l.direction = times(axis(frame, 2), -1);
        // URP leaves out the division by pi in a matte surface, so its lights are pi times as strong as their numbers.
        l.color = vec(u.color);
        l.intensity = kPi * kNits;
        l.range = u.range;
        l.radius = u.radius;
        l.cos_outer = std::cos(u.outer_angle * kPi / 360);
        l.cos_inner = std::max(std::cos(u.inner_angle * kPi / 360), l.cos_outer + 1e-4f);
        scene->lights.push_back(l);
    }
    const auto strength = [](const RenderLight& l) { return l.color.x * 0.2126f + l.color.y * 0.7152f + l.color.z * 0.0722f; };
    std::ranges::stable_sort(scene->lights, {}, [&](const RenderLight& l) { return l.type == LightType::directional ? -strength(l) : 1.0f; });
    if (view.sky[0] > 0 || view.sky[1] > 0 || view.sky[2] > 0) scene->sky = {.kind = RenderSky::Kind::uniform, .color = vec(view.sky), .nits = kNits};
    return scene;
}

// ---- the render thread

// Waits for our oldest picture and notes its times.
void finish_oldest(Plugin& p) {
    const Plugin::Running oldest = p.running.front();
    p.running.pop_front();
    if (const auto ok = p.device->wait(oldest.done); !ok) say(p, ok.error(), "wait");
    const auto ms = p.device->gpu_time(oldest.done);
    const std::lock_guard lock(p.times_mutex);
    if (const auto it = p.times.find(oldest.number); it != p.times.end()) it->second.ours_ms = ms ? *ms : -1;
}

Settings settings_of(const AetherOptions& o, const StylizedLighting& style) {
    Settings s{.mode = o.radiance != 0 ? Mode::radiance : Mode::fast, .resolution_scale = o.resolution_scale};
    s.stylized = style;
    if (o.look == 0) {
        s.tone_curve = ToneCurve::linear;
        s.bloom = s.local_exposure = s.vignette = 0;
    }
    return s;
}

// Our picture into a texture of the ring. False if there is none.
bool draw(Plugin& p, const Frame& frame, std::uint64_t number, std::uint32_t slot, rhi::Submission& done) {
    if (p.options.work == 1) {
        auto list = p.device->begin_commands(rhi::QueueType::graphics, "handover");
        if (!list) return say(p, list.error(), "handover");
        list->barrier(p.ring[slot], rhi::Use::none, rhi::Use::color_target);
        {
            const auto pass = list->pass("handover");
            list->begin_rendering({.colors = {{.texture = p.ring[slot]}}});
            list->bind_pipeline(p.numbered);
            list->bind_block(0, Params{.frame = static_cast<std::uint32_t>(number), .loops = p.options.loops});
            list->draw({.vertex_count = 3});
            list->end_rendering();
        }
        list->barrier(p.ring[slot], rhi::Use::color_target, rhi::Use::fragment_read);
        auto submitted = p.device->submit(std::move(*list));
        if (!submitted) return say(p, submitted.error(), "handover");
        done = *submitted;
        return true;
    }
    auto drawn = p.renderer->live({.scene = frame.scene, .camera = frame.camera, .width = p.width, .height = p.height,
                                   .ev100 = std::log2(kNits / (1.2f * std::max(p.options.exposure, 1e-3f))), .seconds = std::clamp(frame.seconds, 0.0f, 0.1f),
                                   .settings = settings_of(p.options, frame.style), .cut = frame.cut, .target = p.ring[slot].get()});
    if (!drawn) return say(p, drawn.error(), "live");
    done = drawn->done;
    return true;
}

// Ends Unity's encoder, and with `split` also its command buffer, so that what comes before our wait can start at once.
void split_off(Plugin& p, std::uint64_t number) {
    p.unity->EndCurrentCommandEncoder();
    if (p.options.split == 0) return;
    // The block runs long after this returns: it may hold pointers into the plug-in, but nothing of this stack.
    std::mutex* const guard = &p.times_mutex;
    std::map<std::uint64_t, Times>* const all = &p.times;
    [p.unity->CurrentCommandBuffer() addCompletedHandler:^(id<MTLCommandBuffer> b) {
      const std::lock_guard lock(*guard);
      Times& mine = (*all)[number];
      mine.before_start = b.GPUStartTime;
      mine.before_end = b.GPUEndTime;
    }];
    p.unity->CommitCurrentCommandBuffer();
}

void begin(Plugin& p, std::uint64_t number) {
    Times t{.number = number, .begun = now()};
    Frame frame;
    {
        const std::lock_guard lock(p.frames_mutex);
        const auto it = p.frames.find(number);
        if (it != p.frames.end()) frame = std::move(it->second);
        p.frames.erase(p.frames.begin(), p.frames.upper_bound(number));
    }
    t.handed_ms = frame.handed_ms;
    const auto slot = static_cast<std::uint32_t>(number % kRing);
    if (p.options.work != 0 && (p.options.work == 1 || frame.scene)) {
        // At most two pictures of ours are under way, as in the engine's own window. The renderer would wait as well; here the time shows.
        while (p.running.size() >= 2) finish_oldest(p);
        const double waited = now();
        t.waited_ms = (waited - t.begun) * 1000;
        if (p.options.events != 0 && p.released[slot] > 0) p.device->wait_for_native(rhi::QueueType::graphics, (__bridge void*)p.theirs, p.released[slot]);
        rhi::Submission done;
        const bool there = draw(p, frame, number, slot, done);
        const double drawn = now();
        t.drawn_ms = (drawn - waited) * 1000;
        if (there) {
            p.running.push_back({number, done});
            split_off(p, number);
            const id<MTLCommandBuffer> buffer = p.unity->CurrentCommandBuffer();
            if (p.options.events != 0) {
                // Unity is through with the texture of the frame before: all its commands so far come before this one.
                if (p.showing) {
                    [buffer encodeSignalEvent:p.theirs value:++p.releases];
                    p.released[*p.showing] = p.releases;
                }
                [buffer encodeWaitForEvent:p.ours value:done.value];
            }
            p.showing = slot;
            t.joined_ms = (now() - drawn) * 1000;
        }
    }
    const std::lock_guard lock(p.times_mutex);
    const Times early = p.times[number];  // what a block has written already
    t.before_start = early.before_start;
    t.before_end = early.before_end;
    p.times[number] = t;
}

void end(Plugin& p, std::uint64_t number) {
    const id<MTLCommandBuffer> buffer = p.unity->CurrentCommandBuffer();
    const bool verify = p.options.verify != 0 && p.options.work == 1;
    const std::uint32_t row = static_cast<std::uint32_t>(number % 64) * 5;
    if (verify) {
        p.unity->EndCurrentCommandEncoder();
        const id<MTLBlitCommandEncoder> blit = [buffer blitCommandEncoder];
        const std::array<MTLOrigin, 5> at{MTLOriginMake(0, 0, 0), MTLOriginMake(p.width - 1, 0, 0), MTLOriginMake(p.width / 2, p.height / 2, 0), MTLOriginMake(0, p.height - 1, 0),
                                          MTLOriginMake(p.width - 1, p.height - 1, 0)};
        for (std::uint32_t i = 0; i < 5; ++i)
            [blit copyFromTexture:p.native[number % kRing] sourceSlice:0 sourceLevel:0 sourceOrigin:at[i] sourceSize:MTLSizeMake(1, 1, 1)
                         toBuffer:p.found destinationOffset:(row + i) * 4 destinationBytesPerRow:4 destinationBytesPerImage:4];
        [blit endEncoding];
    }
    const id<MTLBuffer> found = p.found;
    std::mutex* const guard = &p.times_mutex;
    std::map<std::uint64_t, Times>* const all = &p.times;
    [buffer addCompletedHandler:^(id<MTLCommandBuffer> b) {
      const std::lock_guard lock(*guard);
      const auto it = all->find(number);
      if (it == all->end()) return;
      Times& t = it->second;
      t.unity_start = b.GPUStartTime;
      t.unity_end = b.GPUEndTime;
      if (!verify) return;
      t.verified = true;
      t.expected = static_cast<std::uint32_t>(number) & 0xffffff;
      const auto* pixels = static_cast<const std::uint8_t*>(found.contents) + std::size_t{row} * 4;
      for (std::size_t i = 0; i < 5; ++i) t.found[i] = pixels[i * 4 + 2] | static_cast<std::uint32_t>(pixels[i * 4 + 1]) << 8 | static_cast<std::uint32_t>(pixels[i * 4]) << 16;  // BGRA
    }];
}

void on_event(int event, void* data) {
    @autoreleasepool {
        Plugin& p = plugin();
        const std::lock_guard lock(p.mutex);
        if (!p.device || p.unity == nullptr) return;
        const auto number = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(data));
        if (event == AETHER_BEGIN) begin(p, number);
        if (event == AETHER_END) end(p, number);
    }
}

bool start(Plugin& p, const std::filesystem::path& shaders) {
    if (p.interfaces == nullptr) return say(p, {{.message = "Unity never called UnityPluginLoad"}}, "start");
    p.unity = UNITY_GET_INTERFACE(p.interfaces, IUnityGraphicsMetalV2);
    if (p.unity == nullptr) return say(p, {{.message = "there is no IUnityGraphicsMetalV2, so this is not Metal"}}, "start");
    auto device = rhi::Device::create({.logger = &p.logger, .label = "aether in unity"});
    if (!device) return say(p, device.error(), "device");
    p.device.emplace(std::move(*device));
    auto renderer = Renderer::create(*p.device, {.shaders = shaders});
    if (!renderer) return say(p, renderer.error(), "renderer");
    p.renderer = std::move(*renderer);
    auto program = shader::load_package(shaders / "handover.shader");
    if (!program) return say(p, program.error(), "handover.shader");
    auto pipeline = p.device->create_graphics_pipeline(*program, {.vertex = "cover", .fragment = "numbered", .colors = {{rhi::Format::bgra8_unorm}}, .cull = rhi::CullMode::none, .label = "handover"});
    if (!pipeline) return say(p, pipeline.error(), "handover pipeline");
    p.numbered = std::move(*pipeline);
    for (std::uint32_t i = 0; i < kRing; ++i) {
        auto texture = p.device->create_texture({.format = rhi::Format::bgra8_unorm, .width = p.width, .height = p.height, .usage = rhi::TextureUsage::attachment | rhi::TextureUsage::sampled,
                                                 .category = rhi::MemoryCategory::render_target, .label = "for unity"});
        if (!texture) return say(p, texture.error(), "texture");
        p.ring[i] = std::move(*texture);
        p.native[i] = (__bridge id<MTLTexture>)*p.device->native_texture(p.ring[i]);
        p.views[i] = [p.native[i] newTextureViewWithPixelFormat:MTLPixelFormatBGRA8Unorm_sRGB];
        if (p.views[i] == nil) return say(p, {{.message = "Metal refused the sRGB view"}}, "texture");
    }
    const id<MTLDevice> theirs = p.unity->MetalDevice(), own = p.native[0].device;
    p.ours = (__bridge id<MTLSharedEvent>)p.device->native_event(rhi::QueueType::graphics);
    p.theirs = [theirs newSharedEvent];
    p.found = [theirs newBufferWithLength:64 * 5 * 4 options:MTLResourceStorageModeShared];
    if (!p.ours || !p.theirs || !p.found) return say(p, {{.message = "Metal handover resources unavailable"}}, "start");
    p.about = std::string("host device ") + theirs.name.UTF8String + " (" + NSStringFromClass([theirs class]).UTF8String + "), same object as ours: " + (theirs == own ? "yes" : "no") +
              ", same registry id: " + (theirs.registryID == own.registryID ? "yes" : "no") + ", host queue " + NSStringFromClass([p.unity->CommandQueue() class]).UTF8String;
    return true;
}

// Also handles a partial start, so a retry cannot mistake a device without a renderer for a ready plug-in.
// p.mutex is held. Keep the loader interface and any diagnostic for the caller.
void stop(Plugin& p) {
    if (p.device) {
        // Our queue may still wait for a texture that Unity will not read any more.
        if (p.theirs.signaledValue < p.releases) p.theirs.signaledValue = p.releases;
        if (p.renderer) (void)p.renderer->finish_live();
        (void)p.device->wait_idle();
    }
    p.renderer.reset();
    p.numbered.reset();
    for (auto& t : p.ring) t.reset();
    p.running.clear();
    p.views = {};
    p.native = {};
    p.found = nil;
    p.ours = p.theirs = nil;
    p.device.reset();
    // The next shared event starts at zero. Waiting on an old value would stall the new queue.
    p.released = {};
    p.releases = 0;
    p.showing.reset();
    p.options = {};
    p.about.clear();
    p.unity = nullptr;
    p.last.reset();
    p.last_input.clear();
    p.meshes.clear();
    p.world = new_world();
    {
        const std::lock_guard lock(p.frames_mutex);
        p.frames.clear();
        p.style = {};
    }
    const std::lock_guard lock(p.times_mutex);
    p.times.clear();
}

}  // namespace

extern "C" {

void UNITY_INTERFACE_EXPORT UNITY_INTERFACE_API UnityPluginLoad(IUnityInterfaces* interfaces) { plugin().interfaces = interfaces; }
void UNITY_INTERFACE_EXPORT UNITY_INTERFACE_API UnityPluginUnload() { aether_stop(); }

int32_t aether_start(const char* shader_directory, uint32_t width, uint32_t height) {
    @autoreleasepool {
        Plugin& p = plugin();
        const std::lock_guard lock(p.mutex);
        if (p.device) return 1;
        p.problem.clear();
        p.width = width;
        p.height = height;
        if (start(p, shader_directory)) return 1;
        stop(p);
        return 0;
    }
}

void aether_stop(void) {
    @autoreleasepool {
        Plugin& p = plugin();
        const std::lock_guard lock(p.mutex);
        if (p.device) stop(p);
    }
}

const char* aether_problem(void) { return plugin().problem.c_str(); }
const char* aether_about(void) { return plugin().about.c_str(); }
uint32_t aether_ring_size(void) { return kRing; }
void* aether_ring_texture(uint32_t index) { return index < kRing ? (__bridge void*)plugin().views[index] : nullptr; }

void aether_set_options(const AetherOptions* options) {
    Plugin& p = plugin();
    const std::lock_guard lock(p.mutex);
    p.options = *options;
}

int32_t aether_style_defaults_v1(AetherStyleV1* out, uint32_t bytes) {
    if (!out || bytes != sizeof(*out)) return 0;
    const StylizedLighting s{};
    *out = {.enabled = s.enabled ? 1u : 0u, .bands = s.bands, .shadow_strength = s.shadow_strength,
            .bounce_saturation = s.bounce_saturation, .bounce_strength = s.bounce_strength, .highlight_softness = s.highlight_softness,
            .haze = s.haze, .reflection_detail = s.reflection_detail, .spill = s.spill};
    std::ranges::copy(s.shadow_color, out->shadow_color);
    std::ranges::copy(s.haze_color, out->haze_color);
    return 1;
}

int32_t aether_set_style_v1(const AetherStyleV1* style, uint32_t bytes) {
    if (!style || bytes != sizeof(*style)) return 0;
    const auto& in = *style;
    // Both comparisons must pass. This rejects NaN and infinity as well.
    const auto unit = [](float x) { return x >= 0 && x <= 1; };
    const auto twice = [](float x) { return x >= 0 && x <= 2; };
    if (in.enabled > 1 || in.bands < 2 || in.bands > 8 || !std::ranges::all_of(in.shadow_color, twice) || !std::ranges::all_of(in.haze_color, twice) ||
        !unit(in.shadow_strength) || !twice(in.bounce_saturation) || !twice(in.bounce_strength) || !unit(in.highlight_softness) || !unit(in.haze) ||
        !unit(in.reflection_detail) || !(in.spill >= 0 && in.spill <= 3)) return 0;
    StylizedLighting s{};
    s.enabled = in.enabled != 0;
    s.bands = in.bands;
    std::ranges::copy(in.shadow_color, s.shadow_color.begin());
    s.shadow_strength = in.shadow_strength;
    s.bounce_saturation = in.bounce_saturation;
    s.bounce_strength = in.bounce_strength;
    s.highlight_softness = in.highlight_softness;
    std::ranges::copy(in.haze_color, s.haze_color.begin());
    s.haze = in.haze;
    s.reflection_detail = in.reflection_detail;
    s.spill = in.spill;
    Plugin& p = plugin();
    const std::lock_guard lock(p.frames_mutex);
    p.style = s;
    return 1;
}

int32_t aether_add_mesh(const char* name, const float* positions, const float* normals, uint32_t vertices, const uint32_t* indices, uint32_t index_count, const uint32_t* parts,
                        uint32_t part_count) {
    MeshData data;
    for (std::uint32_t i = 0; i < vertices; ++i) {
        data.positions.push_back({positions[i * 3], positions[i * 3 + 1], -positions[i * 3 + 2]});
        data.normals.push_back({normals[i * 3], normals[i * 3 + 1], -normals[i * 3 + 2]});
    }
    // The mirror turns triangles around, and Unity's go the other way than ours: a picture has them clockwise.
    for (std::uint32_t i = 0; i + 2 < index_count; i += 3) data.indices.insert(data.indices.end(), {indices[i], indices[i + 2], indices[i + 1]});
    for (std::uint32_t i = 0; i < part_count; ++i) data.parts.push_back({parts[i * 2], parts[i * 2 + 1]});
    auto mesh = Mesh::create(name, std::move(data));
    Plugin& p = plugin();
    const std::lock_guard lock(p.mutex);
    if (!mesh) {
        say(p, mesh.error(), "mesh");
        return -1;
    }
    p.meshes.push_back(std::move(*mesh));
    return static_cast<int32_t>(p.meshes.size()) - 1;
}

void aether_frame(uint64_t number, const AetherView* view, const AetherInstance* instances, uint32_t instance_count, const AetherLamp* lamps, uint32_t lamp_count,
                  const AetherSurface* surfaces, uint32_t surface_count) {
    const double begun = now();
    Plugin& p = plugin();
    // A picture at rest gets better from frame to frame, as long as it is the same scene.
    std::vector<std::byte> input;
    const auto add = [&]<class T>(const T* from, std::size_t count) {
        const auto bytes = std::as_bytes(std::span(from, count));
        input.insert(input.end(), bytes.begin(), bytes.end());
    };
    add(instances, instance_count);
    add(lamps, lamp_count);
    add(surfaces, surface_count);
    add(view->sky, 3);
    if (!p.last || input != p.last_input) {
        p.last = make_scene(p, *view, {instances, instance_count}, {lamps, lamp_count}, {surfaces, surface_count}, number);
        p.last_input = std::move(input);
    }
    Frame frame{.scene = p.last, .camera = {.transform = rigid(flipped(view->local_to_world)), .fov_y = view->fov_y * kPi / 180, .near_plane = view->near_plane, .far_plane = view->far_plane, .active = true},
                .seconds = view->seconds, .cut = view->cut != 0};
    frame.camera.previous_transform = frame.camera.transform;
    const std::lock_guard lock(p.frames_mutex);
    frame.style = p.style;
    frame.handed_ms = (now() - begun) * 1000;
    p.frames[number] = std::move(frame);
}

AetherEvent aether_event(void) { return on_event; }

int32_t aether_write_times(const char* path) {
    Plugin& p = plugin();
    const std::lock_guard lock(p.mutex);
    if (!p.device) return 0;
    while (!p.running.empty()) finish_oldest(p);
    const std::lock_guard guard(p.times_mutex);
    std::FILE* file = std::fopen(path, "w");
    if (file == nullptr) return 0;
    std::fputs("number,begun,handed_ms,waited_ms,drawn_ms,joined_ms,ours_ms,before_start,before_end,unity_start,unity_end,verified,expected,f0,f1,f2,f3,f4\n", file);
    for (auto& [number, t] : p.times)
        std::fprintf(file, "%llu,%.6f,%.4f,%.4f,%.4f,%.4f,%.4f,%.6f,%.6f,%.6f,%.6f,%d,%u,%u,%u,%u,%u,%u\n", static_cast<unsigned long long>(number), t.begun, t.handed_ms, t.waited_ms, t.drawn_ms,
                     t.joined_ms, t.ours_ms, t.before_start, t.before_end, t.unity_start, t.unity_end, t.verified ? 1 : 0, t.expected, t.found[0], t.found[1], t.found[2], t.found[3], t.found[4]);
    std::fclose(file);
    p.times.clear();
    return 1;
}

}  // extern "C"
