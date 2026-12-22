#include "gpu.h"
#include <cstdlib>
#include <stdexcept>

const char* name(AsVariant v) {
  switch (v) { case AsVariant::Default: return "default"; case AsVariant::Compacted: return "default+compacted";
    case AsVariant::FastTraceCompacted: return "prefer_fast_intersection+compacted"; case AsVariant::FastBuild: return "prefer_fast_build";
    default: return "refit"; }
}
static void check(id obj, NSError* e, const char* what) {
  if (!obj) { fprintf(stderr, "FATAL %s: %s\n", what, e.localizedDescription.UTF8String ?: "nil"); exit(1); }
}

Gpu::Gpu() {
  dev = MTLCreateSystemDefaultDevice(); check(dev, nil, "device");
  queue = [dev newCommandQueue];
  NSError* e = nil;
  lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:@METALLIB_PATH] error:&e]; check(lib, e, "metallib");
}

id<MTLBuffer> Gpu::buffer(size_t n, const void* data) {
  n = std::max<size_t>(n, 16);
  id<MTLBuffer> b = data ? [dev newBufferWithBytes:data length:n options:MTLResourceStorageModeShared]
                         : [dev newBufferWithLength:n options:MTLResourceStorageModeShared];
  check(b, nil, "buffer"); return b;
}

double Gpu::run(const std::function<void(id<MTLCommandBuffer>)>& f) {
  @autoreleasepool {
    id<MTLCommandBuffer> cb = [queue commandBuffer];
    f(cb);
    [cb commit]; [cb waitUntilCompleted];
    if (cb.status != MTLCommandBufferStatusCompleted) check(nil, cb.error, "command buffer");
    return (cb.GPUEndTime - cb.GPUStartTime) * 1e3;
  }
}

const Pipe& Gpu::pipe(const PipeKey& k) {
  auto it = pipes_.find(k); if (it != pipes_.end()) return it->second;
  MTLFunctionConstantValues* c = [MTLFunctionConstantValues new];
  [c setConstantValue:&k.api type:MTLDataTypeUInt atIndex:0];
  [c setConstantValue:&k.alpha type:MTLDataTypeUInt atIndex:1];
  [c setConstantValue:&k.any type:MTLDataTypeBool atIndex:2];
  [c setConstantValue:&k.stats type:MTLDataTypeBool atIndex:3];
  [c setConstantValue:&k.null type:MTLDataTypeBool atIndex:4];
  NSError* e = nil;
  id<MTLFunction> f = [lib newFunctionWithName:@(k.kernel.c_str()) constantValues:c error:&e]; check(f, e, k.kernel.c_str());
  MTLComputePipelineDescriptor* d = [MTLComputePipelineDescriptor new];
  d.computeFunction = f;
  id<MTLFunction> isect = nil;
  bool useIft = k.api == 0 && k.alpha != 0 && !k.null && k.kernel != "raygen";
  if (useIft) {
    isect = [lib newFunctionWithName:@"alphaIsect" constantValues:c error:&e]; check(isect, e, "alphaIsect");
    MTLLinkedFunctions* l = [MTLLinkedFunctions new]; l.functions = @[ isect ]; d.linkedFunctions = l;
  }
  Pipe p;
  p.pso = [dev newComputePipelineStateWithDescriptor:d options:MTLPipelineOptionNone reflection:nil error:&e]; check(p.pso, e, "pipeline");
  if (useIft) {
    MTLIntersectionFunctionTableDescriptor* td = [MTLIntersectionFunctionTableDescriptor new]; td.functionCount = 1;
    p.ift = [p.pso newIntersectionFunctionTableWithDescriptor:td];
    [p.ift setFunction:[p.pso functionHandleWithFunction:isect] atIndex:0];
  }
  return pipes_[k] = p;
}

void Gpu::setMask(const Scene& s) {
  if (!mask) {
    MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR8Unorm width:MASK_W height:MASK_H mipmapped:NO];
    d.storageMode = MTLStorageModeShared; d.usage = MTLTextureUsageShaderRead;
    mask = [dev newTextureWithDescriptor:d]; check(mask, nil, "mask");
    MTLResourceID rid = mask.gpuResourceID; alphaArgs = buffer(sizeof rid, &rid);
  }
  [mask replaceRegion:MTLRegionMake2D(0, 0, MASK_W, MASK_H) mipmapLevel:0 withBytes:s.mask.data() bytesPerRow:MASK_W];
}

MeshBuffers Gpu::upload(const Mesh& m, bool primData) {
  MeshBuffers b;
  std::vector<pf3> p; p.reserve(m.pos.size()); for (auto v : m.pos) p.push_back({v.x, v.y, v.z});
  b.pos = buffer(p.size() * sizeof(pf3), p.data());
  for (int g = 0; g < 2; ++g) if (!m.prim[g].empty()) {
    b.idx[g] = buffer(m.idx[g].size() * 4, m.idx[g].data());
    if (primData) b.prim[g] = buffer(m.prim[g].size() * sizeof(PrimData), m.prim[g].data());
  }
  return b;
}

MTLPrimitiveAccelerationStructureDescriptor* Gpu::blasDesc(const Mesh& m, const MeshBuffers& b, MTLAccelerationStructureUsage u) {
  NSMutableArray* geoms = [NSMutableArray new];
  for (int g = 0; g < 2; ++g) if (!m.prim[g].empty()) {
    auto* t = [MTLAccelerationStructureTriangleGeometryDescriptor descriptor];
    t.vertexBuffer = b.pos; t.vertexStride = sizeof(pf3); t.vertexFormat = MTLAttributeFormatFloat3;
    t.indexBuffer = b.idx[g]; t.indexType = MTLIndexTypeUInt32; t.triangleCount = m.prim[g].size();
    t.opaque = g == 0; t.intersectionFunctionTableOffset = 0;
    if (b.prim[g]) { t.primitiveDataBuffer = b.prim[g]; t.primitiveDataStride = sizeof(PrimData); t.primitiveDataElementSize = sizeof(PrimData); }
    [geoms addObject:t];
  }
  auto* d = [MTLPrimitiveAccelerationStructureDescriptor descriptor];
  d.geometryDescriptors = geoms; d.usage = u;
  return d;
}

MTLInstanceAccelerationStructureDescriptor* Gpu::tlasDesc(id<MTLBuffer> inst, size_t n, NSArray<id<MTLAccelerationStructure>>* blas, MTLAccelerationStructureUsage u) {
  auto* d = [MTLInstanceAccelerationStructureDescriptor descriptor];
  d.instanceDescriptorBuffer = inst; d.instanceCount = n; d.instancedAccelerationStructures = blas; d.usage = u;
  d.instanceDescriptorType = MTLAccelerationStructureInstanceDescriptorTypeDefault;
  d.instanceDescriptorStride = sizeof(MTLAccelerationStructureInstanceDescriptor);
  return d;
}

id<MTLAccelerationStructure> Gpu::build(MTLAccelerationStructureDescriptor* d, size_t* scratch) {
  MTLAccelerationStructureSizes z = [dev accelerationStructureSizesWithDescriptor:d];
  id<MTLAccelerationStructure> a = [dev newAccelerationStructureWithSize:z.accelerationStructureSize]; check(a, nil, "acceleration structure");
  id<MTLBuffer> s = [dev newBufferWithLength:std::max<size_t>(z.buildScratchBufferSize, 16) options:MTLResourceStorageModePrivate];
  if (scratch) *scratch = z.buildScratchBufferSize;
  run([&](id<MTLCommandBuffer> cb) {
    auto e = [cb accelerationStructureCommandEncoder];
    [e buildAccelerationStructure:a descriptor:d scratchBuffer:s scratchBufferOffset:0]; [e endEncoding];
  });
  return a;
}

id<MTLAccelerationStructure> Gpu::compact(id<MTLAccelerationStructure> a) {
  id<MTLBuffer> sz = buffer(16);
  run([&](id<MTLCommandBuffer> cb) {
    auto e = [cb accelerationStructureCommandEncoder];
    [e writeCompactedAccelerationStructureSize:a toBuffer:sz offset:0 sizeDataType:MTLDataTypeULong]; [e endEncoding];
  });
  id<MTLAccelerationStructure> c = [dev newAccelerationStructureWithSize:*(uint64_t*)sz.contents]; check(c, nil, "compacted");
  run([&](id<MTLCommandBuffer> cb) {
    auto e = [cb accelerationStructureCommandEncoder];
    [e copyAndCompactAccelerationStructure:a toAccelerationStructure:c]; [e endEncoding];
  });
  return c;
}

id<MTLBuffer> makeInstanceDescs(Gpu& g, const std::vector<Instance>& in) {
  std::vector<MTLAccelerationStructureInstanceDescriptor> d(in.size());
  for (size_t i = 0; i < in.size(); ++i) {
    d[i] = {}; d[i].mask = 0xff; d[i].accelerationStructureIndex = in[i].mesh;
    for (int c = 0; c < 4; ++c) d[i].transformationMatrix.columns[c] = MTLPackedFloat3Make(in[i].xf.columns[c].x, in[i].xf.columns[c].y, in[i].xf.columns[c].z);
  }
  return g.buffer(d.size() * sizeof d[0], d.data());
}

GpuScene::GpuScene(Gpu& g, Scene s) : scene(std::move(s)), g_(g) {
  for (auto& m : scene.meshes) mb.push_back(g.upload(m));
  std::vector<InstanceXform> x; for (auto& i : scene.instances) x.push_back({i.xf.columns[0], i.xf.columns[1], i.xf.columns[2], i.xf.columns[3]});
  xforms = g.buffer(x.size() * sizeof x[0], x.data());
  mats = g.buffer(scene.materials.size() * sizeof(Material), scene.materials.data());
  probes = g.buffer(scene.probes.size() * 16, scene.probes.data());
  instDesc = makeInstanceDescs(g, scene.instances);
}

const AccelSet& GpuScene::accel(AsVariant v) {
  auto it = sets_.find(v); if (it != sets_.end()) return it->second;
  MTLAccelerationStructureUsage u = MTLAccelerationStructureUsageNone;
  if (v == AsVariant::FastTraceCompacted) u = MTLAccelerationStructureUsagePreferFastIntersection;
  if (v == AsVariant::FastBuild) u = MTLAccelerationStructureUsagePreferFastBuild;
  if (v == AsVariant::Refit) u = MTLAccelerationStructureUsageRefit;
  AccelSet a; a.blas = [NSMutableArray new];
  for (size_t i = 0; i < mb.size(); ++i) {
    size_t sc = 0; auto b = g_.build(g_.blasDesc(scene.meshes[i], mb[i], u), &sc);
    a.blasUncompactedBytes += b.size; a.maxScratch = std::max(a.maxScratch, sc);
    if (v == AsVariant::Compacted || v == AsVariant::FastTraceCompacted) b = g_.compact(b);
    a.blasBytes += b.size; [a.blas addObject:b];
  }
  a.tlas = g_.build(g_.tlasDesc(instDesc, scene.instances.size(), a.blas, u));
  a.tlasBytes = a.tlas.size;
  return sets_[v] = a;
}
