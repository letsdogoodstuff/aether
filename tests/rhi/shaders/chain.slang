// Work that takes long, so that whoever does not wait for it reads the old contents. See chain_test.cpp.
struct Params { RWStructuredBuffer<uint> data; Texture2D<float4> source; uint count; uint iterations; uint value; uint pad; }
ParameterBlock<Params> p;

float busy(float x)
{
    for (uint i = 0; i < p.iterations; ++i) x = sin(x) * 1.7 + 0.3;
    return x > 100000 ? 1 : 0;  // never, but the compiler does not know
}
[shader("compute")][numthreads(64, 1, 1)]
void write(uint3 id : SV_DispatchThreadID)
{
    if (id.x < p.count) p.data[id.x] = p.value + uint(busy(id.x));
}
// Vertex id.x of a grid of 64x64 squares over [0, 1], two triangles each, all at depth z = value.
[shader("compute")][numthreads(64, 1, 1)]
void lift(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= p.count) return;
    const uint2 corners[6] = { uint2(0, 0), uint2(1, 0), uint2(0, 1), uint2(1, 1), uint2(0, 1), uint2(1, 0) };
    uint square = id.x / 6;
    float2 at = float2(uint2(square % 64, square / 64) + corners[id.x % 6]) / 64;
    p.data[id.x * 3] = asuint(at.x);
    p.data[id.x * 3 + 1] = asuint(at.y);
    p.data[id.x * 3 + 2] = asuint(p.value + busy(id.x));
}
[shader("vertex")] float4 cover(uint id : SV_VertexID) : SV_Position { return float4(id == 1 ? 3 : -1, id == 2 ? 3 : -1, 0.5, 1); }
[shader("vertex")] float4 miss(uint id : SV_VertexID) : SV_Position { return float4(10 + id, 10 + id * id, 0.5, 1); }
[shader("fragment")] float4 fill(float4 pos : SV_Position) : SV_Target { return float4(p.value + busy(pos.x + pos.y)); }
[shader("fragment")] float4 show(float4 pos : SV_Position) : SV_Target { return p.source.Load(int3(int2(pos.xy), 0)); }
