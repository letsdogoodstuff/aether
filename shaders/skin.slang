// Bends the meshes of figures: each vertex goes where up to four joints take it, now and as they were in the picture before.
// One dispatch does all; a group takes 64 vertices of one mesh.
import common;
import vertices;

struct Job
{
    uint source;  // first vertex of the mesh in positions and attributes
    uint skin;    // word in posed: two for the joints, two for the weights, 16 bits each
    uint target;  // word in posed
    uint count;   // vertices
    uint joints;  // first in matrices, now
    uint before;  // and in the picture before
    uint hidden;  // 1: all go to one point, so that rays do not find it
    uint pad;
}

struct Params
{
    StructuredBuffer<uint2> groups;     // job, first vertex
    StructuredBuffer<Job> jobs;
    StructuredBuffer<float4> matrices;  // three rows per joint
    StructuredBuffer<float> positions, attributes;  // as in vertices.slang
    RWStructuredBuffer<uint> posed;
    uint group_count;   // in rows of 1024
}
ParameterBlock<Params> params;

struct Rows { float4 r[3]; }

Rows blend(uint first, uint4 joints, float4 weights)
{
    Rows o;
    for (uint i = 0; i < 3; ++i)
        o.r[i] = params.matrices[(first + joints.x) * 3 + i] * weights.x + params.matrices[(first + joints.y) * 3 + i] * weights.y +
                 params.matrices[(first + joints.z) * 3 + i] * weights.z + params.matrices[(first + joints.w) * 3 + i] * weights.w;
    return o;
}
float3 fetch(StructuredBuffer<float> from, uint at) { return float3(from[at], from[at + 1], from[at + 2]); }
void store(uint at, float3 v)
{
    uint3 u = asuint(v);
    params.posed[at] = u.x;
    params.posed[at + 1] = u.y;
    params.posed[at + 2] = u.z;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void skin(uint3 group : SV_GroupID, uint inside : SV_GroupIndex)
{
    uint number = group.y * 1024 + group.x;
    if (number >= params.group_count) return;
    uint2 work = params.groups[number];
    Job job = params.jobs[work.x];
    uint v = work.y + inside;
    if (v >= job.count) return;

    uint s = job.skin + v * 4;
    uint4 packed = uint4(params.posed[s], params.posed[s + 1], params.posed[s + 2], params.posed[s + 3]);
    uint4 joints = uint4(packed.x & 0xFFFF, packed.x >> 16, packed.y & 0xFFFF, packed.y >> 16);
    float4 weights = float4(uint4(packed.z & 0xFFFF, packed.z >> 16, packed.w & 0xFFFF, packed.w >> 16)) / 65535.0;
    Rows now = blend(job.joints, joints, weights), before = blend(job.before, joints, weights);

    uint from = job.source + v, a = from * 9;
    float3 p = fetch(params.positions, from * 3), n = fetch(params.attributes, a), t = fetch(params.attributes, a + 5);
    float3 at = transform_point(now.r, p), was = transform_point(before.r, p);
    if (job.hidden != 0)
    {
        // Where its first joint is: near the figure, so that no box grows.
        float4 rows[3] = { params.matrices[job.joints * 3], params.matrices[job.joints * 3 + 1], params.matrices[job.joints * 3 + 2] };
        at = was = transform_point(rows, fetch(params.positions, job.source * 3));
    }
    store(job.target + v * 3, at);
    store(job.target + posed_previous(job.count) + v * 3, was);

    float3 bent = transform_normal(now.r, n);
    // Joints that are scaled away leave no direction.
    bent = dot(bent, bent) > 1e-30 ? normalize(bent) : dot(n, n) > 1e-30 ? n : float3(0, 1, 0);
    float2 uv = float2(params.attributes[a + 3], params.attributes[a + 4]);
    uint out_a = job.target + posed_attributes(job.count) + v * 3;
    params.posed[out_a] = pack_normal(bent);
    params.posed[out_a + 1] = asuint(uv.x);
    params.posed[out_a + 2] = asuint(uv.y);

    float3 along = float3(dot(now.r[0].xyz, t), dot(now.r[1].xyz, t), dot(now.r[2].xyz, t));
    float3 x = float3(now.r[0].x, now.r[1].x, now.r[2].x), y = float3(now.r[0].y, now.r[1].y, now.r[2].y), z = float3(now.r[0].z, now.r[1].z, now.r[2].z);
    float mirrored = dot(cross(x, y), z) < 0 ? -1 : 1;
    params.posed[job.target + posed_tangents(job.count) + v] = dot(along, along) > 1e-30 ? pack_tangent(along, params.attributes[a + 8] * mirrored) : 0;
}
