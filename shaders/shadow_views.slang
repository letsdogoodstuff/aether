// A view from a light into the scene. Matches gpu::ShadowView. Depth is reversed: 1 is nearest to the light.
module shadow_views;

public struct ShadowView
{
    public float4 x, y, z, w;  // clip space = dot(row, position)
    public float4 right;       // sun: the map's axes in the world. w: texture coordinates per metre
    public float4 up;          // w: depth per metre
    public float texel;        // size of a texel in metres; for local lights at distance 1
    public float near;
    public float far;
    public uint kind;          // 0 sun, 1 one perspective view, 2 the first of six cube faces

    public float4 clip(float3 p)
    {
        float4 v = float4(p, 1);
        return float4(dot(x, v), dot(y, v), dot(z, v), dot(w, v));
    }
}
public float2 clip_to_uv(float2 c) { return float2(c.x * 0.5 + 0.5, 0.5 - c.y * 0.5); }
