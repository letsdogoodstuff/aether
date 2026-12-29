// Puts one screen probe into every square tile, then more where those cannot stand for a pixel: near edges and on thin
// objects. Work: one test per 8x8 and per 4x4 pixels, at most `max_adaptive` probes.
import gi_math;
import gi_cache;
import gi;
import rt_scene;
import aether.trace;

ParameterBlock<Gi> gi;

Probe make(uint2 pixel)
{
    Probe p = { float4(0), 0, pixel.x | pixel.y << 16, kFar, 0 };
    float depth = gi.depth[pixel];
    if (depth <= 0) return p;
    float along = gi.view.distance(depth);
    p.position = float4(gi.view.position(pixel, along), along);
    p.normal = gi.normal[pixel].x;
    return p;
}

// Whether rays aimed at emitters are worth their cost here, see gi_probes_aim. By day a lamp gives next to nothing beside the sky, and
// what the probe's own rays find of it by chance is enough. The cell of this surface knows, since it samples emitters apart from all
// else. Where there is none, or one that has not seen enough to tell, and just after a switch, they are.
// This adds or loses no light: it is decided before the rays are drawn, and without aimed rays those of the map count in full.
//
// "Has seen enough" means its count of updates is full. An update draws 4 points on emitters (kGlowTries in gi_cache_light), so a lamp that
// takes the share s of the picks is still unknown to a share (1 - s)^(4 n) of the cells after n updates. For the two eyes of a
// skeleton beside a daylight panel, s = 0.07 together: a tenth of the cells after 8 updates, one in ten thousand after 32.
static const float kFullCount = 32;        // of updates in a cell's account of emitters, where gi_cache_light caps it
static const float kWorthAiming = 0.0025;  // share of emitters in the light that arrives here, without that of analytic lights
uint worth_aiming(Probe p)
{
    if ((gi.flags & 64) == 0) return 0;
    if (gi.switched_lately()) return 1;
    uint cell = gi.cache.locate(p.position.xyz, unpack_normal(p.normal), false);
    if (cell == kNoCell || (gi.cache.flags(cell) & kValid) == 0) return 1;
    float4 emitters = gi.cache.history[cell * kHistory + 3];
    return emitters.w < kFullCount - 0.5 || luminance(emitters.rgb) > kWorthAiming * luminance(emitters.rgb + gi.cache.history[cell * kHistory + 1].rgb) ? 1 : 0;
}

// The height at which the eye looks through the surface of water at a probe, but for the lowest bit of its float. 0: there is none.
uint water_over(Probe p)
{
#ifdef NO_WATER
    return 0;
#else
    if ((gi.scene.flags & 32) == 0) return 0;
    float3 to = gi.view.eye.xyz - p.position.xyz;
    float far = max(length(to), 1e-6);
    RtHit hit = rt_closest_opaque(gi.scene, { p.position.xyz, 0, to / far, far }, kRtMaskWater);
    return hit.valid() ? max(asuint(p.position.y + to.y / far * hit.t) & ~1u, 2) : 0;
#endif
}

void put(uint number, Probe p)
{
    p.more = p.valid() ? worth_aiming(p) | water_over(p) : 0;
    if (p.aims())
    {
        uint i;
        InterlockedAdd(gi.probe_counters[kProbeAims], 1, i);
        // The list has room for every probe. The test is there so that a count that is wrong cannot write past its end.
        if (i < gi.grid_count() + gi.max_adaptive) gi.aiming[i] = number;
        else p.more &= ~1u;
    }
    gi.probes[number] = p;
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
    gi.probe_counters[kProbeAims] = 0;
    gi.cache.counters[kCountFull] = 0;
}

// The lists stay dense for the frequent lookups. Their two scratch counters live together at the end of the buffer.
uint counters_of(uint tile) { return gi.grid_count() * (kTileSlots + 1) + tile * 2; }

[shader("compute")][numthreads(8, 8, 1)]
void place(uint2 tile : SV_DispatchThreadID)
{
    if (any(tile >= gi.grid)) return;
    uint at = tile.y * gi.grid.x + tile.x;
    put(at, make(min(tile * gi.spacing + gi.offset, gi.view.size - 1)));
    gi.tiles[at * (kTileSlots + 1)] = 0;
    gi.tiles[counters_of(at)] = 0;      // probes published by refine_8
    gi.tiles[counters_of(at) + 1] = 0;  // slots claimed by refine_4
}

// Only read probes from a completed dispatch. A concurrent append can advance the list count before its entry is ready.
float coverage(uint2 pixel, float3 position, float3 normal, float along, uint list, uint count)
{
    int2 corner = int2(floor((float2(pixel) - float2(gi.offset)) * gi.inverse_spacing));
    float best = 0;
    for (int i = 0; i < 4; ++i)
    {
        int2 t = corner + int2(i & 1, i >> 1);
        if (any(t < 0) || any(t >= int2(gi.grid))) continue;
        Probe p = gi.probes[t.y * gi.grid.x + t.x];
        if (p.valid()) best = max(best, stands_for(p, position, normal, along));
    }
    for (uint i = 0; i < count; ++i)
    {
        Probe p = gi.probes[gi.tiles[list + 1 + i]];
        best = max(best, stands_for(p, position, normal, along));
    }
    return best;
}

void refine<let fine : bool>(uint2 id)
{
    uint step = fine ? 4 : 8;
    uint2 pixel = id * step + gi.offset % step;
    if (any(pixel >= gi.view.size)) return;
    Probe p = make(pixel);
    if (!p.valid()) return;
    uint2 tile = probe_tile(pixel, gi.spacing);
    uint at = tile.y * gi.grid.x + tile.x, list = at * (kTileSlots + 1), counters = counters_of(at);
    uint coarse = 0;
    if (fine) coarse = gi.tiles[counters];  // immutable after the barrier between refine_8 and refine_4
    if (coverage(pixel, p.position.xyz, unpack_normal(p.normal), p.position.w, list, coarse) > 0.3) return;

    // At most 3x3 coarse samples fit a tile. Fine candidates can overflow it. Claim room before spending the global
    // budget, but only publish an entry after getting a probe: global exhaustion must not leave holes in this list.
    if (fine)
    {
        uint claimed;
        InterlockedAdd(gi.tiles[counters + 1], 1, claimed);
        if (coarse + claimed >= kTileSlots) return;
    }
    uint before;
    InterlockedAdd(gi.probe_counters[step == 8 ? kProbeWanted : kProbeWanted4], 1, before);
    // If there were too many last time, spread the shortage over the image instead of leaving its end without.
    uint first = gi.probe_counters[kProbeWantedBefore], second = gi.probe_counters[kProbeWantedBefore4];
    float room = step == 8 ? float(gi.max_adaptive) : max(0.0, float(gi.max_adaptive) - float(first));
    float chance = room / max(1.0, float(step == 8 ? first : second));
    if (chance < 1 && to_unit(hash(pixel.x, pixel.y, gi.frame)) >= chance) return;

    uint number;
    InterlockedAdd(gi.probe_counters[kProbeAdaptive], 1, number);
    if (number >= gi.max_adaptive) return;
    number += gi.grid_count();
    put(number, p);
    uint slot;
    InterlockedAdd(gi.tiles[list], 1, slot);
    if (slot < kTileSlots) gi.tiles[list + 1 + slot] = number;
    if (!fine) InterlockedAdd(gi.tiles[counters], 1);
}
[shader("compute")][numthreads(8, 8, 1)]
void refine_8(uint2 id : SV_DispatchThreadID) { refine<false>(id); }
[shader("compute")][numthreads(8, 8, 1)]
void refine_4(uint2 id : SV_DispatchThreadID) { refine<true>(id); }

[shader("compute")][numthreads(1, 1, 1)]
void finish()
{
    uint count = min(gi.probe_counters[kProbeAdaptive], gi.max_adaptive);
    gi.probe_counters[kProbeAdaptive] = count;
    gi.probe_counters[kProbeArgs] = gi.grid_count() + count;
    gi.probe_counters[kProbeArgs + 1] = 1;
    gi.probe_counters[kProbeArgs + 2] = 1;
    gi.probe_counters[kProbeAims] = min(gi.probe_counters[kProbeAims], gi.grid_count() + gi.max_adaptive);
    gi.probe_counters[kProbeAimArgs] = (gi.probe_counters[kProbeAims] + 63) / 64;
    gi.probe_counters[kProbeAimArgs + 1] = 1;
    gi.probe_counters[kProbeAimArgs + 2] = 1;
}
