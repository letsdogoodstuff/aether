#pragma once

#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <vector>

#include "aether/rhi/types.h"

namespace aether::rhi::detail {

// The use of each mip of one texture within one command list. Metal has no texture layouts, so wrong barriers would
// only fail on D3D12 and Vulkan; this finds them on every backend. Uses through descriptors are invisible to it.
class UseTracker {
public:
    explicit UseTracker(std::uint32_t mips) : mips_(mips) {}

    // A command uses the mips as `use`. Returns a message if an earlier barrier left them in another use.
    std::optional<std::string> require(std::uint32_t first, std::uint32_t count, Use use) {
        for (std::uint32_t mip = first; mip < first + count; ++mip) {
            Mip& m = mips_[mip];
            if (!m.touched) {
                m = {.touched = true, .expected = use, .current = use};
            } else if (!m.known && reads_only(m.current | use)) {
                m.expected = m.current = m.current | use;
            } else if ((m.current & use) != use) {
                return mismatch(mip, m.current, use);
            }
        }
        return std::nullopt;
    }

    bool is(std::uint32_t mip, Use use) const { return mip < mips_.size() && mips_[mip].touched && (mips_[mip].current & use) == use; }

    std::optional<std::string> transition(std::uint32_t first, std::uint32_t count, Use before, Use after) {
        std::optional<std::string> problem;
        for (std::uint32_t mip = first; mip < first + count; ++mip) {
            Mip& m = mips_[mip];
            if (!m.touched) {
                m = {.touched = true, .expected = before, .exact = true};
            } else if (before != Use::none) {
                // Without a barrier in this list, only part of the texture's use may be known.
                const bool fits = m.known ? m.current == before : (before & m.current) == m.current;
                if (!fits && !problem) problem = mismatch(mip, m.current, before);
                if (!m.known) {
                    m.expected = before;
                    m.exact = true;
                }
            }
            m.current = after;
            m.known = true;
        }
        return problem;
    }

    // Checks the assumptions made while recording against the texture's real state.
    std::optional<std::string> check(const std::vector<Use>& real) const {
        for (std::uint32_t mip = 0; mip < mips_.size(); ++mip) {
            const Mip& m = mips_[mip];
            if (!m.touched || m.expected == Use::none) continue;
            const bool fits = m.exact ? real[mip] == m.expected : (real[mip] & m.expected) == m.expected;
            if (!fits) return mismatch(mip, real[mip], m.expected);
        }
        return std::nullopt;
    }

    void apply(std::vector<Use>& real) const {
        for (std::uint32_t mip = 0; mip < mips_.size(); ++mip)
            if (mips_[mip].known) real[mip] = mips_[mip].current;
    }

private:
    struct Mip {
        bool touched = false;
        Use expected = Use::none;  // the use to find on submit
        bool exact = false;        // `expected` is from a barrier and must be the whole use, not part of it
        bool known = false;        // a barrier of this list set `current`
        Use current = Use::none;
    };
    static bool reads_only(Use use) { return static_cast<std::uint32_t>(use) < static_cast<std::uint32_t>(Use::compute_write); }
    static std::string mismatch(std::uint32_t mip, Use actual, Use wanted) {
        return std::format("mip {} is in use {}, but {} was expected", mip, to_string(actual), to_string(wanted));
    }

    std::vector<Mip> mips_;
};

}  // namespace aether::rhi::detail
