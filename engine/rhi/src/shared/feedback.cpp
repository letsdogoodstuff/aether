#include "feedback.h"

#include <algorithm>
#include <chrono>
#include <format>

namespace aether::rhi::detail {

std::atomic<bool> no_more_scalers = false;

std::string why_no_more_scalers() {
    return std::format("the GPU failed within {} s of making a MetalFX scaler, so this process makes no more of them", kScalerSuspect);
}

void Feedback::lose(std::string reason) {
    if (!lost) {
        lost = std::move(reason);
        if (scaler_made > 0 && now() - scaler_made < kScalerSuspect) no_more_scalers = true;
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
    std::string out = std::format("'{}' ({} {}, submitted {:.2f} s ago", note.label, name(queue), value, now() - note.begun);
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
    if (scaler_made > 0) out += std::format("; the last MetalFX scaler was made {:.2f} s ago", now() - scaler_made);
    return out;
}

void Feedback::report(std::size_t queue, std::uint64_t value, double start, double end, std::string error) {
    const std::lock_guard guard(mutex);
    progress = now();
    if (!error.empty()) lose(std::move(error), queue, value, start, end);
    notes[queue].erase(value);
    if (value <= reported[queue]) return;
    spans[queue][value] = {start, end};
    ends[queue][value] = end > 0 ? end : now();
    while (ends[queue].size() > 64) ends[queue].erase(ends[queue].begin());
    early[queue].insert(value);
    while (early[queue].erase(reported[queue] + 1) != 0) ++reported[queue];
    changed.notify_all();
}

bool Feedback::wait(std::unique_lock<std::mutex>& lock, double seconds, const std::function<bool()>& done) {
    const double deadline = now() + seconds;
    for (;;) {
        if (done()) return true;
        const double left = std::min(deadline, progress + stall_limit) - now();
        if (lost || left <= 0) return false;
        changed.wait_for(lock, std::chrono::duration<double>(left));
    }
}

}  // namespace aether::rhi::detail
