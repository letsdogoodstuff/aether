#pragma once
#import <Metal/Metal.h>
#include "scenes.h"
#include <functional>
#include <map>
#include <tuple>

enum class AsVariant { Default, Compacted, FastTraceCompacted, FastBuild, Refit };
const char* name(AsVariant v);

struct AccelSet {
  NSMutableArray<id<MTLAccelerationStructure>>* blas = nil;
  id<MTLAccelerationStructure> tlas = nil;
  size_t blasBytes = 0, blasUncompactedBytes = 0, tlasBytes = 0, maxScratch = 0;
};

struct Pipe { id<MTLComputePipelineState> pso = nil; id<MTLIntersectionFunctionTable> ift = nil; };
struct PipeKey {
  std::string kernel; uint32_t api = 0, alpha = 0; bool any = false, stats = false, null = false;
  auto operator<=>(const PipeKey&) const = default;
};

struct MeshBuffers { id<MTLBuffer> pos = nil, idx[2] = {}, prim[2] = {}; };

class Gpu {
public:
  Gpu();
  id<MTLDevice> dev; id<MTLCommandQueue> queue; id<MTLLibrary> lib;
  id<MTLTexture> mask = nil; id<MTLBuffer> alphaArgs = nil;

  id<MTLBuffer> buffer(size_t n, const void* data = nullptr);
  const Pipe& pipe(const PipeKey& k);
  // Encodes, commits, waits. Returns GPUEndTime - GPUStartTime in ms.
  double run(const std::function<void(id<MTLCommandBuffer>)>& f);

  MeshBuffers upload(const Mesh& m, bool primData = true);
  MTLPrimitiveAccelerationStructureDescriptor* blasDesc(const Mesh& m, const MeshBuffers& b, MTLAccelerationStructureUsage u);
  MTLInstanceAccelerationStructureDescriptor* tlasDesc(id<MTLBuffer> inst, size_t n, NSArray<id<MTLAccelerationStructure>>* blas, MTLAccelerationStructureUsage u);
  id<MTLAccelerationStructure> build(MTLAccelerationStructureDescriptor* d, size_t* scratch = nullptr);
  id<MTLAccelerationStructure> compact(id<MTLAccelerationStructure> a);
  void setMask(const Scene& s);
private:
  std::map<PipeKey, Pipe> pipes_;
};

class GpuScene {
public:
  GpuScene(Gpu& g, Scene s);
  Scene scene;
  std::vector<MeshBuffers> mb;
  id<MTLBuffer> xforms, mats, probes, instDesc;
  const AccelSet& accel(AsVariant v);
private:
  Gpu& g_; std::map<AsVariant, AccelSet> sets_;
};
id<MTLBuffer> makeInstanceDescs(Gpu& g, const std::vector<Instance>& in);
