// The sky for rays that leave the scene: the same one as in the background, without the sun's disk, which is a light.
import common;
import sky;

struct Params
{
    Sky sky;
    StructuredBuffer<float4> state;
    Texture2D<float4> panorama;
    SamplerState clamped;
    WTexture2D<float4> target;  // nits; longitude and latitude as map_direction
    uint2 size;
    uint2 pad;
}
ParameterBlock<Params> params;

[shader("compute")][numthreads(8, 8, 1)]
void rt_sky(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= params.size)) return;
    // Four samples per texel, since the horizon is sharp.
    float3 sum = 0;
    for (uint i = 0; i < 4; ++i)
        sum += sky_radiance(params.sky, params.panorama, params.clamped, params.state[0].rgb, map_direction((float2(id.xy) + 0.25 + 0.5 * float2(i & 1, i >> 1)) / float2(params.size)));
    params.target.Store(id.xy, float4(sum / 4, 1));
}
