// The compiler: diagnostics, dependencies, cache and reflection. No GPU.
#include <fstream>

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
struct Inner { float4 a; uint b; }
struct P { float4x4 m; float3 v; float w; uint n; Texture2D<float4> t; SamplerState s; RWStructuredBuffer<float> o; DescriptorHandle<Texture2D<float>> h; uint* ptr; Texture2D<float> many[4]; Inner inner; }
ParameterBlock<P> params;
StructuredBuffer<uint> data;
RaytracingAccelerationStructure scene;
[shader("compute")][numthreads(8, 4, 2)] void cs(uint3 id : SV_DispatchThreadID) { params.o[id.x] = params.w + data[id.x]; }
[shader("vertex")] float4 vs(uint id : SV_VertexID) : SV_Position { return params.m[id & 3]; }
[shader("fragment")] float4 fs() : SV_Target { return params.inner.a; }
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
                                      {"o", "buffer", 104, 8}, {"h", "texture", 112, 8}, {"ptr", "pointer", 120, 8}, {"many", "texture", 128, 32}, {"inner", "data", 160, 32}};
    REQUIRE(p.bindings[0].fields.size() == expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const rhi::ShaderField& f = p.bindings[0].fields[i];
        CAPTURE(f.name);
        CHECK(f.name == expected[i].name);
        CHECK(f.type == expected[i].type);
        CHECK(f.offset == expected[i].offset);
        CHECK(f.size == expected[i].size);
    }
    CHECK(p.bindings[0].size == 192);

    // A package keeps all of it.
    const rhi::ShaderProgram copy = test::ok(shader::read_package(shader::write_package(p)));
    CHECK(copy.code == p.code);
    CHECK(shader::write_package(copy) == shader::write_package(p));
    std::string damaged = shader::write_package(p);
    damaged[damaged.size() - 5] ^= 1;
    CHECK(test::errors(shader::read_package(damaged)).front().message.contains("hash"));
    CHECK_FALSE(shader::read_package("").has_value());
    CHECK_FALSE(shader::read_package("AETHERSHADER 1\n{}\n").has_value());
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
    rejects("parameter.slang", "RWStructuredBuffer<float> o;\n[shader(\"compute\")][numthreads(1,1,1)] void f(uniform float x) { o[0] = x; }\n", "is uniform");
}
