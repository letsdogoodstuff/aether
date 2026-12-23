// Which way does light take into a closed room that stands in the open? Looks at every cell of the cache. For leak_test.cpp.
import gi_math;
import gi_cache;

struct Params
{
    Cache cache;
    float inner, outer, top;            // of the room's walls, metres from the middle, and its height
    float dark;                         // less light than this does not count
    RWStructuredBuffer<uint> counters;  // see Counters in leak_test.cpp
}
ParameterBlock<Params> params;

// Where a cell's rays start: 0 in the room, 1 in the solid of its walls, 2 outside or in the floor or the roof.
uint place(uint cell)
{
    Cache cache = params.cache;
    uint2 key = cache.keys[cell];
    float3 p = cache.point_of(cell, 0) + cache.normal_of(cell, 0) * max(0.001, cache.size_of(Cache.level_of(key)) * 0.01);  // as in gi_cache_light
    float away = max(abs(p.x), abs(p.z));
    if (p.y <= 0 || p.y >= params.top || away >= params.outer) return 2;
    return away < params.inner ? 0 : 1;
}
void count(uint at) { InterlockedAdd(params.counters[at], 1); }

[shader("compute")][numthreads(64, 1, 1)]
void look(uint cell : SV_DispatchThreadID)
{
    Cache cache = params.cache;
    uint flags = cache.flags(cell);
    for (uint i = cell / kSlots * kSlots; i < cell; ++i)
        if (cache.tags[cell] != 0 && cache.tags[i] == cache.tags[cell]) { count(19); break; }
    if (cache.tags[cell] == 0 || (flags & kValid) == 0 || (flags & kSplit) != 0) return;
    uint2 key = cache.keys[cell];
    float3 point = cache.point_of(cell, 0), low = cache.corner_of(key);
    float size = cache.size_of(Cache.level_of(key));
    uint where = place(cell);
    bool within = where == 0;
    count(0);
    if (where == 1) count(15);

    // Cells of the floor that hold parts of both sides.
    float2 near = max(max(low.xz, -(low.xz + size)), 0), far = max(abs(low.xz), abs(low.xz + size));  // from the middle
    if (key.y >> 23 == 2 && abs(point.y) < 0.01 && all(near < params.inner) && any(far > params.outer))
    {
        count(1);
        if (!within)
        {
            bool first = cache.updated[cell] == cache.frame && (flags & kAgeMask) == kAge;
            count(2);
            if (first) count(3);
            else if ((flags & kCrowded) != 0) count(4);
            else count((flags & kPassedMask) < kClearAfter * kPassed ? 5 : 6);
        }
    }

    float light = luminance(unpack_half4(cache.light[cell]).rgb);
    if (where == 1 && light > params.dark) { count(16); InterlockedMax(params.counters[17], uint(light * 100)); }
    if (!within || light <= params.dark) return;
    count(7);
    InterlockedMax(params.counters[8], uint(light * 100));
    if (luminance(cache.history[cell * kHistory].rgb) > params.dark) count(9);
    // The brightest of the surfaces its rays remember.
    float most = 0;
    uint from = kNoCell;
    for (uint k = 0; k < kLinks; ++k)
    {
        uint4 link = cache.links[cell * kLinks + k];
        if (link.w == ~0u) continue;
        float seen = luminance(unpack_rgb9e5(link.w));
        if (seen > most) { most = seen; from = (link.y >> 31) != 0 ? kNoCell : link.x & 0xFFFFF; }
    }
    if (most <= params.dark) count(10);                                       // none is bright now
    else if (from == kNoCell) count(11);                                      // the sky
    else if ((cache.flags(from) & kSplit) != 0 || cache.tags[from] == 0) count(12);  // gone by now
    else
    {
        uint other = place(from);
        count(other == 0 ? 13 : other == 1 ? 18 : 14);
    }
}
