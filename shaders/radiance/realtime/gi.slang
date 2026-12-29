// The block all realtime GI passes share, and what they have in common. Matches engine/radiance/realtime/src/gpu_types.h.
module gi;
import gi_math;
import gi_cache;
import rt_scene;
import rt_lights;
import aether.trace;

public static const uint kSpacing = 16;  // default pixels between screen probes
public static const uint kWideSpacing = 24;
// Keep integer division by compile-time constants on both paths.
public uint2 probe_tile(uint2 pixel, uint spacing) { return spacing == kWideSpacing ? pixel / kWideSpacing : pixel / kSpacing; }
public static const uint kMap = 8;             // a probe's directions: kMap x kMap texels of equal solid angle
public static const uint kRays = kMap * kMap;  // per probe
public static const uint kTileSlots = 16;      // adaptive probes per tile
public static const uint kTileWords = kTileSlots + 1 + 2;  // list and two counters for placement only
public static const float kTexelReach = 0.45;  // the sine of the angle from a texel's centre to its farthest corner, rounded up
public static const float kNoRay = -1;         // hit distance of a texel without a ray
public static const float kFar = 60000;        // hit distance of the sky

// Where the sky counts less for matte surfaces (RtScene::sky_diffuse is not 1), the lowest 3 bits of a texel's hit distance tell which share of
// its light's rays met the sky, in sevenths and rounded by chance, u in [0, 1): reflections need it, as they show all of the sky. The distance is
// off by up to 1 % then, so ask for this share, not for kFar, to know whether a texel saw the sky.
public uint2 with_sky(uint2 texel, float share, float u) { return uint2(texel.x, texel.y & ~0x70000u | min(uint(share * 7 + u), 7) << 16); }
public float sky_share(uint2 texel) { return (texel.y >> 31) != 0 ? 0 : float(texel.y >> 16 & 7) / 7; }

public struct View
{
    public float4x4 clip_from_world;           // both without jitter; mul(vector, matrix)
    public float4x4 previous_clip_from_world;
    public float4 eye;
    public float4 forward;                     // w: near plane
    public float4 right;                       // half the image's width at distance 1. w: far plane
    public float4 up;
    public uint2 size;
    public float2 jitter;                      // of the G-buffer's sample points, in pixels, y down

    // Distance along the viewing direction. Depth is reversed: 1 at the near plane, 0 at the far plane and in the sky.
    public float distance(float depth) { float n = forward.w, f = right.w; return n * f / (n + depth * (f - n)); }
    public float3 position(uint2 pixel, float along)
    {
        float2 p = (float2(pixel) + 0.5 + jitter) / float2(size) * 2 - 1;
        return eye.xyz + (forward.xyz + right.xyz * p.x - up.xyz * p.y) * along;
    }
    // xy: pixel coordinates in the previous image, z: distance along its viewing direction, 0 or less if behind it.
    public float3 previous_pixel(float3 world)
    {
        float4 c = mul(float4(world, 1), previous_clip_from_world);
        return float3((float2(c.x, -c.y) / max(c.w, 1e-6) * 0.5 + 0.5) * float2(size), c.w);
    }
}

// A light, or a glowing material, that changed lately. A light that never rests has one entry for every 16 frames.
public struct Relit
{
    public float4 place;       // centre, and how far its light goes
    public float strength;     // the largest change within one frame: 0 to 1
    public float moved;        // metres, the same
    public uint first, last;   // frames in which it changed
}

// A box in which geometry moved lately, see moves.h.
public struct Swept
{
    public float4 low, high;  // w: how far from it cells notice, and the last frame of that as bits
}

public struct Probe
{
    public float4 position;  // w: distance along the viewing direction, 0: no surface here
    public uint normal;
    public uint pixel;       // x | y << 16
    public float clear;      // how far away the things are that it sees: harmonic mean by the cosine
    public uint more;        // the lowest bit: `aims`. The others: at which height the eye looks through the surface of water at it, 0: nowhere
    public bool valid() { return position.w > 0; }
    public bool aims() { return (more & 1) != 0; }  // it also sends rays straight to emitters, see `worth_aiming` in gi_probes_place
    // Whether that water parts it from a point nearby. Below the surface a probe's rays find the bright bottom right beside it, which from
    // above is seen through the water, so neither knows the other's light: the foot of a rock in a pool would glow like dry sand.
#ifdef NO_WATER
    public bool parted(float3 from) { return false; }
#else
    public bool parted(float3 from) { return more > 1 && (from.y > level()) != (position.y > level()); }
#endif
    public float level() { return asfloat(more & ~1u); }
}
// What a probe's ray found, before the light of the cell it hit is known.
public struct Hit3
{
    public uint cell;      // kNoCell: only `emitted` counts. | kUnlit if it had no light when it was hit
    public uint albedo;    // pack_unorm10. For a miss pack_normal: where in the sky it ends, which water may have mirrored
    public uint emitted;   // pack_rgb9e5, nits; the sky's radiance for a miss
    public float distance;
}

public struct Gi
{
    public RtScene scene;
    public Cache cache;
    public View view;

    // The G-buffer, in the formats of shaders/gbuffer.slang.
    public Texture2D<float> depth;
    public Texture2D<uint2> normal;       // packed normal, instance + 1
    public Texture2D<float4> albedo;
    public Texture2D<float4> surface;     // roughness, metallic
    public Texture2D<float2> motion;      // to the previous position, in pixels, y down

    public RWStructuredBuffer<uint2> waiting;
    public RWStructuredBuffer<uint> chosen;

    public RWStructuredBuffer<Probe> probes;            // the grid, then the adaptive ones
    public RWStructuredBuffer<Probe> previous_probes;
    public RWStructuredBuffer<uint> tiles;              // count and kTileSlots probe numbers per tile, then placement counters
    public RWStructuredBuffer<uint> probe_counters;     // see kProbe*
    public RWStructuredBuffer<uint> rays;               // per probe kRays: map texel, | 64 for a quarter texel, | quarter << 7
    public RWStructuredBuffer<Hit3> hits;
    public RWStructuredBuffer<uint2> radiance;          // per probe kRays texels, half4: radiance, hit distance
    public RWStructuredBuffer<uint2> filtered;
    public RWStructuredBuffer<uint2> previous_radiance; // of the last frame, filtered
    public RWStructuredBuffer<uint4> harmonics;         // 4 per probe: 27 half floats, 3 for the correction, see `project`, then irradiance / pi for the probe's own normal in rgb9e5
    public RWStructuredBuffer<uint4> aimed;             // per probe kAimed: color in rgb9e5 (0: no ray), its scale (radiance times solid angle), distance, below 0 if something is in the way, direction
    public RWStructuredBuffer<uint> aiming;             // numbers of the probes that aim, in any order
    public RWStructuredBuffer<float> texel_basis;       // 9 per texel: the harmonics' mean over its solid angle
    public RWStructuredBuffer<uint2> held;              // per cell: the last frame in which it lost its weight after a switch, 0: none, and its light just before in rgb9e5
    public RWStructuredBuffer<uint> glows;              // rgb9e5, per material: its emission before the last switch; from kMaxGlows on the sky before it, by texels of a
                                                        // probe's map, then the sky now
    public RWStructuredBuffer<float> gaps;              // per probe: by how much more light its rays would bring from the same places as before the switch
    public RWStructuredBuffer<float> agreed;            // per probe, 0 to 1: how far the light on the surface around it has changed by that

    public Texture2D<float4> gathered;            // irradiance / pi before the temporal filter, confidence
    public RWTexture2D<float4> gathered_out;
    public Texture2D<float> change;               // how far the light has changed here lately, 0 to 1; 0 without flag 32
    public RWTexture2D<float> change_out;         // written only with flag 32
    public Texture2D<float> old_change;           // of the previous frame
    public Texture2D<float4> history;             // irradiance / pi, sum of the confidence of the frames in it
    public RWTexture2D<float4> history_out;
    public Texture2D<float2> trend;               // short average of the luminance, standard deviation around it
    public RWTexture2D<float2> trend_out;
    public Texture2D<uint2> old_surface;          // of the previous frame: distance, normal
    public RWTexture2D<uint2> surface_out;
    public RWTexture2D<float4> view_out;

    public uint frame;             // from 1
    public uint reset;             // 1: nothing on the screen before is usable
    public uint2 grid;             // probes across and down
    public uint2 offset;           // of this frame's probes inside their tiles, pixels
    public uint2 previous_offset;
    public uint max_adaptive;
    public uint bounce_rays;       // per lit cell
    public uint shown;             // view number
    public uint flags;             // 1: guide by light, 2: filter, 4: jitter integration, 16: temporal, 32: a light changed lately that had been at rest, 64: probes may aim at emitters, 128: `old_change` holds something
    public float scale;            // of the view
    public float max_history;      // frames
    public uint relit;             // changes up to this frame are not known one by one: older averages mean nothing. 0: all known
    public uint sky_changed;       // frame
    public uint relit_lights;      // so many of `relits` are lights,
    public uint relit_emitters;    // and so many after them glowing materials
    public uint switched;          // the last frame in which a light changed that had been at rest. 0: none
    public uint swept_count;       // boxes in `swept`
    public uint unswept;           // of what moved up to this frame, some boxes are forgotten
    public uint glow_count;        // materials in `glows`
    public uint spacing;           // width and height of a tile in drawn pixels
    public float inverse_spacing;
    public Relit relits[32];
    public Swept swept[16];

    public uint grid_count() { return grid.x * grid.y; }
    public bool switched_lately() { return (flags & 32) != 0; }
}

public static const uint kProbeAdaptive = 0;   // adaptive probes placed
public static const uint kProbeWanted = 1;     // wanted in this frame at 8 and
public static const uint kProbeWanted4 = 2;    // at 4 pixels
public static const uint kProbeWantedBefore = 3;  // the same of the previous frame
public static const uint kProbeWantedBefore4 = 4;
public static const uint kProbeAimArgs = 5;    // 3 values: groups of 64 probes that aim
public static const uint kProbeArgs = 8;       // 3 values: one group per probe
public static const uint kProbeAims = 11;      // probes that aim
public static const uint kProbeMissing = 12;   // cells that could not be lit when a ray needed them

// How far off a plane a point may lie to count as part of it, in metres per metre from the eye. Strict where light is read: 7.5 mm at 1 m, since wider
// makes edges beside strong light worse and narrower asks for more probes. Wide where probes only share what their rays met, or choose rays: there 5 to
// 20 cm gave the same light. The sweep: docs/architecture/radiance.md, "Same surface".
public static const float kSamePlane = 0.0075;
public static const float kSharedPlane = 0.1;
public static const float kChangePlane = 0.055;

// How well a probe stands for a surface point: 1 on the same plane and facing the same way, falling to 0. The probe's rays are
// chosen for its own neighbourhood of normals, so a probe on a different side has no rays for this one.
// That screen probes are read by plane and normal is an idea of Wright, "Radiance Caching for Real-Time Global Illumination", SIGGRAPH 2021; curves and widths are ours.
public float similarity(float3 probe_position, float3 probe_normal, float3 position, float3 normal, float along)
{
    float off = max(abs(dot(probe_position - position, normal)), abs(dot(probe_position - position, probe_normal)));
    return fade(off, kSamePlane * along) * facing_alike(dot(probe_normal, normal), 0);
}

// The same for a probe as it is: none where water parts the two.
public float stands_for(Probe p, float3 position, float3 normal, float along)
{
    return p.parted(position) ? 0 : similarity(p.position.xyz, unpack_normal(p.normal), position, normal, along);
}

// How short the way is within which light changes, as a share of `Probe::clear`: near other surfaces it changes fast, and far probes
// say little about a place, neither to a pixel nor to another probe (Ward, Rubinstein and Clear 1988, whose records reach as far as this mean says).
public static const float kNearShare = 0.25;

public float3 leave_surface(float3 position, float3 normal, float along) { return position + normal * (0.0005 + 0.0007 * along); }

// Share of light that the surface model of shaders/brdf.slang reflects at f0 = 0.04 before any reaches the diffuse base. Fitted to its directional albedo by
// tests/radiance/realtime/reflection_share.py: off by at most 0.038 from cosine 0.1 on and 0.075 below, on rough surfaces by 0.011. In the mean over all directions
// by at most 0.008, and right for matte surfaces, where a small error counts: all that a black wall gives back is this share.
public float reflection_share(float cosine, float roughness)
{
    return 0.038 - 0.0205 * square(roughness) + 0.855 * square(square(1 - saturate(cosine)) / (1 + 3.7 * square(roughness)));
}
// Diffuse reflectance that keeps the energy of the specular part, whose shape is lost: GI rays see metals as matte surfaces of
// their color. Below 1, so that light between white walls dies out.
public float3 hit_albedo(RtHitMaterial m, float cosine)
{
    float share = m.specular * (1 - m.metallic) * reflection_share(cosine, m.roughness);
    return min(lerp(m.base_color, 1, share), 0.98);
}

// What a bounce ray's link needs to read a surface's emission again later: its material, and the share of the material's
// emission that counted, by its texture and by the ray's weight against the direct sampling of emitters. 0: does not emit.
// Rounded up or down at random, by `random` from 0 to 1, or the light of dim pictures on large panels would get lost.
// kFixedGlow: a scene with more than 65534 materials has some whose index does not fit. Their light counts as the ray found it, and
// the link is not read again.
public static const uint kFixedGlow = ~0u;
public static const uint kMaxGlows = 0xFFFE;
public uint pack_glow(uint material, float3 emitted, float3 full, float random)
{
    if (all(emitted <= 0)) return 0;
    if (material >= kMaxGlows) return kFixedGlow;
    float3 share = saturate(emitted / max(full, 1e-6));
    uint3 rounded = min(uint3(share * float3(31, 63, 31) + random), uint3(31, 63, 31));  // 31 + 0.99999994 is 32 in 32 bits
    return material + 1 | rounded.x << 16 | rounded.y << 21 | rounded.z << 27;
}
public float3 glow_share(uint v) { return float3((v >> 16 & 31) / 31.0, (v >> 21 & 63) / 63.0, (v >> 27) / 31.0); }
public float3 unpack_glow(RtScene scene, uint v)
{
    if (v == 0 || (scene.materials[(v & 0xFFFF) - 1].flags & 16) != 0) return 0;  // 16: only seen, perhaps since a moment ago
    return scene.materials[(v & 0xFFFF) - 1].emissive.rgb * glow_share(v);
}

// The cell that holds the light at a surface point; requests it if it is missing. kNoCell if the light there stays unknown.
// A cell's light belongs to its sample point. Where a wall may stand between the two, this looks, with at most 4 short rays.
// `lit`: whether the cell has light and it is this point's. A cell without light has no sample point to look at yet, and when it
// gets one that may be on the other side of a wall. Who reads it later must ask Cache::open first.
public uint cell_at(Cache cache, RtScene scene, float3 position, float3 normal, uint stamp)
{
    bool lit;
    return cell_at(cache, scene, position, normal, stamp, lit);
}
public uint cell_at(Cache cache, RtScene scene, float3 position, float3 normal, uint stamp, out bool lit, float3 back = 0)
{
    uint cell = cache.touch(position, normal, stamp, back);
    lit = false;
    for (uint i = 0; i < 4 && cell != kNoCell; ++i)
    {
        uint flags = cache.flags(cell);  // once: another cell's thread may light it at this moment
        lit = (flags & kValid) != 0;
        if (!lit || Cache.clear(flags)) break;
        uint2 key = cache.keys[cell];
        float lift = cache.size_of(Cache.level_of(key)) * 0.25;  // or bumps would count as walls
        float3 a = position + normal * lift, b = cache.point_of(cell, 0) + cache.normal_of(cell, 0) * lift;
        float apart = length(b - a);
        if (apart < 0.2 * lift || !rt_any(scene, { a, 0, (b - a) / apart, apart })) break;
        lit = false;
        if (Cache.level_of(key) <= kSmallestLevel) return kNoCell;  // no smaller cells
        cache.split(cell);
        cell = cache.touch(position, normal, stamp, back);
    }
    return cell;
}

// Light that both the rays of a probe's map and those sent to emitters can find is split between them by the balance heuristic, as
// if all kAimTries points were rays. The split goes by direction and density alone, not by which texels got rays, so probes can
// still share their maps. `density`: of rt_sample_emissive.
public static const uint kAimed = 2, kAimTries = 16;
public static const float kMapDensity = kRays / (4 * kPi);
// `facing`: cosine at the emitter. `size`: how large its triangle looks, longest edge by distance.
// None is left to aimed rays where the map finds the emitter anyway (cutoff heuristic, Veach 1997): the triangle looks larger than a
// texel, and all that glows covers more than the distance squared. In a room whose walls glow, points on a wall seen at a flat angle
// are drawn very often, so near edges two aimed rays would stand for light that the map has without any noise.
public float aimed_share(float density, float facing, float size)
{
    float wanted = max(smoothstep(0.5, 1, density * facing), 1 - smoothstep(0.4, 0.8, size));
    return wanted * density * kAimTries / (density * kAimTries + kMapDensity);
}

public Hit3 trace_light(Gi gi, float3 origin, float3 direction, float spread, bool from_probe)
{
    uint glow;
    return trace_light(gi, origin, direction, spread, gi.cache.stamp_now(from_probe), 0, false, false, glow);
}
// For a ray of a probe's map. `aims`: whether the probe does.
public Hit3 trace_light(Gi gi, float3 origin, float3 direction, float spread, bool aims, bool ask, out uint glow)
{
    return trace_light(gi, origin, direction, spread, gi.cache.stamp_now(true), aims ? kMapDensity / kAimTries : 0, false, ask, glow);
}
// `stamp`: how long the cells it touches stay alive, see gi_cache.slang.
// `density`: with which rays like this one are sent this way, all of the cell's together, if emitters are sampled directly as
// well; 0 if they are not. `linked`: the caller keeps `glow` and reads it again later. Otherwise `glow` is what the surface emits before
// any weighting, if the caller asks; also of a material that has gone dark, whose texture then counts as white.
public Hit3 trace_light(Gi gi, float3 origin, float3 direction, float spread, uint stamp, float density, bool linked, bool ask, out uint glow)
{
    glow = 0;
    Hit3 o = { kNoCell, 0, 0, kFar };
    RtWetHit met = rt_closest_wet(gi.scene, { origin, 0, direction, 1e5 }, true);
    RtHit hit = met.hit;
    if (!hit.valid())
    {
        o.emitted = pack_rgb9e5(rt_sky_diffuse(gi.scene, met.direction));
        o.albedo = pack_normal(met.direction);
        return o;
    }
    RtSurface s = rt_surface(gi.scene, hit, direction);
    RtHitMaterial m = rt_material(gi.scene, s, spread * hit.t, abs(dot(s.geometric_normal, direction)));
    m.base_color *= met.own;
    if (met.water) m.specular = 0;  // see shows_sky
    m.emissive *= met.share;
    o.distance = hit.t;
    if (m.only_seen) m.emissive = 0;
    else if (!linked && ask && s.material < gi.glow_count)
    {
        // A dark or single-colour light can have just switched. Recover the
        // old RGB from the actual mask even where the new channel is zero.
        glow = pack_glow(s.material, m.emission_filter * met.share, float3(1), 0.5);
    }
    if (any(m.emissive > 0) && density > 0)
    {
        float other = rt_emissive_density(gi.scene, s, direction, hit.t);
        // Of a probe's map, or else of a cell, which samples emitters in its own way.
        m.emissive *= linked ? density / (density + other) : 1 - aimed_share(other, abs(dot(s.geometric_normal, direction)), s.extent / hit.t);
        if (linked)
        {
            glow = pack_glow(s.material, m.emissive, gi.scene.materials[s.material].emissive.rgb, to_unit(hash(asuint(direction.x), asuint(direction.y), gi.frame)));
            if (glow != kFixedGlow) m.emissive = unpack_glow(gi.scene, glow);  // rounded like every later reading
        }
    }
    o.emitted = pack_rgb9e5(m.emissive);
    o.albedo = pack_unorm10(min(met.share * hit_albedo(m, abs(dot(s.normal, direction))), 1));
    bool lit;
    o.cell = cell_at(gi.cache, gi.scene, s.position, s.geometric_normal, stamp, lit, -direction);
    if (o.cell != kNoCell && !lit) o.cell |= kUnlit;
    return o;
}
// Radiance leaving the hit towards the ray's origin. False if the cell has no light yet, or perhaps that of a wall's other side.
public bool shade(Gi gi, Hit3 hit, out float3 radiance)
{
    float3 irradiance = 0;
    bool lit = hit.cell != kNoCell && ((hit.cell & kUnlit) == 0 || gi.cache.open(hit.cell & ~kUnlit)) && gi.cache.read(hit.cell & ~kUnlit, irradiance);
    radiance = unpack_rgb9e5(hit.emitted) + unpack_unorm10(hit.albedo) * irradiance;
    return lit || hit.distance >= kFar;
}
