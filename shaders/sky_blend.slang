// While the sun moves, the tables of the sky are made in parts over several pictures. This takes those that every pass reads
// a step further, from one finished set to the next. All sets hold the same light for the same sun: see sky_light.slang.
import common;
import sky;

struct Params
{
    Texture2D<float4> from_panorama;
    Texture2DArray<float4> from_map;
    StructuredBuffer<float4> from_state;
    Texture2D<float4> to_panorama;
    Texture2DArray<float4> to_map;
    StructuredBuffer<float4> to_state;
    WTexture2D<float4> panorama;
    WTexture2DArray<float4> map;
    RWStructuredBuffer<float4> state;
    float share;  // of the second set. At 1 it is copied to the bit
}
ParameterBlock<Params> params;

// Each set has a scale of its own; the result has that of the second.
float3 rescaled(float3 a, float3 b) { return float3(b.x > 0 ? a.x / b.x : 0, b.y > 0 ? a.y / b.y : 0, b.z > 0 ? a.z / b.z : 0); }
float4 mixed(float3 from, float4 to)
{
    if (params.share >= 1) return to;
    float3 v = clamp(lerp(from, to.rgb, params.share), 0, 65000);
    // The nearest half float, since a store may just cut the rest off, and the sky would be a little darker on the way.
    float3 step = asfloat(max(asuint(v) & 0x7F800000, 0x38800000)) / 1024;
    return float4(floor(v / step + 0.5) * step, to.a);
}

// For the picture of the whole sky with its clouds too, which is stored on the same scale.
[shader("compute")][numthreads(8, 8, 1)]
void blend_panorama(uint3 id : SV_DispatchThreadID)
{
    int3 at = int3(id.xy, 0);
    float3 scale = rescaled(params.from_state[0].rgb, params.to_state[0].rgb);
    params.panorama.Store(id.xy, mixed(params.from_panorama.Load(at).rgb * scale, params.to_panorama.Load(at)));
}

[shader("compute")][numthreads(8, 8, 1)]
void blend_map(uint3 id : SV_DispatchThreadID)
{
    int4 at = int4(id, 0);
    params.map.Store(id, mixed(params.from_map.Load(at).rgb * (params.from_state[0].w / params.to_state[0].w), params.to_map.Load(at)));
}

[shader("compute")][numthreads(1, 1, 1)]
void blend_state()
{
    params.state[0] = params.to_state[0];
    for (uint i = 1; i < 10; ++i) params.state[i] = params.share >= 1 ? params.to_state[i] : lerp(params.from_state[i], params.to_state[i], params.share);
    for (uint k = kClearSky; k <= kSkyOnGround; ++k) params.state[k] = params.share >= 1 ? params.to_state[k] : lerp(params.from_state[k], params.to_state[k], params.share);
}
