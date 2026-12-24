// The tiling noises that clouds are made of: see cloud_layer.slang. Made once.
import common;

struct Params
{
    WTexture3D<float> volume;
    WTexture2D<float2> map;
    uint size;
}
ParameterBlock<Params> params;

float3 random(int3 cell, int3 period, uint seed)
{
    uint3 c = uint3((cell % period + period) % period);
    uint h = hash(c.x + hash(c.y + hash(c.z + hash(seed))));
    return float3(h & 1023, h >> 10 & 1023, h >> 20 & 1023) / 1023.0;
}
// 1 at points strewn about, falling to 0 away from them.
float cells(float3 p, int3 period, uint seed)
{
    float3 q = p * period, i = floor(q), f = q - i;
    float nearest = 4;
    for (int z = -1; z <= 1; ++z)
        for (int y = -1; y <= 1; ++y)
            for (int x = -1; x <= 1; ++x)
            {
                int3 o = int3(x, y, z);
                float3 to = float3(o) + random(int3(i) + o, period, seed) - f;
                nearest = min(nearest, dot(to, to));
            }
    return saturate(1 - sqrt(nearest));
}
float gradients(float3 p, int3 period, uint seed)  // about -1 to 1
{
    float3 q = p * period, i = floor(q), f = q - i, w = f * f * f * (f * (f * 6 - 15) + 10);
    float sum = 0;
    for (int n = 0; n < 8; ++n)
    {
        int3 o = int3(n & 1, n >> 1 & 1, n >> 2 & 1);
        float3 g = random(int3(i) + o, period, seed) * 2 - 1, k = lerp(1 - w, w, float3(o));
        sum += dot(g, f - float3(o)) * k.x * k.y * k.z;
    }
    return sum;
}
float cell_octaves(float3 p, int3 period, uint seed)
{
    return 0.625 * cells(p, period, seed) + 0.25 * cells(p, period * 2, seed + 1) + 0.125 * cells(p, period * 4, seed + 2);
}

[shader("compute")][numthreads(4, 4, 4)]
void base_noise(uint3 id : SV_DispatchThreadID)
{
    const int3 flat = int3(4, 1, 4);  // the volume is a quarter as high as it is wide
    float3 p = (float3(id) + 0.5) / float3(params.size, params.size / 4, params.size);
    float smooth = saturate(0.5 + 0.75 * (gradients(p, flat * 3, 11) + 0.5 * gradients(p, flat * 6, 12) + 0.25 * gradients(p, flat * 12, 13)));
    // Smooth noise swollen by round cells (Schneider's Perlin-Worley noise), then eaten into by smaller ones.
    float round = cell_octaves(p, flat * 4, 21), both = round + smooth * (1 - round), bite = (1 - cell_octaves(p, flat * 8, 31)) * 0.4;
    params.volume.Store(id, saturate((saturate((both - bite) / (1 - bite)) - 0.45) / 0.5));  // hardly any of it lies outside
}
[shader("compute")][numthreads(4, 4, 4)]
void detail_noise(uint3 id : SV_DispatchThreadID)
{
    params.volume.Store(id, saturate((cell_octaves((float3(id) + 0.5) / params.size, 4, 41) - 0.25) / 0.5));  // hardly any of it lies outside
}
// How much is covered, and flat or tall ones.
[shader("compute")][numthreads(8, 8, 1)]
void cover_map(uint3 id : SV_DispatchThreadID)
{
    float3 p = float3((float2(id.xy) + 0.5) / params.size, 0.5);
    float large = gradients(p, 5, 51) + 0.6 * gradients(p, 11, 52) + 0.35 * gradients(p, 23, 53);
    float kind = gradients(p, 7, 61) + 0.5 * gradients(p, 15, 62);
    params.map.Store(id.xy, saturate(float2(0.5 + 0.8 * large, 0.55 + 0.9 * kind)));
}
