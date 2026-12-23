// Any buffer of the frame as plain numbers, for captures. Lighting is averaged over the frames.
import common;

struct Params
{
    Frame frame;
    uint kind;  // render::Buffer
    uint pad0, pad1, pad2;
    Texture2D<float> depth;
    Texture2D<uint2> normal;
    Texture2D<float4> albedo;
    Texture2D<float4> surface;
    Texture2D<float4> emissive;
    Texture2D<float2> motion;
    Texture2D<float4> direct;
    Texture2D<float4> indirect;  // w: ambient occlusion, 1 in radiance mode, which has none
    RWTexture2D<float4> target;
}
ParameterBlock<Params> params;

[shader("compute")][numthreads(8, 8, 1)]
void inspect(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= params.frame.size)) return;
    int3 at = int3(id.xy, 0);
    float depth = params.depth.Load(at);
    float to_nits = 1 / params.frame.exposure;
    float4 v = 0;
    switch (params.kind)
    {
    case 2: v = depth > 0 ? params.frame.distance(depth) : 0; break;  // 0 where nothing is
    case 3: v = depth > 0 ? float4(unpack_normal(params.normal.Load(at).x), 0) : 0; break;
    case 4: v = params.albedo.Load(at); break;
    case 5: v = params.surface.Load(at).x; break;
    case 6: v = params.surface.Load(at).y; break;
    case 7: v = params.emissive.Load(at) * to_nits; break;
    case 8: v = float4(params.motion.Load(at), 0, 0); break;
    case 9: v = float4(params.direct.Load(at).rgb * to_nits, 0); break;
    case 10: v = float4(params.indirect.Load(at).rgb * to_nits, 0); break;
    case 11: v = params.direct.Load(at).w; break;
    case 12: v = params.indirect.Load(at).w; break;
    }
    bool average = params.kind >= 9 && params.frame.index > 0;
    params.target[id.xy] = average ? lerp(params.target[id.xy], v, 1.0 / (params.frame.index + 1)) : v;
}
