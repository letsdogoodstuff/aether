// Geometry that moved lately, as boxes, for the cells of the cache whose remembered rays it may have crossed.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <vector>

namespace aether::radiance {

class Moves {
public:
    static constexpr std::uint32_t kRest = 8;       // so many frames without a change, and an instance is at rest
    static constexpr std::uint32_t kTire = 120;     // what moves longer than this without a rest of as long falls silent
    static constexpr std::uint32_t kMemory = 64;    // so many frames a box stays. Cells the image needs are lit more often than that
    static constexpr std::size_t kMost = 16;        // boxes at a time
    static constexpr float kStill = 0.001f;         // metres. Less than this is rounding, or physics at rest. It adds up, so that slow doors count
    static constexpr float kFaded = 0.1f;           // of the rays that an instance stops. Less than this does not count yet
    static constexpr float kNoticed = 0.005f;       // cells notice what can fill this share of their directions, weighted by the cosine

    struct Box { std::array<float, 3> low{}, high{}; };
    struct Sweep {
        Box box;                        // of the whole movement
        float reach = 0;                // how far from it cells notice, by the size of what moved and not by the length of its way
        std::uint32_t last = 0;         // frame
        std::optional<std::uint32_t> slot;  // none: of several instances
    };

    // Once a frame, before its changes. What moved on and on has been silent, so the place where it comes to rest counts once more.
    void begin(std::uint32_t frame) {
        std::erase_if(sweeps_, [&](const Sweep& s) {
            if (frame - s.last < kMemory) return false;
            forgotten_ = std::max(forgotten_, s.last);
            return true;
        });
        for (auto& [slot, run] : runs_)
            if (run.owed && frame - run.last == (run.creeps ? kTire : kRest)) run.owed = false, announce(slot, run.latest, frame);
    }
    // An instance came, went, moved or bent. `box` covers it before and after. `only_moved`: then the box tells whether that counts.
    void stir(std::uint32_t slot, const Box& box, std::uint32_t frame, bool only_moved) {
        const auto [at, fresh] = runs_.try_emplace(slot, Run{.first = frame, .last = frame, .counted = box, .latest = box});
        Run& r = at->second;
        const bool small = only_moved && !fresh && !apart(box, r.latest);
        r.latest = box;
        if (only_moved && !fresh && !apart(box, r.counted)) return;
        count(r, slot, box, frame, small);
    }
    // An instance stops another share of the rays: some that cells remember went through it and would be stopped now, or the other way
    // round. Small changes count once they have added up, so that a flame that flickers by a little is not heard all the time. One that
    // flickers by more falls silent like what never stops moving: between two swings it is not at rest.
    void fade(std::uint32_t slot, const Box& box, std::uint32_t frame, float before, float after) {
        if (before == after) return;
        float& counted = opacity_.try_emplace(slot, before).first->second;
        if (std::abs(after - counted) < kFaded) return;
        counted = after;
        Run& r = runs_.try_emplace(slot, Run{.first = frame, .last = frame, .counted = box, .latest = box}).first->second;
        r.latest = box;
        count(r, slot, box, frame, true);
    }
    // Everything may have moved.
    void lose(std::uint32_t frame) {
        clear();
        forgotten_ = frame;
    }
    void clear() {
        runs_.clear(), sweeps_.clear(), opacity_.clear();
        forgotten_ = 0;
    }

    const std::vector<Sweep>& sweeps() const { return sweeps_; }
    std::uint32_t forgotten() const { return forgotten_; }  // of what moved up to this frame, some boxes are gone. 0: none

private:
    struct Run {
        std::uint32_t first = 0, last = 0;               // changes that count
        bool tired = false, owed = false, creeps = false;  // owed: it changed since it fell silent
        Box counted, latest;                             // at the last change that counts, and at the last one
    };
    void count(Run& r, std::uint32_t slot, const Box& box, std::uint32_t frame, bool creeps) {
        // A short rest does not refresh what is tired. What creeps counts only now and then, and is not at rest in between.
        const std::uint32_t since = frame - r.last;
        if (since > kTire) r.tired = false;
        if (since > kTire || (!r.tired && since > kRest && !creeps)) r.first = frame;
        r.last = frame, r.creeps = creeps, r.counted = box;
        r.owed = r.tired = r.tired || frame - r.first >= kTire;
        if (!r.tired) announce(slot, box, frame);
    }
    static float area(const Box& b) {  // half the surface: twice what it hides on average over all directions
        const float x = b.high[0] - b.low[0], y = b.high[1] - b.low[1], z = b.high[2] - b.low[2];
        return x * y + y * z + z * x;
    }
    static bool apart(const Box& a, const Box& b) {
        for (std::size_t i = 0; i < 3; ++i)
            if (std::abs(a.low[i] - b.low[i]) > kStill || std::abs(a.high[i] - b.high[i]) > kStill) return true;
        return false;
    }
    static Box both(const Box& a, const Box& b) {
        Box o;
        for (std::size_t i = 0; i < 3; ++i) o.low[i] = std::min(a.low[i], b.low[i]), o.high[i] = std::max(a.high[i], b.high[i]);
        return o;
    }
    void announce(std::uint32_t slot, const Box& box, std::uint32_t frame) {
        const Sweep now{box, std::sqrt(area(box) / 2 / (kNoticed * 3.14159265f)), frame, slot};
        const auto join = [&](Sweep& s, std::optional<std::uint32_t> of) { s = {both(s.box, box), std::max(s.reach, now.reach), frame, of}; };
        // One box for a whole movement: at its end every cell that was near on its way starts over.
        const auto same = std::ranges::find_if(sweeps_, [&](const Sweep& s) { return s.slot == slot && frame - s.last <= kRest; });
        if (same != sweeps_.end()) {
            join(*same, slot);
        } else if (sweeps_.size() < kMost) {
            sweeps_.push_back(now);
        } else {  // no room: into the one that grows least by it. More cells than need be then start over, never fewer
            join(*std::ranges::min_element(sweeps_, {}, [&](const Sweep& s) { return area(both(s.box, box)) - area(s.box); }), std::nullopt);
        }
    }
    std::map<std::uint32_t, Run> runs_;  // every slot that ever moved: what is known of it keeps rounding from being heard again
    std::vector<Sweep> sweeps_;
    std::map<std::uint32_t, float> opacity_;  // of slots that ever faded, when it counted last
    std::uint32_t forgotten_ = 0;
};

}  // namespace aether::radiance
