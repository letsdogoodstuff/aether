// GPU time for 1,048,576 incoherent rays against a random triangle soup.
// usage: bench <outdir> [triangles]
#import <Metal/Metal.h>
#include <algorithm>
#include <cstdio>
#include <random>
#include <string>
#include <vector>
struct Ray { float o[3], tmin, d[3], tmax; };
int main(int argc, char** argv) { @autoreleasepool {
    std::string dir = argv[1];
    const uint32_t tris = argc > 2 ? atoi(argv[2]) : 200000, N = 1024 * 1024;
    id<MTLDevice> dev = MTLCreateSystemDefaultDevice(); id<MTLCommandQueue> queue = [dev newCommandQueue];
    std::mt19937 rng(1); std::uniform_real_distribution<float> u(-1, 1);
    std::vector<float> v; v.reserve(tris * 9);
    for (uint32_t t = 0; t < tris; t++) {
        float c[3] = {u(rng), u(rng), u(rng)};
        for (int k = 0; k < 3; k++) for (int a = 0; a < 3; a++) v.push_back(c[a] + u(rng) * 0.03f);
    }
    std::vector<Ray> rays(N);
    for (auto& r : rays) {
        r = {{u(rng), u(rng), u(rng)}, 0.001f, {0, 0, 0}, 10.0f};
        float l2; do { for (float& d : r.d) d = u(rng); l2 = r.d[0]*r.d[0] + r.d[1]*r.d[1] + r.d[2]*r.d[2]; } while (l2 > 1 || l2 < 0.01f);
        for (float& d : r.d) d /= sqrtf(l2);
    }
    auto build = [&](MTLAccelerationStructureDescriptor* d) {
        auto s = [dev accelerationStructureSizesWithDescriptor:d];
        auto a = [dev newAccelerationStructureWithSize:s.accelerationStructureSize];
        auto scratch = [dev newBufferWithLength:s.buildScratchBufferSize + 16 options:MTLResourceStorageModePrivate];
        auto cb = [queue commandBuffer]; auto e = [cb accelerationStructureCommandEncoder];
        [e buildAccelerationStructure:a descriptor:d scratchBuffer:scratch scratchBufferOffset:0];
        [e endEncoding]; [cb commit]; [cb waitUntilCompleted]; return a;
    };
    MTLAccelerationStructureTriangleGeometryDescriptor* g = [MTLAccelerationStructureTriangleGeometryDescriptor descriptor];
    g.vertexBuffer = [dev newBufferWithBytes:v.data() length:v.size() * 4 options:MTLResourceStorageModeShared];
    g.vertexStride = 12; g.triangleCount = tris; g.opaque = YES;
    MTLPrimitiveAccelerationStructureDescriptor* pd = [MTLPrimitiveAccelerationStructureDescriptor descriptor]; pd.geometryDescriptors = @[g];
    auto blas = build(pd);
    MTLAccelerationStructureInstanceDescriptor in = {};
    in.transformationMatrix.columns[0] = MTLPackedFloat3Make(1,0,0); in.transformationMatrix.columns[1] = MTLPackedFloat3Make(0,1,0);
    in.transformationMatrix.columns[2] = MTLPackedFloat3Make(0,0,1); in.mask = 0xFF;
    MTLInstanceAccelerationStructureDescriptor* idd = [MTLInstanceAccelerationStructureDescriptor descriptor];
    idd.instanceDescriptorBuffer = [dev newBufferWithBytes:&in length:sizeof in options:MTLResourceStorageModeShared];
    idd.instanceCount = 1; idd.instancedAccelerationStructures = @[blas];
    auto tlas = build(idd);
    auto rb = [dev newBufferWithBytes:rays.data() length:N * sizeof(Ray) options:MTLResourceStorageModeShared];
    auto ob = [dev newBufferWithLength:N * 4 options:MTLResourceStorageModeShared];
    struct { MTLResourceID s; uint64_t o; } crossOut; (void)crossOut;

    struct Case { const char *label, *lib, *fn; bool any; };
    Case cases[] = {
        {"slang RayQuery closest", "bench_slang", "closest", false},
        {"MSL intersection_query closest", "bench_native", "query_closest", false},
        {"MSL intersector closest", "bench_native", "intersector_closest", false},
        {"slang RayQuery any-hit flag", "bench_slang", "anyhit", true},
        {"slang intrinsic any-hit", "bench_intrinsic", "anyhit", true},
        {"MSL intersection_query any-hit", "bench_native", "query_any", true},
        {"MSL intersector any-hit", "bench_native", "intersector_any", true},
    };
    std::vector<float> ref;
    printf("device %s, triangles %u, rays %u, threadgroup 8x8, 30 timed dispatches\n", dev.name.UTF8String, tris, N);
    for (auto& c : cases) {
        NSError* err = nil;
        auto lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:@((dir + "/" + c.lib + ".metallib").c_str())] error:&err];
        auto pso = [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@(c.fn)] error:&err];
        if (!pso) { printf("%s: %s\n", c.label, err.localizedDescription.UTF8String); return 1; }
        std::vector<double> ms;
        for (int it = 0; it < 33; it++) {
            auto cb = [queue commandBuffer]; auto e = [cb computeCommandEncoder];
            [e setComputePipelineState:pso]; [e setAccelerationStructure:tlas atBufferIndex:0];
            [e setBuffer:rb offset:0 atIndex:1]; [e setBuffer:ob offset:0 atIndex:2];
            [e useResource:blas usage:MTLResourceUsageRead];
            [e dispatchThreads:MTLSizeMake(1024, 1024, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
            [e endEncoding]; [cb commit]; [cb waitUntilCompleted];
            if (cb.status != MTLCommandBufferStatusCompleted) { printf("error\n"); return 1; }
            if (it >= 3) ms.push_back((cb.GPUEndTime - cb.GPUStartTime) * 1000);
        }
        std::sort(ms.begin(), ms.end());
        float* o = (float*)ob.contents; size_t hits = 0, diff = 0;
        if (ref.empty()) ref.assign(o, o + N);
        for (uint32_t i = 0; i < N; i++) {
            hits += o[i] >= 0;
            diff += c.any ? ((o[i] >= 0) != (ref[i] >= 0)) : (fabsf(o[i] - ref[i]) > 1e-4f);
        }
        printf("%-34s median %6.2f ms  min %6.2f  max %6.2f  %7.1f Mrays/s  hits %zu  differs-from-ref %zu\n",
               c.label, ms[ms.size()/2], ms.front(), ms.back(), N / ms[ms.size()/2] / 1000.0, hits, diff);
    }
}}
