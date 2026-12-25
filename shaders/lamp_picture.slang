// The picture that a point or spot lamp throws, for the lamps of the raster passes and of the rays alike.
module lamp_picture;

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
