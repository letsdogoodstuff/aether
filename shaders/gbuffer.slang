// Visible geometry. Normals face the eye, so open meshes are lit from both sides.
import common;
import brdf;
import tiles;
import vertices;

struct Params
{
    Frame frame;
    StructuredBuffer<Instance> instances;
    StructuredBuffer<uint> visible;      // instance numbers, grouped by draw
    StructuredBuffer<Material> materials;
    MeshVertices vertices;
    float footprint;  // of what a texture is read for, as a share of the pixel drawn
    float bias;       // and of the mip level
}
ParameterBlock<Params> params;

// Where fewer pixels are drawn than shown, textures need more detail than the pixels drawn would give them. At rest it is
// exactly that of the size shown, by the footprint: a mip bias alone still reads along the whole length of the pixel drawn,
// if the filter is anisotropic. While something moves that would flicker, since the samples lie further apart than they reach.
float4 texel(Texture2D<float4> map, SamplerState sampler, float2 uv)
{
    if (params.footprint == 1) return map.SampleBias(sampler, uv, params.bias);
    return map.SampleGrad(sampler, uv, ddx(uv) * params.footprint, ddy(uv) * params.footprint);
}

struct Varyings
{
    float4 position : SV_Position;
    float3 world : WORLD;
    float3 normal : NORMAL;
    float4 tangent : TANGENT;  // w: sign of the bitangent; not normalised, as MikkTSpace asks
    float2 uv : UV;
    float4 clip : CLIP;
    float4 previous : PREVIOUS;
    nointerpolation uint instance : INSTANCE;
}

[shader("vertex")]
Varyings transform(uint vertex : SV_VertexID, uint number : SV_InstanceID, uint first : SV_StartInstanceLocation)
{
    Varyings o;
    o.instance = params.visible[first + number];
    Instance n = params.instances[o.instance];
    float3 p = params.vertices.position(n, vertex);
    o.world = transform_point(n.world, p);
    o.normal = transform_normal(n.world, params.vertices.normal(n, vertex));
    // The cofactor matrix scales normals by the determinant.
    o.normal /= max(length(o.normal), 1e-20);
    float4 tangent = params.vertices.tangent(n, vertex);
    float3 t = tangent.xyz;
    float3 along = float3(dot(n.world[0].xyz, t), dot(n.world[1].xyz, t), dot(n.world[2].xyz, t));
    float mirrored = dot(cross(float3(n.world[0].x, n.world[1].x, n.world[2].x), float3(n.world[0].y, n.world[1].y, n.world[2].y)), float3(n.world[0].z, n.world[1].z, n.world[2].z)) < 0 ? -1 : 1;
    o.tangent = float4(along / max(length(along), 1e-20), tangent.w * mirrored);
    o.uv = params.vertices.uv(n, vertex);
    o.position = mul(float4(o.world, 1), params.frame.clip_from_world);
    o.clip = mul(float4(o.world, 1), params.frame.clip_from_world_still);
    o.previous = mul(float4(transform_point(n.previous, params.vertices.previous(n, vertex, p)), 1), params.frame.previous_clip_from_world);
    return o;
}

struct Targets
{
    uint2 normal : SV_Target0;     // packed normal, instance + 1
    float4 albedo : SV_Target1;
    float4 surface : SV_Target2;   // roughness, metallic, occlusion from a texture, how far the normal turns (pack_turns)
    float4 emissive : SV_Target3;  // times exposure
    float2 motion : SV_Target4;    // to the previous position, in pixels, y down
}

float3 mapped_normal(Varyings i, Material m, float2 uv)
{
    Texture2D<float4> map = nonuniform(m.normal_texture);
    SamplerState sampler = nonuniform(m.normal_sampler);
    float3 v;
    v.xy = (texel(map, sampler, uv).xy * 2 - 1) * m.normal_scale;  // two channels are stored
    v.z = sqrt(saturate(1 - dot(v.xy, v.xy)));
    float3 t = i.tangent.xyz, b = cross(i.normal, t) * i.tangent.w;
    if (dot(t, t) < 1e-6)
    {
        // The mesh came without tangents: they follow from how uv changes across the surface.
        float3 px = ddx(i.world), py = ddy(i.world);
        float2 ux = ddx(uv), uy = ddy(uv);
        float3 across = cross(py, i.normal), up = cross(i.normal, px);
        t = across * ux.x + up * uy.x;
        b = -(across * ux.y + up * uy.y);  // v runs down
        float scale = rsqrt(max(max(dot(t, t), dot(b, b)), 1e-30)) * (dot(across, px) < 0 ? -1 : 1);
        t *= scale;
        b *= scale;
    }
    return t * v.x + b * v.y + i.normal * v.z;
}

Targets shade(Varyings i, Material m)
{
    Targets o;
    float3 smooth = normalize(i.normal);
    float3 n = m.has(kMaterialNormal) ? normalize(mapped_normal(i, m, m.uv(kMaterialNormal, i.uv))) : smooth;
    // A highlight thinner than the pixel would be hit by few samples, each so bright that bloom flickers. So its core is made as
    // wide as the normals in the pixel spread, which keeps its light (Kaplanyan et al., "Filtering distributions of normals for shading
    // antialiasing", HPG 2016; the width after Tokuyoshi and Kaplanyan, "Improved geometric specular antialiasing", I3D 2019: a Gaussian
    // pixel of variance 1 / 2 pi). They widen the whole lobe instead: see ggx_in_pixel in brdf.slang.
    float3 nx = ddx(n), ny = ddy(n);
    float turns = (dot(nx, nx) + dot(ny, ny)) * params.footprint * params.footprint / kPi;
    float3 away = params.frame.orthographic() ? params.frame.forward.xyz : i.world - params.frame.eye.xyz;
    // The geometric normal decides, or smooth normals would flip near the silhouette.
    float3 dx = ddx(i.world), dy = ddy(i.world), facing = cross(dy, dx);
    if (dot(facing, away) > 0) facing = -facing;
    if (dot(facing, smooth) < 0) n = -n;
    o.normal = uint2(pack_normal(n), i.instance + 1);
    float3 base = m.base_color.rgb, emissive = m.emissive.rgb;
    float2 rough_metal = float2(m.roughness, m.metallic);
    float open = 1;
    if (m.has(kMaterialBase)) { Texture2D<float4> t = nonuniform(m.base_color_texture); SamplerState s = nonuniform(m.base_color_sampler); base *= texel(t, s, m.uv(kMaterialBase, i.uv)).rgb; }
    if (m.has(kMaterialTiles)) base *= tiles_on(i.world, i.normal, dx * params.footprint, dy * params.footprint);
    if (m.has(kMaterialSurface)) { Texture2D<float4> t = nonuniform(m.surface_texture); SamplerState s = nonuniform(m.surface_sampler); rough_metal *= texel(t, s, m.uv(kMaterialSurface, i.uv)).gb; }
    if (m.has(kMaterialEmissive)) { Texture2D<float4> t = nonuniform(m.emissive_texture); SamplerState s = nonuniform(m.emissive_sampler); emissive *= texel(t, s, m.uv(kMaterialEmissive, i.uv)).rgb; }
    if (m.has(kMaterialOcclusion)) { Texture2D<float4> t = nonuniform(m.occlusion_texture); SamplerState s = nonuniform(m.occlusion_sampler); open = 1 + m.occlusion_strength * (texel(t, s, m.uv(kMaterialOcclusion, i.uv)).r - 1); }
    o.albedo = float4(base, 1);
    o.surface = float4(rough_metal, open, pack_turns(turns));
    o.emissive = float4(min(emissive * params.frame.exposure, 65000), 0);
    float2 now = i.clip.xy / i.clip.w;
    float2 before = i.previous.w > 1e-6 ? i.previous.xy / i.previous.w : now;  // it may have been behind the eye
    o.motion = (before - now) * float2(0.5, -0.5) * float2(params.frame.size);
    return o;
}

[shader("fragment")]
Targets opaque(Varyings i) { return shade(i, params.materials[params.instances[i.instance].material]); }

// Surfaces with holes. Partly transparent ones cover a matching share of the samples, which averages out over frames.
[shader("fragment")]
Targets dithered(Varyings i)
{
    Material m = params.materials[params.instances[i.instance].material];
    float opacity = m.base_color.a;
    if (m.has(kMaterialReadsAlpha) && m.has(kMaterialBase)) { Texture2D<float4> t = nonuniform(m.base_color_texture); SamplerState s = nonuniform(m.base_color_sampler); opacity *= texel(t, s, m.uv(kMaterialBase, i.uv)).a; }
    float needed = m.emissive.w >= 0 ? m.emissive.w : sample_2d(uint2(i.position.xy), 1000 + i.instance, params.frame.index).x;
    if (opacity < needed || opacity <= 0) discard;
    return shade(i, m);
}
