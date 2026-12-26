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
    uint holes;    // only for the entries with holes. What unlit surfaces cover does not count: 1: it is missing, and `unlit` says where. 2: it is not missing. 3: the alpha of `source` says how much there is
    uint pad1, pad2;
    Texture2D<float4> source;
    SamplerState clamped;
    RWTexture2D<float4> target;
    Texture2D<float4> unlit;  // of the size of `source`
}
ParameterBlock<Params> params;

// Half floats end at 65504, and a broken pixel must not spread.
float3 read(float2 at, float2 offset) { return clamp(params.source.SampleLevel(params.clamped, at + offset * params.texel, 0).rgb, 0, 65000); }
// Whoever reads the result divides it by the alpha, so a hole neither shines nor swallows light.
float4 read_with_holes(float2 at, float2 offset)
{
    float4 c = params.source.SampleLevel(params.clamped, at + offset * params.texel, 0);
    float there = params.holes == 3 ? c.a : 1 - params.unlit.SampleLevel(params.clamped, at + offset * params.texel, 0).a;
    return float4(clamp(c.rgb, 0, 65000) * (params.holes == 2 ? there : 1), there);
}

// One level from the one twice its size, over 4 x 4 of its texels weighted 1 3 3 1: each lies between two for the sampler.
[shader("compute")][numthreads(8, 8, 1)]
void halve(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= params.size)) return;
    float2 at = (float2(id.xy) * 2 + 1) * params.texel;
    params.target[id.xy] = float4((read(at, float2(-0.75, -0.75)) + read(at, float2(0.75, -0.75)) + read(at, float2(-0.75, 0.75)) + read(at, float2(0.75, 0.75))) / 4, 1);
}
[shader("compute")][numthreads(8, 8, 1)]
void halve_with_holes(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= params.size)) return;
    float2 at = (float2(id.xy) * 2 + 1) * params.texel;
    params.target[id.xy] = (read_with_holes(at, float2(-0.75, -0.75)) + read_with_holes(at, float2(0.75, -0.75)) + read_with_holes(at, float2(-0.75, 0.75)) + read_with_holes(at, float2(0.75, 0.75))) / 4;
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
[shader("compute")][numthreads(8, 8, 1)]
void widen_with_holes(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= params.size)) return;
    float2 at = (float2(id.xy) + 0.5) / 2 * params.texel;
    float4 wider = (read_with_holes(at, float2(-0.5, -0.5)) + read_with_holes(at, float2(0.5, -0.5)) + read_with_holes(at, float2(-0.5, 0.5)) + read_with_holes(at, float2(0.5, 0.5))) / 4;
    params.target[id.xy] = lerp(wider, params.target[id.xy], params.own);
}
