#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "aether/core/jobs.h"
#include "aether/rhi/device.h"
#include "aether/shader/compiler.h"

namespace aether::shader {

// Pipelines that follow their source files. Compiles and builds run as jobs. A pipeline is replaced only by a working
// one, and only inside apply(), so a frame never sees two versions. Use from one thread.
class PipelineSet {
public:
    using Id = std::size_t;
    using Pipeline = rhi::Owned<rhi::PipelineHandle>;
    using Build = std::function<Result<Pipeline>(const rhi::ShaderProgram&)>;  // runs on a worker

    struct Event {
        Id id = 0;
        std::string name;
        bool replaced = false;  // false: the previous pipeline stays in use
        std::vector<Diagnostic> diagnostics{};
        double milliseconds = 0;
    };

    PipelineSet(Compiler& compiler, JobSystem& jobs);
    ~PipelineSet();  // waits for its jobs
    PipelineSet(const PipelineSet&) = delete;
    PipelineSet& operator=(const PipelineSet&) = delete;

    Id add(std::string name, CompileRequest request, Build build);  // starts the first compile
    rhi::PipelineHandle get(Id id) const;  // the last working pipeline; empty until the first success was applied

    // Starts a job for every pipeline with a changed, added or removed dependency. Costs two stats per dependency.
    // Returns how many were started.
    std::size_t check_files();
    std::vector<Event> apply();  // takes over finished jobs; call between frames
    void wait();                 // for all running jobs, e.g. at startup

private:
    struct Entry;
    struct Job;
    void start(Entry& entry);
    Compiler& compiler_;
    JobSystem& jobs_;
    std::vector<std::unique_ptr<Entry>> entries_;
};

}  // namespace aether::shader
