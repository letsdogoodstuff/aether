struct Params { uint iterations; uint pad; RWStructuredBuffer<float> result; }
ParameterBlock<Params> params;

// Work in proportion to `iterations`.
[shader("compute")][numthreads(64, 1, 1)]
void busy(uint3 id : SV_DispatchThreadID)
{
    float x = id.x;
    for (uint i = 0; i < params.iterations; ++i) x = sin(x) * 1.7 + 0.3;
    params.result[id.x] = x;
}
