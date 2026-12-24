// The compiler: diagnostics, dependencies, cache and reflection. No GPU.
#include <chrono>
#include <cstdlib>
#include <format>
#include <fstream>
#include <thread>

#include "aether/shader/compiler.h"
#include "aether/shader/package.h"
#include "support.h"

using namespace aether;
namespace fs = std::filesystem;
namespace {

struct Folder {
    fs::path path;
    explicit Folder(std::string_view name) : path(fs::path(AETHER_TEST_BUILD_DIR) / name) {
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~Folder() { fs::remove_all(path); }
    fs::path write(std::string_view name, std::string_view text) const {
        const fs::path file = path / name;
        fs::create_directories(file.parent_path());
        std::ofstream(file, std::ios::binary) << text;
        return file;
    }
};

constexpr std::string_view kMain = R"(import lib;
#include "common.h"
struct P { RWStructuredBuffer<float> o; }
ParameterBlock<P> p;
[shader("compute")][numthreads(4, 2, 1)]
void main_cs(uint3 id : SV_DispatchThreadID) { p.o[id.x] = twice(SCALE); }
)";
constexpr std::string_view kLib = "module lib;\npublic float twice(float x) { return x * 2; }\n";

const shader::Diagnostic* find_error(const shader::CompileOutput& out, std::string_view text) {
    for (const auto& d : out.diagnostics)
        if (d.severity == shader::Severity::error && d.message.contains(text)) return &d;
    return nullptr;
}

}  // namespace

TEST_CASE("a syntax or type error is reported with file, line and message") {
    const Folder folder("diagnostics");
    folder.write("lib.slang", kLib);
    folder.write("common.h", "#define SCALE 3.0\n");
    shader::Compiler compiler;
    const auto broken = folder.write("broken.slang", "import lib;\n[shader(\"compute\")][numthreads(1,1,1)]\nvoid main_cs()\n{\n    float x = twice(missing);\n}\n");
    auto out = compiler.compile({.source = broken});
    CHECK_FALSE(out.program);
    const auto* d = find_error(out, "missing");
    REQUIRE(d != nullptr);
    CHECK(d->file == broken.string());
    CHECK(d->line == 5);
    CHECK(d->column == 21);
    CHECK(d->code == "E30015");
    const Errors errors = shader::to_errors(out.diagnostics);
    CHECK(errors.front().code == ErrorCode::compile_failed);
    CHECK(errors.front().path == broken.string() + ":5:21");

    // An error in an imported module names that module.
    folder.write("lib.slang", "module lib;\n\npublic float twice(float x) { return y * 2; }\n");
    out = compiler.compile({.source = folder.write("main.slang", kMain)});
    CHECK_FALSE(out.program);
    d = find_error(out, "'y'");
    REQUIRE(d != nullptr);
    CHECK(fs::path(d->file).filename() == "lib.slang");
    CHECK(d->line == 3);

    CHECK(find_error(compiler.compile({.source = folder.path / "absent.slang"}), "cannot read") != nullptr);
    CHECK(find_error(compiler.compile({.source = folder.write("empty.slang", "int f() { return 1; }\n")}), "[shader(...)]") != nullptr);
    folder.write("lib.slang", kLib);
    CHECK(find_error(compiler.compile({.source = folder.path / "main.slang", .entry_points = {"nope"}}), "no entry point 'nope'") != nullptr);
}

TEST_CASE("file hashes are SHA-256") {
    const Folder folder("hash");
    // FIPS 180-4 examples, and lengths around the padding limits as computed by `shasum -a 256`.
    const std::vector<std::pair<std::string, std::string_view>> known{
        {"", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
        {"abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
        {"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"},
        {std::string(55, 'a'), "9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318"}, {std::string(63, 'a'), "7d3e74a05d7db15bce4ad9ec0658ea98e3f06eeecf16b4c6fff2da457ddc2f34"}, {std::string(64, 'a'), "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb"}, {std::string(1000, 'a'), "41edece42d63e8d9bf515a9ba6932e1c20cbc9f5a5d134645adb5db1b9737ea3"}};
    for (const auto& [text, hash] : known) CHECK(shader::hash_file(folder.write("f", text)) == hash);
    CHECK(shader::hash_file(folder.path / "absent").empty());
}

TEST_CASE("the cache returns the same program until something that matters changes") {
    const Folder folder("cache");
    const fs::path main = folder.write("src/main.slang", kMain), lib = folder.write("src/lib.slang", kLib), header = folder.write("src/common.h", "#define SCALE 3.0\n");
    const shader::CompilerDesc desc{.cache_dir = folder.path / "cache"};
    const shader::CompileRequest request{.source = main, .include_dirs = {folder.path / "first"}};
    auto compiler = std::make_unique<shader::Compiler>(desc);
    const auto first = compiler->compile(request);
    REQUIRE(first.program);
    CHECK_FALSE(first.from_cache);

    compiler = std::make_unique<shader::Compiler>(desc);  // as in a new process
    const auto second = compiler->compile(request);
    REQUIRE(second.program);
    CHECK(second.from_cache);
    CHECK(second.program->code == first.program->code);
    CHECK(second.program->bindings.size() == 1);
    CHECK(second.dependencies.size() == first.dependencies.size());
    MESSAGE("compile ", first.milliseconds, " ms, cache hit ", second.milliseconds, " ms");

    const auto cached = [&](const shader::CompileRequest& r) {
        const auto out = compiler->compile(r);
        REQUIRE(out.program);
        return out.from_cache;
    };
    SUBCASE("the source") {
        folder.write("src/main.slang", std::string(kMain) + "// more\n");
        CHECK_FALSE(cached(request));
        folder.write("src/main.slang", kMain);
        CHECK(cached(request));  // both versions are kept
    }
    SUBCASE("an included file") {
        folder.write("src/common.h", "#define SCALE 4.0\n");
        CHECK_FALSE(cached(request));
        CHECK(cached(request));
    }
    SUBCASE("an imported module") {
        folder.write("src/lib.slang", "module lib;\npublic float twice(float x) { return x + x; }\n");
        CHECK_FALSE(cached(request));
    }
    SUBCASE("a new file that shadows an included one") {
        fs::remove(header);
        folder.write("second/common.h", "#define SCALE 5.0\n");
        shader::CompileRequest two = request;
        two.include_dirs.push_back(folder.path / "second");
        CHECK_FALSE(cached(two));
        CHECK(cached(two));
        folder.write("first/common.h", "#define SCALE 6.0\n");  // found before "second"
        CHECK_FALSE(cached(two));
        CHECK(compiler->compile(two).program->code.contains("6.0"));
    }
    SUBCASE("defines and the format") {
        shader::CompileRequest changed = request;
        changed.defines = {{"UNUSED", "1"}};
        CHECK_FALSE(cached(changed));
        CHECK(cached(request));
    }
    SUBCASE("a damaged cache entry is compiled again") {
        for (const auto& entry : fs::directory_iterator(desc.cache_dir))
            if (entry.path().extension() == ".shader") std::ofstream(entry.path(), std::ios::app) << "x";
        CHECK_FALSE(cached(request));
        CHECK(cached(request));
    }
    CHECK(fs::exists(lib));
}

TEST_CASE("the cache forgets what was not used for longest") {
    const Folder folder("trim");
    const fs::path cache = folder.path / "cache";
    const auto source = [&](int i) { return folder.write("s" + std::to_string(i) + ".slang", "RWStructuredBuffer<uint> o;\n[shader(\"compute\")][numthreads(1,1,1)] void f() { o[0] = " + std::to_string(i) + "; }\n"); };
    const auto bytes = [&] {
        std::uint64_t sum = 0;
        for (const auto& e : fs::directory_iterator(cache)) sum += e.path().extension() == ".txt" ? 0 : e.file_size();
        return sum;
    };
    std::uint64_t one = 0;
    {
        shader::Compiler compiler({.cache_dir = cache});
        REQUIRE(compiler.compile({.source = source(0)}).program);
        one = bytes();
    }
    folder.write("cache/note.txt", "not from the cache");
    // Room for six. A new process does not know how much there is, and has to look.
    const shader::CompilerDesc small{.cache_dir = cache, .max_cache_bytes = one * 13 / 2};
    std::uint64_t most = 0;
    for (int i = 1; i < 20; ++i) {
        shader::Compiler compiler(small);
        CHECK(compiler.compile({.source = source(0)}).from_cache);  // used all the time, so it stays
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        CHECK_FALSE(compiler.compile({.source = source(i)}).from_cache);
        most = std::max(most, bytes());
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(most <= small.max_cache_bytes);
    CHECK(most > one * 4);
    shader::Compiler compiler(small);
    CHECK(compiler.compile({.source = source(19)}).from_cache);
    CHECK_FALSE(compiler.compile({.source = source(1)}).from_cache);
    CHECK(fs::exists(cache / "note.txt"));
}

TEST_CASE("a metallib belongs to the compiler that made it") {
    const std::string& version = shader::Compiler::metal_version();
    MESSAGE(version);
    CHECK(version.contains("metal version"));
}

TEST_CASE("a warning of Apple's compiler is told once and stops only a build") {
    if (shader::Compiler::metal_version().empty()) return test::skip("this computer has no compiler for metallibs");
    const Folder folder("warned");
    // Slang gives the old value a name and never reads it.
    const fs::path source = folder.write("count.slang", "RWStructuredBuffer<uint> o;\n[shader(\"compute\")][numthreads(1, 1, 1)]\nvoid f() { InterlockedAdd(o[0], 1); }\n");
    Logger log;
    shader::Compiler compiler({.logger = &log});
    for (int i = 0; i < 2; ++i) {
        const auto out = compiler.compile({.source = source, .format = rhi::ShaderFormat::metallib});
        REQUIRE(out.program.has_value());
        REQUIRE_FALSE(out.diagnostics.empty());
        const auto& d = out.diagnostics.front();
        CHECK(shader::is_passed_on_warning(d));
        CHECK(d.file == source.string());
        CHECK(d.line == 3);
        CHECK_MESSAGE(d.message.contains("unused variable"), d.message);
    }
    const auto said = log.query();
    REQUIRE(said.size() == 1);
    CHECK(said[0].level == LogLevel::warn);
    CHECK_MESSAGE(said[0].message.starts_with("count.slang: 1 warning, the first in line 3: metal "), said[0].message);

    const auto build = [&](const char* form) {
        const std::string words = std::format("\"{}\" \"{}\" -o \"{}\" {} 2> \"{}\"", AETHER_SHADERC, source.string(), (folder.path / "count.shader").string(), form, (folder.path / "said").string());
        return std::system(words.c_str());
    };
    CHECK(build("") != 0);
    CHECK_FALSE(fs::exists(folder.path / "count.shader"));
    CHECK(build("--msl") == 0);
}

TEST_CASE("defines reach the shader") {
    const Folder folder("defines");
    const fs::path source = folder.write("a.slang", "RWStructuredBuffer<uint> o;\n[shader(\"compute\")][numthreads(N, 1, 1)] void f(uint3 i : SV_DispatchThreadID) { o[i.x] = N; }\n");
    shader::Compiler compiler;
    const auto out = compiler.compile({.source = source, .defines = {{"N", "37"}}});
    REQUIRE(out.program);
    CHECK(out.program->entry_point("f")->group_size == std::array<std::uint32_t, 3>{37, 1, 1});
}

TEST_CASE("reflection gives slots, byte offsets and stages") {
    const Folder folder("reflection");
    const fs::path source = folder.write("r.slang", R"(
struct Inner { float3 a; uint b; float3x3 c; uint2 d[2]; bool e; half2 f; }
struct P { float4x4 m; float3 v; float w; uint n; Texture2D<float4> t; SamplerState s; RWStructuredBuffer<float> o; DescriptorHandle<Texture2D<float>> h; uint* ptr; Texture2D<float> many[4]; Inner inner; }
ParameterBlock<P> params;
StructuredBuffer<uint> data;
RaytracingAccelerationStructure scene;
[shader("compute")][numthreads(8, 4, 2)] void cs(uint3 id : SV_DispatchThreadID) { params.o[id.x] = params.w + data[id.x]; }
[shader("vertex")] float4 vs(uint id : SV_VertexID) : SV_Position { return params.m[id & 3]; }
[shader("fragment")] float4 fs() : SV_Target { return float4(params.inner.a, 1); }
)");
    shader::Compiler compiler;
    const auto out = compiler.compile({.source = source});
    for (const auto& d : out.diagnostics) MESSAGE(d.message);
    REQUIRE(out.program);
    const rhi::ShaderProgram& p = *out.program;
    REQUIRE(p.bindings.size() == 3);
    CHECK(p.bindings[0].kind == rhi::BindingKind::block);
    CHECK(p.bindings[1].kind == rhi::BindingKind::buffer);
    CHECK(p.bindings[2].kind == rhi::BindingKind::acceleration_structure);
    CHECK(p.entry_point("cs")->group_size == std::array<std::uint32_t, 3>{8, 4, 2});
    CHECK(p.entry_point("vs")->stage == rhi::ShaderStage::vertex);
    CHECK(p.entry_point("fs")->stage == rhi::ShaderStage::fragment);
    struct Field { const char* name; const char* type; std::uint32_t offset, size; };
    const std::vector<Field> expected{{"m", "data", 0, 64}, {"v", "data", 64, 12}, {"w", "data", 80, 4}, {"n", "data", 84, 4}, {"t", "texture", 88, 8}, {"s", "sampler", 96, 8},
                                      {"o", "buffer", 104, 8}, {"h", "texture", 112, 8}, {"ptr", "pointer", 120, 8}, {"many", "texture", 128, 32}, {"inner", "data", 160, 112}};
    REQUIRE(p.bindings[0].fields.size() == expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const rhi::ShaderField& f = p.bindings[0].fields[i];
        CAPTURE(f.name);
        CHECK(f.name == expected[i].name);
        CHECK(f.type == expected[i].type);
        CHECK(f.offset == expected[i].offset);
        CHECK(f.size == expected[i].size);
    }
    CHECK(p.bindings[0].size == 272);
    const auto layout = [&](std::size_t field) { return p.bindings[0].fields[field].layout; };
    using rhi::Scalars;
    CHECK(layout(0) == std::vector<Scalars>{{0, 4, 16}});
    CHECK(layout(1) == std::vector<Scalars>{{0, 4, 3}});
    CHECK(layout(7) == std::vector<Scalars>{{0, 8, 1}});
    CHECK(layout(9) == std::vector<Scalars>{{0, 8, 4}});
    CHECK(layout(10) == std::vector<Scalars>{{0, 4, 3}, {16, 4, 1}, {32, 4, 3}, {48, 4, 3}, {64, 4, 3}, {80, 4, 4}, {96, 1, 1}, {100, 2, 2}});

    // A package keeps all of it.
    const rhi::ShaderProgram copy = test::ok(shader::read_package(shader::write_package(p)));
    CHECK(copy.code == p.code);
    CHECK(shader::write_package(copy) == shader::write_package(p));
    std::string damaged = shader::write_package(p);
    damaged[damaged.size() - 5] ^= 1;
    CHECK(test::errors(shader::read_package(damaged)).front().message.contains("hash"));
    CHECK_FALSE(shader::read_package("").has_value());
    CHECK_FALSE(shader::read_package("AETHERSHADER 3\n{}\n").has_value());
    // Any flipped bit and any missing end is noticed, in the description as in the code.
    const std::string good = shader::write_package(p);
    int accepted = 0;
    for (std::size_t at = 0; at < good.size(); ++at) {
        std::string bad = good;
        bad[at] = static_cast<char>(bad[at] ^ (1 << at % 8));
        accepted += shader::read_package(bad).has_value();
    }
    for (std::size_t size = 0; size < good.size(); size += 7) accepted += shader::read_package(std::string_view(good).substr(0, size)).has_value();
    CHECK(accepted == 0);
}

TEST_CASE("a package for D3D12 says where everything lies, and one for Metal has nothing of that") {
    using rhi::NativeKind;
    rhi::ShaderProgram p{.name = "both", .format = rhi::ShaderFormat::dxil, .code = std::string("first\0second", 12)};
    p.entry_points = {{.name = "a", .stage = rhi::ShaderStage::vertex, .code_offset = 0, .code_size = 6}, {.name = "b", .stage = rhi::ShaderStage::compute, .group_size = {8, 4, 1}, .code_offset = 6, .code_size = 6}};
    rhi::ShaderBinding block{.name = "params", .kind = rhi::BindingKind::block, .size = 32, .native_space = 1, .native_size = 24};
    block.fields.push_back({.name = "inner", .type = "Inner", .offset = 0, .size = 32, .layout = {{0, 4, 2}},
                            .native = {{NativeKind::numbers, false, 0, 16, 8}, {NativeKind::texture, true, 8, 2, 0}, {NativeKind::buffer, false, 16, 0, 48}, {NativeKind::sampler, false, 24, 1, 0}}});
    p.bindings = {block, {.name = "out", .kind = rhi::BindingKind::buffer, .native_index = 3, .size = 4, .writable = true}};
    const std::string written = shader::write_package(p);
    const rhi::ShaderProgram copy = test::ok(shader::read_package(written));
    CHECK(copy.format == rhi::ShaderFormat::dxil);
    CHECK(copy.code == p.code);
    REQUIRE(copy.entry_points.size() == 2);
    CHECK(copy.entry_points[1].code_offset == 6);
    CHECK(copy.entry_points[1].code_size == 6);
    REQUIRE(copy.bindings.size() == 2);
    CHECK(copy.bindings[0].fields.at(0).native == block.fields[0].native);
    CHECK(copy.bindings[0].native_space == 1);
    CHECK(copy.bindings[0].native_size == 24);
    CHECK_FALSE(copy.bindings[0].writable);
    CHECK(copy.bindings[1].writable);
    CHECK(shader::write_package(copy) == written);
    // Code that is not there is never read.
    p.entry_points[1].code_size = 7;
    CHECK(test::errors(shader::read_package(shader::write_package(p))).front().message.contains("entry point"));
    p.entry_points[1].code_size = 0;
    CHECK_FALSE(shader::read_package(shader::write_package(p)).has_value());

    const Folder folder("metal_package");
    folder.write("lib.slang", kLib);
    folder.write("common.h", "#define SCALE 3.0\n");
    shader::Compiler compiler;
    const auto metal = compiler.compile({.source = folder.write("main.slang", kMain)});
    REQUIRE(metal.program);
    const std::string package = shader::write_package(*metal.program);
    CHECK_FALSE(package.contains("\"native\""));
    CHECK_FALSE(package.contains("\"native_s"));
    CHECK_FALSE(package.contains("\"code\""));
}

TEST_CASE("a C++ struct must match the shader's inside nested structs too") {
    const Folder folder("nested");
    const fs::path source = folder.write("n.slang", R"(
struct Light { float3 color; float intensity; float radius; uint kind; }
struct P { Light light; Light more[2]; float3x3 turn; RWStructuredBuffer<float> o; }
ParameterBlock<P> p;
[shader("compute")][numthreads(1, 1, 1)] void f() { p.o[0] = p.light.radius + p.more[1].intensity + p.turn[1][2]; }
)");
    shader::Compiler compiler;
    const auto out = compiler.compile({.source = source});
    REQUIRE(out.program);
    const rhi::ShaderBinding& block = *out.program->binding("p");
    // color at 0, intensity at 16, radius at 20, kind at 24, size 32: a float3 takes 16 bytes.
    struct Good { float color[3]; alignas(16) float intensity; float radius; std::uint32_t kind; };
    struct Tight { std::array<float, 3> color; float intensity, radius; std::uint32_t kind; std::array<float, 2> end; };
    struct Halves { float color[3]; alignas(16) std::uint16_t intensity[2]; float radius; std::uint32_t kind; };
    struct Row { alignas(16) std::array<float, 3> v; };
    struct Tight4 { std::array<float, 4> v; };
    const auto check = [&]<class L, class M>(L, M) {
        struct Host { L light; std::array<L, 2> more; std::array<M, 3> turn; std::uint64_t o, last; };
        return rhi::check_block(block, sizeof(Host), {AETHER_HOST_FIELD(Host, light), AETHER_HOST_FIELD(Host, more), AETHER_HOST_FIELD(Host, turn), AETHER_HOST_FIELD(Host, o)});
    };
    test::ok(check(Good{}, Row{}));
    // Every member starts where the shader has a number too, so only the one in its padding gives this away.
    const Errors tight = test::errors(check(Tight{}, Row{}));
    REQUIRE(tight.size() == 2);
    CHECK(tight[0].path == "p.light");
    CHECK(tight[0].message.contains("C++ has a value of 4 bytes at 12"));
    CHECK(tight[1].path == "p.more");
    CHECK(test::errors(check(Halves{}, Row{})).front().message.contains("at 16 the shader has a value of 4 bytes, C++ one of 2"));
    const Errors rows = test::errors(check(Good{}, Tight4{}));
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].path == "p.turn");
}

TEST_CASE("globals the RHI cannot bind are errors") {
    const Folder folder("globals");
    shader::Compiler compiler;
    const std::string entry = "RWStructuredBuffer<float> o;\n[shader(\"compute\")][numthreads(1,1,1)] void f() { o[0] = ";
    const auto rejects = [&](std::string_view name, const std::string& text, std::string_view message) {
        const auto out = compiler.compile({.source = folder.write(name, text)});
        CHECK_FALSE(out.program);
        CHECK(find_error(out, message) != nullptr);
    };
    rejects("texture.slang", "Texture2D<float> t;\n" + entry + "t.Load(int3(0)); }\n", "'t' must be a ParameterBlock");
    rejects("unbounded.slang", "Texture2D<float> t[];\n" + entry + "t[3].Load(int3(0)); }\n", "'t' must be a ParameterBlock");
    rejects("uniform.slang", "uniform float x;\n" + entry + "x; }\n", "must be a ParameterBlock");
    // On Metal these would be bound one by one, and nobody does that: the shader would read zeros.
    rejects("constants.slang", "struct C { float4 tint; Texture2D<float> t; }\nConstantBuffer<C> c;\n" + entry + "c.t.Load(int3(0)) * c.tint.x; }\n", "'c' contains resources");
    rejects("nested.slang", "struct I { SamplerState s[2]; }\nstruct C { float4 tint; I i; }\nConstantBuffer<C> c;\n" + entry + "c.tint.x; }\n", "'c' contains resources");
    rejects("cbuffer.slang", "cbuffer c { float4 tint; RWStructuredBuffer<float> t; }\n" + entry + "t[0] * tint.x; }\n", "contains resources");
    const auto plain = compiler.compile({.source = folder.write("plain.slang", "struct C { float4 tint; DescriptorHandle<Texture2D<float>> h; uint* p; }\nConstantBuffer<C> c;\n" + entry + "c.tint.x + *c.p; }\n")});
    CHECK(plain.program);
    rejects("parameter.slang", "RWStructuredBuffer<float> o;\n[shader(\"compute\")][numthreads(1,1,1)] void f(uniform float x) { o[0] = x; }\n", "is uniform");
}
