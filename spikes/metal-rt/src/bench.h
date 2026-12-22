#pragma once
#include "gpu.h"

struct Options { std::string out; int rounds = 5, samples = 12; };
struct Target {                       // per-resolution working buffers
  uint32_t w, h; id<MTLBuffer> rays, hits, g, perm, gi, acc;
};
struct Config {
  std::string kind = "matrix"; int scene = 0; uint32_t w = 1280, h = 720; Workload wl = W_DIFFUSE; float rough = 0;
  Order order = O_NATURAL; uint32_t api = 0, alpha = 1; bool null = false, combined = false;
  AsVariant as = AsVariant::Compacted; uint32_t tgw = 8, tgh = 8;
  std::vector<double> ms; std::vector<double> roundMedian; uint64_t active = 0, hit = 0; double meanT = 0; int reps = 0;
};

NSMutableDictionary* benchTrace(Gpu& g, std::vector<std::unique_ptr<GpuScene>>& sc, const Options& o);
NSMutableDictionary* benchPacing(Gpu& g, std::vector<std::unique_ptr<GpuScene>>& sc);
NSMutableDictionary* benchAccel(Gpu& g, const Options& o);
NSMutableDictionary* verify(Gpu& g, std::vector<std::unique_ptr<GpuScene>>& sc);
NSMutableDictionary* images(Gpu& g, std::vector<std::unique_ptr<GpuScene>>& sc, const Options& o);
