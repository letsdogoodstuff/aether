// Haze and mist that fill a part of the scene (FogVolume): how the grid over the view that holds them is read.
//
// Each column of the grid is a bundle of rays from the eye. Its layers hold what the air on the way sends, times exposure, and in w the
// share that passes, up to distances at even steps of the logarithm (Wronski, SIGGRAPH 2014; Hillaire, SIGGRAPH 2015).
module local_air;
import common;

public static const uint3 kLocalGrid = uint3(160, 90, 40);  // as in local_air.cpp
public static const float kLocalNear = 0.5;                 // metres; the first slice reaches from the eye to one step beyond

public struct LocalAir
{
    public Texture2DArray<float4> seen;
    public float far;  // metres, where the last slice ends. 0: there is none in view
    public uint pad;

    public bool any() { return far > 0; }
    // What lies before a point at this distance along the ray at `uv`.
    public float4 before(SamplerState clamped, float2 uv, float distance)
    {
        float at = clamp(slice_of(distance, far), 0, kLocalGrid.z);
        float2 p = clamp(uv, 0.5 / float2(kLocalGrid.xy), 1 - 0.5 / float2(kLocalGrid.xy));
        float end = max(ceil(at), 1);
        float4 there = seen.SampleLevel(clamped, float3(p, end - 1), 0);
        float4 here = end > 1 ? seen.SampleLevel(clamped, float3(p, end - 2), 0) : float4(0, 0, 0, 1);
        return lerp(here, there, at - (end - 1));
    }
}
// Slice i reaches from edge(i) to edge(i + 1).
public float local_edge(uint i, float far) { return i == 0 ? 0 : kLocalNear * pow(far / kLocalNear, float(i) / kLocalGrid.z); }
public float slice_of(float distance, float far)
{
    float first = local_edge(1, far);
    return distance < first ? distance / first : log2(distance / kLocalNear) / log2(far / kLocalNear) * kLocalGrid.z;
}
