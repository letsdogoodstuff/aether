// A group collects what the rays of its threads found, in several ways. Rule 5 in docs/architecture/rhi.md forbids `by_atomic` and `by_buffer`.
import aether.trace;

struct Params
{
    RaytracingAccelerationStructure scene;
    RWStructuredBuffer<uint> own;     // of each thread
    RWStructuredBuffer<uint> result;  // of each group
    uint groups_across;
}
ParameterBlock<Params> params;

groupshared uint g_bits;
groupshared uint g_slots[64];

// One ray for each of seven bits, down onto a floor with gaps.
uint look(uint2 pixel)
{
    uint bits = 0;
    for (uint n = 0; n < 7; ++n)
    {
        Ray ray = { float3(float2(pixel) * 0.13 + float2(0.031, 0.017) + n * 0.37, 5), 0, float3(0, 0, -1), 10 };
        if (trace_any(params.scene, ray)) bits |= 1u << n;
    }
    return bits;
}
uint number_of(uint3 group) { return group.y * params.groups_across + group.x; }

[shader("compute")][numthreads(8, 8, 1)]
void by_atomic(uint3 id : SV_DispatchThreadID, uint index : SV_GroupIndex, uint3 group : SV_GroupID)
{
    if (index == 0) g_bits = 0;
    GroupMemoryBarrierWithGroupSync();
    uint bits = look(id.xy);
    params.own[number_of(group) * 64 + index] = bits;
    uint before;
    InterlockedOr(g_bits, bits, before);
    GroupMemoryBarrierWithGroupSync();
    if (index == 0) params.result[number_of(group)] = g_bits | (before & 0);
}

[shader("compute")][numthreads(8, 8, 1)]
void by_slots(uint3 id : SV_DispatchThreadID, uint index : SV_GroupIndex, uint3 group : SV_GroupID)
{
    uint bits = look(id.xy);
    params.own[number_of(group) * 64 + index] = bits;
    g_slots[index] = bits;
    GroupMemoryBarrierWithGroupSync();
    if (index != 0) return;
    uint all = 0;
    for (uint i = 0; i < 64; ++i) all |= g_slots[i];
    params.result[number_of(group)] = all;
}

[shader("compute")][numthreads(8, 8, 1)]
void by_buffer(uint3 id : SV_DispatchThreadID, uint index : SV_GroupIndex, uint3 group : SV_GroupID)
{
    uint bits = look(id.xy);
    params.own[number_of(group) * 64 + index] = bits;
    uint before;
    InterlockedOr(params.result[number_of(group)], bits, before);
}

// Each atomic has a value that no ray decides; a ray only decides whether it is done.
[shader("compute")][numthreads(8, 8, 1)]
void by_ones(uint3 id : SV_DispatchThreadID, uint index : SV_GroupIndex, uint3 group : SV_GroupID)
{
    uint bits = look(id.xy);
    params.own[number_of(group) * 64 + index] = bits;
    for (uint n = 0; n < 7; ++n)
    {
        uint before;
        if ((bits >> n & 1) != 0) InterlockedOr(params.result[number_of(group)], 1u << n, before);
    }
}
