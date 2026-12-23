// Depth of the scene as a light sees it.
import common;
import shadow_views;

struct Params
{
    ShadowView view;
    StructuredBuffer<Instance> instances;
    StructuredBuffer<uint> visible;
    StructuredBuffer<float> positions;
    StructuredBuffer<float> attributes;  // as in gbuffer.slang
    StructuredBuffer<Material> materials;
}
ParameterBlock<Params> params;

[shader("vertex")]
float4 cast_shadow(uint vertex : SV_VertexID, uint number : SV_InstanceID, uint first : SV_StartInstanceLocation) : SV_Position
{
    Instance n = params.instances[params.visible[first + number]];
    uint v = (n.base_vertex + vertex) * 3;
    return params.view.clip(transform_point(n.world, float3(params.positions[v], params.positions[v + 1], params.positions[v + 2])));
}

struct Cut { float4 position : SV_Position; float2 uv : UV; nointerpolation uint material : MATERIAL; }

[shader("vertex")]
Cut cast_cut_shadow(uint vertex : SV_VertexID, uint number : SV_InstanceID, uint first : SV_StartInstanceLocation)
{
    Cut o;
    Instance n = params.instances[params.visible[first + number]];
    uint v = n.base_vertex + vertex;
    o.position = params.view.clip(transform_point(n.world, float3(params.positions[v * 3], params.positions[v * 3 + 1], params.positions[v * 3 + 2])));
    o.uv = float2(params.attributes[v * 9 + 3], params.attributes[v * 9 + 4]);
    o.material = n.material;
    return o;
}
// Where the texture has a hole, light passes. Blended surfaces cast a whole shadow where they hide more than half.
[shader("fragment")]
void cut(Cut i)
{
    Material m = params.materials[i.material];
    float opacity = m.base_color.a;
    if (m.has(kMaterialBase)) { Texture2D<float4> t = nonuniform(m.base_color_texture); SamplerState s = nonuniform(m.base_color_sampler); opacity *= t.Sample(s, m.uv(kMaterialBase, i.uv)).a; }
    if (opacity < (m.emissive.w >= 0 ? m.emissive.w : 0.5)) discard;
}
