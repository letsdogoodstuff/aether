// The picture that a point or spot lamp throws, for the lamps of the raster passes and of the rays alike.
module lamp_picture;

// Non-rectangular lights without an image have two spare axes. Both sets of
// light records carry the painted host's response in this private layout.
// An ordinary lamp has zero extent here, and a projector has unit axes.
public bool painted_lamp(uint type, uint patterned, float3 axis)
{
    return type < 3 && patterned == 0 && axis.x == -2;
}

// Ratio to inverse square. Using a ratio also preserves the correct PDF for
// a finite source in rt_sample_light and its reverse path in rt_hit_light.
public float painted_window(float d2, float range, float radius, float decay)
{
    float ratio = d2 / max(range * range, 1e-10);
    float edge = saturate(1 - ratio * ratio);
    float far2 = max(d2, max(radius * radius, 1e-6));
    return edge * edge * pow(far2, 1.0 - 0.5 * decay);
}

public float painted_cone(float cosine, float outer, float power)
{
    float rim = saturate((1 - cosine) / max(1 - outer, 1e-6));
    return 1 - pow(max(rim, 1e-4), power);
}

// What the picture of a lamp lets through along `from`, from the lamp to what it lights. A spot's picture fills the square
// round its cone; that of a point lamp lies round it as a map of the world, its middle towards `forward`, its top up.
public float3 lamp_picture(Texture2D<float4> picture, SamplerState how, bool spot, float3 from, float3 right, float3 up, float3 forward, float cos_outer, float radius)
{
    float distance = length(from);
    float3 q = from / max(distance, 1e-20);
    float3 local = float3(dot(q, right), dot(q, up), dot(q, forward));
    uint width, height;
    picture.GetDimensions(width, height);
    float2 uv;
    float texel;  // radians, at the middle
    if (spot)
    {
        if (local.z <= 0) return 0;
        float tangent = sqrt(max(1 - cos_outer * cos_outer, 1e-8)) / max(cos_outer, 1e-4);
        uv = float2(local.x, -local.y) / (local.z * tangent) * 0.5 + 0.5;
        texel = 2 * tangent / width;
    }
    else
    {
        uv = float2(atan2(local.x, local.z) / (2 * 3.14159265) + 0.5, acos(clamp(local.y, -1, 1)) / 3.14159265);
        texel = 3.14159265 / height;
    }
    // A source that is wide, seen from there, blurs what it throws.
    float level = log2(max(2 * radius / max(distance, 1e-6) / texel, 1));
    float2 edge = min(0.5 * exp2(ceil(level)) / float2(width, height), 0.5);
    uv.y = clamp(uv.y, edge.y, 1 - edge.y);
    if (spot) uv.x = clamp(uv.x, edge.x, 1 - edge.x);
    return picture.SampleLevel(how, uv, level).rgb;
}

// The share of the sun that reaches p past drifting clouds. map: see cloud_map.h. to_sun: the way to the sun. at: where the map
// lies (xy, in widths of it), one over its width in metres, and the strength. cover: the share of the ground in shade.
public float sun_shade(Texture2D<float4> map, SamplerState how, float3 p, float3 to_sun, float4 at, float cover)
{
    // On the ground at height 0, where the way to the sun meets it. Heights shift it as under a sun no lower than 44 degrees,
    // or walls would be striped by a low one, and the shade would race as it moves.
    float2 ground = p.xz - to_sun.xz * (p.y / max(to_sun.y, 0.7));
    float here = map.SampleLevel(how, ground * at.z - at.xy, 0).r, soft = min(0.12, min(cover, 1 - cover));
    float shade = saturate((here - (1 - cover - soft)) / max(2 * soft, 1e-4));
    return 1 - at.w * shade * shade * (3 - 2 * shade);
}
