// How bright the surroundings of each pixel are, so that the display can bring a dark room and its sunny window closer
// together and leave the contrast within each alone. A guided filter: within a window of cells, the surroundings are a
// straight line of the pixel's own brightness, flat where that varies little and following it where areas meet. That
// keeps the borders sharp, where a plain blur would draw halos. All in stops from middle grey.
// With `share` above 0 so much of them is a plain blur after all (`soften`), so that small shadows in the sun stay as deep as they are.
import common;

struct Params
{
    uint2 size;  // of the target, in cells
    uint2 from;  // of the picture that is measured, in its pixels
    uint cell;   // its side in those
    int radius;  // of the window, in cells
    uint down;   // blur along y, else along x
    uint fit;    // blur: then turn mean and mean square into the line
    float share;  // blur: of `wide` in the result
    float spread; // soften: the standard deviation, in cells
    Texture2D<float4> source;
    Texture2D<float4> wide;
    WTexture2D<float4> target;
    SamplerState clamped;
}
ParameterBlock<Params> params;

// The mean and the mean square of a cell. The sampler takes the mean of 2 x 2 pixels at once.
[shader("compute")][numthreads(8, 8, 1)]
void reduce(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= params.size)) return;
    const uint side = (params.cell + 1) / 2;
    float2 sum = 0;
    for (uint i = 0; i < side * side; ++i)
    {
        float2 at = (float2(id.xy) + (float2(i % side, i / side) + 0.5) / side) * params.cell / float2(params.from);
        float s = stops_from_grey(params.source.SampleLevel(params.clamped, at, 0).rgb);
        sum += float2(s, s * s);
    }
    params.target.Store(id.xy, float4(sum / (side * side), 0, 0));
}

[shader("compute")][numthreads(8, 8, 1)]
void blur(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= params.size)) return;
    const float detail = 0.5;  // stops, squared: what varies less than this belongs to an area
    float2 sum = 0;
    float weights = 0;
    for (int i = -params.radius; i <= params.radius; ++i)
    {
        int2 at = clamp(int2(id.xy) + (params.down != 0 ? int2(0, i) : int2(i, 0)), 0, int2(params.size) - 1);
        float weight = params.radius + 1 - abs(i);
        sum += weight * params.source.Load(int3(at, 0)).rg;
        weights += weight;
    }
    sum /= weights;
    if (params.fit != 0)
    {
        float varies = max(sum.y - sum.x * sum.x, 0), slope = varies / (varies + detail);
        sum = float2(slope, sum.x * (1 - slope));
    }
    if (params.share > 0) sum = lerp(sum, float2(0, params.wide.Load(int3(id.xy, 0)).r), params.share);
    params.target.Store(id.xy, float4(sum, 0, 0));
}

// The mean of the cells around, by a Gaussian, whatever borders there are.
[shader("compute")][numthreads(8, 8, 1)]
void soften(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= params.size)) return;
    float sum = 0, weights = 0;
    for (int i = -params.radius; i <= params.radius; ++i)
    {
        int2 at = clamp(int2(id.xy) + (params.down != 0 ? int2(0, i) : int2(i, 0)), 0, int2(params.size) - 1);
        float weight = exp(-0.5 * i * i / (params.spread * params.spread));
        sum += weight * params.source.Load(int3(at, 0)).r;
        weights += weight;
    }
    params.target.Store(id.xy, float4(sum / weights, 0, 0, 0));
}
