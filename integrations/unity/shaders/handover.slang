// The handover test: every pixel holds the number of the frame, after as much work as asked for.
struct Params
{
    uint frame;
    uint loops;
}
ParameterBlock<Params> params;

[shader("vertex")]
float4 cover(uint number : SV_VertexID) : SV_Position { return float4(number == 1 ? 3 : -1, number == 2 ? 3 : -1, 0, 1); }

[shader("fragment")]
float4 numbered(float4 position : SV_Position) : SV_Target
{
    // Kept below 1 from the start: with no loops the test further down must not see the bare position.
    float x = frac(position.x * 0.001 + position.y * 0.002);
    for (uint i = 0; i < params.loops; ++i) x = frac(sin(x * 12.9898 + float(i)) * 43758.5453);
    // x is below 1, so the work never shows, which the compiler cannot know.
    const float seen = x > 2 ? 1 : 0;
    const uint3 digits = uint3(params.frame, params.frame >> 8, params.frame >> 16) & 255;
    return float4(float3(digits) / 255 + seen, 1);
}
