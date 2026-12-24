// The direct lighting pass, independent of how shadows are found.
module direct_pass;
import common;
import brdf;
import lights;

public struct DirectInputs
{
    public Frame frame;
    public StructuredBuffer<Light> lights;
    public Texture2D<float> depth;
    public Texture2D<uint2> normal;
    public Texture2D<float4> albedo;
    public Texture2D<float4> surface;
    public Texture2D<float2> brdf_table;
    public SamplerState clamped;
    public WTexture2D<float4> target;  // direct light * exposure; w: visibility of the first directional light
}

public Surface load_surface(DirectInputs p, uint2 pixel, float depth)
{
    float2 at = p.frame.sample_point(pixel);
    float along = p.frame.distance(depth);
    float3 position = p.frame.position(at, along);
    float4 rm = p.surface.Load(int3(pixel, 0));
    Surface s = make_surface(position, unpack_normal(p.normal.Load(int3(pixel, 0)).x), normalize(-p.frame.view_direction(at)),
                        p.albedo.Load(int3(pixel, 0)).rgb, rm.y, rm.x, p.brdf_table, p.clamped);
    s.turns = unpack_turns(rm.w);
    return s;
}

public void light_pixel<V : IVisibility>(DirectInputs p, V visibility, uint2 pixel)
{
    float depth = p.depth.Load(int3(pixel, 0));
    if (depth <= 0)
    {
        p.target.Store(pixel, float4(0, 0, 0, 1));
        return;
    }
    Surface s = load_surface(p, pixel, depth);
    float3 sum = 0;
    float sun = -1;
    for (uint i = 0; i < p.frame.light_count; ++i)
    {
        Light light = p.lights[i];
        float visible;
        bool first_sun = light.type == kDirectional && sun < 0;  // its visibility is kept, so it is asked every time
        sum += reflect_light(light, i, s, visibility, pixel, p.frame.index, p.frame.exposure, first_sun, visible);
        if (first_sun) sun = visible;
    }
    p.target.Store(pixel, float4(min(sum * p.frame.exposure, 65000), sun < 0 ? 1 : sun));
}
