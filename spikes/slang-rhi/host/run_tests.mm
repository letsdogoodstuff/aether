// Executes the Metal output of every spike shader and checks results against CPU expectations.
// usage: run_tests <dir-with-metallibs> [test ...]
#import <Metal/Metal.h>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <string>
#include <vector>
#include <set>
#include <functional>
#include <simd/simd.h>

static id<MTLDevice> dev;
static id<MTLCommandQueue> queue;
static std::string dir;
static int failures = 0;
static std::string current;

static void check(bool ok, const char* what) {
    if (!ok) { failures++; printf("  FAIL %s: %s\n", current.c_str(), what); }
}
static id<MTLLibrary> lib(const std::string& name) {
    NSError* e = nil;
    NSString* p = [NSString stringWithUTF8String:(dir + "/" + name + ".metallib").c_str()];
    id<MTLLibrary> l = [dev newLibraryWithURL:[NSURL fileURLWithPath:p] error:&e];
    if (!l) printf("  library load failed: %s\n", e.localizedDescription.UTF8String);
    return l;
}
static id<MTLComputePipelineState> cpso(id<MTLLibrary> l, const char* fn) {
    NSError* e = nil;
    id<MTLFunction> f = [l newFunctionWithName:@(fn)];
    if (!f) { printf("  no function %s\n", fn); return nil; }
    id<MTLComputePipelineState> p = [dev newComputePipelineStateWithFunction:f error:&e];
    if (!p) printf("  pipeline failed: %s\n", e.localizedDescription.UTF8String);
    return p;
}
static id<MTLBuffer> buf(size_t n, const void* data = nullptr) {
    id<MTLBuffer> b = [dev newBufferWithLength:n options:MTLResourceStorageModeShared];
    if (data) memcpy(b.contents, data, n); else memset(b.contents, 0, n);
    return b;
}
static id<MTLTexture> tex(MTLPixelFormat f, int w, int h, MTLTextureUsage usage) {
    MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:f width:w height:h mipmapped:NO];
    d.usage = usage; d.storageMode = MTLStorageModeShared;
    return [dev newTextureWithDescriptor:d];
}
static id<MTLTexture> solid(float v) {
    id<MTLTexture> t = tex(MTLPixelFormatRGBA32Float, 1, 1, MTLTextureUsageShaderRead);
    float px[4] = {v, v, v, v};
    [t replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:px bytesPerRow:16];
    return t;
}
static bool finish(id<MTLCommandBuffer> cb) {
    [cb commit]; [cb waitUntilCompleted];
    if (cb.status != MTLCommandBufferStatusCompleted) {
        printf("  command buffer error: %s\n", cb.error.localizedDescription.UTF8String); return false;
    }
    return true;
}
static bool run(id<MTLComputePipelineState> p, MTLSize groups, MTLSize tg,
                const std::function<void(id<MTLComputeCommandEncoder>)>& bind) {
    if (!p) return false;
    id<MTLCommandBuffer> cb = [queue commandBuffer];
    id<MTLComputeCommandEncoder> e = [cb computeCommandEncoder];
    [e setComputePipelineState:p];
    bind(e);
    [e dispatchThreadgroups:groups threadsPerThreadgroup:tg];
    [e endEncoding];
    return finish(cb);
}

// ---------------------------------------------------------------- compute / atomics / groupshared
static void compute(const std::string& name) {
    const uint32_t N = 256, G = N / 64;
    std::vector<uint32_t> in(N); for (uint32_t i = 0; i < N; i++) in[i] = i * 3 + 1;
    uint32_t params[2] = {N, 1000};
    auto pb = buf(8, params), ib = buf(N * 4, in.data()), ob = buf((N + G) * 4), cb_ = buf(8);
    auto l = lib(name); if (!l) { check(false, "lib"); return; }
    check(run(cpso(l, "computeMain"), MTLSizeMake(G, 1, 1), MTLSizeMake(64, 1, 1), [&](id<MTLComputeCommandEncoder> e) {
        [e setBuffer:pb offset:0 atIndex:0]; [e setBuffer:ib offset:0 atIndex:1];
        [e setBuffer:ob offset:0 atIndex:2]; [e setBuffer:cb_ offset:0 atIndex:3];
    }), "run");
    auto* o = (uint32_t*)ob.contents; auto* c = (uint32_t*)cb_.contents;
    bool ok = true;
    for (uint32_t g = 0; g < G; g++) {
        uint32_t sum = 0;
        for (uint32_t i = 0; i < 64; i++) { sum += in[g * 64 + i]; ok &= o[g * 64 + i] == in[g * 64 + 63 - i] + 1000; }
        ok &= o[N + g] == sum;
    }
    check(ok, "groupshared/barrier values");
    check(c[0] == N && c[1] == N - 1, "buffer atomics");
}

// ---------------------------------------------------------------- parameter blocks
struct MaterialAB {
    simd_float4 color; MTLResourceID tex; MTLResourceID smp; uint64_t data;
    struct { simd_float4 tint; uint64_t extra; } inner;
};
static void paramblock() {
    auto l = lib("paramblock"); if (!l) { check(false, "lib"); return; }
    MTLSamplerDescriptor* sd = [MTLSamplerDescriptor new]; sd.supportArgumentBuffers = YES;
    id<MTLSamplerState> smp = [dev newSamplerStateWithDescriptor:sd];
    std::vector<id<MTLResource>> res;
    auto make = [&](float k) {
        MaterialAB m{};
        simd_float4 d = simd_make_float4(k * 3), ex = simd_make_float4(k * 5);
        auto t = solid(k * 2); auto db = buf(16, &d), eb = buf(16, &ex);
        m.color = simd_make_float4(k); m.tex = t.gpuResourceID; m.smp = smp.gpuResourceID;
        m.data = db.gpuAddress; m.inner.tint = simd_make_float4(k * 4); m.inner.extra = eb.gpuAddress;
        res.push_back(t); res.push_back(db); res.push_back(eb);
        return buf(sizeof m, &m);
    };
    auto a = make(1), b = make(100); auto ob = buf(32);
    check(run(cpso(l, "computeMain"), MTLSizeMake(1, 1, 1), MTLSizeMake(1, 1, 1), [&](id<MTLComputeCommandEncoder> e) {
        [e setBuffer:a offset:0 atIndex:0]; [e setBuffer:b offset:0 atIndex:1]; [e setBuffer:ob offset:0 atIndex:2];
        for (auto r : res) [e useResource:r usage:MTLResourceUsageRead];
    }), "run");
    auto* o = (float*)ob.contents;
    check(o[0] == 15 && o[4] == 1500, "parameter block values (expected 15, 1500)");
    printf("  paramblock: %g %g (sizeof host block %zu)\n", o[0], o[4], sizeof(MaterialAB));
}

// ---------------------------------------------------------------- bindless
struct Heap { std::vector<id<MTLTexture>> t; std::vector<id<MTLBuffer>> b; };
static Heap heap(int n) {
    Heap h;
    for (int i = 0; i < n; i++) { simd_float4 v = simd_make_float4(1000.0f * i); h.t.push_back(solid(i + 1)); h.b.push_back(buf(16, &v)); }
    return h;
}
static void useHeap(id<MTLComputeCommandEncoder> e, const Heap& h) {
    for (auto t : h.t) [e useResource:t usage:MTLResourceUsageRead];
    for (auto b : h.b) [e useResource:b usage:MTLResourceUsageRead];
}
static void bindlessResult(id<MTLBuffer> ob, const std::vector<uint32_t>& idx) {
    auto* o = (float*)ob.contents; bool ok = true;
    for (int i = 0; i < 64; i++) ok &= o[i * 4] == float(idx[i] + 1) + 1000.0f * idx[i];
    check(ok, "bindless values");
}
static void bindless_array() {
    auto l = lib("bindless_array"); if (!l) { check(false, "lib"); return; }
    Heap h = heap(128);
    struct { MTLResourceID t[128]; uint64_t b[128]; } args;
    for (int i = 0; i < 128; i++) { args.t[i] = h.t[i].gpuResourceID; args.b[i] = h.b[i].gpuAddress; }
    std::vector<uint32_t> idx(64); for (int i = 0; i < 64; i++) idx[i] = (i * 37) % 128;
    auto ab = buf(sizeof args, &args), ib = buf(256, idx.data()), ob = buf(64 * 16);
    check(run(cpso(l, "computeMain"), MTLSizeMake(1, 1, 1), MTLSizeMake(64, 1, 1), [&](id<MTLComputeCommandEncoder> e) {
        [e setBuffer:ab offset:0 atIndex:0]; [e setBuffer:ib offset:0 atIndex:1]; [e setBuffer:ob offset:0 atIndex:2];
        useHeap(e, h);
    }), "run");
    bindlessResult(ob, idx);
}
static void bindless_handle() {
    auto l = lib("bindless_handle"); if (!l) { check(false, "lib"); return; }
    Heap h = heap(8);
    struct { MTLResourceID t; uint64_t b; } table[8];
    for (int i = 0; i < 8; i++) table[i] = {h.t[i].gpuResourceID, h.b[i].gpuAddress};
    std::vector<uint32_t> idx(64); for (int i = 0; i < 64; i++) idx[i] = i % 8;
    auto tb = buf(sizeof table, table), ob = buf(64 * 16);
    check(run(cpso(l, "computeMain"), MTLSizeMake(1, 1, 1), MTLSizeMake(64, 1, 1), [&](id<MTLComputeCommandEncoder> e) {
        [e setBuffer:tb offset:0 atIndex:0]; [e setBuffer:ob offset:0 atIndex:1];
        useHeap(e, h);
    }), "run");
    bindlessResult(ob, idx);
}
static void pointers() {
    auto l = lib("pointers"); if (!l) { check(false, "lib"); return; }
    std::vector<id<MTLBuffer>> res; uint64_t table[16];
    for (int i = 0; i < 8; i++) {
        simd_float4 pos[4]; for (int j = 0; j < 4; j++) pos[j] = simd_make_float4(i * 10.0f + j);
        uint32_t ix[3] = {0, uint32_t(i % 4), 0};
        auto p = buf(sizeof pos, pos), q = buf(sizeof ix, ix);
        table[i * 2] = p.gpuAddress; table[i * 2 + 1] = q.gpuAddress; res.push_back(p); res.push_back(q);
    }
    auto tb = buf(sizeof table, table), ob = buf(64 * 16);
    check(run(cpso(l, "computeMain"), MTLSizeMake(1, 1, 1), MTLSizeMake(64, 1, 1), [&](id<MTLComputeCommandEncoder> e) {
        [e setBuffer:tb offset:0 atIndex:0]; [e setBuffer:ob offset:0 atIndex:1];
        for (auto r : res) [e useResource:r usage:MTLResourceUsageRead];
    }), "run");
    auto* o = (float*)ob.contents; bool ok = true;
    for (int i = 0; i < 64; i++) ok &= o[i * 4] == (i % 8) * 10.0f + (i % 8) % 4;
    check(ok, "pointer chasing values");
}

// ---------------------------------------------------------------- wave ops
static void wave() {
    auto l = lib("wave"); if (!l) { check(false, "lib"); return; }
    auto p = cpso(l, "computeMain"); auto ob = buf(32 * 8 * 4);
    check(run(p, MTLSizeMake(1, 1, 1), MTLSizeMake(32, 1, 1), [&](id<MTLComputeCommandEncoder> e) { [e setBuffer:ob offset:0 atIndex:0]; }), "run");
    auto* o = (uint32_t*)ob.contents; bool ok = p.threadExecutionWidth == 32;
    for (uint32_t i = 0; i < 32; i++) {
        uint32_t* r = o + i * 8; uint32_t lane = r[1];
        ok &= r[0] == 32 && r[2] == 32 && r[3] == lane && r[4] == 31 && r[6] == 32 && r[7] == 1;
    }
    check(ok, "wave values");
    printf("  wave: simd width %lu\n", (unsigned long)p.threadExecutionWidth);
}

// ---------------------------------------------------------------- 16-bit
static void types16() {
    auto l = lib("types16"); if (!l) { check(false, "lib"); return; }
    struct S { __fp16 a, b; int16_t c; uint16_t d; } in[4];
    for (int i = 0; i < 4; i++) in[i] = {__fp16(i + 0.5f), __fp16(2), int16_t(-i), uint16_t(100)};
    auto ib = buf(sizeof in, in), of = buf(16), ou = buf(8);
    check(run(cpso(l, "computeMain"), MTLSizeMake(1, 1, 1), MTLSizeMake(4, 1, 1), [&](id<MTLComputeCommandEncoder> e) {
        [e setBuffer:ib offset:0 atIndex:0]; [e setBuffer:of offset:0 atIndex:1]; [e setBuffer:ou offset:0 atIndex:2];
    }), "run");
    auto* f = (__fp16*)of.contents; auto* u = (uint16_t*)ou.contents; bool ok = true;
    for (int i = 0; i < 4; i++) ok &= float(f[i * 2]) == (i + 0.5f) * 2 && float(f[i * 2 + 1]) == i + 2.5f && u[i] == 100 - i;
    check(ok, "16-bit values");
}

// ---------------------------------------------------------------- texture read-write
static void texrw() {
    auto l = lib("texrw"); if (!l) { check(false, "lib"); return; }
    const int W = 8;
    auto accum = tex(MTLPixelFormatR32Float, W, W, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite);
    auto color = tex(MTLPixelFormatRGBA16Float, W, W, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite); // RWTexture2D emits access::read_write
    auto atom = tex(MTLPixelFormatR32Uint, W, W, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite | MTLTextureUsageShaderAtomic);
    auto src = tex(MTLPixelFormatRGBA32Float, W, W, MTLTextureUsageShaderRead);
    MTLRegion all = MTLRegionMake2D(0, 0, W, W);
    std::vector<float> a(64, 41), s(256, 0.25f); std::vector<uint32_t> z(64, 0);
    [accum replaceRegion:all mipmapLevel:0 withBytes:a.data() bytesPerRow:W * 4];
    [src replaceRegion:all mipmapLevel:0 withBytes:s.data() bytesPerRow:W * 16];
    [atom replaceRegion:all mipmapLevel:0 withBytes:z.data() bytesPerRow:W * 4];
    check(run(cpso(l, "computeMain"), MTLSizeMake(1, 1, 1), MTLSizeMake(8, 8, 1), [&](id<MTLComputeCommandEncoder> e) {
        [e setTexture:accum atIndex:0]; [e setTexture:color atIndex:1]; [e setTexture:atom atIndex:2]; [e setTexture:src atIndex:3];
    }), "run");
    __fp16 c[4]; uint32_t n;
    [accum getBytes:a.data() bytesPerRow:W * 4 fromRegion:all mipmapLevel:0];
    [color getBytes:c bytesPerRow:8 fromRegion:MTLRegionMake2D(3, 3, 1, 1) mipmapLevel:0];
    [atom getBytes:&n bytesPerRow:4 fromRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0];
    check(a[10] == 42 && float(c[0]) == 0.5f && n == 64, "texture read/write/atomic");
}

// ---------------------------------------------------------------- raster
static id<MTLRenderPipelineState> rpso(MTLRenderPipelineDescriptor* d) {
    NSError* e = nil; auto p = [dev newRenderPipelineStateWithDescriptor:d error:&e];
    if (!p) printf("  render pipeline failed: %s\n", e.localizedDescription.UTF8String);
    return p;
}
static id<MTLRenderCommandEncoder> pass(id<MTLCommandBuffer> cb, id<MTLTexture> t) {
    MTLRenderPassDescriptor* r = [MTLRenderPassDescriptor new];
    r.colorAttachments[0].texture = t; r.colorAttachments[0].loadAction = MTLLoadActionClear;
    r.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0); r.colorAttachments[0].storeAction = MTLStoreActionStore;
    return [cb renderCommandEncoderWithDescriptor:r];
}
static void raster() {
    auto l = lib("raster"); if (!l) { check(false, "lib"); return; }
    MTLRenderPipelineDescriptor* d = [MTLRenderPipelineDescriptor new];
    d.vertexFunction = [l newFunctionWithName:@"vertexMain"]; d.fragmentFunction = [l newFunctionWithName:@"fragmentMain"];
    d.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
    MTLVertexDescriptor* v = [MTLVertexDescriptor vertexDescriptor];
    v.attributes[0].format = MTLVertexFormatFloat2; v.attributes[0].bufferIndex = 30;
    v.attributes[1].format = MTLVertexFormatFloat2; v.attributes[1].offset = 8; v.attributes[1].bufferIndex = 30;
    v.layouts[30].stride = 16; d.vertexDescriptor = v;
    auto p = rpso(d); if (!p) { check(false, "pipeline"); return; }
    float verts[] = {-1, -1, 0, 0, 3, -1, 2, 0, -1, 3, 0, 2};
    auto t = solid(2);
    MTLSamplerDescriptor* sd = [MTLSamplerDescriptor new]; sd.supportArgumentBuffers = YES;
    auto smp = [dev newSamplerStateWithDescriptor:sd];
    struct { simd_float4 tint; MTLResourceID tex, smp; } g = {simd_make_float4(0.5f, 1, 2, 1), t.gpuResourceID, smp.gpuResourceID};
    auto gb = buf(sizeof g, &g), vb = buf(sizeof verts, verts);
    auto rt = tex(MTLPixelFormatRGBA32Float, 8, 8, MTLTextureUsageRenderTarget);
    auto cb = [queue commandBuffer]; auto e = pass(cb, rt);
    [e setRenderPipelineState:p];
    [e setVertexBuffer:vb offset:0 atIndex:30];
    [e setVertexBuffer:gb offset:0 atIndex:0]; [e setFragmentBuffer:gb offset:0 atIndex:0];
    [e useResource:t usage:MTLResourceUsageRead stages:MTLRenderStageFragment];
    [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [e endEncoding]; check(finish(cb), "run");
    float px[4]; [rt getBytes:px bytesPerRow:16 fromRegion:MTLRegionMake2D(4, 4, 1, 1) mipmapLevel:0];
    check(px[0] == 1 && px[1] == 2 && px[2] == 4, "raster pixel");
}
static void mesh(const std::string& name) {
    auto l = lib(name); if (!l) { check(false, "lib"); return; }
    MTLMeshRenderPipelineDescriptor* d = [MTLMeshRenderPipelineDescriptor new];
    d.objectFunction = [l newFunctionWithName:@"taskMain"]; d.meshFunction = [l newFunctionWithName:@"meshMain"];
    d.fragmentFunction = [l newFunctionWithName:@"fragmentMain"];
    d.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
    NSError* err = nil; MTLAutoreleasedRenderPipelineReflection refl = nil;
    auto p = [dev newRenderPipelineStateWithMeshDescriptor:d options:MTLPipelineOptionNone reflection:&refl error:&err];
    if (!p) { printf("  mesh pipeline failed: %s\n", err.localizedDescription.UTF8String); check(false, "pipeline"); return; }
    auto rt = tex(MTLPixelFormatRGBA32Float, 16, 16, MTLTextureUsageRenderTarget);
    auto cb = [queue commandBuffer]; auto e = pass(cb, rt);
    [e setRenderPipelineState:p];
    [e drawMeshThreadgroups:MTLSizeMake(1, 1, 1) threadsPerObjectThreadgroup:MTLSizeMake(1, 1, 1) threadsPerMeshThreadgroup:MTLSizeMake(1, 1, 1)];
    [e endEncoding]; check(finish(cb), "run");
    float px[4], corner[4];
    [rt getBytes:px bytesPerRow:16 fromRegion:MTLRegionMake2D(8, 8, 1, 1) mipmapLevel:0];
    [rt getBytes:corner bytesPerRow:16 fromRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0];
    check(px[1] == 1 && px[3] == 1 && corner[3] == 0, "mesh pixels");
}

// ---------------------------------------------------------------- ray tracing
struct AS { id<MTLAccelerationStructure> tlas; std::vector<id<MTLResource>> res; };
static id<MTLAccelerationStructure> buildAS(MTLAccelerationStructureDescriptor* d) {
    MTLAccelerationStructureSizes s = [dev accelerationStructureSizesWithDescriptor:d];
    auto a = [dev newAccelerationStructureWithSize:s.accelerationStructureSize];
    auto scratch = [dev newBufferWithLength:std::max<NSUInteger>(s.buildScratchBufferSize, 16) options:MTLResourceStorageModePrivate];
    auto cb = [queue commandBuffer]; auto e = [cb accelerationStructureCommandEncoder];
    [e buildAccelerationStructure:a descriptor:d scratchBuffer:scratch scratchBufferOffset:0];
    [e endEncoding]; finish(cb); return a;
}
// Scene: a triangle instanced twice (second rotated 90 deg) and one procedural box.
struct Inst { float tx, ty, tz; int rot; uint32_t userId; int blas; };
static const Inst kInst[3] = {{-0.5f, -0.5f, 0.0f, 0, 2, 0}, {0.5f, 0.5f, 1.0f, 1, 1, 0}, {0.5f, -0.5f, 2.0f, 0, 3, 1}};
static const float kTri[9] = {-0.45f, -0.45f, 0, 0.45f, -0.45f, 0, 0.0f, 0.45f, 0};
static AS scene() {
    AS out;
    auto vb = buf(sizeof kTri, kTri);
    MTLAccelerationStructureTriangleGeometryDescriptor* g = [MTLAccelerationStructureTriangleGeometryDescriptor descriptor];
    g.vertexBuffer = vb; g.vertexStride = 12; g.triangleCount = 1; g.opaque = NO;
    MTLPrimitiveAccelerationStructureDescriptor* pd = [MTLPrimitiveAccelerationStructureDescriptor descriptor];
    pd.geometryDescriptors = @[g];
    auto tri = buildAS(pd);
    MTLAxisAlignedBoundingBox box; box.min = MTLPackedFloat3Make(-0.3f, -0.3f, -0.1f); box.max = MTLPackedFloat3Make(0.3f, 0.3f, 0.1f);
    auto bb = buf(sizeof box, &box);
    MTLAccelerationStructureBoundingBoxGeometryDescriptor* bg = [MTLAccelerationStructureBoundingBoxGeometryDescriptor descriptor];
    bg.boundingBoxBuffer = bb; bg.boundingBoxCount = 1; bg.opaque = NO;
    MTLPrimitiveAccelerationStructureDescriptor* bd = [MTLPrimitiveAccelerationStructureDescriptor descriptor];
    bd.geometryDescriptors = @[bg];
    auto aabb = buildAS(bd);
    MTLAccelerationStructureUserIDInstanceDescriptor in[3] = {};
    for (int i = 0; i < 3; i++) {
        float c = kInst[i].rot ? 0 : 1, s = kInst[i].rot ? 1 : 0;
        in[i].transformationMatrix.columns[0] = MTLPackedFloat3Make(c, s, 0);
        in[i].transformationMatrix.columns[1] = MTLPackedFloat3Make(-s, c, 0);
        in[i].transformationMatrix.columns[2] = MTLPackedFloat3Make(0, 0, 1);
        in[i].transformationMatrix.columns[3] = MTLPackedFloat3Make(kInst[i].tx, kInst[i].ty, kInst[i].tz);
        in[i].mask = 0xFF; in[i].userID = kInst[i].userId; in[i].accelerationStructureIndex = kInst[i].blas;
        in[i].options = MTLAccelerationStructureInstanceOptionNone;
    }
    auto ib = buf(sizeof in, in);
    MTLInstanceAccelerationStructureDescriptor* id_ = [MTLInstanceAccelerationStructureDescriptor descriptor];
    id_.instanceDescriptorType = MTLAccelerationStructureInstanceDescriptorTypeUserID;
    id_.instanceDescriptorBuffer = ib; id_.instanceDescriptorStride = sizeof in[0]; id_.instanceCount = 3;
    id_.instancedAccelerationStructures = @[tri, aabb];
    out.tlas = buildAS(id_); out.res = {tri, aabb};
    return out;
}
struct Expect { int inst = -1; float t = -1, u = 0, v = 0, ox = 0, oy = 0; };
// alphaThreshold: non-null for the alpha-tested variant; boxes: whether procedural boxes are committed.
static Expect cpuTrace(float px, float py, const float* alphaThreshold, bool boxes) {
    Expect best;
    for (int i = 0; i < 3; i++) {
        const Inst& n = kInst[i];
        float dx = px - n.tx, dy = py - n.ty;
        float ox = n.rot ? dy : dx, oy = n.rot ? -dx : dy;   // inverse rotation
        float t = n.tz + 1.0f;
        Expect h; h.inst = i; h.t = t; h.ox = ox; h.oy = oy;
        if (n.blas == 0) {
            float ax = kTri[0], ay = kTri[1], e1x = kTri[3] - ax, e1y = kTri[4] - ay, e2x = kTri[6] - ax, e2y = kTri[7] - ay;
            float det = e1x * e2y - e1y * e2x;
            h.u = ((ox - ax) * e2y - (oy - ay) * e2x) / det; h.v = (e1x * (oy - ay) - e1y * (ox - ax)) / det;
            if (h.u < 0 || h.v < 0 || h.u + h.v > 1) continue;
            if (alphaThreshold && !(h.u < alphaThreshold[n.userId])) continue;
        } else if (!boxes || std::fabs(ox) > 0.3f || std::fabs(oy) > 0.3f) continue;
        if (best.inst < 0 || t < best.t) best = h;
    }
    return best;
}
static void ray_point(int i, float& x, float& y) { x = (i % 8 + 0.5f) / 8 * 2 - 1; y = (i / 8 + 0.5f) / 8 * 2 - 1; }
static bool near_(float a, float b) { return std::fabs(a - b) < 1e-4f; }

// Simple query: scene at buffer(0), output at buffer(1). Commits every non-opaque triangle, ignores boxes.
static void rayquery(const std::string& name) {
    auto l = lib(name); if (!l) { check(false, "lib"); return; }
    AS s = scene(); auto ob = buf(64 * 16);
    check(run(cpso(l, "computeMain"), MTLSizeMake(1, 1, 1), MTLSizeMake(64, 1, 1), [&](id<MTLComputeCommandEncoder> e) {
        [e setAccelerationStructure:s.tlas atBufferIndex:0]; [e setBuffer:ob offset:0 atIndex:1];
        for (auto r : s.res) [e useResource:r usage:MTLResourceUsageRead];
    }), "run");
    auto* o = (float*)ob.contents; int hits = 0, bad = 0;
    for (int i = 0; i < 64; i++) {
        float x, y; ray_point(i, x, y); Expect h = cpuTrace(x, y, nullptr, false); float* r = o + i * 4;
        bool ok = h.inst < 0 ? (r[0] == -1)
            : near_(r[0], h.t) && near_(r[1], kInst[h.inst].userId + 100.0f * h.inst) && near_(r[2], h.u) && near_(r[3], h.v);
        hits += h.inst >= 0; bad += !ok;
    }
    check(bad == 0, "ray hits differ from CPU reference");
    printf("  %s: %d/64 rays hit, %d mismatches\n", name.c_str(), hits, bad);
}

static int checkFull(const float* o, int stride, int& hits, int& fronts, bool full) {
    const float thr[4] = {0, 2.0f, 0.4f, 0};
    int bad = 0; hits = 0; fronts = 0;
    for (int i = 0; i < 64; i++) {
        float x, y; ray_point(i, x, y); Expect h = cpuTrace(x, y, thr, true); const float* r = o + i * stride;
        bool ok;
        if (h.inst < 0) ok = r[1] == 0;
        else {
            bool isBox = kInst[h.inst].blas == 1;
            ok = near_(r[0], h.t) && r[1] == (isBox ? 2 : 1) && r[2] == kInst[h.inst].userId && r[3] == 0;
            if (full) ok = ok && near_(r[4], h.ox) && near_(r[5], h.oy) && near_(r[6], 0)
                            && near_(r[8], x) && near_(r[9], y) && near_(r[10], kInst[h.inst].tz);
            if (full && !isBox) fronts += r[7] != 0;
            hits++;
        }
        bad += !ok;
    }
    return bad;
}
// Parameter block at buffer(0) {AS, materials*}, output at buffer(1).
static void rayquery_full(const std::string& name, bool fragment) {
    auto l = lib(name); if (!l) { check(false, "lib"); return; }
    AS s = scene();
    float mats[16] = {0, 0, 0, 0, 2.0f, 0, 0, 0, 0.4f, 0, 0, 0, 0, 0, 0, 0};
    auto mb = buf(sizeof mats, mats);
    struct { MTLResourceID tlas; uint64_t materials; } pb = {s.tlas.gpuResourceID, mb.gpuAddress};
    auto pbb = buf(sizeof pb, &pb), ob = buf(64 * 48);
    check(run(cpso(l, "computeMain"), MTLSizeMake(1, 1, 1), MTLSizeMake(64, 1, 1), [&](id<MTLComputeCommandEncoder> e) {
        [e setBuffer:pbb offset:0 atIndex:0]; [e setBuffer:ob offset:0 atIndex:1];
        [e useResource:s.tlas usage:MTLResourceUsageRead]; [e useResource:mb usage:MTLResourceUsageRead];
        for (auto r : s.res) [e useResource:r usage:MTLResourceUsageRead];
    }), "run");
    int hits, fronts; int bad = checkFull((float*)ob.contents, 12, hits, fronts, true);
    check(bad == 0, "compute results differ from CPU reference");
    printf("  %s compute: %d/64 hit, %d mismatches, %d front-facing triangle hits\n", name.c_str(), hits, bad, fronts);
    if (!fragment) return;
    MTLRenderPipelineDescriptor* d = [MTLRenderPipelineDescriptor new];
    d.vertexFunction = [l newFunctionWithName:@"vertexMain"]; d.fragmentFunction = [l newFunctionWithName:@"fragmentMain"];
    d.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
    auto p = rpso(d); if (!p) { check(false, "fragment pipeline"); return; }
    auto rt = tex(MTLPixelFormatRGBA32Float, 8, 8, MTLTextureUsageRenderTarget);
    auto cb = [queue commandBuffer]; auto e = pass(cb, rt);
    [e setRenderPipelineState:p]; [e setFragmentBuffer:pbb offset:0 atIndex:0];
    [e setFragmentBuffer:ob offset:0 atIndex:1];  // Slang passes every referenced-module global to every entry point
    [e useResource:s.tlas usage:MTLResourceUsageRead stages:MTLRenderStageFragment];
    [e useResource:mb usage:MTLResourceUsageRead stages:MTLRenderStageFragment];
    for (auto r : s.res) [e useResource:r usage:MTLResourceUsageRead stages:MTLRenderStageFragment];
    [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [e endEncoding]; check(finish(cb), "fragment run");
    float px[64 * 4]; [rt getBytes:px bytesPerRow:128 fromRegion:MTLRegionMake2D(0, 0, 8, 8) mipmapLevel:0];
    // Fragment row 0 is the top of the image (y = +1); flip to match the compute ray order.
    float flipped[64 * 4];
    for (int row = 0; row < 8; row++) memcpy(flipped + row * 32, px + (7 - row) * 32, 128);
    bad = checkFull(flipped, 4, hits, fronts, false);
    check(bad == 0, "fragment results differ from CPU reference");
    printf("  %s fragment: %d/64 hit, %d mismatches\n", name.c_str(), hits, bad);
}

// Fallback (a): Slang -> SPIR-V -> SPIRV-Cross MSL. Different binding model (descriptor sets become argument buffers).
static void rayquery_cross(bool full) {
    auto l = lib(full ? "rayquery_full.cross" : "rayquery.cross"); if (!l) { check(false, "lib"); return; }
    AS s = scene();
    float mats[16] = {0, 0, 0, 0, 2.0f, 0, 0, 0, 0.4f, 0, 0, 0, 0, 0, 0, 0};
    auto mb = buf(sizeof mats, mats), ob = buf(64 * 48);
    auto run_ = run(cpso(l, full ? "computeMain" : "main0"), MTLSizeMake(1, 1, 1), MTLSizeMake(64, 1, 1), [&](id<MTLComputeCommandEncoder> e) {
        if (full) {
            uint64_t set0 = ob.gpuAddress;
            struct { MTLResourceID tlas; uint64_t mats; } set1 = {s.tlas.gpuResourceID, mb.gpuAddress};
            [e setBytes:&set0 length:8 atIndex:0]; [e setBytes:&set1 length:sizeof set1 atIndex:1];
        } else {
            struct { MTLResourceID tlas; uint64_t out; } set0 = {s.tlas.gpuResourceID, ob.gpuAddress};
            [e setBytes:&set0 length:sizeof set0 atIndex:0];
        }
        [e useResource:s.tlas usage:MTLResourceUsageRead]; [e useResource:mb usage:MTLResourceUsageRead];
        [e useResource:ob usage:MTLResourceUsageWrite];
        for (auto r : s.res) [e useResource:r usage:MTLResourceUsageRead];
    });
    check(run_, "run");
    auto* o = (float*)ob.contents;
    if (full) {
        int hits, fronts; int bad = checkFull(o, 12, hits, fronts, true);
        check(bad == 0, "results differ from CPU reference");
        printf("  spirv-cross full: %d/64 hit, %d mismatches\n", hits, bad);
    } else {
        int bad = 0;
        for (int i = 0; i < 64; i++) {
            float x, y; ray_point(i, x, y); Expect h = cpuTrace(x, y, nullptr, false);
            bad += !(h.inst < 0 ? o[i * 4] == -1 : near_(o[i * 4], h.t));
        }
        check(bad == 0, "results differ from CPU reference");
    }
}

int main(int argc, char** argv) {
    @autoreleasepool {
        if (argc < 2) { fprintf(stderr, "usage: run_tests <dir> [test ...]\n"); return 2; }
        dir = argv[1];
        dev = MTLCreateSystemDefaultDevice(); queue = [dev newCommandQueue];
        printf("device %s, raytracing %d, argbuffer tier %ld\n", dev.name.UTF8String, dev.supportsRaytracing, (long)dev.argumentBuffersSupport + 1);
        std::set<std::string> want(argv + 2, argv + argc);
        auto t = [&](const char* n, const std::function<void()>& f) {
            if (!want.empty() && !want.count(n)) return;
            current = n; int before = failures; @autoreleasepool { f(); }
            printf("%s %s\n", failures == before ? "PASS" : "FAIL", n);
        };
        t("compute", [] { compute("compute"); });
        t("compute_portable", [] { compute("compute_portable"); });
        t("paramblock", paramblock);
        t("bindless_array", bindless_array);
        t("bindless_handle", bindless_handle);
        t("pointers", pointers);
        t("wave", wave);
        t("types16", types16);
        t("texrw", texrw);
        t("raster", raster);
        t("mesh", [] { mesh("mesh"); });
        { // Expected failure (Slang bug repro): must NOT link.
            current = "mesh_shared_struct (expected failure)"; int before = failures; if (want.empty()) mesh("mesh_shared_struct");
            if (want.empty()) { bool broke = failures > before; failures = before + (broke ? 0 : 1); printf("%s mesh_shared_struct\n", broke ? "XFAIL" : "XPASS"); } }
        t("rayquery", [] { rayquery("rayquery"); });
        t("rayquery_full", [] { rayquery_full("rayquery_full", true); });
        t("rayquery_cross", [] { rayquery_cross(false); });
        t("rayquery_full_cross", [] { rayquery_cross(true); });
        printf("failures: %d\n", failures);
        return failures ? 1 : 0;
    }
}
