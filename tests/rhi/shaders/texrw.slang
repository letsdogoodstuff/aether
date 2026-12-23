// Texture read-write, format attributes, texture atomics. All through one block, as the RHI requires.
struct Params
{
    [format("r32f")] RWTexture2D<float> accum;
    [format("rgba16f")] RWTexture2D<float4> color;
    [format("r32ui")] RWTexture2D<uint> counter;
    Texture2D<float4> src;
}
ParameterBlock<Params> params;

[shader("compute")]
[numthreads(8, 8, 1)]
void computeMain(uint3 tid : SV_DispatchThreadID)
{
    float v = params.accum[tid.xy];  // read
    params.accum[tid.xy] = v + 1.0;  // write the same texel
    params.color[tid.xy] = params.src.Load(int3(tid.xy, 0)) * 2.0;
    InterlockedAdd(params.counter[uint2(0, 0)], 1);
}
