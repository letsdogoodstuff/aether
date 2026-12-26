// What is drawn of the meshes in the scene: their vertices, and the material at a point of them. Shared by the passes that draw
// opaque surfaces and those that let light through.
module geometry;
import common;
import tiles;
import vertices;

public struct Geometry
{
    public Frame frame;
    public StructuredBuffer<Instance> instances;
    public StructuredBuffer<uint> visible;      // instance numbers, grouped by draw
    public StructuredBuffer<Material> materials;
    public MeshVertices vertices;
    public float footprint;  // of what a texture is read for, as a share of the pixel drawn
    public float bias;       // and of the mip level. Other blocks go on behind it, at 16 bytes

    // Where fewer pixels are drawn than shown, textures need more detail than the pixels drawn would give them. At rest it is
    // exactly that of the size shown, by the footprint: a mip bias alone still reads along the whole length of the pixel drawn,
    // if the filter is anisotropic. While something moves that would flicker, since the samples lie further apart than they reach.
    public float4 texel(Texture2D<float4> map, SamplerState sampler, float2 uv)
    {
        if (footprint == 1) return map.SampleBias(sampler, uv, bias);
        return map.SampleGrad(sampler, uv, ddx(uv) * footprint, ddy(uv) * footprint);
    }
    public Material material(Varyings i) { return materials[instances[i.instance].material]; }
    // For the alpha of the albedo: 0 if only the camera sees it, so that it hides nothing from the light (occlusion.slang).
    public float hides(Varyings i) { return (instances[i.instance].flags & 1) != 0 ? 0 : 1; }
    // The alpha of the base color texture. 1 without one.
    public float alpha(Varyings i, Material m, float vertex = 1)
    {
        if (!m.has(kMaterialReadsAlpha)) return 1;
        if (!m.has(kMaterialBase)) return vertex;
        Texture2D<float4> t = nonuniform(m.base_color_texture);
        SamplerState s = nonuniform(m.base_color_sampler);
        return texel(t, s, m.uv(kMaterialBase, i.uv)).a * vertex;
    }
}

// Of a material whose opacity is 1, what covers at least this much is drawn as opaque, and only the rest lets light through.
public static const float kCovers = 0.999;

public struct Varyings
{
    public float4 position : SV_Position;
    public float3 world : WORLD;
    public float3 normal : NORMAL;
    public float4 tangent : TANGENT;  // w: sign of the bitangent; not normalised, as MikkTSpace asks
    public float2 uv : UV;
    public float4 clip : CLIP;
    public float4 previous : PREVIOUS;
    public nointerpolation uint instance : INSTANCE;

    public float2 motion(uint2 size)  // to the previous position, in pixels, y down
    {
        float2 now = clip.xy / clip.w;
        float2 before = previous.w > 1e-6 ? previous.xy / previous.w : now;  // it may have been behind the eye
        return (before - now) * float2(0.5, -0.5) * float2(size);
    }
}

// `number` counts from the draw's first instance.
public Varyings place(Geometry g, uint vertex, uint number)
{
    Varyings o;
    o.instance = g.visible[number];
    Instance n = g.instances[o.instance];
    float3 p = g.vertices.position(n, vertex);
    o.world = transform_point(n.world, p);
    o.normal = transform_normal(n.world, g.vertices.normal(n, vertex));
    // The cofactor matrix scales normals by the determinant.
    o.normal /= max(length(o.normal), 1e-20);
    float4 tangent = g.vertices.tangent(n, vertex);
    float3 t = tangent.xyz;
    float3 along = float3(dot(n.world[0].xyz, t), dot(n.world[1].xyz, t), dot(n.world[2].xyz, t));
    float mirrored = dot(cross(float3(n.world[0].x, n.world[1].x, n.world[2].x), float3(n.world[0].y, n.world[1].y, n.world[2].y)), float3(n.world[0].z, n.world[1].z, n.world[2].z)) < 0 ? -1 : 1;
    o.tangent = float4(along / max(length(along), 1e-20), tangent.w * mirrored);
    o.uv = g.vertices.uv(n, vertex);
    o.position = mul(float4(o.world, 1), g.frame.clip_from_world);
    o.clip = mul(float4(o.world, 1), g.frame.clip_from_world_still);
    o.previous = mul(float4(transform_point(n.previous, g.vertices.previous(n, vertex, p)), 1), g.frame.previous_clip_from_world);
    return o;
}

// Of a mesh with vertex colours, which has pipelines of its own: others neither fetch nor interpolate any.
public struct Tinted
{
    public Varyings at;
    public float4 color : COLOR;
}
public Tinted place_tinted(Geometry g, uint vertex, uint number)
{
    Tinted o;
    o.at = place(g, vertex, number);
    o.color = g.vertices.color(g.instances[o.at.instance], vertex);
    return o;
}

float3 mapped_normal(Geometry g, Varyings i, Material m, float2 uv)
{
    Texture2D<float4> map = nonuniform(m.normal_texture);
    SamplerState sampler = nonuniform(m.normal_sampler);
    float3 v;
    v.xy = (g.texel(map, sampler, uv).xy * 2 - 1) * m.normal_scale;  // two channels are stored
    v.z = sqrt(saturate(1 - dot(v.xy, v.xy)));
    float3 t = i.tangent.xyz, b = cross(i.normal, t) * i.tangent.w;
    if (dot(t, t) < 1e-6)
    {
        // The mesh came without tangents. They are what MikkTSpace stores in others: t is where u grows on the surface, and b lies across it on
        // the side where v shrinks, as v runs down in a texture. The steps to the next pixels are, with U and V for the change of the place
        // with u and v, px = U du.x + V dv.x and py = U du.y + V dv.y. Solved for U and V:
        float3 px = ddx(i.world), py = ddy(i.world);
        float2 du = float2(ddx(uv.x), ddy(uv.x)), dv = float2(ddx(uv.y), ddy(uv.y));
        float turned = du.x * dv.y - du.y * dv.x < 0 ? -1 : 1;  // the determinant; its size does not matter here
        float3 u_grows = (px * dv.y - py * dv.x) * turned, v_grows = (py * du.x - px * du.y) * turned;
        t = u_grows - i.normal * dot(i.normal, u_grows);
        t *= rsqrt(max(dot(t, t), 1e-30));
        b = cross(i.normal, t);
        if (dot(b, v_grows) > 0) b = -b;
    }
    return t * v.x + b * v.y + i.normal * v.z;
}

public struct Look
{
    public float3 normal;  // towards the eye, so that open meshes are lit from both sides
    public float3 base;
    public float3 emissive;  // nits
    public float2 rough_metal;
    public float open;       // occlusion from a texture
    public float turns;      // how far the normal turns within the pixel, see Surface in brdf.slang
}
public Look look(Geometry g, Varyings i, Material m, float3 tint = 1)
{
    Look o;
    float3 smooth = normalize(i.normal);
    float3 n = m.has(kMaterialNormal) ? normalize(mapped_normal(g, i, m, m.uv(kMaterialNormal, i.uv))) : smooth;
    // A highlight thinner than the pixel would be hit by few samples, each so bright that bloom flickers. So its core is made as
    // wide as the normals in the pixel spread, which keeps its light (Kaplanyan et al., "Filtering distributions of normals for shading
    // antialiasing", HPG 2016; the width after Tokuyoshi and Kaplanyan, "Improved geometric specular antialiasing", I3D 2019: a Gaussian
    // pixel of variance 1 / 2 pi). They widen the whole lobe instead: see ggx_in_pixel in brdf.slang.
    float3 nx = ddx(n), ny = ddy(n);
    o.turns = (dot(nx, nx) + dot(ny, ny)) * g.footprint * g.footprint / kPi;
    float3 away = g.frame.orthographic() ? g.frame.forward.xyz : i.world - g.frame.eye.xyz;
    // The geometric normal decides, or smooth normals would flip near the silhouette.
    float3 dx = ddx(i.world), dy = ddy(i.world), facing = cross(dy, dx);
    if (dot(facing, away) > 0) facing = -facing;
    if (dot(facing, smooth) < 0) n = -n;
    o.normal = n;
    o.base = m.base_color.rgb * tint;
    o.emissive = m.emissive.rgb;
    o.rough_metal = float2(m.roughness, m.metallic);
    o.open = 1;
    if (m.has(kMaterialBase)) { Texture2D<float4> t = nonuniform(m.base_color_texture); SamplerState s = nonuniform(m.base_color_sampler); o.base *= g.texel(t, s, m.uv(kMaterialBase, i.uv)).rgb; }
    if (m.has(kMaterialTiles)) o.base *= tiles_on(i.world, i.normal, dx * g.footprint, dy * g.footprint);
    if (m.has(kMaterialSurface)) { Texture2D<float4> t = nonuniform(m.surface_texture); SamplerState s = nonuniform(m.surface_sampler); o.rough_metal *= g.texel(t, s, m.uv(kMaterialSurface, i.uv)).gb; }
    if (m.has(kMaterialEmissive)) { Texture2D<float4> t = nonuniform(m.emissive_texture); SamplerState s = nonuniform(m.emissive_sampler); o.emissive *= g.texel(t, s, m.uv(kMaterialEmissive, i.uv)).rgb; }
    if (m.has(kMaterialOcclusion)) { Texture2D<float4> t = nonuniform(m.occlusion_texture); SamplerState s = nonuniform(m.occlusion_sampler); o.open = 1 + m.occlusion_strength * (g.texel(t, s, m.uv(kMaterialOcclusion, i.uv)).r - 1); }
    return o;
}
