// Surfaces that let light through, drawn over each other from the farthest to the nearest, into a layer that resolve.slang lays
// over the opaque picture. How shadows are found is left to glass_rays.slang and glass_maps.slang.
//
// A material's opacity says how much of its own color shows: it scales the diffuse light and the emission. The reflection at the
// surface is there whatever lies behind, so it stays whole, and what is reflected does not come through. The alpha of a texture
// says where the surface is at all, and scales everything.
module glass_pass;
import common;
import geometry;
import brdf;
import lights;
import atmosphere;
import sky;
import air;
import glass_light;

public struct GlassInputs
{
    public Geometry geometry;
    public Sky sky;
    public Air air;
    public StructuredBuffer<float4> state;
    public StructuredBuffer<Light> lights;
    public Texture2D<float4> panorama;
    public Texture2DArray<float4> map;
    public Texture2D<float2> brdf_table;
    public SamplerState clamped;
    public Texture2DArray<float4> air_light;
    public Texture2DArray<float4> around;  // see glass_light.slang
    public uint flags;                     // 1: `around` holds the light, 2: `around` holds the openness
    public uint pad;
}

public struct Layer
{
    public float4 color : SV_Target0;  // times exposure and what it covers. w: what it covers
    public uint4 nearest : SV_Target1;  // packed normal, distance, see pack_mirror, motion as two half floats
}

// How much the surface adds of what it mirrors, and its roughness.
public uint pack_mirror(float3 share, float roughness)
{
    uint4 v = uint4(round(saturate(float4(share, roughness)) * 255));
    return v.x | v.y << 8 | v.z << 16 | v.w << 24;
}
public float4 unpack_mirror(uint v) { return float4(v & 0xFF, v >> 8 & 0xFF, v >> 16 & 0xFF, v >> 24) / 255; }

public Layer draw_glass<V : IVisibility>(GlassInputs p, Varyings i, V visibility)
{
    Frame frame = p.geometry.frame;
    Material m = p.geometry.material(i);
    float opacity = m.base_color.a, there = p.geometry.alpha(i, m);
    if (opacity * there >= kCovers || opacity * there <= 0) discard;
    Look l = look(p.geometry, i, m);

    uint2 pixel = uint2(i.position.xy);
    float2 at = frame.sample_point(pixel);
    float3 way = frame.view_direction(at);
    float reach = length(way), along = dot(i.world - frame.eye.xyz, frame.forward.xyz);
    Surface s = make_surface(i.world, l.normal, -way / reach, l.base, l.rough_metal.y, l.rough_metal.x, p.brdf_table, p.clamped);
    s.turns = l.turns;
    // Something that fades away does so with its reflection in the end. Metal lets light through only where there is none.
    float mirrors = lerp(saturate(opacity * 10), opacity, l.rough_metal.y);
    s.diffuse *= opacity;
    s.compensation *= mirrors;
    s.reflectance *= mirrors;

    float3 light = 0;
    for (uint k = 0; k < frame.light_count; ++k)
    {
        float visible;
        light += reflect_light(p.lights[k], k, s, visibility, pixel, frame.index, frame.exposure, false, visible);
    }
    float3 r = reflect(-s.view, s.normal);
    float2 uv = at / float2(frame.size);
    if ((p.flags & 1) != 0)
    {
        Around around = light_around(p.around, p.clamped, uv, along);
        light += (s.diffuse * around.onto(s.normal) + s.reflectance * around.from(r)) * l.open;
    }
    else if (p.sky.kind != kSkyNone)
    {
        float open = l.open;
        if ((p.flags & 2) != 0) open *= grid_value(p.around, p.clamped, uv, slice_at(along), kOpen).x;
        light += (s.diffuse * sky_irradiance(p.state, s.normal) + s.reflectance * reflected_sky(p.sky, p.panorama, p.map, p.clamped, p.state, r, s.roughness)) * open;
    }
    light = (light + l.emissive * opacity) * frame.exposure;
    float covers = opacity + (1 - opacity) * luminance(s.reflectance);
    if (p.air.any() && covers > 0) light = through_air(p.air, p.air_light, p.clamped, light / covers, uv, way.y / reach, along * reach / 1000) * covers;

    Layer o;
    o.color = float4(min(light, 65000), covers) * there;
    float2 motion = i.motion(frame.size);
    o.nearest = uint4(pack_normal(s.normal), asuint(along), pack_mirror(s.reflectance * there * l.open, s.roughness), f32tof16(motion.x) | f32tof16(motion.y) << 16);
    return o;
}
