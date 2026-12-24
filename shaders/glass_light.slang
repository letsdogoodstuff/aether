// The light around surfaces that let light through. They have no place in the image of the opaque scene, which all other light
// is computed for, so it is gathered in a coarse grid over the view (glass_gather.slang), in front of the opaque surfaces.
module glass_light;
import common;

// Its slices are at even steps of the distance's logarithm, over a `range` that holds what lets light through and is in view: from x
// metres, y times twice as far.
public static const uint3 kGlassGrid = uint3(32, 18, 16);  // as in renderer.cpp

// In layers of kGlassGrid.z each: red, green and blue as mean and direction (see below), and of how many rays, x. Then the sum
// of the three means over few of them, y, and over all, z, and for how many frames a new cell has waited for light, w.
// Without global illumination only the first: x: how open the place is to the sky.
public static const uint kRed = 0, kCount = 3, kOpen = 0;

public float slice_at(float distance, float2 range) { return log2(max(distance, 1e-6) / range.x) * (kGlassGrid.z / range.y) - 0.5; }
public float distance_of(float slice, float2 range) { return range.x * exp2((slice + 0.5) * (range.y / kGlassGrid.z)); }

public float4 grid_value(Texture2DArray<float4> grid, SamplerState clamped, float2 uv, float slice, uint kind)
{
    float z = clamp(slice, 0, kGlassGrid.z - 1), below = min(floor(z), kGlassGrid.z - 2);
    float2 p = clamp(uv, 0.5 / float2(kGlassGrid.xy), 1 - 0.5 / float2(kGlassGrid.xy));
    float first = kind * kGlassGrid.z + below;
    return lerp(grid.SampleLevel(clamped, float3(p, first), 0), grid.SampleLevel(clamped, float3(p, first + 1), 0), z - below);
}

// Radiance as x + dot(yzw, direction), for each color. That is all of its first-order harmonics.
public struct Around
{
    public float4 red, green, blue;
    public float3 from(float3 d) { return max(float3(dot(red, float4(1, d)), dot(green, float4(1, d)), dot(blue, float4(1, d))), 0); }
    public float3 onto(float3 n) { return float3(facing(red, n), facing(green, n), facing(blue, n)); }  // irradiance over pi
}
// Irradiance over pi from a mean and a direction. The usual linear way gives a small lamp straight above only 3/4 of its light, and
// takes some away below. This one is right for even light, for a gentle gradient and for a single direction (G. Hazel, 2017,
// https://grahamhazel.com/blog/2017/12/22/converting-sh-radiance-to-irradiance/).
float facing(float4 light, float3 n)
{
    float size = length(light.yzw), one_way = saturate(size / max(3 * light.x, 1e-20));
    float q = saturate(0.5 + 0.5 * dot(light.yzw, n) / max(size, 1e-20)), p = 1 + 2 * one_way, a = (1 - one_way) / (1 + one_way);
    return max(light.x, 0) * (a + (1 - a) * (p + 1) * pow(q, p));
}
public Around light_around(Texture2DArray<float4> grid, SamplerState clamped, float2 uv, float distance, float2 range)
{
    float z = slice_at(distance, range);
    return { grid_value(grid, clamped, uv, z, kRed), grid_value(grid, clamped, uv, z, kRed + 1), grid_value(grid, clamped, uv, z, kRed + 2) };
}
