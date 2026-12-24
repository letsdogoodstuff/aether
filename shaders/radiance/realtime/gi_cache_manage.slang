// Bookkeeping of the irradiance cache, once per frame after the rays that touch it: evicts, then picks the cells to light.
import gi_math;
import gi_cache;

struct Params
{
    Cache cache;
    RWStructuredBuffer<uint2> waiting;  // cell, waiting time
    RWStructuredBuffer<uint> chosen;    // cells to light
    uint budget;                        // at most this many are chosen
    uint keep_frames;                   // a cell nobody touched for this long is dropped
    uint active_frames;                 // a cell nobody touched for this long is not lit
    uint pad;
}
ParameterBlock<Params> params;

[shader("compute")][numthreads(16, 1, 1)]
void begin(uint i : SV_DispatchThreadID)
{
    if (i < 5) for (uint k = i * 16; k < (i + 1) * 16; ++k) if (k != kCountFull) params.cache.counters[k] = 0;
}

[shader("compute")][numthreads(64, 1, 1)]
void scan(uint cell : SV_DispatchThreadID)
{
    Cache cache = params.cache;
    if (cache.tags[cell] == 0) return;
    cache.lots[cell] = 0;
    uint touched = cache.touched[cell], unused = cache.frame - (touched >> 1);
    if (unused > params.keep_frames || touched == 0)  // 0: see Cache::make_room
    {
        cache.give_up(cell);
        InterlockedAdd(cache.counters[kCountEvicted], 1);
        return;
    }
    InterlockedAdd(cache.counters[kCountCells], 1);
    uint flags = cache.flags(cell);
    if ((flags & kSplit) != 0) { InterlockedAdd(cache.counters[kCountSplit], 1); return; }  // its smaller cells do the work
    if (unused > params.active_frames) return;
    // A new cell comes first. Cells that a probe sees count double against cells that only light other cells.
    uint updated = cache.updated[cell];
    uint wait = updated == 0 ? kHistogramSize - 1 : min(kHistogramSize - 2, (cache.frame - updated) * ((touched & 1) != 0 ? 2 : 1));
    uint at;
    InterlockedAdd(cache.counters[kCountWaiting], 1, at);
    params.waiting[at] = uint2(cell, wait);
    InterlockedAdd(cache.counters[kHistogram + wait], 1);
}

[shader("compute")][numthreads(1, 1, 1)]
void divide()
{
    Cache cache = params.cache;
    uint room = params.budget, threshold = 0;
    float chance = 1;
    for (int wait = int(kHistogramSize) - 1; wait >= 0; --wait)
    {
        uint count = cache.counters[kHistogram + wait];
        if (count > room || wait == 0)
        {
            threshold = uint(wait);
            if (count > room) chance = float(room) / float(count);
            break;
        }
        room -= count;
    }
    cache.counters[kThreshold] = threshold;
    cache.counters[kAbove] = params.budget - room;
    cache.counters[kChance] = uint(min(chance, 0.99999994) * 4294967296.0);
    cache.counters[kListArgs] = (cache.counters[kCountWaiting] + 63) / 64;
    cache.counters[kListArgs + 1] = 1;
    cache.counters[kListArgs + 2] = 1;
}

[shader("compute")][numthreads(64, 1, 1)]
void choose(uint i : SV_DispatchThreadID)
{
    Cache cache = params.cache;
    if (i >= cache.counters[kCountWaiting]) return;
    uint2 cell = params.waiting[i];
    uint threshold = cache.counters[kThreshold];
    bool drawn = cell.y == threshold;
    if (cell.y < threshold || (drawn && hash(cell.x, cache.frame) > cache.counters[kChance])) return;
    // The draw may bring a few too many. They must not take the place of a cell that waited longer, such as a new one.
    uint at;
    InterlockedAdd(cache.counters[drawn ? kCountDrawn : kCountChosen], 1, at);
    if (drawn) at += cache.counters[kAbove];
    if (at < params.budget) params.chosen[at] = cell.x;
}

[shader("compute")][numthreads(1, 1, 1)]
void finish()
{
    Cache cache = params.cache;
    uint count = min(cache.counters[kAbove] + cache.counters[kCountDrawn], params.budget);
    cache.counters[kCountChosen] = count;
    cache.counters[kLightArgs] = (count + 63) / 64;
    cache.counters[kLightArgs + 1] = 1;
    cache.counters[kLightArgs + 2] = 1;
}
