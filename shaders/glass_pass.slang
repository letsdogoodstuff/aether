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
import water;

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
    public float time;                     // seconds, for waves
    public Texture2D<float> depth;         // of the opaque picture, and its light times exposure
    public Texture2D<float4> direct, indirect, emissive;
    public float2 range;                   // of the slices of `around`
}

public struct Layer
{
    public float4 color : SV_Target0;  // times exposure and what it covers. w: what it covers
    public uint4 nearest : SV_Target1;  // packed normal, distance, see pack_mirror, motion as two half floats
    public uint2 matt : SV_Target2;     // see pack_share, and the packed normal for it
}

// How much the surface adds of what it mirrors, and its roughness.
public uint pack_mirror(float3 share, float roughness)
{
    uint4 v = uint4(round(saturate(float4(share, roughness)) * 255));
    return v.x | v.y << 8 | v.z << 16 | v.w << 24;
}
public float4 unpack_mirror(uint v) { return float4(v & 0xFF, v >> 8 & 0xFF, v >> 16 & 0xFF, v >> 24) / 255; }
// How much of the light from all around it sends back in all directions. Squares, as dark colors need finer steps.
public uint pack_share(float3 share)
{
    uint3 v = uint3(round(sqrt(saturate(share)) * 1023));
    return v.x | v.y << 10 | v.z << 20;
}
public float3 unpack_share(uint v)
{
    float3 root = float3(v & 0x3FF, v >> 10 & 0x3FF, v >> 20 & 0x3FF) / 1023;
    return root * root;
}

// Light of the sun and the lamps that the surface sends to the eye, in nits.
float3 lamps_on<V : IVisibility>(GlassInputs p, Surface s, V visibility, uint2 pixel)
{
    Frame frame = p.geometry.frame;
    float3 light = 0;
    for (uint k = 0; k < frame.light_count; ++k)
    {
        float visible;
        light += reflect_light(p.lights[k], k, s, visibility, pixel, frame.index, frame.exposure, false, visible);
    }
    return light;
}
// And that of all around. `faces`: the normal for what is not mirrored.
float3 all_around_on(GlassInputs p, Surface s, float3 faces, float2 uv, float along, float open)
{
    float3 light = 0, r = reflect(-s.view, s.normal);
    if ((p.flags & 1) != 0)
    {
        Around around = light_around(p.around, p.clamped, uv, along, p.range);
        light += (s.diffuse * around.onto(faces) + s.reflectance * around.from(r)) * open;
    }
    else if (p.sky.kind != kSkyNone)
    {
        if ((p.flags & 2) != 0) open *= grid_value(p.around, p.clamped, uv, slice_at(along, p.range), kOpen).x;
        light += (s.diffuse * sky_irradiance(p.state, faces) + s.reflectance * reflected_sky(p.sky, p.panorama, p.map, p.clamped, p.state, r, s.roughness)) * open;
    }
    return light;
}

// The light of the opaque picture at a pixel, times exposure and without the air in front.
float3 below(GlassInputs p, uint2 pixel)
{
    int3 at = int3(pixel, 0);
    return p.direct.Load(at).rgb + p.indirect.Load(at).rgb + p.emissive.Load(at).rgb;
}

public Layer draw_glass<V : IVisibility>(GlassInputs p, Tinted tinted, V visibility)
{
    Frame frame = p.geometry.frame;
    Varyings i = tinted.at;
    Material m = p.geometry.material(i);
    bool water = m.clear_depth > 0;
    float opacity = m.base_color.a, there = water ? 1 : p.geometry.alpha(i, m, tinted.color.a);
    if (opacity * there >= kCovers || opacity * there <= 0) discard;
    Look l = look(p.geometry, i, m, tinted.color.rgb);

    uint2 pixel = uint2(i.position.xy);
    float2 at = frame.sample_point(pixel);
    float3 way = frame.view_direction(at), view = -normalize(way);
    float reach = length(way), along = dot(i.world - frame.eye.xyz, frame.forward.xyz);
    float2 uv = at / float2(frame.size);
    float3 light;
    float covers;
    Surface s;
    float3 matt, faces;  // what it sends back of the light from all around, and the normal for that
    if (water)
    {
        // Waves are of a level surface. On one that slopes they lie along it, and where it is steeper than 45 degrees there are
        // none: that is a cut through the water, as at the edge of a model of a landscape.
        float rough, level = smoothstep(0.7, 0.9, abs(l.normal.y));
        float2 slope = level * wave_slope(i.world.xz, m.wave_height, p.time, max(length(ddx(i.world)), length(ddy(i.world))), rough);
        rough *= level * level;
        float3 flat = l.normal, n = normalize(flat - (float3(slope.x, 0, slope.y) - flat * dot(float3(slope.x, 0, slope.y), flat)) * (flat.y < 0 ? -1 : 1));
        // Seen at a low angle a wave may mirror what is below the surface. Really that light has met another wave and comes from above.
        float3 r = reflect(-view, n);
        float up = dot(r, flat);
        if (up < 0.01) n = normalize(view + normalize(r + flat * (0.01 + abs(up) - up)));
        s = make_surface(i.world, n, view, l.base, 0, sqrt(sqrt(1e-5 + rough)), p.brdf_table, p.clamped, kWaterF0);
        // Glints of the sun on waves of a few pixels would come and go: see `turns` in geometry.slang.
        float3 nx = ddx(n), ny = ddy(n);
        s.turns = (dot(nx, nx) + dot(ny, ny)) * p.geometry.footprint * p.geometry.footprint / kPi;
        // What lies below, seen through the water in between; waves shift it. From below the surface there is air behind it.
        float3 clear = 1, shown = below(p, pixel);
        float foam = 0, deep = 0;
        if (flat.y > -0.01)
        {
            float depth = p.depth.Load(int3(pixel, 0));
            deep = depth > 0 ? (frame.distance(depth) - along) * reach : 1e6;
            foam = level * foam_on(i.world.xz, max(deep, 0) * abs(dot(view, flat)), m.wave_height, m.foam, p.time, max(length(ddx(i.world)), length(ddy(i.world))));
            s.compensation *= 1 - foam;
            s.reflectance *= 1 - foam;
            float2 moved = at + slope * min(deep, 0.25 * m.clear_depth) * 0.3 * float(frame.size.y) / max(2 * length(frame.up.xyz) * (frame.orthographic() ? 1 : along), 1e-3);
            uint2 other = uint2(clamp(moved, 0, float2(frame.size) - 1));
            float there_depth = p.depth.Load(int3(other, 0));
            float3 bent = shown;
            if (there_depth <= 0 || frame.distance(there_depth) > along)
            {
                deep = there_depth > 0 ? (frame.distance(there_depth) - along) * reach : 1e6;
                bent = below(p, other);
            }
            clear = through_water(l.base, m.clear_depth, max(deep, 0));
            // The layer can only take the same share of all colors away. The rest of the difference is added to it. It starts from
            // the share that the layer really holds, a half float: below deep water the last bit of it is much of what is left.
            float passes = (1 - luminance(s.reflectance)) * (1 - foam);
            covers = f16tof32(f32tof16(1 - luminance(clear) * passes));
            light = bent * clear * passes - shown * (1 - covers);
        }
        else
        {
            light = 0;
            covers = luminance(s.reflectance);
        }
        s.diffuse = lerp(s.diffuse * (1 - clear), kFoam, foam);
        // Its own color comes from inside. Waves change the light that gets there little, so it is that of a level surface. What shades
        // it is found at a point below, as deep as light comes from: shadows on clear water are soft, on murky water sharp.
        Surface inside = s;
        inside.normal = flat;
        inside.f0 = inside.compensation = 0;
        inside.position -= view * ((1 - foam) * depth_of_light(m.clear_depth, max(deep, 0), sample_2d(pixel, 0x40000, frame.index).x));
        Surface top = s;
        top.diffuse = 0;
        light += (lamps_on(p, inside, visibility, pixel) + lamps_on(p, top, visibility, pixel) + all_around_on(p, s, flat, uv, along, 1) + l.emissive) * frame.exposure;
        matt = s.diffuse;
        faces = flat;
    }
    else
    {
        s = make_surface(i.world, l.normal, view, l.base, l.rough_metal.y, l.rough_metal.x, p.brdf_table, p.clamped);
        s.turns = l.turns;
        // Something that fades away does so with its reflection in the end. Metal lets light through only where there is none.
        float mirrors = lerp(saturate(opacity * 10), opacity, l.rough_metal.y);
        s.diffuse *= opacity;
        s.compensation *= mirrors;
        s.reflectance *= mirrors;
        light = (lamps_on(p, s, visibility, pixel) + all_around_on(p, s, s.normal, uv, along, l.open) + l.emissive * opacity) * frame.exposure;
        covers = opacity + (1 - opacity) * luminance(s.reflectance);
        matt = s.diffuse * l.open;
        faces = s.normal;
    }
    if (p.air.any() && covers > 0) light = through_air(p.air, p.air_light, p.clamped, light / covers, uv, way.y / reach, along * reach / 1000) * covers;

    Layer o;
    o.color = float4(clamp(light, -65000, 65000), covers) * there;
    float2 motion = i.motion(frame.size);
    o.nearest = uint4(pack_normal(s.normal), asuint(along), pack_mirror(s.reflectance * there * l.open, s.roughness), f32tof16(motion.x) | f32tof16(motion.y) << 16);
    o.matt = uint2(pack_share(matt * there), pack_normal(faces));
    return o;
}
