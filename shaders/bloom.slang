// Light that a lens and the eye scatter around whatever is bright. Glare falls off with the square of the angle, which is
// the same light in every octave of distance, so the picture is halved again and again and all sizes count the same.
// Nothing is cut off or added: the filters pass on exactly the light they get, and single bright pixels, spread over
// neighbours at each step, move smoothly. For that, a texel stands for exactly 2 x 2 texels of the level below it, also
// where a size is odd and the last ones reach over the edge.
import common;

struct Params
{
    uint2 size;    // of the target
    float2 texel;  // of what is read, as a share of it
    float own;     // widen: the share of the target's own light
    uint pad0, pad1, pad2;
    Texture2D<float4> source;
    SamplerState clamped;
    RWTexture2D<float4> target;
}
ParameterBlock<Params> params;

// Half floats end at 65504, and a broken pixel must not spread.
float3 read(float2 at, float2 offset) { return clamp(params.source.SampleLevel(params.clamped, at + offset * params.texel, 0).rgb, 0, 65000); }

// One level from the one twice its size, over 4 x 4 of its texels weighted 1 3 3 1: each lies between two for the sampler.
[shader("compute")][numthreads(8, 8, 1)]
void halve(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= params.size)) return;
    float2 at = (float2(id.xy) * 2 + 1) * params.texel;
    params.target[id.xy] = float4((read(at, float2(-0.75, -0.75)) + read(at, float2(0.75, -0.75)) + read(at, float2(-0.75, 0.75)) + read(at, float2(0.75, 0.75))) / 4, 1);
}

// Adds the wider levels, from the one half its size.
[shader("compute")][numthreads(8, 8, 1)]
void widen(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= params.size)) return;
    float2 at = (float2(id.xy) + 0.5) / 2 * params.texel;
    float3 wider = (read(at, float2(-0.5, -0.5)) + read(at, float2(0.5, -0.5)) + read(at, float2(-0.5, 0.5)) + read(at, float2(0.5, 0.5))) / 4;
    params.target[id.xy] = float4(lerp(wider, params.target[id.xy].rgb, params.own), 1);
}
