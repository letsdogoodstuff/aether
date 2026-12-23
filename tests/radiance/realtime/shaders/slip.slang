// Do rays leave a closed room? Every thread traces many rays from points just before the room's inner surfaces, as cells do.
import gi_math;
import rt_scene;
import aether.trace;

struct Slip { float4 origin; float4 direction; float4 at; uint4 what; }  // at.w: distance; what: instance, primitive, side it started from
struct Params
{
    RtScene scene;
    RWStructuredBuffer<uint> counters;  // rays that got out, of them into the sky, shadow rays that found nothing
    RWStructuredBuffer<Slip> slips;
    float4 low, high;                   // of the room; low.w: how far before the surface rays start
    uint seed, rays, pad0, pad1;
}
ParameterBlock<Params> params;

[shader("compute")][numthreads(64, 1, 1)]
void slip(uint thread : SV_DispatchThreadID)
{
    float3 low = params.low.xyz, size = params.high.xyz - low;
    for (uint k = 0; k < params.rays; ++k)
    {
        uint seed = hash(thread, k, params.seed);
        float3 r = float3(to_unit(hash(seed, 1)), to_unit(hash(seed, 2)), to_unit(hash(seed, 3)));
        uint side = hash(seed, 4) % 6;
        float3 n = 0;
        n[side >> 1] = (side & 1) != 0 ? -1 : 1;
        r[side >> 1] = (side & 1) != 0 ? 1 : 0;
        float3 origin = low + size * r + n * params.low.w;
        float3 direction = sample_cosine(n, float2(to_unit(hash(seed, 5)), to_unit(hash(seed, 6))));
        // The point on the sides next to it may lie closer to them than that.
        origin = clamp(origin, low + params.low.w, params.high.xyz - params.low.w);
        RtHit hit = rt_closest(params.scene, { origin, 0, direction, 1e5 });
        float3 at = origin + direction * hit.t;
        bool out = !hit.valid() || any(at < low - 0.01) || any(at > params.high.xyz + 0.01);
        if (!rt_any(params.scene, { origin, 0, direction, 1e5 })) InterlockedAdd(params.counters[2], 1);
        if (!out) continue;
        uint number;
        InterlockedAdd(params.counters[0], 1, number);
        if (!hit.valid()) InterlockedAdd(params.counters[1], 1);
        if (number < 256)
            params.slips[number] = { float4(origin, 0), float4(direction, 0), float4(at, hit.valid() ? hit.t : -1), uint4(hit.valid() ? hit.instance : ~0u, hit.valid() ? hit.primitive : ~0u, side, 0) };
    }
}
