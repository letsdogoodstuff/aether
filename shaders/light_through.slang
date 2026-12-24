// Shadow rays through surfaces that let light through. Slower than rt_any, so only for scenes that have some.
module light_through;
import aether.trace;
import rt_scene;

// The opacity at a candidate, or 0 and 1 where the material is cut out.
float stops(RtScene scene, uint instance, uint geometry, uint primitive, float2 barycentrics)
{
    uint at = scene.instances[instance].first_geometry + geometry;
    RtGeometry g = scene.geometries[at];
    RtMaterial m = scene.materials[g.material];
    float opacity = m.base_color.a;
    if ((scene.flags & 16) != 0 && (m.flags & 8) == 0) opacity *= rt_point_color(scene, at, primitive, barycentrics).a;
    if ((m.flags & 1) != 0)
    {
        StructuredBuffer<uint> data = nonuniform(g.data);
        uint first = g.indices + primitive * 3;
        uint3 v = uint3(data[first], data[first + 1], data[first + 2]) * 3 + g.attributes + 1;
        float2 uv0 = asfloat(uint2(data[v.x], data[v.x + 1])), uv1 = asfloat(uint2(data[v.y], data[v.y + 1])), uv2 = asfloat(uint2(data[v.z], data[v.z + 1]));
        float3 uv = float3(uv0 + (uv1 - uv0) * barycentrics.x + (uv2 - uv0) * barycentrics.y, 1);
        Texture2D<float4> t = nonuniform(m.base_color_texture);
        SamplerState sampler = nonuniform(m.sampler);
        opacity *= t.SampleLevel(sampler, float2(dot(m.uv_u.xyz, uv), dot(m.uv_v.xyz, uv)), 0).a;
    }
    return m.alpha_cutoff >= 0 ? (opacity >= m.alpha_cutoff ? 1 : 0) : opacity;
}

// The share of the light that comes along the ray, exact for what lets some of it through, where rt_any answers yes or no by chance.
// Not by rt_any also because on Metal that needs an intersection function, which a fragment shader cannot have.
public float light_through(RtScene scene, Ray ray)
{
    // Slang 2026.24.2 forgets to declare it in a program that also has descriptor handles in a struct.
    __target_switch
    {
    case metal: __requirePrelude("struct RayDesc { metal::float3 Origin; float TMin; metal::float3 Direction; float TMax; };");
    default: break;
    }
    RayDesc desc = { ray.origin, ray.t_min, ray.direction, ray.t_max };
    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(scene.tlas, RAY_FLAG_NONE, kRtMaskShadow, desc);
    float share = 1;
    while (q.Proceed())
    {
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE)
        {
            share *= 1 - stops(scene, q.CandidateInstanceID(), q.CandidateGeometryIndex(), q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics());
            if (share <= 0) q.CommitNonOpaqueTriangleHit();
        }
    }
    return q.CommittedStatus() == COMMITTED_NOTHING ? share : 0;
}
