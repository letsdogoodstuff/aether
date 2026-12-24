// How other passes read the light that the realtime GI keeps: the irradiance cache at a ray's hit, and the screen probes around a
// pixel. Matches GiLookupView in aether/radiance/realtime.h, which says when it is valid and what the caller must do.
module gi_lookup;
import gi_math;
import gi_cache;
import gi;
import rt_scene;
import aether.trace;

public struct GiLookup
{
    Cache cache;
    RWStructuredBuffer<Probe> probes;
    RWStructuredBuffer<uint> tiles;
    RWStructuredBuffer<uint2> filtered;
    uint2 unused;
    uint2 grid, offset;
}

// ---- The irradiance cache

// Edge length in metres of the cells that hold the light at a point, unless there are walls: then they are smaller.
public float gi_cell_size(GiLookup gi, float3 position) { return gi.cache.size_of(gi.cache.level_at(position)); }

bool read(GiLookup gi, uint cell, out float3 direct, out float3 bounce)
{
    direct = bounce = 0;
    if (cell == kNoCell || (gi.cache.flags(cell) & kValid) == 0) return false;
    direct = gi.cache.history[cell * kHistory].rgb;
    bounce = gi.cache.history[cell * kHistory + 1].rgb + gi.cache.history[cell * kHistory + 3].rgb;
    return true;
}
// Irradiance / pi in nits at a ray's hit, on the side the ray came from: `direct` from RtLights, `bounce` everything else.
//
// False if no light is known there; both are 0 then. The cell is requested by that, and as a rule lit by the next record().
// Every call keeps the cell alive, also where no ray of the GI itself goes.
// `jitter`, -0.5 to 0.5, moves the point that is read by as many cells along the surface, which turns the borders between cells
// into noise. Where a wall may be near, the point itself is read.
public bool gi_irradiance(GiLookup gi, RtScene scene, RtSurface s, float2 jitter, out float3 direct, out float3 bounce)
{
    float3 n = s.geometric_normal;
    bool lit;
    uint cell = cell_at(gi.cache, scene, s.position, n, gi.cache.stamp_now(false), lit);
    if (any(jitter != 0) && lit && !gi.cache.doubtful(cell))
    {
        float3 t, b;
        basis(n, t, b);
        uint moved = gi.cache.locate(s.position + (t * jitter.x + b * jitter.y) * gi.cache.size_of(Cache.level_of(gi.cache.keys[cell])), n, false);
        if (moved != kNoCell && !gi.cache.doubtful(moved) && read(gi, moved, direct, bounce)) return true;
    }
    return read(gi, lit ? cell : kNoCell, direct, bounce);
}

// `bounce` alone at a point on a surface that is seen, where no filter hides what single cells hold. `jitter`: as above, but -1 to 1.
// False if none of them has light; `bounce` is `otherwise` then.
//
// The jitter above waits until it is known that no wall divides a cell, which takes 8 updates. Until then a cell has seen few rays, so in a
// new scene, and where the camera has just turned to, each one would show as a square of its own color. While a cell is young, all nine
// around the point count here, by their distance as the jitter has it on average, and by their updates. `otherwise`, what the caller knows
// from elsewhere, counts as some more, until the cells have seen enough: else the first rays would show as patches.
static const float kGrownUp = 15;     // updates; as many as a cell counts
static const float kOtherCounts = 4;  // updates
public bool gi_bounce_near(GiLookup gi, RtScene scene, RtSurface s, float2 jitter, float3 otherwise, out float3 bounce, out bool young)
{
    float3 n = s.geometric_normal, direct;
    bool lit;
    uint cell = cell_at(gi.cache, scene, s.position, n, gi.cache.stamp_now(false), lit);
    bounce = 0;
    young = false;
    if (cell == kNoCell) return false;
    uint flags = gi.cache.flags(cell);
    float size = lit ? gi.cache.size_of(Cache.level_of(gi.cache.keys[cell])) : gi_cell_size(gi, s.position);
    if (lit && (flags & kAgeMask) == kAgeMask)
    {
        uint from = cell;
        if ((flags & kCrowded) == 0)
        {
            float3 t, b;
            basis(n, t, b);
            uint moved = gi.cache.locate(s.position + (t * jitter.x + b * jitter.y) * size, n, false), there = moved == kNoCell ? 0 : gi.cache.flags(moved);
            if ((there & kValid) != 0 && (there & kCrowded) == 0)
            {
                from = moved;
                young = (there & kAgeMask) != kAgeMask;
            }
        }
        if (!young) return read(gi, from, direct, bounce);
    }
    young = true;
    // The cells lie in rows along two axes, and the surface runs through them. The weights are those of a quadratic B-spline.
    float3 steep = abs(n);
    uint up = steep.x >= steep.y && steep.x >= steep.z ? 0 : steep.y >= steep.z ? 1 : 2, u = (up + 1) % 3, v = (up + 2) % 3;  // as in Cache::key_of
    float2 f = frac(float2(s.position[u], s.position[v]) / size + float2(n[u], n[v]) * 0.2);
    float2 weights[3] = { 0.5 * (1 - f) * (1 - f), 0.5 + f * (1 - f), 0.5 * f * f };
    float lift = size * 0.25, known = 0;
    float3 sum = 0;
    for (uint i = 0; i < 9; ++i)
    {
        uint2 k = uint2(i % 3, i / 3);
        float2 off = (float2(k) - 0.5 - f) * size;  // to the middle of that cell
        float3 q = s.position;
        q[u] += off.x;
        q[v] += off.y;
        q[up] -= (n[u] * off.x + n[v] * off.y) / n[up];
        uint other = gi.cache.locate(q, n, false), there = other == kNoCell ? 0 : gi.cache.flags(other);
        float3 light;
        if (other == kNoCell || !read(gi, other, direct, light)) continue;
        if (other == cell ? !lit : ((flags | there) & kCrowded) != 0)
        {
            // A wall is near one of them and may stand between them. Or nobody has looked yet whether the point sees its own cell's light.
            float3 a = s.position + n * lift, way = gi.cache.point_of(other, 0) + gi.cache.normal_of(other, 0) * lift - a;
            float apart = max(length(way), 1e-6);
            if (rt_any(scene, { a, 0, way / apart, apart })) continue;
        }
        float w = weights[k.x].x * weights[k.y].y * float((there & kAgeMask) / kAge);
        sum += light * w;
        known += w;
    }
    float more = kOtherCounts * saturate(1.25 * (1 - known / kGrownUp));  // none when nearly all have grown up
    bounce = known + more > 0 ? (sum + otherwise * more) / (known + more) : otherwise;
    return known > 0;
}

// How often the light at a point was gathered, up to 15. 0: no cell there. Before 4 updates its remembered rays are not complete, and no
// light may only mean that none has come yet.
public uint gi_updates(GiLookup gi, RtSurface s)
{
    uint cell = gi.cache.locate(s.position, s.geometric_normal, false);
    return cell == kNoCell ? 0 : (gi.cache.flags(cell) & kAgeMask) / kAge;
}

// ---- The screen probes

public static const uint kNoProbe = ~0u;

// One of the screen probes that stand for the surface point seen by a pixel, chosen by its weight with u in [0, 1). `along`: the
// point's distance along the viewing direction. kNoProbe beside the sky, where none is near.
public uint gi_probe_near(GiLookup gi, uint2 pixel, float3 position, float3 normal, float along, float u)
{
    float2 at = (float2(pixel) - float2(gi.offset)) / kSpacing, corner = floor(at), f = at - corner;
    float total = 0;
    uint chosen = kNoProbe;
    uint2 tile = pixel / kSpacing;
    uint list = (tile.y * gi.grid.x + tile.x) * (kTileSlots + 1), count = min(gi.tiles[list], kTileSlots);
    // On even surfaces the first try fits: choose by distance on the screen and accept by similarity. That gives the same odds as
    // weighing all of them.
    for (uint i = 0; i < 2 && count == 0; ++i)
    {
        int2 step = 0;
        if (u < f.x) { step.x = 1; u /= f.x; } else u = (u - f.x) / (1 - f.x);
        if (u < f.y) { step.y = 1; u /= f.y; } else u = (u - f.y) / (1 - f.y);
        int2 t = clamp(int2(corner) + step, 0, int2(gi.grid) - 1);
        uint number = t.y * gi.grid.x + t.x;
        Probe p = gi.probes[number];
        float same = p.valid() ? similarity(p.position.xyz, unpack_normal(p.normal), position, normal, along) : 0;
        if (u < same) return number;
        u = saturate((u - same) / max(1 - same, 1e-6));
    }
    for (uint i = 0; i < 4 + count; ++i)
    {
        uint number;
        float w = 0;
        if (i < 4)
        {
            int2 step = int2(i & 1, i >> 1), t = clamp(int2(corner) + step, 0, int2(gi.grid) - 1);
            number = t.y * gi.grid.x + t.x;
            float2 w2 = lerp(1 - f, f, float2(step));
            w = w2.x * w2.y;
        }
        else number = gi.tiles[list + 1 + i - 4];
        Probe p = gi.probes[number];
        if (!p.valid()) continue;
        if (i >= 4)
        {
            float2 away = abs(float2(p.pixel & 0xFFFF, p.pixel >> 16) - float2(pixel)) / kSpacing;
            w = saturate(1 - away.x) * saturate(1 - away.y);
        }
        // Where none stands on this surface, the nearest one is better than nothing.
        w = (w + 0.001) * (similarity(p.position.xyz, unpack_normal(p.normal), position, normal, along) + 1e-4 / (1e-3 + length(p.position.xyz - position) / along));
        total += w;
        float keep = w / total;
        if (u < keep) { chosen = number; u /= keep; }
        else u = (u - keep) / (1 - keep);
    }
    return chosen;
}
// Radiance in nits that arrives at a probe from a direction, averaged over one of the 64 texels of its map and filtered with its
// neighbours. w: distance to what sent it, negative if the probe did not look there, as below its surface.
public float4 gi_probe_radiance(GiLookup gi, uint probe, float3 direction)
{
    float sky;
    return gi_probe_radiance(gi, probe, direction, sky);
}
// The way that a ray of the probe takes for this direction: mirrored upwards where it leads below the probe's surface, see gi_probes_trace.
public float3 gi_probe_ray(GiLookup gi, uint probe, float3 direction)
{
    float3 n = unpack_normal(gi.probes[probe].normal);
    return direction - n * (2 * min(dot(direction, n), 0));
}
// `sky`: the share of the rays behind that light, the neighbours' included, that met the sky. Known only where RtScene::sky_diffuse is not 1.
public float4 gi_probe_radiance(GiLookup gi, uint probe, float3 direction, out float sky)
{
    uint2 t = min(uint2(oct_encode(direction) * kMap), kMap - 1), texel = gi.filtered[probe * kRays + t.y * kMap + t.x];
    sky = sky_share(texel);
    return unpack_half4(texel);
}
