// Compiles one Slang file into a shader package at build time, so the shipped Player needs neither Slang nor source.
//   aether_shaderc in.slang -o out.shader [-e entry]... [-I dir]... [-D name=value]... [--msl] [--depfile out.d]
#include <algorithm>
#include <cstdio>
#include <print>
#include <string>
#include <string_view>

#include "aether/platform/files.h"
#include "aether/shader/compiler.h"
#include "aether/shader/package.h"

// A shipped MSL package contains text, unlike a prebuilt metallib. Keep the
// diagnostic file and line but not the absolute source directory. Compile
// errors and the local depfile still use the original paths.
static void localize_directives(std::string& code) {
    std::string output;
    output.reserve(code.size());
    std::string_view rest(code);
    while (!rest.empty()) {
        const auto end = rest.find('\n');
        const auto line = rest.substr(0, end);
        if (line.starts_with("#line ")) {
            const auto quote = line.find('"');
            const auto slash = line.find_last_of("/\\");
            if (quote < slash && slash != std::string_view::npos) {
                output.append(line.substr(0, quote + 1)).append(line.substr(slash + 1));
            } else output.append(line);
        } else output.append(line);
        if (end == std::string_view::npos) break;
        output.push_back('\n');
        rest.remove_prefix(end + 1);
    }
    code = std::move(output);
}

int main(int argc, char** argv) {
    using namespace aether;
    // On a Mac what the Player ships, elsewhere what there is.
    shader::CompileRequest request{.source = {}, .format = shader::kLocalFormat == rhi::ShaderFormat::msl ? rhi::ShaderFormat::metallib : shader::kLocalFormat};
    std::string output, depfile;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        const bool takes_value = arg == "-o" || arg == "-e" || arg == "-I" || arg == "-D" || arg == "--depfile";
        if (takes_value && i + 1 == argc) {
            std::println(stderr, "{} needs a value", arg);
            return 2;
        }
        if (arg == "-o") output = argv[++i];
        else if (arg == "-e") request.entry_points.emplace_back(argv[++i]);
        else if (arg == "-I") request.include_dirs.emplace_back(argv[++i]);
        else if (arg == "--depfile") depfile = argv[++i];
        else if (arg == "--msl") request.format = shader::kLocalFormat;  // on Windows it is the only one
        else if (arg == "-D") {
            const std::string_view define = argv[++i];
            const std::size_t equals = define.find('=');
            request.defines.emplace_back(define.substr(0, equals), equals == std::string_view::npos ? "1" : define.substr(equals + 1));
        } else if (arg.starts_with("-") || !request.source.empty()) {
            std::println(stderr, "unexpected argument '{}'", arg);
            return 2;
        } else request.source = arg;
    }
    if (request.source.empty() || output.empty()) {
        std::println(stderr, "usage: aether_shaderc in.slang -o out.shader [-e entry] [-I dir] [-D name=value] [--msl] [--depfile file]");
        return 2;
    }

    shader::Compiler compiler;
    shader::CompileOutput result = compiler.compile(request);
    for (const auto& d : result.diagnostics) std::println(stderr, "{}:{}:{}: {}: {} {}", d.file, d.line, d.column, to_string(d.severity), d.message, d.code);
    if (!result.program) return 1;
    if (std::ranges::any_of(result.diagnostics, shader::is_passed_on_warning)) {
        std::println(stderr, "{}: these warnings are errors in a build", request.source.string());
        return 1;
    }
    if (result.program->format == rhi::ShaderFormat::msl) localize_directives(result.program->code);
    auto written = platform::write_file_atomic(output, shader::write_package(*result.program));
    if (written && !depfile.empty()) {
        // Make syntax cannot name files that must stay absent, so a new file that shadows an import needs a clean build.
        std::string text = output + ":";
        for (const auto& d : result.dependencies) {
            if (d.hash.empty()) continue;
            text += " \\\n  ";
            for (const char c : d.path.generic_string()) text += c == ' ' ? std::string("\\ ") : std::string(1, c);
        }
        written = platform::write_file_atomic(depfile, text + "\n");
    }
    if (!written) {
        std::println(stderr, "{}", written.error().front().message);
        return 1;
    }
    return 0;
}
