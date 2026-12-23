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
    float3 stored = cell == kNoCell ? 0 : cache.unpack_point(cache.points[cell * 2 + 1].x, cache.keys[cell]);
    params.result[i] = uint4(cell, valid ? 1 : 0, asuint(length(stored - p.position.xyz)), cell == kNoCell ? 0 : Cache.level_of(cache.keys[cell]));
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
