// The air between the eye and what it sees: that of the computed sky (aerial perspective), and fog that thins with height.
//
// Seen through a stretch of air, light c becomes c * T + S * (1 - T). T is what passes: the densities fall exponentially with
// height, so it has a closed form, and each pixel gets it exactly. S is the light that the air sends towards the eye, on
// average along the way. It hardly changes over the picture, so aerial.slang computes it for a coarse grid over the view, as
// Hillaire (EGSR 2020, 5.4) does. Storing S rather than S * (1 - T) keeps short distances exact, whatever the grid.
//
// Without fog of its own, a scene under a computed sky has a light haze near the ground, as the default level of Unreal has: it takes the
// place of the ground that nothing shows, below the horizon, and lets far things fade. It sends what the clear sky gives level ground, over pi, the same in
// all directions. Near the eye there is none, or it would glow in rooms; from a little further on it is as dense as if there were.
//
// Lengths are kilometres, as in atmosphere.slang.
module air;
import common;
import atmosphere;
import local_air;

public struct Air
{
    public float4 fog;        // extinction per km at its base, height over which it falls to 1/e, height of the eye above its base, distance at which it starts; less than 0: it is the sky's own haze
    public float4 fog_color;  // what it scatters. w: factor on the density of the sky's air, 0: none is seen
    public float4 sun;        // light of the sun at the ground, in lux on a facing surface. w: haze in the sky's air, see atmosphere.slang
    public LocalAir local;    // haze and mist that fill a part of the scene. What is read through this file is seen through them too

    public bool any() { return fog.x > 0 || fog_color.w > 0 || local.any(); }
    public bool own() { return fog.w < 0; }
}

// Directions across the view; the slices lie at far * ((i + 1) / slices)^2. One more holds what fog alone sends.
public static const uint kAirSide = 32, kAirSlices = 16;
public static const float kAirFar = 32;
// Nearer than this, the sky's air is left out: it would dim by 1 % at most, but in a dark room, where the sun does not reach
// the air, its glow would show. Fog has a setting of its own for that.
public static const float kAirStart = 0.1;
public static const float kBeyond = 300;  // stands for no end

// The density at a height, of what is 1 at 0 and below and falls to 1/e over `falloff`.
public float density(float height, float falloff) { return exp(-max(height, 0) / falloff); }
// Its integral over a way above 0 that starts at `height` and climbs by `slope` per length.
float column_above(float height, float slope, float length, float falloff)
{
    float x = slope * length / falloff, first = density(height, falloff);
    return abs(x) < 1e-3 ? first * length * (1 - x / 2) : (first - density(height + slope * length, falloff)) * falloff / slope;
}
// And over any way.
public float column(float height, float slope, float length, float falloff)
{
    if (height >= 0 && height + slope * length >= 0) return column_above(height, slope, length, falloff);
    if (height <= 0 && height + slope * length <= 0) return length;
    float crossing = -height / slope;
    return height > 0 ? column_above(height, slope, crossing, falloff) + length - crossing
                      : crossing + column_above(0, slope, length - crossing, falloff);
}
// Of a way from the eye. The sky is seen from kEyeHeight wherever the camera is, and so is its air.
public float3 air_depth(Air air, float slope, float distance) { return air_depth(air.fog_color.w, air.sun.w, slope, distance); }
public float3 air_depth(float share, float haze, float slope, float distance)
{
    float length = max(distance - kAirStart, 0);
    float height = kEyeHeight + slope * kAirStart;
    return share * (kRayleigh * column(height, slope, length, 8) + haze * kHaze * column(height, slope, length, 1.2));
}
public float fog_depth(Air air, float slope, float distance)
{
    if (air.fog.x <= 0) return 0;
    if (air.own()) return air.fog.x * column(air.fog.z, slope, distance, air.fog.y) * smoothstep(-air.fog.w, -5 * air.fog.w, distance);
    return air.fog.x * column(air.fog.z + slope * air.fog.w, slope, max(distance - air.fog.w, 0), air.fog.y);
}

// What is seen of `color` at this distance along a unit direction, which lies at `uv` of the view.
public float3 through_air(Air air, Texture2DArray<float4> light, SamplerState clamped, float3 color, float2 uv, float slope, float distance)
{
    if (air.local.any())
    {
        float4 before = air.local.before(clamped, uv, distance * 1000);
        color = color * before.w + before.rgb;
    }
    float3 depth = air_depth(air, slope, distance) + fog_depth(air, slope, distance);
    // Not left to the sum below: the light of the air can be a million times that of a dark room, and so is its rounding.
    if (all(depth <= 0)) return color;
    float3 passes = exp(-depth);
    float at = clamp(sqrt(distance / kAirFar) * kAirSlices - 1, 0, kAirSlices - 1), below = min(floor(at), kAirSlices - 2);
    float2 p = texel_uv(uv, float2(kAirSide));
    float3 sent = lerp(light.SampleLevel(clamped, float3(p, below), 0).rgb, light.SampleLevel(clamped, float3(p, below + 1), 0).rgb, at - below);
    return color * passes + sent * (1 - passes);
}
// The sky holds its own air already; only fog lies in front of it.
public float3 sky_through_fog(Air air, Texture2DArray<float4> light, SamplerState clamped, float3 color, float2 uv, float slope)
{
    if (air.local.any())
    {
        float4 before = air.local.before(clamped, uv, air.local.far);
        color = color * before.w + before.rgb;
    }
    if (air.fog.x <= 0) return color;
    float ground = to_ground(kGround + kEyeHeight, slope);
    float passes = exp(-fog_depth(air, slope, ground >= 0 && !air.own() ? ground : kBeyond));
    // Behind thin fog all the air is in `color`. Where fog is thick, what is seen is fog and air mixed, as in front of a distant
    // mountain, and the two have to meet without an edge.
    float2 p = texel_uv(uv, float2(kAirSide));
    // The sky's own haze is shallow and lies before all the rest, so it is only itself, as in cloud_sky.slang: mirrors show the sky that is seen.
    float3 fog = light.SampleLevel(clamped, float3(p, kAirSlices), 0).rgb, mixed = air.own() ? fog : light.SampleLevel(clamped, float3(p, kAirSlices - 1), 0).rgb;
    return color * passes + lerp(mixed, fog, passes) * (1 - passes);
}
