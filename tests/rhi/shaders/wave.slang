// Wave (subgroup) operations.
RWStructuredBuffer<uint> output;

[shader("compute")]
[numthreads(32, 1, 1)]
void computeMain(uint3 tid : SV_DispatchThreadID)
{
    uint i = tid.x;
    uint base = i * 8;
    output[base + 0] = WaveGetLaneCount();
    output[base + 1] = WaveGetLaneIndex();
    output[base + 2] = WaveActiveSum(1u);
    output[base + 3] = WavePrefixSum(1u);
    output[base + 4] = WaveActiveMax(WaveGetLaneIndex());
    output[base + 5] = WaveReadLaneFirst(i);
    output[base + 6] = countbits(WaveActiveBallot(true).x);
    output[base + 7] = WaveActiveAnyTrue(i == 3) ? 1 : 0;
}
