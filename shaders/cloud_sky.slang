// The picture of the whole sky with its clouds and the haze near the ground, for all that is lit by it or mirrors it: longitude and latitude as map_direction,
// on the scale of the panorama. The background has a sharper picture of its own: clouds.slang.
import common;
import atmosphere;
import sky;
import cloud_layer;
import air;

struct Params
{
    CloudLayer layer;
    WTexture2D<float4> target;
    uint2 size;
    uint first_row;  // it may be made in parts
}
ParameterBlock<Params> params;

[shader("compute")][numthreads(8, 8, 1)]
void cloud_sky(uint3 id : SV_DispatchThreadID)
{
    uint2 texel = uint2(id.x, id.y + params.first_row);
    if (any(texel >= params.size)) return;
    Sky sky = params.layer.sky;
    float3 light = 0, factor = params.layer.state[0].rgb;
    // Two rows of the clear sky, since the horizon is sharp.
    for (uint i = 0; i < 2; ++i)
        light += 0.5 * clear_sky(sky, params.layer.panorama, params.layer.clamped, float3(1), map_direction((float2(texel) + float2(0.5, 0.25 + 0.5 * i)) / float2(params.size)));
    float4 cloud = params.layer.seen(map_direction((float2(texel) + 0.5) / float2(params.size)), sample_2d(texel, 62, 0).x, 32);
    light = light * cloud.a + cloud.rgb / max(factor, 1e-20);
    // As seen from the ground, wherever the camera is: this lights all of the scene.
    if (sky.low.x > 0)
        light = lerp(params.layer.state[kSkyOnGround].rgb / max(factor, 1e-20), light, exp(-sky.low.x * column(0, map_direction((float2(texel) + 0.5) / float2(params.size)).y, kBeyond, sky.low.y)));
    params.target.Store(texel, float4(min(light, 65000), 1));
}
