#include "aether/shader/reload.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <map>

namespace aether::shader {

struct PipelineSet::Job {
    std::atomic<bool> done = false;
    CompileOutput output;
    Pipeline pipeline;
    double milliseconds = 0;
    JobSystem::Handle handle;
};

struct PipelineSet::Entry {
    Id id = 0;
    std::string name;
    CompileRequest request;
    Build build;
    Pipeline pipeline;
    std::shared_ptr<Job> job;
    struct Stamp {
        std::filesystem::file_time_type time{};
        std::uintmax_t size = 0;
        bool operator==(const Stamp&) const = default;
    };
    struct Watched {
        std::string hash;
        std::optional<Stamp> checked;  // the file had `hash` when it looked like this
    };
    std::map<std::filesystem::path, Watched> files;

    bool changed() {
        for (auto& [path, file] : files) {
            std::error_code error;
            Stamp now{std::filesystem::last_write_time(path, error), 0};
            now.size = error ? 0 : std::filesystem::file_size(path, error);
            if (error) {
                if (!file.hash.empty()) return true;
                continue;
            }
            if (file.checked == now) continue;
            if (hash_file(path) != file.hash) return true;
            file.checked = now;  // touched only
        }
        return false;
    }
};

PipelineSet::PipelineSet(Compiler& compiler, JobSystem& jobs) : compiler_(compiler), jobs_(jobs) {}
PipelineSet::~PipelineSet() { wait(); }

void PipelineSet::start(Entry& entry) {
    entry.job = std::make_shared<Job>();
    // Copies what it needs, so the entry can be read while the job runs.
    entry.job->handle = jobs_.submit([&compiler = compiler_, request = entry.request, build = entry.build, job = entry.job] {
        const auto begin = std::chrono::steady_clock::now();
        job->output = compiler.compile(request);
        if (job->output.program) {
            auto pipeline = build(*job->output.program);
            if (pipeline) {
                job->pipeline = std::move(*pipeline);
            } else {
                for (Error& e : pipeline.error()) {
                    Diagnostic d{.message = std::move(e.message)};
                    // Metal reports "file:line:column", thanks to Slang's #line directives.
                    const std::size_t column = e.path.rfind(':'), line = column == 0 ? column : e.path.rfind(':', column - 1);
                    if (column != std::string::npos && line != std::string::npos && line > 0) {
                        d.file = e.path.substr(0, line);
                        d.line = static_cast<std::uint32_t>(std::strtoul(e.path.c_str() + line + 1, nullptr, 10));
                        d.column = static_cast<std::uint32_t>(std::strtoul(e.path.c_str() + column + 1, nullptr, 10));
                    } else if (!e.path.empty()) {
                        d.message = e.path + ": " + d.message;
                    }
                    job->output.diagnostics.push_back(std::move(d));
                }
            }
        }
        job->milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
        job->done = true;
    });
}

PipelineSet::Id PipelineSet::add(std::string name, CompileRequest request, Build build) {
    auto entry = std::make_unique<Entry>();
    entry->id = entries_.size();
    entry->name = std::move(name);
    entry->request = std::move(request);
    entry->build = std::move(build);
    start(*entry);
    entries_.push_back(std::move(entry));
    return entries_.size() - 1;
}

rhi::PipelineHandle PipelineSet::get(Id id) const { return id < entries_.size() ? entries_[id]->pipeline.get() : rhi::PipelineHandle{}; }

std::size_t PipelineSet::check_files() {
    std::size_t started = 0;
    for (auto& entry : entries_) {
        if (entry->job || !entry->changed()) continue;
        start(*entry);
        ++started;
    }
    return started;
}

std::vector<PipelineSet::Event> PipelineSet::apply() {
    std::vector<Event> events;
    for (auto& entry : entries_) {
        if (!entry->job || !entry->job->done) continue;
        const std::shared_ptr<Job> job = std::exchange(entry->job, nullptr);
        (void)jobs_.wait(job->handle);  // done; this only releases the handle
        entry->files.clear();
        for (const Dependency& d : job->output.dependencies) entry->files[d.path] = {d.hash, std::nullopt};
        const bool works = static_cast<bool>(job->pipeline);
        if (works) entry->pipeline = std::move(job->pipeline);
        events.push_back({entry->id, entry->name, works, std::move(job->output.diagnostics), job->milliseconds});
    }
    return events;
}

void PipelineSet::wait() {
    for (auto& entry : entries_)
        if (entry->job) (void)jobs_.wait(entry->job->handle);
}

}  // namespace aether::shader
