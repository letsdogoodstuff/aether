#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <limits>

#include "internal.h"

namespace aether::rhi {
namespace detail {

std::unexpected<Errors> bad(std::string_view path, std::string message) {
    return fail(Error{.code = ErrorCode::invalid_value, .message = std::move(message), .path = std::string(path)});
}

// ---- memory

Allocation::Allocation(DeviceState& device, AllocationObject object, MemoryCategory category, std::uint64_t size)
    : bytes(size), device_(device), object_(object), category_(category) {
    const std::lock_guard lock(device_.memory_mutex);
    MemoryUse& use = device_.report.categories[static_cast<std::size_t>(category_)];
    use.bytes += bytes;
    ++use.count;
    device_.report.total += bytes;
    set_resident(true);
    living_ = true;
}

Allocation::~Allocation() {
    const std::lock_guard lock(device_.memory_mutex);
    living_ = false;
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
    tell_system(resident);
    if (resident) device_.report.resident += bytes;
    else device_.report.resident -= bytes;
    resident_ = resident;
}

std::uint64_t BumpAllocator::Slice::address() const { return buffer->address() + offset; }
std::byte* BumpAllocator::Slice::data() const { return buffer->data() + offset; }

Result<BumpAllocator::Slice> BumpAllocator::allocate(DeviceState& device, std::uint64_t size, std::uint64_t alignment) {
    for (Block& block : blocks_) {
        const std::uint64_t offset = (block.used + alignment - 1) / alignment * alignment;
        if (offset + size > block.buffer->desc.size) continue;
        block.used = offset + size;
        return Slice{block.buffer, offset};
    }
    auto buffer = device.make_buffer({.size = std::max(size, block_size_), .memory = memory_, .category = MemoryCategory::staging,
                                      .label = memory_ == MemoryType::gpu ? "scratch" : "upload"});
    if (!buffer) return std::unexpected(std::move(buffer.error()));
    blocks_.push_back({*buffer, size});
    return Slice{std::move(*buffer), 0};
}

std::uint64_t BumpAllocator::recycle(std::uint64_t budget, std::uint64_t serial) {
    budget = std::min(budget, keep_size_);
    // Those of the usual size first: allocate() takes the first that has room, so what is small stays out of the large ones.
    std::ranges::stable_partition(blocks_, [this](const Block& block) { return block.buffer->desc.size <= block_size_; });
    std::uint64_t kept = 0;
    std::vector<Block> keep;
    for (Block& block : blocks_) {
        const std::uint64_t size = block.buffer->desc.size;
        // A large block that only took what a usual one holds was not needed: it must not stay for the sake of small uploads.
        if (block.used > 0 && (size <= block_size_ || block.used > block_size_)) block.last_used = serial;
        const bool first_of_usual_size = keep.empty() && size <= block_size_;
        if (kept + size > budget || (!first_of_usual_size && serial - block.last_used > kBlockAge)) continue;
        kept += size;
        keep.push_back({std::move(block.buffer), 0, block.last_used});
    }
    blocks_ = std::move(keep);
    return kept;
}

// ---- the device

namespace {
std::mutex all_mutex;
std::vector<std::weak_ptr<DeviceState>> all;
}  // namespace

std::vector<std::shared_ptr<DeviceState>> devices(std::string_view label) {
    std::vector<std::shared_ptr<DeviceState>> out;
    const std::lock_guard lock(all_mutex);
    for (const auto& one : all)
        if (auto device = one.lock(); device && device->desc.label == label) out.push_back(std::move(device));
    return out;
}

DeviceState& DeviceShared::self() { return static_cast<DeviceState&>(*this); }

void DeviceShared::offer(Capability c, bool present) {
    const bool hidden = std::ranges::find(desc.disable, c) != desc.disable.end();
    available[static_cast<std::size_t>(c)] = present && !hidden;
    if (present && hidden) why_missing[static_cast<std::size_t>(c)] = "DeviceDesc::disable hides it";
}

std::optional<std::string> DeviceShared::why_not(Capability c) const {
    if (has(c)) return std::nullopt;
    const std::string& why = why_missing[static_cast<std::size_t>(c)];
    return why.empty() ? std::format("{} does not offer it", name) : why;
}

Result<void> DeviceShared::need(Capability c, std::string_view operation) const {
    const auto why = why_not(c);
    if (!why) return {};
    return fail(Error{.code = ErrorCode::capability_missing,
                      .message = std::format("{} needs {}, which this device does not have: {}", operation, to_string(c), *why),
                      .path = std::string(to_string(c)),
                      .hint = "check Device::has() first"});
}

void DeviceShared::log(const Errors& errors, std::string_view operation) {
    if (desc.logger == nullptr) return;
    for (const Error& e : errors) desc.logger->log(LogLevel::error, "rhi", std::format("{}: {}", operation, e.message), to_json(e));
}

Result<void> DeviceShared::alive(std::string_view operation) {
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

bool DeviceShared::wait_reported() {
    std::array<std::uint64_t, 2> values;
    {
        const std::lock_guard lock(submit_mutex);
        values = {self().queues[0].submitted, self().queues[1].submitted};
    }
    const auto done = [&] { return feedback->reported[0] >= values[0] && feedback->reported[1] >= values[1]; };
    std::unique_lock lock(feedback->mutex);
    if (feedback->wait(lock, feedback->stall_limit, done)) return true;
    feedback->lose(std::format("the GPU did not finish within {} s{}", feedback->stall_limit, feedback->unfinished()));
    // What a failed GPU leaves undone is reported within milliseconds (measured with Metal).
    return feedback->changed.wait_for(lock, std::chrono::seconds(1), done);
}

void DeviceShared::retire(std::shared_ptr<void> object, std::uint64_t bytes, std::function<void()> then) {
    const std::lock_guard lock(lifetime_mutex);
    retired.push_back({.serial = next_serial, .bytes = bytes, .object = std::move(object), .then = std::move(then)});
}

std::uint64_t DeviceShared::begin_serial() {
    const std::lock_guard lock(lifetime_mutex);
    live_serials.insert(++next_serial);
    return next_serial;
}

void DeviceShared::drop_serial(std::uint64_t serial) {
    const std::lock_guard lock(lifetime_mutex);
    live_serials.erase(serial);
}

std::unique_ptr<Recorder> DeviceShared::pooled_recorder(QueueType queue) {
    const std::lock_guard lock(lifetime_mutex);
    const auto last = std::ranges::find(recorders.rbegin(), recorders.rend(), queue, [](const auto& r) { return r->queue; });
    if (last == recorders.rend()) return nullptr;
    auto recorder = std::move(*last);
    recorders.erase(std::next(last).base());
    pooled_bytes -= recorder->kept;
    return recorder;
}

void DeviceShared::return_recorder(std::unique_ptr<Recorder> recorder, std::uint64_t serial) {
    self().reset(*recorder);
    if (recorders.size() >= kMaxPooledRecorders) return;
    recorder->last_used = serial;
    const std::uint64_t budget = kMaxPooledBytes - std::min(kMaxPooledBytes, pooled_bytes);
    recorder->kept = recorder->upload.recycle(budget, serial);
    recorder->kept += recorder->scratch.recycle(budget - recorder->kept, serial);
    pooled_bytes += recorder->kept;
    recorders.push_back(std::move(recorder));
}

namespace {
// `taken` are the timestamps in milliseconds, `list` is when this submission ran, `last_end` the end of those before it on this queue.
// `told`: null, or the label of a list whose times that cannot be are told of.
std::vector<PassTiming> resolve(const std::vector<double>& taken, const std::vector<PassRecord>& passes, Feedback::Span list, double& last_end, const char* told) {
    std::vector<PassTiming> out;
    // Lists overlap where no barrier forbids it. What ran while an older list did counts for that one.
    const bool known = list.start > 0 && list.end >= list.start;
    const double start = std::max(list.start * 1000, last_end), end = list.end * 1000;
    if (known) last_end = std::max(last_end, end);
    double previous = 0;
    for (const PassRecord& pass : passes) {
        const auto at = [&](int index) -> std::optional<double> {
            if (index == kNoTimestamp || !known) return std::nullopt;
            if (index == kListStart) return start;
            return taken[static_cast<std::size_t>(index)];
        };
        const auto from = at(pass.start), to = at(pass.end);
        // There is no timestamp, or one that cannot be, as a pass with work takes some time: rather no time than a wrong one. The
        // clocks of Metal's report and of its timestamps agree to a microsecond.
        const bool sound = from && to && *from >= start - 0.001 && *to > *from && *to <= end + 0.001;
        if (told != nullptr && from && to && !sound)
            std::fprintf(stderr, "list '%s', pass '%s': its time cannot be, %.6f to %.6f ms in a list that ends at %.6f ms\n", told, std::string(pass.name).c_str(), *from - start, *to - start, end - start);
        out.push_back({.name = pass.name, .depth = pass.depth, .measured = sound, .start_ms = sound ? std::max(0.0, *from - start) : previous, .duration_ms = sound ? *to - *from : 0});
        if (sound) previous = *to - start;
    }
    return out;
}
}  // namespace

void DeviceShared::collect_finished() {
    std::vector<Retired> dead;
    bool released = false;
    {
        const std::lock_guard lock(lifetime_mutex);
        // Only what was reported counts: Metal signals its event before it is through with a submission, and recycling the
        // allocator then crashes later.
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
            Feedback::Span span = spans[queue][it->submission.value];
            const std::vector<double> taken = self().read_times(*it, span);
            const double before = std::max(last_ends[queue], span.start * 1000);
            timings[queue].push_back({it->submission.value, std::max(0.0, span.end * 1000 - before), resolve(taken, *it->passes, span, last_ends[queue], list_times >= 0 ? it->label.c_str() : nullptr)});
            if (list_times >= 0 && timings[queue].back().milliseconds >= list_times)
                std::fprintf(stderr, "list '%s': %.2f ms\n", it->label.c_str(), timings[queue].back().milliseconds);
            if (timings[queue].size() > 64) timings[queue].pop_front();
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
    for (Retired& r : dead) {
        if (r.then) r.then();
        r = {};
    }
    if (!released && dead.empty()) return;
    // A residency set holds on to what left it until the next commit, which may be far away if rendering is paused.
    const std::lock_guard lock(submit_mutex);
    self().commit_residency();
}

void DeviceShared::clear_objects() {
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
    samplers.clear();
}

Result<DeviceShared::Timings> DeviceShared::timings_of(Submission submission) {
    self().collect();
    const std::lock_guard lock(lifetime_mutex);
    for (const Timings& t : timings[static_cast<std::size_t>(submission.queue)])
        if (t.value == submission.value) return t;
    const std::lock_guard guard(feedback->mutex);
    return fail(Error{.code = ErrorCode::not_found, .message = "the submission is not finished, or its timings were dropped",
                      .retryable = feedback->reported[static_cast<std::size_t>(submission.queue)] < submission.value});
}

Result<void> DeviceShared::accept(CommandState& commands) {
    Errors errors;
    for (const auto& [texture, uses] : commands.texture_uses)
        if (texture->gone)
            add_error(errors, {.code = ErrorCode::conflict, .message = std::format("texture '{}' is gone: its swapchain was configured or destroyed", texture->desc.label), .path = commands.label});
        else if (const auto problem = uses.check(texture->uses))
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
    if (!errors.empty()) return std::unexpected(std::move(errors));

    for (const auto& [texture, uses] : commands.texture_uses) uses.apply(texture->uses);
    for (const auto& accel : commands.built_here) accel->built = true;
    // The GPU may still be writing the sizes that are replaced.
    const auto replace_size = [&](Accel& blas, std::shared_ptr<Buffer> size) {
        if (auto old = std::exchange(blas.compacted_size, std::move(size))) retire(std::move(old));
    };
    for (const auto& [blas, count] : commands.blas_builds) {
        blas->builds += count;
        replace_size(*blas, nullptr);
    }
    for (auto& query : commands.size_queries) {
        const auto built = commands.blas_builds.find(query.blas);
        if (query.builds == (built == commands.blas_builds.end() ? 0 : built->second)) replace_size(*query.blas, std::move(query.size));
        else retire(std::move(query.size));  // the list built it again after the query
    }
    for (auto& build : commands.tlas_builds) {
        // The GPU may still be tracing the old contents, so the old references leave through the retire queue.
        auto old = std::make_shared<std::vector<std::shared_ptr<Accel>>>(std::move(build.tlas->references));
        build.tlas->references = std::move(build.references);
        build.tlas->instance_count = build.count;
        retire(std::move(old));
    }
    return {};
}

// ---- resources

namespace {

template <class H, class T>
void drop(DeviceState& device, HandleTable<H, T>& table, H handle) {
    if (auto object = table.remove(handle)) {
        std::uint64_t bytes = 0;
        if constexpr (requires { object->allocation; }) bytes = object->allocation ? object->allocation->bytes : 0;
        device.retire(std::move(object), bytes);
    }
    device.collect();
}

template <class T>
Result<void> change_residency(DeviceState& device, std::shared_ptr<T> object, bool resident) {
    Allocation* const allocation = object->allocation.get();
    if (allocation == nullptr)
        return device.failure("set resident", Error{.code = ErrorCode::invalid_value, .message = "a placed texture follows its heap"});
    if (resident) {
        allocation->restore();
    } else if (const std::uint64_t ticket = allocation->request_eviction(); ticket != 0) {
        device.retire(std::move(object), 0, [allocation, ticket] { allocation->evict(ticket); });
        device.collect();
    }
    return {};
}

}  // namespace

void destroy(DeviceState& d, BufferHandle h) { drop(d, d.buffers, h); }
void destroy(DeviceState& d, TextureHandle h) { drop(d, d.textures, h); }
void destroy(DeviceState& d, HeapHandle h) { drop(d, d.heaps, h); }
void destroy(DeviceState& d, AccelHandle h) { drop(d, d.accels, h); }
void destroy(DeviceState& d, SamplerHandle h) { drop(d, d.samplers, h); }
void destroy(DeviceState& d, PipelineHandle h) { drop(d, d.pipelines, h); }
void destroy(DeviceState& d, UpscalerHandle h) { drop(d, d.upscalers, h); }

Result<void> check(const DeviceState& device, const TextureDesc& d) {
    const auto wrong = [&](std::string_view path, std::string message) { return bad(path, std::format("texture '{}': {}", d.label, message)); };
    if (d.format == Format::undefined || d.format >= Format::count) return wrong("format", "no format");
    const std::uint32_t max = d.kind == TextureKind::d3 ? 2048 : device.limits.max_texture_size_2d;
    if (d.width == 0 || d.height == 0 || d.depth_or_layers == 0 || d.width > max || d.height > max || d.depth_or_layers > 2048)
        return wrong("width", std::format("size {}x{}x{} is outside 1 to {}", d.width, d.height, d.depth_or_layers, max));
    if (d.kind == TextureKind::d2 && d.depth_or_layers != 1) return wrong("depth_or_layers", "a 2D texture has one layer");
    if (d.kind == TextureKind::cube && (d.depth_or_layers != 6 || d.width != d.height)) return wrong("depth_or_layers", "a cube has six square layers");
    const std::uint32_t largest = std::max({d.width, d.height, d.kind == TextureKind::d3 ? d.depth_or_layers : 1u});
    if (d.mips == 0 || d.mips > static_cast<std::uint32_t>(std::bit_width(largest))) return wrong("mips", std::format("{} mips do not fit", d.mips));
    if (static_cast<unsigned>(d.usage) == 0) return wrong("usage", "no usage");
    if (is_depth(d.format) && d.kind == TextureKind::d3) return wrong("kind", "a volume cannot hold depth");
    if (is_block(d.format)) {
        if (auto ok = device.need(Capability::bc_textures, std::format("texture '{}' in {}", d.label, to_string(d.format))); !ok) return ok;
        if (d.usage != TextureUsage::sampled) return wrong("usage", std::format("{} can only be sampled", to_string(d.format)));
        if (d.width % 4 != 0 || d.height % 4 != 0) return wrong("width", std::format("size {}x{} is not a multiple of the 4x4 blocks of {}", d.width, d.height, to_string(d.format)));
    }
    if (has(d.usage, TextureUsage::storage_atomic) && d.format != Format::r32_uint) return wrong("usage", "atomics need r32_uint");
    if (has(d.usage, TextureUsage::storage) && (is_depth(d.format) || d.format == Format::rgba8_srgb || d.format == Format::bgra8_srgb))
        return wrong("usage", std::format("{} cannot be a storage texture", to_string(d.format)));
    return {};
}

}  // namespace detail

using namespace detail;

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
    auto state = std::make_shared<DeviceState>();
    const char* const full = std::getenv("AETHER_FULL_BARRIERS");
    state->full_barriers = full != nullptr && std::string_view(full) == "1";
    if (const char* const least = std::getenv("AETHER_LIST_TIMES")) state->list_times = std::strtod(least, nullptr);
    if (auto ok = state->init(desc); !ok) return std::unexpected(std::move(ok.error()));
    if (state->full_barriers && desc.logger != nullptr) desc.logger->log(LogLevel::warn, "rhi", "AETHER_FULL_BARRIERS is on: every command waits for all before it");
    {
        const std::lock_guard lock(all_mutex);
        std::erase_if(all, [](const auto& one) { return one.expired(); });
        all.push_back(state);
    }
    return Device(std::move(state));
}

const std::string& Device::name() const { return state_->name; }
const std::string& Device::gpu_type() const { return state_->gpu_type; }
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
    state_->ask_driver(report);
    const std::lock_guard lock(state_->lifetime_mutex);
    for (const auto& r : state_->retired) report.awaiting_release += r.bytes;
    return report;
}

Result<Submission> Device::submit(CommandList list, std::span<const Submission> waits) {
    if (!list.state_) return state_->failure("submit", Error{.code = ErrorCode::invalid_value, .message = "the command list was moved from"});
    CommandState& commands = *list.state_;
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
    if (auto ok = state_->accept(commands); !ok) {
        lock.unlock();
        return state_->failure("submit", std::move(ok.error()));
    }
    const auto index = static_cast<std::size_t>(commands.queue);
    QueueState& queue = state_->queues[index];
    const std::uint64_t value = queue.submitted + 1;
    const auto passes = std::make_shared<const std::vector<PassRecord>>(std::move(commands.passes));
    {
        Note note{.label = commands.label, .passes = passes, .begun = now(), .waits = {}, .outside = std::exchange(queue.outside, false)};
        std::ranges::copy_if(waits, std::back_inserter(note.waits), [&](const Submission& w) { return w.value > 0 && w.queue != commands.queue; });
        Feedback& feedback = *state_->feedback;
        const std::lock_guard guard(feedback.mutex);
        feedback.notes[index].emplace(value, std::move(note));
        if (feedback.reported[0] >= state_->queues[0].submitted && feedback.reported[1] >= state_->queues[1].submitted) feedback.progress = now();
    }
    queue.submitted = value;
    state_->execute(commands, waits, value);

    const Submission submission{commands.queue, value};
    {
        const std::lock_guard guard(state_->lifetime_mutex);
        *commands.sent = true;
        state_->pending.push_back({submission, commands.serial, std::move(commands.recorder), passes, std::move(commands.held), commands.label});
        commands.submitted = true;
    }
    lock.unlock();
    state_->collect();
    return submission;
}

bool Device::finished(Submission submission) const {
    const std::lock_guard lock(state_->feedback->mutex);
    return state_->feedback->lost || state_->feedback->reported[static_cast<std::size_t>(submission.queue)] >= submission.value;
}

std::optional<std::string> Device::lost() const {
    const std::lock_guard lock(state_->feedback->mutex);
    return state_->feedback->lost;
}

// Only the report counts, as Metal's queue does not signal its event after an error, and otherwise before it is through.
Result<void> Device::wait(Submission submission, std::chrono::milliseconds timeout) {
    const auto index = static_cast<std::size_t>(submission.queue);
    {
        const std::lock_guard lock(state_->submit_mutex);
        if (submission.value > state_->queues[index].submitted)
            return state_->failure("wait", Error{.code = ErrorCode::invalid_value, .message = "waits for a value that was never submitted"});
    }
    bool done = false;
    {
        Feedback& feedback = *state_->feedback;
        std::unique_lock lock(feedback.mutex);
        const auto over = [&] { return feedback.reported[index] >= submission.value; };
        // Slow is not lost: while other programs keep the GPU busy, some of our work still comes to an end.
        const auto stalled = [&] { return !feedback.lost && now() - feedback.progress >= feedback.stall_limit; };
        done = feedback.wait(lock, std::chrono::duration<double>(timeout).count(), over);
        // If this process was paused, the reports of what the GPU did meanwhile come only now, after this thread went on.
        if (!done && stalled()) {
            feedback.changed.wait_for(lock, std::chrono::duration<double>(feedback.stall_limit * kSecondLook), [&] { return over() || feedback.lost; });
            done = over();
        }
        if (!done && stalled()) feedback.lose(std::format("the GPU finished nothing for {:.1f} s{}", now() - feedback.progress, feedback.unfinished()));
    }
    if (auto ok = state_->alive("wait"); !ok) return ok;
    if (!done)
        return state_->failure("wait", Error{.code = ErrorCode::timeout,
                                             .message = std::format("the GPU did not finish within {} ms", timeout.count()),
                                             .retryable = true});
    state_->collect();
    return {};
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

Result<Owned<BufferHandle>> Device::create_buffer(const BufferDesc& desc) {
    if (state_->largest_buffer != 0 && desc.size > state_->largest_buffer)
        return state_->failure("create buffer", Error{.code = ErrorCode::limit_exceeded, .message = std::format("no room for buffer '{}' of {} bytes (testing::limit_buffers)", desc.label, desc.size)});
    auto buffer = state_->make_buffer(desc);
    if (!buffer) return state_->failure("create buffer", std::move(buffer.error()));
    return Owned<BufferHandle>(state_, state_->buffers.insert(std::move(*buffer)));
}

Result<std::span<std::byte>> Device::map(BufferHandle handle) {
    const auto buffer = state_->buffers.get(handle);
    if (!buffer) return state_->failure("map", stale(handle, "buffer"));
    if (buffer->desc.memory == MemoryType::gpu)
        return state_->failure("map", Error{.code = ErrorCode::invalid_value, .message = std::format("buffer '{}' is in GPU memory", buffer->desc.label)});
    return std::span(buffer->data(), buffer->desc.size);
}

Result<void> Device::set_resident(BufferHandle handle, bool resident) {
    auto buffer = state_->buffers.get(handle);
    if (!buffer) return state_->failure("set resident", stale(handle, "buffer"));
    return change_residency(*state_, std::move(buffer), resident);
}

Result<void> Device::set_resident(TextureHandle handle, bool resident) {
    auto texture = state_->textures.get(handle);
    if (!texture) return state_->failure("set resident", stale(handle, "texture"));
    return change_residency(*state_, std::move(texture), resident);
}

namespace {
struct Measured {
    std::uint64_t size = 0;
    std::uint32_t builds = 0;
};
Result<Measured> measured(DeviceState& device, const Accel* accel) {
    if (accel == nullptr || accel->top_level) return device.failure("compacted size", Error{.code = ErrorCode::not_found, .message = "stale handle, or not a bottom-level structure"});
    const std::lock_guard lock(device.submit_mutex);
    // Zeroed when the query is recorded, so nonzero means the GPU has written it.
    const std::uint64_t size = accel->compacted_size ? *reinterpret_cast<const volatile std::uint64_t*>(accel->compacted_size->data()) : 0;
    if (size == 0)
        return fail(Error{.code = ErrorCode::not_found, .message = "no finished query_compacted_size for this structure", .retryable = accel->compacted_size != nullptr});
    return Measured{size, accel->builds};
}
}  // namespace

Result<std::uint64_t> Device::compacted_size(AccelHandle handle) {
    const auto size = measured(*state_, state_->accels.get(handle).get());
    if (!size) return std::unexpected(size.error());
    return size->size;
}

Result<Owned<AccelHandle>> Device::create_compacted_blas(AccelHandle handle) {
    const auto source = state_->accels.get(handle);
    const auto size = measured(*state_, source.get());
    if (!size) return std::unexpected(size.error());
    auto accel = state_->make_accel(size->size, source->blas.label + " (compacted)");
    if (!accel) return state_->failure("create compacted BLAS", std::move(accel.error()));
    (*accel)->blas = source->blas;
    (*accel)->take_geometry(*source);
    (*accel)->origin = source->origin;
    (*accel)->builds = size->builds;
    if (source->blas.allow_refit) (*accel)->inputs = source->inputs;
    (*accel)->refit_scratch = source->refit_scratch;
    (*accel)->compact_capacity = size->size;
    return Owned<AccelHandle>(state_, state_->accels.insert(std::move(*accel)));
}

}  // namespace aether::rhi
