struct Args { uint a, b, c, d; }
struct Params { RWStructuredBuffer<uint> dispatch_args; RWStructuredBuffer<uint> draw_args; RWStructuredBuffer<uint> counter; uint groups; }
ParameterBlock<Params> params;

[shader("compute")][numthreads(1, 1, 1)]
void write_args()
{
    params.dispatch_args[0] = params.groups;
    params.dispatch_args[1] = 1;
    params.dispatch_args[2] = 1;
    // Two DrawArgs, then two DrawIndexedArgs: left and right half of the target.
    for (uint i = 0; i < 2; ++i)
    {
        params.draw_args[i * 4 + 0] = 6;
        params.draw_args[i * 4 + 1] = 1;
        params.draw_args[i * 4 + 2] = i * 6;
        params.draw_args[i * 4 + 3] = 0;
        params.draw_args[8 + i * 5 + 0] = 6;
        params.draw_args[8 + i * 5 + 1] = 1;
        params.draw_args[8 + i * 5 + 2] = 0;
        params.draw_args[8 + i * 5 + 3] = i * 6;
        params.draw_args[8 + i * 5 + 4] = 0;
    }
}
[shader("compute")][numthreads(1, 1, 1)]
void count() { InterlockedAdd(params.counter[0], 1); }

[shader("vertex")]
float4 half_quad(uint id : SV_VertexID) : SV_Position
{
    const float2 corner[6] = { float2(0, -1), float2(1, -1), float2(0, 1), float2(0, 1), float2(1, -1), float2(1, 1) };
    float2 p = corner[id % 6];
    return float4(p.x - (id < 6 ? 1 : 0), p.y, 0.5, 1);
}
[shader("fragment")]
float4 white(float4 position : SV_Position) : SV_Target { return float4(1); }
