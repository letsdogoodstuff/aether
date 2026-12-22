#include "bench.h"
#include "cpu_ref.h"
#import <CoreGraphics/CoreGraphics.h>
#import <ImageIO/ImageIO.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#include <algorithm>
#include <libproc.h>
#include <chrono>
#include <cmath>
#include <numeric>
#include <random>
#include <thread>

using Scenes = std::vector<std::unique_ptr<GpuScene>>;
using Enc = id<MTLComputeCommandEncoder>;

static double pct(std::vector<double> v, double p) {   // nearest rank
  if (v.empty()) return 0; std::sort(v.begin(), v.end());
  return v[std::min(v.size() - 1, (size_t)std::max(0.0, std::ceil(p * v.size()) - 1))];
}
static double median(const std::vector<double>& v) { return pct(v, .5); }
static double footprintMB() { rusage_info_v4 u{}; proc_pid_rusage(getpid(), RUSAGE_INFO_V4, (rusage_info_t*)&u); return u.ri_phys_footprint / 1e6; }
static double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
static bool isAny(Workload w) { return w == W_SHADOW || w == W_AO; }
static const char* wlName(const Config& c) {
  if (c.combined) return "gi_combined";
  switch (c.wl) { case W_PRIMARY: return "primary"; case W_DIFFUSE: return "diffuse"; case W_SHADOW: return "shadow"; case W_AO: return "ao";
    case W_REFLECT: return c.rough < .2f ? "reflect_r0.1" : "reflect_r0.4"; case W_DIFFUSE_TILE: return "diffuse_same_random_per_8x8";
    case W_SCREEN_PROBE: return "screen_probe_8x8oct"; default: return "world_probe_16x16oct"; }
}
static const char* apiName(uint32_t a) { return a ? "intersection_query" : "intersector"; }
static const char* alphaName(uint32_t a) { return a == 0 ? "forced_opaque" : a == 1 ? "alpha_test" : "accept_all_candidates"; }
static const char* orderName(Order o) { return o == O_NATURAL ? "natural" : o == O_DIRMAJOR ? "direction_major" : "shuffled"; }

static Target makeTarget(Gpu& g, uint32_t w, uint32_t h) {
  size_t n = (size_t)w * h;
  std::vector<uint32_t> p(n); std::iota(p.begin(), p.end(), 0u); std::shuffle(p.begin(), p.end(), std::mt19937(3));
  return {w, h, g.buffer(n * sizeof(RayRec)), g.buffer(n * sizeof(HitRec)), g.buffer(n * sizeof(GSample)), g.buffer(n * 4, p.data()), g.buffer(n * 16), g.buffer(n * 16)};
}
static Params paramsFor(const GpuScene& s, const Config& c, uint32_t seed) {
  Params p = s.scene.params; p.width = c.w; p.height = c.h; p.seed = seed; p.workload = c.wl; p.order = c.order; p.roughness = c.rough; p.frame = 0; return p;
}
static void bindAs(Enc e, Gpu& g, const Pipe& p, const AccelSet& a) {
  [e setComputePipelineState:p.pso];
  [e setAccelerationStructure:a.tlas atBufferIndex:3];
  for (id<MTLAccelerationStructure> b in a.blas) [e useResource:b usage:MTLResourceUsageRead];
  [e useResource:g.mask usage:MTLResourceUsageRead];
  if (p.ift) { [p.ift setBuffer:g.alphaArgs offset:0 atIndex:0]; [e setIntersectionFunctionTable:p.ift atBufferIndex:4]; }
  [e setBuffer:g.alphaArgs offset:0 atIndex:5];
}
static void dispatch(Enc e, const Config& c) { [e dispatchThreads:MTLSizeMake(c.w, c.h, 1) threadsPerThreadgroup:MTLSizeMake(c.tgw, c.tgh, 1)]; }

static void encodeTrace(id<MTLCommandBuffer> cb, Gpu& g, GpuScene& s, Target& t, const Config& c, const Params& P, int reps, bool stats = false) {
  Enc e = [cb computeCommandEncoder];
  const AccelSet& a = s.accel(c.as);
  if (c.combined) {
    bindAs(e, g, g.pipe({"giCombined", c.api, c.alpha}), a);
    [e setBuffer:t.g offset:0 atIndex:1]; [e setBuffer:s.xforms offset:0 atIndex:2];
    [e setBuffer:s.mats offset:0 atIndex:6]; [e setBuffer:t.gi offset:0 atIndex:7];
  } else {
    bindAs(e, g, g.pipe({"traceRays", c.api, c.alpha, isAny(c.wl), stats, c.null}), a);
    [e setBuffer:t.rays offset:0 atIndex:1]; [e setBuffer:t.hits offset:0 atIndex:2];
  }
  [e setBytes:&P length:sizeof P atIndex:0];
  for (int i = 0; i < reps; ++i) dispatch(e, c);
  [e endEncoding];
}
static void prepare(Gpu& g, GpuScene& s, Target& t, const Config& c, const Params& P) {
  g.setMask(s.scene);
  Config full; full.w = c.w; full.h = c.h;
  g.run([&](id<MTLCommandBuffer> cb) {
    Enc e = [cb computeCommandEncoder];
    bindAs(e, g, g.pipe({"gbuffer", 0, 1}), s.accel(c.as));
    [e setBytes:&P length:sizeof P atIndex:0]; [e setBuffer:t.g offset:0 atIndex:1]; [e setBuffer:s.xforms offset:0 atIndex:2];
    dispatch(e, full);
    [e setComputePipelineState:g.pipe({"raygen"}).pso];
    [e setBuffer:t.rays offset:0 atIndex:1]; [e setBuffer:t.g offset:0 atIndex:2]; [e setBuffer:t.perm offset:0 atIndex:3]; [e setBuffer:s.probes offset:0 atIndex:4];
    dispatch(e, full); [e endEncoding];
  });
}
static void consume(Target& t, Config& c) {
  size_t n = (size_t)c.w * c.h; c.active = c.hit = 0; double sum = 0;
  if (c.combined) { auto* p = (const simd_float4*)t.gi.contents; for (size_t i = 0; i < n; ++i) { c.active += (uint64_t)p[i].w; sum += p[i].x; } c.meanT = sum / n; return; }
  auto* r = (const RayRec*)t.rays.contents; auto* h = (const HitRec*)t.hits.contents;
  for (size_t i = 0; i < n; ++i) if (r[i].tmax > 0) { c.active++; if (h[i].t >= 0) { c.hit++; sum += h[i].t; } }
  c.meanT = c.hit ? sum / c.hit : 0;
}

static NSMutableDictionary* toJson(const Config& c, const Scenes& sc) {
  double md = median(c.ms), p95 = pct(c.ms, .95);
  NSMutableArray* rm = [NSMutableArray new]; for (double d : c.roundMedian) [rm addObject:@(d)];
  return [@{ @"kind" : @(c.kind.c_str()), @"scene" : @(sc[c.scene]->scene.name.c_str()), @"width" : @(c.w), @"height" : @(c.h),
    @"workload" : @(wlName(c)), @"order" : @(orderName(c.order)), @"api" : @(apiName(c.api)), @"alpha_mode" : @(alphaName(c.alpha)),
    @"null_trace" : @(c.null), @"accel" : @(name(c.as)), @"threadgroup" : [NSString stringWithFormat:@"%ux%u", c.tgw, c.tgh],
    @"dispatches_per_command_buffer" : @(c.reps), @"samples" : @(c.ms.size()), @"rays" : @(c.active), @"hits" : @(c.hit), @"mean_t_or_luma" : @(c.meanT),
    @"median_ms" : @(md), @"p95_ms" : @(p95), @"min_ms" : @(pct(c.ms, 0)), @"round_medians_ms" : rm,
    @"mrays_per_s" : @(c.active / md / 1e3), @"rays_per_ms" : @(c.active / md), @"rays_per_ms_at_p95" : @(c.active / p95) } mutableCopy];
}

static void measure(Gpu& g, Scenes& sc, std::map<uint32_t, Target>& tg, Config& c, uint32_t seed, int samples) {
  GpuScene& s = *sc[c.scene]; Target& t = tg.at(c.w); Params P = paramsFor(s, c, seed);
  prepare(g, s, t, c, P);
  auto once = [&](int reps) { return g.run([&](id<MTLCommandBuffer> cb) { encodeTrace(cb, g, s, t, c, P, reps); }) / reps; };
  once(1); double est = once(2);
  c.reps = std::clamp((int)std::ceil(8.0 / est), 1, 64);        // at least about 8 ms of GPU work per sample
  once(c.reps); once(c.reps);
  std::vector<double> v; for (int i = 0; i < samples; ++i) v.push_back(once(c.reps));
  c.ms.insert(c.ms.end(), v.begin(), v.end()); c.roundMedian.push_back(median(v));
  consume(t, c);
}

NSMutableDictionary* benchTrace(Gpu& g, Scenes& sc, const Options& o) {
  std::map<uint32_t, Target> tg; tg.emplace(1280, makeTarget(g, 1280, 720)); tg.emplace(1920, makeTarget(g, 1920, 1080));
  std::vector<Config> cs;
  for (int s = 0; s < (int)sc.size(); ++s) {
    Config b; b.scene = s; const bool al = sc[s]->scene.hasAlpha;
    for (uint32_t w : {1280u, 1920u}) {
      b.w = w; b.h = w * 9 / 16;
      struct WL { Workload w; float r; };
      for (WL wl : {WL{W_PRIMARY, 0}, {W_DIFFUSE, 0}, {W_REFLECT, .1f}, {W_REFLECT, .4f}, {W_SHADOW, 0}, {W_AO, 0}})
        for (uint32_t api : {0u, 1u}) for (uint32_t am : {0u, 1u, 2u}) {
          if (!al && am) continue;
          Config c = b; c.wl = wl.w; c.rough = wl.r; c.api = api; c.alpha = am; cs.push_back(c);
        }
      { Config c = b; c.null = true; c.kind = "null_baseline"; c.alpha = 0; cs.push_back(c); }
      for (uint32_t api : {0u, 1u}) for (uint32_t am : {0u, 1u}) { if (!al && am) continue; Config c = b; c.kind = "combined"; c.combined = true; c.api = api; c.alpha = am; cs.push_back(c); }
    }
    b.w = 1280; b.h = 720; b.alpha = al ? 1 : 0; b.kind = "coherence";
    for (uint32_t api : {0u, 1u}) {
      struct WO { Workload w; Order o; };
      for (WO q : {WO{W_DIFFUSE, O_NATURAL}, {W_DIFFUSE, O_SHUFFLE}, {W_DIFFUSE_TILE, O_NATURAL}, {W_SCREEN_PROBE, O_NATURAL}, {W_SCREEN_PROBE, O_DIRMAJOR},
                   {W_SCREEN_PROBE, O_SHUFFLE}, {W_WORLD_PROBE, O_NATURAL}, {W_WORLD_PROBE, O_DIRMAJOR}, {W_WORLD_PROBE, O_SHUFFLE}, {W_PRIMARY, O_NATURAL}, {W_PRIMARY, O_SHUFFLE}}) {
        Config c = b; c.wl = q.w; c.order = q.o; c.api = api; cs.push_back(c);
      }
    }
    if (s > 0) {
      b.kind = "accel_variant";
      for (auto v : {AsVariant::Default, AsVariant::Compacted, AsVariant::FastTraceCompacted, AsVariant::FastBuild, AsVariant::Refit})
        for (Workload w : {W_DIFFUSE, W_SHADOW}) { Config c = b; c.as = v; c.wl = w; cs.push_back(c); }
      b.kind = "threadgroup";
      for (auto [x, y] : {std::pair{8u, 4u}, {8u, 8u}, {16u, 8u}, {16u, 16u}, {32u, 1u}, {64u, 1u}, {32u, 32u}}) { Config c = b; c.tgw = x; c.tgh = y; cs.push_back(c); }
    }
  }
  Config sentinel; sentinel.kind = "sentinel"; sentinel.scene = 1;
  NSMutableArray* sent = [NSMutableArray new];
  std::mt19937 rng(17); std::vector<size_t> ord(cs.size()); std::iota(ord.begin(), ord.end(), 0u);
  double t0 = now();
  for (int r = 0; r < o.rounds; ++r) {
    std::shuffle(ord.begin(), ord.end(), rng);
    for (size_t k = 0; k < ord.size(); ++k) {
      if (k % 20 == 0) {
        Config c = sentinel; measure(g, sc, tg, c, 1, o.samples);   // fresh copy: samples never accumulate
        double la[3]; getloadavg(la, 3);
        [sent addObject:@{ @"t_s" : @(now() - t0), @"median_ms" : @(median(c.ms)), @"p95_ms" : @(pct(c.ms, .95)), @"loadavg1" : @(la[0]), @"thermal_state" : @(NSProcessInfo.processInfo.thermalState) }];
      }
      measure(g, sc, tg, cs[ord[k]], 100 + r, o.samples);
    }
    fprintf(stderr, "round %d/%d done, %zu configs, %.0f s, footprint %.0f MB\n", r + 1, o.rounds, cs.size(), now() - t0, footprintMB());
    if (footprintMB() > 3000) { fprintf(stderr, "FATAL: memory footprint over 3 GB\n"); exit(1); }
  }
  NSMutableArray* arr = [NSMutableArray new];
  for (auto& c : cs) [arr addObject:toJson(c, sc)];
  return [@{ @"results" : arr, @"sentinel" : sent, @"rounds" : @(o.rounds), @"samples_per_round" : @(o.samples), @"duration_s" : @(now() - t0) } mutableCopy];
}

NSMutableDictionary* benchPacing(Gpu& g, Scenes& sc) {
  // One measured dispatch per command buffer. Modes: back to back; one per 16.67 ms on an otherwise idle GPU; and one per
  // 16.67 ms directly after a separate filler command buffer, which stands in for the rest of a frame.
  struct Mode { const char* n; bool paced; double fillerMs; };
  const Mode modes[] = {{"back_to_back", false, 0}, {"paced_60hz_idle", true, 0}, {"paced_60hz_plus_4ms_filler", true, 4}, {"paced_60hz_plus_9ms_filler", true, 9}};
  std::map<uint32_t, Target> tg; tg.emplace(1280, makeTarget(g, 1280, 720)); Target& t = tg.at(1280);
  struct Row { int s; Workload w; const Mode* m; std::vector<double> ms, reps, filler; uint64_t rays; };
  std::vector<Row> rows;
  for (int s = 1; s < (int)sc.size(); ++s) for (Workload w : {W_DIFFUSE, W_SHADOW, W_AO}) for (auto& m : modes) rows.push_back({s, w, &m, {}, {}, {}, 0});
  std::mt19937 rng(23);
  for (int rep = 0; rep < 4; ++rep) {
    std::vector<size_t> ord(rows.size()); std::iota(ord.begin(), ord.end(), 0u); std::shuffle(ord.begin(), ord.end(), rng);
    for (size_t k : ord) {
      Row& r = rows[k]; Config c; c.scene = r.s; c.wl = r.w; Params P = paramsFor(*sc[r.s], c, 5); prepare(g, *sc[r.s], t, c, P);
      auto enc = [&](int n) { return [&, n](id<MTLCommandBuffer> cb) { encodeTrace(cb, g, *sc[r.s], t, c, P, n); }; };
      for (int i = 0; i < 5; ++i) g.run(enc(4));
      const int fill = r.m->fillerMs > 0 ? std::max(1, (int)std::lround(r.m->fillerMs / (g.run(enc(4)) / 4))) : 0;
      std::vector<double> v; double next = now();
      for (int i = 0; i < 150; ++i) {
        if (r.m->paced) { next = std::max(next + 1 / 60.0, now()); std::this_thread::sleep_for(std::chrono::duration<double>(std::max(0.0, next - now()))); }
        id<MTLCommandBuffer> f = nil;
        if (fill) { f = [g.queue commandBuffer]; enc(fill)(f); [f commit]; }
        double ms = g.run(enc(1));
        if (i >= 30) { v.push_back(ms); if (f) r.filler.push_back((f.GPUEndTime - f.GPUStartTime) * 1e3 / fill); }
      }
      consume(t, c); r.rays = c.active; r.reps.push_back(median(v)); r.ms.insert(r.ms.end(), v.begin(), v.end());
    }
  }
  NSMutableArray* arr = [NSMutableArray new];
  for (auto& r : rows) { Config c; c.wl = r.w; NSMutableArray* rm = [NSMutableArray new]; for (double d : r.reps) [rm addObject:@(d)];
    [arr addObject:@{ @"scene" : @(sc[r.s]->scene.name.c_str()), @"workload" : @(wlName(c)), @"mode" : @(r.m->n), @"repeat_medians_ms" : rm, @"samples" : @(r.ms.size()),
                      @"median_ms" : @(median(r.ms)), @"p95_ms" : @(pct(r.ms, .95)), @"filler_ms_per_dispatch" : @(median(r.filler)), @"rays_per_ms" : @(r.rays / median(r.ms)) }]; }
  return [@{ @"results" : arr } mutableCopy];
}

// ---- acceleration structures ----
NSMutableDictionary* benchAccel(Gpu& g, const Options& o) {
  struct Case { std::string what, shape, usage; size_t tris = 0, n = 1; std::function<double(int)> run; int reps = 1; std::vector<double> ms; NSMutableDictionary* extra; };
  std::vector<Case> cases; NSMutableArray* keep = [NSMutableArray new];
  struct U { const char* n; MTLAccelerationStructureUsage u; };
  const U us[] = {{"default", MTLAccelerationStructureUsageNone}, {"prefer_fast_build", MTLAccelerationStructureUsagePreferFastBuild},
                  {"refit", MTLAccelerationStructureUsageRefit}, {"prefer_fast_intersection", MTLAccelerationStructureUsagePreferFastIntersection}};
  // Encodes `reps` operations in separate encoders. Shared scratch and destination force them to run one after another.
  auto serial = [&g](int reps, std::function<void(id<MTLAccelerationStructureCommandEncoder>, int)> f) {
    return g.run([&](id<MTLCommandBuffer> cb) { for (int i = 0; i < reps; ++i) { auto e = [cb accelerationStructureCommandEncoder]; f(e, i); [e endEncoding]; } }) / reps; };

  struct Shape { std::string n; Mesh a, b; };
  std::vector<Shape> shapes;
  auto sph = [&](const char* n, uint32_t u, uint32_t v) { shapes.push_back({n, makeNoisySphere(u, v, .15f, 0, 0), makeNoisySphere(u, v, .15f, .4f, 0)}); };
  sph("sphere_1k", 32, 17); sph("sphere_10k", 100, 51); sph("sphere_100k", 320, 157); sph("sphere_500k", 720, 348);
  { Mesh t = makeTree(9, 5000, 0, 0), u = t; for (auto& p : u.pos) p.x += .06f * std::sin(p.y * 2 + p.z); shapes.push_back({"tree_mostly_alpha", t, u}); }
  for (auto& s : shapes) for (bool pd : {false, true}) for (auto& u : us) {
    if (pd && u.u != MTLAccelerationStructureUsageNone) continue;
    MeshBuffers ba = g.upload(s.a, pd), bb = g.upload(s.b, pd);
    auto *da = g.blasDesc(s.a, ba, u.u), *db = g.blasDesc(s.b, bb, u.u);
    MTLAccelerationStructureSizes z = [g.dev accelerationStructureSizesWithDescriptor:da];
    auto as = g.build(da); auto cp = g.compact(as);
    id<MTLBuffer> scratch = [g.dev newBufferWithLength:std::max<size_t>({(size_t)z.buildScratchBufferSize, (size_t)z.refitScratchBufferSize, 16}) options:MTLResourceStorageModePrivate];
    [keep addObject:as];
    NSMutableDictionary* x = [@{ @"primitive_data_bytes_per_tri" : @(pd ? sizeof(PrimData) : 0), @"allocated_bytes" : @(as.size), @"compacted_bytes" : @(cp.size),
      @"bytes_per_tri_compacted" : @(double(cp.size) / s.a.tris()), @"build_scratch_bytes" : @(z.buildScratchBufferSize), @"refit_scratch_bytes" : @(z.refitScratchBufferSize) } mutableCopy];
    std::string usage = std::string(u.n) + (pd ? "+primdata" : "");
    cases.push_back({"blas_build", s.n, usage, s.a.tris(), 1, [=](int r) { return serial(r, [&](id<MTLAccelerationStructureCommandEncoder> e, int) {
      [e buildAccelerationStructure:as descriptor:da scratchBuffer:scratch scratchBufferOffset:0]; }); }, 1, {}, x});
    if (u.u == MTLAccelerationStructureUsageNone)
      cases.push_back({"blas_compact_copy", s.n, usage, s.a.tris(), 1, [=](int r) { return serial(r, [&](id<MTLAccelerationStructureCommandEncoder> e, int) {
        [e copyAndCompactAccelerationStructure:as toAccelerationStructure:cp]; }); }, 1, {}, x});
    if (u.u == MTLAccelerationStructureUsageRefit) {
      auto ra = g.build(da);
      cases.push_back({"blas_refit", s.n, usage, s.a.tris(), 1, [=](int r) { return serial(r, [&](id<MTLAccelerationStructureCommandEncoder> e, int i) {
        [e refitAccelerationStructure:ra descriptor:(i & 1 ? da : db) destination:ra scratchBuffer:scratch scratchBufferOffset:0]; }); }, 1, {}, x});
    }
  }
  {  // 64 independent 10k-triangle meshes in one encoder, as with skinned characters.
    Shape& s = shapes[1]; const int N = 64;
    for (bool refit : {false, true}) for (auto& u : {us[1], us[2]}) {
      if (refit && u.u != MTLAccelerationStructureUsageRefit) continue;
      MeshBuffers ba = g.upload(s.a, false), bb = g.upload(s.b, false); auto *da = g.blasDesc(s.a, ba, u.u), *db = g.blasDesc(s.b, bb, u.u);
      MTLAccelerationStructureSizes z = [g.dev accelerationStructureSizesWithDescriptor:da];
      size_t ss = (std::max(z.buildScratchBufferSize, z.refitScratchBufferSize) + 255) & ~255ull;
      id<MTLBuffer> scratch = [g.dev newBufferWithLength:ss * N options:MTLResourceStorageModePrivate];
      NSMutableArray<id<MTLAccelerationStructure>>* all = [NSMutableArray new]; for (int i = 0; i < N; ++i) [all addObject:g.build(da)];
      cases.push_back({refit ? "blas_refit_batch64" : "blas_build_batch64", s.n, u.n, s.a.tris() * N, (size_t)N, [=](int r) { return serial(r, [&](id<MTLAccelerationStructureCommandEncoder> e, int k) {
        for (int i = 0; i < N; ++i) {
          if (refit) [e refitAccelerationStructure:all[i] descriptor:(k & 1 ? da : db) destination:all[i] scratchBuffer:scratch scratchBufferOffset:ss * i];
          else [e buildAccelerationStructure:all[i] descriptor:da scratchBuffer:scratch scratchBufferOffset:ss * i];
        } }); }, 1, {}, [NSMutableDictionary new]});
    }
  }
  NSMutableArray<id<MTLAccelerationStructure>>* inst = [NSMutableArray new];
  for (int i : {0, 1, 4}) { auto b = g.upload(shapes[i].a, false); [inst addObject:g.build(g.blasDesc(shapes[i].a, b, MTLAccelerationStructureUsageNone))]; }
  for (size_t n : {100u, 1000u, 10000u}) {
    std::mt19937 rng(4); auto rnd = [&](float a, float b) { return std::uniform_real_distribution<float>(a, b)(rng); };
    std::vector<Instance> a, b; float ext = 2.f * std::sqrt((float)n);
    for (size_t i = 0; i < n; ++i) {
      simd_float4x4 m = simd_matrix4x4(simd_quaternion(rnd(0, 6.28f), simd_make_float3(0, 1, 0)));
      float s = rnd(.4f, 1.2f); for (int c = 0; c < 3; ++c) m.columns[c] *= s;
      m.columns[3] = simd_make_float4(rnd(-ext, ext), rnd(0, 4), rnd(-ext, ext), 1); a.push_back({(uint32_t)(i % 3), m});
      m.columns[3].x += rnd(-.2f, .2f); b.push_back({(uint32_t)(i % 3), m});
    }
    id<MTLBuffer> ia = makeInstanceDescs(g, a), ib = makeInstanceDescs(g, b);
    for (auto& u : us) {
      auto *da = g.tlasDesc(ia, n, inst, u.u), *db = g.tlasDesc(ib, n, inst, u.u);
      MTLAccelerationStructureSizes z = [g.dev accelerationStructureSizesWithDescriptor:da]; auto as = g.build(da);
      id<MTLBuffer> scratch = [g.dev newBufferWithLength:std::max<size_t>({(size_t)z.buildScratchBufferSize, (size_t)z.refitScratchBufferSize, 16}) options:MTLResourceStorageModePrivate];
      NSMutableDictionary* x = [@{ @"allocated_bytes" : @(as.size), @"build_scratch_bytes" : @(z.buildScratchBufferSize), @"refit_scratch_bytes" : @(z.refitScratchBufferSize), @"instance_descriptor_bytes" : @(ia.length) } mutableCopy];
      std::string sh = "instances_" + std::to_string(n);
      cases.push_back({"tlas_build", sh, u.n, 0, n, [=](int r) { return serial(r, [&](id<MTLAccelerationStructureCommandEncoder> e, int i) {
        [e buildAccelerationStructure:as descriptor:(i & 1 ? da : db) scratchBuffer:scratch scratchBufferOffset:0]; }); }, 1, {}, x});
      if (u.u == MTLAccelerationStructureUsageRefit) { auto ra = g.build(da);
        cases.push_back({"tlas_refit", sh, u.n, 0, n, [=](int r) { return serial(r, [&](id<MTLAccelerationStructureCommandEncoder> e, int i) {
          [e refitAccelerationStructure:ra descriptor:(i & 1 ? da : db) destination:ra scratchBuffer:scratch scratchBufferOffset:0]; }); }, 1, {}, x}); }
    }
  }
  std::mt19937 rng(8);
  for (int r = 0; r < o.rounds; ++r) {
    std::vector<size_t> ord(cases.size()); std::iota(ord.begin(), ord.end(), 0u); std::shuffle(ord.begin(), ord.end(), rng);
    for (size_t k : ord) { auto& c = cases[k]; c.run(1); double e = c.run(2); c.reps = std::clamp((int)std::ceil(6 / e), 1, 64) & ~1; c.reps = std::max(c.reps, 1); c.run(c.reps);
      for (int i = 0; i < 8; ++i) c.ms.push_back(c.run(c.reps)); }
  }
  NSMutableArray* arr = [NSMutableArray new];
  for (auto& c : cases) {
    NSMutableDictionary* d = [c.extra mutableCopy]; double m = median(c.ms);
    [d addEntriesFromDictionary:@{ @"op" : @(c.what.c_str()), @"shape" : @(c.shape.c_str()), @"usage" : @(c.usage.c_str()), @"triangles" : @(c.tris), @"count" : @(c.n), @"ops_per_command_buffer" : @(c.reps),
      @"samples" : @(c.ms.size()), @"median_ms" : @(m), @"p95_ms" : @(pct(c.ms, .95)), @"mtris_per_s" : @(c.tris / m / 1e3) }];
    [arr addObject:d];
  }
  return [@{ @"results" : arr } mutableCopy];
}

// ---- correctness ----
NSMutableDictionary* verify(Gpu& g, Scenes& sc) {
  Target t = makeTarget(g, 1280, 720); NSMutableArray* arr = [NSMutableArray new]; const size_t N = 1280 * 720;
  for (int s = 0; s < (int)sc.size(); ++s) {
    CpuTracer cpu(sc[s]->scene); std::mt19937 rng(s + 1);
    struct WL { Workload w; float r; };
    for (WL wl : {WL{W_PRIMARY, 0}, {W_DIFFUSE, 0}, {W_REFLECT, .1f}, {W_REFLECT, .4f}, {W_SHADOW, 0}, {W_AO, 0}, {W_SCREEN_PROBE, 0}, {W_WORLD_PROBE, 0}}) for (uint32_t am : {0u, 1u}) {
      if (am && !sc[s]->scene.hasAlpha) continue;
      Config c; c.scene = s; c.wl = wl.w; c.rough = wl.r; c.alpha = am; Params P = paramsFor(*sc[s], c, 77);
      prepare(g, *sc[s], t, c, P);
      std::vector<HitRec> h[2];
      for (uint32_t api : {0u, 1u}) { c.api = api; g.run([&](id<MTLCommandBuffer> cb) { encodeTrace(cb, g, *sc[s], t, c, P, 1); });
        auto* p = (const HitRec*)t.hits.contents; h[api].assign(p, p + N); }
      consume(t, c);
      double cand = 0, candMax = 0;
      if (am) { c.api = 1; g.run([&](id<MTLCommandBuffer> cb) { encodeTrace(cb, g, *sc[s], t, c, P, 1, true); });
        auto* p = (const HitRec*)t.hits.contents; auto* r = (const RayRec*)t.rays.contents;
        for (size_t i = 0; i < N; ++i) if (r[i].tmax > 0) { cand += p[i].id; candMax = std::max(candMax, (double)p[i].id); } }
      auto* rays = (const RayRec*)t.rays.contents; const bool any = isAny(wl.w);
      size_t apiVis = 0, apiId = 0;
      for (size_t i = 0; i < N; ++i) if (rays[i].tmax > 0) { bool a = h[0][i].t >= 0, b = h[1][i].t >= 0; apiVis += a != b; if (a && b && !any) apiId += h[0][i].id != h[1][i].id; }
      size_t n = 0, vis = 0, tBad = 0, idDiff = 0, bf = 0, bfBad = 0; double maxRel = 0;
      std::vector<double> rel;
      while (n < 4096) {
        size_t i = rng() % N; if (rays[i].tmax <= 0) continue;
        CpuHit q = cpu.trace(rays[i], am); const HitRec& m = h[0][i];
        if (bf < (s == 2 ? 24 : 100)) { CpuHit z = cpu.bruteForce(rays[i], am); bf++; bfBad += (z.t >= 0) != (q.t >= 0) || std::fabs(z.t - q.t) > 1e-9; }
        n++;
        if ((q.t >= 0) != (m.t >= 0)) { vis++; continue; }
        if (q.t < 0 || any) continue;
        double e = std::fabs(q.t - m.t); rel.push_back(e / std::max(q.t, 1e-3));
        if (e > 1e-3 * std::max(q.t, .05)) tBad++; else { maxRel = std::max(maxRel, rel.back()); idDiff += q.id != m.id; }
      }
      NSDictionary* d = @{ @"scene" : @(sc[s]->scene.name.c_str()), @"workload" : @(wlName(c)), @"alpha_mode" : @(alphaName(am)), @"cpu_rays" : @(n), @"cpu_hit_miss_disagree" : @(vis),
        @"cpu_distance_disagree" : @(tBad), @"cpu_same_distance_other_triangle" : @(idDiff), @"median_relative_t_error" : @(median(rel)), @"cpu_bvh_vs_brute_rays" : @(bf), @"cpu_bvh_vs_brute_disagree" : @(bfBad),
        @"active_rays" : @(c.active), @"hit_fraction" : @(double(c.hit) / c.active), @"mean_hit_t" : @(c.meanT), @"api_hit_miss_disagree" : @(apiVis), @"api_triangle_disagree" : @(apiId),
        @"alpha_candidates_per_ray" : @(cand / c.active), @"alpha_candidates_max" : @(candMax) };
      [arr addObject:d];
      printf("%-9s %-22s %-14s cpu: hit/miss %zu, t %zu, tri %zu of %zu | brute bad %zu/%zu | api: %zu, %zu | active %llu hit %.3f t %.2f cand %.2f max %.0f\n", sc[s]->scene.name.c_str(), wlName(c), alphaName(am),
             vis, tBad, idDiff, n, bfBad, bf, apiVis, apiId, c.active, double(c.hit) / c.active, c.meanT, cand / c.active, candMax);
      fflush(stdout);
    }
  }
  return [@{ @"results" : arr } mutableCopy];
}

// ---- images ----
static void writePng(const std::string& path, const std::vector<uint8_t>& px, uint32_t w, uint32_t h) {
  CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
  CGContextRef c = CGBitmapContextCreate((void*)px.data(), w, h, 8, w * 4, cs, (CGBitmapInfo)kCGImageAlphaNoneSkipLast);
  CGImageRef im = CGBitmapContextCreateImage(c);
  CGImageDestinationRef d = CGImageDestinationCreateWithURL((__bridge CFURLRef)[NSURL fileURLWithPath:@(path.c_str())], (__bridge CFStringRef)UTTypePNG.identifier, 1, nullptr);
  CGImageDestinationAddImage(d, im, nullptr); if (!CGImageDestinationFinalize(d)) fprintf(stderr, "PNG write failed: %s\n", path.c_str());
  CFRelease(d); CGImageRelease(im); CGContextRelease(c); CGColorSpaceRelease(cs);
}
NSMutableDictionary* images(Gpu& g, Scenes& sc, const Options& o) {
  Target t = makeTarget(g, 1280, 720); NSMutableArray* arr = [NSMutableArray new]; const int spp = 256;
  for (int s = 0; s < (int)sc.size(); ++s) {
    GpuScene& S = *sc[s]; Config c; c.scene = s; Params P = paramsFor(S, c, 1); prepare(g, S, t, c, P); c.combined = true;
    for (int f = 0; f < spp; ++f) { P.frame = f; g.run([&](id<MTLCommandBuffer> cb) {
      encodeTrace(cb, g, S, t, c, P, 1);
      Enc e = [cb computeCommandEncoder]; bindAs(e, g, g.pipe({"directAccum", 0, 1}), S.accel(c.as));
      [e setBytes:&P length:sizeof P atIndex:0]; [e setBuffer:t.g offset:0 atIndex:1]; [e setBuffer:S.mats offset:0 atIndex:6];
      [e setBuffer:t.gi offset:0 atIndex:7]; [e setBuffer:t.acc offset:0 atIndex:8]; dispatch(e, c); [e endEncoding]; }); }
    auto* a = (const simd_float4*)t.acc.contents; std::vector<uint8_t> px(1280 * 720 * 4);
    for (size_t i = 0; i < 1280 * 720; ++i) for (int k = 0; k < 3; ++k) {
      float v = a[i][k] / a[i].w; v = v * (1 + v / 9) / (1 + v);
      px[i * 4 + k] = (uint8_t)std::lround(255 * std::clamp(v <= .0031308f ? 12.92f * v : 1.055f * std::pow(v, 1 / 2.4f) - .055f, 0.f, 1.f)); }
    std::string p = o.out + "/" + S.scene.name + ".png"; writePng(p, px, 1280, 720); [arr addObject:@{ @"path" : @(p.c_str()), @"spp" : @(spp), @"width" : @1280, @"height" : @720 }]; printf("wrote %s\n", p.c_str());
  }
  return [@{ @"images" : arr } mutableCopy];
}
