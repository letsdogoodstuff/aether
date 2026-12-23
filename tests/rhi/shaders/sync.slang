struct ChainParams { StructuredBuffer<uint> from; RWStructuredBuffer<uint> to; uint count; }
ParameterBlock<ChainParams> chain;

// Reads the mirrored element, which the previous step wrote late if its index is high: any overlap of two steps gives
// wrong values.
[shader("compute")][numthreads(64, 1, 1)]
void step(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= chain.count) return;
    float x = id.x;
    for (uint i = 0; i < id.x / 512; ++i) x = sin(x) * 1.7 + 0.3;
    chain.to[id.x] = chain.from[chain.count - 1 - id.x] + (x > 100000 ? 2 : 1);
}
