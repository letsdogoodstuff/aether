// How bright the surroundings of each pixel are, so that the display can bring a dark room and its sunny window closer
// together and leave the contrast within each alone. A guided filter: within a window of cells, the surroundings are a
// straight line of the pixel's own brightness, flat where that varies little and following it where areas meet. That
// keeps the borders sharp, where a plain blur would draw halos. All in stops from middle grey.
// Cells that surfaces without light cover (unlit.slang) are left out by the entries with holes: `kNone` marks them until the last step.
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
    uint last;    // blur_with_holes: nothing comes after it
    uint pad;
    Texture2D<float4> source;
    Texture2D<float4> wide;
    WTexture2D<float4> target;
    SamplerState clamped;
}
ParameterBlock<Params> params;
static const float kNone = -1000;

// The mean and the mean square of a cell. The sampler takes the mean of 2 x 2 pixels at once.
void reduce_cell(uint3 id, constexpr bool holes)
{
    if (any(id.xy >= params.size)) return;
    const uint side = (params.cell + 1) / 2;
    float2 sum = 0;
    float there = 0;
    for (uint i = 0; i < side * side; ++i)
    {
        float2 at = (float2(id.xy) + (float2(i % side, i / side) + 0.5) / side) * params.cell / float2(params.from);
        float4 c = params.source.SampleLevel(params.clamped, at, 0);
        if (holes)
        {
            // The alpha says how much of the light is there.
            if (c.a < 1.0 / 64) continue;
            float s = stops_from_grey(c.rgb / c.a);
            sum += float2(s, s * s) * c.a;
            there += c.a;
        }
        else
        {
            float s = stops_from_grey(c.rgb);
            sum += float2(s, s * s);
        }
    }
    if (holes) params.target.Store(id.xy, float4(there > 0 ? sum / there : float2(kNone, 0), 0, 0));
    else params.target.Store(id.xy, float4(sum / (side * side), 0, 0));
}
[shader("compute")][numthreads(8, 8, 1)]
void reduce(uint3 id : SV_DispatchThreadID) { reduce_cell(id, false); }
[shader("compute")][numthreads(8, 8, 1)]
void reduce_with_holes(uint3 id : SV_DispatchThreadID) { reduce_cell(id, true); }

void blur_line(uint3 id, constexpr bool holes)
{
    if (any(id.xy >= params.size)) return;
    const float detail = 0.5;  // stops, squared: what varies less than this belongs to an area
    float2 sum = 0;
    float weights = 0;
    for (int i = -params.radius; i <= params.radius; ++i)
    {
        int2 at = clamp(int2(id.xy) + (params.down != 0 ? int2(0, i) : int2(i, 0)), 0, int2(params.size) - 1);
        float weight = params.radius + 1 - abs(i);
        float2 one = params.source.Load(int3(at, 0)).rg;
        if (holes && one.x <= kNone / 2) continue;
        sum += weight * one;
        weights += weight;
    }
    if (holes && weights == 0)
    {
        // Far and wide there is no light but, at most, the pixel's own: its surroundings are itself.
        params.target.Store(id.xy, float4(params.last != 0 ? float2(1, 0) : float2(kNone, 0), 0, 0));
        return;
    }
    sum /= weights;
    if (params.fit != 0)
    {
        float varies = max(sum.y - sum.x * sum.x, 0), slope = varies / (varies + detail);
        sum = float2(slope, sum.x * (1 - slope));
    }
    if (params.share > 0)
    {
        float wide = params.wide.Load(int3(id.xy, 0)).r;
        if (!holes || wide > kNone / 2) sum = lerp(sum, float2(0, wide), params.share);
    }
    params.target.Store(id.xy, float4(sum, 0, 0));
}
[shader("compute")][numthreads(8, 8, 1)]
void blur(uint3 id : SV_DispatchThreadID) { blur_line(id, false); }
[shader("compute")][numthreads(8, 8, 1)]
void blur_with_holes(uint3 id : SV_DispatchThreadID) { blur_line(id, true); }

// The mean of the cells around, by a Gaussian, whatever borders there are.
void soften_line(uint3 id, constexpr bool holes)
{
    if (any(id.xy >= params.size)) return;
    float sum = 0, weights = 0;
    for (int i = -params.radius; i <= params.radius; ++i)
    {
        int2 at = clamp(int2(id.xy) + (params.down != 0 ? int2(0, i) : int2(i, 0)), 0, int2(params.size) - 1);
        float weight = exp(-0.5 * i * i / (params.spread * params.spread)), one = params.source.Load(int3(at, 0)).r;
        if (holes && one <= kNone / 2) continue;
        sum += weight * one;
        weights += weight;
    }
    if (holes) params.target.Store(id.xy, float4(weights > 0 ? sum / weights : kNone, 0, 0, 0));
    else params.target.Store(id.xy, float4(sum / weights, 0, 0, 0));
}
[shader("compute")][numthreads(8, 8, 1)]
void soften(uint3 id : SV_DispatchThreadID) { soften_line(id, false); }
[shader("compute")][numthreads(8, 8, 1)]
void soften_with_holes(uint3 id : SV_DispatchThreadID) { soften_line(id, true); }
