// Texture read-write, format attributes, texture atomics.
[format("r32f")] RWTexture2D<float> accum;
[format("rgba16f")] RWTexture2D<float4> color;
[format("r32ui")] RWTexture2D<uint> atomicTex;
Texture2D<float4> src;

[shader("compute")]
[numthreads(8, 8, 1)]
void computeMain(uint3 tid : SV_DispatchThreadID)
{
    float v = accum[tid.xy];             // read
    accum[tid.xy] = v + 1.0;             // write same texel
    color[tid.xy] = src.Load(int3(tid.xy, 0)) * 2.0;
    InterlockedAdd(atomicTex[uint2(0, 0)], 1);
}
