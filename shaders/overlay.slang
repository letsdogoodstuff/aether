// Text and menus over the finished picture, at its own size: rounded rectangles and glyphs, back to front. Both hold
// display-encoded values, and are blended as they are.
import common;

struct Quad  // ui::Quad
{
    float4 rect;  // x, y, width, height in pixels
    float4 clip;  // left, top, right, bottom
    float2 atlas;
    uint color, edge;
    float radius, border;
    uint glyph, unused;
}

struct Params
{
    StructuredBuffer<Quad> quads;
    Texture2D<float> atlas;
    Texture2D<float4> image;  // of the quads that show one
    float2 size;  // of the picture
    uint first;   // the quad that instance 0 draws
    uint unused;
}
ParameterBlock<Params> params;

struct Corner
{
    float4 position : SV_Position;
    nointerpolation uint number : NUMBER;
}

[shader("vertex")]
Corner place(uint vertex : SV_VertexID, uint instance : SV_InstanceID)
{
    static const float2 corners[6] = { float2(0, 0), float2(1, 0), float2(0, 1), float2(0, 1), float2(1, 0), float2(1, 1) };
    const uint number = params.first + instance;
    const Quad q = params.quads[number];
    const float2 at = (q.rect.xy + corners[vertex] * q.rect.zw) / params.size;
    Corner out;
    out.position = float4(at.x * 2 - 1, 1 - at.y * 2, 0, 1);
    out.number = number;
    return out;
}

float4 opened(uint c) { return float4(c & 255, (c >> 8) & 255, (c >> 16) & 255, c >> 24) / 255.0; }
float4 premultiplied(float4 c) { return float4(c.rgb * c.a, c.a); }

[shader("fragment")]
float4 shade(Corner in) : SV_Target
{
    const Quad q = params.quads[in.number];
    const float2 p = in.position.xy;
    if (any(p < q.clip.xy) || any(p >= q.clip.zw)) discard;
    const float4 color = premultiplied(opened(q.color));
    if (q.glyph == 2)
    {
        // Between the four texels around the point.
        uint wide, high;
        params.image.GetDimensions(wide, high);
        const float2 at = q.atlas + (p - q.rect.xy) * float2(q.border, q.radius) - 0.5;
        const int2 last = int2(wide, high) - 1;
        const int2 base = int2(floor(at));
        const float2 t = at - float2(base);
        float4 sum = 0;
        for (int i = 0; i < 4; ++i)
        {
            const int2 step = int2(i & 1, i >> 1);
            const float2 share = lerp(1 - t, t, float2(step));
            sum += premultiplied(params.image.Load(int3(clamp(base + step, int2(0, 0), last), 0))) * (share.x * share.y);
        }
        return sum * color.a;
    }
    if (q.glyph != 0)
    {
        const float covered = params.atlas.Load(int3(int2(q.atlas) + int2(p - q.rect.xy), 0));
        return color * covered;
    }
    const float2 reach = q.rect.zw * 0.5;  // from its middle
    const float radius = min(q.radius, min(reach.x, reach.y));
    const float2 d = abs(p - (q.rect.xy + reach)) - (reach - radius);
    const float outside = length(max(d, 0)) + min(max(d.x, d.y), 0) - radius;  // pixels from the edge
    float4 out = color;
    if (q.border > 0) out = lerp(premultiplied(opened(q.edge)), color, saturate(0.5 - (outside + q.border)));
    return out * saturate(0.5 - outside);
}
