#include "shadow_views.h"

#include <algorithm>
#include <cmath>

#include "vec.h"

namespace aether::render {
namespace {

Mat4 matrix(const gpu::ShadowView& v) {
    Mat4 m;
    for (std::size_t c = 0; c < 4; ++c) {
        m.m[c * 4] = v.x[c];
        m.m[c * 4 + 1] = v.y[c];
        m.m[c * 4 + 2] = v.z[c];
        m.m[c * 4 + 3] = v.w[c];
    }
    return m;
}

ShadowView perspective(Vec3 eye, Vec3 forward, Vec3 up, float tangent, float range, std::uint32_t size, std::uint32_t kind) {
    const Vec3 right = cross(forward, up);
    // A border of two texels for filtering.
    tangent *= 1 + 4 / static_cast<float>(size);
    const float n = std::clamp(range * 1e-3f, 0.005f, 0.05f), f = std::max(range, n * 2);
    gpu::ShadowView v{};
    v.x = four(right * (1 / tangent), -dot(right, eye) / tangent);
    v.y = four(up * (1 / tangent), -dot(up, eye) / tangent);
    v.w = four(forward, -dot(forward, eye));
    v.z = four(forward * (-n / (f - n)), dot(forward, eye) * n / (f - n) + n * f / (f - n));
    v.texel = 2 * tangent / static_cast<float>(size);
    v.near = n;
    v.far = f;
    v.kind = kind;
    return {v, Frustum(matrix(v))};
}

bool wide(const RenderLight& l) { return l.type != LightType::spot || l.cos_outer < 0.5f; }

Vec3 corner(const Bounds& b, int i) { return {(i & 1) != 0 ? b.max.x : b.min.x, (i & 2) != 0 ? b.max.y : b.min.y, (i & 4) != 0 ? b.max.z : b.min.z}; }

}  // namespace

LocalShadows local_shadows(const RenderScene& scene, std::uint32_t light_count) {
    LocalShadows out;
    out.first_view.assign(light_count, ~0u);
    std::uint32_t suns = 0, layers = 0;
    for (std::uint32_t i = 0; i < light_count; ++i) {
        const RenderLight& l = scene.lights[i];
        if (!l.cast_shadows) continue;
        if (l.type == LightType::directional) {
            if (suns < kMaxShadowedSuns) out.first_view[i] = kCascades * suns++;
            else ++out.without;
        } else {
            layers += wide(l) ? 6 : 1;
        }
    }
    out.sun_views = suns * kCascades;
    constexpr std::uint32_t kTexels = 96 << 18;  // 96 MB of 32-bit depth
    constexpr std::uint32_t kMost = kTexels / (256 * 256);
    out.size = 1024;
    while (out.size > 256 && layers * out.size * out.size > kTexels) out.size /= 2;
    for (std::uint32_t i = 0; i < light_count; ++i) {
        const RenderLight& l = scene.lights[i];
        if (!l.cast_shadows || l.type == LightType::directional) continue;
        const std::uint32_t needed = wide(l) ? 6 : 1;
        if (out.views.size() + needed > kMost) {
            ++out.without;
            continue;
        }
        out.first_view[i] = out.sun_views + static_cast<std::uint32_t>(out.views.size());
        if (wide(l)) {
            for (int face = 0; face < 6; ++face) {
                const float sign = face % 2 == 0 ? 1.0f : -1.0f;
                const Vec3 forward = face < 2 ? Vec3{sign, 0, 0} : face < 4 ? Vec3{0, sign, 0} : Vec3{0, 0, sign};
                out.views.push_back(perspective(l.position, forward, face / 2 == 1 ? Vec3{0, 0, 1} : Vec3{0, 1, 0}, 1, l.range, out.size, 2));
            }
        } else {
            out.views.push_back(perspective(l.position, l.direction, l.up, std::sqrt(1 - l.cos_outer * l.cos_outer) / l.cos_outer, l.range, out.size, 1));
        }
    }
    return out;
}

std::vector<ShadowView> sun_shadows(const RenderScene& scene, const RenderCamera& camera, float aspect) {
    std::vector<ShadowView> out;
    if (scene.instances.empty()) return out;
    // Around what light meets. A wide grid that only the camera sees would make all shadows coarser.
    const auto first = std::ranges::find_if(scene.instances, &RenderInstance::light_visible);
    Bounds all = (first != scene.instances.end() ? *first : scene.instances.front()).bounds;
    for (const RenderInstance& i : scene.instances) {
        if (!i.light_visible) continue;
        all.min = {std::min(all.min.x, i.bounds.min.x), std::min(all.min.y, i.bounds.min.y), std::min(all.min.z, i.bounds.min.z)};
        all.max = {std::max(all.max.x, i.bounds.max.x), std::max(all.max.y, i.bounds.max.y), std::max(all.max.z, i.bounds.max.z)};
    }
    const Vec3 eye = column(camera.transform, 3), forward = column(camera.transform, 2) * -1;
    float furthest = 0;
    for (int i = 0; i < 8; ++i) furthest = std::max(furthest, dot(corner(all, i) - eye, forward));
    furthest = std::clamp(furthest, camera.near_plane * 2, std::min(camera.far_plane, kSunShadowReach));
    // In steps, so that the maps do not change size with every small movement.
    furthest = std::min(std::exp2(std::ceil(std::log2(furthest) * 2) / 2), kSunShadowReach);
    const float nearest = std::max(camera.near_plane, furthest * 0.01f);

    const float half_h = camera.orthographic ? camera.ortho_height / 2 : std::tan(camera.fov_y / 2);
    const float diagonal = half_h * std::sqrt(1 + aspect * aspect);
    std::uint32_t suns = 0;
    for (const RenderLight& light : scene.lights) {
        if (light.type != LightType::directional || !light.cast_shadows || suns == kMaxShadowedSuns) continue;
        ++suns;
        const Vec3 to_light = light.direction * -1, right = light.right, up = cross(to_light, right);
        float low = HUGE_VALF, high = -HUGE_VALF;
        for (int i = 0; i < 8; ++i) {
            const float z = dot(corner(all, i), to_light);
            low = std::min(low, z);
            high = std::max(high, z);
        }
        low -= 0.1f;
        high += 0.1f;
        float begin = 0;
        for (std::uint32_t c = 0; c < kCascades; ++c) {
            const float t = static_cast<float>(c + 1) / kCascades;
            const float end = 0.75f * nearest * std::pow(furthest / nearest, t) + 0.25f * (nearest + (furthest - nearest) * t);
            // The smallest sphere around this part of what the camera sees: turning the camera does not change it.
            float middle, radius;
            if (camera.orthographic) {
                middle = (begin + end) / 2;
                radius = std::hypot((end - begin) / 2, diagonal);
            } else {
                middle = std::min(end, (begin + end) / 2 * (1 + diagonal * diagonal));
                radius = std::hypot(end - middle, end * diagonal);
            }
            radius *= 1.13f;  // the border where cascades mix
            const float texel = 2 * radius / static_cast<float>(kSunMapSize);
            const Vec3 center = eye + forward * middle;
            // Whole texels, so that shadow edges do not crawl as the camera moves.
            const float x = std::round(dot(center, right) / texel) * texel, y = std::round(dot(center, up) / texel) * texel;
            gpu::ShadowView v{};
            v.x = four(right * (1 / radius), -x / radius);
            v.y = four(up * (1 / radius), -y / radius);
            v.z = four(to_light * (1 / (high - low)), -low / (high - low));
            v.w = {0, 0, 0, 1};
            v.right = four(right, 0.5f / radius);
            v.up = four(up, 1 / (high - low));
            v.texel = texel;
            out.push_back({v, Frustum(matrix(v))});
            begin = end;
        }
    }
    return out;
}

}  // namespace aether::render
