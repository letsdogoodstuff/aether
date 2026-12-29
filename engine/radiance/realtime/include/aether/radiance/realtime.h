#pragma once

// Realtime diffuse global illumination: a hashed irradiance cache in the world, and screen probes that gather from it.
// Shaders: shaders/radiance/realtime. Design: docs/architecture/radiance.md.

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>

#include "aether/core/math.h"
#include "aether/radiance/rt_scene.h"
#include "aether/rhi/device.h"

namespace aether::radiance {

// What the renderer's G-buffer pass provides, in the formats and conventions of shaders/gbuffer.slang. All in
// Use::compute_read during record().
struct GiSurfaces {
    rhi::TextureHandle depth;    // one channel, reversed: 1 at the near plane, 0 in the sky
    rhi::TextureHandle normal;   // rg32_uint: packed normal facing the eye, instance + 1
    rhi::TextureHandle albedo;   // base color
    rhi::TextureHandle surface;  // roughness, metallic
    rhi::TextureHandle motion;   // to the previous position, in pixels, y down
};

struct GiView {
    Mat4 clip_from_world{}, previous_clip_from_world{};  // reversed depth, without jitter
    Vec3 eye{}, forward{0, 0, -1};
    Vec3 right{1, 0, 0}, up{0, 1, 0};  // half the image's width and height at distance 1
    float near_plane = 0.1f, far_plane = 1000;
    std::array<float, 2> jitter{};     // of the sample points relative to the pixel centres, in pixels, y down
};

// Fixed work per frame. Costs follow from these numbers, never from the scene's content.
struct GiSettings {
    std::uint32_t max_adaptive_probes = 900;  // on top of one probe per tile; each traces 64 rays, and 2 straight to emitters
    std::uint32_t cache_cells = 1u << 18;     // capacity, a power of two up to 2^20; 388 bytes each
    std::uint32_t lit_cells = 16384;          // per frame; each traces 2 short rays, shadow rays to directional lights, one local light and one emissive triangle, and `bounce_rays`
    std::uint32_t bounce_rays = 4;
    std::uint32_t keep_frames = 120;          // cells unused for longer are dropped. In a full bucket the one unused longest goes earlier
    std::uint32_t active_frames = 32;         // cells that have not mattered for longer are not lit. Not above kSpared in gi_cache.slang. Light takes up to 10 frames per bounce to pass this on
    float cell_size = 0.125f;                 // metres, near the eye
    float level_distance = 4;                 // cells double in size at this distance, and at every doubling of it
    float max_history = 24;                   // frames averaged per pixel
    std::uint32_t first_frame = 0;            // where the random numbers start whenever all light is forgotten. Other values give independent runs

    // Stages that can be left out, to judge what each contributes.
    bool aim_at_emitters = true;              // probes send rays straight to emissive triangles
    bool guide_by_light = true, filter = true, jitter = true, temporal = true;
    // Square tiles in drawn pixels. 24 saves probe work at the cost of spatial detail. Fixed at create(), like the capacities.
    std::uint32_t probe_spacing = 16;         // 16 or 24
};

enum class GiImage : std::uint32_t {
    none, result, gathered, history_length, depth, normal, albedo, probe_radiance, probe_filtered, probe_distance, probe_rays,
    probe_places, cache_light, cache_cells, cache_updates, cache_levels, change, count,
};
std::string_view to_string(GiImage image);

struct GiInputs {
    GiSurfaces surfaces{};
    GiView view{};
    bool cut = false;  // the camera jumped: forget what was on the screen, keep the light in the world
};

// Counters of a finished frame.
struct GiStats {
    std::uint32_t probes = 0, adaptive_wanted = 0, probes_aiming = 0;  // aiming: sent rays straight to emitters
    std::uint32_t cells = 0, cells_waiting = 0, cells_lit = 0, cells_split = 0, cells_evicted = 0, cells_refused = 0;  // refused: rays that found no room for a cell
    std::uint32_t rays_unlit = 0;  // probe rays that hit a cell without light
};

struct GiDesc {
    std::uint32_t width = 0, height = 0;  // of the G-buffer
    GiSettings settings{};
    // Compiled programs by file name without extension, such as "gi_integrate". From the compiler, or packages in the Player.
    std::function<Result<rhi::ShaderProgram>(std::string_view)> load{};
};

// GiLookup of shaders/radiance/realtime/gi_lookup.slang, for the parameter blocks of other passes. The layout is private.
struct GiLookupView { std::array<std::uint32_t, 40> words{}; };

class RealtimeGi {
public:
    // `scene` provides the intersection functions; it must outlive this object.
    static Result<RealtimeGi> create(rhi::Device& device, const RtScene& scene, const GiDesc& desc);
    RealtimeGi(RealtimeGi&&) noexcept;
    RealtimeGi& operator=(RealtimeGi&&) noexcept;
    ~RealtimeGi();

    // Records one frame. Passes are named "gi.*". Ends with result() in Use::compute_read. `frame` is what the scene's latest
    // update() returned; changes of lights, materials and geometry are taken from it. The
    // cache reads changed emission again for the first 65534 materials; for others it follows as new rays find it. If updates went by without a record(),
    // as after switching the render mode, their changes are unknown: then all light is examined anew, as after a cut.
    Result<void> record(rhi::CommandList& commands, const RtFrame& frame, const GiInputs& inputs);
    // Light arriving at each pixel's surface except directly from RtLights, as irradiance / pi in nits: multiply by the diffuse
    // albedo for the light that leaves. rgba16_float; A counts the frames in it. Two images take turns: ask again after every record().
    rhi::TextureHandle result() const;

    // Evidence of a local lighting change, from the same probe rays
    // evaluated before and after a switch. R16F, zero to one. Empty
    // when no switch is recent. Same pixels and lifetime as result().
    rhi::TextureHandle light_change() const;

    // For passes that read the light where their own rays hit, such as reflections: see gi_lookup.slang.
    // Which light: what the latest record() left, so it includes that frame's changes as far as its cells have been lit since;
    //   a cell is lit again every few frames. Valid after the first record() until the next one; fetch it again every frame.
    // Before: record() ends with the barrier these reads need. Use it later in the same list, or in a list submitted later.
    // After: lookups write too. They request cells that are missing and keep those they read alive, so that places only a
    //   reflection sees have light. End with barrier(compute_write, compute_read | compute_write | indirect_args) before the next
    //   record(). The new cells compete for the same `lit_cells`; the cost of record() does not grow. Cells that
    //   nobody asks for any more are forgotten after `keep_frames`.
    // A miss returns no light and false. The next record() lights the cell, unless more new cells than `lit_cells` wait.
    // Pipelines that use it need the scene's intersection(): it traces short rays to see walls inside cells.
    // Probe numbers run from 0 without gaps, first one per probe_spacing square, then at most max_adaptive_probes more. Each has a map of
    //   8x8 directions (oct_encode of gi_math.slang).
    GiLookupView lookup() const;
    // How many probes there can be, for buffers of other passes that keep something for each. Fixed from create() on.
    std::uint32_t probe_count() const;

    // After record(), in the same or a later list: any intermediate buffer of that frame as an image. `target` is rgba16_float
    // and in Use::compute_write; radiance is multiplied by `scale`.
    Result<void> show(rhi::CommandList& commands, GiImage image, float scale, rhi::TextureHandle target);
    // Copies the counters for read_stats, which needs that submission to have finished.
    void copy_stats(rhi::CommandList& commands);
    Result<GiStats> read_stats() const;

    const GiSettings& settings() const;
    GiSettings& settings();  // stage switches, max_history and bounce_rays may change between frames. Recreate for capacities or spacing

private:
    struct State;
    explicit RealtimeGi(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
};

}  // namespace aether::radiance
