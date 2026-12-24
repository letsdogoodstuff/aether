// Puts the frame together, averages frames, measures brightness and maps the result to the screen.
import common;
import atmosphere;
import sky;
import air;

struct Combine
{
    Frame frame;
    Sky sky;
    Air air;
    StructuredBuffer<float4> state;
    Texture2D<float4> panorama;
    SamplerState clamped;
    Texture2D<float> depth;
    Texture2D<float4> direct;
    Texture2D<float4> indirect;
    Texture2D<float4> emissive;
    RWTexture2D<float2> motion;
    RWTexture2D<float4> sum;  // the average of the frames so far
    Texture2DArray<float4> air_light;  // see air.slang
    Texture2D<float4> clouds;  // at half the size: their light with the air before them, times exposure; w: what passes. Only if sky.cover > 0
    uint average;             // else only this frame
    uint half_floats;         // are in sum, which holds one frame then. 2: rounded up or down by chance
    Texture2D<float4> layer;    // only for combine_with_glass, see glass_pass.slang
    Texture2D<uint4> nearest;
}
ParameterBlock<Combine> combine_params;

void put_together(uint2 pixel, constexpr bool glass)
{
    Frame frame = combine_params.frame;
    if (any(pixel >= frame.size)) return;
    int3 at = int3(pixel, 0);
    float3 color;
    float depth = combine_params.depth.Load(at);
    if (depth > 0)
    {
        color = combine_params.direct.Load(at).rgb + combine_params.indirect.Load(at).rgb + combine_params.emissive.Load(at).rgb;
        if (combine_params.air.any())
        {
            float2 p = frame.sample_point(pixel);
            float3 way = frame.view_direction(p);
            float reach = length(way);
            color = through_air(combine_params.air, combine_params.air_light, combine_params.clamped, color, p / frame.size, way.y / reach, frame.distance(depth) * reach / 1000);
        }
    }
    else
    {
        float3 d = normalize(frame.view_direction(frame.sample_point(pixel)));
        color = clear_sky(combine_params.sky, combine_params.panorama, combine_params.clamped, combine_params.state[0].rgb, d);
        if (dot(d, combine_params.sky.sun.xyz) > combine_params.sky.sun.w && d.y > combine_params.sky.disk.w) color += combine_params.sky.disk.rgb;
        color = min(color * frame.exposure, 65000);
        if (combine_params.sky.cover > 0)
        {
            float4 cloud = combine_params.clouds.SampleLevel(combine_params.clamped, frame.sample_point(pixel) / float2((frame.size + 1) / 2 * 2), 0);
            color = color * cloud.a + cloud.rgb;
        }
        color = sky_through_fog(combine_params.air, combine_params.air_light, combine_params.clamped, color, frame.sample_point(pixel) / frame.size, d.y);
        // The sky moves with the camera's rotation only.
        float4 now = mul(float4(d, 0), frame.clip_from_world_still), before = mul(float4(d, 0), frame.previous_clip_from_world);
        combine_params.motion[pixel] = before.w > 1e-6 && now.w > 1e-6 ? (before.xy / before.w - now.xy / now.w) * float2(0.5, -0.5) * float2(frame.size) : float2(0);
    }
    if (glass)
    {
        float4 layer = combine_params.layer.Load(at);
        color = max(color * (1 - layer.a) + layer.rgb, 0);  // water takes some colors more than others
        // The image moves with what one sees more of.
        if (layer.a > 0.5)
        {
            uint motion = combine_params.nearest.Load(at).w;
            combine_params.motion[pixel] = float2(f16tof32(motion & 0xFFFF), f16tof32(motion >> 16));
        }
    }
    if (combine_params.half_floats != 0) color = min(color, 65000);
    if (combine_params.half_floats == 2)
    {
        // The store would cut the rest off, and what many frames add up to would be a little too dark.
        float3 step = asfloat(max(asuint(color) & 0x7F800000, 0x38800000)) / 1024;  // between neighbouring half floats
        color = floor(color / step + sample_2d(pixel, 61, frame.index).x) * step;
    }
    if (combine_params.average != 0 && frame.index > 0) color = lerp(combine_params.sum[pixel].rgb, color, 1.0 / (frame.index + 1));
    combine_params.sum[pixel] = float4(color, 1);
}

[shader("compute")][numthreads(8, 8, 1)]
void combine(uint3 id : SV_DispatchThreadID) { put_together(id.xy, false); }
// Where surfaces that let light through are in view.
[shader("compute")][numthreads(8, 8, 1)]
void combine_with_glass(uint3 id : SV_DispatchThreadID) { put_together(id.xy, true); }
