// Depth of the scene as a light sees it.
import common;
import shadow_views;

struct Params
{
    ShadowView view;
    StructuredBuffer<Instance> instances;
    StructuredBuffer<uint> visible;
    StructuredBuffer<float> positions;
}
ParameterBlock<Params> params;

[shader("vertex")]
float4 cast_shadow(uint vertex : SV_VertexID, uint number : SV_InstanceID, uint first : SV_StartInstanceLocation) : SV_Position
{
    Instance n = params.instances[params.visible[first + number]];
    uint v = (n.base_vertex + vertex) * 3;
    return params.view.clip(transform_point(n.world, float3(params.positions[v], params.positions[v + 1], params.positions[v + 2])));
}
