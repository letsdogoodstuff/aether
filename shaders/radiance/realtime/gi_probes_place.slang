// Puts one screen probe into every tile of 16x16 pixels, then more where those cannot stand for a pixel: near edges and on thin
// objects. Work: one test per 8x8 and per 4x4 pixels, at most `max_adaptive` probes.
import gi_math;
import gi_cache;
import gi;

ParameterBlock<Gi> gi;

Probe make(uint2 pixel)
{
    Probe p = { float4(0), 0, pixel.x | pixel.y << 16, uint2(0) };
    float depth = gi.depth[pixel];
    if (depth <= 0) return p;
    float along = gi.view.distance(depth);
    p.position = float4(gi.view.position(pixel, along), along);
    p.normal = gi.normal[pixel].x;
    return p;
}

[shader("compute")][numthreads(1, 1, 1)]
void begin()
{
    gi.probe_counters[kProbeWantedBefore] = gi.probe_counters[kProbeWanted];
    gi.probe_counters[kProbeWantedBefore4] = gi.probe_counters[kProbeWanted4];
    gi.probe_counters[kProbeWanted] = 0;
    gi.probe_counters[kProbeWanted4] = 0;
    gi.probe_counters[kProbeAdaptive] = 0;
    gi.probe_counters[kProbeMissing] = 0;
    gi.cache.counters[kCountFull] = 0;
}

[shader("compute")][numthreads(8, 8, 1)]
void place(uint2 tile : SV_DispatchThreadID)
{
    if (any(tile >= gi.grid)) return;
    uint at = tile.y * gi.grid.x + tile.x;
    gi.probes[at] = make(min(tile * kSpacing + gi.offset, gi.view.size - 1));
    gi.tiles[at * (kTileSlots + 1)] = 0;
}

// The best similarity among the probes that would be interpolated for this pixel.
float coverage(uint2 pixel, float3 position, float3 normal, float along)
{
    int2 corner = int2(floor((float2(pixel) - float2(gi.offset)) / kSpacing));
    float best = 0;
    for (int i = 0; i < 4; ++i)
    {
        int2 t = corner + int2(i & 1, i >> 1);
        if (any(t < 0) || any(t >= int2(gi.grid))) continue;
        Probe p = gi.probes[t.y * gi.grid.x + t.x];
        if (p.valid()) best = max(best, similarity(p.position.xyz, unpack_normal(p.normal), position, normal, along));
    }
    uint2 tile = pixel / kSpacing;
    uint list = (tile.y * gi.grid.x + tile.x) * (kTileSlots + 1);
    uint count = min(gi.tiles[list], kTileSlots);
    for (uint i = 0; i < count; ++i)
    {
        Probe p = gi.probes[gi.tiles[list + 1 + i]];
        best = max(best, similarity(p.position.xyz, unpack_normal(p.normal), position, normal, along));
    }
    return best;
}

void refine(uint2 id, uint step)
{
    uint2 pixel = id * step + gi.offset % step;
    if (any(pixel >= gi.view.size)) return;
    Probe p = make(pixel);
    if (!p.valid() || coverage(pixel, p.position.xyz, unpack_normal(p.normal), p.position.w) > 0.3) return;
    uint before;
    InterlockedAdd(gi.probe_counters[step == 8 ? kProbeWanted : kProbeWanted4], 1, before);
    // If there were too many last time, spread the shortage over the image instead of leaving its end without.
    uint first = gi.probe_counters[kProbeWantedBefore], second = gi.probe_counters[kProbeWantedBefore4];
    float room = step == 8 ? float(gi.max_adaptive) : max(0.0, float(gi.max_adaptive) - float(first));
    float chance = room / max(1.0, float(step == 8 ? first : second));
    if (chance < 1 && to_unit(hash(pixel.x, pixel.y, gi.frame)) >= chance) return;

    uint2 tile = pixel / kSpacing;
    uint list = (tile.y * gi.grid.x + tile.x) * (kTileSlots + 1);
    uint number;
    InterlockedAdd(gi.probe_counters[kProbeAdaptive], 1, number);
    if (number >= gi.max_adaptive) return;
    number += gi.grid_count();
    gi.probes[number] = p;
    uint slot;
    InterlockedAdd(gi.tiles[list], 1, slot);
    if (slot < kTileSlots) gi.tiles[list + 1 + slot] = number;
}
[shader("compute")][numthreads(8, 8, 1)]
void refine_8(uint2 id : SV_DispatchThreadID) { refine(id, 8); }
[shader("compute")][numthreads(8, 8, 1)]
void refine_4(uint2 id : SV_DispatchThreadID) { refine(id, 4); }

[shader("compute")][numthreads(1, 1, 1)]
void finish()
{
    uint count = min(gi.probe_counters[kProbeAdaptive], gi.max_adaptive);
    gi.probe_counters[kProbeAdaptive] = count;
    gi.probe_counters[kProbeArgs] = gi.grid_count() + count;
    gi.probe_counters[kProbeArgs + 1] = 1;
    gi.probe_counters[kProbeArgs + 2] = 1;
}
