// Every texel of a mip through a sampler, slices one after the other.
struct Params { DescriptorHandle<Texture2DArray<float4>> layers; DescriptorHandle<Texture3D<float4>> volume; DescriptorHandle<SamplerState> smp; uint4 size_mip; RWStructuredBuffer<float4> output; }
ParameterBlock<Params> params;

[shader("compute")][numthreads(1, 1, 1)]
void layers(uint3 id : SV_DispatchThreadID)
{
    float2 uv = (float2(id.xy) + 0.5) / float2(params.size_mip.xy);
    params.output[(id.z * params.size_mip.y + id.y) * params.size_mip.x + id.x] = nonuniform(params.layers).SampleLevel(nonuniform(params.smp), float3(uv, id.z), params.size_mip.w);
}

[shader("compute")][numthreads(1, 1, 1)]
void volume(uint3 id : SV_DispatchThreadID)
{
    float3 uvw = (float3(id) + 0.5) / float3(params.size_mip.xyz);
    params.output[(id.z * params.size_mip.y + id.y) * params.size_mip.x + id.x] = nonuniform(params.volume).SampleLevel(nonuniform(params.smp), uvw, params.size_mip.w);
}
