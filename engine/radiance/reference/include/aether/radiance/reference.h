#pragma once

// A path tracer that converges to the exact light in an RtScene, to judge everything faster by. Compute only.
//
// Its surface model is that of shaders/brdf.slang, which the renderer uses, evaluated by the same code. It is unbiased
// except for the options below that say otherwise, which are off by default, and for these limits:
// - paths end after kMaxBounces;
// - the brdf table (64 x 64, filtered) that both use for multiple scattering is an approximation, so white surfaces return
//   the light of a uniform sky with an error of up to 0.16% (measured over roughness, angle and metallic);
// - two rules are the renderer's and not nature's: analytic lights shine through instances with cast_shadows off, which block all other
//   light; and what is only seen (RtMaterial::emissive_lights off) fades out of the gloss of surfaces from roughness 0.35 to 0.5;
// - there are no normal maps, since RtMaterial has none.
// - roughness below 0.045 is raised to it, as in the renderer;
// - a path that meets the very edge between two walls can start inside the other wall, and so pass it. In a sealed room
//   beside a bright one, 4 of 472 million paths did, for a mean of 1.5e-8 nits.
// Compared with Cycles on the scenes in benchmarks/ (2026-12-22, Model::separate): image means agree within 0.08%, except
// where dielectrics reflect, since Schlick's formula is up to 0.9% darker than the exact Fresnel equations there.
// Analytic lights have no surface: nothing is hidden behind them, and only `camera_visible` ones are seen directly.

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "aether/core/math.h"
#include "aether/radiance/rt_scene.h"
#include "aether/rhi/device.h"

namespace aether::radiance {

inline constexpr std::uint32_t kMaxBounces = 1000;

struct ReferenceCamera {
    Mat4 transform{};  // camera to world, rigid: right, up, back, position
    float fov_y = 1.0471976f;
    bool orthographic = false;
    float ortho_height = 10;
    friend bool operator==(const ReferenceCamera&, const ReferenceCamera&) = default;
};

struct ReferenceSettings {
    std::uint32_t width = 640, height = 360;
    // Only light that met this many surfaces between its source and the eye. 0 to 0: sources seen directly. 1 to 1: direct
    // light. 2 to 2: the first bounce. The default is everything.
    std::uint32_t first_bounce = 0, last_bounce = kMaxBounces;
    enum class Sampling : std::uint32_t { combined, lights_only, surfaces_only };
    Sampling sampling = Sampling::combined;  // the others are for tests, and far noisier
    // `separate` simply adds a Lambert base and single scattering. Only for comparison with renderers that do so.
    enum class Model : std::uint32_t { engine, separate };
    Model model = Model::engine;
    std::uint32_t seed = 1;
    std::uint32_t roulette_from = 4;  // bounces after which weak paths may end early (unbiased); above kMaxBounces: never
    float clamp_indirect = 0;         // biased: limits the luminance (nits) one path adds beyond direct light; 0: off
    friend bool operator==(const ReferenceSettings&, const ReferenceSettings&) = default;
};

// Linear Rec.709, luminance in nits, box filtered over each pixel. Row 0 is the top.
struct ReferenceImage {
    using Rgb = std::array<float, 3>;
    std::uint32_t width = 0, height = 0, samples = 0;
    std::vector<Rgb> emission;           // sources seen directly: emissive surfaces, sky, visible lights
    // What the first surface sent on by diffuse and by specular reflection, after one bounce or after more.
    std::vector<Rgb> direct_diffuse, indirect_diffuse, direct_specular, indirect_specular;
    std::vector<Rgb> analytic_diffuse, analytic_specular;  // the part of the direct light that comes from RtLights, not from emissive surfaces or the sky
    std::vector<Rgb> albedo, normal;     // of the first surface, averaged over the samples that hit one
    std::vector<float> depth;            // along the viewing direction; 1e10 where nothing was hit
    std::vector<float> error;            // standard error of the total luminance, estimated from the samples
    double rays = 0;                     // all rays traced for this image

    Rgb total(std::size_t pixel) const;
};

struct ReferenceProgress {
    std::uint32_t samples = 0;        // finished, per pixel
    bool done = false;                // reached the target
    double gpu_ms = 0;                // of this call, from submission to completion by the wall clock
    double longest_submission_ms = 0;
};

// Compiled shaders/radiance/reference/path_trace.slang and shaders/brdf_table.slang.
struct ReferencePrograms {
    const rhi::ShaderProgram& path_trace;
    const rhi::ShaderProgram& brdf_table;
};

// Single-threaded. The device and the scene must outlive it.
class ReferenceTracer {
public:
    static Result<ReferenceTracer> create(rhi::Device& device, const RtScene& scene, const ReferencePrograms& programs);
    ReferenceTracer(ReferenceTracer&&) noexcept;
    ReferenceTracer& operator=(ReferenceTracer&&) noexcept;
    ~ReferenceTracer();

    // Starts an image. The scene must not change until it is finished. Its sky must have texels, not only RtSky::handle.
    Result<void> start(const ReferenceSettings& settings, const ReferenceCamera& camera);
    // Adds samples until every pixel has `target`, or `seconds` have passed. Blocks. The work is cut into submissions of
    // about `submission_ms` of GPU time, so that the machine stays usable; call it again to continue.
    Result<ReferenceProgress> advance(std::uint32_t target, double seconds = 1e9, double submission_ms = 40);
    Result<ReferenceImage> image();

    // Everything needed to continue the image in another process. `scene_key` names the scene's content; loading fails if
    // it, the settings or the camera differ from those given to start().
    Result<std::string> save(std::string_view scene_key);
    Result<void> load(std::string_view state, std::string_view scene_key);

private:
    struct State;
    explicit ReferenceTracer(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
};

// One 32-bit float OpenEXR file, uncompressed. Channel names as in other tools: "R", "depth.Z", "normal.X".
struct ExrChannel {
    std::string name;
    std::vector<float> values;  // width * height, row 0 at the top
};
Result<std::string> write_exr(std::uint32_t width, std::uint32_t height, std::vector<ExrChannel> channels);
// R G B (total), one group per layer, analytic_diffuse, analytic_specular, depth.Z, normal, albedo and error.Y.
std::vector<ExrChannel> exr_channels(const ReferenceImage& image);

}  // namespace aether::radiance
