#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "aether/core/error.h"
#include "aether/render/render_scene.h"
#include "aether/rhi/device.h"
#include "aether/ui/overlay.h"

namespace aether::radiance { class RtScene; }

namespace aether::render {

// What a capture can show. Numbers are those of shaders/inspect.slang.
enum class Buffer : std::uint8_t {
    final,      // tone mapped, sRGB, 8 bits
    hdr,        // nits, linear Rec. 709
    depth,      // metres along the viewing direction, 0 where nothing is
    normal,     // world space
    albedo, roughness, metallic,
    emissive,   // nits
    motion,     // offset to the previous position in pixels, y down
    direct,     // nits
    indirect,   // nits. In fast mode this is sky ambient, not global illumination
    shadow,     // visibility of the brightest directional light
    occlusion,  // ambient occlusion, 1 is open
    count,
};
std::string_view to_string(Buffer buffer);
std::optional<Buffer> parse_buffer(std::string_view name);

// `automatic` traces rays where the GPU can, which is exact, and else uses shadow maps.
enum class Shadows : std::uint8_t { automatic, off, maps, rays };
std::string_view to_string(Shadows shadows);
enum class ToneCurve : std::uint8_t { linear, filmic };
std::string_view to_string(ToneCurve curve);

// `fast`: direct light and sky ambient, without global illumination. `radiance`: diffuse global illumination and reflections by
// traced rays.
enum class Mode : std::uint8_t { fast, radiance };
std::string_view to_string(Mode mode);

// An optional lighting response, independent of resolution and of fast vs radiance.
// Colours multiply linear RGB. This leaves the original material and emissive
// appearance intact. Shadows, actual irradiance and highlights stay separate.
struct StylizedLighting {
    bool enabled = false;
    std::array<float, 3> shadow_color = {0.64f, 0.78f, 1.11f};
    float shadow_strength = 0.65f;  // [0,1] weight of shade tint and diffuse steps
    std::uint32_t bands = 3;        // [2,8] levels across a lit surface
    float bounce_saturation = 1.18f; // [0,2] chroma of returning light
    float bounce_strength = 1;      // [0,2] amount returned, including sky ambient in fast
    float highlight_softness = 0.68f; // [0,1] compress the shoulder of direct highlights
    std::array<float, 3> haze_color = {0.65f, 0.78f, 1};
    float haze = 0.18f;             // [0,1] strength of distance colouring
    float reflection_detail = 0;    // 0: local irradiance, (0,1]: trace increasingly rough surfaces
    float spill = 1;                // [0,3] emissive geometry as seen by secondary rays
    friend bool operator==(const StylizedLighting&, const StylizedLighting&) = default;
};

struct Settings {
    Mode mode = Mode::fast;
    // How much of the output's width and of its height is drawn, 0.5 to 1. Earlier pictures add what is missing; at rest that is all of it.
    // Bloom, exposure and the tone curve always work at the output's size.
    float resolution_scale = 1;
    // Meshes with levels are drawn and traced with the coarsest one whose error covers less than this many pixels of the output,
    // the same one for the picture and for rays. 0: every triangle. Skinned meshes and what lets light through are always full.
    float geometry_error_pixels = 1;
    Shadows shadows = Shadows::automatic;
    // These three only in fast mode; radiance finds what is dark by itself.
    bool sky_visibility = true;     // dims sky light in rooms, by a coarse estimate that needs a GPU that traces rays
    bool ambient_occlusion = true;  // and close to other surfaces
    float occlusion_radius = 1.0f;  // metres
    // These two only in radiance mode.
    bool reflections = true;  // of the scene. Off: smooth surfaces show the sky, even indoors, and rough ones the mean light around them
    bool fewer_rays = false;  // for reflections: a little faster, with more noise on polish. Nothing turns it on by itself
    float aerial_perspective = 1;     // how dense the air of the computed sky is in front of surfaces, compared with the sky's own; also of its haze near the ground. 0: off
    ToneCurve tone_curve = ToneCurve::filmic;
    float exposure_compensation = 0;  // stops, added to manual and automatic exposure
    float bloom = 0.05f;              // the share of all light that spreads around where it comes from. 0: off
    float local_exposure = 0.2f;      // how much closer dark and bright areas come to middle grey, in stops; the contrast within them stays. 0: off
    float local_exposure_blur = 0.6f;    // the share of a plain blur in what counts as an area, 0 to 1: with it small shadows keep more of their depth, and borders of areas get faint halos
    float local_exposure_blur_width = 0.05f;  // its standard deviation, as a share of the picture's width. 0: no blur
    float vignette = 0.85f;           // how much of a lens's falloff towards the corners there is, two fifths of the light at the default. 0: off
    StylizedLighting stylized{};
    friend bool operator==(const Settings&, const Settings&) = default;
};

// The size that is drawn with these settings for an output of this size. Whoever reports a picture reports both.
struct Extent {
    std::uint32_t width = 0, height = 0;
    friend bool operator==(const Extent&, const Extent&) = default;
};
Extent drawn_size(const Settings& settings, Extent output);

// What makes up for pixels that were not drawn. metalfx: Apple's, while something moves, and our own accumulation at rest,
// where every sample goes to the pixel that it lies in. own: ours for both, where there is no MetalFX.
enum class Upscaler : std::uint8_t { none, own, metalfx };
std::string_view to_string(Upscaler upscaler);

// Automatic exposure `seconds` later, on its way from `ev100` to what metering suggests. Like eyes it gets used to more
// light (4 stops per second) sooner than to less (2), and comes to rest gently.
float adapted_ev100(float ev100, float metered, float seconds);

struct Image {
    Buffer buffer{};
    std::uint32_t width = 0, height = 0;   // of the output for final and hdr, of what is drawn for all others
    std::uint32_t channels = 0;            // 1 to 4
    std::vector<std::uint8_t> bytes{};     // final: RGBA
    std::vector<float> values{};           // all others, `channels` per pixel
};

struct PassTime {
    std::string name;
    double ms = 0;            // median over the frames that were measured
    bool every_frame = true;  // false: done once, because the scene, its sky or the camera changed
};

// A picture of one moment, in which nothing moves, however many frames it takes. Where the camera and the things in the scene were
// before is only seen in Buffer::motion, which takes a frame more.
struct RenderRequest {
    std::shared_ptr<const RenderScene> scene;
    RenderCamera camera;
    std::uint32_t width = 1280, height = 720;
    std::uint32_t frames = 1;  // averaged, each with other samples
    // Radiance mode: drawn first and not averaged, while light spreads from bounce to bounce. In closed rooms of albedo
    // 0.5 and 0.8, 32 left it 3 % and 64 left it 1 % short of the final brightness (radiance_test.cpp measures it).
    std::uint32_t frames_before = 64;
    std::optional<float> ev100{};  // empty: measured from the image
    bool metered = false;          // ev100 was: local exposure then keeps night as dark as automatic exposure means it to be
    Settings settings{};
    std::vector<Buffer> buffers{Buffer::final};
    bool exact_occlusion = false;  // fast mode, for measurements: slow, not filtered; average many frames
    // For comparisons with the path tracer, which knows no air: no air, fog or mist is in front of anything. The computed sky
    // keeps the haze that Settings::aerial_perspective gives it near the ground, as a picture and as light.
    bool without_air = false;
    std::function<Result<void>()> checkpoint{};  // asked between frames; a failure ends the work
    // Text and menus over `final`, after upscaling and tone mapping, in pixels of the output. Made for another size:
    // left out, with a warning. `hdr` and the other buffers never have it.
    std::shared_ptr<const ui::Overlay> overlay{};
};

struct RenderResult {
    std::vector<Image> images;  // in the order requested
    std::uint32_t frames = 0;
    std::uint32_t frames_before = 0;       // radiance: drawn first and not averaged, while light spreads
    float ev100 = 0;                       // used, including compensation
    // What automatic exposure would use: it meters the picture and to a quarter the light, so that white rooms are brighter than dark ones, and shows night darker than day. Empty for a black image.
    std::optional<float> measured_ev100;
    std::vector<PassTime> passes;
    double gpu_ms = 0;  // one frame alone on the GPU, until its last pass ends, median
    std::uint32_t frames_measured = 0;
    // Where a picture's time went, filled by CaptureService: behind other work, making the device and the renderer (its
    // shaders are compiled then), and drawing, warm-up frames and all.
    double queued_s = 0, setup_s = 0, drawing_s = 0;
    std::uint32_t draws = 0, instances = 0, instances_drawn = 0;
    std::uint64_t triangles_drawn = 0;
    std::uint32_t lights = 0, lights_dropped = 0;
    Shadows shadows{};  // as used, never automatic
    bool sky_visibility = false;  // whether the sky ambient knew about walls
    Upscaler upscaler{};          // as used: ours, if any, since the view stands still
    std::uint32_t shadow_views = 0, local_shadow_size = 0;  // maps in use, and the size of those of local lights
    std::vector<std::string> warnings;
};

// The visible surfaces, drawn by a host such as a game engine whose plug-in we are, instead of from the scene's meshes. Those are then only met by
// rays. Four textures of drawn_size() in Use::fragment_read; see painted.slang for what they hold.
struct PaintedSurfaces {
    rhi::TextureHandle color{}, depth{}, normal{}, motion{};  // rgba16_float, r32_float, rgba8_unorm, rg16_float
    std::array<float, 2> jitter{}, jitter_before{};  // where in a pixel its sample lies, from the centre, in drawn pixels, y down
    float glow = 1;      // nits of a color of 1
    bool still = false;  // nothing has moved since the picture before, the camera included
    // True if the host projects its camera to the rounded input texture.
    // By default the camera has the aspect ratio of the final picture.
    bool drawn_aspect = false;
};

// One picture of a view that may move, as a window or a video shows it.
struct LiveRequest {
    std::shared_ptr<const RenderScene> scene;
    RenderCamera camera;  // its previous transform is not used: motion is from what was shown before
    std::uint32_t width = 1280, height = 720;
    // Empty: measured, and followed with a delay like an eye. One that opens by 6 stops or more from one picture to the next is a cut, after which
    // the light in the world starts over too: what is left of a day that was switched off would be white at night.
    std::optional<float> ev100{};
    float seconds = 1.0f / 60;     // since the picture before
    Settings settings{};
    bool cut = false;        // unrelated to the picture before
    bool read_back = false;  // return it in LiveResult::pictures, some calls later
    // With read_back: also count the pixels of the linear picture that are not finite, into LivePicture::not_finite. Costs a
    // second copy and a look at every pixel; off, nothing. It adds no pass.
    bool count_not_finite = false;
    // Instead of a swapchain: a texture of this size in Format::bgra8_unorm with attachment usage, left in Use::fragment_read.
    std::optional<rhi::TextureHandle> target{};
    // Then `target` is in rgba16_float and gets light itself, times the exposure, before bloom and the tone curve: the host does those.
    bool linear = false;
    std::optional<PaintedSurfaces> painted{};
    // As RenderRequest::overlay. One made for another size is left out: a window that is being resized.
    std::shared_ptr<const ui::Overlay> overlay{};
};
struct LivePicture {
    std::uint64_t number = 0;  // counts from 0 since the last cut
    std::uint32_t width = 0, height = 0, pitch = 0;
    std::span<const std::byte> rgba;  // sRGB, 8 bits
    std::optional<std::uint64_t> not_finite{};  // pixels; empty: not counted (count_not_finite)
    std::shared_ptr<const void> owner;
};
struct LiveResult {
    std::uint64_t number = 0;
    rhi::Submission done{};      // when this is finished, the picture is there
    std::uint32_t still = 0;     // pictures since anything moved; what is gathered over them converges
    bool settled = false;        // drawing the same again would show no difference
    bool whole = false;          // everything is in it that this world named when it was new, as far as that can be loaded
    std::string missing;         // textures that the first picture of a world was drawn without, as they were still not read after 5 seconds
    Upscaler upscaler{};         // as used
    std::string upscaler_problem;  // why our own upscaler stands in for MetalFX; empty if nothing is wrong
    float ev100 = 0;
    Shadows shadows{};
    bool sky_visibility = false;
    std::vector<LivePicture> pictures;  // earlier ones that are now complete, in order
    std::vector<double> gpu_ms;         // of frames that finished since the last call. Includes waiting where frames overlap
};

// What became of a part of the engine that draws and makes itself a new device when the GPU fails.
struct DeviceLosses {
    std::uint32_t count = 0;
    std::string last;       // why
    bool replaced = false;  // the last one, so it draws again
};

struct RendererDesc {
    std::filesystem::path shaders;  // directory with the compiled packages
    bool metalfx = true;            // where the system has it
    std::uint32_t remember_lamps_from = 12;  // from so many lamps with ray-traced shadows on, tiles remember whom to ask (validation.md, Many lamps behind walls); only tests set another
};

// Records and runs whole frames, in either mode. Use from one thread, which may block on the GPU.
class Renderer {
public:
    static Result<std::unique_ptr<Renderer>> create(rhi::Device& device, const RendererDesc& desc);
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    Result<RenderResult> render(const RenderRequest& request);
    // Draws one picture and puts it on the swapchain, if there is one; it must have the request's size and
    // Format::bgra8_unorm. At most two pictures are under way: the call waits for the oldest.
    Result<LiveResult> live(const LiveRequest& request, std::optional<rhi::SwapchainHandle> onto = {});
    // Waits for what is under way and returns the rest. The next picture starts anew.
    Result<LiveResult> finish_live();

    // Frees image-sized memory and the last scene's buffers. Meshes stay.
    void trim();

    // Makes the pipelines of everything that can be in a picture, in every mode: water, particles, clouds, menus. Else each is
    // made for the first picture that needs it. For Device::write_pipeline_script().
    Result<void> make_all_pipelines();

    // For measuring (benchmarks/unreal): what rays saw in the last picture, with the sky's texels on the CPU as the
    // reference path tracer needs them. Null if no ray was traced. Blocks. Valid until the next call on the renderer. The
    // next picture hands rays the sky as a texture again, which they take for a changed sky.
    Result<const radiance::RtScene*> ray_scene_for_reference();

    struct Impl;

private:
    explicit Renderer(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

inline constexpr std::uint32_t kMaxImageSize = 8192;
inline constexpr std::uint32_t kMaxFrames = 4096;
inline constexpr std::uint32_t kMaxLights = 256;

}  // namespace aether::render
