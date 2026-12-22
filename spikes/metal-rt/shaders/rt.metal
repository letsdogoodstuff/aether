#include <metal_stdlib>
#include <metal_raytracing>
#include "shared.h"
using namespace metal;
using namespace metal::raytracing;

constant uint fcApi   [[function_constant(0)]];   // 0 intersector, 1 intersection_query
constant uint fcAlpha [[function_constant(1)]];   // 0 forced opaque, 1 alpha test, 2 candidate callback, always accept
constant bool fcAny   [[function_constant(2)]];
constant bool fcStats [[function_constant(3)]];   // query only: return the number of candidates in id
constant bool fcNull  [[function_constant(4)]];   // no tracing: buffer traffic baseline
constant bool fcIFT = (fcApi == 0 && fcAlpha != 0 && !fcNull);

typedef intersection_function_table<triangle_data, instancing> IFT;
struct AlphaArgs { texture2d<float> mask; };

static bool alphaPass(const device PrimData& p, float2 b, texture2d<float> mask) {
  float2 u0 = float2(as_type<half2>(p.uv[0]));
  float2 u1 = float2(as_type<half2>(p.uv[1]));
  float2 u2 = float2(as_type<half2>(p.uv[2]));
  float2 uv = u0 * (1 - b.x - b.y) + u1 * b.x + u2 * b.y;
  uint2 c = uint2(clamp(uv, 0.0f, 0.99999f) * float2(MASK_W, MASK_H));
  return mask.read(c).r >= 0.5f;
}

[[intersection(triangle, triangle_data, instancing)]]
bool alphaIsect(const device void* pd [[primitive_data]], float2 b [[barycentric_coord]],
                constant AlphaArgs& args [[buffer(0)]]) {
  if (fcAlpha == 2) return true;
  return alphaPass(*(const device PrimData*)pd, b, args.mask);
}

struct Hit { float t; uint id; uint inst; const device PrimData* pd; };

template <bool ANY>
static Hit traceRay(ray r, instance_acceleration_structure as, IFT ift, constant AlphaArgs& aa) {
  Hit h; h.t = -1; h.id = 0xffffffffu; h.inst = 0; h.pd = nullptr;
  if (fcApi == 0) {
    intersector<triangle_data, instancing> it;
    it.assume_geometry_type(geometry_type::triangle);
    it.accept_any_intersection(ANY);
    if (fcAlpha == 0) it.force_opacity(forced_opacity::opaque);
    typename intersector<triangle_data, instancing>::result_type res;
    if (fcIFT) res = it.intersect(r, as, 0xffu, ift);
    else       res = it.intersect(r, as, 0xffu);
    if (res.type != intersection_type::none) {
      h.t = res.distance; h.inst = res.instance_id;
      h.id = (res.instance_id << 18) | (res.geometry_id << 17) | res.primitive_id;
      h.pd = (const device PrimData*)res.primitive_data;
    }
  } else {
    intersection_params p;
    p.assume_geometry_type(geometry_type::triangle);
    p.accept_any_intersection(ANY);
    if (fcAlpha == 0) p.force_opacity(forced_opacity::opaque);
    intersection_query<triangle_data, instancing> q;
    q.reset(r, as, 0xffu, p);
    uint n = 0;
    if (fcAlpha == 0) {
      q.next();
    } else {
      while (q.next()) {
        n++;
        if (fcAlpha == 2 || alphaPass(*(const device PrimData*)q.get_candidate_primitive_data(),
                                      q.get_candidate_triangle_barycentric_coord(), aa.mask))
          q.commit_triangle_intersection();
      }
    }
    if (q.get_committed_intersection_type() != intersection_type::none) {
      h.t = q.get_committed_distance(); h.inst = q.get_committed_instance_id();
      h.id = (h.inst << 18) | (q.get_committed_geometry_id() << 17) | q.get_committed_primitive_id();
      h.pd = (const device PrimData*)q.get_committed_primitive_data();
    }
    if (fcStats) h.id = n;
  }
  return h;
}

// Benchmark kernel: read a ray, trace it, write an 8-byte hit.
kernel void traceRays(uint2 tid [[thread_position_in_grid]],
                      constant Params& P [[buffer(0)]],
                      const device RayRec* rays [[buffer(1)]],
                      device HitRec* hits [[buffer(2)]],
                      instance_acceleration_structure as [[buffer(3)]],
                      IFT ift [[buffer(4), function_constant(fcIFT)]],
                      constant AlphaArgs& aa [[buffer(5)]]) {
  uint i = tid.y * P.width + tid.x;
  RayRec rr = rays[i];
  HitRec out; out.t = -2; out.id = 0;
  if (rr.tmax > 0) {
    if (fcNull) {
      out.t = rr.o.x + rr.d.y + rr.tmin; out.id = as_type<uint>(rr.d.z + rr.o.y + rr.tmax + rr.o.z + rr.d.x);
    } else {
      ray r(float3(rr.o), float3(rr.d), rr.tmin, rr.tmax);
      Hit h = fcAny ? traceRay<true>(r, as, ift, aa) : traceRay<false>(r, as, ift, aa);
      out.t = h.t; out.id = h.id;
    }
  }
  hits[i] = out;
}

// ---- ray generation (never timed on its own) ----
static uint pcg(thread uint& s) {
  s = s * 747796405u + 2891336453u;
  uint w = ((s >> ((s >> 28u) + 4u)) ^ s) * 277803737u;
  return (w >> 22u) ^ w;
}
static float rnd(thread uint& s) { return float(pcg(s) >> 8) * 0x1p-24f; }
static uint seedFor(uint a, uint b, uint c) {
  uint s = a * 73856093u ^ (b + 1u) * 19349663u ^ (c + 1u) * 83492791u; pcg(s); pcg(s); return s;
}
static void basis(float3 n, thread float3& t, thread float3& b) {
  float s = n.z >= 0 ? 1.0f : -1.0f, a = -1.0f / (s + n.z), c = n.x * n.y * a;
  t = float3(1 + s * n.x * n.x * a, s * c, -s * n.x);
  b = float3(c, s + n.y * n.y * a, -n.y);
}
static float3 cosineDir(float3 n, float2 u) {
  float r = sqrt(u.x), ph = 2 * M_PI_F * u.y;
  float3 t, b; basis(n, t, b);
  return normalize(t * (r * cos(ph)) + b * (r * sin(ph)) + n * sqrt(max(1e-6f, 1 - u.x)));
}
static float3 octDecode(float2 e) {
  float3 v = float3(e, 1 - abs(e.x) - abs(e.y));
  float t = max(-v.z, 0.0f);
  v.x += v.x >= 0 ? -t : t; v.y += v.y >= 0 ? -t : t;
  return normalize(v);
}
static float3 hemiOct(float2 u) {                 // u in 0..1, z-up hemisphere
  float2 e = u * 2 - 1;
  float2 p = float2(e.x + e.y, e.x - e.y) * 0.5f;
  return normalize(float3(p, max(1e-3f, 1 - abs(p.x) - abs(p.y))));
}
static float3 ggxReflect(float3 v, float3 n, float rough, float2 u) {   // Heitz 2018 VNDF sampling
  float a = rough * rough;
  float3 t, b; basis(n, t, b);
  float3 ve = float3(dot(v, t), dot(v, b), max(1e-4f, dot(v, n)));
  float3 vh = normalize(float3(a * ve.x, a * ve.y, ve.z));
  float l2 = vh.x * vh.x + vh.y * vh.y;
  float3 T1 = l2 > 0 ? float3(-vh.y, vh.x, 0) / sqrt(l2) : float3(1, 0, 0);
  float3 T2 = cross(vh, T1);
  float r = sqrt(u.x), ph = 2 * M_PI_F * u.y;
  float p1 = r * cos(ph), p2 = r * sin(ph), s = 0.5f * (1 + vh.z);
  p2 = (1 - s) * sqrt(max(0.0f, 1 - p1 * p1)) + s * p2;
  float3 nh = p1 * T1 + p2 * T2 + sqrt(max(0.0f, 1 - p1 * p1 - p2 * p2)) * vh;
  float3 h = normalize(float3(a * nh.x, a * nh.y, max(1e-6f, nh.z)));
  float3 hw = t * h.x + b * h.y + n * h.z;
  float3 l = reflect(-v, hw);
  if (dot(l, n) <= 0.001f) l = reflect(-v, n);     // below the surface: use the mirror direction
  return normalize(l);
}

struct LightSample { float3 dir; float dist; float3 E; };
static LightSample sampleLight(constant Params& P, float3 p, float3 n, thread uint& s) {
  LightSample L;
  if (P.numLights == 0) {
    float3 t, b; basis(P.sunDir.xyz, t, b);
    float r = 0.01f * sqrt(rnd(s)), ph = 2 * M_PI_F * rnd(s);
    L.dir = normalize(P.sunDir.xyz + t * (r * cos(ph)) + b * (r * sin(ph)));
    L.dist = P.tmaxScene;
    L.E = P.sunColor.rgb * max(0.0f, dot(n, L.dir));
    return L;
  }
  uint i = min(uint(rnd(s) * P.numLights), P.numLights - 1);
  constant RectLight& q = P.lights[i];
  float u = rnd(s), v = rnd(s);
  float3 lp = q.corner.xyz + q.eu.xyz * u + q.ev.xyz * v;
  float3 c = cross(q.eu.xyz, q.ev.xyz); float area = length(c); float3 ln = c / area;
  float3 d = lp - p; float d2 = dot(d, d);
  L.dist = sqrt(d2); L.dir = d / L.dist;
  L.E = q.emission.rgb * (max(0.0f, dot(n, L.dir)) * abs(dot(ln, L.dir)) * area / d2 * P.numLights);
  return L;
}

static float3 camDir(constant Params& P, float2 px) {
  float2 ndc = float2(px.x / P.width * 2 - 1, 1 - px.y / P.height * 2);
  return normalize(P.camF.xyz + P.camR.xyz * ndc.x + P.camU.xyz * ndc.y);
}

kernel void raygen(uint2 tid [[thread_position_in_grid]],
                   constant Params& P [[buffer(0)]],
                   device RayRec* rays [[buffer(1)]],
                   const device GSample* g [[buffer(2)]],
                   const device uint* perm [[buffer(3)]],
                   const device float4* probes [[buffer(4)]]) {
  uint i = tid.y * P.width + tid.x;
  RayRec r; r.tmax = -1; r.tmin = 0; r.o = float3(0); r.d = float3(0, 1, 0);
  uint s = seedFor(i, P.seed, P.workload);
  uint tile = 8;
  if (P.workload == W_PRIMARY) {
    r.o = P.camPos.xyz; r.d = camDir(P, float2(tid) + 0.5f); r.tmax = P.tmaxScene;
  } else if (P.workload == W_WORLD_PROBE) {
    tile = 16;
    float4 pr = probes[(tid.y / 16) * (P.width / 16) + tid.x / 16];
    float2 u = (float2(tid % 16) + 0.5f) / 16;
    r.o = pr.xyz; r.d = octDecode(u * 2 - 1); r.tmax = P.tmaxScene;
  } else {
    uint2 px = tid;
    if (P.workload == W_SCREEN_PROBE) px = min(tid / 8 * 8 + 4, uint2(P.width - 1, P.height - 1));
    GSample gs = g[px.y * P.width + px.x];
    if (gs.posMat.w >= 0) {
      float3 n = gs.nrm.xyz, p = gs.posMat.xyz, o = p + n * P.eps, d;
      float tmax = P.tmaxScene;
      switch (P.workload) {
        case W_DIFFUSE: d = cosineDir(n, float2(rnd(s), rnd(s))); break;
        case W_DIFFUSE_TILE: {
          uint ts = seedFor(tid.y / 8 * 4096 + tid.x / 8, P.seed, 99);
          float a = rnd(ts), b = rnd(ts);
          d = cosineDir(n, float2(a, b)); break; }
        case W_REFLECT: d = ggxReflect(normalize(P.camPos.xyz - p), n, P.roughness, float2(rnd(s), rnd(s))); break;
        case W_SHADOW: { LightSample L = sampleLight(P, o, n, s); d = L.dir; tmax = L.dist * 0.999f; break; }
        case W_AO: d = cosineDir(n, float2(rnd(s), rnd(s))); tmax = P.aoRadius; break;
        default: {
          float3 t, b; basis(n, t, b);
          float3 h = hemiOct((float2(tid % 8) + 0.5f) / 8);
          d = t * h.x + b * h.y + n * h.z; break; }
      }
      r.o = o; r.d = d; r.tmax = tmax;
    }
  }
  uint j = i;
  if (P.order == O_DIRMAJOR) {      // all probes for one octahedral texel sit next to each other
    uint2 np = uint2(P.width, P.height) / tile;
    uint2 q = (tid % tile) * np + tid / tile;
    j = q.y * P.width + q.x;
  } else if (P.order == O_SHUFFLE) j = perm[i];
  rays[j] = r;
}

static float3 worldNormal(const device PrimData& pd, const device InstanceXform& x, float3 rd) {
  float3 n = octDecode(unpack_snorm2x16_to_float(pd.nrm));
  n = normalize(x.c0.xyz * n.x + x.c1.xyz * n.y + x.c2.xyz * n.z);
  return dot(n, rd) > 0 ? -n : n;
}

// Turns primary hits into a small G-buffer.
kernel void gbuffer(uint2 tid [[thread_position_in_grid]],
                    constant Params& P [[buffer(0)]],
                    device GSample* g [[buffer(1)]],
                    const device InstanceXform* xf [[buffer(2)]],
                    instance_acceleration_structure as [[buffer(3)]],
                    IFT ift [[buffer(4), function_constant(fcIFT)]],
                    constant AlphaArgs& aa [[buffer(5)]]) {
  float3 d = camDir(P, float2(tid) + 0.5f);
  Hit h = traceRay<false>(ray(P.camPos.xyz, d, 0, P.tmaxScene), as, ift, aa);
  GSample s; s.posMat = float4(0, 0, 0, -1); s.nrm = float4(0);
  if (h.t >= 0) {
    s.posMat = float4(P.camPos.xyz + d * h.t, float(h.pd->mat));
    s.nrm = float4(worldNormal(*h.pd, xf[h.inst], d), h.t);
  }
  g[tid.y * P.width + tid.x] = s;
}

static float3 sky(constant Params& P, float3 d) {
  return P.numLights ? float3(0) : P.skyColor.rgb * (0.6f + 0.4f * saturate(d.y));
}

// One-bounce diffuse GI sample, written as an engine would: ray made in the kernel, hit attributes and
// material fetched, one shadow ray from the hit point. Two rays per pixel at most.
kernel void giCombined(uint2 tid [[thread_position_in_grid]],
                       constant Params& P [[buffer(0)]],
                       const device GSample* g [[buffer(1)]],
                       const device InstanceXform* xf [[buffer(2)]],
                       instance_acceleration_structure as [[buffer(3)]],
                       IFT ift [[buffer(4), function_constant(fcIFT)]],
                       constant AlphaArgs& aa [[buffer(5)]],
                       const device Material* mats [[buffer(6)]],
                       device float4* out [[buffer(7)]]) {
  uint i = tid.y * P.width + tid.x;
  GSample gs = g[i];
  float3 L = 0; float rays = 0;
  if (gs.posMat.w >= 0) {
    uint s = seedFor(i, P.seed + P.frame * 7919u, 7);
    float3 n = gs.nrm.xyz, o = gs.posMat.xyz + n * P.eps;
    float a = rnd(s), b = rnd(s);
    float3 d = cosineDir(n, float2(a, b));
    Hit h = traceRay<false>(ray(o, d, 0, P.tmaxScene), as, ift, aa);
    rays = 1;
    if (h.t < 0) L = sky(P, d);
    else {
      float3 hn = worldNormal(*h.pd, xf[h.inst], d);
      float3 hp = o + d * h.t + hn * P.eps;
      LightSample ls = sampleLight(P, hp, hn, s);
      if (any(ls.E > 0)) {
        rays = 2;
        if (traceRay<true>(ray(hp, ls.dir, 0, ls.dist * 0.999f), as, ift, aa).t < 0)
          L = mats[h.pd->mat].albedo.rgb * ls.E * M_1_PI_F;
      }
    }
  }
  out[i] = float4(L, rays);
}

// Image output only: direct light plus accumulated GI.
kernel void directAccum(uint2 tid [[thread_position_in_grid]],
                        constant Params& P [[buffer(0)]],
                        const device GSample* g [[buffer(1)]],
                        instance_acceleration_structure as [[buffer(3)]],
                        IFT ift [[buffer(4), function_constant(fcIFT)]],
                        constant AlphaArgs& aa [[buffer(5)]],
                        const device Material* mats [[buffer(6)]],
                        const device float4* gi [[buffer(7)]],
                        device float4* acc [[buffer(8)]]) {
  uint i = tid.y * P.width + tid.x;
  GSample gs = g[i];
  float3 L;
  if (gs.posMat.w < 0) L = sky(P, camDir(P, float2(tid) + 0.5f));
  else {
    uint s = seedFor(i, P.seed + P.frame * 104729u, 11);
    float3 n = gs.nrm.xyz, o = gs.posMat.xyz + n * P.eps;
    Material m = mats[uint(gs.posMat.w)];
    LightSample ls = sampleLight(P, o, n, s);
    float3 E = gi[i].rgb * M_PI_F;
    if (any(ls.E > 0) && traceRay<true>(ray(o, ls.dir, 0, ls.dist * 0.999f), as, ift, aa).t < 0) E += ls.E;
    L = m.emission.rgb + m.albedo.rgb * E * M_1_PI_F;
  }
  acc[i] = (P.frame == 0 ? float4(0) : acc[i]) + float4(L, 1);
}
