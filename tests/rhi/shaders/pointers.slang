// Bindless buffers as raw GPU pointers stored in a buffer.
struct Mesh { float4* positions; uint* indices; };
StructuredBuffer<Mesh> meshes;
RWStructuredBuffer<float4> output;

[shader("compute")]
[numthreads(64, 1, 1)]
void computeMain(uint3 tid : SV_DispatchThreadID)
{
    Mesh m = meshes[tid.x % 8];
    output[tid.x] = m.positions[m.indices[1]];
}
