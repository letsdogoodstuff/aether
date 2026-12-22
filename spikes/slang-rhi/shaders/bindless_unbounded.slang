// Unbounded resource arrays (HLSL-style bindless).
Texture2D<float4> textures[];
StructuredBuffer<float4> buffers[];
StructuredBuffer<uint> indices;
RWStructuredBuffer<float4> output;

[shader("compute")]
[numthreads(64, 1, 1)]
void computeMain(uint3 tid : SV_DispatchThreadID)
{
    uint i = indices[tid.x];
    output[tid.x] = textures[NonUniformResourceIndex(i)].Load(int3(0)) + buffers[NonUniformResourceIndex(i)][0];
}
