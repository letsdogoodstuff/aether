#pragma once

// Realtime reflections: rays for smooth surfaces, the screen probes of the diffuse GI for rough ones, and an own denoiser.
// Shaders: shaders/radiance/reflections. Design and known limits: docs/architecture/radiance.md, R4, R5 and "Reflections".

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>

#include "aether/radiance/realtime.h"
#include "aether/radiance/rt_scene.h"
#include "aether/rhi/device.h"

namespace aether::radiance {

struct ReflectionSettings {
    float rays_per_pixel = 1;            // capacity; what exceeds it is not traced. Mirrors need 1, rough surfaces less
    std::uint32_t resolve_samples = 8;   // neighbours whose rays a glossy pixel shares
    std::uint32_t probe_samples = 4;     // directions a rough pixel reads from the screen probes per frame
    float max_history = 32;              // frames averaged per pixel; mirrors at most 16
    std::uint32_t bounces = 2;           // reflections in reflections: how often a ray is sent on by smooth surfaces
    // Trades quality for time; nothing turns it on by itself. Roughness 0.1 to 0.2 traces one pixel in 4 instead of one in 2, and
    // glossy pixels share the rays of at most 4 neighbours. Measured by turns at 1280x720 on an M4: in glossy_room 0.60 ms less of
    // 4.17 (middle half of 15 rounds: 0.54 to 0.69), in stage3, where few surfaces are that smooth, no difference.
    bool fewer_rays = false;
    // Keep full ray density on polish. For values below 1 use the shared
    // probes on successively smoother surfaces instead of under-sampling.
    float detail = 1;

    // Stages that can be left out, to judge what each contributes.
    bool shadow_rays = true;     // where the cache's cells would blur shadows seen in smooth surfaces
    bool resolve = true, temporal = true, filter = true, probes = true, virtual_motion = true, cache_jitter = true;
    bool emissive_rays = true;   // glossy pixels send part of their rays to emissive triangles
    std::uint32_t stages = 6;    // for measuring only: classify, trace, blur, rough, gather, filter; with fewer, result() is stale
};

enum class ReflectionImage : std::uint32_t { none, result, traced, history, history_length, distance, noise, surface, count };
std::string_view to_string(ReflectionImage image);

struct ReflectionInputs {
    GiSurfaces surfaces{};  // the same as for RealtimeGi::record
    GiView view{};
    bool cut = false;       // the camera jumped: forget what was on the screen
};

// Counters of a finished frame.
struct ReflectionStats {
    std::uint32_t rays = 0;           // wanted by pixels
    std::uint32_t second_rays = 0, shadow_rays = 0;
    std::uint32_t dark_hits = 0;      // hits whose irradiance was not known yet
};

struct ReflectionDesc {
    std::uint32_t width = 0, height = 0;  // of the G-buffer
    ReflectionSettings settings{};
    // Compiled programs by file name without extension, such as "refl_trace".
    std::function<Result<rhi::ShaderProgram>(std::string_view)> load{};
};

class Reflections {
public:
    // `scene` and `gi` must outlive this object.
    static Result<Reflections> create(rhi::Device& device, const RtScene& scene, const RealtimeGi& gi, const ReflectionDesc& desc);
    Reflections(Reflections&&) noexcept;
    Reflections& operator=(Reflections&&) noexcept;
    ~Reflections();

    // Records one frame, after RealtimeGi::record() of the same frame. Passes are named "refl.*". Ends with result() in
    // Use::compute_read. `frame` is what the scene's latest update() returned.
    Result<void> record(rhi::CommandList& commands, const RtFrame& frame, const ReflectionInputs& inputs);
    // The mean radiance that arrives within the specular lobe of shaders/brdf.slang, in nits, from emissive surfaces, the sky and
    // everything they and the lights shine on, but not from RtLights themselves: their highlights are the direct pass's. Exactly:
    // the reflected radiance divided by Surface.reflectance, so multiply by that. rgba16_float, A unused. Stays the same handle.
    rhi::TextureHandle result() const;

    // After record(), in the same or a later list: any intermediate buffer of that frame as an image. `target` is rgba16_float
    // and in Use::compute_write; radiance is multiplied by `scale`.
    Result<void> show(rhi::CommandList& commands, ReflectionImage image, float scale, rhi::TextureHandle target);
    // Copies the counters for read_stats, which needs that submission to have finished.
    void copy_stats(rhi::CommandList& commands);
    Result<ReflectionStats> read_stats() const;

    ReflectionSettings& settings();  // all but rays_per_pixel may change between frames

private:
    struct State;
    explicit Reflections(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
};

}  // namespace aether::radiance
