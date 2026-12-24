#include "aether/shader/compiler.h"

#include <slang-com-ptr.h>
#include <slang.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <format>
#include <map>
#include <mutex>
#include <set>

#include "aether/core/json.h"
#include "aether/platform/files.h"
#include "aether/shader/package.h"
#include "hash.h"

namespace aether::shader {
namespace fs = std::filesystem;
using Slang::ComPtr;

namespace {

// Bump when the reflection or the options below change, so that old cache entries are not used.
constexpr std::string_view kCacheVersion = "4";
constexpr const char* kMetalVersion = "-std=metal4.0";
// SV_StartInstanceLocation is what needs 6.8 (docs/architecture/rhi.md).
constexpr const char* kDxilProfile = "sm_6_8";
#if defined(AETHER_DXC_VERSION)
constexpr std::string_view kDxcVersion = AETHER_DXC_VERSION;
#else
constexpr std::string_view kDxcVersion;  // empty: DXIL cannot be made here
#endif

std::string_view view(const ComPtr<slang::IBlob>& blob) {
    if (!blob) return {};
    std::string_view text(static_cast<const char*>(blob->getBufferPointer()), blob->getBufferSize());
    while (text.ends_with('\0')) text.remove_suffix(1);
    return text;
}

// Serves files to Slang and records what it read, and where it looked in vain: adding a file there changes the result.
class RecordingFileSystem final : public ISlangFileSystem {
public:
    SLANG_NO_THROW SlangResult SLANG_MCALL queryInterface(const SlangUUID& id, void** out) override {
        if (id != ISlangUnknown::getTypeGuid() && id != ISlangCastable::getTypeGuid() && id != ISlangFileSystem::getTypeGuid()) {
            *out = nullptr;
            return SLANG_E_NO_INTERFACE;
        }
        *out = static_cast<ISlangFileSystem*>(this);
        return SLANG_OK;
    }
    // Lives on the stack, longer than any session that uses it.
    SLANG_NO_THROW std::uint32_t SLANG_MCALL addRef() override { return 1; }
    SLANG_NO_THROW std::uint32_t SLANG_MCALL release() override { return 1; }
    SLANG_NO_THROW void* SLANG_MCALL castAs(const SlangUUID& id) override {
        void* out = nullptr;
        queryInterface(id, &out);
        return out;
    }
    SLANG_NO_THROW SlangResult SLANG_MCALL loadFile(const char* path, ISlangBlob** out) override {
        const auto text = load(path);
        if (!text) return SLANG_E_NOT_FOUND;
        *out = slang_createBlob(text->data(), text->size());
        return *out != nullptr ? SLANG_OK : SLANG_FAIL;
    }

    std::optional<std::string> load(const fs::path& path) {
        const fs::path normal = path.lexically_normal();
        auto text = platform::read_file(normal);
        files_[normal] = text ? sha256_hex(*text) : "";
        return text ? std::optional(std::move(*text)) : std::nullopt;
    }
    std::vector<Dependency> dependencies() const {
        std::vector<Dependency> out;
        for (const auto& [path, hash] : files_) out.push_back({path, hash});
        return out;
    }

private:
    std::map<fs::path, std::string> files_;
};

std::uint32_t to_number(std::string_view text) {
    std::uint32_t value = 0;
    std::from_chars(text.data(), text.data() + text.size(), value);
    return value;
}

// What Apple's or Microsoft's compiler found, as Slang passes it on: "metal 32023.921: FILE(17): warning CODE: MESSAGE".
std::optional<Diagnostic> passed_on(std::string_view line) {
    for (const auto& [says, severity] : {std::pair{std::string_view("): warning "), Severity::warning}, {"): error ", Severity::error}, {"): fatal error ", Severity::error}}) {
        const std::size_t tool = line.find(": "), end = line.find(says);
        if (end == std::string_view::npos || tool > end) continue;
        const std::size_t open = line.rfind('(', end), code = end + says.size(), text = line.find(": ", code);
        if (open == std::string_view::npos || open < tool + 2 || text == std::string_view::npos) continue;
        std::string_view message = line.substr(text + 2);
        while (message.starts_with(' ')) message.remove_prefix(1);
        const std::string_view number = line.substr(code, text - code);
        return Diagnostic{.severity = severity, .file = std::string(line.substr(tool + 2, open - tool - 2)), .line = to_number(line.substr(open + 1, end - open - 1)),
                          .message = std::format("{}: {}{}{}", line.substr(0, tool), number, number.empty() ? "" : " ", message)};
    }
    return std::nullopt;
}

// Slang's machine-readable form: code, severity, file, line, column, end line, end column and message, tab-separated.
// "span" lines follow the line they belong to, and usually have the more precise message.
void parse_diagnostics(std::string_view text, std::vector<Diagnostic>& out) {
    bool first_span = false;
    while (!text.empty()) {
        const std::size_t end = std::min(text.find('\n'), text.size());
        std::string_view line = text.substr(0, end);
        text.remove_prefix(std::min(end + 1, text.size()));
        std::array<std::string_view, 8> part{};
        std::size_t count = 0;
        for (; count < 7 && line.find('\t') != std::string_view::npos; ++count) {
            part[count] = line.substr(0, line.find('\t'));
            line.remove_prefix(part[count].size() + 1);
        }
        if (count < 7) {
            // The downstream compiler's output, or a continued message.
            if (auto found = passed_on(line)) out.push_back(std::move(*found));
            else if (!line.empty() && !line.starts_with("abort compilation") && !out.empty()) out.back().message += "\n" + std::string(line);
            else if (!line.empty() && out.empty()) out.push_back({.message = std::string(line)});
            continue;
        }
        part[7] = line;
        if (part[0].starts_with("abort compilation")) continue;
        Diagnostic d{.code = std::string(part[0]), .file = std::string(part[2]), .line = to_number(part[3]), .column = to_number(part[4]), .message = std::string(part[7])};
        if (part[1] == "span") {
            if (first_span && !out.empty() && out.back().line == d.line && !d.message.empty()) out.back().message = d.message;
            else if (!d.message.empty() && !d.file.empty()) out.push_back({Severity::note, d.code, d.file, d.line, d.column, d.message});
            first_span = false;
            continue;
        }
        d.severity = part[1].contains("error") ? Severity::error : part[1] == "warning" ? Severity::warning : Severity::note;
        out.push_back(std::move(d));
        first_span = true;
    }
}

std::size_t scalar_size(slang::TypeReflection* type) {
    switch (type->getScalarType()) {
        case slang::TypeReflection::Bool: case slang::TypeReflection::Int8: case slang::TypeReflection::UInt8: return 1;
        case slang::TypeReflection::Int16: case slang::TypeReflection::UInt16: case slang::TypeReflection::Float16: return 2;
        case slang::TypeReflection::Int64: case slang::TypeReflection::UInt64: case slang::TypeReflection::Float64: return 8;
        default: return 4;
    }
}

std::string_view field_type(slang::TypeReflection* type) {
    using Kind = slang::TypeReflection::Kind;
    switch (type->getKind()) {
        case Kind::Array: return field_type(type->getElementType());
        case Kind::SamplerState: return "sampler";
        case Kind::Pointer: return "pointer";
        case Kind::ParameterBlock:
        case Kind::ConstantBuffer: return "block";
        case Kind::Resource:
            switch (type->getResourceShape() & SLANG_RESOURCE_BASE_SHAPE_MASK) {
                case SLANG_STRUCTURED_BUFFER:
                case SLANG_BYTE_ADDRESS_BUFFER: return "buffer";
                case SLANG_ACCELERATION_STRUCTURE: return "acceleration_structure";
                default: return "texture";
            }
        default: return "data";
    }
}

// Where the numbers in a value lie, in the layout of `type`. A resource is one of 8 bytes.
void collect(slang::TypeLayoutReflection* type, std::size_t offset, std::vector<rhi::Scalars>& out) {
    using Kind = slang::TypeReflection::Kind;
    const auto add = [&](std::size_t at, std::size_t size, std::size_t count) {
        rhi::add_scalars(out, {static_cast<std::uint32_t>(at), static_cast<std::uint32_t>(size), static_cast<std::uint32_t>(count)});
    };
    switch (type->getKind()) {
        case Kind::Struct:
            for (unsigned i = 0; i < type->getFieldCount(); ++i) collect(type->getFieldByIndex(i)->getTypeLayout(), offset + type->getFieldByIndex(i)->getOffset(), out);
            break;
        case Kind::Array:
            for (std::size_t i = 0; i < type->getElementCount(); ++i) collect(type->getElementTypeLayout(), offset + i * type->getElementStride(SLANG_PARAMETER_CATEGORY_UNIFORM), out);
            break;
        case Kind::Matrix:
            for (std::size_t row = 0; row < type->getRowCount(); ++row) add(offset + row * (type->getSize() / type->getRowCount()), scalar_size(type->getType()), type->getColumnCount());
            break;
        case Kind::Vector: add(offset, scalar_size(type->getType()), type->getElementCount()); break;
        default: add(offset, type->getSize(), 1); break;
    }
}

// A resource that Metal wants bound by itself if the struct is not an argument buffer.
bool holds_resources(slang::TypeReflection* type) {
    using Kind = slang::TypeReflection::Kind;
    switch (type->getKind()) {
        case Kind::Struct:
            for (unsigned i = 0; i < type->getFieldCount(); ++i)
                if (holds_resources(type->getFieldByIndex(i)->getType())) return true;
            return false;
        case Kind::Array: return holds_resources(type->getElementType());
        case Kind::Resource: case Kind::SamplerState: case Kind::ParameterBlock: case Kind::ConstantBuffer: case Kind::TextureBuffer: case Kind::ShaderStorageBuffer: return true;
        default: return false;
    }
}

std::optional<rhi::ShaderStage> to_stage(SlangStage stage) {
    switch (stage) {
        case SLANG_STAGE_COMPUTE: return rhi::ShaderStage::compute;
        case SLANG_STAGE_VERTEX: return rhi::ShaderStage::vertex;
        case SLANG_STAGE_FRAGMENT: return rhi::ShaderStage::fragment;
        case SLANG_STAGE_AMPLIFICATION: return rhi::ShaderStage::amplification;
        case SLANG_STAGE_MESH: return rhi::ShaderStage::mesh;
        default: return std::nullopt;
    }
}

// Where the parts of a value lie, in C++ and for HLSL, which counts its registers apart for views to read (t), to write (u) and samplers (s).
struct Place {
    std::size_t host = 0, bytes = 0, t = 0, u = 0, s = 0;
    // `index` of what is `host_step` bytes apart in C++.
    Place element(std::size_t index, std::size_t host_step, slang::TypeLayoutReflection* native) const {
        const auto step = [&](SlangParameterCategory category) { return index * native->getElementStride(category); };
        return {host + index * host_step, bytes + step(SLANG_PARAMETER_CATEGORY_UNIFORM), t + step(SLANG_PARAMETER_CATEGORY_SHADER_RESOURCE), u + step(SLANG_PARAMETER_CATEGORY_UNORDERED_ACCESS),
                s + step(SLANG_PARAMETER_CATEGORY_SAMPLER_STATE)};
    }
    Place member(std::size_t host_offset, slang::VariableLayoutReflection* native) const {
        return {host + host_offset, bytes + native->getOffset(SLANG_PARAMETER_CATEGORY_UNIFORM), t + native->getOffset(SLANG_PARAMETER_CATEGORY_SHADER_RESOURCE), u + native->getOffset(SLANG_PARAMETER_CATEGORY_UNORDERED_ACCESS),
                s + native->getOffset(SLANG_PARAMETER_CATEGORY_SAMPLER_STATE)};
    }
};

// Lists the numbers and resources of a value. Both layouts are of the same type, so their fields have the same order. Returns what
// D3D12 cannot do, or nothing.
std::string_view place(slang::TypeLayoutReflection* host, slang::TypeLayoutReflection* native, const Place& at, std::vector<rhi::NativePart>& out) {
    using Kind = slang::TypeReflection::Kind;
    const auto number = [](std::size_t n) { return static_cast<std::uint32_t>(n); };
    const auto numbers = [&](std::size_t from, std::size_t to, std::size_t size) {
        // What lies side by side in both is one part.
        if (!out.empty() && out.back().kind == rhi::NativeKind::numbers && out.back().offset + out.back().size == from && out.back().place + out.back().size == to) out.back().size += number(size);
        else out.push_back({.kind = rhi::NativeKind::numbers, .offset = number(from), .place = number(to), .size = number(size)});
    };
    const auto is_bool = [&] { return native->getType()->getScalarType() == slang::TypeReflection::Bool; };
    switch (native->getKind()) {
        case Kind::Struct:
            for (unsigned i = 0; i < native->getFieldCount(); ++i) {
                slang::VariableLayoutReflection *there = native->getFieldByIndex(i), *here = host->getFieldByIndex(i);
                if (const auto problem = place(here->getTypeLayout(), there->getTypeLayout(), at.member(here->getOffset(), there), out); !problem.empty()) return problem;
            }
            return {};
        case Kind::Array:
            for (std::size_t i = 0; i < native->getElementCount(); ++i)
                if (const auto problem = place(host->getElementTypeLayout(), native->getElementTypeLayout(), at.element(i, host->getElementStride(SLANG_PARAMETER_CATEGORY_UNIFORM), native), out); !problem.empty()) return problem;
            return {};
        case Kind::Matrix: {
            if (is_bool() || scalar_size(native->getType()) == 8) return "a matrix of bool or of 64-bit numbers";
            const std::size_t rows = native->getRowCount(), row = native->getColumnCount() * scalar_size(native->getType());
            for (std::size_t r = 0; r < rows; ++r) numbers(at.host + r * (host->getSize() / rows), at.bytes + r * 16, row);  // a row of a constant buffer begins a register
            return {};
        }
        case Kind::Vector:
        case Kind::Scalar:
        case Kind::Enum:
            if (is_bool()) return "a bool, which has one byte in C++ and four in HLSL: use a uint";
            numbers(at.host, at.bytes, native->getKind() == Kind::Vector ? native->getElementCount() * scalar_size(native->getType()) : native->getSize());
            return {};
        case Kind::SamplerState: out.push_back({.kind = rhi::NativeKind::sampler, .offset = number(at.host), .place = number(at.s)}); return {};
        case Kind::Resource: {
            const bool writable = native->getResourceAccess() != SLANG_RESOURCE_ACCESS_READ && native->getResourceAccess() != SLANG_RESOURCE_ACCESS_NONE;
            const std::string_view what = field_type(native->getType());
            rhi::NativePart part{.kind = what == "buffer" ? rhi::NativeKind::buffer : what == "texture" ? rhi::NativeKind::texture : rhi::NativeKind::acceleration_structure, .writable = writable, .offset = number(at.host), .place = number(writable ? at.u : at.t)};
            if (slang::TypeLayoutReflection* element = part.kind == rhi::NativeKind::buffer ? native->getElementTypeLayout() : nullptr) part.size = number(element->getStride());
            out.push_back(part);
            return {};
        }
        case Kind::Pointer: return "a pointer, which HLSL does not have: use a StructuredBuffer or a DescriptorHandle";
        case Kind::ParameterBlock: case Kind::ConstantBuffer: return "a block in a block";
        default: return "a type that this backend does not know";
    }
}

// Fills the bindings and entry points. Reports what the RHI could not bind. `native` is the layout of what HLSL sees, if it is for D3D12;
// `layout` is then of the same program for Metal, whose blocks are laid out as in C++.
void reflect(slang::ProgramLayout* layout, slang::ProgramLayout* native, const std::string& file, rhi::ShaderProgram& program, std::vector<Diagnostic>& diagnostics) {
    using Kind = slang::TypeReflection::Kind;
    const auto reject = [&](std::string message) { diagnostics.push_back({.file = file, .message = std::move(message)}); };
    for (unsigned i = 0; i < layout->getParameterCount(); ++i) {
        slang::VariableLayoutReflection *p = layout->getParameterByIndex(i), *there = native != nullptr ? native->getParameterByIndex(i) : nullptr;
        slang::TypeLayoutReflection* type = p->getTypeLayout();
        rhi::ShaderBinding b{.name = p->getName() != nullptr ? p->getName() : "", .native_index = p->getBindingIndex()};
        if (native != nullptr) {
            // A ParameterBlock has a space of its own, or shares the first with what is outside of blocks if it is the only one.
            const SlangResourceAccess access = there->getTypeLayout()->getResourceAccess();
            b.writable = field_type(type->getType()) == "buffer" && access != SLANG_RESOURCE_ACCESS_READ && access != SLANG_RESOURCE_ACCESS_NONE;
            const auto category = type->getKind() == Kind::ParameterBlock ? SLANG_PARAMETER_CATEGORY_SUB_ELEMENT_REGISTER_SPACE : type->getKind() == Kind::ConstantBuffer ? SLANG_PARAMETER_CATEGORY_CONSTANT_BUFFER
                                  : b.writable ? SLANG_PARAMETER_CATEGORY_UNORDERED_ACCESS : SLANG_PARAMETER_CATEGORY_SHADER_RESOURCE;
            if (type->getKind() == Kind::ParameterBlock) {
                b.native_space = static_cast<std::uint32_t>(there->getOffset(category));
                b.native_index = static_cast<std::uint32_t>(there->getTypeLayout()->getContainerVarLayout()->getOffset(SLANG_PARAMETER_CATEGORY_CONSTANT_BUFFER));
            } else {
                b.native_space = static_cast<std::uint32_t>(there->getBindingSpace(category));
                b.native_index = static_cast<std::uint32_t>(there->getOffset(category));
            }
        }
        const std::string_view kind = field_type(type->getType());
        if (type->getKind() == Kind::ParameterBlock || type->getKind() == Kind::ConstantBuffer) {
            // The default layout counts argument-buffer indices; the emitted structs follow this one, in bytes.
            slang::TypeLayoutReflection* block = layout->getTypeLayout(type->getElementTypeLayout()->getType(), slang::LayoutRules::MetalArgumentBufferTier2);
            if (block == nullptr || block->getKind() != Kind::Struct) {
                reject(std::format("'{}' must contain a struct", b.name));
                continue;
            }
            if (type->getKind() == Kind::ConstantBuffer && holds_resources(type->getElementTypeLayout()->getType())) {
                reject(std::format("constant buffer '{}' contains resources, which would not be bound: make it a ParameterBlock", b.name));
                continue;
            }
            b.size = static_cast<std::uint32_t>(block->getSize());
            for (unsigned f = 0; f < block->getFieldCount(); ++f) {
                slang::VariableLayoutReflection* field = block->getFieldByIndex(f);
                slang::TypeLayoutReflection* t = field->getTypeLayout();
                std::size_t size = t->getSize();
                // A float3 takes 16 bytes but has 12 of data, which is what a C++ member has.
                if (t->getKind() == Kind::Vector && t->getElementCount() == 3) size = size / 4 * 3;
                rhi::ShaderField& last = b.fields.emplace_back(rhi::ShaderField{field->getName(), std::string(field_type(t->getType())), static_cast<std::uint32_t>(field->getOffset()), static_cast<std::uint32_t>(size)});
                collect(t, 0, last.layout);
                if (native == nullptr) continue;
                slang::VariableLayoutReflection* element = there->getTypeLayout()->getElementVarLayout();
                const Place start = Place{}.member(0, element);
                slang::VariableLayoutReflection* same = element->getTypeLayout()->getFieldByIndex(f);
                if (const auto problem = place(t, same->getTypeLayout(), start.member(field->getOffset(), same), last.native); !problem.empty())
                    reject(std::format("'{}.{}' is or holds {}", b.name, field->getName(), problem));
            }
            if (native != nullptr) b.native_size = static_cast<std::uint32_t>(there->getTypeLayout()->getElementTypeLayout()->getSize());
        } else if (kind == "buffer" && type->getKind() != Kind::Array) {
            b.kind = rhi::BindingKind::buffer;
            if (slang::TypeLayoutReflection* element = type->getElementTypeLayout()) b.size = static_cast<std::uint32_t>(element->getSize());
        } else if (kind == "acceleration_structure" && type->getKind() != Kind::Array) {
            b.kind = rhi::BindingKind::acceleration_structure;
        } else {
            reject(std::format("global '{}' must be a ParameterBlock, a buffer or an acceleration structure; put textures, samplers and constants into a ParameterBlock", b.name));
            continue;
        }
        program.bindings.push_back(std::move(b));
    }
    for (SlangUInt i = 0; i < layout->getEntryPointCount(); ++i) {
        slang::EntryPointReflection* e = layout->getEntryPointByIndex(i);
        const auto stage = to_stage(e->getStage());
        if (!stage) {
            reject(std::format("entry point '{}' has a stage the RHI does not support", e->getName()));
            continue;
        }
        for (unsigned n = 0; n < e->getParameterCount(); ++n) {
            slang::VariableLayoutReflection* p = e->getParameterByIndex(n);
            const auto category = p->getCategory();
            if (category == slang::ParameterCategory::Uniform || category == slang::ParameterCategory::MetalBuffer || category == slang::ParameterCategory::MetalTexture)
                reject(std::format("parameter '{}' of '{}' is uniform; move it into a ParameterBlock", p->getName(), e->getName()));
        }
        rhi::ShaderEntryPoint out{.name = e->getName(), .stage = *stage};
        SlangUInt size[3] = {1, 1, 1};
        if (*stage != rhi::ShaderStage::vertex && *stage != rhi::ShaderStage::fragment) e->getComputeThreadGroupSize(3, size);
        for (std::size_t n = 0; n < 3; ++n) out.group_size[n] = static_cast<std::uint32_t>(size[n]);
        program.entry_points.push_back(std::move(out));
    }
}

bool has_errors(const std::vector<Diagnostic>& diagnostics) {
    return std::ranges::any_of(diagnostics, [](const Diagnostic& d) { return d.severity == Severity::error; });
}

}  // namespace

std::string_view to_string(Severity severity) {
    return severity == Severity::error ? "error" : severity == Severity::warning ? "warning" : "note";
}

bool is_passed_on_warning(const Diagnostic& d) { return d.severity == Severity::warning && d.code.empty(); }

Json to_json(const Diagnostic& d) {
    return Json(Json::Object{{"severity", to_string(d.severity)}, {"code", d.code}, {"file", d.file}, {"line", d.line}, {"column", d.column}, {"message", d.message}});
}

Errors to_errors(const std::vector<Diagnostic>& diagnostics) {
    Errors errors;
    for (const Diagnostic& d : diagnostics) {
        if (d.severity != Severity::error) continue;
        std::string path = d.file;
        if (d.line != 0) path += std::format(":{}:{}", d.line, d.column);
        add_error(errors, {.code = ErrorCode::compile_failed, .message = d.message, .path = std::move(path)});
    }
    return errors;
}

std::string hash_file(const fs::path& path) {
    const auto text = platform::read_file(path);
    return text ? sha256_hex(*text) : "";
}

struct Compiler::State {
    CompilerDesc desc;
    std::mutex mutex;
    ComPtr<slang::IGlobalSession> global;
    std::mutex cache_mutex;
    std::mutex told_mutex;
    std::set<std::string> told{};  // the warnings that tell_warnings has logged
    std::optional<std::uint64_t> cache_bytes;  // about; unknown until something is stored

    // Slang's own work. Fills everything but the timing.
    void run(const CompileRequest& request, CompileOutput& out) {
        RecordingFileSystem files;
        const std::string path = request.source.string();
        const auto source = files.load(request.source);
        if (!source) {
            out.diagnostics.push_back({.file = path, .message = "cannot read the source file"});
        } else {
            const std::lock_guard lock(mutex);
            // The first compile pays for Slang's core module, so a start with a warm cache does not.
            if (!global && SLANG_FAILED(slang::createGlobalSession(global.writeRef()))) {
                out.diagnostics.push_back({.message = "Slang did not start"});
            } else if (request.format == rhi::ShaderFormat::dxil && kDxcVersion.empty()) {
                out.diagnostics.push_back({.file = path, .message = "shaders for D3D12 can only be compiled on Windows"});
            } else {
                rhi::ShaderProgram program{.name = request.source.stem().string(), .format = request.format, .code = {}};
                translate(request, path, *source, files, program, out.diagnostics);
                if (!has_errors(out.diagnostics)) out.program = std::move(program);
            }
        }
        out.dependencies = files.dependencies();
    }

    void translate(const CompileRequest& request, const std::string& path, const std::string& source, RecordingFileSystem& files,
                   rhi::ShaderProgram& program, std::vector<Diagnostic>& diagnostics) {
        const auto failed = [&](const ComPtr<slang::IBlob>& text, std::string_view step) {
            parse_diagnostics(view(text), diagnostics);
            // E39999 and E40003 only say that something else failed.
            const bool located = std::ranges::any_of(diagnostics, [](const Diagnostic& d) { return d.severity == Severity::error && !d.file.empty(); });
            if (located) std::erase_if(diagnostics, [](const Diagnostic& d) { return d.file.empty() && (d.code == "E39999" || d.code == "E40003"); });
            if (!has_errors(diagnostics)) diagnostics.push_back({.file = path, .message = std::format("Slang failed to {} without a message", step)});
        };

        std::vector<slang::CompilerOptionEntry> options;
        options.push_back({slang::CompilerOptionName::EnableMachineReadableDiagnostics, {.intValue0 = 1}});
        slang::CompilerOptionValue downstream;
        downstream.kind = slang::CompilerOptionValueKind::String;
        downstream.stringValue0 = "metal";
        downstream.stringValue1 = kMetalVersion;
        options.push_back({slang::CompilerOptionName::DownstreamArgs, downstream});

        // For D3D12 the same program for Metal as well: its blocks have the layout of C++, and nothing is generated for it.
        const bool dxil = request.format == rhi::ShaderFormat::dxil;
        std::array<slang::TargetDesc, 2> targets;
        targets[0].format = dxil ? SLANG_DXIL : request.format == rhi::ShaderFormat::metallib ? SLANG_METAL_LIB : SLANG_METAL;
        if (dxil) targets[0].profile = global->findProfile(kDxilProfile);
        targets[1].format = SLANG_METAL;
        std::vector<std::string> directories;
        for (const fs::path& dir : request.include_dirs) directories.push_back(dir.string());
        directories.push_back(desc.module_dir.string());
        std::vector<const char*> search_paths;
        for (const std::string& dir : directories) search_paths.push_back(dir.c_str());
        std::vector<slang::PreprocessorMacroDesc> macros;
        for (const auto& [name, value] : request.defines) macros.push_back({name.c_str(), value.c_str()});
        if (dxil) macros.push_back({"AETHER_NO_POINTERS", "1"});

        slang::SessionDesc session_desc;
        session_desc.targets = targets.data();
        session_desc.targetCount = dxil ? 2 : 1;
        session_desc.searchPaths = search_paths.data();
        session_desc.searchPathCount = static_cast<SlangInt>(search_paths.size());
        session_desc.preprocessorMacros = macros.data();
        session_desc.preprocessorMacroCount = static_cast<SlangInt>(macros.size());
        session_desc.fileSystem = &files;
        session_desc.compilerOptionEntries = options.data();
        session_desc.compilerOptionEntryCount = static_cast<std::uint32_t>(options.size());
        // aether::Mat4 stores columns, which shaders then see as rows: write mul(vector, matrix). Slang's Metal output
        // ignores a column-major layout inside a ParameterBlock, but not inside a buffer (2026.24.2).
        session_desc.defaultMatrixLayoutMode = SLANG_MATRIX_LAYOUT_ROW_MAJOR;

        // A new session each time, since a session never reloads a module. It must outlive everything made from it.
        ComPtr<slang::ISession> session;
        if (SLANG_FAILED(global->createSession(session_desc, session.writeRef()))) return failed({}, "create a session");
        ComPtr<slang::IBlob> text;
        slang::IModule* module = session->loadModuleFromSourceString(program.name.c_str(), path.c_str(), source.c_str(), text.writeRef());
        if (module == nullptr) return failed(text, "load the module");
        parse_diagnostics(view(text), diagnostics);

        // Not by findEntryPointByName: that misses one with the name of a function of Slang's own, such as divide or step (2026.24.2).
        std::vector<ComPtr<slang::IEntryPoint>> defined(static_cast<std::size_t>(module->getDefinedEntryPointCount())), entries;
        for (std::size_t i = 0; i < defined.size(); ++i) module->getDefinedEntryPoint(static_cast<SlangInt32>(i), defined[i].writeRef());
        if (request.entry_points.empty()) entries = defined;
        for (const std::string& name : request.entry_points) {
            const auto found = std::ranges::find_if(defined, [&](const auto& e) { return name == e->getFunctionReflection()->getName(); });
            if (found != defined.end()) entries.push_back(*found);
            else diagnostics.push_back({.file = path, .message = std::format("no entry point '{}'; it needs a [shader(...)] attribute", name)});
        }
        if (entries.empty()) diagnostics.push_back({.file = path, .message = "no function has a [shader(...)] attribute"});
        if (has_errors(diagnostics)) return;

        std::vector<slang::IComponentType*> parts{module};
        for (const auto& entry : entries) parts.push_back(entry.get());
        ComPtr<slang::IComponentType> composite, linked;
        if (SLANG_FAILED(session->createCompositeComponentType(parts.data(), static_cast<SlangInt>(parts.size()), composite.writeRef(), text.writeRef())))
            return failed(text, "combine the entry points");
        if (SLANG_FAILED(composite->link(linked.writeRef(), text.writeRef()))) return failed(text, "link");
        ComPtr<slang::IBlob> code;
        if (dxil) {
            reflect(linked->getLayout(1), linked->getLayout(0), path, program, diagnostics);
            if (has_errors(diagnostics)) return;
            for (std::size_t i = 0; i < program.entry_points.size(); ++i) {
                if (SLANG_FAILED(linked->getEntryPointCode(static_cast<SlangInt>(i), 0, code.writeRef(), text.writeRef()))) return failed(text, "generate code");
                parse_diagnostics(view(text), diagnostics);
                rhi::ShaderEntryPoint& e = program.entry_points[i];
                e.code_offset = static_cast<std::uint32_t>(program.code.size());
                e.code_size = static_cast<std::uint32_t>(code->getBufferSize());
                program.code.append(static_cast<const char*>(code->getBufferPointer()), code->getBufferSize());
            }
            return;
        }
        if (SLANG_FAILED(linked->getTargetCode(0, code.writeRef(), text.writeRef()))) return failed(text, "generate code");
        parse_diagnostics(view(text), diagnostics);
        program.code.assign(static_cast<const char*>(code->getBufferPointer()), code->getBufferSize());
        if (request.format == rhi::ShaderFormat::msl)
            while (program.code.ends_with('\0')) program.code.pop_back();
        reflect(linked->getLayout(), nullptr, path, program, diagnostics);
    }

    // ---- cache: <key>.files lists what the last compile read. The hashes of those files, now, name the result.

    std::string request_key(const CompileRequest& request) const {
        Json key = Json::make_array();
        key.push(kCacheVersion).push(version()).push(kMetalVersion).push(request.source.string()).push(to_string(request.format)).push(desc.module_dir.string());
        Json entries = Json::make_array(), defines = Json::make_array(), dirs = Json::make_array();
        for (const auto& e : request.entry_points) entries.push(e);
        for (const auto& [name, value] : request.defines) defines.push(name).push(value);
        for (const auto& d : request.include_dirs) dirs.push(d.string());
        key.push(entries).push(defines).push(dirs);
        if (request.format == rhi::ShaderFormat::metallib) key.push(metal_version());
        if (request.format == rhi::ShaderFormat::dxil) key.push(kDxilProfile).push(kDxcVersion);
        return sha256_hex(write_json(key));
    }
    fs::path result_path(const std::string& key, const std::vector<Dependency>& files) const {
        std::string text = key;
        for (const Dependency& d : files) text += "\n" + d.path.string() + "\n" + d.hash;
        return desc.cache_dir / (sha256_hex(text) + ".shader");
    }

    bool load(const std::string& key, CompileOutput& out) const {
        const auto text = platform::read_file(desc.cache_dir / (key + ".files"));
        const auto list = text ? parse_json(*text) : Result<Json>(fail(ErrorCode::not_found, ""));
        if (!list || list->as_array() == nullptr) return false;
        std::vector<Dependency> files;
        for (const Json& item : *list->as_array()) {
            if (item.as_string() == nullptr) return false;
            files.push_back({*item.as_string(), hash_file(*item.as_string())});
        }
        const fs::path result = result_path(key, files);
        auto program = load_package(result);
        if (!program) return false;  // missing or damaged: compile again
        // trim() deletes what has the oldest time.
        std::error_code ignored;
        for (const fs::path& used : {result, desc.cache_dir / (key + ".files")}) fs::last_write_time(used, fs::file_time_type::clock::now(), ignored);
        out.program = std::move(*program);
        out.dependencies = std::move(files);
        out.from_cache = true;
        return true;
    }

    static bool ours(const fs::path& path) { return path.extension() == ".shader" || path.extension() == ".files"; }

    // Other processes may use the same folder: they find an entry gone and compile again.
    void trim(std::uint64_t added) {
        const std::lock_guard lock(cache_mutex);
        if (cache_bytes) *cache_bytes += added;
        if (cache_bytes && *cache_bytes <= desc.max_cache_bytes) return;
        struct Entry {
            fs::file_time_type used;
            std::uint64_t bytes;
            fs::path path;
        };
        std::vector<Entry> entries;
        std::uint64_t total = 0;
        std::error_code error;
        for (fs::directory_iterator it(desc.cache_dir, error), end; !error && it != end; it.increment(error)) {
            std::error_code gone;
            const Entry e{it->last_write_time(gone), gone ? 0 : it->file_size(gone), it->path()};
            if (gone || !ours(e.path)) continue;
            total += e.bytes;
            entries.push_back(e);
        }
        if (total > desc.max_cache_bytes) {
            std::ranges::sort(entries, {}, &Entry::used);
            // Some room to spare, so that this does not happen again with the next result.
            for (const Entry& e : entries) {
                if (total <= desc.max_cache_bytes / 4 * 3) break;
                if (fs::remove(e.path, error)) total -= e.bytes;
            }
        }
        cache_bytes = total;
    }

    // In one line for a shader, and the same ones only once: there may be many, and compiles with warnings are not cached.
    void tell_warnings(const CompileRequest& request, const std::vector<Diagnostic>& diagnostics) {
        Json all = Json::make_array();
        const Diagnostic* first = nullptr;
        std::size_t count = 0;
        for (const Diagnostic& d : diagnostics) {
            if (!is_passed_on_warning(d)) continue;
            if (count++ == 0) first = &d;
            all.push(to_json(d));
        }
        if (first == nullptr) return;
        {
            const std::lock_guard lock(told_mutex);
            if (!told.insert(request.source.string() + write_json(all)).second) return;
        }
        desc.logger->log(LogLevel::warn, "shader", std::format("{}: {} {}, the first in line {}: {}", request.source.filename().string(), count, count == 1 ? "warning" : "warnings",
                         first->line, first->message.substr(0, first->message.find('\n'))), Json(Json::Object{{"warnings", std::move(all)}}));
    }

    void store(const std::string& key, const CompileOutput& out) {
        Json list = Json::make_array();
        for (const Dependency& d : out.dependencies) list.push(d.path.string());
        std::error_code error;
        fs::create_directories(desc.cache_dir, error);
        const std::string package = write_package(*out.program), files = write_json(list);
        auto written = platform::write_file_atomic(result_path(key, out.dependencies), package);
        if (written) written = platform::write_file_atomic(desc.cache_dir / (key + ".files"), files);
        trim(package.size() + files.size());
        if (!written && desc.logger != nullptr) desc.logger->log(LogLevel::warn, "shader", "cannot write the shader cache", to_json(written.error()));
    }
};

Compiler::Compiler(CompilerDesc desc) : state_(std::make_unique<State>()) {
    state_->desc = std::move(desc);
    if (state_->desc.module_dir.empty()) state_->desc.module_dir = AETHER_SHADER_MODULE_DIR;
}
Compiler::~Compiler() = default;

std::string_view Compiler::version() { return spGetBuildTagString(); }

const std::string& Compiler::metal_version() {
    static const std::string version = [] {
        std::string text;
#if defined(__APPLE__)
        // As Slang finds it. The toolchain is updated apart from Xcode, whose version alone would not do.
        const std::unique_ptr<std::FILE, int (*)(std::FILE*)> pipe(popen("/usr/bin/xcrun metal --version 2>/dev/null", "r"), pclose);
        std::array<char, 512> buffer;
        while (pipe && std::fgets(buffer.data(), static_cast<int>(buffer.size()), pipe.get()) != nullptr) text += buffer.data();
#endif
        return text;
    }();
    return version;
}

CompileOutput Compiler::compile(const CompileRequest& given) {
    const auto begin = std::chrono::steady_clock::now();
    CompileRequest request = given;
    std::error_code error;
    request.source = fs::absolute(request.source, error).lexically_normal();
    for (fs::path& dir : request.include_dirs) dir = fs::absolute(dir, error).lexically_normal();

    CompileOutput out;
    // Without the version of its compiler, nobody could tell when a metallib is out of date.
    const bool cached = !state_->desc.cache_dir.empty() && (request.format != rhi::ShaderFormat::metallib || !metal_version().empty());
    const std::string key = cached ? state_->request_key(request) : "";
    if (!cached || !state_->load(key, out)) {
        state_->run(request, out);
        // Warnings are not stored, so results with warnings are not either: they would vanish on the second run.
        if (cached && out.program && out.diagnostics.empty()) state_->store(key, out);
    }
    out.milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
    if (state_->desc.logger != nullptr) {
        for (const Diagnostic& d : out.diagnostics)
            if (d.severity != Severity::note && !is_passed_on_warning(d))
                state_->desc.logger->log(d.severity == Severity::error ? LogLevel::error : LogLevel::warn, "shader", d.message, to_json(d));
        state_->tell_warnings(request, out.diagnostics);
    }
    return out;
}

}  // namespace aether::shader
