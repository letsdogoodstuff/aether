// How much of the sky nearby geometry leaves open, from the depth buffer (ground-truth ambient occlusion, Jimenez et
// al. 2016). One direction per pixel and frame; the second pass averages 4 by 4 neighbours, which hold 16 directions.
import common;

struct Params
{
    Frame frame;
    float radius;     // metres
    uint enabled;
    uint2 pad;
    Texture2D<float> depth;
    Texture2D<uint2> normal;
    Texture2D<float> raw;
    WTexture2D<float> target;
}
ParameterBlock<Params> params;

float3 position_at(int2 pixel)
{
    pixel = clamp(pixel, 0, int2(params.frame.size) - 1);
    return params.frame.position(params.frame.sample_point(uint2(pixel)), params.frame.distance(params.depth.Load(int3(pixel, 0))));
}

[shader("compute")][numthreads(8, 8, 1)]
void search(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= params.frame.size)) return;
    int2 pixel = int2(id.xy);
    float depth = params.depth.Load(int3(pixel, 0));
    if (depth <= 0 || params.enabled == 0)
    {
        params.target.Store(id.xy, 1);
        return;
    }
    float along = params.frame.distance(depth);
    float3 p = params.frame.position(params.frame.sample_point(id.xy), along);
    float3 n = unpack_normal(params.normal.Load(int3(pixel, 0)).x);
    float3 v = normalize(params.frame.orthographic() ? -params.frame.forward.xyz : params.frame.eye.xyz - p);
    p += n * (along * 1e-3);

    float pixels_per_metre = params.frame.size.y * 0.5 / (length(params.frame.up.xyz) * (params.frame.orthographic() ? 1 : along));
    float reach = min(params.radius * pixels_per_metre, params.frame.size.y * 0.25);
    if (reach < 1.5)
    {
        params.target.Store(id.xy, 1);
        return;
    }
    // 16 directions in a 4 by 4 pattern, turned a little every frame.
    uint cell = (id.x & 3) + (id.y & 3) * 4;
    uint order = reversebits(cell * 5 & 15) >> 28;
    float turn = frac((order + 0.5) / 16 + params.frame.index * 0.6180339887);
    float start = frac((cell * 7 & 15) / 16.0 + params.frame.index * 0.7548776662);
    float phi = turn * kPi;
    float2 step = float2(cos(phi), sin(phi));
    float3 right = normalize(params.frame.right.xyz), up = normalize(params.frame.up.xyz);
    float3 across = right * step.x - up * step.y;

    // Work in the plane of the view vector and the screen direction.
    float3 tangent = across - v * dot(across, v);
    float3 axis = normalize(cross(tangent, v));
    float3 flat = n - axis * dot(n, axis);
    float3 t = normalize(tangent);
    float gamma = atan2(dot(flat, t), dot(flat, v));  // of the projected normal, from the view vector

    float2 horizon = float2(cos(gamma - kPi / 2), cos(gamma + kPi / 2));  // towards -t and +t
    const uint steps = 6;
    for (uint i = 0; i < steps; ++i)
    {
        float s = (i + start) / steps;
        float2 offset = step * max(s * s * reach, 1.0 + i);
        for (uint side = 0; side < 2; ++side)
        {
            int2 at = pixel + int2(round(side == 0 ? -offset : offset));
            if (any(at < 0) || any(at >= int2(params.frame.size))) continue;
            float3 d = position_at(at) - p;
            float l = length(d);
            // Pixels do not lie exactly in the plane, so a grazing flat surface would hide itself.
            if (dot(d, n) < 0.03 * l) continue;
            float c = dot(d, v) / max(l, 1e-6);
            // Occluders lose weight towards the radius.
            float low = side == 0 ? cos(gamma - kPi / 2) : cos(gamma + kPi / 2);
            horizon[side] = max(horizon[side], lerp(c, low, saturate(l / params.radius * 2 - 1)));
        }
    }
    float h0 = gamma + max(-acos(clamp(horizon.x, -1, 1)) - gamma, -kPi / 2), h1 = gamma + min(acos(clamp(horizon.y, -1, 1)) - gamma, kPi / 2);
    float cg = cos(gamma), sg = sin(gamma);
    float area = 0.25 * (-cos(2 * h0 - gamma) + cg + 2 * h0 * sg) + 0.25 * (-cos(2 * h1 - gamma) + cg + 2 * h1 * sg);
    // Relative to an open horizon, so that open surfaces give exactly 1.
    params.target.Store(id.xy, saturate(area / max(cg + gamma * sg, 1e-3)));
}

[shader("compute")][numthreads(8, 8, 1)]
void smooth(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= params.frame.size)) return;
    int2 pixel = int2(id.xy), last = int2(params.frame.size) - 1;
    float depth = params.depth.Load(int3(pixel, 0));
    if (depth <= 0 || params.enabled == 0)
    {
        params.target.Store(id.xy, 1);
        return;
    }
    float along = params.frame.distance(depth), sum = 0, weight = 0;
    float3 n = unpack_normal(params.normal.Load(int3(pixel, 0)).x);
    for (int y = -2; y < 2; ++y)
        for (int x = -2; x < 2; ++x)
        {
            int2 q = clamp(pixel + int2(x, y), 0, last);
            float d = params.frame.distance(params.depth.Load(int3(q, 0)));
            float w = saturate(1 - abs(d - along) / (along * 0.03)) * saturate(dot(n, unpack_normal(params.normal.Load(int3(q, 0)).x)) * 4 - 3) + 1e-4;
            sum += params.raw.Load(int3(q, 0)) * w;
            weight += w;
        }
    params.target.Store(id.xy, sum / weight);
}
