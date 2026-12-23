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
    direct = gi.cache.history[cell * 3].rgb;
    bounce = gi.cache.history[cell * 3 + 1].rgb;
    return true;
}
// The cell for a point, as trace_light finds it: where a wall may stand between the point and the cell's sample point, it looks.
uint cell_at(GiLookup gi, RtScene scene, float3 position, float3 normal)
{
    uint cell = gi.cache.touch(position, normal, false);
    for (uint i = 0; i < 4 && cell != kNoCell && gi.cache.doubtful(cell); ++i)
    {
        uint2 key = gi.cache.keys[cell], point = gi.cache.points[cell * 2];
        float lift = gi.cache.size_of(Cache.level_of(key)) * 0.25;
        float3 a = position + normal * lift, b = gi.cache.unpack_point(point.x, key) + unpack_normal(point.y) * lift;
        float apart = length(b - a);
        if (apart < 0.2 * lift || !rt_any(scene, { a, 0, (b - a) / apart, apart })) break;
        if (Cache.level_of(key) <= kSmallestLevel) return kNoCell;
        gi.cache.split(cell);
        cell = gi.cache.touch(position, normal, false);
    }
    return cell;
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
    uint cell = cell_at(gi, scene, s.position, n);
    if (any(jitter != 0) && cell != kNoCell && !gi.cache.doubtful(cell))
    {
        float3 t, b;
        basis(n, t, b);
        uint moved = gi.cache.locate(s.position + (t * jitter.x + b * jitter.y) * gi.cache.size_of(Cache.level_of(gi.cache.keys[cell])), n, false);
        if (moved != kNoCell && !gi.cache.doubtful(moved) && read(gi, moved, direct, bounce)) return true;
    }
    return read(gi, cell, direct, bounce);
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
    uint2 t = min(uint2(oct_encode(direction) * kMap), kMap - 1);
    return unpack_half4(gi.filtered[probe * kRays + t.y * kMap + t.x]);
}
