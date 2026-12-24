struct Params { Texture2D<float4> source; RWTexture2D<float4> target; SamplerState smp; float4 value; }
ParameterBlock<Params> params;

[shader("compute")][numthreads(8, 8, 1)]
void fill(uint3 id : SV_DispatchThreadID) { params.target[id.xy] = params.value; }

[shader("compute")][numthreads(8, 8, 1)]
void add(uint3 id : SV_DispatchThreadID) { params.target[id.xy] = params.source.Load(int3(id.xy, 0)) + params.value; }

[shader("compute")][numthreads(8, 8, 1)]
void downsample(uint3 id : SV_DispatchThreadID)
{
    int3 p = int3(id.xy * 2, 0);
    params.target[id.xy] = (params.source.Load(p) + params.source.Load(p + int3(1, 0, 0)) + params.source.Load(p + int3(0, 1, 0)) + params.source.Load(p + int3(1, 1, 0))) / 4;
}

[shader("vertex")]
float4 whole_target(uint id : SV_VertexID) : SV_Position { return float4(id == 1 ? 3 : -1, id == 2 ? 3 : -1, 0.5, 1); }
[shader("fragment")]
float4 copy_plus(float4 position : SV_Position) : SV_Target { return params.source.Load(int3(int2(position.xy), 0)) + params.value; }
