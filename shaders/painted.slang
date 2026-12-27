// Surfaces that a host drew, such as a game engine whose plug-in we are, as gbuffer.slang would have left them.
import common;
import brdf;

struct Params
{
    Frame frame;
    Texture2D<float4> color;   // linear albedo or the background. A second plane below the first may supply separate light.
    Texture2D<float> depth;    // as ours: 1 at the near plane, 0 at the far plane and where nothing is
    Texture2D<float4> normal;  // in the camera's space, y up, z towards it, halved and shifted to 0 to 1; w: roughness, see below
    Texture2D<float2> motion;  // to the previous position, in parts of the picture, y down, jitter included
    float2 jitter_before;      // that of the picture before, in pixels
    float glow;                // nits of a color of 1
    uint pad;
}
ParameterBlock<Params> params;

struct Targets
{
    uint2 normal : SV_Target0;
    float4 albedo : SV_Target1;
    float4 surface : SV_Target2;
    float4 emissive : SV_Target3;
    float2 motion : SV_Target4;
    float depth : SV_Depth;
}

[shader("vertex")]
float4 cover(uint number : SV_VertexID) : SV_Position { return float4(number == 1 ? 3 : -1, number == 2 ? 3 : -1, 0, 1); }

[shader("fragment")]
Targets painted(float4 position : SV_Position)
{
    Frame frame = params.frame;
    int3 at = int3(int2(position.xy), 0);
    float depth = params.depth.Load(at);
    float3 color = max(params.color.Load(at).rgb, 0);
    if (depth <= 0)
    {
        Targets o;
        o.depth = 0;
        o.normal = 0;
        o.albedo = float4(0, 0, 0, 1);
        o.surface = 0;
        o.emissive = float4(min(color * params.glow * frame.exposure, 65000), 0);  // the background, see put_together in resolve.slang
        o.motion = 0;
        return o;
    }
    float4 stored = params.normal.Load(at);
    float3 n = stored.xyz * 2 - 1;
    n = normalize(frame.right.xyz) * n.x + normalize(frame.up.xyz) * n.y - frame.forward.xyz * n.z;
    // Godot halves the roughness and stores that of things that move from the other end.
    float rough = (stored.w > 0.5 ? 1 - stored.w : stored.w) * (255.0 / 127.0);
    Targets o;
    o.depth = depth;
    o.normal = uint2(pack_normal(dot(n, n) > 1e-6 ? normalize(n) : float3(0, 1, 0)), 1);
    // A host can send two stacked planes, of equal size and sampled at the same
    // jitter. Resolve light from signs and bulbs along with the rest of the scene.
    // A single-plane host still supplies its emission as the excess over white.
    uint width, height;
    params.color.GetDimensions(width, height);
    float3 glow = max(color - 1, 0);
    if (height == 2 * frame.size.y)
        glow += max(params.color.Load(at + int3(0, frame.size.y, 0)).rgb, 0);
    o.albedo = float4(min(color, 1), 1);
    o.emissive = float4(min(glow * params.glow * frame.exposure, 65000), 0);
    o.surface = float4(saturate(rough), 0, 1, 0);
    o.motion = params.motion.Load(at) * float2(frame.size) + params.jitter_before - frame.jitter;
    return o;
}
