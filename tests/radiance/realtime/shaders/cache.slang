// Drives the irradiance cache with made-up surface points; cache_test.cpp checks the table.
import gi_math;
import gi_cache;

struct Point { float4 position; float4 normal; }
struct Params
{
    Cache cache;
    StructuredBuffer<Point> points;
    RWStructuredBuffer<uint4> result;  // cell, key, valid
    StructuredBuffer<uint> chosen;
    uint count;
    uint from_probe;
    uint mark;    // `lit`: flags to store
    uint pad;
}
ParameterBlock<Params> params;

[shader("compute")][numthreads(64, 1, 1)]
void touch(uint i : SV_DispatchThreadID)
{
    if (i >= params.count) return;
    Cache cache = params.cache;
    Point p = params.points[i];
    uint cell = cache.touch(p.position.xyz, p.normal.xyz, params.from_probe != 0);
    params.result[i] = uint4(cell, cache.key_of(p.position.xyz, p.normal.xyz, cache.level_at(p.position.xyz)), 0);
}
[shader("compute")][numthreads(64, 1, 1)]
void look(uint i : SV_DispatchThreadID)
{
    if (i >= params.count) return;
    Cache cache = params.cache;
    Point p = params.points[i];
    uint cell = cache.locate(p.position.xyz, p.normal.xyz, false);
    float3 e;
    bool valid = cache.read(cell, e);
    float3 stored = cell == kNoCell ? 0 : cache.point_of(cell, 1);
    params.result[i] = uint4(cell, valid ? 1 : 0, asuint(length(stored - p.position.xyz)), cell == kNoCell ? 0 : Cache.level_of(cache.keys[cell]));
}
[shader("compute")][numthreads(64, 1, 1)]
void link(uint i : SV_DispatchThreadID)
{
    if (i >= params.count) return;
    Cache cache = params.cache;
    Point p = params.points[i];
    params.result[i] = uint4(cache.link_to(cache.locate(p.position.xyz, p.normal.xyz, false)), 0, 0, 0);
}
// Cell or kNoCell, and which cell the link was made for. Links come as two numbers of 16 bits, which floats hold exactly.
[shader("compute")][numthreads(64, 1, 1)]
void follow(uint i : SV_DispatchThreadID)
{
    if (i >= params.count) return;
    Cache cache = params.cache;
    float4 p = params.points[i].position;
    uint link = uint(p.x) | uint(p.y) << 16;
    params.result[i] = uint4(cache.follow(link, cache.stamp_now(false)), link == kNoCell ? kNoCell : link & 0xFFFFF, 0, 0);
}
// Stands in for the lighting pass: marks the chosen cells as lit.
[shader("compute")][numthreads(64, 1, 1)]
void lit(uint i : SV_DispatchThreadID)
{
    Cache cache = params.cache;
    if (i >= cache.counters[kCountChosen]) return;
    uint cell = params.chosen[i];
    cache.updated[cell] = cache.frame;
    cache.light[cell] = pack_half4(float4(1, 2, 3, params.mark));
}
// The next kRays rays of each point's cell, as the lighting pass sends them, then counts the cell as lit. A byte for each ray: its
// place among the remembered ones, and in which of 4 x 4 parts of the hemisphere it goes.
[shader("compute")][numthreads(64, 1, 1)]
void aim(uint i : SV_DispatchThreadID)
{
    static const uint kRays = 4;
    if (i >= params.count) return;
    Cache cache = params.cache;
    Point p = params.points[i];
    uint cell = cache.locate(p.position.xyz, p.normal.xyz, false), ray = cache.next_ray(cell, kRays), rays = 0;
    for (uint k = 0; k < kRays; ++k)
    {
        uint2 part = min(uint2(sobol(ray + k, hash(cell, 3)) * 4), 3);
        rays |= ((ray + k) % kLinks | (part.y * 4 + part.x) << 4) << (8 * k);
    }
    cache.count_lit(cell);
    params.result[i] = uint4(rays, cell, 0, 0);
}
