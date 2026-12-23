// Visible geometry. Normals face the eye, so open meshes are lit from both sides.
import common;

struct Params
{
    Frame frame;
    StructuredBuffer<Instance> instances;
    StructuredBuffer<uint> visible;      // instance numbers, grouped by draw
    StructuredBuffer<Material> materials;
    StructuredBuffer<float> positions;   // 3 per vertex
    StructuredBuffer<float> attributes;  // 9 per vertex: normal, uv, tangent
}
ParameterBlock<Params> params;

struct Varyings
{
    float4 position : SV_Position;
    float3 world : WORLD;
    float3 normal : NORMAL;
    float4 clip : CLIP;
    float4 previous : PREVIOUS;
    nointerpolation uint instance : INSTANCE;
}

float3 fetch(StructuredBuffer<float> from, uint at) { return float3(from[at], from[at + 1], from[at + 2]); }

[shader("vertex")]
Varyings transform(uint vertex : SV_VertexID, uint number : SV_InstanceID, uint first : SV_StartInstanceLocation)
{
    Varyings o;
    o.instance = params.visible[first + number];
    Instance n = params.instances[o.instance];
    uint v = n.base_vertex + vertex;
    float3 p = fetch(params.positions, v * 3);
    o.world = transform_point(n.world, p);
    o.normal = transform_normal(n.world, fetch(params.attributes, v * 9));
    o.position = mul(float4(o.world, 1), params.frame.clip_from_world);
    o.clip = mul(float4(o.world, 1), params.frame.clip_from_world_still);
    o.previous = mul(float4(transform_point(n.previous, p), 1), params.frame.previous_clip_from_world);
    return o;
}

struct Targets
{
    uint2 normal : SV_Target0;     // packed normal, instance + 1
    float4 albedo : SV_Target1;
    float4 surface : SV_Target2;   // roughness, metallic
    float4 emissive : SV_Target3;  // times exposure
    float2 motion : SV_Target4;    // to the previous position, in pixels, y down
}

Targets shade(Varyings i, Material m)
{
    Targets o;
    float3 n = normalize(i.normal);
    float3 away = params.frame.orthographic() ? params.frame.forward.xyz : i.world - params.frame.eye.xyz;
    // The geometric normal decides, or smooth normals would flip near the silhouette.
    float3 facing = cross(ddy(i.world), ddx(i.world));
    if (dot(facing, away) > 0) facing = -facing;
    if (dot(facing, n) < 0) n = -n;
    o.normal = uint2(pack_normal(n), i.instance + 1);
    o.albedo = float4(m.base_color.rgb, 1);
    o.surface = float4(m.roughness, m.metallic, 0, 0);
    o.emissive = float4(min(m.emissive.rgb * params.frame.exposure, 65000), 0);
    float2 now = i.clip.xy / i.clip.w;
    float2 before = i.previous.w > 1e-6 ? i.previous.xy / i.previous.w : now;  // it may have been behind the eye
    o.motion = (before - now) * float2(0.5, -0.5) * float2(params.frame.size);
    return o;
}

[shader("fragment")]
Targets opaque(Varyings i) { return shade(i, params.materials[params.instances[i.instance].material]); }

// Partly transparent surfaces cover a matching share of the samples, which averages out over frames.
[shader("fragment")]
Targets dithered(Varyings i)
{
    Material m = params.materials[params.instances[i.instance].material];
    if (sample_2d(uint2(i.position.xy), 1000 + i.instance, params.frame.index).x >= m.base_color.a) discard;
    return shade(i, m);
}
