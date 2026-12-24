// Depth of the scene as a light sees it.
import common;
import shadow_views;
import vertices;

struct Params
{
    ShadowView view;
    StructuredBuffer<Instance> instances;
    StructuredBuffer<uint> visible;
    MeshVertices vertices;
    StructuredBuffer<Material> materials;
}
ParameterBlock<Params> params;

[shader("vertex")]
float4 cast_shadow(uint vertex : SV_VertexID, uint number : SV_InstanceID, uint first : SV_StartInstanceLocation) : SV_Position
{
    Instance n = params.instances[params.visible[first + number]];
    return params.view.clip(transform_point(n.world, params.vertices.position(n, vertex)));
}

struct Cut { float4 position : SV_Position; float2 uv : UV; float alpha : ALPHA; nointerpolation uint material : MATERIAL; }

[shader("vertex")]
Cut cast_cut_shadow(uint vertex : SV_VertexID, uint number : SV_InstanceID, uint first : SV_StartInstanceLocation)
{
    Cut o;
    Instance n = params.instances[params.visible[first + number]];
    o.position = params.view.clip(transform_point(n.world, params.vertices.position(n, vertex)));
    o.uv = params.vertices.uv(n, vertex);
    o.alpha = params.vertices.color(n, vertex).a;
    o.material = n.material;
    return o;
}
// Where the texture has a hole, light passes. Blended surfaces cast a whole shadow where they hide more than half.
[shader("fragment")]
void cut(Cut i)
{
    Material m = params.materials[i.material];
    float opacity = m.base_color.a;
    if (m.has(kMaterialReadsAlpha)) opacity *= i.alpha;
    if (m.has(kMaterialBase)) { Texture2D<float4> t = nonuniform(m.base_color_texture); SamplerState s = nonuniform(m.base_color_sampler); opacity *= t.Sample(s, m.uv(kMaterialBase, i.uv)).a; }
    if (opacity < (m.emissive.w >= 0 ? m.emissive.w : 0.5)) discard;
}
