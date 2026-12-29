// The block all reflection passes share, and what they have in common. Matches engine/radiance/reflections/src/gpu_types.h.
//
// What the result means: the radiance that a surface reflects by the specular part of shaders/brdf.slang, divided by
// Surface.reflectance, in nits. In other words the mean of the arriving radiance, weighted by the lobe. Multiply it by
// Surface.reflectance to get the reflected light. It contains emissive surfaces, the sky and all light that surfaces send on, but
// no analytic light as seen directly: their highlights belong to the direct pass.
module refl;
import gi_math;
import gi_lookup;
import rt_scene;
import brdf;

public static const float kFar = 60000;        // distance given for the sky; fits a half float

// Surfaces smoother than kRaysOnly are seen by rays alone, rougher than kProbesOnly by screen probes alone, with a blend between.
// What is only seen fades by that too, since the probes leave it out; the path tracer follows it, see mirrors_glow in path_trace.slang.
public static const float kRaysOnly = 0.35, kProbesOnly = 0.5;
// Up to here every pixel traces a ray and nothing is shared between pixels, so that mirrors stay sharp.
public static const float kSharp = 0.1;

public struct View
{
    public float4x4 clip_from_world;           // without jitter; mul(vector, matrix)
    public float4 eye;
    public float4 forward;                     // w: near plane
    public float4 right;                       // half the image's width at distance 1. w: far plane
    public float4 up;

    // Distance along the viewing direction. Depth is reversed: 1 at the near plane, 0 at the far plane and in the sky.
    public float distance(float depth) { float n = forward.w, f = right.w; return n * f / (n + depth * (f - n)); }
    // `at`: in pixels, the centre of the first one is (0.5, 0.5).
    public float3 across(float2 at, uint2 size) { float2 p = at / float2(size) * 2 - 1; return forward.xyz + right.xyz * p.x - up.xyz * p.y; }
    // xy: pixel coordinates, z: distance along the viewing direction, 0 or less if behind it.
    public float3 pixel(float3 world, uint2 size)
    {
        float4 c = mul(float4(world, 1), clip_from_world);
        return float3((float2(c.x, -c.y) / max(c.w, 1e-6) * 0.5 + 0.5) * float2(size), c.w);
    }
}

public struct Refl
{
    public RtScene scene;
    public GiLookup gi;
    public View view, previous;

    // The G-buffer, in the formats of shaders/gbuffer.slang.
    public Texture2D<float> depth;
    public Texture2D<uint2> normal;       // packed normal, instance + 1
    public Texture2D<float4> albedo;
    public Texture2D<float4> surface;     // roughness, metallic
    public Texture2D<float2> motion;      // to the previous position, in pixels, y down

    public Texture2D<float> light_change;
    public Texture2D<float4> irradiance;

    public RWStructuredBuffer<uint> rays;       // pixels that trace in this frame, x | y << 16
    public RWStructuredBuffer<uint> counters;   // see kCount*
    public RWStructuredBuffer<uint2> blurred;   // per screen probe a map, half4: radiance, 1 / distance
    public RWStructuredBuffer<uint> kernel;     // per texel of a blurred map kTaps texels of the probe's map, | weight (half) << 16
    public RWStructuredBuffer<Onward> onward;   // rays that smooth surfaces send on
    public RWStructuredBuffer<uint> tiles;      // of 8x8 pixels, x | y << 16: those of kCountRayTiles, of kCountRoughTiles and of kCountSoftTiles, `tile_count` places each
    public RWStructuredBuffer<uint> kinds;      // of each tile, kTile*
    public RWStructuredBuffer<uint> old_kinds;  // of the previous frame

    public Texture2D<float4> traced;            // per ray: radiance, distance to the hit; negative: some of its light is not known yet
    public RWTexture2D<float4> traced_out;
    public Texture2D<uint2> traced_ray;         // direction (packed), density (half), frame << 16 and kRay*
    public RWTexture2D<uint2> traced_ray_out;
    public Texture2D<float2> traced_motion;     // what the hit's own motion adds to that of its image, in pixels
    public RWTexture2D<float2> traced_motion_out;
    public Texture2D<float4> history;           // radiance, frames in it
    public RWTexture2D<float4> history_out;
    public Texture2D<float4> trend;             // short average of the luminance, deviation of single frames, distance to what is reflected, frames for which the average stays short
    public RWTexture2D<float4> trend_out;
    public Texture2D<float4> soft;              // instead of history and trend in soft tiles, one for 2x2 pixels: radiance, frames in it
    public RWTexture2D<float4> soft_out;
    public Texture2D<uint2> packed;             // depth, roughness and normal in one, to read neighbours; see Near
    public Texture2D<uint2> old_packed;         // of the previous frame
    public RWTexture2D<uint2> packed_out;
    public Texture2D<float4> result;
    public RWTexture2D<float4> result_out;
    public RWTexture2D<float4> view_out;
    public SamplerState linear;
    public Texture2D<float2> table;             // see lobe_albedo
    public RWTexture2D<float2> table_out;

    public uint2 size;
    public float2 jitter;           // of the G-buffer's sample points, in pixels, y down
    public float2 previous_jitter;
    public uint frame;              // from 1
    public uint reset;              // 1: nothing on the screen before is usable
    public uint max_rays;           // primary reflection rays per frame
    public uint resolve_samples;    // neighbours whose rays a pixel shares
    public uint probe_samples;      // directions per pixel read from screen probes; three times as many on metals
    public uint flags;              // kUse*
    public float max_history;       // frames
    public float scale;             // of the view
    public uint shown;              // view number
    public uint relit;              // frames for which a change of an analytic light or the sky is still expected to show
    public uint bounces;            // how often smooth surfaces reflect a ray on after the first
    public uint tile_count;
    public uint max_onward;
    public uint moving;             // 1: some object moved, so traced_motion has something to say
}
public static const uint kUseShadowRays = 1, kUseFewerRays = 2, kUseResolve = 4, kUseTemporal = 8, kUseFilter = 16, kUseProbes = 32, kUseVirtualMotion = 64, kUseCacheJitter = 128, kUseEmissiveRays = 256;
public static const uint kStillRelit = 8;     // `relit` stays at this while lights change in every frame
public static const uint kCameraRests = 512;  // in `flags`: the view is exactly that of the frame before
public static const uint kLocalChange = 2048; // the light-change map is valid for this frame
public static const uint kUseIrradiance = 4096;
public static const uint kUnsettled = 1024;   // in `flags`: something in the scene changed not long ago, or the image is new

// What a pixel's ray in traced_ray has to say.
public static const uint kRayNow = 0x1FFF;     // the frame's lower bits, to tell rays of this frame from older ones
public static const uint kRayAimed = 0x8000;   // it was sent to an emissive triangle, else into the lobe; its density is of both ways together
public static const uint kRayRough = 0x2000;   // it went on from a rough surface, or took one of the things that water shows
public static const uint kRayGlows = 0x4000;   // it follows the lobe and met an emissive triangle that aimed rays find often as well

public static const uint kCountRays = 0;       // primary rays wanted
public static const uint kCountArgs = 4;       // 3 values: groups of 64 rays
public static const uint kCountSecond = 8;     // rays after a second reflection
public static const uint kCountShadow = 9;     // shadow rays
public static const uint kCountDark = 10;      // hits whose cell had no light yet
public static const uint kCountRayTiles = 12;    // 3 values: tiles with pixels that rays serve
public static const uint kCountRoughTiles = 16;  // 3 values: tiles with other pixels, that probes serve alone or that show the sky
public static const uint kCountOnward = 20;      // rays to go on with
public static const uint kCountOnwardArgs = 24;  // 3 values: groups of 64 of them
public static const uint kCountSoftTiles = 28;   // 3 values: half as many groups as there are soft tiles; then the number of those tiles
public static const uint kCounters = 32;

// What a tile holds. Soft: only surfaces that are no metals and too rough for rays, and perhaps sky. They reflect little and evenly.
public static const uint kTileMixed = 0, kTileSoft = 1, kTileSky = 2;
uint kind_place(Refl r, uint2 pixel) { return pixel.y / 8 * ((r.size.x + 7) / 8) + pixel.x / 8; }
public bool is_soft(Refl r, uint2 pixel) { return r.kinds[kind_place(r, pixel)] == kTileSoft; }
public bool was_soft(Refl r, uint2 pixel) { return r.old_kinds[kind_place(r, pixel)] == kTileSoft; }

// What Refl.packed holds of a pixel.
public struct Near
{
    public float along;        // distance along the viewing direction, 0: sky. Exact to 1 / 65536
    public float roughness;    // to 1 / 255
    public float3 normal;
    public __init(uint2 v)
    {
        along = asfloat(v.x & ~0xFFu);
        roughness = float(v.x & 0xFF) / 255;
        normal = unpack_normal(v.y);
    }
}
public uint2 pack_near(float along, float roughness, uint normal) { return uint2((asuint(along) & ~0xFFu) | uint(saturate(roughness) * 255 + 0.5), normal); }

// A ray that goes on from a smooth surface met by a reflection ray.
public struct Onward
{
    public uint pixel;                         // x | y << 16
    public float origin_x, origin_y, origin_z;
    public uint direction;                     // packed
    public uint through_rg, through_b_sum_r, sum_gb;  // halves: the share of its light that reaches the pixel, the light so far
    public float lobe_density, aimed_at;       // see Departure
    public uint to_emissive_opening;           // halves
    public float width;
    public float distance;                     // negative once a surface was no mirror
}

public struct Pixel
{
    public float3 position, normal, view;
    public float along;        // distance along the viewing direction, 0: sky
    public float roughness, alpha, n_dot_v;
    public float f0;           // luminance
    public float albedo;       // the integral of `lobe` over all directions
    public bool valid() { return along > 0; }
}
public Pixel read_pixel(Refl r, uint2 at)
{
    Pixel p = {};
    float depth = r.depth[at];
    if (depth <= 0) return p;
    p.along = r.view.distance(depth);
    float3 across = r.view.across(float2(at) + 0.5 + r.jitter, r.size);
    p.position = r.view.eye.xyz + across * p.along;
    p.view = -normalize(across);
    p.normal = unpack_normal(r.normal[at].x);
    float2 rm = r.surface[at].xy;
    p.roughness = max(rm.x, kMinRoughness);
    p.alpha = p.roughness * p.roughness;
    p.n_dot_v = clamp(dot(p.normal, p.view), 1e-3, 1);
    p.f0 = lerp(0.04, luminance(r.albedo[at].rgb), rm.y);
    float2 ab = lobe_albedo(r, p.n_dot_v, p.roughness);
    p.albedo = p.f0 * ab.x + ab.y;
    return p;
}

// Compute the history depth consistently at all levels of roughness,
// including the single sample chosen for each soft 2x2 tile.
public float surface_depth(Refl r, Pixel p, float3 stationary, float2 before)
{
    if ((r.flags & kCameraRests) != 0) return p.along;
    return history_depth(stationary, before, p.position - r.view.eye.xyz, r.previous.clip_from_world, r.size);
}

// The share of a pixel's reflection that rays provide; probes give the rest.
// Match classification, sampling and rejection of history at the same
// threshold. Mirrors retain their ray even at minimum nonzero detail.
public float reduced_detail(Refl r) { return float((r.flags >> 16) & 255u) / 255.0; }
public float rays_only(Refl r) { return lerp(kRaysOnly, kSharp, reduced_detail(r)); }
public float probes_only(Refl r) { return lerp(kProbesOnly, 0.21, reduced_detail(r)); }
public float ray_share(Refl r, float roughness)
{
    // Tile classification and all three consumers must agree even at a
    // movable cutoff. Some read Near, others the original surface texture.
    if (reduced_detail(r) > 0) roughness = floor(saturate(roughness) * 255 + 0.5) / 255;
    return (r.flags & kUseProbes) == 0 ? 1 : 1 - smoothstep(rays_only(r), probes_only(r), roughness);
}
public uint2 tile_corner(uint tile) { return uint2(tile & 0xFFFF, tile >> 16) * 8; }

// Whether a pixel traces a ray in this frame. Rough surfaces share rays between neighbours, so they need fewer: one per 2 pixels,
// then one per 4, taking turns.
public uint2 quad_pixel(uint2 quad, uint frame)
{
    uint turn = (frame + hash(quad.x, quad.y)) & 3;
    return uint2(turn & 1, (turn ^ turn >> 1) & 1);  // so that opposite corners follow each other
}
public uint ray_interval(Refl r, float roughness)
{
    if ((r.flags & kUseResolve) == 0 || roughness <= kSharp) return 1;
    return roughness <= 0.2 && (r.flags & kUseFewerRays) == 0 ? 2 : 4;
}
public bool traces(Refl r, uint2 pixel, float roughness)
{
    if (ray_share(r, roughness) <= 0) return false;
    uint interval = ray_interval(r, roughness);
    if (interval == 1) return true;
    uint2 q = quad_pixel(pixel / 2, r.frame), in = pixel & 1;
    if (interval == 2) return (in.x ^ in.y) == (q.x ^ q.y);  // a diagonal
    return all(in == q);
}

// The same points as sobol() of gi_math, without its loop over 32 bits: bit k of the second dimension is the parity of all bits of
// the index whose place contains the bits of k.
public float2 points(uint index, uint seed)
{
    uint x = owen_scramble(reversebits(index), hash(seed)), w = reversebits(x);
    w ^= w >> 16;
    w ^= (w >> 8) & 0x00FF00FF;
    w ^= (w >> 4) & 0x0F0F0F0F;
    w ^= (w >> 2) & 0x33333333;
    w ^= (w >> 1) & 0x55555555;
    // reversebits(y) is w, and the scramble wants its argument reversed.
    return float2(to_unit(reversebits(owen_scramble(reversebits(x), hash(seed + 1)))), to_unit(reversebits(owen_scramble(w, hash(seed + 2)))));
}

// Scale and bias of f0 for the directional albedo of single scattering, the integral of `lobe`.
public float2 lobe_albedo(Refl r, float n_dot_v, float roughness)
{
    return r.table.SampleLevel(r.linear, (float2(clamp(n_dot_v, 1e-3, 1), max(roughness, kMinRoughness)) * (kTableSize - 1) + 0.5) / kTableSize, 0);
}
// Surface.reflectance of brdf.slang.
public float3 reflectance(Refl r, float3 f0, float n_dot_v, float roughness)
{
    float2 ab = lobe_albedo(r, n_dot_v, roughness);
    return min((f0 * ab.x + ab.y) * (1 + f0 * (1 / max(ab.x + ab.y, 1e-3) - 1)), 1);
}

// A direction from the visible normals of the GGX lobe. False if it leads below the surface.
public bool sample_lobe(Pixel p, float2 u, out float3 direction, out float density)
{
    float3 t, b;
    basis(p.normal, t, b);
    float3 v = normalize(float3(dot(p.view, t), dot(p.view, b), max(dot(p.view, p.normal), 1e-3)));
    float3 h = sample_visible_normal(v, p.alpha, u), l = reflect(-v, h);
    direction = normalize(t * l.x + b * l.y + p.normal * l.z);
    float alpha2 = p.alpha * p.alpha, k = h.z * h.z * (alpha2 - 1) + 1;
    density = visible_normal_pdf(v.z, alpha2 / (kPi * k * k), alpha2);
    return l.z > 1e-4;
}
public float lobe_density(Pixel p, float3 direction)  // with which sample_lobe chooses it
{
    float alpha2 = p.alpha * p.alpha;
    return visible_normal_pdf(p.n_dot_v, ggx_d(p.normal, normalize(p.view + direction), alpha2), alpha2);
}
// A lobe leans from the mirrored direction (1) towards the normal (0), the more the rougher the surface and the flatter the view.
// After Lagarde and de Rousiers 2014, whose formula fits views from above with alpha and flat ones with roughness. Compared with
// the mean direction of our own lobe for roughness 0.4 to 0.9 and 20 to 80 degrees, this blend is off by 0.07 at most.
float lean_by(float r) { return (1 - r) * (sqrt(1 - r) + r); }
public float lobe_lean(Pixel p) { return saturate(lerp(lean_by(p.roughness), lean_by(p.alpha), saturate(1.2 * p.n_dot_v - 0.15))); }

// What light from a direction counts for in the reflection: the specular BRDF times the cosine, for the luminance of f0.
public float lobe(Pixel p, float3 direction)
{
    float n_dot_l = dot(p.normal, direction);
    if (n_dot_l <= 1e-4) return 0;
    float3 h = normalize(p.view + direction);
    float alpha2 = p.alpha * p.alpha;
    float x = 1 - saturate(dot(p.view, h)), x2 = x * x;
    return ggx_d(p.normal, h, alpha2) * smith_v(p.n_dot_v, n_dot_l, alpha2) * n_dot_l * (p.f0 + (1 - p.f0) * x2 * x2 * x);
}

// The light of a rough reflection: directions chosen from the true lobe, looked up in the maps of screen probes. refl_blur softens
// those maps a little, or a small bright source would fill one texel and turn into noise. It must stay a little: blurring by the
// whole lobe leaves no noise at all, but real lobes are not round, and a plate of roughness 0.6 came out 15% too bright.
public static const uint kMapSide = 8, kMapTexels = 64;  // of a probe's map, as in the realtime GI
public static const float kBlur = 0.2;  // radians, the deviation of the blur. Texels are 0.44 apart, so 9 of them hold all of it
public static const uint kTaps = 9;

// How far the lobe blurs what it shows at a distance, in pixels: nothing where things touch. Reuse and filters stay well within.
public float lobe_blur(Refl r, Pixel p, float distance)
{
    return 2 * p.alpha * distance / (distance + p.along) * float(r.size.y) / (2 * length(r.view.up.xyz));
}

public struct Gathered
{
    public float3 light;
    public float variance;  // of the luminance
    public float nearness;  // 1 / distance
    public bool found;
}
float4 look_up(Refl r, uint probe, float3 direction)  // radiance, 1 / distance
{
    // One texel: the maps are smooth, and mixing four would blur once more, which brightened that plate by 4%.
    uint2 t = min(uint2(oct_encode(direction) * kMapSide), kMapSide - 1);
    return unpack_half4(r.blurred[probe * kMapTexels + t.y * kMapSide + t.x]);
}
// `number` counts the sets of `count` directions drawn from the sequence that `seed` names. `at` in 0 to 1 decides on the first probes,
// and if `even`, also on the others.
// The mean light around a pixel, from the nearest screen probe: a guess for a mirror that nothing better is known for yet.
public float3 mean_of_probe(Refl r, uint2 pixel, Pixel p)
{
    uint probe = gi_probe_near(r.gi, pixel, p.position, p.normal, p.along, 0.5);
    if (probe == kNoProbe) return 0;
    float4 sum = 0;
    for (uint i = 0; i < kMapTexels; i += 3)
    {
        float4 v = unpack_half4(r.blurred[probe * kMapTexels + i]);
        if (v.w >= 0) sum += float4(v.rgb, 1);
    }
    return sum.rgb / max(sum.w, 1);
}
// Or, where that one knows none yet either, from those 16, 32, 64 and 128 pixels away.
public float3 mean_around(Refl r, uint2 pixel, Pixel p)
{
    static const int2 kSides[4] = { int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1) };
    float3 near = mean_of_probe(r, pixel, p);
    for (uint ring = 0; ring < 4 && all(near <= 0); ++ring)
    {
        float count = 0;
        for (uint i = 0; i < 4; ++i)
        {
            float3 v = mean_of_probe(r, uint2(clamp(int2(pixel) + kSides[i] * (16 << ring), 0, int2(r.size) - 1)), p);
            if (any(v > 0)) { near += v; count += 1; }
        }
        near /= max(count, 1);
    }
    return near;
}
public Gathered gather_probes(Refl r, uint2 pixel, Pixel p, uint count, uint number, uint seed, float2 at, bool even)
{
    Gathered o = {};
    uint probe = kNoProbe;
    float3 t, b;
    basis(p.normal, t, b);
    float3 v = normalize(float3(dot(p.view, t), dot(p.view, b), max(dot(p.view, p.normal), 1e-3)));
    float alpha2 = p.alpha * p.alpha, g1 = smith_g1(v.z, alpha2), weight = 0, weight2 = 0, square = 0;
    for (uint i = 0; i < count; ++i)
    {
        if ((i & 1) == 0) probe = gi_probe_near(r.gi, pixel, p.position, p.normal, p.along, i < 4 ? at[i >> 1] : even ? frac(at[i >> 1 & 1] + 0.53125) : to_unit(hash(seed, r.frame, 6 + i)));
        if (probe == kNoProbe) continue;
        float3 h = sample_visible_normal(v, p.alpha, points(number * count + i, hash(seed, 7))), l = reflect(-v, h);
        if (l.z <= 1e-4) continue;
        float4 light = look_up(r, probe, t * l.x + b * l.y + p.normal * l.z);
        if (light.w < 0) continue;  // the probe did not look there
        float x = 1 - saturate(dot(v, h)), x2 = x * x;
        float w = (p.f0 + (1 - p.f0) * x2 * x2 * x) * 4 * v.z * l.z * smith_v(v.z, l.z, alpha2) / g1;  // the lobe over the density
        float y = luminance(light.rgb);
        o.light += light.rgb * w;
        o.nearness += light.w * w;
        weight += w;
        weight2 += w * w;
        square += y * y * w;
    }
    if (weight <= 1e-6) return o;
    o.found = true;
    o.light /= weight;
    o.nearness /= weight;
    float y = luminance(o.light);
    o.variance = max(square / weight - y * y, 0) * weight2 / (weight * weight);
    return o;
}
public Gathered gather_probes(Refl r, uint2 pixel, Pixel p)  // every pixel for itself
{
    // Most of what a rough metal shows is its reflection, other rough surfaces reflect little: noise would be seen on metals.
    uint seed = hash(pixel.x, pixel.y), count = p.f0 > 0.1 ? r.probe_samples * 3 : r.probe_samples;
    return gather_probes(r, pixel, p, count, r.frame, seed, float2(to_unit(hash(seed, r.frame, 6)), to_unit(hash(seed, r.frame, 8))), false);
}

// One bright ray can reach all 16 quads of a tile. To notice light edits use
// the change GI measured locally with the same rays before and after the edit.
// A light across town need not affect this wall.
public float light_response(Refl r, uint2 pixel)
{
    return (r.flags & kLocalChange) != 0 ? smoothstep(0.25, 0.90, r.light_change[pixel]) : 0;
}

// The edge of a rough dielectric may be visible for just one frame.
// Fresnel makes a noisy single observation particularly bright at a
// grazing angle. Start it near the broader illumination (irradiance / pi,
// also in nits) until the directional average has two observations.
public float3 exposed(Refl r, uint2 pixel, float3 light, float count, float response, float facing)
{
    if (count >= 2 || facing >= 0.5 || r.max_history < 2 || (r.flags & kUseIrradiance) == 0 || r.reset != 0 || (r.flags & kUseTemporal) == 0) return light;
    float4 estimate = r.irradiance[pixel];
    if (estimate.w <= 0) return light;
    float trust = saturate(1 - count * 0.5) * (1 - response);
    // A borrowed probe counts for only a fraction of a frame. Do not
    // use it to light a dark edge until the surface has its own samples.
    if (luminance(estimate.rgb) > luminance(light)) trust *= saturate(estimate.w);
    return lerp(light, estimate.rgb, trust * (1 - smoothstep(0.18, 0.5, facing)));
}

// In a soft tile these pixels have no ray history. Use the first four
// rows and columns of each 8x8 for a second estimate, one per quad.
public uint2 early_place(uint2 quad) { return quad + (quad & ~uint2(3, 3)); }

// Recover the representative that actually wrote the previous quad.
// At the silhouette or an odd screen edge a turn can land in the sky
// or outside the image. Repeat the same search as the writer.
public uint2 old_representative(Refl r, uint2 quad)
{
    uint2 turn = quad_pixel(quad, r.frame - 1);
    for (uint i = 0; i < 4; ++i)
    {
        uint2 p = quad * 2 + (turn ^ uint2(i & 1, i >> 1));
        if (any(p >= r.size)) continue;
        if (r.old_packed[p].x != 0) return p;
    }
    return quad * 2;  // all sky: caller rejects the zero depth
}

// Keep the colour of a reflection when transferring a brightness
// estimate between the quad and per-pixel paths.
public float3 with_brightness(float3 colour, float target)
{
    float before = luminance(colour);
    // Matching luminance after a hue change can overflow a half channel.
    return min(before > 1e-6 ? colour * (target / before) : float3(target), 65504.0);
}

// A small amount of a bright reflection can dominate the uncertainty.
// Interpolate mean squares, then recover the deviation after reprojection.
public float second_moment(float mean, float deviation) { return mean * mean + deviation * deviation; }
public float deviation_of(float mean, float moment) { return sqrt(max(0, moment - mean * mean)); }

public struct ProbeWeights
{
    public float count;    // age to remember for the next frame
    public float early, slow, colour;  // weights of the new observation
    public float catch_up; // weight of the previous fast mean in the slow one
}

// A rare bright observation should reach the display over several frames.
// Split one exponential mean into two with the same mean age once
// settled. After a real switch the first mean passes samples directly.
public ProbeWeights probe_weights(Refl r, float response, float4 old, float fast, float deviation)
{
    ProbeWeights w = {};
    w.count = min(old.w + 1, lerp(r.max_history, min(2.0, r.max_history), response));
    // A moving object can change the reflection without any lamp changing.
    // Test the two prior estimates so the new sample cannot gain weight by
    // being unusually bright.
    if ((r.flags & kUnsettled) != 0 && old.w >= 8)
    {
        float slow = luminance(old.rgb);
        float width = 0.24 * deviation + 0.012 * max(fast, slow) + 1e-6;
        // A sustained drift in low noise lets both estimates follow a
        // moving reflection. Keep the slow history long so one noisy
        // observation during the motion still enters the display slowly.
        float steady = 1 - smoothstep(0.15 * fast, 0.42 * fast + 1e-6, deviation);
        float motion = steady * smoothstep(width, 1.5 * width, abs(fast - slow));
        w.catch_up = 0.7 * motion;
    }
    // A ray that saw the change may itself be unusually bright.
    // Apply the shorter history to the next independent sample.
    float age = min(r.max_history, max(w.count, old.w));
    float first = 1 + max(0, age - 4) * 0.22;
    w.early = max(1 / first, w.catch_up);
    w.slow = 1 / (age + 1 - first);
    w.colour = 1 / age;
    return w;
}

// The trend beside the long average: a short one that notices lasting changes, as in the diffuse light, and how much single frames
// deviate from it. That is kept as a deviation, not as a variance, which half floats could not hold beyond 256 nits.
//
// Takes in a frame and returns how many frames still count of a long average that was `before`: few once the short one lies
// elsewhere by more than its noise. They stay few for a while, since the change goes on for some frames and looks like noise soon.
// Where nothing changed in the scene nothing has to be noticed, and an average that starts over loses light of rare bright rays.
public float follow(Refl r, inout float4 trend, float brightness, float before, float frames, float confidence, bool local)
{
    static const float kFast = 0.25;
    bool relit = local && r.relit != 0, switched = local && r.relit > kStillRelit;
    float off = brightness - trend.x, usual = trend.y;
    trend.y = sqrt(lerp(trend.y * trend.y, off * off, max(0.04, 1 / (frames + 1)) * confidence));
    // A single frame counts only as far as its noise explains it. Else one rare bright ray would look like a lasting change.
    trend.x += clamp(off, -2.5 * trend.y, 2.5 * trend.y) * kFast * confidence;
    if ((r.flags & kUnsettled) == 0) { trend.w = 0; return frames; }
    // After a light changed, the noise from before counts. If it had been steady until then, smaller differences do too. Where lights
    // change all the time, that would only add noise.
    float noise = (relit ? usual : trend.y) * sqrt(kFast / (2 - kFast) + 1 / frames) * (switched ? 1.75 : 2.5) + (switched ? 0.01 : 0.03) * max(before, trend.x);
    if (abs(trend.x - before) > noise) trend.w = relit ? max(float(r.relit), 8) : 8;
    if (trend.w <= 0) return frames;
    trend.w = max(trend.w - 1, 0);
    return min(frames, relit ? 1 : 3);
}
