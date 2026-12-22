#include "bench.h"
#import <MetalFX/MetalFX.h>
#include <cstring>
#include <sys/sysctl.h>

static NSMutableDictionary* deviceInfo(id<MTLDevice> d) {
  NSMutableArray* fam = [NSMutableArray new];
  for (int i = 1; i <= 11; ++i) if ([d supportsFamily:(MTLGPUFamily)(1000 + i)]) [fam addObject:[NSString stringWithFormat:@"Apple%d", i]];
  if ([d supportsFamily:MTLGPUFamilyMetal3]) [fam addObject:@"Metal3"];
  if ([d supportsFamily:MTLGPUFamilyMetal4]) [fam addObject:@"Metal4"];
  BOOL ts = [MTLFXTemporalScalerDescriptor supportsDevice:d], ds = [MTLFXTemporalDenoisedScalerDescriptor supportsDevice:d];
  // Creating the objects is a stronger check than the support query.
  bool tsOk = false, dsOk = false;
  if (ts) { auto* q = [MTLFXTemporalScalerDescriptor new]; q.colorTextureFormat = q.outputTextureFormat = MTLPixelFormatRGBA16Float; q.depthTextureFormat = MTLPixelFormatDepth32Float; q.motionTextureFormat = MTLPixelFormatRG16Float;
    q.inputWidth = 1280; q.inputHeight = 720; q.outputWidth = 1920; q.outputHeight = 1080; tsOk = [q newTemporalScalerWithDevice:d] != nil; }
  if (ds) { auto* q = [MTLFXTemporalDenoisedScalerDescriptor new]; q.colorTextureFormat = q.outputTextureFormat = MTLPixelFormatRGBA16Float; q.depthTextureFormat = MTLPixelFormatDepth32Float; q.motionTextureFormat = MTLPixelFormatRG16Float;
    q.diffuseAlbedoTextureFormat = q.specularAlbedoTextureFormat = MTLPixelFormatRGBA8Unorm; q.normalTextureFormat = MTLPixelFormatRGBA16Float; q.roughnessTextureFormat = MTLPixelFormatR8Unorm;
    q.inputWidth = 1280; q.inputHeight = 720; q.outputWidth = 1920; q.outputHeight = 1080; dsOk = [q newTemporalDenoisedScalerWithDevice:d] != nil; }
  char model[64] = {}; size_t n = sizeof model; sysctlbyname("hw.model", model, &n, nullptr, 0);
  double la[3]; getloadavg(la, 3); auto* pi = NSProcessInfo.processInfo;
  return [@{ @"device" : d.name, @"model" : @(model), @"os" : pi.operatingSystemVersionString, @"gpu_families" : fam, @"supports_raytracing" : @(d.supportsRaytracing), @"supports_raytracing_from_render" : @(d.supportsRaytracingFromRender),
    @"supports_primitive_motion_blur" : @(d.supportsPrimitiveMotionBlur), @"metalfx_temporal_scaler_supported" : @(ts), @"metalfx_temporal_scaler_created_720p_to_1080p" : @(tsOk), @"metalfx_denoised_scaler_supported" : @(ds),
    @"metalfx_denoised_scaler_created_720p_to_1080p" : @(dsOk), @"unified_memory" : @(d.hasUnifiedMemory), @"recommended_working_set_bytes" : @(d.recommendedMaxWorkingSetSize), @"physical_memory_bytes" : @(pi.physicalMemory),
    @"low_power_mode" : @(pi.lowPowerModeEnabled), @"thermal_state_at_start" : @(pi.thermalState), @"loadavg_at_start" : @[ @(la[0]), @(la[1]), @(la[2]) ] } mutableCopy];
}

int main(int argc, char** argv) {
  @autoreleasepool {
    Options o; o.out = "results"; bool info = true, ver = false, img = false, trace = false, pace = false, accel = false; std::string file = "results.json";
    for (int i = 1; i < argc; ++i) {
      std::string a = argv[i];
      if (a == "--all") ver = img = trace = pace = accel = true;
      else if (a == "--verify") ver = true; else if (a == "--images") img = true; else if (a == "--trace") trace = true;
      else if (a == "--pacing") pace = true; else if (a == "--accel") accel = true; else if (a == "--info") info = true;
      else if (a == "--out" && i + 1 < argc) o.out = argv[++i]; else if (a == "--json" && i + 1 < argc) file = argv[++i];
      else if (a == "--rounds" && i + 1 < argc) o.rounds = atoi(argv[++i]); else if (a == "--samples" && i + 1 < argc) o.samples = atoi(argv[++i]);
      else { fprintf(stderr, "usage: metal-rt [--info] [--verify] [--images] [--trace] [--pacing] [--accel] [--all] [--out dir] [--json name] [--rounds n] [--samples n]\n"); return 2; }
    }
    [NSFileManager.defaultManager createDirectoryAtPath:@(o.out.c_str()) withIntermediateDirectories:YES attributes:nil error:nil];
    Gpu g; NSMutableDictionary* J = [NSMutableDictionary new];
    J[@"started"] = NSDate.date.description; J[@"info"] = deviceInfo(g.dev);
    if (info) printf("%s\n", [J[@"info"] description].UTF8String);
    if (!g.dev.supportsRaytracing) { fprintf(stderr, "no ray tracing support\n"); return 1; }
    if (ver || img || trace || pace) {
      std::vector<std::unique_ptr<GpuScene>> sc;
      for (auto* f : {makeCornell, makeInterior, makeOutdoor}) sc.push_back(std::make_unique<GpuScene>(g, f()));
      NSMutableArray* js = [NSMutableArray new];
      for (auto& s : sc) {
        NSMutableDictionary* as = [NSMutableDictionary new];
        for (auto v : {AsVariant::Default, AsVariant::Compacted, AsVariant::FastTraceCompacted, AsVariant::FastBuild, AsVariant::Refit}) { auto& a = s->accel(v);
          as[@(name(v))] = @{ @"blas_bytes" : @(a.blasBytes), @"blas_uncompacted_bytes" : @(a.blasUncompactedBytes), @"tlas_bytes" : @(a.tlasBytes), @"max_blas_scratch_bytes" : @(a.maxScratch) }; }
        auto& q = s->scene;
        NSDictionary* d = @{ @"name" : @(q.name.c_str()), @"meshes" : @(q.meshes.size()), @"instances" : @(q.instances.size()), @"unique_triangles" : @(q.uniqueTris()), @"instanced_triangles" : @(q.instancedTris()),
          @"instanced_alpha_triangles" : @(q.instancedAlphaTris()), @"ao_radius" : @(q.params.aoRadius), @"accel" : as };
        [js addObject:d];
        auto& a = s->accel(AsVariant::Compacted);
        printf("scene %-9s %3zu meshes %6zu instances %8zu unique tris %9zu instanced tris (%zu alpha), BLAS %.1f MB, TLAS %.2f MB\n", q.name.c_str(), q.meshes.size(), q.instances.size(), q.uniqueTris(), q.instancedTris(), q.instancedAlphaTris(), a.blasBytes / 1e6, a.tlasBytes / 1e6);
      }
      J[@"scenes"] = js;
      if (ver) J[@"verification"] = verify(g, sc);
      if (img) J[@"images"] = images(g, sc, o);
      if (trace) J[@"trace"] = benchTrace(g, sc, o);
      if (pace) J[@"pacing"] = benchPacing(g, sc);
    }
    if (accel) J[@"accel"] = benchAccel(g, o);
    double la[3]; getloadavg(la, 3);
    J[@"loadavg_at_end"] = @[ @(la[0]), @(la[1]), @(la[2]) ]; J[@"thermal_state_at_end"] = @(NSProcessInfo.processInfo.thermalState); J[@"device_allocated_bytes_at_end"] = @(g.dev.currentAllocatedSize); J[@"finished"] = NSDate.date.description;
    NSData* data = [NSJSONSerialization dataWithJSONObject:J options:NSJSONWritingPrettyPrinted | NSJSONWritingSortedKeys error:nil];
    std::string p = o.out + "/" + file; [data writeToFile:@(p.c_str()) atomically:YES]; printf("wrote %s\n", p.c_str());
  }
}
