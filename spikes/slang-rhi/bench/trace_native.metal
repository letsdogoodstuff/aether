// Fallback (c): hand-written MSL. intersection_query (same model as inline RayQuery) and intersector<>.
#include <metal_stdlib>
#include <metal_raytracing>
using namespace metal;
using namespace metal::raytracing;
struct Ray { packed_float3 o; float tmin; packed_float3 d; float tmax; };

static float query(instance_acceleration_structure s, Ray r, bool anyHit) {
    intersection_params p;
    if (anyHit) p.accept_any_intersection(true);
    intersection_query<triangle_data, instancing> q;
    q.reset(ray(r.o, r.d, r.tmin, r.tmax), s, 0xFF, p);
    while (q.next()) {}
    return q.get_committed_intersection_type() == intersection_type::triangle ? q.get_committed_distance() : -1.0f;
}
static float isect(instance_acceleration_structure s, Ray r, bool anyHit) {
    intersector<triangle_data, instancing> it;
    it.accept_any_intersection(anyHit);
    it.assume_geometry_type(geometry_type::triangle);
    it.force_opacity(forced_opacity::opaque);
    auto h = it.intersect(ray(r.o, r.d, r.tmin, r.tmax), s, 0xFF);
    return h.type == intersection_type::triangle ? h.distance : -1.0f;
}
#define KERNEL(name, expr) \
kernel void name(uint2 tid [[thread_position_in_grid]], instance_acceleration_structure s [[buffer(0)]], \
                 const device Ray* rays [[buffer(1)]], device float* result [[buffer(2)]]) \
{ uint i = tid.y * 1024 + tid.x; Ray r = rays[i]; result[i] = expr; }
KERNEL(query_closest, query(s, r, false))
KERNEL(query_any, query(s, r, true))
KERNEL(intersector_closest, isect(s, r, false))
KERNEL(intersector_any, isect(s, r, true))
