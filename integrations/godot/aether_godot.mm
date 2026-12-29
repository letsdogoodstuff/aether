// Aether's light inside Godot. Godot keeps the game and draws every surface with its own shaders, but without light: color, depth, normal,
// roughness and motion. Aether lights them on the same GPU, with rays through its own copy of the scene, and Godot shows the result and draws on.
#import <Metal/Metal.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <deque>
#include <filesystem>
#include <map>
#include <numbers>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "aether/assets/texture.h"
#include "aether/render/renderer.h"
#include "aether/rhi/device.h"
#include "ray_axes.h"
#include "../../engine/render/src/view.h"  // share the renderer's sampling sequences

#include <godot_cpp/classes/ref_counted.hpp>
#if __has_include(<godot_cpp/classes/geometry_instance3d.hpp>) && !defined(REAL_T_IS_DOUBLE)
// The registration table stores float32 transforms. A double-precision
// Godot build must compare against the original transforms in the script.
#define AETHER_GODOT_FOLLOW
#include <godot_cpp/classes/geometry_instance3d.hpp>
#include <godot_cpp/core/object.hpp>
#include <godot_cpp/variant/packed_int64_array.hpp>
#endif
#if __has_include(<godot_cpp/classes/rendering_server.hpp>)
// A minimal godot-cpp built with the older profile still supports pose().
#define AETHER_GODOT_SKELETON
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/variant/rid.hpp>
#include <godot_cpp/variant/transform3d.hpp>
#endif
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/godot.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#if __has_include(<godot_cpp/classes/decal.hpp>) && __has_include(<godot_cpp/classes/texture2d.hpp>)
#define AETHER_GODOT_DECAL
#include "decal_watch.h"
#endif

namespace {
using namespace aether;
using namespace aether::render;
constexpr int kSets = 2, kPainted = 4;  // surfaces of two pictures: one that Godot shows while it draws the next
constexpr float kPi = std::numbers::pi_v<float>;
constexpr float kNits = 1000;  // for a radiance of 1 in Godot; the exposure takes it away again

Vec3 vec(const float* v) { return {v[0], v[1], v[2]}; }
Vec3 times(Vec3 v, float by) { return {v.x * by, v.y * by, v.z * by}; }
Vec3 unit(Vec3 v) { const float l = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); return l > 0 ? times(v, 1 / l) : v; }
// Store a bounded detail map in a regular sRGB texture. Divide by the same
// maximum that the host multiplies into the paint. The table is linear-light
// and preserves the source alpha for cutouts. Mips see the final pigment.
void encode_detail(assets::Mip& image, godot::Color neutral, godot::Color response) {
    const auto safe = [](float v, float low, float high, float fallback) {
        return std::isfinite(v) ? std::clamp(v, low, high) : fallback;
    };
    const float low = safe(response.r, 0, 1, 0), high = safe(response.g, 1, 16, 1);
    const float saturation = safe(response.b, 0, 1, 1), strength = safe(response.a, 0, 1, 1);
    const float peak = std::lerp(1.f, high, strength);
    std::array<std::array<float, 256>, 3> normalized;
    for (std::size_t c = 0; c < 3; ++c) {
        const float mean = safe(neutral[static_cast<int>(c)], .003f, 1, 1);
        for (std::size_t i = 0; i < 256; ++i) {
            const float u = static_cast<float>(i) / 255;
            const float linear = u <= .04045f ? u / 12.92f : std::pow((u + .055f) / 1.055f, 2.4f);
            normalized[c][i] = std::clamp(linear / mean, low, high);
        }
    }
    // Avoid three pow() calls per pixel of a large scan.
    static const auto srgb = [] {
        std::array<std::uint8_t, 16385> table;
        for (std::size_t i = 0; i < table.size(); ++i) {
            const float u = static_cast<float>(i) / 16384;
            const float encoded = u <= .0031308f ? 12.92f * u : 1.055f * std::pow(u, 1 / 2.4f) - .055f;
            table[i] = static_cast<std::uint8_t>(std::lround(encoded * 255));
        }
        return table;
    }();
    for (std::size_t i = 0; i < image.bytes.size(); i += 4) {
        const float rgb[] = {normalized[0][image.bytes[i]], normalized[1][image.bytes[i + 1]], normalized[2][image.bytes[i + 2]]};
        const float grey = rgb[0] * .299f + rgb[1] * .587f + rgb[2] * .114f;
        for (std::size_t c = 0; c < 3; ++c) {
            const float rel = std::lerp(1.f, std::lerp(grey, rgb[c], saturation), strength) / peak;
            image.bytes[i + c] = srgb[static_cast<std::size_t>(std::clamp(rel, 0.f, 1.f) * 16384 + .5f)];
        }
    }
}

// Merge duplicates and keep the strongest four weights for Aether's GPU skinning.
SkinVertex influences(const std::int32_t* indices, const float* weights, std::size_t count) {
    std::array<std::uint16_t, 8> bone{};
    std::array<float, 8> amount{};
    std::size_t used = 0;
    for (std::size_t i = 0; i < count; ++i) {
        if (indices[i] < 0 || indices[i] > 65535 || !std::isfinite(weights[i]) || weights[i] <= 0) continue;
        std::size_t at = 0;
        while (at < used && bone[at] != indices[i]) ++at;
        if (at == used) bone[used++] = static_cast<std::uint16_t>(indices[i]);
        amount[at] += weights[i];
    }
    for (std::size_t i = 4; i < used; ++i) {
        const auto least = static_cast<std::size_t>(std::min_element(amount.begin(), amount.begin() + 4) - amount.begin());
        if (amount[i] > amount[least]) { amount[least] = amount[i]; bone[least] = bone[i]; }
    }
    return skin_vertex({bone[0], bone[1], bone[2], bone[3]}, {amount[0], amount[1], amount[2], amount[3]});
}
// Godot's Transform3D as twelve numbers: x, y, z axis and origin. Its space is ours: right-handed, y up, -z forward.
Mat4 matrix(const float* f, bool rigid) {
    Mat4 m{};
    for (int c = 0; c < 4; ++c) {
        const Vec3 a = rigid && c < 3 ? unit(vec(f + c * 3)) : vec(f + c * 3);
        m.m[c * 4] = a.x; m.m[c * 4 + 1] = a.y; m.m[c * 4 + 2] = a.z; m.m[c * 4 + 3] = c == 3 ? 1.0f : 0.0f;
    }
    return m;
}
std::int64_t number_of(id object) { return static_cast<std::int64_t>(reinterpret_cast<std::uintptr_t>((__bridge void*)object)); }
}  // namespace

class AetherLight : public godot::RefCounted {
    GDCLASS(AetherLight, godot::RefCounted)
    static constexpr int kInstance = 16, kLamp = 25, kSurface = 12, kView = 16;
    static constexpr int RAY_BASE_AVERAGE = 4;
#ifdef AETHER_GODOT_DECAL
    DecalWatch decal_watch;
#endif
    Logger logger;
    std::optional<rhi::Device> device;
    std::unique_ptr<Renderer> renderer;
    struct Shared { rhi::Owned<rhi::TextureHandle> texture; id<MTLTexture> native = nil; };
    std::array<std::array<Shared, kPainted + 1>, kSets> sets;  // color, depth, normal, motion; the lit picture
    id host = nil;                       // Godot's queue
    id<MTLSharedEvent> painted_event = nil;
    std::uint64_t painted_value = 0;
    std::deque<rhi::Submission> running;
    std::unordered_map<int, std::shared_ptr<const Mesh>> meshes;
    struct Piece {
        std::shared_ptr<const Mesh> mesh;
        std::uint32_t part;
        std::uint64_t entity;
        Mat4 axes;
    };
    std::unordered_map<std::int64_t, Piece> pieces;
    struct Joined {
        std::weak_ptr<const Mesh> mesh;
        Mat4 axes;
    };
    std::map<std::vector<int>, Joined> joined;
    struct Rig {
        godot::PackedInt32Array rows;  // one row per surface, shared by this one figure
        std::vector<Mat4> joints;
        std::uint64_t pose = 0;
    };
    std::map<std::int32_t, Rig> rigs;
    std::uint64_t next_pose = 0;
#ifdef AETHER_GODOT_SKELETON
    // Several pieces of clothing may share one registered skin. Only reuse
    // its transforms within one pre-draw callback, never between animations.
    struct Sample { std::int32_t row; std::uint64_t pose; };
    std::unordered_map<std::int64_t, Sample> samples;
    std::int64_t sample_number = 0;
#endif
    struct Batch {
        godot::PackedFloat32Array buffer;
        std::size_t count, stride;
        bool tint;
    };
    std::unordered_map<std::int64_t, Batch> batches;
    std::map<int, std::shared_ptr<const assets::Model>> pictures;
    int next_id = 1;
    std::shared_ptr<RenderScene> built = std::make_shared<RenderScene>();
    std::shared_ptr<const RenderScene> last;
    std::vector<float> last_lamps;
    bool changed = true;
    std::uint64_t world = new_world(), number = 0;
    std::uint32_t width = 0, height = 0;
    Settings settings{};
    std::array<float, 2> jitter_before{};
    std::deque<double> gpu_ms;
    std::uint32_t still_frames = 0;
    Upscaler upscaler = Upscaler::none;
    godot::String trouble;

    bool say(const Errors& errors, const char* what) { trouble = godot::String(what) + ": " + errors.front().message.c_str(); return false; }
    void retire() {
        const rhi::Submission done = running.front(); running.pop_front();
        if (const auto ok = device->wait(done); !ok) say(ok.error(), "wait");
        if (const auto ms = device->gpu_time(done)) {
            // A game need never collect diagnostics. Keep the last 4096 samples at most.
            if (gpu_ms.size() == 4096) gpu_ms.pop_front();
            gpu_ms.push_back(*ms);
        }
    }
    // Godot's queue goes on with what it gets from now on when `event` has the value, or gives it the value when all it has got is done.
    void tell_host(id<MTLSharedEvent> event, std::uint64_t value, bool waits) {
        if (@available(macOS 26.0, *)) {
            if ([host conformsToProtocol:@protocol(MTL4CommandQueue)]) {
                if (waits) [(id<MTL4CommandQueue>)host waitForEvent:event value:value];
                else [(id<MTL4CommandQueue>)host signalEvent:event value:value];
                return;
            }
        }
        id<MTLCommandBuffer> buffer = [(id<MTLCommandQueue>)host commandBuffer];
        if (waits) [buffer encodeWaitForEvent:event value:value];
        else [buffer encodeSignalEvent:event value:value];
        [buffer commit];
    }
    bool make_textures() {
        const Extent drawn = drawn_size(settings, {width, height});
        for (auto& set : sets)
            for (int i = 0; i <= kPainted; ++i) {
                using enum rhi::Format;
                const bool lit = i == kPainted;
                // One Metal hand-off for two matched HDR planes. The lower plane holds
                // emission and constant ambient so both are resolved before AA/upscaling.
                const auto rows = lit ? height : (i == 0 ? 2u : 1u) * drawn.height;
                auto t = device->create_texture({.format = std::array{rgba16_float, r32_float, rgba8_unorm, rg16_float, rgba16_float}[static_cast<std::size_t>(i)],
                                                 .width = lit ? width : drawn.width, .height = rows,
                                                 .usage = rhi::TextureUsage::sampled | (lit ? rhi::TextureUsage::attachment : rhi::TextureUsage::storage),
                                                 .category = rhi::MemoryCategory::render_target, .label = lit ? "lit, for godot" : "painted by godot"});
                if (!t) return say(t.error(), "texture");
                Shared& s = set[static_cast<std::size_t>(i)];
                s.texture = std::move(*t);
                s.native = (__bridge id<MTLTexture>)*device->native_texture(s.texture);
            }
        return true;
    }

protected:
    static void _bind_methods() {
        using godot::D_METHOD;
        BIND_CONSTANT(RAY_BASE_AVERAGE);
        godot::ClassDB::bind_method(D_METHOD("start", "shaders", "queue", "width", "height", "radiance", "scale"), &AetherLight::start);
        godot::ClassDB::bind_method(D_METHOD("set_stylized", "values"), &AetherLight::set_stylized);
        godot::ClassDB::bind_method(D_METHOD("stop"), &AetherLight::stop);
        godot::ClassDB::bind_method(D_METHOD("problem"), &AetherLight::problem);
        godot::ClassDB::bind_method(D_METHOD("drawn"), &AetherLight::drawn);
        godot::ClassDB::bind_method(D_METHOD("texture", "set", "index"), &AetherLight::texture);
        godot::ClassDB::bind_method(D_METHOD("add_picture", "rgba", "width", "height", "cutoff", "add"), &AetherLight::add_picture);
        godot::ClassDB::bind_method(D_METHOD("add_detail_picture", "rgba", "width", "height", "cutoff", "neutral", "response"), &AetherLight::add_detail_picture);
        godot::ClassDB::bind_method(D_METHOD("remove_picture", "id"), &AetherLight::remove_picture);
        godot::ClassDB::bind_method(D_METHOD("add_mesh", "positions", "normals", "indices", "uvs", "colors", "bones", "weights"), &AetherLight::add_mesh);
        godot::ClassDB::bind_method(D_METHOD("pose", "rows", "transforms"), &AetherLight::pose);
#ifdef AETHER_GODOT_SKELETON
        godot::ClassDB::bind_method(D_METHOD("pose_skeleton", "rows", "skeleton", "sample"), &AetherLight::pose_skeleton, DEFVAL(0));
#endif
#ifdef AETHER_GODOT_FOLLOW
        godot::ClassDB::bind_method(D_METHOD("follow_candidates", "entries", "places", "turn"), &AetherLight::follow_candidates);
#endif
        godot::ClassDB::bind_method(D_METHOD("batch", "row", "buffer", "count", "stride", "tint"), &AetherLight::batch);
        godot::ClassDB::bind_method(D_METHOD("remove_mesh", "id"), &AetherLight::remove_mesh);
        godot::ClassDB::bind_method(D_METHOD("group_surfaces", "rows", "ids"), &AetherLight::group_surfaces);
        godot::ClassDB::bind_method(D_METHOD("place", "instances", "surfaces", "spill"), &AetherLight::place);
        godot::ClassDB::bind_method(D_METHOD("place_painted", "instances", "surfaces", "spill"), &AetherLight::place_painted);
        godot::ClassDB::bind_method(D_METHOD("sky", "half_floats"), &AetherLight::sky);
        godot::ClassDB::bind_method(D_METHOD("light", "set", "view", "lamps"), &AetherLight::light);
        godot::ClassDB::bind_method(D_METHOD("lamp_stride"), &AetherLight::lamp_stride);
        godot::ClassDB::bind_method(D_METHOD("times"), &AetherLight::times_taken);
        godot::ClassDB::bind_method(D_METHOD("passes"), &AetherLight::passes);
        godot::ClassDB::bind_method(D_METHOD("signals"), &AetherLight::signals);
        godot::ClassDB::bind_method(D_METHOD("image_status"), &AetherLight::image_status);
        godot::ClassDB::bind_method(D_METHOD("sample_offset", "index"), &AetherLight::sample_offset);
#ifdef AETHER_GODOT_DECAL
        godot::ClassDB::bind_method(D_METHOD("watch_decals", "keys"), &AetherLight::watch_decals);
        godot::ClassDB::bind_method(D_METHOD("moved_decals"), &AetherLight::moved_decals);
#endif
    }

public:
    ~AetherLight() override { stop(); }
#ifdef AETHER_GODOT_DECAL
    bool watch_decals(const godot::PackedInt64Array& keys) { return decal_watch.remember(keys); }
    godot::PackedInt64Array moved_decals() { return decal_watch.moved(); }
#endif
    int lamp_stride() const { return kLamp; }
    godot::String problem() const { return trouble; }
    godot::Vector2i drawn() const { const Extent e = drawn_size(settings, {width, height}); return {static_cast<int>(e.width), static_cast<int>(e.height)}; }
    std::int64_t texture(int set, int i) const { return set >= 0 && set < kSets && i >= 0 && i <= kPainted ? number_of(sets[static_cast<std::size_t>(set)][static_cast<std::size_t>(i)].native) : 0; }

    // An empty block restores the physical response. This can be changed
    // without uploading the world or dropping the host's shared textures.
    bool set_stylized(const godot::PackedFloat32Array& values) {
        if (values.is_empty()) {
            settings.stylized = {};
            return true;
        }
        if (values.size() != 14) return false;
        const float* p = values.ptr();
        constexpr float limits[]{2, 2, 2, 1, 8, 2, 2, 1, 2, 2, 2, 1, 1, 3};
        for (int i = 0; i < 14; ++i)
            if (!(p[i] >= 0 && p[i] <= limits[i])) return false;
        if (p[4] < 2 || std::floor(p[4]) != p[4]) return false;
        settings.stylized = {.enabled = true, .shadow_color = {p[0], p[1], p[2]}, .shadow_strength = p[3],
                             .bands = static_cast<std::uint32_t>(p[4]), .bounce_saturation = p[5], .bounce_strength = p[6],
                             .highlight_softness = p[7], .haze_color = {p[8], p[9], p[10]}, .haze = p[11],
                             .reflection_detail = p[12], .spill = p[13]};
        return true;
    }

    // `queue`: RenderingDevice.get_driver_resource(DRIVER_RESOURCE_COMMAND_QUEUE). Another size or mode is another start; meshes stay.
    bool start(const godot::String& shaders, std::int64_t queue, int w, int h, bool radiance, double scale) {
        @autoreleasepool {
            trouble = "";
            host = (__bridge id)reinterpret_cast<void*>(static_cast<std::uintptr_t>(queue));
            if (host == nil || w < 1 || h < 1) { trouble = "Godot is not drawing with Metal"; return false; }
            width = static_cast<std::uint32_t>(w); height = static_cast<std::uint32_t>(h);
            settings = Settings{.mode = radiance ? Mode::radiance : Mode::fast, .resolution_scale = static_cast<float>(scale)};
            if (!device) {
                logger.set_sink([](const LogRecord& r) { if (r.level >= LogLevel::warn) godot::UtilityFunctions::printerr("Aether: ", r.message.c_str()); });
                auto d = rhi::Device::create({.logger = &logger, .label = "aether in godot"});
                if (!d) return say(d.error(), "device");
                device.emplace(std::move(*d));
                auto r = Renderer::create(*device, {.shaders = std::filesystem::path(shaders.utf8().get_data())});
                if (!r) return say(r.error(), "renderer");
                renderer = std::move(*r);
                painted_event = [MTLCreateSystemDefaultDevice() newSharedEvent];
            } else {
                while (!running.empty()) retire();
                (void)device->wait_idle();
            }
            gpu_ms.clear();
            still_frames = 0; upscaler = Upscaler::none;
            world = new_world(); changed = true;
            return make_textures();
        }
    }
    void stop() {
        @autoreleasepool {
            if (!device) return;
            // Whatever waits for a picture that Godot will not finish would wait for ever.
            if (painted_event.signaledValue < painted_value) painted_event.signaledValue = painted_value;
            if (renderer) (void)renderer->finish_live();
            (void)device->wait_idle();
            running.clear(); last.reset(); built = std::make_shared<RenderScene>(); meshes.clear(); pieces.clear(); joined.clear(); pictures.clear(); rigs.clear(); batches.clear();
#ifdef AETHER_GODOT_SKELETON
            samples.clear(); sample_number = 0;
#endif
            gpu_ms.clear(); last_lamps.clear();
            renderer.reset();
            for (auto& set : sets) for (Shared& s : set) { s.native = nil; s.texture.reset(); }
            device.reset(); host = nil; painted_event = nil; painted_value = 0;
        }
    }
    // Feed Godot paint through Aether's regular texture path. Ray hits use
    // interpolated UVs, filtered color, emission and coverage, even on a
    // single large quad. The uploaded mip chain is shared by every instance.
    int add_picture(const godot::PackedByteArray& rgba, int w, int h, double cutoff, godot::Color add) {
        return store_picture(rgba, w, h, cutoff, add, std::nullopt);
    }
    int add_detail_picture(const godot::PackedByteArray& rgba, int w, int h, double cutoff, godot::Color neutral, godot::Color response) {
        return store_picture(rgba, w, h, cutoff, neutral, response);
    }
    int store_picture(const godot::PackedByteArray& rgba, int w, int h, double cutoff, godot::Color add, std::optional<godot::Color> response) {
        if (w < 1 || h < 1 || w > 16384 || h > 16384 || rgba.size() != std::int64_t{4} * w * h) return 0;
        auto model = std::make_shared<assets::Model>();
        auto& texture = model->textures.emplace_back();
        texture.name = "Godot color";
        texture.srgb = true;
        texture.alpha_cutoff = static_cast<float>(cutoff);
        texture.mips.resize(1);
        auto& top = texture.mips[0];
        top.width = static_cast<std::uint32_t>(w);
        top.height = static_cast<std::uint32_t>(h);
        top.bytes.assign(rgba.ptr(), rgba.ptr() + rgba.size());
        // The standard material can add a constant color to an emission map.
        // The renderer multiplies, so fold the offset into one linear-light
        // lookup per source channel and move the peak back into the multiplier.
        if (response) {
            encode_detail(top, add, *response);
        } else if (add.r > 0 || add.g > 0 || add.b > 0) {
            std::uint8_t table[3][256];
            for (int c = 0; c < 3; ++c) {
                const float bias = c == 0 ? add.r : c == 1 ? add.g : add.b;
                for (int i = 0; i < 256; ++i) {
                    const float u = static_cast<float>(i) / 255;
                    const float value = (bias + (u <= .04045f ? u / 12.92f : std::pow((u + .055f) / 1.055f, 2.4f))) / (1 + bias);
                    const float encoded = value <= .0031308f ? 12.92f * value : 1.055f * std::pow(value, 1 / 2.4f) - .055f;
                    table[c][i] = static_cast<std::uint8_t>(std::clamp(std::lround(encoded * 255), 0l, 255l));
                }
            }
            for (std::size_t i = 0; i < top.bytes.size(); i += 4)
                for (std::size_t c = 0; c < 3; ++c) top.bytes[i + c] = table[c][top.bytes[i + c]];
        }
        assets::build_mips(texture, cutoff >= 0, 4096);
        pictures[next_id] = std::move(model);
        return next_id++;
    }
    void remove_picture(int id) { pictures.erase(id); }
    int add_mesh(const godot::PackedVector3Array& positions, const godot::PackedVector3Array& normals, const godot::PackedInt32Array& indices,
                 const godot::PackedVector2Array& uvs, const godot::PackedColorArray& colors, const godot::PackedInt32Array& bones, const godot::PackedFloat32Array& weights) {
        MeshData data;
        const auto count = static_cast<std::size_t>(positions.size());
        if (count == 0 || (!normals.is_empty() && normals.size() != positions.size())) return 0;
        if (!bones.is_empty() && weights.size() == bones.size() && (bones.size() == 4 * positions.size() || bones.size() == 8 * positions.size())) {
            const auto stride = static_cast<std::size_t>(bones.size()) / count;
            data.skin.reserve(count);
            for (std::size_t i = 0; i < count; ++i)
                data.skin.push_back(influences(bones.ptr() + i * stride, weights.ptr() + i * stride, stride));
        }
        const bool mapped = uvs.size() == positions.size();
        const bool tinted = colors.size() == positions.size();
        data.positions.reserve(count); data.normals.reserve(count);
        for (std::int64_t i = 0; i < positions.size(); ++i) {
            data.positions.push_back({positions[i].x, positions[i].y, positions[i].z});
            const Vec3 n = normals.is_empty() ? Vec3{} : unit({normals[i].x, normals[i].y, normals[i].z});
            data.normals.push_back(n.x == 0 && n.y == 0 && n.z == 0 ? Vec3{0, 1, 0} : n);
            if (mapped) data.uvs.push_back({uvs[i].x, uvs[i].y});
            if (tinted) data.colors.push_back({std::clamp(colors[i].r, 0.f, 1.f), std::clamp(colors[i].g, 0.f, 1.f),
                                               std::clamp(colors[i].b, 0.f, 1.f), 1});
        }
        if (indices.is_empty()) for (std::uint32_t i = 0; i + 2 < count; i += 3) for (const std::uint32_t k : {0u, 2u, 1u}) data.indices.push_back(i + k);
        for (std::int64_t i = 0; i + 2 < indices.size(); i += 3)  // Godot's front faces are clockwise, ours are not
            for (const int k : {0, 2, 1}) {
                const auto index = static_cast<std::uint32_t>(indices[i + k]);
                if (index >= count) { trouble = "Mesh index outside vertex buffer"; return 0; }
                data.indices.push_back(index);
            }
        if (normals.is_empty()) {
            // Procedural ArrayMeshes can be positions only. Form area-weighted vertex normals.
            data.normals.assign(count, {});
            for (std::size_t i = 0; i + 2 < data.indices.size(); i += 3) {
                const auto a = data.indices[i], b = data.indices[i + 1], c = data.indices[i + 2];
                const Vec3 p0 = data.positions[a], p1 = data.positions[b], p2 = data.positions[c];
                const Vec3 u{p1.x - p0.x, p1.y - p0.y, p1.z - p0.z}, v{p2.x - p0.x, p2.y - p0.y, p2.z - p0.z};
                const Vec3 n{u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x};
                for (auto corner : {a, b, c}) {
                    auto& add = data.normals[corner]; add.x += n.x; add.y += n.y; add.z += n.z;
                }
            }
            for (auto& n : data.normals) n = n == Vec3{} ? Vec3{0, 1, 0} : unit(n);
        }
        if (data.indices.empty()) return 0;
        data.parts.push_back({0, static_cast<std::uint32_t>(data.indices.size())});
        auto mesh = Mesh::create("from godot", std::move(data));
        if (!mesh) { say(mesh.error(), "mesh"); return 0; }
        meshes[next_id] = std::move(*mesh);
        return next_id++;
    }
    void remove_mesh(int id) { meshes.erase(id); }
    // Godot uploads one triangle soup per material. For a rigid object with
    // several surfaces, put these in one acceleration structure. The nested
    // material lookup remains per part. One copy serves every identical set.
    void group_surfaces(const godot::PackedInt32Array& rows, const godot::PackedInt32Array& ids) {
        if (ids.is_empty()) {
            for (std::int64_t i = 0; i < rows.size(); ++i) pieces.erase(rows[i]);
            std::erase_if(joined, [](const auto& entry) { return entry.second.mesh.expired(); });
            return;
        }
        if (rows.size() != ids.size() || ids.size() < 2 || rows[0] < 0) return;
        const std::vector<int> key(ids.ptr(), ids.ptr() + ids.size());
        auto& stored = joined[key];
        auto mesh = stored.mesh.lock();
        if (!mesh) {
            std::size_t vertices = 0, indices = 0;
            bool colors = false, uvs = false;
            for (const int id : key) {
                const auto source = meshes.find(id);
                if (source == meshes.end()) return;
                const MeshData& d = source->second->data();
                if (!d.skin.empty()) return;
                vertices += d.positions.size(); indices += d.indices.size();
                colors |= !d.colors.empty(); uvs |= !d.uvs.empty();
            }
            if (vertices > UINT32_MAX || indices > UINT32_MAX) return;
            MeshData all;
            all.positions.reserve(vertices); all.normals.reserve(vertices); all.indices.reserve(indices);
            if (colors) all.colors.reserve(vertices);
            if (uvs) all.uvs.reserve(vertices);
            for (const int id : key) {
                const MeshData& d = meshes.at(id)->data();
                const auto base = static_cast<std::uint32_t>(all.positions.size());
                all.parts.push_back({static_cast<std::uint32_t>(all.indices.size()), static_cast<std::uint32_t>(d.indices.size())});
                for (auto i : d.indices) all.indices.push_back(i + base);
                all.positions.insert(all.positions.end(), d.positions.begin(), d.positions.end());
                all.normals.insert(all.normals.end(), d.normals.begin(), d.normals.end());
                if (colors) {
                    all.colors.insert(all.colors.end(), d.colors.begin(), d.colors.end());
                    all.colors.resize(all.positions.size(), {1, 1, 1, 1});
                }
                if (uvs) {
                    all.uvs.insert(all.uvs.end(), d.uvs.begin(), d.uvs.end());
                    all.uvs.resize(all.positions.size());
                }
            }
            stored.axes = godot_adapter::align_for_rays(all);
            auto made = Mesh::create("Godot surfaces", std::move(all));
            if (!made) return;  // The individual surfaces remain usable.
            mesh = std::move(*made);
            stored.mesh = mesh;
        }
        for (std::int64_t i = 0; i < rows.size(); ++i)
            pieces[rows[i]] = {mesh, static_cast<std::uint32_t>(i), static_cast<std::uint64_t>(rows[0]) + 1, stored.axes};
    }
private:
    // One palette per MeshInstance3D, even when several people wear the same mesh.
    // Both input paths use exactly the same row, joint and pose revision checks.
    template<class Read>
    bool set_pose(const godot::PackedInt32Array& rows, std::size_t count, Read read) {
        auto& rig = rigs[rows[0]];
        bool moved = rig.rows != rows || rig.joints.size() != count;
        rig.joints.resize(count);
        for (std::size_t i = 0; i < count; ++i) {
            const Mat4 joint = read(i);
            moved |= joint != rig.joints[i];
            rig.joints[i] = joint;
        }
        if (moved) { rig.rows = rows; rig.pose = ++next_pose; }
        return moved;
    }
public:
    // An empty palette retires the registration before the view recycles a row.
    bool pose(const godot::PackedInt32Array& rows, const godot::PackedFloat32Array& transforms) {
        if (rows.is_empty() || rows[0] < 0 || transforms.size() % 12 != 0) return false;
        if (transforms.is_empty()) return rigs.erase(rows[0]) != 0;
        return set_pose(rows, static_cast<std::size_t>(transforms.size() / 12),
                        [p = transforms.ptr()](std::size_t i) { return matrix(p + 12 * i, false); });
    }
#ifdef AETHER_GODOT_SKELETON
    // Read the renderer's final bind-order palette, including late modifiers.
    // Skeleton3D's local bone transforms do not contain the skin's bind mapping.
    bool pose_skeleton(const godot::PackedInt32Array& rows, const godot::RID& skeleton, std::int64_t sample) {
        if (rows.is_empty() || rows[0] < 0) return false;
        if (!skeleton.is_valid()) return rigs.erase(rows[0]) != 0;
        const auto id = skeleton.get_id();
        if (sample != sample_number) {
            samples.clear();
            sample_number = sample;
        }
        // No pointers survive a call. A removed or recycled slot cannot supply
        // a stale pose even if an application changes it during a batch.
        if (sample) {
            const auto cached = samples.find(id);
            if (cached != samples.end()) {
                const auto source = rigs.find(cached->second.row);
                if (source != rigs.end() && source->second.pose == cached->second.pose) {
                    const auto& joints = source->second.joints;
                    return set_pose(rows, joints.size(), [&](std::size_t i) { return joints[i]; });
                }
            }
        }
        auto* server = godot::RenderingServer::get_singleton();
        const auto count = server->skeleton_get_bone_count(skeleton);
        if (count <= 0) return rigs.erase(rows[0]) != 0;
        const bool moved = set_pose(rows, static_cast<std::size_t>(count), [&](std::size_t i) {
            const auto t = server->skeleton_bone_get_transform(skeleton, static_cast<std::int32_t>(i));
            Mat4 joint{};
            for (int c = 0; c < 4; ++c) {
                const auto v = c < 3 ? t.basis.get_column(c) : t.origin;
                joint.m[c * 4] = static_cast<float>(v.x);
                joint.m[c * 4 + 1] = static_cast<float>(v.y);
                joint.m[c * 4 + 2] = static_cast<float>(v.z);
                joint.m[c * 4 + 3] = c == 3 ? 1.f : 0.f;
            }
            return joint;
        });
        if (sample) samples[id] = {rows[0], rigs.at(rows[0]).pose};
        return moved;
    }
#endif
#ifdef AETHER_GODOT_FOLLOW
private:
    static bool unchanged(std::int64_t instance, const float* p) {
        auto* node = godot::Object::cast_to<godot::GeometryInstance3D>(
            godot::ObjectDB::get_instance(static_cast<std::uint64_t>(instance)));
        if (!node) return false;
        const bool visible = node->is_visible_in_tree();
        if (visible != (p[12] != 0) || (!visible && !node->is_inside_tree())) return false;
        // A distance cutoff can change just by moving the camera. Keep
        // the script's full bounds, fade and margin test for these nodes.
        if (visible && !(node->get_visibility_range_begin() <= 0 && node->get_visibility_range_end() <= 0))
            return false;
        const auto at = node->get_global_transform();
        auto same = [&](const godot::Vector3& v, int offset) {
            return v.x == p[offset] && v.y == p[offset + 1] && v.z == p[offset + 2];
        };
        return same(at.origin, 9) && same(at.basis.get_column(0), 0) &&
               same(at.basis.get_column(1), 3) && same(at.basis.get_column(2), 6);
    }
public:
    // Main thread only. Keep no engine pointers or snapshots. Compare with
    // _place's last committed world transform, even when this row is hidden.
    // Never consume a change here: the regular material check can defer it.
    godot::PackedInt32Array follow_candidates(const godot::PackedInt64Array& entries,
                                             const godot::PackedFloat32Array& places, std::int64_t turn) const {
        godot::PackedInt32Array selected;
        const auto count = entries.size() / 2;
        if (!count) return selected;
        const auto* pairs = entries.ptr();
        const auto rows = places.size() / kInstance;
        const auto* table = rows ? places.ptr() : nullptr;
        selected.resize(count);
        auto* output = selected.ptrw();
        std::int64_t used = 0;
        for (std::int64_t i = 0; i < count; ++i) {
            // Preserve the original one-based phase, including rowless nodes.
            if ((i + 1 + (turn & 15)) % 16 != 0) {
                const auto row = pairs[2 * i + 1];
                if (row == -1) continue;  // no rows and no separate emitter
                if (row >= 0 && row < rows && unchanged(pairs[2 * i], table + row * kInstance)) continue;
            }
            output[used++] = static_cast<std::int32_t>(i);
        }
        selected.resize(used);
        return selected;
    }
#endif
    // One buffer shared by every surface of a MultiMesh. A negative count releases a row.
    void batch(std::int64_t row, const godot::PackedFloat32Array& buffer, int count, int stride, bool tint) {
        if (count < 0 || (stride != 12 && stride != 16 && stride != 20)) { batches.erase(row); return; }
        batches[row] = {buffer, static_cast<std::size_t>(std::min<std::int64_t>(count, buffer.size() / stride)),
                        static_cast<std::size_t>(stride), tint && stride >= 16};
    }
    // Preserve the original entry point for a view that still sends 11 floats per surface.
    void place(const godot::PackedFloat32Array& instances, const godot::PackedFloat32Array& surfaces, double spill) {
        place_impl(instances, surfaces, spill, 11);
    }
    void place_painted(const godot::PackedFloat32Array& instances, const godot::PackedFloat32Array& surfaces, double spill) {
        place_impl(instances, surfaces, spill, kSurface);
    }
    // Per instance: transform, mesh, surface, ID, shadow flag. Per surface:
    // linear paint, metallic, roughness, linear glow, two image IDs, cutoff and emission flags.
    void place_impl(const godot::PackedFloat32Array& instances, const godot::PackedFloat32Array& surfaces, double spill, int stride) {
        built->instances.clear(); built->materials.clear(); built->meshes.clear(); built->figures.clear();
        built->textures.clear();
        for (const auto& [id, pixels] : pictures) built->textures.push_back({static_cast<std::uint64_t>(id), pixels});
        for (std::int64_t i = 0; i + stride <= surfaces.size(); i += stride) {
            const float* f = surfaces.ptr() + i;
            SurfaceMaterial material{.base_color = vec(f), .emissive = times(vec(f + 5), kNits * static_cast<float>(spill)), .roughness = f[4], .metallic = f[3]};
            const int flags = stride == kSurface && f[11] >= 0 && f[11] <= (3 | RAY_BASE_AVERAGE) ? static_cast<int>(f[11]) : 0;
            material.ray_emission_tint = (flags & 1) != 0;
            material.emissive_lights = (flags & 2) == 0;
            material.ray_base_average = (flags & RAY_BASE_AVERAGE) != 0;
            const auto bind = [&](SurfaceMaterial::Slot slot, float id) {
                const auto it = pictures.find(static_cast<int>(id));
                if (it == pictures.end()) return;
                material.textures[slot] = {static_cast<std::uint64_t>(it->first), 0};
                if (slot == SurfaceMaterial::light) {
                    // The last mip is the linear-light average converted back to sRGB.
                    const auto& levels = it->second->textures.front().mips;
                    const auto& rgb = levels[levels.size() - 1].bytes;
                    const auto l = [](float v) { return v <= .04045f ? v / 12.92f : std::pow((v + .055f) / 1.055f, 2.4f); };
                    material.emissive_texture_mean = l(rgb[0] / 255.f) * .2126f + l(rgb[1] / 255.f) * .7152f + l(rgb[2] / 255.f) * .0722f;
                }
            };
            if (f[8] > 0) bind(SurfaceMaterial::base, f[8]);
            if (f[9] > 0) bind(SurfaceMaterial::light, f[9]);
            if (f[10] >= 0 && material.textures[SurfaceMaterial::base]) {
                material.alpha_cutoff = f[10];
                material.reads_alpha = true;
            }
            built->materials.push_back(std::move(material));
        }
        std::unordered_map<const Mesh*, std::uint32_t> used;
        std::vector<std::size_t> placed;
        if (!rigs.empty()) placed.resize(static_cast<std::size_t>(instances.size() / kInstance), SIZE_MAX);
        for (std::int64_t i = 0; i + kInstance <= instances.size(); i += kInstance) {
            const float* f = instances.ptr() + i;
            const auto mesh = meshes.find(static_cast<int>(f[12]));
            const auto surface = static_cast<std::uint32_t>(f[13]);
            if (mesh == meshes.end() || surface >= built->materials.size()) continue;
            const auto piece = pieces.find(i / kInstance);
            const bool grouped = piece != pieces.end();
            const auto& upload = grouped ? piece->second.mesh : mesh->second;
            const std::uint32_t part = grouped ? piece->second.part : 0;
            const std::uint64_t entity = grouped ? piece->second.entity : static_cast<std::uint64_t>(f[14]);
            const auto [at, fresh] = used.try_emplace(upload.get(), static_cast<std::uint32_t>(built->meshes.size()));
            if (fresh) built->meshes.push_back(upload);
            const Mat4 to = matrix(f, false);
            const auto put = [&](const Mat4& transform, std::uint32_t material, std::uint64_t instance) {
                const Mat4 rays = grouped && piece->second.axes != Mat4{} ? transform * piece->second.axes : transform;
                built->instances.push_back({.entity = {entity | (instance << 24)}, .mesh = at->second, .part = part,
                                            .material = material, .cast_shadows = f[15] != 0, .transform = rays, .previous_transform = rays,
                                            .bounds = transform_bounds(transform, mesh->second->bounds())});
            };
            if (const auto found = batches.find(i / kInstance); found != batches.end()) {
                const Batch& b = found->second;
                for (std::size_t n = 0; n < b.count; ++n) {
                    // Godot MultiMesh stores three rows, unlike the columns in place().
                    const float* v = b.buffer.ptr() + n * b.stride;
                    Mat4 local;
                    for (std::size_t r = 0; r < 3; ++r) for (std::size_t c = 0; c < 4; ++c) local.m[c * 4 + r] = v[r * 4 + c];
                    const float det = v[0] * (v[5] * v[10] - v[6] * v[9]) - v[1] * (v[4] * v[10] - v[6] * v[8]) + v[2] * (v[4] * v[9] - v[5] * v[8]);
                    if (!std::isfinite(det) || std::abs(det) < 1e-12f) continue;  // collapsed or uninitialised
                    auto material = surface;
                    if (b.tint) {
                        auto tinted = built->materials[surface];
                        tinted.base_color = {tinted.base_color.x * v[12], tinted.base_color.y * v[13], tinted.base_color.z * v[14]};
                        if (tinted.ray_emission_tint) tinted.emissive = {tinted.emissive.x * v[12], tinted.emissive.y * v[13], tinted.emissive.z * v[14]};
                        material = static_cast<std::uint32_t>(built->materials.size());
                        built->materials.push_back(std::move(tinted));
                    }
                    put(to * local, material, n + 1);
                }
            } else {
                if (!placed.empty()) placed[static_cast<std::size_t>(i / kInstance)] = built->instances.size();
                put(to, surface, 0);
            }
        }
        // The native renderer already skins on Metal and refits the acceleration structure.
        // Group the surfaces into one figure. Both parts and figures must be ordered by entity
        // so the renderer can look up the previous pose for motion and temporal reuse.
        for (const auto& [key, rig] : rigs) {
            RenderFigure figure{.entity = {static_cast<std::uint64_t>(key) + 1}, .pose = rig.pose};
            for (std::int64_t k = 0; k < rig.rows.size(); ++k) {
                const auto row = static_cast<std::size_t>(rig.rows[k]);
                if (row >= placed.size() || placed[row] == SIZE_MAX) continue;
                auto& instance = built->instances[placed[row]];
                const auto& joints = built->meshes[instance.mesh]->joint_bounds();
                if (joints.empty() || joints.back().joint >= rig.joints.size()) continue;
                instance.figure = static_cast<std::uint32_t>(built->figures.size());
                figure.transform = figure.previous_transform = instance.transform;
                figure.parts.push_back({.entity = instance.entity, .mesh = instance.mesh, .cast_shadows = instance.cast_shadows});
                auto bounds = transform_bounds(rig.joints[joints.front().joint], joints.front().bounds);
                for (const auto& j : joints) bounds = merge(bounds, transform_bounds(rig.joints[j.joint], j.bounds));
                instance.bounds = transform_bounds(instance.transform, bounds);
            }
            if (!figure.parts.empty()) {
                std::ranges::sort(figure.parts, {}, &RenderFigure::Part::entity);
                figure.joints = figure.previous_joints = rig.joints;
                built->figures.push_back(std::move(figure));
            }
        }
        std::ranges::sort(built->instances, {}, [](const RenderInstance& i) { return std::tuple(i.mesh, i.part, i.entity); });
        changed = true;
    }
    // SkyPicture::texels in Godot's units, or nothing for a black sky.
    void sky(const godot::PackedByteArray& half_floats) {
        built->sky = {};
        if (half_floats.size() == std::int64_t{8} * SkyPicture::kWidth * SkyPicture::kHeight) {
            auto p = std::make_shared<SkyPicture>();
            p->texels.resize(static_cast<std::size_t>(half_floats.size() / 2));
            std::memcpy(p->texels.data(), half_floats.ptr(), static_cast<std::size_t>(half_floats.size()));
            static std::uint32_t pictures_made = 0;
            p->number = ++pictures_made % 1000000 + 1;
            built->sky = {.kind = RenderSky::Kind::picture, .nits = kNits, .picture = std::move(p)};
        }
        changed = true;
    }
    // Lights the surfaces that Godot painted into this set with the frame it has just handed in, and has Godot's queue wait for that.
    // view: camera (12), vertical angle in degrees (below 0: orthographic, minus its height), near, far, seconds, and then: jitter (2), whether nothing moved, 1 for a cut and 2 for another world.
    bool light(int set, const godot::PackedFloat32Array& view, const godot::PackedFloat32Array& lamps) {
        @autoreleasepool {
            if (!device || view.size() < kView + 4 || set < 0 || set >= kSets || lamps.size() % kLamp != 0) return false;
            const float* v = view.ptr();
            if (v[19] > 1) world = new_world(), changed = true;
            std::vector<float> now;
            if (!lamps.is_empty()) now.assign(lamps.ptr(), lamps.ptr() + lamps.size());
            if (changed || now != last_lamps || !last) {
                auto s = std::make_shared<RenderScene>(*built);
                s->world = world; s->revision = s->tick = ++number;
                light_up(*s, lamps);
                if (settings.mode == Mode::fast) direct_pictures(*s);
                last = std::move(s); last_lamps = std::move(now); changed = false;
            }
            tell_host(painted_event, ++painted_value, false);
            device->wait_for_native(rhi::QueueType::graphics, (__bridge void*)painted_event, painted_value);
            while (!running.empty() && (running.size() >= 3 || device->finished(running.front()))) retire();
            RenderCamera camera{.transform = matrix(v, true), .fov_y = v[12] * kPi / 180, .near_plane = v[13], .far_plane = v[14], .active = true};
            camera.previous_transform = camera.transform;
            if (v[12] < 0) camera.orthographic = true, camera.ortho_height = -v[12], camera.fov_y = 1;
            auto& t = sets[static_cast<std::size_t>(set)];
            const std::array<float, 2> jitter{v[16], v[17]};
            const bool cut = v[19] != 0;
            auto drawn = renderer->live({.scene = last, .camera = camera, .width = width, .height = height, .ev100 = std::log2(kNits / 1.2f), .seconds = std::clamp(v[15], 0.0f, 0.1f),
                                         .settings = settings, .cut = cut, .target = t[kPainted].texture.get(), .linear = true,
                                         .painted = PaintedSurfaces{.color = t[0].texture.get(), .depth = t[1].texture.get(), .normal = t[2].texture.get(), .motion = t[3].texture.get(),
                                                                    .jitter = jitter, .jitter_before = cut ? jitter : jitter_before, .glow = kNits, .still = v[18] != 0,
                                                                    .drawn_aspect = true}});
            jitter_before = jitter;
            if (!drawn) return say(drawn.error(), "light");
            still_frames = drawn->still;
            upscaler = drawn->upscaler;
            running.push_back(drawn->done);
            tell_host((__bridge id<MTLSharedEvent>)device->native_event(rhi::QueueType::graphics), drawn->done.value, true);
            return true;
        }
    }
    // For whoever looks for a standstill: how far Godot's surfaces are and should be, the same for the light, and what kind of queue Godot has.
    godot::String signals() const {
        if (!device) return "off";
        const id<MTLSharedEvent> e = (__bridge id<MTLSharedEvent>)device->native_event(rhi::QueueType::graphics);
        return godot::String(std::format("painted {} of {}, lit {} of {}, {}", painted_event.signaledValue, painted_value, e.signaledValue, running.empty() ? 0 : running.back().value,
                                         [NSStringFromClass([host class]) UTF8String]).c_str());
    }
    godot::Vector2 sample_offset(std::uint32_t index) const {
        const auto j = still_frames && settings.resolution_scale < 1 ? rest_jitter(index) : frame_jitter(index);
        return {j[0], j[1]};
    }
    // Last submitted frame. No readback or wait on the GPU.
    godot::Dictionary image_status() const {
        godot::Dictionary out;
        out["still_frames"] = still_frames;
        out["registered_pictures"] = static_cast<std::int64_t>(pictures.size());
        out["ray_pictures"] = static_cast<std::int64_t>(last ? last->textures.size() : 0);
        out["aligned_parts"] = static_cast<std::int64_t>(std::ranges::count_if(pieces, [](const auto& p) { return p.second.axes != Mat4{}; }));
        out["upscaler"] = godot::String(std::string(aether::render::to_string(upscaler)).c_str());
        return out;
    }
    // Milliseconds of each pass of the newest picture that is finished.
    godot::Dictionary passes() {
        godot::Dictionary out;
        if (!device || running.empty()) return out;
        while (running.size() > 1) retire();
        const rhi::Submission done = running.front();
        retire();
        if (const auto all = device->timings(done)) for (const auto& p : *all) out[godot::String(p.name.c_str())] = p.duration_ms;
        return out;
    }
    godot::PackedFloat64Array times_taken() {
        godot::PackedFloat64Array out;
        for (const double t : gpu_ms) out.push_back(t);
        gpu_ms.clear();
        return out;
    }

private:
    // Godot supplies visible colour and emission in the painted surfaces.
    // Direct-only rays need coverage, but never shade a secondary hit.
    // Filter only the submission copy. start() marks the next scene changed
    // and a return to radiance can use the original pictures without any
    // host readback or a refresh of the geometry.
    static void direct_pictures(RenderScene& s) {
        if (s.textures.empty()) return;
        std::unordered_set<std::uint64_t> used;
        for (const auto& m : s.materials) {
            if (!m.see_through() && m.alpha_cutoff < 0) continue;
            if (const auto& base = m.textures[SurfaceMaterial::base]) used.insert(base.model);
        }
        for (const auto& lamp : s.lights)
            if (lamp.pattern) used.insert(lamp.pattern.model);
        std::erase_if(s.textures, [&](const TextureModel& picture) { return !used.contains(picture.handle); });
    }

    static void light_up(RenderScene& s, const godot::PackedFloat32Array& lamps) {
        s.lights.clear();
        for (std::int64_t i = 0; i + kLamp <= lamps.size(); i += kLamp) {
            const float* f = lamps.ptr() + i;
            const Mat4 at = matrix(f, true);
            RenderLight l;
            l.entity = {static_cast<std::uint64_t>(f[12])};
            l.type = f[13] == 0 ? LightType::directional : f[13] == 1 ? LightType::point : LightType::spot;
            l.cast_shadows = f[14] != 0;
            l.direction = {-at.m[8], -at.m[9], -at.m[10]}; l.position = {at.m[12], at.m[13], at.m[14]};
            l.color = vec(f + 15); l.intensity = kPi * kNits;  // a white surface facing a light of energy 1 has radiance 1 in Godot
            l.range = f[18];
            // Private layout for an analytic lamp without a projector. The unused rectangle axes go to
            // both light buffers unchanged. -2 cannot be a unit axis. See painted_lamp in lamp_picture.slang.
            l.half_width = l.half_height = 1;
            l.right = {-2, f[21], f[22]};  // marker, distance exponent, highlight strength
            l.up = {f[23], f[24], 1 - std::clamp(f[14], 0.f, 1.f)};  // spot power or negative point fill, bounce, share surviving a shadow
            l.radius = f[20];
            l.cos_outer = std::cos(f[19] * kPi / 180); l.cos_inner = std::max(std::cos(f[19] * 0.8f * kPi / 180), l.cos_outer + 1e-4f);
            s.lights.push_back(l);
        }
        std::ranges::stable_sort(s.lights, {}, [](const RenderLight& l) { return l.type == LightType::directional ? 0 : 1; });
    }
};

extern "C" GDExtensionBool GDE_EXPORT aether_godot_init(GDExtensionInterfaceGetProcAddress address, GDExtensionClassLibraryPtr library, GDExtensionInitialization* init) {
    godot::GDExtensionBinding::InitObject object(address, library, init);
    object.register_initializer([](godot::ModuleInitializationLevel level) { if (level == godot::MODULE_INITIALIZATION_LEVEL_SCENE) GDREGISTER_CLASS(AetherLight); });
    object.register_terminator([](godot::ModuleInitializationLevel) {});
    object.set_minimum_library_initialization_level(godot::MODULE_INITIALIZATION_LEVEL_SCENE);
    return object.init();
}
