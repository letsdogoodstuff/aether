// Puts the frame together, averages frames, measures brightness and maps the result to the screen.
import common;
import atmosphere;
import sky;

struct Combine
{
    Frame frame;
    Sky sky;
    StructuredBuffer<float4> state;
    Texture2D<float4> panorama;
    SamplerState clamped;
    Texture2D<float> depth;
    Texture2D<float4> direct;
    Texture2D<float4> indirect;
    Texture2D<float4> emissive;
    RWTexture2D<float2> motion;
    RWTexture2D<float4> sum;  // the average of the frames so far
    uint average;             // else only this frame
    uint pad;
}
ParameterBlock<Combine> combine_params;

[shader("compute")][numthreads(8, 8, 1)]
void combine(uint3 id : SV_DispatchThreadID)
{
    Frame frame = combine_params.frame;
    uint2 pixel = id.xy;
    if (any(pixel >= frame.size)) return;
    int3 at = int3(pixel, 0);
    float3 color;
    if (combine_params.depth.Load(at) > 0) color = combine_params.direct.Load(at).rgb + combine_params.indirect.Load(at).rgb + combine_params.emissive.Load(at).rgb;
    else
    {
        float3 d = normalize(frame.view_direction(frame.sample_point(pixel)));
        color = sky_radiance(combine_params.sky, combine_params.panorama, combine_params.clamped, combine_params.state[0].rgb, d);
        if (dot(d, combine_params.sky.sun.xyz) > combine_params.sky.sun.w && d.y > combine_params.sky.disk.w) color += combine_params.sky.disk.rgb;
        color = min(color * frame.exposure, 65000);
        // The sky moves with the camera's rotation only.
        float4 now = mul(float4(d, 0), frame.clip_from_world_still), before = mul(float4(d, 0), frame.previous_clip_from_world);
        combine_params.motion[pixel] = before.w > 1e-6 && now.w > 1e-6 ? (before.xy / before.w - now.xy / now.w) * float2(0.5, -0.5) * float2(frame.size) : float2(0);
    }
    if (combine_params.average != 0 && frame.index > 0) color = lerp(combine_params.sum[pixel].rgb, color, 1.0 / (frame.index + 1));
    combine_params.sum[pixel] = float4(color, 1);
}
