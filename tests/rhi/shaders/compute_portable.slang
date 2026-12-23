// compute.slang rewritten with Atomic<T> groupshared so that it also targets WGSL.
struct Params { uint count; uint bias; };
ConstantBuffer<Params> params;
StructuredBuffer<uint> input;
RWStructuredBuffer<uint> output;
RWStructuredBuffer<Atomic<uint>> counters;
groupshared Atomic<uint> gsSum;
groupshared uint gsData[64];

[shader("compute")]
[numthreads(64, 1, 1)]
void computeMain(uint3 tid : SV_DispatchThreadID, uint gi : SV_GroupIndex, uint3 gid : SV_GroupID)
{
    if (gi == 0) gsSum.store(0);
    GroupMemoryBarrierWithGroupSync();
    gsData[gi] = input[tid.x];
    gsSum.add(input[tid.x]);
    GroupMemoryBarrierWithGroupSync();
    output[tid.x] = gsData[63 - gi] + params.bias;
    if (gi == 0) output[params.count + gid.x] = gsSum.load();
    counters[0].add(1);
    counters[1].max(tid.x);
}
