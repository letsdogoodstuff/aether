#include <algorithm>
#include <cstdlib>
#include <format>

#include "internal.h"

namespace aether::rhi {
namespace detail {

double now() { return CACurrentMediaTime(); }

void Allocation::tell_system(bool resident) {
    if (resident) [device_.residency addAllocation:object_];
    else [device_.residency removeAllocation:object_];
    device_.residency_dirty = true;
}

namespace {
// Making new memory resident takes the system 0.02 ms per MB (M4), so 6 ms for 256 MB, and holds up the thread that asks first.
// Less than this is not worth a set of its own.
constexpr std::uint64_t kAhead = 1u << 20;
constexpr double kLongCommit = 1;  // ms
}  // namespace

// Whether anything is resident in time never depends on this: `residency` has it, too, and is committed before each submission.
std::unique_ptr<Allocation> DeviceState::allocate(AllocationObject object, MemoryCategory category, std::uint64_t bytes) {
    id<MTLResidencySet> own = nil;
    if (bytes >= kAhead) {
        MTLResidencySetDescriptor* d = [MTLResidencySetDescriptor new];
        d.label = @"new memory";
        own = [metal newResidencySetWithDescriptor:d error:nil];
        [own addAllocation:object];
        [own commit];
        [own requestResidency];
    }
    auto allocation = std::make_unique<Allocation>(*this, object, category, bytes);
    if (own != nil) {
        const std::lock_guard lock(memory_mutex);
        ahead.push_back(own);
    }
    return allocation;
}

Result<void> DeviceState::init(const DeviceDesc& d) {
    @autoreleasepool {
        desc = d;
        metal = MTLCreateSystemDefaultDevice();
        if (metal == nil) return failure("create device", Error{.code = ErrorCode::capability_missing, .message = "no Metal device"});
        name = metal.name.UTF8String;
        gpu_type = metal.architecture.name.UTF8String;
        if (![metal supportsFamily:MTLGPUFamilyMetal4])
            return failure("create device", Error{.code = ErrorCode::capability_missing,
                                                  .message = std::format("{} does not support Metal 4", name)});
        NSError* error = nil;
        MTL4CompilerDescriptor* compiler_desc = [MTL4CompilerDescriptor new];
        compiler_desc.label = ns(desc.label);
        if (auto ok = start_recording(compiler_desc); !ok) return failure("create device", std::move(ok.error()));
        compiler = [metal newCompilerWithDescriptor:compiler_desc error:&error];
        if (compiler == nil) return failure("create device", metal_errors(error, "Metal compiler"));
        open_ready();
        MTLResidencySetDescriptor* set_desc = [MTLResidencySetDescriptor new];
        set_desc.label = ns(desc.label);
        residency = [metal newResidencySetWithDescriptor:set_desc error:&error];
        if (residency == nil) return failure("create device", metal_errors(error, "residency set"));

        offer(Capability::ray_query, metal.supportsRaytracing);
        offer(Capability::intersection_functions, metal.supportsRaytracing && metal.supportsFunctionPointers);
        offer(Capability::mesh_shaders, true);  // every Metal 4 GPU
        offer(Capability::compute_queue, true);
        offer(Capability::bc_textures, metal.supportsBCTextureCompression);
        const bool scalers = [MTLFXTemporalScalerDescriptor supportsMetal4FX:metal];
        offer(Capability::temporal_upscaler, scalers && !no_more_scalers);
        if (scalers && no_more_scalers) {
            why_missing[static_cast<std::size_t>(Capability::temporal_upscaler)] = why_no_more_scalers();
            if (desc.logger != nullptr) desc.logger->log(LogLevel::warn, "rhi", "MetalFX is not used any more: " + why_no_more_scalers());
        }

        limits.max_buffer_size = metal.maxBufferLength;
        limits.max_texture_size_2d = 16384;
        const MTLSize group = metal.maxThreadsPerThreadgroup;
        limits.max_threads_per_group = static_cast<std::uint32_t>(group.width);
        ms_per_tick = 1000.0 / static_cast<double>([metal queryTimestampFrequency]);

        const char* validation = std::getenv("MTL_SHADER_VALIDATION");
        if (validation != nullptr && std::string_view(validation) != "0") kept_heaps = [NSMutableArray new];

        if (desc.gpu_timers) {
            MTL4CounterHeapDescriptor* heap = [MTL4CounterHeapDescriptor new];
            heap.type = MTL4CounterHeapTypeTimestamp;
            heap.count = kTimestamps;
            counters = [metal newCounterHeapWithDescriptor:heap error:&error];
            if (counters == nil) log(metal_errors(error, "no GPU timers"), "create device");
            for (std::uint32_t i = 0; counters != nil && i < kTimestamps / (kPassesPerChunk * 2); ++i) free_chunks.push_back(i);
            error = nil;
        }
        for (std::size_t i = 0; i < queues.size(); ++i) {
            MTL4CommandQueueDescriptor* queue_desc = [MTL4CommandQueueDescriptor new];
            queue_desc.label = i == 0 ? @"graphics" : @"compute";
            queues[i].metal = [metal newMTL4CommandQueueWithDescriptor:queue_desc error:&error];
            queues[i].event = [metal newSharedEvent];
            if (queues[i].metal == nil || queues[i].event == nil)
                return failure("create device", metal_errors(error, "command queue"));
            [queues[i].metal addResidencySet:residency];
        }
        return {};
    }
}

DeviceState::~DeviceState() {
    @autoreleasepool {
        wait_reported();  // before that, Metal still uses the command allocators
        clear_objects();
    }
}

void DeviceState::collect() {
    @autoreleasepool { collect_finished(); }
}

void DeviceState::ask_driver(MemoryReport& out) const {
    out.driver_allocated = metal.currentAllocatedSize;
    out.budget = metal.recommendedMaxWorkingSetSize;
}

std::unique_ptr<Recorder> DeviceState::make_recorder(QueueType queue) {
    @autoreleasepool {
        auto recorder = std::make_unique<Recorder>();
        recorder->queue = queue;
        recorder->allocator = [metal newCommandAllocator];
        recorder->buffer = [metal newCommandBuffer];
        MTL4ArgumentTableDescriptor* table = [MTL4ArgumentTableDescriptor new];
        table.maxBufferBindCount = kVertexBufferIndex + 1;
        table.initializeBindings = YES;
        recorder->table = [metal newArgumentTableWithDescriptor:table error:nil];
        if (recorder->allocator == nil || recorder->buffer == nil || recorder->table == nil) return nullptr;
        return recorder;
    }
}

void DeviceState::reset(Recorder& recorder) {
    [recorder.allocator reset];
    for (const std::uint32_t chunk : recorder.chunks) {
        if (chunk == kNoChunk) continue;
        [counters invalidateCounterRange:NSMakeRange(chunk * kPassesPerChunk * 2, kPassesPerChunk * 2)];
        free_chunks.push_back(chunk);
    }
    recorder.chunks.clear();
}

std::uint32_t DeviceState::take_chunk() {
    const std::lock_guard lock(lifetime_mutex);
    if (free_chunks.empty()) return kNoChunk;
    const std::uint32_t chunk = free_chunks.back();
    free_chunks.pop_back();
    return chunk;
}

// When the list ran is in Metal's report already.
std::vector<double> DeviceState::read_times(const Pending& finished, Feedback::Span&) {
    const std::vector<std::uint32_t>& chunks = finished.recorder->chunks;
    std::vector<double> out;
    for (const std::uint32_t chunk : chunks) {
        std::array<MTL4TimestampHeapEntry, kPassesPerChunk * 2> entries{};
        if (chunk != kNoChunk) {
            NSData* data = [counters resolveCounterRange:NSMakeRange(chunk * kPassesPerChunk * 2, kPassesPerChunk * 2)];
            [data getBytes:entries.data() length:sizeof(entries)];
        }
        for (const MTL4TimestampHeapEntry& e : entries) out.push_back(static_cast<double>(e.timestamp) * ms_per_tick);
    }
    return out;
}

void DeviceState::execute(CommandState& commands, std::span<const Submission> waits, std::uint64_t value) {
    @autoreleasepool {
        commit_residency();
        const auto index = static_cast<std::size_t>(commands.queue);
        const Queue& queue = queues[index];
        for (const Submission& wait : waits)
            if (wait.value > 0) [queue.metal waitForEvent:queues[static_cast<std::size_t>(wait.queue)].event value:wait.value];
        MTL4CommitOptions* options = [MTL4CommitOptions new];
        const std::shared_ptr<Feedback> outcome = feedback;
        [options addFeedbackHandler:^(id<MTL4CommitFeedback> result) {
          std::string error;
          if (result.error != nil) {
              const char* const text = result.error.localizedDescription.UTF8String;
              constexpr std::array kCodes{"none", "timeout", "not permitted", "out of memory", "device removed", "access revoked", "internal"};
              const bool known = [result.error.domain isEqualToString:MTL4CommandQueueErrorDomain] && result.error.code >= 0 && result.error.code < static_cast<NSInteger>(kCodes.size());
              error = std::format("{} ({} {}{}{})", text != nullptr ? text : "no description", result.error.domain.UTF8String, result.error.code, known ? ", " : "", known ? kCodes[static_cast<std::size_t>(result.error.code)] : "");
          }
          outcome->report(index, value, result.GPUStartTime, result.GPUEndTime, std::move(error));
        }];
        const id<MTL4CommandBuffer> buffer = commands.recorder->buffer;
        [queue.metal commit:&buffer count:1 options:options];
        [queue.metal signalEvent:queue.event value:value];
    }
}

void DeviceState::commit_residency() {
    std::vector<id<MTLResidencySet>> taken_over;
    double milliseconds = 0;
    {
        const std::lock_guard lock(memory_mutex);
        if (!residency_dirty) return;
        const double begun = now();
        [residency commit];
        milliseconds = (now() - begun) * 1000;
        residency_dirty = false;
        taken_over.swap(ahead);
    }
    for (const id<MTLResidencySet>& set : taken_over) [set endResidency];
    if (milliseconds > kLongCommit && desc.logger != nullptr)
        desc.logger->log(LogLevel::info, "rhi", std::format("making memory resident held up a submission for {:.1f} ms", milliseconds));
}

}  // namespace detail

using namespace detail;

Result<void*> Device::native_texture(TextureHandle handle) {
    const auto texture = state_->textures.get(handle);
    if (!texture) return state_->failure("native texture", stale(handle, "texture"));
    return (__bridge void*)texture->metal;
}

void* Device::native_event(QueueType queue) const { return (__bridge void*)state_->queues[static_cast<std::size_t>(queue)].event; }

void Device::wait_for_native(QueueType queue, void* event, std::uint64_t value) {
    @autoreleasepool {
        const std::lock_guard lock(state_->submit_mutex);
        [state_->queues[static_cast<std::size_t>(queue)].metal waitForEvent:(__bridge id<MTLSharedEvent>)event value:value];
        state_->queues[static_cast<std::size_t>(queue)].outside = true;
    }
}

}  // namespace aether::rhi
