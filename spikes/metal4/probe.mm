// Does the Metal 4 command model cover what the RHI needs, with Slang-generated shaders? Each section prints evidence.
// usage: probe <dir-with-metallibs> [section ...]
#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <random>
#include <set>
#include <string>
#include <vector>
static id<MTLDevice> dev; static id<MTL4Compiler> compiler; static id<MTLResidencySet> residency; static std::string dir; static int failures;
struct Queue { id<MTL4CommandQueue> q; id<MTLSharedEvent> ev; uint64_t value = 0; };
static Queue gfx, async_;
static void check(bool ok, const char* what) { printf("  %s %s\n", ok ? "ok  " : "FAIL", what); failures += !ok; }
static Queue makeQueue() { Queue q; q.q = [dev newMTL4CommandQueue]; q.ev = [dev newSharedEvent]; [q.q addResidencySet:residency]; return q; }
static id<MTLBuffer> buf(size_t n, const void* d = nullptr) {
    id<MTLBuffer> b = [dev newBufferWithLength:std::max<size_t>(n, 16) options:MTLResourceStorageModeShared];
    if (d) memcpy(b.contents, d, n); [residency addAllocation:b]; return b;
}
static id<MTLTexture> tex(MTLPixelFormat f, int w, int h, MTLTextureUsage u, MTLStorageMode m = MTLStorageModeShared) {
    MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:f width:w height:h mipmapped:NO];
    d.usage = u; d.storageMode = m; id<MTLTexture> t = [dev newTextureWithDescriptor:d]; [residency addAllocation:t]; return t;
}
static id<MTLLibrary> lib(const char* name, bool fromSource) {
    NSError* e = nil; id<MTLLibrary> l;
    if (fromSource) {   // the hot reload path: MSL text through the Metal 4 compiler
        MTL4LibraryDescriptor* d = [MTL4LibraryDescriptor new];
        d.source = [NSString stringWithContentsOfFile:@((dir + "/" + name + ".metal").c_str()) encoding:NSUTF8StringEncoding error:&e];
        l = [compiler newLibraryWithDescriptor:d error:&e];
    } else l = [dev newLibraryWithURL:[NSURL fileURLWithPath:@((dir + "/" + name + ".metallib").c_str())] error:&e];
    if (!l) printf("  library %s: %s\n", name, e.localizedDescription.UTF8String);
    return l;
}
static MTL4LibraryFunctionDescriptor* fn(id<MTLLibrary> l, const char* n) { MTL4LibraryFunctionDescriptor* f = [MTL4LibraryFunctionDescriptor new]; f.library = l; f.name = @(n); return f; }
static id<MTLComputePipelineState> cpso(id<MTLLibrary> l, const char* n, NSArray* linked = nil) {
    MTL4ComputePipelineDescriptor* d = [MTL4ComputePipelineDescriptor new]; d.computeFunctionDescriptor = fn(l, n);
    if (linked) { MTL4StaticLinkingDescriptor* s = [MTL4StaticLinkingDescriptor new]; s.functionDescriptors = linked; d.staticLinkingDescriptor = s; }
    NSError* e = nil; id<MTLComputePipelineState> p = [compiler newComputePipelineStateWithDescriptor:d compilerTaskOptions:nil error:&e];
    if (!p) printf("  pipeline %s: %s\n", n, e.localizedDescription.UTF8String);
    return p;
}
static id<MTL4ArgumentTable> table() { MTL4ArgumentTableDescriptor* d = [MTL4ArgumentTableDescriptor new]; d.maxBufferBindCount = 4; return [dev newArgumentTableWithDescriptor:d error:nil]; }
// Commits and waits. Returns the GPU time in ms from commit feedback.
static double run(Queue& q, const std::function<void(id<MTL4CommandBuffer>)>& f, bool wait = true) {
    static std::vector<id<MTL4CommandAllocator>> keep;
    [residency commit];
    id<MTL4CommandAllocator> a = [dev newCommandAllocator]; keep.push_back(a);
    id<MTL4CommandBuffer> cb = [dev newCommandBuffer];
    [cb beginCommandBufferWithAllocator:a]; f(cb); [cb endCommandBuffer];
    __block double ms = -1; __block NSError* err = nil; dispatch_semaphore_t done = dispatch_semaphore_create(0);
    MTL4CommitOptions* o = [MTL4CommitOptions new];
    [o addFeedbackHandler:^(id<MTL4CommitFeedback> fb) { ms = (fb.GPUEndTime - fb.GPUStartTime) * 1e3; err = fb.error; dispatch_semaphore_signal(done); }];
    [q.q commit:&cb count:1 options:o]; [q.q signalEvent:q.ev value:++q.value];
    if (!wait) return 0;
    if (![q.ev waitUntilSignaledValue:q.value timeoutMS:10000]) { check(false, "timeout"); return -1; }
    dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
    if (err) { printf("  commit error: %s\n", err.localizedDescription.UTF8String); failures++; }
    return ms;
}
struct Params { MTLResourceID tlas; uint64_t hits, args, data; MTLResourceID color, depth, motion; uint32_t count, loops; float jitter[2]; uint32_t seed, pad; };
static const MTLStages kDispatch = MTLStageDispatch, kAS = MTLStageAccelerationStructure, kBlit = MTLStageBlit;
static void intra(id<MTL4ComputeCommandEncoder> e, MTLStages a, MTLStages b) { [e barrierAfterEncoderStages:a beforeEncoderStages:b visibilityOptions:MTL4VisibilityOptionDevice]; }
struct Built { id<MTLAccelerationStructure> as; id<MTLBuffer> scratch; };
static Built alloc(MTL4AccelerationStructureDescriptor* d) {
    MTLAccelerationStructureSizes s = [dev accelerationStructureSizesWithDescriptor:d];
    Built b{[dev newAccelerationStructureWithSize:s.accelerationStructureSize], [dev newBufferWithLength:std::max<size_t>({s.buildScratchBufferSize, s.refitScratchBufferSize, 256}) options:MTLResourceStorageModePrivate]};
    [residency addAllocation:b.as]; [residency addAllocation:b.scratch]; return b;
}
static MTL4BufferRange range(id<MTLBuffer> b) { return MTL4BufferRangeMake(b.gpuAddress, b.length); }
static MTL4PrimitiveAccelerationStructureDescriptor* triDesc(id<MTLBuffer> vb, size_t tris, bool opaque, MTLAccelerationStructureUsage u = MTLAccelerationStructureUsageNone) {
    MTL4AccelerationStructureTriangleGeometryDescriptor* g = [MTL4AccelerationStructureTriangleGeometryDescriptor new];
    g.vertexBuffer = range(vb); g.vertexFormat = MTLAttributeFormatFloat3; g.vertexStride = 12; g.triangleCount = tris; g.opaque = opaque;
    MTL4PrimitiveAccelerationStructureDescriptor* d = [MTL4PrimitiveAccelerationStructureDescriptor new]; d.geometryDescriptors = @[g]; d.usage = u; return d;
}
static MTL4InstanceAccelerationStructureDescriptor* instDesc(const std::vector<std::pair<id<MTLAccelerationStructure>, MTLPackedFloat3>>& in) {
    std::vector<MTLIndirectAccelerationStructureInstanceDescriptor> v(in.size());
    for (size_t i = 0; i < in.size(); i++) {
        v[i] = {}; v[i].transformationMatrix.columns[0] = MTLPackedFloat3Make(1, 0, 0); v[i].transformationMatrix.columns[1] = MTLPackedFloat3Make(0, 1, 0);
        v[i].transformationMatrix.columns[2] = MTLPackedFloat3Make(0, 0, 1); v[i].transformationMatrix.columns[3] = in[i].second;
        v[i].mask = 0xFF; v[i].userID = uint32_t(i + 5); v[i].accelerationStructureID = in[i].first.gpuResourceID;
    }
    id<MTLBuffer> b = buf(v.size() * sizeof v[0], v.data());
    static std::vector<id<MTLBuffer>> keep; keep.push_back(b);
    MTL4InstanceAccelerationStructureDescriptor* d = [MTL4InstanceAccelerationStructureDescriptor new];
    d.instanceDescriptorBuffer = range(b); d.instanceDescriptorStride = sizeof v[0]; d.instanceCount = v.size(); d.instanceDescriptorType = MTLAccelerationStructureInstanceDescriptorTypeIndirect;
    return d;
}
static id<MTLLibrary> probe;

static void rays() {
    const float tri[9] = {-0.9f, -0.9f, 0, 0.9f, -0.9f, 0, 0, 0.9f, 0};
    auto vb = buf(sizeof tri, tri); auto bd = triDesc(vb, 1, true, MTLAccelerationStructureUsageRefit); auto blas = alloc(bd);
    auto td = instDesc({{blas.as, MTLPackedFloat3Make(0, 0, 0)}, {blas.as, MTLPackedFloat3Make(0, 0, 1)}}); auto tlas = alloc(td);
    auto hits = buf(64 * 16), size = buf(8); Params p{}; p.tlas = tlas.as.gpuResourceID; p.hits = hits.gpuAddress; auto pb = buf(sizeof p, &p);
    auto pso = cpso(probe, "rays"); auto t = table(); [t setAddress:pb.gpuAddress atIndex:0];
    auto encode = [&](id<MTL4ComputeCommandEncoder> e) { [e setComputePipelineState:pso]; [e setArgumentTable:t]; [e dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)]; };
    run(gfx, [&](id<MTL4CommandBuffer> cb) {   // BLAS build, TLAS build and trace in one encoder, split only by barriers
        auto e = [cb computeCommandEncoder];
        [e buildAccelerationStructure:blas.as descriptor:bd scratchBuffer:range(blas.scratch)]; intra(e, kAS, kAS);
        [e buildAccelerationStructure:tlas.as descriptor:td scratchBuffer:range(tlas.scratch)];
        [e writeCompactedAccelerationStructureSize:blas.as toBuffer:range(size)]; intra(e, kAS, kDispatch); encode(e); [e endEncoding];
    });
    auto verify = [&](float z) { auto* o = (float*)hits.contents; int hit = 0, bad = 0;
        for (int i = 0; i < 64; i++) { float x = (i % 8 + 0.5f) / 4 - 1, y = (i / 8 + 0.5f) / 4 - 1, v = (y + 0.9f) / 1.8f, u = (x + 0.9f) / 1.8f - v / 2; bool in = u >= 0 && v >= 0 && u + v <= 1;
            hit += in; bad += in ? std::fabs(o[i * 4] - 1 - z) > 1e-4f || o[i * 4 + 1] != 5 || std::fabs(o[i * 4 + 2] - u) > 1e-3f : o[i * 4] != -1; }
        printf("  %d/64 rays hit, %d mismatches\n", hit, bad); return bad == 0 && hit > 20; };
    check(verify(0), "BLAS + TLAS build + inline RayQuery, one encoder, block bound by argument table");
    for (int i = 0; i < 3; i++) ((float*)vb.contents)[i * 3 + 2] = 0.25f;
    uint64_t csize = *(uint64_t*)size.contents; id<MTLAccelerationStructure> small = [dev newAccelerationStructureWithSize:csize]; [residency addAllocation:small];
    auto td2 = instDesc({{small, MTLPackedFloat3Make(0, 0, 0)}, {small, MTLPackedFloat3Make(0, 0, 1)}});
    run(gfx, [&](id<MTL4CommandBuffer> cb) {
        auto e = [cb computeCommandEncoder];
        [e refitAccelerationStructure:blas.as descriptor:bd destination:nil scratchBuffer:range(blas.scratch)]; intra(e, kAS, kAS);
        [e copyAndCompactAccelerationStructure:blas.as toAccelerationStructure:small]; intra(e, kAS, kAS);
        [e buildAccelerationStructure:tlas.as descriptor:td2 scratchBuffer:range(tlas.scratch)]; intra(e, kAS, kDispatch); encode(e); [e endEncoding];
    });
    printf("  BLAS %lu bytes, compacted %llu\n", (unsigned long)blas.as.size, csize);
    check(verify(0.25f), "in-place refit, compaction, TLAS over the compacted BLAS");
}
static void indirect() {
    auto args = buf(12), data = buf(256 * 4); Params p{}; p.args = args.gpuAddress; p.data = data.gpuAddress; p.count = 256; p.loops = 1; auto pb = buf(sizeof p, &p);
    auto w = cpso(probe, "write_args"), a = cpso(probe, "add_one"); auto t = table(); [t setAddress:pb.gpuAddress atIndex:0];
    run(gfx, [&](id<MTL4CommandBuffer> cb) {
        auto e = [cb computeCommandEncoder]; [e setArgumentTable:t]; [e setComputePipelineState:w]; [e dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
        intra(e, kDispatch, kDispatch); [e setComputePipelineState:a]; [e dispatchThreadgroupsWithIndirectBuffer:args.gpuAddress threadsPerThreadgroup:MTLSizeMake(64, 1, 1)]; [e endEncoding];
    });
    auto* d = (uint32_t*)data.contents; int ones = 0; for (int i = 0; i < 256; i++) ones += d[i] == 1; check(ones == 256, "indirect dispatch from GPU-written arguments");
}
static void hazards() {
    const int N = 1 << 16, passes = 32; auto data = buf(N * 4); Params p{}; p.data = data.gpuAddress; p.loops = 400; auto pb = buf(sizeof p, &p);
    auto a = cpso(probe, "add_one"); auto t = table(); [t setAddress:pb.gpuAddress atIndex:0]; auto* d = (uint32_t*)data.contents;
    auto go = [&](bool barrier, bool split) { memset(d, 0, N * 4);
        run(gfx, [&](id<MTL4CommandBuffer> cb) { id<MTL4ComputeCommandEncoder> e = nil;
            for (int i = 0; i < passes; i++) {
                if (!e) { e = [cb computeCommandEncoder]; [e setArgumentTable:t]; [e setComputePipelineState:a]; if (split && barrier) [e barrierAfterQueueStages:kDispatch beforeStages:kDispatch visibilityOptions:MTL4VisibilityOptionDevice]; }
                [e dispatchThreadgroups:MTLSizeMake(N / 64, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
                if (split) { [e endEncoding]; e = nil; } else if (barrier) intra(e, kDispatch, kDispatch); }
            if (e) [e endEncoding]; });
        int bad = 0; for (int i = 0; i < N; i++) bad += d[i] != passes; return bad; };
    int a1 = go(true, false), a2 = go(false, false), b1 = go(true, true), b2 = go(false, true);
    printf("  wrong elements of %d after %d chained dispatches: same encoder barrier %d, none %d; across encoders barrier %d, none %d\n", N, passes, a1, a2, b1, b2);
    check(a1 == 0 && b1 == 0, "encoder and queue barriers order dispatches"); check(a2 > 0 || b2 > 0, "without barriers the race is visible, so the test has teeth");
}
static id<MTL4CounterHeap> heap(int n) { MTL4CounterHeapDescriptor* d = [MTL4CounterHeapDescriptor new]; d.type = MTL4CounterHeapTypeTimestamp; d.count = n; return [dev newCounterHeapWithDescriptor:d error:nil]; }
static void timers() {
    const int N = 1 << 18; auto data = buf(N * 4); Params p{}; p.data = data.gpuAddress; id<MTLBuffer> pb[3]; id<MTL4ArgumentTable> t[3];
    for (int i = 0; i < 3; i++) { p.loops = 400 << i; pb[i] = buf(sizeof p, &p); t[i] = table(); [t[i] setAddress:pb[i].gpuAddress atIndex:0]; }
    auto b = cpso(probe, "busy"); double hz = double([dev queryTimestampFrequency]);
    for (int mode = 0; mode < 2; mode++) { auto h = heap(6); double total = 0;
        for (int rep = 0; rep < 2; rep++) total = run(gfx, [&](id<MTL4CommandBuffer> cb) {
            if (mode == 0) for (int i = 0; i < 3; i++) {   // command-buffer timestamps around one encoder per pass
                [cb writeTimestampIntoHeap:h atIndex:i * 2]; auto e = [cb computeCommandEncoder]; [e barrierAfterQueueStages:kDispatch beforeStages:kDispatch visibilityOptions:MTL4VisibilityOptionDevice];
                [e setArgumentTable:t[i]]; [e setComputePipelineState:b]; [e dispatchThreadgroups:MTLSizeMake(N / 64, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)]; [e endEncoding]; [cb writeTimestampIntoHeap:h atIndex:i * 2 + 1];
            } else { auto e = [cb computeCommandEncoder]; [e setComputePipelineState:b];   // precise timestamps inside one encoder
                for (int i = 0; i < 3; i++) { [e writeTimestampWithGranularity:MTL4TimestampGranularityPrecise intoHeap:h atIndex:i * 2]; [e setArgumentTable:t[i]];
                    [e dispatchThreadgroups:MTLSizeMake(N / 64, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)]; intra(e, kDispatch, kDispatch); [e writeTimestampWithGranularity:MTL4TimestampGranularityPrecise intoHeap:h atIndex:i * 2 + 1]; }
                [e endEncoding]; } });
        NSData* r = [h resolveCounterRange:NSMakeRange(0, 6)]; auto* v = (const MTL4TimestampHeapEntry*)r.bytes; double ms[3]; for (int i = 0; i < 3; i++) ms[i] = double(v[i * 2 + 1].timestamp - v[i * 2].timestamp) / hz * 1e3;
        double sum = ms[0] + ms[1] + ms[2]; printf("  %s: passes %.3f %.3f %.3f ms (expected 1:2:4), sum %.3f, commit feedback %.3f ms\n", mode ? "in-encoder precise" : "command buffer", ms[0], ms[1], ms[2], sum, total);
        bool good = ms[1] / ms[0] > 1.8 && ms[1] / ms[0] < 2.2 && ms[2] / ms[1] > 1.8 && ms[2] / ms[1] < 2.2 && std::fabs(sum - total) < 0.05 * total;
        if (mode) check(good, "precise in-encoder timestamps within 10%"); else printf("  info command buffer timestamps within 10%%: %s\n", good ? "yes" : "no"); }
}
static void draw() {
    auto l = lib("draw", true); auto rt = tex(MTLPixelFormatRGBA32Float, 16, 16, MTLTextureUsageRenderTarget); auto src = tex(MTLPixelFormatRGBA32Float, 1, 1, MTLTextureUsageShaderRead);
    float px[4] = {2, 2, 2, 2}; [src replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:px bytesPerRow:16];
    MTLSamplerDescriptor* sd = [MTLSamplerDescriptor new]; sd.supportArgumentBuffers = YES; auto smp = [dev newSamplerStateWithDescriptor:sd];
    struct { float tint[4]; MTLResourceID tex, smp; } b = {{0.5f, 1, 2, 0.5f}, src.gpuResourceID, smp.gpuResourceID}; auto pb = buf(sizeof b, &b); auto t = table(); [t setAddress:pb.gpuAddress atIndex:0]; NSError* err = nil;
    MTL4RenderPipelineDescriptor* rd = [MTL4RenderPipelineDescriptor new]; rd.vertexFunctionDescriptor = fn(l, "vertexMain"); rd.fragmentFunctionDescriptor = fn(l, "fragmentMain"); rd.colorAttachments[0].pixelFormat = rt.pixelFormat;
    MTL4MeshRenderPipelineDescriptor* md = [MTL4MeshRenderPipelineDescriptor new]; md.meshFunctionDescriptor = fn(l, "meshMain"); md.fragmentFunctionDescriptor = fn(l, "fragmentMain"); md.colorAttachments[0].pixelFormat = rt.pixelFormat;
    for (int m = 0; m < 2; m++) {
        auto p = [compiler newRenderPipelineStateWithDescriptor:(m ? (MTL4PipelineDescriptor*)md : rd) compilerTaskOptions:nil error:&err]; if (!p) { printf("  %s\n", err.localizedDescription.UTF8String); check(false, "render pipeline"); continue; }
        run(gfx, [&](id<MTL4CommandBuffer> cb) { MTL4RenderPassDescriptor* r = [MTL4RenderPassDescriptor new]; r.colorAttachments[0].texture = rt; r.colorAttachments[0].loadAction = MTLLoadActionClear; r.colorAttachments[0].storeAction = MTLStoreActionStore;
            auto e = [cb renderCommandEncoderWithDescriptor:r]; [e setRenderPipelineState:p]; [e setArgumentTable:t atStages:MTLRenderStageVertex | MTLRenderStageFragment | MTLRenderStageMesh];
            if (m) [e drawMeshThreadgroups:MTLSizeMake(1, 1, 1) threadsPerObjectThreadgroup:MTLSizeMake(1, 1, 1) threadsPerMeshThreadgroup:MTLSizeMake(1, 1, 1)]; else [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3]; [e endEncoding]; });
        float c[4], k[4]; [rt getBytes:c bytesPerRow:256 fromRegion:MTLRegionMake2D(8, 8, 1, 1) mipmapLevel:0]; [rt getBytes:k bytesPerRow:256 fromRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0];
        check(c[0] == 1 && c[2] == 4 && (m ? k[2] == 0 : k[2] == 4), m ? "mesh + fragment" : "vertex + fragment, MSL compiled from source by MTL4Compiler"); }
}
static void queues() {
    const int N = 1 << 16; auto data = buf(N * 4); Params p{}; p.data = data.gpuAddress; p.loops = 20000; auto slow = buf(sizeof p, &p); p.loops = 1; auto fast = buf(sizeof p, &p);
    auto a = cpso(probe, "add_one"); auto t1 = table(), t2 = table(); [t1 setAddress:slow.gpuAddress atIndex:0]; [t2 setAddress:fast.gpuAddress atIndex:0];
    auto enc = [&](id<MTL4ArgumentTable> t) { return [&, t](id<MTL4CommandBuffer> cb) { auto e = [cb computeCommandEncoder]; [e setComputePipelineState:a]; [e setArgumentTable:t]; [e dispatchThreadgroups:MTLSizeMake(N / 64, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)]; [e endEncoding]; }; };
    run(async_, enc(t1), false); [gfx.q waitForEvent:async_.ev value:async_.value]; run(gfx, enc(t2));
    auto* d = (uint32_t*)data.contents; int bad = 0; for (int i = 0; i < N; i++) bad += d[i] != 2; check(bad == 0, "second queue, ordered by a shared event");
}
static void fx() {
    if (![MTLFXTemporalScalerDescriptor supportsMetal4FX:dev]) { check(false, "supportsMetal4FX"); return; }
    MTLFXTemporalScalerDescriptor* d = [MTLFXTemporalScalerDescriptor new]; d.colorTextureFormat = MTLPixelFormatRGBA16Float; d.depthTextureFormat = MTLPixelFormatR32Float; d.motionTextureFormat = MTLPixelFormatRG16Float; d.outputTextureFormat = MTLPixelFormatRGBA16Float;
    d.inputWidth = 1280; d.inputHeight = 720; d.outputWidth = 1920; d.outputHeight = 1080; d.requiresSynchronousInitialization = YES;
    id<MTL4FXTemporalScaler> s = [d newTemporalScalerWithDevice:dev compiler:compiler]; check(s != nil, "MTL4FXTemporalScaler created"); if (!s) return;
    auto rw = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite; auto color = tex(MTLPixelFormatRGBA16Float, 1280, 720, rw | s.colorTextureUsage, MTLStorageModePrivate), depth = tex(MTLPixelFormatR32Float, 1280, 720, rw | s.depthTextureUsage, MTLStorageModePrivate),
        motion = tex(MTLPixelFormatRG16Float, 1280, 720, rw | s.motionTextureUsage, MTLStorageModePrivate), out = tex(MTLPixelFormatRGBA16Float, 1920, 1080, rw | s.outputTextureUsage, MTLStorageModePrivate);
    auto rb = buf(1920 * 1080 * 8); auto fence = [dev newFence]; auto pso = cpso(probe, "fx_input"); auto h = heap(2); double hz = double([dev queryTimestampFrequency]); std::vector<double> ms; int bad = 0;
    auto halton = [](int i, int b) { float f = 1, r = 0; for (; i; i /= b) { f /= b; r += f * (i % b); } return r - 0.5f; };
    for (int i = 0; i < 40; i++) { Params p{}; p.color = color.gpuResourceID; p.depth = depth.gpuResourceID; p.motion = motion.gpuResourceID; p.jitter[0] = halton(i % 16 + 1, 2); p.jitter[1] = halton(i % 16 + 1, 3); auto pb = buf(sizeof p, &p); auto t = table(); [t setAddress:pb.gpuAddress atIndex:0];
        run(gfx, [&](id<MTL4CommandBuffer> cb) { auto e = [cb computeCommandEncoder]; [e setComputePipelineState:pso]; [e setArgumentTable:t]; [e dispatchThreads:MTLSizeMake(1280, 720, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)]; [e updateFence:fence afterEncoderStages:kDispatch]; [e endEncoding];
            s.colorTexture = color; s.depthTexture = depth; s.motionTexture = motion; s.outputTexture = out; s.inputContentWidth = 1280; s.inputContentHeight = 720; s.jitterOffsetX = -p.jitter[0]; s.jitterOffsetY = -p.jitter[1]; s.motionVectorScaleX = 1; s.motionVectorScaleY = 1; s.reset = i == 0; s.fence = fence;
            [cb writeTimestampIntoHeap:h atIndex:0]; [s encodeToCommandBuffer:cb]; [cb writeTimestampIntoHeap:h atIndex:1];
            auto c = [cb computeCommandEncoder]; [c waitForFence:fence beforeEncoderStages:kBlit]; [c copyFromTexture:out sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(1920, 1080, 1) toBuffer:rb destinationOffset:0 destinationBytesPerRow:1920 * 8 destinationBytesPerImage:0]; [c endEncoding]; });
        auto* v = (const MTL4TimestampHeapEntry*)[h resolveCounterRange:NSMakeRange(0, 2)].bytes; if (i >= 8) ms.push_back(double(v[1].timestamp - v[0].timestamp) / hz * 1e3); }
    auto* o = (__fp16*)rb.contents; double err = 0; int n = 0;   // 16 input pixels per cell is 24 output pixels
    for (int y = 60; y < 1020; y += 7) for (int x = 60; x < 1860; x += 7) { int fx_ = x % 24, fy = y % 24; if (fx_ < 6 || fx_ > 17 || fy < 6 || fy > 17) continue; float want = ((x / 24 + y / 24) & 1) ? 1.0f : 0.1f; double e = std::fabs(float(o[(y * 1920 + x) * 4]) - want); err = std::max(err, e); bad += e > 0.05; n++; }
    std::sort(ms.begin(), ms.end()); printf("  1280x720 -> 1920x1080, %d interior samples, max error %.4f; scaler alone (mostly idle GPU) median %.3f ms\n", n, err, ms[ms.size() / 2]); check(bad == 0, "temporal scaler output matches the pattern after 40 jittered frames");
}
static void alpha() {
    const uint32_t tris = 200000, N = 1024 * 1024; std::mt19937 rng(1); std::uniform_real_distribution<float> u(-1, 1);
    std::vector<float> v, uv, mask(64 * 64); for (uint32_t t = 0; t < tris; t++) { float c[3] = {u(rng), u(rng), u(rng)}; for (int k = 0; k < 9; k++) v.push_back(c[k % 3] + u(rng) * 0.06f); const float w[6] = {0, 0, 1, 0, 0, 1}; uv.insert(uv.end(), w, w + 6); }
    for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++) mask[y * 64 + x] = ((x / 4 + y / 4) % 3) ? 0.0f : 1.0f;   // about a third covered, like sparse leaves
    struct Ray { float o[3], tmin, d[3], tmax; }; std::vector<Ray> r(N); for (auto& a : r) { a = {{u(rng), u(rng), u(rng)}, 0.001f, {}, 10}; float l; do { for (float& x : a.d) x = u(rng); l = a.d[0] * a.d[0] + a.d[1] * a.d[1] + a.d[2] * a.d[2]; } while (l > 1 || l < 0.01f); for (float& x : a.d) x /= std::sqrt(l); }
    auto vb = buf(v.size() * 4, v.data()), ub = buf(uv.size() * 4, uv.data()), rb = buf(N * 32, r.data()); auto mt = tex(MTLPixelFormatR32Float, 64, 64, MTLTextureUsageShaderRead); [mt replaceRegion:MTLRegionMake2D(0, 0, 64, 64) mipmapLevel:0 withBytes:mask.data() bytesPerRow:256];
    struct { uint64_t uvs; MTLResourceID mask; } aa = {ub.gpuAddress, mt.gpuResourceID}; auto ab = buf(sizeof aa, &aa); auto l = lib("alpha", false);
    for (bool opaque : {false, true}) { auto bd = triDesc(vb, tris, opaque); auto blas = alloc(bd); auto td = instDesc({{blas.as, MTLPackedFloat3Make(0, 0, 0)}}); auto tlas = alloc(td);
        run(gfx, [&](id<MTL4CommandBuffer> cb) { auto e = [cb computeCommandEncoder]; [e buildAccelerationStructure:blas.as descriptor:bd scratchBuffer:range(blas.scratch)]; intra(e, kAS, kAS); [e buildAccelerationStructure:tlas.as descriptor:td scratchBuffer:range(tlas.scratch)]; [e endEncoding]; });
        id<MTLBuffer> res[2]; double med[2] = {};
        for (int q = 0; q < 2; q++) { auto pso = cpso(l, q ? "query" : "isect", q ? nil : @[fn(l, "alpha_isect")]); if (!pso) { check(false, "pipeline with linked intersection function"); return; }
            res[q] = buf(N * 8); struct { MTLResourceID tlas; uint64_t rays, result, tables, args; } p = {tlas.as.gpuResourceID, rb.gpuAddress, res[q].gpuAddress, 0, ab.gpuAddress}; static std::vector<id> keep;
            if (!q) { MTLIntersectionFunctionTableDescriptor* fd = [MTLIntersectionFunctionTableDescriptor new]; fd.functionCount = 1; auto ift = [pso newIntersectionFunctionTableWithDescriptor:fd]; auto fh = [pso functionHandleWithName:@"alpha_isect"]; check(ift && fh, "intersection function table and handle from a Metal 4 pipeline"); if (!ift || !fh) return;
                [ift setFunction:fh atIndex:0]; [ift setBuffer:ab offset:0 atIndex:0]; [residency addAllocation:ift]; keep.push_back(ift); MTLResourceID rid = ift.gpuResourceID; auto tb = buf(8, &rid); p.tables = tb.gpuAddress; keep.push_back(tb); }
            auto pb = buf(sizeof p, &p); auto t = table(); [t setAddress:pb.gpuAddress atIndex:0]; std::vector<double> ms; const int reps = 4;   // several dispatches per commit keep the GPU clock up
            for (int i = 0; i < 12; i++) { double x = run(gfx, [&](id<MTL4CommandBuffer> cb) { auto e = [cb computeCommandEncoder]; [e setComputePipelineState:pso]; [e setArgumentTable:t]; for (int k = 0; k < reps; k++) { [e dispatchThreadgroups:MTLSizeMake(128, 128, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)]; intra(e, kDispatch, kDispatch); } [e endEncoding]; }); if (i >= 2) ms.push_back(x / reps); }
            std::sort(ms.begin(), ms.end()); med[q] = ms[ms.size() / 2]; }
        auto *a = (float*)res[0].contents, *b = (float*)res[1].contents; size_t hits = 0, bad = 0; for (uint32_t i = 0; i < N; i++) { hits += b[i * 2] >= 0; bad += a[i * 2] != b[i * 2] || (a[i * 2] >= 0 && a[i * 2 + 1] != b[i * 2 + 1]); }
        printf("  %s: 1 M incoherent rays, 200 k triangles, hits %zu, differing results %zu; intersector %.2f ms, RayQuery %.2f ms, ratio %.2f\n", opaque ? "opaque geometry" : "alpha-tested", hits, bad, med[0], med[1], med[1] / med[0]); check(bad <= N / 100000, "intersector and query agree"); }
}
int main(int argc, char** argv) { @autoreleasepool {
    dir = argc > 1 ? argv[1] : "out"; dev = MTLCreateSystemDefaultDevice(); compiler = [dev newCompilerWithDescriptor:[MTL4CompilerDescriptor new] error:nil]; residency = [dev newResidencySetWithDescriptor:[MTLResidencySetDescriptor new] error:nil];
    printf("device %s, macOS %s, family Metal4 %d, Apple9 %d\n", dev.name.UTF8String, NSProcessInfo.processInfo.operatingSystemVersionString.UTF8String, [dev supportsFamily:MTLGPUFamilyMetal4], [dev supportsFamily:MTLGPUFamilyApple9]);
    gfx = makeQueue(); async_ = makeQueue(); probe = lib("probe", true); if (!probe) return 1;
    std::set<std::string> want(argv + std::min(argc, 2), argv + argc);
    struct { const char* n; void (*f)(); } all[] = {{"rays", rays}, {"indirect", indirect}, {"hazards", hazards}, {"timers", timers}, {"draw", draw}, {"queues", queues}, {"fx", fx}, {"alpha", alpha}};
    for (auto& s : all) if (want.empty() || want.count(s.n)) { printf("%s\n", s.n); @autoreleasepool { s.f(); } fflush(stdout); }
    printf("failures: %d\n", failures); return failures != 0;
} }
