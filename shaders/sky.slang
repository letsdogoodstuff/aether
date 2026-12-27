// The sky as every pass sees it: background, reflections and ambient light all come from the same function.
module sky;
import common;
import atmosphere;

public static const uint kSkyNone = 0, kSkyUniform = 1, kSkyAtmosphere = 2;
public static const uint kMapLayers = 8;               // roughness 0, 1/7 ... 1
public static const float2 kMapSize = float2(128, 64);  // longitude, latitude
// Where `state` holds the light of the sky without its clouds that level ground gets, over pi: for the clouds, and for the haze near the ground.
public static const uint kSkyOnGround = 24;

public struct Sky
{
    public float4 sun;    // direction towards it. w: cosine of its angular radius
    public float4 disk;   // nits. w: sine of the elevation below which it is hidden
    public float4 light;  // atmosphere: what the sun delivers above the air, in lux
    public float4 scale;  // nits of a uniform sky; factor on an atmosphere
    public uint kind;
    public float stored;  // factor on the radiance in the panorama, which is for 1 lux above the air
    public float haze;    // see atmosphere.slang
    public float cover;   // the level of an atmosphere's clouds, see cloud_layer.slang: 0 none
    public float4 low;    // the haze that an atmosphere has near the ground, see air.slang. x: extinction per km at height 0, y: height over which it falls to 1/e
                          // z: how much of the light of the visible sky falls on what scatters it, see SkyLight.diffuse; mirrors and gloss show all of it. w: not 0 if it is a host's picture, see RenderSky.picture

    // Whether something lies before the clear sky: then all but the background read a picture of the whole, see sky_radiance.
    public bool composed() { return cover > 0 || low.x > 0; }
}

// The factor on what the panorama of an atmosphere holds.
public float3 sky_factor(Sky sky) { return sky.light.rgb * sky.scale.rgb / sky.stored; }

public float3 clear_sky(Sky sky, Texture2D<float4> panorama, SamplerState clamped, float3 factor, float3 direction)
{
    if (sky.kind == kSkyNone) return 0;
    if (sky.kind == kSkyUniform) return sky.scale.rgb;
    return panorama.SampleLevel(clamped, texel_uv(panorama_uv(direction, sky.sun.xyz), kPanoramaSize), 0).rgb * factor;
}

// With its clouds and the haze near the ground. If there are any, `panorama` is the picture of the whole sky that cloud_sky.slang makes, laid out as the map.
public float3 sky_radiance(Sky sky, Texture2D<float4> panorama, SamplerState clamped, float3 factor, float3 direction)
{
    if (sky.composed()) return panorama.SampleLevel(clamped, map_uv(direction), 0).rgb * factor;
    return clear_sky(sky, panorama, clamped, factor, direction);
}

public float2 map_uv(float3 d) { return float2(atan2(d.x, -d.z) / (2 * kPi) + 0.5, acos(clamp(d.y, -1, 1)) / kPi); }
public float3 map_direction(float2 uv)
{
    float phi = (uv.x - 0.5) * 2 * kPi, theta = uv.y * kPi;
    return float3(sin(theta) * sin(phi), cos(theta), -sin(theta) * cos(phi));
}

// Irradiance over pi around a normal, from second-order harmonics (Ramamoorthi and Hanrahan 2001).
// `sh` starts at element 1; element 0 holds the factor for the panorama. Sky::low.z is in it.
public float3 sky_irradiance(StructuredBuffer<float4> sh, float3 n)
{
    float3 e = sh[1].rgb + sh[2].rgb * n.y + sh[3].rgb * n.z + sh[4].rgb * n.x
        + sh[5].rgb * (n.x * n.y) + sh[6].rgb * (n.y * n.z) + sh[7].rgb * (3 * n.z * n.z - 1) + sh[8].rgb * (n.x * n.z) + sh[9].rgb * (n.x * n.x - n.y * n.y);
    return max(e, 0);
}

// What a surface of this roughness reflects of it around the direction r.
public float3 reflected_sky(Sky sky, Texture2D<float4> panorama, Texture2DArray<float4> map, SamplerState clamped, StructuredBuffer<float4> state, float3 r, float roughness)
{
    float level = roughness * (kMapLayers - 1), below = min(floor(level), kMapLayers - 2);
    float2 uv = map_uv(r);
    float3 rough = map.SampleLevel(clamped, float3(uv, below + 1), 0).rgb * state[0].w;
    float3 smooth = below == 0 ? sky_radiance(sky, panorama, clamped, state[0].rgb, r) : map.SampleLevel(clamped, float3(uv, below), 0).rgb * state[0].w;
    return lerp(smooth, rough, level - below);
}
