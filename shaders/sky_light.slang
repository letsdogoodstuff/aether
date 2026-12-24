// Prepares the light of the sky: its scale and harmonics, then reflections by roughness.
import common;
import atmosphere;
import brdf;
import sky;

struct Params
{
    Sky sky;
    Texture2D<float4> panorama;
    SamplerState clamped;
    RWStructuredBuffer<float4> state;
    WTexture2DArray<float4> map;
    // Both may be made in parts, one after the other.
    uint first_layer;         // of the reflections
    uint first_row, end_row;  // of those that `integrate` adds up; the first also of the reflections
}
ParameterBlock<Params> params;

// `state`: 0 factor on the panorama, w: average nits above the horizon; 1 to 9 harmonics; 10 the average radiance above
// the horizon under a sun overhead of 1 lux above the air. From kSums on, the sums of an integration that is not complete.
static const uint kSums = 11;

[shader("compute")][numthreads(1, 1, 1)]
void overhead()
{
    const uint2 size = uint2(64, 64);
    float3 sum = 0;
    for (uint y = 0; y < size.y; ++y)
        for (uint x = 0; x < size.x; ++x)
        {
            float up = (y + 0.5) / size.y, phi = 2 * kPi * (x + 0.5) / size.x, r = sqrt(1 - up * up);  // equal solid angles
            float3 d = float3(r * cos(phi), up, r * sin(phi));
            sum += params.panorama.SampleLevel(params.clamped, texel_uv(panorama_uv(d, float3(0, 1, 0)), kPanoramaSize), 0).rgb;
        }
    params.state[10] = float4(sum / (size.x * size.y), 0);
}

// What lights the clouds, and the haze near the ground. Here `panorama` is that of the sky without them.
[shader("compute")][numthreads(1, 1, 1)]
void clear_light()
{
    const uint2 size = uint2(32, 16);
    float3 sum = 0, ground = 0;
    for (uint y = 0; y < size.y; ++y)
        for (uint x = 0; x < size.x; ++x)
        {
            float up = (y + 0.5) / size.y, phi = 2 * kPi * (x + 0.5) / size.x, r = sqrt(1 - up * up);  // equal solid angles
            float3 light = clear_sky(params.sky, params.panorama, params.clamped, sky_factor(params.sky), float3(r * cos(phi), up, r * sin(phi)));
            sum += light;
            ground += light * (2 * up);
        }
    float3 clouds = sum / (size.x * size.y);
    // Long after sunset the arc over the sunken sun outshines all the rest, and the mean painted every cloud in the sky orange. A cloud sees little of
    // what is that low, so it gets at most twice the light that falls on level ground. From -4 degrees up the mean stays below that by itself.
    if (params.sky.sun.y < -0.07) clouds = min(clouds, 2 * ground / (size.x * size.y));
    params.state[kClearSky] = float4(clouds, 0);
    params.state[kSkyOnGround] = float4(ground / (size.x * size.y), 0);
    params.state[0] = float4(sky_factor(params.sky), 1);  // until `integrate` has the rest
}

[shader("compute")][numthreads(1, 1, 1)]
void integrate()
{
    float3 factor = 1;
    if (params.sky.kind == kSkyAtmosphere) factor = sky_factor(params.sky);
    const uint2 size = uint2(64, 32);
    float3 sum[9];
    for (uint k = 0; k < 9; ++k) sum[k] = 0;
    float3 above = 0;
    float weight_above = 0, weight_all = 0;
    if (params.first_row > 0)
    {
        for (uint k = 0; k < 9; ++k) sum[k] = params.state[kSums + k].rgb;
        above = params.state[kSums + 9].rgb;
        weight_above = params.state[kSums].w;
        weight_all = params.state[kSums + 1].w;
    }
    for (uint y = params.first_row; y < params.end_row; ++y)
    {
        // Exact solid angle of the row, so that a constant sky integrates exactly.
        float weight = (cos(kPi * y / size.y) - cos(kPi * (y + 1) / size.y)) * 2 * kPi / size.x;
        for (uint x = 0; x < size.x; ++x)
        {
            float3 d = map_direction((float2(x, y) + 0.5) / float2(size));
            float3 l = sky_radiance(params.sky, params.panorama, params.clamped, factor, d);
            // Basis constant squared, times the cosine lobe's factor (pi, 2 pi / 3, pi / 4) over pi.
            const float c0 = 0.282095 * 0.282095, c1 = 0.488603 * 0.488603 * 2 / 3, c2 = 1.092548 * 1.092548 / 4, c3 = 0.315392 * 0.315392 / 4, c4 = 0.546274 * 0.546274 / 4;
            sum[0] += l * (weight * c0);
            sum[1] += l * (weight * c1 * d.y);
            sum[2] += l * (weight * c1 * d.z);
            sum[3] += l * (weight * c1 * d.x);
            sum[4] += l * (weight * c2 * d.x * d.y);
            sum[5] += l * (weight * c2 * d.y * d.z);
            sum[6] += l * (weight * c3 * (3 * d.z * d.z - 1));
            sum[7] += l * (weight * c2 * d.x * d.z);
            sum[8] += l * (weight * c4 * (d.x * d.x - d.y * d.y));
            weight_all += weight;
            if (y < size.y / 2) { above += l * weight; weight_above += weight; }
        }
    }
    if (params.end_row < size.y)
    {
        for (uint k = 0; k < 9; ++k) params.state[kSums + k] = float4(sum[k], k == 0 ? weight_above : k == 1 ? weight_all : 0);
        params.state[kSums + 9] = float4(above, 0);
        return;
    }
    params.state[0] = float4(factor, max(luminance(above) / weight_above, 1e-20));
    for (uint k = 0; k < 9; ++k) params.state[1 + k] = float4(sum[k] * (4 * kPi / weight_all * params.sky.low.z), 0);
}

[shader("compute")][numthreads(8, 8, 1)]
void reflections(uint3 id : SV_DispatchThreadID)
{
    id.yz += uint2(params.first_row, params.first_layer);
    float3 factor = params.state[0].rgb;
    float3 n = map_direction((id.xy + 0.5) / kMapSize);
    float roughness = id.z / float(kMapLayers - 1);
    float3 light = 0;
    if (id.z == 0) light = sky_radiance(params.sky, params.panorama, params.clamped, factor, n);
    else
    {
        float3 t, b;
        basis(n, t, b);
        float alpha = max(roughness, kMinRoughness);
        alpha *= alpha;
        const uint count = 128;
        float total = 0;
        for (uint i = 0; i < count; ++i)
        {
            float2 u = float2(frac(0.5 + i * 0.7548776662), frac(0.5 + i * 0.5698402910));
            float3 h = sample_visible_normal(float3(0, 0, 1), alpha, u), l = reflect(float3(0, 0, -1), h);
            if (l.z <= 0) continue;
            light += sky_radiance(params.sky, params.panorama, params.clamped, factor, t * l.x + b * l.y + n * l.z) * l.z;
            total += l.z;
        }
        light /= max(total, 1e-6);
    }
    params.map.Store(id, float4(min(light / params.state[0].w, 65000), 1));  // relative to the average, so that half floats hold it
}
