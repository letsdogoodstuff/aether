// The light around surfaces that let light through (glass_light.slang), and what the nearest of them mirrors. Rays that hit
// something read the light there from the irradiance cache of the realtime GI, as reflections of opaque surfaces do.
import gi_lookup;
import rt_scene;
import rt_lights;
import brdf;
import aether.trace;
import common;
import atmosphere;
import air;
import glass_light;
import glass_pass;

struct Params
{
    RtScene scene;
    GiLookup gi;  // only with global illumination
    Frame frame;
    Air air;
    Texture2D<float> depth;
    SamplerState clamped;
    Texture2DArray<float4> before;   // the grid of the previous frame
    WTexture2DArray<float4> grid;
    Texture2DArray<float4> around;   // the grid of this one
    Texture2DArray<float4> air_light;
    Texture2D<uint4> nearest;        // of the layer
    Texture2D<uint2> matt;
    RWTexture2D<float4> layer;
    uint turn;
    uint known;   // 1: `before` is from the previous frame, 2: and the view is the same
    float limit;  // of rays that a cell remembers
    uint pad;
    uint2 end;
}
ParameterBlock<Params> params;

static const uint kRays = 2, kAtFirst = 12;  // per cell and frame
static const uint kSteps = 3;                // until a ray must be outside, as in openness.slang
static const float kReachesSky = 0.8;        // of them where nothing is in the way; the same

// As sample_2d, but with four numbers that belong together: two calls of that one go up in step, so they would only ever meet along
// a line. This is the R4 sequence.
float4 sample_4d(uint2 pixel, uint dimension, uint number)
{
    uint h = hash(pixel.x + hash(pixel.y + hash(dimension)));
    uint4 v = uint4(h, hash(h), hash(h + 1), hash(h + 2)) + number * uint4(3679390609u, 3152041523u, 2700274807u, 2313257605u);
    return float4(v >> 8) / 16777216.0;
}
float3 on_sphere(float2 u)
{
    float z = 1 - 2 * u.x, r = sqrt(max(0, 1 - z * z)), phi = 2 * kPi * u.y;
    return float3(r * cos(phi), r * sin(phi), z);
}

struct Cell { float3 position; float4 value[4]; float count; float width; }
// A new point in it for each frame, which lies in front of what is opaque: so no light comes through walls. And what is known.
Cell cell_at(uint3 id, uint kinds)
{
    Cell c = {};
    float2 size = float2(params.frame.size);
    float4 u = sample_4d(id.xy, 100 + id.z, params.turn);
    float2 at = min((float2(id.xy) + u.xy) / float2(kGlassGrid.xy) * size, size - 0.5);
    float along = distance_of(id.z - 0.5 + u.z);
    float depth = params.depth.Load(int3(uint2(at), 0));
    if (depth > 0) along = min(along, params.frame.distance(depth) * 0.98);
    c.position = params.frame.position(at, along);
    c.width = 2 * length(params.frame.up.xyz) / kGlassGrid.y * (params.frame.orthographic() ? 1 : along);
    if (params.known == 0) return c;
    float3 before = float3((float2(id.xy) + 0.5) / float2(kGlassGrid.xy), id.z);
    if ((params.known & 2) == 0)
    {
        float4 clip = mul(float4(params.frame.position(before.xy * size, distance_of(id.z)), 1), params.frame.previous_clip_from_world);
        if (clip.w <= 1e-6) return c;
        before = float3(clip.xy / clip.w * float2(0.5, -0.5) + 0.5, slice_at(params.frame.distance(clip.z / clip.w)));
        if (any(before.xy < 0) || any(before.xy > 1)) return c;
    }
    for (uint k = 0; k < kinds; ++k) c.value[k] = grid_value(params.before, params.clamped, before.xy, before.z, k);
    c.count = grid_value(params.before, params.clamped, before.xy, before.z, kCount).x;
    return c;
}
void keep(uint3 id, float4 value, uint kind)
{
    // Rounded up or down by chance: what a frame adds is often less than the steps of half floats.
    float4 step = asfloat(max(asuint(value) & 0x7F800000, 0x38800000)) / 1024;
    value = floor(value / step + sample_2d(id.xy, 300 + id.z * 4 + kind, params.turn).x) * step;
    params.grid.Store(uint3(id.xy, id.z + kind * kGlassGrid.z), value);
}

// In nits, what leaves the surface at a ray's end against the ray. `width`: of the bundle of rays that this one stands for.
// `aimed`: how many points on emitters are sampled as well, for each ray over all directions; they share by the balance heuristic
// (Veach 1997). `sharp`: for a mirror, which no emitters are sampled for, and which also shows what is only seen.
bool light_at(RtHit hit, float3 direction, float width, float4 u, bool sharp, float aimed, out float3 light)
{
    light = 0;
    if (!hit.valid()) { light = rt_sky(params.scene, direction); return true; }
    RtSurface s = rt_surface(params.scene, hit, direction);
    RtHitMaterial m = rt_material(params.scene, s, width, abs(dot(s.geometric_normal, direction)));
    float3 direct, bounce;
    bool known = gi_irradiance(params.gi, params.scene, s, u.xy - 0.5, direct, bounce);
    if (m.only_seen && !sharp) m.emissive = 0;  // the glass of a lamp, whose light counts by itself
    m.emissive /= 1 + 4 * kPi * aimed * rt_emissive_density(params.scene, s, direction, hit.t);
    // The cells of the cache are too coarse for shadows in a mirror.
    if (sharp && width < 0.5 * gi_cell_size(params.gi, s.position))
    {
        direct = 0;
        float3 origin = rt_offset(s);
        float total = 0, chosen_weight = 0;
        uint chosen = kRtNone;
        for (uint i = 0; i <= params.scene.light_count; ++i)
        {
            bool last = i == params.scene.light_count;
            if (last && chosen == kRtNone) break;
            RtLight lamp = params.scene.lights[last ? chosen : i];
            float weight = last ? chosen_weight / total : 1;
            if (!last)
            {
                float adds = rt_light_importance(lamp, origin, s.normal);
                if (adds <= 0) continue;
                if (lamp.type != kRtDirectional)
                {
                    total += adds;
                    float share = adds / total;
                    if (u.z < share) { chosen = i; chosen_weight = adds; u.z /= share; }
                    else u.z = (u.z - share) / (1 - share);
                    continue;
                }
            }
            RtLightSample l = rt_sample_light(lamp, origin, u.xw);
            float cosine = dot(s.normal, l.direction);
            if (!l.valid() || cosine <= 0 || dot(s.geometric_normal, l.direction) <= 0) continue;
            if (lamp.casts_shadows != 0 && rt_any(params.scene, { origin, 0, l.direction, l.distance })) continue;
            direct += l.light * (cosine / (weight * kPi));
        }
    }
    light = m.emissive + m.base_color * (direct + bounce);
    return known || any(m.emissive > 0);
}

// Needs RtScene::intersection(), as all here.
[shader("compute")][numthreads(4, 4, 4)]
void gather_light(uint3 id : SV_DispatchThreadID)
{
    if (any(id >= kGlassGrid)) return;
    Cell c = cell_at(id, 3);
    uint rays = c.count < kAtFirst ? kAtFirst : kRays, aimed = params.scene.emissive_count > 0 ? rays / 2 : 0;
    float usual = luminance(float3(c.value[0].x, c.value[1].x, c.value[2].x));
    float3 mean = 0;
    float3x3 toward = 0;
    float found = 0;
    for (uint i = 0; i < rays; ++i)
    {
        uint number = params.turn * kAtFirst + i;
        float4 u = sample_4d(id.xy, 400 + id.z, number);
        float3 d = on_sphere(u.xy), light;
        RtHit hit = rt_closest(params.scene, { c.position, 0, d, 1e5 });
        if (!light_at(hit, d, c.width + max(hit.t, 0) * 0.5, float4(u.zw, 0, 0), false, float(aimed) / float(rays), light)) continue;
        // A ray that happens on a small lamp would show for many frames.
        if (c.count >= kAtFirst) light *= min(1, 16 * usual / max(luminance(light), 1e-9) + 1e-3);
        mean += light;
        toward[0] += light.r * d;
        toward[1] += light.g * d;
        toward[2] += light.b * d;
        ++found;
    }
    // Rays alone would find a small lamp so seldom that its light came in patches.
    for (uint i = 0; i < aimed; ++i)
    {
        uint number = params.turn * kAtFirst + i;
        RtEmissiveSample e = rt_sample_emissive(params.scene, c.position, sample_4d(id.xy, 700 + id.z, number));
        if (e.sample.density <= 0) continue;
        float3 to = rt_offset(e.position, e.normal, e.extent) - c.position;  // just before the triangle itself
        float away = max(length(to), 1e-6);
        if (rt_any(params.scene, { c.position, 0, to / away, away })) continue;
        float3 light = e.sample.light * (found * e.sample.density / (4 * kPi * aimed * e.sample.density + rays));
        mean += light;
        toward[0] += light.r * e.sample.direction;
        toward[1] += light.g * e.sample.direction;
        toward[2] += light.b * e.sample.direction;
    }
    float count = min(c.count + found, params.limit), weight = found > 0 ? 1 / max(count, found) : 0;
    for (uint k = 0; k < 3; ++k) keep(id, c.value[k] + (float4(mean[k], 3 * toward[k]) - c.value[k] * found) * weight, k);
    keep(id, float4(count, 0, 0, 0), kCount);
}

[shader("compute")][numthreads(4, 4, 4)]
void gather_openness(uint3 id : SV_DispatchThreadID)
{
    if (any(id >= kGlassGrid)) return;
    Cell c = cell_at(id, 1);
    uint rays = c.count < kAtFirst ? kAtFirst : kRays;
    float out = 0;
    for (uint i = 0; i < rays; ++i)
    {
        uint number = params.turn * kAtFirst + i;
        float4 random = sample_4d(id.xy, 400 + id.z, number);
        Ray ray = { c.position, 0, on_sphere(random.xy), 1e6 };
        for (uint k = 0; k < kSteps; ++k)
        {
            RtHit hit = rt_closest(params.scene, ray, kRtMaskShadow);
            if (!hit.valid()) { ++out; break; }
            RtSurface s = rt_surface(params.scene, hit, ray.direction);
            float2 u = k == 0 ? random.zw : sample_2d(id.xy, 500 + id.z, number);
            float3 t, b;
            basis(s.geometric_normal, t, b);
            float r = sqrt(u.x), phi = 2 * kPi * u.y;
            ray.origin = rt_offset(s);
            ray.direction = t * (r * cos(phi)) + b * (r * sin(phi)) + s.geometric_normal * sqrt(1 - u.x);
        }
    }
    float count = min(c.count + rays, params.limit);
    float shown = c.value[0].y + (out - c.value[0].y * rays) / count;  // y: the share itself
    keep(id, float4(saturate(shown / kReachesSky), shown, 0, 0), kOpen);
    keep(id, float4(count, 0, 0, 0), kCount);
}

// What reaches the eye, times exposure, of light that the nearest surface of the layer sends to it.
float3 as_seen(float3 light, float2 at, float3 way, float along)
{
    light *= params.frame.exposure;
    if (!params.air.any()) return light;
    float reach = length(way);
    float2 uv = at / float2(params.frame.size);
    return light * (through_air(params.air, params.air_light, params.clamped, 1, uv, way.y / reach, along * reach / 1000) -
                    through_air(params.air, params.air_light, params.clamped, 0, uv, way.y / reach, along * reach / 1000));
}
void add_to_layer(uint2 pixel, float3 light)
{
    float4 layer = params.layer[pixel];
    params.layer[pixel] = float4(clamp(layer.rgb + light, -65000, 65000), layer.a);
}

// The light that the nearest surface sends back in all directions, from the irradiance cache in the place of the grid. The cells
// of the grid are as deep as a third of their distance: far away, what lies in the shade of a bridge was lit by the open sky.
[shader("compute")][numthreads(8, 8, 1)]
void light_nearest(uint3 id : SV_DispatchThreadID)
{
    uint2 pixel = id.xy;
    if (any(pixel >= params.frame.size)) return;
    uint2 near = params.nearest.Load(int3(pixel, 0)).xy, matt = params.matt.Load(int3(pixel, 0));
    if (near.y == 0 || matt.x == 0) return;
    float along = asfloat(near.y);
    float2 at = params.frame.sample_point(pixel);
    float3 way = params.frame.view_direction(at);
    RtSurface s = {};
    s.position = params.frame.position(at, along);
    s.normal = s.geometric_normal = unpack_normal(matt.y);
    // Spread over the neighbours, so that the cells do not show.
    float4 u = sample_4d(pixel, 74, params.frame.index);
    float3 lamps, others;  // the first are in the layer already
    if (!gi_irradiance(params.gi, params.scene, s, u.xy + u.zw - 1, lamps, others)) return;
    float3 assumed = light_around(params.around, params.clamped, at / float2(params.frame.size), along).onto(s.normal);
    add_to_layer(pixel, as_seen(unpack_share(matt.x) * (others - assumed), at, way, along));
}

// Puts what a ray finds in the place of what the layer took from the grid for the reflection of its nearest surface.
[shader("compute")][numthreads(8, 8, 1)]
void mirror(uint3 id : SV_DispatchThreadID)
{
    uint2 pixel = id.xy;
    if (any(pixel >= params.frame.size)) return;
    uint4 near = params.nearest.Load(int3(pixel, 0));
    if (near.y == 0) return;
    float4 how = unpack_mirror(near.z);
    float sharp = 1 - smoothstep(0.4, 0.6, how.w);  // the grid is enough for rough ones
    float3 share = how.rgb * sharp;
    if (all(share <= 0)) return;
    float along = asfloat(near.y);
    float2 at = params.frame.sample_point(pixel);
    float3 way = params.frame.view_direction(at), n = unpack_normal(near.x), v = -normalize(way);
    float3 position = params.frame.position(at, along), r = reflect(-v, n);
    float3 assumed = light_around(params.around, params.clamped, at / float2(params.frame.size), along).from(r);

    float rough = max(how.w, kMinRoughness), alpha = rough * rough;
    float3 t, b;
    basis(n, t, b);
    float4 u = sample_4d(pixel, 70, params.frame.index);
    float3 h = sample_visible_normal(normalize(float3(dot(v, t), dot(v, b), max(dot(v, n), 1e-3))), alpha, sample_2d(pixel, 72, params.frame.index));
    float3 d = reflect(-v, normalize(t * h.x + b * h.y + n * h.z));
    if (dot(d, n) <= 0) d = r;
    float pixel_size = 2 * length(params.frame.up.xyz) / params.frame.size.y;
    RtHit hit = rt_closest(params.scene, { position + n * (0.0005 + 0.0007 * along), 0, d, 1e5 });
    float3 light;
    if (!light_at(hit, d, pixel_size * along + max(hit.t, 0) * max(pixel_size, alpha * 0.5), u, true, 0, light)) return;
    add_to_layer(pixel, as_seen(share * (light - assumed), at, way, along));
}
