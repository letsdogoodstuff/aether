#include "scenes.h"
#include <algorithm>
#include <cmath>
#include <random>

namespace {
using V3 = simd_float3;
constexpr float kPi = 3.14159265358979f;
V3 v3(float x, float y, float z) { return simd_make_float3(x, y, z); }

uint32_t packHalf2(float u, float v) {
  __fp16 h[2] = {(__fp16)u, (__fp16)v};
  uint32_t r; memcpy(&r, h, 4); return r;
}
uint32_t packOct(V3 n) {
  n /= (std::fabs(n.x) + std::fabs(n.y) + std::fabs(n.z));
  float x = n.x, y = n.y;
  if (n.z < 0) { x = (1 - std::fabs(n.y)) * (n.x >= 0 ? 1 : -1); y = (1 - std::fabs(n.x)) * (n.y >= 0 ? 1 : -1); }
  auto s = [](float f) { return (uint32_t)(uint16_t)(int16_t)std::lround(std::clamp(f, -1.f, 1.f) * 32767.f); };
  return s(x) | (s(y) << 16);
}

struct Rng {
  std::mt19937 g;
  explicit Rng(uint32_t s) : g(s) {}
  float u() { return std::uniform_real_distribution<float>(0, 1)(g); }
  float r(float a, float b) { return a + (b - a) * u(); }
};

simd_float4x4 xform(V3 t, float yaw = 0, float s = 1, V3 axis = v3(0, 1, 0)) {
  simd_float4x4 m = simd_matrix4x4(simd_quaternion(yaw, axis));
  m.columns[0] *= s; m.columns[1] *= s; m.columns[2] *= s;
  m.columns[3] = simd_make_float4(t, 1);
  return m;
}

void tri(Mesh& m, uint32_t a, uint32_t b, uint32_t c, uint32_t mat, int geom = 0,
         simd_float2 ua = {}, simd_float2 ub = {}, simd_float2 uc = {}) {
  V3 n = simd_cross(m.pos[b] - m.pos[a], m.pos[c] - m.pos[a]);
  float l = simd_length(n);
  if (l < 1e-12f) return;                       // drop degenerate triangles
  m.idx[geom].insert(m.idx[geom].end(), {a, b, c});
  m.prim[geom].push_back({{packHalf2(ua.x, ua.y), packHalf2(ub.x, ub.y), packHalf2(uc.x, uc.y)}, mat, packOct(n / l)});
}
void quad(Mesh& m, V3 o, V3 eu, V3 ev, uint32_t mat) {
  uint32_t b = (uint32_t)m.pos.size();
  m.pos.insert(m.pos.end(), {o, o + eu, o + eu + ev, o + ev});
  tri(m, b, b + 1, b + 2, mat); tri(m, b, b + 2, b + 3, mat);
}
// Alpha card; the atlas half is 0 for leaves and 1 for grass.
void card(Mesh& m, V3 o, V3 eu, V3 ev, uint32_t mat, int half) {
  uint32_t b = (uint32_t)m.pos.size();
  m.pos.insert(m.pos.end(), {o, o + eu, o + eu + ev, o + ev});
  float u0 = half * 0.5f, u1 = u0 + 0.5f;
  simd_float2 a{u0, 1}, c{u1, 1}, d{u1, 0}, e{u0, 0};
  tri(m, b, b + 1, b + 2, mat, 1, a, c, d); tri(m, b, b + 2, b + 3, mat, 1, a, d, e);
}
// Grid patch mapped by f(u, v).
template <class F> void patch(Mesh& m, int nu, int nv, uint32_t mat, F f) {
  uint32_t b = (uint32_t)m.pos.size();
  for (int j = 0; j <= nv; ++j) for (int i = 0; i <= nu; ++i) m.pos.push_back(f((float)i / nu, (float)j / nv));
  for (int j = 0; j < nv; ++j) for (int i = 0; i < nu; ++i) {
    uint32_t a = b + j * (nu + 1) + i;
    tri(m, a, a + 1, a + nu + 2, mat); tri(m, a, a + nu + 2, a + nu + 1, mat);
  }
}
void roundedBox(Mesh& m, V3 c, V3 h, float r, int n, uint32_t mat) {
  V3 in = h - v3(r, r, r);
  for (int f = 0; f < 6; ++f) patch(m, n, n, mat, [&](float u, float v) {
    // Bias samples to the rounded edges.
    auto w = [](float t) { float x = t * 2 - 1; return std::copysign(std::pow(std::fabs(x), 0.5f), x); };
    float a = w(u), b = w(v); V3 p;
    switch (f) { case 0: p = v3(1, a, b); break; case 1: p = v3(-1, b, a); break; case 2: p = v3(b, 1, a); break;
                 case 3: p = v3(a, -1, b); break; case 4: p = v3(a, b, 1); break; default: p = v3(b, a, -1); }
    V3 q = p * h, k = simd_clamp(q, -in, in), d = q - k;
    float l = simd_length(d);
    return c + (l > 1e-6f ? k + d * (r / l) : q);
  });
}
void box(Mesh& m, V3 c, V3 h, uint32_t mat) {
  V3 x = v3(2 * h.x, 0, 0), y = v3(0, 2 * h.y, 0), z = v3(0, 0, 2 * h.z), a = c - h, b = c + h;
  quad(m, a, z, y, mat); quad(m, a, x, z, mat); quad(m, a, y, x, mat);
  quad(m, b, -z, -y, mat); quad(m, b, -x, -z, mat); quad(m, b, -y, -x, mat);
}
// Surface of revolution around +y; rad(v) gives (radius, height).
template <class F> void lathe(Mesh& m, V3 c, int nu, int nv, uint32_t mat, F rad) {
  patch(m, nu, nv, mat, [&](float u, float v) {
    simd_float2 q = rad(v); float a = -u * 2 * kPi;
    return c + v3(q.x * std::cos(a), q.y, q.x * std::sin(a));
  });
}
void tube(Mesh& m, V3 a, V3 b, float ra, float rb, int nu, int nv, uint32_t mat) {
  V3 d = simd_normalize(b - a), t = simd_normalize(simd_cross(d, std::fabs(d.y) < 0.9f ? v3(0, 1, 0) : v3(1, 0, 0)));
  V3 s = simd_cross(t, d);
  patch(m, nu, nv, mat, [&](float u, float v) {
    float q = u * 2 * kPi, r = ra + (rb - ra) * v;
    return a + (b - a) * v + (t * std::cos(q) + s * std::sin(q)) * r;
  });
}
V3 randDir(Rng& r) {
  float z = r.r(-1, 1), a = r.r(0, 2 * kPi), q = std::sqrt(1 - z * z);
  return v3(q * std::cos(a), z, q * std::sin(a));
}

std::vector<uint8_t> makeMask() {
  std::vector<uint8_t> m(MASK_W * MASK_H, 0);
  Rng r(5);
  const int H = MASK_H;
  auto set = [&](int x, int y) { if (x >= 0 && x < MASK_W && y >= 0 && y < H) m[y * MASK_W + x] = 255; };
  // Left half: a cluster of pointed leaves around a stem.
  for (int k = 0; k < 13; ++k) {
    float cx = r.r(26, 102), cy = r.r(24, 104), a = r.r(0, kPi), la = r.r(20, 26), lb = r.r(8, 11);
    for (int y = 0; y < H; ++y) for (int x = 0; x < H; ++x) {
      float dx = x - cx, dy = y - cy, u = (dx * std::cos(a) + dy * std::sin(a)) / la, v = (dy * std::cos(a) - dx * std::sin(a)) / lb;
      if (std::fabs(u) < 1 && std::fabs(v) < 1 - u * u) set(x, y);
    }
  }
  // Right half: tapering blades growing from the bottom edge.
  for (int k = 0; k < 16; ++k) {
    float bx = 128 + r.r(8, 120), top = r.r(4, 50), lean = r.r(-18, 18), w = r.r(3, 5);
    for (int y = (int)top; y < H; ++y) {
      float t = (H - y) / (H - top), cx = bx + lean * t * t, hw = w * (1 - t);
      for (int x = (int)(cx - hw); x <= (int)(cx + hw); ++x) if (x >= 128) set(x, y);
    }
  }
  return m;
}

Material mat(float r, float g, float b, float e = 0) {
  return {simd_make_float4(r, g, b, 1), simd_make_float4(e, e, e, 0)};
}
RectLight rect(V3 o, V3 u, V3 v, float e) {
  return {simd_make_float4(o, 0), simd_make_float4(u, 0), simd_make_float4(v, 0), simd_make_float4(e, e * 0.93f, e * 0.82f, 0)};
}
void probeGrid(Scene& s, V3 lo, V3 hi, float (*ground)(float, float)) {
  // 80 x 45 = 3600 = 30 x 4 x 30 probes, x fastest.
  const float layers[4] = {0.1f, 0.36f, 0.63f, 0.9f};
  for (int k = 0; k < 3600; ++k) {
    int x = k % 30, z = (k / 30) % 30, y = k / 900;
    V3 p = v3(lo.x + (hi.x - lo.x) * (x + 0.5f) / 30, 0, lo.z + (hi.z - lo.z) * (z + 0.5f) / 30);
    p.y = (ground ? ground(p.x, p.z) : 0) + lo.y + (hi.y - lo.y) * layers[y];
    s.probes.push_back(simd_make_float4(p, 0));
  }
}
void finish(Scene& s) {
  s.mask = makeMask();
  for (auto& m : s.meshes) s.hasAlpha |= !m.prim[1].empty();
}

float terrainH(float x, float z) {
  return 2.2f * std::sin(x * 0.055f + 0.6f) * std::cos(z * 0.048f) + 0.7f * std::sin(x * 0.17f + z * 0.11f) +
         0.12f * std::sin(x * 0.9f) * std::sin(z * 0.8f + 1);
}
}  // namespace

size_t Scene::uniqueTris() const { size_t n = 0; for (auto& m : meshes) n += m.tris(); return n; }
size_t Scene::instancedTris() const { size_t n = 0; for (auto& i : instances) n += meshes[i.mesh].tris(); return n; }
size_t Scene::instancedAlphaTris() const { size_t n = 0; for (auto& i : instances) n += meshes[i.mesh].prim[1].size(); return n; }

void setCamera(Params& p, V3 pos, V3 at, float fovY) {
  V3 f = simd_normalize(at - pos), r = simd_normalize(simd_cross(f, v3(0, 1, 0))), u = simd_cross(r, f);
  float t = std::tan(fovY * kPi / 360);
  p.camPos = simd_make_float4(pos, 1); p.camF = simd_make_float4(f, 0);
  p.camU = simd_make_float4(u * t, 0); p.camR = simd_make_float4(r * (t * 16.f / 9.f), 0);
}

Mesh makeNoisySphere(uint32_t nu, uint32_t nv, float noise, float phase, uint32_t material) {
  Mesh m; m.name = "noisy_sphere";
  patch(m, (int)nu, (int)nv, material, [&](float u, float v) {
    float a = -u * 2 * kPi, b = v * kPi;
    V3 d = v3(std::sin(b) * std::cos(a), -std::cos(b), std::sin(b) * std::sin(a));
    float n = std::sin(d.x * 5 + phase) * std::sin(d.y * 6 + 1 + phase) + 0.5f * std::sin(d.z * 11 + d.x * 7 + phase);
    return d * (1 + noise * n);
  });
  return m;
}

Mesh makeTree(uint32_t seed, uint32_t leaves, uint32_t bark, uint32_t leaf) {
  Mesh m; m.name = "tree" + std::to_string(seed);
  Rng r(seed);
  V3 top = v3(r.r(-0.3f, 0.3f), 4.2f, r.r(-0.3f, 0.3f));
  tube(m, v3(0, -0.3f, 0), top, 0.22f, 0.08f, 16, 10, bark);
  std::vector<V3> tips{top + v3(0, 0.6f, 0)};
  for (int i = 0; i < 14; ++i) {
    float t = r.r(0.4f, 0.95f), a = i * 2.4f, l = r.r(1.2f, 2.1f) * (1.3f - t * 0.5f);
    V3 b = top * t, e = b + v3(std::cos(a) * l, l * r.r(0.25f, 0.7f), std::sin(a) * l);
    tube(m, b, e, 0.06f, 0.02f, 8, 4, bark);
    tips.push_back(e); tips.push_back((b + e) * 0.5f);
  }
  for (uint32_t i = 0; i < leaves; ++i) {
    V3 c = tips[i % tips.size()] + randDir(r) * (0.95f * std::cbrt(r.u()));
    V3 u = randDir(r), w = simd_normalize(simd_cross(u, randDir(r)));
    float s = r.r(0.2f, 0.34f);
    card(m, c - (u + w) * (s * 0.5f), u * s, w * s, leaf, 0);
  }
  return m;
}

Scene makeCornell() {
  Scene s; s.name = "cornell";
  s.materials = {mat(.73f, .73f, .73f), mat(.65f, .05f, .05f), mat(.12f, .45f, .15f), mat(.8f, .8f, .8f, 14)};
  Mesh room; room.name = "room";
  quad(room, v3(-1, 0, -1), v3(0, 0, 2), v3(2, 0, 0), 0);
  quad(room, v3(-1, 2, -1), v3(2, 0, 0), v3(0, 0, 2), 0);
  quad(room, v3(-1, 0, -1), v3(2, 0, 0), v3(0, 2, 0), 0);
  quad(room, v3(-1, 0, 1), v3(0, 0, -2), v3(0, 2, 0), 1);
  quad(room, v3(1, 0, -1), v3(0, 0, 2), v3(0, 2, 0), 2);
  quad(room, v3(-.25f, 1.995f, -.25f), v3(.5f, 0, 0), v3(0, 0, .5f), 3);
  Mesh tall; tall.name = "tall"; box(tall, v3(0, .6f, 0), v3(.3f, .6f, .3f), 0);
  Mesh low; low.name = "short"; box(low, v3(0, .3f, 0), v3(.3f, .3f, .3f), 0);
  s.meshes = {room, tall, low};
  s.instances = {{0, xform(v3(0, 0, 0))}, {1, xform(v3(-.35f, 0, -.35f), .3f)}, {2, xform(v3(.35f, 0, .3f), -.3f)}};
  setCamera(s.params, v3(0, 1, .98f), v3(0, .92f, -1), 62);
  s.params.lights[0] = rect(v3(-.25f, 1.994f, -.25f), v3(.5f, 0, 0), v3(0, 0, .5f), 14);
  s.params.numLights = 1; s.params.aoRadius = .25f; s.params.eps = 1e-4f; s.params.tmaxScene = 100;
  probeGrid(s, v3(-1, 0, -1), v3(1, 2, 1), nullptr);
  finish(s); return s;
}

Scene makeInterior() {
  Scene s; s.name = "interior";
  enum { WALL, FLOOR, WOOD, DARK, CLOTH, CURTAIN, CERAMIC, METAL, LEAF, LAMP, RUG, B0, B1, B2, B3 };
  s.materials = {mat(.78f, .75f, .7f), mat(.42f, .27f, .16f), mat(.5f, .33f, .2f), mat(.12f, .1f, .09f), mat(.25f, .33f, .45f),
                 mat(.6f, .2f, .16f), mat(.75f, .74f, .7f), mat(.55f, .5f, .4f), mat(.15f, .4f, .1f), mat(.9f, .85f, .75f, 9),
                 mat(.5f, .2f, .15f), mat(.6f, .15f, .1f), mat(.1f, .25f, .5f), mat(.7f, .6f, .2f), mat(.15f, .4f, .25f)};
  const float X = 5, H = 3, Z = 3.5f;
  auto add = [&](Mesh m, const char* n) { m.name = n; s.meshes.push_back(std::move(m)); return (uint32_t)s.meshes.size() - 1; };
  auto put = [&](uint32_t m, V3 p, float yaw = 0, float sc = 1) { s.instances.push_back({m, xform(p, yaw, sc)}); };
  Rng r(11);

  Mesh m; box(m, v3(0, H / 2, 0), v3(X, H / 2, Z), WALL);
  put(add(m, "room"), v3(0, 0, 0));
  m = {}; box(m, v3(0, .005f, 0), v3(.07f, .005f, .6f), FLOOR); uint32_t plank = add(m, "plank");
  for (int i = 0; i < 70; ++i) for (int j = 0; j < 6; ++j)
    if (float z = -Z + .3f + j * 1.21f + (i % 2) * .5f; z < Z + .5f) put(plank, v3(-X + .08f + i * .143f, 0, z));
  m = {}; box(m, v3(0, -.03f, 0), v3(.6f, .03f, .3f), LAMP); uint32_t panel = add(m, "light_panel");
  int nl = 0;
  for (float x : {-2.5f, 2.5f}) for (float z : {-1.7f, 1.7f}) {
    put(panel, v3(x, H - .001f, z));
    s.params.lights[nl++] = rect(v3(x - .6f, H - .062f, z - .3f), v3(1.2f, 0, 0), v3(0, 0, .6f), 9);
  }
  s.params.numLights = 4;

  m = {}; patch(m, 120, 24, CURTAIN, [&](float u, float v) {
    return v3((u - .5f) * 1.6f, 2.7f * v + .05f, .07f * std::sin(u * 50) * (1.2f - .4f * v)); });
  uint32_t curtain = add(m, "curtain");
  for (float x : {-3.2f, -1.f, 1.2f, 3.4f}) put(curtain, v3(x, 0, -Z + .15f));

  m = {}; roundedBox(m, v3(0, .25f, 0), v3(1, .18f, .42f), .08f, 10, CLOTH); roundedBox(m, v3(0, .62f, -.36f), v3(1, .32f, .12f), .1f, 10, CLOTH);
  for (float x : {-1.05f, 1.05f}) roundedBox(m, v3(x, .4f, 0), v3(.12f, .32f, .45f), .09f, 10, CLOTH);
  for (float x : {-.5f, .5f}) roundedBox(m, v3(x, .5f, .04f), v3(.46f, .09f, .36f), .08f, 10, CLOTH);
  uint32_t sofa = add(m, "sofa");
  put(sofa, v3(-2.6f, 0, -2.2f)); put(sofa, v3(-4.2f, 0, .2f), kPi / 2); put(sofa, v3(-1, 0, .3f), -kPi / 2);

  m = {}; roundedBox(m, v3(0, .45f, 0), v3(.22f, .025f, .22f), .02f, 10, WOOD); roundedBox(m, v3(0, .78f, -.2f), v3(.2f, .1f, .015f), .012f, 10, WOOD);
  for (float x : {-.18f, .18f}) for (float z : {-.18f, .18f}) tube(m, v3(x, 0, z), v3(x, z < 0 ? .9f : .44f, z), .016f, .02f, 14, 5, WOOD);
  uint32_t chair = add(m, "chair");
  m = {}; roundedBox(m, v3(0, .73f, 0), v3(1.1f, .03f, .5f), .02f, 10, WOOD);
  for (float x : {-.95f, .95f}) for (float z : {-.4f, .4f}) lathe(m, v3(x, 0, z), 20, 14, WOOD, [](float v) {
    return simd_make_float2(.035f + .015f * std::sin(v * 14), v * .72f); });
  uint32_t table = add(m, "table");
  for (float z : {-1.4f, 1.3f}) {
    put(table, v3(2.4f, 0, z));
    for (int i = 0; i < 3; ++i) { put(chair, v3(1.7f + i * .7f, 0, z + .65f), kPi + r.r(-.2f, .2f)); put(chair, v3(1.7f + i * .7f, 0, z - .65f), r.r(-.2f, .2f)); }
  }
  put(table, v3(-2.6f, 0, .2f), kPi / 2, .62f);

  m = {}; for (float x : {-.6f, .6f}) box(m, v3(x, 1.05f, 0), v3(.02f, 1.05f, .16f), DARK);
  for (int i = 0; i < 6; ++i) box(m, v3(0, .05f + i * .4f, 0), v3(.6f, .015f, .16f), DARK);
  box(m, v3(0, 1.05f, -.155f), v3(.6f, 1.05f, .005f), DARK);
  uint32_t shelf = add(m, "shelf"); uint32_t book[4];
  for (int i = 0; i < 4; ++i) { m = {}; roundedBox(m, v3(0, .13f + .01f * i, 0), v3(.014f + .004f * i, .13f + .01f * i, .1f), .004f, 4, B0 + i); book[i] = add(m, "book"); }
  auto shelfAt = [&](V3 p, float yaw) {
    put(shelf, p, yaw);
    for (int k = 0; k < 5; ++k) for (float x = -.55f; x < .5f;) {
      int b = std::min(3, (int)(r.u() * 4)); float w = .034f + .008f * b;
      V3 l = v3(x + w / 2, .066f + k * .4f, .02f + r.r(-.02f, .02f));
      put(book[b], p + v3(l.x * std::cos(yaw) + l.z * std::sin(yaw), l.y, -l.x * std::sin(yaw) + l.z * std::cos(yaw)), yaw + r.r(-.03f, .03f));
      x += w + (r.u() < .12f ? .12f : .002f);
    }
  };
  shelfAt(v3(4.8f, 0, 0), -kPi / 2); shelfAt(v3(-4.8f, 0, 2.3f), kPi / 2); shelfAt(v3(-4.8f, 0, -1.9f), kPi / 2);

  m = {}; lathe(m, v3(0, 0, 0), 48, 28, CERAMIC, [](float v) { return simd_make_float2(.02f + .07f * std::sin(v * 2.6f + .3f) + .015f * std::sin(v * 11), v * .3f); });
  uint32_t vase = add(m, "vase");
  for (int i = 0; i < 3; ++i) { put(vase, v3(1.7f + i * .65f, .76f, -1.4f + r.r(-.2f, .2f)), 0, r.r(.6f, 1.1f)); put(vase, v3(1.6f + i * .7f, .76f, 1.3f + r.r(-.2f, .2f)), 0, r.r(.6f, 1.1f)); }
  put(vase, v3(-2.6f, .47f, .1f)); put(vase, v3(-2.6f, .47f, .5f), 0, .7f);
  m = {}; lathe(m, v3(0, 0, 0), 32, 6, METAL, [](float v) { return simd_make_float2(.16f * (1 - v) + .012f, .03f * v); });
  tube(m, v3(0, 0, 0), v3(0, 1.5f, 0), .012f, .012f, 12, 4, METAL);
  lathe(m, v3(0, 1.4f, 0), 48, 10, CERAMIC, [](float v) { return simd_make_float2(.22f - .1f * v, .3f * v); });
  uint32_t lamp = add(m, "lamp");
  for (V3 p : {v3(-4.4f, 0, -3), v3(.2f, 0, -2.9f), v3(4.5f, 0, -3), v3(1.2f, 0, 3.1f)}) put(lamp, p);
  m = {}; patch(m, 70, 50, RUG, [&](float u, float v) { return v3((u - .5f) * 2.6f, .022f + .008f * std::sin(u * 90) * std::sin(v * 70), (v - .5f) * -2.f); });
  put(add(m, "rug"), v3(-2.6f, 0, .1f));

  m = {}; lathe(m, v3(0, 0, 0), 32, 8, CERAMIC, [](float v) { return simd_make_float2(.14f + .05f * v, .3f * v); });
  for (int i = 0; i < 420; ++i) {        // potted plant with alpha-tested leaves
    V3 c = v3(0, .85f, 0) + randDir(r) * (.42f * std::cbrt(r.u())), u = randDir(r), w = simd_normalize(simd_cross(u, randDir(r)));
    card(m, c - (u + w) * .07f, u * .15f, w * .15f, LEAF, 0);
  }
  for (int i = 0; i < 8; ++i) tube(m, v3(0, .2f, 0), v3(.2f * std::cos(i * .8f), .9f, .2f * std::sin(i * .8f)), .012f, .005f, 6, 3, WOOD);
  uint32_t plant = add(m, "plant");
  for (V3 p : {v3(-4.5f, 0, -.9f), v3(-.2f, 0, -2.4f), v3(3.7f, 0, -2.9f), v3(.4f, 0, 3), v3(-3.6f, 0, 3), v3(4.4f, 0, 1.6f)}) put(plant, p, r.r(0, 6), r.r(.8f, 1.3f));

  setCamera(s.params, v3(4.5f, 1.75f, 3.2f), v3(-1.6f, .7f, -1.3f), 58);
  s.params.aoRadius = .5f; s.params.eps = 5e-4f; s.params.tmaxScene = 100;
  probeGrid(s, v3(-X, 0, -Z), v3(X, H, Z), nullptr);
  finish(s); return s;
}

Scene makeOutdoor() {
  Scene s; s.name = "outdoor";
  enum { GROUND, BARK, LEAF1, LEAF2, GRASS, ROCK, PLASTER, ROOF };
  s.materials = {mat(.26f, .22f, .13f), mat(.25f, .17f, .11f), mat(.16f, .34f, .08f), mat(.3f, .36f, .09f), mat(.24f, .4f, .1f),
                 mat(.42f, .4f, .37f), mat(.72f, .66f, .55f), mat(.48f, .2f, .13f)};
  auto add = [&](Mesh m, const char* n) { m.name = n; s.meshes.push_back(std::move(m)); return (uint32_t)s.meshes.size() - 1; };
  Rng r(21);
  const float R = 60;
  Mesh m; patch(m, 256, 256, GROUND, [&](float u, float v) { float x = (u * 2 - 1) * R, z = -(v * 2 - 1) * R; return v3(x, terrainH(x, z), z); });
  s.instances.push_back({add(m, "terrain"), xform(v3(0, 0, 0))});

  uint32_t tree[3] = {add(makeTree(1, 4600, BARK, LEAF1), "tree_a"), add(makeTree(2, 3800, BARK, LEAF2), "tree_b"), add(makeTree(3, 5200, BARK, LEAF1), "tree_c")};
  uint32_t rock[2] = {add(makeNoisySphere(32, 20, .13f, .5f, ROCK), "rock_a"), add(makeNoisySphere(32, 20, .2f, 2.f, ROCK), "rock_b")};
  uint32_t grass[2];
  for (auto& g : grass) {
    m = {}; for (int i = 0; i < 14; ++i) {
      float a = r.r(0, kPi), w = r.r(.35f, .5f), h = r.r(.25f, .5f); V3 u = v3(std::cos(a), 0, std::sin(a)) * w;
      V3 c = v3(r.r(-.35f, .35f), -.03f, r.r(-.35f, .35f));
      card(m, c - u * .5f, u, v3(r.r(-.1f, .1f), h, r.r(-.1f, .1f)), GRASS, 1);
    }
    g = add(m, "grass");
  }
  m = {}; box(m, v3(0, 1.4f, 0), v3(2.6f, 1.9f, 2), PLASTER);
  for (int i = 0; i < 2; ++i) { float d = i ? 1.f : -1.f;
    uint32_t b = (uint32_t)m.pos.size();
    m.pos.insert(m.pos.end(), {v3(-2.9f, 3.1f, d * 2.4f), v3(2.9f, 3.1f, d * 2.4f), v3(2.9f, 5, 0), v3(-2.9f, 5, 0)});
    tri(m, b, b + 1, b + 2, ROOF); tri(m, b, b + 2, b + 3, ROOF); }
  for (float x : {-2.6f, 2.6f}) { uint32_t b = (uint32_t)m.pos.size();
    m.pos.insert(m.pos.end(), {v3(x, 3.3f, -2), v3(x, 3.3f, 2), v3(x, 5, 0)}); tri(m, b, b + 1, b + 2, PLASTER); }
  uint32_t house = add(m, "house");

  const V3 cam = v3(0, terrainH(0, 26) + 1.8f, 26);
  auto clearOf = [&](float x, float z, float d) { return std::hypot(x - cam.x, z - cam.z) > d; };
  std::vector<simd_float2> hp{simd_make_float2(-7, 6), simd_make_float2(8, 2), simd_make_float2(-14, -12), simd_make_float2(13, -16), simd_make_float2(0, -26), simd_make_float2(28, 8), simd_make_float2(-28, 0)};
  for (auto h : hp) s.instances.push_back({house, xform(v3(h.x, terrainH(h.x, h.y), h.y), r.r(0, 3))});
  auto nearHouse = [&](float x, float z, float d) { for (auto h : hp) if (std::hypot(x - h.x, z - h.y) < d) return true; return false; };
  auto scatter = [&](int n, float ext, float clear, float hd, auto place) {
    for (int i = 0; i < n;) { float x = r.r(-ext, ext), z = r.r(-ext, ext); if (!clearOf(x, z, clear) || nearHouse(x, z, hd)) continue; place(x, z); ++i; }
  };
  scatter(270, 56, 6, 4.5f, [&](float x, float z) { s.instances.push_back({tree[(int)(r.u() * 2.999f)], xform(v3(x, terrainH(x, z), z), r.r(0, 6.28f), r.r(.75f, 1.5f))}); });
  scatter(320, 56, 3, 3, [&](float x, float z) { s.instances.push_back({rock[(int)(r.u() * 1.999f)], xform(v3(x, terrainH(x, z) + .05f, z), r.r(0, 6.28f), r.r(.12f, .7f))}); });
  scatter(9000, 38, 1.2f, 2.8f, [&](float x, float z) { s.instances.push_back({grass[(int)(r.u() * 1.999f)], xform(v3(x, terrainH(x, z), z), r.r(0, 6.28f), r.r(.7f, 1.4f))}); });

  setCamera(s.params, cam, v3(0, terrainH(0, 10) + 1.2f, 10), 55);
  s.params.numLights = 0;
  s.params.sunDir = simd_make_float4(simd_normalize(v3(.55f, .75f, .4f)), 0);
  s.params.sunColor = simd_make_float4(5, 4.6f, 3.9f, 0); s.params.skyColor = simd_make_float4(.6f, .8f, 1.15f, 0);
  s.params.aoRadius = 1; s.params.eps = 2e-3f; s.params.tmaxScene = 500;
  probeGrid(s, v3(-40, .3f, -40), v3(40, 8, 40), terrainH);
  finish(s); return s;
}
