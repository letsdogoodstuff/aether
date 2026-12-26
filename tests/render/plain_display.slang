// The way to the screen as it was before bloom, local exposure and vignette, and with only one of them: what lens_test.cpp holds
// the pictures of shaders/display.slang against when an effect is off. Whoever changes the tone curve there changes it here.
import common;

struct Params  // as in display.slang
{
    uint2 size;
    float to_nits, gain;
    uint curve;
    float bloom, local, middle;
    float2 spread_texel, cells_per_pixel;
    float vignette;
    uint covered, backdrops, pad;
    Texture2D<float4> source;
    Texture2D<float4> albedo;
    Texture2D<float> depth;
    Texture2D<float4> emissive;
    WTexture2D<float4> target;
    Texture2D<float4> spread;
    Texture2D<float4> surroundings;
    SamplerState clamped;
    uint2 drawn;
    Texture2D<float4> unlit;
}
ParameterBlock<Params> params;

float3 filmic(float3 c)
{
    const float3x3 to_ap1 = float3x3(0.613097, 0.339523, 0.047379, 0.070194, 0.916354, 0.013452, 0.020616, 0.109570, 0.869815);
    const float3 brightness = float3(0.272229, 0.674082, 0.053690);
    c = mul(to_ap1, min(c, 1e6));
    // 1. Bright, strong colours move towards wider primaries: by their saturation, times a response curve of their brightness.
    const float3x3 wider = float3x3(1.4442, -0.3758, -0.0684, -0.0900, 1.1009, -0.0109, -0.0252, -0.0946, 1.1198);
    const float half_way = 0.0145;  // the cube of the brightness at which the curve is at a half, 0.24
    float high = max(c.r, max(c.g, c.b)), low = min(c.r, min(c.g, c.b)), y = max(dot(c, brightness), 0), cube = y * y * y;
    c = lerp(c, mul(wider, c), (high - low) / max(high, 1e-9) * (cube / (cube + half_way)));
    // 2. Blue light would turn violet where it gets bright: 0.6 of the Academy's cure. It is a way to work, so `back` undoes it after the curve.
    const float3x3 less_blue = float3x3(0.963184, 0, 0.036816, 0, 0.898476, 0.101524, 0, 0, 1);
    c = max(mul(less_blue, c), 0);
    // 3. Strong reds get a little darker, by a smooth bump over 135 degrees of hue around red in the Academy's widest primaries.
    const float3x3 to_ap0 = float3x3(0.695452, 0.140679, 0.163869, 0.044795, 0.859671, 0.095534, -0.005526, 0.004025, 1.001501);
    float3 v = mul(to_ap0, c);
    float most = max(v.r, max(v.g, v.b)), saturation = max(most - max(min(v.r, min(v.g, v.b)), 1e-10), 0) / max(most, 0.01);
    float along = 2 * v.r - v.g - v.b, across = v.g - v.b;
    float hue = acos(clamp(along / max(sqrt(along * along + 3 * across * across), 1e-9), -1, 1)) * 1.697653, rest = max(2 - hue, 0);
    float bump = hue < 1 ? 1 + hue * hue * (0.75 * hue - 1.5) : rest * rest * rest / 4;
    c = max(c + float3(1.451439, -0.076554, 0.008316) * (bump * saturation * (0.03 - v.r) * 0.18), 0);
    // 4. A little less colour, the curve for each channel, less colour again, and back to the screen's primaries (all in `back`).
    c = lerp(dot(c, brightness).xxx, c, 0.96) * 2.9;
    const float a = 4.7112, b = 0.0619, d = 4.6229, e = 2.0537;
    const float3x3 back = float3x3(1.665365, -0.596422, -0.068942, -0.106713, 1.228016, -0.121303, -0.004120, -0.086308, 1.090429);
    return mul(back, c * (a * c + b) / (c * (d * c + e) + 1));
}
float3 to_srgb(float3 c) { return select(c <= 0.0031308, c * 12.92, 1.055 * pow(max(c, 1e-6), 1 / 2.4) - 0.055); }

float3 light(uint2 id) { return max(params.source.Load(int3(id, 0)).rgb, 0); }
void show(uint2 id, float3 c)
{
    c = saturate(params.curve == 1 ? filmic(c) : c);
    float2 noise = sample_2d(id, 77, 0);
    params.target.Store(id, float4(to_srgb(c) + (noise.x + noise.y - 1) / 255, 1));
}

[shader("compute")][numthreads(8, 8, 1)]
void plain(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= params.size)) return;
    show(id.xy, light(id.xy) * params.gain);
}

[shader("compute")][numthreads(8, 8, 1)]
void only_bloom(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= params.size)) return;
    float3 spread = params.spread.SampleLevel(params.clamped, (float2(id.xy) + 0.5) / 2 * params.spread_texel, 0).rgb;
    show(id.xy, lerp(min(light(id.xy), 65000), spread, params.bloom) * params.gain);
}

[shader("compute")][numthreads(8, 8, 1)]
void only_local_exposure(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= params.size)) return;
    float3 c = light(id.xy);
    float2 fit = params.surroundings.SampleLevel(params.clamped, (float2(id.xy) + 0.5) * params.cells_per_pixel, 0).rg;
    show(id.xy, c * (params.gain * exp2((params.middle - fit.x * stops_from_grey(c) - fit.y) * params.local)));
}

[shader("compute")][numthreads(8, 8, 1)]
void only_vignette(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= params.size)) return;
    float2 size = params.size, slope = ((float2(id.xy) + 0.5) * 2 / size - 1) * (size / length(size)) * 0.618;
    float cos2 = 1 / (1 + dot(slope, slope));
    show(id.xy, light(id.xy) * (params.gain * lerp(1, cos2 * cos2, params.vignette)));
}
