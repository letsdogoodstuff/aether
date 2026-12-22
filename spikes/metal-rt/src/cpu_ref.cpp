#include "cpu_ref.h"
#include <algorithm>
#include <cmath>
#include <numeric>

namespace {
using D3 = simd_double3;
struct Box { D3 lo = simd_make_double3(1e30, 1e30, 1e30), hi = -lo; void add(D3 p) { lo = simd_min(lo, p); hi = simd_max(hi, p); } };
struct Node { Box b; uint32_t left, count; };   // count > 0: leaf, left is the first item

struct Bvh {
  std::vector<Node> nodes; std::vector<uint32_t> order;
  void build(const std::vector<Box>& bx) {
    order.resize(bx.size()); std::iota(order.begin(), order.end(), 0u);
    nodes.push_back({}); if (!bx.empty()) split(bx, 0, 0, (uint32_t)bx.size());
  }
  void split(const std::vector<Box>& bx, uint32_t n, uint32_t a, uint32_t b) {
    Box all, cen;
    for (uint32_t i = a; i < b; ++i) { auto& q = bx[order[i]]; all.add(q.lo); all.add(q.hi); cen.add((q.lo + q.hi) * .5); }
    // Pad so rounding in the slab test can never reject a real hit.
    all.lo -= 1e-6 * (1 + simd_abs(all.lo)); all.hi += 1e-6 * (1 + simd_abs(all.hi));
    nodes[n].b = all;
    D3 e = cen.hi - cen.lo; int ax = e.x > e.y ? (e.x > e.z ? 0 : 2) : (e.y > e.z ? 1 : 2);
    if (b - a <= 4) { nodes[n].left = a; nodes[n].count = b - a; return; }
    uint32_t m = (a + b) / 2;
    std::nth_element(order.begin() + a, order.begin() + m, order.begin() + b, [&](uint32_t x, uint32_t y) {
      return bx[x].lo[ax] + bx[x].hi[ax] < bx[y].lo[ax] + bx[y].hi[ax]; });
    uint32_t l = (uint32_t)nodes.size(); nodes.resize(l + 2);
    nodes[n].left = l; nodes[n].count = 0;
    split(bx, l, a, m); split(bx, l + 1, m, b);
  }
  template <class F> void visit(D3 o, D3 d, const double& tmax, F f) const {
    D3 inv = 1.0 / d; uint32_t st[128]; int sp = 0; st[sp++] = 0;
    while (sp) {
      const Node& n = nodes[st[--sp]];
      D3 a = (n.b.lo - o) * inv, b = (n.b.hi - o) * inv;
      double t0 = std::max(0.0, simd_reduce_max(simd_min(a, b))), t1 = std::min(tmax, simd_reduce_min(simd_max(a, b)));
      if (t0 > t1) continue;
      if (n.count) for (uint32_t i = 0; i < n.count; ++i) f(order[n.left + i]);
      else { st[sp++] = n.left; st[sp++] = n.left + 1; }
    }
  }
};
D3 d3(simd_float3 v) { return simd_make_double3(v.x, v.y, v.z); }
}  // namespace

struct CpuTracer::Impl {
  const Scene& s;
  std::vector<Bvh> blas; Bvh tlas;
  std::vector<simd_double4x4> inv;
  explicit Impl(const Scene& sc) : s(sc) {}

  void tri(const Mesh& m, uint32_t inst, uint32_t k, D3 o, D3 d, double tmin, double& tmax, CpuHit& h, bool alpha) const {
    uint32_t g = k >= m.prim[0].size(), pi = g ? k - (uint32_t)m.prim[0].size() : k;
    const uint32_t* ix = &m.idx[g][pi * 3];
    D3 a = d3(m.pos[ix[0]]), e1 = d3(m.pos[ix[1]]) - a, e2 = d3(m.pos[ix[2]]) - a;
    D3 pv = simd_cross(d, e2); double det = simd_dot(e1, pv); if (det == 0) return;
    D3 tv = o - a; double u = simd_dot(tv, pv) / det; if (u < 0 || u > 1) return;
    D3 qv = simd_cross(tv, e1); double v = simd_dot(d, qv) / det; if (v < 0 || u + v > 1) return;
    double t = simd_dot(e2, qv) / det; if (t < tmin || t >= tmax) return;
    if (g && alpha) {
      const PrimData& p = m.prim[g][pi]; double uv[2] = {};
      double w[3] = {1 - u - v, u, v};
      for (int c = 0; c < 3; ++c) { __fp16 f[2]; memcpy(f, &p.uv[c], 4); uv[0] += w[c] * f[0]; uv[1] += w[c] * f[1]; }
      int x = (int)(std::clamp(uv[0], 0.0, .99999) * MASK_W), y = (int)(std::clamp(uv[1], 0.0, .99999) * MASK_H);
      if (s.mask[y * MASK_W + x] < 128) return;
    }
    tmax = t; h.t = t; h.id = inst << 18 | (g && !m.prim[0].empty() ? 1u << 17 : 0u) | pi;  // Metal numbers only non-empty geometries
  }
  template <class F> CpuHit run(const RayRec& r, F each) const {
    CpuHit h; double tmax = r.tmax;
    D3 o = simd_make_double3(r.o.x, r.o.y, r.o.z), d = simd_make_double3(r.d.x, r.d.y, r.d.z);
    each(o, d, tmax, h);
    return h;
  }
  void local(uint32_t i, D3 o, D3 d, D3& lo, D3& ld) const {
    lo = simd_mul(inv[i], simd_make_double4(o, 1)).xyz; ld = simd_mul(inv[i], simd_make_double4(d, 0)).xyz;
  }
};

CpuTracer::CpuTracer(const Scene& s) : p(std::make_unique<Impl>(s)) {
  std::vector<Box> mb;
  for (auto& m : s.meshes) {
    std::vector<Box> bx; Box all;
    for (int g = 0; g < 2; ++g) for (size_t i = 0; i < m.prim[g].size(); ++i) {
      Box b; for (int c = 0; c < 3; ++c) b.add(d3(m.pos[m.idx[g][i * 3 + c]]));
      all.add(b.lo); all.add(b.hi); bx.push_back(b);
    }
    mb.push_back(all); p->blas.emplace_back().build(bx);
  }
  std::vector<Box> ib;
  for (auto& in : s.instances) {
    simd_double4x4 x; for (int c = 0; c < 4; ++c) x.columns[c] = simd_double(in.xf.columns[c]);
    p->inv.push_back(simd_inverse(x));
    Box b; for (int c = 0; c < 8; ++c) {
      D3 q = simd_make_double3(c & 1 ? mb[in.mesh].hi.x : mb[in.mesh].lo.x, c & 2 ? mb[in.mesh].hi.y : mb[in.mesh].lo.y, c & 4 ? mb[in.mesh].hi.z : mb[in.mesh].lo.z);
      b.add(simd_mul(x, simd_make_double4(q, 1)).xyz);
    }
    ib.push_back(b);
  }
  p->tlas.build(ib);
}
CpuTracer::~CpuTracer() = default;

CpuHit CpuTracer::trace(const RayRec& r, bool alpha) const {
  return p->run(r, [&](D3 o, D3 d, double& tmax, CpuHit& h) {
    p->tlas.visit(o, d, tmax, [&](uint32_t i) {
      D3 lo, ld; p->local(i, o, d, lo, ld);
      uint32_t mi = p->s.instances[i].mesh; auto& m = p->s.meshes[mi];
      p->blas[mi].visit(lo, ld, tmax, [&](uint32_t k) { p->tri(m, i, k, lo, ld, r.tmin, tmax, h, alpha); });
    });
  });
}
CpuHit CpuTracer::bruteForce(const RayRec& r, bool alpha) const {
  return p->run(r, [&](D3 o, D3 d, double& tmax, CpuHit& h) {
    for (uint32_t i = 0; i < p->s.instances.size(); ++i) {
      D3 lo, ld; p->local(i, o, d, lo, ld);
      auto& m = p->s.meshes[p->s.instances[i].mesh];
      for (uint32_t k = 0; k < m.tris(); ++k) p->tri(m, i, k, lo, ld, r.tmin, tmax, h, alpha);
    }
  });
}
