#include <algorithm>
#include <cstdlib>
#include <format>
#include <limits>

#include "internal.h"

namespace aether::rhi {
namespace detail {

Allocation::Allocation(DeviceState& device, id<MTLAllocation> object, MemoryCategory category, std::uint64_t size)
    : bytes(size), device_(device), object_(object), category_(category) {
    {
        const std::lock_guard lock(device_.memory_mutex);
        MemoryUse& use = device_.report.categories[static_cast<std::size_t>(category_)];
        use.bytes += bytes;
        ++use.count;
        device_.report.total += bytes;
        set_resident(true);
    }
}

Allocation::~Allocation() {
    const std::lock_guard lock(device_.memory_mutex);
    set_resident(false);
    MemoryUse& use = device_.report.categories[static_cast<std::size_t>(category_)];
    use.bytes -= bytes;
    --use.count;
    device_.report.total -= bytes;
}

void Allocation::restore() {
    const std::lock_guard lock(device_.memory_mutex);
    wanted_ = true;
    set_resident(true);
}

std::uint64_t Allocation::request_eviction() {
    const std::lock_guard lock(device_.memory_mutex);
    return wanted_.exchange(false) ? ++evictions_ : 0;
}

void Allocation::evict(std::uint64_t ticket) {
    const std::lock_guard lock(device_.memory_mutex);
    if (!wanted_ && ticket == evictions_) set_resident(false);
}

void Allocation::set_resident(bool resident) {
    if (resident_ == resident) return;
    if (resident) {
        [device_.residency addAllocation:object_];
        device_.report.resident += bytes;
    } else {
        [device_.residency removeAllocation:object_];
        device_.report.resident -= bytes;
    }
    resident_ = resident;
    device_.residency_dirty = true;
}

Result<void> DeviceState::init(const DeviceDesc& d) {
    desc = d;
    metal = MTLCreateSystemDefaultDevice();
    if (metal == nil) return failure("create device", Error{.code = ErrorCode::capability_missing, .message = "no Metal device"});
    name = metal.name.UTF8String;
    if (![metal supportsFamily:MTLGPUFamilyMetal4])
        return failure("create device", Error{.code = ErrorCode::capability_missing,
                                              .message = std::format("{} does not support Metal 4", name)});
    NSError* error = nil;
    MTL4CompilerDescriptor* compiler_desc = [MTL4CompilerDescriptor new];
    compiler_desc.label = ns(desc.label);
    compiler = [metal newCompilerWithDescriptor:compiler_desc error:&error];
    if (compiler == nil) return failure("create device", metal_errors(error, "Metal compiler"));
    MTLResidencySetDescriptor* set_desc = [MTLResidencySetDescriptor new];
    set_desc.label = ns(desc.label);
    residency = [metal newResidencySetWithDescriptor:set_desc error:&error];
    if (residency == nil) return failure("create device", metal_errors(error, "residency set"));

    const auto offer = [&](Capability c, bool present) {
        const bool hidden = std::ranges::find(desc.disable, c) != desc.disable.end();
        available[static_cast<std::size_t>(c)] = present && !hidden;
        if (present && hidden) why_missing[static_cast<std::size_t>(c)] = "DeviceDesc::disable hides it";
    };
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

namespace {
constexpr double kSecondLook = 0.05;  // of the stall limit, before the device counts as lost
std::mutex all_mutex;
std::vector<std::weak_ptr<DeviceState>> all;
}  // namespace

std::atomic<bool> no_more_scalers = false;

std::string why_no_more_scalers() {
    return std::format("the GPU failed within {} s of making a MetalFX scaler, so this process makes no more of them", kScalerSuspect);
}

void Feedback::lose(std::string reason) {
    if (!lost) {
        lost = std::move(reason);
        if (scaler_made > 0 && CACurrentMediaTime() - scaler_made < kScalerSuspect) no_more_scalers = true;
    }
    changed.notify_all();
}

void Feedback::lose(std::string reason, std::size_t queue, std::uint64_t value, double start, double end) {
    if (lost) return;  // the first is the cause, and the others follow by the dozen
    reason += unfinished(queue, value);
    reason += end > start ? std::format("; the GPU worked on it for {:.3f} s", end - start) : "; the GPU gave no times for it";
    lose(std::move(reason));
}

std::string Feedback::describe(std::size_t queue, std::uint64_t value, const std::vector<PassRecord>** passes) const {
    const auto name = [](std::size_t q) { return q == 0 ? "graphics" : "compute"; };
    const auto found = notes[queue].find(value);
    if (found == notes[queue].end()) return std::format("{} {}", name(queue), value);
    const Note& note = found->second;
    std::string out = std::format("'{}' ({} {}, submitted {:.2f} s ago", note.label, name(queue), value, CACurrentMediaTime() - note.begun);
    for (const Submission& w : note.waits) {
        const auto other = static_cast<std::size_t>(w.queue);
        out += std::format("; waits for {} {}, which is {}", name(other), w.value, reported[other] >= w.value ? "finished" : "not finished");
    }
    if (note.outside) out += "; waits for an event from outside the engine";
    constexpr std::size_t kNames = 60;
    const auto same = [](const PassRecord& a, const PassRecord& b) { return a.name == b.name; };
    if (note.passes->empty()) out += "; no passes";
    else if (*passes != nullptr && std::ranges::equal(**passes, *note.passes, same)) out += "; the same passes";
    else {
        out += "; passes: ";
        for (std::size_t p = 0; p < std::min(note.passes->size(), kNames); ++p)
            out += std::format("{}{}{}", p == 0 ? "" : ", ", std::string((*note.passes)[p].depth, '>'), (*note.passes)[p].name);
        if (note.passes->size() > kNames) out += std::format(" and {} more", note.passes->size() - kNames);
    }
    *passes = note.passes.get();
    return out + ")";
}

std::string Feedback::unfinished(std::size_t queue, std::uint64_t value) const {
    std::string out;
    const std::vector<PassRecord>* passes = nullptr;
    if (value != 0) out = " in " + describe(queue, value, &passes);
    std::size_t told = 0, more = 0;
    for (std::size_t q = 0; q < notes.size(); ++q)
        for (const auto& [v, note] : notes[q]) {
            if (q == queue && v == value) continue;
            if (told == 4) ++more;
            else out += (told++ == 0 ? "; not finished: " : ", ") + describe(q, v, &passes);
        }
    if (more > 0) out += std::format(" and {} more", more);
    if (scaler_made > 0) out += std::format("; the last MetalFX scaler was made {:.2f} s ago", CACurrentMediaTime() - scaler_made);
    return out;
}

void Feedback::report(std::size_t queue, std::uint64_t value, double start, double end, std::string error) {
    const std::lock_guard guard(mutex);
    progress = CACurrentMediaTime();
    if (!error.empty()) lose(std::move(error), queue, value, start, end);
    notes[queue].erase(value);
    if (value <= reported[queue]) return;
    spans[queue][value] = {start, end};
    ends[queue][value] = end;
    while (ends[queue].size() > 64) ends[queue].erase(ends[queue].begin());
    early[queue].insert(value);
    while (early[queue].erase(reported[queue] + 1) != 0) ++reported[queue];
    changed.notify_all();
}

// By a clock that stands still while the computer sleeps, as the GPU does.
bool Feedback::wait(std::unique_lock<std::mutex>& lock, double seconds, const std::function<bool()>& done) {
    const double deadline = CACurrentMediaTime() + seconds;
    for (;;) {
        if (done()) return true;
        const double left = std::min(deadline, progress + stall_limit) - CACurrentMediaTime();
        if (lost || left <= 0) return false;
        changed.wait_for(lock, std::chrono::duration<double>(left));
    }
}

bool DeviceState::wait_reported() {
    std::array<std::uint64_t, 2> values;
    {
        const std::lock_guard lock(submit_mutex);
        values = {queues[0].submitted, queues[1].submitted};
    }
    const auto done = [&] { return feedback->reported[0] >= values[0] && feedback->reported[1] >= values[1]; };
    std::unique_lock lock(feedback->mutex);
    if (feedback->wait(lock, feedback->stall_limit, done)) return true;
    feedback->lose(std::format("the GPU did not finish within {} s{}", feedback->stall_limit, feedback->unfinished()));
    // Metal reports what a failed GPU leaves undone within milliseconds.
    return feedback->changed.wait_for(lock, std::chrono::seconds(1), done);
}

std::vector<std::shared_ptr<DeviceState>> devices(std::string_view label) {
    std::vector<std::shared_ptr<DeviceState>> out;
    const std::lock_guard lock(all_mutex);
    for (const auto& one : all)
        if (auto device = one.lock(); device && device->desc.label == label) out.push_back(std::move(device));
    return out;
}

Result<void> DeviceState::alive(std::string_view operation) {
    std::string reason;
    {
        const std::lock_guard guard(feedback->mutex);
        if (!feedback->lost) return {};
        reason = *feedback->lost;
    }
    Error error{.code = ErrorCode::device_lost, .message = "the GPU device is lost: " + reason, .hint = "only a new device helps"};
    if (told_lost.exchange(true)) return fail(std::move(error));
    return failure(operation, std::move(error));
}

DeviceState::~DeviceState() {
    @autoreleasepool {
        wait_reported();  // before that, Metal still uses the command allocators
        pending.clear();
        retired.clear();
        recorders.clear();
        swapchains.clear();
        upscalers.clear();
        pipelines.clear();
        accels.clear();
        textures.clear();
        heaps.clear();
        buffers.clear();
    }
}

std::optional<std::string> DeviceState::why_not(Capability c) const {
    if (has(c)) return std::nullopt;
    const std::string& why = why_missing[static_cast<std::size_t>(c)];
    return why.empty() ? std::format("{} does not offer it", name) : why;
}

Result<void> DeviceState::need(Capability c, std::string_view operation) const {
    const auto why = why_not(c);
    if (!why) return {};
    return fail(Error{.code = ErrorCode::capability_missing,
                      .message = std::format("{} needs {}, which this device does not have: {}", operation, to_string(c), *why),
                      .path = std::string(to_string(c)),
                      .hint = "check Device::has() first"});
}

void DeviceState::log(const Errors& errors, std::string_view operation) {
    if (desc.logger == nullptr) return;
    for (const Error& e : errors) desc.logger->log(LogLevel::error, "rhi", std::format("{}: {}", operation, e.message), to_json(e));
}

void DeviceState::retire(std::shared_ptr<void> object, std::uint64_t bytes, std::function<void()> then) {
    const std::lock_guard lock(lifetime_mutex);
    retired.push_back({.serial = next_serial, .bytes = bytes, .object = std::move(object), .then = std::move(then)});
}

std::uint64_t DeviceState::begin_serial() {
    const std::lock_guard lock(lifetime_mutex);
    live_serials.insert(++next_serial);
    return next_serial;
}

void DeviceState::drop_serial(std::uint64_t serial) {
    const std::lock_guard lock(lifetime_mutex);
    live_serials.erase(serial);
}

std::unique_ptr<Recorder> DeviceState::take_recorder() {
    {
        const std::lock_guard lock(lifetime_mutex);
        if (!recorders.empty()) {
            auto recorder = std::move(recorders.back());
            recorders.pop_back();
            pooled_bytes -= recorder->kept;
            return recorder;
        }
    }
    auto recorder = std::make_unique<Recorder>();
    recorder->allocator = [metal newCommandAllocator];
    recorder->buffer = [metal newCommandBuffer];
    MTL4ArgumentTableDescriptor* table = [MTL4ArgumentTableDescriptor new];
    table.maxBufferBindCount = kVertexBufferIndex + 1;
    table.initializeBindings = YES;
    recorder->table = [metal newArgumentTableWithDescriptor:table error:nil];
    if (recorder->allocator == nil || recorder->buffer == nil || recorder->table == nil) return nullptr;
    return recorder;
}

void DeviceState::return_recorder(std::unique_ptr<Recorder> recorder, std::uint64_t serial) {
    if (recorders.size() >= kMaxPooledRecorders) return;
    [recorder->allocator reset];
    recorder->last_used = serial;
    const std::uint64_t budget = kMaxPooledBytes - std::min(kMaxPooledBytes, pooled_bytes);
    recorder->kept = recorder->upload.recycle(budget, serial);
    recorder->kept += recorder->scratch.recycle(budget - recorder->kept, serial);
    pooled_bytes += recorder->kept;
    recorders.push_back(std::move(recorder));
}

std::uint32_t DeviceState::take_chunk() {
    const std::lock_guard lock(lifetime_mutex);
    if (free_chunks.empty()) return kNoChunk;
    const std::uint32_t chunk = free_chunks.back();
    free_chunks.pop_back();
    return chunk;
}

void DeviceState::return_chunks(const std::vector<std::uint32_t>& chunks) {
    for (const std::uint32_t chunk : chunks) {
        if (chunk == kNoChunk) continue;
        [counters invalidateCounterRange:NSMakeRange(chunk * kPassesPerChunk * 2, kPassesPerChunk * 2)];
        free_chunks.push_back(chunk);
    }
}

namespace {
// `list` is when Metal says that this submission ran, `last_end` the end of those before it on this queue.
std::vector<PassTiming> resolve(id<MTL4CounterHeap> heap, const std::vector<std::uint32_t>& chunks, const std::vector<PassRecord>& passes, double ms_per_tick,
                                Feedback::Span list, double& last_end) {
    std::vector<PassTiming> out;
    std::vector<MTL4TimestampHeapEntry> entries(chunks.size() * kPassesPerChunk * 2);
    for (std::size_t i = 0; i < chunks.size(); ++i) {
        if (chunks[i] == kNoChunk) continue;
        NSData* data = [heap resolveCounterRange:NSMakeRange(chunks[i] * kPassesPerChunk * 2, kPassesPerChunk * 2)];
        [data getBytes:entries.data() + i * kPassesPerChunk * 2 length:kPassesPerChunk * 2 * sizeof(MTL4TimestampHeapEntry)];
    }
    // Lists overlap where no barrier forbids it. What ran while an older list did counts for that one.
    const bool known = list.start > 0 && list.end >= list.start;
    const double start = std::max(list.start * 1000, last_end), end = list.end * 1000;
    if (known) last_end = std::max(last_end, end);
    double previous = 0;
    for (const PassRecord& pass : passes) {
        const auto at = [&](int index) -> std::optional<double> {
            if (index == kNoTimestamp || !known) return std::nullopt;
            if (index == kListStart) return start;
            return static_cast<double>(entries[static_cast<std::size_t>(index)].timestamp) * ms_per_tick;
        };
        const auto from = at(pass.start), to = at(pass.end);
        // Metal wrote no timestamp, or one that cannot be, as a pass with work takes some time: rather no time than a wrong
        // one. The two clocks agree to a microsecond.
        const bool sound = from && to && *from >= start - 0.001 && *to > *from && *to <= end + 0.001;
        out.push_back({.name = pass.name, .depth = pass.depth, .measured = sound, .start_ms = sound ? std::max(0.0, *from - start) : previous, .duration_ms = sound ? *to - *from : 0});
        if (sound) previous = *to - start;
    }
    return out;
}
}  // namespace

void DeviceState::collect() {
    std::vector<Retired> dead;
    bool released = false;
    @autoreleasepool {
        const std::lock_guard lock(lifetime_mutex);
        // The event is signalled before Metal is through with a submission; recycling its allocator then crashes later.
        std::array<std::uint64_t, 2> done;
        std::array<std::map<std::uint64_t, Feedback::Span>, 2> spans;
        {
            const std::lock_guard guard(feedback->mutex);
            done = feedback->reported;
            for (std::size_t i = 0; i < spans.size(); ++i)  // one reported early stays for later
                while (!feedback->spans[i].empty() && feedback->spans[i].begin()->first <= done[i]) spans[i].insert(feedback->spans[i].extract(feedback->spans[i].begin()));
        }
        for (auto it = pending.begin(); it != pending.end();) {
            const auto queue = static_cast<std::size_t>(it->submission.queue);
            if (it->submission.value > done[queue]) {
                ++it;
                continue;
            }
            const Feedback::Span span = spans[queue][it->submission.value];
            const double before = std::max(last_ends[queue], span.start * 1000);
            timings[queue].push_back({it->submission.value, std::max(0.0, span.end * 1000 - before), resolve(counters, it->chunks, *it->passes, ms_per_tick, span, last_ends[queue])});
            if (timings[queue].size() > 64) timings[queue].pop_front();
            return_chunks(it->chunks);
            return_recorder(std::move(it->recorder), it->serial);
            live_serials.erase(it->serial);
            it = pending.erase(it);
            released = true;
        }
        // Those of a burst are at the bottom of the pile, and nobody comes to take them.
        std::erase_if(recorders, [&](const std::unique_ptr<Recorder>& r) {
            if (r->last_used + kRecorderAge >= next_serial) return false;
            pooled_bytes -= r->kept;
            return released = true;
        });
        const std::uint64_t oldest = live_serials.empty() ? std::numeric_limits<std::uint64_t>::max() : *live_serials.begin();
        while (!retired.empty() && retired.front().serial < oldest) {
            dead.push_back(std::move(retired.front()));
            retired.pop_front();
        }
    }
    @autoreleasepool {
        for (Retired& r : dead) {
            if (r.then) r.then();
            r = {};
        }
    }
    if (!released && dead.empty()) return;
    // The residency set holds on to what left it until the next commit, which may be far away if rendering is paused.
    const std::lock_guard lock(submit_mutex);
    commit_residency();
}

Result<DeviceState::Timings> DeviceState::timings_of(Submission submission) {
    collect();
    const std::lock_guard lock(lifetime_mutex);
    for (const Timings& t : timings[static_cast<std::size_t>(submission.queue)])
        if (t.value == submission.value) return t;
    const std::lock_guard guard(feedback->mutex);
    return fail(Error{.code = ErrorCode::not_found, .message = "the submission is not finished, or its timings were dropped",
                      .retryable = feedback->reported[static_cast<std::size_t>(submission.queue)] < submission.value});
}

void DeviceState::commit_residency() {
    const std::lock_guard lock(memory_mutex);
    if (!residency_dirty) return;
    [residency commit];
    residency_dirty = false;
}

}  // namespace detail

using detail::DeviceState;

Device::Device(std::shared_ptr<DeviceState> state) : state_(std::move(state)) {}
Device::Device(Device&&) noexcept = default;
Device& Device::operator=(Device&& other) noexcept {
    if (this == &other) return *this;
    const Device old(std::move(*this));  // ends as if it had gone out of scope
    state_ = std::move(other.state_);
    return *this;
}
// A command list that is still open keeps the state alive, but the GPU's work and the use of the logger end here.
Device::~Device() {
    if (!state_) return;
    // What the GPU may still use can never be freed: without its command allocators, Metal ends the process.
    if (!state_->wait_reported()) (void)new std::shared_ptr<DeviceState>(state_);
    state_->collect();
    state_->desc.logger = nullptr;
}

Result<Device> Device::create(const DeviceDesc& desc) {
    @autoreleasepool {
        auto state = std::make_shared<DeviceState>();
        if (auto ok = state->init(desc); !ok) return std::unexpected(std::move(ok.error()));
        {
            const std::lock_guard lock(detail::all_mutex);
            std::erase_if(detail::all, [](const auto& one) { return one.expired(); });
            detail::all.push_back(state);
        }
        return Device(std::move(state));
    }
}

const std::string& Device::name() const { return state_->name; }
bool Device::has(Capability capability) const { return capability < Capability::count && state_->has(capability); }
std::optional<std::string> Device::why_not(Capability capability) const { return capability < Capability::count ? state_->why_not(capability) : "there is no such capability"; }
const Limits& Device::limits() const { return state_->limits; }

std::vector<Capability> Device::capabilities() const {
    std::vector<Capability> out;
    for (std::size_t i = 0; i < state_->available.size(); ++i)
        if (state_->available[i]) out.push_back(static_cast<Capability>(i));
    return out;
}

MemoryReport Device::memory() {
    state_->collect();
    MemoryReport report;
    {
        const std::lock_guard lock(state_->memory_mutex);
        report = state_->report;
    }
    report.driver_allocated = state_->metal.currentAllocatedSize;
    report.budget = state_->metal.recommendedMaxWorkingSetSize;
    const std::lock_guard lock(state_->lifetime_mutex);
    for (const auto& r : state_->retired) report.awaiting_release += r.bytes;
    return report;
}

Result<CommandList> Device::begin_commands(QueueType queue, std::string_view label) {
    @autoreleasepool {
        if (auto ok = state_->alive("begin commands"); !ok) return std::unexpected(std::move(ok.error()));
        if (queue == QueueType::compute)
            if (auto ok = state_->need(Capability::compute_queue, "a compute command list"); !ok)
                return state_->failure("begin commands", std::move(ok.error()));
        state_->collect();
        auto commands = std::make_unique<detail::CommandState>(state_, queue, label);
        if (!commands->recorder)
            return state_->failure("begin commands", Error{.message = "Metal could not create command objects"});
        return CommandList(std::move(commands));
    }
}

Result<Submission> Device::submit(CommandList list, std::span<const Submission> waits) {
    @autoreleasepool {
        if (!list.state_) return state_->failure("submit", Error{.code = ErrorCode::invalid_value, .message = "the command list was moved from"});
        detail::CommandState& commands = *list.state_;
        if (commands.device != state_)
            return state_->failure("submit", Error{.code = ErrorCode::invalid_value, .message = "the command list belongs to another device"});
        if (auto ok = state_->alive("submit"); !ok) return std::unexpected(std::move(ok.error()));
        commands.finish();
        if (!commands.errors.empty()) return state_->failure("submit", std::move(commands.errors));

        std::unique_lock lock(state_->submit_mutex);
        for (const Submission& wait : waits) {
            if (wait.value > state_->queues[static_cast<std::size_t>(wait.queue)].submitted)
                return state_->failure("submit", Error{.code = ErrorCode::invalid_value,
                                                       .message = std::format("waits for value {}, which was never submitted", wait.value)});
        }
        Errors errors;
        for (const auto& [texture, uses] : commands.texture_uses)
            if (const auto problem = uses.check(texture->uses))
                add_error(errors, {.code = ErrorCode::conflict, .message = std::format("texture '{}': {}", texture->desc.label, *problem),
                                   .path = commands.label, .hint = "a barrier is missing before this command list"});
        for (const auto& accel : commands.built_before)
            if (!accel->built)
                add_error(errors, {.code = ErrorCode::conflict, .message = std::format("acceleration structure '{}' was never built", accel->label()),
                                   .path = commands.label, .hint = "build it in this command list or in one submitted earlier"});
        for (const auto& [from, to] : commands.compactions)
            if (from->builds != to->builds)
                add_error(errors, {.code = ErrorCode::conflict, .message = std::format("BLAS '{}' was built again after the target of compact_blas was created for it", from->label()),
                                   .path = commands.label, .hint = "query the size again and create a new target"});
        if (!errors.empty()) {
            lock.unlock();
            return state_->failure("submit", std::move(errors));
        }
        for (const auto& [texture, uses] : commands.texture_uses) uses.apply(texture->uses);
        for (const auto& accel : commands.built_here) accel->built = true;
        // The GPU may still be writing the sizes that are replaced.
        const auto replace_size = [&](detail::Accel& blas, std::shared_ptr<detail::Buffer> size) {
            if (auto old = std::exchange(blas.compacted_size, std::move(size))) state_->retire(std::move(old));
        };
        for (const auto& [blas, count] : commands.blas_builds) {
            blas->builds += count;
            replace_size(*blas, nullptr);
        }
        for (auto& query : commands.size_queries) {
            const auto built = commands.blas_builds.find(query.blas);
            if (query.builds == (built == commands.blas_builds.end() ? 0 : built->second)) replace_size(*query.blas, std::move(query.size));
            else state_->retire(std::move(query.size));  // the list built it again after the query
        }
        for (auto& build : commands.tlas_builds) {
            // The GPU may still be tracing the old contents, so the old references leave through the retire queue.
            auto old = std::make_shared<std::vector<std::shared_ptr<detail::Accel>>>(std::move(build.tlas->references));
            build.tlas->references = std::move(build.references);
            build.tlas->instance_count = build.count;
            state_->retire(std::move(old));
        }
        state_->commit_residency();

        detail::Queue& queue = state_->queues[static_cast<std::size_t>(commands.queue)];
        for (const Submission& wait : waits)
            if (wait.value > 0) [queue.metal waitForEvent:state_->queues[static_cast<std::size_t>(wait.queue)].event value:wait.value];
        const auto passes = std::make_shared<const std::vector<detail::PassRecord>>(std::move(commands.passes));
        {
            detail::Note note{.label = commands.label, .passes = passes, .begun = CACurrentMediaTime(), .waits = {}, .outside = std::exchange(queue.outside, false)};
            std::ranges::copy_if(waits, std::back_inserter(note.waits), [&](const Submission& w) { return w.value > 0 && w.queue != commands.queue; });
            const std::lock_guard guard(state_->feedback->mutex);
            state_->feedback->notes[static_cast<std::size_t>(commands.queue)].emplace(queue.submitted + 1, std::move(note));
            if (state_->feedback->reported[0] >= state_->queues[0].submitted && state_->feedback->reported[1] >= state_->queues[1].submitted) state_->feedback->progress = CACurrentMediaTime();
        }
        const std::uint64_t value = ++queue.submitted;
        MTL4CommitOptions* options = [MTL4CommitOptions new];
        const std::shared_ptr<detail::Feedback> feedback = state_->feedback;
        const auto queue_index = static_cast<std::size_t>(commands.queue);
        [options addFeedbackHandler:^(id<MTL4CommitFeedback> result) {
          std::string error;
          if (result.error != nil) {
              const char* const text = result.error.localizedDescription.UTF8String;
              constexpr std::array kCodes{"none", "timeout", "not permitted", "out of memory", "device removed", "access revoked", "internal"};
              const bool known = [result.error.domain isEqualToString:MTL4CommandQueueErrorDomain] && result.error.code >= 0 && result.error.code < static_cast<NSInteger>(kCodes.size());
              error = std::format("{} ({} {}{}{})", text != nullptr ? text : "no description", result.error.domain.UTF8String, result.error.code, known ? ", " : "", known ? kCodes[static_cast<std::size_t>(result.error.code)] : "");
          }
          feedback->report(queue_index, value, result.GPUStartTime, result.GPUEndTime, std::move(error));
        }];
        const id<MTL4CommandBuffer> buffer = commands.recorder->buffer;
        [queue.metal commit:&buffer count:1 options:options];
        [queue.metal signalEvent:queue.event value:value];

        const Submission submission{commands.queue, value};
        {
            const std::lock_guard guard(state_->lifetime_mutex);
            state_->pending.push_back({submission, commands.serial, std::move(commands.recorder), passes, std::move(commands.chunks), std::move(commands.held)});
            commands.submitted = true;
        }
        lock.unlock();
        state_->collect();
        return submission;
    }
}

Result<void*> Device::native_texture(TextureHandle handle) {
    const auto texture = state_->textures.get(handle);
    if (!texture) return state_->failure("native texture", detail::stale(handle, "texture"));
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

bool Device::finished(Submission submission) const {
    const std::lock_guard lock(state_->feedback->mutex);
    return state_->feedback->lost || state_->feedback->reported[static_cast<std::size_t>(submission.queue)] >= submission.value;
}

std::optional<std::string> Device::lost() const {
    const std::lock_guard lock(state_->feedback->mutex);
    return state_->feedback->lost;
}

// Only Metal's report counts, as the queue's event is not signalled after an error, and otherwise before Metal is through.
Result<void> Device::wait(Submission submission, std::chrono::milliseconds timeout) {
    @autoreleasepool {
        const auto index = static_cast<std::size_t>(submission.queue);
        {
            const std::lock_guard lock(state_->submit_mutex);
            if (submission.value > state_->queues[index].submitted)
                return state_->failure("wait", Error{.code = ErrorCode::invalid_value, .message = "waits for a value that was never submitted"});
        }
        bool done = false;
        {
            detail::Feedback& feedback = *state_->feedback;
            std::unique_lock lock(feedback.mutex);
            const auto over = [&] { return feedback.reported[index] >= submission.value; };
            // Slow is not lost: while other programs keep the GPU busy, some of our work still comes to an end.
            const auto stalled = [&] { return !feedback.lost && CACurrentMediaTime() - feedback.progress >= feedback.stall_limit; };
            done = feedback.wait(lock, std::chrono::duration<double>(timeout).count(), over);
            // If this process was paused, the reports of what the GPU did meanwhile come only now, after this thread went on.
            if (!done && stalled()) {
                feedback.changed.wait_for(lock, std::chrono::duration<double>(feedback.stall_limit * detail::kSecondLook), [&] { return over() || feedback.lost; });
                done = over();
            }
            if (!done && stalled()) feedback.lose(std::format("the GPU finished nothing for {:.1f} s{}", CACurrentMediaTime() - feedback.progress, feedback.unfinished()));
        }
        if (auto ok = state_->alive("wait"); !ok) return ok;
        if (!done)
            return state_->failure("wait", Error{.code = ErrorCode::timeout,
                                                 .message = std::format("the GPU did not finish within {} ms", timeout.count()),
                                                 .retryable = true});
        state_->collect();
        return {};
    }
}

Result<void> Device::wait_idle(std::chrono::milliseconds timeout) {
    std::array<std::uint64_t, 2> values{};
    {
        const std::lock_guard lock(state_->submit_mutex);
        for (std::size_t i = 0; i < values.size(); ++i) values[i] = state_->queues[i].submitted;
    }
    for (std::size_t i = 0; i < values.size(); ++i)
        if (auto ok = wait({static_cast<QueueType>(i), values[i]}, timeout); !ok) return ok;
    return {};
}

Result<std::vector<PassTiming>> Device::timings(Submission submission) {
    if (!state_->desc.gpu_timers)
        return state_->failure("timings", Error{.code = ErrorCode::invalid_value, .message = "DeviceDesc::gpu_timers is off"});
    auto found = state_->timings_of(submission);
    if (!found) return std::unexpected(std::move(found.error()));
    return std::move(found->passes);
}

Result<double> Device::gpu_time(Submission submission) {
    auto found = state_->timings_of(submission);
    if (!found) return std::unexpected(std::move(found.error()));
    return found->milliseconds;
}

}  // namespace aether::rhi
