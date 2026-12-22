// In-process Slang compile -> MSL -> MTLLibrary -> pipeline, repeated with edited source, plus reflection.
// usage: reload <shader-dir>
#import <Metal/Metal.h>
#include <slang-com-ptr.h>
#include <slang.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
using Slang::ComPtr;
static double nowMs() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
static std::string slurp(const std::string& p) { std::ifstream f(p); std::stringstream s; s << f.rdbuf(); return s.str(); }

// The session must outlive the program: getLayout() on a linked program whose session was released crashes.
struct Out { std::string msl; ComPtr<slang::ISession> session; ComPtr<slang::IComponentType> linked; };
static bool compile(slang::IGlobalSession* global, const std::string& src, const char* entry, Out& out, std::string* diagText = nullptr) {
    slang::TargetDesc target = {}; target.format = SLANG_METAL; target.profile = global->findProfile("metallib_3_1");
    slang::SessionDesc sd = {}; sd.targets = &target; sd.targetCount = 1;
    ComPtr<slang::ISession>& session = out.session; global->createSession(sd, session.writeRef());   // fresh session = no stale module cache
    ComPtr<slang::IBlob> diag;
    slang::IModule* m = session->loadModuleFromSourceString("m", "m.slang", src.c_str(), diag.writeRef());
    if (!m) { if (diagText && diag) *diagText = (const char*)diag->getBufferPointer(); return false; }
    ComPtr<slang::IEntryPoint> ep; m->findEntryPointByName(entry, ep.writeRef());
    slang::IComponentType* parts[] = {m, ep.get()};
    ComPtr<slang::IComponentType> composite; session->createCompositeComponentType(parts, 2, composite.writeRef(), diag.writeRef());
    if (!composite || SLANG_FAILED(composite->link(out.linked.writeRef(), diag.writeRef()))) return false;
    ComPtr<slang::IBlob> code;
    if (SLANG_FAILED(out.linked->getEntryPointCode(0, 0, code.writeRef(), diag.writeRef()))) return false;
    out.msl.assign((const char*)code->getBufferPointer(), code->getBufferSize());
    return true;
}
static void reflect(slang::IComponentType* linked) {
    slang::ProgramLayout* l = linked->getLayout();
    for (unsigned i = 0; i < l->getParameterCount(); i++) {
        auto* p = l->getParameterByIndex(i); auto* t = p->getTypeLayout();
        printf("  param %-8s category=%d index=%u\n", p->getName(), (int)p->getCategory(), p->getBindingIndex());
        if (t->getKind() == slang::TypeReflection::Kind::ParameterBlock) {
            auto* e = t->getElementTypeLayout();
            printf("    block argument-buffer size=%zu\n", e->getSize(slang::ParameterCategory::MetalArgumentBufferElement));
            for (unsigned f = 0; f < e->getFieldCount(); f++) {
                auto* fl = e->getFieldByIndex(f);
                printf("    field %-10s argbuf-id=%zu uniform-offset=%zu\n", fl->getName(),
                       fl->getOffset(slang::ParameterCategory::MetalArgumentBufferElement), fl->getOffset(slang::ParameterCategory::Uniform));
            }
        }
    }
    auto* e = l->getEntryPointByIndex(0); SlangUInt tg[3]; e->getComputeThreadGroupSize(3, tg);
    printf("  entry %s threads %llu x %llu x %llu\n", e->getName(), (unsigned long long)tg[0], (unsigned long long)tg[1], (unsigned long long)tg[2]);
}
int main(int argc, char** argv) { @autoreleasepool {
    std::string dir = argv[1];
    id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
    double t0 = nowMs(); ComPtr<slang::IGlobalSession> global; slang::createGlobalSession(global.writeRef());
    printf("slang %s: createGlobalSession %.1f ms\n", global->getBuildTagString(), nowMs() - t0);

    std::string base = slurp(dir + "/rayquery_full.slang");
    // Synthetic large kernel: 300 distinct functions, ~3k lines, all reachable.
    std::ostringstream big; big << "RWStructuredBuffer<float4> o;\n";
    for (int i = 0; i < 300; i++)
        big << "float4 f" << i << "(float4 x) {\n  for (int k = 0; k < 4; k++) {\n    x = sin(x * " << i + 1 << ".5) + x.yzwx * 0.25;\n"
            << "    x += normalize(x.xyz + 1e-3).xyzz;\n    x = lerp(x, x.wzyx, 0.3);\n  }\n  return x;\n}\n";
    big << "[shader(\"compute\")][numthreads(8,8,1)] void computeMain(uint3 id : SV_DispatchThreadID) {\n  float4 x = float4(id.xyzx);\n";
    for (int i = 0; i < 300; i++) big << "  x = f" << i << "(x); o[" << i << "] = x;\n";   // the store keeps Slang from folding the chain (see chain.slang)
    big << "  o[id.x] = x;\n}\n";

    struct Case { const char* label; std::string src; } cases[] = {{"rayquery_full.computeMain", base}, {"synthetic-3k-lines", big.str()}};
    for (auto& c : cases) {
        std::vector<double> slangMs, libMs, psoMs; size_t mslSize = 0;
        for (int i = 0; i < 11; i++) {
            // A real edit each iteration, so neither Slang nor Metal can reuse a cached result.
            std::string src = c.src; size_t at = src.find(c.src == base ? "ray.TMax = 100;" : "float4(id.xyzx)");
            // Unique per run AND per iteration: Metal keeps an on-disk cache keyed on source, which would fake the timings.
            std::string salt = std::to_string(i + 1 + 100 * (long)(arc4random() % 1000000));
            if (c.src == base) src.replace(at, 15, "ray.TMax = 100 + " + salt + " * 1e-6;");
            else src.replace(at, 15, "float4(id.xyzx) + " + salt + ".0");
            Out out; double a = nowMs();
            if (!compile(global, src, "computeMain", out)) { printf("compile failed\n"); return 1; }
            double b = nowMs(); NSError* err = nil;
            id<MTLLibrary> lib = [dev newLibraryWithSource:@(out.msl.c_str()) options:nil error:&err];
            if (!lib) { printf("%s\n", err.localizedDescription.UTF8String); return 1; }
            double d = nowMs();
            if (![dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"computeMain"] error:&err]) { printf("pso failed\n"); return 1; }
            double e = nowMs(); mslSize = out.msl.size();
            if (i == 0) { printf("%s first: slang %.1f ms, msl->lib %.1f ms, pipeline %.1f ms\n", c.label, b - a, d - b, e - d); if (c.src == base) reflect(out.linked); continue; }
            slangMs.push_back(b - a); libMs.push_back(d - b); psoMs.push_back(e - d);
        }
        auto med = [](std::vector<double>& v) { std::sort(v.begin(), v.end()); return v[v.size() / 2]; };
        double a = med(slangMs), b = med(libMs), d = med(psoMs);
        printf("%s median of 10 reloads (MSL %zu bytes): slang %.1f ms, msl->lib %.1f ms, pipeline %.1f ms, total %.1f ms\n", c.label, mslSize, a, b, d, a + b + d);
    }
    Out out; std::string diag;
    bool ok = compile(global, "[shader(\"compute\")][numthreads(1,1,1)] void computeMain() { int x = nope; }", "computeMain", out, &diag);
    printf("broken source: ok=%d, diagnostics returned in-process:\n%s", ok, diag.c_str());
}}
