// One scene, drawn by rasterization and by rays, with the same shading.
import aether.trace;

struct Instance { float4x4 model; float4 color; uint first_index; uint base_vertex; uint2 pad; }
struct Params
{
    float4x4 view_projection;
    float4 eye;
    float4 right;    // spans half the image at distance 1
    float4 up;
    float4 forward;
    float4 light;
    float2 jitter;   // in pixels, y down
    uint2 size;
    RaytracingAccelerationStructure scene;
    StructuredBuffer<Instance> instances;
    StructuredBuffer<float> positions;
    StructuredBuffer<uint> indices;
    RWTexture2D<float4> color;
    RWTexture2D<uint> id;
}
ParameterBlock<Params> params;

float3 corner(Instance n, uint primitive, uint i)
{
    uint v = (n.base_vertex + params.indices[n.first_index + primitive * 3 + i]) * 3;
    return mul(float4(params.positions[v], params.positions[v + 1], params.positions[v + 2], 1), n.model).xyz;
}
float3 shade(uint instance, uint primitive, float3 position)
{
    Instance n = params.instances[instance];
    float3 a = corner(n, primitive, 0);
    float3 normal = normalize(cross(corner(n, primitive, 1) - a, corner(n, primitive, 2) - a));
    if (dot(normal, params.eye.xyz - position) < 0) normal = -normal;
    float3 base = n.color.rgb;
    if (instance == 0) base *= ((int(floor(position.x)) + int(floor(position.z))) & 1) == 0 ? 1.0 : 0.6;
    return base * (0.25 + 0.75 * max(0, dot(normal, params.light.xyz)));
}
static const float3 kSky = float3(0.35, 0.5, 0.75);
uint pack(uint instance, uint primitive) { return (instance + 1) << 16 | primitive; }

struct VertexOut { float4 position : SV_Position; float3 world : WORLD; nointerpolation uint instance : INSTANCE; }

[shader("vertex")]
VertexOut raster_vertex(uint vertex : SV_VertexID, uint draw : SV_StartInstanceLocation)
{
    Instance n = params.instances[draw];
    uint v = (n.base_vertex + params.indices[n.first_index + vertex]) * 3;
    VertexOut o;
    o.world = mul(float4(params.positions[v], params.positions[v + 1], params.positions[v + 2], 1), n.model).xyz;
    o.position = mul(float4(o.world, 1), params.view_projection);
    o.instance = draw;
    return o;
}
struct Targets { float4 color : SV_Target0; uint id : SV_Target1; }
[shader("fragment")]
Targets raster_fragment(VertexOut i, uint primitive : SV_PrimitiveID)
{
    return { float4(shade(i.instance, primitive, i.world), 1), pack(i.instance, primitive) };
}

[shader("compute")][numthreads(8, 8, 1)]
void rays(uint3 pixel : SV_DispatchThreadID)
{
    if (any(pixel.xy >= params.size)) return;
    float2 p = (float2(pixel.xy) + 0.5 + params.jitter) / float2(params.size) * 2 - 1;
    Ray ray = { params.eye.xyz, 0.01, params.forward.xyz + params.right.xyz * p.x - params.up.xyz * p.y, 1000 };
    Hit h = trace_closest(params.scene, ray);
    params.color[pixel.xy] = float4(h.valid() ? shade(h.instance, h.primitive, ray.origin + ray.direction * h.t) : kSky, 1);
    params.id[pixel.xy] = h.valid() ? pack(h.instance, h.primitive) : 0;
}
