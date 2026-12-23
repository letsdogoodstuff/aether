// The finished picture onto a window's back buffer. Both hold display-encoded values, so they are copied as they are.
import common;

struct Params
{
    Texture2D<float4> picture;
    uint2 size;
}
ParameterBlock<Params> params;

[shader("vertex")]
float4 cover(uint number : SV_VertexID) : SV_Position { return float4(number == 1 ? 3 : -1, number == 2 ? 3 : -1, 0, 1); }

[shader("fragment")]
float4 copy(float4 position : SV_Position) : SV_Target { return params.picture.Load(int3(min(int2(position.xy), int2(params.size) - 1), 0)); }
