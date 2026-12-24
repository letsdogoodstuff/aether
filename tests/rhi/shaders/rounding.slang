// What becomes of a value between two steps of a format: 64 of them, evenly spread over one step.
struct Params
{
    [format("rgba16f")] RWTexture2D<float4> halves;
    [format("rgba8")] RWTexture2D<float4> bytes;
    RWStructuredBuffer<uint> packed;
}
ParameterBlock<Params> params;

static const float kStep = 1.0 / 1024;  // of a half between 1 and 2
float between(uint x) { return (x + 0.5) / 64; }
float4 half_of(uint x) { return 1 + between(x) * kStep; }
float4 byte_of(uint x) { return (100 + between(x)) / 255; }

[shader("compute")]
[numthreads(64, 1, 1)]
void computeMain(uint3 at : SV_DispatchThreadID)
{
    params.halves[at.xy] = half_of(at.x);
    params.bytes[at.xy] = byte_of(at.x);
    params.packed[at.x] = f32tof16(half_of(at.x).x);
}

struct Out { float4 halves : SV_Target0; float4 bytes : SV_Target1; };
[shader("vertex")]
float4 cover(uint i : SV_VertexID) : SV_Position { return float4(i == 1 ? 3 : -1, i == 2 ? 3 : -1, 0, 1); }
[shader("fragment")]
Out fragmentMain(float4 at : SV_Position)
{
    Out o;
    o.halves = half_of(uint(at.x));
    o.bytes = byte_of(uint(at.x));
    return o;
}
