#pragma once

// What an MP4 file says about itself, read without the system: ISO/IEC 14496-12 for the boxes, ITU-T H.264 for the picture's parameters.

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace test {

struct Colors { unsigned primaries = 2, transfer = 2, matrix = 2; bool full = false; };  // the numbers of ITU-T H.273; 2: not said
struct Track {
    std::string kind;                    // "vide", "soun"
    std::uint32_t timescale = 0;
    std::vector<std::uint32_t> lengths;  // of each sample, in the timescale
    std::int64_t starts_at = 0;          // in the timescale: what an edit list leaves out
    double shown = 0, unit = 0;          // seconds: how long a player shows it, and what that number can tell apart
    std::optional<Colors> box, stream;   // by the file's `colr`, and by the H.264 stream itself
};

class Boxes {
public:
    explicit Boxes(const std::filesystem::path& file) {
        std::ifstream in(file, std::ios::binary);
        data_.assign(std::istreambuf_iterator<char>(in), {});
        walk(0, data_.size());
        for (Track& t : tracks) {
            if (t.shown > 0 || t.timescale == 0) continue;
            for (const std::uint32_t l : t.lengths) t.shown += l;
            t.unit = 1.0 / t.timescale, t.shown *= t.unit;
        }
    }
    std::vector<Track> tracks;
    const Track* of(std::string_view kind) const {
        for (const Track& t : tracks) if (t.kind == kind) return &t;
        return nullptr;
    }

private:
    std::uint64_t number(std::size_t at, std::size_t bytes) const {
        std::uint64_t v = 0;
        for (std::size_t i = 0; i < bytes; ++i) v = v << 8 | static_cast<std::uint8_t>(at + i < data_.size() ? data_[at + i] : 0);
        return v;
    }
    unsigned small(std::size_t at, std::size_t bytes) const { return static_cast<unsigned>(number(at, bytes)); }

    void walk(std::size_t from, std::size_t end) {
        while (from + 8 <= end) {
            std::uint64_t size = number(from, 4);
            const std::string kind = data_.substr(from + 4, 4);
            std::size_t body = from + 8;
            if (size == 1) size = number(body, 8), body += 8;
            if (size == 0) size = end - from;
            if (size < body - from || size > end - from) return;
            const std::size_t last = from + static_cast<std::size_t>(size);
            if (kind == "trak") tracks.emplace_back();
            if (kind == "moov" || kind == "trak" || kind == "mdia" || kind == "minf" || kind == "stbl" || kind == "edts") walk(body, last);
            if (kind == "mvhd") movie_ = small(body + (number(body, 1) == 1 ? 20 : 12), 4);
            if (!tracks.empty()) read(tracks.back(), kind, body, last);
            from = last;
        }
    }
    void read(Track& t, std::string_view kind, std::size_t at, std::size_t end) {
        const bool wide = number(at, 1) == 1;
        if (kind == "mdhd") t.timescale = small(at + (wide ? 20 : 12), 4);
        if (kind == "hdlr") t.kind = data_.substr(at + 8, 4);
        if (kind == "elst")
            for (std::size_t i = 0, n = number(at + 4, 4), step = wide ? 20 : 12; i < n; ++i) {
                const std::size_t e = at + 8 + i * step;
                if (movie_ != 0) t.unit = 1.0 / movie_, t.shown += static_cast<double>(number(e, wide ? 8 : 4)) * t.unit;
                t.starts_at = wide ? static_cast<std::int64_t>(number(e + 8, 8)) : static_cast<std::int32_t>(number(e + 4, 4));
            }
        if (kind == "stts")
            for (std::size_t i = 0, n = number(at + 4, 4); i < n; ++i) t.lengths.insert(t.lengths.end(), number(at + 8 + i * 8, 4), small(at + 12 + i * 8, 4));
        if (kind == "stsd") walk(at + 8, end);
        if (kind == "avc1") walk(at + 78, end);
        if (kind == "colr" && data_.substr(at, 4) == "nclx") t.box = Colors{small(at + 4, 2), small(at + 6, 2), small(at + 8, 2), (number(at + 10, 1) & 0x80) != 0};
        if (kind == "avcC") {
            const std::size_t size = number(at + 6, 2);
            t.stream = colors(data_.substr(at + 8, size));
        }
    }
    // Reads a sequence parameter set (7.3.2.1.1) as far as the colours in its annex E.
    static std::optional<Colors> colors(std::string_view nal) {
        std::string s;  // without the bytes that keep start codes out
        for (std::size_t i = 0; i < nal.size(); ++i)
            if (!(i >= 2 && nal[i] == 3 && nal[i - 1] == 0 && nal[i - 2] == 0)) s += nal[i];
        std::size_t bit = 8;
        const auto u = [&](unsigned n) {
            unsigned v = 0;
            for (; n > 0; --n, ++bit) v = v << 1 | (bit / 8 < s.size() ? static_cast<unsigned>(static_cast<std::uint8_t>(s[bit / 8])) >> (7 - bit % 8) & 1u : 0u);
            return v;
        };
        const auto ue = [&] {
            unsigned zeros = 0;
            while (zeros < 31 && u(1) == 0) ++zeros;
            return (1u << zeros) - 1 + u(zeros);
        };
        const unsigned profile = u(8);
        u(16), ue();
        if (profile == 100 || profile == 110 || profile == 122 || profile == 244) {
            if (ue() == 3) u(1);
            ue(), ue(), u(1);
            if (u(1) != 0) return std::nullopt;  // scaling lists: not read here
        }
        ue();
        if (const unsigned order = ue(); order == 0) ue();
        else if (order == 1) {
            u(1), ue(), ue();
            for (unsigned n = ue(); n > 0; --n) ue();
        }
        ue(), u(1), ue(), ue();
        if (u(1) == 0) u(1);
        u(1);
        if (u(1) != 0) ue(), ue(), ue(), ue();
        if (u(1) == 0) return std::nullopt;
        if (u(1) != 0 && u(8) == 255) u(32);
        if (u(1) != 0) u(1);
        if (u(1) == 0) return std::nullopt;
        u(3);
        Colors c;
        c.full = u(1) != 0;
        if (u(1) != 0) c.primaries = u(8), c.transfer = u(8), c.matrix = u(8);
        return c;
    }
    std::string data_;
    std::uint32_t movie_ = 0;  // the timescale of the edit lists
};

}  // namespace test
