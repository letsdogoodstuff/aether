// Every shader of the engine also compiles for Vulkan (SPIR-V, checked by Khronos' validator) and for D3D12 (HLSL text), and
// means the same bytes there, so that nothing comes in that only Metal can do. No GPU.
// Compiling is not running: nobody has run these on Vulkan or D3D12, and no DXC has seen the HLSL. Both stay unvalidated. For
// HLSL not even Slang's word is enough: it writes `Ptr<uint, ...>` for a pointer, which is no HLSL, and reports success.
#include <slang-com-ptr.h>
#include <slang.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <doctest/doctest.h>

namespace fs = std::filesystem;
using Slang::ComPtr;
namespace {

constexpr int kSpirv = 0, kHlsl = 1;
constexpr std::string_view kTargets[] = {"spirv", "hlsl"};

// What is known not to pass, with the reason: a file or a structure. One that passes has to go from the list.
struct Exception {
    std::string_view what, target, reason;
};
constexpr Exception kExceptions[] = {
    {"tests/rhi/shaders/group_bits.slang", "spirv", "shows the fault that rule 5 in docs/architecture/rhi.md is about"},
    {"tests/rhi/shaders/pointers.slang", "hlsl", "HLSL has no pointers; the engine's shaders use a DescriptorHandle instead"},
};

// What the engine's shaders ask of a Vulkan device, by SPIR-V's numbers. Something new here is a decision for that backend.
// RayTracingKHR comes from shaders that hold a ray scene and shoot no ray: Slang then asks for this instead of RayQueryKHR.
constexpr std::pair<std::uint32_t, std::string_view> kCapabilities[] = {
    {1, "Shader"}, {9, "Float16"}, {11, "Int64"}, {22, "Int16"}, {49, "StorageImageExtendedFormats"}, {50, "ImageQuery"},
    {55, "StorageImageReadWithoutFormat"}, {56, "StorageImageWriteWithoutFormat"}, {4427, "DrawParameters"}, {4472, "RayQueryKHR"},
    {4479, "RayTracingKHR"}, {5301, "ShaderNonUniform"}, {5302, "RuntimeDescriptorArray"}, {5307, "SampledImageArrayNonUniformIndexing"},
    {5308, "StorageBufferArrayNonUniformIndexing"}, {6016, "DotProductInputAll"}, {6019, "DotProduct"},
};

// Programs that trace rays and have an atomic with a value that is no constant, and why rule 5 of docs/architecture/rhi.md holds. One breaks it.
struct AfterRays {
    std::string_view file, entry, reason;
};
constexpr std::string_view kCells = "gi_cache.slang: each thread writes to the cell where its own ray ended, and gives the number of the picture or a hash of that place";
constexpr AfterRays kAfterRays[] = {
    {"shaders/glass_gather.slang", "gather_light", kCells},
    {"shaders/glass_gather.slang", "light_nearest", kCells},
    {"shaders/glass_gather.slang", "mirror", kCells},
    {"shaders/openness.slang", "wander_alpha", "each tile adds to the cells of its own place"},
    {"shaders/openness.slang", "wander_solid", "each tile adds to the cells of its own place"},
    {"shaders/radiance/realtime/gi_cache_light.slang", "bounce", kCells},
    {"shaders/radiance/realtime/gi_integrate.slang", "integrate", kCells},
    {"shaders/radiance/realtime/gi_integrate.slang", "integrate_switched", kCells},
    {"shaders/radiance/realtime/gi_probes_trace.slang", "trace", kCells},
    {"shaders/radiance/realtime/gi_probes_trace.slang", "trace_switched", kCells},
    {"shaders/radiance/reflections/refl_trace.slang", "go_on", "BREAKS RULE 5: adds the number of rounds to one word, kCountSecond. It came out right on an M4 (143,829 in glossy_room, as with 1 added per round), and only refl_lab reads it. The cells are right"},
    {"shaders/radiance/reflections/refl_trace.slang", "trace", kCells},
    {"tests/radiance/realtime/shaders/lookup.slang", "lookup", kCells},
    {"tests/radiance/realtime/shaders/lookup.slang", "own", kCells},
    {"tests/rhi/shaders/group_bits.slang", "by_buffer", "shows the fault"},
    {"tests/rhi/shaders/group_bits.slang", "by_ones", "the value is a bit that no ray decides; a ray decides whether it is set"},
};

struct Findings {
    std::mutex mutex;
    int entry_points = 0;
    std::map<std::pair<std::string, int>, std::string> failures;     // file or structure, and target: what is wrong
    std::set<std::string> structures;                                // all that were compared
    std::map<std::uint32_t, std::set<std::string>> capabilities;     // of SPIR-V: the engine's files that need them
    std::map<std::string, std::set<std::string>> warnings;
    std::set<std::string> after_rays;  // entries that kAfterRays should have
};

// What a program does with atomics, in SPIR-V, which has all of it in the open: rule 5 in docs/architecture/rhi.md.
struct Atomics {
    bool rays = false;
    bool group = false;   // any on groupshared memory
    bool shared = false;  // one elsewhere that combines a word with a value which is no constant
};
Atomics atomics_of(std::span<const std::uint32_t> words) {
    constexpr std::uint32_t kTypePointer = 32, kConstant = 43, kConstantNull = 46, kVariable = 59, kAccessChain = 65, kInBoundsAccessChain = 66, kFirstChange = 229, kLastChange = 242, kFirstWithValue = 234,
                            kRayQueryInitialize = 4473, kWorkgroup = 4;
    std::set<std::uint32_t> group_types, group_pointers, constants;
    Atomics found;
    for (std::size_t w = 5; w < words.size() && (words[w] >> 16) != 0; w += words[w] >> 16) {
        const std::uint32_t op = words[w] & 0xFFFF;
        const std::size_t length = words[w] >> 16;
        if (w + length > words.size()) break;
        if (op == kTypePointer && words[w + 2] == kWorkgroup) group_types.insert(words[w + 1]);
        if (op == kConstant || op == kConstantNull) constants.insert(words[w + 2]);
        if ((op == kVariable || op == kAccessChain || op == kInBoundsAccessChain) && group_types.contains(words[w + 1])) group_pointers.insert(words[w + 2]);
        if (op >= kFirstChange && op <= kLastChange && length > 3) {
            if (group_pointers.contains(words[w + 3])) found.group = true;
            else if (op >= kFirstWithValue && length > 6) found.shared |= !constants.contains(words[w + 6]);
        }
        found.rays |= op == kRayQueryInitialize;
    }
    return found;
}

std::string text_of(slang::IBlob* blob) {
    if (blob == nullptr) return {};
    std::string text(static_cast<const char*>(blob->getBufferPointer()), blob->getBufferSize());
    while (text.ends_with('\0') || text.ends_with('\n')) text.pop_back();
    return text;
}

using Numbers = std::vector<std::pair<std::size_t, std::size_t>>;  // offset and size of every number, one by one

std::size_t scalar_size(slang::TypeReflection* type) {
    using enum slang::TypeReflection::ScalarType;
    switch (type->getScalarType()) {
        case Bool: case Int8: case UInt8: return 1;
        case Int16: case UInt16: case Float16: return 2;
        case Int64: case UInt64: case Float64: return 8;
        default: return 4;
    }
}

// How a structure lies in a buffer on Metal, and in C++: vectors packed, a descriptor as 8 bytes. Slang's own reflection of
// Metal leaves descriptors out. Returns size and alignment.
std::pair<std::size_t, std::size_t> lay_out(slang::TypeReflection* type, std::size_t at, Numbers& out) {
    using Kind = slang::TypeReflection::Kind;
    const auto row = [&](std::size_t count, std::size_t start) {
        for (std::size_t i = 0; i < count; ++i) out.emplace_back(start + i * scalar_size(type), scalar_size(type));
        return count * scalar_size(type);
    };
    const auto up = [](std::size_t value, std::size_t to) { return (value + to - 1) / to * to; };
    const auto handle = [&] {  // two halves, as the other targets have it
        out.emplace_back(at, 4);
        out.emplace_back(at + 4, 4);
        return std::pair<std::size_t, std::size_t>(8, 8);
    };
    switch (type->getKind()) {
        case Kind::Struct: {
            if (type->getFieldCount() == 0) return handle();  // so Slang shows a DescriptorHandle
            std::size_t size = 0, align = 1;
            for (unsigned i = 0; i < type->getFieldCount(); ++i) {
                slang::TypeReflection* field = type->getFieldByIndex(i)->getType();
                Numbers ignored;
                const std::size_t own = lay_out(field, 0, ignored).second;
                size = up(size, own);
                size += lay_out(field, at + size, out).first;
                align = std::max(align, own);
            }
            return {up(size, align), align};
        }
        case Kind::Array: {
            Numbers ignored;
            const auto [size, align] = lay_out(type->getElementType(), 0, ignored);
            for (std::size_t i = 0; i < type->getElementCount(); ++i) lay_out(type->getElementType(), at + i * size, out);
            return {type->getElementCount() * size, align};
        }
        case Kind::Matrix: return {row(type->getRowCount() * type->getColumnCount(), at), scalar_size(type)};
        case Kind::Vector: return {row(type->getElementCount(), at), scalar_size(type)};
        case Kind::Scalar: return {row(1, at), scalar_size(type)};
        case Kind::Pointer: out.emplace_back(at, 8); return {8, 8};
        default: return handle();
    }
}

// The same as a target lays it out, by Slang's reflection.
void read_layout(slang::TypeLayoutReflection* type, std::size_t at, Numbers& out) {
    using Kind = slang::TypeReflection::Kind;
    const std::size_t scalar = scalar_size(type->getType());
    switch (type->getKind()) {
        case Kind::Struct:
            for (unsigned i = 0; i < type->getFieldCount(); ++i) read_layout(type->getFieldByIndex(i)->getTypeLayout(), at + type->getFieldByIndex(i)->getOffset(), out);
            break;
        case Kind::Array:
            for (std::size_t i = 0; i < type->getElementCount(); ++i) read_layout(type->getElementTypeLayout(), at + i * type->getElementStride(SLANG_PARAMETER_CATEGORY_UNIFORM), out);
            break;
        case Kind::Matrix:
            for (std::size_t r = 0; r < type->getRowCount(); ++r)
                for (std::size_t c = 0; c < type->getColumnCount(); ++c) out.emplace_back(at + r * (type->getSize() / type->getRowCount()) + c * scalar, scalar);
            break;
        case Kind::Vector:
            for (std::size_t i = 0; i < type->getElementCount(); ++i) out.emplace_back(at + i * scalar, scalar);
            break;
        case Kind::Scalar: out.emplace_back(at, type->getSize()); break;
        default: out.emplace_back(at, type->getSize()); break;
    }
}

// Structures in buffers are raw memory that C++ and other shaders share, so they must lie the same on every target.
void check_buffers(slang::TypeLayoutReflection* type, int target, const std::string& file, Findings& found, int depth = 0) {
    using Kind = slang::TypeReflection::Kind;
    if (type == nullptr || depth > 8) return;
    switch (type->getKind()) {
        case Kind::ParameterBlock: case Kind::ConstantBuffer: case Kind::Array: return check_buffers(type->getElementTypeLayout(), target, file, found, depth + 1);
        case Kind::Struct:
            for (unsigned i = 0; i < type->getFieldCount(); ++i) check_buffers(type->getFieldByIndex(i)->getTypeLayout(), target, file, found, depth + 1);
            return;
        case Kind::Resource: break;
        default: return;
    }
    slang::TypeLayoutReflection* element = type->getElementTypeLayout();
    if ((type->getResourceShape() & SLANG_RESOURCE_BASE_SHAPE_MASK) != SLANG_STRUCTURED_BUFFER || element == nullptr) return;
    Numbers ours, theirs;
    const std::size_t size = lay_out(element->getType(), 0, ours).first;
    read_layout(element, 0, theirs);
    const std::scoped_lock lock(found.mutex);
    found.structures.insert(std::format("{} {}", element->getName() != nullptr ? element->getName() : "?", size));
    if (ours == theirs && size == element->getStride()) return;
    const auto n = static_cast<std::size_t>(std::ranges::mismatch(ours, theirs).in1 - ours.begin());
    const auto place = [&](const Numbers& v) { return n < v.size() ? std::to_string(v[n].first) : std::string("the end"); };
    found.failures.try_emplace({element->getName() != nullptr ? element->getName() : "?", target},
                               std::format("lies differently in a buffer: {} bytes and {} there, number {} of {} at {} and {}, in {}", size,
                                           element->getStride(), n, ours.size(), place(ours), place(theirs), file));
}

void check(slang::IGlobalSession* global, const fs::path& path, Findings& found) {
    const std::string file = fs::relative(path, AETHER_SOURCE_DIR).generic_string();
    const auto fail_locked = [&](int target, const std::string& message) { found.failures.try_emplace({file, target}, message); };
    const auto fail = [&](int target, std::string message) {
        if (const std::size_t error = message.find("error"); error != std::string::npos) message.erase(0, error);  // warnings come first
        const std::scoped_lock lock(found.mutex);
        fail_locked(target, message.empty() ? "failed without a message" : message);
    };
    // Khronos' validator comes with Slang. For HLSL the counterpart would be DXC, which there is not on a Mac.
    // Vulkan packs structures in buffers more loosely by default than Metal, D3D12 and C++ do; the second option ends that. It
    // needs the feature scalarBlockLayout, in Vulkan since 1.2.
    slang::CompilerOptionEntry spirv_options[] = {{slang::CompilerOptionName::ValidateWithDownstreamCompiler, {.intValue0 = 1}},
                                                  {slang::CompilerOptionName::GLSLForceScalarLayout, {.intValue0 = 1}}};
    slang::TargetDesc targets[2];
    targets[kSpirv].format = SLANG_SPIRV;
    targets[kSpirv].profile = global->findProfile("spirv_1_5");
    targets[kSpirv].compilerOptionEntries = spirv_options;
    targets[kSpirv].compilerOptionEntryCount = 2;
    targets[kHlsl].format = SLANG_HLSL;
    targets[kHlsl].profile = global->findProfile("sm_6_6");
    const std::string shaders = AETHER_SOURCE_DIR "/shaders", modules = AETHER_SOURCE_DIR "/engine/shader/modules";
    const std::string folders[] = {shaders + "/radiance/reflections", shaders + "/radiance/realtime", shaders + "/radiance/rt_scene", shaders, modules};
    std::vector<const char*> search;
    for (const std::string& f : folders) search.push_back(f.c_str());
    const slang::PreprocessorMacroDesc macro{"AETHER_NO_POINTERS", "1"};
    slang::SessionDesc desc;
    desc.targets = targets;
    desc.targetCount = 2;
    desc.searchPaths = search.data();
    desc.searchPathCount = static_cast<SlangInt>(search.size());
    desc.preprocessorMacros = &macro;
    desc.preprocessorMacroCount = 1;
    desc.defaultMatrixLayoutMode = SLANG_MATRIX_LAYOUT_ROW_MAJOR;  // as engine/shader/src/compiler.cpp

    ComPtr<slang::ISession> session;
    ComPtr<slang::IBlob> text;
    std::stringstream source;
    source << std::ifstream(path).rdbuf();
    if (SLANG_FAILED(global->createSession(desc, session.writeRef()))) return fail(kSpirv, "no session");
    slang::IModule* module = session->loadModuleFromSourceString(path.stem().string().c_str(), path.string().c_str(), source.str().c_str(), text.writeRef());
    if (module == nullptr) {
        for (const int t : {kSpirv, kHlsl}) fail(t, text_of(text));
        return;
    }
    std::vector<ComPtr<slang::IEntryPoint>> entries(static_cast<std::size_t>(module->getDefinedEntryPointCount()));
    std::vector<slang::IComponentType*> parts{module};
    for (std::size_t i = 0; i < entries.size(); ++i) {
        module->getDefinedEntryPoint(static_cast<SlangInt32>(i), entries[i].writeRef());
        parts.push_back(entries[i]);
    }
    {
        const std::scoped_lock lock(found.mutex);
        found.entry_points += static_cast<int>(entries.size());
    }
    ComPtr<slang::IComponentType> composite, linked;
    if (SLANG_FAILED(session->createCompositeComponentType(parts.data(), static_cast<SlangInt>(parts.size()), composite.writeRef(), text.writeRef())) ||
        SLANG_FAILED(composite->link(linked.writeRef(), text.writeRef()))) {
        for (const int t : {kSpirv, kHlsl}) fail(t, text_of(text));
        return;
    }
    for (const int t : {kSpirv, kHlsl}) {
        for (std::size_t i = 0; i < entries.size(); ++i) {
            ComPtr<slang::IBlob> code, messages;
            const SlangResult result = linked->getEntryPointCode(static_cast<SlangInt>(i), t, code.writeRef(), messages.writeRef());
            const std::string said = text_of(messages);
            if (SLANG_FAILED(result) || !code || code->getBufferSize() == 0) {
                fail(t, std::format("{}: {}", entries[i]->getFunctionReflection()->getName(), said));
                continue;
            }
            const std::scoped_lock lock(found.mutex);
            if (!said.empty()) found.warnings[std::format("{} {}", kTargets[t], said)].insert(file);
            if (t == kHlsl) {
                // Threads that read different descriptors must say so: nonuniform(handle). Metal does not need it, others read wrong.
                const std::string_view hlsl(static_cast<const char*>(code->getBufferPointer()), code->getBufferSize());
                if (hlsl.contains("Ptr<")) fail_locked(t, "a pointer in HLSL");
                constexpr std::string_view kHeap = "DescriptorHeap[";
                for (std::size_t at = hlsl.find(kHeap); at != std::string_view::npos; at = hlsl.find(kHeap, at + 1))
                    if (!hlsl.substr(at + kHeap.size()).starts_with("NonUniformResourceIndex"))
                        fail_locked(t, std::format("{} uses a DescriptorHandle without nonuniform()", entries[i]->getFunctionReflection()->getName()));
                continue;
            }
            // Words: a header of five, then instructions with their length in the high half. 17 is OpCapability.
            const auto* words = static_cast<const std::uint32_t*>(code->getBufferPointer());
            const std::string entry = entries[i]->getFunctionReflection()->getName();
            const Atomics atomics = atomics_of({words, code->getBufferSize() / 4});
            if (atomics.rays && atomics.group)
                fail_locked(t, std::format("{} traces rays and has an atomic operation on groupshared memory, which Metal may do for one thread of each 32 only: see rule 5 in docs/architecture/rhi.md", entry));
            if (atomics.rays && atomics.shared && std::ranges::none_of(kAfterRays, [&](const AfterRays& a) { return a.file == file && a.entry == entry; })) found.after_rays.insert(file + ": " + entry);
            for (std::size_t w = 5; w < code->getBufferSize() / 4 && (words[w] >> 16) != 0; w += words[w] >> 16)
                if ((words[w] & 0xFFFF) == 17 && file.starts_with("shaders/")) found.capabilities[words[w + 1]].insert(file);
        }
    }
    for (const int t : {kSpirv, kHlsl})
        if (slang::ProgramLayout* layout = linked->getLayout(t))
            for (unsigned i = 0; i < layout->getParameterCount(); ++i) check_buffers(layout->getParameterByIndex(i)->getTypeLayout(), t, file, found);
}

}  // namespace

TEST_CASE("every shader compiles for Vulkan and D3D12 as well") {
    std::vector<fs::path> files;
    for (const fs::path& folder : {fs::path(AETHER_SOURCE_DIR "/shaders"), fs::path(AETHER_SOURCE_DIR "/tests")})
        for (const auto& e : fs::recursive_directory_iterator(folder)) {
            if (e.path().extension() != ".slang") continue;
            std::stringstream text;
            text << std::ifstream(e.path()).rdbuf();
            const char* only = std::getenv("AETHER_TEST_SHADERS");  // part of a path, to look at a few
            if (text.str().contains("[shader(") && (only == nullptr || e.path().string().contains(only))) files.push_back(e.path());
        }
    REQUIRE(!files.empty());
    std::ranges::sort(files);

    Findings found;
    std::atomic<std::size_t> next = 0;
    {
        std::vector<std::jthread> threads;  // a global session each, since one is not thread-safe
        for (unsigned n = 0; n < std::clamp(std::thread::hardware_concurrency(), 1u, 6u); ++n)
            threads.emplace_back([&] {
                ComPtr<slang::IGlobalSession> global;
                if (SLANG_FAILED(slang::createGlobalSession(global.writeRef()))) return;
                for (std::size_t i = next++; i < files.size(); i = next++) check(global, files[i], found);
            });
    }

    std::ofstream report(AETHER_TEST_BUILD_DIR "/portable.txt");  // for people: all of it
    report << files.size() << " files, " << found.entry_points << " entry points, " << found.structures.size() << " structures in buffers:";
    for (const std::string& name : found.structures) report << " " << name << ",";
    report << "\n";
    const auto list = [&](std::string_view what, const auto& entries) {
        for (const auto& [name, where] : entries) {
            report << what << " " << name << " (" << where.size() << " files:";
            for (const std::string& f : where) report << " " << f;
            report << ")\n";
        }
    };
    list("CAPABILITY", found.capabilities);
    list("WARNING", found.warnings);

    std::set<const Exception*> used;
    for (const auto& [key, message] : found.failures) {
        const std::string_view target = kTargets[key.second];
        report << "FAIL " << target << " " << key.first << ": " << message << "\n";
        const auto known = std::ranges::find_if(kExceptions, [&](const Exception& e) { return e.what == key.first && e.target == target; });
        if (known != std::end(kExceptions)) used.insert(&*known);
        else FAIL_CHECK(target, ", ", key.first, ": ", message);
    }
    for (const std::string& entry : found.after_rays)
        FAIL_CHECK(entry, " traces rays and has an atomic operation on a buffer or texture with a value that is no constant. If rays alone decide the value and the whole group writes to one word, Metal does it for one "
                   "thread of each 32 only. See rule 5 in docs/architecture/rhi.md, then list the entry in kAfterRays with why it is right");
    if (std::getenv("AETHER_TEST_SHADERS") == nullptr)
        for (const Exception& e : kExceptions) CHECK_MESSAGE(used.contains(&e), e.target, ", ", e.what, " passes now: take it from the list (", e.reason, ")");
    for (const auto& [number, where] : found.capabilities)
        CHECK_MESSAGE(std::ranges::contains(kCapabilities, number, &std::pair<std::uint32_t, std::string_view>::first), "a new SPIR-V capability, number ", number, ", in ", *where.begin());
    MESSAGE(files.size(), " files, ", found.entry_points, " entry points, ", used.size(), " known not to pass");
}
