// Bindless through DescriptorHandle<T> stored in a buffer.
struct Entry { DescriptorHandle<Texture2D<float4>> tex; DescriptorHandle<StructuredBuffer<float4>> buf; };
StructuredBuffer<Entry> table;
RWStructuredBuffer<float4> output;

[shader("compute")]
[numthreads(64, 1, 1)]
void computeMain(uint3 tid : SV_DispatchThreadID)
{
    Entry e = table[tid.x % 8];
    Texture2D<float4> t = nonuniform(e.tex);
    StructuredBuffer<float4> b = nonuniform(e.buf);
    output[tid.x] = t.Load(int3(0)) + b[0];
}
