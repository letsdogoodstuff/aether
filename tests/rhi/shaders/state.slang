// Fixed-function state: one quad over the viewport at a given depth.
struct Params { float4 color; float depth; Texture2D<float> map; SamplerComparisonState compare; }
ParameterBlock<Params> params;

[shader("vertex")]
float4 full_quad(uint id : SV_VertexID) : SV_Position
{
    const float2 corner[6] = { float2(-1, -1), float2(1, -1), float2(-1, 1), float2(-1, 1), float2(1, -1), float2(1, 1) };
    return float4(corner[id], params.depth, 1);
}
[shader("fragment")]
float4 solid(float4 position : SV_Position) : SV_Target { return params.color; }
[shader("fragment")]
float4 lit(float4 position : SV_Position) : SV_Target { return params.color * params.map.SampleCmpLevelZero(params.compare, position.xy / 16, 0.4); }
