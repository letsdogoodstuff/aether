#include "aether/render/renderer.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <format>
#include <iterator>
#include <limits>
#include <map>
#include <ranges>
#include <set>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <utility>

#include "aether/shader/package.h"
#include "atmosphere.h"
#include "aether/radiance/realtime.h"
#include "blocks.h"
#include "aether/asset_gpu/asset_gpu.h"
#include "clouds.h"
#include "falls.h"
#include "finite.h"
#include "levels.h"
#include "glass_order.h"
#include "lamp_memory.h"
#include "lens.h"
#include "local_air.h"
#include "metalfx.h"
#include "metering.h"
#include "overlay.h"
#include "posed.h"
#include "ray_scene.h"
#include "reflected.h"
#include "shadow_views.h"
#include "specks.h"
#include "unlit.h"
#include "vec.h"
#include "view.h"

namespace aether::render {
namespace {

using namespace rhi;
using Buffers = Owned<BufferHandle>;

constexpr std::uint32_t kOcclusionBlock = 3;  // pixels in each direction; occlusion.slang has it too
constexpr std::array<std::string_view, static_cast<std::size_t>(Buffer::count)> kBufferNames{
    "final", "hdr", "depth", "normal", "albedo", "roughness", "metallic", "emissive", "motion", "direct", "indirect", "shadow", "occlusion"};

constexpr std::uint32_t kGridWidth = 160, kGridHeight = 90;  // of display.slang
constexpr std::uint32_t kAirSide = 32, kAirSlices = 16;     // of air.slang
constexpr std::uint32_t kGlassAcross = 32, kGlassDown = 18, kGlassSlices = 16, kGlassKinds = 4;  // of glass_light.slang
constexpr double kWavesRepeat = 1024;  // seconds, as in water.slang
constexpr std::uint8_t kSolidKinds = 15;                     // of pipelines, see kind_of
// What tiles are told of the lamps: numbers, bits in use, bits to look for anew, boxes.
constexpr std::uint32_t kLampTile = 8, kMostMoved = 32, kToldPerBox = 6, kToldBoxes = 2 * LampMemory::kMostLamps + 2 * LampMemory::kWords;
constexpr std::uint8_t kUnlitKind = kSolidKinds + 1;         // drawn by Unlit alone
constexpr std::uint32_t kOpennessCells = 32768, kOpennessTile = 8;  // of openness.slang and openness_view.slang
constexpr std::uint32_t kFirstOpennessTurns = 16;  // when nothing is known yet
constexpr std::uint32_t kRtSkyWidth = 256, kRtSkyHeight = 128;
constexpr std::uint32_t kPanoramaGroups = 64, kSkyLayers = 8;  // rows of thread groups, and layers, of sky_tables.slang and sky.slang
constexpr float kSkyFollows = 0.0018f;  // the most that the sun may move from one picture to the next for its tables to follow in parts: 0.1 degrees
// After a change the light in the picture needs some frames to spread (GI, or the estimate of how open places are), and a
// plain average would keep that for good. So for `spreads` frames the newest counts more: as much as while something
// moves, then 6 / (n + 6) for the n-th frame that shows the same. Measured in live_test.cpp: after a lamp went off, a picture
// at rest is 0.6 % too bright instead of 17 %, and its noise is within 6 % of what it was with a plain average of 128.
struct Rest { std::uint32_t spreads, frames; };  // and after how many frames nothing is drawn any more
constexpr Rest kRestOfGi{160, 256}, kRestOfOpenness{64, 128}, kRestOfTheOthers{0, 128};
// Where fewer pixels are drawn than shown, each gets a new sample only in a `share` of the pictures.
float least_weight(std::uint32_t n, const Rest& rest, float share) { return n > rest.spreads ? 0.0f : std::min(1.0f / 8, 6.0f / (static_cast<float>(n) * share + 6)); }
// Pictures that show the same before our own accumulation takes over from MetalFX. Were it fewer, a scene that changes in
// every second picture would go back and forth between the two. What MetalFX made then counts for some samples.
constexpr std::uint32_t kRestsAfter = 8;
constexpr float kGuess = 12;  // EV100, where there is nothing to measure
constexpr float kCoarse = 6;  // stops from the exposure of a picture beyond which what it stores is clipped or coarse
constexpr std::chrono::seconds kLongestWait{5};  // of the first picture of a world, for textures
constexpr std::uint32_t kSpreads = 64;  // pictures: light in a new world is then within 0.05 stops of where it ends, measured in a dungeon with global illumination
constexpr float kMetalFxCounts = 8;
constexpr std::uint32_t kFades = 4;  // pictures over which it goes back to MetalFX, which is softer
constexpr std::uint32_t kSteady = 8;  // pictures of one size before a scaler is made for it
constexpr std::uint32_t kWakeFrames = 8;  // shorter handoff after a settled host view already has a full-resolution history
constexpr std::uint32_t kWarms = 16;  // pictures that MetalFX gathers unseen if it joins a view that is already shown
constexpr std::uint32_t kAttributeFloats = 9;

// Returns the error of a failed Result, or names its value.
#define AETHER_TRY(name, expression)                                          \
    auto name##_result = (expression);                                        \
    if (!name##_result) return fail(std::move(name##_result.error()));        \
    [[maybe_unused]] auto& name = *name##_result
#define AETHER_CHECK(expression) \
    if (auto check_result = (expression); !check_result) return fail(std::move(check_result.error()))

// A texture that knows how it was last used, across command lists.
struct Target {
    Owned<TextureHandle> texture;
    Descriptor read{}, write{};
    Format format{};
    Use use = Use::none;

    void to(CommandList& list, Use next) {
        const bool writes = static_cast<std::uint32_t>(next) >= static_cast<std::uint32_t>(Use::compute_write);
        if (use != next || writes) list.barrier(texture, use, next);
        use = next;
    }
};

double median(std::vector<double> v) {
    if (v.empty()) return 0;
    const auto mid = v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2);
    std::ranges::nth_element(v, mid);
    return *mid;
}

template <class T>
std::span<const std::byte> bytes_of(const std::vector<T>& v) {
    return std::as_bytes(std::span(v));
}

}  // namespace

std::string_view to_string(Buffer b) { return b < Buffer::count ? kBufferNames[static_cast<std::size_t>(b)] : "?"; }
std::optional<Buffer> parse_buffer(std::string_view name) {
    const auto it = std::ranges::find(kBufferNames, name);
    if (it == kBufferNames.end()) return std::nullopt;
    return static_cast<Buffer>(it - kBufferNames.begin());
}
std::string_view to_string(Mode mode) { return mode == Mode::radiance ? "radiance" : "fast"; }
std::string_view to_string(Shadows s) {
    constexpr std::array<std::string_view, 4> kNames{"auto", "off", "maps", "rays"};
    return kNames[static_cast<std::size_t>(s)];
}
std::string_view to_string(Upscaler u) { return u == Upscaler::metalfx ? "metalfx" : u == Upscaler::own ? "own" : "none"; }
std::string_view to_string(ToneCurve c) { return c == ToneCurve::linear ? "linear" : "filmic"; }

// How dark night is shown, 0 (like day) to 1: what the camera says, or else 1 where the scene has the sky of a sun. A cellar
// without a sky knows no night: exposure follows its lamps as it follows daylight.
static float night_of(const RenderScene& scene, const RenderCamera& camera) {
    return camera.night_darkness >= 0 ? std::min(camera.night_darkness, 1.0f) : scene.sky.kind == RenderSky::Kind::atmosphere ? 1.0f : 0.0f;
}

Extent drawn_size(const Settings& settings, Extent output) {
    const float scale = std::clamp(settings.resolution_scale, 0.5f, 1.0f);
    const auto part = [&](std::uint32_t side) { return std::max(1u, static_cast<std::uint32_t>(std::lround(static_cast<float>(side) * scale))); };
    return {part(output.width), part(output.height)};
}

constexpr float kToLight = 4, kToDark = 2;  // stops per second
float adapted_ev100(float ev100, float metered, float seconds) {
    constexpr float kGentle = 1.5f;  // stops from the end where it begins to slow down
    const float way = metered - ev100, speed = way > 0 ? kToLight : kToDark;
    float left = std::fabs(way), time = std::max(seconds, 0.0f);
    if (left > kGentle) {
        const float steady = std::min(time, (left - kGentle) / speed);
        left -= steady * speed;
        time -= steady;
    }
    if (time > 0) left *= std::exp(-time * speed / kGentle);
    return metered - std::copysign(left, way);
}

struct Renderer::Impl {
    Device& device;
    std::filesystem::path shaders;

    using Pipeline = Owned<PipelineHandle>;
    Pipeline brdf_table, transmittance, scattering, panorama, overhead, clear_light, integrate, reflections, aerial;
    std::array<Pipeline, kSolidKinds> geometry;  // by kind_of an instance
    std::vector<std::uint8_t> kinds;   // of the scene's instances
    std::array<bool, kUnlitKind + 1> kinds_present{};
    bool marks_present = false;  // something that only the camera sees
    // Surfaces that let light through, see glass_pass.slang. All of it is made with the first of them.
    std::vector<std::uint32_t> panes;  // which of the scene's instances they are
    Falls falls;                       // of water
    Levels levels;                     // of detail
    std::array<Pipeline, 8> glass_rays, glass_maps;  // back faces, front faces, and those of mirrored meshes; then the same for radiance mode
    std::optional<ShaderProgram> glass_program;      // glass_gather
    Pipeline gather_light, share_light, gather_openness, light_nearest, lamps_in_water, mirror, combine_lit, combine_with_glass, combine_with_specks, combine_onto, combine_onto_with_glass;
    bool reacts = false;  // targets.reactive is of this picture
    gpu::Air air_in_view;  // of the latest frame recorded, for what is drawn after it
    std::array<Target, 2> glass_grid;  // of the latest frame and the one before
    Target glass_shared;               // the latest, where new cells have asked their neighbours: what is read in radiance mode
    std::size_t glass_latest = 0;
    std::uint32_t glass_turn = 0, light_calm = 0;    // frames since a lamp was switched, moved or turned
    std::uint64_t water_seen = 0, mirror_seen = 0;   // the update of the rays' scene with which water_light and water_mirror were written last
    std::uint32_t water_latest = 0;                  // which of the two
    bool glass_known = false;                        // glass_grid[glass_latest] belongs to the picture before
    bool water_of_live = false;                      // and they are of the live view
    bool glass_of_live = false, glass_lit = false;   // and it was one of the live view, with global illumination
    gpu::float2 glass_range{};                       // of its slices, see glass_light.slang
    // Since when motion counts. The frames of a still are all of one moment, so nothing moves from one to the next, and each finds what those
    // before it left where it is itself. Only the buffer `motion` says how far things have come since the last extraction.
    enum class Since { nothing, extraction, last_picture };
    Since moved_since = Since::nothing;  // what instance_buffer holds as previous transforms
    bool at_rest = false;                // and they are the present ones

    // Textures of imported models. Made with the first of them.
    std::unique_ptr<asset_gpu::AssetGpu> assets;
    std::vector<std::uint64_t> host_pictures;  // last painted view's handles, including uploads still in progress
    using Bound = std::map<std::pair<std::uint64_t, std::uint32_t>, asset_gpu::Texture>;  // as RayScene::Textures
    Bound bound;                      // those that are on the GPU, of the materials in the scene
    bool rays_know_textures = true;
    bool look_changed = false;        // `bound` did, since the last live picture
    std::shared_ptr<const RenderScene> described;  // whose materials material_buffer holds, with `bound`; null: none

    std::optional<RayScene> rays;  // for ray-traced shadows and global illumination
    ShaderProgram direct_program, thrown_program;
    std::optional<radiance::RealtimeGi> gi;  // after `rays`, which it refers to. Only in radiance mode
    std::uint32_t gi_width = 0, gi_height = 0;
    bool compact_gi = false;
    Descriptor gi_result{};
    Reflected reflected;  // refers to `rays` and `gi`: goes when they do
    Pipeline painted, present_light;
    Pipeline bounced, bounced_and_reflected, rt_sky;
    Target rt_sky_target;
    std::optional<std::uint64_t> rt_sky_ready;  // the sky_version that rays see
    std::uint64_t rt_sky_steps = 0;             // and the sky_steps
    Pipeline wander_solid, wander_alpha, settle, spread;  // see openness.slang
    ShaderProgram openness_program;
    Buffers openness_cells;
    bool openness_unknown = true;      // nothing in the cells is worth keeping
    std::optional<std::uint64_t> lit_world;  // whose light the caches hold, see RenderScene::world
    // Of the live view's world. What it asks for later does not count: then eyes adapt at their usual speed.
    struct Beginning {
        bool whole = true;                 // all that it named when it was new has been in a picture
        bool known = true;                 // `textures` names all of them
        std::set<std::uint64_t> textures;  // models of that, whose textures the pictures need
        std::uint32_t spreads = 0;         // pictures until light has spread
    } beginning;
    std::string missing;               // see LiveResult::missing
    std::uint32_t openness_turn = 0;   // of the last call
    bool occlusion_known = false;      // targets.occlusion[occlusion_latest] belongs to the picture before
    bool occlusion_of_live = false;
    float occlusion_radius = 0;        // with which it was made
    std::size_t occlusion_latest = 0;
    struct OcclusionSteps { Pipeline pick, search, smooth, gather; };
    std::array<OcclusionSteps, 2> occlusion_steps;  // [1]: for a scene with something that only the camera sees, made with the first of those
    std::uint32_t occlusion_turn = 0;
    std::uint32_t openness_calm = 0;   // frames since something moved
    Pipeline shadow_map, cut_shadow_map, direct_solid, direct_alpha, direct_maps, thrown_solid, thrown_alpha, thrown_maps,  // thrown_: where lamps throw pictures
        look_solid, look_alpha, remembered_solid, remembered_alpha, look_thrown_solid, look_thrown_alpha, remembered_thrown_solid, remembered_thrown_alpha,
        exact, ambient, combine, behind_backdrops, measure, measure_beside_unlit, tone_map, tone_map_with_unlit, inspect, temporal, upscale, present;
    std::optional<Lens> lens;
    std::optional<Clouds> clouds;  // made with the first sky that has some, or haze near the ground: they draw the whole sky
    std::optional<Specks> specks;
    std::optional<OverlayPass> overlay;
    std::optional<LocalAir> local_air;
    std::optional<Unlit> unlit;
    Owned<SamplerHandle> clamped, compare;
    Descriptor clamped_descriptor{}, compare_descriptor{};

    // ---- lives as long as the renderer
    Target brdf_target, transmittance_target, scattering_target, panorama_target, whole_target, map_target, air_target;
    Buffers sky_state;
    std::optional<float> tables_ready;  // for this much haze
    std::optional<gpu::Sky> sky_ready;  // the sky of the last picture. Its tables are those above, unless sky_way is not at its end
    std::uint64_t sky_version = 0;      // counts changes of those tables, or of the sun that they are read with
    std::uint64_t sky_steps = 0;        // and small ones too: clouds that drift in a sky that stays the same
    Clouds::Place sky_place{};          // of the eye among the clouds that the tables show
    Pipeline blend_panorama, blend_map, blend_state;
    // The way of the tables behind a moving sun, or behind drifting clouds. A set is made over some pictures, while those that every
    // pass reads go from the set before last to the last one. So they are two such times late, and never jump. When the sun has
    // come to rest they arrive at exactly what would have been made at once.
    struct SkySet { Target panorama, whole, map; Buffers state; gpu::Sky sky; Clouds::Place place{}; };  // whole: with its clouds, if it has any
    struct SkyWay {
        SkySet from, to, next;
        std::uint32_t part = 0;
        bool makes = false, goes = false;  // `next` is being made; the tables go from `from` to `to`
        bool ended() const { return !makes && !goes; }
        bool is_all(const gpu::Sky& sky) const { return ended() || (same(from.sky, sky) && (!goes || same(to.sky, sky)) && (!makes || same(next.sky, sky))); }
    } sky_way;
    struct SkyTables { Target *panorama, *whole, *map; BufferHandle state; };
    SkyTables shown_sky() { return {&panorama_target, &whole_target, &map_target, sky_state}; }
    static SkyTables tables_of(SkySet& s) { return {&s.panorama, &s.whole, &s.map, s.state}; }
    // How the work of a set is divided into parts, which cost about the same: the panorama, the clouds in it, its scale and harmonics,
    // and the reflections by roughness.
    struct SkyParts {
        std::uint32_t panorama, clouds, harmonics, reflections;
        std::uint32_t all() const { return panorama + clouds + harmonics + reflections; }
    };
    static constexpr SkyParts kClearParts{2, 0, 2, 2}, kCloudyParts{8, 16, 8, 32};
    static constexpr std::uint32_t kHurry = 8;      // parts per picture of a cloudy sky whose sun moves. If only clouds drift: one
    static constexpr std::uint32_t kMixesEvery = 4;  // parts, if only clouds drift
    static constexpr double kDrift = 0.02;          // km that clouds may be off in what lights the scene
    static bool same(const gpu::Sky& a, const gpu::Sky& b) { return std::memcmp(&a, &b, sizeof(a)) == 0; }

    // ---- geometry: all meshes in shared buffers
    struct Placed {
        std::shared_ptr<const Mesh> mesh;
        std::uint32_t first_index = 0, base_vertex = 0, color = 0, color_words = 0;
        std::size_t vertices_sent = 0, indices_sent = 0;  // of one that is shown, all of them
        bool complete() const { return vertices_sent == mesh->data().positions.size() && indices_sent == mesh->data().indices.size(); }
    };
    // Of meshes that are not shown yet, per picture: what a CPU copies in one or two milliseconds.
    static constexpr std::size_t kAheadBytesPerPicture = 8u << 20;
    std::vector<std::shared_ptr<const Mesh>> ahead;  // of the live picture: what is to be got ready
    // Room that the shared geometry is made with at least, so that a jump of the camera does not have to grow it: every mesh of
    // the live scene in full and each of its levels, which is all that they can fill, each of them being held once, and up to
    // kReservedBytes. Nothing for a scene without levels. This store lies beside the budget of the models and textures
    // (asset_gpu), not within it.
    static constexpr std::uint64_t kReservedBytes = 192u << 20;
    std::uint64_t reserved_vertices = 0, reserved_indices = 0, reserved_for = 0;
    bool reserve_refused = false;  // the device could not make it; not asked again until everything is made anew
    LevelRoom level_room;
    void reserve_geometry(const RenderScene& s, float error_pixels) {
        std::uint64_t key = error_pixels > 0 ? 1 : 2;
        for (const auto& mesh : s.meshes) key = key * 0x100000001b3u ^ mesh->id();
        if (key == reserved_for || reserve_refused) return;
        reserved_for = key;
        std::uint64_t vertices = 0, numbers = 0;
        const bool levelled = error_pixels > 0 && std::ranges::any_of(s.meshes, [](const auto& m) { return !m->data().levels.empty() && m->data().skin.empty(); });
        const std::array<std::uint64_t, 2> room = levelled ? level_room.of(s) : std::array<std::uint64_t, 2>{};
        if (!levelled) level_room = {};
        vertices = room[0], numbers = room[1];
        const std::uint64_t bytes = vertices * (12 + kAttributeFloats * 4) + numbers * 4;
        const double part = bytes > kReservedBytes ? static_cast<double>(kReservedBytes) / static_cast<double>(bytes) : 1.0;
        reserved_vertices = static_cast<std::uint64_t>(static_cast<double>(vertices) * part);
        reserved_indices = static_cast<std::uint64_t>(static_cast<double>(numbers) * part);
    }
    bool arriving = false;                           // something of it is not yet shown as asked for
    std::unordered_map<std::uint64_t, Placed> meshes;
    Buffers positions, attributes, indices, colors;
    std::vector<std::uint32_t> color_words;  // what `colors` holds; its first word is not used
    std::uint64_t color_capacity = 0;
    std::uint64_t vertex_capacity = 0, vertices_used = 0, index_capacity = 0, indices_used = 0;
    std::optional<Posed> posed;  // the same for figures

    // ---- the current scene
    std::shared_ptr<const RenderScene> scene;
    bool raster_scene = true;  // part of the scene cache key: instances and materials were made for raster draws
    Buffers instance_buffer, material_buffer, light_buffer;
    Buffers ground_buffer;           // the layers of ground of the materials
    rhi::Owned<rhi::TextureHandle> ground_noise;  // made with the first picture that shows ground
    rhi::Owned<rhi::SamplerHandle> ground_sampler;
    // What the tiles of the picture know about the lamps (direct_rays.slang): written by turns, what each asks for, and what they are told.
    LampMemory lamp_memory;
    std::uint32_t remember_lamps_from = 0;
    std::array<Buffers, 2> lamps_seen;
    Buffers lamps_wanted, lamps_told;
    Target lamps_shown;  // depth and normal of the picture before
    gpu::float2 lamp_jitter{};
    gpu::uint2 lamp_size{};
    std::uint32_t lamp_words = 0, lamp_turn = 0;
    bool lamps_unknown = true, lamps_renumbered = true;
    bool lamps_of_live = false;
    std::uint32_t light_count = 0;
    bool plain_lights = false;  // every source in light_buffer is analytic, with no projector
    LocalShadows shadows;
    Target sun_maps, local_maps;
    std::uint32_t sun_layers = 0, local_layers = 0, local_size = 0;
    Buffers view_buffer;
    bool local_ready = false;
    std::vector<ShadowView> sun_ready;  // views the sun maps hold

    // ---- the current image size
    struct Targets {
        std::uint32_t width = 0, height = 0;  // drawn
        Extent shown;                         // the output: only of `display`, the lens, and what gathers earlier pictures
        bool gathers = false;                 // sum holds the average of many frames in 32 bits, else one frame in 16
        Target depth, normal, albedo, surface, emissive, motion, direct, indirect, openness, sum, display, grid;
        Target layer, nearest, matt;         // of what lets light through, if any was in view
        Target reactive;                     // 1 where earlier pictures do not count
        std::array<Target, 2> water_lit, water_light, water_mirror;  // what water remembers: of the latest frame and the one before
        bool water = false;                  // those are as large as the picture. Until there is water in view they have one texel
        Target distances, raw_found, found;  // for occlusion, one texel for a block of pixels
        std::array<Target, 2> occlusion;    // of the latest frame and the one before
        std::map<Buffer, Target> inspected;
    } targets;

    explicit Impl(Device& d) : device(d), metalfx(d) {}
    MetalFx metalfx;

    // ---- creation

    Result<ShaderProgram> load(std::string_view name) { return shader::load_package(shaders / (std::string(name) + ".shader")); }

    Result<Target> make_target(std::string label, Format format, std::uint32_t width, std::uint32_t height, TextureUsage usage,
                               std::uint32_t layers = 1, MemoryCategory category = MemoryCategory::render_target) {
        Target t;
        AETHER_TRY(texture, device.create_texture({.kind = layers > 1 ? TextureKind::d2_array : TextureKind::d2, .format = format, .width = width,
                                                   .height = height, .depth_or_layers = layers, .usage = usage, .category = category, .label = std::move(label)}));
        t.format = format;
        if (has(usage, TextureUsage::sampled)) {
            AETHER_TRY(read, device.texture_descriptor(texture));
            t.read = read;
        }
        if (has(usage, TextureUsage::storage)) {
            AETHER_TRY(write, device.storage_descriptor(texture));
            t.write = write;
        }
        t.texture = std::move(texture);
        return t;
    }

    Result<Buffers> make_buffer(std::string label, std::span<const std::byte> data) {
        // At least one element, since an empty buffer cannot be bound.
        AETHER_TRY(buffer, device.create_buffer({.size = std::max<std::uint64_t>(data.size(), 256), .memory = MemoryType::upload,
                                                 .category = MemoryCategory::geometry, .label = std::move(label)}));
        AETHER_TRY(mapped, device.map(buffer));
        if (!data.empty()) std::memcpy(mapped.data(), data.data(), data.size());
        return std::move(buffer);
    }

    Result<Descriptor> describe(BufferHandle buffer) { return device.buffer_descriptor(buffer); }

    Result<void> compute_pipeline(Pipeline& out, const ShaderProgram& program, std::string entry) {
        AETHER_TRY(pipeline, device.create_compute_pipeline(program, {.entry = entry, .label = entry}));
        out = std::move(pipeline);
        return {};
    }

    Result<void> create() {
        AETHER_TRY(sampler, device.create_sampler({.mip = Filter::nearest, .address = AddressMode::clamp, .label = "clamped"}));
        clamped = std::move(sampler);
        AETHER_TRY(sampler_descriptor, device.sampler_descriptor(clamped));
        clamped_descriptor = sampler_descriptor;
        AETHER_TRY(compare_sampler, device.create_sampler({.mip = Filter::nearest, .address = AddressMode::clamp, .compare = CompareOp::greater_equal, .label = "shadow"}));
        compare = std::move(compare_sampler);
        AETHER_TRY(compare_sampler_descriptor, device.sampler_descriptor(compare));
        compare_descriptor = compare_sampler_descriptor;

        AETHER_TRY(brdf, load("brdf_table"));
        AETHER_CHECK(blocks::check<blocks::BrdfTable>(brdf));
        AETHER_CHECK(compute_pipeline(brdf_table, brdf, "brdf_table"));

        AETHER_TRY(tables, load("sky_tables"));
        AETHER_CHECK(blocks::check<blocks::SkyTables>(tables));
        AETHER_CHECK(compute_pipeline(transmittance, tables, "transmittance"));
        AETHER_CHECK(compute_pipeline(scattering, tables, "scattering"));
        AETHER_CHECK(compute_pipeline(panorama, tables, "panorama"));

        AETHER_TRY(light, load("sky_light"));
        AETHER_CHECK(blocks::check<blocks::SkyLight>(light));
        AETHER_CHECK(compute_pipeline(overhead, light, "overhead"));
        AETHER_CHECK(compute_pipeline(clear_light, light, "clear_light"));
        AETHER_CHECK(compute_pipeline(integrate, light, "integrate"));
        AETHER_CHECK(compute_pipeline(reflections, light, "reflections"));

        AETHER_TRY(between, load("sky_blend"));
        AETHER_CHECK(blocks::check<blocks::SkyBlend>(between));
        AETHER_CHECK(compute_pipeline(blend_panorama, between, "blend_panorama"));
        AETHER_CHECK(compute_pipeline(blend_map, between, "blend_map"));
        AETHER_CHECK(compute_pipeline(blend_state, between, "blend_state"));

        AETHER_TRY(way_through, load("aerial"));
        AETHER_CHECK(blocks::check<blocks::Aerial>(way_through));
        AETHER_CHECK(compute_pipeline(aerial, way_through, "aerial"));

        AETHER_TRY(surfaces, load("gbuffer"));
        AETHER_CHECK(blocks::check<blocks::GBuffer>(surfaces));
        for (std::size_t kind = 0; kind < geometry.size(); ++kind) {
            const bool layered = kind >= 12, holes = !layered && kind % 6 >= 3, tinted = !layered && kind >= 6;
            AETHER_TRY(pipeline, device.create_graphics_pipeline(surfaces, {
                .vertex = layered ? "transform_layered" : tinted ? "transform_tinted" : "transform",
                .fragment = layered ? "opaque_layered" : tinted ? (holes ? "cut_tinted" : "opaque_tinted") : (holes ? "cut" : "opaque"),
                .colors = {{Format::rg32_uint}, {Format::rgba8_srgb}, {Format::rgba8_unorm}, {Format::rgba16_float}, {Format::rg16_float}},
                .depth = Format::d32_float, .cull = kind % 3 == 0 ? CullMode::none : CullMode::back, .front_counter_clockwise = kind % 3 != 2,
                .label = holes ? "geometry with holes" : "opaque geometry"}));
            geometry[kind] = std::move(pipeline);
        }

        AETHER_TRY(bends, Posed::create(device, shaders));
        posed.emplace(std::move(bends));
        AETHER_TRY(casters, load("shadow_map"));
        AETHER_CHECK(blocks::check<blocks::ShadowMap>(casters));
        AETHER_TRY(cast, device.create_graphics_pipeline(casters, {.vertex = "cast_shadow", .depth = Format::d32_float, .cull = CullMode::none, .label = "shadow map"}));
        shadow_map = std::move(cast);
        AETHER_TRY(cut, device.create_graphics_pipeline(casters, {.vertex = "cast_cut_shadow", .fragment = "cut", .depth = Format::d32_float, .cull = CullMode::none, .label = "shadow map with holes"}));
        cut_shadow_map = std::move(cut);
        AETHER_TRY(maps, load("direct_maps_plain"));
        AETHER_CHECK(blocks::check<blocks::DirectMaps>(maps));
        AETHER_CHECK(compute_pipeline(direct_maps, maps, "direct_maps"));
        AETHER_TRY(patterned_maps, load("direct_maps"));
        AETHER_CHECK(blocks::check<blocks::DirectMaps>(patterned_maps));
        AETHER_CHECK(compute_pipeline(thrown_maps, patterned_maps, "direct_maps"));
        if (device.has(Capability::ray_query)) {
            AETHER_TRY(traced, load("direct_rays_plain"));
            AETHER_CHECK(blocks::check<blocks::DirectRays>(traced));
            AETHER_CHECK(compute_pipeline(direct_solid, traced, "direct_solid"));
            AETHER_CHECK(compute_pipeline(look_solid, traced, "look_solid"));
            AETHER_CHECK(compute_pipeline(remembered_solid, traced, "remembered_solid"));
            direct_program = std::move(traced);
            AETHER_TRY(patterned_rays, load("direct_rays"));
            AETHER_CHECK(blocks::check<blocks::DirectRays>(patterned_rays));
            AETHER_CHECK(compute_pipeline(thrown_solid, patterned_rays, "direct_solid"));
            AETHER_CHECK(compute_pipeline(look_thrown_solid, patterned_rays, "look_solid"));
            AETHER_CHECK(compute_pipeline(remembered_thrown_solid, patterned_rays, "remembered_solid"));
            thrown_program = std::move(patterned_rays);
            AETHER_TRY(open, load("openness"));
            AETHER_CHECK(blocks::check<blocks::Openness>(open));
            AETHER_CHECK(compute_pipeline(wander_solid, open, "wander_solid"));
            AETHER_CHECK(compute_pipeline(settle, open, "settle"));
            AETHER_CHECK(compute_pipeline(spread, open, "spread"));
            openness_program = std::move(open);
        }

        AETHER_TRY(ao, load("occlusion"));
        AETHER_CHECK(blocks::check<blocks::Occlusion>(ao));
        AETHER_CHECK(compute_pipeline(exact, ao, "exact"));
        AETHER_CHECK(need_occlusion(false));

        AETHER_TRY(sky_program, load("ambient"));
        AETHER_CHECK(blocks::check<blocks::Ambient>(sky_program));
        AETHER_CHECK(compute_pipeline(ambient, sky_program, "ambient"));

        AETHER_TRY(resolve, load("resolve"));
        AETHER_CHECK(blocks::check<blocks::Combine>(resolve, "combine_params"));
        AETHER_CHECK(compute_pipeline(combine, resolve, "combine"));
        AETHER_CHECK(compute_pipeline(combine_with_glass, resolve, "combine_with_glass"));
        AETHER_CHECK(compute_pipeline(combine_with_specks, resolve, "combine_with_specks"));
        for (const auto& [pipeline, fragment] : {std::pair{&combine_onto, "drawn"}, std::pair{&combine_onto_with_glass, "drawn_with_glass"}}) {
            AETHER_TRY(made, device.create_graphics_pipeline(resolve, {.vertex = "cover", .fragment = fragment, .colors = {{Format::rgba16_float}, {Format::r8_unorm}}, .cull = CullMode::none, .label = "combine"}));
            *pipeline = std::move(made);
        }

        AETHER_TRY(display, load("display"));
        AETHER_CHECK(blocks::check<blocks::Display>(display));
        AETHER_CHECK(compute_pipeline(measure, display, "measure"));
        AETHER_CHECK(compute_pipeline(tone_map, display, "tone_map"));

        AETHER_TRY(optics, Lens::create(device, shaders));
        lens.emplace(std::move(optics));
        specks.emplace(device, shaders);
        overlay.emplace(device, shaders);
        local_air.emplace(device, shaders);
        unlit.emplace(device, shaders);

        AETHER_TRY(inspector, load("inspect"));
        AETHER_CHECK(blocks::check<blocks::Inspect>(inspector));
        AETHER_CHECK(compute_pipeline(inspect, inspector, "inspect"));

        AETHER_TRY(over_time, load("temporal"));
        AETHER_CHECK(blocks::check<blocks::Temporal>(over_time));
        AETHER_CHECK(compute_pipeline(temporal, over_time, "temporal"));

        AETHER_TRY(larger, load("upscale"));
        AETHER_CHECK(blocks::check<blocks::Upscale>(larger));
        AETHER_CHECK(compute_pipeline(upscale, larger, "upscale"));

        AETHER_TRY(window, load("present"));
        AETHER_CHECK(blocks::check<blocks::Present>(window));
        AETHER_TRY(cover, device.create_graphics_pipeline(window, {.vertex = "cover", .fragment = "copy", .colors = {{Format::bgra8_unorm}}, .cull = CullMode::none, .label = "window"}));
        present = std::move(cover);
        AETHER_TRY(cover_light, device.create_graphics_pipeline(window, {.vertex = "cover", .fragment = "copy", .colors = {{Format::rgba16_float}}, .cull = CullMode::none, .label = "light for a host"}));
        present_light = std::move(cover_light);
        AETHER_TRY(given, load("painted"));
        AETHER_CHECK(blocks::check<blocks::Painted>(given));
        AETHER_TRY(takes, device.create_graphics_pipeline(given, {.vertex = "cover", .fragment = "painted",
            .colors = {{Format::rg32_uint}, {Format::rgba8_srgb}, {Format::rgba8_unorm}, {Format::rgba16_float}, {Format::rg16_float}},
            .depth = Format::d32_float, .depth_compare = rhi::CompareOp::greater_equal, .cull = CullMode::none, .label = "surfaces of a host"}));
        painted = std::move(takes);

        const auto table = [&](Target& out, std::string label, Format format, std::uint32_t w, std::uint32_t h, std::uint32_t layers = 1) -> Result<void> {
            AETHER_TRY(t, make_target(std::move(label), format, w, h, TextureUsage::sampled | TextureUsage::storage, layers, MemoryCategory::texture));
            out = std::move(t);
            return {};
        };
        AETHER_CHECK(table(brdf_target, "reflection albedo", Format::rg16_float, 64, 64));
        AETHER_CHECK(table(transmittance_target, "transmittance", Format::rgba16_float, 256, 64));
        AETHER_CHECK(table(scattering_target, "multiple scattering", Format::rgba16_float, 64, 32));
        AETHER_CHECK(table(panorama_target, "sky panorama", Format::rgba16_float, 256, 512));
        AETHER_CHECK(table(map_target, "sky reflections", Format::rgba16_float, 128, 64, 8));
        AETHER_CHECK(table(air_target, "light in the air", Format::rgba16_float, kAirSide, kAirSide, kAirSlices + 1));
        AETHER_TRY(state, device.create_buffer({.size = 512, .label = "sky state"}));
        sky_state = std::move(state);
        return {};
    }

    // ---- passes

    template <class Block>
    void dispatch(CommandList& list, const Pipeline& pipeline, const Block& block, std::uint32_t width, std::uint32_t height, std::uint32_t depth = 1) {
        list.bind_pipeline(pipeline);
        list.bind_block(0, block);
        list.dispatch(width, height, depth);
    }

    Result<void> prepare_tables(CommandList& list, float haze) {
        if (tables_ready == haze) return {};
        const auto pass = list.pass("tables");
        if (!tables_ready) {
            brdf_target.to(list, Use::compute_write);
            dispatch(list, brdf_table, blocks::BrdfTable{.target = brdf_target.write}, 8, 8);
            brdf_target.to(list, Use::compute_read);
        }
        blocks::SkyTables b{.haze = {haze, 0, 0, 0}, .clamped = clamped_descriptor};
        transmittance_target.to(list, Use::compute_write);
        b.target = transmittance_target.write;
        // The tables that a step does not read are bound all the same.
        b.transmittance = transmittance_target.read;
        b.scattering = scattering_target.read;
        dispatch(list, transmittance, b, 32, 8);
        transmittance_target.to(list, Use::compute_read);
        scattering_target.to(list, Use::compute_write);
        b.target = scattering_target.write;
        dispatch(list, scattering, b, 8, 4);
        scattering_target.to(list, Use::compute_read);
        // The sky under a sun overhead, to which authored skies refer.
        draw_panorama(list, panorama_target, {0, 1, 0, 1}, haze);
        AETHER_TRY(state, describe(sky_state));
        list.barrier(Use::compute_read, Use::compute_write);
        dispatch(list, overhead, blocks::SkyLight{.panorama = panorama_target.read, .clamped = clamped_descriptor, .state = state, .map = map_target.write}, 1, 1);
        list.barrier(Use::compute_write, Use::compute_read);
        tables_ready = haze;
        drop_sky();  // it was made with other tables, and the panorama shows another sun
        return {};
    }

    // `sun`: direction towards it; w: factor on what is stored.
    void draw_panorama(CommandList& list, Target& onto, const gpu::float4& sun, float haze, std::uint32_t from = 0, std::uint32_t to = kPanoramaGroups) {
        onto.to(list, Use::compute_write);
        dispatch(list, panorama, blocks::SkyTables{.sun = sun, .haze = {haze, 0, 0, 0}, .transmittance = transmittance_target.read, .scattering = scattering_target.read,
                                                   .clamped = clamped_descriptor, .target = onto.write, .first_row = from * 8}, 32, to - from);
        onto.to(list, Use::compute_read);
    }

    gpu::Sky make_sky(const RenderScene& s, const Settings& settings) const {
        gpu::Sky out;
        const RenderLight* sun = s.sun();
        const Vec3 to_sun = sun != nullptr ? sun->direction * -1 : Vec3{0, 1, 0};
        const bool computed = s.sky.kind == RenderSky::Kind::atmosphere;
        out.sun = four(to_sun, 2);
        if (s.sky.kind == RenderSky::Kind::none) return out;
        if (s.sky.kind == RenderSky::Kind::picture) {
            // As the picture of a whole computed sky, which has a haze that is too thin to see. All that lies behind it is left out.
            if (!s.sky.picture || s.sky.picture->texels.size() != std::size_t{4} * SkyPicture::kWidth * SkyPicture::kHeight) return out;
            out.kind = 2;
            out.light = {1, 1, 1, 0};
            out.scale = four(s.sky.color * s.sky.nits);
            out.stored = 1;
            out.low = {1e-20f, 1, s.sky.diffuse, static_cast<float>(s.sky.picture->number)};
            return out;
        }
        if (sun != nullptr) {
            const float radius = std::max(sun->radius, 1e-4f);
            out.sun[3] = sun->radius > 0 ? std::cos(radius) : 2;
            const float solid_angle = 2 * 3.14159265f * (1 - std::cos(std::max(radius, 1e-3f)));
            out.disk = four((computed ? s.sky.disk : sun->color * sun->intensity) * (1 / solid_angle), computed ? atmosphere::horizon() : -2);
        }
        if (!computed) {
            out.kind = 1;
            out.scale = four(s.sky.color * s.sky.nits);
            return out;
        }
        out.kind = 2;
        out.light = four(s.sky.above_air);
        out.scale = four(s.sky.color);
        out.stored = atmosphere::stored_scale(to_sun.y);
        out.haze = s.sky.haze;
        out.cover = s.sky.clouds;
        out.low = {s.fog ? 0 : atmosphere::kLowHaze * std::max(settings.aerial_perspective, 0.0f), atmosphere::kLowHazeHeight, s.sky.diffuse, 0};
        return out;
    }

    // `without`: RenderRequest::without_air.
    gpu::Air make_air(const RenderScene& s, const Settings& settings, bool without = false) const {
        gpu::Air out;
        if (without) {
            // The sky's haze begins behind all surfaces, 50 km away. The sky stands at 300 km (kBeyond in air.slang), where it is complete.
            const float share = s.fog || s.sky.kind != RenderSky::Kind::atmosphere ? 0 : std::max(settings.aerial_perspective, 0.0f);
            if (share > 0) out.fog = {atmosphere::kLowHaze * share, atmosphere::kLowHazeHeight, 0, -50}, out.fog_color = {1, 1, 1, 0};
            return out;
        }
        out.fog_color[3] = s.sky.kind == RenderSky::Kind::atmosphere ? std::max(settings.aerial_perspective, 0.0f) : 0;
        out.sun[3] = s.sky.haze;
        if (!s.fog) {
            if (out.fog_color[3] > 0) out.fog = {atmosphere::kLowHaze * out.fog_color[3], atmosphere::kLowHazeHeight, 0, -atmosphere::kLowHazeStart}, out.fog_color = four({1, 1, 1}, out.fog_color[3]);
            return out;
        }
        out.fog = {s.fog->extinction, s.fog->falloff, -s.fog->base, s.fog->start};
        out.fog_color = four(s.fog->color, out.fog_color[3]);
        if (const RenderLight* sun = s.sun()) out.sun = four(sun->color * sun->intensity, s.sky.haze);
        return out;
    }

    // The next picture makes all of the sky at once.
    void drop_sky() {
        sky_ready.reset();
        sky_way.makes = sky_way.goes = false;
    }
    // Whether `b` may follow `a` in small steps. All else, such as another time of day, is shown at once.
    static bool follows(const gpu::Sky& a, const gpu::Sky& b) {
        if (a.kind != 2 || b.kind != 2 || a.haze != b.haze || a.cover != b.cover || a.low != b.low) return false;  // other air is other tables
        for (std::size_t i = 0; i < 3; ++i) {
            const auto near = [](float x, float y) { return std::fabs(x - y) <= 0.02f * std::max(x, y); };
            if (!near(a.light[i], b.light[i]) || !near(a.scale[i], b.scale[i])) return false;
        }
        return length(Vec3{a.sun[0] - b.sun[0], a.sun[1] - b.sun[1], a.sun[2] - b.sun[2]}) <= kSkyFollows;
    }
    // Whether something lies before the clear sky, so that there is a picture of the whole.
    static bool composed(const gpu::Sky& sky) { return sky.cover > 0 || sky.low[0] > 0; }
    // `follow`: this is the next picture of a live view. eye: where it is among the clouds. To whole metres, so that views from almost
    // the same place share their tables, and a capture does not depend on which of them was first.
    std::shared_ptr<const SkyPicture> sky_picture;  // of the scene that is being drawn
    Result<void> prepare_sky(CommandList& list, const gpu::Sky& sky, Clouds::Place eye, bool follow) {
        const Clouds::Place place{std::floor(eye[0] * 1000) / 1000, std::floor(eye[1] * 1000) / 1000};
        const bool known = sky_ready && same(*sky_ready, sky), drifted = sky.cover > 0 && far(place, sky_place, follow ? kDrift : 0);
        if (known && sky_way.ended() && !drifted) return {};
        const auto pass = list.pass("sky");
        const bool drifts = known && follow && sky_way.is_all(sky);  // and nothing else
        if (!drifts) ++sky_version;
        if (follow && sky_ready && follows(*sky_ready, sky)) {
            AETHER_CHECK(follow_sky(list, sky, place, drifts));
            sky_ready = sky;
            return {};
        }
        if (sky_picture && sky.low[3] > 0) {
            static_assert(SkyPicture::kWidth == Clouds::kSkyWidth && SkyPicture::kHeight == Clouds::kSkyHeight);
            sky_way.makes = sky_way.goes = false;
            AETHER_CHECK(need_whole(whole_target));
            whole_target.to(list, Use::copy_write);
            list.upload_texture(whole_target.texture, 0, 0, std::as_bytes(std::span(sky_picture->texels)));
            whole_target.to(list, Use::compute_read);
            if (panorama_target.use == Use::none) panorama_target.to(list, Use::compute_write), panorama_target.to(list, Use::compute_read);  // bound, though not read
            AETHER_CHECK(make_tables(list, shown_sky(), sky, place, kCloudyParts, kCloudyParts.panorama + kCloudyParts.clouds, kCloudyParts.all()));
            sky_ready = sky;
            sky_place = place;
            ++sky_steps;
            return {};
        }
        const bool new_sun = !sky_ready || !sky_way.ended() || sky_ready->sun != sky.sun;
        sky_way.makes = sky_way.goes = false;
        const bool draws = panorama_target.use == Use::none || (sky.kind == 2 && new_sun);
        if (composed(sky)) AETHER_CHECK(need_whole(whole_target));
        const SkyParts& parts = composed(sky) ? kCloudyParts : kClearParts;
        AETHER_CHECK(make_tables(list, shown_sky(), sky, place, parts, draws ? 0 : parts.panorama, parts.all()));
        sky_ready = sky;
        sky_place = place;
        ++sky_steps;
        return {};
    }
    static bool far(Clouds::Place a, Clouds::Place b, double than) { return std::hypot(a[0] - b[0], a[1] - b[1]) > than; }
    Result<void> need_whole(Target& t) {
        if (t.texture) return {};
        AETHER_TRY(made, make_target("sky with clouds", Format::rgba16_float, Clouds::kSkyWidth, Clouds::kSkyHeight, TextureUsage::sampled | TextureUsage::storage, 1, MemoryCategory::texture));
        t = std::move(made);
        return {};
    }
    // Makes these parts of a sky's tables, one step after the other.
    Result<void> make_tables(CommandList& list, const SkyTables& onto, const gpu::Sky& sky, Clouds::Place place, const SkyParts& parts, std::uint32_t first, std::uint32_t end) {
        AETHER_TRY(state, describe(onto.state));
        blocks::SkyLight b{.sky = sky, .panorama = onto.panorama->read, .clamped = clamped_descriptor, .state = state, .map = onto.map->write};
        std::uint32_t begins = 0;
        // Gives `make` what falls to these parts of a step that has `whole` pieces.
        const auto step = [&](std::uint32_t count, std::uint32_t whole, const auto& make) {
            const std::uint32_t from = std::max(first, begins), to = std::min(end, begins + count);
            if (from < to) make(whole * (from - begins) / count, whole * (to - begins) / count);
            begins += count;
        };
        const auto onto_state = [&](const Pipeline& pipeline) {
            list.barrier(Use::compute_read, Use::compute_write);
            dispatch(list, pipeline, b, 1, 1);
            list.barrier(Use::compute_write, Use::compute_read);
        };
        step(parts.panorama, kPanoramaGroups, [&](std::uint32_t from, std::uint32_t to) {
            draw_panorama(list, *onto.panorama, {sky.sun[0], sky.sun[1], sky.sun[2], sky.stored}, sky.haze, from, to);
        });
        step(parts.clouds, Clouds::kSkyHeight / 8, [&](std::uint32_t from, std::uint32_t to) {
            if (from == 0) onto_state(clear_light);
            onto.whole->to(list, Use::compute_write);
            clouds->draw_sky(list, {.sky = sky, .state = state, .panorama = onto.panorama->read, .transmittance = transmittance_target.read}, place, onto.whole->write, from, to);
            onto.whole->to(list, Use::compute_read);
        });
        if (parts.clouds > 0) b.panorama = onto.whole->read;
        step(parts.harmonics, b.end_row, [&](std::uint32_t from, std::uint32_t to) {
            b.first_row = from;
            b.end_row = to;
            onto_state(integrate);
        });
        constexpr std::uint32_t kGroups = 8;  // of rows, in a layer
        step(parts.reflections, kSkyLayers * kGroups, [&](std::uint32_t from, std::uint32_t to) {
            onto.map->to(list, Use::compute_write);
            while (from < to) {
                const std::uint32_t layers = from % kGroups == 0 ? (to - from) / kGroups : 0, rows = layers > 0 ? kGroups : std::min(to - from, kGroups - from % kGroups);
                b.first_layer = from / kGroups;
                b.first_row = from % kGroups * 8;
                dispatch(list, reflections, b, 16, rows, std::max(layers, 1u));
                from += std::max(layers, 1u) * rows;
            }
            onto.map->to(list, Use::compute_read);
        });
        return {};
    }
    // Makes part of a set of tables, and takes those that are shown a step further. drifts: only the clouds, so there is no hurry.
    Result<void> follow_sky(CommandList& list, const gpu::Sky& sky, Clouds::Place place, bool drifts) {
        SkyWay& way = sky_way;
        const bool cloudy = composed(sky);
        const SkyParts& parts = cloudy ? kCloudyParts : kClearParts;
        const TextureUsage usage = TextureUsage::sampled | TextureUsage::storage;
        for (SkySet* s : {&way.from, &way.to, &way.next}) {
            if (cloudy) AETHER_CHECK(need_whole(s->whole));
            if (s->state) continue;
            AETHER_TRY(a, make_target("sky panorama on its way", Format::rgba16_float, 256, 512, usage, 1, MemoryCategory::texture));
            AETHER_TRY(b, make_target("sky reflections on their way", Format::rgba16_float, 128, 64, usage, kSkyLayers, MemoryCategory::texture));
            AETHER_TRY(c, device.create_buffer({.size = 512, .label = "sky state on its way"}));
            s->panorama = std::move(a);
            s->map = std::move(b);
            s->state = std::move(c);
        }
        // From one set to another, by `share`.
        const auto mix = [&](const SkyTables& a, const SkyTables& b, const SkyTables& onto, float share) -> Result<void> {
            AETHER_TRY(from, describe(a.state));
            AETHER_TRY(to, describe(b.state));
            AETHER_TRY(out, describe(onto.state));
            blocks::SkyBlend block{.from_panorama = a.panorama->read, .from_map = a.map->read, .from_state = from, .to_panorama = b.panorama->read, .to_map = b.map->read, .to_state = to,
                                   .panorama = onto.panorama->write, .map = onto.map->write, .state = out, .share = share};
            list.barrier(Use::compute_read, Use::compute_write);
            onto.panorama->to(list, Use::compute_write);
            onto.map->to(list, Use::compute_write);
            dispatch(list, blend_panorama, block, 32, 64);
            dispatch(list, blend_map, block, 16, 8, kSkyLayers);
            dispatch(list, blend_state, block, 1, 1);
            if (cloudy) {
                block.from_panorama = a.whole->read, block.to_panorama = b.whole->read, block.panorama = onto.whole->write;
                onto.whole->to(list, Use::compute_write);
                dispatch(list, blend_panorama, block, Clouds::kSkyWidth / 8, Clouds::kSkyHeight / 8);
                onto.whole->to(list, Use::compute_read);
            }
            list.barrier(Use::compute_write, Use::compute_read);
            onto.panorama->to(list, Use::compute_read);
            onto.map->to(list, Use::compute_read);
            return {};
        };
        if (way.ended()) {
            AETHER_CHECK(mix(shown_sky(), shown_sky(), tables_of(way.from), 1));
            way.from.sky = *sky_ready;
            way.from.place = sky_place;
            way.next.sky = sky;
            way.next.place = place;
            way.makes = true;
            way.part = 0;
        }
        const std::uint32_t end = std::min(way.part + (cloudy && !drifts ? kHurry : 1), parts.all());
        if (way.goes && (!drifts || end % kMixesEvery == 0)) {
            AETHER_CHECK(mix(tables_of(way.from), tables_of(way.to), shown_sky(), static_cast<float>(end) / static_cast<float>(parts.all())));
            ++sky_steps;
        }
        if (way.makes) AETHER_CHECK(make_tables(list, tables_of(way.next), way.next.sky, way.next.place, parts, way.part, end));
        way.part = end;
        if (end < parts.all()) return {};
        way.part = 0;
        if (way.goes) std::swap(way.from, way.to);  // what is shown
        sky_place = way.from.place;
        way.goes = way.makes;
        if (way.goes) std::swap(way.to, way.next);
        const SkySet& last = way.goes ? way.to : way.from;
        way.makes = !same(last.sky, sky) || (sky.cover > 0 && far(last.place, place, kDrift));
        way.next.sky = sky;
        way.next.place = place;
        return {};
    }

    // ---- scene upload

    // Sends a mesh's vertices and indices, or as much of them as `budget` allows.
    void send(CommandList& list, Placed& p, std::size_t& budget) {
        const MeshData& d = p.mesh->data();
        constexpr std::size_t kVertexBytes = 12 + kAttributeFloats * 4;
        if (const std::size_t count = std::min(d.positions.size() - p.vertices_sent, budget / kVertexBytes); count != 0) {
            std::vector<float> packed;
            packed.reserve(count * kAttributeFloats);
            for (std::size_t i = p.vertices_sent; i < p.vertices_sent + count; ++i) {
                const auto uv = d.uvs.empty() ? std::array<float, 2>{} : d.uvs[i];
                const auto t = d.tangents.empty() ? std::array<float, 4>{} : d.tangents[i];
                packed.insert(packed.end(), {d.normals[i].x, d.normals[i].y, d.normals[i].z, uv[0], uv[1], t[0], t[1], t[2], t[3]});
            }
            const std::uint64_t at = p.base_vertex + p.vertices_sent;
            list.update_buffer(positions, at * 12, std::as_bytes(std::span(d.positions).subspan(p.vertices_sent, count)));
            list.update_buffer(attributes, at * kAttributeFloats * 4, bytes_of(packed));
            p.vertices_sent += count;
            budget -= count * kVertexBytes;
        }
        if (const std::size_t count = std::min(d.indices.size() - p.indices_sent, budget / 4); count != 0) {
            list.update_buffer(indices, (p.first_index + p.indices_sent) * 4, std::as_bytes(std::span(d.indices).subspan(p.indices_sent, count)));
            p.indices_sent += count;
            budget -= count * 4;
        }
    }

    static constexpr std::uint32_t kLayeredColors = 0x80000000u;  // in Placed::color: four words a vertex, with the weights of layers (vertices.slang)

    // Larger buffers, with room to grow, for the meshes of this scene and those on their way. What the GPU has of them it
    // copies itself; the others go.
    Result<void> grow_geometry(CommandList& list, const std::unordered_map<std::uint64_t, const Mesh*>& wanted) {
        std::uint64_t all_vertices = 0, all_indices = 0;
        for (const auto& [id, mesh] : wanted) all_vertices += mesh->data().positions.size(), all_indices += mesh->data().indices.size();
        const std::uint64_t needed_vertices = std::max<std::uint64_t>(all_vertices + all_vertices / 2, 65536);
        const std::uint64_t needed_indices = std::max<std::uint64_t>(all_indices + all_indices / 2, 262144);
        Buffers new_positions, new_attributes, new_indices;
        const auto make = [&](Buffers& out, std::string label, std::uint64_t size) -> Result<void> {
            AETHER_TRY(b, device.create_buffer({.size = size, .category = MemoryCategory::geometry, .label = std::move(label)}));
            out = std::move(b);
            return {};
        };
        const auto make_all = [&](std::uint64_t vertices, std::uint64_t numbers) -> Result<void> {
            AETHER_CHECK(make(new_positions, "positions", vertices * 12));
            AETHER_CHECK(make(new_attributes, "attributes", vertices * kAttributeFloats * 4));
            return make(new_indices, "indices", numbers * 4);
        };
        std::uint64_t vertices = std::max(needed_vertices, reserved_vertices), numbers = std::max(needed_indices, reserved_indices);
        if (Result<void> made = make_all(vertices, numbers); !made) {
            if (vertices == needed_vertices && numbers == needed_indices) return made;
            // This computer does not have the room to spare: what is shown needs less, and the store grows as it goes.
            reserve_refused = true;
            reserved_vertices = reserved_indices = 0;
            new_positions = {}, new_attributes = {}, new_indices = {};
            vertices = needed_vertices, numbers = needed_indices;
            AETHER_CHECK(make_all(vertices, numbers));
        }
        vertex_capacity = vertices, index_capacity = numbers;  // not before all three are there: a refusal leaves the old store as it was
        const Buffers old_positions = std::move(positions), old_attributes = std::move(attributes), old_indices = std::move(indices);
        positions = std::move(new_positions), attributes = std::move(new_attributes), indices = std::move(new_indices);
        std::vector<std::uint32_t> words{0};
        vertices_used = indices_used = 0;
        if (!meshes.empty()) list.barrier(Use::copy_write | Use::vertex_input | Use::vertex_read | Use::compute_read, Use::copy_read | Use::copy_write);
        std::erase_if(meshes, [&](const auto& one) { return !wanted.contains(one.first); });
        for (auto& [id, p] : meshes) {
            if (p.vertices_sent != 0) {
                list.copy_buffer(old_positions, std::uint64_t{p.base_vertex} * 12, positions, vertices_used * 12, p.vertices_sent * 12);
                list.copy_buffer(old_attributes, std::uint64_t{p.base_vertex} * kAttributeFloats * 4, attributes, vertices_used * kAttributeFloats * 4, p.vertices_sent * kAttributeFloats * 4);
            }
            if (p.indices_sent != 0) list.copy_buffer(old_indices, std::uint64_t{p.first_index} * 4, indices, indices_used * 4, p.indices_sent * 4);
            p.base_vertex = static_cast<std::uint32_t>(vertices_used);
            p.first_index = static_cast<std::uint32_t>(indices_used);
            vertices_used += p.mesh->data().positions.size();
            indices_used += p.mesh->data().indices.size();
            if (p.color_words != 0) {
                const std::uint32_t layered = p.color & kLayeredColors;  // no part of the place, and it stays
                const auto from = color_words.begin() + (p.color & ~kLayeredColors) / 2;
                const std::uint32_t at = static_cast<std::uint32_t>(words.size()) * 2 + p.color % 2;
                words.insert(words.end(), from, from + p.color_words);
                p.color = at | layered;
            }
        }
        color_words = std::move(words);
        color_capacity = 0;  // made and sent again
        scene = nullptr;     // the instances say where each mesh is
        return {};
    }

    // Everything that raster or skinning reads now, and then some more of what is on its way.
    using MeshList = std::span<const std::shared_ptr<const Mesh>>;
    Result<void> prepare_geometry(CommandList& list, MeshList now, MeshList coming) {
        const auto to_send = [&](const std::shared_ptr<const Mesh>& m) {
            const auto at = meshes.find(m->id());
            return at == meshes.end() || !at->second.complete();
        };
        if (std::ranges::none_of(now, to_send) && std::ranges::none_of(coming, to_send)) return {};
        const auto pass = list.pass("geometry upload");
        std::unordered_map<std::uint64_t, const Mesh*> wanted;
        std::uint64_t new_vertices = 0, new_indices = 0;
        for (const auto from : {now, coming})
            for (const auto& mesh : from)
                if (wanted.emplace(mesh->id(), mesh.get()).second && !meshes.contains(mesh->id())) new_vertices += mesh->data().positions.size(), new_indices += mesh->data().indices.size();
        if (vertices_used + new_vertices > vertex_capacity || indices_used + new_indices > index_capacity ||
            vertex_capacity + vertex_capacity / 8 < reserved_vertices || index_capacity + index_capacity / 8 < reserved_indices)
            AETHER_CHECK(grow_geometry(list, wanted));
        if (color_words.empty()) color_words = {0};
        const std::size_t colors_before = color_words.size();
        list.barrier(Use::copy_write | Use::vertex_input | Use::vertex_read | Use::compute_read, Use::copy_write);
        const auto placed = [&](const std::shared_ptr<const Mesh>& mesh) -> Placed& {
            const auto [at, fresh] = meshes.try_emplace(mesh->id());
            Placed& p = at->second;
            if (fresh) {
                const MeshData& d = mesh->data();
                p.mesh = mesh;
                p.first_index = static_cast<std::uint32_t>(indices_used);
                p.base_vertex = static_cast<std::uint32_t>(vertices_used);
                if (!d.layer_weights.empty()) {
                    const std::size_t before = color_words.size();
                    p.color = static_cast<std::uint32_t>(before * 2 + 1) | kLayeredColors;
                    const auto wide = [](float v) { return static_cast<std::uint32_t>(std::clamp(v, 0.0f, 1.0f) * 65535 + 0.5f); };
                    for (std::size_t i = 0; i < d.positions.size(); ++i) {
                        const std::array<float, 4> c = d.colors.empty() ? std::array<float, 4>{1, 1, 1, 1} : d.colors[i];
                        const auto& w = d.layer_weights[i];
                        color_words.insert(color_words.end(), {wide(c[0]) | wide(c[1]) << 16, wide(c[2]) | wide(c[3]) << 16,
                                                               std::uint32_t{w[0]} | std::uint32_t{w[1]} << 8 | std::uint32_t{w[2]} << 16 | std::uint32_t{w[3]} << 24,
                                                               std::uint32_t{w[4]} | std::uint32_t{w[5]} << 8 | std::uint32_t{w[6]} << 16 | std::uint32_t{w[7]} << 24});
                    }
                    p.color_words = static_cast<std::uint32_t>(color_words.size() - before);
                } else if (!d.colors.empty()) {
                    const std::size_t before = color_words.size();
                    p.color = radiance::pack_colors(d.colors, color_words);
                    p.color_words = static_cast<std::uint32_t>(color_words.size() - before);
                }
                vertices_used += d.positions.size();
                indices_used += d.indices.size();
            }
            return p;
        };
        for (const auto& mesh : now) {
            std::size_t all = std::numeric_limits<std::size_t>::max();
            send(list, placed(mesh), all);
        }
        std::size_t budget = kAheadBytesPerPicture;
        for (const auto& mesh : coming) send(list, placed(mesh), budget);
        if (color_words.size() > color_capacity) {
            color_capacity = std::max<std::uint64_t>(color_words.size() + color_words.size() / 2, 16);
            AETHER_TRY(b, device.create_buffer({.size = color_capacity * 4, .category = MemoryCategory::geometry, .label = "vertex colours"}));
            colors = std::move(b);
            list.update_buffer(colors, 0, bytes_of(color_words));
        } else if (color_words.size() > colors_before) {
            list.update_buffer(colors, colors_before * 4, std::as_bytes(std::span(color_words).subspan(colors_before)));
        }
        list.barrier(Use::copy_write, Use::vertex_input | Use::vertex_read | Use::compute_read);
        return {};
    }

    Result<blocks::MeshVertices> describe_vertices() {
        AETHER_TRY(p, describe(positions));
        AETHER_TRY(a, describe(attributes));
        AETHER_TRY(c, describe(colors));
        return blocks::MeshVertices{.positions = p, .attributes = a, .posed = posed->descriptor(), .colors = c};
    }

    // Again when the textures change, for the pictures that lamps throw.
    Result<void> upload_lights(const RenderScene& s, const LocalShadows& planned) {
        std::vector<gpu::Light> lights;
        for (const RenderLight& l : s.lights) {
            if (lights.size() == kMaxLights) break;
            lights.push_back({.position = four(l.position, l.range), .direction = four(l.direction, l.radius), .color = four(l.color * l.intensity),
                              .right = four(l.right * l.half_width, l.cos_outer), .up = four(l.up * l.half_height, 1 / (l.cos_inner - l.cos_outer)),
                              .type = static_cast<std::uint32_t>(l.type), .casts_shadows = l.cast_shadows ? 1u : 0u, .two_sided = l.two_sided ? 1u : 0u,
                              .shadow = planned.first_view.empty() ? ~0u : planned.first_view[lights.size()]});
            const auto it = l.pattern ? bound.find({l.pattern.model, l.pattern.index}) : bound.end();
            if (it != bound.end()) {
                gpu::Light& g = lights.back();
                g.two_sided = 1;
                g.right = four(l.right, l.cos_outer);
                g.up = four(l.up, 1 / (l.cos_inner - l.cos_outer));
                g.pattern = it->second.descriptor;
                g.pattern_sampler = it->second.sampler;
                if (l.type == LightType::directional) {
                    const std::array<float, 4> at = cloud_drift(l, s.seconds);
                    g.right = {at[0], at[1], at[2], at[3]};
                    g.up = {l.shade_cover, 0, 0, 0};
                }
            }
        }
        AETHER_TRY(c, make_buffer("lights", bytes_of(lights)));
        light_buffer = std::move(c);
        light_count = static_cast<std::uint32_t>(lights.size());
        const auto uploaded = std::span(s.lights).first(lights.size());
        // Keep the decision tied to this exact buffer, including texture
        // reloads. A single projector or panel needs the general shader,
        // even when it casts no shadow or follows many ordinary sources.
        plain_lights = std::ranges::all_of(uploaded, [](const RenderLight& l) {
            return !l.pattern && !l.two_sided && (l.type == LightType::directional || l.type == LightType::point || l.type == LightType::spot);
        });
        lamps_renumbered |= lamp_memory.number(uploaded);
        return {};
    }

    Result<void> prepare_instances(const RenderScene& s, Since since) {
        std::vector<gpu::Instance> instances;
        instances.reserve(s.instances.size());
        for (const RenderInstance& i : s.instances) {
            const auto shown = since == Since::last_picture ? live.shown.find(i.entity) : live.shown.end();
            const Mat4 &t = i.transform, &p = since == Since::extraction ? i.previous_transform : shown != live.shown.end() ? shown->second : t;
            at_rest = at_rest && t == p;
            const Posed::Part bent = i.figure != kNoFigure ? posed->part(i.entity) : Posed::Part{};
            instances.push_back({.world = {row(t, 0), row(t, 1), row(t, 2)}, .previous = {row(p, 0), row(p, 1), row(p, 2)}, .material = i.material,
                                 .base_vertex = meshes.at(s.meshes[i.mesh]->id()).base_vertex, .posed = bent.first, .posed_count = bent.vertices, .color = meshes.at(s.meshes[i.mesh]->id()).color, .flags = i.light_visible ? 0u : 1u});
        }
        AETHER_TRY(a, make_buffer("instances", bytes_of(instances)));
        instance_buffer = std::move(a);
        return {};
    }

    Result<void> prepare_scene(CommandList& list, const std::shared_ptr<const RenderScene>& next, Since since, bool raster) {
        const bool same = scene == next && raster_scene == raster;
        const RenderScene& s = *next;
        // A lamp's pattern can arrive after the scene, independently of any raster materials.
        if (same && !raster && look_changed && std::ranges::any_of(s.lights, [](const RenderLight& l) { return static_cast<bool>(l.pattern); }))
            AETHER_CHECK(upload_lights(s, shadows));
        if (same && moved_since == since && (since != Since::last_picture || at_rest)) return {};
        blocks::MeshVertices vertices;
        if (!s.figures.empty() && !meshes.empty()) {
            AETHER_TRY(there, describe_vertices());
            vertices = there;
        }
        const RenderScene& last = since == Since::last_picture && live.scene ? *live.scene : s;
        AETHER_CHECK(posed->prepare(list, s, since == Since::extraction ? nullptr : &last, {.positions = vertices.positions, .attributes = vertices.attributes, .first_vertex = [this](std::uint64_t mesh) { return meshes.at(mesh).base_vertex; }}));
        at_rest = !posed->moving();
        moved_since = since;
        if (raster) AETHER_CHECK(prepare_instances(s, since));
        if (same) return {};
        LocalShadows planned;
        if (raster) planned = local_shadows(s, static_cast<std::uint32_t>(std::min<std::size_t>(s.lights.size(), kMaxLights)));
        AETHER_CHECK(upload_lights(s, planned));
        scene = next;
        raster_scene = raster;
        shadows = std::move(planned);
        local_ready = false;
        sun_ready.clear();
        kinds.clear();
        kinds_present = {};
        marks_present = false;
        panes.clear();
        if (!raster) {
            // The painted G-buffer carries no separate camera-only mask or layers for glass and unlit surfaces.
            instance_buffer = {};
            material_buffer = {};
            ground_buffer = {};
            described = nullptr;
            return {};
        }
        for (const RenderInstance& i : s.instances) {
            kinds_present[kinds.emplace_back(kind_of(i))] = true;
            marks_present = marks_present || !i.light_visible;
            if (i.camera_visible && kinds.back() != kUnlitKind && blended(s.materials[i.material])) panes.push_back(static_cast<std::uint32_t>(&i - s.instances.data()));
        }
        falls.find(s);
        unlit->find(s);
        return {};
    }

    // Uploads some of the textures that the scene names. Call once per command list.
    Result<void> prepare_textures(CommandList& list, const RenderScene& s, bool from_host) {
        if (s.textures.empty() && !assets) return {};
        if (!assets) {
            AETHER_TRY(made, asset_gpu::AssetGpu::create(device, {.geometry = false}));
            assets = std::move(made);
        }
        const auto pass = list.pass("texture upload");
        std::vector<asset_gpu::Wanted> wanted;
        wanted.reserve(s.textures.size());
        for (const TextureModel& t : s.textures)
            if (t.content) wanted.push_back({.model = assets::AssetHandle{t.handle}, .content = t.content});
        // A host sends its complete picture set. Retire vanished handles explicitly: identical revisions
        // share GPU bytes, so budget pressure alone might never free their CPU mip chains. Both lists
        // are in handle order. Leave the normal asset cache alone when a scene just stops using a model.
        const std::size_t named = wanted.size();
        std::size_t at = 0;
        for (const auto id : host_pictures) {
            while (at < named && wanted[at].model.value < id) ++at;
            if (at == named || wanted[at].model.value != id) wanted.push_back({.model = assets::AssetHandle{id}, .content = {}});
        }
        AETHER_CHECK(assets->update(list, wanted));
        host_pictures.clear();
        if (from_host)
            for (std::size_t i = 0; i < named; ++i) host_pictures.push_back(wanted[i].model.value);
        Bound now;
        const auto bind = [&](const SurfaceTexture& t) {
            if (!t) return;
            const asset_gpu::Model& model = assets->model(assets::AssetHandle{t.model});
            if (!model.placeholder && t.index < model.textures.size()) now.try_emplace({t.model, t.index}, model.textures[t.index]);
        };
        for (const SurfaceMaterial& m : s.materials)
            for (const SurfaceTexture& t : m.textures) bind(t);
        for (const RenderLight& l : s.lights) bind(l.pattern);
        if (std::ranges::equal(now, bound, [](const auto& a, const auto& b) { return a.first == b.first && a.second.handle == b.second.handle && a.second.descriptor == b.second.descriptor; })) return {};
        bound = std::move(now);
        rays_know_textures = false;
        look_changed = true;
        openness_calm = 0;  // masks may have other holes
        described = nullptr;
        // Shadows of surfaces with holes look different now.
        local_ready = false;
        sun_ready.clear();
        return {};
    }
    // Few models are read at a time. Those that wait for their turn count only as `reading`.
    bool loading() const { return assets && !scene->textures.empty() && (assets->stats().pending_bytes != 0 || assets->stats().reading != 0); }
    // The names of those textures, a few of them.
    std::string not_there(const RenderScene& s) const {
        std::string names;
        std::size_t count = 0;
        for (const TextureModel& t : s.textures) {
            if (!t.content || t.content->textures.empty() || !assets->model(assets::AssetHandle{t.handle}).placeholder) continue;
            if (++count <= 5) names += (count > 1 ? ", " : "") + t.content->textures.front().name;
        }
        return count > 5 ? std::format("{} and {} more", names, count - 5) : names;
    }
    // All of them, for a capture, or as many as `until` allows. One that cannot be read ends its own waiting.
    Result<void> load_textures(const RenderScene& s, bool from_host, std::optional<std::chrono::steady_clock::time_point> until) {
        if (s.textures.empty() && host_pictures.empty()) return {};
        std::uint64_t before = ~std::uint64_t{0};
        for (;;) {
            AETHER_TRY(list, device.begin_commands(QueueType::graphics, "textures"));
            AETHER_CHECK(prepare_textures(list, s, from_host));
            AETHER_TRY(submission, device.submit(std::move(list)));
            const std::uint64_t left = assets->stats().pending_bytes;
            if (assets->stats().reading != 0) {
                // Texel bytes are on their way from the cache. A read that fails ends the waiting too,
                // and the problem is then in the stats and so in the picture's warnings.
                AETHER_CHECK(device.wait(submission));
                if (!until) {
                    assets->wait_for_reads();
                } else if (std::chrono::steady_clock::now() < *until) {
                    std::this_thread::sleep_for(std::chrono::microseconds(500));  // wait_for_reads would wait for good for a file that never comes
                } else {
                    missing = not_there(s);
                    return {};
                }
                before = ~std::uint64_t{0};
                continue;
            }
            if (left == 0 || left >= before) return {};
            before = left;
            AETHER_CHECK(device.wait(submission));  // or the staging memory of all of them would exist at once
        }
    }
    Result<void> prepare_materials() {
        if (described == scene) return {};
        std::vector<gpu::Material> materials;
        std::vector<gpu::Ground> layers;
        for (const SurfaceMaterial& m : scene->materials) {
            gpu::Material out{.base_color = four(m.base_color, m.opacity), .emissive = four(m.emissive, m.alpha_cutoff), .roughness = m.roughness, .metallic = m.metallic,
                              .normal_scale = m.normal_scale, .occlusion_strength = m.occlusion_strength, .uv_u = {}, .uv_v = {}, .flags = (m.reads_alpha ? 32u : 0u) | (m.tiles ? 64u : 0u),
                              .clear_depth = m.clear_depth, .wave_height = m.wave_height, .foam = m.foam, .flow = m.flow};
            for (std::size_t slot = 0; slot < m.textures.size(); ++slot) {
                const auto& t = m.uv_transforms[slot];
                out.uv_u[slot] = {t[0], t[1], t[2], 0};
                out.uv_v[slot] = {t[3], t[4], t[5], 0};
                const auto it = bound.find({m.textures[slot].model, m.textures[slot].index});
                if (it == bound.end()) continue;
                out.flags |= 1u << slot;
                out.textures[slot] = it->second.descriptor;
                out.samplers[slot] = it->second.sampler;
            }
            out.layer_first = static_cast<std::uint32_t>(layers.size());
            out.layer_count = static_cast<std::uint32_t>(m.layers.size());
            out.border = m.border;
            for (const terrain::GroundLayer& l : m.layers)
                layers.push_back({.color = {l.color[0], l.color[1], l.color[2], l.roughness}, .second = {l.second[0], l.second[1], l.second[2], l.scale},
                                  .knobs = {l.grain, l.strata, l.bump, static_cast<float>(l.id)}, .emissive = {l.emissive[0], l.emissive[1], l.emissive[2], l.patches}});
            materials.push_back(out);
        }
        AETHER_TRY(ground, make_buffer("ground layers", bytes_of(layers)));
        ground_buffer = std::move(ground);
        AETHER_TRY(buffer, make_buffer("materials", bytes_of(materials)));
        material_buffer = std::move(buffer);
        if (std::ranges::any_of(scene->lights, [](const RenderLight& l) { return static_cast<bool>(l.pattern); })) AETHER_CHECK(upload_lights(*scene, shadows));
        described = scene;
        return {};
    }
    void tell_rays_of_textures() {
        if (!rays || std::exchange(rays_know_textures, true)) return;
        RayScene::Textures out;
        for (const auto& [key, t] : bound)
            out.emplace(key, radiance::RtTexture{.id = t.rt_id, .version = t.rt_version, .handle = t.handle, .format = t.format,
                                                 .mips = {{t.width, t.height, {}}}, .address = t.address});
        rays->set_textures(std::move(out));
    }

    struct Readback { Buffers buffer; std::uint32_t pitch = 0, row = 0, height = 0; };
    // How one frame is drawn, beyond where from.
    struct Way {
        Settings settings;
        Shadows shadows = Shadows::off;
        bool radiant = false;
        bool sees_sky = false;  // fast: the sky ambient is dimmed by openness
        bool exact_occlusion = false;
        bool without_air = false;
        bool live = false;
        bool still = true;  // every pixel shows what it showed in the frame before
        Since moved = Since::nothing;  // what previous places and `passed` tell
        bool specks_later = false;  // they are drawn over what the upscaler makes
        bool shows_indirect = false;  // somebody wants to see that light alone, or the occlusion beside it
        gpu::Sky sky;
        gpu::Air air;  // without the height of the eye
        Clouds::Place place{};  // of the eye among the clouds
        bool cut = false;     // radiance: what was on the screen has nothing to do with this frame
        bool forget = false;  // radiance: nor has the light in the world
        bool relight = false;  // radiance: the world is the same, but its light starts over
        const PaintedSurfaces* painted = nullptr;  // instead of the scene's meshes, for the eye
        bool raster_meshes() const { return !painted || shadows != Shadows::rays; }  // maps draw meshes even for a host
    };

    void drop_lamps() {
        lamps_unknown = true;
        if (lamp_words == 0) return;
        lamps_seen = {};
        lamps_wanted = {};
        lamps_told = {};
        lamps_shown = {};
        lamp_size = {};
        lamp_words = 0;
    }
    // Direct light with many lamps. The same picture as without the memory, in less time.
    Result<void> record_remembered(CommandList& list, const Way& way, const blocks::DirectInputs& inputs) {
        const gpu::uint2 size = inputs.frame.size;
        const gpu::uint2 tiles{(size[0] + kLampTile - 1) / kLampTile, (size[1] + kLampTile - 1) / kLampTile};
        const std::uint32_t count = tiles[0] * tiles[1], words = lamp_memory.words();
        if (size != lamp_size || words != lamp_words) {
            const auto make = [&](Buffers& out, std::string label, std::uint64_t numbers) -> Result<void> {
                AETHER_TRY(b, device.create_buffer({.size = numbers * 4, .label = std::move(label)}));
                out = std::move(b);
                return {};
            };
            for (Buffers& b : lamps_seen) AETHER_CHECK(make(b, "lamps seen", std::uint64_t{count} * (3 * words + kToldPerBox)));
            AETHER_CHECK(make(lamps_wanted, "lamps wanted", std::uint64_t{count} * (words + 3)));
            AETHER_TRY(shown, make_target("surfaces for the lamps", Format::r32_uint, size[0], size[1], TextureUsage::sampled | TextureUsage::storage));
            lamps_shown = std::move(shown);
            if (!lamps_told) {
                AETHER_CHECK(make(lamps_told, "lamps told", kToldBoxes + kMostMoved * kToldPerBox));
                lamps_renumbered = true;
            }
            lamp_size = size;
            lamp_words = words;
            lamps_unknown = true;
        }
        const bool forget = std::exchange(lamps_unknown, false) || way.cut || way.forget || lamps_of_live != way.live;
        lamps_of_live = way.live;
        lamp_turn = forget ? 0 : lamp_turn + 1;

        RayScene::Moved moved = rays->take_moved();
        if (moved.anywhere) lamp_memory.all_fresh();
        const std::vector<Bounds> boxes = few_boxes(std::move(moved.boxes), kMostMoved);
        std::vector<std::uint32_t> news;
        for (const std::uint32_t w : lamp_memory.used()) news.push_back(w);
        for (const std::uint32_t w : lamp_memory.take_fresh()) news.push_back(w);
        for (const Bounds& b : boxes)
            for (const float v : {b.min.x, b.min.y, b.min.z, b.max.x, b.max.y, b.max.z}) news.push_back(std::bit_cast<std::uint32_t>(v));
        list.barrier(Use::compute_read | Use::compute_write, Use::copy_write);
        if (std::exchange(lamps_renumbered, false)) list.update_buffer(lamps_told, 0, bytes_of(lamp_memory.numbers()));
        list.update_buffer(lamps_told, std::uint64_t{2} * LampMemory::kMostLamps * 4, bytes_of(news));
        list.barrier(Use::copy_write, Use::compute_read);

        AETHER_TRY(before, describe(lamps_seen[(lamp_turn + 1) % 2]));
        AETHER_TRY(after, describe(lamps_seen[lamp_turn % 2]));
        AETHER_TRY(wanted, describe(lamps_wanted));
        AETHER_TRY(told, describe(lamps_told));
        const blocks::LampMemory memory{.before = before, .after = after, .wanted = wanted, .told = told, .motion = targets.motion.read, .showed = lamps_shown.read, .shows = lamps_shown.write, .tiles = tiles, .words = words,
                                        .others = lamp_memory.others(), .turn = lamp_turn, .forget = forget ? 1u : 0u, .boxes = static_cast<std::uint32_t>(boxes.size()), .still = way.still ? 1u : 0u,
                                        .jitter = std::exchange(lamp_jitter, inputs.frame.jitter)};
        AETHER_TRY(solid, rays->rt().view());
        const bool alpha = (solid.flags & 4) != 0;
        Pipeline& looks = plain_lights ? (alpha ? look_alpha : look_solid) : alpha ? look_thrown_alpha : look_thrown_solid;
        Pipeline& lights = plain_lights ? (alpha ? remembered_alpha : remembered_solid) : alpha ? remembered_thrown_alpha : remembered_thrown_solid;
        list.barrier(Use::compute_write, Use::compute_read | Use::compute_write);
        lamps_shown.to(list, Use::compute_read);
        AETHER_TRY(looking, rays->rt().view(alpha ? looks.get() : PipelineHandle{}));
        dispatch(list, looks, blocks::DirectRays{.scene = looking, .inputs = inputs, .memory = memory}, tiles[0], tiles[1]);
        list.barrier(Use::compute_write, Use::compute_read | Use::compute_write);
        lamps_shown.to(list, Use::compute_write);
        AETHER_TRY(lit, rays->rt().view(alpha ? lights.get() : PipelineHandle{}));
        dispatch(list, lights, blocks::DirectRays{.scene = lit, .inputs = inputs, .memory = memory}, tiles[0], tiles[1]);
        list.barrier(Use::compute_write, Use::compute_read | Use::compute_write);
        return {};
    }

    // ---- what rays see

    Result<void> need_rays() {
        if (rays) return {};
        AETHER_TRY(made, RayScene::create(device));
        rays.emplace(std::move(made));
        rays_know_textures = bound.empty();
        rt_sky_ready.reset();
        AETHER_TRY(pipeline, device.create_compute_pipeline(direct_program, {.entry = "direct_alpha", .intersection = rays->rt().intersection(), .label = "direct_alpha"}));
        direct_alpha = std::move(pipeline);
        AETHER_TRY(patterned, device.create_compute_pipeline(thrown_program, {.entry = "direct_alpha", .intersection = rays->rt().intersection(), .label = "direct_alpha"}));
        thrown_alpha = std::move(patterned);
        for (const auto& [out, program, entry] : {std::tuple{&look_alpha, &direct_program, "look_alpha"}, std::tuple{&remembered_alpha, &direct_program, "remembered_alpha"},
                                                  std::tuple{&look_thrown_alpha, &thrown_program, "look_alpha"}, std::tuple{&remembered_thrown_alpha, &thrown_program, "remembered_alpha"}}) {
            AETHER_TRY(made_pipeline, device.create_compute_pipeline(*program, {.entry = entry, .intersection = rays->rt().intersection(), .label = entry}));
            *out = std::move(made_pipeline);
        }
        lamps_unknown = true;
        AETHER_TRY(second, device.create_compute_pipeline(openness_program, {.entry = "wander_alpha", .intersection = rays->rt().intersection(), .label = "wander_alpha"}));
        wander_alpha = std::move(second);
        for (Pipeline* old : {&gather_light, &share_light, &gather_openness, &light_nearest, &lamps_in_water, &mirror}) *old = {};  // they belong to the scene for rays before
        openness_unknown = true;
        return {};
    }
    // Everything that radiance mode needs beyond fast mode. Made when it is first used.
    Result<void> need_radiance(std::uint32_t width, std::uint32_t height, const Settings& settings) {
        if (!bounced) {
            AETHER_TRY(program, load("bounced"));
            AETHER_CHECK(blocks::check<blocks::Bounced>(program));
            AETHER_CHECK(compute_pipeline(bounced_and_reflected, program, "bounced_and_reflected"));
            AETHER_CHECK(compute_pipeline(bounced, program, "bounced"));
            AETHER_TRY(resolve, load("resolve"));
            AETHER_CHECK(compute_pipeline(combine_lit, resolve, "combine_lit"));
            AETHER_TRY(for_rays, load("rt_sky"));
            AETHER_CHECK(blocks::check<blocks::RtSky>(for_rays));
            AETHER_CHECK(compute_pipeline(rt_sky, for_rays, "rt_sky"));
        }
        const auto from_package = [this](std::string_view name) { return load(name); };
        const bool compact = settings.stylized.enabled;
        if (!gi || gi_width != width || gi_height != height || compact != compact_gi) {
            reflected.reset();
            gi.reset();
            // Broader pools of colour need fewer probe origins. Keep the
            // full set of directions, adaptive coverage at silhouettes,
            // per-pixel depth rejection and temporal reconstruction.
            radiance::GiSettings budget{};
            if (compact) {
                budget.cache_cells = 1u << 17;
                budget.lit_cells = 8192;
                budget.bounce_rays = 2;
                budget.max_adaptive_probes = 450;
                budget.probe_spacing = 24;
            }
            AETHER_TRY(made, radiance::RealtimeGi::create(device, rays->rt(), {.width = width, .height = height, .settings = budget, .load = from_package}));
            compact_gi = compact;
            gi.emplace(std::move(made));
            gi_width = width;
            gi_height = height;
        }
        return reflected.prepare(device, rays->rt(), *gi, width, height, settings, from_package);
    }
    Result<void> need_clouds() {
        if (clouds) return {};
        AETHER_TRY(made, Clouds::create(device, shaders));
        clouds.emplace(std::move(made));
        return {};
    }
    Result<void> need_occlusion(bool marked) {
        OcclusionSteps& steps = occlusion_steps[marked];
        if (steps.gather) return {};
        AETHER_TRY(program, load("occlusion"));
        const std::string suffix = marked ? "_marked" : "";
        for (const auto& [out, step] : {std::pair{&steps.pick, "pick"}, std::pair{&steps.search, "search"}, std::pair{&steps.smooth, "smooth"}, std::pair{&steps.gather, "gather"}})
            AETHER_CHECK(compute_pipeline(*out, program, step + suffix));
        return {};
    }
    // What only pictures with something unlit need, and so is made with the first of them.
    Result<void> need_unlit() {
        AETHER_CHECK(unlit->need());
        AETHER_CHECK(lens->need_holes());
        if (tone_map_with_unlit) return {};
        AETHER_TRY(resolve, load("resolve"));
        AETHER_CHECK(compute_pipeline(behind_backdrops, resolve, "behind_backdrops"));
        AETHER_TRY(display, load("display"));
        AETHER_CHECK(compute_pipeline(measure_beside_unlit, display, "measure_beside_unlit"));
        return compute_pipeline(tone_map_with_unlit, display, "tone_map_with_unlit");
    }
    // Every pipeline that some picture can need. One that is made only when it is needed has to be here too: the test "no picture
    // needs a pipeline that is not in the list" looks for those that are not.
    Result<void> need_all() {
        const bool traces = device.has(Capability::ray_query);
        if (traces) {
            AETHER_CHECK(need_rays());
            AETHER_CHECK(need_radiance(64, 64, {.mode = Mode::radiance}));
        }
        AETHER_CHECK(need_clouds());
        AETHER_CHECK(need_occlusion(true));
        for (const Shadows how : {Shadows::maps, Shadows::rays})
            for (const bool radiant : {false, true})
                if (traces || (how == Shadows::maps && !radiant)) AETHER_CHECK(need_glass({.shadows = how, .radiant = radiant, .sees_sky = traces && !radiant}));
        AETHER_CHECK(local_air->need());
        AETHER_CHECK(need_unlit());
        AETHER_CHECK(specks->need(true));
        AETHER_CHECK(overlay->need());
        return OverlayPass(device, shaders, Format::bgra8_unorm).need();  // LoadingScreen's
    }
    // What draws surfaces that let light through in this way.
    Result<void> need_glass(const Way& way) {
        const bool traced = way.shadows == Shadows::rays;
        std::array<Pipeline, 8>& draws = traced ? glass_rays : glass_maps;
        if (!draws[way.radiant ? 4 : 0]) {
            AETHER_TRY(program, load(traced ? "glass_rays" : "glass_maps"));
            AETHER_CHECK(traced ? blocks::check<blocks::GlassRays>(program) : blocks::check<blocks::GlassMaps>(program));
            for (std::size_t i = way.radiant ? 4 : 0; i < (way.radiant ? 8u : 4u); ++i) {
                std::vector<rhi::ColorTarget> layers{{Format::rgba16_float, BlendMode::premultiplied}, {Format::rgba32_uint}, {Format::rg32_uint}};
                if (way.radiant) layers.push_back({Format::rgba16_float});  // what water remembers
                AETHER_TRY(pipeline, device.create_graphics_pipeline(program, {
                    .vertex = "transform", .fragment = "glass", .colors = layers,
                    .depth = Format::d32_float, .depth_write = false, .cull = i % 2 == 0 ? CullMode::front : CullMode::back, .front_counter_clockwise = i % 4 < 2,
                    .label = i % 2 == 0 ? "glass, far side" : "glass, near side"}));
                draws[i] = std::move(pipeline);
            }
        }
        return need_around(way);
    }
    // What gathers the light in the air in view, see glass_light.slang.
    Result<void> need_around(const Way& way) {
        if (!way.radiant && !way.sees_sky) return {};
        if (!glass_program) {
            AETHER_TRY(program, load("glass_gather"));
            AETHER_CHECK(blocks::check<blocks::GlassGather>(program));
            glass_program = std::move(program);
        }
        const auto make = [&](Pipeline& out, const char* entry) -> Result<void> {
            if (out) return {};
            AETHER_TRY(pipeline, device.create_compute_pipeline(*glass_program, {.entry = entry, .intersection = rays->rt().intersection(), .label = entry}));
            out = std::move(pipeline);
            return {};
        };
        if (way.radiant) {
            AETHER_CHECK(make(gather_light, "gather_light"));
            AETHER_CHECK(make(share_light, "share_light"));
            AETHER_CHECK(make(light_nearest, "light_nearest"));
            AETHER_CHECK(make(lamps_in_water, "lamps_in_water"));
            AETHER_CHECK(make(mirror, "mirror"));
        } else {
            AETHER_CHECK(make(gather_openness, "gather_openness"));
        }
        for (Target& t : glass_grid) {
            if (t.texture) continue;
            AETHER_TRY(made, make_target("light for glass", Format::rgba16_float, kGlassAcross, kGlassDown, TextureUsage::sampled | TextureUsage::storage, kGlassSlices * kGlassKinds));
            t = std::move(made);
            glass_known = false;
        }
        if (way.radiant && !glass_shared.texture) {
            AETHER_TRY(made, make_target("light for glass, shared", Format::rgba16_float, kGlassAcross, kGlassDown, TextureUsage::sampled | TextureUsage::storage, kGlassSlices * kGlassKinds));
            glass_shared = std::move(made);
        }
        return {};
    }
    void drop_radiance() {
        reflected.reset();
        gi.reset();
        rt_sky_target = {};
        rt_sky_ready.reset();
        if (rays) rays->set_sky(radiance::RtSky::Kind::none, {});
    }
    // What everything but the background sees the sky in: see sky_radiance in sky.slang.
    Descriptor seen_sky(const gpu::Sky& sky) const { return composed(sky) ? whole_target.read : panorama_target.read; }
    // Draws the sky that rays see. They read it on the GPU, so nobody waits for it: a sun that moves changes it every frame.
    Result<void> record_rt_sky(CommandList& list, const gpu::Sky& sky) {
        const bool drifts = rt_sky_ready == sky_version;  // the GI and reflections are not told of clouds that drift: they need not start anew
        if (drifts && (rt_sky_steps == sky_steps || sky.kind != 2)) return {};
        if (sky.kind != 2) {
            rays->set_sky(sky.kind == 1 ? radiance::RtSky::Kind::uniform : radiance::RtSky::Kind::none, {sky.scale[0], sky.scale[1], sky.scale[2]});
            rt_sky_ready = sky_version;
            return {};
        }
        if (!rt_sky_target.texture) {
            AETHER_TRY(t, make_target("sky for rays", Format::rgba32_float, kRtSkyWidth, kRtSkyHeight, TextureUsage::sampled | TextureUsage::storage));
            rt_sky_target = std::move(t);
        }
        const auto pass = list.pass("sky for rays");
        AETHER_TRY(state, describe(sky_state));
        rt_sky_target.to(list, Use::compute_write);
        dispatch(list, rt_sky, blocks::RtSky{.sky = sky, .state = state, .panorama = seen_sky(sky), .clamped = clamped_descriptor, .target = rt_sky_target.write,
                                             .size = {kRtSkyWidth, kRtSkyHeight}}, kRtSkyWidth / 8, kRtSkyHeight / 8);
        rt_sky_target.to(list, Use::compute_read);
        if (!drifts) rays->set_sky(rt_sky_target.texture, kRtSkyWidth, kRtSkyHeight, sky.low[2]);
        rt_sky_ready = sky_version;
        rt_sky_steps = sky_steps;
        return {};
    }

    Result<const radiance::RtScene*> ray_scene_for_reference() {
        if (!rays || !scene) return nullptr;
        // An atmosphere or a panorama reaches rays as a texture, which has no table to pick directions from.
        if (rt_sky_target.texture && scene->sky.kind == RenderSky::Kind::atmosphere) {
            AETHER_TRY(out, device.begin_commands(QueueType::graphics, "sky for the reference"));
            AETHER_TRY(readback, record_readback(out, rt_sky_target, kRtSkyWidth, kRtSkyHeight));
            AETHER_TRY(copied, device.submit(std::move(out)));
            AETHER_CHECK(device.wait(copied));
            AETHER_TRY(bytes, read(readback));
            std::vector<std::array<float, 4>> texels(std::size_t{kRtSkyWidth} * kRtSkyHeight);
            std::memcpy(texels.data(), bytes.data(), bytes.size());
            rays->set_sky(radiance::RtSky::Kind::panorama, {1, 1, 1}, kRtSkyWidth, kRtSkyHeight, std::move(texels), scene->sky.diffuse);
            AETHER_TRY(list, device.begin_commands(QueueType::graphics, "rays for the reference"));
            do AETHER_CHECK(rays->update(list, scene, *posed, kMaxLights, false));
            while (rays->waiting());
            AETHER_TRY(built, device.submit(std::move(list)));
            AETHER_CHECK(device.wait(built));
            rt_sky_ready.reset();  // the next picture draws the texture anew and hands that to rays
        }
        return &rays->rt();
    }

    // One texture layer per view, big enough for all of them.
    Result<void> prepare_maps(Target& maps, std::uint32_t& have, std::uint32_t needed, std::uint32_t size, std::string label) {
        needed = std::max(needed, 2u);  // a single layer would not be an array
        if (maps.texture && have >= needed) return {};
        AETHER_TRY(t, make_target(std::move(label), Format::d32_float, size, size, TextureUsage::sampled | TextureUsage::attachment, needed));
        maps = std::move(t);
        have = needed;
        return {};
    }
    Result<void> draw_shadows(CommandList& list, std::string_view name, Target& maps, std::span<const ShadowView> views) {
        std::vector<std::uint32_t> numbers;
        std::vector<std::array<std::vector<Draw>, 2>> draws(views.size());  // whole surfaces, those with holes
        for (std::size_t v = 0; v < views.size(); ++v)
            for (const bool holes : {false, true})
                cull(views[v].frustum, numbers, draws[v][holes ? 1 : 0], [&](const RenderInstance& i) { return casts_shadow(i) && scene->materials[i.material].reads_alpha == holes; });
        AETHER_TRY(buffer, make_buffer("shadow casters", bytes_of(numbers)));
        AETHER_TRY(visible, describe(buffer));
        AETHER_TRY(instances, describe(instance_buffer));
        AETHER_TRY(vertices, describe_vertices());
        AETHER_TRY(materials, describe(material_buffer));
        const auto pass = list.pass(name);
        maps.to(list, Use::depth_target);
        for (std::size_t v = 0; v < views.size(); ++v) {
            list.begin_rendering({.depth = {.texture = maps.texture, .layer = static_cast<std::uint32_t>(v)}});
            for (const std::size_t holes : {0u, 1u}) {
                if (draws[v][holes].empty()) continue;
                list.bind_pipeline(holes != 0 ? cut_shadow_map : shadow_map);
                list.bind_block(0, blocks::ShadowMap{.view = views[v].gpu, .instances = instances, .visible = visible, .vertices = vertices, .materials = materials});
                list.set_index_buffer(indices);
                for (const Draw& d : draws[v][holes])
                    list.draw_indexed({.index_count = d.index_count, .instance_count = d.count, .first_index = d.first_index, .first_instance = d.first_instance});
            }
            list.end_rendering();
        }
        maps.to(list, Use::compute_read);
        return {};
    }
    // Maps are drawn again only when the scene changed, or, for the sun, the camera.
    Result<void> prepare_shadows(CommandList& list, bool drawn, const RenderCamera& camera, float aspect) {
        if (local_size != shadows.size) local_maps = {}, local_layers = 0;
        local_size = shadows.size;
        AETHER_CHECK(prepare_maps(sun_maps, sun_layers, shadows.sun_views, kSunMapSize, "sun shadow maps"));
        AETHER_CHECK(prepare_maps(local_maps, local_layers, static_cast<std::uint32_t>(shadows.views.size()), shadows.size, "local shadow maps"));
        std::vector<ShadowView> suns = drawn && shadows.sun_views != 0 ? sun_shadows(*scene, camera, aspect) : std::vector<ShadowView>();
        const auto same = [](const ShadowView& a, const ShadowView& b) { return std::memcmp(&a.gpu, &b.gpu, sizeof(a.gpu)) == 0; };
        const bool new_suns = !std::ranges::equal(suns, sun_ready, same);
        if (new_suns || !local_ready || !view_buffer) {
            std::vector<gpu::ShadowView> all;
            for (const ShadowView& v : suns) all.push_back(v.gpu);
            all.resize(shadows.sun_views);
            for (const ShadowView& v : shadows.views) all.push_back(v.gpu);
            AETHER_TRY(buffer, make_buffer("shadow views", bytes_of(all)));
            view_buffer = std::move(buffer);
        }
        if (!suns.empty() && new_suns) AETHER_CHECK(draw_shadows(list, "sun shadows", sun_maps, suns));
        if (drawn && !shadows.views.empty() && !local_ready) AETHER_CHECK(draw_shadows(list, "local shadows", local_maps, shadows.views));
        for (Target* t : {&sun_maps, &local_maps})
            if (t->use == Use::none) {  // no light uses it, but it is bound
                const auto pass = list.pass("empty shadow maps");
                t->to(list, Use::depth_target);
                list.begin_rendering({.depth = {.texture = t->texture}});
                list.end_rendering();
                t->to(list, Use::compute_read);
            }
        sun_ready = std::move(suns);
        local_ready = local_ready || drawn;
        return {};
    }

    // Surfaces that let most light through cast no shadow.
    bool casts_shadow(const RenderInstance& i) const { return i.cast_shadows && i.light_visible && scene->materials[i.material].opacity >= 0.5f; }

    // `gathers`: targets.sum is to hold the average of many frames, not one frame at a time.
    Result<void> prepare_targets(Extent size, Extent shown, bool gathers, bool needs_display = true) {
        const auto [width, height] = size;
        const bool kept = targets.width == width && targets.height == height && targets.shown == shown;
        if (!kept) targets = {};
        constexpr TextureUsage drawn = TextureUsage::sampled | TextureUsage::attachment, computed = TextureUsage::sampled | TextureUsage::storage;
        // A fixed-exposure linear host supplies its own lens. A later view may need ours at exactly the same size.
        if (needs_display && !targets.display.texture) {
            AETHER_TRY(display, make_target("display", Format::rgba8_unorm, shown.width, shown.height, computed | TextureUsage::attachment));
            AETHER_TRY(grid, make_target("brightness grid", Format::rg32_float, kGridWidth, kGridHeight, computed));
            AETHER_CHECK(lens->resize(shown.width, shown.height));
            targets.display = std::move(display);
            targets.grid = std::move(grid);
        }
        if (kept && targets.gathers == gathers) return {};
        const auto make = [&](Target& out, std::string label, Format format, TextureUsage usage) -> Result<void> {
            AETHER_TRY(t, make_target(std::move(label), format, width, height, usage));
            out = std::move(t);
            return {};
        };
        // 16 bits are enough for one frame, and MetalFX takes no more; what a frame adds to a long average is less than their
        // rounding error.
        AETHER_CHECK(make(targets.sum, gathers ? "frame average" : "frame", gathers ? Format::rgba32_float : Format::rgba16_float, gathers ? computed : computed | TextureUsage::attachment));
        targets.gathers = gathers;
        if (kept) return {};
        AETHER_CHECK(make(targets.depth, "depth", Format::d32_float, drawn));
        AETHER_CHECK(make(targets.normal, "normal", Format::rg32_uint, drawn));
        AETHER_CHECK(make(targets.albedo, "albedo", Format::rgba8_srgb, drawn));
        AETHER_CHECK(make(targets.surface, "roughness, metallic, occlusion", Format::rgba8_unorm, drawn));
        AETHER_CHECK(make(targets.emissive, "emissive", Format::rgba16_float, drawn));
        AETHER_CHECK(make(targets.motion, "motion", Format::rg16_float, drawn | TextureUsage::storage));
        AETHER_CHECK(make(targets.direct, "direct light", Format::rgba16_float, computed));
        AETHER_CHECK(make(targets.indirect, "indirect light", Format::rgba16_float, computed));
        for (Target& t : targets.occlusion) AETHER_CHECK(make(t, "occlusion", Format::r32_uint, computed));
        const std::uint32_t across = (width + kOcclusionBlock - 1) / kOcclusionBlock, down = (height + kOcclusionBlock - 1) / kOcclusionBlock;
        AETHER_TRY(found, make_target("searched occlusion, smooth", Format::r32_uint, across, down, computed));
        targets.found = std::move(found);
        AETHER_TRY(raw_found, make_target("searched occlusion", Format::r32_uint, across, down, computed));
        targets.raw_found = std::move(raw_found);
        AETHER_TRY(distances, make_target("distances", Format::r32_float, across, down, computed));
        targets.distances = std::move(distances);
        occlusion_known = false;
        AETHER_TRY(openness, make_target("openness", Format::rgba16_float, (width + kOpennessTile - 1) / kOpennessTile, (height + kOpennessTile - 1) / kOpennessTile, computed));
        targets.openness = std::move(openness);
        targets.shown = shown;
        targets.width = width;
        targets.height = height;
        return {};
    }

    bool scaled() const { return targets.shown != Extent{targets.width, targets.height}; }
    // The part of the pixels shown that get a new sample with each picture.
    float share() const { return static_cast<float>(targets.width) * static_cast<float>(targets.height) / (static_cast<float>(targets.shown.width) * static_cast<float>(targets.shown.height)); }
    // Our camera has the shape of the output, however the drawn size was rounded.
    gpu::Frame frame_of(const RenderCamera& camera, std::uint32_t index, float exposure, bool still, const std::array<float, 2>* given = nullptr) const {
        const Extent s = targets.shown;
        const gpu::float2 jitter = given != nullptr ? gpu::float2{(*given)[0], (*given)[1]} : still && scaled() ? rest_jitter(index) : frame_jitter(index);  // in drawn pixels
        gpu::Frame frame = make_frame(camera, s.width, s.height, {jitter[0] * static_cast<float>(s.width) / static_cast<float>(targets.width), jitter[1] * static_cast<float>(s.height) / static_cast<float>(targets.height)},
                                      exposure, index, light_count);
        frame.size = {targets.width, targets.height};
        frame.jitter = jitter;
        return frame;
    }

    // ---- one frame

    struct Draw { std::uint32_t first_index, index_count, first_instance, count; };
    struct Visible {
        Buffers numbers;
        std::array<std::vector<Draw>, kSolidKinds> draws;  // by kind
        struct Pane { Draw draw; bool mirrored = false, both_sides = false; };
        std::vector<Pane> panes;  // that let light through, from the farthest to the nearest
        float panes_from = 0, panes_to = 0;  // along the viewing direction, in metres: of them, and of the matt specks
        bool water = false;       // is among them
        Unlit::InView unlit;
        std::uint32_t instances = 0, draw_count = 0;
        std::uint64_t triangles = 0;
    };
    static bool mirrored(const Mat4& t) { return dot(cross(column(t, 0), column(t, 1)), column(t, 2)) < 0; }
    static bool blended(const SurfaceMaterial& m) { return m.see_through() && m.alpha_cutoff < 0; }
    // Which pipeline draws what is opaque of it: 0 both sides, 1 front faces, 2 front faces of a mirrored mesh; plus 3 if it has
    // holes; plus 6 if its mesh has vertex colours; 12 to 14 instead: a material with layers of ground, which has no
    // holes. kSolidKinds: all of it lets light through. kUnlitKind: see unlit.h.
    std::uint8_t kind_of(const RenderInstance& i) const {
        const SurfaceMaterial& m = scene->materials[i.material];
        if (Unlit::draws(*scene, i)) return kUnlitKind;
        if (blended(m) && m.opacity < 1) return kSolidKinds;
        if (!m.layers.empty()) return static_cast<std::uint8_t>(12 + (m.double_sided ? 0 : mirrored(i.transform) ? 2 : 1));
        const bool tinted = !scene->meshes[i.mesh]->data().colors.empty();
        return static_cast<std::uint8_t>((m.double_sided ? 0 : mirrored(i.transform) ? 2 : 1) + (m.see_through() ? 3 : 0) + (tinted ? 6 : 0));
    }
    // One instanced draw per part of a mesh. Appends the instances' numbers.
    template <class Wanted>
    void cull(const Frustum& frustum, std::vector<std::uint32_t>& numbers, std::vector<Draw>& draws, const Wanted& wanted) const {
        const RenderScene& s = *scene;
        std::uint32_t mesh = ~0u, part = 0;
        for (std::size_t i = 0; i < s.instances.size(); ++i) {
            const RenderInstance& n = s.instances[i];
            if (!wanted(n) || !frustum.touches(n.bounds)) continue;
            if (n.mesh != mesh || n.part != part) {
                const MeshPart& p = s.meshes[n.mesh]->data().parts[n.part];
                draws.push_back({meshes.at(s.meshes[n.mesh]->id()).first_index + p.first_index, p.index_count, static_cast<std::uint32_t>(numbers.size()), 0});
                mesh = n.mesh;
                part = n.part;
            }
            ++draws.back().count;
            numbers.push_back(static_cast<std::uint32_t>(i));
        }
    }
    Result<Visible> visible_in(const RenderCamera& camera, std::uint32_t width, std::uint32_t height) {
        const Frustum frustum(clip_from_world(camera, camera.transform, width, height));
        Visible out;
        std::vector<std::uint32_t> numbers;
        for (std::size_t kind = 0; kind < out.draws.size(); ++kind) {
            if (!kinds_present[kind]) continue;
            cull(frustum, numbers, out.draws[kind], [&](const RenderInstance& n) { return n.camera_visible && kinds[static_cast<std::size_t>(&n - scene->instances.data())] == kind; });
            for (const Draw& d : out.draws[kind]) out.triangles += std::uint64_t{d.index_count / 3} * d.count;
            out.draw_count += static_cast<std::uint32_t>(out.draws[kind].size());
        }
        std::vector<std::uint32_t> seen;
        std::vector<Bounds> around;
        for (const std::uint32_t i : panes) {
            if (!frustum.touches(scene->instances[i].bounds)) continue;
            seen.push_back(i);
            around.push_back(scene->instances[i].bounds);
        }
        Vec3 eye = column(camera.transform, 3);
        const Vec3 back = unit(column(camera.transform, 2), {0, 0, 1});
        out.panes_from = std::numeric_limits<float>::max();
        const auto lit_by_grid = [&, at_eye = eye](const Bounds& b) {
            const Vec3 middle = (b.min + b.max) * 0.5f - at_eye, half = (b.max - b.min) * 0.5f;
            const float at = -dot(middle, back), deep = std::fabs(back.x) * half.x + std::fabs(back.y) * half.y + std::fabs(back.z) * half.z;
            out.panes_from = std::min(out.panes_from, at - deep);
            out.panes_to = std::max(out.panes_to, at + deep);
        };
        for (const Bounds& b : around) lit_by_grid(b);
        if (camera.orthographic) eye = eye + column(camera.transform, 2) * 1e6f;  // they are seen along parallel lines
        out.instances = static_cast<std::uint32_t>(numbers.size());
        for (const std::uint32_t at : far_to_near(around, eye)) {
            const RenderInstance& n = scene->instances[seen[at]];
            const MeshPart& p = scene->meshes[n.mesh]->data().parts[n.part];
            out.water |= scene->materials[n.material].clear_depth > 0;
            out.panes.push_back({.draw = {meshes.at(scene->meshes[n.mesh]->id()).first_index + p.first_index, p.index_count, static_cast<std::uint32_t>(numbers.size()), 1},
                                 .mirrored = mirrored(n.transform), .both_sides = scene->materials[n.material].double_sided});
            numbers.push_back(seen[at]);
            const std::uint32_t times = out.panes.back().both_sides ? 2 : 1;
            out.draw_count += times;
            out.triangles += std::uint64_t{p.index_count / 3} * times;
            if (kinds[seen[at]] == kSolidKinds) ++out.instances;  // else it was counted
        }
        out.unlit = unlit->in_view(*scene, frustum, eye, numbers, [this](std::uint64_t mesh) { return meshes.at(mesh).first_index; });
        for (const auto* draws : {&out.unlit.solid, &out.unlit.panes})
            for (const Unlit::Draw& d : *draws) out.instances += d.count, ++out.draw_count, out.triangles += std::uint64_t{d.index_count / 3} * d.count;
        AETHER_CHECK(local_air->prepare(*scene, frustum, column(camera.transform, 3), camera.far_plane));
        AETHER_CHECK(specks->prepare(*scene, frustum, eye));
        for (const Bounds& b : specks->matt()) lit_by_grid(b);
        for (const Bounds& b : local_air->bounds()) lit_by_grid(b);
        AETHER_TRY(buffer, make_buffer("visible instances", bytes_of(numbers)));
        out.numbers = std::move(buffer);
        return out;
    }

    Result<blocks::Geometry> geometry_inputs(const Way& way, const gpu::Frame& frame, const Visible& visible) {
        AETHER_TRY(instances, describe(instance_buffer));
        AETHER_TRY(numbers, describe(visible.numbers));
        AETHER_TRY(materials, describe(material_buffer));
        AETHER_TRY(vertices, describe_vertices());
        const float scale = static_cast<float>(targets.width) / static_cast<float>(targets.shown.width);
        const bool rests = !way.live || way.still;
        return blocks::Geometry{.frame = frame, .instances = instances, .visible = numbers, .materials = materials, .vertices = vertices,
                                .footprint = rests ? scale : 1, .bias = rests ? 0 : std::log2(scale)};
    }

    // A tile of noise, 8 lattice points wide, with its mips. R: the value of value noise, as 0 to 1. GBA: how it grows per
    // lattice step, over 4 and about 0.5. The lattice averages one half exactly, so the mips average the middle of each.
    Result<void> make_ground_noise(CommandList& list) {
        constexpr std::uint32_t kSide = 64, kCells = 8, kMips = 7;
        std::array<float, kCells * kCells * kCells> lattice{};
        std::uint32_t seed = 0x9E3779B9u;
        float mean = 0;
        for (float& v : lattice) {
            seed = seed * 747796405u + 2891336453u;
            v = static_cast<float>((((seed >> ((seed >> 28u) + 4u)) ^ seed) * 277803737u) >> 8u) / 16777216.0f;
            mean += v / static_cast<float>(lattice.size());
        }
        for (float& v : lattice) v += 0.5f - mean;
        std::array<float, kSide> u{}, du{};
        std::array<std::uint32_t, kSide> cell{};
        for (std::uint32_t i = 0; i < kSide; ++i) {
            const float at = (static_cast<float>(i) + 0.5f) * kCells / kSide, f = at - std::floor(at);
            cell[i] = static_cast<std::uint32_t>(at);
            u[i] = f * f * f * (f * (f * 6 - 15) + 10);
            du[i] = 30 * f * f * (f * (f - 2) + 1);
        }
        std::vector<std::uint8_t> level(std::size_t{kSide} * kSide * kSide * 4);
        const auto byte = [](float v) { return static_cast<std::uint8_t>(std::clamp(v * 255.0f + 0.5f, 0.0f, 255.0f)); };
        std::size_t at = 0;
        for (std::uint32_t z = 0; z < kSide; ++z)
            for (std::uint32_t y = 0; y < kSide; ++y)
                for (std::uint32_t x = 0; x < kSide; ++x) {
                    const std::uint32_t x0 = cell[x], x1 = (x0 + 1) % kCells, y0 = cell[y] * kCells, y1 = (cell[y] + 1) % kCells * kCells;
                    const std::uint32_t z0 = cell[z] * kCells * kCells, z1 = (cell[z] + 1) % kCells * kCells * kCells;
                    const float a = lattice[x0 + y0 + z0], b = lattice[x1 + y0 + z0], c = lattice[x0 + y1 + z0], d = lattice[x1 + y1 + z0];
                    const float e = lattice[x0 + y0 + z1], f = lattice[x1 + y0 + z1], g = lattice[x0 + y1 + z1], h = lattice[x1 + y1 + z1];
                    const float k1 = b - a, k2 = c - a, k3 = e - a, k4 = a - b - c + d, k5 = a - c - e + g, k6 = a - b - e + f, k7 = -a + b + c - d + e - f - g + h;
                    const float p = u[x], q = u[y], r = u[z];
                    level[at++] = byte(a + k1 * p + k2 * q + k3 * r + k4 * p * q + k5 * q * r + k6 * r * p + k7 * p * q * r);
                    level[at++] = byte(0.5f + 0.25f * du[x] * (k1 + k4 * q + k6 * r + k7 * q * r));
                    level[at++] = byte(0.5f + 0.25f * du[y] * (k2 + k5 * r + k4 * p + k7 * r * p));
                    level[at++] = byte(0.5f + 0.25f * du[z] * (k3 + k6 * p + k5 * q + k7 * p * q));
                }
        AETHER_TRY(texture, device.create_texture({.kind = rhi::TextureKind::d3, .format = Format::rgba8_unorm, .width = kSide, .height = kSide, .depth_or_layers = kSide, .mips = kMips,
                                                   .usage = rhi::TextureUsage::sampled, .category = rhi::MemoryCategory::texture, .label = "ground noise"}));
        AETHER_TRY(sampler, device.create_sampler({.address = AddressMode::repeat, .max_anisotropy = 2, .label = "ground noise"}));
        list.barrier(texture, Use::none, Use::copy_write);
        for (std::uint32_t mip = 0, side = kSide; mip < kMips; ++mip, side /= 2) {
            const std::size_t slice = std::size_t{side} * side * 4;
            for (std::uint32_t z = 0; z < side; ++z) list.upload_texture(texture, mip, z, std::as_bytes(std::span(level.data() + z * slice, slice)));
            if (side == 1) break;
            const std::uint32_t half = side / 2;
            std::vector<std::uint8_t> next(std::size_t{half} * half * half * 4);
            for (std::uint32_t z = 0; z < half; ++z)
                for (std::uint32_t y = 0; y < half; ++y)
                    for (std::uint32_t x = 0; x < half; ++x)
                        for (std::uint32_t k = 0; k < 4; ++k) {
                            std::uint32_t sum = 4;
                            for (std::uint32_t n = 0; n < 8; ++n) sum += level[((std::size_t{2 * z + (n >> 2)} * side + 2 * y + (n >> 1 & 1)) * side + 2 * x + (n & 1)) * 4 + k];
                            next[((std::size_t{z} * half + y) * half + x) * 4 + k] = static_cast<std::uint8_t>(sum / 8);
                        }
            level = std::move(next);
        }
        list.barrier(texture, Use::copy_write, Use::fragment_read);
        ground_noise = std::move(texture);
        ground_sampler = std::move(sampler);
        return {};
    }

    // Leaves the frame in targets.sum, averaged with those since index 0 or on its own.
    Result<void> record_frame(CommandList& list, const Way& way, const gpu::Frame& frame, const Visible& visible, bool average = true) {
        Targets& t = targets;
        const Settings& settings = way.settings;
        const gpu::Sky& sky = way.sky;
        std::optional<radiance::RtFrame> traced;
        if (way.radiant) {
            const auto pass = list.pass("acceleration structures");
            AETHER_TRY(update, rays->update(list, scene, *posed, kMaxLights, way.forget || way.relight,
                                                  settings.stylized.enabled ? settings.stylized.spill : 1));
            traced = update;
            // The grid of light around glass forgets sooner after a lamp was switched, moved or turned. What is not told here it finds out by itself,
            // but later. The sky is left out: with clouds in it, it counts as new in every picture.
            bool switched = update.all_changed || update.sun_strength > 0.25f;
            for (std::size_t i = 0; i < update.changes.size(); ++i) {
                const radiance::RtChange& c = update.changes[i];
                const bool light = c.kind == radiance::RtChangeKind::light;
                switched |= (light || c.kind == radiance::RtChangeKind::material) && c.strength > 0.25f;
                switched |= light && c.turned > 0.02f;
                if (!light || i == 0) continue;
                const radiance::RtChange& was = update.changes[i - 1];  // a light that changes is listed twice
                switched |= was.kind == c.kind && was.id == c.id && length((c.min + c.max) * 0.5f - (was.min + was.max) * 0.5f) > 0.01f;
            }
            light_calm = switched ? 0 : light_calm + 1;
        }
        const std::uint32_t gx = (t.width + 7) / 8, gy = (t.height + 7) / 8;
        const bool grounded = !visible.draws[12].empty() || !visible.draws[13].empty() || !visible.draws[14].empty();
        if (grounded && !ground_noise) AETHER_CHECK(make_ground_noise(list));
        {
            const auto pass = list.pass("geometry");
            for (Target* c : {&t.normal, &t.albedo, &t.surface, &t.emissive, &t.motion}) c->to(list, Use::color_target);
            t.depth.to(list, Use::depth_target);
            // The sky counts as what light sees: only meshes with light_visible false are marked by an alpha of 0.
            list.begin_rendering({.colors = {{.texture = t.normal.texture}, {.texture = t.albedo.texture, .clear = {0, 0, 0, 1}}, {.texture = t.surface.texture},
                                             {.texture = t.emissive.texture}, {.texture = t.motion.texture}}, .depth = {.texture = t.depth.texture}});
            if (way.painted) {
                const PaintedSurfaces& p = *way.painted;
                AETHER_TRY(color, device.texture_descriptor(p.color));
                AETHER_TRY(depth, device.texture_descriptor(p.depth));
                AETHER_TRY(normal, device.texture_descriptor(p.normal));
                AETHER_TRY(motion, device.texture_descriptor(p.motion));
                list.bind_pipeline(painted);
                list.bind_block(0, blocks::Painted{.frame = frame, .color = color, .depth = depth, .normal = normal, .motion = motion, .jitter_before = p.jitter_before, .glow = p.glow});
                list.draw({.vertex_count = 3});
            } else if (visible.instances != 0) {
                AETHER_TRY(inputs, geometry_inputs(way, frame, visible));
                blocks::GBuffer block{.geometry = inputs};
                if (grounded) {
                    AETHER_TRY(noise, device.texture_descriptor(ground_noise));
                    AETHER_TRY(sampled, device.sampler_descriptor(ground_sampler));
                    AETHER_TRY(layers, describe(ground_buffer));
                    block.noise = noise, block.noise_sampler = sampled, block.layers = layers;
                }
                for (std::size_t kind = 0; kind < geometry.size(); ++kind) {
                    if (visible.draws[kind].empty()) continue;
                    list.bind_pipeline(geometry[kind]);
                    list.bind_block(0, block);
                    list.set_index_buffer(indices);
                    for (const Draw& d : visible.draws[kind])
                        list.draw_indexed({.index_count = d.index_count, .instance_count = d.count, .first_index = d.first_index, .first_instance = d.first_instance});
                }
            }
            list.end_rendering();
            for (Target* c : {&t.normal, &t.albedo, &t.surface, &t.emissive}) c->to(list, Use::compute_read);
            t.depth.to(list, Use::compute_read);
        }
        AETHER_TRY(lights, describe(light_buffer));
        {
            const auto pass = list.pass("direct light");
            t.direct.to(list, Use::compute_write);
            const blocks::DirectInputs inputs{.frame = frame, .lights = lights, .depth = t.depth.read, .normal = t.normal.read, .albedo = t.albedo.read,
                                              .surface = t.surface.read, .brdf_table = brdf_target.read, .clamped = clamped_descriptor, .target = t.direct.write};
            if (way.shadows == Shadows::rays && lamp_memory.lamps() >= remember_lamps_from) {
                t.motion.to(list, Use::compute_read);
                AETHER_CHECK(record_remembered(list, way, inputs));
            } else if (way.shadows == Shadows::rays) {
                drop_lamps();
                (void)rays->take_moved();  // nobody asks for it
                AETHER_TRY(solid, rays->rt().view());
                const bool alpha = (solid.flags & 4) != 0;
                Pipeline &full = plain_lights ? direct_alpha : thrown_alpha, &closed = plain_lights ? direct_solid : thrown_solid;
                AETHER_TRY(view, rays->rt().view(alpha ? full.get() : PipelineHandle{}));
                dispatch(list, alpha ? full : closed, blocks::DirectRays{.scene = view, .inputs = inputs}, gx, gy);
            } else {
                AETHER_TRY(views, describe(view_buffer));
                dispatch(list, plain_lights ? direct_maps : thrown_maps, blocks::DirectMaps{.inputs = inputs, .views = views, .sun_maps = sun_maps.read, .local_maps = local_maps.read,
                                                               .compare = compare_descriptor, .sun_views = shadows.sun_views,
                                                               .enabled = way.shadows == Shadows::maps ? 1u : 0u}, gx, gy);
            }
            t.direct.to(list, Use::compute_read);
        }
        AETHER_TRY(state, describe(sky_state));
        const auto& ink = settings.stylized;
        const std::array<std::uint32_t, 4> style{ink.enabled ? ink.bands : 0u,
            ink.enabled && way.radiant && !reflected.on() ? 1u : 0u, 0, 0};
        bool lit_in_combine = false;
        if (way.radiant) {
            t.motion.to(list, Use::compute_read);
            const auto three = [](const gpu::float4& v) { return Vec3{v[0], v[1], v[2]}; };
            const radiance::GiInputs inputs{.surfaces = {t.depth.texture, t.normal.texture, t.albedo.texture, t.surface.texture, t.motion.texture},
                                            .view = {.clip_from_world = frame.clip_from_world_still, .previous_clip_from_world = frame.previous_clip_from_world,
                                                     .eye = three(frame.eye), .forward = three(frame.forward), .right = three(frame.right), .up = three(frame.up),
                                                     .near_plane = frame.forward[3], .far_plane = frame.right[3], .jitter = frame.jitter},
                                            .cut = way.cut};
            AETHER_CHECK(gi->record(list, *traced, inputs));
            if (reflected.on()) AETHER_CHECK(reflected.record(list, *traced, inputs, settings));
            const auto now = device.texture_descriptor(gi->result());
            if (!now) return std::unexpected(now.error());
            gi_result = *now;
            // It is written as an image only where one is read: below water, and by whoever looks at it. Else `combine` adds it.
            lit_in_combine = (reflected.on() || ink.enabled) && visible.panes.empty() && !specks->any() && !way.shows_indirect;
        }
        if (way.radiant && !lit_in_combine) {
            const auto pass = list.pass("bounced light");
            t.indirect.to(list, Use::compute_write);
            dispatch(list, reflected.on() ? bounced_and_reflected : bounced, blocks::Bounced{.frame = frame, .style = style, .sky = sky, .state = state, .panorama = seen_sky(sky), .map = map_target.read,
                                                    .depth = t.depth.read, .normal = t.normal.read, .albedo = t.albedo.read, .surface = t.surface.read,
                                                    .gathered = gi_result, .brdf_table = brdf_target.read, .clamped = clamped_descriptor, .target = t.indirect.write,
                                                    .reflected = reflected.on() ? reflected.result() : gi_result}, gx, gy);
            t.indirect.to(list, Use::compute_read);
        }
        const bool occluded = !way.radiant && settings.ambient_occlusion && sky.kind != 0;
        if (occluded) AETHER_CHECK(need_occlusion(marks_present));
        if (occluded) record_occlusion(list, way, frame);
        else occlusion_known = false;
        if (way.sees_sky) AETHER_CHECK(record_openness(list, frame));
        if (!way.radiant) {
            const auto pass = list.pass("sky ambient");
            for (Target* unused : {&t.openness, &t.occlusion[occlusion_latest]})  // bound, though not read
                if (unused->use == Use::none) unused->to(list, Use::compute_read);
            t.indirect.to(list, Use::compute_write);
            dispatch(list, ambient, blocks::Ambient{.frame = frame, .sky = sky, .state = state, .panorama = seen_sky(sky), .map = map_target.read,
                                                    .depth = t.depth.read, .normal = t.normal.read, .albedo = t.albedo.read, .surface = t.surface.read,
                                                    .occlusion = t.occlusion[occlusion_latest].read, .brdf_table = brdf_target.read, .clamped = clamped_descriptor, .target = t.indirect.write,
                                                    .openness = t.openness.read, .turn = openness_turn,
                                                    .flags = (way.sees_sky ? 1u : 0u) | (occluded ? 2u : 0u) | (way.exact_occlusion ? 4u : 0u), .clear = panorama_target.read}, gx, gy);
            t.indirect.to(list, Use::compute_read);
        }
        const bool covered = visible.unlit.any();
        if (covered) AETHER_CHECK(record_unlit(list, way, frame, visible));
        gpu::Air air = way.air;
        air.fog[2] += frame.eye[1] / 1000;
        if (air.fog[0] > 0 || air.fog_color[3] > 0) {
            const auto pass = list.pass("air");
            air_target.to(list, Use::compute_write);
            dispatch(list, aerial, blocks::Aerial{.frame = frame, .sky = sky, .air = air, .transmittance = transmittance_target.read, .scattering = scattering_target.read, .state = state,
                                                  .clamped = clamped_descriptor, .target = air_target.write}, kAirSide / 8, kAirSide / 8);
        }
        if (air_target.use != Use::compute_read) air_target.to(list, Use::compute_read);
        if (sky.cover > 0) {
            AETHER_CHECK(clouds->record(list, {.sky = sky, .state = state, .panorama = panorama_target.read, .transmittance = transmittance_target.read}, way.place, frame, t.depth.read,
                                        way.cut ? Clouds::After::nothing : way.still ? Clouds::After::same : Clouds::After::moved));
        }
        const bool glass = !visible.panes.empty(), flying = specks->any(), misty = local_air->any() && !way.without_air, lights_air = glass || misty || specks->any_matt();
        glass_known = glass_known && lights_air;
        if (lights_air) AETHER_CHECK(record_around(list, way, frame, visible, air, average));
        if (misty) {
            const bool traces = way.shadows == Shadows::rays;
            AETHER_CHECK(local_air->record(list, frame, {.sky = sky, .lights = lights, .state = state, .around = around_of(way).read, .clamped = clamped_descriptor, .depth = t.depth.read, .range = glass_range,
                                                         .flags = (way.radiant ? 1u : way.sees_sky ? 2u : 0u) | (traces ? 4u : 0u), .rays = traces ? &rays->rt() : nullptr, .anew = way.cut || way.forget, .live = way.live,
                                                         .same_view = !way.live || frame.previous_clip_from_world == frame.clip_from_world_still, .settled = way.live ? way.still : average}));
            local_air->to(list, Use::compute_read | Use::vertex_read | Use::fragment_read);
            air.local = local_air->view();
        }
        if (glass) AETHER_CHECK(record_glass(list, way, frame, visible, air, traced ? traced->number : 0));
        if (!visible.unlit.panes.empty()) AETHER_CHECK(record_unlit_panes(list, way, frame, visible));
        // Specks go onto the picture itself, or if that gathers many frames, which cannot be blended into, onto a layer before it.
        const bool onto = flying && !t.gathers && !way.specks_later, layered = flying && t.gathers;
        if (flying) AETHER_CHECK(light_specks(list, way, frame));
        if (layered) AETHER_CHECK(record_specks(list, frame, air, glass));
        air_in_view = air;
        reacts = false;
        {
            const auto pass = list.pass("combine");
            blocks::Combine block{.frame = frame, .style = style,
                                                    .shade = {ink.shadow_color[0], ink.shadow_color[1], ink.shadow_color[2], ink.shadow_strength},
                                                    .response = {ink.bounce_saturation, ink.bounce_strength, ink.highlight_softness, 0},
                                                    .haze = {ink.haze_color[0], ink.haze_color[1], ink.haze_color[2], ink.haze},
                                                    .sky = sky, .air = air, .state = state, .panorama = panorama_target.read, .clamped = clamped_descriptor,
                                                    .depth = t.depth.read, .direct = t.direct.read, .indirect = t.indirect.read, .emissive = t.emissive.read,
                                                    .motion = t.motion.write, .sum = t.sum.write, .air_light = air_target.read,
                                                    .clouds = sky.cover > 0 ? clouds->picture() : panorama_target.read, .average = average ? 1u : 0u, .half_floats = targets.gathers ? 0u : scaled() ? 1u : 2u,
                                                    .layer = glass || layered ? t.layer.read : t.emissive.read, .nearest = glass ? t.nearest.read : t.normal.read,
                                                    .normal = t.normal.read, .albedo = t.albedo.read, .surface = t.surface.read, .gathered = lit_in_combine ? gi_result : t.emissive.read,
                                                    .reflected = lit_in_combine && reflected.on() ? reflected.result() : t.emissive.read, .brdf_table = brdf_target.read,
                                                    .unlit = covered ? unlit->drawn() : t.emissive.read, .covered = covers(covered),
                                                    .soft_sun = way.painted && way.shadows == Shadows::rays && !scene->lights.empty() &&
                                                        scene->lights.front().type == LightType::directional && scene->lights.front().cast_shadows &&
                                                        scene->lights.front().radius > 0 ? 1u : 0u, .lights = lights};
            if (lit_in_combine && t.indirect.use != Use::compute_read) t.indirect.to(list, Use::compute_read);  // bound, though not read
            if (covered && unlit->backdrops()) {
                blocks::Combine sky_alone = block;
                sky_alone.sum = unlit->behind_to_write(list);
                dispatch(list, behind_backdrops, sky_alone, kGridWidth / 8, kGridHeight / 6);
            }
            if (onto) {
                AETHER_CHECK(combine_under_specks(list, block, glass));
            } else {
                t.motion.to(list, Use::compute_write);
                t.sum.to(list, Use::compute_write);
                dispatch(list, glass ? combine_with_glass : layered ? combine_with_specks : lit_in_combine ? combine_lit : combine, block, gx, gy);
            }
            t.motion.to(list, Use::compute_read);
        }
        if (!visible.unlit.solid.empty() && (glass || flying || !t.gathers)) {
            const auto pass = list.pass("before unlit");
            if (!t.gathers) t.sum.to(list, Use::compute_write);
            unlit->in_front(list, {.emissive = t.emissive.read, .layer = glass || layered ? t.layer.read : t.emissive.read, .picture = t.sum.write,
                                   .clamped = clamped_descriptor, .has_layer = glass || layered, .fills = !t.gathers});
        }
        return {};
    }
    // For shaders that read or make the picture of the light: see `covered` in resolve.slang.
    std::uint32_t covers(bool unlit_in_view) const { return !unlit_in_view ? 0 : targets.gathers ? 1 : 2; }
    // What shows its colour in any light, see unlit.slang. All light is known by now, and nothing of that knows of it; what comes after finds it
    // in the depth, and nothing in t.emissive to be seen there.
    Result<void> record_unlit(CommandList& list, const Way& way, const gpu::Frame& frame, const Visible& visible) {
        Targets& t = targets;
        AETHER_CHECK(need_unlit());
        AETHER_CHECK(unlit->need(t.width, t.height, t.shown.width, t.shown.height));
        AETHER_TRY(inputs, geometry_inputs(way, frame, visible));
        const auto pass = list.pass("unlit");
        t.depth.to(list, Use::depth_target);
        for (Target* c : {&t.emissive, &t.motion}) c->to(list, Use::color_target);
        unlit->draw(list, inputs, indices, visible.unlit.solid, {.depth = t.depth.texture, .emissive = t.emissive.texture, .motion = t.motion.texture, .some = t.albedo.read, .some_numbers = t.normal.read});
        for (Target* c : {&t.depth, &t.emissive, &t.motion}) c->to(list, Use::compute_read);
        return {};
    }
    Result<void> record_unlit_panes(CommandList& list, const Way& way, const gpu::Frame& frame, const Visible& visible) {
        Targets& t = targets;
        const bool glass = !visible.panes.empty();
        AETHER_TRY(inputs, geometry_inputs(way, frame, visible));
        const auto pass = list.pass("unlit, lets light through");
        Target &layer = glass ? t.layer : t.albedo, &nearest = glass ? t.nearest : t.normal;
        t.depth.to(list, Use::depth_read);
        for (Target* r : {&layer, &nearest}) r->to(list, Use::fragment_read);
        unlit->draw_panes(list, inputs, indices, visible.unlit.panes, {.depth = t.depth.texture, .layer = layer.read, .nearest = nearest.read, .any = glass});
        for (Target* r : {&t.depth, &layer, &nearest}) r->to(list, Use::compute_read);
        return {};
    }
    // Its layer as it is shown, from earlier pictures and this one. Nothing if none is in view.
    std::optional<Descriptor> settle_unlit(CommandList& list, const Visible& visible, const gpu::Frame& frame, bool anew, bool still, float least) {
        if (!visible.unlit.any()) return std::nullopt;
        const auto pass = list.pass("unlit over time");
        for (Target* r : {&targets.depth, &targets.motion}) r->to(list, Use::compute_read);
        unlit->settle(list, {.depth = targets.depth.read, .motion = targets.motion.read, .clamped = clamped_descriptor, .jitter = frame.jitter, .anew = anew, .still = still, .least = least});
        return unlit->shown();
    }

    static gpu::Frame still_frame(gpu::Frame frame) {  // without its jitter
        frame.clip_from_world = frame.clip_from_world_still;
        frame.jitter = {};
        return frame;
    }
    // Draws the picture and the specks over it in one pass, so that none of it is stored and loaded again.
    Result<void> combine_under_specks(CommandList& list, const blocks::Combine& block, bool glass) {
        Targets& t = targets;
        if (!t.reactive.texture) {
            AETHER_TRY(made, make_target("where only this picture counts", Format::r8_unorm, t.width, t.height, TextureUsage::sampled | TextureUsage::attachment));
            t.reactive = std::move(made);
        }
        std::vector<Target*> read{&t.depth, &t.direct, &t.indirect, &t.emissive, &panorama_target};
        if (glass) read.insert(read.end(), {&t.layer, &t.nearest});
        for (Target* r : read) r->to(list, Use::fragment_read);
        if (block.covered != 0) unlit->to(list, Use::fragment_read);
        air_target.to(list, Use::fragment_read | Use::vertex_read);
        list.barrier(Use::compute_write, Use::fragment_read);  // the sky's state and the clouds
        t.motion.to(list, Use::fragment_write);
        t.sum.to(list, Use::color_target);
        t.reactive.to(list, Use::color_target);
        list.begin_rendering({.colors = {{.texture = t.sum.texture, .load = LoadOp::discard}, {.texture = t.reactive.texture, .load = LoadOp::discard}}});
        list.bind_pipeline(glass ? combine_onto_with_glass : combine_onto);
        list.bind_block(0, block);
        list.draw({.vertex_count = 3});
        // At full size their own picture is all that is seen of them, so they do not take part in its jitter.
        const gpu::Frame flies = scaled() ? block.frame : still_frame(block.frame);
        AETHER_CHECK(specks->fly_live(list, flies, {.air = block.air, .depth = t.depth.read, .air_light = air_target.read, .clamped = clamped_descriptor,
                                                    .depth_shift = {flies.jitter[0] - block.frame.jitter[0], flies.jitter[1] - block.frame.jitter[1]}}));
        list.end_rendering();
        for (Target* r : read) r->to(list, Use::compute_read);
        for (Target* r : {&air_target, &t.sum, &t.reactive}) r->to(list, Use::compute_read);
        if (block.covered != 0) unlit->to(list, Use::compute_read);
        reacts = true;
        return {};
    }
    Result<void> need_layer(bool glass) {
        constexpr TextureUsage usage = TextureUsage::sampled | TextureUsage::attachment;
        if (!targets.layer.texture) {
            AETHER_TRY(layer, make_target("glass and specks", Format::rgba16_float, targets.width, targets.height, usage | TextureUsage::storage));
            targets.layer = std::move(layer);
        }
        if (glass && !targets.nearest.texture) {
            AETHER_TRY(nearest, make_target("nearest glass", Format::rgba32_uint, targets.width, targets.height, usage));
            targets.nearest = std::move(nearest);
            AETHER_TRY(matt, make_target("light share of glass", Format::rg32_uint, targets.width, targets.height, usage));
            targets.matt = std::move(matt);
        }
        return {};
    }
    // What glass_grid holds, or something to bind in its place.
    Target& around_of(const Way& way) { return way.radiant ? glass_shared : way.sees_sky ? glass_grid[glass_latest] : air_target; }

    Result<void> light_specks(CommandList& list, const Way& way, const gpu::Frame& frame) {
        if (!specks->any_matt()) return {};
        AETHER_TRY(state, describe(sky_state));
        AETHER_TRY(lights, describe(light_buffer));
        const bool traced = way.shadows == Shadows::rays;
        AETHER_CHECK(specks->light(list, frame, {.sky = way.sky, .lights = lights, .state = state, .around = around_of(way).read, .clamped = clamped_descriptor, .range = glass_range,
                                                 .flags = (way.radiant ? 1u : way.sees_sky ? 2u : 0u) | (traced ? 4u : 0u), .rays = traced ? &rays->rt() : nullptr}));
        return {};
    }

    // Specks, over the glass in targets.layer if there is any.
    Result<void> record_specks(CommandList& list, const gpu::Frame& frame, const gpu::Air& air, bool glass) {
        Targets& t = targets;
        AETHER_CHECK(need_layer(false));
        const auto pass = list.pass("specks");
        t.depth.to(list, Use::fragment_read);
        air_target.to(list, Use::vertex_read);
        t.layer.to(list, Use::color_target);
        list.begin_rendering({.colors = {{.texture = t.layer.texture, .load = glass ? LoadOp::load : LoadOp::clear}}});
        AETHER_CHECK(specks->fly(list, frame, {.air = air, .depth = t.depth.read, .air_light = air_target.read, .clamped = clamped_descriptor}));
        list.end_rendering();
        for (Target* r : {&t.depth, &air_target, &t.layer}) r->to(list, Use::compute_read);
        return {};
    }

    // Specks over a picture that MetalFX has made from the frame drawn last, at its full size. They need nothing of it, since their edges are
    // smooth, and it would take away half the light of what is so small and bright.
    Result<void> record_specks_over(CommandList& list, const gpu::Frame& drawn, Target& picture, Extent size) {
        const auto pass = list.pass("specks");
        gpu::Frame frame = still_frame(drawn);
        frame.size = {size.width, size.height};
        const std::array<float, 2> ratio{static_cast<float>(targets.width) / static_cast<float>(size.width), static_cast<float>(targets.height) / static_cast<float>(size.height)};
        targets.depth.to(list, Use::fragment_read);
        air_target.to(list, Use::vertex_read);
        picture.to(list, Use::color_target);
        list.begin_rendering({.colors = {{.texture = picture.texture, .load = LoadOp::load}}});
        AETHER_CHECK(specks->fly(list, frame, {.air = air_in_view, .depth = targets.depth.read, .air_light = air_target.read, .clamped = clamped_descriptor, .depth_scale = ratio, .depth_shift = {-drawn.jitter[0], -drawn.jitter[1]}}));
        list.end_rendering();
        for (Target* r : {&targets.depth, &air_target, &picture}) r->to(list, Use::compute_read);
        return {};
    }

    // Between which distances the grid lies: around what is in view, so that its cells are as shallow as can be, but in steps, and as it
    // was while that fits, so that it does not change with every movement.
    static gpu::float2 range_of_glass(float from, float to, std::optional<gpu::float2> before) {
        constexpr float kLeast = 0.25f, kMost = 128, kStep = 0.5f;  // m, m, doublings
        const float near = std::floor(std::log2(std::clamp(from, kLeast, kMost / 2)) / kStep) * kStep;
        const float far = std::max(std::ceil(std::log2(std::clamp(to, kLeast, kMost)) / kStep) * kStep, near + 1);
        if (before) {
            const float n = std::log2((*before)[0]), f = n + (*before)[1];
            if (n <= near && f >= far && f - n <= far - near + 2 * kStep) return *before;
        }
        return {std::exp2(near), far - near};
    }

    // The light in the air in view, for what has no surface that keeps it: into glass_grid. Needs the frame's depth.
    Result<void> record_around(CommandList& list, const Way& way, const gpu::Frame& frame, const Visible& visible, const gpu::Air& air, bool average) {
        Targets& t = targets;
        const bool open = !way.radiant && way.sees_sky;
        blocks::GlassGather b{.frame = frame, .air = air, .depth = t.depth.read, .clamped = clamped_descriptor, .air_light = air_target.read, .nearest = t.normal.read, .matt = t.normal.read, .layer = t.direct.write};
        if (way.radiant) b.gi = gi->lookup();
        if (way.radiant || open) {
            const auto pass = list.pass("light for glass");
            glass_known = glass_known && !way.cut && !way.forget && glass_of_live == way.live && glass_lit == way.radiant;
            if (!glass_known) glass_turn = 0;  // so that a capture can be repeated exactly
            const bool same_view = !way.live || frame.previous_clip_from_world == frame.clip_from_world_still;
            const bool settled = way.live ? way.still : average;
            const Pipeline& pipeline = open ? gather_openness : gather_light;
            AETHER_TRY(scene_view, rays->rt().view(pipeline));
            b.scene = scene_view;
            b.quick = 48;
            b.limit = way.radiant && light_calm >= 120 ? 1024 : settled ? 256 : 48;
            const gpu::float2 before_range = glass_range;
            const float from = visible.panes_from, to = visible.panes_to;
            glass_range = range_of_glass(from, to, glass_known ? std::optional(glass_range) : std::nullopt);
            b.range = glass_range;
            const int turns = glass_known ? 1 : 4;
            for (int i = 0; i < turns; ++i) {
                Target &before = glass_grid[glass_latest], &next = glass_grid[1 - glass_latest];
                if (before.use == Use::none) before.to(list, Use::compute_read);  // bound, though not read
                next.to(list, Use::compute_write);
                b.before = b.around = before.read;
                b.grid = next.write;
                b.before_range = i == 0 ? before_range : glass_range;
                b.turn = ++glass_turn;
                b.known = !glass_known ? 0 : same_view || i > 0 ? 3 : 1;
                dispatch(list, pipeline, b, kGlassAcross / 4, (kGlassDown + 3) / 4, kGlassSlices / 4);
                next.to(list, Use::compute_read);
                if (way.radiant) share_cells(list);
                glass_latest = 1 - glass_latest;
                glass_known = true;
            }
            if (way.radiant) {
                glass_shared.to(list, Use::compute_write);
                b.before = b.around = glass_grid[glass_latest].read;
                b.grid = glass_shared.write;
                AETHER_TRY(shared_view, rays->rt().view(share_light));
                b.scene = shared_view;
                dispatch(list, share_light, b, kGlassAcross / 4, (kGlassDown + 3) / 4, kGlassSlices / 4);
                glass_shared.to(list, Use::compute_read);
            }
            glass_of_live = way.live;
            glass_lit = way.radiant;
        }
        return {};
    }
    static void share_cells(CommandList& list) { list.barrier(Use::compute_write, Use::compute_read | Use::compute_write | Use::indirect_args); }  // of the GI

    // Surfaces that let light through, over each other into targets.layer. Needs the frame's depth, and the light in the air.
    Result<void> record_glass(CommandList& list, const Way& way, const gpu::Frame& frame, const Visible& visible, const gpu::Air& air, std::uint64_t update) {
        Targets& t = targets;
        AETHER_CHECK(need_layer(true));
        if (way.radiant && (!t.water_light[0].texture || (visible.water && !t.water))) {
            const std::uint32_t width = visible.water ? t.width : 1, height = visible.water ? t.height : 1;
            for (std::size_t i = 0; i < 2; ++i) {
                AETHER_TRY(light, make_target("light on water", Format::rgba16_float, width, height, TextureUsage::sampled | TextureUsage::storage));
                AETHER_TRY(mirrors, make_target("mirrored by water", Format::rg32_uint, width, height, TextureUsage::sampled | TextureUsage::storage));
                AETHER_TRY(lit, make_target("lamps in water", Format::rgba16_float, t.width, t.height, TextureUsage::sampled | TextureUsage::attachment | TextureUsage::storage));
                t.water_lit[i] = std::move(lit);
                t.water_light[i] = std::move(light);
                t.water_mirror[i] = std::move(mirrors);
            }
            t.water = visible.water;
            water_seen = mirror_seen = 0;
        }
        const bool open = !way.radiant && way.sees_sky;
        Target& around = around_of(way);
        AETHER_TRY(state, describe(sky_state));
        AETHER_TRY(lights, describe(light_buffer));
        AETHER_TRY(geometry_block, geometry_inputs(way, frame, visible));
        // A capture averages its frames, so there each asks anew.
        const bool remembered = way.radiant && way.live && !way.cut && !way.forget && water_of_live && water_seen + 1 == update;
        {
            const auto pass = list.pass("transparent");
            // What water remembers is of use if it is of the very picture before, in the same series.
            if (way.radiant) water_latest = 1 - water_latest;
            Target* const lit = way.radiant ? &t.water_lit[water_latest] : nullptr;
            Target& old_lit = way.radiant ? t.water_lit[1 - water_latest] : t.direct;
            const std::array read{composed(way.sky) ? &whole_target : &panorama_target, &map_target, &brdf_target, &air_target, &around, &t.direct, &t.indirect, &t.emissive};
            for (Target* r : read) r->to(list, Use::fragment_read);
            old_lit.to(list, Use::fragment_read);
            if (lit) lit->to(list, Use::color_target);
            if (way.shadows != Shadows::rays)
                for (Target* maps : {&sun_maps, &local_maps}) maps->to(list, Use::fragment_read);
            list.barrier(Use::compute_write | Use::accel_write, Use::fragment_read);
            t.depth.to(list, Use::depth_read | Use::fragment_read);  // water looks at what is below it
            t.layer.to(list, Use::color_target);
            t.nearest.to(list, Use::color_target);
            t.matt.to(list, Use::color_target);
            blocks::GlassInputs inputs{.geometry = geometry_block, .sky = way.sky, .air = air, .state = state, .lights = lights, .panorama = seen_sky(way.sky), .map = map_target.read,
                                             .brdf_table = brdf_target.read, .clamped = clamped_descriptor, .air_light = air_target.read, .around = around.read,
                                             .flags = way.radiant ? 1u : open ? 2u : 0u, .time = static_cast<float>(std::fmod(scene->seconds, kWavesRepeat)),
                                             .depth = t.depth.read, .direct = t.direct.read, .indirect = t.indirect.read, .emissive = t.emissive.read,
                                             .old_lit = old_lit.read, .range = glass_range, .remembers = remembered && light_calm >= 4 && way.shadows == Shadows::rays ? 1u : 0u};
            for (const Falls::Fall& fall : falls.nearest_first({frame.eye[0], frame.eye[1], frame.eye[2]}) | std::views::take(inputs.foot.size() / 2)) {
                inputs.foot[inputs.feet * 2] = four(fall.foot.a, fall.foam);
                inputs.foot[inputs.feet * 2 + 1] = four(fall.foot.b, fall.foot.height);
                ++inputs.feet;
            }
            // What water carries has moved on since the picture before, which history is taken from.
            const double before = way.moved == Since::extraction ? scene->previous_seconds : way.live && live.scene && !way.cut ? live.scene->seconds : scene->seconds;
            inputs.passed = static_cast<float>(std::clamp(scene->seconds - before, 0.0, 0.25));
            blocks::GlassRays by_rays{.inputs = inputs};
            blocks::GlassMaps by_maps{.inputs = inputs};
            if (way.shadows == Shadows::rays) {
                AETHER_TRY(scene_view, rays->rt().view());
                by_rays.scene = scene_view;
            } else {
                AETHER_TRY(views, describe(view_buffer));
                by_maps = {.inputs = inputs, .views = views, .sun_maps = sun_maps.read, .local_maps = local_maps.read, .compare = compare_descriptor,
                           .sun_views = shadows.sun_views, .enabled = way.shadows == Shadows::maps ? 1u : 0u};
            }
            std::vector<rhi::ColorAttachment> layers{{.texture = t.layer.texture}, {.texture = t.nearest.texture}, {.texture = t.matt.texture}};
            if (lit) layers.push_back({.texture = lit->texture});
            list.begin_rendering({.colors = layers, .depth = {.texture = t.depth.texture, .load = LoadOp::load, .read_only = true}});
            std::size_t bound_draw = ~std::size_t{0};
            const auto draw = [&](const Visible::Pane& pane, bool near_side) {
                const std::size_t which = (way.radiant ? 4u : 0u) + (pane.mirrored ? 2u : 0u) + (near_side ? 1u : 0u);
                if (which != std::exchange(bound_draw, which)) {
                    list.bind_pipeline(way.shadows == Shadows::rays ? glass_rays[which] : glass_maps[which]);
                    if (way.shadows == Shadows::rays) list.bind_block(0, by_rays);
                    else list.bind_block(0, by_maps);
                    list.set_index_buffer(indices);
                }
                list.draw_indexed({.index_count = pane.draw.index_count, .instance_count = 1, .first_index = pane.draw.first_index, .first_instance = pane.draw.first_instance});
            };
            for (const Visible::Pane& pane : visible.panes) {
                if (pane.both_sides) draw(pane, false);
                draw(pane, true);
            }
            list.end_rendering();
            for (Target* r : read) r->to(list, Use::compute_read);
            if (way.shadows != Shadows::rays)
                for (Target* maps : {&sun_maps, &local_maps}) maps->to(list, Use::compute_read);
            t.depth.to(list, Use::compute_read);
            t.nearest.to(list, Use::compute_read);
            t.matt.to(list, Use::compute_read);
        }
        if (!way.radiant) {
            t.layer.to(list, Use::compute_read);
            return {};
        }
        blocks::GlassGather b{.gi = gi->lookup(), .frame = frame, .air = air, .depth = t.depth.read, .clamped = clamped_descriptor, .before = around.read, .around = around.read,
                              .air_light = air_target.read, .nearest = t.nearest.read, .matt = t.matt.read, .layer = t.layer.write, .range = glass_range};
        const auto add = [&](std::string_view name, const Pipeline& pipeline, Extent groups) -> Result<void> {
            const auto pass = list.pass(name);
            t.layer.to(list, Use::compute_write);
            AETHER_TRY(scene_view, rays->rt().view(pipeline));
            b.scene = scene_view;
            dispatch(list, pipeline, b, groups.width, groups.height);
            share_cells(list);
            return {};
        };
        for (Target* old : {&t.water_light[1 - water_latest], &t.water_mirror[1 - water_latest]}) old->to(list, Use::compute_read);
        for (Target* now : {&t.water_light[water_latest], &t.water_mirror[water_latest]}) now->to(list, Use::compute_write);
        b.old_light = t.water_light[1 - water_latest].read, b.old_mirror = t.water_mirror[1 - water_latest].read;
        b.new_light = t.water_light[water_latest].write, b.new_mirror = t.water_mirror[water_latest].write;
        b.calm = !remembered ? 0 : light_calm < 30 ? 8 : 48;
        if (b.calm != 0 && mirror_seen != water_seen) b.calm += 256;
        if (visible.water) {
            b.calm += 512;
            water_seen = update;
        }
        water_of_live = way.live;
        AETHER_CHECK(add("light on glass", light_nearest, {(t.width + 15) / 16, (t.height + 15) / 16}));
        if (visible.water && way.shadows == Shadows::rays) {
            const auto pass = list.pass("lamps in water");
            AETHER_TRY(lamps_view, rays->rt().view(lamps_in_water));
            b.scene = lamps_view;
            t.layer.to(list, Use::compute_write);
            t.water_lit[water_latest].to(list, Use::compute_write);
            b.lit = t.water_lit[water_latest].write;
            b.lights = lights;
            dispatch(list, lamps_in_water, b, (t.width + 15) / 16, (t.height + 15) / 16);
            share_cells(list);
        }
        if (reflected.on()) {
            AETHER_CHECK(add("glass reflections", mirror, {(t.width + 7) / 8, (t.height + 7) / 8}));
            if (visible.water) mirror_seen = update;
        }
        t.layer.to(list, Use::compute_read);
        return {};
    }

    // How much nearby geometry hides. Needs the frame's depth, normals and motion.
    void record_occlusion(CommandList& list, const Way& way, const gpu::Frame& frame) {
        Targets& t = targets;
        const auto pass = list.pass("ambient occlusion");
        const OcclusionSteps& steps = occlusion_steps[marks_present];
        t.motion.to(list, Use::compute_read);
        const std::uint32_t gx = (t.width + 7) / 8, gy = (t.height + 7) / 8, group = 8 * kOcclusionBlock,
                            hx = (t.width + group - 1) / group, hy = (t.height + group - 1) / group;
        occlusion_known = occlusion_known && !way.cut && !way.exact_occlusion && occlusion_of_live == way.live && occlusion_radius == way.settings.occlusion_radius;
        blocks::Occlusion b{.frame = frame, .radius = way.settings.occlusion_radius, .depth = t.depth.read, .normal = t.normal.read, .motion = t.motion.read, .distances = t.distances.read,
                            .found = t.found.read, .corners = clamped_descriptor, .picked = t.distances.write, .albedo = t.albedo.read};
        if (!occlusion_known) occlusion_turn = 0;  // so that a capture can be repeated exactly
        // The first picture has nothing to go on, so it looks more often.
        const int turns = occlusion_known || way.exact_occlusion ? 1 : way.live ? 3 : 8;
        for (int i = 0; i < turns; ++i) {
            b.turn = ++occlusion_turn;
            b.has_history = occlusion_known ? 1 : 0;
            b.still = way.still || i > 0 ? 1 : 0;
            if (!way.exact_occlusion) {
                t.distances.to(list, Use::compute_write);
                dispatch(list, steps.pick, b, hx, hy);
                t.distances.to(list, Use::compute_read);
                t.raw_found.to(list, Use::compute_write);
                b.found = t.found.read;
                if (t.found.use == Use::none) t.found.to(list, Use::compute_read);  // bound, though not read
                b.target = t.raw_found.write;
                dispatch(list, steps.search, b, hx, hy);
                t.raw_found.to(list, Use::compute_read);
                t.found.to(list, Use::compute_write);
                b.found = t.raw_found.read;
                b.target = t.found.write;
                dispatch(list, steps.smooth, b, hx, hy);
                t.found.to(list, Use::compute_read);
                b.found = t.found.read;
            } else {
                for (Target* unused : {&t.distances, &t.found})
                    if (unused->use == Use::none) unused->to(list, Use::compute_read);
            }
            Target &before = t.occlusion[occlusion_latest], &next = t.occlusion[1 - occlusion_latest];
            if (before.use == Use::none) before.to(list, Use::compute_read);
            next.to(list, Use::compute_write);
            b.history = before.read;
            b.target = next.write;
            dispatch(list, way.exact_occlusion ? exact : steps.gather, b, gx, gy);
            next.to(list, Use::compute_read);
            occlusion_latest = 1 - occlusion_latest;
            occlusion_known = true;
        }
        occlusion_of_live = way.live;
        occlusion_radius = way.settings.occlusion_radius;
    }

    // How open to the sky what the frame shows is. Needs its depth and normals.
    Result<void> record_openness(CommandList& list, const gpu::Frame& frame) {
        const auto pass = list.pass("sky visibility");
        if (!openness_cells) {
            AETHER_TRY(made, device.create_buffer({.size = std::uint64_t{kOpennessCells} * 20, .label = "openness"}));
            openness_cells = std::move(made);
            openness_unknown = true;
        }
        std::uint32_t turns = 1;
        if (std::exchange(openness_unknown, false)) {
            list.barrier(Use::compute_read | Use::compute_write, Use::copy_write);
            list.fill_buffer(openness_cells, 0, std::uint64_t{kOpennessCells} * 20, 0);
            list.barrier(Use::copy_write, Use::compute_write);
            openness_turn = 0;
            turns = kFirstOpennessTurns;
        }
        // While things move, what was seen earlier counts for less.
        const std::uint32_t limit = openness_calm < 30 ? 1024 : 0xFFFFF;
        ++openness_calm;
        AETHER_TRY(solid, rays->rt().view());
        const bool alpha = (solid.flags & 4) != 0;
        AETHER_TRY(view, rays->rt().view(alpha ? wander_alpha.get() : PipelineHandle{}));
        AETHER_TRY(cells, describe(openness_cells));
        Target& out = targets.openness;
        const std::uint32_t width = (targets.width + kOpennessTile - 1) / kOpennessTile, height = (targets.height + kOpennessTile - 1) / kOpennessTile;
        blocks::Openness b{.scene = view, .frame = frame, .depth = targets.depth.read, .normal = targets.normal.read, .cells = cells, .target = out.write, .tiles = {width, height}, .limit = limit};
        for (std::uint32_t i = 0; i < turns; ++i) {
            b.turn = ++openness_turn;
            dispatch(list, alpha ? wander_alpha : wander_solid, b, (width + 7) / 8, (height + 7) / 8);
            list.barrier(Use::compute_write, Use::compute_write);
            dispatch(list, settle, b, kOpennessCells / 64, 1);
            list.barrier(Use::compute_write, Use::compute_write);
        }
        out.to(list, Use::compute_write);
        dispatch(list, spread, b, (width + 7) / 8, (height + 7) / 8);
        out.to(list, Use::compute_read);
        return {};
    }

    // Adds a picture drawn with fewer pixels than are shown to what `history` gathered, at the size shown.
    // `counts`: how many samples a history stands for that does not say so itself. `other`: a picture to mix in, by `toward`.
    void record_upscale(CommandList& list, const gpu::Frame& frame, Target& history, Target& next, bool has_history, bool still, float rescale, float least, float counts = 0, const Target* other = nullptr, float toward = 0) {
        const Extent s = targets.shown;
        targets.sum.to(list, Use::compute_read);
        if (!has_history) history.to(list, Use::compute_write);  // bound, though not read
        history.to(list, Use::compute_read);
        next.to(list, Use::compute_write);
        dispatch(list, upscale, blocks::Upscale{.drawn = {targets.width, targets.height}, .shown = {s.width, s.height}, .jitter = frame.jitter, .has_history = has_history ? 1u : 0u, .still = still ? 1u : 0u,
                                                .rescale = rescale, .least = least, .counts = counts, .toward = other != nullptr ? toward : 0, .current = targets.sum.read, .depth = targets.depth.read, .motion = targets.motion.read, .surface = targets.surface.read,
                                                .history = history.read, .other = other != nullptr ? other->read : history.read, .clamped = clamped_descriptor, .target = next.write,
                                                .reactive = reacts ? targets.reactive.read : targets.surface.read, .has_reactive = reacts ? 1u : 0u}, (s.width + 7) / 8, (s.height + 7) / 8);
        next.to(list, Use::compute_read);
    }

    // `size`: of the picture, and of the layer of unlit surfaces that covers some of it.
    void record_measure(CommandList& list, Target& picture, Extent size, float exposure, std::optional<Descriptor> over) {
        const auto pass = list.pass("exposure");
        picture.to(list, Use::compute_read);
        targets.grid.to(list, Use::compute_write);
        const bool backdrops = over && unlit->backdrops();
        dispatch(list, over ? measure_beside_unlit : measure, blocks::Display{.size = {size.width, size.height}, .to_nits = 1 / exposure, .covered = covers(over.has_value()), .backdrops = backdrops ? 1u : 0u, .source = picture.read,
                                              .albedo = targets.albedo.read, .depth = targets.depth.read, .emissive = targets.emissive.read, .target = targets.grid.write, .spread = picture.read, .surroundings = backdrops ? unlit->behind(list) : picture.read, .clamped = clamped_descriptor,
                                              .drawn = {targets.width, targets.height}, .unlit = over.value_or(picture.read)},
                 kGridWidth / 8, kGridHeight / 6);
    }

    // Text and menus, over targets.display at its size: after upscaling and tone mapping.
    Result<void> record_overlay(CommandList& list, const std::shared_ptr<const ui::Overlay>& over) {
        if (!over || over->quads.empty() || over->width != targets.shown.width || over->height != targets.shown.height) return {};
        const auto pass = list.pass("ui");
        AETHER_CHECK(overlay->prepare(list, over));
        targets.display.to(list, Use::color_target);
        list.begin_rendering({.colors = {{.texture = targets.display.texture, .load = LoadOp::load}}});
        overlay->draw(list);
        list.end_rendering();
        return {};
    }

    // From the finished light in `picture` to targets.display, and `over` it the layer of unlit surfaces. `middle`: stops from middle grey that a grey card is meant to have.
    void record_display(CommandList& list, const Settings& settings, Target& picture, float exposure, float middle, std::optional<Descriptor> over) {
        picture.to(list, Use::compute_read);
        const float bloom = lens->bloom_share(settings.bloom);
        const Lens::Layer& glow = lens->bloom();
        const float local = std::clamp(settings.local_exposure, 0.0f, 1.0f);
        if (bloom > 0 || local > 0) {
            const auto pass = list.pass("half size");  // for both
            lens->begin(list, picture.read, over, targets.gathers, over && unlit->backdrops() ? std::optional(unlit->behind(list)) : std::nullopt);
        }
        if (local > 0) {
            const auto pass = list.pass("local exposure");
            lens->look_around(list, settings.local_exposure_blur, settings.local_exposure_blur_width);
        }
        if (bloom > 0) {
            const auto pass = list.pass("bloom");
            lens->spread(list);
        }
        const auto pass = list.pass("tone map");
        targets.display.to(list, Use::compute_write);
        dispatch(list, over ? tone_map_with_unlit : tone_map, blocks::Display{.size = {targets.shown.width, targets.shown.height}, .to_nits = 1 / exposure, .gain = 1, .curve = settings.tone_curve == ToneCurve::filmic ? 1u : 0u,
                                                 .bloom = bloom, .local = local, .middle = middle, .spread_texel = {1 / static_cast<float>(glow.size[0]), 1 / static_cast<float>(glow.size[1])}, .cells_per_pixel = lens->cells_per_pixel(), .vignette = std::clamp(settings.vignette, 0.0f, 1.0f), .covered = covers(over.has_value()), .source = picture.read, .albedo = targets.albedo.read, .depth = targets.depth.read, .emissive = targets.emissive.read, .target = targets.display.write,
                                                 .spread = bloom > 0 ? glow.read : picture.read,
                                                 .surroundings = local > 0 ? lens->surroundings().read : picture.read, .clamped = clamped_descriptor,
                                                 .drawn = {targets.width, targets.height}, .unlit = over.value_or(picture.read)}, (targets.shown.width + 7) / 8, (targets.shown.height + 7) / 8);
    }

    // Copies a texture out and leaves it readable. The result is tightly packed.
    Result<Readback> record_readback(CommandList& list, Target& from, std::uint32_t width, std::uint32_t height) {
        const std::uint32_t pitch = copy_row_pitch(from.format, width);
        AETHER_TRY(buffer, device.create_buffer({.size = std::uint64_t{pitch} * height, .memory = MemoryType::readback, .category = MemoryCategory::staging, .label = "readback"}));
        from.to(list, Use::copy_read);
        list.copy_texture_to_buffer(from.texture, 0, 0, buffer, 0);
        return Readback{std::move(buffer), pitch, width * bytes_per_pixel(from.format), height};
    }
    Result<std::vector<std::byte>> read(const Readback& r) {
        AETHER_TRY(mapped, device.map(r.buffer));
        std::vector<std::byte> out(std::size_t{r.row} * r.height);
        for (std::size_t y = 0; y < r.height; ++y) std::memcpy(out.data() + y * r.row, mapped.data() + y * r.pitch, r.row);
        return out;
    }
    static std::vector<float> as_floats(const std::vector<std::byte>& bytes) {
        std::vector<float> out(bytes.size() / sizeof(float));
        std::memcpy(out.data(), bytes.data(), out.size() * sizeof(float));
        return out;
    }

    // The EV100 that shows the picture's typical light as middle grey, or at night darker. brighter: by so many stops, for what the vignette takes.
    Result<std::optional<float>> read_ev100(const Readback& grid, float night, float brighter) {
        AETHER_TRY(bytes, read(grid));
        std::optional<float> out = metering::ev100_of(as_floats(bytes), night);
        if (out) *out -= brighter;
        return out;
    }
    static float through_lens(const Settings& s) { return metering::kThroughLens * std::clamp(s.vignette, 0.0f, 1.0f); }

    // Uploads and computes what frames of this scene need and is not there yet. While `live`, large meshes may appear in the rays'
    // scene some frames later.
    Result<Submission> prepare(const std::shared_ptr<const RenderScene>& next, const RenderCamera& camera, std::uint32_t width, std::uint32_t height,
                               const Way& way, bool is_live) {
        const Shadows how = way.shadows;
        const bool radiant = way.radiant, traces = how == Shadows::rays || radiant || way.sees_sky;
        const gpu::Sky& sky = way.sky;
        if (radiant) openness_unknown = true;  // changes are not followed meanwhile
        const auto had_tables = tables_ready;
        const auto prepared = [&]() -> Result<Submission> {
            if (traces) AETHER_CHECK(need_rays());
            if (radiant) {
                AETHER_CHECK(need_radiance(width, height, way.settings));
            } else if (gi || rt_sky_ready) {
                drop_radiance();
            }
            // A capture needs all textures and all geometry at once, and so does the first picture of a world: surfaces are mostly white without
            // their textures, and lamps shine through walls that come some pictures later. Exposure would be measured on that.
            const bool whole = !is_live || way.forget;
            const bool from_host = way.painted != nullptr;
            if (whole) AETHER_CHECK(load_textures(*next, from_host, is_live ? std::optional(std::chrono::steady_clock::now() + kLongestWait) : std::nullopt));
            AETHER_TRY(list, device.begin_commands(QueueType::graphics, "prepare"));
            if (is_live) AETHER_CHECK(prepare_textures(list, *next, from_host));
            tell_rays_of_textures();
            // Without a computed sky, those that are there will do.
            AETHER_CHECK(prepare_tables(list, sky.kind == 2 ? sky.haze : tables_ready.value_or(0)));
            if (composed(sky)) {
                AETHER_CHECK(need_clouds());
                clouds->prepare(list);
            }
            if (clouds && sky.cover <= 0) clouds->forget(true);
            sky_picture = next->sky.kind == RenderSky::Kind::picture ? next->sky.picture : nullptr;
            AETHER_CHECK(prepare_sky(list, sky, way.place, is_live && !way.cut && !way.forget));
            const bool raster = way.raster_meshes();
            if (raster) {
                AETHER_CHECK(prepare_geometry(list, next->meshes, ahead));
            } else if (!next->figures.empty() && scene != next) {
                // Rays build from the scene's CPU meshes. Only skinning reads the shared vertex buffers.
                // Include hidden parts too: a figure's joint jobs can still reference them.
                std::vector<std::shared_ptr<const Mesh>> skin;
                for (const RenderFigure& f : next->figures)
                    for (const RenderFigure::Part& p : f.parts) skin.push_back(next->meshes[p.mesh]);
                AETHER_CHECK(prepare_geometry(list, skin, {}));
            }
            if (rays) {  // ray uploads have their own staging budget; only wait for raster when both are needed
                std::vector<std::shared_ptr<const Mesh>> whole_ones;
                for (const auto& mesh : ahead)
                    if (!raster || meshes.at(mesh->id()).complete()) whole_ones.push_back(mesh);
                rays->set_ahead(std::move(whole_ones));
            }
            AETHER_CHECK(prepare_scene(list, next, way.moved, raster));
            if (raster) AETHER_CHECK(prepare_materials());
            if (!panes.empty()) AETHER_CHECK(need_glass(way));
            if (Specks::any_matt(*next) || !next->mists.empty()) AETHER_CHECK(need_around(way));
            if (how != Shadows::rays) AETHER_CHECK(prepare_shadows(list, how == Shadows::maps, camera, static_cast<float>(width) / static_cast<float>(height)));
            // In radiance mode every frame updates the rays' scene, see record_frame.
            if (traces && (!radiant || whole) && !rays->holds(next)) {
                const auto pass = list.pass("acceleration structures");
                do {
                    AETHER_TRY(changed, rays->update(list, next, *posed, kMaxLights, false));
                    if (changed.all_changed) openness_unknown = true;
                    for (const radiance::RtChange& c : changed.changes)
                        if (c.kind != radiance::RtChangeKind::light) openness_calm = 0;
                } while (rays->waiting() && whole);
            }
            // After that update, so that the one in record_frame tells the GI of the new sky.
            if (radiant) AETHER_CHECK(record_rt_sky(list, sky));
            return device.submit(std::move(list));
        }();
        if (prepared) return *prepared;
        tables_ready = had_tables;
        drop_sky();
        forget();
        return fail(prepared.error());
    }

    // Nothing recorded has happened, so nothing may count as ready.
    void forget() {
        meshes.clear();
        vertex_capacity = index_capacity = 0;
        level_room = {};
        reserved_for = 0;
        reserve_refused = false;
        if (posed) posed->forget();
        scene = described = nullptr;
        targets = {};
        live = {};
        reflected.reset();
        gi.reset();
        rays.reset();
        clouds.reset();
        assets.reset();
        host_pictures.clear();
        bound.clear();
        rt_sky_target = {};
        rt_sky_ready.reset();
        sun_maps = {};
        local_maps = {};
        sun_layers = local_layers = 0;
    }

    // The EV100 that metering suggests. Measures one frame, and again if the first guess was so far off that stored values
    // were clipped or coarse. Nothing if all is black.
    Result<std::optional<float>> meter(const Way& way, const RenderCamera& camera, const Visible& visible, float night, float brighter) {
        std::optional<float> found;
        float ev100 = kGuess;
        for (int attempt = 0; attempt < 3; ++attempt) {
            AETHER_TRY(list, device.begin_commands(QueueType::graphics, "exposure"));
            const gpu::Frame frame = frame_of(camera, 0, exposure_scale(ev100), true);
            AETHER_CHECK(record_frame(list, way, frame, visible));
            record_measure(list, targets.sum, {targets.width, targets.height}, exposure_scale(ev100), visible.unlit.any() ? std::optional(unlit->drawn()) : std::nullopt);
            AETHER_TRY(grid, record_readback(list, targets.grid, kGridWidth, kGridHeight));
            AETHER_TRY(submission, device.submit(std::move(list)));
            AETHER_CHECK(device.wait(submission));
            AETHER_TRY(measured, read_ev100(grid, night, brighter));
            if (!measured) break;
            found = measured;
            const float before = std::exchange(ev100, *measured);
            if (std::fabs(ev100 - before) < kCoarse) break;
        }
        return found;
    }

    Result<Shadows> shadows_for(const Settings& settings) const {
        const auto& ink = settings.stylized;
        if (ink.enabled) {
            const auto in = [](float value, float top) { return value >= 0 && value <= top; };
            const auto color = [&](const auto& rgb) { return std::ranges::all_of(rgb, [&](float x) { return in(x, 2); }); };
            if (ink.bands < 2 || ink.bands > 8 || !color(ink.shadow_color) || !color(ink.haze_color) ||
                !in(ink.shadow_strength, 1) || !in(ink.bounce_strength, 2) || !in(ink.bounce_saturation, 2) ||
                !in(ink.highlight_softness, 1) || !in(ink.haze, 1) || !in(ink.reflection_detail, 1) || !in(ink.spill, 3))
                return fail(ErrorCode::invalid_value, "stylized lighting setting outside its range", "stylized");
        }
        if (settings.shadows == Shadows::rays && !direct_solid)
            return fail(ErrorCode::capability_missing, "this GPU has no ray queries, which shadows=rays needs", "shadows");
        return settings.shadows != Shadows::automatic ? settings.shadows : direct_solid ? Shadows::rays : Shadows::maps;
    }

    bool sees_sky(const Way& way, const RenderScene& s) const {
        return way.settings.sky_visibility && !way.radiant && wander_solid && way.sky.kind != 0 && !s.instances.empty();
    }

    Result<bool> radiance_for(const Settings& settings, const RenderScene& s, const RenderCamera& camera) const {
        if (settings.mode != Mode::radiance) return false;
        if (!direct_solid) return fail(ErrorCode::capability_missing, "this GPU has no ray queries, which radiance mode needs", "mode");
        if (camera.orthographic) return fail(ErrorCode::invalid_value, "radiance mode needs a perspective camera", "mode");
        return !s.instances.empty();  // nothing to light
    }

    Result<RenderResult> render(const RenderRequest& request);

    // ---- live pictures

    struct Pending { Submission done; std::uint64_t number = 0; std::optional<Readback> grid; std::shared_ptr<Readback> picture, linear; float night = 0, brighter = 0; };
    struct Live {
        std::uint64_t number = 0;  // of the next picture
        std::uint32_t still = 0;
        std::array<Target, 2> history;
        std::size_t latest = 0;
        UpscalerHandle scaler;    // MetalFX's, kept even when a settled host uses only our accumulation
        Target moving;            // what it made
        bool alone = false;       // that was the last picture
        std::uint32_t warms = 0;  // pictures until it may be shown
        std::uint32_t fades = 0;  // pictures until only it is shown
        std::uint32_t hidden = 0; // consecutive stable host pictures after the handoff to our own history, capped at kWarms
        std::shared_ptr<const RenderScene> scene;  // of the last picture, with its camera, settings and exposure
        RenderCamera camera;
        Extent projection{};
        Settings settings;
        std::optional<float> ev100, measured;  // without compensation
        std::uint64_t counts_from = 0;         // the first picture whose measurement says something about what is there now
        bool used_to = false;                  // ev100 comes from such a measurement
        bool skipped_meter = false;            // the last picture went straight to a fixed-exposure host
        std::optional<float> night;            // see night_of; it changes within a second
        float stored_exposure = 1;
        std::unordered_map<EntityId, Mat4> shown;  // where everything was in it
        void remember(const RenderScene& s) {
            shown.clear();
            for (const RenderInstance& i : s.instances) shown.emplace(i.entity, i.transform);
        }
        std::size_t meshes_named = 0;              // by its scene, before levels of detail were chosen
        std::deque<Pending> running;
        std::vector<std::shared_ptr<Readback>> pool, linear_pool;
    } live;

    Result<void> collect(LiveResult& out);
    Result<LiveResult> draw_live(const LiveRequest& request, std::optional<SwapchainHandle> onto);
    Result<LiveResult> finish_live();
};

Result<void> Renderer::Impl::collect(LiveResult& out) {
    Pending p = std::move(live.running.front());
    live.running.pop_front();
    AETHER_CHECK(device.wait(p.done));
    if (p.grid && p.number >= live.counts_from) {
        AETHER_TRY(measured, read_ev100(*p.grid, p.night, p.brighter));
        if (measured) live.measured = measured;
    }
    if (const auto timings = device.timings(p.done)) {
        double end = 0;
        for (const PassTiming& t : *timings)
            if (t.measured) end = std::max(end, t.start_ms + t.duration_ms);
        if (end > 0) out.gpu_ms.push_back(end);
    }
    if (p.picture) {
        AETHER_TRY(mapped, device.map(p.picture->buffer));
        out.pictures.push_back({.number = p.number, .width = p.picture->row / 4, .height = p.picture->height, .pitch = p.picture->pitch, .rgba = mapped, .owner = p.picture});
        if (p.linear) {
            AETHER_TRY(linear, device.map(p.linear->buffer));
            out.pictures.back().not_finite = count_not_finite(linear, out.pictures.back().width, p.linear->height, p.linear->pitch, p.linear->row);
        }
    }
    return {};
}

Result<LiveResult> Renderer::Impl::finish_live() {
    LiveResult out;
    while (!live.running.empty()) AETHER_CHECK(collect(out));
    live = {};
    return out;
}

Result<LiveResult> Renderer::Impl::draw_live(const LiveRequest& request, std::optional<SwapchainHandle> onto) {
    if (!request.scene) return fail(ErrorCode::invalid_value, "there is no scene");
    if (request.width == 0 || request.height == 0 || request.width > kMaxImageSize || request.height > kMaxImageSize)
        return fail(ErrorCode::invalid_value, std::format("an image is 1 to {} pixels wide and high", kMaxImageSize), "width");
    LiveResult out;
    AETHER_TRY(wanted, shadows_for(request.settings));
    out.shadows = wanted;
    Way way{.settings = request.settings, .shadows = request.scene->instances.empty() ? Shadows::off : wanted, .sky = make_sky(*request.scene, request.settings), .air = make_air(*request.scene, request.settings),
            .place = Clouds::place_of(column(request.camera.transform, 3), request.scene->seconds)};
    AETHER_TRY(radiant, radiance_for(request.settings, *request.scene, request.camera));
    way.radiant = radiant;
    way.painted = request.painted ? &*request.painted : nullptr;
    out.sky_visibility = way.sees_sky = sees_sky(way, *request.scene);
    while (live.running.size() >= 2 || (!live.running.empty() && device.finished(live.running.front().done))) AETHER_CHECK(collect(out));

    const Extent shown{request.width, request.height}, drawn = drawn_size(request.settings, shown);
    const Extent projection = request.painted && request.painted->drawn_aspect ? drawn : shown;
    const bool other_world = lit_world != request.scene->world;
    const bool other_size = Extent{targets.width, targets.height} != drawn || targets.shown != shown || live.projection != projection;
    // Light that was switched off fades from what the world remembers. Its last thousandths are too little to see, until a fixed exposure opens
    // by stops in the same picture: then a day that is over stays white for seconds. What was gathered for other eyes is of no use to these.
    const bool other_eyes = request.ev100 && live.ev100 && *live.ev100 - *request.ev100 >= kCoarse;
    // Changing the reflection plan or the GI capacity can retire textures
    // still named by a queued frame. Finish those frames before rebuilding.
    const auto& style = request.settings.stylized;
    const bool new_spill = live.scene && style.enabled && style.spill != live.settings.stylized.spill;
    const bool restyled = live.scene && (style.enabled != live.settings.stylized.enabled ||
                            (style.enabled && (style.reflection_detail != live.settings.stylized.reflection_detail ||
                             request.settings.reflections != live.settings.reflections)));
    const bool anew = request.cut || restyled || other_world || other_eyes || other_size || live.scene == nullptr || !live.history[0].texture;
    if (anew) {
        while (!live.running.empty()) AETHER_CHECK(collect(out));
        const std::uint64_t number = request.cut || other_size ? 0 : live.number;  // a video of a scene that is replaced goes on
        live = {};
        live.number = number;
    }
    const bool skip_meter = request.linear && request.target && request.ev100 && !onto && !request.read_back;
    AETHER_CHECK(prepare_targets(drawn, shown, false, !skip_meter));
    if (anew) {
        for (Target& t : live.history) {
            // 16 bits are not enough: what each picture adds to a long average is less than their rounding error.
            AETHER_TRY(made, make_target("history", Format::rgba32_float, request.width, request.height, TextureUsage::sampled | TextureUsage::storage));
            t = std::move(made);
        }
    }
    bool joins = false;
    if (scaled() && !live.scaler) {
        // A cut waits for the scaler, so that the same pictures come out every time. Else our own upscaler draws meanwhile.
        live.scaler = metalfx.scaler(drawn, shown, request.cut ? MetalFx::Need::now : live.number >= kSteady ? MetalFx::Need::soon : MetalFx::Need::if_made);
        if (live.scaler) {
            joins = true;
            if (!anew) live.warms = kWarms;
            AETHER_TRY(made, make_target("moving picture", Format::rgba16_float, shown.width, shown.height, TextureUsage::sampled | TextureUsage::storage | TextureUsage::attachment));
            live.moving = std::move(made);
        }
    }
    const LevelView eye = level_view(request.camera, request.height);
    // A world that begins has everything at once, as a capture does: its first picture, and until all that it named when it
    // was new has been read. After that what is new comes when the GPU has it.
    Staging staging{.on_time = request.seconds <= 1.25f / 60};
    const bool traces = way.shadows == Shadows::rays || way.radiant || way.sees_sky;
    staging.ready = [&](const Mesh& mesh) {
        if (!way.raster_meshes()) return rays && rays->built(mesh);
        const auto at = meshes.find(mesh.id());
        return at != meshes.end() && at->second.complete() && (!rays || !traces || rays->built(mesh));
    };
    const std::shared_ptr<const RenderScene> chosen = levels.choose(request.scene, {&eye, 1}, request.settings.geometry_error_pixels, true, anew || !beginning.whole ? nullptr : &staging);
    ahead = std::move(staging.ahead);
    if (way.raster_meshes()) {
        reserve_geometry(*request.scene, request.settings.geometry_error_pixels);
        // On returning from a host, recover previous transforms for motion even if the scene pointer is unchanged.
        if (live.scene && live.shown.empty()) live.remember(*live.scene);
    } else if (raster_scene) {
        reserved_vertices = reserved_indices = reserved_for = 0;
        level_room = {};
    }
    arriving = staging.waiting;
    const RenderCamera& now = request.camera;
    const RenderCamera before = anew ? now : live.camera;
    const bool same_view = before.transform == now.transform && before.orthographic == now.orthographic && before.fov_y == now.fov_y &&
                           before.ortho_height == now.ortho_height && before.near_plane == now.near_plane && before.far_plane == now.far_plane;

    way.cut = anew;
    way.live = true;
    way.moved = Since::last_picture;
    way.forget = other_world;
    way.relight = other_eyes || restyled || new_spill;
    if (other_world) beginning = {.whole = false, .known = false, .spreads = way.radiant || way.sees_sky ? kSpreads : 0};
    if (other_world) openness_unknown = true;
    const std::uint64_t sky_before = sky_version;
    AETHER_CHECK(prepare(chosen, now, drawn.width, drawn.height, way, true));
    const bool new_look = std::exchange(look_changed, false);  // textures arrive after the scene that names them
    const bool still = !anew && same_view && live.scene == chosen && live.settings == request.settings && !new_look &&
                       sky_version == sky_before &&  // it may still follow a sun that has come to rest
                       (!request.painted || request.painted->still);
    way.still = still;
    const Rest& rest = way.radiant ? kRestOfGi : way.sees_sky ? kRestOfOpenness : kRestOfTheOthers;
    Visible visible;
    if (!request.painted) {
        AETHER_TRY(seen, visible_in(now, request.width, request.height));
        visible = std::move(seen);
    }

    const float compensation = request.settings.exposure_compensation, night = night_of(*request.scene, now), seconds = std::max(request.seconds, 0.0f), brighter = through_lens(request.settings);
    live.night = std::clamp(night, live.night.value_or(night) - seconds, live.night.value_or(night) + seconds);
    // A picture is shown with the exposure that belongs to it after a cut, and also when something is in it only now that the world named when it
    // was new: that is no light that changed, for eyes to get used to. A black picture has none, so whatever is lit first gives it.
    const bool arrived = !beginning.whole && live.scene != nullptr && (new_look || request.scene->meshes.size() != live.meshes_named);
    if (arrived) beginning.spreads = kSpreads;
    const bool first_light = live.measured && !live.used_to && std::fabs(*live.measured - *live.ev100) >= kCoarse;
    if (request.ev100) {
        live.ev100 = *request.ev100;
        if (skip_meter) {
            // An older measurement may still be in flight. On return to automatic exposure, meter the current view.
            live.measured.reset();
            live.counts_from = live.number + 1;
            live.used_to = false;
        }
    } else if (!live.ev100 || live.skipped_meter || arrived || first_light) {
        AETHER_TRY(metered, meter(way, now, visible, night, brighter));
        live.ev100 = metered.value_or(live.ev100.value_or(kGuess));
        live.measured.reset();
        live.counts_from = live.number;
        live.used_to = first_light;  // that is done once
    } else if (live.measured) {
        // While light spreads, exposure does not slow down before it is there, or it would stay behind for seconds.
        const float way_to = *live.measured - *live.ev100;
        live.ev100 = !live.used_to ? *live.measured
                     : beginning.whole && beginning.spreads == 0 ? adapted_ev100(*live.ev100, *live.measured, seconds)
                                                                 : *live.ev100 + std::clamp(way_to, -kToDark * seconds, kToLight * seconds);
        live.used_to = true;
    }
    // Lamps shine through what is not in the scene for rays yet, so such a picture says nothing.
    if (beginning.spreads > 0 && rays && rays->waiting()) {
        live.measured.reset();
        live.counts_from = live.number + 1;
        live.used_to = false;
    }
    beginning.spreads -= std::min(beginning.spreads, 1u);
    if (!beginning.known) {  // a model that was awaited brings the names of its textures along
        for (const TextureModel& t : request.scene->textures) beginning.textures.insert(t.handle);
        beginning.known = !request.scene->awaits;
    }
    if (!beginning.whole) {
        beginning.whole = beginning.known && !(loading() && std::ranges::any_of(beginning.textures, [&](std::uint64_t t) { return assets->model(assets::AssetHandle{t}).placeholder; }));
        if (beginning.whole) beginning.textures.clear();
    }
    out.ev100 = *live.ev100 - compensation;
    const float exposure = exposure_scale(out.ev100);

    // Match the projection that produced the depth. Even a fraction of a pixel
    // can put a shadow ray behind the surface it is supposed to leave.
    const auto index = static_cast<std::uint32_t>(live.number % 4096) + 1;
    gpu::Frame frame = request.painted && request.painted->drawn_aspect
        ? make_frame(now, drawn.width, drawn.height, request.painted->jitter, exposure, index, light_count)
        : frame_of(now, index, exposure, still, request.painted ? &request.painted->jitter : nullptr);
    frame.previous_clip_from_world = clip_from_world(before, before.transform, projection.width, projection.height);

    std::optional<TextureHandle> back;
    if (onto) {
        AETHER_TRY(image, device.acquire(*onto));
        back = image;
    } else if (request.target) {
        back = *request.target;
    }
    AETHER_TRY(list, device.begin_commands(QueueType::graphics, "live"));
    // At rest our accumulator first takes a full MetalFX result as its seed.
    // Only after that handoff and another warm-up interval of stable host
    // pictures can we stop updating the now invisible second history. Short
    // pauses, streaming, exposure changes and transitions keep both running.
    const bool resting = still && live.still + 1 >= kRestsAfter;
    const bool stable = live.scaler && !joins && resting && !live.alone && live.warms == 0 && live.fades == kFades &&
                        request.painted && request.linear && request.target && request.ev100 && live.stored_exposure == exposure &&
                        beginning.whole && !arriving && !loading() && (!rays || !rays->waiting());
    const bool was_paused = live.hidden == kWarms;
    live.hidden = stable ? std::min(live.hidden + 1, kWarms) : 0;
    const bool paused = live.hidden == kWarms;
    if (was_paused && !paused) {
        // Reproject the up-to-date host history immediately. Reset the stale
        // scaler, warm it unseen and fade to it as for a late scaler join.
        joins = true;
        live.warms = kWakeFrames;
    }
    const bool alone = live.scaler && live.warms == 0 && !resting && live.fades <= 1;
    way.specks_later = alone && !visible.unlit.any();  // what lies over the picture could not lie before those
    AETHER_CHECK(record_frame(list, way, frame, visible, false));
    const std::uint32_t gx = (request.width + 7) / 8, gy = (request.height + 7) / 8;
    Target &history = live.history[live.latest], &next = live.history[1 - live.latest];
    const float least = still ? least_weight(live.still + 1, rest, share()) : 0.0f;
    Target* picture = &next;
    if (live.scaler && !paused) {
        const auto pass = list.pass("upscale");
        for (Target* t : {&targets.sum, &targets.depth, &targets.motion}) t->to(list, Use::compute_read);
        live.moving.to(list, Use::compute_write);
        list.upscale(live.scaler, {.color = targets.sum.texture, .depth = targets.depth.texture, .motion = targets.motion.texture, .output = live.moving.texture, .jitter = frame.jitter, .reset = joins});
        live.moving.to(list, Use::compute_read);
        const float rescale = exposure / live.stored_exposure;
        if (live.warms > 0 || resting) {
            if (live.alone) record_upscale(list, frame, live.moving, next, true, still, 1, least, kMetalFxCounts);
            else record_upscale(list, frame, history, next, true, still, rescale, least);
            live.warms -= std::min(live.warms, 1u);
            live.fades = kFades;
        } else if (live.fades > 1) {
            record_upscale(list, frame, history, next, true, still, rescale, least, 0, &live.moving, 1 / static_cast<float>(live.fades--));
        } else {
            picture = &live.moving;
        }
        live.alone = alone;
    } else if (scaled()) {
        const auto pass = list.pass("upscale");
        record_upscale(list, frame, history, next, !anew, still, exposure / live.stored_exposure, least);
    } else {
        const auto pass = list.pass("temporal");
        targets.sum.to(list, Use::compute_read);
        if (anew) history.to(list, Use::compute_write);  // bound, though not read
        history.to(list, Use::compute_read);
        next.to(list, Use::compute_write);
        dispatch(list, temporal, blocks::Temporal{.frame = frame, .has_history = anew ? 0u : 1u, .still = still ? 1u : 0u, .rescale = exposure / live.stored_exposure, .least = least,
                                                  .current = targets.sum.read, .depth = targets.depth.read, .motion = targets.motion.read, .surface = targets.surface.read, .history = history.read,
                                                  .clamped = clamped_descriptor, .target = next.write, .reactive = reacts ? targets.reactive.read : targets.surface.read, .has_reactive = reacts ? 1u : 0u}, gx, gy);
        next.to(list, Use::compute_read);
    }
    if (way.specks_later && specks->any()) AETHER_CHECK(record_specks_over(list, frame, *picture, shown));
    const std::optional<Descriptor> over = settle_unlit(list, visible, frame, anew, still, least);
    if (!over) unlit->rest();
    if (!skip_meter) record_measure(list, *picture, shown, exposure, over);
    if (request.linear && back) {
        const auto pass = list.pass("window");
        picture->to(list, Use::fragment_read);
        list.barrier(*back, Use::none, Use::color_target);
        list.begin_rendering({.colors = {{.texture = *back}}});
        list.bind_pipeline(present_light);
        list.bind_block(0, blocks::Present{.picture = picture->read, .size = {request.width, request.height}});
        list.draw({.vertex_count = 3});
        list.end_rendering();
        list.barrier(*back, Use::color_target, Use::fragment_read);
    }
    // LivePicture is always sRGB. A linear target and a simultaneous picture request need both outputs.
    if (!request.linear || !back || request.read_back) {
        record_display(list, request.settings, *picture, exposure, compensation + (request.ev100 ? 0 : brighter + metering::meant(*live.ev100 + brighter, *live.night)), over);
        AETHER_CHECK(record_overlay(list, request.overlay));
    }
    if (back && !request.linear) {
        const auto pass = list.pass("window");
        targets.display.to(list, Use::fragment_read);
        list.barrier(*back, Use::none, Use::color_target);
        list.begin_rendering({.colors = {{.texture = *back}}});
        list.bind_pipeline(present);
        list.bind_block(0, blocks::Present{.picture = targets.display.read, .size = {request.width, request.height}});
        list.draw({.vertex_count = 3});
        list.end_rendering();
        list.barrier(*back, Use::color_target, onto ? Use::present : Use::fragment_read);
    }
    Pending pending{.done = {}, .number = live.number, .grid = {}, .picture = {}, .night = night, .brighter = brighter};
    if (!skip_meter) {
        AETHER_TRY(grid, record_readback(list, targets.grid, kGridWidth, kGridHeight));
        pending.grid = std::move(grid);
    }
    if (request.read_back) {
        // Buffers that nobody looks at any more are used again: a new one costs the system 8 MB of fresh pages at 1080p.
        const auto unused = std::ranges::find_if(live.pool, [](const auto& r) { return r.use_count() == 1; });
        if (unused == live.pool.end()) {
            AETHER_TRY(made, record_readback(list, targets.display, request.width, request.height));
            live.pool.push_back(std::make_shared<Readback>(std::move(made)));
            pending.picture = live.pool.back();
        } else {
            targets.display.to(list, Use::copy_read);
            list.copy_texture_to_buffer(targets.display.texture, 0, 0, (*unused)->buffer, 0);
            pending.picture = *unused;
        }
        if (request.count_not_finite) {
            const std::uint32_t pitch = copy_row_pitch(picture->format, shown.width);
            const auto spare = std::ranges::find_if(live.linear_pool, [&](const auto& r) { return r.use_count() == 1 && r->pitch == pitch && r->height == shown.height; });
            if (spare == live.linear_pool.end()) {
                std::erase_if(live.linear_pool, [](const auto& r) { return r.use_count() == 1; });  // of another size
                AETHER_TRY(made, record_readback(list, *picture, shown.width, shown.height));
                live.linear_pool.push_back(std::make_shared<Readback>(std::move(made)));
                pending.linear = live.linear_pool.back();
            } else {
                picture->to(list, Use::copy_read);
                list.copy_texture_to_buffer(picture->texture, 0, 0, (*spare)->buffer, 0);
                pending.linear = *spare;
            }
        }
    }
    auto submitted = device.submit(std::move(list));
    if (!submitted && live.scaler && !paused) {
        // Whatever MetalFX has, it would have it again: the picture is drawn once more, without it.
        metalfx.give_up(submitted.error().empty() ? "it failed" : submitted.error().front().message);
        while (!live.running.empty()) AETHER_CHECK(collect(out));
        forget();
        AETHER_TRY(again, draw_live(request, onto));
        again.pictures.insert(again.pictures.begin(), std::make_move_iterator(out.pictures.begin()), std::make_move_iterator(out.pictures.end()));
        again.gpu_ms.insert(again.gpu_ms.begin(), out.gpu_ms.begin(), out.gpu_ms.end());
        return again;
    }
    AETHER_TRY(submission, std::move(submitted));
    pending.done = out.done = submission;
    live.running.push_back(std::move(pending));
    if (onto) AETHER_CHECK(device.present(*onto));

    lit_world = request.scene->world;
    live.latest = 1 - live.latest;
    live.stored_exposure = exposure;
    live.skipped_meter = skip_meter;
    live.still = still ? live.still + 1 : 0;
    if (!way.raster_meshes()) live.shown.clear();  // motion already comes from the host
    else if (live.scene != chosen) live.remember(*chosen);
    live.scene = chosen;
    live.meshes_named = request.scene->meshes.size();
    live.camera = now;
    live.projection = projection;
    live.settings = request.settings;
    out.number = live.number++;
    out.whole = beginning.whole;
    out.missing = std::exchange(missing, {});
    out.still = live.still;
    out.upscaler = !scaled() ? Upscaler::none : live.scaler && !paused && live.warms == 0 ? Upscaler::metalfx : Upscaler::own;
    if (scaled()) out.upscaler_problem = metalfx.problem();
    out.settled = static_cast<float>(live.still) * share() >= static_cast<float>(rest.frames) && !loading() && !arriving && (request.ev100 || !live.measured || (std::fabs(*live.measured - *live.ev100) < 0.01f && live.night == night));  // not measured: all is black, and the exposure stays
    return out;
}

Result<RenderResult> Renderer::Impl::render(const RenderRequest& request) {
    if (!request.scene) return fail(ErrorCode::invalid_value, "there is no scene");
    if (request.width == 0 || request.height == 0 || request.width > kMaxImageSize || request.height > kMaxImageSize)
        return fail(ErrorCode::invalid_value, std::format("an image is 1 to {} pixels wide and high", kMaxImageSize), "width");
    if (request.frames == 0 || request.frames > kMaxFrames) return fail(ErrorCode::invalid_value, std::format("frames is 1 to {}", kMaxFrames), "frames");
    RenderResult out;
    if (request.overlay && (request.overlay->width != request.width || request.overlay->height != request.height))
        out.warnings.push_back("the ui was made for another size than the image and is left out");
    AETHER_TRY(wanted, shadows_for(request.settings));
    out.shadows = wanted;
    // Without meshes nothing casts a shadow, and an acceleration structure cannot be empty.
    Way way{.settings = request.settings, .shadows = request.scene->instances.empty() ? Shadows::off : out.shadows, .sky = make_sky(*request.scene, request.settings), .air = make_air(*request.scene, request.settings, request.without_air),
            .place = Clouds::place_of(column(request.camera.transform, 3), request.scene->seconds)};
    AETHER_TRY(radiant, radiance_for(request.settings, *request.scene, request.camera));
    way.radiant = radiant;
    way.exact_occlusion = request.exact_occlusion;
    way.without_air = request.without_air;
    way.shows_indirect = std::ranges::contains(request.buffers, Buffer::indirect) || std::ranges::contains(request.buffers, Buffer::occlusion);
    out.sky_visibility = way.sees_sky = sees_sky(way, *request.scene);
    lit_world.reset();  // whatever comes of it, the caches no longer hold what they held
    const auto start_anew = [this] {  // so that a capture does not depend on those before
        openness_unknown = true;
        lamps_unknown = true;
        occlusion_known = glass_known = false;
        if (clouds) clouds->forget();
        local_air->forget();
    };
    start_anew();
    RenderCamera camera = request.camera;
    camera.previous_transform = camera.transform;
    const Extent shown{request.width, request.height}, drawn = drawn_size(request.settings, shown);
    AETHER_CHECK(prepare_targets(drawn, shown, drawn == shown));
    std::array<Target, 2> larger;  // what is gathered at the size shown, if that is not the size drawn
    if (scaled())
        for (Target& t : larger) {
            AETHER_TRY(made, make_target("frame average, as shown", Format::rgba32_float, shown.width, shown.height, TextureUsage::sampled | TextureUsage::storage));
            t = std::move(made);
        }
    out.upscaler = scaled() ? Upscaler::own : Upscaler::none;
    const LevelView eye = level_view(request.camera, request.height);
    ahead.clear();
    const std::shared_ptr<const RenderScene> chosen = levels.choose(request.scene, {&eye, 1}, request.settings.geometry_error_pixels, false);
    AETHER_TRY(preparation, prepare(chosen, camera, drawn.width, drawn.height, way, false));
    const RenderScene& s = *scene;
    out.instances = static_cast<std::uint32_t>(s.instances.size());
    out.lights = light_count;
    out.lights_dropped = static_cast<std::uint32_t>(s.lights.size()) - light_count;
    if (out.lights_dropped != 0) out.warnings.push_back(std::format("only the first {} lights are shown; {} are not", kMaxLights, out.lights_dropped));

    if (assets && !s.textures.empty()) {
        const asset_gpu::Stats& t = assets->stats();
        if (t.over_budget != 0) out.warnings.push_back(std::format("the textures of {} models do not fit in memory; constants are shown", t.over_budget));
        for (const std::string& problem : t.problems) out.warnings.push_back(problem);
    }

    AETHER_TRY(visible, visible_in(camera, request.width, request.height));
    out.instances_drawn = visible.instances;
    out.triangles_drawn = visible.triangles;
    out.draws = visible.draw_count;

    const std::uint32_t gx = (drawn.width + 7) / 8, gy = (drawn.height + 7) / 8;
    for (const Buffer b : request.buffers) {
        if (b == Buffer::final || b == Buffer::hdr || targets.inspected.contains(b)) continue;
        AETHER_TRY(t, make_target("inspect " + std::string(to_string(b)), Format::rgba32_float, drawn.width, drawn.height, TextureUsage::sampled | TextureUsage::storage));
        targets.inspected.emplace(b, std::move(t));
    }
    const auto keep = [&](CommandList& list, const gpu::Frame& frame, Buffer buffer, Target& target) {
        target.to(list, Use::compute_write);
        dispatch(list, inspect, blocks::Inspect{.frame = frame, .kind = static_cast<std::uint32_t>(buffer), .depth = targets.depth.read, .normal = targets.normal.read,
                                                .albedo = targets.albedo.read, .surface = targets.surface.read, .emissive = targets.emissive.read,
                                                .motion = targets.motion.read, .direct = targets.direct.read, .indirect = targets.indirect.read,
                                                .target = target.write}, gx, gy);
    };
    if (std::ranges::contains(request.buffers, Buffer::motion)) {
        // A frame of its own, before all others, which start anew after it. It samples pixel centres.
        AETHER_CHECK(device.wait(preparation));
        const auto drawn_since = [&](Since since) -> Result<void> {
            way.moved = since;
            AETHER_TRY(list, device.begin_commands(QueueType::graphics, "motion"));
            AETHER_CHECK(prepare_scene(list, chosen, since, true));
            if (since == Since::extraction) {
                const gpu::Frame frame = frame_of(request.camera, 0, exposure_scale(request.ev100.value_or(12)), true);
                AETHER_CHECK(record_frame(list, way, frame, visible, false));
                keep(list, frame, Buffer::motion, targets.inspected.at(Buffer::motion));
            }
            AETHER_TRY(submission, device.submit(std::move(list)));
            return device.wait(submission);
        };
        way.forget = way.cut = true;
        auto done = drawn_since(Since::extraction);
        if (done) done = drawn_since(Since::nothing);
        if (!done) {
            forget();
            return fail(std::move(done.error()));
        }
        way.forget = way.cut = false;
        start_anew();
    }

    const auto frame_at = [&](std::uint32_t index, float ev100) { return frame_of(camera, index, exposure_scale(ev100), true); };
    const float compensation = request.settings.exposure_compensation, brighter = through_lens(request.settings);
    if (way.radiant) {
        // Each capture starts in the dark, so that it does not depend on those before. The camera stands still meanwhile.
        AETHER_CHECK(device.wait(preparation));
        way.forget = way.cut = true;
        for (std::uint32_t i = 0; i < request.frames_before; ++i) {
            if (request.checkpoint) AETHER_CHECK(request.checkpoint());
            AETHER_TRY(list, device.begin_commands(QueueType::graphics, "light spreads"));
            AETHER_CHECK(record_frame(list, way, frame_at(i, request.ev100.value_or(12)), visible, false));
            way.forget = way.cut = false;
            AETHER_TRY(submission, device.submit(std::move(list)));
            if (i % 2 == 1) AETHER_CHECK(device.wait(submission));
        }
        out.frames_before = request.frames_before;
    } else if (way.sees_sky || (request.settings.ambient_occlusion && !request.exact_occlusion)) {
        // The first look around takes many turns, which the time of a frame should not include.
        AETHER_CHECK(device.wait(preparation));
        AETHER_TRY(list, device.begin_commands(QueueType::graphics, "first look around"));
        AETHER_CHECK(record_frame(list, way, frame_at(0, request.ev100.value_or(12)), visible, false));
        AETHER_TRY(submission, device.submit(std::move(list)));
        AETHER_CHECK(device.wait(submission));
    }
    const float night = night_of(*request.scene, request.camera);
    float ev100 = request.ev100.value_or(0) - compensation;
    if (!request.ev100) {
        AETHER_TRY(metered, meter(way, camera, visible, night, brighter));
        ev100 = metered.value_or(kGuess) - compensation;
    }
    out.ev100 = ev100;

    if (out.shadows == Shadows::maps) {
        out.shadow_views = shadows.sun_views + static_cast<std::uint32_t>(shadows.views.size());
        out.local_shadow_size = shadows.views.empty() ? 0 : shadows.size;
        if (shadows.without != 0) out.warnings.push_back(std::format("{} lights cast no shadows, because there are too many for the shadow maps", shadows.without));
    }
    if (local_air->left_out() != 0) out.warnings.push_back(std::format("{} FogVolumes are not shown, because there are too many in view", local_air->left_out()));
    if (out.shadows != Shadows::rays && local_air->any()) out.warnings.push_back("lights reach the air of a FogVolume through walls, because their shadows there need shadows=rays");
    if (out.shadows != Shadows::rays && specks->any_matt()) out.warnings.push_back("lights reach matt Particles through walls, because their shadows need shadows=rays");

    // Timers of overlapping frames include waiting for each other, so times come from frames that run alone: every 8th.
    AETHER_CHECK(device.wait(preparation));
    if (const auto timings = device.timings(preparation))
        for (const PassTiming& t : *timings)
            if (t.measured && t.depth == 0) out.passes.push_back({t.name, t.duration_ms, false});
    std::map<std::string, std::vector<double>> times;
    std::vector<std::string> order;
    std::vector<double> totals;
    std::deque<Submission> running;
    const auto finish_oldest = [&]() -> Result<void> {
        const Submission done = running.front();
        running.pop_front();
        return device.wait(done);
    };
    const auto measure_frame = [&](Submission done) -> Result<void> {
        AETHER_CHECK(device.wait(done));
        const auto timings = device.timings(done);
        if (!timings) return {};
        double end = 0;
        for (const PassTiming& t : *timings) {
            if (!t.measured || t.depth != 0) continue;
            auto [slot, fresh] = times.try_emplace(t.name);
            if (fresh) order.push_back(t.name);
            slot->second.push_back(t.duration_ms);
            end = std::max(end, t.start_ms + t.duration_ms);
        }
        if (end > 0) totals.push_back(end);
        return {};
    };
    const auto drain = [&]() -> Result<void> {
        while (!running.empty()) AETHER_CHECK(finish_oldest());
        return {};
    };

    std::vector<std::pair<Buffer, Readback>> readbacks;
    std::optional<Readback> grid;
    for (std::uint32_t index = 0; index < request.frames; ++index) {
        if (request.checkpoint) {
            if (auto go_on = request.checkpoint(); !go_on) {
                (void)drain();
                return fail(std::move(go_on.error()));
            }
        }
        AETHER_TRY(list, device.begin_commands(QueueType::graphics, "frame"));
        const gpu::Frame frame = frame_at(index, ev100);
        AETHER_CHECK(record_frame(list, way, frame, visible, !scaled()));
        way.forget = way.cut = false;
        for (auto& [buffer, target] : targets.inspected) {
            // Geometry comes from the first frame, which samples pixel centres. Motion is there already.
            if (std::ranges::find(request.buffers, buffer) == request.buffers.end() || buffer == Buffer::motion || (index > 0 && buffer < Buffer::direct)) continue;
            keep(list, frame, buffer, target);
        }
        // A window would show every frame, so its cost counts in every frame.
        Target& picture = scaled() ? larger[index % 2] : targets.sum;
        if (scaled()) {
            const auto pass = list.pass("upscale");
            record_upscale(list, frame, larger[1 - index % 2], picture, index > 0, true, 1, 0);
        }
        const std::optional<Descriptor> over = settle_unlit(list, visible, frame, index == 0, true, 0);
        record_measure(list, picture, shown, frame.exposure, over);
        record_display(list, request.settings, picture, frame.exposure, compensation + (request.ev100 && !request.metered ? 0 : brighter + metering::meant(ev100 + compensation + brighter, night)), over);
        AETHER_CHECK(record_overlay(list, request.overlay));
        if (index + 1 == request.frames) {
            AETHER_TRY(g, record_readback(list, targets.grid, kGridWidth, kGridHeight));
            grid = std::move(g);
            for (const Buffer b : request.buffers) {
                Target& from = b == Buffer::final ? targets.display : b == Buffer::hdr ? picture : targets.inspected.at(b);
                const Extent size = b == Buffer::final || b == Buffer::hdr ? shown : drawn;
                AETHER_TRY(r, record_readback(list, from, size.width, size.height));
                readbacks.emplace_back(b, std::move(r));
            }
        }
        const bool alone = index % 8 == 0;
        if (alone) AETHER_CHECK(drain());
        AETHER_TRY(submission, device.submit(std::move(list)));
        if (alone) {
            AETHER_CHECK(measure_frame(submission));
            continue;
        }
        running.push_back(submission);
        if (running.size() > 2) AETHER_CHECK(finish_oldest());
    }
    AETHER_CHECK(drain());
    lit_world = request.scene->world;
    out.frames = request.frames;
    for (const std::string& name : order) out.passes.push_back({name, median(times[name]), true});
    out.gpu_ms = median(totals);
    out.frames_measured = static_cast<std::uint32_t>(totals.size());
    AETHER_TRY(measured, read_ev100(*grid, night, brighter));
    if (measured) out.measured_ev100 = *measured - compensation;

    const float to_nits = 1 / exposure_scale(ev100);
    for (const auto& [buffer, readback] : readbacks) {
        AETHER_TRY(bytes, read(readback));
        const Extent size = buffer == Buffer::final || buffer == Buffer::hdr ? shown : drawn;
        Image image{.buffer = buffer, .width = size.width, .height = size.height};
        if (buffer == Buffer::final) {
            image.channels = 4;
            image.bytes.resize(bytes.size());
            std::memcpy(image.bytes.data(), bytes.data(), bytes.size());
        } else {
            const std::vector<float> all = as_floats(bytes);
            const bool color = buffer == Buffer::hdr || buffer == Buffer::normal || buffer == Buffer::albedo || buffer == Buffer::emissive ||
                               buffer == Buffer::direct || buffer == Buffer::indirect;
            image.channels = color ? 3 : buffer == Buffer::motion ? 2 : 1;
            const float scale = buffer == Buffer::hdr ? to_nits : 1;
            image.values.reserve(all.size() / 4 * image.channels);
            for (std::size_t i = 0; i < all.size(); i += 4)
                for (std::size_t c = 0; c < image.channels; ++c) image.values.push_back(all[i + c] * scale);
        }
        out.images.push_back(std::move(image));
    }
    // Only what every frame needs stays.
    targets.inspected.clear();
    unlit->release();
    return out;
}

Renderer::Renderer(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Renderer::~Renderer() { (void)impl_->device.wait_idle(); }

Result<std::unique_ptr<Renderer>> Renderer::create(rhi::Device& device, const RendererDesc& desc) {
    auto impl = std::make_unique<Impl>(device);
    impl->metalfx.allow(desc.metalfx);
    impl->shaders = desc.shaders;
    impl->remember_lamps_from = desc.remember_lamps_from;
    AETHER_CHECK(impl->create());
    return std::unique_ptr<Renderer>(new Renderer(std::move(impl)));
}
Result<RenderResult> Renderer::render(const RenderRequest& request) { return impl_->render(request); }
Result<LiveResult> Renderer::live(const LiveRequest& request, std::optional<SwapchainHandle> onto) { return impl_->draw_live(request, onto); }
Result<LiveResult> Renderer::finish_live() { return impl_->finish_live(); }
Result<void> Renderer::make_all_pipelines() { return impl_->need_all(); }
Result<const radiance::RtScene*> Renderer::ray_scene_for_reference() { return impl_->ray_scene_for_reference(); }

void Renderer::trim() {
    impl_->targets = {};
    impl_->live = {};
    impl_->scene = impl_->described = nullptr;
    impl_->assets.reset();
    impl_->host_pictures.clear();
    impl_->bound.clear();
    impl_->instance_buffer = {};
    impl_->material_buffer = {};
    impl_->ground_buffer = {};
    impl_->light_buffer = {};
    impl_->reflected.reset();
    impl_->gi.reset();
    impl_->rays.reset();
    impl_->rt_sky_target = {};
    impl_->rt_sky_ready.reset();
    if (impl_->clouds) impl_->clouds->forget(true);
    if (!impl_->sky_way.ended()) impl_->drop_sky();
    impl_->sky_way = {};
    impl_->local_ready = false;
    impl_->sun_ready.clear();
    impl_->sun_maps = {};
    impl_->local_maps = {};
    impl_->sun_layers = impl_->local_layers = 0;
    impl_->drop_lamps();
}

}  // namespace aether::render
