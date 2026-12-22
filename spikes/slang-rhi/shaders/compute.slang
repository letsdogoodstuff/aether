// Basic compute: constants, structured buffer, groupshared, atomics, barriers.
struct Params { uint count; uint bias; };
ConstantBuffer<Params> params;
StructuredBuffer<uint> input;
RWStructuredBuffer<uint> output;
RWStructuredBuffer<Atomic<uint>> counters;
groupshared uint gsSum;
groupshared uint gsData[64];

[shader("compute")]
[numthreads(64, 1, 1)]
void computeMain(uint3 tid : SV_DispatchThreadID, uint gi : SV_GroupIndex, uint3 gid : SV_GroupID)
{
    if (gi == 0) gsSum = 0;
    GroupMemoryBarrierWithGroupSync();
    gsData[gi] = input[tid.x];
    InterlockedAdd(gsSum, input[tid.x]);          // groupshared atomic (HLSL style)
    GroupMemoryBarrierWithGroupSync();
    output[tid.x] = gsData[63 - gi] + params.bias; // groupshared cross-thread read
    if (gi == 0) output[params.count + gid.x] = gsSum;
    counters[0].add(1);                            // buffer atomic (Slang Atomic<T>)
    counters[1].max(tid.x);
}
