// A fragment shader whose cost is set by the test.
struct Params { uint iterations; uint pad; };
ParameterBlock<Params> params;

[shader("vertex")]
float4 triangle_over_all(uint id : SV_VertexID) : SV_Position { return float4(id == 1 ? 3 : -1, id == 2 ? 3 : -1, 0.5, 1); }

[shader("fragment")]
float4 slow(float4 position : SV_Position) : SV_Target
{
    float x = position.x * 0.001;
    for (uint i = 0; i < params.iterations; ++i) x = sin(x * 1.7 + position.y);
    return float4(x, 0, 0, 1);
}
