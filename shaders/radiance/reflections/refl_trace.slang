// One reflection ray per listed pixel, with the light at what it hits. Light on the hit surface comes from the irradiance cache of
// the realtime GI. Where the ray's bundle is thinner than the cache's cells, analytic lights are tested by shadow rays instead,
// since the cells would show as blurred shadows. Smooth surfaces met by the ray reflect it on, up to `bounces` times. The last one
// counts as matte. Few rays go on, and the others would wait for them, so they are collected and followed in a pass of their own.
import gi_math;
import gi_lookup;
import refl;
import rt_scene;
import rt_lights;
import brdf;
import aether.trace;

ParameterBlock<Refl> refl;

// Sends the ray's surface on as a matte one, whose color includes its reflection: metals keep their base color.
float3 matte(RtHitMaterial m, float cosine)
{
    float3 share = reflectance(refl, float3(0.04), cosine, m.roughness) * min(m.specular, 1) * (1 - m.metallic);
    return min(lerp(m.base_color, 1, share), 0.98);
}

float3 cached(RtSurface s, float2 jitter, out float3 direct, out bool known)
{
    float3 bounce;
    known = gi_irradiance(refl.gi, refl.scene, s, (refl.flags & kUseCacheJitter) != 0 ? jitter : float2(0), direct, bounce);
    if (!known) InterlockedAdd(refl.counters[kCountDark], 1);
    return bounce;
}

// Analytic lights on a surface met by a ray: every directional light and one local light, chosen by its contribution. Returns
// irradiance / pi, and the part that the surface reflects like a mirror as radiance.
float3 lit_directly(RtSurface s, RtHitMaterial m, float3 view, float3 f0, float4 u, out float3 highlight)
{
    float3 origin = rt_offset(s), sum = 0;
    highlight = 0;
    Surface b = {};
    b.normal = s.normal;
    b.view = view;
    b.n_dot_v = clamp(dot(s.normal, view), 1e-3, 1);
    b.roughness = max(m.roughness, 0.1);  // one sample of a smaller highlight would only make fireflies
    b.alpha = b.roughness * b.roughness;
    b.f0 = f0;
    float2 ab = lobe_albedo(refl, b.n_dot_v, b.roughness);
    b.compensation = 1 + f0 * (1 / max(ab.x + ab.y, 1e-3) - 1);
    float total = 0, chosen_weight = 0;
    uint chosen = kRtNone;
    for (uint i = 0; i < refl.scene.light_count + 1; ++i)
    {
        bool last = i == refl.scene.light_count;
        if (last && chosen == kRtNone) break;
        RtLight light = refl.scene.lights[last ? chosen : i];
        float weight = 1;
        if (!last)
        {
            weight = rt_light_importance(light, origin, s.normal);
            if (weight <= 0) continue;
            if (light.type != kRtDirectional)
            {
                total += weight;
                float keep = weight / total;
                if (u.z < keep) { chosen = i; chosen_weight = weight; u.z /= keep; }
                else u.z = (u.z - keep) / (1 - keep);
                continue;
            }
        }
        else weight = chosen_weight / total;
        if (!last) weight = 1;
        RtLightSample l = rt_sample_light(light, origin, u.xy);
        float cosine = dot(s.normal, l.direction);
        if (!l.valid() || cosine <= 0 || dot(s.geometric_normal, l.direction) <= 0) continue;
        if (light.casts_shadows != 0)
        {
            InterlockedAdd(refl.counters[kCountShadow], 1);
            if (rt_any(refl.scene, { origin, 0, l.direction, l.distance }))
            {
                float share = blocked_share(light);
                if (share <= 0) continue;
                l.light *= share;
            }
        }
        float3 arriving = l.light * (cosine / weight);
        sum += arriving / kPi;
        highlight += arriving * specular_strength(light) * specular(b, l.direction);
    }
    return sum;
}

// A ray away from a glossy surface. Small bright sources are met by the lobe too rarely, which shows as sparkles, so part of the
// rays goes to emissive triangles instead. For light from there the density counts both ways together, so that the share changes
// the noise and never the mean. All other light is left to the rays of the lobe.
struct Departure
{
    float3 direction;
    float lobe_density;
    float to_emissive;  // the share of rays that go to emissive triangles
    float aimed_at;     // the distance of the triangle, 0: this ray follows the lobe
    // 0: the ray says nothing, because something hides the triangle. That may be another emissive one, such as the front of a panel
    // whose back was chosen: its light must not count, or it would be found twice as often as its density says.
    float density(RtHit hit, RtSurface s, bool glows)
    {
        if (aimed_at > 0 && hit.valid() && hit.t < aimed_at * 0.999 - 0.002) return 0;
        if (!glows) return aimed_at > 0 ? 0 : lobe_density;
        return lobe_density * (1 - to_emissive) + to_emissive * rt_emissive_density(refl.scene, s, direction, hit.t);
    }
}
// `usual`: the luminance that this place reflects otherwise; what the triangles add to it decides on the share.
bool depart(Pixel p, float3 origin, float usual, uint seed, out Departure d)
{
    d = {};
    if ((refl.flags & kUseEmissiveRays) != 0 && refl.scene.emissive_count > 0 && p.roughness > kSharp)
    {
        static const uint kTries = 4;
        float sum = 0;
        for (uint i = 0; i < kTries; ++i)
        {
            RtEmissiveSample e = rt_sample_emissive(refl.scene, origin, float4(points(refl.frame * kTries + i, hash(seed, 8)), points(refl.frame * kTries + i, hash(seed, 9))));
            if (!e.sample.valid()) continue;
            // Only as far as aiming finds it more often than the lobe: rays that aim at a wall that fills the lobe are wasted.
            float aimed = e.sample.density / (e.sample.density + lobe_density(p, e.sample.direction));
            sum += lobe(p, e.sample.direction) * luminance(e.sample.light) * aimed / kTries;
        }
        d.to_emissive = 0.6 * saturate(sum / (sum + 0.5 * usual * p.albedo + 1e-6));
        if (to_unit(hash(seed, refl.frame, 10)) < d.to_emissive)
        {
            RtEmissiveSample e = rt_sample_emissive(refl.scene, origin, float4(points(refl.frame, hash(seed, 11)), points(refl.frame, hash(seed, 12))));
            if (!e.sample.valid() || dot(p.normal, e.sample.direction) <= 1e-4) return false;
            d.direction = e.sample.direction;
            d.aimed_at = e.sample.distance;
            d.lobe_density = lobe_density(p, d.direction);
            return true;
        }
    }
    return sample_lobe(p, points(refl.frame, hash(seed, 1)), d.direction, d.lobe_density);
}

// A ray on its way, and what it brought so far.
struct Path
{
    float3 origin;
    Departure next;
    float3 through, sum;      // the share of its light that reaches the pixel, the light so far. The first ray's weight is not in it
    float3 found;             // of that light what is not limited, see hold()
    float width, opening;     // how wide the bundle of rays is that it stands for, and by how much more per metre
    float distance;           // to the image it shows
    bool mirrors;             // whether all surfaces so far were mirrors
    bool unknown;             // whether light is missing that no cell knows yet
}
struct First { float density; bool glows; RtHit hit; float3 moved; bool rough; }  // what else counts about the first ray

// Follows a ray to the next surface. `k`: how many surfaces it met before. False if it ends there.
bool follow(inout Path a, uint k, uint seed, inout First first)
{
    float3 direction = a.next.direction;
    RtWetHit met = rt_closest_wet(refl.scene, { a.origin, 0, direction, 1e5 }, true);
    RtHit hit = met.hit;
    RtSurface s = {};
    if (hit.valid()) s = rt_surface(refl.scene, hit, direction);
    bool glows = hit.valid() && any(refl.scene.materials[s.material].emissive.rgb > 0) && s.first_emissive != kRtNone;
    float density = a.next.density(hit, s, glows);
    if (density <= 0) { first.density = 0; return false; }
    const float far = hit.valid() ? hit.t : met.behind >= 0 ? met.behind : kFar;  // the sky that water mirrors counts as near as what lies below
    if (k == 0)
    {
        first = { density, glows, hit, s.previous_position - s.position, met.chosen };
        a.distance = far;
    }
    else
    {
        // Light that is left to the lobe's rays misses those that aimed elsewhere.
        a.through *= a.next.lobe_density / (glows ? density : density * (1 - a.next.to_emissive));
        if (a.mirrors) a.distance += far;  // the image of a mirror lies behind it
    }
    if (!hit.valid()) { a.sum += a.through * rt_sky(refl.scene, met.direction); return false; }
    a.width += hit.t * a.opening;
    a.through *= met.share;
    float cosine = abs(dot(s.normal, direction));
    RtHitMaterial m = rt_material(refl.scene, s, a.width, abs(dot(s.geometric_normal, direction)));
    m.base_color *= met.own;
    if (met.water) m.specular = 0;  // some rays find the sky that it mirrors
    uint own = k == 0 ? seed : hash(seed, 20 + k);
    float4 u = float4(points(refl.frame, hash(own, 2)), points(refl.frame, hash(own, 3)));

    // Does this surface reflect clearly enough to be worth another ray?
    float3 f0 = lerp(float3(0.04), m.base_color, m.metallic);
    float scale = lerp(min(m.specular, 1), 1, m.metallic);
    float3 share = reflectance(refl, f0, cosine, m.roughness) * scale;
    float strongest = max(share.r, max(share.g, share.b)) * (1 - smoothstep(0.4, 0.6, m.roughness * (1 - m.metallic)));
    // Where little is reflected, the reflection counts as matte.
    float clear = k >= refl.bounces ? 0 : saturate(strongest * 20), chance = saturate(clear * strongest * 25);
    float3 diffuse = lerp(matte(m, cosine), m.base_color * (1 - m.metallic) * (1 - share), clear);

    // Rays that go on cannot meet RtLights, so what the surface reflects of those is added here: exactly where they are sampled,
    // else as if the cell's light came evenly from all sides. Only the share `clear`: the matte rest has it in its color.
    bool known, sampled = (refl.flags & kUseShadowRays) != 0 && a.width < 0.5 * gi_cell_size(refl.gi, s.position);
    float3 direct, bounce = cached(s, float2(u.x + u.y - 1, u.z + to_unit(hash(own, refl.frame, 13)) - 1), direct, known), highlight = share * direct;
    if (sampled)
    {
        direct = lit_directly(s, m, -direction, f0, float4(points(refl.frame, hash(own, 4)), u.z, 0), highlight);
        highlight *= scale;
    }
    if (known && all(direct + bounce <= 0) && gi_updates(refl.gi, s) < 4) known = false;
    if (k == 0) a.found = a.through * m.emissive;
    a.sum += a.through * (m.emissive + diffuse * (direct + bounce) + clear * highlight);
    // Black for light that is not known yet would stay in the averages for many frames. Such a ray does not count instead.
    if (!known && !glows && luminance(a.through * (sampled ? diffuse : diffuse + clear * share)) > 0.02) { a.unknown = true; return false; }
    if (k == 0 && chance > 0 && m.roughness > 0.25) first.rough = true;
    if (chance <= 0 || u.w >= chance) return false;

    a.mirrors = a.mirrors && m.metallic > 0.5 && m.roughness <= kSharp;
    Pixel from = {};
    from.position = s.position;
    from.normal = s.normal;
    from.view = -direction;
    from.n_dot_v = clamp(cosine, 1e-3, 1);
    from.roughness = max(m.roughness, kMinRoughness);
    from.alpha = square(from.roughness);
    from.f0 = luminance(f0);
    float2 ab = lobe_albedo(refl, from.n_dot_v, from.roughness);
    from.albedo = from.f0 * ab.x + ab.y;
    a.opening = max(a.opening, from.alpha);
    a.origin = rt_offset(s);
    if (!depart(from, a.origin, luminance(direct + bounce), hash(own, 5), a.next) || dot(a.next.direction, s.geometric_normal) <= 0 || a.next.lobe_density <= 0)
    {
        // It would have gone on into the surface, as on a ball of flat pieces. A metal has no other light than what the ray did not bring.
        if (!known && all(a.sum <= 0)) a.unknown = true;
        return false;
    }
    // The lobe of the BRDF over its own reflectance, over the density: about 1.
    a.through *= share * (clear / chance * lobe(from, a.next.direction) / (a.next.lobe_density * from.albedo));
    return true;
}
// Light that few rays find is limited, or each find would show as a bright blot: the highlight that a lamp makes on what a rough surface sees, and all that comes
// after it. `usual` is the luminance that the place reflects otherwise, 0: not known. Never what the first surface glows with itself: how often rays find a
// lamp is known, so its light counts in full, also where its glass mirrors a little and the ray goes on.
static const float kLimit = 30;
void hold(inout Path a, float usual)
{
    float limit = kLimit * usual, y = luminance(a.sum - a.found);
    if (usual > 0 && y > limit) a.sum = a.found + (a.sum - a.found) * (limit / y);
}
void finish(uint2 pixel, Path a, float usual)
{
    hold(a, usual);
    refl.traced_out[pixel] = float4(min(a.sum, 60000), clamp(a.distance, 1e-3, kFar) * (a.unknown ? -1 : 1));
}
float usual_light(uint2 pixel)
{
    int2 before = int2(float2(pixel) + 0.5 + refl.motion[pixel]);
    if (any(before < 0) || any(before >= int2(refl.size)) || refl.reset != 0) return 0;
    // On the rim of something the pixel may have shown the rough surface next to it, whose light a soft tile keeps elsewhere.
    return was_soft(refl, before) ? luminance(refl.soft[before / 2].rgb) : refl.trend[before].x;
}

// Light of emissive triangles that the lobe's rays find with less than this share of all finds is counted by the number of rays
// (kRayGlows): small lamps. What fills the lobe has less noise in the mean of the lobe's rays.
static const float kOwnFinds = 0.9;

[shader("compute")][numthreads(64, 1, 1)]
void trace(uint i : SV_DispatchThreadID)
{
    if (i >= min(refl.counters[kCountRays], refl.max_rays)) return;
    uint2 pixel = uint2(refl.rays[i] & 0xFFFF, refl.rays[i] >> 16);
    Pixel p = read_pixel(refl, pixel);
    uint seed = hash(pixel.x, pixel.y);
    refl.traced_ray_out[pixel] = uint2(0, (refl.frame & kRayNow) << 16);  // density 0: it found nothing
    float usual = usual_light(pixel);
    Path a = {};
    a.origin = p.position + p.normal * (0.0005 + 0.0007 * p.along);
    if (!depart(p, a.origin, usual, seed, a.next)) return;
    float footprint = 2 * length(refl.view.up.xyz) / float(refl.size.y);  // of a pixel, per metre
    a.width = footprint * p.along;
    a.opening = max(footprint, p.alpha * 0.5);  // the lobe, unless it is left to noise
    a.through = 1;
    a.mirrors = true;
    First first = {};
    float3 direction = a.next.direction;
    bool aimed = a.next.aimed_at > 0;
    float lobe_density = a.next.lobe_density, unaimed = 1 - a.next.to_emissive;
    bool more = follow(a, 0, seed, first);
    if (first.density <= 0) return;
    bool counted = false;
    if (!aimed)
    {
        // How often the lobe was followed in this direction. That differs from ray to ray, so all of them have to know it: else light
        // that aimed rays leave to the lobe would count too little against theirs.
        float followed = unaimed * lobe_density;
        if (first.glows)
        {
            // Aimed rays find this light too. Each way brings the share in which it is the better one, and both add up to all of it.
            float share = followed / first.density;
            counted = share < kOwnFinds;
            a.sum *= share;
            a.through *= share;
        }
        first.density = followed;
    }
    float2 motion = 0;
    if (first.hit.valid() && any(first.moved != 0))
    {
        // The image of something that moves, moves too, mirrored at the surface.
        float3 image = p.position - p.view * first.hit.t;
        float3 then = refl.previous.pixel(image + first.moved - 2 * dot(first.moved, p.normal) * p.normal, refl.size), still = refl.previous.pixel(image, refl.size);
        if (then.z > 0 && still.z > 0) motion = then.xy - still.xy;
    }
    refl.traced_ray_out[pixel] = uint2(pack_normal(direction), f32tof16(min(first.density, 60000)) | ((refl.frame & kRayNow) | (first.rough ? kRayRough : 0) | (aimed ? kRayAimed : counted ? kRayGlows : 0)) << 16);
    refl.traced_motion_out[pixel] = motion;
    if (more)
    {
        // A highlight on the first surface is limited here, and what comes later on its own.
        hold(a, p.roughness > kSharp ? usual : 0);
        a.found = a.sum;
        uint slot;
        InterlockedAdd(refl.counters[kCountOnward], 1, slot);
        if (slot < refl.max_onward)
        {
            if (slot % 64 == 0) InterlockedAdd(refl.counters[kCountOnwardArgs], 1);
            float3 through = min(a.through, 60000), sum = min(a.sum, 60000);
            refl.onward[slot] = { pixel.x | pixel.y << 16, a.origin.x, a.origin.y, a.origin.z, pack_normal(a.next.direction), f32tof16(through.r) | f32tof16(through.g) << 16,
                                  f32tof16(through.b) | f32tof16(sum.r) << 16, f32tof16(sum.g) | f32tof16(sum.b) << 16, a.next.lobe_density, a.next.aimed_at,
                                  f32tof16(a.next.to_emissive) | f32tof16(a.opening) << 16, a.width, a.mirrors ? a.distance : -a.distance };
            return;
        }
        // No room left: go on right here.
        for (uint k = 1; follow(a, k, seed, first); ++k) InterlockedAdd(refl.counters[kCountSecond], 1);
        InterlockedAdd(refl.counters[kCountSecond], 1);
        finish(pixel, a, p.roughness > kSharp ? usual : 0);
        return;
    }
    finish(pixel, a, 0);
}

[shader("compute")][numthreads(64, 1, 1)]
void go_on(uint i : SV_DispatchThreadID)
{
    if (i >= min(refl.counters[kCountOnward], refl.max_onward)) return;
    Onward o = refl.onward[i];
    uint2 pixel = uint2(o.pixel & 0xFFFF, o.pixel >> 16);
    Path a = {};
    a.origin = float3(o.origin_x, o.origin_y, o.origin_z);
    a.next = { unpack_normal(o.direction), o.lobe_density, f16tof32(o.to_emissive_opening & 0xFFFF), o.aimed_at };
    a.through = float3(f16tof32(o.through_rg & 0xFFFF), f16tof32(o.through_rg >> 16), f16tof32(o.through_b_sum_r & 0xFFFF));
    a.sum = a.found = float3(f16tof32(o.through_b_sum_r >> 16), f16tof32(o.sum_gb & 0xFFFF), f16tof32(o.sum_gb >> 16));
    a.width = o.width;
    a.opening = f16tof32(o.to_emissive_opening >> 16);
    a.distance = abs(o.distance);
    a.mirrors = o.distance >= 0;
    uint seed = hash(pixel.x, pixel.y), k = 1;
    First unused = {};
    while (follow(a, k, seed, unused)) ++k;
    InterlockedAdd(refl.counters[kCountSecond], k);
    finish(pixel, a, refl.surface[pixel].x > kSharp ? usual_light(pixel) : 0);
}
