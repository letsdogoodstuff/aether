// Bindless as a sized resource array inside a ParameterBlock (argument buffer).
struct Heap { Texture2D<float4> textures[128]; StructuredBuffer<float4> buffers[128]; };
ParameterBlock<Heap> heap;
StructuredBuffer<uint> indices;
RWStructuredBuffer<float4> output;

[shader("compute")]
[numthreads(64, 1, 1)]
void computeMain(uint3 tid : SV_DispatchThreadID)
{
    uint i = NonUniformResourceIndex(indices[tid.x]);
    output[tid.x] = heap.textures[i].Load(int3(0)) + heap.buffers[i][0];
}
